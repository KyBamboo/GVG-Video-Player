// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgeffect.c - an SVG's masks, patterns, markers, filters and embedded drawings, and see-through gradients. See
// svgeffect.h.
// The drawing is written anew, all that has none of them as it was. A marker becomes a <use> of what it shows at each of
// its places. What has a mask is drawn by itself, at the size it comes to on the screen, and so is the mask; the one is
// taken times the other and put back as a picture, pixel on pixel. What's painted with a pattern is a picture too: the
// pattern's tile, drawn once and laid out over the shape, as far as that goes. As all of these may have others in them,
// each is written the same way before it's drawn. Where a <use> shows something with one of them, what it shows is
// written out in its place, for it's another picture each time. What has a filter is drawn by itself as svgfilter.c
// asks, as large as it says, and what comes of the filter is put back as a picture, before its clip, mask and opacity.
// An <image> with an SVG in it is that one drawn by itself, all of this and svgstyle.c's doing too, as it's to be seen.
// Direct2D doesn't heed opacity where the paint's a gradient, but for a group's: so such a shape's put in one. Nor does it
// heed an inner <svg>'s transform.
#include "svg.h"
#include "svgeffect.h"
#include "svgfilter.h"
#include "svgpicture.h"
#include "svgtree.h"

#define TIME_MOST 70000000 // 7 s: what isn't done by then goes without (the process has 15)
#define PUT_MOST 4.5       // seconds Direct2D may take to read the pictures that are put in, as far as can be told
#define FAILS_MOST 64      // filters that can't be done before no more are tried (what's drawn without one is drawn
                           // again, filters in it and all, and would be again and again, nested deep)
#define TILE_MOST 4096     // pixels of a pattern's tile, each way
#define MARKERS_MOST 300000 // (what Direct2D draws in some seconds, larger and clipped ones counting as more)
#define COPY_MOST 1024     // a marker with less text than this is written out wherever it goes
#define DEEP_MOST 16       // drawings in drawings in drawings
#define CLIPPED_MOST 400e6 // bytes Direct2D may take for markers' clips (it keeps what each takes till it's done)

typedef struct Made { // something made to be linked to: <clipPath id="gvg-cN"> and, for a marker, <g id="gvg-mN">
    SvgBuf text;
    int marker;      // -1: a <clipPath> only
    SvgStr paint[2]; // the marker's context-fill and context-stroke
    int seen;
} Made;

typedef struct Tile { // of a pattern, as drawn
    int node, w, h;
    double m[6];
    SvgView view;
    uint8_t *pixels;
} Tile;

typedef struct Embedded { // a drawing in this one, ready but for what it has for svgeffect.c
    int node;
    double w, h;     // its place's size, which it's been laid out for
    double view[2];  // the size that comes to
    uint8_t *text;
    size_t n;
} Embedded;

typedef struct Fx {
    SvgTree t;
    const SvgPainter *painter;
    SvgView view;  // the root's
    SvgBuf spaces; // the names there are for namespaces
    Made *made;
    int made_n, made_cap;
    Tile tile[8];
    Embedded embedded[8];
    int next_tile, next_embedded;
    int deep;      // how many drawings this one's in
    int stamp; // (of what's been seen: svgtree.h's and Made's)
    int64_t start;
    int markers; // drawn so far
    double clipped; // see CLIPPED_MOST
    double put;  // how long the pictures in what's being written will take, see PUT_MOST
    int unfiltered; // filters that couldn't be done: see FAILS_MOST
    bool failed;
} Fx;

typedef struct Context { // what a marker's on: whose paints context-fill and context-stroke are, and where it is
    SvgStr paint[2];
    double m[6];
    SvgBox box;
} Context;

typedef struct Where { // where something is drawn
    double m[6]; // its units to pixels
    SvgView view;
    const SvgLook *look; // what's handed down to it
    bool effects;        // a pattern, a marker or less than full opacity is
    const Context *context;
    SvgStr size[2];      // an <svg>'s width and height, if its <use> gives it others
    int clip[4];         // the pixels that count: left, top, right, bottom
    bool bare;           // it's drawn without its own filter, clip and opacity (for its filter)
} Where;

static void write(Fx *f, SvgBuf *out, int node, const Where *at);

static SvgView view_at(const Fx *f, int node) // (percentages in a mask and the like are of what's around it, not its user)
{
    SvgView v = f->view;
    svg_view_at(&f->t, node, &v);
    return v;
}

static bool same(const char *a, size_t an, const char *b)
{
    return an == rt_strlen(b) && !memcmp(a, b, an);
}

static bool says(SvgStr v, const char *what)
{
    return v.n && str_is(v.s, v.n, what);
}

static bool is_url(SvgStr v)
{
    return v.n && str_starts(v.s, v.n, "url(");
}

static int marker_of(const Fx *f, SvgStr v)
{
    int to = is_url(v) ? svg_by_url(&f->t, v, NULL) : -1;
    return to >= 0 && f->t.node[to].kind == EL_MARKER ? to : -1;
}

static bool in_context(SvgStr *paint, const Context *c) // whether it's what a marker's on has: that, then
{
    int k = says(*paint, "context-fill") ? 0 : says(*paint, "context-stroke") ? 1 : -1;
    if (k < 0 || !c)
        return false;
    *paint = c->paint[k];
    return true;
}

// Whether a paint is one Direct2D doesn't know: a pattern (*pattern), or nothing at all (-1)
static bool odd_paint(const Fx *f, SvgStr v, int *pattern, SvgStr *instead)
{
    *pattern = -1;
    if (!is_url(v))
        return false;
    int to = svg_by_url(&f->t, v, instead), kind = to < 0 ? EL_OTHER : f->t.node[to].kind;
    if (kind == EL_PATTERN)
        *pattern = to;
    return kind != EL_GRADIENT;
}

static bool hands_down(const Fx *f, const SvgLook *l)
{
    int pattern;
    return odd_paint(f, l->v[P_FILL], &pattern, NULL) || odd_paint(f, l->v[P_STROKE], &pattern, NULL)
           || svg_opacity(l, P_FILL_OPACITY) < 1 || svg_opacity(l, P_STROKE_OPACITY) < 1
           || marker_of(f, l->v[P_START]) >= 0 || marker_of(f, l->v[P_MID]) >= 0 || marker_of(f, l->v[P_END]) >= 0;
}

static Where inside(const Fx *f, const Where *at, const SvgLook *look) // for what's in an element that looks so
{
    Where in = *at;
    in.look = look, in.effects = at->context || hands_down(f, look);
    in.size[0] = in.size[1] = (SvgStr) { NULL, 0 };
    in.bare = false;
    return in;
}

// What an element's own units are beside those around it: what its x and y do if it's a <use>, its viewBox if it's an <svg>
static void enter(const Fx *f, int node, const Where *at, double m[6], SvgView *view)
{
    int kind = f->t.node[node].kind;
    *view = at->view;
    if (kind == EL_SVG) {
        svg_enter(&f->t, node, &at->view, at->size, m, view);
    } else if (kind == EL_USE) {
        SvgStr x, y;
        svg_attr(&f->t, node, "x", &x), svg_attr(&f->t, node, "y", &y);
        svg_multiply(m, m, (double[6]) { 1, 0, 0, 1, svg_across(&at->view, x, 0), svg_down(&at->view, y, 0) });
    }
}

static void own_box(Fx *f, int node, const Where *at, SvgBox *box) // how large it is in those
{
    double m[6] = { 1, 0, 0, 1, 0, 0 }, back[6];
    SvgBox b = { 0 };
    SvgView view;
    svg_box(&f->t, node, &at->view, at->size, &b);
    enter(f, node, at, m, &view);
    if (svg_invert(back, m))
        svg_box_map(box, &b, back);
}

// Writing tags

enum { NO_ID = 1, NO_TRANSFORM = 2, NO_PLACE = 4, NO_SIZE = 8, NO_LINK = 16 };
#define BIT(p) (1u << (p))
#define MARKS (BIT(P_START) | BIT(P_MID) | BIT(P_END) | BIT(P_MARKER))

static bool ends_one(char c) // (what may come right before an attribute)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' || c == '\'' || c == '/';
}

