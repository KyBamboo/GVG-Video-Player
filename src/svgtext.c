// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgtext.c - an SVG's text as outlines. See svgtext.h.
// A <text> is one line, however its elements move parts of it about: its characters are gathered from all of them, laid
// out together by svgfont.c, then each of what came of that (a "cluster") is put where x, y, dx, dy, rotate, textLength
// and the path it may run along say, and each stretch that starts at a place of its own lined up on it by text-anchor
// (SVG 2's "text layout algorithm"; text that runs down is laid out like other text, then turned). Between two tags
// there then comes a <path> with the outlines of the characters that were there, so that they go on being painted as
// their elements say.
#include "svgtext.h"

#define MAX_CHARS (1 << 24)
#define PATH_LETTERS 256 // in one <path>: Direct2D takes as long as the square of what's in it

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static bool one_length(const char *s, size_t n, double em, double root, double whole, double *v)
{
    str_trim(&s, &n);
    const char *p = s;
    return svg_length(&p, s + n, em, root, whole, v);
}

// Style

static int stretch_named(const char *s, size_t n) // 0: no such name
{
    static const char *const names[9] = { "ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "normal",
                                          "semi-expanded", "expanded", "extra-expanded", "ultra-expanded" };
    for (int k = 0; k < 9; k++)
        if (str_is(s, n, names[k]))
            return k + 1;
    return 0;
}

int svg_stretch(const char *s, size_t n, int now)
{
    static const uint8_t percent[9] = { 50, 62, 75, 87, 100, 112, 125, 150, 200 };
    double v;
    const char *p = s;
    int k = stretch_named(s, n);
    if (k || !svg_number(&p, s + n, &v) || p == s + n || *p != '%')
        return k ? k : now;
    while (k < 8 && v > (percent[k] + percent[k + 1]) / 2.0)
        k++;
    return k + 1;
}

static void shorthand(SvgProps *p, const char *s, size_t n) // font: what it's like, size[/height] families
{
    static const uint8_t told[] = { SVG_SLANT, SVG_WEIGHT, SVG_STRETCH, SVG_SIZE, SVG_FAMILY };
    for (size_t k = 0; k < ARRAY_COUNT(told); k++) // (what it doesn't say it sets back)
        p->v[told[k]].s = "normal", p->v[told[k]].n = 6;
    for (size_t i = 0; i < n;) {
        while (i < n && space(s[i]))
            i++;
        const char *w = s + i, *at = w;
        while (i < n && !space(s[i]) && s[i] != '/')
            i++;
        size_t k = (size_t)(s + i - w);
        double v;
        if (str_is(w, k, "normal") || str_is(w, k, "small-caps"))
            continue;
        int which = SVG_SIZE;
        if ((svg_number(&at, w + k, &v) && at == w + k) || str_starts(w, k, "bold") || str_is(w, k, "lighter"))
            which = SVG_WEIGHT;
        else if (str_is(w, k, "italic") || str_is(w, k, "oblique"))
            which = SVG_SLANT;
        else if (stretch_named(w, k))
            which = SVG_STRETCH;
        p->v[which].s = w, p->v[which].n = k;
        if (which != SVG_SIZE)
            continue;
        while (i < n && space(s[i]))
            i++;
        if (i < n && s[i] == '/') { // (the height of a line: there's only one)
            for (i++; i < n && space(s[i]); i++)
                ;
            while (i < n && !space(s[i]))
                i++;
        }
        p->v[SVG_FAMILY].s = s + i, p->v[SVG_FAMILY].n = n - i;
        return;
    }
}

static void tell(SvgProps *p, const char *name, size_t name_n, const char *v, size_t n)
{
    static const struct {
        const char *name;
        int which;
    } names[] = {
        { "font-family", SVG_FAMILY }, { "font-size", SVG_SIZE }, { "font-weight", SVG_WEIGHT },
        { "font-style", SVG_SLANT }, { "font-stretch", SVG_STRETCH }, { "letter-spacing", SVG_LETTER },
        { "word-spacing", SVG_WORD }, { "text-anchor", SVG_ANCHOR }, { "direction", SVG_DIRECTION },
        { "white-space", SVG_SPACE }, { "writing-mode", SVG_MODE }, { "text-transform", SVG_CASE },
        { "dominant-baseline", SVG_DOMINANT },
        { "alignment-baseline", SVG_ALIGNMENT }, { "baseline-shift", SVG_SHIFT }, { "text-decoration", SVG_LINES },
        { "text-decoration-line", SVG_LINES }, { "display", SVG_DISPLAY }, { "paint-order", SVG_ORDER },
        { "fill", SVG_FILL }, { "stroke", SVG_STROKE },
    };
    str_trim(&v, &n);
    if (!n)
        return;
    if (str_is(name, name_n, "font")) {
        shorthand(p, v, n);
        return;
    }
    for (size_t k = 0; k < ARRAY_COUNT(names); k++)
        if (str_is(name, name_n, names[k].name)) {
            p->v[names[k].which].s = v, p->v[names[k].which].n = n;
            return;
        }
}

void svg_props_attributes(SvgProps *p, const Xml *x)
{
    XmlAttr a = { 0 };
    while (xml_attr_next(x, &a))
        if (a.name[-1] != ':')
            tell(p, a.name, a.name_len, a.v, a.n);
}

void svg_props_style(SvgProps *p, const char *s, size_t n, bool important)
{
    SvgDecl d;
    for (size_t i = 0; svg_decl_next(s, n, &i, &d);)
        if (d.important == important)
            tell(p, d.name, d.name_n, d.v, d.v_n);
}

enum { BASE_OWN, BASE_MIDDLE, BASE_CENTRAL, BASE_HANGING, BASE_MATH, BASE_TOP, BASE_BOTTOM };

static uint8_t baseline_named(const char *s, size_t n)
{
    static const struct {
        const char *name;
        uint8_t base;
    } names[] = {
        { "middle", BASE_MIDDLE }, { "central", BASE_CENTRAL }, { "center", BASE_CENTRAL }, { "hanging", BASE_HANGING },
        { "mathematical", BASE_MATH }, { "text-before-edge", BASE_TOP }, { "before-edge", BASE_TOP },
        { "text-top", BASE_TOP }, { "top", BASE_TOP }, { "text-after-edge", BASE_BOTTOM }, { "after-edge", BASE_BOTTOM },
        { "text-bottom", BASE_BOTTOM }, { "bottom", BASE_BOTTOM }, { "ideographic", BASE_BOTTOM },
    };
    for (size_t k = 0; k < ARRAY_COUNT(names); k++)
        if (str_is(s, n, names[k].name))
            return names[k].base;
    return BASE_OWN;
}

