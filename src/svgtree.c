// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgtree.c - an SVG's elements. See svgtree.h.
#include "svgtree.h"

#define MAX_NODES (1 << 22)
#define MAX_DEPTH 256 // (Direct2D takes no more)

const char *const svg_prop_names[PROPS] = {
    "fill", "fill-opacity", "fill-rule", "stroke", "stroke-width", "stroke-opacity", "stroke-linecap", "stroke-linejoin",
    "stroke-miterlimit", "stroke-dasharray", "stroke-dashoffset", "clip-rule", "color", "visibility", "color-interpolation",
    "marker-start", "marker-mid", "marker-end", "color-interpolation-filters", "opacity", "clip-path", "mask", "mask-type",
    "display", "overflow", "vector-effect", "marker", "filter", "flood-color", "flood-opacity", "lighting-color"
};
const char *const svg_prop_first[P_HANDED_DOWN] = {
    "black", "1", "nonzero", "none", "1", "1", "butt", "miter", "4", "none", "0", "nonzero", "black", "visible", "sRGB",
    "none", "none", "none", "linearRGB"
};

int svg_prop(const char *name, size_t n)
{
    for (int k = 0; k < PROPS; k++)
        if (str_is(name, n, svg_prop_names[k]))
            return k;
    return str_is(name, n, "mask-image") || str_is(name, n, "-webkit-mask") || str_is(name, n, "-webkit-mask-image")
               ? P_MASK
               : -1;
}

// The tree

static uint32_t hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h ^ h >> 15;
}

static Xml as_xml(const SvgNode *n)
{
    return (Xml) { .name = n->name, .name_len = n->name_n, .attrs = n->attrs, .attrs_end = n->attrs_end, .opens = true };
}

static uint8_t kind_of(const Xml *x)
{
    static const struct {
        const char *name;
        uint8_t kind;
    } known[] = { { "g", EL_GROUP }, { "path", EL_PATH }, { "use", EL_USE }, { "rect", EL_RECT }, { "svg", EL_SVG },
                  { "circle", EL_CIRCLE }, { "line", EL_LINE }, { "polyline", EL_POLYLINE }, { "polygon", EL_POLYGON },
                  { "ellipse", EL_ELLIPSE }, { "image", EL_IMAGE }, { "mask", EL_MASK }, { "pattern", EL_PATTERN },
                  { "marker", EL_MARKER }, { "clipPath", EL_CLIP }, { "linearGradient", EL_GRADIENT },
                  { "radialGradient", EL_GRADIENT }, { "filter", EL_FILTER } };
    for (size_t k = 0; k < ARRAY_COUNT(known); k++)
        if (xml_is(x, known[k].name))
            return known[k].kind;
    return EL_OTHER;
}

static const char *start_of(const Xml *x) // ('<', before the name and its prefix)
{
    const char *p = x->name;
    while (*p != '<')
        p--;
    return p;
}

static bool has(const char *s, const char *end, const char *what)
{
    size_t n = rt_strlen(what);
    for (; s + n < end; s++)
        if (*s == *what && !memcmp(s, what, n))
            return true;
    return false;
}

static bool is_gradient(const SvgTree *t, SvgStr v)
{
    int to = v.n && str_starts(v.s, v.n, "url(") ? svg_by_url(t, v, NULL) : -1;
    return to >= 0 && t->node[to].kind == EL_GRADIENT;
}

// Whether it may make a gradient see-through, which Direct2D passes over. loose: some are handed down to who knows whom
static bool thins(const SvgTree *t, const SvgNode *n, const SvgLook *look, bool loose)
{
    bool own = svg_opacity(look, P_OPACITY) < 1;
    bool down = svg_opacity(look, P_FILL_OPACITY) < 1 || svg_opacity(look, P_STROKE_OPACITY) < 1;
    if (n->kind <= EL_USE)
        return down || (own && n->kind != EL_USE && n->kind >= EL_GROUP);
    return (own || down) && (loose || is_gradient(t, look->v[P_FILL]) || is_gradient(t, look->v[P_STROKE]));
}

static SvgStr link_of(const SvgTree *t, int node) // (with its prefix or without: svgstyle.c leaves one of them)
{
    Xml x = as_xml(&t->node[node]);
    SvgStr v;
    xml_attr(&x, "href", &v.s, &v.n);
    return v;
}

