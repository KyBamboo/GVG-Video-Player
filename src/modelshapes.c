// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelshapes.c - measuring a 3D model's faces, edges and holes: how big one is, how far apart two are, or at what angle.
// What they are is worked out in forms.c; modelmeasure.c says which triangle or edge is under the mouse. The face or edge
// is painted over the model, blue where the mouse is, orange once it's clicked.
#include "modelview_in.h"

#define MOST_PAINTED 300000 // triangles of one face
#define DIAMETER "\xe2\x8c\x80 "
#define DEGREES "\xc2\xb0"
#define ALL_ROUND(arc) ((arc) > 2 * RT_PI - 0.02)

static double magnitude(double x)
{
    return x < 0 ? -x : x;
}

static void let_go(ShapeMark *m)
{
    SAFE_RELEASE(m->faces);
    SAFE_RELEASE(m->lines);
    ShapeMark none = { 0 };
    *m = none;
}

void mv_shapes_clear(ModelView *v)
{
    let_go(&v->shapes.at[0]);
    let_go(&v->shapes.at[1]);
    let_go(&v->shapes.hover);
    v->shapes.n = 0;
}

void mv_shapes_free(ModelView *v)
{
    mv_shapes_clear(v);
    SAFE_RELEASE(v->shapes.vs);
    SAFE_RELEASE(v->shapes.ps);
    SAFE_RELEASE(v->shapes.layout);
}

// Whether it's something that can be measured
static bool counts(const ShapeMark *m)
{
    return m->form.kind != FORM_NONE && m->form.kind != FORM_CURVED;
}

static bool is_same(const ShapeMark *a, const ShapeMark *b)
{
    return a->form.kind == b->form.kind && a->cut == b->cut && a->id[0] == b->id[0] && a->id[1] == b->id[1];
}

// ---------------------------------------------------------------------------
// What's under the mouse

static ID3D11Buffer *make_buffer(ModelView *v, const void *data, size_t size)
{
    D3D11_BUFFER_DESC bd = { 0 };
    D3D11_SUBRESOURCE_DATA sd = { data, 0, 0 };
    ID3D11Buffer *b = NULL;
    bd.ByteWidth = (UINT)size;
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    return SUCCEEDED(ID3D11Device_CreateBuffer(v->device, &bd, &sd, &b)) ? b : NULL;
}

// The last answer's triangles, to be painted
static void keep_face(ModelView *v, ShapeMark *m)
{
    const Forms *f = &v->forms;
    m->stamp = f->stamp;
    m->id[0] = FORMS_NONE, m->id[1] = (uint32_t)f->ntris;
    for (size_t i = 0; i < f->ntris; i++)
        m->id[0] = RT_MIN(m->id[0], f->tris[i]);
    float(*p)[3] = f->ntris && f->ntris <= MOST_PAINTED ? rt_alloc(f->ntris * 3 * sizeof(p[0])) : NULL;
    if (!p)
        return;
    for (size_t i = 0; i < f->ntris * 3; i++)
        memcpy(p[i], f->p[f->tri[(size_t)f->tris[i / 3] * 3 + i % 3]], sizeof(p[0]));
    m->faces = make_buffer(v, p, f->ntris * 3 * sizeof(p[0]));
    m->nfaces = m->faces ? (UINT)f->ntris * 3 : 0;
    rt_free(p);
}

// The last answer's edge
static void keep_path(ModelView *v, ShapeMark *m)
{
    const Forms *f = &v->forms;
    size_t n = f->npath ? f->npath - (f->closed ? 0 : 1) : 0;
    m->id[0] = FORMS_NONE, m->id[1] = 0;
    for (size_t i = 0; i < f->npath; i++)
        m->id[0] = RT_MIN(m->id[0], f->path[i]), m->id[1] = RT_MAX(m->id[1], f->path[i]);
    ModelLine *l = n ? rt_alloc(n * sizeof(*l)) : NULL;
    if (!l)
        return;
    for (size_t i = 0; i < n; i++) { // (no colour of their own)
        memcpy(l[i].a, f->p[f->path[i]], 12);
        memcpy(l[i].b, f->p[f->path[(i + 1) % f->npath]], 12);
        l[i].rgba = 0;
    }
    m->lines = make_buffer(v, l, n * sizeof(*l));
    m->nlines = m->lines ? (UINT)n : 0;
    rt_free(l);
}

