// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dxf.c - DXF, AutoCAD's drawing exchange format, as text and binary, after Autodesk's published DXF Reference. The
// file is taken apart into numbered values first (DxfTag); then the tables of layers, line types, text styles and
// blocks are read, and the entities drawn: a block's each time it's inserted.
//
// What a drawing shows on paper (its layouts) is left out unless there's nothing in model space.
#include "dxf.h"
#include "nurbs.h"

#define MAX_DEPTH 32           // blocks in blocks
#define MAX_ENTITIES 20000000  // drawn in all, however blocks multiply them
#define MAX_TAGS ((size_t)400000000)

typedef enum Kind { TEXT_TAG, REAL_TAG, INT_TAG } Kind;

bool dxf_no_memory(Dxf *d)
{
    return model_fail(d->m, "not enough memory for this drawing");
}

// ---------------------------------------------------------------------------
// The file into tags

static Kind kind_of(int c)
{
    if ((c >= 10 && c < 60) || (c >= 110 && c < 150) || (c >= 210 && c < 240) || (c >= 460 && c < 470) || (c >= 1010 && c < 1060))
        return REAL_TAG;
    if ((c >= 60 && c < 100) || (c >= 160 && c < 180) || (c >= 270 && c < 300) || (c >= 370 && c < 390) || (c >= 400 && c < 410)
        || (c >= 420 && c < 430) || (c >= 440 && c < 460) || (c >= 1060 && c <= 1071))
        return INT_TAG;
    return TEXT_TAG;
}

// Values nothing here asks for (handles, reactors, previews, other programs' data): not kept
static bool unneeded(int c)
{
    return c == 5 || c == 100 || c == 102 || c == 105 || (c >= 310 && c < 400 && c != 340) || c == 999
        || (c >= 1002 && c != 1071);
}

static bool add_tag(Dxf *d, DxfTag t)
{
    if (d->ntags >= MAX_TAGS)
        return model_fail(d->m, "too big a drawing");
    if (!model_room((void **)&d->tags, &d->ctags, d->ntags + 1, sizeof(DxfTag)))
        return dxf_no_memory(d);
    d->tags[d->ntags++] = t;
    return true;
}

static bool tag_is(const DxfTag *t, const char *word)
{
    return text_is(t->s, t->n, word);
}

// Keeps a tag, unless it's in a section that has nothing to draw
static bool keep(Dxf *d, DxfTag t, bool *skipping)
{
    if (t.code == 0 && tag_is(&t, "ENDSEC"))
        *skipping = false;
    if (*skipping || unneeded(t.code))
        return true;
    if (t.code == 2 && d->ntags && d->tags[d->ntags - 1].code == 0 && tag_is(&d->tags[d->ntags - 1], "SECTION")
        && (tag_is(&t, "OBJECTS") || tag_is(&t, "CLASSES") || tag_is(&t, "THUMBNAILIMAGE") || tag_is(&t, "ACDSDATA")))
        *skipping = true;
    return add_tag(d, t);
}

static bool read_text(Dxf *d, const char *p, const char *end)
{
    const char *start = p;
    bool skipping = false;
    for (size_t n = 0; p < end; n++) {
        if (!(n & 0x7fff)) {
            if (model_cancelled(d->m))
                return false;
            model_progress(d->m, (size_t)(p - start), (size_t)(end - start) * 2);
        }
        const char *line[2], *stop[2];
        for (int i = 0; i < 2; i++) {
            line[i] = p;
            while (p < end && *p != '\n' && *p != '\r')
                p++;
            stop[i] = p;
            if (p < end && *p == '\r' && p + 1 < end && p[1] == '\n')
                p++;
            p += p < end;
        }
        DxfTag t = { 0, 0, { NULL } };
        int64_t code;
        const char *s = line[0];
        if (!text_int(&s, stop[0], &code) || code < -10 || code > 1071) {
            while (s < stop[0] && (*s == ' ' || *s == '\t'))
                s++;
            if (s == stop[0] && p >= end)
                break; // (an empty line at the end)
            if (!d->ntags)
                return model_fail(d->m, "not a DXF file");
            d->m->skipped++;
            break; // (out of step from here on: what there was is shown)
        }
        t.code = (int32_t)code;
        s = line[1];
        Kind k = kind_of(t.code);
        if (k == TEXT_TAG) {
            const char *e = stop[1];
            if (t.code != 1 && t.code != 3) { // (a name; a text's own spaces stay)
                text_spaces(&s, e);
                while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
                    e--;
            }
            t.s = s;
            t.n = (uint32_t)RT_MIN((size_t)(e - s), (size_t)0x7fffffff);
        } else if (k == REAL_TAG) {
            if (!text_double(&s, stop[1], &t.d))
                t.d = 0;
        } else if (!text_int(&s, stop[1], &t.i)) {
            t.i = 0;
        }
        if (!keep(d, t, &skipping))
            return false;
        if (t.code == 0 && tag_is(&t, "EOF"))
            break;
    }
    return true;
}