// The element's first tag, up to where more attributes may go: as it is but for its name (NULL: its own), the
// attributes in `attrs` and what it says of `props`
static void open_tag(const Fx *f, SvgBuf *out, int node, const char *name, uint32_t attrs, uint32_t props)
{
    static const struct {
        const char *name;
        uint32_t bit;
    } known[] = { { "id", NO_ID }, { "transform", NO_TRANSFORM }, { "x", NO_PLACE }, { "y", NO_PLACE },
                  { "width", NO_SIZE }, { "height", NO_SIZE } };
    const SvgNode *n = &f->t.node[node];
    if (name)
        svgbuf_puts(out, "<"), svgbuf_puts(out, name);
    else
        svgbuf_put(out, n->from, (size_t)(n->attrs - n->from));
    Xml x = { .attrs = n->attrs, .attrs_end = n->attrs_end };
    XmlAttr a = { 0 };
    while (xml_attr_next(&x, &a)) {
        bool prefixed = a.name[-1] == ':', out_goes = attrs & NO_LINK && same(a.name, a.name_len, "href");
        int p = prefixed ? -1 : svg_prop(a.name, a.name_len);
        for (size_t k = 0; k < ARRAY_COUNT(known) && !prefixed; k++)
            out_goes |= attrs & known[k].bit && same(a.name, a.name_len, known[k].name);
        if (out_goes || (p >= 0 && props & BIT(p)))
            continue;
        const char *from = a.name;
        while (from > n->attrs && !ends_one(from[-1])) // (its prefix)
            from--;
        svgbuf_put(out, " ", 1);
        if (prefixed || !same(a.name, a.name_len, "style")) {
            svgbuf_put(out, from, (size_t)(RT_MIN(a.v + a.n + 1, n->attrs_end) - from));
            continue;
        }
        svgbuf_puts(out, "style=");
        svgbuf_put(out, a.v - 1, 1);
        SvgDecl d;
        for (size_t i = 0; svg_decl_next(a.v, a.n, &i, &d);) {
            p = svg_prop(d.name, d.name_n);
            if (p >= 0 && props & BIT(p))
                continue;
            svgbuf_put(out, d.name, d.name_n);
            svgbuf_put(out, ":", 1);
            svgbuf_put(out, d.v, d.v_n);
            svgbuf_put(out, ";", 1);
        }
        svgbuf_put(out, a.v - 1, 1);
    }
}

static void close_tag(const Fx *f, SvgBuf *out, int node)
{
    const SvgNode *n = &f->t.node[node];
    svgbuf_puts(out, "</");
    svgbuf_put(out, n->from + 1, (size_t)(n->attrs - n->from - 1));
    svgbuf_put(out, ">", 1);
}

static void put_attr(SvgBuf *out, const char *name, SvgStr v)
{
    bool quoted = false;
    for (size_t i = 0; i < v.n; i++)
        quoted |= v.s[i] == '"';
    svgbuf_put(out, " ", 1);
    svgbuf_puts(out, name);
    svgbuf_puts(out, quoted ? "='" : "=\"");
    svgbuf_put(out, v.s, v.n);
    svgbuf_put(out, quoted ? "'" : "\"", 1);
}

static void put_transform(SvgBuf *out, const double m[6])
{
    svgbuf_puts(out, " transform=\"");
    svgbuf_matrix(out, m);
    svgbuf_put(out, "\"", 1);
}

static SvgStr at_first(int prop)
{
    return (SvgStr) { svg_prop_first[prop], rt_strlen(svg_prop_first[prop]) };
}

// What's handed down, as attributes; all: what nothing was said of too, as it is at first
static void put_look(SvgBuf *out, const SvgLook *l, bool all)
{
    for (int k = 0; k < P_START; k++)
        if (l->v[k].n || all)
            put_attr(out, svg_prop_names[k], l->v[k].n ? l->v[k] : at_first(k));
}

// Direct2D has a group's opacity told to what's in it if that's but one thing, and a gradient doesn't listen: so there are
// always two
static void put_opacity(SvgBuf *out, double v, bool last)
{
    if (v < 1) {
        svgbuf_puts(out, " opacity=\"");
        svgbuf_number(out, v);
        svgbuf_puts(out, "\"");
    }
    if (last)
        svgbuf_puts(out, v < 1 ? "><g/>" : ">");
}

static void put_rect_attrs(SvgBuf *out, const double r[4]) // x, y, w, h
{
    static const char *const names[4] = { " x=\"", "\" y=\"", "\" width=\"", "\" height=\"" };
    for (int k = 0; k < 4; k++) {
        svgbuf_puts(out, names[k]);
        svgbuf_number(out, r[k]);
    }
    svgbuf_puts(out, "\"");
}

static void put_rect(SvgBuf *out, const double r[4]) // x, y, w, h
{
    static const char *const names[4] = { "<rect x=\"", "\" y=\"", "\" width=\"", "\" height=\"" };
    for (int k = 0; k < 4; k++) {
        svgbuf_puts(out, names[k]);
        svgbuf_number(out, r[k]);
    }
    svgbuf_puts(out, "\"/>");
}

// Things to link to

static Made *make(Fx *f, int *which)
{
    if (f->made_n == f->made_cap) {
        int cap = f->made_cap * 2 + 32;
        Made *m = rt_realloc(f->made, (size_t)cap * sizeof(Made));
        if (!m) {
            f->failed = true;
            return NULL;
        }
        f->made = m, f->made_cap = cap;
    }
    *which = f->made_n;
    f->made[f->made_n] = (Made) { .marker = -1 };
    return &f->made[f->made_n++];
}

static void put_made(SvgBuf *out, const char *before, char kind, int which, const char *after)
{
    char t[32];
    rt_snprintf(t, sizeof(t), "gvg-%c%d", kind, which);
    svgbuf_puts(out, before);
    svgbuf_puts(out, t);
    svgbuf_puts(out, after);
}

// The element's clip-path as an attribute. One in fractions of how large the element is has to be told that, as what's
// put in its place is a little larger: that's what `box` is for (NULL: it's still to be asked)
static void put_clip(Fx *f, SvgBuf *out, SvgStr v, int node, const Where *at, const SvgBox *box)
{
    if (!v.n)
        return;
    int to = is_url(v) ? svg_by_url(&f->t, v, NULL) : -1, which;
    SvgStr units, first;
    if (to < 0 || f->t.node[to].kind != EL_CLIP || !svg_attr(&f->t, to, "clipPathUnits", &units)
        || !same(units.s, units.n, "objectBoundingBox")) {
        put_attr(out, "clip-path", v);
        return;
    }
    SvgBox own = { 0 };
    if (!box) {
        own_box(f, node, at, &own);
        box = &own;
    }
    Made *m = make(f, &which);
    if (!m)
        return;
    double to_box[6] = { box->x1 - box->x0, 0, 0, box->y1 - box->y0, box->x0, box->y0 };
    if (svg_attr(&f->t, to, "transform", &first))
        svg_transform(to_box, first.s, first.n);
    put_made(&m->text, "<clipPath id=\"", 'c', which, "\"");
    put_transform(&m->text, to_box);
    svgbuf_put(&m->text, ">", 1);
    const SvgNode *n = &f->t.node[to];
    svgbuf_put(&m->text, n->inner, (size_t)(n->inner_end - n->inner));
    svgbuf_puts(&m->text, "</clipPath>");
    put_made(out, " clip-path=\"url(#", 'c', which, ")\"");
}

// Drawing

// What some text links to, put in <defs> before it, with what that links to in turn
static void put_linked(Fx *f, SvgBuf *doc, const char *s, size_t n, int deep)
{
    for (const char *end = s + n; s < end && !doc->failed; s++) {
        if (*s != '#' || (s[-1] != '(' && s[-1] != ';' && !ends_one(s[-1])))
            continue;
        const char *id = s + 1, *p = id;
        while (p < end && *p != ')' && *p != '&' && *p != '<' && !ends_one(*p))
            p++;
        s = p - 1;
        if (p - id > 5 && !memcmp(id, "gvg-", 4)) {
            int which = 0;
            for (const char *d = id + 5; d < p && *d >= '0' && *d <= '9' && which < f->made_n; d++)
                which = which * 10 + (*d - '0');
            if (which < f->made_n && f->made[which].seen != f->stamp && deep) {
                f->made[which].seen = f->stamp;
                const SvgBuf *b = &f->made[which].text;
                put_linked(f, doc, b->d, b->n, deep - 1);
                svgbuf_puts(doc, "<defs>");
                svgbuf_put(doc, b->d, b->n);
                svgbuf_puts(doc, "</defs>");
            }
            continue;
        }
        int to = svg_by_id(&f->t, id, (size_t)(p - id));
        if (to <= 0 || f->t.node[to].seen == f->stamp || !deep)
            continue;
        SvgNode *node = &f->t.node[to];
        node->seen = f->stamp;
        put_linked(f, doc, node->from, (size_t)(node->to - node->from), deep - 1);
        SvgLook look;
        svg_look_at(&f->t, node->parent, &look);
        svgbuf_puts(doc, "<defs><g");
        put_look(doc, &look, false);
        svgbuf_put(doc, ">", 1);
        svgbuf_put(doc, node->from, (size_t)(node->to - node->from));
        svgbuf_puts(doc, "</g></defs>");
    }
}