// Its places from the model's origin to the file's coordinates, and which of its sides is seen
static void seen_from(const ModelView *v, ShapeMark *m)
{
    Form *o = &m->form;
    V3 eye = mv_to_eye(v, m->p), out = v3(0, 0, 0);
    o->at = v3_add(o->at, v->model.origin);
    o->ends[0] = v3_add(o->ends[0], v->model.origin), o->ends[1] = v3_add(o->ends[1], v->model.origin);
    V3 d = v3_sub(m->p, o->at), off = v3_mad(d, o->dir, -v3_dot(d, o->dir));
    switch (o->kind) {
    case FORM_FLAT: // (measured from where the mouse was on it)
        o->at = m->p;
        o->dir = v3_dot(o->dir, eye) < 0 ? v3_scale(o->dir, -1) : o->dir;
        return;
    case FORM_CYLINDER:
    case FORM_CONE: out = off; break;
    case FORM_BALL: out = d; break;
    case FORM_ROUNDING: out = v3_sub(d, v3_scale(v3_unit_or(off, out), o->size)); break;
    default: return;
    }
    double towards = v3_dot(v3_unit_or(out, v3(0, 0, 0)), eye);
    if (magnitude(towards) > 0.1) // (else it's seen edge-on: as its triangles say)
        o->hollow = towards < 0;
}

// Into v->shapes.hover
static void look(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    ShapeMark *h = &v->shapes.hover, o = { 0 };
    Forms *f = &v->forms;
    ModelPick k;
    if (v->forms_known != 1 || !mv_pick(v, r, x, y, dpi, &k)) {
        let_go(h);
        return;
    }
    uint32_t tri = k.corners != 3 ? FORMS_NONE
                                  : forms_triangle(f, forms_place(f, k.c[0]), forms_place(f, k.c[1]), forms_place(f, k.c[2]));
    if (k.edge) {
        uint32_t a, b;
        if (forms_line(f, k.e[0], k.e[1], &a, &b)) {
            if (a != v->shapes.a || b != v->shapes.b) {
                v->shapes.is_edge = forms_is_edge(f, a, b, &v->shapes.beside);
                v->shapes.a = a, v->shapes.b = b;
            }
            if (v->shapes.is_edge) {
                if ((h->form.kind == FORM_EDGE || h->form.kind == FORM_CIRCLE) && h->a == a && h->b == b) {
                    h->p = k.at;
                    return;
                }
                o.form = form_of_edge(f, a, b);
            } else if (tri == FORMS_NONE && k.corners != 4) { // (just beside something round)
                tri = v->shapes.beside;
                k.p = k.at;
            }
            if (o.form.kind != FORM_NONE) {
                o.p = k.at, o.a = a, o.b = b;
                keep_path(v, &o);
                seen_from(v, &o);
                let_go(h);
                *h = o;
                return;
            }
        }
    }
    if (k.corners == 4) {
        ViewParams p = mv_params(v, dpi);
        o.cut = true;
        o.form.kind = FORM_FLAT, o.form.size = -1;
        o.form.dir = v3_unit_or(v3(p.cut[0], p.cut[1], p.cut[2]), v3(0, 0, 1));
    } else if (tri == FORMS_NONE) {
        let_go(h);
        return;
    } else if (h->form.kind != FORM_NONE && !h->cut && h->stamp == f->stamp && forms_answered(f, tri)) {
        h->p = k.p;
        if (h->form.kind == FORM_FLAT)
            h->form.at = k.p;
        return;
    } else {
        o.form = form_of_face(f, tri);
        if (o.form.kind != FORM_NONE)
            keep_face(v, &o);
    }
    o.p = k.p;
    seen_from(v, &o);
    let_go(h);
    *h = o;
}

void mv_shapes_hover(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    if (x < 0)
        let_go(&v->shapes.hover);
    else
        look(v, r, x, y, dpi);
}

// The second one: clicked, or where the mouse is
static const ShapeMark *second(const ModelView *v)
{
    if (v->shapes.n == 2)
        return &v->shapes.at[1];
    return v->shapes.n == 1 && counts(&v->shapes.hover) && !is_same(&v->shapes.hover, &v->shapes.at[0]) ? &v->shapes.hover : NULL;
}

