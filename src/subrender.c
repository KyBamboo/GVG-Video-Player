// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// subrender.c - lays out and rasterises subtitle events. See subrender.h.
//
// An event's ASS text is read into characters, each with a style: the event
// style's, changed by override tags as they come (\b \i \u \s \fn \fs \fscx
// \fscy \fsp \c \1c-\4c \alpha \1a-\4a \bord \xbord \ybord \shad \xshad
// \yshad \be \blur \r), and the event's own (\an \a \pos \move \fad \fade
// \q). \N breaks a line, \n too where wrapping is off (else it is a space),
// \h is a space that doesn't break. Not done: \t, \k, \fr*, \fa*, \org,
// \clip, \p drawings (their text is left out).
//
// Lines wrap at spaces to the width between the margins: with WrapStyle 0
// and 3 as evenly as the same number of lines allows, 1 where they fill, 2
// not at all. Sizes as VSFilter: the font size is the font's cell height; a
// script's pixels scale by the picture's size over PlayResX/Y; borders and
// shadows too with ScaledBorderAndShadow, else by the picture's own pixels.
//
// Raster: the text of each paint (its colours, border, shadow and blur) is
// drawn white on black into a DIB with GDI (antialiased, not ClearType); the
// green channel is its coverage. The border is that grown by its width: a
// Euclidean distance transform (Felzenszwalb and Huttenlocher's) from the
// covered pixels, antialiased over a pixel; BorderStyle 3 puts a box behind
// each line instead. \be blurs the border (or the text without one) with
// [1 2 1] passes, \blur with three box blurs of the Gaussian's width.
// Shadows (the border's shape, moved) go under every border, borders under
// all text, as libass draws them.
#include "subrender.h"

#define MAX_CACHE 64
#define MAX_FONTS 24
#define MAX_CANVAS 4096
#define MAX_AREA (8u << 20) // pixels of one event's bitmap
#define MAX_CHARS 4096
#define MAX_PAINTS 256
#define MAX_LINES 256

typedef struct Paint { // what a character is drawn with
    wchar_t font[64];
    float size;       // script pixels
    int weight;
    bool italic, underline, strike;
    float scale_x, scale_y, spacing;
    uint32_t color[4]; // 0x00BBGGRR
    uint8_t alpha[4];  // ASS's: 0 opaque, 255 transparent
    float bord_x, bord_y, shad_x, shad_y, blur;
    int be, border_style;
} Paint;

typedef struct Line {
    int a, b;            // characters [a, b)
    float width;         // pixels, without trailing spaces
    float ascent, descent;
} Line;

typedef struct Entry {
    const SubEvent *ev;
    int key_w, key_h, key_fh;
    bool used;
    ImageSprite img;
    int img_w, img_h;
    float bx, by, bw, bh; // the text block in the bitmap
    // the event's own
    int align;
    bool has_pos, has_move;
    float pos[4];         // \pos x y, or \move x1 y1 x2 y2 (script pixels)
    int move_t[2];        // \move's times, ms; both 0: the whole event
    int fade;             // 0 none, 1 \fad, 2 \fade
    int fade_v[7];        // \fad: t1 t2; \fade: a1 a2 a3 t1 t2 t3 t4
} Entry;

typedef struct Font {
    wchar_t face[64];
    int height, width, weight;
    bool italic, underline, strike;
    HFONT font;
    int ascent, descent, ave; // its metrics
    uint32_t used;
} Font;

struct SubRender {
    HDC dc;
    Entry cache[MAX_CACHE];
    Font fonts[MAX_FONTS];
    uint32_t tick;
};

// ---------------------------------------------------------------------------
// Fonts