static uint64_t little(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static bool read_binary(Dxf *d, const uint8_t *p, const uint8_t *end)
{
    const uint8_t *start = p;
    bool two = end - p >= 2 && p[1] == 0; // (two bytes a code since release 13, one before)
    bool skipping = false;
    for (size_t n = 0; p < end; n++) {
        if (!(n & 0x7fff)) {
            if (model_cancelled(d->m))
                return false;
            model_progress(d->m, (size_t)(p - start), (size_t)(end - start) * 2);
        }
        DxfTag t = { 0, 0, { NULL } };
        size_t left = (size_t)(end - p);
        if (two || *p == 255) {
            if (left < 3)
                break;
            t.code = (int32_t)little(two ? p : p + 1, 2);
            p += two ? 2 : 3;
        } else {
            t.code = *p++;
        }
        left = (size_t)(end - p);
        int c = t.code, bytes = 0;
        Kind k = kind_of(c);
        if ((c >= 310 && c < 320) || c == 1004) { // a piece of data, its length first
            if (!left || (size_t)*p + 1 > left)
                break;
            p += *p + 1;
            continue;
        }
        if (k == TEXT_TAG) {
            t.s = (const char *)p;
            while (p < end && *p)
                p++;
            t.n = (uint32_t)((const char *)p - t.s);
            p += p < end;
        } else if (k == REAL_TAG) {
            bytes = 8;
        } else {
            bytes = c >= 290 && c < 300 ? 1 : (c >= 90 && c < 100) || (c >= 420 && c < 430) || (c >= 440 && c < 460) || c == 1071 ? 4
                  : c >= 160 && c < 170 ? 8 : 2;
        }
        if ((size_t)(end - p) < (size_t)bytes || c > 1071) {
            d->m->skipped++;
            break;
        }
        if (bytes) {
            uint64_t v = little(p, bytes);
            if (k == REAL_TAG)
                memcpy(&t.d, &v, 8);
            else
                t.i = bytes == 1 ? (int64_t)v : bytes == 2 ? (int16_t)v : bytes == 4 ? (int32_t)v : (int64_t)v;
            p += bytes;
        }
        if (!keep(d, t, &skipping))
            return false;
        if (c == 0 && tag_is(&t, "EOF"))
            break;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Entities' values

const DxfTag *dxf_find(const DxfEntity *e, int code)
{
    for (const DxfTag *t = e->t; t < e->end; t++)
        if (t->code == code)
            return t;
    return NULL;
}

double dxf_number(const DxfEntity *e, int code, double other)
{
    const DxfTag *t = dxf_find(e, code);
    return t && t->d > -1e30 && t->d < 1e30 ? t->d : other;
}

int64_t dxf_int(const DxfEntity *e, int code, int64_t other)
{
    const DxfTag *t = dxf_find(e, code);
    return t ? t->i : other;
}

V3 dxf_point(const DxfEntity *e, int code, V3 other)
{
    const DxfTag *t = dxf_find(e, code);
    if (!t)
        return other;
    V3 p = v3(t->d, 0, 0);
    for (t++; t < e->end && t->code == code + 10; t++)
        p.y = t->d;
    if (t < e->end && t->code == code + 20)
        p.z = t->d;
    return p;
}

// The points at `code`, one after another: each from its x on; *t goes on from where it was
static bool next_point(const DxfTag **t, const DxfTag *end, int code, V3 *p)
{
    const DxfTag *s = *t;
    while (s < end && s->code != code)
        s++;
    if (s >= end)
        return false;
    *p = v3(s->d, 0, 0);
    s++;
    if (s < end && s->code == code + 10)
        p->y = (s++)->d;
    if (s < end && s->code == code + 20)
        p->z = (s++)->d;
    *t = s;
    return true;
}

Xform dxf_plane(const DxfEntity *e)
{
    Xform m = xform_identity();
    const DxfTag *t = dxf_find(e, 210);
    if (!t)
        return m;
    V3 n = v3_unit_or(dxf_point(e, 210, v3(0, 0, 1)), v3(0, 0, 1));
    bool by_y = n.x < 1 / 64.0 && n.x > -1 / 64.0 && n.y < 1 / 64.0 && n.y > -1 / 64.0;
    m.x = v3_unit_or(v3_cross(by_y ? v3(0, 1, 0) : v3(0, 0, 1), n), v3(1, 0, 0));
    m.y = v3_cross(n, m.x);
    m.z = n;
    return m;
}

// ---------------------------------------------------------------------------
// Colours, layers, line types

// So dark that it's lost on the dark background: lighter, and black as white (as AutoCAD shows its number 7)
static uint32_t seen(uint32_t r, uint32_t g, uint32_t b)
{
    uint32_t most = RT_MAX(RT_MAX(r, g), b);
    if (most < 10)
        r = g = b = 255;
    else if (most < 90)
        r = r * 90 / most, g = g * 90 / most, b = b * 90 / most;
    return r | g << 8 | b << 16 | 0xff000000;
}

uint32_t dxf_true_color(uint32_t rgb)
{
    return seen(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255);
}

uint32_t dxf_indexed(int c)
{
    static const uint32_t named[10] = { 0xffffff, 0xff0000, 0xffff00, 0x00ff00, 0x00ffff, 0x0000ff, 0xff00ff, 0xffffff,
                                        0x808080, 0xc0c0c0 };
    static const uint8_t grey[6] = { 51, 91, 132, 173, 214, 255 };
    static const uint8_t level[5] = { 255, 165, 127, 76, 38 };
    if (c < 0 || c > 255)
        c = 7;
    if (c < 10)
        return dxf_true_color(named[c]);
    if (c >= 250)
        return seen(grey[c - 250], grey[c - 250], grey[c - 250]);
    // 24 hues 15 degrees apart, each at five strengths; the odd numbers are half as vivid
    int hue = c / 10 - 1, top = level[c % 10 / 2], low = c & 1 ? top / 2 : 0, part = hue % 4;
    int up = low + (top - low) * part / 4, down = low + (top - low) * (4 - part) / 4;
    int r, g, b;
    switch (hue / 4) {
    case 0: r = top, g = up, b = low; break;
    case 1: r = down, g = top, b = low; break;
    case 2: r = low, g = top, b = up; break;
    case 3: r = low, g = down, b = top; break;
    case 4: r = up, g = low, b = top; break;
    default: r = top, g = low, b = down; break;
    }
    return seen((uint32_t)r, (uint32_t)g, (uint32_t)b);
}

// An entity's layer; NULL for "0", which in a block stands for the layer the block was inserted on
static const DxfLayer *layer_of(const Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    const DxfTag *t = dxf_find(e, 8);
    if (at->depth && (!t || (t->n == 1 && *t->s == '0')))
        return NULL;
    uint32_t i = t ? names_find(&d->layer_names, t->s, t->n) : NAME_NONE;
    static const DxfLayer plain = { 0xffffffff, -1, false, false };
    return i == NAME_NONE ? &plain : &d->layers[i];
}

static uint32_t color_of(const Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    const DxfTag *rgb = dxf_find(e, 420);
    if (rgb)
        return dxf_true_color((uint32_t)rgb->i);
    int64_t c = dxf_int(e, 62, 256);
    if (c < 0)
        c = -c;
    if (c == 0)
        return at->rgba;
    if (c >= 256) {
        const DxfLayer *l = layer_of(d, e, at);
        return l ? l->rgba : at->layer_rgba;
    }
    return dxf_indexed((int)c);
}

static int ltype_named(const Dxf *d, const DxfTag *t)
{
    uint32_t i = names_find(&d->ltype_names, t->s, t->n);
    return i == NAME_NONE ? -1 : (int)i;
}

static int ltype_of(const Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    const DxfTag *t = dxf_find(e, 6);
    if (t && tag_is(t, "BYBLOCK"))
        return at->ltype;
    if (t && !tag_is(t, "BYLAYER"))
        return ltype_named(d, t);
    const DxfLayer *l = layer_of(d, e, at);
    return l ? l->ltype : at->layer_ltype;
}

// ---------------------------------------------------------------------------
// Lines

static void add_point(Dxf *d, V3 p)
{
    if (!model_room((void **)&d->path, &d->cpath, d->npath + 1, sizeof(V3))
        || !model_room((void **)&d->wide, &d->cwide, d->npath + 1, sizeof(d->wide[0]))) {
        dxf_no_memory(d);
        return;
    }
    d->wide[d->npath][0] = d->wide[d->npath][1] = 0;
    d->path[d->npath++] = p;
}

// How many straight pieces an arc is drawn in: the more it turns, the more; fewer once there are millions
static int pieces(const Dxf *d, double turn)
{
    double n = rt_sqrt((turn < 0 ? -turn : turn) * 2500);
    size_t lines = d->m->nlines;
    n /= lines > 25000000 ? 8 : lines > 12000000 ? 4 : lines > 5000000 ? 2 : 1;
    return (int)RT_CLAMP(n, 1.0, 600.0) + 1;
}

// An arc's points, from angle a on by `turn` (radians, counter-clockwise above 0), without the first unless asked for;
// rx along x, ry along y
static void add_arc(Dxf *d, V3 c, V3 rx, V3 ry, double a, double turn, bool first)
{
    int n = pieces(d, turn);
    for (int i = first ? 0 : 1; i <= n; i++) {
        double t = a + turn * i / n;
        add_point(d, v3_mad(v3_mad(c, rx, rt_cos(t)), ry, rt_sin(t)));
    }
}

// From the path's last point to q with this bulge (the tangent of a quarter of the angle the arc turns)
static void add_bulge(Dxf *d, V3 q, double b)
{
    V3 p = d->path[d->npath - 1];
    double dx = q.x - p.x, dy = q.y - p.y;
    if (!(b > 1e-9 || b < -1e-9) || !(b > -1e6 && b < 1e6) || (dx == 0 && dy == 0)) {
        add_point(d, q);
        return;
    }
    double k = (1 - b * b) / (4 * b);
    V3 c = v3((p.x + q.x) / 2 - dy * k, (p.y + q.y) / 2 + dx * k, p.z);
    V3 from = v3_sub(p, c);
    size_t at = d->npath;
    add_arc(d, c, from, v3(-from.y, from.x, 0), 0, 4 * rt_atan(b), false);
    if (d->npath > at)
        d->path[d->npath - 1] = q;
}

static void dashes(Dxf *d, const V3 *p, size_t n, const DxfLtype *lt, double scale, uint32_t rgba)
{
    int k = 0;
    double left = (lt->e[0] < 0 ? -lt->e[0] : lt->e[0]) * scale;
    for (size_t i = 0; i + 1 < n && !d->m->failed; i++) {
        double len = v3_dist(p[i], p[i + 1]), at = 0;
        size_t first = d->m->nlines;
        if (!(len > 0))
            continue;
        while (at < len) {
            double to = RT_MIN(at + left, len);
            if (lt->e[k] >= 0)
                model_line(d->m, v3_lerp(p[i], p[i + 1], at / len), v3_lerp(p[i], p[i + 1], to / len), rgba);
            left -= to - at;
            at = to;
            if (left <= len * 1e-12) {
                k = (k + 1) % lt->n;
                left = (lt->e[k] < 0 ? -lt->e[k] : lt->e[k]) * scale;
                if (lt->e[k] == 0) { // a dot
                    V3 q = v3_lerp(p[i], p[i + 1], at / len);
                    model_line(d->m, q, q, rgba);
                    k = (k + 1) % lt->n;
                    left = (lt->e[k] < 0 ? -lt->e[k] : lt->e[k]) * scale;
                }
            }
        }
        model_dashed(d->m, p[i], p[i + 1], first); // (for measuring it)
    }
}

typedef struct Stroke {
    uint32_t rgba;
    int ltype;
    double scale;     // its line type's
    double thickness; // how far it's raised along its plane's normal
} Stroke;

static Stroke stroke_of(const Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Stroke s = { color_of(d, e, at), ltype_of(d, e, at), dxf_number(e, 48, 1), dxf_number(e, 39, 0) };
    return s;
}

// Draws the path made, put in place by `at`
static void draw_path(Dxf *d, const Xform *at, bool closed, const Stroke *s)
{
    size_t n = d->npath;
    if (!n || d->m->failed)
        return;
    if (!model_room((void **)&d->drawn, &d->cdrawn, n + 1, sizeof(V3))) {
        dxf_no_memory(d);
        return;
    }
    double len = 0;
    for (size_t i = 0; i < n; i++) {
        d->drawn[i] = xform_point(at, d->path[i]);
        if (i)
            len += v3_dist(d->drawn[i], d->drawn[i - 1]);
    }
    if (closed && n > 1) {
        d->drawn[n] = d->drawn[0];
        len += v3_dist(d->drawn[n], d->drawn[n - 1]);
        n++;
    }
    const DxfLtype *lt = s->ltype >= 0 ? &d->ltypes[s->ltype] : NULL;
    double scale = d->ltscale * s->scale, period = lt ? lt->len * scale : 0;
    if (lt && lt->n > 1 && period > 0 && len >= period && len / period < 2000 && len < 1e30)
        dashes(d, d->drawn, n, lt, scale, s->rgba);
    else
        for (size_t i = 0; i + 1 < n; i++)
            model_line(d->m, d->drawn[i], d->drawn[i + 1], s->rgba);
    if (n == 1)
        model_line(d->m, d->drawn[0], d->drawn[0], s->rgba);
    if (s->thickness != 0 && n > 1) { // raised: a wall on it, and its upper edge
        V3 up = xform_dir(at, v3(0, 0, s->thickness));
        uint32_t last[2] = { MODEL_NONE, MODEL_NONE };
        for (size_t i = 0; i < n; i++) {
            V3 top = v3_add(d->drawn[i], up);
            uint32_t v[2] = { model_vertex(d->m, d->drawn[i], NULL, s->rgba, NULL), model_vertex(d->m, top, NULL, s->rgba, NULL) };
            if (i) {
                model_triangle(d->m, last[0], v[0], v[1]);
                model_triangle(d->m, last[0], v[1], last[1]);
                model_line(d->m, v3_add(d->drawn[i - 1], up), top, s->rgba);
            }
            last[0] = v[0], last[1] = v[1];
        }
        d->solids = true;
    }
}

void dxf_fill(Dxf *d, const Xform *at, const double (*p)[2], int n, double z, uint32_t rgba)
{
    uint32_t v[8];
    for (int i = 0; i < n && i < 8; i++)
        v[i] = model_vertex_unlit(d->m, xform_point(at, v3(p[i][0], p[i][1], z)), rgba);
    for (int i = 2; i < n && i < 8; i++)
        model_triangle(d->m, v[0], v[i - 1], v[i]);
}

// The path made, as wide as d->wide says
static void fill_path(Dxf *d, const Xform *at, bool closed, uint32_t rgba)
{
    size_t n = 0;
    for (size_t i = 0; i < d->npath; i++) // (points that fall together would have no direction)
        if (!n || d->path[i].x != d->path[n - 1].x || d->path[i].y != d->path[n - 1].y) {
            d->path[n] = d->path[i];
            d->wide[n][0] = d->wide[i][0], d->wide[n][1] = d->wide[i][1];
            n++;
        }
    if (n > 2 && closed && d->path[0].x == d->path[n - 1].x && d->path[0].y == d->path[n - 1].y)
        n--;
    if (n < 2)
        return;
    size_t count = closed && n > 2 ? n : n - 1;
#define NORMAL(i, nx, ny) \
    do { \
        V3 a_ = d->path[(i) % n], b_ = d->path[((i) + 1) % n]; \
        double x_ = b_.x - a_.x, y_ = b_.y - a_.y, l_ = rt_sqrt(x_ * x_ + y_ * y_); \
        nx = -y_ / l_, ny = x_ / l_; \
    } while (0)
    for (size_t i = 0; i < count && !d->m->failed; i++) {
        double w[2] = { d->wide[i][0] / 2, d->wide[i][1] / 2 }, q[4][2], nx, ny;
        if (!(w[0] > 0) && !(w[1] > 0))
            continue;
        NORMAL(i, nx, ny);
        for (int end = 0; end < 2; end++) {
            double ox = nx, oy = ny;
            bool joined = end ? i + 1 < count || count == n : i > 0 || count == n;
            if (joined) { // as far out as the two pieces' sides meet
                double mx, my;
                NORMAL(end ? i + 1 : i + n - 1, mx, my);
                double f = 1 + mx * nx + my * ny;
                if (f > 0.4)
                    ox = (mx + nx) / f, oy = (my + ny) / f;
            }
            V3 p = d->path[(i + (size_t)end) % n];
            q[end][0] = p.x - ox * w[end], q[end][1] = p.y - oy * w[end];
            q[3 - end][0] = p.x + ox * w[end], q[3 - end][1] = p.y + oy * w[end];
        }
        dxf_fill(d, at, (const double(*)[2])q, 4, d->path[i].z, rgba);
    }
#undef NORMAL
}

static void polyline(Dxf *d, const DxfEntity *e, const DxfPlace *at, bool closed, bool wide, bool flat)
{
    Stroke s = stroke_of(d, e, at);
    Xform own = flat ? dxf_plane(e) : xform_identity(), m = xform_mul(&at->at, &own);
    if (wide && flat) {
        fill_path(d, &m, closed, s.rgba);
        s.ltype = -1;
    }
    draw_path(d, &m, closed, &s);
}

static void lwpolyline(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    bool closed = dxf_int(e, 70, 0) & 1, wide = false;
    double z = dxf_number(e, 38, 0), all = dxf_number(e, 43, 0), bulge = 0;
    const DxfTag *t = e->t;
    V3 p, p0 = v3(0, 0, 0);
    double w[2] = { all, all };
    d->npath = 0;
    while (next_point(&t, e->end, 10, &p)) {
        p.z = z;
        double own[3] = { all, all, 0 }; // what this corner says of the piece after it: its widths, its bulge
        for (const DxfTag *u = t; u < e->end && u->code != 10; u++)
            if (u->code >= 40 && u->code <= 42)
                own[u->code - 40] = u->d;
        size_t from = d->npath;
        if (!d->npath) {
            add_point(d, p);
            p0 = p;
        } else {
            add_bulge(d, p, bulge);
        }
        for (size_t i = from ? from - 1 : 0; from && i + 1 < d->npath; i++) {
            double k = (double)(i + 1 - from) / (double)(d->npath - from), k1 = (double)(i + 2 - from) / (double)(d->npath - from);
            d->wide[i][0] = w[0] + (w[1] - w[0]) * k, d->wide[i][1] = w[0] + (w[1] - w[0]) * k1;
        }
        w[0] = own[0], w[1] = own[1], bulge = own[2];
        wide |= w[0] > 0 || w[1] > 0;
        if (d->m->failed)
            return;
    }
    if (!d->npath)
        return;
    if (closed && d->npath > 1 && bulge != 0) { // the last piece, back to the first corner
        size_t from = d->npath;
        add_bulge(d, p0, bulge);
        for (size_t i = from - 1; i + 1 < d->npath; i++)
            d->wide[i][0] = d->wide[i][1] = w[0];
        closed = false;
        if (d->npath > 2) // (its end is its start: joined up all the same)
            closed = true, d->npath--;
    }
    if (d->npath)
        d->wide[d->npath - 1][0] = w[0], d->wide[d->npath - 1][1] = w[1];
    polyline(d, e, at, closed, wide, true);
}

// ---------------------------------------------------------------------------
// Meshes

static void mesh_face(Dxf *d, const V3 *p, int n, uint32_t rgba)
{
    uint32_t v[4];
    for (int i = 0; i < n; i++)
        v[i] = model_vertex(d->m, p[i], NULL, rgba, NULL);
    model_polygon(d->m, &d->cdt, v, p, (size_t)n);
    d->solids = true;
}

// POLYLINE and the VERTEXes after it: a line in a plane or in space, a grid of places, or a list of them and faces
static void old_polyline(Dxf *d, const DxfEntity *e, const DxfPlace *at, const DxfTag *stop)
{
    int64_t flags = dxf_int(e, 70, 0);
    bool grid = flags & 16, faces = flags & 64, curve = flags & 4, wide = false;
    double z = dxf_point(e, 10, v3(0, 0, 0)).z, bulge = 0, w[2] = { 0, 0 };
    double all[2] = { dxf_number(e, 40, 0), dxf_number(e, 41, 0) };
    uint32_t rgba = color_of(d, e, at);
    V3 p0 = v3(0, 0, 0);
    d->npath = 0;
    DxfEntity x;
    for (const DxfTag *t = e->next; t < stop && !d->m->failed; t = x.next) {
        x.t = t + 1;
        for (x.end = x.t; x.end < stop && x.end->code != 0; x.end++)
            ;
        x.next = x.end;
        if (!tag_is(t, "VERTEX"))
            break;
        int64_t f = dxf_int(&x, 70, 0);
        V3 p = dxf_point(&x, 10, v3(0, 0, 0));
        if (faces && (f & 128) && !(f & 64)) { // corners by number, below 0 where the side after isn't to be seen
            V3 q[4];
            int n = 0;
            for (int i = 71; i <= 74; i++) {
                int64_t k = dxf_int(&x, i, 0);
                k = k < 0 ? -k : k;
                if (k >= 1 && k <= (int64_t)d->npath)
                    q[n++] = xform_point(&at->at, d->path[k - 1]);
            }
            uint32_t own = dxf_find(&x, 62) || dxf_find(&x, 420) ? color_of(d, &x, at) : rgba;
            if (n >= 3)
                mesh_face(d, q, n, own);
            else if (n == 2)
                model_line(d->m, q[0], q[1], own);
            continue;
        }
        if (curve && (f & 16)) // (a smoothed line's frame, not the line)
            continue;
        if (grid || faces || (flags & 8)) {
            add_point(d, p);
            continue;
        }
        p.z = z;
        size_t from = d->npath;
        if (!from) {
            add_point(d, p);
            p0 = p;
        } else {
            add_bulge(d, p, bulge);
            for (size_t i = from - 1; i + 1 < d->npath; i++) {
                double n = (double)(d->npath - from), k = (double)(i + 1 - from);
                d->wide[i][0] = w[0] + (w[1] - w[0]) * k / n, d->wide[i][1] = w[0] + (w[1] - w[0]) * (k + 1) / n;
            }
        }
        bulge = dxf_number(&x, 42, 0);
        w[0] = dxf_number(&x, 40, all[0]), w[1] = dxf_number(&x, 41, all[1]);
        wide |= w[0] > 0 || w[1] > 0;
        d->wide[d->npath - 1][0] = w[0], d->wide[d->npath - 1][1] = w[1];
    }
    if (faces || d->m->failed)
        return;
    if (grid) {
        int64_t m = dxf_int(e, curve ? 73 : 71, 0), n = dxf_int(e, curve ? 74 : 72, 0);
        if (m < 2 || n < 2 || m > 100000 || n > 100000 || (uint64_t)(m * n) > d->npath) {
            d->m->skipped++;
            return;
        }
        for (int64_t i = 0; i < (flags & 1 ? m : m - 1); i++)
            for (int64_t j = 0; j < (flags & 32 ? n : n - 1); j++) {
                int64_t i1 = (i + 1) % m, j1 = (j + 1) % n;
                V3 q[4] = { d->path[i * n + j], d->path[i1 * n + j], d->path[i1 * n + j1], d->path[i * n + j1] };
                for (int k = 0; k < 4; k++)
                    q[k] = xform_point(&at->at, q[k]);
                mesh_face(d, q, 4, rgba);
            }
        return;
    }
    bool closed = flags & 1;
    if (closed && d->npath > 1 && bulge != 0) {
        size_t from = d->npath;
        add_bulge(d, p0, bulge);
        for (size_t i = from - 1; i + 1 < d->npath; i++)
            d->wide[i][0] = d->wide[i][1] = w[0];
        if (d->npath > 2)
            d->npath--;
    }
    polyline(d, e, at, closed, wide, !(flags & 8));
}

// MESH: places, then faces as a list of how many corners and which
static void mesh(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    uint32_t rgba = color_of(d, e, at);
    const DxfTag *t = e->t;
    while (t < e->end && t->code != 92)
        t++;
    int64_t nv = t < e->end ? t->i : 0;
    V3 p;
    d->npath = 0;
    while ((int64_t)d->npath < nv && !d->m->failed && next_point(&t, e->end, 10, &p))
        add_point(d, xform_point(&at->at, p));
    while (t < e->end && t->code != 93)
        t++;
    if (t >= e->end || d->m->failed)
        return;
    int64_t left = (t++)->i;
    uint32_t *ids = NULL;
    V3 *q = NULL;
    size_t cids = 0, cq = 0;
    while (left > 0 && t < e->end && t->code == 90 && !d->m->failed) {
        int64_t n = (t++)->i;
        left -= n + 1;
        if (n < 3 || n > e->end - t)
            break;
        if (!model_room((void **)&ids, &cids, (size_t)n, sizeof(ids[0])) || !model_room((void **)&q, &cq, (size_t)n, sizeof(V3))) {
            dxf_no_memory(d);
            break;
        }
        bool ok = true;
        for (int64_t i = 0; i < n; i++, t++) {
            ok &= t->code == 90 && t->i >= 0 && t->i < (int64_t)d->npath;
            if (ok)
                q[i] = d->path[t->i];
        }
        if (!ok)
            break;
        for (int64_t i = 0; i < n; i++)
            ids[i] = model_vertex(d->m, q[i], NULL, rgba, NULL);
        model_polygon(d->m, &d->cdt, ids, q, (size_t)n);
    }
    rt_free(ids);
    rt_free(q);
    d->solids = true;
}

// ---------------------------------------------------------------------------
// Curves

// A smooth curve through points (a cubic spline): its slope at each, by distance along it
static void through_points(Dxf *d, const V3 *p, int n, const V3 *start, const V3 *end)
{
    V3 *m = rt_alloc((size_t)n * 2 * sizeof(V3)), *r = m ? m + n : NULL;
    double *h = rt_alloc((size_t)n * 2 * sizeof(double)), *b = h ? h + n : NULL;
    if (!m || !h) {
        rt_free(m);
        rt_free(h);
        dxf_no_memory(d);
        return;
    }
    for (int i = 0; i + 1 < n; i++)
        h[i] = RT_MAX(v3_dist(p[i], p[i + 1]), 1e-300);
    // three equations a row, solved from the top down and back (the slopes' curvature is the same on both sides)
    for (int i = 0; i < n; i++) {
        double lo = i && i < n - 1 ? h[i] : 0, mid, hi = i && i < n - 1 ? h[i - 1] : 0;
        if (!i || i == n - 1) {
            const V3 *given = i ? end : start;
            int k = i ? n - 2 : 0;
            V3 chord = v3_scale(v3_sub(p[k + 1], p[k]), 1 / h[k]);
            if (given && v3_len(*given) > 0) {
                mid = 1;
                r[i] = v3_unit_or(*given, chord);
            } else {
                mid = 2;
                r[i] = v3_scale(chord, 3);
                if (i)
                    lo = 1;
                else
                    hi = 1;
            }
        } else {
            mid = 2 * (h[i - 1] + h[i]);
            V3 left = v3_scale(v3_sub(p[i], p[i - 1]), 3 * h[i] / h[i - 1]), right = v3_scale(v3_sub(p[i + 1], p[i]), 3 * h[i - 1] / h[i]);
            r[i] = v3_add(left, right);
        }
        double f = 0;
        if (i) {
            f = lo;
            mid -= f * b[i - 1];
            r[i] = v3_mad(r[i], r[i - 1], -f);
        }
        b[i] = hi / mid;
        r[i] = v3_scale(r[i], 1 / mid);
    }
    for (int i = n - 1; i >= 0; i--)
        m[i] = i + 1 < n ? v3_mad(r[i], m[i + 1], -b[i]) : r[i];
    add_point(d, p[0]);
    for (int i = 0; i + 1 < n && !d->m->failed; i++)
        for (int k = 1; k <= 12; k++) {
            double t = k / 12.0, t2 = t * t, t3 = t2 * t;
            V3 q = v3_add(v3_scale(p[i], 2 * t3 - 3 * t2 + 1), v3_scale(p[i + 1], 3 * t2 - 2 * t3));
            q = v3_mad(v3_mad(q, m[i], (t3 - 2 * t2 + t) * h[i]), m[i + 1], (t3 - t2) * h[i]);
            add_point(d, q);
        }
    rt_free(m);
    rt_free(h);
}

// A B-spline's points: each span between knots in as many pieces as it needs
static void add_nurbs(Dxf *d, const NurbsCurve *c)
{
    add_point(d, nurbs_curve_point(c, c->knots[c->degree], NULL));
    int each = c->degree == 1 ? 1 : RT_CLAMP(800 / (c->n - c->degree), 6, 48);
    if (d->m->nlines > 10000000)
        each = RT_MAX(each / 4, 1);
    for (int i = c->degree; i < c->n && !d->m->failed; i++) {
        double a = c->knots[i], b = c->knots[i + 1];
        for (int k = 1; b > a && k <= each; k++)
            add_point(d, nurbs_curve_point(c, a + (b - a) * k / each, NULL));
    }
}

static void spline(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    size_t size = (size_t)(e->end - e->t);
    V3 *p = rt_alloc((size + 1) * sizeof(V3)), *fit = rt_alloc((size + 1) * sizeof(V3));
    double *k = rt_alloc((size + 1) * sizeof(double)), *w = rt_alloc((size + 1) * sizeof(double));
    int n = 0, nfit = 0, nk = 0, nw = 0;
    if (p && fit && k && w && size < 100000000) {
        for (const DxfTag *t = e->t; t < e->end; t++) {
            if (t->code == 40)
                k[nk++] = t->d;
            else if (t->code == 41)
                w[nw++] = t->d;
        }
        V3 q;
        for (const DxfTag *t = e->t; next_point(&t, e->end, 10, &q);)
            p[n++] = q;
        for (const DxfTag *t = e->t; next_point(&t, e->end, 11, &q);)
            fit[nfit++] = q;
        NurbsCurve c = { (int)RT_CLAMP(dxf_int(e, 71, 3), 0, 100), n, k, p, nw == n ? w : NULL };
        Stroke s = stroke_of(d, e, at);
        s.thickness = 0;
        d->npath = 0;
        if (n && nk == n + c.degree + 1 && nurbs_curve_ok(&c)) {
            add_nurbs(d, &c);
            draw_path(d, &at->at, false, &s);
        } else if (nfit >= 2 && nfit < 1000000) {
            V3 a = dxf_point(e, 12, v3(0, 0, 0)), b = dxf_point(e, 13, v3(0, 0, 0));
            through_points(d, fit, nfit, &a, &b);
            draw_path(d, &at->at, false, &s);
        } else {
            d->m->skipped++;
        }
    } else {
        dxf_no_memory(d);
    }
    rt_free(p);
    rt_free(fit);
    rt_free(k);
    rt_free(w);
}

static void circle(Dxf *d, const DxfEntity *e, const DxfPlace *at, bool whole)
{
    double r = dxf_number(e, 40, 0), a = dxf_number(e, 50, 0) * RT_PI / 180, b = dxf_number(e, 51, 360) * RT_PI / 180;
    double turn = b - a;
    if (whole)
        a = 0, turn = 2 * RT_PI;
    else if (!(turn > -1e6 && turn < 1e6))
        return;
    while (turn <= 0)
        turn += 2 * RT_PI;
    while (turn > 2 * RT_PI + 1e-9)
        turn -= 2 * RT_PI;
    Stroke s = stroke_of(d, e, at);
    Xform own = dxf_plane(e), m = xform_mul(&at->at, &own);
    d->npath = 0;
    add_arc(d, dxf_point(e, 10, v3(0, 0, 0)), v3(r, 0, 0), v3(0, r, 0), a, turn, true);
    if (whole && d->npath)
        d->npath--;
    draw_path(d, &m, whole, &s);
}

static void ellipse(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    V3 c = dxf_point(e, 10, v3(0, 0, 0)), x = dxf_point(e, 11, v3(1, 0, 0));
    V3 n = v3_unit_or(dxf_point(e, 210, v3(0, 0, 1)), v3(0, 0, 1)), y = v3_scale(v3_cross(n, x), dxf_number(e, 40, 1));
    double a = dxf_number(e, 41, 0), b = dxf_number(e, 42, 2 * RT_PI), turn = b - a;
    if (!(turn > -1e6 && turn < 1e6))
        return;
    while (turn <= 1e-12)
        turn += 2 * RT_PI;
    while (turn > 2 * RT_PI + 1e-9)
        turn -= 2 * RT_PI;
    Stroke s = stroke_of(d, e, at);
    s.thickness = 0;
    d->npath = 0;
    add_arc(d, c, x, y, a, turn, true);
    draw_path(d, &at->at, false, &s);
}

// ---------------------------------------------------------------------------
// Hatches

static void ring_point(Dxf *d, double x, double y)
{
    if (!model_room((void **)&d->ring, &d->cring, d->nring + 1, sizeof(d->ring[0]))) {
        dxf_no_memory(d);
        return;
    }
    d->ring[d->nring][0] = x, d->ring[d->nring][1] = y;
    d->nring++;
}

// The path made so far joins the ring being made
static void path_to_ring(Dxf *d)
{
    for (size_t i = 0; i < d->npath; i++)
        ring_point(d, d->path[i].x, d->path[i].y);
    d->npath = 0;
}

static double real(const DxfTag **t, const DxfTag *end, int code)
{
    return *t < end && (*t)->code == code ? (*t)++->d : 0;
}

static int64_t whole(const DxfTag **t, const DxfTag *end, int code)
{
    return *t < end && (*t)->code == code ? (*t)++->i : 0;
}

// One side of a hatch's outline: a line, an arc, part of an ellipse or a spline
static void hatch_edge(Dxf *d, const DxfTag **t, const DxfTag *end)
{
    int64_t type = whole(t, end, 72);
    double v[5];
    if (type == 1) {
        for (int i = 0; i < 4; i++)
            v[i] = real(t, end, i & 1 ? i == 1 ? 20 : 21 : i ? 11 : 10);
        add_point(d, v3(v[0], v[1], 0));
        add_point(d, v3(v[2], v[3], 0));
    } else if (type == 2 || type == 3) {
        V3 c = v3(0, 0, 0), x = v3(0, 0, 0), y;
        c.x = real(t, end, 10), c.y = real(t, end, 20);
        if (type == 3)
            x.x = real(t, end, 11), x.y = real(t, end, 21);
        double r = real(t, end, 40), a = real(t, end, 50) * RT_PI / 180, b = real(t, end, 51) * RT_PI / 180;
        bool ccw = *t < end && (*t)->code == 73 ? whole(t, end, 73) != 0 : true;
        if (type == 2)
            x = v3(r, 0, 0), y = v3(0, r, 0);
        else
            y = v3(-x.y * r, x.x * r, 0);
        double turn = b - a;
        if (!(turn > -1e6 && turn < 1e6))
            return;
        while (turn <= 1e-9)
            turn += 2 * RT_PI;
        while (turn > 2 * RT_PI + 1e-6)
            turn -= 2 * RT_PI;
        if (!ccw)
            a = -a, turn = -turn; // (clockwise, the angles are measured that way too)
        add_arc(d, c, x, y, a, turn, true);
    } else if (type == 4) {
        int degree = (int)RT_CLAMP(whole(t, end, 94), 0, 100);
        bool weighted = whole(t, end, 73) != 0;
        whole(t, end, 74);
        int64_t nk = whole(t, end, 95), n = whole(t, end, 96);
        if (nk < 0 || n < 0 || nk > end - *t || n > end - *t)
            return;
        double *k = rt_alloc((size_t)(nk + 1) * sizeof(double)), *w = rt_alloc((size_t)(n + 1) * sizeof(double));
        V3 *p = rt_alloc((size_t)(n + 1) * sizeof(V3));
        if (k && w && p) {
            bool all = true;
            for (int64_t i = 0; i < nk; i++)
                k[i] = real(t, end, 40);
            for (int64_t i = 0; i < n; i++) {
                p[i].x = real(t, end, 10), p[i].y = real(t, end, 20);
                all &= *t < end && (*t)->code == 42;
                w[i] = real(t, end, 42);
            }
            NurbsCurve c = { degree, (int)n, k, p, weighted && all ? w : NULL };
            if (nk == n + degree + 1 && nurbs_curve_ok(&c))
                add_nurbs(d, &c);
            else
                for (int64_t i = 0; i < n; i++)
                    add_point(d, p[i]);
        }
        rt_free(k);
        rt_free(w);
        rt_free(p);
        while (*t < end && ((*t)->code == 97 || (*t)->code == 11 || (*t)->code == 21 || (*t)->code == 12 || (*t)->code == 22
                            || (*t)->code == 13 || (*t)->code == 23)) // the points it was fitted to
            ++*t;
    }
}

typedef struct Crossing {
    double along;
    int32_t line;
} Crossing;

static bool comes_before(const Crossing *a, const Crossing *b)
{
    return a->line != b->line ? a->line < b->line : a->along < b->along;
}

static void sort_crossings(Crossing *c, size_t n)
{
    for (size_t start = n / 2, end = n; end > 1;) { // (a heap sort)
        if (start) {
            start--;
        } else {
            Crossing x = c[--end];
            c[end] = c[0];
            c[0] = x;
        }
        for (size_t i = start;;) {
            size_t k = 2 * i + 1;
            if (k >= end)
                break;
            if (k + 1 < end && comes_before(&c[k], &c[k + 1]))
                k++;
            if (!comes_before(&c[i], &c[k]))
                break;
            Crossing x = c[i];
            c[i] = c[k], c[k] = x;
            i = k;
        }
    }
}

// One of a pattern's sets of parallel lines, clipped to the rings: where each crosses them, the parts in between
static bool hatch_lines(Dxf *d, const Xform *at, double angle, const double base[2], const double step[2],
                        const double *dash, int ndash, double z, uint32_t rgba)
{
    double dx = rt_cos(angle), dy = rt_sin(angle), apart = step[1] * dx - step[0] * dy, slip = step[0] * dx + step[1] * dy;
    double lo = 1e300, hi = -1e300, period = 0;
    for (size_t i = 0; i < d->nring; i++) {
        double k = (d->ring[i][1] - base[1]) * dx - (d->ring[i][0] - base[0]) * dy;
        lo = RT_MIN(lo, k), hi = RT_MAX(hi, k);
    }
    if (!(apart > 1e-300 || apart < -1e-300) || !((hi - lo) / (apart < 0 ? -apart : apart) < 20000))
        return false; // (too fine to draw line by line)
    for (int i = 0; i < ndash; i++)
        period += dash[i] < 0 ? -dash[i] : dash[i];
    Crossing *c = NULL;
    size_t n = 0, cap = 0;
    bool ok = true;
    for (size_t r = 0; ok && r < d->nrings; r++)
        for (uint32_t a = d->rings[r], e = d->rings[r + 1], i = a; ok && i < e; i++) {
            const double *p = d->ring[i], *q = d->ring[i + 1 < e ? i + 1 : a];
            double pk = ((p[1] - base[1]) * dx - (p[0] - base[0]) * dy) / apart, qk = ((q[1] - base[1]) * dx - (q[0] - base[0]) * dy) / apart;
            double pt = (p[0] - base[0]) * dx + (p[1] - base[1]) * dy, qt = (q[0] - base[0]) * dx + (q[1] - base[1]) * dy;
            double from = RT_MIN(pk, qk), to = RT_MAX(pk, qk);
            if (!(from > -1e9 && to < 1e9))
                continue;
            int32_t k = (int32_t)from - 1;
            while (k < from)
                k++;
            for (; k < to; k++) { // (a corner right on a line counts for one of its two sides)
                if (!model_room((void **)&c, &cap, n + 1, sizeof(c[0])) || n > 5000000) {
                    ok = false;
                    break;
                }
                c[n].line = k;
                c[n++].along = pt + (qt - pt) * (k - pk) / (qk - pk);
            }
        }
    sort_crossings(c, n);
    size_t made = 0;
    for (size_t i = 0; ok && i + 1 < n && !d->m->failed; i += 2) {
        if (c[i].line != c[i + 1].line) {
            i--;
            continue;
        }
        double k = c[i].line, ox = base[0] + k * step[0], oy = base[1] + k * step[1], a = c[i].along - k * slip, b = c[i + 1].along - k * slip;
#define ON_LINE(t) xform_point(at, v3(ox + (t) * dx, oy + (t) * dy, z))
        if (ndash < 1 || !(period > 0) || !((b - a) / period < 5000) || made > 3000000) {
            model_line(d->m, ON_LINE(a), ON_LINE(b), rgba);
            continue;
        }
        double whole_ones = a / period, t = (double)((int64_t)whole_ones - (whole_ones < 0)) * period;
        for (int j = 0; t < b; j = (j + 1) % ndash) {
            double len = dash[j] < 0 ? -dash[j] : dash[j], s = RT_MAX(t, a), e = RT_MIN(t + len, b);
            if (dash[j] >= 0 && e >= s) {
                model_line(d->m, ON_LINE(s), ON_LINE(e), rgba);
                made++;
            }
            t += len;
        }
    }
    rt_free(c);
    return ok;
}

static void hatch_solid(Dxf *d, const Xform *at, int64_t style, double z, uint32_t rgba)
{
    double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
    for (size_t i = 0; i < d->nring; i++)
        for (int k = 0; k < 2; k++)
            lo[k] = RT_MIN(lo[k], d->ring[i][k]), hi[k] = RT_MAX(hi[k], d->ring[i][k]);
    Cdt *c = &d->cdt;
    if (d->nring < 3 || !model_room((void **)&d->ids, &d->cids, d->nring, sizeof(d->ids[0]))
        || !cdt_start(c, lo[0], lo[1], hi[0], hi[1]) || !cdt_points(c, (const double(*)[2])d->ring, d->nring, d->ids)) {
        d->m->skipped++;
        return;
    }
    for (size_t r = 0; r < d->nrings; r++) {
        // every ring taken counter-clockwise: then a place's winding is how many rings it's inside
        double area = 0;
        uint32_t a = d->rings[r], e = d->rings[r + 1];
        for (uint32_t i = a; i < e; i++) {
            const double *p = d->ring[i], *q = d->ring[i + 1 < e ? i + 1 : a];
            area += (p[0] - lo[0]) * (q[1] - lo[1]) - (p[1] - lo[1]) * (q[0] - lo[0]);
        }
        for (uint32_t i = a; i < e; i++)
            cdt_edge(c, d->ids[i], d->ids[i + 1 < e ? i + 1 : a], area < 0 ? -1 : 1);
    }
    cdt_classify(c);
    uint32_t *to = !c->failed ? rt_alloc(c->np * sizeof(uint32_t)) : NULL;
    if (!to) {
        d->m->skipped++;
        return;
    }
    for (size_t t = 0; t < c->nt && !d->m->failed; t++) {
        int32_t in = c->t[t].wind;
        if (style == 2 ? in == 0 : style == 1 ? in != 1 : !(in & 1))
            continue;
        uint32_t v[3];
        for (int k = 0; k < 3; k++) {
            uint32_t i = c->t[t].v[k];
            if (!to[i])
                to[i] = model_vertex_unlit(d->m, xform_point(at, v3(c->at[i][0], c->at[i][1], z)), rgba) + 1;
            v[k] = to[i] - 1;
        }
        model_triangle(d->m, v[0], v[1], v[2]);
    }
    rt_free(to);
}

static void hatch(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    uint32_t rgba = color_of(d, e, at);
    Xform own = dxf_plane(e), m = xform_mul(&at->at, &own);
    double z = dxf_point(e, 10, v3(0, 0, 0)).z;
    bool solid = dxf_int(e, 70, 0) & 1;
    int64_t style = dxf_int(e, 75, 0);
    const DxfTag *t = e->t, *end = e->end;
    while (t < end && t->code != 91)
        t++;
    int64_t paths = whole(&t, end, 91);
    d->nring = d->nrings = 0;
    for (int64_t i = 0; i < paths && t < end && !d->m->failed; i++) {
        while (t < end && t->code != 92 && t->code != 75 && t->code != 78)
            t++;
        if (t >= end || t->code != 92)
            break;
        int64_t flags = whole(&t, end, 92);
        if (!model_room((void **)&d->rings, &d->crings, d->nrings + 2, sizeof(d->rings[0]))) {
            dxf_no_memory(d);
            return;
        }
        d->rings[d->nrings] = (uint32_t)d->nring;
        d->npath = 0;
        if (flags & 2) { // a polyline
            bool bulges = whole(&t, end, 72) != 0;
            whole(&t, end, 73);
            int64_t n = whole(&t, end, 93);
            double bulge = 0;
            V3 p0 = v3(0, 0, 0);
            for (int64_t k = 0; k < n && t < end && t->code == 10; k++) {
                V3 p = v3(0, 0, 0);
                p.x = real(&t, end, 10), p.y = real(&t, end, 20);
                if (!d->npath) {
                    add_point(d, p);
                    p0 = p;
                } else {
                    add_bulge(d, p, bulge);
                }
                bulge = bulges ? real(&t, end, 42) : 0;
            }
            if (d->npath && bulge != 0)
                add_bulge(d, p0, bulge);
            path_to_ring(d);
        } else {
            int64_t n = whole(&t, end, 93);
            for (int64_t k = 0; k < n && t < end && t->code == 72 && !d->m->failed; k++) {
                hatch_edge(d, &t, end);
                // (sides are sometimes written the wrong way round: whichever end is nearer comes first)
                if (d->npath > 1 && d->nring > d->rings[d->nrings]) {
                    const double *last = d->ring[d->nring - 1];
                    V3 l = v3(last[0], last[1], 0);
                    if (v3_dist(l, d->path[d->npath - 1]) < v3_dist(l, d->path[0]))
                        for (size_t a = 0, b = d->npath - 1; a < b; a++, b--) {
                            V3 x = d->path[a];
                            d->path[a] = d->path[b], d->path[b] = x;
                        }
                }
                path_to_ring(d);
            }
        }
        bool good = d->nring >= d->rings[d->nrings] + 3;
        for (size_t k = d->rings[d->nrings]; k < d->nring; k++)
            good &= v3_finite(v3(d->ring[k][0], d->ring[k][1], 0));
        if (good)
            d->rings[++d->nrings] = (uint32_t)d->nring;
        else
            d->nring = d->rings[d->nrings];
    }
    if (!d->nrings || d->m->failed)
        return;
    if (!solid) {
        while (t < end && t->code != 78)
            t++;
        int64_t sets = whole(&t, end, 78);
        bool drawn = sets > 0;
        for (int64_t i = 0; i < sets && drawn && t < end && t->code == 53; i++) {
            double angle = real(&t, end, 53) * RT_PI / 180, base[2], step[2], dash[32];
            base[0] = real(&t, end, 43), base[1] = real(&t, end, 44), step[0] = real(&t, end, 45), step[1] = real(&t, end, 46);
            int64_t n = whole(&t, end, 79);
            int got = 0;
            for (int64_t k = 0; k < n && t < end && t->code == 49; k++, t++)
                if (got < 32)
                    dash[got++] = t->d;
            drawn = hatch_lines(d, &m, angle, base, step, dash, got, z, rgba);
        }
        if (drawn)
            return;
        // (no pattern in the file, or one too fine: filled, but dimly)
        rgba = (rgba & 0xff000000) | ((rgba & 0xfefefe) >> 1);
    }
    hatch_solid(d, &m, style, z, rgba);
}

// ---------------------------------------------------------------------------
// The rest

static void solid(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Xform own = dxf_plane(e), m = xform_mul(&at->at, &own);
    uint32_t rgba = color_of(d, e, at);
    V3 p[4];
    for (int i = 0; i < 4; i++) {
        static const int code[4] = { 10, 11, 13, 12 }; // (its corners go across, not round)
        p[i] = dxf_point(e, code[i], dxf_point(e, 12, v3(0, 0, 0)));
    }
    double q[4][2];
    for (int i = 0; i < 4; i++)
        q[i][0] = p[i].x, q[i][1] = p[i].y;
    dxf_fill(d, &m, (const double(*)[2])q, 4, p[0].z, rgba);
    Stroke s = { rgba, -1, 1, dxf_number(e, 39, 0) };
    if (s.thickness != 0) {
        d->npath = 0;
        for (int i = 0; i < 4; i++)
            add_point(d, p[i]);
        draw_path(d, &m, true, &s);
        dxf_fill(d, &m, (const double(*)[2])q, 4, p[0].z + s.thickness, rgba);
    }
}

static void face3d(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    V3 p[4];
    p[2] = dxf_point(e, 12, v3(0, 0, 0));
    for (int i = 0; i < 4; i++)
        p[i] = xform_point(&at->at, dxf_point(e, 10 + i, p[2]));
    p[2] = xform_point(&at->at, dxf_point(e, 12, v3(0, 0, 0)));
    bool three = v3_dist(p[2], p[3]) == 0;
    mesh_face(d, p, three ? 3 : 4, color_of(d, e, at));
}

// The point of a leader: a filled triangle at p, away from q
static void arrow(Dxf *d, const DxfPlace *at, V3 p, V3 q, double size, uint32_t rgba)
{
    double len = v3_dist(p, q);
    if (!(len > 0) || !(size > 0))
        return;
    size = RT_MIN(size, len);
    V3 x = v3_scale(v3_sub(q, p), size / len), side = v3(-x.y / 6, x.x / 6, 0);
    uint32_t v[3] = { model_vertex_unlit(d->m, xform_point(&at->at, p), rgba),
                      model_vertex_unlit(d->m, xform_point(&at->at, v3_sub(v3_add(p, x), side)), rgba),
                      model_vertex_unlit(d->m, xform_point(&at->at, v3_add(v3_add(p, x), side)), rgba) };
    model_triangle(d->m, v[0], v[1], v[2]);
}

static void leader(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Stroke s = stroke_of(d, e, at);
    s.thickness = 0;
    V3 p;
    d->npath = 0;
    for (const DxfTag *t = e->t; next_point(&t, e->end, 10, &p);)
        add_point(d, p);
    if (d->npath < 2)
        return;
    draw_path(d, &at->at, false, &s);
    if (dxf_int(e, 71, 1))
        arrow(d, at, d->path[0], d->path[1], d->arrow, s.rgba);
}

// MULTILEADER: lines, each from its point to where they join, and a note (its other contents, blocks, are left out)
static void multileader(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Stroke s = stroke_of(d, e, at);
    s.thickness = 0;
    s.rgba = s.rgba ? s.rgba : 0xffffffff;
    V3 text_at = v3(0, 0, 0), along = v3(1, 0, 0), normal = v3(0, 0, 1), join = v3(0, 0, 0), p;
    double height = 0, spacing = 1, width = 0, size = d->arrow;
    const DxfTag *note = NULL;
    int attach = 1;
    enum { OUTSIDE, CONTEXT, LEADER, LINE } in = OUTSIDE;
    for (const DxfTag *t = e->t; t < e->end && !d->m->failed; t++) {
        if (t->code == 300 && tag_is(t, "CONTEXT_DATA{")) {
            in = CONTEXT;
        } else if (t->code == 302 && tag_is(t, "LEADER{")) {
            in = LEADER;
        } else if (t->code == 304 && tag_is(t, "LEADER_LINE{")) {
            in = LINE;
            d->npath = 0;
        } else if (t->code == 305 && in == LINE) {
            in = LEADER;
            if (d->npath) {
                add_point(d, join);
                draw_path(d, &at->at, false, &s);
                arrow(d, at, d->path[0], d->path[1], size, s.rgba);
            }
        } else if (t->code == 303 && in == LEADER) {
            in = CONTEXT;
        } else if (t->code == 301 && in == CONTEXT) {
            in = OUTSIDE;
        } else if (in == LINE && t->code == 10) {
            const DxfTag *u = t;
            if (next_point(&u, e->end, 10, &p))
                add_point(d, p);
        } else if (in == LEADER && t->code == 10) {
            const DxfTag *u = t;
            next_point(&u, e->end, 10, &join);
        } else if (in == CONTEXT) {
            const DxfTag *u = t;
            switch (t->code) {
            case 304: note = t; break;
            case 11: next_point(&u, e->end, 11, &normal); break;
            case 12: next_point(&u, e->end, 12, &text_at); break;
            case 13: next_point(&u, e->end, 13, &along); break;
            case 41: height = t->d; break;
            case 43: width = t->d; break;
            case 45: spacing = t->d; break;
            case 140: size = t->d; break;
            case 171: attach = (int)t->i; break;
            }
        }
    }
    if (note && note->n && height > 0) {
        Xform own;
        own.z = v3_unit_or(normal, v3(0, 0, 1));
        own.x = v3_unit_or(along, v3(1, 0, 0));
        own.y = v3_cross(own.z, own.x);
        own.o = text_at;
        Xform m = xform_mul(&at->at, &own);
        dxf_formatted(d, &m, note->s, note->n, -1, height, width, attach == 2 ? 2 : attach == 3 ? 3 : 1, spacing, s.rgba, s.rgba);
    }
}

// MLINE: several lines side by side, each so far along the corners' mitres
static void mline(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Stroke s = stroke_of(d, e, at);
    s.thickness = 0;
    bool closed = dxf_int(e, 71, 0) & 2;
    int64_t lines = RT_CLAMP(dxf_int(e, 73, 0), 0, 64);
    for (int64_t k = 0; k < lines; k++) {
        d->npath = 0;
        const DxfTag *t = e->t;
        V3 p, miter;
        while (next_point(&t, e->end, 11, &p) && next_point(&t, e->end, 13, &miter)) {
            int64_t which = -1;
            double off = 0;
            for (; t < e->end && t->code != 11; t++) {
                if (t->code == 74 && ++which == k && t + 1 < e->end && t[1].code == 41)
                    off = t[1].d;
            }
            add_point(d, v3_mad(p, miter, off));
        }
        draw_path(d, &at->at, closed, &s);
    }
}

static void run(Dxf *d, const DxfTag *t, const DxfTag *end, const DxfPlace *at, bool paper);

static void place_block(Dxf *d, const DxfTag *name, const DxfEntity *e, const DxfPlace *at, const Xform *where)
{
    uint32_t i = name ? names_find(&d->block_names, name->s, name->n) : NAME_NONE;
    if (i == NAME_NONE || at->depth >= MAX_DEPTH || d->blocks[i].open)
        return;
    DxfBlock *b = &d->blocks[i];
    DxfPlace in;
    Xform base = xform_identity();
    base.o = v3_scale(b->base, -1);
    Xform m = xform_mul(where, &base);
    in.at = xform_mul(&at->at, &m);
    in.rgba = color_of(d, e, at);
    in.ltype = ltype_of(d, e, at);
    const DxfLayer *l = layer_of(d, e, at);
    in.layer_rgba = l ? l->rgba : at->layer_rgba;
    in.layer_ltype = l ? l->ltype : at->layer_ltype;
    in.layer_off = l ? l->off : at->layer_off;
    in.depth = at->depth + 1;
    b->open = true;
    run(d, b->t, b->end, &in, false);
    b->open = false;
}

static void insert(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
    Xform own = dxf_plane(e), turn = xform_identity();
    double a = dxf_number(e, 50, 0) * RT_PI / 180, c = rt_cos(a), s = rt_sin(a);
    double sx = dxf_number(e, 41, 1), sy = dxf_number(e, 42, 1), sz = dxf_number(e, 43, 1);
    turn.x = v3(c * sx, s * sx, 0), turn.y = v3(-s * sy, c * sy, 0), turn.z = v3(0, 0, sz);
    turn.o = dxf_point(e, 10, v3(0, 0, 0));
    int64_t cols = RT_CLAMP(dxf_int(e, 70, 1), 1, 32767), rows = RT_CLAMP(dxf_int(e, 71, 1), 1, 32767);
    double across = dxf_number(e, 44, 0), down = dxf_number(e, 45, 0);
    const DxfTag *name = dxf_find(e, 2);
    for (int64_t r = 0; r < rows; r++)
        for (int64_t k = 0; k < cols && !d->m->failed; k++) {
            Xform one = turn;
            double x = across * (double)k, y = down * (double)r;
            one.o = v3_add(one.o, v3(c * x - s * y, s * x + c * y, 0));
            Xform m = xform_mul(&own, &one);
            place_block(d, name, e, at, &m);
            if (++d->done > MAX_ENTITIES || (!(d->done & 0xfff) && model_cancelled(d->m))) {
                model_fail(d->m, "blocks in blocks come to too many entities (over %d million)", MAX_ENTITIES / 1000000);
                return;
            }
        }
}

static const char *const silent[] = { "VIEWPORT", "ATTDEF", "SEQEND", "VERTEX", "ENDBLK", "BLOCK", "ENDSEC", "ACAD_PROXY_ENTITY",
                                      "LIGHT", "SUN", "SECTION" };

static void draw(Dxf *d, const DxfEntity *e, const DxfPlace *at)
{
#define IS(word) text_is(e->name, e->name_len, word)
    if (IS("LINE")) {
        Stroke s = stroke_of(d, e, at);
        V3 a = dxf_point(e, 10, v3(0, 0, 0));
        d->npath = 0;
        add_point(d, a);
        add_point(d, dxf_point(e, 11, a));
        if (s.thickness != 0) { // (raised along its normal, though its ends aren't in that plane)
            Xform own = dxf_plane(e), back = xform_rigid_inverse(&own), m = xform_mul(&at->at, &own);
            d->path[0] = xform_point(&back, d->path[0]), d->path[1] = xform_point(&back, d->path[1]);
            draw_path(d, &m, false, &s);
        } else {
            draw_path(d, &at->at, false, &s);
        }
    } else if (IS("LWPOLYLINE")) {
        lwpolyline(d, e, at);
    } else if (IS("CIRCLE") || IS("ARC")) {
        circle(d, e, at, e->name_len == 6);
    } else if (IS("TEXT") || IS("ATTRIB")) {
        if (!(e->name_len == 6 && dxf_int(e, 70, 0) & 1)) // (an attribute may be hidden)
            dxf_text(d, e, at, color_of(d, e, at));
    } else if (IS("MTEXT")) {
        dxf_mtext(d, e, at, color_of(d, e, at));
    } else if (IS("HATCH")) {
        hatch(d, e, at);
    } else if (IS("ELLIPSE")) {
        ellipse(d, e, at);
    } else if (IS("SPLINE")) {
        spline(d, e, at);
    } else if (IS("POINT")) {
        d->npath = 0;
        add_point(d, dxf_point(e, 10, v3(0, 0, 0)));
        Stroke s = { color_of(d, e, at), -1, 1, 0 };
        draw_path(d, &at->at, false, &s);
    } else if (IS("SOLID") || IS("TRACE")) {
        solid(d, e, at);
    } else if (IS("3DFACE")) {
        face3d(d, e, at);
    } else if (IS("MESH")) {
        mesh(d, e, at);
    } else if (IS("DIMENSION") || IS("ARC_DIMENSION") || IS("LARGE_RADIAL_DIMENSION")) {
        Xform m = xform_identity();
        place_block(d, dxf_find(e, 2), e, at, &m);
    } else if (IS("ACAD_TABLE")) {
        Xform m = xform_identity();
        m.o = dxf_point(e, 10, v3(0, 0, 0));
        place_block(d, dxf_find(e, 2), e, at, &m);
    } else if (IS("LEADER")) {
        leader(d, e, at);
    } else if (IS("MULTILEADER") || IS("MLEADER")) {
        multileader(d, e, at);
    } else if (IS("MLINE")) {
        mline(d, e, at);
    } else {
        for (int i = 0; i < (int)ARRAY_COUNT(silent); i++)
            if (IS(silent[i]))
                return;
        uint32_t n = names_find(&d->left_out, e->name, e->name_len);
        names_set(&d->left_out, e->name, e->name_len, n == NAME_NONE ? 1 : n + 1);
    }
#undef IS
}

// The entity that begins at t (a 0)
static void entity_at(DxfEntity *e, const DxfTag *t, const DxfTag *end)
{
    e->name = t->s, e->name_len = t->n;
    e->t = ++t;
    e->end = NULL;
    for (; t < end && t->code != 0; t++)
        if (!e->end && (t->code == 101 || t->code >= 1000)) // (what follows is another object's, or a program's own)
            e->end = t;
    if (!e->end)
        e->end = t;
    e->next = t;
}

static void run(Dxf *d, const DxfTag *t, const DxfTag *end, const DxfPlace *at, bool paper)
{
    const DxfTag *start = t;
    while (t < end && !d->m->failed) {
        if (t->code != 0) {
            t++;
            continue;
        }
        DxfEntity e;
        entity_at(&e, t, end);
        t = e.next;
        if (++d->done > MAX_ENTITIES) {
            model_fail(d->m, "blocks in blocks come to too many entities (over %d million)", MAX_ENTITIES / 1000000);
            return;
        }
        if (!(d->done & 0xfff)) {
            if (model_cancelled(d->m))
                return;
            if (!at->depth)
                model_progress(d->m, (size_t)(end - start) + (size_t)(t - start), (size_t)(end - start) * 2);
        }
        bool line = text_is(e.name, e.name_len, "POLYLINE"), block = text_is(e.name, e.name_len, "INSERT");
        const DxfTag *parts_end = t; // what belongs to it: VERTEXes or ATTRIBs, up to SEQEND
        if (line || block) {
            while (parts_end < end && (tag_is(parts_end, "VERTEX") || tag_is(parts_end, "ATTRIB") || tag_is(parts_end, "SEQEND"))) {
                bool last = tag_is(parts_end, "SEQEND");
                DxfEntity part;
                entity_at(&part, parts_end, end);
                parts_end = part.next;
                if (last)
                    break;
            }
            t = parts_end;
        }
        const DxfLayer *l = layer_of(d, &e, at);
        if (dxf_int(&e, 60, 0) == 1 || (l && l->frozen) || ((l ? l->off : at->layer_off) && !block))
            continue;
        if (!at->depth) {
            if ((dxf_int(&e, 67, 0) == 1) != paper)
                continue;
            d->m->objects++;
        }
        if (line) {
            old_polyline(d, &e, at, parts_end);
        } else if (block) {
            insert(d, &e, at);
            for (const DxfTag *p = e.next; p < parts_end && !d->m->failed;) {
                DxfEntity part;
                entity_at(&part, p, parts_end);
                const DxfLayer *pl = layer_of(d, &part, at);
                if (tag_is(p, "ATTRIB") && dxf_int(&part, 60, 0) != 1 && !(pl && (pl->off || pl->frozen)))
                    draw(d, &part, at);
                p = part.next;
            }
        } else {
            draw(d, &e, at);
        }
    }
}

// ---------------------------------------------------------------------------
// The sections before the entities

static void unit_named(Dxf *d, int64_t u)
{
    static const char *const names[] = { "", "in", "ft", "mi", "mm", "cm", "m", "km", "\xc2\xb5in", "mil", "yd", "\xc3\x85", "nm",
                                         "\xc2\xb5m", "dm", "dam", "hm", "Gm", "AU", "ly", "pc", "ft" };
    if (u > 0 && u < (int64_t)ARRAY_COUNT(names))
        rt_strcpy(d->m->unit, sizeof(d->m->unit), names[u]);
}

static void header(Dxf *d, const DxfTag *t, const DxfTag *end)
{
    double size = 0, scale = 1;
    int year = 0;
    for (; t + 1 < end; t++) {
        if (t->code != 9)
            continue;
        const DxfTag *v = t + 1;
        if (tag_is(t, "$ACADVER") && v->code == 1 && v->n == 6) {
            const char *s = v->s + 2;
            int64_t n = 0;
            if (text_int(&s, v->s + 6, &n))
                year = (int)n;
        } else if (tag_is(t, "$DWGCODEPAGE") && kind_of(v->code) == TEXT_TAG) {
            for (uint32_t i = 0; i < v->n; i++) {
                const char *s = v->s + i;
                int64_t n;
                if (*s >= '0' && *s <= '9' && text_int(&s, v->s + v->n, &n)) {
                    if (n > 0 && n < 65536 && IsValidCodePage((UINT)n))
                        d->code_page = (UINT)n;
                    break;
                }
            }
        } else if (tag_is(t, "$INSUNITS") && v->code == 70) {
            unit_named(d, v->i);
        } else if (tag_is(t, "$LTSCALE") && v->code == 40 && v->d > 0) {
            d->ltscale = v->d;
        } else if (tag_is(t, "$DIMASZ") && v->code == 40) {
            size = v->d;
        } else if (tag_is(t, "$DIMSCALE") && v->code == 40 && v->d > 0) {
            scale = v->d;
        }
    }
    d->utf8 = year >= 1021; // (AutoCAD 2007 on)
    d->arrow = size * scale;
}

// Adds an item to one of the drawing's lists, found again by the name in `tag`
#define ADD(list, count, cap, names, tag, item) \
    (model_room((void **)&d->list, &d->cap, d->count + 1, sizeof(d->list[0])) \
     && (d->list[d->count] = (item), names_set(&d->names, (tag)->s, (tag)->n, (uint32_t)d->count)) && (d->count++, true))

static void tables(Dxf *d, const DxfTag *start, const DxfTag *end)
{
    for (int pass = 0; pass < 2; pass++) // (layers name line types, so those come first)
        for (const DxfTag *t = start; t < end && !d->m->failed;) {
            if (t->code != 0) {
                t++;
                continue;
            }
            DxfEntity e;
            entity_at(&e, t, end);
            const DxfTag *name = dxf_find(&e, 2);
            bool ok = true;
            if (pass == 0 && name && tag_is(t, "LTYPE")) {
                DxfLtype lt;
                memset(&lt, 0, sizeof(lt));
                for (const DxfTag *u = e.t; u < e.end; u++)
                    if (u->code == 49 && lt.n < DXF_MAX_DASHES && u->d > -1e9 && u->d < 1e9) {
                        lt.e[lt.n++] = u->d;
                        lt.len += u->d < 0 ? -u->d : u->d;
                    }
                ok = ADD(ltypes, nltypes, cltypes, ltype_names, name, lt);
            } else if (pass == 1 && name && tag_is(t, "LAYER")) {
                DxfLayer l;
                int64_t c = dxf_int(&e, 62, 7);
                const DxfTag *rgb = dxf_find(&e, 420), *lt = dxf_find(&e, 6);
                l.off = c < 0;
                l.frozen = dxf_int(&e, 70, 0) & 1;
                l.rgba = rgb ? dxf_true_color((uint32_t)rgb->i) : dxf_indexed((int)RT_CLAMP(c < 0 ? -c : c, 0, 255));
                l.ltype = lt ? ltype_named(d, lt) : -1;
                ok = ADD(layers, nlayers, clayers, layer_names, name, l);
            } else if (pass == 1 && name && tag_is(t, "STYLE")) {
                DxfStyle s;
                memset(&s, 0, sizeof(s));
                s.width = dxf_number(&e, 41, 1);
                s.oblique = dxf_number(&e, 50, 0) * RT_PI / 180;
                s.height = dxf_number(&e, 40, 0);
                const DxfTag *font = dxf_find(&e, 3), *family = NULL;
                for (const DxfTag *u = e.end; u < e.next; u++) { // (in AutoCAD's own data: the font's family)
                    if (u->code == 1000 && !family)
                        family = u;
                    if (u->code == 1071 && family)
                        s.bold = u->i >> 25 & 1, s.italic = u->i >> 24 & 1;
                }
                if (family && family->n)
                    font = family;
                if (font)
                    MultiByteToWideChar(CP_UTF8, 0, font->s, (int)RT_MIN(font->n, 60u), s.font, ARRAY_COUNT(s.font) - 1);
                ok = ADD(styles, nstyles, cstyles, style_names, name, s);
            }
            if (!ok)
                dxf_no_memory(d);
            t = e.next;
        }
}

static void blocks(Dxf *d, const DxfTag *t, const DxfTag *end)
{
    while (t < end && !d->m->failed) {
        if (t->code != 0 || !tag_is(t, "BLOCK")) {
            t++;
            continue;
        }
        DxfEntity e;
        entity_at(&e, t, end);
        DxfBlock b = { dxf_point(&e, 10, v3(0, 0, 0)), e.next, NULL, false };
        for (t = e.next; t < end && !(t->code == 0 && (tag_is(t, "ENDBLK") || tag_is(t, "BLOCK"))); t++)
            ;
        b.end = t;
        const DxfTag *name = dxf_find(&e, 2);
        if (name && !ADD(blocks, nblocks, cblocks, block_names, name, b))
            dxf_no_memory(d);
    }
}

static void say_left_out(Dxf *d)
{
    size_t at = 0;
    for (size_t i = 0; i < d->left_out.slots; i++) {
        const NameEntry *e = &d->left_out.e[i];
        if (!e->s || !e->n)
            continue;
        char one[48];
        int n = rt_snprintf(one, sizeof(one), "%s%.*s", at ? ", " : "not shown: ", (int)RT_MIN(e->n, (size_t)24), e->s);
        if (n <= 0 || at + (size_t)n + 5 > sizeof(d->m->note)) {
            rt_strcpy(d->m->note + at, sizeof(d->m->note) - at, "...");
            return;
        }
        rt_strcpy(d->m->note + at, sizeof(d->m->note) - at, one);
        at += (size_t)n;
    }
}

bool dxf_load(Model *m, const uint8_t *data, size_t size)
{
    static const char binary[] = "AutoCAD Binary DXF\r\n\x1a"; // (and a 0)
    Dxf d;
    memset(&d, 0, sizeof(d));
    d.m = m;
    d.code_page = 1252;
    d.ltscale = 1;
    d.layer_names.any_case = d.ltype_names.any_case = d.style_names.any_case = d.block_names.any_case = true;
    bool is_binary = size > sizeof(binary) && !memcmp(data, binary, sizeof(binary));
    rt_snprintf(m->format, sizeof(m->format), "DXF%s", is_binary ? " (binary)" : "");
    if (is_binary)
        read_binary(&d, data + sizeof(binary), data + size);
    else
        read_text(&d, (const char *)data + (size > 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf ? 3 : 0),
                  (const char *)data + size);
    const DxfTag *entities = NULL, *entities_end = NULL, *end = d.tags + d.ntags;
    for (int pass = 0; pass < 2 && !m->failed && !model_cancelled(m); pass++)
        for (const DxfTag *t = d.tags; t + 1 < end; t++) {
            if (t->code != 0 || !tag_is(t, "SECTION") || t[1].code != 2)
                continue;
            const DxfTag *name = t + 1, *from = t + 2;
            for (t = from; t < end && !(t->code == 0 && (tag_is(t, "ENDSEC") || tag_is(t, "SECTION"))); t++)
                ;
            if (pass == 0 && tag_is(name, "HEADER"))
                header(&d, from, t);
            else if (pass == 0 && tag_is(name, "TABLES"))
                tables(&d, from, t);
            else if (pass == 1 && tag_is(name, "BLOCKS"))
                blocks(&d, from, t);
            else if (pass == 1 && tag_is(name, "ENTITIES"))
                entities = from, entities_end = t;
            t--;
        }
    if (!m->failed && !entities && !d.nblocks && !d.nlayers)
        model_fail(m, "not a DXF file");
    DxfPlace at = { xform_identity(), 0xffffffff, 0xffffffff, -1, -1, false, 0 };
    for (int paper = 0; paper < 2 && !m->failed && entities && !m->nidx && !m->nlines; paper++)
        run(&d, entities, entities_end, &at, paper != 0);
    if (!m->failed && !model_cancelled(m)) {
        say_left_out(&d);
        double x = m->hi.x - m->lo.x, y = m->hi.y - m->lo.y, z = m->hi.z - m->lo.z, wide = RT_MAX(x, y);
        m->flat = (m->nidx || m->nlines) && z <= wide * (d.solids ? 1e-6 : 0.01);
        if (!m->nidx && !m->nlines)
            model_fail(m, "there's nothing in this drawing to show%s%.*s", m->note[0] ? " (" : "", 100, m->note);
    }
    rt_free(d.tags);
    rt_free(d.layers);
    rt_free(d.ltypes);
    rt_free(d.styles);
    rt_free(d.blocks);
    rt_free(d.path);
    rt_free(d.wide);
    rt_free(d.drawn);
    rt_free(d.ring);
    rt_free(d.rings);
    rt_free(d.ids);
    names_free(&d.layer_names);
    names_free(&d.ltype_names);
    names_free(&d.style_names);
    names_free(&d.block_names);
    names_free(&d.left_out);
    cdt_free(&d.cdt);
    glyphs_free(&d.glyphs);
    return !m->failed;
}