bool mv_shapes_click(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    if (v->forms_known != 1) // (mv_shapes_text says why not)
        return true;
    look(v, r, x, y, dpi);
    if (!counts(&v->shapes.hover)) {
        rt_log("model: nothing to measure there%s", v->shapes.hover.form.kind == FORM_CURVED ? ": it's curved" : "");
        return false;
    }
    if (v->shapes.n == 2 || (v->shapes.n == 1 && is_same(&v->shapes.hover, &v->shapes.at[0]))) { // (the next measurement)
        let_go(&v->shapes.at[0]);
        let_go(&v->shapes.at[1]);
        v->shapes.n = 0;
    }
    ShapeMark none = { 0 };
    v->shapes.at[v->shapes.n++] = v->shapes.hover; // (and its buffers)
    v->shapes.hover = none;
    char text[200];
    mv_shapes_text(v, text, sizeof(text));
    rt_log("model: shape %d: %s", v->shapes.n, text);
    return true;
}

bool mv_shapes_undo(ModelView *v)
{
    if (!v->shapes.n)
        return false;
    let_go(&v->shapes.at[--v->shapes.n]);
    return true;
}

// ---------------------------------------------------------------------------
// What it says

typedef struct Text {
    char *buf;
    size_t cap;
    const char *space, *unit;
} Text;

static void add(const Text *t, const char *s)
{
    size_t n = rt_strlen(t->buf);
    rt_strcpy(t->buf + n, t->cap - n, s);
}

static void add_length(const Text *t, const char *before, double x, bool unit)
{
    char number[40];
    mv_put_number(number, sizeof(number), x, mv_places(x));
    add(t, before);
    add(t, number);
    if (unit)
        add(t, t->space), add(t, t->unit);
}

static void add_angle(const Text *t, const char *before, double radians)
{
    char number[40];
    mv_put_number(number, sizeof(number), radians * 180 / RT_PI, 2);
    add(t, before);
    add(t, number);
    add(t, DEGREES);
}

static void add_area(const Text *t, const char *before, double x)
{
    add_length(t, before, x, true);
    if (t->unit[0])
        add(t, "\xc2\xb2");
}

// One of them, all of it
static void describe(const ModelView *v, const Text *t, const ShapeMark *m)
{
    const Form *o = &m->form;
    switch (o->kind) {
    case FORM_FLAT:
        add(t, m->cut ? "The cut's own face" : "Flat face");
        if (o->size > 0)
            add_area(t, "   area ", o->size);
        break;
    case FORM_EDGE: add_length(t, v->model.flat ? "Line   " : "Edge   ", o->size, true); break;
    case FORM_CIRCLE:
        if (ALL_ROUND(o->arc)) {
            add_length(t, "Circle   " DIAMETER, 2 * o->r, true), add_length(t, "   radius ", o->r, false);
        } else {
            add_length(t, "Arc   radius ", o->r, true), add_length(t, "   " DIAMETER, 2 * o->r, false);
            add_angle(t, "   ", o->arc);
        }
        break;
    case FORM_CYLINDER:
        if (ALL_ROUND(o->arc))
            add_length(t, o->hollow ? "Hole   " DIAMETER : "Cylinder   " DIAMETER, 2 * o->r, true), add_length(t, "   radius ", o->r, false);
        else
            add_length(t, "Round face   radius ", o->r, true), add_length(t, "   " DIAMETER, 2 * o->r, false);
        if (o->size > 0)
            add_length(t, "   length ", o->size, false);
        break;
    case FORM_CONE:
        add_angle(t, "Cone   ", o->angle);
        add_length(t, "   " DIAMETER, 2 * o->r, true);
        add(t, " where it's widest");
        break;
    case FORM_BALL: add_length(t, "Ball   " DIAMETER, 2 * o->r, true), add_length(t, "   radius ", o->r, false); break;
    case FORM_ROUNDING:
        if (ALL_ROUND(o->arc))
            add_length(t, "Ring   " DIAMETER, 2 * o->r, true), add_length(t, " thick, " DIAMETER, 2 * o->size, false), add(t, " round its middle");
        else
            add_length(t, "Rounded edge   radius ", o->r, true);
        break;
    case FORM_CURVED: add(t, "Curved: neither flat nor round"); break;
    default: break;
    }
}

