// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dxf_text.c - the text of DXF drawings: TEXT (a line, with %% codes) and MTEXT (paragraphs with \ codes), laid out in
// letters of Windows' fonts (glyphs.c). AutoCAD's own stroke fonts (.shx) come out in Arial.
#include "dxf.h"

#define MAX_LETTERS 200000
#define STACKED 0.62 // a stacked fraction's or tolerance's height, to its text's

enum { LETTER, NEW_LINE, MARK, BACK, FORWARD }; // (MARK, BACK, FORWARD: round a stack's two parts)

typedef struct Letter {
    uint32_t ch;
    int font;
    float height, width, oblique; // the oblique angle's tangent
    float up;                     // off the base line
    float tracking;
    uint32_t rgba;
    uint8_t kind, lines;          // lines: 1 under, 2 over, 4 through
    char align;                   // its paragraph's: 0 as its attachment says, 'l', 'c', 'r'
    float x;
} Letter;

typedef struct Letters {
    Letter *l;
    size_t n, cap;
} Letters;

// ---------------------------------------------------------------------------
// Characters

static int hex(wchar_t c)
{
    return c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
}

// The file's bytes as UTF-16, with \U+XXXX made the characters they stand for (rt_alloc'd, NUL after it)
static wchar_t *to_wide(const Dxf *d, const char *s, size_t n, size_t *len)
{
    *len = 0;
    n = RT_MIN(n, (size_t)4 << 20);
    wchar_t *w = rt_alloc((n + 1) * sizeof(wchar_t)); // (never more characters than bytes)
    if (!w || !n)
        return w;
    bool east = d->code_page == 932 || d->code_page == 936 || d->code_page == 949 || d->code_page == 950;
    int k = 0;
    // (many programs write UTF-8 whatever version they say it is: anything that can be UTF-8 is taken to be)
    if (d->utf8 || !east)
        k = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)n, w, (int)n);
    if (k <= 0)
        k = MultiByteToWideChar(d->code_page, 0, s, (int)n, w, (int)n);
    if (k <= 0)
        return w;
    size_t o = 0;
    for (int i = 0; i < k; i++) {
        uint32_t c = 0;
        bool code = i + 7 <= k && w[i] == L'\\' && (w[i + 1] == L'U' || w[i + 1] == L'u') && w[i + 2] == L'+';
        for (int j = 3; code && j < 7; j++) {
            int h = hex(w[i + j]);
            code = h >= 0;
            c = c << 4 | (uint32_t)(h & 15);
        }
        if (code && c >= 32) {
            w[o++] = (wchar_t)c;
            i += 6;
        } else {
            w[o++] = w[i];
        }
    }
    w[o] = 0;
    *len = o;
    return w;
}

// A %% code at s (past the %%): the character it makes (0: none), how many of s it takes in *used, and what it
// switches (1 underline, 2 overline, 4 strike-through)
static uint32_t percent_code(const wchar_t *s, size_t n, size_t *used, uint8_t *toggle)
{
    *used = 0, *toggle = 0;
    if (!n)
        return 0;
    *used = 1;
    switch (*s) {
    case L'd': case L'D': return 0xb0;
    case L'p': case L'P': return 0xb1;
    case L'c': case L'C': return 0x2300; // (diameter)
    case L'%': return L'%';
    case L'u': case L'U': *toggle = 1; return 0;
    case L'o': case L'O': *toggle = 2; return 0;
    case L'k': case L'K': *toggle = 4; return 0;
    }
    uint32_t c = 0;
    size_t k = 0;
    for (; k < 3 && k < n && s[k] >= L'0' && s[k] <= L'9'; k++)
        c = c * 10 + (uint32_t)(s[k] - L'0');
    *used = k;
    return c >= 32 ? c : 0;
}