// How far down a font's letters go, in ems, for that line of theirs to come where their baseline was
static double baseline_at(int base, const SvgFont *f)
{
    switch (base) {
    case BASE_MIDDLE: return f->x_height / 2;
    case BASE_CENTRAL: return (f->ascent - f->descent) / 2;
    case BASE_HANGING: return f->ascent * 0.8;
    case BASE_MATH: return f->ascent / 2;
    case BASE_TOP: return f->ascent;
    case BASE_BOTTOM: return -f->descent;
    default: return 0;
    }
}

static int weight_of(const char *s, size_t n, int now)
{
    double v;
    const char *p = s;
    if (str_is(s, n, "normal"))
        return 400;
    if (str_is(s, n, "bold"))
        return 700;
    if (str_is(s, n, "bolder"))
        return now < 350 ? 400 : now < 550 ? 700 : 900;
    if (str_is(s, n, "lighter"))
        return now < 550 ? 100 : now < 750 ? 400 : 700;
    return svg_number(&p, s + n, &v) && v >= 1 && v <= 999 ? (int)v : now;
}

static double size_of(const char *s, size_t n, const SvgStyle *from)
{
    static const struct {
        const char *name;
        uint8_t px;
    } names[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 }, { "large", 18 },
                  { "x-large", 24 }, { "xx-large", 32 }, { "xxx-large", 48 }, { "normal", 16 } };
    for (size_t k = 0; k < ARRAY_COUNT(names); k++)
        if (str_is(s, n, names[k].name))
            return names[k].px;
    if (str_is(s, n, "larger"))
        return from->size * 1.2;
    if (str_is(s, n, "smaller"))
        return from->size / 1.2;
    double v;
    return one_length(s, n, from->size, from->root_size, from->size, &v) && v >= 0 ? v : from->size;
}

void svg_style(SvgStyle *s, const SvgStyle *parent, const Xml *x, const SvgProps *p)
{
    static const SvgStyle first = { .family = "", .size = 16, .root_size = 16, .view_w = 300, .view_h = 150, .weight = 400,
                                    .stretch = 5 };
    const SvgStyle *from = parent ? parent : &first;
    SvgStyle to = *from;
    to.alignment = to.lines = 0, to.shift = 0, to.hidden = false;
    double v;
    for (int k = 0; k < SVG_PROPS; k++) { // (the size comes before what may be told in ems)
        const char *t = p->v[k].s;
        size_t n = p->v[k].n;
        if (!t || str_is(t, n, "inherit"))
            continue;
        switch (k) {
        case SVG_FAMILY: to.family = t, to.family_n = n; break;
        case SVG_SIZE: to.size = (float)RT_MIN(size_of(t, n, from), 1e9); break;
        case SVG_WEIGHT: to.weight = weight_of(t, n, from->weight); break;
        case SVG_SLANT: to.slant = str_starts(t, n, "italic") || str_starts(t, n, "oblique") ? 2 : 0; break;
        case SVG_STRETCH: to.stretch = svg_stretch(t, n, from->stretch); break;
        case SVG_LETTER: to.letter = one_length(t, n, to.size, to.root_size, to.size, &v) ? (float)v : 0; break;
        case SVG_WORD: to.word = one_length(t, n, to.size, to.root_size, to.size, &v) ? (float)v : 0; break;
        case SVG_ANCHOR: to.anchor = str_is(t, n, "middle") ? 1 : str_is(t, n, "end") ? 2 : 0; break;
        case SVG_DIRECTION: to.rtl = str_is(t, n, "rtl"); break;
        case SVG_SPACE:
            to.keep_space = str_is(t, n, "pre") || str_is(t, n, "pre-wrap") || str_is(t, n, "break-spaces");
            break;
        case SVG_MODE:
            to.down = str_starts(t, n, "tb") || str_starts(t, n, "vertical") || str_starts(t, n, "sideways");
            break;
        case SVG_CASE:
            to.to_case = str_is(t, n, "uppercase")    ? 1
                         : str_is(t, n, "lowercase")  ? 2
                         : str_is(t, n, "capitalize") ? 3
                                                      : 0;
            break;
        case SVG_DOMINANT: to.dominant = baseline_named(t, n); break;
        case SVG_ALIGNMENT: to.alignment = str_is(t, n, "auto") ? 0 : (uint8_t)(1 + baseline_named(t, n)); break;
        case SVG_SHIFT:
            if (str_is(t, n, "sub") || str_is(t, n, "super")) {
                const SvgFont *f = svgfont_find(to.family, to.family_n, to.weight, to.stretch, to.slant);
                to.shift = f ? (f->ascent + f->descent) / (str_is(t, n, "sub") ? -2 : 2) * to.size : 0; // (as browsers do)
            } else if (one_length(t, n, to.size, to.root_size, to.size, &v)) {
                to.shift = (float)v;
            }
            break;
        case SVG_LINES:
            for (size_t i = 0; i < n; i++)
                to.lines |= str_starts(t + i, n - i, "underline")      ? 1
                            : str_starts(t + i, n - i, "overline")     ? 2
                            : str_starts(t + i, n - i, "line-through") ? 4
                                                                       : 0;
            break;
        case SVG_DISPLAY: to.hidden = str_is(t, n, "none"); break;
        case SVG_ORDER: to.outline_first = str_starts(t, n, "stroke") || str_starts(t, n, "markers stroke"); break;
        case SVG_FILL: to.paint = (uint8_t)((to.paint & 6) | (str_starts(t, n, "url(") ? 1 : 0)); break;
        case SVG_STROKE:
            to.paint = (uint8_t)((to.paint & 1) | (str_starts(t, n, "url(") ? 6 : str_is(t, n, "none") ? 0 : 4));
            break;
        }
    }
    XmlAttr a = { 0 };
    while (xml_attr_next(x, &a))
        if (str_is(a.name, a.name_len, "space") && a.name[-1] == ':' && !p->v[SVG_SPACE].s)
            to.keep_space = str_is(a.v, a.n, "preserve");
    if (!parent)
        to.root_size = to.size;
    if (xml_is(x, "svg") || xml_is(x, "symbol")) {
        double box[4];
        const char *t;
        size_t n;
        if (svg_viewbox(x, box)) {
            to.view_w = (float)box[2], to.view_h = (float)box[3];
        } else { // (a percentage of the root's: svg.c takes it for no size at all)
            if (xml_attr(x, "width", &t, &n) && one_length(t, n, to.size, to.root_size, parent ? to.view_w : 0, &v)
                && v > 0)
                to.view_w = (float)v;
            if (xml_attr(x, "height", &t, &n) && one_length(t, n, to.size, to.root_size, parent ? to.view_h : 0, &v)
                && v > 0)
                to.view_h = (float)v;
        }
    }
    *s = to;
}

// Paths text runs along: as many short straight steps