// Which elements have something in them that svgeffect.c has to see to, here or where they link to
static void mark(SvgTree *t)
{
    bool uses = false, gradients = false, loose = false;
    for (int i = 0; i < t->count; i++)
        gradients |= t->node[i].kind == EL_GRADIENT;
    for (int i = 0; i < t->count && gradients && !loose; i++) {
        const SvgNode *n = &t->node[i];
        if (n->kind < EL_GROUP || n->kind > EL_USE || !has(n->attrs, n->attrs_end, "url("))
            continue;
        SvgLook look;
        svg_look(t, i, NULL, &look);
        loose = is_gradient(t, look.v[P_FILL]) || is_gradient(t, look.v[P_STROKE]);
    }
    for (int i = t->count - 1; i >= 0; i--) {
        SvgNode *n = &t->node[i];
        if (n->kind == EL_USE)
            uses = true;
        bool thin = gradients && has(n->attrs, n->attrs_end, "opacity");
        if (n->kind == EL_SVG && n->parent >= 0 && has(n->attrs, n->attrs_end, "transform"))
            n->below = true; // (Direct2D doesn't see it)
        if (n->kind == EL_IMAGE && svg_data_is_svg(link_of(t, i)))
            n->below = true; // (nor does it draw those)
        if (!n->below && n->kind >= EL_GROUP && has(n->attrs, n->attrs_end, "filter")) {
            SvgLook look;
            svg_look(t, i, NULL, &look);
            SvgStr v = look.v[P_FILTER];
            n->below = v.n && !str_is(v.s, v.n, "none");
        }
        if (!n->below && (thin || has(n->attrs, n->attrs_end, "url("))) {
            SvgLook look;
            svg_look(t, i, NULL, &look);
            static const uint8_t who[] = { P_FILL, P_STROKE, P_MASK, P_START, P_MID, P_END };
            for (size_t k = 0; k < ARRAY_COUNT(who) && !n->below; k++) {
                SvgStr v = look.v[who[k]];
                int to = v.s && str_starts(v.s, v.n, "url(") ? svg_by_url(t, v, NULL) : -2;
                int kind = to < 0 ? EL_OTHER : t->node[to].kind;
                n->below = to != -2 && (k < 2 ? kind != EL_GRADIENT : kind == (k == 2 ? EL_MASK : EL_MARKER));
            }
            n->below |= thin && thins(t, n, &look, loose);
        }
        if (n->below && n->parent >= 0)
            t->node[n->parent].below = true;
    }
    for (int round = 0; uses && round < 64; round++) { // (a link's to one that links on, perhaps)
        uses = false;
        for (int i = t->count - 1; i >= 0; i--) {
            int to = t->node[i].kind == EL_USE && !t->node[i].below ? svg_by_link(t, i) : -1;
            if (to < 0 || !t->node[to].below)
                continue;
            for (int up = i; up >= 0 && !t->node[up].below; up = t->node[up].parent)
                t->node[up].below = true;
            uses = true;
        }
    }
}