static void add(Dxf *d, Letters *t, const Letter *like, uint32_t ch, int kind)
{
    if (t->n >= MAX_LETTERS)
        return;
    if (!model_room((void **)&t->l, &t->cap, t->n + 1, sizeof(Letter))) {
        dxf_no_memory(d);
        return;
    }
    t->l[t->n] = *like;
    t->l[t->n].ch = ch;
    t->l[t->n++].kind = (uint8_t)kind;
}

static int font_of(Dxf *d, int style)
{
    if (style < 0 || (size_t)style >= d->nstyles)
        return glyphs_font(&d->glyphs, L"Arial", false, false);
    DxfStyle *s = &d->styles[style];
    if (!s->made)
        s->made = glyphs_font(&d->glyphs, s->font[0] ? s->font : L"Arial", s->bold, s->italic) + 1;
    return s->made - 1;
}

static int style_of(const Dxf *d, const DxfEntity *e)
{
    const DxfTag *t = dxf_find(e, 7);
    uint32_t i = t ? names_find(&d->style_names, t->s, t->n) : names_find(&d->style_names, "Standard", 8);
    return i == NAME_NONE ? -1 : (int)i;
}

// ---------------------------------------------------------------------------
// Drawing

static double advance(Dxf *d, const Letter *l)
{
    const Glyph *g = l->kind == LETTER ? glyphs_get(&d->glyphs, l->font, l->ch) : NULL;
    return g ? (double)g->advance * l->height * l->width * l->tracking : 0;
}

// Places letters from i to end along x from 0; how far they go
static double set_line(Dxf *d, Letter *l, size_t i, size_t end)
{
    double x = 0, mark = 0, widest = 0;
    for (; i < end; i++) {
        if (l[i].kind == MARK)
            mark = widest = x;
        else if (l[i].kind == BACK)
            widest = x, x = mark;
        else if (l[i].kind == FORWARD)
            x = RT_MAX(x, widest);
        l[i].x = (float)x;
        x += advance(d, &l[i]);
    }
    return x;
}

static void draw_letters(Dxf *d, const Xform *at, const Letter *l, size_t n, double x0, double y0)
{
    uint32_t *made = NULL;
    size_t cap = 0;
    for (size_t i = 0; i < n && !d->m->failed; i++, l++) {
        if (l->kind != LETTER)
            continue;
        const Glyph *g = glyphs_get(&d->glyphs, l->font, l->ch);
        if (!g)
            continue;
        double h = l->height, w = h * l->width, x = x0 + l->x, y = y0 + l->up;
        if (g->nt) {
            if (!model_room((void **)&made, &cap, g->nv, sizeof(made[0]))) {
                dxf_no_memory(d);
                break;
            }
            for (uint32_t k = 0; k < g->nv; k++) {
                const float *p = d->glyphs.v[g->v + k];
                made[k] = model_vertex_unlit(d->m, xform_point(at, v3(x + p[0] * w + p[1] * h * l->oblique, y + p[1] * h, 0)), l->rgba);
            }
            for (uint32_t k = 0; k < g->nt; k++) {
                const uint32_t *t = d->glyphs.t[g->t + k];
                model_triangle(d->m, made[t[0]], made[t[1]], made[t[2]]);
            }
        }
        for (int line = 0; line < 3; line++) {
            static const double level[3] = { -0.22, 1.2, 0.46 };
            if (!(l->lines >> line & 1))
                continue;
            double a = y + level[line] * h, b = a + 0.07 * h, e = x + g->advance * w * l->tracking;
            double q[4][2] = { { x, a }, { e, a }, { e, b }, { x, b } };
            dxf_fill(d, at, (const double(*)[2])q, 4, 0, l->rgba);
        }
    }
    rt_free(made);
}

// The smallest angle's tangent that's still a slant: text can't lie down
static float slant(double angle)
{
    angle = RT_CLAMP(angle, -1.4, 1.4);
    return (float)(rt_sin(angle) / rt_cos(angle));
}