typedef struct Step {
    double x, y, at; // at: how far along the path
    bool bends;      // it's within a curve, whose pieces' directions go over into one another here
} Step;
typedef struct Track {
    Step *step;
    int n, cap;
    double m[6];
    bool failed;
} Track;

static void step_to(Track *t, double x, double y, bool jump)
{
    if (t->failed || t->n >= 1 << 22) {
        t->failed = true;
        return;
    }
    if (t->n == t->cap) {
        int cap = t->cap * 2 + 256;
        Step *s = rt_realloc(t->step, (size_t)cap * sizeof(Step));
        if (!s) {
            t->failed = true;
            return;
        }
        t->step = s, t->cap = cap;
    }
    Step *s = &t->step[t->n];
    s->x = t->m[0] * x + t->m[2] * y + t->m[4];
    s->y = t->m[1] * x + t->m[3] * y + t->m[5];
    s->at = 0;
    if (t->n) {
        double dx = s->x - s[-1].x, dy = s->y - s[-1].y;
        s->at = s[-1].at + (jump ? 0 : rt_sqrt(dx * dx + dy * dy));
    }
    t->n++;
}

#define CURVE_STEPS 64

static void curve_to(Track *t, double x, double y)
{
    step_to(t, x, y, false);
    if (!t->failed)
        t->step[t->n - 1].bends = true;
}

static void path_data(Track *t, const char *p, size_t n)
{
    SvgPath r = { .p = p, .end = p + n };
    SvgPiece s;
    while (!t->failed && svg_path_next(&r, &s)) {
        int steps = s.kind == SVG_CURVE ? CURVE_STEPS : s.kind == SVG_ARC ? CURVE_STEPS * 2 : 1;
        double c = rt_cos(s.turn), sn = rt_sin(s.turn);
        for (int i = 1; i < steps; i++) {
            double u = (double)i / steps, w = 1 - u;
            if (s.kind == SVG_CURVE) {
                double a = w * w * w, b = 3 * w * w * u, k = 3 * w * u * u, d = u * u * u;
                curve_to(t, a * s.x0 + b * s.h[0] + k * s.h[2] + d * s.x, a * s.y0 + b * s.h[1] + k * s.h[3] + d * s.y);
            } else {
                double a = s.from + (s.to - s.from) * u, ax = s.rx * rt_cos(a), ay = s.ry * rt_sin(a);
                curve_to(t, c * ax - sn * ay + s.cx, sn * ax + c * ay + s.cy);
            }
        }
        step_to(t, s.x, s.y, s.kind == SVG_MOVE);
    }
}

// The path a <textPath> names; NULL: there's none, and its text doesn't show
static Track *track_of(const Xml *x)
{
    const char *link, *id, *d, *m;
    size_t link_n, id_n, n, m_n;
    if (!xml_attr(x, "href", &link, &link_n))
        return NULL;
    str_trim(&link, &link_n);
    if (link_n < 2 || *link != '#')
        return NULL;
    link++, link_n--;
    Xml y;
    xml_start(&y, x->start, (size_t)(x->end - x->start));
    while (xml_next(&y)) {
        if (!y.opens || !xml_attr(&y, "id", &id, &id_n) || id_n != link_n || memcmp(id, link, id_n))
            continue;
        Track *t = xml_is(&y, "path") && xml_attr(&y, "d", &d, &n) ? rt_alloc(sizeof(*t)) : NULL;
        if (!t)
            return NULL;
        t->m[0] = t->m[3] = 1;
        if (xml_attr(&y, "transform", &m, &m_n))
            svg_transform(t->m, m, m_n);
        path_data(t, d, n);
        if (t->failed || t->n < 2 || !(t->step[t->n - 1].at > 0)) {
            rt_free(t->step);
            rt_free(t);
            return NULL;
        }
        return t;
    }
    return NULL;
}

static double way(const Step *s) // from the step before it
{
    return rt_atan2(s->y - s[-1].y, s->x - s[-1].x);
}

// The point so far along, and which way the path goes there; false off its ends
static bool track_at(const Track *t, double at, double *x, double *y, double *turn)
{
    if (!(at >= 0) || !(at <= t->step[t->n - 1].at))
        return false;
    int a = 1, b = t->n - 1; // the first step that gets as far
    while (a < b) {
        int half = (a + b) / 2;
        if (t->step[half].at < at)
            a = half + 1;
        else
            b = half;
    }
    while (a < t->n - 1 && !(t->step[a].at > t->step[a - 1].at)) // (and that gets anywhere at all)
        a++;
    const Step *s = &t->step[a];
    double part = s->at > s[-1].at ? (at - s[-1].at) / (s->at - s[-1].at) : 0;
    *x = s[-1].x + (s->x - s[-1].x) * part, *y = s[-1].y + (s->y - s[-1].y) * part;
    *turn = way(s);
    const Step *next = part < 0.5 ? s - 1 : s + 1; // (of which the direction is here too, in a curve: half at the joint)
    if ((part < 0.5 ? s[-1].bends : s->bends) && s[-1].at < s->at && next[-1].at < next->at) {
        double d = way(next) - *turn;
        d += d > RT_PI ? -2 * RT_PI : d < -RT_PI ? 2 * RT_PI : 0;
        *turn += d * (part < 0.5 ? 0.5 - part : part - 0.5);
    }
    return true;
}

// The text

enum { LIST_X, LIST_Y, LIST_DX, LIST_DY, LIST_ROTATE, LISTS };
#define HAS(list) (1 << (list))

typedef struct SvgElement {
    SvgStyle style;
    int parent, kind, from, to; // (its characters, with those of the elements in it)
    const SvgFont *font;
    double base; // how far below their place its letters go
    struct {
        const char *s;
        size_t n;
    } list[LISTS];
    double long_as; // textLength; 0: none
    bool stretches; // (its glyphs too, for that)
    bool on_path;
    Track *track;
    double start; // startOffset
    SvgPart before, after;
} Element;

typedef struct Char {
    int element;
    uint8_t has; // HAS(LIST_...)
    bool second; // (of two that make one character)
    bool gives;  // a space that goes if it comes last, and takes no other after it
    float v[LISTS];
} Char;

typedef struct Place { // where a cluster goes
    double x, y, w; // w: how far it is to the next
    double turn, spin, stretch; // turn: the line's there; spin: its own besides (rotate)
    double later; // how much further on this one and all after it are, until that's been added to them
    int fixed; // the element whose textLength it has been given its place for, or -1
    bool hidden;
} Place;

typedef struct Maker {
    SvgText *t;
    wchar_t *s;
    Char *c;
    int n, cap;
    int *from; // where each stretch between two tags starts in the characters, and after the last where it ends
    int tags_cap, elements_cap;
    SvgLine *line;
    const SvgCluster *cluster; // from left to right
    Place *place;
    int clusters;
    int *starts; // which cluster each character starts, or -1
    int *order;  // the clusters as they're written
    bool clip, failed;
} Maker;