// Elements drawn by themselves, in the pixels r (its corners) where `at` has them: premultiplied BGRA, rt_alloc'd. NULL:
// they can't be, or not any more. (The text's done with then.)
static uint8_t *draw(Fx *f, SvgBuf *what, const Where *at, const int r[4])
{
    int w = r[2] - r[0], h = r[3] - r[1];
    const SvgTree *t = &f->t;
    bool ok = !what->failed && !f->failed && rt_now_hns() - f->start < TIME_MOST && f->put < PUT_MOST;
    uint8_t *pixels = ok ? rt_alloc((size_t)w * (size_t)h * 4) : NULL;
    if (pixels) {
        SvgBuf doc = { 0 };
        size_t before = (size_t)(t->node[0].from - t->text);
        if (before < 65536) // (it may have names for what's in it)
            svgbuf_put(&doc, t->text, before);
        svgbuf_puts(&doc, "<svg");
        svgbuf_put(&doc, f->spaces.d, f->spaces.n);
        svgbuf_puts(&doc, " overflow=\"visible\" width=\"");
        svgbuf_number(&doc, at->view.w);
        svgbuf_puts(&doc, "\" height=\"");
        svgbuf_number(&doc, at->view.h);
        svgbuf_puts(&doc, "\">");
        f->stamp++;
        put_linked(f, &doc, what->d, what->n, 32);
        svgbuf_puts(&doc, "<g");
        put_look(&doc, at->look, false);
        svgbuf_put(&doc, ">", 1);
        svgbuf_put(&doc, what->d, what->n);
        svgbuf_puts(&doc, "</g></svg>");
        double m[6];
        memcpy(m, at->m, sizeof(m));
        m[4] -= r[0], m[5] -= r[1];
        if (doc.failed || !f->painter->draw(f->painter, doc.d, doc.n, at->view.w, at->view.h, m, w, h, pixels)) {
            rt_free(pixels);
            pixels = NULL;
        }
        rt_free(doc.d);
    }
    rt_free(what->d);
    *what = (SvgBuf) { 0 };
    return pixels;
}

static void put_picture(Fx *f, SvgBuf *out, const uint8_t *pixels, const double back[6], const int r[4])
{
    size_t before = out->n, put = svg_put_picture(out, pixels, r[2] - r[0], r[3] - r[1], r[0], r[1], back);
    f->put += (double)put / 90e6 + (double)(out->n - before) / 15e6; // (as measured)
}

static void put_back(Fx *f, SvgBuf *out, const uint8_t *pixels, const double m[6], const int r[4])
{
    double back[6];
    if (svg_invert(back, m))
        put_picture(f, out, pixels, back, r);
}

// The pixels a box comes to, with `more` around it, of those that count; false: there are none
static bool pixels_of(const Where *at, const double m[6], const SvgBox *box, int more, int r[4])
{
    SvgBox on = { 0 };
    svg_box_map(&on, box, m);
    if (!on.any)
        return false;
    double edge[4] = { on.x0 - more, on.y0 - more, on.x1 + more, on.y1 + more };
    for (int k = 0; k < 4; k++) {
        double lo = at->clip[k & 1], hi = at->clip[(k & 1) + 2], v = RT_CLAMP(edge[k], lo, hi);
        r[k] = (int)v + (k >= 2 && v > (int)v) - (k < 2 && v < (int)v); // (all that's touched)
    }
    return r[0] < r[2] && r[1] < r[3];
}

static uint32_t times(uint32_t a, uint32_t b) // (of 255)
{
    uint32_t v = a * b + 128;
    return (v + (v >> 8)) >> 8;
}

// Embedded drawings

static uint8_t *effects(const uint8_t *xml, size_t size, double view_w, double view_h, const double m[6], int w, int h,
                        const SvgPainter *painter, const Fx *around, size_t *out_size);

// The one an <image> or <feImage> shows, for a place of that size
static const Embedded *embedded_for(Fx *f, int node, double w, double h)
{
    for (size_t k = 0; k < ARRAY_COUNT(f->embedded); k++) {
        const Embedded *e = &f->embedded[k];
        if (e->text && e->node == node && e->w == w && e->h == h)
            return e;
    }
    const SvgEmbedded *e = svg_picture(&f->t, node);
    SvgStr ratio;
    svg_attr(&f->t, node, "preserveAspectRatio", &ratio);
    str_trim(&ratio.s, &ratio.n);
    Embedded made = { .node = node, .w = w, .h = h };
    char *text = e ? svg_embedded_text(e, w, h, ratio.n && str_starts(ratio.s, ratio.n, "none"), &made.view[0], &made.view[1],
                                       &made.n)
                   : NULL;
    if (!text)
        return NULL;
    if ((made.text = svg_for_direct2d((const uint8_t *)text, made.n, &made.n)))
        rt_free(text);
    else
        made.text = (uint8_t *)text;
    Embedded *to = &f->embedded[f->next_embedded++ % (int)ARRAY_COUNT(f->embedded)];
    rt_free(to->text);
    *to = made;
    return to;
}

static double covered(double from, double to, int at) // how much of a pixel
{
    return RT_MAX(RT_MIN(to, at + 1.0) - RT_MAX(from, (double)at), 0.0);
}

// What's outside an area (x, y, w, h in units that m takes to pixels) taken off, its edges' pixels in part
static bool cut(Fx *f, uint8_t *pixels, const double area[4], const double m[6], const int r[4])
{
    int w = r[2] - r[0], h = r[3] - r[1];
    const SvgBox box = { area[0], area[1], area[0] + area[2], area[1] + area[3], true };
    SvgBox on = { 0 };
    svg_box_map(&on, &box, m);
    uint8_t *white = NULL;
    if (!((m[1] == 0 && m[2] == 0) || (m[0] == 0 && m[3] == 0))) { // (turned or slanted)
        static const SvgLook none;
        Where at = { .view = f->view, .look = &none };
        memcpy(at.m, m, sizeof(at.m));
        SvgBuf b = { 0 };
        svgbuf_puts(&b, "<g fill=\"#fff\">");
        put_rect(&b, area);
        svgbuf_puts(&b, "</g>");
        if (!(white = draw(f, &b, &at, r)))
            return false;
    }
    for (int y = 0; y < h; y++) {
        uint8_t *p = pixels + (size_t)y * (size_t)w * 4;
        const uint8_t *q = white + (size_t)y * (size_t)w * 4;
        double part = covered(on.y0, on.y1, r[1] + y);
        for (int x = 0; x < w; x++, p += 4) {
            uint32_t v = white ? q[4 * x + 3] : (uint32_t)(part * covered(on.x0, on.x1, r[0] + x) * 255 + 0.5);
            for (int k = 0; k < 4 && v < 255; k++)
                p[k] = (uint8_t)times(p[k], v);
        }
    }
    rt_free(white);
    return true;
}

// An <image>'s or <feImage>'s drawing, in its place (x, y, width and height, where `at` is)
static void put_embedded(Fx *f, SvgBuf *out, int node, const Where *at, const double area[4])
{
    const SvgBox box = { area[0], area[1], area[0] + area[2], area[1] + area[3], true };
    int r[4];
    bool late = rt_now_hns() - f->start >= TIME_MOST || f->put >= PUT_MOST;
    if (late || f->deep >= DEEP_MOST || !(area[2] > 0 && area[3] > 0) || !pixels_of(at, at->m, &box, 0, r))
        return;
    const Embedded *e = embedded_for(f, node, area[2], area[3]);
    if (!e || !(e->view[0] > 0 && e->view[1] > 0))
        return;
    int w = r[2] - r[0], h = r[3] - r[1];
    double m[6];
    svg_multiply(m, at->m, (double[6]) { area[2] / e->view[0], 0, 0, area[3] / e->view[1], area[0], area[1] });
    m[4] -= r[0], m[5] -= r[1];
    size_t n;
    uint8_t *with = effects(e->text, e->n, e->view[0], e->view[1], m, w, h, f->painter, f, &n);
    uint8_t *pixels = rt_alloc((size_t)w * (size_t)h * 4);
    const SvgPainter *p = f->painter;
    if (pixels
        && ((with && p->draw(p, (const char *)with, n, e->view[0], e->view[1], m, w, h, pixels))
            || p->draw(p, (const char *)e->text, e->n, e->view[0], e->view[1], m, w, h, pixels))
        && cut(f, pixels, area, at->m, r))
        put_back(f, out, pixels, at->m, r);
    rt_free(pixels);
    rt_free(with);
}

// Masks

static bool in_fractions(const SvgTree *t, int node, const char *units, bool otherwise)
{
    SvgStr v;
    return svg_attr(t, node, units, &v) ? same(v.s, v.n, "objectBoundingBox") : otherwise;
}

// x, y, width and height of a mask or a pattern: lengths, or fractions of a box
static void area_of(const SvgTree *t, int node, const SvgView *view, const SvgBox *box, const double usual[4], double r[4])
{
    static const char *const names[4] = { "x", "y", "width", "height" };
    static const SvgView one = { 1, 1 };
    const SvgView *of = box ? &one : view;
    for (int k = 0; k < 4; k++) {
        SvgStr v;
        svg_attr(t, node, names[k], &v);
        r[k] = k & 1 ? svg_down(of, v, usual[k] * of->h) : svg_across(of, v, usual[k] * of->w);
    }
    if (box) {
        double w = box->x1 - box->x0, h = box->y1 - box->y0;
        r[0] = box->x0 + r[0] * w, r[1] = box->y0 + r[1] * h, r[2] *= w, r[3] *= h;
    }
}

static void linear(uint8_t table[256]) // sRGB's values as amounts of light
{
    for (int i = 0; i < 256; i++) {
        double v = i / 255.0;
        table[i] = (uint8_t)((v <= 0.04045 ? v / 12.92 : rt_pow((v + 0.055) / 1.055, 2.4)) * 255 + 0.5);
    }
}