void dxf_text(Dxf *d, const DxfEntity *e, const DxfPlace *at, uint32_t rgba)
{
    const DxfTag *t = dxf_find(e, 1);
    double h = dxf_number(e, 40, 0);
    if (!t || !t->n || !(h > 0))
        return;
    size_t n;
    wchar_t *w = to_wide(d, t->s, t->n, &n);
    Letters text;
    memset(&text, 0, sizeof(text));
    Letter like;
    memset(&like, 0, sizeof(like));
    like.font = font_of(d, style_of(d, e));
    like.height = (float)h;
    like.width = (float)RT_CLAMP(dxf_number(e, 41, 1), 0.01, 100);
    like.oblique = slant(dxf_number(e, 51, 0) * RT_PI / 180);
    like.tracking = 1;
    like.rgba = rgba;
    for (size_t i = 0; w && i < n; i++) {
        if (w[i] == L'%' && i + 2 < n && w[i + 1] == L'%') {
            size_t used;
            uint8_t toggle;
            uint32_t c = percent_code(w + i + 2, n - i - 2, &used, &toggle);
            if (used) {
                like.lines ^= toggle;
                if (c)
                    add(d, &text, &like, c, LETTER);
                i += 1 + used;
                continue;
            }
        }
        if (w[i] >= 32)
            add(d, &text, &like, w[i], LETTER);
    }
    rt_free(w);

    double len = set_line(d, text.l, 0, text.n), a = dxf_number(e, 50, 0) * RT_PI / 180;
    int64_t across = dxf_int(e, 72, 0), up = dxf_int(e, e->name_len == 6 ? 74 : 73, 0);
    V3 p = dxf_point(e, 10, v3(0, 0, 0)), q = dxf_point(e, 11, p);
    double x = 0, y = 0, sx = 1, sy = 1;
    if ((across == 3 || across == 5) && v3_dist(p, q) > 0 && len > 0) { // from one point to the other
        a = rt_atan2(q.y - p.y, q.x - p.x);
        sx = v3_dist(p, q) / len;
        if (across == 3)
            sy = sx;
    } else if (across || up) {
        p = q;
        x = across == 1 || across == 4 ? -len / 2 : across == 2 ? -len : 0;
        y = up == 3 ? -h : up == 2 || across == 4 ? -h / 2 : up == 1 ? h * 0.3 : 0;
    }
    int64_t turned = dxf_int(e, 71, 0);
    if (turned & 2)
        sx = -sx;
    if (turned & 4)
        sy = -sy;
    Xform own = dxf_plane(e), line = xform_identity();
    line.x = v3(rt_cos(a) * sx, rt_sin(a) * sx, 0), line.y = v3(-rt_sin(a) * sy, rt_cos(a) * sy, 0);
    line.o = p;
    Xform m = xform_mul(&own, &line);
    m = xform_mul(&at->at, &m);
    draw_letters(d, &m, text.l, text.n, x, y);
    rt_free(text.l);
}

// ---------------------------------------------------------------------------
// Formatted text

// A number at s, past it
static double number(const wchar_t **s, const wchar_t *end)
{
    char t[40];
    size_t n = 0;
    while (*s < end && n < sizeof(t) && ((**s >= L'0' && **s <= L'9') || **s == L'.' || **s == L'-' || **s == L'+'))
        t[n++] = (char)*(*s)++;
    const char *p = t;
    double v = 0;
    text_double(&p, t + n, &v);
    return v;
}

static const wchar_t *to_semicolon(const wchar_t *s, const wchar_t *end)
{
    while (s < end && *s != L';')
        s++;
    return s;
}