int svgtext_kind(const Xml *x)
{
    static const char *const silent[] = { "title", "desc", "metadata", "style", "script", "animate", "animateTransform",
                                          "animateMotion", "animateColor", "set" };
    if (xml_is(x, "tspan") || xml_is(x, "a") || xml_is(x, "textPath"))
        return SVGTEXT_SHOWS;
    for (size_t k = 0; k < ARRAY_COUNT(silent); k++)
        if (xml_is(x, silent[k]))
            return SVGTEXT_SILENT;
    return SVGTEXT_ALIEN;
}

static void add_char(Maker *m, int element, uint32_t u)
{
    const SvgStyle *style = &m->t->element[element].style;
    bool blank = u == ' ' || (u >= 9 && u <= 13) || u == 0x85 || u == 0x2028 || u == 0x2029;
    if (!blank && (u < 32 || (u >= 0x7f && u < 0xa0) || (u >= 0xd800 && u < 0xe000) || u > 0x10ffff))
        return;
    if (blank && !style->keep_space && (!m->n || m->c[m->n - 1].gives))
        return; // (one for many, and none at the start)
    if (m->n + 2 > m->cap) {
        int cap = m->cap * 2 + 256;
        wchar_t *s = m->cap < MAX_CHARS ? rt_realloc(m->s, (size_t)cap * sizeof(wchar_t)) : NULL;
        if (s)
            m->s = s;
        Char *c = s ? rt_realloc(m->c, (size_t)cap * sizeof(Char)) : NULL;
        if (!c) {
            m->failed = true;
            return;
        }
        m->c = c, m->cap = cap;
    }
    wchar_t w = (wchar_t)(blank ? ' ' : u);
    if (u < 0x10000 && (style->to_case == 1 || (style->to_case == 3 && (!m->n || m->s[m->n - 1] == ' '))))
        CharUpperBuffW(&w, 1);
    else if (u < 0x10000 && style->to_case == 2)
        CharLowerBuffW(&w, 1);
    Char c = { .element = element, .gives = blank && !style->keep_space };
    if (u >= 0x10000) {
        m->s[m->n] = (wchar_t)(0xd800 + ((u - 0x10000) >> 10));
        m->c[m->n++] = c;
        w = (wchar_t)(0xdc00 + ((u - 0x10000) & 0x3ff));
        c.second = true;
    }
    m->s[m->n] = w;
    m->c[m->n++] = c;
}

static void add_chars(Maker *m, int element, const char *s, size_t n, bool escaped)
{
    char *plain = escaped ? rt_alloc(n + 8) : NULL;
    if (escaped && !plain) {
        m->failed = true;
        return;
    }
    if (escaped)
        n = xml_plain(s, n, plain, n + 8);
    const uint8_t *p = (const uint8_t *)(escaped ? plain : s), *end = p + n;
    while (p < end && !m->failed) {
        uint32_t u = *p++;
        if (u == '\r' && p < end && *p == '\n')
            continue; // (the end of one line)
        int more = u >= 0xf0 && u < 0xf5 ? 3 : u >= 0xe0 && u < 0xf0 ? 2 : u >= 0xc2 && u < 0xe0 ? 1 : 0, k = 0;
        while (k < more && p + k < end && (p[k] & 0xc0) == 0x80)
            k++;
        if (more && k == more) // (else a byte that isn't UTF-8: taken as Latin 1's)
            for (u &= 0x3fu >> more; k; k--)
                u = u << 6 | (*p++ & 0x3f);
        add_char(m, element, u);
    }
    rt_free(plain);
}

static const char *past(const char *p, const char *end, const char *what)
{
    size_t n = rt_strlen(what);
    for (; (size_t)(end - p) >= n; p++)
        if (!memcmp(p, what, n))
            return p + n;
    return end;
}

// What's between two tags: characters, and what XML has that isn't
static void add_between(Maker *m, int element, const char *p, const char *end)
{
    while (p < end && !m->failed) {
        size_t left = (size_t)(end - p);
        if (*p != '<') {
            const char *q = p;
            while (q < end && *q != '<')
                q++;
            add_chars(m, element, p, (size_t)(q - p), true);
            p = q;
        } else if (left >= 12 && !memcmp(p, "<![CDATA[", 9)) {
            const char *q = past(p + 9, end, "]]>");
            add_chars(m, element, p + 9, (size_t)(q - p) - 12, false);
            p = q;
        } else {
            p = past(p, end, left >= 4 && !memcmp(p, "<!--", 4) ? "-->" : left >= 2 && p[1] == '?' ? "?>" : ">");
        }
    }
}

static int add_element(Maker *m, int parent, int kind, const Xml *x, const SvgStyle *style)
{
    static const char *const names[LISTS] = { "x", "y", "dx", "dy", "rotate" };
    SvgText *t = m->t;
    if (t->elements == m->elements_cap) {
        int cap = m->elements_cap * 2 + 4;
        Element *e = rt_realloc(t->element, (size_t)cap * sizeof(Element));
        if (!e) {
            m->failed = true;
            return -1;
        }
        t->element = e, m->elements_cap = cap;
    }
    Element *e = &t->element[t->elements];
    memset(e, 0, sizeof(*e));
    e->parent = parent, e->kind = kind, e->from = e->to = m->n;
    if (kind == SVGTEXT_SHOWS) {
        const char *s;
        size_t n;
        e->style = *style;
        e->on_path = xml_is(x, "textPath");
        for (int k = 0; k < LISTS && !e->on_path; k++)
            xml_attr(x, names[k], &e->list[k].s, &e->list[k].n);
        if (xml_attr(x, "textLength", &s, &n)
            && !(one_length(s, n, style->size, style->root_size, style->view_w, &e->long_as) && e->long_as > 0))
            e->long_as = 0;
        e->stretches = xml_attr(x, "lengthAdjust", &s, &n) && str_is(s, n, "spacingandglyphs");
        if (e->on_path && (e->track = track_of(x)) && xml_attr(x, "startOffset", &s, &n)
            && !one_length(s, n, style->size, style->root_size, e->track->step[e->track->n - 1].at, &e->start))
            e->start = 0;
    }
    return t->elements++;
}