static void take_mask(uint8_t *to, const uint8_t *mask, size_t n, bool alpha, bool light)
{
    uint8_t table[256];
    if (light)
        linear(table);
    for (size_t i = 0; i < n; i++, to += 4, mask += 4) {
        uint32_t v = mask[3];
        if (!v) {
            memset(to, 0, 4);
            continue;
        }
        if (!alpha) {
            uint32_t c[3];
            for (int k = 0; k < 3; k++)
                c[k] = !light ? mask[k] : times(table[RT_MIN((mask[k] * 255u + v / 2) / v, 255u)], v);
            v = (c[2] * 13933 + c[1] * 46871 + c[0] * 4732 + 32768) >> 16; // (0.2126, 0.7152, 0.0722)
        }
        for (int k = 0; k < 4; k++)
            to[k] = (uint8_t)times(to[k], v);
    }
}

static void plain(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look);

static void write_children(Fx *f, SvgBuf *out, int node, const Where *at)
{
    for (int i = f->t.node[node].child; i >= 0 && !f->failed; i = f->t.node[i].next)
        write(f, out, i, at);
}

// false: the mask is none, and the element's drawn as if it had none
static bool masked(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look)
{
    static const double usual[4] = { -0.1, -0.1, 1.2, 1.2 };
    SvgTree *t = &f->t;
    int mask = svg_by_url(t, look->v[P_MASK], NULL);
    if (mask < 0 || t->node[mask].kind != EL_MASK || t->node[mask].busy)
        return false;
    SvgLook of_mask;
    svg_look_at(t, mask, &of_mask);
    if (says(of_mask.v[P_DISPLAY], "none"))
        return false;
    bool area = in_fractions(t, mask, "maskUnits", true), content = in_fractions(t, mask, "maskContentUnits", false);
    SvgBox box = { 0 };
    if (area || content) {
        own_box(f, node, at, &box);
        if (!(box.x1 > box.x0 && box.y1 > box.y0)) // (of no size: there's nothing it could be a fraction of)
            return true;
    }
    double m[6], r[4];
    memcpy(m, at->m, sizeof(m));
    svg_own_transform(t, node, m);
    SvgView view;
    enter(f, node, at, m, &view);
    view = view_at(f, mask);
    area_of(t, mask, &view, area ? &box : NULL, usual, r);
    SvgBox on = { r[0], r[1], r[0] + r[2], r[1] + r[3], true };
    int px[4];
    if (!(r[2] > 0 && r[3] > 0) || !pixels_of(at, m, &on, 0, px))
        return true;

    Where one = *at;
    memcpy(one.clip, px, sizeof(px));
    SvgBuf b = { 0 };
    double before = f->put; // (pictures in what's drawn now have been read then)
    plain(f, &b, node, &one, look);
    uint8_t *pixels = draw(f, &b, at, px), *over = NULL;
    f->put = before;
    if (pixels) {
        Where in = inside(f, at, &of_mask);
        memcpy(in.m, m, sizeof(m));
        memcpy(in.clip, px, sizeof(px));
        in.view = view;
        Where its = in;
        svgbuf_puts(&b, "<clipPath id=\"gvg-area\">");
        put_rect(&b, r);
        svgbuf_puts(&b, "</clipPath><g clip-path=\"url(#gvg-area)\"><g");
        if (content) {
            double to[6] = { box.x1 - box.x0, 0, 0, box.y1 - box.y0, box.x0, box.y0 };
            put_transform(&b, to);
            svg_multiply(its.m, its.m, to);
        }
        svgbuf_put(&b, ">", 1);
        t->node[mask].busy = true;
        write_children(f, &b, mask, &its);
        t->node[mask].busy = false;
        svgbuf_puts(&b, "</g></g>");
        over = draw(f, &b, &in, px);
        f->put = before;
    }
    if (over) {
        take_mask(pixels, over, (size_t)(px[2] - px[0]) * (size_t)(px[3] - px[1]), says(of_mask.v[P_MASK_TYPE], "alpha"),
                  says(of_mask.v[P_MIXING], "linearrgb"));
        put_back(f, out, pixels, at->m, px);
    }
    rt_free(pixels);
    rt_free(over);
    return over != NULL;
}

// Patterns

typedef struct Pattern {
    int content;     // the one with what it shows
    double area[4];  // the tile, in the pattern's units
    double to[6];    // those to the shape's
    double inner[6]; // those of what it shows to the pattern's
    SvgView view;
} Pattern;

// What's true of a pattern, some of it said by those it links to; false: it paints nothing
static bool pattern_of(Fx *f, int node, const SvgBox *box, Pattern *p)
{
    static const char *const names[] = { "patternUnits", "patternContentUnits", "patternTransform", "viewBox",
                                         "preserveAspectRatio", "x", "y", "width", "height" };
    enum { UNITS, CONTENT, TRANSFORM, VIEWBOX, RATIO, AREA, ALL = AREA + 4 };
    static const double none[4], one[6] = { 1, 0, 0, 1, 0, 0 };
    SvgTree *t = &f->t;
    SvgStr v;
    int from[ALL], links = 0;
    for (int k = 0; k < ALL; k++)
        from[k] = -1;
    p->content = -1;
    for (int i = node; i >= 0 && links < 32 && t->node[i].kind == EL_PATTERN; i = svg_by_link(t, i), links++) {
        for (int k = 0; k < ALL; k++)
            if (from[k] < 0 && svg_attr(t, i, names[k], &v))
                from[k] = i;
        if (p->content < 0 && t->node[i].child >= 0)
            p->content = i;
    }
    if (p->content < 0 || t->node[p->content].busy)
        return false;
    bool area = from[UNITS] < 0 || in_fractions(t, from[UNITS], names[UNITS], true);
    bool content = from[CONTENT] >= 0 && in_fractions(t, from[CONTENT], names[CONTENT], false);
    if ((area || (content && from[VIEWBOX] < 0)) && !(box->x1 > box->x0 && box->y1 > box->y0))
        return false;
    for (int k = 0; k < 4; k++) {
        double r[4] = { area ? box->x0 : 0, area ? box->y0 : 0, 0, 0 };
        if (from[AREA + k] >= 0) {
            SvgView view = view_at(f, from[AREA + k]);
            area_of(t, from[AREA + k], &view, area ? box : NULL, none, r);
        }
        p->area[k] = r[k];
    }
    if (!(p->area[2] > 0 && p->area[3] > 0))
        return false;
    memcpy(p->to, one, sizeof(one));
    memcpy(p->inner, one, sizeof(one));
    if (from[TRANSFORM] >= 0 && svg_attr(t, from[TRANSFORM], names[TRANSFORM], &v))
        svg_transform(p->to, v.s, v.n);
    p->view = view_at(f, p->content);
    if (from[VIEWBOX] >= 0) {
        const SvgNode *n = &t->node[from[VIEWBOX]];
        Xml x = { .attrs = n->attrs, .attrs_end = n->attrs_end };
        double b[4];
        if (!svg_viewbox(&x, b))
            return false;
        v = (SvgStr) { NULL, 0 };
        if (from[RATIO] >= 0)
            svg_attr(t, from[RATIO], names[RATIO], &v);
        svg_fit(p->inner, b, p->area[2], p->area[3], v.s, v.n);
        p->view = (SvgView) { b[2], b[3] };
    } else if (content) {
        p->inner[0] = box->x1 - box->x0, p->inner[3] = box->y1 - box->y0;
    }
    p->inner[4] += p->area[0], p->inner[5] += p->area[1];
    return true;
}

// What a pattern shows, drawn in those pixels
static uint8_t *draw_pattern(Fx *f, const Pattern *p, const double m[6], const int r[4])
{
    SvgLook look;
    svg_look_at(&f->t, p->content, &look);
    Where none = { .view = p->view }, in = inside(f, &none, &look);
    memcpy(in.m, m, sizeof(in.m));
    memcpy(in.clip, r, sizeof(in.clip));
    SvgBuf b = { 0 };
    double before = f->put;
    f->t.node[p->content].busy = true;
    write_children(f, &b, p->content, &in);
    f->t.node[p->content].busy = false;
    uint8_t *pixels = draw(f, &b, &in, r);
    f->put = before;
    return pixels;
}

static const Tile *tile_of(Fx *f, const Pattern *p, const double m[6], int w, int h)
{
    for (size_t k = 0; k < ARRAY_COUNT(f->tile); k++) {
        const Tile *t = &f->tile[k];
        if (t->pixels && t->node == p->content && t->w == w && t->h == h && !memcmp(t->m, m, sizeof(t->m))
            && t->view.w == p->view.w && t->view.h == p->view.h)
            return t;
    }
    uint8_t *pixels = draw_pattern(f, p, m, (int[4]) { 0, 0, w, h });
    if (!pixels)
        return NULL;
    Tile *t = &f->tile[f->next_tile++ % (int)ARRAY_COUNT(f->tile)];
    rt_free(t->pixels);
    *t = (Tile) { .node = p->content, .w = w, .h = h, .view = p->view, .pixels = pixels };
    memcpy(t->m, m, sizeof(t->m));
    return t;
}

static int64_t below(double v) // the whole number at or under it
{
    int64_t i = (int64_t)RT_CLAMP(v, -1e15, 1e15);
    return i - (v < (double)i);
}

static double around(double v, int n) // the same place in the first tile: 0 to n
{
    v -= (double)n * (double)below(v / n);
    return v >= 0 && v < n ? v : 0;
}