static int face_font(Dxf *d, const wchar_t *s, const wchar_t *end)
{
    wchar_t face[64];
    size_t n = 0;
    bool bold = false, italic = false;
    for (; s < end && *s != L'|'; s++)
        if (n < ARRAY_COUNT(face) - 1)
            face[n++] = *s;
    face[n] = 0;
    for (; s + 1 < end; s++)
        if (*s == L'|') {
            bold |= s[1] == L'b' && s + 2 < end && s[2] == L'1';
            italic |= s[1] == L'i' && s + 2 < end && s[2] == L'1';
        }
    if (d->face_made && !lstrcmpW(d->face, face) && d->face_bold == bold && d->face_italic == italic)
        return d->face_made - 1;
    lstrcpynW(d->face, face, ARRAY_COUNT(d->face));
    d->face_bold = bold, d->face_italic = italic;
    d->face_made = glyphs_font(&d->glyphs, face, bold, italic) + 1;
    return d->face_made - 1;
}

// A stack, "a/b", "a#b" or "a^b": one part over the other
static void stack(Dxf *d, Letters *t, const Letter *like, const wchar_t *s, const wchar_t *end)
{
    const wchar_t *mid = s;
    while (mid < end && *mid != L'/' && *mid != L'#' && *mid != L'^')
        mid += *mid == L'\\' && mid + 1 < end ? 2 : 1;
    if (mid > end)
        mid = end;
    Letter small = *like;
    small.height *= (float)STACKED;
    add(d, t, like, 0, MARK);
    for (int part = 0; part < 2; part++) {
        const wchar_t *p = part ? mid + 1 : s, *e = part ? end : mid;
        small.up = like->up + like->height * (part ? -0.28f : 0.62f);
        small.lines = (uint8_t)(like->lines | (!part && mid < end && *mid != L'^')); // (the fraction's bar)
        if (part)
            add(d, t, like, 0, BACK);
        for (; p < e; p++) {
            if (*p == L'\\' && p + 1 < e)
                p++;
            if (*p >= 32)
                add(d, t, &small, *p, LETTER);
        }
    }
    add(d, t, like, 0, FORWARD);
}