// All the characters, with their elements; false: there's no end to it
static bool gather(Maker *m, const Xml *from, const SvgStyle *style, SvgStyleOf *of, const void *rules)
{
    SvgText *t = m->t;
    Xml x = *from;
    int now = add_element(m, -1, SVGTEXT_SHOWS, &x, style);
    const char *p = x.p;
    while (!m->failed && xml_next(&x)) {
        if (t->tags + 1 >= m->tags_cap) {
            int cap = m->tags_cap * 2 + 8;
            SvgPart *b = rt_realloc(t->between, (size_t)cap * sizeof(SvgPart));
            if (b)
                t->between = b;
            int *f = b ? rt_realloc(m->from, (size_t)cap * sizeof(int)) : NULL;
            if (!f)
                return false;
            m->from = f, m->tags_cap = cap;
        }
        const char *tag = x.name;
        while (*tag != '<')
            tag--;
        bool shows = t->element[now].kind == SVGTEXT_SHOWS;
        m->from[t->tags] = m->n;
        if (shows && !t->element[now].style.hidden)
            add_between(m, now, p, tag);
        t->between[t->tags++] = (SvgPart) { .keep = !shows };
        m->from[t->tags] = m->n;
        p = x.p;
        if (x.opens) {
            int kind = shows ? svgtext_kind(&x) : SVGTEXT_SILENT;
            SvgStyle own = { 0 };
            if (kind == SVGTEXT_SHOWS) {
                of(rules, &x, &t->element[now].style, &own);
                own.hidden |= t->element[now].style.hidden;
            }
            int e = add_element(m, now, kind, &x, &own);
            if (!x.closes && e >= 0)
                now = e;
        } else {
            t->element[now].to = m->n;
            now = t->element[now].parent;
            if (now < 0) {
                t->end = x.p;
                break;
            }
        }
    }
    if (m->failed || !t->end)
        return false;
    if (m->n && m->c[m->n - 1].gives) { // (no space at the end)
        m->n--;
        for (int i = 0; i < t->elements; i++)
            t->element[i].from = RT_MIN(t->element[i].from, m->n), t->element[i].to = RT_MIN(t->element[i].to, m->n);
        for (int i = 0; i <= t->tags; i++)
            m->from[i] = RT_MIN(m->from[i], m->n);
    }
    return true;
}

// The lists of places: what an element says for its characters, unless one in it says otherwise
static void hand_out(Maker *m)
{
    for (int i = 0; i < m->t->elements; i++) {
        const Element *e = &m->t->element[i];
        for (int k = 0; k < LISTS; k++) {
            const char *p = e->list[k].s, *end = p ? p + e->list[k].n : NULL;
            double v = 0, whole = k == LIST_X || k == LIST_DX ? e->style.view_w : e->style.view_h;
            for (int c = e->from; p && c < e->to; c++) {
                if (m->c[c].second)
                    continue;
                while (p < end && svg_separator(*p))
                    p++;
                bool more = k == LIST_ROTATE ? svg_number(&p, end, &v)
                                             : svg_length(&p, end, e->style.size, e->style.root_size, whole, &v);
                if (!more && (k != LIST_ROTATE || c == e->from)) // (the last turn is for all that follow)
                    break;
                m->c[c].v[k] = (float)v, m->c[c].has |= HAS(k);
            }
        }
        if (e->on_path && e->from < e->to) { // (it starts anew, at the path's start)
            Char *c = &m->c[e->from];
            c->v[LIST_X] = c->v[LIST_Y] = 0;
            c->has |= HAS(LIST_X) | HAS(LIST_Y);
        }
    }
    for (int k = LIST_X; k <= LIST_Y; k++)
        if (!(m->c[0].has & HAS(k)))
            m->c[0].v[k] = 0, m->c[0].has |= HAS(k);
    for (int i = 0; m->t->element[0].style.down && i < m->n; i++) { // (along it is down, and below it to the left)
        Char *c = &m->c[i];
        float x = c->v[LIST_X], dx = c->v[LIST_DX];
        c->v[LIST_X] = c->v[LIST_Y], c->v[LIST_Y] = -x, c->v[LIST_DX] = c->v[LIST_DY], c->v[LIST_DY] = -dx;
        c->has = (uint8_t)((c->has & HAS(LIST_ROTATE)) | (c->has & 5) << 1 | (c->has & 10) >> 1);
    }
}

static const Char *char_of(const Maker *m, int cluster)
{
    return &m->c[m->cluster[cluster].from];
}

static const Element *element_of(const Maker *m, int cluster)
{
    return &m->t->element[char_of(m, cluster)->element];
}

static bool within(const Maker *m, int cluster, const Element *e)
{
    int c = m->cluster[cluster].from;
    return c >= e->from && c < e->to;
}

// Where an element's clusters are among the others (there can be some that aren't its own between them); false: none
static bool span_of(const Maker *m, const Element *e, int *first, int *last)
{
    *first = m->clusters, *last = -1;
    for (int c = e->from; c < e->to; c++)
        if (m->starts[c] >= 0)
            *first = RT_MIN(*first, m->starts[c]), *last = RT_MAX(*last, m->starts[c]);
    return *last >= 0;
}

// Its textLength: the space between its clusters, or all of it, made as much wider or narrower as that takes
static void fit(Maker *m, int index)
{
    const Element *e = &m->t->element[index];
    double a = 0, b = 0, shift = 0;
    int units = 0, fixed = -1, first, last;
    if (!span_of(m, e, &first, &last))
        return;
    for (int i = first; i <= last; i++) {
        Place *p = &m->place[i];
        shift += p->later, p->later = 0, p->x += shift; // (what those within it have done)
        if (!within(m, i, e))
            continue;
        a = units ? RT_MIN(a, p->x) : p->x;
        b = units ? RT_MAX(b, p->x + p->w) : p->x + p->w;
        units += p->fixed < 0 || p->fixed != fixed; // (what has its own already goes as one)
        fixed = p->fixed;
    }
    m->place[last + 1].later += shift;
    if (!(b > a) || (units < 2 && !e->stretches))
        return;
    double off = e->stretches ? 0 : (e->long_as - (b - a)) / (units - 1), scale = e->long_as / (b - a);
    bool any = false;
    shift = 0, fixed = -1;
    for (int i = first; i <= last; i++) {
        Place *p = &m->place[i];
        if (!within(m, i, e)) {
            p->x += e->long_as - (b - a);
            continue;
        }
        if (any && (p->fixed < 0 || p->fixed != fixed))
            shift += off;
        any = true, fixed = p->fixed, p->fixed = index;
        if (e->stretches)
            p->x = a + (p->x - a) * scale, p->w *= scale, p->stretch *= scale;
        else
            p->x += shift;
    }
    m->place[last + 1].later += e->long_as - (b - a);
}