bool svg_tree(SvgTree *t, const char *text, size_t size)
{
    memset(t, 0, sizeof(*t));
    t->text = text, t->size = size;
    int cap = 0, depth = 0, open[MAX_DEPTH], last[MAX_DEPTH + 1]; // (last: the one before, at each depth)
    last[0] = -1;
    Xml x;
    xml_start(&x, text, size);
    while (xml_next(&x)) {
        if (!x.opens) {
            if (!depth) // (after the root)
                break;
            SvgNode *n = &t->node[open[--depth]];
            n->inner_end = start_of(&x), n->to = x.p;
            if (!depth)
                break;
            continue;
        }
        if (!t->count && (!xml_is(&x, "svg") || x.closes))
            return false;
        if (t->count == cap) {
            cap = cap * 2 + 256;
            SvgNode *more = cap <= MAX_NODES ? rt_realloc(t->node, (size_t)cap * sizeof(SvgNode)) : NULL;
            if (!more)
                return false;
            t->node = more;
        }
        int i = t->count++;
        SvgNode *n = &t->node[i];
        *n = (SvgNode) { .from = start_of(&x), .to = x.p, .inner = x.p, .inner_end = x.p, .name = x.name, .attrs = x.attrs,
                         .attrs_end = x.attrs_end, .name_n = (uint32_t)x.name_len, .parent = depth ? open[depth - 1] : -1,
                         .child = -1, .next = -1, .kind = kind_of(&x) };
        if (last[depth] >= 0)
            t->node[last[depth]].next = i;
        else if (depth)
            t->node[n->parent].child = i;
        last[depth] = i;
        if (!x.closes) {
            if (depth == MAX_DEPTH)
                return false;
            n->to = n->inner_end = text + size; // (till it's closed)
            open[depth++] = i;
            last[depth] = -1;
        }
    }
    if (!t->count || depth)
        return false;
    uint32_t slots = 64;
    while (slots < (uint32_t)t->count * 2)
        slots *= 2;
    if (!(t->ids = rt_alloc(slots * sizeof(int))))
        return false;
    t->id_mask = slots - 1;
    memset(t->ids, 0xff, slots * sizeof(int));
    for (int i = 0; i < t->count; i++) {
        SvgStr id, other;
        if (!svg_attr(t, i, "id", &id) || !id.n)
            continue;
        uint32_t h = hash(id.s, id.n) & t->id_mask;
        for (; t->ids[h] >= 0; h = (h + 1) & t->id_mask) // (the first with an id is the one that's meant)
            if (svg_attr(t, t->ids[h], "id", &other) && other.n == id.n && !memcmp(other.s, id.s, id.n))
                break;
        if (t->ids[h] < 0)
            t->ids[h] = i;
    }
    for (int i = 0; i < t->count; i++) {
        SvgStr v;
        if (t->node[i].kind == EL_PATH && svg_attr(t, i, SVGTEXT_MARK, &v))
            t->node[i].kind = EL_LETTERS;
    }
    mark(t);
    return true;
}

void svg_tree_free(SvgTree *t)
{
    while (t->pictures) {
        SvgPicture *p = t->pictures;
        t->pictures = p->next;
        rt_free(p->e.text);
        rt_free(p);
    }
    rt_free(t->node);
    rt_free(t->ids);
    memset(t, 0, sizeof(*t));
}

bool svg_attr(const SvgTree *t, int node, const char *name, SvgStr *v)
{
    Xml x = as_xml(&t->node[node]);
    XmlAttr a = { 0 };
    size_t n = rt_strlen(name);
    while (xml_attr_next(&x, &a))
        if (a.name_len == n && !memcmp(a.name, name, n) && a.name[-1] != ':') {
            *v = (SvgStr) { a.v, a.n };
            return true;
        }
    *v = (SvgStr) { NULL, 0 };
    return false;
}

int svg_by_id(const SvgTree *t, const char *id, size_t n)
{
    SvgStr has;
    for (uint32_t h = hash(id, n) & t->id_mask; n && t->ids[h] >= 0; h = (h + 1) & t->id_mask)
        if (svg_attr(t, t->ids[h], "id", &has) && has.n == n && !memcmp(has.s, id, n))
            return t->ids[h];
    return -1;
}

int svg_by_link(const SvgTree *t, int node)
{
    SvgStr v = link_of(t, node);
    str_trim(&v.s, &v.n);
    return v.n > 1 && *v.s == '#' ? svg_by_id(t, v.s + 1, v.n - 1) : -1;
}

int svg_by_url(const SvgTree *t, SvgStr v, SvgStr *instead)
{
    size_t i = 0, end;
    while (i < v.n && v.s[i] != '(')
        i++;
    for (end = i; end < v.n && v.s[end] != ')'; end++)
        ;
    if (instead) {
        *instead = end < v.n ? (SvgStr) { v.s + end + 1, v.n - end - 1 } : (SvgStr) { NULL, 0 };
        str_trim(&instead->s, &instead->n);
    }
    if (i == v.n)
        return -1;
    const char *s = v.s + i + 1;
    size_t n = end - i - 1;
    str_trim(&s, &n);
    for (size_t quote; (quote = n >= 12 && !memcmp(s, "&quot;", 6) ? 6 : n >= 2 && (*s == '"' || *s == '\'') ? 1 : 0) > 0;)
        s += quote, n -= 2 * quote;
    return n > 1 && *s == '#' ? svg_by_id(t, s + 1, n - 1) : -1;
}