static void parse(Dxf *d, Letters *t, const wchar_t *s, const wchar_t *end, Letter now, uint32_t by_layer)
{
    Letter kept[32]; // what { } brings back
    int deep = 0;
    double base = now.height;
    for (; s < end && !d->m->failed; s++) {
        wchar_t c = *s;
        if (c == L'{') {
            if (deep < 32)
                kept[deep] = now;
            deep++;
        } else if (c == L'}') {
            if (deep > 0 && --deep < 32) {
                char align = now.align;
                now = kept[deep];
                now.align = align;
            }
        } else if (c == L'^' && s + 1 < end) { // a control character
            s++;
            if (*s == L'I')
                for (int i = 0; i < 4; i++)
                    add(d, t, &now, L' ', LETTER);
            else if (*s == L'J')
                add(d, t, &now, 0, NEW_LINE);
            else if (*s == L' ')
                add(d, t, &now, L'^', LETTER);
        } else if (c == L'%' && s + 2 < end && s[1] == L'%') {
            size_t used;
            uint8_t toggle;
            uint32_t ch = percent_code(s + 2, (size_t)(end - s - 2), &used, &toggle);
            now.lines ^= toggle;
            if (ch)
                add(d, t, &now, ch, LETTER);
            else if (!used)
                add(d, t, &now, L'%', LETTER), used = 0, s--;
            s += 1 + used;
        } else if (c == L'\t') {
            for (int i = 0; i < 4; i++)
                add(d, t, &now, L' ', LETTER);
        } else if (c != L'\\' || s + 1 >= end) {
            if (c >= 32)
                add(d, t, &now, c, LETTER);
        } else {
            c = *++s;
            const wchar_t *a = s + 1, *stop;
            switch (c) {
            case L'P': case L'X': case L'N':
                add(d, t, &now, 0, NEW_LINE);
                break;
            case L'~':
                add(d, t, &now, 0xa0, LETTER);
                break;
            case L'L': now.lines |= 1; break;
            case L'l': now.lines &= (uint8_t)~1; break;
            case L'O': now.lines |= 2; break;
            case L'o': now.lines &= (uint8_t)~2; break;
            case L'K': now.lines |= 4; break;
            case L'k': now.lines &= (uint8_t)~4; break;
            case L'H': case L'W': case L'Q': case L'T': case L'C': case L'c': case L'A': {
                stop = to_semicolon(a, end);
                double v = number(&a, stop);
                if (c == L'H' && v > 0)
                    now.height = (float)(a < stop && (*a == L'x' || *a == L'X') ? now.height * v : v);
                else if (c == L'W' && v > 0)
                    now.width = (float)RT_CLAMP(v, 0.01, 100);
                else if (c == L'Q')
                    now.oblique = slant(v * RT_PI / 180);
                else if (c == L'T' && v > 0)
                    now.tracking = (float)RT_CLAMP(v, 0.1, 10);
                else if (c == L'C')
                    now.rgba = v >= 1 && v < 256 ? dxf_indexed((int)v) : by_layer;
                else if (c == L'c' && v >= 0 && v < 16777216) // (blue on top, here)
                    now.rgba = dxf_true_color(((uint32_t)v & 255) << 16 | ((uint32_t)v & 0xff00) | (uint32_t)v >> 16);
                now.height = RT_CLAMP(now.height, (float)(base * 1e-3), (float)(base * 1e3));
                s = stop;
                break;
            }
            case L'f': case L'F':
                stop = to_semicolon(a, end);
                now.font = face_font(d, a, stop);
                s = stop;
                break;
            case L'p': // a paragraph's shape: only how it's aligned (qc) matters here
                stop = to_semicolon(a, end);
                for (; a + 1 < stop; a++)
                    if (*a == L'q')
                        now.align = a[1] == L'c' ? 'c' : a[1] == L'r' ? 'r' : a[1] == L'l' ? 'l' : 0;
                s = stop;
                break;
            case L'S':
                stop = a;
                while (stop < end && *stop != L';')
                    stop += *stop == L'\\' && stop + 1 < end ? 2 : 1;
                stack(d, t, &now, a, RT_MIN(stop, end));
                s = stop;
                break;
            default: // \\, \{, \}: themselves
                if (c >= 32)
                    add(d, t, &now, c, LETTER);
                break;
            }
            if (s >= end)
                break;
        }
    }
}