// The tile over and over, in the pixels r of which `over` has something; from: pixels to the tile's
static void lay_out(uint8_t *over, const Tile *t, const double from[6], const int r[4])
{
    int w = r[2] - r[0], h = r[3] - r[1];
    double du = around(from[0], t->w), dv = around(from[1], t->h);
    for (int y = 0; y < h; y++) {
        double px = r[0] + 0.5, py = y + r[1] + 0.5;
        double u = around(from[0] * px + from[2] * py + from[4] - 0.5, t->w);
        double v = around(from[1] * px + from[3] * py + from[5] - 0.5, t->h);
        for (int x = 0; x < w; x++, over += 4, u += du, v += dv) {
            u -= u >= t->w ? t->w : 0, v -= v >= t->h ? t->h : 0;
            uint32_t a = over[3];
            if (!a)
                continue;
            int x0 = RT_MIN((int)u, t->w - 1), x1 = x0 + 1 == t->w ? 0 : x0 + 1;
            int y0 = RT_MIN((int)v, t->h - 1), y1 = y0 + 1 == t->h ? 0 : y0 + 1;
            uint32_t fu = (uint32_t)((u - x0) * 256 + 0.5), fv = (uint32_t)((v - y0) * 256 + 0.5);
            const uint8_t *up = t->pixels + (size_t)y0 * (size_t)t->w * 4, *low = t->pixels + (size_t)y1 * (size_t)t->w * 4;
            for (int k = 0; k < 4; k++) {
                uint32_t c = (up[x0 * 4 + k] * (256 - fu) + up[x1 * 4 + k] * fu) * (256 - fv)
                             + (low[x0 * 4 + k] * (256 - fu) + low[x1 * 4 + k] * fu) * fv;
                over[k] = (uint8_t)times((c + 32768) >> 16, a);
            }
        }
    }
}

// How far a stroke may go beyond its line
static double stroke_reach(const Where *at, const SvgLook *look)
{
    double wide = svg_along(&at->view, look->v[P_STROKE_WIDTH], 1), sharp = svg_along(&at->view, look->v[P_MITER], 4);
    if (look->v[P_VECTOR].n && !says(look->v[P_VECTOR], "none")) // (as wide on the screen, however large that is here)
        return wide > 0 ? 1e9 : 0;
    return wide * (says(look->v[P_JOIN], "round") || says(look->v[P_JOIN], "bevel") ? 0.75 : RT_MAX(sharp / 2, 0.75));
}

// The shape's fill or stroke (which: P_FILL or P_STROKE) painted with a pattern. at: in the shape's own units
static void paint(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look, int which, const Pattern *p,
                  const SvgBox *box)
{
    SvgBox all = *box;
    if (which == P_STROKE) {
        double more = stroke_reach(at, look);
        if (!(more > 0))
            return;
        all.x0 -= more, all.y0 -= more, all.x1 += more, all.y1 += more;
    }
    int r[4];
    if (!pixels_of(at, at->m, &all, 1, r))
        return;
    SvgBuf b = { 0 }; // where it is, and how much of it
    open_tag(f, &b, node, NULL, NO_ID | NO_TRANSFORM,
             BIT(P_FILL) | BIT(P_STROKE) | BIT(P_OPACITY) | BIT(P_CLIP) | BIT(P_MASK) | MARKS);
    svgbuf_puts(&b, which == P_FILL ? " fill=\"#fff\" stroke=\"none\"/>" : " fill=\"none\" stroke=\"#fff\"/>");
    uint8_t *pixels = draw(f, &b, at, r);
    if (!pixels)
        return;
    double m[6], back[6], from[6];
    svg_multiply(m, at->m, p->to);
    bool ok = svg_invert(back, m) && svg_invert(from, p->to);
    SvgBox there = { 0 }; // the shape, in the pattern's units
    if (ok)
        svg_box_map(&there, &all, from);
    const double *a = p->area;
    double ex = a[2] * 1e-6, ey = a[3] * 1e-6;
    if (ok && there.x0 >= a[0] - ex && there.y0 >= a[1] - ey && there.x1 <= a[0] + a[2] + ex
        && there.y1 <= a[1] + a[3] + ey) { // it's all in one tile: that can be drawn right where it goes
        svg_multiply(m, m, p->inner);
        uint8_t *over = draw_pattern(f, p, m, r);
        ok = over != NULL;
        for (size_t i = 0, n = (size_t)(r[2] - r[0]) * (size_t)(r[3] - r[1]) * 4; ok && i < n; i += 4) {
            uint32_t much = pixels[i + 3];
            for (size_t k = 0; k < 4; k++)
                pixels[i + k] = (uint8_t)times(over[i + k], much);
        }
        rt_free(over);
    } else if (ok) {
        double w = rt_sqrt(m[0] * m[0] + m[1] * m[1]) * a[2], h = rt_sqrt(m[2] * m[2] + m[3] * m[3]) * a[3];
        int tw = (int)RT_CLAMP(w + 0.999, 1.0, (double)TILE_MOST), th = (int)RT_CLAMP(h + 0.999, 1.0, (double)TILE_MOST);
        double to_tile[6] = { tw / a[2], 0, 0, th / a[3], -a[0] * tw / a[2], -a[1] * th / a[3] };
        svg_multiply(from, to_tile, back);
        svg_multiply(m, to_tile, p->inner);
        const Tile *t = tile_of(f, p, m, tw, th);
        ok = t != NULL;
        if (ok)
            lay_out(pixels, t, from, r);
    }
    if (ok)
        put_back(f, out, pixels, at->m, r);
    rt_free(pixels);
}

// Markers

// What a marker's units are where its line's are m's: they go into m. area: what of it shows. false: nothing
static bool marker_place(const SvgTree *t, int marker, const SvgView *view, double m[6], double area[4])
{
    static const char *const sides[2][3] = { { "left", "center", "right" }, { "top", "center", "bottom" } };
    SvgStr w, h, at[2], ratio;
    svg_attr(t, marker, "markerWidth", &w), svg_attr(t, marker, "markerHeight", &h);
    svg_attr(t, marker, "refX", &at[0]), svg_attr(t, marker, "refY", &at[1]);
    double size[2] = { svg_across(view, w, 3), svg_down(view, h, 3) }, box[4] = { 0, 0, size[0], size[1] }, ref[2];
    if (!(size[0] > 0 && size[1] > 0))
        return false;
    const SvgNode *n = &t->node[marker];
    Xml x = { .attrs = n->attrs, .attrs_end = n->attrs_end };
    double fit[6] = { 1, 0, 0, 1, 0, 0 };
    if (svg_attr(t, marker, "viewBox", &ratio)) {
        if (!svg_viewbox(&x, box))
            return false;
        svg_attr(t, marker, "preserveAspectRatio", &ratio);
        svg_fit(fit, box, size[0], size[1], ratio.s, ratio.n);
    }
    for (int k = 0; k < 2; k++) {
        ref[k] = k ? svg_down(view, at[k], 0) : svg_across(view, at[k], 0);
        for (int i = 0; i < 3; i++)
            if (says(at[k], sides[k][i]))
                ref[k] = box[k] + box[2 + k] * i / 2;
    }
    svg_multiply(m, m, (double[6]) { fit[0], 0, 0, fit[3], -fit[0] * ref[0], -fit[3] * ref[1] });
    area[0] = -fit[4] / fit[0], area[1] = -fit[5] / fit[3], area[2] = size[0] / fit[0], area[3] = size[1] / fit[3];
    return true;
}

// How far what's in an element goes, strokes and all; false: there's something in it that this doesn't know of
static bool reaches(Fx *f, int node, const SvgLook *from, const SvgView *view, const double m[6], SvgBox *b)
{
    static const SvgStr no_size[2];
    for (int i = f->t.node[node].child; i >= 0; i = f->t.node[i].next) {
        int kind = f->t.node[i].kind;
        if (kind < EL_GROUP)
            continue;
        if (kind == EL_USE || kind == EL_SVG || kind == EL_IMAGE || ++f->t.work > SVG_WORK_MOST)
            return false;
        SvgLook look;
        svg_look(&f->t, i, from, &look);
        double to[6];
        memcpy(to, m, sizeof(to));
        svg_own_transform(&f->t, i, to);
        if (kind == EL_GROUP) {
            if (!reaches(f, i, &look, view, to, b))
                return false;
            continue;
        }
        SvgBox own = { 0 };
        svg_box(&f->t, i, view, no_size, &own);
        if (look.v[P_STROKE].n && !says(look.v[P_STROKE], "none")) {
            const Where at = { .view = *view };
            double more = stroke_reach(&at, &look);
            own.x0 -= more, own.y0 -= more, own.x1 += more, own.y1 += more;
        }
        svg_box_map(b, &own, to);
    }
    return true;
}

static bool fits(Fx *f, int marker, const SvgLook *look, const SvgView *view, const double area[4])
{
    SvgBox b = { 0 };
    double little = (area[2] + area[3]) * 1e-6;
    return reaches(f, marker, look, view, (double[6]) { 1, 0, 0, 1, 0, 0 }, &b)
           && (!b.any || (b.x0 >= area[0] - little && b.y0 >= area[1] - little && b.x1 <= area[0] + area[2] + little
                          && b.y1 <= area[1] + area[3] + little));
}