// What they say

static void say(SvgLook *look, int k, const char *s, size_t n, bool style)
{
    str_trim(&s, &n);
    if (k < 0 || !n || str_is(s, n, "inherit") || str_is(s, n, "unset"))
        return;
    if (k == P_MARKER) { // (all three; as an attribute it's nothing)
        for (int i = P_START; style && i <= P_END; i++)
            look->v[i] = (SvgStr) { s, n };
        return;
    }
    if (k == P_MASK) // (with more than the mask, perhaps)
        for (; n && !str_starts(s, n, "url("); s++, n--)
            ;
    look->v[k] = (SvgStr) { n ? s : NULL, n };
}

void svg_look(const SvgTree *t, int node, const SvgLook *from, SvgLook *look)
{
    memset(look, 0, sizeof(*look));
    if (from)
        memcpy(look->v, from->v, sizeof(SvgStr) * P_HANDED_DOWN);
    Xml x = as_xml(&t->node[node]);
    XmlAttr a = { 0 };
    SvgStr style = { 0 };
    while (xml_attr_next(&x, &a)) {
        if (a.name[-1] == ':')
            continue;
        if (a.name_len == 5 && !memcmp(a.name, "style", 5))
            style = (SvgStr) { a.v, a.n };
        else
            say(look, svg_prop(a.name, a.name_len), a.v, a.n, false);
    }
    SvgDecl d;
    for (size_t i = 0; style.n && svg_decl_next(style.s, style.n, &i, &d);)
        say(look, svg_prop(d.name, d.name_n), d.v, d.v_n, true);
}

void svg_look_at(const SvgTree *t, int node, SvgLook *look)
{
    int up[MAX_DEPTH + 1], n = 0;
    for (; node >= 0 && n <= MAX_DEPTH; node = t->node[node].parent)
        up[n++] = node;
    SvgLook from = { 0 };
    while (n) {
        svg_look(t, up[--n], &from, look);
        from = *look;
    }
}

double svg_opacity(const SvgLook *look, int which)
{
    double v;
    const char *p = look->v[which].s;
    return p && svg_length(&p, p + look->v[which].n, 1, 1, 1, &v) ? RT_CLAMP(v, 0.0, 1.0) : 1;
}

// Sizes and places

static double measure(SvgStr s, double whole, double otherwise)
{
    double v;
    const char *p = s.s;
    str_trim(&p, &s.n);
    return s.n && svg_length(&p, p + s.n, 16, 16, whole, &v) ? v : otherwise;
}

double svg_across(const SvgView *v, SvgStr s, double otherwise)
{
    return measure(s, v->w, otherwise);
}

double svg_down(const SvgView *v, SvgStr s, double otherwise)
{
    return measure(s, v->h, otherwise);
}

double svg_along(const SvgView *v, SvgStr s, double otherwise)
{
    return measure(s, rt_sqrt((v->w * v->w + v->h * v->h) / 2), otherwise);
}

void svg_own_transform(const SvgTree *t, int node, double m[6])
{
    SvgStr v;
    if (svg_attr(t, node, "transform", &v))
        svg_transform(m, v.s, v.n);
}

void svg_enter(const SvgTree *t, int node, const SvgView *from, const SvgStr size[2], double m[6], SvgView *to)
{
    SvgStr x, y, w, h, ratio;
    double box[4], fit[6] = { 1, 0, 0, 1, 0, 0 };
    svg_attr(t, node, "x", &x), svg_attr(t, node, "y", &y);
    svg_attr(t, node, "width", &w), svg_attr(t, node, "height", &h);
    to->w = svg_across(from, size[0].n ? size[0] : w, from->w), to->h = svg_down(from, size[1].n ? size[1] : h, from->h);
    Xml xml = as_xml(&t->node[node]);
    if (svg_viewbox(&xml, box)) {
        svg_attr(t, node, "preserveAspectRatio", &ratio);
        svg_fit(fit, box, to->w, to->h, ratio.s, ratio.n);
        to->w = box[2], to->h = box[3];
    }
    if (t->node[node].parent >= 0) // (the root is where it is)
        fit[4] += svg_across(from, x, 0), fit[5] += svg_down(from, y, 0);
    svg_multiply(m, m, fit);
}