// The stretch from order[i] on, which starts at (x, y) and runs along on's path if there's one
static void line_up(Maker *m, int i, int to, double x, double y, const Element *on)
{
    const Element *e = element_of(m, m->order[i]);
    double a = m->place[m->order[i]].x, b = a, top = m->place[m->order[i]].y;
    for (int k = i; k < to; k++) {
        const Place *p = &m->place[m->order[k]];
        a = RT_MIN(a, p->x), b = RT_MAX(b, p->x + p->w);
    }
    int anchor = e->style.rtl ? 2 - e->style.anchor : e->style.anchor;
    x -= anchor == 0 ? a : anchor == 1 ? (a + b) / 2 : b;
    for (; i < to; i++) {
        Place *p = &m->place[m->order[i]];
        p->x += x, p->y += y - top;
        if (!on)
            continue;
        double px, py, turn, half = m->cluster[m->order[i]].width * p->stretch / 2; // (its middle's what is on the path)
        if (!on->track || !track_at(on->track, on->start + p->x + half, &px, &py, &turn)) {
            p->hidden = true;
            continue;
        }
        double c = rt_cos(turn), s = rt_sin(turn);
        p->x = px - c * half - s * p->y, p->y = py - s * half + c * p->y;
        p->turn += turn;
    }
}

static const Element *path_of(const Maker *m, int cluster)
{
    const Element *e = element_of(m, cluster);
    while (e && !e->on_path)
        e = e->parent < 0 ? NULL : &m->t->element[e->parent];
    return e;
}

// Scripts whose letters stand upright in a line that runs down
static bool upright(const Maker *m, int c)
{
    uint32_t u = m->s[c];
    return (u >= 0x1100 && u < 0x1160) || (u >= 0x2e80 && u < 0xa4d0) || (u >= 0xac00 && u < 0xd7a4) // (and, in two parts,
           || (u >= 0xd83c && u < 0xd83f) || (u >= 0xd840 && u < 0xd8c0) || (u >= 0xf900 && u < 0xfb00) // emoji and more)
           || (u >= 0xfe30 && u < 0xfe50) || (u >= 0xff01 && u < 0xff61) || (u >= 0xffe0 && u < 0xffe7);
}

static void turn_down(Maker *m)
{
    for (int i = 0; i < m->clusters; i++) {
        Place *p = &m->place[i];
        double along = p->x, below = p->y;
        p->x = -below, p->y = along, p->turn += RT_PI / 2;
        if (upright(m, m->cluster[i].from)) { // (back about its middle, which is where the line is)
            const Element *e = element_of(m, i);
            double half = m->cluster[i].width / 2, middle = baseline_at(BASE_CENTRAL, e->font) * e->style.size;
            p->x -= half + e->base - middle, p->y += half + middle - e->base;
            p->turn -= RT_PI / 2;
        }
    }
}

static void put_in_place(Maker *m)
{
    double x = 0, y = 0;
    int n = 0;
    for (int i = 0; i < m->clusters; i++) { // side by side first
        const SvgStyle *s = &element_of(m, i)->style;
        wchar_t c = m->s[m->cluster[i].from];
        Place *p = &m->place[i];
        double gap = s->letter + (c == ' ' || c == 0xa0 ? s->word : 0);
        *p = (Place) { .x = x, .w = m->cluster[i].width + gap, .stretch = 1, .fixed = -1 };
        x += p->w;
    }
    m->place[m->clusters].later = x = 0;
    for (int c = 0; c < m->n; c++) { // then moved, and those after them with them
        const Char *h = &m->c[c];
        x += h->has & HAS(LIST_DX) ? h->v[LIST_DX] : 0, y += h->has & HAS(LIST_DY) ? h->v[LIST_DY] : 0;
        if (m->starts[c] < 0)
            continue;
        Place *p = &m->place[m->order[n++] = m->starts[c]];
        p->x += x, p->y += y, p->spin = h->has & HAS(LIST_ROTATE) ? h->v[LIST_ROTATE] * RT_PI / 180 : 0;
    }
    for (int i = m->t->elements - 1; i >= 0; i--) // (those within others first)
        if (m->t->element[i].long_as > 0)
            fit(m, i);
    x = 0;
    for (int i = 0; i < m->clusters; i++)
        m->place[i].x += x += m->place[i].later;
    const Element *path = NULL;
    double shift_x = 0, shift_y = 0; // what the stretch before started by: one that starts anew in one way only keeps it
    for (int i = 0, to; i < n; i = to) { // and each stretch that has a place of its own put there
        const Char *c = char_of(m, m->order[i]);
        const Element *on = path_of(m, m->order[i]);
        Place *p = &m->place[m->order[i]];
        double start_x = p->x + shift_x, start_y = p->y + shift_y;
        if (path && on != path && path->track) { // (from the end of the path the one before ran along)
            const Step *last = &path->track->step[path->track->n - 1];
            start_x = last->x, start_y = last->y;
        }
        if (c->has & HAS(LIST_X))
            start_x = c->v[LIST_X] + (c->has & HAS(LIST_DX) ? c->v[LIST_DX] : 0);
        if (c->has & HAS(LIST_Y))
            start_y = c->v[LIST_Y] + (c->has & HAS(LIST_DY) ? c->v[LIST_DY] : 0);
        for (to = i + 1; to < n; to++)
            if (char_of(m, m->order[to])->has & (HAS(LIST_X) | HAS(LIST_Y)) || path_of(m, m->order[to]) != on)
                break;
        shift_x = start_x - p->x, shift_y = start_y - p->y;
        line_up(m, i, to, start_x, start_y, on);
        path = on;
    }
    if (m->t->element[0].style.down)
        turn_down(m);
}

// Paths written

typedef struct Writer {
    SvgPen pen;
    SvgBuf *to;
    double x, y, across[2], down[2]; // where what's drawn goes, and where a step to the right and one down it take it
    int digits;                      // after the decimal point
    double tens;
    int drawn; // letters and lines there are in the path so far
    int64_t px, py;
    char paint[80]; // what the path says of how it's painted
    char box[128];  // and what makes it as large as the text
    double corner[4];
    bool clip, open, coloured, measured;
} Writer;

static int64_t grid(double v, double tens)
{
    v *= tens;
    if (!(v > -4e17))
        return -(int64_t)4e17;
    return v < 4e17 ? (int64_t)(v < 0 ? v - 0.5 : v + 0.5) : (int64_t)4e17;
}

static int write_number(char *to, int64_t v, int digits)
{
    char d[24];
    int n = 0, k = 0;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    while (digits && u && u % 10 == 0)
        u /= 10, digits--;
    do
        d[n++] = (char)('0' + u % 10), u /= 10;
    while (u);
    if (v < 0)
        to[k++] = '-';
    if (!v) {
        digits = 0;
    } else if (digits >= n) {
        to[k++] = '0', to[k++] = '.';
        for (int i = digits; i > n; i--)
            to[k++] = '0';
        digits = 0;
    }
    while (n) {
        to[k++] = d[--n];
        if (n && n == digits)
            to[k++] = '.';
    }
    return k;
}