// Some text with context-fill and context-stroke in it put as the shape has them
static void put_with_paints(SvgBuf *out, const char *s, size_t n, const SvgStr paint[2])
{
    const char *end = s + n, *done = s;
    for (; paint[0].n && s + 12 < end; s++) {
        if (*s != 'c')
            continue;
        size_t left = (size_t)(end - s);
        int k = str_starts(s, left, "context-fill") ? 0 : str_starts(s, left, "context-stroke") ? 1 : -1;
        if (k < 0)
            continue;
        svgbuf_put(out, done, (size_t)(s - done));
        svgbuf_put(out, paint[k].s, paint[k].n);
        done = s + (k ? 14 : 12), s = done - 1;
    }
    svgbuf_put(out, done, (size_t)(end - done));
}

// What shows a marker (look NULL: its <clipPath> only): the number of what was made for it, or -1
static int marker_made(Fx *f, int marker, const double area[4], const SvgStr paint[2], const SvgLook *look)
{
    for (int i = f->made_n - 1; i >= 0 && i >= f->made_n - 64; i--) {
        const Made *m = &f->made[i];
        bool it = m->marker == marker;
        for (int k = 0; k < 2 && it; k++)
            it = m->paint[k].n == paint[k].n && !memcmp(m->paint[k].s, paint[k].s, paint[k].n);
        if (it)
            return i;
    }
    int which;
    Made *m = make(f, &which);
    if (!m)
        return -1;
    m->marker = marker, m->paint[0] = paint[0], m->paint[1] = paint[1];
    put_made(&m->text, "<clipPath id=\"", 'c', which, "\">");
    put_rect(&m->text, area);
    svgbuf_puts(&m->text, "</clipPath>");
    if (look) {
        put_made(&m->text, "<g id=\"", 'm', which, "\"");
        put_look(&m->text, look, true);
        svgbuf_put(&m->text, ">", 1);
        const SvgNode *n = &f->t.node[marker];
        put_with_paints(&m->text, n->inner, (size_t)(n->inner_end - n->inner), paint);
        svgbuf_puts(&m->text, "</g>");
    }
    return which;
}

static SvgStr as_colour(const SvgLook *look, int which) // (what currentColor is there, too)
{
    SvgStr v = look->v[which];
    if (says(v, "currentcolor"))
        v = look->v[P_COLOR], which = P_COLOR;
    return v.n ? v : at_first(which);
}

static bool has_context(const SvgNode *n)
{
    for (const char *s = n->inner; s + 12 < n->inner_end; s++)
        if (*s == 'c' && !memcmp(s, "context-", 8))
            return true;
    return false;
}

static double angle(const char *s, size_t n)
{
    double v;
    const char *p = s;
    if (!n || !svg_number(&p, s + n, &v))
        return 0;
    n -= (size_t)(p - s);
    return v * (str_is(p, n, "rad") ? 1 : str_is(p, n, "grad") ? RT_PI / 200 : str_is(p, n, "turn") ? 2 * RT_PI : RT_PI / 180);
}

static void put_markers(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look)
{
    SvgTree *t = &f->t;
    int count;
    SvgVertex *v = svg_vertices(t, node, &at->view, &count);
    double wide = svg_along(&at->view, look->v[P_STROKE_WIDTH], 1);
    for (int k = P_START; k <= P_END && v; k++) {
        int marker = marker_of(f, look->v[k]), from = k == P_START ? 0 : k == P_MID ? 1 : count - 1;
        int to = k == P_START ? 1 : k == P_MID ? count - 1 : count;
        if (marker < 0 || t->node[marker].busy || from >= to)
            continue;
        SvgStr units, orient, paint[2] = { { NULL, 0 }, { NULL, 0 } };
        double own[6] = { 1, 0, 0, 1, 0, 0 }, area[4];
        SvgView view = view_at(f, marker);
        svg_attr(t, marker, "markerUnits", &units), svg_attr(t, marker, "orient", &orient);
        if (!same(units.s, units.n, "userSpaceOnUse"))
            own[0] = own[3] = wide;
        if (!(own[0] > 0) || !marker_place(t, marker, &view, own, area))
            continue;
        bool turns = orient.n && str_starts(orient.s, orient.n, "auto"), back = says(orient, "auto-start-reverse");
        SvgLook its;
        svg_look_at(t, marker, &its);
        Where in = inside(f, at, &its);
        bool clip = !says(its.v[P_OVERFLOW], "visible") && !says(its.v[P_OVERFLOW], "auto")
                    && !fits(f, marker, &its, &at->view, area); // (a clip costs much more than what's in it)
        double layer = (at->m[0] * at->m[3] - at->m[1] * at->m[2]) * (own[0] * own[3] - own[1] * own[2]) * area[2] * area[3];
        layer = clip ? 49152 + 1.3 * RT_MAX(layer, -layer) : 0; // (bytes for each, as measured: some for a clip, more if large)
        bool written = t->node[marker].below || in.effects; // (each time, then: it's to be drawn where it is)
        Context context = { 0 };
        if (has_context(&t->node[marker])) {
            for (int c = 0, pattern; c < 2; c++) {
                paint[c] = as_colour(look, c ? P_STROKE : P_FILL);
                in_context(&paint[c], at->context);
                written |= odd_paint(f, paint[c], &pattern, NULL);
                context.paint[c] = paint[c];
            }
            memcpy(context.m, at->m, sizeof(context.m));
            svg_box(t, node, &at->view, at->size, &context.box);
            in.context = &context, in.effects = true;
        } else {
            in.context = NULL;
        }
        const SvgNode *n = &t->node[marker];
        size_t length = (size_t)(n->inner_end - n->inner);
        bool copied = !written && length < COPY_MOST; // (Direct2D's time for a <use> grows with how many there are)
        int which = marker_made(f, marker, area, paint, written || copied ? NULL : &its);
        if (written || copied) {
            svgbuf_puts(out, "<g");
            put_look(out, &its, true);
            svgbuf_puts(out, ">");
        }
        for (int i = from; i < to && which >= 0 && !f->failed && f->markers < MARKERS_MOST && f->clipped < CLIPPED_MOST; i++) {
            f->markers += 1 + (int)RT_MIN(length, 2048) / 256 + (clip ? 8 : 0);
            f->clipped += layer;
            if (++t->work > SVG_WORK_MOST)
                f->failed = true;
            if (!(i & 255) && rt_now_hns() - f->start > TIME_MOST)
                break;
            double a = turns ? v[i].turn + (back && k == P_START ? RT_PI : 0) : angle(orient.s, orient.n);
            double m[6] = { rt_cos(a), rt_sin(a), -rt_sin(a), rt_cos(a), v[i].x, v[i].y };
            svg_multiply(m, m, own);
            svgbuf_puts(out, "<g");
            put_transform(out, m);
            if (clip)
                put_made(out, " clip-path=\"url(#", 'c', which, ")\"");
            put_opacity(out, svg_opacity(&its, P_OPACITY), true);
            if (written) {
                svg_multiply(in.m, at->m, m);
                t->node[marker].busy = true;
                write_children(f, out, marker, &in);
                t->node[marker].busy = false;
            } else if (copied) {
                put_with_paints(out, n->inner, length, paint);
            } else {
                put_made(out, "<use xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href=\"#", 'm', which, "\"/>");
            }
            svgbuf_puts(out, "</g>");
        }
        if (written || copied)
            svgbuf_puts(out, "</g>");
    }
    rt_free(v);
}

// Elements

static const uint8_t paints[2] = { P_FILL, P_STROKE };

// The fill or the stroke alone, as see-through as it is
static void thin_one(Fx *f, SvgBuf *out, int node, int k, double much, SvgStr v)
{
    svgbuf_puts(out, "<g");
    put_opacity(out, much, true);
    open_tag(f, out, node, NULL, NO_ID | NO_TRANSFORM,
             BIT(P_OPACITY) | BIT(P_CLIP) | BIT(P_MASK) | MARKS | BIT(P_FILL) | BIT(P_STROKE)
                 | BIT(k ? P_STROKE_OPACITY : P_FILL_OPACITY));
    put_attr(out, svg_prop_names[paints[k]], v);
    put_attr(out, svg_prop_names[paints[!k]], at_first(P_STROKE)); // (none)
    put_attr(out, k ? "stroke-opacity" : "fill-opacity", at_first(P_FILL_OPACITY)); // (1)
    svgbuf_puts(out, "/></g>");
}

// An <image> that has a drawing in it
static void embedded(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look)
{
    double r[4];
    if (says(look->v[P_VISIBILITY], "hidden") || says(look->v[P_VISIBILITY], "collapse")
        || !svg_picture_place(&f->t, node, &at->view, r))
        return;
    Where in = *at;
    SvgStr v;
    svg_own_transform(&f->t, node, in.m);
    svgbuf_puts(out, "<g");
    if (svg_attr(&f->t, node, "transform", &v))
        put_attr(out, "transform", v);
    put_clip(f, out, look->v[P_CLIP], node, at, &(SvgBox) { r[0], r[1], r[0] + r[2], r[1] + r[3], true });
    put_opacity(out, svg_opacity(look, P_OPACITY), true);
    put_embedded(f, out, node, &in, r);
    svgbuf_puts(out, "</g>");
}