void svg_view_at(const SvgTree *t, int node, SvgView *v)
{
    static const SvgStr no_size[2];
    int up[MAX_DEPTH + 1], n = 0;
    while ((node = t->node[node].parent) >= 0 && n <= MAX_DEPTH)
        if (t->node[node].kind == EL_SVG)
            up[n++] = node;
    while (n) {
        double m[6] = { 0 };
        SvgView from = *v;
        svg_enter(t, up[--n], &from, no_size, m, v);
    }
}

static void hold(SvgBox *b, double x, double y)
{
    b->x0 = b->any ? RT_MIN(b->x0, x) : x, b->x1 = b->any ? RT_MAX(b->x1, x) : x;
    b->y0 = b->any ? RT_MIN(b->y0, y) : y, b->y1 = b->any ? RT_MAX(b->y1, y) : y;
    b->any = true;
}

void svg_box_map(SvgBox *b, const SvgBox *add, const double m[6])
{
    for (int k = 0; k < 4 && add->any; k++) {
        double x = k & 1 ? add->x1 : add->x0, y = k & 2 ? add->y1 : add->y0;
        hold(b, m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]);
    }
}

// Where a curve turns back, along one axis: up to two places between 0 and 1
static void turns(SvgBox *b, const SvgPiece *s, int axis)
{
    double p0 = axis ? s->y0 : s->x0, p1 = s->h[axis], p2 = s->h[2 + axis], p3 = axis ? s->y : s->x;
    double a = p3 - p0 + 3 * (p1 - p2), k = 2 * (p0 - 2 * p1 + p2), c = p1 - p0, at[2] = { -1, -1 };
    double under = k * k - 4 * a * c;
    if ((a < 0 ? -a : a) > 1e-12 * ((k < 0 ? -k : k) + (c < 0 ? -c : c))) {
        if (under >= 0) {
            double root = rt_sqrt(under);
            at[0] = (-k + root) / (2 * a), at[1] = (-k - root) / (2 * a);
        }
    } else if (k != 0) {
        at[0] = -c / k;
    }
    for (int i = 0; i < 2; i++) {
        double u = at[i], w = 1 - u;
        if (!(u > 0 && u < 1))
            continue;
        double q0 = w * w * w, q1 = 3 * w * w * u, q2 = 3 * w * u * u, q3 = u * u * u;
        hold(b, q0 * s->x0 + q1 * s->h[0] + q2 * s->h[2] + q3 * s->x, q0 * s->y0 + q1 * s->h[1] + q2 * s->h[3] + q3 * s->y);
    }
}

static void arc_turns(SvgBox *b, const SvgPiece *s)
{
    double c = rt_cos(s->turn), n = rt_sin(s->turn), least = RT_MIN(s->from, s->to), most = RT_MAX(s->from, s->to);
    double at[2] = { rt_atan2(-s->ry * n, s->rx * c), rt_atan2(s->ry * c, s->rx * n) };
    for (int i = 0; i < 2; i++)
        for (int k = -4; k <= 4; k++) {
            double a = at[i] + k * RT_PI, x = s->rx * rt_cos(a), y = s->ry * rt_sin(a);
            if (a > least && a < most)
                hold(b, c * x - n * y + s->cx, n * x + c * y + s->cy);
        }
}

static bool point_next(const char **p, const char *end, double *x, double *y) // of a points attribute
{
    while (*p < end && svg_separator(**p))
        ++*p;
    if (!svg_number(p, end, x))
        return false;
    while (*p < end && svg_separator(**p))
        ++*p;
    return svg_number(p, end, y);
}

