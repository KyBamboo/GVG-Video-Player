// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgface.c - @font-face rules (CSS Fonts 4). See svgface.h.
// Fonts are taken from the drawing itself (data: addresses) and from those installed (local()); none is ever fetched.
#include "svgface.h"
#include "svgembed.h"
#include "svgtext.h"

#define MAX_FACES 4096
#define MAX_DEPTH 8 // blocks in blocks

static SvgFace *faces; // the last rule's first
static int count;

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

// A value without its quotes (or entities that stand for them), and with what a backslash does done. How long it is
static size_t unquoted(SvgStr v, char *out, size_t cap)
{
    SvgStr t = { out, xml_plain(v.s, v.n, out, cap) };
    str_trim(&t.s, &t.n);
    if (t.n >= 2 && (t.s[0] == '"' || t.s[0] == '\'') && t.s[t.n - 1] == t.s[0])
        t.s++, t.n -= 2;
    size_t n = 0; // (in its own place)
    for (size_t i = 0; i < t.n; i++) {
        if (t.s[i] == '\\' && i + 1 < t.n)
            i++;
        if (t.s[i] != '\n' && t.s[i] != '\r')
            out[n++] = t.s[i];
    }
    out[n] = 0;
    return n;
}

static bool name_of(SvgStr v, wchar_t out[128])
{
    char t[512];
    return v.n < sizeof(t) && unquoted(v, t, sizeof(t)) && rt_utf8_to_wide(t, out, 128) > 0;
}

// Words of a value, one by one
static bool word(SvgStr v, size_t *i, SvgStr *w)
{
    while (*i < v.n && space(v.s[*i]))
        ++*i;
    w->s = v.s + *i;
    while (*i < v.n && !space(v.s[*i]))
        ++*i;
    w->n = (size_t)(v.s + *i - w->s);
    return w->n > 0;
}

// font-weight's and font-stretch's: one value or two, of which either may be the larger
static bool two(SvgStr v, int out[2], int (*of)(const char *, size_t))
{
    SvgStr w;
    size_t i = 0;
    int got[2], n = 0;
    while (n < 2 && word(v, &i, &w) && (got[n] = of(w.s, w.n)) > 0)
        n++;
    if (!n)
        return false;
    out[0] = n > 1 ? RT_MIN(got[0], got[1]) : got[0], out[1] = n > 1 ? RT_MAX(got[0], got[1]) : got[0];
    return true;
}

static int weight(const char *s, size_t n)
{
    double v;
    const char *p = s;
    return str_is(s, n, "normal") ? 400 : str_is(s, n, "bold") ? 700
           : svg_number(&p, s + n, &v) && v >= 1 && v <= 1000 ? (int)v : 0;
}

static int stretch(const char *s, size_t n)
{
    return svg_stretch(s, n, 0);
}

static void slant(SvgStr v, int out[2]) // italic, oblique, oblique 10deg, oblique 10deg 20deg
{
    SvgStr w;
    size_t i = 0;
    if (!word(v, &i, &w))
        return;
    bool slants = str_is(w.s, w.n, "italic") || str_is(w.s, w.n, "oblique");
    out[0] = out[1] = slants ? FACE_ITALIC : 0;
    for (int n = 0; slants && n < 2 && word(v, &i, &w); n++) {
        double d;
        const char *s = w.s;
        if (!svg_number(&s, w.s + w.n, &d) || d < -90 || d > 90)
            break;
        int a = (int)d, b = n ? out[0] : a;
        out[0] = RT_MIN(a, b), out[1] = RT_MAX(a, b);
    }
}

static float part(SvgStr v, float otherwise) // of 100%
{
    double p;
    const char *s = v.s;
    return svg_number(&s, v.s + v.n, &p) && s < v.s + v.n && *s == '%' && p >= 0 && p <= 1e4 ? (float)(p / 100) : otherwise;
}

// U+26, U+0-7F, U+4??, in a list; false: it's none of these, and the rule says nothing
static bool ranges(SvgFace *f, SvgStr v)
{
    int cap = 1;
    for (size_t i = 0; i < v.n; i++)
        cap += v.s[i] == ',';
    f->range = rt_alloc((size_t)cap * sizeof(*f->range));
    for (size_t i = 0; f->range && i < v.n;) {
        while (i < v.n && (space(v.s[i]) || v.s[i] == ','))
            i++;
        if (i == v.n)
            break;
        if (i + 2 >= v.n || (v.s[i] | 32) != 'u' || v.s[i + 1] != '+')
            return false;
        uint32_t end[2] = { 0, 0 };
        int digits = 0;
        for (i += 2; i < v.n && digits < 7; i++, digits++) {
            char c = v.s[i];
            int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (d < 0 && c != '?')
                break;
            end[0] = end[0] << 4 | (uint32_t)(d < 0 ? 0 : d), end[1] = end[1] << 4 | (uint32_t)(d < 0 ? 15 : d);
        }
        if (!digits)
            return false;
        if (i < v.n && v.s[i] == '-') {
            end[1] = 0;
            for (i++; i < v.n && !space(v.s[i]) && v.s[i] != ','; i++) {
                char c = v.s[i];
                int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
                if (d < 0)
                    return false;
                end[1] = RT_MIN(end[1] << 4 | (uint32_t)d, 0x10ffffu);
            }
        }
        if (f->ranges < cap && end[0] <= end[1])
            f->range[f->ranges][0] = end[0], f->range[f->ranges++][1] = end[1];
    }
    return f->ranges > 0;
}