static int strcmp_simple(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

static bool wsame(const wchar_t *a, const wchar_t *b)
{
    while (*a && (*a | 32) == (*b | 32))
        a++, b++;
    return *a == *b;
}

static Font *get_font(SubRender *sr, const wchar_t *face, int height, int width, int weight, bool italic, bool underline,
                      bool strike)
{
    Font *slot = &sr->fonts[0];
    for (int i = 0; i < MAX_FONTS; i++) {
        Font *f = &sr->fonts[i];
        if (f->font && f->height == height && f->width == width && f->weight == weight && f->italic == italic &&
            f->underline == underline && f->strike == strike && wsame(f->face, face)) {
            f->used = ++sr->tick;
            return f;
        }
        if (!f->font || f->used < slot->used)
            slot = f;
    }
    if (slot->font)
        DeleteObject(slot->font);
    memset(slot, 0, sizeof(*slot));
    size_t n = RT_MIN(rt_wcslen(face), (size_t)63);
    memcpy(slot->face, face, n * sizeof(wchar_t));
    slot->height = height;
    slot->width = width;
    slot->weight = weight;
    slot->italic = italic;
    slot->underline = underline;
    slot->strike = strike;
    slot->font = CreateFontW(height, width, 0, 0, weight, italic, underline, strike, DEFAULT_CHARSET, OUT_TT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, slot->face);
    if (!slot->font)
        return NULL;
    HGDIOBJ old = SelectObject(sr->dc, slot->font);
    TEXTMETRICW tm;
    if (GetTextMetricsW(sr->dc, &tm)) {
        slot->ascent = tm.tmAscent;
        slot->descent = tm.tmDescent;
        slot->ave = tm.tmAveCharWidth;
    }
    SelectObject(sr->dc, old);
    slot->used = ++sr->tick;
    return slot;
}

// A paint's font at the picture's scale: the cell height in pixels, and its
// width stretched by \fscx over \fscy and the picture's shape.
static Font *paint_font(SubRender *sr, const Paint *p, float sx, float sy)
{
    int height = (int)(p->size * sy * p->scale_y / 100 + 0.5f);
    height = RT_CLAMP(height, 1, 2000);
    float stretch = p->scale_y > 0 ? p->scale_x * sx / (p->scale_y * sy) : 1;
    Font *f = get_font(sr, p->font, height, 0, p->weight, p->italic, p->underline, p->strike);
    if (!f || (stretch > 0.99f && stretch < 1.01f) || stretch <= 0)
        return f;
    int width = (int)((float)f->ave * stretch + 0.5f);
    Font *g = get_font(sr, p->font, height, RT_MAX(width, 1), p->weight, p->italic, p->underline, p->strike);
    return g ? g : f;
}

// ---------------------------------------------------------------------------
// Override tags

typedef struct Parsed {
    wchar_t ch[MAX_CHARS];
    uint16_t paint[MAX_CHARS];
    int n;
    Paint *paints;
    int npaints, cap;
    // the event's own
    int align, wrap;
    bool has_pos, has_move;
    float pos[4];
    int move_t[2];
    int fade, fade_v[7];
} Parsed;

static void paint_from_style(Paint *p, const SubStyle *st)
{
    memset(p, 0, sizeof(*p));
    memcpy(p->font, st->font, sizeof(p->font));
    p->size = st->size;
    p->weight = st->weight;
    p->italic = st->italic;
    p->underline = st->underline;
    p->strike = st->strike;
    p->scale_x = st->scale_x;
    p->scale_y = st->scale_y;
    p->spacing = st->spacing;
    for (int i = 0; i < 4; i++) {
        p->color[i] = st->color[i] & 0xffffff;
        p->alpha[i] = (uint8_t)(st->color[i] >> 24);
    }
    p->bord_x = p->bord_y = st->outline;
    p->shad_x = p->shad_y = st->shadow;
    p->border_style = st->border_style;
}

static int paint_index(Parsed *ps, const Paint *p)
{
    if (ps->npaints && !memcmp(&ps->paints[ps->npaints - 1], p, sizeof(*p)))
        return ps->npaints - 1;
    for (int i = 0; i < ps->npaints; i++)
        if (!memcmp(&ps->paints[i], p, sizeof(*p)))
            return i;
    if (ps->npaints == MAX_PAINTS) // more changes than that: the last one goes on
        return ps->npaints - 1;
    if (ps->npaints == ps->cap) {
        int cap = ps->cap ? ps->cap * 2 : 8;
        Paint *q = rt_realloc(ps->paints, (size_t)cap * sizeof(Paint));
        if (!q)
            return 0;
        ps->paints = q;
        ps->cap = cap;
    }
    ps->paints[ps->npaints] = *p;
    return ps->npaints++;
}

static double num(const wchar_t *s, int n)
{
    while (n > 0 && (*s == ' ' || *s == '\t'))
        s++, n--;
    bool neg = n && *s == '-';
    if (n && (*s == '-' || *s == '+'))
        s++, n--;
    double v = 0, scale = 0;
    for (; n > 0; s++, n--) {
        if (*s >= '0' && *s <= '9') {
            if (scale) {
                v += (*s - '0') * scale;
                scale /= 10;
            } else {
                v = v * 10 + (*s - '0');
            }
        } else if (*s == '.' && !scale) {
            scale = 0.1;
        } else {
            break;
        }
    }
    return neg ? -v : v;
}

// &HBBGGRR& or &HAA& (hex), as a number
static uint32_t hexval(const wchar_t *s, int n)
{
    uint32_t v = 0;
    while (n > 0 && (*s == '&' || *s == 'H' || *s == 'h' || *s == ' '))
        s++, n--;
    for (; n > 0; s++, n--) {
        wchar_t c = *s;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        v = v << 4 | (uint32_t)d;
    }
    return v;
}

// The numbers inside a tag's parentheses
static int args(const wchar_t *s, int n, double *out, int cap)
{
    int k = 0, a = 0;
    for (int i = 0; i <= n && k < cap; i++)
        if (i == n || s[i] == ',') {
            out[k++] = num(s + a, i - a);
            a = i + 1;
        }
    return k;
}

static bool tag_is(const wchar_t *s, int n, const char *name, int *len)
{
    int i = 0;
    for (; name[i]; i++)
        if (i >= n || s[i] != (wchar_t)name[i])
            return false;
    *len = i;
    return true;
}

static int ssa_alignment(int a)
{
    int h = (a & 3) ? (a & 3) : 2;
    return a & 4 ? 6 + h : a & 8 ? 3 + h : h;
}

// One override block's tags, s[0..n) without the braces.
static void parse_tags(Parsed *ps, Paint *cur, const SubScript *sc, const SubStyle *base, const wchar_t *s, int n,
                       int *drawing)
{
    static const char *names[] = { // longest first where one begins another
        "1c", "2c", "3c", "4c", "1a", "2a", "3a", "4a", "alpha", "an", "a", "bord", "xbord", "ybord", "blur", "be",
        "b", "clip", "iclip", "c", "fade", "fad", "fn", "fscx", "fscy", "fsp", "fs", "frx", "fry", "frz", "fr", "fax",
        "fay", "fe", "i", "kf", "ko", "k", "K", "move", "org", "pos", "pbo", "p", "q", "r", "shad", "xshad", "yshad",
        "s", "t", "u",
    };
    int i = 0;
    while (i < n) {
        if (s[i] != '\\') {
            i++;
            continue;
        }
        i++;
        int len = 0;
        const char *name = NULL;
        for (size_t k = 0; k < RT_COUNTOF(names) && !name; k++)
            if (tag_is(s + i, n - i, names[k], &len))
                name = names[k];
        if (!name) {
            while (i < n && s[i] != '\\')
                i++;
            continue;
        }
        i += len;
        const wchar_t *v = s + i;
        int vn = 0;
        bool paren = i < n && s[i] == '(';
        if (paren) { // to the matching parenthesis
            int depth = 0, j = i;
            for (; j < n; j++) {
                if (s[j] == '(')
                    depth++;
                else if (s[j] == ')' && !--depth)
                    break;
            }
            v = s + i + 1;
            vn = RT_MAX(j - i - 1, 0);
            i = RT_MIN(j + 1, n);
        } else {
            while (i + vn < n && s[i + vn] != '\\')
                vn++;
            i += vn;
        }
        double a[8];
        int na = paren ? args(v, vn, a, 8) : 0;
        double x = num(v, vn);
        bool empty = !vn;
#define NAME(str) (name[0] == str[0] && !strcmp_simple(name, str))
        if (NAME("b")) {
            cur->weight = empty ? base->weight : x == 0 ? 400 : x == 1 ? 700 : (int)x;
        } else if (NAME("i")) {
            cur->italic = empty ? base->italic : x != 0;
        } else if (NAME("u")) {
            cur->underline = empty ? base->underline : x != 0;
        } else if (NAME("s")) {
            cur->strike = empty ? base->strike : x != 0;
        } else if (NAME("fn")) {
            int m = RT_MIN(vn, 63);
            while (m && v[m - 1] == ' ')
                m--;
            if (m) {
                memcpy(cur->font, v, (size_t)m * sizeof(wchar_t));
                cur->font[m] = 0;
            } else {
                memcpy(cur->font, base->font, sizeof(cur->font));
            }
        } else if (NAME("fs")) {
            cur->size = empty || x <= 0 ? base->size : (float)x;
        } else if (NAME("fscx")) {
            cur->scale_x = empty ? base->scale_x : (float)RT_MAX(x, 0.0);
        } else if (NAME("fscy")) {
            cur->scale_y = empty ? base->scale_y : (float)RT_MAX(x, 0.0);
        } else if (NAME("fsp")) {
            cur->spacing = empty ? base->spacing : (float)x;
        } else if (NAME("c") || NAME("1c") || NAME("2c") || NAME("3c") || NAME("4c")) {
            int k = name[0] == 'c' ? 0 : name[0] - '1';
            cur->color[k] = empty ? base->color[k] & 0xffffff : hexval(v, vn) & 0xffffff;
        } else if (NAME("alpha")) {
            for (int k = 0; k < 4; k++)
                cur->alpha[k] = empty ? (uint8_t)(base->color[k] >> 24) : (uint8_t)hexval(v, vn);
        } else if (NAME("1a") || NAME("2a") || NAME("3a") || NAME("4a")) {
            int k = name[0] - '1';
            cur->alpha[k] = empty ? (uint8_t)(base->color[k] >> 24) : (uint8_t)hexval(v, vn);
        } else if (NAME("bord")) {
            cur->bord_x = cur->bord_y = empty ? base->outline : (float)RT_MAX(x, 0.0);
        } else if (NAME("xbord")) {
            cur->bord_x = empty ? base->outline : (float)RT_MAX(x, 0.0);
        } else if (NAME("ybord")) {
            cur->bord_y = empty ? base->outline : (float)RT_MAX(x, 0.0);
        } else if (NAME("shad")) {
            cur->shad_x = cur->shad_y = empty ? base->shadow : (float)x;
        } else if (NAME("xshad")) {
            cur->shad_x = empty ? base->shadow : (float)x;
        } else if (NAME("yshad")) {
            cur->shad_y = empty ? base->shadow : (float)x;
        } else if (NAME("be")) {
            cur->be = empty ? 0 : RT_CLAMP((int)(x + 0.5), 0, 20);
        } else if (NAME("blur")) {
            cur->blur = empty ? 0 : (float)RT_CLAMP(x, 0.0, 50.0);
        } else if (NAME("r")) {
            const SubStyle *st = base;
            for (int k = 0; vn && k < sc->nstyles; k++) {
                wchar_t w[64];
                int m = MultiByteToWideChar(CP_UTF8, 0, sc->styles[k].name, -1, w, 64);
                if (m > 0 && m - 1 == vn && !memcmp(w, v, (size_t)vn * sizeof(wchar_t)))
                    st = &sc->styles[k];
            }
            paint_from_style(cur, st);
        } else if (NAME("an")) {
            if (!ps->align && x >= 1 && x <= 9)
                ps->align = (int)x;
        } else if (NAME("a")) {
            if (!ps->align && x >= 1 && x <= 11)
                ps->align = ssa_alignment((int)x);
        } else if (NAME("q")) {
            ps->wrap = RT_CLAMP((int)x, 0, 3);
        } else if (NAME("pos")) {
            if (!ps->has_pos && !ps->has_move && na >= 2) {
                ps->has_pos = true;
                ps->pos[0] = (float)a[0];
                ps->pos[1] = (float)a[1];
            }
        } else if (NAME("move")) {
            if (!ps->has_pos && !ps->has_move && na >= 4) {
                ps->has_move = true;
                for (int k = 0; k < 4; k++)
                    ps->pos[k] = (float)a[k];
                ps->move_t[0] = na >= 6 ? (int)a[4] : 0;
                ps->move_t[1] = na >= 6 ? (int)a[5] : 0;
            }
        } else if (NAME("fad")) {
            if (!ps->fade && na >= 2) {
                ps->fade = 1;
                ps->fade_v[0] = (int)a[0];
                ps->fade_v[1] = (int)a[1];
            }
        } else if (NAME("fade")) {
            if (!ps->fade && na >= 7) {
                ps->fade = 2;
                for (int k = 0; k < 7; k++)
                    ps->fade_v[k] = (int)a[k];
            }
        } else if (NAME("p")) {
            *drawing = (int)x;
        }
        // \t, \k, \fr*, \fa*, \org, \clip, \fe, \pbo: not done
#undef NAME
    }
}

static void put_char(Parsed *ps, wchar_t c, int paint)
{
    if (ps->n < MAX_CHARS) {
        ps->ch[ps->n] = c;
        ps->paint[ps->n++] = (uint16_t)paint;
    }
}

static void parse_event(Parsed *ps, const SubScript *sc, const SubEvent *ev)
{
    const SubStyle *base = &sc->styles[RT_CLAMP(ev->style, 0, sc->nstyles - 1)];
    Paint cur;
    paint_from_style(&cur, base);
    ps->wrap = sc->wrap_style;
    int drawing = 0, paint = paint_index(ps, &cur);
    for (const wchar_t *t = ev->text; *t; t++) {
        if (*t == '{') {
            const wchar_t *e = t + 1;
            while (*e && *e != '}')
                e++;
            if (*e) {
                parse_tags(ps, &cur, sc, base, t + 1, (int)(e - t - 1), &drawing);
                paint = paint_index(ps, &cur);
                t = e;
                continue;
            }
        }
        if (drawing > 0) // a drawing's commands: not drawn
            continue;
        if (*t == '\\' && (t[1] == 'N' || t[1] == 'n' || t[1] == 'h')) {
            t++;
            if (*t == 'h')
                put_char(ps, 0xa0, paint);
            else
                put_char(ps, *t == 'N' || ps->wrap == 2 ? '\n' : ' ', paint);
            continue;
        }
        put_char(ps, *t == '\t' ? ' ' : *t, paint);
    }
    if (!ps->align)
        ps->align = base->align;
}

// ---------------------------------------------------------------------------
// Layout

typedef struct Layout {
    Line lines[MAX_LINES];
    int nlines;
    float width, height; // the block's
    float sx, sy, bscale;
} Layout;

static float run_width(SubRender *sr, const Parsed *ps, int a, int b, const Layout *lo)
{
    float w = 0;
    while (a < b) {
        int e = a;
        while (e < b && ps->paint[e] == ps->paint[a])
            e++;
        const Paint *p = &ps->paints[ps->paint[a]];
        Font *f = paint_font(sr, p, lo->sx, lo->sy);
        if (f) {
            HGDIOBJ old = SelectObject(sr->dc, f->font);
            SetTextCharacterExtra(sr->dc, (int)(p->spacing * lo->sx + (p->spacing < 0 ? -0.5f : 0.5f)));
            SIZE sz;
            if (GetTextExtentPoint32W(sr->dc, ps->ch + a, e - a, &sz))
                w += (float)sz.cx;
            SetTextCharacterExtra(sr->dc, 0);
            SelectObject(sr->dc, old);
        }
        a = e;
    }
    return w;
}

static void line_metrics(SubRender *sr, const Parsed *ps, Line *l, const Layout *lo, int paint_if_empty)
{
    l->ascent = l->descent = 0;
    int a = l->a, b = l->b;
    if (a == b) { // an empty line: its height is the font's
        const Paint *p = &ps->paints[paint_if_empty];
        Font *f = paint_font(sr, p, lo->sx, lo->sy);
        if (f) {
            l->ascent = (float)f->ascent;
            l->descent = (float)f->descent;
        }
        return;
    }
    for (int i = a; i < b; i++) {
        if (i > a && ps->paint[i] == ps->paint[i - 1])
            continue;
        Font *f = paint_font(sr, &ps->paints[ps->paint[i]], lo->sx, lo->sy);
        if (f) {
            l->ascent = RT_MAX(l->ascent, (float)f->ascent);
            l->descent = RT_MAX(l->descent, (float)f->descent);
        }
    }
}

// Words of [a, b): each ends after its spaces.
typedef struct Word {
    int a, b;
    float w, trail; // width, and of its trailing spaces
} Word;

// Greedy lines of words under max; how many.
static int greedy(const Word *w, int nw, float max, int *breaks)
{
    int lines = 1;
    float x = 0;
    for (int i = 0; i < nw; i++) {
        if (i && x + w[i].w - w[i].trail > max) {
            if (breaks && lines < MAX_LINES)
                breaks[lines - 1] = i;
            lines++;
            x = 0;
        }
        x += w[i].w;
    }
    return lines;
}

static void add_line(Layout *lo, int a, int b)
{
    if (lo->nlines < (int)RT_COUNTOF(lo->lines)) {
        lo->lines[lo->nlines].a = a;
        lo->lines[lo->nlines++].b = b;
    }
}

static void layout(SubRender *sr, const Parsed *ps, Layout *lo, float max_width)
{
    lo->nlines = 0;
    static Word words[MAX_CHARS];
    int start = 0;
    for (int i = 0; i <= ps->n; i++) {
        if (i < ps->n && ps->ch[i] != '\n')
            continue;
        // the hard line [start, i)
        int nw = 0;
        for (int a = start; a < i;) {
            int b = a;
            while (b < i && ps->ch[b] != ' ')
                b++;
            int c = b;
            while (c < i && ps->ch[c] == ' ')
                c++;
            words[nw].a = a;
            words[nw].b = c;
            words[nw].w = run_width(sr, ps, a, c, lo);
            words[nw].trail = c > b ? run_width(sr, ps, b, c, lo) : 0;
            nw++;
            a = c;
        }
        if (!nw) {
            add_line(lo, start, i);
        } else {
            int breaks[MAX_LINES];
            float limit = ps->wrap == 2 ? 1e9f : max_width;
            int k = greedy(words, nw, limit, NULL);
            if (k > 1 && (ps->wrap == 0 || ps->wrap == 3)) { // as even as k lines allow
                float lo_w = 0, hi_w = limit;
                for (int j = 0; j < nw; j++)
                    lo_w = RT_MAX(lo_w, words[j].w - words[j].trail);
                for (int it = 0; it < 24 && hi_w - lo_w > 0.5f; it++) {
                    float mid = (lo_w + hi_w) * 0.5f;
                    if (greedy(words, nw, mid, NULL) <= k)
                        hi_w = mid;
                    else
                        lo_w = mid;
                }
                limit = hi_w;
            }
            k = RT_MIN(greedy(words, nw, limit, breaks), MAX_LINES);
            int from = 0;
            for (int j = 0; j < k; j++) {
                int to = j + 1 < k ? breaks[j] : nw;
                add_line(lo, words[from].a, words[to - 1].b);
                from = to;
            }
        }
        start = i + 1;
    }
    lo->width = lo->height = 0;
    for (int j = 0; j < lo->nlines; j++) {
        Line *l = &lo->lines[j];
        int b = l->b;
        while (b > l->a && (ps->ch[b - 1] == ' '))
            b--;
        l->width = run_width(sr, ps, l->a, b, lo);
        int empty_paint = l->a < ps->n ? ps->paint[l->a] : ps->n ? ps->paint[ps->n - 1] : 0;
        line_metrics(sr, ps, l, lo, empty_paint);
        lo->width = RT_MAX(lo->width, l->width);
        lo->height += l->ascent + l->descent;
    }
}

// ---------------------------------------------------------------------------
// Raster

// Squared distances along one row or column: f in, d out (Felzenszwalb-Huttenlocher).
static void edt_1d(const float *f, float *d, int n, int *v, float *z)
{
    int k = 0;
    v[0] = 0;
    z[0] = -1e30f;
    z[1] = 1e30f;
    for (int q = 1; q < n; q++) {
        float s;
        for (;;) {
            int p = v[k];
            s = ((f[q] + (float)q * q) - (f[p] + (float)p * p)) / (float)(2 * q - 2 * p);
            if (s <= z[k] && k > 0)
                k--;
            else
                break;
        }
        if (s <= z[k]) { // k == 0
            v[0] = q;
            z[0] = -1e30f;
            z[1] = 1e30f;
            continue;
        }
        k++;
        v[k] = q;
        z[k] = s;
        z[k + 1] = 1e30f;
    }
    k = 0;
    for (int q = 0; q < n; q++) {
        while (z[k + 1] < (float)q)
            k++;
        float dq = (float)(q - v[k]);
        d[q] = dq * dq + f[v[k]];
    }
}

// The border: the coverage grown by r pixels.
static void grow(const uint8_t *g, uint8_t *o, int w, int h, float rx, float ry)
{
    float r = RT_MAX(rx, ry);
    int n = RT_MAX(w, h);
    float *dist = rt_alloc((size_t)w * h * sizeof(float));
    float *f = rt_alloc((size_t)n * sizeof(float)), *d = rt_alloc((size_t)n * sizeof(float));
    float *z = rt_alloc(((size_t)n + 1) * sizeof(float));
    int *v = rt_alloc((size_t)n * sizeof(int));
    if (!dist || !f || !d || !z || !v) {
        memcpy(o, g, (size_t)w * h);
        goto out;
    }
    float ax = rx > 0 ? r / rx : 1, ay = ry > 0 ? r / ry : 1; // an elliptical border: distances stretched
    for (int i = 0; i < w * h; i++)
        dist[i] = g[i] >= 128 ? 0 : 1e20f;
    for (int x = 0; x < w; x++) { // columns
        for (int y = 0; y < h; y++)
            f[y] = dist[y * w + x];
        edt_1d(f, d, h, v, z);
        for (int y = 0; y < h; y++)
            dist[y * w + x] = d[y] * ay * ay;
    }
    for (int y = 0; y < h; y++) { // rows
        float *row = dist + (size_t)y * w;
        for (int x = 0; x < w; x++)
            f[x] = row[x] / (ax * ax);
        edt_1d(f, d, w, v, z);
        for (int x = 0; x < w; x++)
            row[x] = d[x] * ax * ax;
    }
    for (int i = 0; i < w * h; i++) {
        float a = r + 0.5f - (float)rt_sqrt(dist[i]);
        int c = a >= 1 ? 255 : a <= 0 ? 0 : (int)(a * 255 + 0.5f);
        o[i] = (uint8_t)RT_MAX(c, (int)g[i]);
    }
out:
    rt_free(dist);
    rt_free(f);
    rt_free(d);
    rt_free(z);
    rt_free(v);
}

// \be: passes of [1 2 1] / 4 each way
static void blur_121(uint8_t *m, int w, int h, int passes)
{
    uint16_t *t = rt_alloc((size_t)RT_MAX(w, h) * sizeof(uint16_t));
    if (!t)
        return;
    for (int p = 0; p < passes; p++) {
        for (int y = 0; y < h; y++) {
            uint8_t *r = m + (size_t)y * w;
            for (int x = 0; x < w; x++)
                t[x] = (uint16_t)((x ? r[x - 1] : 0) + 2 * r[x] + (x + 1 < w ? r[x + 1] : 0));
            for (int x = 0; x < w; x++)
                r[x] = (uint8_t)((t[x] + 2) >> 2);
        }
        for (int x = 0; x < w; x++) {
            for (int y = 0; y < h; y++)
                t[y] = (uint16_t)((y ? m[(y - 1) * w + x] : 0) + 2 * m[y * w + x] + (y + 1 < h ? m[(y + 1) * w + x] : 0));
            for (int y = 0; y < h; y++)
                m[y * w + x] = (uint8_t)((t[y] + 2) >> 2);
        }
    }
    rt_free(t);
}

// One box blur of radius r along rows (step 1) or columns (step w)
static void box_pass(uint8_t *m, int count, int len, int stride, int step, int r, uint32_t *tmp)
{
    int div = 2 * r + 1;
    for (int c = 0; c < count; c++) {
        uint8_t *p = m + (size_t)c * stride;
        uint32_t sum = 0;
        for (int i = 0; i < len; i++)
            tmp[i] = p[(size_t)i * step];
        for (int i = -r; i <= r; i++)
            sum += i >= 0 && i < len ? tmp[i] : 0;
        for (int i = 0; i < len; i++) {
            p[(size_t)i * step] = (uint8_t)((sum + (uint32_t)div / 2) / (uint32_t)div);
            int out = i - r, in = i + r + 1;
            sum -= out >= 0 ? tmp[out] : 0;
            sum += in < len ? tmp[in] : 0;
        }
    }
}

// \blur: a Gaussian of that sigma, as three box blurs
static void blur_gauss(uint8_t *m, int w, int h, float sigma)
{
    if (sigma <= 0.01f)
        return;
    int r = (int)((rt_sqrt(4.0 * sigma * sigma + 1) - 1) / 2 + 0.5); // three boxes of 2r+1: variance 3 ((2r+1)^2 - 1) / 12
    if (r < 1) {
        blur_121(m, w, h, 1);
        return;
    }
    uint32_t *tmp = rt_alloc((size_t)RT_MAX(w, h) * sizeof(uint32_t));
    if (!tmp)
        return;
    for (int k = 0; k < 3; k++) {
        box_pass(m, h, w, w, 1, r, tmp);
        box_pass(m, w, h, 1, w, r, tmp);
    }
    rt_free(tmp);
}

// Paints coverage m (shifted by dx, dy) in colour c (0x00BBGGRR) with ASS alpha a over the canvas.
static void composite(uint32_t *canvas, int w, int h, const uint8_t *m, int dx, int dy, uint32_t c, uint8_t a)
{
    uint32_t opacity = 255u - a;
    if (!opacity)
        return;
    uint32_t r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255;
    for (int y = RT_MAX(0, dy); y < h && y - dy < h; y++) {
        const uint8_t *src = m + (size_t)(y - dy) * w;
        uint32_t *dst = canvas + (size_t)y * w;
        for (int x = RT_MAX(0, dx); x < w && x - dx < w; x++) {
            uint32_t cov = src[x - dx];
            if (!cov)
                continue;
            uint32_t sa = (cov * opacity + 127) / 255;
            uint32_t d = dst[x], inv = 255 - sa;
            uint32_t db = d & 255, dg = d >> 8 & 255, dr = d >> 16 & 255, da = d >> 24;
            db = (b * sa + db * inv + 127) / 255;
            dg = (g * sa + dg * inv + 127) / 255;
            dr = (r * sa + dr * inv + 127) / 255;
            da = sa + (da * inv + 127) / 255;
            dst[x] = db | dg << 8 | dr << 16 | da << 24;
        }
    }
}

// Paints are grouped by how they're drawn (everything but the font)
static bool same_look(const Paint *a, const Paint *b)
{
    return !memcmp(a->color, b->color, sizeof(a->color)) && !memcmp(a->alpha, b->alpha, sizeof(a->alpha))
        && a->bord_x == b->bord_x && a->bord_y == b->bord_y && a->shad_x == b->shad_x && a->shad_y == b->shad_y
        && a->blur == b->blur && a->be == b->be && a->border_style == b->border_style;
}

static void draw_text(SubRender *sr, const Parsed *ps, const Layout *lo, int align, float ox, float oy,
                      const int *group_of, int group)
{
    float y = oy;
    SetTextAlign(sr->dc, TA_BASELINE | TA_LEFT | TA_NOUPDATECP);
    for (int j = 0; j < lo->nlines; j++) {
        const Line *l = &lo->lines[j];
        int h = (align - 1) % 3; // 0 left, 1 centre, 2 right
        float x = ox + (h == 0 ? 0 : h == 1 ? (lo->width - l->width) * 0.5f : lo->width - l->width);
        float base = y + l->ascent;
        int b = l->b;
        while (b > l->a && ps->ch[b - 1] == ' ')
            b--;
        for (int a = l->a; a < b;) {
            int e = a;
            while (e < b && ps->paint[e] == ps->paint[a])
                e++;
            const Paint *p = &ps->paints[ps->paint[a]];
            float w = run_width(sr, ps, a, e, lo);
            if (group_of[ps->paint[a]] == group) {
                Font *f = paint_font(sr, p, lo->sx, lo->sy);
                if (f) {
                    HGDIOBJ old = SelectObject(sr->dc, f->font);
                    SetTextCharacterExtra(sr->dc, (int)(p->spacing * lo->sx + (p->spacing < 0 ? -0.5f : 0.5f)));
                    TextOutW(sr->dc, (int)(x + 0.5f), (int)(base + 0.5f), ps->ch + a, e - a);
                    SetTextCharacterExtra(sr->dc, 0);
                    SelectObject(sr->dc, old);
                }
            }
            x += w;
            a = e;
        }
        y += l->ascent + l->descent;
    }
}

static Parsed ps; // the render thread's alone; big

// Lays out and rasterises an event into e's bitmap.
static bool rasterise(SubRender *sr, Renderer *r, const SubScript *sc, Entry *e, float vw, float vh, int frame_h)
{
    ps.n = 0;
    ps.npaints = 0;
    ps.align = 0;
    ps.has_pos = ps.has_move = false;
    ps.fade = 0;
    ps.move_t[0] = ps.move_t[1] = 0;
    parse_event(&ps, sc, e->ev);
    e->align = ps.align;
    e->has_pos = ps.has_pos;
    e->has_move = ps.has_move;
    memcpy(e->pos, ps.pos, sizeof(e->pos));
    memcpy(e->move_t, ps.move_t, sizeof(e->move_t));
    e->fade = ps.fade;
    memcpy(e->fade_v, ps.fade_v, sizeof(e->fade_v));
    e->img_w = e->img_h = 0;
    if (!ps.n)
        return true; // nothing to draw (a drawing, or empty)

    static Layout lo;
    lo.sx = vw / (float)sc->play_x;
    lo.sy = vh / (float)sc->play_y;
    lo.bscale = sc->scaled_border || !frame_h ? lo.sy : vh / (float)frame_h;
    const SubStyle *st = &sc->styles[RT_CLAMP(e->ev->style, 0, sc->nstyles - 1)];
    float ml = (float)(e->ev->margin_l ? e->ev->margin_l : st->margin_l), mr = (float)(e->ev->margin_r ? e->ev->margin_r : st->margin_r);
    float max_width = RT_MAX(((float)sc->play_x - ml - mr) * lo.sx, 16.0f);
    layout(sr, &ps, &lo, max_width);
    if (lo.width <= 0 || lo.height <= 0)
        return true;

    // Groups of paints drawn alike; the padding the largest border, blur and shadow need
    int group_of[MAX_PAINTS], ngroups = 0, first_of[MAX_PAINTS];
    float pad = 2, sh_l = 0, sh_r = 0, sh_t = 0, sh_b = 0, italic = 0;
    for (int i = 0; i < ps.npaints; i++) {
        const Paint *p = &ps.paints[i];
        int g = 0;
        while (g < ngroups && !same_look(&ps.paints[first_of[g]], p))
            g++;
        if (g == ngroups)
            first_of[ngroups++] = i;
        group_of[i] = g;
        float b = RT_MAX(p->bord_x, p->bord_y) * lo.bscale;
        pad = RT_MAX(pad, b + 3 * p->blur * lo.bscale + (float)p->be + 3);
        float dx = p->shad_x * lo.bscale, dy = p->shad_y * lo.bscale;
        sh_l = RT_MAX(sh_l, -dx), sh_r = RT_MAX(sh_r, dx), sh_t = RT_MAX(sh_t, -dy), sh_b = RT_MAX(sh_b, dy);
        if (p->italic)
            italic = RT_MAX(italic, p->size * lo.sy * 0.25f);
    }
    float left = pad + sh_l + italic, top = pad + sh_t;
    int W = (int)(lo.width + left + pad + sh_r + italic + 1), H = (int)(lo.height + top + pad + sh_b + 1);
    if (W > MAX_CANVAS || H > MAX_CANVAS || W <= 0 || H <= 0 || (size_t)W * H > MAX_AREA)
        return true; // too big to draw: left out

    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    uint32_t *bits = NULL;
    HBITMAP bmp = CreateDIBSection(sr->dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    size_t area = (size_t)W * H;
    uint8_t *masks = rt_alloc(area * 2 * (size_t)ngroups); // per group: text, border
    uint32_t *canvas = rt_alloc(area * 4);
    bool ok = bmp && bits && masks && canvas;
    if (ok) {
        HGDIOBJ old = SelectObject(sr->dc, bmp);
        SetTextColor(sr->dc, RGB(255, 255, 255));
        SetBkMode(sr->dc, TRANSPARENT);
        for (int g = 0; g < ngroups; g++) {
            uint8_t *text = masks + area * 2 * g, *border = text + area;
            const Paint *p = &ps.paints[first_of[g]];
            memset(bits, 0, area * 4);
            draw_text(sr, &ps, &lo, e->align, left, top, group_of, g);
            GdiFlush();
            for (size_t i = 0; i < area; i++)
                text[i] = (uint8_t)(bits[i] >> 8);
            float bx = p->bord_x * lo.bscale, by = p->bord_y * lo.bscale;
            if (p->border_style == 3) { // a box behind each line
                memset(border, 0, area);
                float y = top;
                for (int j = 0; j < lo.nlines; j++) {
                    const Line *l = &lo.lines[j];
                    int hal = (e->align - 1) % 3;
                    float x = left + (hal == 0 ? 0 : hal == 1 ? (lo.width - l->width) * 0.5f : lo.width - l->width);
                    float lh = l->ascent + l->descent;
                    int x0 = (int)RT_MAX(x - bx, 0.0f), x1 = (int)RT_MIN(x + l->width + bx + 0.5f, (float)W);
                    int y0 = (int)RT_MAX(y - by, 0.0f), y1 = (int)RT_MIN(y + lh + by + 0.5f, (float)H);
                    if (l->width > 0)
                        for (int yy = y0; yy < y1; yy++)
                            memset(border + (size_t)yy * W + x0, 255, (size_t)RT_MAX(x1 - x0, 0));
                    y += lh;
                }
            } else if (bx > 0.05f || by > 0.05f) {
                grow(text, border, W, H, bx, by);
            } else {
                memset(border, 0, area);
            }
            bool has_border = p->border_style == 3 || bx > 0.05f || by > 0.05f;
            uint8_t *soft = has_border ? border : text; // what \be and \blur soften
            if (p->be)
                blur_121(soft, W, H, p->be);
            if (p->blur > 0)
                blur_gauss(soft, W, H, p->blur * lo.bscale);
        }
        SelectObject(sr->dc, old);
        memset(canvas, 0, area * 4);
        for (int pass = 0; pass < 3; pass++) // shadows, borders, text
            for (int g = 0; g < ngroups; g++) {
                const Paint *p = &ps.paints[first_of[g]];
                uint8_t *text = masks + area * 2 * g, *border = text + area;
                bool has_border = p->border_style == 3 || p->bord_x * lo.bscale > 0.05f || p->bord_y * lo.bscale > 0.05f;
                if (pass == 0) {
                    int dx = (int)(p->shad_x * lo.bscale + (p->shad_x < 0 ? -0.5f : 0.5f));
                    int dy = (int)(p->shad_y * lo.bscale + (p->shad_y < 0 ? -0.5f : 0.5f));
                    if (dx || dy)
                        composite(canvas, W, H, has_border ? border : text, dx, dy, p->color[3], p->alpha[3]);
                } else if (pass == 1) {
                    if (has_border)
                        composite(canvas, W, H, border, 0, 0, p->color[2], p->alpha[2]);
                } else {
                    composite(canvas, W, H, text, 0, 0, p->color[0], p->alpha[0]);
                }
            }
        ok = renderer_image_set(r, &e->img, canvas, (uint32_t)W, (uint32_t)H);
    }
    if (bmp)
        DeleteObject(bmp);
    rt_free(masks);
    rt_free(canvas);
    if (!ok)
        return false;
    e->img_w = W;
    e->img_h = H;
    e->bx = left;
    e->by = top;
    e->bw = lo.width;
    e->bh = lo.height;
    return true;
}

// ---------------------------------------------------------------------------
// Drawing

SubRender *subrender_create(void)
{
    SubRender *sr = rt_alloc(sizeof(*sr));
    if (sr && !(sr->dc = CreateCompatibleDC(NULL))) {
        rt_free(sr);
        return NULL;
    }
    return sr;
}

void subrender_reset(SubRender *sr)
{
    for (int i = 0; i < MAX_CACHE; i++) {
        image_sprite_free(&sr->cache[i].img);
        memset(&sr->cache[i], 0, sizeof(sr->cache[i]));
    }
}

void subrender_destroy(SubRender *sr)
{
    if (!sr)
        return;
    subrender_reset(sr);
    for (int i = 0; i < MAX_FONTS; i++)
        if (sr->fonts[i].font)
            DeleteObject(sr->fonts[i].font);
    DeleteDC(sr->dc);
    rt_free(sr);
    rt_free(ps.paints);
    memset(&ps, 0, sizeof(ps));
}

static Entry *entry_for(SubRender *sr, const SubEvent *ev, int kw, int kh, int kfh)
{
    Entry *free_slot = NULL;
    for (int i = 0; i < MAX_CACHE; i++) {
        Entry *e = &sr->cache[i];
        if (e->ev == ev && e->key_w == kw && e->key_h == kh && e->key_fh == kfh)
            return e;
        if (!e->ev && !free_slot)
            free_slot = e;
    }
    return free_slot;
}

typedef struct Placed {
    float x0, y0, x1, y1;
    int vgroup; // 0 bottom, 1 middle, 2 top
} Placed;

static float lerp(float a, float b, float t)
{
    return a + (b - a) * RT_CLAMP(t, 0.0f, 1.0f);
}

int subrender_draw(SubRender *sr, Renderer *r, Subs *s, int64_t pos, float vx, float vy, float vw, float vh, int frame_h,
                   float floor)
{
    if (!sr || !s || vw < 8 || vh < 8)
        return 0;
    const SubEvent *ev[64];
    int n = subs_active(s, pos, ev, 64);
    SubScript sc = *subs_script(s);
    if (sc.plain) // our own canvas follows the picture's shape
        sc.play_x = (int)(sc.play_y * vw / vh + 0.5f);
    int kw = (int)(vw + 0.5f), kh = (int)(vh + 0.5f);
    for (int i = 0; i < MAX_CACHE; i++)
        sr->cache[i].used = false;
    Placed placed[64];
    int nplaced = 0, drawn = 0;
    float sx = vw / (float)sc.play_x, sy = vh / (float)sc.play_y;
    for (int i = 0; i < n; i++) {
        if (ev[i]->image) { // a picture: from its canvas onto the picture's place
            const SubImage *im = ev[i]->image;
            Entry *e = entry_for(sr, ev[i], 0, 0, 0);
            if (!e || ev[i]->canvas_w <= 0 || ev[i]->canvas_h <= 0)
                continue;
            if (e->ev != ev[i]) {
                image_sprite_free(&e->img);
                memset(e, 0, sizeof(*e));
                e->ev = ev[i];
                if (renderer_image_set(r, &e->img, im->pixels, (uint32_t)im->w, (uint32_t)im->h))
                    e->img_w = im->w, e->img_h = im->h;
            }
            e->used = true;
            if (!e->img_w)
                continue;
            float px = vw / (float)ev[i]->canvas_w, py = vh / (float)ev[i]->canvas_h;
            float x = vx + (float)im->x * px, y = vy + (float)im->y * py, w = (float)im->w * px, h = (float)im->h * py;
            if (y + h > floor && im->y * 2 > ev[i]->canvas_h) // in the lower half: above the controls
                y = RT_MAX(floor - h, vy);
            renderer_draw_image(r, &e->img, x, y, w, h, NULL, 0, 1.0f);
            drawn++;
            continue;
        }
        Entry *e = entry_for(sr, ev[i], kw, kh, frame_h);
        if (!e)
            continue;
        if (e->ev != ev[i]) {
            image_sprite_free(&e->img);
            memset(e, 0, sizeof(*e));
            e->ev = ev[i];
            e->key_w = kw;
            e->key_h = kh;
            e->key_fh = frame_h;
            if (!rasterise(sr, r, &sc, e, vw, vh, frame_h)) {
                e->img_w = 0;
            }
        }
        e->used = true;
        if (!e->img_w)
            continue;

        // Where: the alignment point of the text block
        const SubStyle *st = &sc.styles[RT_CLAMP(ev[i]->style, 0, sc.nstyles - 1)];
        int al = RT_CLAMP(e->align, 1, 9), hal = (al - 1) % 3, val = (al - 1) / 3; // val: 0 bottom, 1 middle, 2 top
        float ax, ay;
        int64_t t_ms = (pos - ev[i]->start) / HNS_PER_MS, dur_ms = (ev[i]->end - ev[i]->start) / HNS_PER_MS;
        if (e->has_pos || e->has_move) {
            float px = e->pos[0], py = e->pos[1];
            if (e->has_move) {
                int t1 = e->move_t[0], t2 = e->move_t[1];
                if (!t1 && !t2)
                    t2 = (int)dur_ms;
                float k = t2 > t1 ? (float)(t_ms - t1) / (float)(t2 - t1) : 1;
                px = lerp(e->pos[0], e->pos[2], k);
                py = lerp(e->pos[1], e->pos[3], k);
            }
            ax = px * sx;
            ay = py * sy;
        } else {
            float ml = (float)(ev[i]->margin_l ? ev[i]->margin_l : st->margin_l) * sx;
            float mr = (float)(ev[i]->margin_r ? ev[i]->margin_r : st->margin_r) * sx;
            float mv = (float)(ev[i]->margin_v ? ev[i]->margin_v : st->margin_v) * sy;
            ax = hal == 0 ? ml : hal == 2 ? vw - mr : (ml + vw - mr) * 0.5f;
            ay = val == 0 ? vh - mv : val == 2 ? mv : vh * 0.5f;
        }
        float bx = ax - (hal == 0 ? 0 : hal == 1 ? e->bw * 0.5f : e->bw);
        float by = ay - (val == 0 ? e->bh : val == 1 ? e->bh * 0.5f : 0);
        if (!e->has_pos && !e->has_move && val == 0 && vy + by + e->bh > floor) // above the controls
            by = floor - vy - e->bh;
        // Events placed by alignment alone don't overlap: later ones move up (bottom) or down (top)
        if (!e->has_pos && !e->has_move && val != 1) {
            for (int moved = 1, guard = 0; moved && guard < 64; guard++) {
                moved = 0;
                for (int k = 0; k < nplaced; k++) {
                    const Placed *q = &placed[k];
                    if (q->vgroup != val || bx >= q->x1 || bx + e->bw <= q->x0 || by >= q->y1 || by + e->bh <= q->y0)
                        continue;
                    by = val == 0 ? q->y0 - e->bh : q->y1;
                    moved = 1;
                }
            }
            if (nplaced < 64)
                placed[nplaced++] = (Placed){ bx, by, bx + e->bw, by + e->bh, val };
        }
        // How faded
        float alpha = 1;
        if (e->fade == 1) {
            int t1 = e->fade_v[0], t2 = e->fade_v[1];
            if (t1 > 0 && t_ms < t1)
                alpha = (float)t_ms / (float)t1;
            if (t2 > 0 && t_ms > dur_ms - t2)
                alpha = RT_MIN(alpha, (float)(dur_ms - t_ms) / (float)t2);
        } else if (e->fade == 2) {
            const int *f = e->fade_v;
            float a = t_ms < f[3] ? (float)f[0] : t_ms < f[4] ? lerp((float)f[0], (float)f[1], (float)(t_ms - f[3]) / (float)RT_MAX(f[4] - f[3], 1))
                    : t_ms < f[5] ? (float)f[1] : t_ms < f[6] ? lerp((float)f[1], (float)f[2], (float)(t_ms - f[5]) / (float)RT_MAX(f[6] - f[5], 1))
                                  : (float)f[2];
            alpha = 1 - RT_CLAMP(a, 0.0f, 255.0f) / 255;
        }
        alpha = RT_CLAMP(alpha, 0.0f, 1.0f);
        if (alpha <= 0)
            continue;
        float x = (float)(int)(vx + bx - e->bx + (bx < 0 ? -0.5f : 0.5f)), y = (float)(int)(vy + by - e->by + 0.5f);
        renderer_draw_image(r, &e->img, x, y, (float)e->img_w, (float)e->img_h, NULL, 0, alpha);
        drawn++;
    }
    for (int i = 0; i < MAX_CACHE; i++) // what didn't show this frame
        if (sr->cache[i].ev && !sr->cache[i].used) {
            image_sprite_free(&sr->cache[i].img);
            memset(&sr->cache[i], 0, sizeof(sr->cache[i]));
        }
    return drawn;
}