static void box_of(SvgTree *t, int node, const SvgView *view, const SvgStr size[2], SvgBox *b)
{
    static const SvgStr no_size[2];
    const SvgNode *n = &t->node[node];
    SvgStr a[4];
    double x, y, w, h;
    SvgView in = *view;
    switch (n->kind) {
    case EL_GROUP:
    case EL_SVG: {
        double m[6] = { 1, 0, 0, 1, 0, 0 };
        if (n->kind == EL_SVG)
            svg_enter(t, node, view, size, m, &in);
        for (int i = n->child; i >= 0; i = t->node[i].next) {
            if (t->node[i].kind < EL_GROUP)
                continue;
            SvgLook look;
            svg_look(t, i, NULL, &look);
            if (str_is(look.v[P_DISPLAY].s, look.v[P_DISPLAY].n, "none"))
                continue;
            SvgBox own = { 0 };
            double to[6];
            memcpy(to, m, sizeof(to));
            svg_own_transform(t, i, to);
            svg_box(t, i, &in, no_size, &own);
            svg_box_map(b, &own, to);
        }
        return;
    }
    case EL_USE: {
        int to = svg_by_link(t, node);
        if (to < 0 || t->node[to].kind < EL_GROUP || n->busy)
            return;
        SvgStr given[2];
        svg_attr(t, node, "x", &a[0]), svg_attr(t, node, "y", &a[1]);
        svg_attr(t, node, "width", &given[0]), svg_attr(t, node, "height", &given[1]);
        double m[6] = { 1, 0, 0, 1, svg_across(view, a[0], 0), svg_down(view, a[1], 0) };
        svg_own_transform(t, to, m);
        SvgBox own = { 0 };
        t->node[node].busy = true;
        svg_box(t, to, view, t->node[to].kind == EL_SVG ? given : no_size, &own);
        t->node[node].busy = false;
        svg_box_map(b, &own, m);
        return;
    }
    case EL_IMAGE: {
        double r[4];
        if (svg_picture_place(t, node, view, r))
            hold(b, r[0], r[1]), hold(b, r[0] + r[2], r[1] + r[3]);
        return;
    }
    case EL_RECT:
        svg_attr(t, node, "x", &a[0]), svg_attr(t, node, "y", &a[1]);
        svg_attr(t, node, "width", &a[2]), svg_attr(t, node, "height", &a[3]);
        x = svg_across(view, a[0], 0), y = svg_down(view, a[1], 0);
        w = svg_across(view, a[2], 0), h = svg_down(view, a[3], 0);
        if (w > 0 && h > 0)
            hold(b, x, y), hold(b, x + w, y + h);
        return;
    case EL_CIRCLE:
    case EL_ELLIPSE:
        svg_attr(t, node, "cx", &a[0]), svg_attr(t, node, "cy", &a[1]);
        x = svg_across(view, a[0], 0), y = svg_down(view, a[1], 0);
        if (n->kind == EL_CIRCLE) {
            svg_attr(t, node, "r", &a[2]);
            w = h = svg_along(view, a[2], 0);
        } else {
            svg_attr(t, node, "rx", &a[2]), svg_attr(t, node, "ry", &a[3]);
            w = svg_across(view, a[2], -1), h = svg_down(view, a[3], -1);
            w = w < 0 ? h : w, h = h < 0 ? w : h;
        }
        if (w > 0 && h > 0)
            hold(b, x - w, y - h), hold(b, x + w, y + h);
        return;
    case EL_LINE:
        svg_attr(t, node, "x1", &a[0]), svg_attr(t, node, "y1", &a[1]);
        svg_attr(t, node, "x2", &a[2]), svg_attr(t, node, "y2", &a[3]);
        hold(b, svg_across(view, a[0], 0), svg_down(view, a[1], 0));
        hold(b, svg_across(view, a[2], 0), svg_down(view, a[3], 0));
        return;
    case EL_POLYLINE:
    case EL_POLYGON:
        svg_attr(t, node, "points", &a[0]);
        for (const char *p = a[0].s, *end = p + a[0].n; point_next(&p, end, &x, &y);)
            hold(b, x, y);
        return;
    case EL_PATH:
    case EL_LETTERS: {
        svg_attr(t, node, "d", &a[0]);
        SvgPath r = { .p = a[0].s, .end = a[0].s + a[0].n };
        SvgPiece s;
        bool moved = false, drawn = false; // (a place it only passes doesn't count, unless there's nothing else, but that's
                                           // how letters say how large their text is)
        while (svg_path_next(&r, &s)) {
            if (s.kind == SVG_MOVE) {
                moved = true, x = s.x, y = s.y;
                if (n->kind == EL_LETTERS)
                    hold(b, x, y);
                continue;
            }
            if (moved)
                hold(b, x, y);
            moved = false, drawn = true;
            hold(b, s.x, s.y);
            if (s.kind == SVG_CURVE)
                turns(b, &s, 0), turns(b, &s, 1);
            else if (s.kind == SVG_ARC)
                arc_turns(b, &s);
        }
        if (moved && !drawn)
            hold(b, x, y);
        return;
    }
    default:
        return;
    }
}