static void let_go(SvgFace *f)
{
    rt_free(f->range);
    rt_free(f);
}

static void add(const char *s, size_t n)
{
    SvgFace *f = count < MAX_FACES ? rt_alloc(sizeof(*f)) : NULL;
    if (!f)
        return;
    f->weight[0] = f->weight[1] = 400, f->stretch[0] = f->stretch[1] = 5;
    f->any_weight = f->any_stretch = f->any_slant = true;
    f->size = 1, f->ascent = f->descent = -1;
    SvgDecl d;
    for (size_t i = 0; svg_decl_next(s, n, &i, &d);) {
        SvgStr v = { d.v, d.v_n };
        if (str_is(d.name, d.name_n, "font-family")) {
            name_of(v, f->family);
        } else if (str_is(d.name, d.name_n, "src")) {
            f->src = v;
        } else if (str_is(d.name, d.name_n, "font-weight")) {
            f->any_weight = !two(v, f->weight, weight);
        } else if (str_is(d.name, d.name_n, "font-stretch") || str_is(d.name, d.name_n, "font-width")) {
            f->any_stretch = !two(v, f->stretch, stretch) || str_is(v.s, v.n, "normal"); // (so browsers have it)
        } else if (str_is(d.name, d.name_n, "font-style")) {
            slant(v, f->slant);
            f->any_slant = str_is(v.s, v.n, "auto");
        } else if (str_is(d.name, d.name_n, "unicode-range")) {
            rt_free(f->range);
            f->range = NULL, f->ranges = 0;
            if (!ranges(f, v)) {
                rt_free(f->range);
                f->range = NULL, f->ranges = 0;
            }
        } else if (str_is(d.name, d.name_n, "size-adjust")) {
            f->size = part(v, f->size);
        } else if (str_is(d.name, d.name_n, "ascent-override")) {
            f->ascent = part(v, f->ascent);
        } else if (str_is(d.name, d.name_n, "descent-override")) {
            f->descent = part(v, f->descent);
        }
    }
    if (!f->family[0] || !f->src.n) {
        let_go(f);
        return;
    }
    f->next = faces, faces = f;
    count++;
}

static bool has(const char *s, size_t n, const char *what)
{
    for (; n; s++, n--)
        if (str_starts(s, n, what))
            return true;
    return false;
}

// Whether what's in a block counts: one for screens, of a layer, or if something's supported that mostly is
static bool holds(const char *s, size_t n)
{
    if (str_starts(s, n, "@media"))
        return !has(s, n, "not") && (has(s, n, "screen") || has(s, n, "all")); // (others are up to what it's shown on)
    return str_starts(s, n, "@supports") || str_starts(s, n, "@layer");
}

static void gather(const char *s, size_t n, int deep)
{
    for (size_t i = 0; i < n;) {
        while (i < n && (space(s[i]) || s[i] == '}' || s[i] == ';'))
            i++;
        size_t from = i;
        char quote = 0;
        for (; i < n && (quote || (s[i] != '{' && s[i] != ';')); i++)
            quote = quote ? (s[i] == quote ? 0 : quote) : s[i] == '"' || s[i] == '\'' ? s[i] : 0;
        if (i == n || s[i] == ';')
            continue;
        size_t open = i++;
        int blocks = 1;
        for (quote = 0; i < n && blocks; i++) {
            quote = quote ? (s[i] == quote ? 0 : quote) : s[i] == '"' || s[i] == '\'' ? s[i] : 0;
            blocks += quote ? 0 : s[i] == '{' ? 1 : s[i] == '}' ? -1 : 0;
        }
        size_t inside = i - open - 1 - (blocks ? 0 : 1);
        const char *name = s + from;
        size_t name_n = open - from;
        str_trim(&name, &name_n);
        if (str_is(name, name_n, "@font-face"))
            add(s + open + 1, inside);
        else if (name_n && *name == '@' && deep < MAX_DEPTH && holds(name, name_n))
            gather(s + open + 1, inside, deep + 1);
    }
}

void svgface_gather(const char *css, size_t n)
{
    gather(css, n, 0);
}

void svgface_end(void)
{
    while (faces) {
        SvgFace *f = faces;
        faces = f->next;
        let_go(f);
    }
    count = 0;
}

bool svgface_any(void)
{
    return faces != NULL;
}

bool svgface_for(const SvgFace *f, uint32_t character)
{
    for (int i = 0; i < f->ranges; i++)
        if (character >= f->range[i][0] && character <= f->range[i][1])
            return true;
    return !f->range;
}