static void shape(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look)
{
    int kind = f->t.node[node].kind, pattern[2];
    if (kind == EL_IMAGE && svg_picture(&f->t, node)) {
        embedded(f, out, node, at, look);
        return;
    }
    SvgStr instead[2] = { { NULL, 0 }, { NULL, 0 } }, v;
    bool odd[2], marks = false, thin = false, borrowed[2];
    SvgStr has[2];
    double much[2] = { 1, 1 }, whole = svg_opacity(look, P_OPACITY);
    for (int k = 0; k < 2; k++) {
        has[k] = look->v[paints[k]];
        borrowed[k] = in_context(&has[k], at->context);
        odd[k] = odd_paint(f, has[k], &pattern[k], &instead[k]);
        if (!odd[k] && is_url(has[k])) // (a gradient)
            much[k] = svg_opacity(look, k ? P_STROKE_OPACITY : P_FILL_OPACITY), thin |= whole < 1 || much[k] < 1;
    }
    for (int k = P_START; k <= P_END && kind >= EL_PATH && kind <= EL_POLYGON; k++)
        marks |= marker_of(f, look->v[k]) >= 0;
    if (kind == EL_IMAGE || (!odd[0] && !odd[1] && !borrowed[0] && !borrowed[1] && !marks && !thin) || says(look->v[P_VISIBILITY], "hidden")
        || says(look->v[P_VISIBILITY], "collapse")) {
        open_tag(f, out, node, NULL, NO_ID, BIT(P_MASK) | MARKS | BIT(P_FILTER) | (at->bare ? BIT(P_CLIP) | BIT(P_OPACITY) : 0));
        svgbuf_puts(out, "/>");
        return;
    }
    SvgBox box = { 0 };
    svg_box(&f->t, node, &at->view, at->size, &box);
    Where in = *at;
    svg_own_transform(&f->t, node, in.m);
    size_t before = out->n;
    svgbuf_puts(out, "<g");
    if (svg_attr(&f->t, node, "transform", &v))
        put_attr(out, "transform", v);
    put_clip(f, out, look->v[P_CLIP], node, at, &box);
    put_opacity(out, whole, true);
    size_t nothing = out->n;
    Pattern p[2];
    for (int k = 0; k < 2; k++) {
        const Context *c = borrowed[k] ? at->context : NULL;
        double back[6];
        if (pattern[k] >= 0 && !pattern_of(f, pattern[k], c ? &c->box : &box, &p[k]))
            pattern[k] = -1;
        if (pattern[k] >= 0 && c && svg_invert(back, in.m)) { // (it goes on from the line to what's on it)
            svg_multiply(back, back, c->m);
            svg_multiply(p[k].to, back, p[k].to);
        }
    }
    const SvgStr gradient = has[1];
    if (pattern[0] >= 0)
        paint(f, out, node, &in, look, P_FILL, &p[0], &box);
    if (much[0] < 1)
        thin_one(f, out, node, 0, much[0], has[0]);
    bool rest = false; // (what's painted as Direct2D knows how to)
    for (int k = 0; k < 2; k++) {
        if (odd[k] || much[k] < 1)
            has[k] = odd[k] && pattern[k] < 0 ? instead[k] : at_first(P_STROKE); // (none)
        if (!has[k].n)
            has[k] = at_first(odd[k] ? P_STROKE : paints[k]);
        rest |= !says(has[k], "none");
    }
    if (rest) {
        open_tag(f, out, node, NULL, NO_ID | NO_TRANSFORM,
                 BIT(P_OPACITY) | BIT(P_CLIP) | BIT(P_MASK) | MARKS | BIT(P_FILL) | BIT(P_STROKE));
        put_attr(out, "fill", has[0]);
        put_attr(out, "stroke", has[1]);
        svgbuf_puts(out, "/>");
    }
    if (pattern[1] >= 0)
        paint(f, out, node, &in, look, P_STROKE, &p[1], &box);
    if (much[1] < 1)
        thin_one(f, out, node, 1, much[1], gradient);
    if (marks)
        put_markers(f, out, node, &in, look);
    svgbuf_puts(out, "</g>");
    if (out->n == nothing + 4) // (</g> alone)
        out->n = before;
}

// Filters

typedef struct Drawer { // what's drawn for svgfilter.c
    SvgFilterDraw d;    // (first)
    Fx *f;
    int node;
    const Where *at;
    const SvgLook *look;
    double local[6]; // the element's units to those around it (the root's: those inside it to its own)
    bool inside;     // (the root's: what's in it is filtered, inside it)
} Drawer;

static bool filter_late(SvgFilterDraw *d)
{
    Fx *f = ((Drawer *)d)->f;
    return f->failed || rt_now_hns() - f->start >= TIME_MOST || f->put >= PUT_MOST;
}

static uint8_t *filter_draw(SvgFilterDraw *d, int node, const double area[4], const double m[6], const int r[4])
{
    Drawer *g = (Drawer *)d;
    Fx *f = g->f;
    SvgTree *t = &f->t;
    Where at = *g->at;
    SvgBuf b = { 0 };
    double before = f->put; // (pictures in what's drawn now have been read then)
    memcpy(at.clip, r, sizeof(at.clip));
    at.size[0] = at.size[1] = (SvgStr) { NULL, 0 };
    if (node < 0) { // (the element, as if it had none of these)
        SvgLook look = *g->look;
        look.v[P_FILTER] = look.v[P_CLIP] = look.v[P_MASK] = look.v[P_OPACITY] = (SvgStr) { NULL, 0 };
        double back[6];
        if (!svg_invert(back, g->local))
            return NULL;
        svg_multiply(at.m, m, g->inside ? g->local : back);
        at.bare = !g->inside;
        memcpy(at.size, g->at->size, sizeof(at.size));
        if (g->inside)
            write_children(f, &b, g->node, &at);
        else
            plain(f, &b, g->node, &at, &look);
    } else {
        SvgStr link = { NULL, 0 }, ratio;
        Xml x = { .attrs = t->node[node].attrs, .attrs_end = t->node[node].attrs_end };
        xml_attr(&x, "href", &link.s, &link.n); // (with its prefix or without)
        str_trim(&link.s, &link.n);
        int to = link.n && *link.s == '#' ? svg_by_id(t, link.s + 1, link.n - 1) : -1;
        memcpy(at.m, m, sizeof(at.m));
        if (to > 0 && t->node[to].kind >= EL_GROUP && !t->node[to].busy) { // (where it is, moved to the area's corner)
            SvgLook around;
            svg_look_at(t, t->node[to].parent, &around);
            at.look = &around, at.effects = hands_down(f, &around), at.context = NULL, at.bare = false;
            at.view = view_at(f, to);
            svg_multiply(at.m, at.m, (double[6]) { 1, 0, 0, 1, area[0], area[1] });
            t->node[to].busy = true;
            write(f, &b, to, &at);
            t->node[to].busy = false;
            uint8_t *pixels = draw(f, &b, &at, r);
            f->put = before;
            return pixels;
        }
        if (to >= 0 || !link.n)
            return NULL;
        if (svg_data_is_svg(link)) {
            put_embedded(f, &b, node, &at, area);
        } else {
            svgbuf_puts(&b, "<image");
            put_rect_attrs(&b, area);
            if (svg_attr(t, node, "preserveAspectRatio", &ratio))
                put_attr(&b, "preserveAspectRatio", ratio);
            put_attr(&b, "xlink:href", link);
            svgbuf_puts(&b, " xmlns:xlink=\"http://www.w3.org/1999/xlink\"/>");
        }
    }
    uint8_t *pixels = draw(f, &b, &at, r);
    f->put = before;
    return pixels;
}

// false: it's drawn as if it had no filter. inner: for the root, where what's in it is (what its filter makes is put in
// it, after its first tag, which has its clip and opacity). The root's filter is in the units of the page it's on, as Edge
// has it, not those of its viewBox: an inner <svg>'s is in those of its viewBox
static bool filtered(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look, const Where *inner)
{
    SvgTree *t = &f->t;
    Drawer g = { .d = { filter_draw, filter_late }, .f = f, .node = node, .at = inner ? inner : at, .look = look,
                 .local = { 1, 0, 0, 1, 0, 0 }, .inside = inner != NULL };
    if ((!node && !inner) || t->node[node].filtering || f->unfiltered >= FAILS_MOST || filter_late(&g.d))
        return false;
    SvgView view;
    double m[6], back[6];
    SvgBox box = { 0 };
    if (!inner)
        svg_own_transform(t, node, g.local);
    enter(f, node, at, g.local, &view);
    if (inner) {
        memcpy(m, at->m, sizeof(m));
        svg_box(t, node, &at->view, at->size, &box);
    } else {
        svg_multiply(m, at->m, g.local);
        own_box(f, node, at, &box);
    }
    if (!svg_invert(back, g.local))
        return false;
    SvgFiltered got;
    t->node[node].filtering = true;
    int done = svg_filter(t, look->v[P_FILTER], as_colour(look, P_COLOR), &box, &f->view, m, at->clip, &g.d, &got);
    t->node[node].filtering = false;
    if (done == SVG_UNFILTERED || done == SVG_FILTER_FAILED) {
        f->unfiltered += done == SVG_FILTER_FAILED;
        rt_free(got.pixels);
        return false;
    }
    if (got.pixels && inner) {
        svg_multiply(back, back, got.back); // (into the root)
        put_picture(f, out, got.pixels, back, got.r);
    } else if (got.pixels) {
        svgbuf_puts(out, "<g");
        put_transform(out, g.local);
        put_clip(f, out, look->v[P_CLIP], node, at, &box);
        put_opacity(out, svg_opacity(look, P_OPACITY), true);
        put_picture(f, out, got.pixels, got.back, got.r);
        svgbuf_puts(out, "</g>");
    }
    rt_free(got.pixels);
    return true;
}