// The one figure that matters, for the label beside it
static void describe_briefly(const Text *t, const Form *o)
{
    bool diameter = o->arc > RT_PI + 0.02;
    if (o->kind == FORM_FLAT && o->size > 0)
        add_area(t, "", o->size);
    else if (o->kind == FORM_EDGE)
        add_length(t, "", o->size, true);
    else if (o->kind == FORM_CONE)
        add_angle(t, "", o->angle);
    else if (o->kind == FORM_BALL)
        add_length(t, DIAMETER, 2 * o->r, true);
    else if (o->kind == FORM_CIRCLE || o->kind == FORM_CYLINDER || o->kind == FORM_ROUNDING)
        add_length(t, diameter ? DIAMETER : "R ", diameter ? 2 * o->r : o->r, true);
}

// From one to the other. What isn't more than the file's own rounding is nothing
static FormGap gap_of(const ModelView *v, const ShapeMark *a, const ShapeMark *b)
{
    FormGap g = form_gap(&a->form, &b->form);
    if (g.distance >= 0 && g.distance < 3 * v->forms.slack)
        g.distance = 0, g.to = g.from;
    return g;
}

static const char *measured_from(const Form *o)
{
    return o->kind == FORM_FLAT ? "face" : o->kind == FORM_EDGE ? "edge" : o->kind == FORM_CYLINDER || o->kind == FORM_CONE ? "axis" : "centre";
}

static Text text_into(const ModelView *v, char *buf, size_t cap)
{
    Text t = { buf, cap, v->model.unit[0] ? " " : "", v->model.unit };
    buf[0] = 0;
    return t;
}

void mv_shapes_text(const ModelView *v, char *buf, size_t cap)
{
    Text t = text_into(v, buf, cap);
    const ShapeMark *a = &v->shapes.at[0], *b = second(v);
    if (v->forms_known != 1) {
        add(&t, v->forms_known ? "This model is too big for that" : "Wait a moment: its faces are still being looked through");
    } else if (b) {
        FormGap g = gap_of(v, a, b);
        if (g.angle >= 0) {
            add_angle(&t, "Angle ", g.angle);
            if (magnitude(g.angle - RT_PI / 2) > 1e-4)
                add_angle(&t, "      the other way ", RT_PI - g.angle);
            if (g.distance > 0)
                add_length(&t, "      ", g.distance, true), add(&t, " apart where they're closest");
            return;
        }
        char n[3][40];
        double d[3] = { magnitude(g.to.x - g.from.x), magnitude(g.to.y - g.from.y), magnitude(g.to.z - g.from.z) };
        for (int k = 0; k < 3; k++)
            mv_put_number(n[k], sizeof(n[k]), d[k], mv_places(g.distance));
        add_length(&t, "", g.distance, true);
        add(&t, ", "), add(&t, measured_from(&a->form)), add(&t, " to "), add(&t, measured_from(&b->form));
        add(&t, "      X "), add(&t, n[0]), add(&t, "   Y "), add(&t, n[1]);
        if (!v->model.flat)
            add(&t, "   Z "), add(&t, n[2]);
    } else if (v->shapes.n) {
        describe(v, &t, a);
        add(&t, "      Click another for the distance or the angle");
    } else if (v->shapes.hover.form.kind != FORM_NONE) {
        describe(v, &t, &v->shapes.hover);
    } else {
        add(&t, v->model.flat ? "Click a line, an arc or a circle" : "Click a face, an edge or a hole");
    }
}

// ---------------------------------------------------------------------------
// Drawing

static bool ready(ModelView *v)
{
    static const D3D11_INPUT_ELEMENT_DESC in = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    if (!v->shapes.made && !v->shapes.failed) {
        v->shapes.made = mv_vertex_shader(v, "vs_shape", &v->shapes.vs, &in, 1, &v->shapes.layout)
                      && mv_pixel_shader(v, "ps_shape", &v->shapes.ps);
        v->shapes.failed = !v->shapes.made;
    }
    return v->shapes.made;
}

