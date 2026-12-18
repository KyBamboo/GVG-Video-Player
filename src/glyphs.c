// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// glyphs.c - letters as triangles. See glyphs.h. GDI gives a letter's outline (GetGlyphOutline); its curves are taken
// as a few straight pieces each, and cdt.c fills it.
#include "glyphs.h"

#define EM 2048         // the size fonts are asked for at: most fonts' own units
#define CURVE_PIECES 5
#define MAX_OUTLINE 20000
#define MAX_GLYPHS 60000

static bool room(void **p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
        return true;
    size_t n = RT_MAX(*cap * 2, (size_t)64);
    n = RT_MAX(n, need);
    void *bigger = rt_realloc(*p, n * size);
    if (!bigger)
        return false;
    *p = bigger, *cap = n;
    return true;
}

static wchar_t lower(wchar_t c)
{
    return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c;
}

static bool same(const wchar_t *a, const wchar_t *b)
{
    while (*a && lower(*a) == lower(*b))
        a++, b++;
    return lower(*a) == lower(*b);
}

// Takes `word` off the end of s, if it's there
static bool take_off(wchar_t *s, const wchar_t *word)
{
    size_t n = rt_wcslen(s), k = rt_wcslen(word);
    if (n <= k || !same(s + n - k, word))
        return false;
    s[n - k] = 0;
    return true;
}

// The family of the font in a file, as Windows has it installed ("arialbd.ttf": "Arial", bold)
static bool family_of_file(const wchar_t *file, wchar_t face[LF_FACESIZE], bool *bold, bool *italic)
{
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &key))
        return false;
    bool found = false;
    for (DWORD i = 0; !found && i < 5000; i++) {
        wchar_t name[256], data[300];
        DWORD n = ARRAY_COUNT(name), size = sizeof(data) - sizeof(wchar_t), type;
        LONG r = RegEnumValueW(key, i, name, &n, NULL, &type, (BYTE *)data, &size);
        if (r == ERROR_NO_MORE_ITEMS)
            break;
        if (r || type != REG_SZ)
            continue;
        data[size / sizeof(wchar_t)] = 0;
        if (!same(data, file))
            continue;
        for (wchar_t *p = name; *p; p++) // "Arial Bold (TrueType)", "Cambria & Cambria Math (TrueType)"
            if (*p == L'(' || *p == L'&')
                *p = 0;
        while (take_off(name, L" "))
            ;
        *italic |= take_off(name, L" Italic");
        *bold |= take_off(name, L" Bold");
        if (rt_wcslen(name) < LF_FACESIZE) {
            lstrcpyW(face, name);
            found = true;
        }
    }
    RegCloseKey(key);
    return found;
}

static int CALLBACK any_font(const LOGFONTW *f, const TEXTMETRICW *m, DWORD type, LPARAM found)
{
    (void)f, (void)m;
    if (type & TRUETYPE_FONTTYPE)
        *(bool *)found = true;
    return !(type & TRUETYPE_FONTTYPE);
}

static bool installed(HDC dc, const wchar_t *face)
{
    LOGFONTW f;
    memset(&f, 0, sizeof(f));
    if (!*face || *face == L'@' || rt_wcslen(face) >= LF_FACESIZE)
        return false;
    lstrcpyW(f.lfFaceName, face);
    f.lfCharSet = DEFAULT_CHARSET;
    bool found = false;
    EnumFontFamiliesExW(dc, &f, any_font, (LPARAM)&found, 0);
    return found;
}

static const MAT2 as_is = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };

static double fixed(FIXED f)
{
    return f.value + f.fract / 65536.0;
}