void dxf_formatted(Dxf *d, const Xform *at, const char *s, size_t n, int style, double height, double width, int attach,
                   double spacing, uint32_t rgba, uint32_t by_layer)
{
    size_t len;
    wchar_t *w = to_wide(d, s, n, &len);
    Letters t;
    memset(&t, 0, sizeof(t));
    Letter like;
    memset(&like, 0, sizeof(like));
    like.font = font_of(d, style);
    like.height = (float)height;
    like.width = style >= 0 ? (float)RT_CLAMP(d->styles[style].width, 0.01, 100) : 1;
    like.oblique = style >= 0 ? slant(d->styles[style].oblique) : 0;
    like.tracking = 1;
    like.rgba = rgba;
    if (w)
        parse(d, &t, w, w + len, like, by_layer);
    rt_free(w);

    // Into lines: where it says, and where they'd be wider than `width`, at the last space
    typedef struct Line { size_t from, to; double len, height; } Line;
    Line *lines = NULL;
    size_t nlines = 0, cap = 0;
    for (size_t i = 0; i <= t.n && !d->m->failed && (t.n || !i);) {
        size_t end = i, space = 0;
        double x = 0, tallest = 0;
        bool stacked = false;
        for (; end < t.n && t.l[end].kind != NEW_LINE; end++) {
            const Letter *l = &t.l[end];
            stacked |= l->kind == MARK;
            stacked &= l->kind != FORWARD;
            if (l->kind != LETTER || stacked)
                continue;
            x += advance(d, l);
            if (l->ch == L' ')
                space = end;
            else if (width > 0 && x > width * 1.0001 && space > i)
                break;
        }
        bool wrapped = end < t.n && t.l[end].kind != NEW_LINE;
        Line one = { i, wrapped ? space : end, 0, 0 };
        for (size_t k = one.from; k < one.to; k++)
            tallest = RT_MAX(tallest, (double)t.l[k].height);
        one.height = tallest > 0 ? tallest : height;
        one.len = set_line(d, t.l, one.from, one.to);
        if (!model_room((void **)&lines, &cap, nlines + 1, sizeof(Line))) {
            dxf_no_memory(d);
            break;
        }
        lines[nlines++] = one;
        i = (wrapped ? space : end) + 1;
    }
    double gap = 5.0 / 3 * RT_CLAMP(spacing, 0.1, 10), tall = 0, widest = 0;
    for (size_t i = 0; i < nlines; i++) {
        tall += i ? gap * lines[i].height : lines[i].height;
        widest = RT_MAX(widest, lines[i].len);
    }
    attach = RT_CLAMP(attach, 1, 9) - 1;
    double y = attach / 3 == 0 ? 0 : attach / 3 == 1 ? tall / 2 : tall;
    for (size_t i = 0; i < nlines; i++) {
        y -= i ? gap * lines[i].height : lines[i].height;
        const Line *l = &lines[i];
        char align = l->to > l->from ? t.l[l->from].align : 0;
        int side = attach % 3;
        double box = width > 0 ? width : widest, left = side == 1 ? -box / 2 : side == 2 ? -box : 0, x;
        int how = align == 'l' ? 0 : align == 'c' ? 1 : align == 'r' ? 2 : side;
        x = left + (how == 1 ? (box - l->len) / 2 : how == 2 ? box - l->len : 0);
        draw_letters(d, at, t.l + l->from, l->to - l->from, x, y);
    }
    rt_free(lines);
    rt_free(t.l);
}

void dxf_mtext(Dxf *d, const DxfEntity *e, const DxfPlace *at, uint32_t rgba)
{
    double h = dxf_number(e, 40, 0);
    size_t n = 0;
    for (const DxfTag *t = e->t; t < e->end; t++)
        if (t->code == 1 || t->code == 3)
            n += t->n;
    char *s = n ? rt_alloc(n + 1) : NULL; // (its pieces, in order: 3, 3... and 1 the last)
    if (!s || !(h > 0)) {
        rt_free(s);
        return;
    }
    n = 0;
    for (const DxfTag *t = e->t; t < e->end; t++)
        if (t->code == 1 || t->code == 3) {
            memcpy(s + n, t->s, t->n);
            n += t->n;
        }
    // Its own plane: the normal, and along the text (11, in the world), or an angle in the plane
    Xform own = dxf_plane(e), m = own;
    const DxfTag *along = NULL, *angle = NULL;
    for (const DxfTag *t = e->t; t < e->end; t++) { // (the last of the two given counts)
        if (t->code == 11)
            along = t, angle = NULL;
        else if (t->code == 50)
            angle = t, along = NULL;
    }
    if (along) {
        V3 x = dxf_point(e, 11, v3(1, 0, 0));
        m.x = v3_unit_or(v3_mad(x, own.z, -v3_dot(x, own.z)), own.x);
        m.y = v3_cross(m.z, m.x);
    } else if (angle) {
        double a = angle->d * RT_PI / 180; // (radians in some files, but the reference says degrees for DXF's 50)
        m.x = v3_add(v3_scale(own.x, rt_cos(a)), v3_scale(own.y, rt_sin(a)));
        m.y = v3_cross(m.z, m.x);
    }
    m.o = dxf_point(e, 10, v3(0, 0, 0));
    m = xform_mul(&at->at, &m);
    dxf_formatted(d, &m, s, n, style_of(d, e), h, dxf_number(e, 41, 0), (int)RT_CLAMP(dxf_int(e, 71, 1), 1, 9),
                  dxf_number(e, 44, 1), rgba, rgba);
    rt_free(s);
}