// An element without its mask
static void plain(Fx *f, SvgBuf *out, int node, const Where *at, const SvgLook *look)
{
    SvgTree *t = &f->t;
    SvgNode *n = &t->node[node];
    if (look->v[P_FILTER].n && !at->bare && filtered(f, out, node, at, look, NULL))
        return;
    Where in = inside(f, at, look);
    if (n->kind == EL_USE) {
        int to = svg_by_link(t, node);
        if (to < 0 || t->node[to].kind < EL_GROUP || n->busy || !(t->node[to].below || in.effects)) {
            open_tag(f, out, node, NULL, 0, BIT(P_MASK) | BIT(P_FILTER) | (at->bare ? BIT(P_CLIP) | BIT(P_OPACITY) : 0));
            svgbuf_puts(out, "/>");
            return;
        }
        double m[6] = { 1, 0, 0, 1, 0, 0 };
        svg_own_transform(t, node, m);
        enter(f, node, at, m, &in.view);
        svg_multiply(in.m, in.m, m);
        open_tag(f, out, node, "g", NO_ID | NO_TRANSFORM | NO_PLACE | NO_SIZE | NO_LINK,
                 BIT(P_MASK) | BIT(P_CLIP) | BIT(P_OPACITY) | BIT(P_FILTER));
        put_transform(out, m);
        put_clip(f, out, look->v[P_CLIP], node, at, NULL);
        put_opacity(out, svg_opacity(look, P_OPACITY), true);
        if (t->node[to].kind == EL_SVG)
            svg_attr(t, node, "width", &in.size[0]), svg_attr(t, node, "height", &in.size[1]);
        n->busy = true;
        write(f, out, to, &in);
        n->busy = false;
        svgbuf_puts(out, "</g>");
    } else if (n->kind == EL_GROUP || n->kind == EL_SVG) {
        svg_own_transform(t, node, in.m);
        enter(f, node, at, in.m, &in.view);
        SvgStr turned;
        bool sized = n->kind == EL_SVG && (at->size[0].n || at->size[1].n);
        bool moved = n->kind == EL_SVG && node && svg_attr(t, node, "transform", &turned);
        if (moved) { // (Direct2D doesn't take it from an <svg>)
            svgbuf_puts(out, "<g");
            put_attr(out, "transform", turned);
            svgbuf_puts(out, ">");
        }
        open_tag(f, out, node, NULL, node ? NO_ID | (sized ? NO_SIZE : 0) | (moved ? NO_TRANSFORM : 0) : 0,
                 BIT(P_MASK) | BIT(P_CLIP) | BIT(P_OPACITY) | BIT(P_FILTER));
        put_clip(f, out, look->v[P_CLIP], node, at, NULL);
        for (int k = 0; k < 2 && sized; k++) {
            SvgStr v = at->size[k];
            if (v.n || svg_attr(t, node, k ? "height" : "width", &v))
                put_attr(out, k ? "height" : "width", v);
        }
        put_opacity(out, svg_opacity(look, P_OPACITY), true);
        if (node || !look->v[P_FILTER].n || at->bare || !filtered(f, out, node, at, look, &in))
            write_children(f, out, node, &in);
        if (node) // (svg_effects closes the root)
            close_tag(f, out, node);
        if (moved)
            svgbuf_puts(out, "</g>");
    } else {
        shape(f, out, node, at, look);
    }
}

static void write(Fx *f, SvgBuf *out, int node, const Where *at)
{
    SvgTree *t = &f->t;
    const SvgNode *n = &t->node[node];
    if (++t->work > SVG_WORK_MOST || out->failed)
        f->failed = true;
    if (f->failed)
        return;
    SvgLook look;
    bool as_is = n->kind < EL_GROUP || !(n->below || at->effects || at->size[0].n || at->size[1].n)
                 || t->deep >= SVG_DEEP_MOST - 16; // (with some left for how large things are)
    if (!as_is)
        svg_look(t, node, at->look, &look);
    if (as_is || says(look.v[P_DISPLAY], "none")) {
        svgbuf_put(out, n->from, (size_t)(n->to - n->from));
        return;
    }
    t->deep++;
    if (!look.v[P_MASK].n || !masked(f, out, node, at, &look))
        plain(f, out, node, at, &look);
    t->deep--;
}

// The xmlns attributes there are, each name's first
static void gather_spaces(Fx *f)
{
    SvgStr seen[32];
    int n = 0;
    for (int i = 0; i < f->t.count; i++) {
        const SvgNode *node = &f->t.node[i];
        Xml x = { .attrs = node->attrs, .attrs_end = node->attrs_end };
        XmlAttr a = { 0 };
        while (n < (int)ARRAY_COUNT(seen) && xml_attr_next(&x, &a)) {
            bool first = !i && a.name[-1] != ':' && same(a.name, a.name_len, "xmlns");
            bool prefix = a.name[-1] == ':' && a.name - node->attrs > 6 && !memcmp(a.name - 6, "xmlns:", 6);
            for (int k = 0; k < n; k++)
                prefix = prefix && (seen[k].n != a.name_len || memcmp(seen[k].s, a.name, a.name_len));
            if (!first && !prefix)
                continue;
            svgbuf_puts(&f->spaces, prefix ? " xmlns:" : " ");
            svgbuf_put(&f->spaces, a.name, (size_t)(RT_MIN(a.v + a.n + 1, node->attrs_end) - a.name));
            if (prefix)
                seen[n++] = (SvgStr) { a.name, a.name_len };
        }
    }
}

// Whether there may be anything to do: something's linked to as a mask, a paint or the like, there's a filter, there's an
// <svg> in another, or a drawing in an <image>
static bool may_have(const char *s, size_t n)
{
    int roots = 0;
    for (const char *end = s + n; s + 6 < end && roots < 2; s++) {
        if ((*s == 'u' && !memcmp(s, "url(", 4)) || (*s == 'f' && !memcmp(s, "filter", 6))
            || ((*s | 32) == 's' && str_starts(s, (size_t)(end - s), "svg+xml")))
            return true;
        roots += (*s == '<' || *s == ':') && !memcmp(s + 1, "svg", 3) && s[4] <= ' ';
    }
    return roots > 1;
}

// svg_effects, with m taking its units to pixels. around: the drawing it's in (NULL: none)
static uint8_t *effects(const uint8_t *xml, size_t size, double view_w, double view_h, const double m[6], int w, int h,
                        const SvgPainter *painter, const Fx *around, size_t *out_size)
{
    const char *text = (const char *)xml;
    *out_size = 0;
    Fx *f = may_have(text, size) ? rt_alloc(sizeof(Fx)) : NULL;
    if (!f)
        return NULL;
    SvgBuf out = { 0 };
    if (svg_tree(&f->t, text, size) && f->t.node[0].below) {
        f->painter = painter;
        f->view = (SvgView) { view_w, view_h };
        f->start = around ? around->start : rt_now_hns();
        f->put = around ? around->put : 0;
        f->deep = around ? around->deep + 1 : 0;
        gather_spaces(f);
        const SvgLook none = { 0 };
        Where at = { .view = { view_w, view_h }, .look = &none, .clip = { 0, 0, w, h } };
        SvgLook look;
        memcpy(at.m, m, sizeof(at.m));
        svg_look(&f->t, 0, &none, &look);
        svgbuf_put(&out, text, (size_t)(f->t.node[0].from - text));
        plain(f, &out, 0, &at, &look);
        svgbuf_puts(&out, "<defs>");
        for (int i = 0; i < f->made_n; i++)
            svgbuf_put(&out, f->made[i].text.d, f->made[i].text.n);
        svgbuf_puts(&out, "</defs>");
        close_tag(f, &out, 0);
    }
    for (int i = 0; i < f->made_n; i++) {
        out.failed |= f->made[i].text.failed;
        rt_free(f->made[i].text.d);
    }
    for (size_t k = 0; k < ARRAY_COUNT(f->tile); k++)
        rt_free(f->tile[k].pixels);
    for (size_t k = 0; k < ARRAY_COUNT(f->embedded); k++)
        rt_free(f->embedded[k].text);
    if (f->failed || out.failed || !out.n) {
        rt_free(out.d);
        out = (SvgBuf) { 0 };
    }
    rt_free(f->made);
    rt_free(f->spaces.d);
    svg_tree_free(&f->t);
    rt_free(f);
    *out_size = out.n;
    return (uint8_t *)out.d;
}

uint8_t *svg_effects(const uint8_t *xml, size_t size, double view_w, double view_h, double scale, int w, int h,
                     const SvgPainter *painter, size_t *out_size)
{
    return effects(xml, size, view_w, view_h, (double[6]) { scale, 0, 0, scale, 0, 0 }, w, h, painter, NULL, out_size);
}