void svg_box(SvgTree *t, int node, const SvgView *view, const SvgStr size[2], SvgBox *b)
{
    if (++t->work > SVG_WORK_MOST || t->deep >= SVG_DEEP_MOST)
        return;
    t->deep++;
    box_of(t, node, view, size, b);
    t->deep--;
}

const SvgEmbedded *svg_picture(SvgTree *t, int node)
{
    SvgStr link = link_of(t, node);
    if (!svg_data_is_svg(link))
        return NULL;
    SvgPicture *p = t->pictures;
    while (p && p->node != node)
        p = p->next;
    if (!p && (p = rt_alloc(sizeof(*p)))) {
        *p = (SvgPicture) { .node = node, .next = t->pictures };
        p->ok = svg_embedded(link, &p->e);
        t->pictures = p;
    }
    return p && p->ok ? &p->e : NULL;
}

bool svg_picture_place(SvgTree *t, int node, const SvgView *view, double r[4])
{
    static const char *const names[4] = { "x", "y", "width", "height" };
    bool told[2];
    for (int k = 0; k < 4; k++) {
        SvgStr v;
        svg_attr(t, node, names[k], &v);
        double none = k < 2 ? 0 : -1;
        r[k] = k & 1 ? svg_down(view, v, none) : svg_across(view, v, none);
        if (k >= 2)
            told[k - 2] = v.n && !str_is(v.s, v.n, "auto");
    }
    const SvgEmbedded *e = told[0] && told[1] ? NULL : svg_picture(t, node);
    if (e) {
        double own[2];
        svg_embedded_size(e, 300, 150, own); // (CSS's size for what has none)
        bool shaped = e->has_box || (e->w > 0 && e->h > 0);
        for (int k = 0; k < 2; k++)
            if (!told[k])
                r[2 + k] = told[!k] && shaped ? r[3 - k] * own[k] / own[!k] : own[k];
    }
    return r[2] > 0 && r[3] > 0;
}

// Markers

typedef struct Corner { // a vertex, with the way the line comes to it and leaves it (0, 0: it doesn't)
    double x, y, in[2], out[2];
} Corner;
typedef struct Corners {
    Corner *c;
    int n, cap, start; // start: of the part that's being drawn
    bool closed;       // the last one is where a part was closed
} Corners;

static Corner *corner(Corners *k, double x, double y)
{
    static Corner spare;
    if (k->n == k->cap) {
        int cap = k->cap * 2 + 64;
        Corner *c = cap < 1 << 22 ? rt_realloc(k->c, (size_t)cap * sizeof(Corner)) : NULL;
        if (!c)
            return &spare;
        k->c = c, k->cap = cap;
    }
    k->c[k->n] = (Corner) { .x = x, .y = y };
    return &k->c[k->n++];
}

static bool way(double to[2], double x, double y) // (its length doesn't count)
{
    if (x == 0 && y == 0)
        return false;
    double l = rt_sqrt(x * x + y * y);
    to[0] = x / l, to[1] = y / l;
    return true;
}

static bool no_way(const double d[2])
{
    return d[0] == 0 && d[1] == 0;
}