// (what: the command, or 0 to go on with the last)
static void write_points(Writer *w, char what, const float *xy, int n)
{
    int64_t ox = what == 'M' ? 0 : w->px, oy = what == 'M' ? 0 : w->py;
    if (what)
        svgbuf_put(w->to, &what, 1);
    for (int i = 0; i < n; i++) {
        int64_t x = grid(w->x + w->across[0] * xy[2 * i] + w->down[0] * xy[2 * i + 1], w->tens);
        int64_t y = grid(w->y + w->across[1] * xy[2 * i] + w->down[1] * xy[2 * i + 1], w->tens);
        char t[64];
        int k = 0;
        if (i || !what)
            t[k++] = ' ';
        k += write_number(t + k, x - ox, w->digits);
        t[k++] = ' ';
        k += write_number(t + k, y - oy, w->digits);
        svgbuf_put(w->to, t, (size_t)k);
        w->px = x, w->py = y;
    }
}

static void end_path(Writer *w)
{
    if (w->open && !w->clip) {
        svgbuf_puts(w->to, w->box);
        svgbuf_puts(w->to, "\"/>");
    }
    w->open = false, w->drawn = 0;
}

static void w_colour(SvgPen *pen, const float *rgba)
{
    Writer *w = (Writer *)pen;
    if (!rgba && !w->coloured)
        return;
    end_path(w);
    w->paint[0] = 0;
    w->coloured = rgba != NULL;
    if (!rgba)
        return;
    int v[4];
    for (int k = 0; k < 4; k++)
        v[k] = (int)(RT_CLAMP(rgba[k], 0.0f, 1.0f) * (k < 3 ? 255 : 1000) + 0.5f);
    rt_snprintf(w->paint, sizeof(w->paint), " fill=\"#%02x%02x%02x\" fill-opacity=\"%d.%03d\" stroke=\"none\"", v[0], v[1],
                v[2], v[3] / 1000, v[3] % 1000);
}

static void w_move(SvgPen *pen, float x, float y)
{
    Writer *w = (Writer *)pen;
    if (!w->open && !w->clip) {
        svgbuf_puts(w->to, "<path " SVGTEXT_MARK "=\"\" fill-rule=\"nonzero\"");
        svgbuf_puts(w->to, w->paint);
        svgbuf_puts(w->to, " d=\"");
    }
    w->open = true;
    float xy[2] = { x, y };
    write_points(w, 'M', xy, 1);
}

static void w_line(SvgPen *pen, const float *xy, int points)
{
    for (int i = 0; i < points; i++)
        write_points((Writer *)pen, i ? 0 : 'l', xy + 2 * i, 1);
}

static void w_curve(SvgPen *pen, const float *xy, int points)
{
    for (int i = 0; i + 3 <= points; i += 3)
        write_points((Writer *)pen, i ? 0 : 'c', xy + 2 * i, 3);
}

static void w_close(SvgPen *pen)
{
    svgbuf_put(((Writer *)pen)->to, "z", 1);
}

static void aim(Writer *w, const Place *p, double stretch, double base)
{
    if (++w->drawn > PATH_LETTERS)
        end_path(w);
    double c = p->turn != 0 ? rt_cos(p->turn) : 1, s = p->turn != 0 ? rt_sin(p->turn) : 0;
    double c2 = p->spin != 0 ? rt_cos(p->spin) : 1, s2 = p->spin != 0 ? rt_sin(p->spin) : 0;
    w->x = p->x - s * base, w->y = p->y + c * base;
    c2 *= stretch; // (turned by itself, then made wider, then along the line)
    w->across[0] = c * c2 - s * s2, w->across[1] = s * c2 + c * s2;
    c2 = p->spin != 0 ? rt_cos(p->spin) : 1, s2 *= stretch;
    w->down[0] = -c * s2 - s * c2, w->down[1] = c * c2 - s * s2;
}

static void set_digits(Writer *w, double size) // (a two-thousandth of the letters' size: what fonts are drawn in)
{
    w->digits = 0, w->tens = 1;
    while (w->digits < 12 && w->tens * size < 2000)
        w->digits++, w->tens *= 10;
}

// A line under (1), over (2) or through (4) all of an element's text, as thick and as far off as browsers draw them
static void draw_lines(Maker *m, Writer *w, const Element *e, int which)
{
    double size = e->style.size, h = size / 10, up = e->font->ascent * size;
    double top = which == 1 ? h / 2 : which == 2 ? -up - h : -up / 3 - h / 2;
    int first, last;
    if (!span_of(m, e, &first, &last))
        return;
    for (int i = first; i <= last; i++) {
        const Place *p = &m->place[i], *q = p;
        if (!within(m, i, e) || p->hidden)
            continue;
        while (i < last && within(m, i + 1, e) && p->turn == 0 && p->spin == 0 && q[1].turn == 0
               && q[1].spin == 0 && !q[1].hidden && q[1].y == p->y && q[1].x >= q->x && q[1].x - q->x - q->w < size / 100)
            i++, q++;
        aim(w, p, 1, e->base);
        float wide = (float)(q->x + q->w - p->x);
        float xy[6] = { wide, (float)top, wide, (float)(top + h), 0, (float)(top + h) };
        w->pen.move(&w->pen, 0, (float)top);
        w->pen.line(&w->pen, xy, 3);
        w->pen.close(&w->pen);
    }
}

static void draw_text(Maker *m, Writer *w, int from, int to, bool plain)
{
    for (int c = from; c < to; c++) {
        int i = m->starts[c];
        if (i < 0 || m->place[i].hidden || !(element_of(m, i)->style.size > 0))
            continue;
        aim(w, &m->place[i], m->place[i].stretch, element_of(m, i)->base);
        svgfont_draw(m->line, i, &w->pen, plain);
    }
}

// How large all the text is, for a gradient spread over it: its letters' places, as high as their fonts go. Points alone
// aren't drawn, but count
static void measure(const Maker *m, Writer *w)
{
    double *least = w->corner, *most = w->corner + 2;
    bool any = false;
    for (int i = 0; i < m->clusters && !w->measured; i++) {
        const Element *e = element_of(m, i);
        if (m->place[i].hidden)
            continue;
        aim(w, &m->place[i], 1, e->base);
        for (int k = 0; k < 4; k++) {
            double u = k & 1 ? m->place[i].w : 0, v = (k & 2 ? e->font->descent : -e->font->ascent) * e->style.size;
            double at[2] = { w->x + w->across[0] * u + w->down[0] * v, w->y + w->across[1] * u + w->down[1] * v };
            for (int n = 0; n < 2; n++) {
                least[n] = any ? RT_MIN(least[n], at[n]) : at[n];
                most[n] = any ? RT_MAX(most[n], at[n]) : at[n];
            }
            any = true;
        }
    }
    w->measured = true;
    int k = 0;
    for (int n = 0; n < 4; n++) {
        w->box[k++] = n & 1 ? ' ' : 'M';
        k += write_number(w->box + k, grid((n & 2 ? most : least)[n & 1], w->tens), w->digits);
    }
    w->box[k] = 0;
}