static void paint(ModelView *v, ID3D11DeviceContext *c, const ViewParams *was, const ShapeMark *m, bool lines, uint32_t rgb,
                  float dpi)
{
    ViewParams p = *was;
    UINT offset = 0, stride = 3 * sizeof(float);
    for (int k = 0; k < 3; k++)
        p.wire[k] = p.edge[k] = (float)(rgb >> 8 * k & 255) / 255;
    p.wire[3] = 0.72f, p.edge[3] = 1;
    p.size[2] = 2.0f * RT_MAX(dpi, 1.0f);
    p.size[3] *= 3; // (over the model's own edges)
    if (!ready(v) || !mv_set_params(v, c, &p))
        return;
    ID3D11DeviceContext_RSSetState(c, v->solid);
    ID3D11DeviceContext_OMSetDepthStencilState(c, v->model.flat ? v->depth_off : v->depth_read, 0);
    if (m->faces && !lines) {
        ID3D11DeviceContext_IASetInputLayout(c, v->shapes.layout);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(c, v->shapes.vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(c, v->shapes.ps, NULL, 0);
        ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1, &m->faces, &stride, &offset);
        ID3D11DeviceContext_Draw(c, m->nfaces, 0);
    }
    if (m->lines && lines) {
        stride = sizeof(ModelLine);
        ID3D11DeviceContext_IASetInputLayout(c, v->line_layout);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(c, v->vs_line, NULL, 0);
        ID3D11DeviceContext_PSSetShader(c, v->ps_line, NULL, 0);
        ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1, &m->lines, &stride, &offset);
        ID3D11DeviceContext_DrawInstanced(c, 4, m->nlines, 0, 0);
    }
    if (lines && (m->form.kind == FORM_CYLINDER || m->form.kind == FORM_CONE)) { // its axis, a little longer than it
        V3 past = v3_scale(v3_sub(m->form.ends[1], m->form.ends[0]), 0.12);
        mv_draw_line(v, c, was, v3_sub(m->form.ends[0], past), v3_add(m->form.ends[1], past), rgb, dpi);
    }
}

void mv_shapes_paint(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p, float dpi)
{
    const ShapeMark *h = &v->shapes.hover, *b = second(v);
    bool hover = counts(h) && !(v->shapes.n && is_same(h, &v->shapes.at[0])) && !(v->shapes.n == 2 && is_same(h, &v->shapes.at[1]));
    for (int lines = 0; lines < 2; lines++) { // (all the faces first)
        for (int i = 0; i < v->shapes.n; i++)
            paint(v, c, p, &v->shapes.at[i], lines, MEASURE_TAKEN, dpi);
        if (hover)
            paint(v, c, p, h, lines, MEASURE_HOVER, dpi);
    }
    if (b) {
        FormGap g = gap_of(v, &v->shapes.at[0], b);
        if (g.distance > 0)
            mv_draw_line(v, c, p, g.from, g.to, MEASURE_TAKEN, dpi);
    }
}

// The middle of something round that counts as a place
static void draw_centre(ModelView *v, Renderer *r, const ShapeMark *m, uint32_t rgb, float dpi)
{
    if (m->form.kind == FORM_CIRCLE || m->form.kind == FORM_BALL || m->form.kind == FORM_ROUNDING)
        mv_draw_mark(v, r, m->form.at, false, 6 * dpi, rgb);
}

void mv_shapes_draw(ModelView *v, Renderer *r, float dpi)
{
    for (int i = 0; i < v->shapes.n; i++)
        draw_centre(v, r, &v->shapes.at[i], MEASURE_TAKEN, dpi);
    const ShapeMark *a = &v->shapes.at[0], *b = second(v), *h = &v->shapes.hover;
    if (counts(h))
        draw_centre(v, r, h, MEASURE_HOVER, dpi);
    char buf[64];
    Text t = text_into(v, buf, sizeof(buf));
    if (b) {
        FormGap g = gap_of(v, a, b);
        if (g.angle >= 0)
            add_angle(&t, "", g.angle);
        else
            add_length(&t, "", g.distance, true);
        mv_draw_label(v, r, buf, g.angle >= 0 ? a->p : g.from, g.angle >= 0 ? b->p : g.to, dpi);
        return;
    }
    const ShapeMark *one = v->shapes.n ? a : h;
    if (counts(one))
        describe_briefly(&t, &one->form);
    if (!buf[0])
        return;
    // above the place the mouse was at; beside an edge's middle, or in the middle of a circle, where those are in sight
    const Form *o = &one->form;
    V3 from = one->p, to = one->p;
    double at[2];
    if ((o->kind == FORM_EDGE || (o->kind == FORM_CIRCLE && ALL_ROUND(o->arc))) && mv_on_screen(v, o->at, at) && at[0] > 0
        && at[1] > 0 && at[0] < r->width && at[1] < r->height && mv_on_screen(v, o->ends[0], at) && mv_on_screen(v, o->ends[1], at)) {
        from = o->kind == FORM_EDGE ? o->ends[0] : o->at;
        to = o->kind == FORM_EDGE ? o->ends[1] : o->at;
    }
    mv_draw_label(v, r, buf, from, to, dpi);
}