static void piece(Corners *k, const SvgPiece *s)
{
    if (s->kind == SVG_MOVE || !k->n) {
        k->start = k->n, k->closed = false;
        corner(k, s->x, s->y);
        return;
    }
    double out[2] = { 0, 0 }, in[2] = { 0, 0 };
    if (s->kind == SVG_CURVE) {
        const double *h = s->h;
        (void)(way(out, h[0] - s->x0, h[1] - s->y0) || way(out, h[2] - s->x0, h[3] - s->y0) || way(out, s->x - s->x0, s->y - s->y0));
        (void)(way(in, s->x - h[2], s->y - h[3]) || way(in, s->x - h[0], s->y - h[1]) || way(in, s->x - s->x0, s->y - s->y0));
    } else if (s->kind == SVG_ARC) {
        double c = rt_cos(s->turn), n = rt_sin(s->turn), sign = s->to < s->from ? -1 : 1;
        double ax = -s->rx * rt_sin(s->from) * sign, ay = s->ry * rt_cos(s->from) * sign;
        way(out, c * ax - n * ay, n * ax + c * ay);
        ax = -s->rx * rt_sin(s->to) * sign, ay = s->ry * rt_cos(s->to) * sign;
        way(in, c * ax - n * ay, n * ax + c * ay);
    } else if (way(out, s->x - s->x0, s->y - s->y0)) {
        in[0] = out[0], in[1] = out[1];
    }
    Corner *from = &k->c[k->n - 1];
    if (!k->closed) // (what goes on from where a part was closed doesn't turn its corner)
        memcpy(from->out, out, sizeof(out));
    for (int i = k->n - 1; i > k->start && no_way(k->c[i].in) && no_way(k->c[i - 1].out); i--)
        memcpy(k->c[i - 1].out, out, sizeof(out)); // (it began with pieces of no length)
    if (s->kind == SVG_CLOSE && !way(out, s->x - s->x0, s->y - s->y0)) { // (it's there already)
        memcpy(from->out, k->c[k->start].out, sizeof(from->out));
        memcpy(in, from->in, sizeof(in));
    }
    memcpy(corner(k, s->x, s->y)->in, in, sizeof(in));
    k->closed = s->kind == SVG_CLOSE;
    if (k->closed) { // (it comes back to where it started: both are the same corner)
        Corner *a = &k->c[k->start], *b = &k->c[k->n - 1];
        memcpy(b->out, a->out, sizeof(b->out));
        memcpy(a->in, b->in, sizeof(a->in));
        k->start = k->n - 1;
    }
}

SvgVertex *svg_vertices(const SvgTree *t, int node, const SvgView *view, int *count)
{
    Corners k = { 0 };
    SvgStr a[4];
    SvgPiece s = { .kind = SVG_MOVE };
    switch (t->node[node].kind) {
    case EL_LINE:
        svg_attr(t, node, "x1", &a[0]), svg_attr(t, node, "y1", &a[1]);
        svg_attr(t, node, "x2", &a[2]), svg_attr(t, node, "y2", &a[3]);
        s.x = svg_across(view, a[0], 0), s.y = svg_down(view, a[1], 0);
        piece(&k, &s);
        s = (SvgPiece) { .kind = SVG_LINE, .x0 = s.x, .y0 = s.y, .x = svg_across(view, a[2], 0), .y = svg_down(view, a[3], 0) };
        piece(&k, &s);
        break;
    case EL_POLYLINE:
    case EL_POLYGON: {
        svg_attr(t, node, "points", &a[0]);
        const char *p = a[0].s, *end = p + a[0].n;
        while (point_next(&p, end, &s.x, &s.y)) {
            piece(&k, &s);
            s.kind = SVG_LINE, s.x0 = s.x, s.y0 = s.y;
        }
        if (t->node[node].kind == EL_POLYGON && k.n) {
            s.kind = SVG_CLOSE, s.x = k.c[0].x, s.y = k.c[0].y;
            piece(&k, &s);
        }
        break;
    }
    case EL_PATH: {
        svg_attr(t, node, "d", &a[0]);
        SvgPath r = { .p = a[0].s, .end = a[0].s + a[0].n };
        while (svg_path_next(&r, &s))
            piece(&k, &s);
        break;
    }
    }
    SvgVertex *v = k.n ? rt_alloc((size_t)k.n * sizeof(SvgVertex)) : NULL;
    for (int i = 0; v && i < k.n; i++) {
        const Corner *c = &k.c[i];
        bool in = !no_way(c->in), out = !no_way(c->out);
        double first = in ? rt_atan2(c->in[1], c->in[0]) : 0, then = out ? rt_atan2(c->out[1], c->out[0]) : first;
        if (!in)
            first = then;
        double d = then - first; // (half way between the two, the short way round)
        d += d > RT_PI - 1e-9 ? -2 * RT_PI : d < -RT_PI - 1e-9 ? 2 * RT_PI : 0; // (right back: to the left, as browsers do)
        v[i] = (SvgVertex) { c->x, c->y, first + d / 2 };
    }
    *count = v ? k.n : 0;
    rt_free(k.c);
    return v;
}