// How far a face is from what's wanted, as CSS Fonts has it (5.2): how wide comes first, then how it slants, then how heavy
static int off(const SvgFace *f, int want_weight, int want_stretch, bool slanted)
{
    int w = 0, s = 0, t = 0, lo = f->stretch[0], hi = f->stretch[1], want = slanted ? FACE_ITALIC : 0;
    if (want_stretch < lo || want_stretch > hi) // (narrow ones are put right by narrower ones first, wide by wider)
        s = want_stretch <= 5 ? (hi < want_stretch ? want_stretch - hi : 10 + lo - want_stretch)
                              : (lo > want_stretch ? lo - want_stretch : 10 + want_stretch - hi);
    if (want < f->slant[0] || want > f->slant[1]) // (more of it's better than less)
        t = want < f->slant[0] ? f->slant[0] - want : 100 + want - f->slant[1];
    lo = f->weight[0], hi = f->weight[1];
    bool below = hi < want_weight;
    if (want_weight < lo || below) {
        w = below ? want_weight - hi : lo - want_weight;
        if (want_weight >= 400 && want_weight <= 500)
            w += below ? 1000 : lo <= 500 ? 0 : 2000;
        else if (below != (want_weight < 400))
            w += 1000;
    }
    return (s * 256 + t) * 4096 + w;
}

static bool same_name(const wchar_t *a, const wchar_t *b)
{
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

int svgface_match(const wchar_t *family, int weight, int stretch, bool slanted, SvgFace ***out)
{
    SvgFace *best = NULL;
    int least = 0, n = 0;
    *out = NULL;
    for (SvgFace *f = faces; f; f = f->next) {
        if (!same_name(f->family, family))
            continue;
        int d = off(f, weight, stretch, slanted);
        if (!best || d < least || (d == least && f->weight[0] < best->weight[0])) // (CSS leaves that one open)
            best = f, least = d;
        n++;
    }
    if (!n || !(*out = rt_alloc((size_t)n * sizeof(SvgFace *))))
        return 0;
    n = 0;
    for (SvgFace *f = best; f; f = f->next) // (each with its own characters, of one kind together)
        if (!memcmp(f->slant, best->slant, sizeof(f->slant)) && !memcmp(f->weight, best->weight, sizeof(f->weight))
            && !memcmp(f->stretch, best->stretch, sizeof(f->stretch)) && same_name(f->family, family))
            (*out)[n++] = f;
    return n;
}

// The kinds of files there's any point in trying, where it says which one it is
static bool known_format(SvgStr v)
{
    static const char *const names[] = { "woff", "truetype", "opentype", "collection" };
    char t[64];
    size_t n = v.n < sizeof(t) ? unquoted(v, t, sizeof(t)) : 0;
    for (size_t k = 0; k < ARRAY_COUNT(names); k++)
        if (str_starts(t, n, names[k]))
            return true;
    return false;
}

// What's in the brackets that open at s[*i], which it's left after
static SvgStr bracketed(const char *s, size_t n, size_t *i)
{
    size_t from = ++*i;
    char quote = 0;
    for (int deep = 1; *i < n; ++*i) {
        char c = s[*i];
        quote = quote ? (c == quote ? 0 : quote) : c == '"' || c == '\'' ? c : 0;
        deep += quote ? 0 : c == '(' ? 1 : c == ')' ? -1 : 0;
        if (!deep)
            break;
    }
    SvgStr in = { s + from, *i - from };
    *i = RT_MIN(*i + 1, n);
    return in;
}

bool svgface_source(const SvgFace *f, size_t *at, SvgFaceSource *out)
{
    const char *s = f->src.s;
    size_t n = f->src.n, i = *at;
    memset(out, 0, sizeof(*out));
    while (i < n) {
        SvgStr url = { NULL, 0 }, local = { NULL, 0 };
        bool ok = true;
        while (i < n && s[i] != ',') { // one of the list, with what's said of it
            size_t from = i;
            while (i < n && s[i] != '(' && s[i] != ',' && !space(s[i]))
                i++;
            const char *name = s + from;
            size_t name_n = i - from;
            if (i == n || s[i] != '(') {
                i += i < n && s[i] != ',';
                continue;
            }
            SvgStr in = bracketed(s, n, &i);
            if (str_is(name, name_n, "url"))
                url = in;
            else if (str_is(name, name_n, "local"))
                local = in;
            else if (str_is(name, name_n, "format"))
                ok &= known_format(in);
        }
        i += i < n;
        *at = i;
        if (ok && local.n && name_of(local, out->local))
            return true;
        char *address = ok && url.n ? rt_alloc(url.n + 8) : NULL;
        if (address) {
            char type[48];
            size_t k = unquoted(url, address, url.n + 8);
            out->data = svg_data((SvgStr) { address, k }, &out->size, type);
            rt_free(address);
            if (out->data)
                return true;
        }
    }
    return false;
}