static void ready(const Maker *m, Writer *w, const SvgStyle *s)
{
    set_digits(w, s->size);
    w->box[0] = 0;
    if (s->paint & 3)
        measure(m, w);
}

static SvgPart part_from(const SvgText *t, size_t from)
{
    return (SvgPart) { .from = from, .n = t->out.n - from };
}

static void write_all(Maker *m)
{
    SvgText *t = m->t;
    Writer w = { .pen = { w_colour, w_move, w_line, w_curve, w_close }, .to = &t->out, .clip = m->clip };
    for (int i = 0; i < t->elements; i++) {
        Element *e = &t->element[i];
        if (e->kind != SVGTEXT_SHOWS || !e->style.lines || e->from == e->to || !(e->style.size > 0))
            continue;
        ready(m, &w, &e->style);
        size_t from = t->out.n;
        for (int which = 1; which <= 2; which++)
            if (e->style.lines & which)
                draw_lines(m, &w, e, which);
        end_path(&w);
        e->before = part_from(t, from);
        from = t->out.n;
        if (e->style.lines & 4)
            draw_lines(m, &w, e, 4);
        end_path(&w);
        e->after = part_from(t, from);
    }
    for (int i = 0; i < t->tags; i++) {
        int from = m->from[i], to = m->from[i + 1];
        bool keep = t->between[i].keep;
        size_t start = t->out.n;
        if (from < to) {
            const SvgStyle *s = &t->element[m->c[from].element].style;
            ready(m, &w, s);
            if (s->outline_first && s->paint & 4 && !m->clip) {
                rt_strcpy(w.paint, sizeof(w.paint), " fill=\"none\"");
                draw_text(m, &w, from, to, true);
                end_path(&w);
                rt_strcpy(w.paint, sizeof(w.paint), " stroke=\"none\"");
            }
            draw_text(m, &w, from, to, m->clip);
            end_path(&w);
            w.paint[0] = 0;
        }
        t->between[i] = part_from(t, start);
        t->between[i].keep = keep;
    }
}

// Puts the text on a line, in pieces that start where it's told
static bool set(Maker *m, const SvgRun *run, int runs, const int *pieces, int piece_count, bool ligatures)
{
    svgfont_line_free(m->line);
    m->line = svgfont_line(m->s, m->n, run, runs, pieces, piece_count, m->t->element[0].style.rtl, ligatures);
    if (!m->line)
        return false;
    m->cluster = svgfont_clusters(m->line, &m->clusters);
    for (int c = 0; c < m->n; c++)
        m->starts[c] = -1;
    for (int i = 0; i < m->clusters; i++)
        m->starts[m->cluster[i].from] = i;
    return true;
}

static bool lay_out(Maker *m)
{
    SvgText *t = m->t;
    for (int i = 0; i < t->elements; i++) {
        Element *e = &t->element[i];
        const SvgStyle *s = &e->style;
        if (e->kind != SVGTEXT_SHOWS)
            continue;
        if (!(e->font = svgfont_find(s->family, s->family_n, s->weight, s->stretch, s->slant)))
            return false;
        double shift = 0;
        for (int k = i; k >= 0; k = t->element[k].parent)
            shift += t->element[k].style.shift;
        int base = s->alignment ? s->alignment - 1 : s->dominant;
        if (base == BASE_OWN && t->element[0].style.down)
            base = BASE_CENTRAL;
        e->base = baseline_at(base, e->font) * s->size - shift;
    }
    if (!m->n)
        return true;
    hand_out(m);
    int runs = 0;
    bool ligatures = true;
    SvgRun *run = rt_alloc((size_t)(t->tags + 1) * sizeof(SvgRun));
    if (!run)
        return false;
    for (int c = 0; c < m->n; c++) {
        const Element *e = &t->element[m->c[c].element];
        bool more = c && m->c[c].element == m->c[c - 1].element;
        if (!more)
            run[runs++] = (SvgRun) { .from = c, .font = e->font, .size = e->style.size };
        run[runs - 1].to = c + 1;
        if (e->style.letter != 0 || (more && m->c[c].has && m->s[c - 1] != ' '))
            ligatures = false; // (letters that have places of their own aren't to be joined)
    }
    m->starts = rt_alloc((size_t)m->n * sizeof(int));
    m->order = rt_alloc((size_t)(m->n + 1) * sizeof(int)); // (there are no more clusters than characters)
    m->place = rt_alloc((size_t)(m->n + 1) * sizeof(Place));
    bool ok = m->starts && m->order && m->place && set(m, run, runs, &(int) { 0 }, 1, ligatures);
    bool rtl = t->element[0].style.rtl;
    for (int i = 0; ok && i < m->clusters; i++)
        rtl |= m->cluster[i].rtl;
    if (ok && rtl) { // what has a place of its own is put in order by itself
        int pieces = 0;
        for (int c = 0, last = -1; c < m->n; c++) {
            if (m->starts[c] < 0)
                continue;
            if (last < 0 || (m->c[c].has & (HAS(LIST_X) | HAS(LIST_Y))) || path_of(m, m->starts[c]) != path_of(m, last))
                m->order[pieces++] = last < 0 ? 0 : c;
            last = m->starts[c];
        }
        ok = pieces < 2 || set(m, run, runs, m->order, pieces, ligatures);
    }
    rt_free(run);
    if (ok) {
        put_in_place(m);
        write_all(m);
    }
    return ok && !t->out.failed && t->out.n <= SVGTEXT_MOST;
}

SvgText *svgtext_make(const Xml *x, const SvgStyle *style, bool clip, SvgStyleOf *of, const void *rules)
{
    Maker m = { .clip = clip, .t = rt_alloc(sizeof(SvgText)) };
    if (!m.t)
        return NULL;
    bool ok = gather(&m, x, style, of, rules) && lay_out(&m);
    rt_free(m.s);
    rt_free(m.c);
    rt_free(m.from);
    rt_free(m.place);
    rt_free(m.starts);
    rt_free(m.order);
    svgfont_line_free(m.line);
    if (ok)
        return m.t;
    svgtext_free(m.t);
    return NULL;
}

void svgtext_free(SvgText *t)
{
    if (!t)
        return;
    for (int i = 0; i < t->elements; i++)
        if (t->element[i].track) {
            rt_free(t->element[i].track->step);
            rt_free(t->element[i].track);
        }
    rt_free(t->element);
    rt_free(t->between);
    rt_free(t->out.d);
    rt_free(t);
}

SvgPart svgtext_before(const SvgText *t, int element)
{
    return t->element[element].before;
}

SvgPart svgtext_after(const SvgText *t, int element)
{
    return t->element[element].after;
}