int glyphs_font(Glyphs *s, const wchar_t *name, bool bold, bool italic)
{
    if (!s->dc)
        s->dc = CreateCompatibleDC(NULL);
    wchar_t face[LF_FACESIZE] = L"";
    size_t n = rt_wcslen(name);
    bool file = n > 4 && name[n - 4] == L'.';
    const wchar_t *base = rt_path_filename(name);
    if (!file && installed(s->dc, name))
        lstrcpyW(face, name);
    else if (!file || !family_of_file(base, face, &bold, &italic) || !installed(s->dc, face))
        lstrcpyW(face, L"Arial"); // (AutoCAD's own stroke fonts, among others)
    for (size_t i = 0; i < s->nfonts; i++)
        if (same(s->fonts[i].face, face) && s->fonts[i].bold == bold && s->fonts[i].italic == italic)
            return (int)i;
    if (s->nfonts >= 1000 || !room((void **)&s->fonts, &s->cfonts, s->nfonts + 1, sizeof(GlyphFont)))
        return 0;
    GlyphFont *f = &s->fonts[s->nfonts];
    lstrcpyW(f->face, face);
    f->bold = bold;
    f->italic = italic;
    f->handle = CreateFontW(-EM, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, italic, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS,
                            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    f->scale = 1.0 / (0.716 * EM);
    HGDIOBJ old = SelectObject(s->dc, f->handle);
    GLYPHMETRICS m;
    if (GetGlyphOutlineW(s->dc, L'H', GGO_METRICS, &m, 0, NULL, &as_is) != GDI_ERROR && m.gmptGlyphOrigin.y > EM / 10)
        f->scale = 1.0 / m.gmptGlyphOrigin.y;
    SelectObject(s->dc, old);
    return (int)s->nfonts++;
}

typedef struct Outline {
    double (*p)[2];
    uint32_t *start; // where each ring begins
    size_t n, nrings, cp, cstart;
} Outline;

static void add(Outline *o, double x, double y)
{
    if (o->n >= MAX_OUTLINE || !room((void **)&o->p, &o->cp, o->n + 1, sizeof(o->p[0])))
        return;
    o->p[o->n][0] = x, o->p[o->n][1] = y;
    o->n++;
}

// A letter's outline into rings of points
static void trace(Outline *o, const uint8_t *d, size_t size)
{
    size_t at = 0;
    while (size - at >= sizeof(TTPOLYGONHEADER)) {
        const TTPOLYGONHEADER *h = (const TTPOLYGONHEADER *)(d + at);
        size_t end = at + RT_MIN((size_t)h->cb, size - at), k = at + sizeof(*h);
        if (h->cb < sizeof(*h) || !room((void **)&o->start, &o->cstart, o->nrings + 2, sizeof(o->start[0])))
            return;
        o->start[o->nrings++] = (uint32_t)o->n;
        double x = fixed(h->pfxStart.x), y = fixed(h->pfxStart.y);
        add(o, x, y);
        while (end - k >= sizeof(TTPOLYCURVE)) {
            const TTPOLYCURVE *c = (const TTPOLYCURVE *)(d + k);
            size_t len = offsetof(TTPOLYCURVE, apfx) + c->cpfx * sizeof(POINTFX);
            if (len > end - k)
                break;
            const POINTFX *p = c->apfx;
            if (c->wType == TT_PRIM_LINE) {
                for (int i = 0; i < c->cpfx; i++)
                    add(o, x = fixed(p[i].x), y = fixed(p[i].y));
            } else if (c->wType == TT_PRIM_QSPLINE) { // (between two control points: a point halfway)
                for (int i = 0; i + 1 < c->cpfx; i++) {
                    double bx = fixed(p[i].x), by = fixed(p[i].y), ex = fixed(p[i + 1].x), ey = fixed(p[i + 1].y);
                    if (i + 2 < c->cpfx)
                        ex = (bx + ex) / 2, ey = (by + ey) / 2;
                    for (int j = 1; j <= CURVE_PIECES; j++) {
                        double t = (double)j / CURVE_PIECES, r = 1 - t;
                        add(o, r * r * x + 2 * r * t * bx + t * t * ex, r * r * y + 2 * r * t * by + t * t * ey);
                    }
                    x = ex, y = ey;
                }
            } else { // TT_PRIM_CSPLINE
                for (int i = 0; i + 2 < c->cpfx; i += 3) {
                    double q[6] = { fixed(p[i].x), fixed(p[i].y), fixed(p[i + 1].x), fixed(p[i + 1].y), fixed(p[i + 2].x),
                                    fixed(p[i + 2].y) };
                    for (int j = 1; j <= CURVE_PIECES + 2; j++) {
                        double t = (double)j / (CURVE_PIECES + 2), r = 1 - t;
                        double a = r * r * r, b = 3 * r * r * t, e = 3 * r * t * t, f = t * t * t;
                        add(o, a * x + b * q[0] + e * q[2] + f * q[4], a * y + b * q[1] + e * q[3] + f * q[5]);
                    }
                    x = q[4], y = q[5];
                }
            }
            k += len;
        }
        at = end;
    }
    o->start[o->nrings] = (uint32_t)o->n;
}

static bool has_glyph(HDC dc, const wchar_t *s, int n)
{
    WORD i[2] = { 0xffff, 0xffff };
    return GetGlyphIndicesW(dc, s, n, i, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR && i[0] != 0xffff;
}

static bool make(Glyphs *s, Glyph *g, int font, uint32_t ch)
{
    static const wchar_t *const others[] = { L"Arial", L"Segoe UI", L"Microsoft YaHei", L"Yu Gothic", L"Malgun Gothic",
                                             L"Segoe UI Symbol" };
    wchar_t c = (wchar_t)ch;
    HGDIOBJ old = SelectObject(s->dc, s->fonts[font].handle);
    for (int i = 0; i < (int)ARRAY_COUNT(others) && !has_glyph(s->dc, &c, 1); i++) {
        int f = glyphs_font(s, others[i], s->fonts[font].bold, s->fonts[font].italic);
        SelectObject(s->dc, s->fonts[f].handle);
        if (has_glyph(s->dc, &c, 1))
            font = f;
        else
            SelectObject(s->dc, s->fonts[font].handle);
    }
    double scale = s->fonts[font].scale;
    g->v = (uint32_t)s->nv, g->t = (uint32_t)s->nt;
    GLYPHMETRICS m;
    memset(&m, 0, sizeof(m));
    DWORD size = GetGlyphOutlineW(s->dc, c, GGO_NATIVE | GGO_UNHINTED, &m, 0, NULL, &as_is);
    bool ok = true;
    if (size != GDI_ERROR)
        g->advance = (float)(m.gmCellIncX * scale);
    uint8_t *d = size != GDI_ERROR && size ? rt_alloc(size) : NULL;
    if (d && GetGlyphOutlineW(s->dc, c, GGO_NATIVE | GGO_UNHINTED, &m, size, d, &as_is) != GDI_ERROR) {
        Outline o;
        memset(&o, 0, sizeof(o));
        trace(&o, d, size);
        uint32_t *ids = rt_alloc((o.n + 1) * sizeof(ids[0]));
        Cdt *q = &s->cdt;
        if (ids && o.n >= 3 && cdt_start(q, -EM, -EM, 2 * EM, 2 * EM) && cdt_points(q, (const double(*)[2])o.p, o.n, ids)) {
            for (size_t r = 0; r < o.nrings; r++)
                for (uint32_t a = o.start[r], e = o.start[r + 1], i = a; i < e; i++)
                    cdt_edge(q, ids[i], ids[i + 1 < e ? i + 1 : a], 1);
            cdt_classify(q);
            size_t tris = 0;
            for (size_t i = 0; !q->failed && i < q->nt; i++)
                tris += q->t[i].wind != 0;
            ok = room((void **)&s->v, &s->cv, s->nv + q->np, sizeof(s->v[0]))
              && room((void **)&s->t, &s->ct, s->nt + tris, sizeof(s->t[0]));
            if (ok && !q->failed) {
                for (size_t i = CDT_OUTER; i < q->np; i++) {
                    s->v[s->nv + i - CDT_OUTER][0] = (float)(q->at[i][0] * scale);
                    s->v[s->nv + i - CDT_OUTER][1] = (float)(q->at[i][1] * scale);
                }
                for (size_t i = 0; i < q->nt; i++)
                    if (q->t[i].wind) {
                        for (int k = 0; k < 3; k++)
                            s->t[s->nt][k] = q->t[i].v[k] - CDT_OUTER;
                        s->nt++;
                    }
                s->nv += q->np - CDT_OUTER;
            }
        }
        g->nv = (uint32_t)(s->nv - g->v), g->nt = (uint32_t)(s->nt - g->t);
        rt_free(ids);
        rt_free(o.p);
        rt_free(o.start);
    }
    rt_free(d);
    SelectObject(s->dc, old);
    return ok;
}

static size_t slot(const Glyph *g, size_t slots, uint32_t font, uint32_t key)
{
    size_t i = (key * 2654435761u ^ font * 40503u) & (slots - 1);
    while (g[i].ch && (g[i].ch != key || g[i].font != font))
        i = (i + 1) & (slots - 1);
    return i;
}

const Glyph *glyphs_get(Glyphs *s, int font, uint32_t ch)
{
    if (font < 0 || (size_t)font >= s->nfonts || !s->dc)
        return NULL;
    if (ch > 0xffff || (ch >= 0xd800 && ch < 0xe000))
        ch = 0x25a1; // (a letter outside the first plane: a box)
    if (s->count * 2 >= s->slots) {
        size_t slots = s->slots ? s->slots * 2 : 512;
        Glyph *g = slots <= MAX_GLYPHS * 4 ? rt_alloc(slots * sizeof(Glyph)) : NULL;
        if (!g)
            return NULL;
        for (size_t i = 0; i < s->slots; i++)
            if (s->g[i].ch)
                g[slot(g, slots, s->g[i].font, s->g[i].ch)] = s->g[i];
        rt_free(s->g);
        s->g = g;
        s->slots = slots;
    }
    Glyph *g = &s->g[slot(s->g, s->slots, (uint32_t)font, ch + 1)];
    if (!g->ch) {
        g->font = (uint32_t)font;
        g->ch = ch + 1;
        s->count++;
        if (!make(s, g, font, ch))
            return NULL;
    }
    return g;
}

void glyphs_free(Glyphs *s)
{
    for (size_t i = 0; i < s->nfonts; i++)
        if (s->fonts[i].handle)
            DeleteObject(s->fonts[i].handle);
    if (s->dc)
        DeleteDC(s->dc);
    rt_free(s->fonts);
    rt_free(s->g);
    rt_free(s->v);
    rt_free(s->t);
    cdt_free(&s->cdt);
    memset(s, 0, sizeof(*s));
}
