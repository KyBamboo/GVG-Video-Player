// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// model.c - what the 3D model readers share: the growing lists of vertices, triangles and lines, normals for meshes
// without them, numbers and text. See model.h.
#include "model.h"
#include "shells.h"
#include <objbase.h>

#define MAX_FILE ((size_t)3 << 30)
#define MAX_VERTICES ((size_t)100000000)
#define MAX_INDICES ((size_t)180000000) // 60 million triangles
#define MAX_LINES ((size_t)40000000)
#define MAX_TEXTURE 4096 // pixels on a side: larger pictures are halved until they fit
#define MAX_TEXTURE_BYTES ((size_t)1 << 30) // all of them together
#define CREASE_COS 0.8191520442889918 // 35 degrees: faces that meet at less are shaded as one curved surface

bool model_cancelled(const Model *m)
{
    return m->job && m->job->cancel;
}

void model_progress(Model *m, size_t done, size_t total)
{
    if (m->job && total)
        m->job->permille = (LONG)((double)done / (double)total * 1000.0);
}

bool model_fail(Model *m, const char *fmt, ...)
{
    if (!m->failed) {
        va_list ap;
        va_start(ap, fmt);
        rt_vsnprintf(m->err, sizeof(m->err), fmt, ap);
        va_end(ap);
        m->failed = true;
    }
    return false;
}

bool model_room(void **p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
        return true;
    size_t n = *cap + *cap / 2;
    n = RT_MAX(n, need);
    n = RT_MAX(n, (size_t)64);
    if (n > ((size_t)1 << 40) / size)
        return false;
    void *bigger = rt_realloc(*p, n * size);
    if (!bigger)
        return false;
    *p = bigger;
    *cap = n;
    return true;
}

// ---------------------------------------------------------------------------
// Vertices, triangles, lines

static void grow_box(Model *m, V3 p)
{
    m->lo.x = RT_MIN(m->lo.x, p.x), m->hi.x = RT_MAX(m->hi.x, p.x);
    m->lo.y = RT_MIN(m->lo.y, p.y), m->hi.y = RT_MAX(m->hi.y, p.y);
    m->lo.z = RT_MIN(m->lo.z, p.z), m->hi.z = RT_MAX(m->hi.z, p.z);
}

static void place(Model *m, V3 p, float out[3])
{
    if (!m->have_origin) { // (the first point met: everything else is near it, for the size of the model)
        m->have_origin = true;
        m->origin = m->lo = m->hi = p;
    }
    grow_box(m, p);
    out[0] = (float)(p.x - m->origin.x);
    out[1] = (float)(p.y - m->origin.y);
    out[2] = (float)(p.z - m->origin.z);
}

static int16_t snorm(double v)
{
    return (int16_t)(v >= 1 ? 32767 : v <= -1 ? -32767 : v * 32767 + (v < 0 ? -0.5 : 0.5));
}

static void set_normal(ModelVertex *v, double x, double y, double z)
{
    v->n[0] = snorm(x), v->n[1] = snorm(y), v->n[2] = snorm(z);
    v->n[3] = MODEL_LIT;
}

uint32_t model_vertex(Model *m, V3 p, const V3 *n, uint32_t rgba, const float *uv)
{
    if (m->failed || !v3_finite(p))
        return MODEL_NONE;
    if (m->nv >= MAX_VERTICES) {
        model_fail(m, "too many points (over %d million)", (int)(MAX_VERTICES / 1000000));
        return MODEL_NONE;
    }
    if (!model_room((void **)&m->v, &m->cv, m->nv + 1, sizeof(m->v[0]))) {
        model_fail(m, "not enough memory for this model");
        return MODEL_NONE;
    }
    ModelVertex *v = &m->v[m->nv];
    place(m, p, v->p);
    v->n[3] = 0;
    if (n && v3_finite(*n)) {
        double len = v3_len(*n);
        if (len > 1e-12)
            set_normal(v, n->x / len, n->y / len, n->z / len);
    }
    v->rgba = rgba;
    v->uv[0] = uv ? uv[0] : 0;
    v->uv[1] = uv ? uv[1] : 0;
    return (uint32_t)m->nv++;
}

uint32_t model_vertex_unlit(Model *m, V3 p, uint32_t rgba)
{
    uint32_t i = model_vertex(m, p, NULL, rgba, NULL);
    if (i != MODEL_NONE)
        m->v[i].n[3] = MODEL_UNLIT;
    return i;
}

void model_triangle(Model *m, uint32_t a, uint32_t b, uint32_t c)
{
    if (m->failed)
        return;
    if (a == MODEL_NONE || b == MODEL_NONE || c == MODEL_NONE) {
        m->skipped++;
        return;
    }
    if (m->nidx + 3 > MAX_INDICES) {
        model_fail(m, "too many triangles (over %d million)", (int)(MAX_INDICES / 3000000));
        return;
    }
    if (!m->ngroups)
        model_group(m, -1, false);
    if (!model_room((void **)&m->idx, &m->cidx, m->nidx + 3, sizeof(m->idx[0]))) {
        model_fail(m, "not enough memory for this model");
        return;
    }
    if (!m->ngroups)
        return;
    uint32_t *i = m->idx + m->nidx;
    i[0] = a, i[1] = b, i[2] = c;
    m->nidx += 3;
    m->groups[m->ngroups - 1].count += 3;
}

void model_line(Model *m, V3 a, V3 b, uint32_t rgba)
{
    if (m->failed)
        return;
    if (!v3_finite(a) || !v3_finite(b)) {
        m->skipped++;
        return;
    }
    if (m->nlines >= MAX_LINES) {
        model_fail(m, "too many lines (over %d million)", (int)(MAX_LINES / 1000000));
        return;
    }
    if (!model_room((void **)&m->lines, &m->clines, m->nlines + 1, sizeof(m->lines[0]))) {
        model_fail(m, "not enough memory for this model");
        return;
    }
    ModelLine *l = &m->lines[m->nlines++];
    place(m, a, l->a);
    place(m, b, l->b);
    l->rgba = rgba;
}

void model_dashed(Model *m, V3 a, V3 b, size_t first)
{
    if (m->failed || m->nlines <= first || !v3_finite(a) || !v3_finite(b))
        return;
    if (!model_room((void **)&m->dashed, &m->cdashed, m->ndashed + 1, sizeof(m->dashed[0]))) {
        model_fail(m, "not enough memory for this model");
        return;
    }
    ModelDashed *l = &m->dashed[m->ndashed++];
    place(m, a, l->a);
    place(m, b, l->b);
    l->first = (uint32_t)first, l->count = (uint32_t)(m->nlines - first);
}

void model_group(Model *m, int texture, bool clear)
{
    if (m->ngroups) {
        ModelGroup *g = &m->groups[m->ngroups - 1];
        if (g->texture == texture && g->clear == clear)
            return;
        if (!g->count) { // (nothing in it yet)
            g->texture = texture;
            g->clear = clear;
            return;
        }
    }
    if (!model_room((void **)&m->groups, &m->cgroups, (size_t)m->ngroups + 1, sizeof(m->groups[0]))) {
        model_fail(m, "not enough memory for this model");
        return;
    }
    ModelGroup *g = &m->groups[m->ngroups++];
    g->first = (uint32_t)m->nidx;
    g->count = 0;
    g->texture = texture;
    g->clear = clear;
}

// A picture's pixels (RGBA, straight alpha) by one of GVG's own decoders
static bool decode_ours(const uint8_t *data, size_t size, uint8_t **px, uint32_t *w, uint32_t *h)
{
#ifdef GVG_THUMBS
    return false; // (the thumbnail DLL has none of them, to stay small: Windows' take PNG and JPEG, nearly all there are)
#else
    int depth = 0;
    char format[64], err[96];
    if (image_decode_ours(data, size, 0, 1, px, w, h, &depth, format, sizeof(format), err, sizeof(err)) && depth == 8 && *w
        && *h)
        return true;
    rt_free(*px);
    return false;
#endif
}

// A picture by GVG's own decoders, or by Windows' for the kinds that has none for
static bool decode_texture(const uint8_t *data, size_t size, bool solid, Image *im)
{
    uint8_t *px = NULL;
    uint32_t w = 0, h = 0;
    if (!decode_ours(data, size, &px, &w, &h)) {
        if (!image_decode(data, size, MAX_TEXTURE, im) || !im->pixels) {
            image_free(im);
            return false;
        }
        for (size_t i = 0; solid && i < (size_t)im->width * im->height; i++) { // (its colours come times their alpha)
            uint8_t *p = (uint8_t *)&im->pixels[i];
            uint32_t a = p[3];
            for (int c = 0; c < 3 && a && a < 255; c++)
                p[c] = (uint8_t)RT_MIN((p[c] * 255 + a / 2) / a, 255u);
            p[3] = 255;
        }
        return true;
    }
    for (size_t i = 0; solid && i < (size_t)w * h; i++)
        px[4 * i + 3] = 255;
    while (w > MAX_TEXTURE || h > MAX_TEXTURE) { // halved: each pixel the mean of up to four
        uint32_t hw = RT_MAX(w / 2, 1u), hh = RT_MAX(h / 2, 1u);
        for (uint32_t y = 0; y < hh; y++)
            for (uint32_t x = 0; x < hw; x++) {
                const uint8_t *a = px + 4 * ((size_t)w * RT_MIN(2 * y, h - 1) + RT_MIN(2 * x, w - 1));
                const uint8_t *b = px + 4 * ((size_t)w * RT_MIN(2 * y + 1, h - 1) + RT_MIN(2 * x, w - 1));
                size_t right = 2 * x + 1 < w ? 4 : 0;
                uint8_t *to = px + 4 * ((size_t)hw * y + x);
                for (int c = 0; c < 4; c++)
                    to[c] = (uint8_t)((a[c] + a[c + right] + b[c] + b[c + right] + 2) / 4);
            }
        w = hw, h = hh;
    }
    for (size_t i = 0; i < (size_t)w * h; i++) { // to blue first, colours times their alpha
        uint8_t *p = px + 4 * i, r = p[0];
        uint32_t a = p[3];
        p[0] = (uint8_t)((p[2] * a + 127) / 255), p[1] = (uint8_t)((p[1] * a + 127) / 255);
        p[2] = (uint8_t)((r * a + 127) / 255);
    }
    im->pixels = (uint32_t *)px;
    im->width = im->full_width = w, im->height = im->full_height = h;
    return true;
}

int model_texture(Model *m, const uint8_t *data, size_t size, bool solid)
{
    ModelTexture t;
    memset(&t, 0, sizeof(t));
    if (!data || !size || m->texture_bytes > MAX_TEXTURE_BYTES || !decode_texture(data, size, solid, &t.image))
        return -1;
    size_t n = (size_t)t.image.width * t.image.height;
    m->texture_bytes += n * 4;
    for (size_t i = 0; !t.clear && i < n; i++)
        t.clear = t.image.pixels[i] >> 24 != 255;
    if (!model_room((void **)&m->textures, &m->ctextures, (size_t)m->ntextures + 1, sizeof(m->textures[0]))) {
        image_free(&t.image);
        return -1;
    }
    m->textures[m->ntextures] = t;
    return m->ntextures++;
}

uint32_t model_rgba(double r, double g, double b, double a)
{
    double c[4] = { r, g, b, a };
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        double x = c[i] > 0 ? c[i] < 1 ? c[i] : 1 : 0;
        v |= (uint32_t)(x * 255 + 0.5) << (8 * i);
    }
    return v;
}

// Twice the area of the triangle a, b, c in the plane: above 0 where it's counter-clockwise
static double area2(const double a[2], const double b[2], const double c[2])
{
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

void model_polygon(Model *m, Cdt *c, const uint32_t *v, const V3 *at, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (v[i] == MODEL_NONE) {
            m->skipped++;
            return;
        }
    if (n <= 3) {
        if (n == 3)
            model_triangle(m, v[0], v[1], v[2]);
        return;
    }
    // Which way it faces (Newell's sum, which holds for any shape), and its corners as that side sees them
    V3 sum = v3(0, 0, 0), o = at[0];
    for (size_t i = 0; i < n; i++)
        sum = v3_add(sum, v3_cross(v3_sub(at[i], o), v3_sub(at[(i + 1) % n], o)));
    V3 up = v3_unit_or(sum, v3(0, 0, 0)), right = v3_any_normal(up), over = v3_cross(up, right);
    double few[8][2], (*p)[2] = n <= 8 ? few : rt_alloc(n * sizeof(p[0]));
    if (!p) {
        model_fail(m, "not enough memory for this model");
        return;
    }
    double lo[2] = { 0, 0 }, hi[2] = { 0, 0 };
    for (size_t i = 0; i < n; i++) {
        V3 d = v3_sub(at[i], o);
        p[i][0] = v3_dot(d, right), p[i][1] = v3_dot(d, over);
        for (int k = 0; k < 2; k++)
            lo[k] = RT_MIN(lo[k], p[i][k]), hi[k] = RT_MAX(hi[k], p[i][k]);
    }
    // A fan from its first corner (of four: from the first or second, whichever's cut across is shorter) if no corner
    // turns the wrong way
    size_t from = 0;
    if (n == 4) {
        bool first = area2(p[0], p[1], p[2]) > 0 && area2(p[0], p[2], p[3]) > 0;
        bool second = area2(p[1], p[2], p[3]) > 0 && area2(p[1], p[3], p[0]) > 0;
        if (second && (!first || v3_dist(at[1], at[3]) < v3_dist(at[0], at[2]) * 0.999))
            from = 1;
    }
    bool fan = true;
    if (n > 4) {
        for (size_t i = 0; fan && i < n; i++)
            fan = area2(p[i], p[(i + 1) % n], p[(i + 2) % n]) >= 0 && (i < 1 || i + 1 >= n || area2(p[0], p[i], p[i + 1]) >= 0);
    }
    uint32_t few_ids[64], *ids = n <= 64 ? few_ids : NULL;
    if (!fan && !ids)
        ids = rt_alloc(n * sizeof(ids[0]));
    if (!fan && ids && cdt_start(c, lo[0], lo[1], hi[0], hi[1]) && cdt_points(c, (const double(*)[2])p, n, ids)) {
        for (size_t i = 0; i < n; i++)
            cdt_edge(c, ids[i], ids[(i + 1) % n], 1);
        cdt_classify(c);
        size_t made = c->failed ? 0 : c->np;
        uint32_t *back = made ? rt_alloc(made * sizeof(back[0])) : NULL; // the triangulation's points to the vertices
        for (size_t i = 0; back && i < made; i++)
            back[i] = MODEL_NONE;
        for (size_t i = 0; back && i < n; i++)
            back[ids[i]] = v[i];
        bool whole = back != NULL; // (one that crosses itself has corners where it does: left as a fan)
        for (size_t t = 0; whole && t < c->nt; t++)
            for (int k = 0; k < 3; k++)
                whole &= !c->t[t].wind || back[c->t[t].v[k]] != MODEL_NONE;
        for (size_t t = 0; whole && t < c->nt; t++)
            if (c->t[t].wind)
                model_triangle(m, back[c->t[t].v[0]], back[c->t[t].v[1]], back[c->t[t].v[2]]);
        rt_free(back);
        fan = !whole;
    } else {
        fan = true;
    }
    for (size_t i = 1; fan && i + 1 < n; i++)
        model_triangle(m, v[from], v[(from + i) % n], v[(from + i + 1) % n]);
    if (ids != few_ids)
        rt_free(ids);
    if (p != few)
        rt_free(p);
}

// Groups with the same picture put together (a file may go from one material to another thousands of times, and each
// group is drawn by itself). See-through ones stay in order, after the rest.
static bool merge_groups(Model *m)
{
    int keys = m->ntextures + 1, n = m->ngroups;
    if (n <= 1)
        return true;
    size_t *count = rt_alloc(((size_t)keys + 1) * sizeof(size_t));
    uint32_t *idx = rt_alloc(m->nidx * sizeof(uint32_t));
    ModelGroup *groups = rt_alloc(((size_t)keys + (size_t)n) * sizeof(ModelGroup));
    bool ok = count && idx && groups;
    if (ok) {
        for (int i = 0; i < n; i++)
            if (!m->groups[i].clear)
                count[m->groups[i].texture + 2] += m->groups[i].count;
        int made = 0;
        for (int k = 0; k < keys; k++) {
            count[k + 1] += count[k];
            if (count[k + 1] > count[k]) {
                ModelGroup g = { (uint32_t)count[k], (uint32_t)(count[k + 1] - count[k]), k - 1, false };
                groups[made++] = g;
            }
        }
        size_t end = count[keys];
        for (int i = 0; i < n; i++) {
            ModelGroup *g = &m->groups[i];
            size_t *to = g->clear ? &end : &count[g->texture + 1];
            if (g->clear && g->count) {
                if (made && groups[made - 1].clear && groups[made - 1].texture == g->texture) {
                    groups[made - 1].count += g->count;
                } else {
                    groups[made] = *g;
                    groups[made++].first = (uint32_t)end;
                }
            }
            memcpy(idx + *to, m->idx + g->first, g->count * sizeof(uint32_t));
            *to += g->count;
        }
        rt_free(m->idx);
        rt_free(m->groups);
        m->idx = idx, m->groups = groups, m->ngroups = made;
        m->cidx = m->nidx, m->cgroups = (size_t)(keys + n);
        idx = NULL, groups = NULL;
    }
    rt_free(count);
    rt_free(idx);
    rt_free(groups);
    return ok || model_fail(m, "not enough memory for this model");
}

void model_free(Model *m)
{
    for (int i = 0; i < m->ntextures; i++)
        image_free(&m->textures[i].image);
    rt_free(m->textures);
    rt_free(m->groups);
    rt_free(m->lines);
    rt_free(m->dashed);
    rt_free(m->idx);
    rt_free(m->v);
    memset(m, 0, sizeof(*m));
}

// ---------------------------------------------------------------------------
// Normals

// (a hash table of their exact positions)
bool model_same_places(Model *m, uint32_t *at)
{
    size_t slots = 1024;
    while (slots < m->nv + m->nv / 2)
        slots *= 2;
    uint32_t *table = rt_alloc(slots * sizeof(uint32_t)); // a vertex + 1; 0 empty
    if (!table)
        return false;
    for (size_t i = 0; i < m->nv; i++) {
        if (!(i & 0xffff) && model_cancelled(m))
            break;
        float *p = m->v[i].p;
        uint32_t k[3];
        for (int c = 0; c < 3; c++)
            p[c] += 0.0f; // (-0 and 0 are one place)
        memcpy(k, p, sizeof(k));
        uint64_t h = (k[0] * 0x9E3779B97F4A7C15ull) ^ (k[1] * 0xC2B2AE3D27D4EB4Full) ^ (k[2] * 0x165667B19E3779F9ull);
        size_t s = (size_t)(h ^ (h >> 29)) & (slots - 1);
        while (table[s] && memcmp(m->v[table[s] - 1].p, p, sizeof(k)))
            s = (s + 1) & (slots - 1);
        if (!table[s])
            table[s] = (uint32_t)i + 1;
        at[i] = table[s] - 1;
    }
    rt_free(table);
    return true;
}

typedef struct FaceNormal {
    float n[3]; // unit length (0: the triangle has no area)
    float area;
} FaceNormal;

// Normals for the vertices that have none: at each place the triangles meeting there that lie within CREASE_COS of
// each other share one, weighted by their areas; a vertex whose triangles then differ is split into as many
static bool make_normals(Model *m)
{
    size_t missing = 0;
    for (size_t i = 0; i < m->nv; i++)
        missing += m->v[i].n[3] == 0;
    if (!missing)
        return true;
    size_t tris = m->nidx / 3, nv = m->nv;
    uint32_t *at = rt_alloc(nv * sizeof(uint32_t));
    uint32_t *start = rt_alloc((nv + 1) * sizeof(uint32_t)); // each place's corners: list[start[p]] to list[start[p + 1]]
    uint32_t *list = rt_alloc(m->nidx * sizeof(uint32_t));
    uint32_t *split = NULL; // the next vertex split off this one, + 1 (0: none)
    size_t csplit = 0;
    FaceNormal *fn = rt_alloc(tris * sizeof(FaceNormal));
    bool ok = at && start && list && fn && model_room((void **)&split, &csplit, nv + 1, sizeof(uint32_t))
           && model_same_places(m, at);
    for (size_t t = 0; ok && t < tris; t++) {
        const uint32_t *i = m->idx + 3 * t;
        const float *a = m->v[i[0]].p, *b = m->v[i[1]].p, *c = m->v[i[2]].p;
        V3 u = v3((double)b[0] - a[0], (double)b[1] - a[1], (double)b[2] - a[2]);
        V3 w = v3((double)c[0] - a[0], (double)c[1] - a[1], (double)c[2] - a[2]);
        V3 n = v3_cross(u, w);
        double len = v3_len(n);
        if (len > 0) {
            fn[t].n[0] = (float)(n.x / len), fn[t].n[1] = (float)(n.y / len), fn[t].n[2] = (float)(n.z / len);
            fn[t].area = (float)len;
            if (!(fn[t].area > 0))
                fn[t].area = 1e-30f; // (too small for a float: still a direction)
        }
        for (int k = 0; k < 3; k++)
            start[at[i[k]] + 1]++;
    }
    for (size_t i = 0; ok && i < nv; i++)
        start[i + 1] += start[i];
    for (size_t c = 0; ok && c < m->nidx; c++) // (start[] moves up to each place's end as its list fills)
        list[start[at[m->idx[c]]]++] = (uint32_t)c;
    for (size_t i = nv; ok && i > 0; i--)
        start[i] = start[i - 1];
    if (ok)
        start[0] = 0;

    for (size_t p = 0; ok && p < nv; p++) {
        if (!(p & 0xfff) && model_cancelled(m))
            break;
        uint32_t s = start[p], e = start[p + 1];
        for (uint32_t k = s; k < e; k++) {
            uint32_t c = list[k], vi = m->idx[c];
            if (m->v[vi].n[3] == MODEL_LIT || m->v[vi].n[3] == MODEL_UNLIT)
                continue; // (it came with one)
            const FaceNormal *f = &fn[c / 3];
            double x = 0, y = 0, z = 0;
            // (a place where thousands of triangles meet: those nearest in the list speak for the rest)
            uint32_t from = k - s > 48 ? k - 48 : s, to = e - k > 48 ? k + 48 : e;
            for (uint32_t j = from; j < to; j++) {
                const FaceNormal *g = &fn[list[j] / 3];
                double d = (double)f->n[0] * g->n[0] + (double)f->n[1] * g->n[1] + (double)f->n[2] * g->n[2];
                if (d >= CREASE_COS)
                    x += (double)g->n[0] * g->area, y += (double)g->n[1] * g->area, z += (double)g->n[2] * g->area;
            }
            double len = rt_sqrt(x * x + y * y + z * z);
            ModelVertex want = m->v[vi];
            if (len > 0)
                set_normal(&want, x / len, y / len, z / len);
            else
                set_normal(&want, 0, 0, 1);
            want.n[3] = 1; // (one worked out here; made MODEL_LIT at the end)
            // the vertex itself if it's still free, else one split off it with this normal, else a new one
            uint32_t v = vi;
            for (;;) {
                if (m->v[v].n[3] == 0) {
                    m->v[v] = want;
                    break;
                }
                if (!memcmp(m->v[v].n, want.n, sizeof(want.n)))
                    break;
                if (split[v]) {
                    v = split[v] - 1;
                    continue;
                }
                if (m->nv >= MAX_VERTICES || !model_room((void **)&m->v, &m->cv, m->nv + 1, sizeof(m->v[0]))
                    || !model_room((void **)&split, &csplit, m->nv + 1, sizeof(uint32_t))) {
                    ok = false;
                    break;
                }
                m->v[m->nv] = want;
                split[v] = (uint32_t)m->nv + 1;
                v = (uint32_t)m->nv++;
                break;
            }
            m->idx[c] = v;
            if (!ok)
                break;
        }
    }
    for (size_t i = 0; ok && i < m->nv; i++) {
        if (m->v[i].n[3] == 0) // (no triangle uses it)
            set_normal(&m->v[i], 0, 0, 1);
        else if (m->v[i].n[3] == 1)
            m->v[i].n[3] = MODEL_LIT;
    }
    rt_free(at);
    rt_free(start);
    rt_free(list);
    rt_free(split);
    rt_free(fn);
    return ok || model_fail(m, "not enough memory for this model");
}

// ---------------------------------------------------------------------------
// Loading

static uint8_t *read_file(Model *m, const wchar_t *path, size_t *size)
{
    *size = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    LARGE_INTEGER n = { 0 };
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &n)) {
        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
        model_fail(m, "can't read the file");
        return NULL;
    }
    uint8_t *data = NULL;
    size_t got = 0;
    if (!n.QuadPart)
        model_fail(m, "the file is empty");
    else if ((uint64_t)n.QuadPart > MAX_FILE)
        model_fail(m, "too big to open (over 3 GB)");
    else if (!(data = rt_alloc((size_t)n.QuadPart)))
        model_fail(m, "not enough memory for this model");
    while (data && got < (size_t)n.QuadPart && !model_cancelled(m)) {
        DWORD part = 0, want = (DWORD)RT_MIN((size_t)n.QuadPart - got, (size_t)8 << 20);
        if (!ReadFile(f, data + got, want, &part, NULL) || !part) {
            model_fail(m, "can't read the file");
            break;
        }
        got += part;
    }
    CloseHandle(f);
    if (m->failed || model_cancelled(m)) {
        rt_free(data);
        return NULL;
    }
    *size = got;
    return data;
}

static bool has_extension(const wchar_t *path, const char *ext)
{
    size_t n = rt_wcslen(path), e = rt_strlen(ext);
    if (n <= e || path[n - e - 1] != L'.')
        return false;
    for (size_t i = 0; i < e; i++) {
        wchar_t c = path[n - e + i];
        if ((c >= L'A' && c <= L'Z' ? c + 32 : c) != (wchar_t)ext[i])
            return false;
    }
    return true;
}

bool model_load(const wchar_t *path, Model *m, ModelJob *job)
{
    memset(m, 0, sizeof(*m));
    m->job = job;
    size_t size;
    uint8_t *d = read_file(m, path, &size);
    if (!d)
        return model_fail(m, "cancelled");
    return model_load_data(path, d, size, true, m, job);
}

bool model_load_data(const wchar_t *path, uint8_t *d, size_t size, bool beside, Model *m, ModelJob *job)
{
    memset(m, 0, sizeof(*m));
    m->job = job;
    m->path = beside ? path : NULL;
    bool ok;
    if (has_extension(path, "stl"))
        ok = stl_load(m, d, size);
    else if (has_extension(path, "obj"))
        ok = obj_load(m, d, size);
    else if (has_extension(path, "3mf"))
        ok = threemf_load(m, d, size);
    else if (has_extension(path, "dxf"))
        ok = dxf_load(m, d, size);
    else if (has_extension(path, "fbx"))
        ok = fbx_load(m, d, size);
    else if (has_extension(path, "step") || has_extension(path, "stp"))
        ok = step_load(m, d, size);
    else
        ok = model_fail(m, "not a kind of model GVG opens");
    rt_free(d);
    if (model_cancelled(m))
        ok = model_fail(m, "cancelled");
    if (ok && !m->failed && !m->nidx && !m->nlines)
        ok = model_fail(m, "there's nothing in it to show");
    if (ok && !m->failed)
        ok = merge_groups(m) && make_normals(m);
    if (model_cancelled(m))
        ok = model_fail(m, "cancelled");
    if (ok && m->skipped && !m->note[0])
        rt_snprintf(m->note, sizeof(m->note), "%zu damaged parts left out", m->skipped);
    m->job = NULL;
    m->path = NULL;
    return ok && !m->failed;
}

uint8_t *model_read_beside(const Model *m, const char *name, size_t len, size_t max, size_t *size)
{
    *size = 0;
    if (!m->path || !len || len > 1000)
        return NULL;
    char utf8[1024];
    memcpy(utf8, name, len);
    utf8[len] = 0;
    wchar_t rel[1024], full[2100];
    if (rt_utf8_to_wide(utf8, rel, ARRAY_COUNT(rel)) <= 0)
        return NULL;
    size_t dir = (size_t)(rt_path_filename(m->path) - m->path);
    const wchar_t *tries[2] = { rel, rt_path_filename(rel) }; // (as written, then just its name)
    for (int i = 0; i < 2; i++) {
        const wchar_t *r = tries[i];
        size_t n = rt_wcslen(r);
        // (only files in the model's folder or below it: never a drive, a share or a folder above)
        bool away = r[0] == L'\\' || r[0] == L'/';
        for (size_t k = 0; k < n; k++)
            away |= r[k] == L':' || (r[k] == L'.' && r[k + 1] == L'.');
        if (away || !n || dir + n + 1 > ARRAY_COUNT(full) || (i && tries[0] == tries[1]))
            continue;
        memcpy(full, m->path, dir * sizeof(wchar_t));
        memcpy(full + dir, r, (n + 1) * sizeof(wchar_t));
        uint8_t *d = image_read_file(full, max, size);
        if (d)
            return d;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Names

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

// Where the name is in the table, or the empty place it would go
static size_t name_slot(const NameMap *map, const char *s, size_t n, uint32_t hash)
{
    size_t i = hash & (map->slots - 1);
    for (; map->e[i].s; i = (i + 1) & (map->slots - 1)) {
        const NameEntry *e = &map->e[i];
        if (e->hash != hash || e->n != n)
            continue;
        size_t k = 0;
        while (k < n && (map->any_case ? lower(e->s[k]) == lower(s[k]) : e->s[k] == s[k]))
            k++;
        if (k == n)
            break;
    }
    return i;
}

static uint32_t name_hash(const NameMap *map, const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)(map->any_case ? lower(s[i]) : s[i])) * 16777619u;
    return h ^ h >> 15;
}

uint32_t names_find(const NameMap *map, const char *s, size_t n)
{
    if (!map->count)
        return NAME_NONE;
    const NameEntry *e = &map->e[name_slot(map, s, n, name_hash(map, s, n))];
    return e->s ? e->value : NAME_NONE;
}

bool names_set(NameMap *map, const char *s, size_t n, uint32_t value)
{
    if (map->count * 2 >= map->slots) {
        NameMap bigger = { NULL, map->slots ? map->slots * 2 : 64, map->count, map->any_case };
        bigger.e = rt_alloc(bigger.slots * sizeof(NameEntry));
        if (!bigger.e)
            return false;
        for (size_t i = 0; i < map->slots; i++)
            if (map->e[i].s)
                bigger.e[name_slot(&bigger, map->e[i].s, map->e[i].n, map->e[i].hash)] = map->e[i];
        rt_free(map->e);
        *map = bigger;
    }
    uint32_t hash = name_hash(map, s, n);
    NameEntry *e = &map->e[name_slot(map, s, n, hash)];
    map->count += !e->s;
    e->s = s, e->n = n, e->hash = hash, e->value = value;
    return true;
}

void names_free(NameMap *map)
{
    rt_free(map->e);
    memset(map, 0, sizeof(*map));
}

// ---------------------------------------------------------------------------
// Text

void text_spaces(const char **p, const char *end)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t'))
        s++;
    *p = s;
}

// 10^e for the e a double can have exactly, then by repeated use
static double scale10(double v, int e)
{
    static const double p[23] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                  1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };
    while (e > 0) {
        int k = RT_MIN(e, 22);
        v *= p[k];
        e -= k;
    }
    while (e < 0) {
        int k = RT_MIN(-e, 22);
        v /= p[k];
        e += k;
    }
    return v;
}

bool text_double(const char **p, const char *end, double *v)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t'))
        s++;
    bool neg = false;
    if (s < end && (*s == '-' || *s == '+'))
        neg = *s++ == '-';
    uint64_t m = 0;
    int digits = 0, exp = 0;
    bool any = false;
    for (; s < end && *s >= '0' && *s <= '9'; s++) {
        any = true;
        if (digits < 19) {
            m = m * 10 + (uint64_t)(*s - '0');
            digits += m != 0;
        } else {
            exp++;
        }
    }
    if (s < end && *s == '.') {
        s++;
        for (; s < end && *s >= '0' && *s <= '9'; s++) {
            any = true;
            if (digits < 19) {
                m = m * 10 + (uint64_t)(*s - '0');
                digits += m != 0;
                exp--;
            }
        }
    }
    if (!any)
        return false;
    if (s < end && (*s == 'e' || *s == 'E' || *s == 'd' || *s == 'D')) {
        const char *q = s + 1;
        bool eneg = false;
        int e = 0;
        if (q < end && (*q == '-' || *q == '+'))
            eneg = *q++ == '-';
        if (q < end && *q >= '0' && *q <= '9') {
            for (; q < end && *q >= '0' && *q <= '9'; q++)
                e = RT_MIN(e * 10 + (*q - '0'), 10000);
            exp += eneg ? -e : e;
            s = q;
        }
    }
    double d = m ? scale10((double)m, RT_CLAMP(exp, -400, 400)) : 0;
    *v = neg ? -d : d;
    *p = s;
    return true;
}

bool text_int(const char **p, const char *end, int64_t *v)
{
    const char *s = *p;
    while (s < end && (*s == ' ' || *s == '\t'))
        s++;
    bool neg = false;
    if (s < end && (*s == '-' || *s == '+'))
        neg = *s++ == '-';
    if (s >= end || *s < '0' || *s > '9')
        return false;
    int64_t n = 0;
    for (; s < end && *s >= '0' && *s <= '9'; s++)
        n = n < ((int64_t)1 << 58) ? n * 10 + (*s - '0') : n;
    *v = neg ? -n : n;
    *p = s;
    return true;
}

bool text_is(const char *s, size_t n, const char *word)
{
    size_t i = 0;
    for (; i < n && word[i]; i++) {
        char a = s[i], b = word[i];
        a = a >= 'A' && a <= 'Z' ? (char)(a + 32) : a;
        b = b >= 'A' && b <= 'Z' ? (char)(b + 32) : b;
        if (a != b)
            return false;
    }
    return i == n && !word[i];
}

char *text_to_utf8(const uint8_t *d, size_t size, UINT cp, size_t *out_size)
{
    *out_size = 0;
    if (size > 0x3fffffff)
        return NULL;
    wchar_t *wide = NULL;
    const wchar_t *w = NULL;
    int n = 0;
    if (size >= 2 && ((d[0] == 0xff && d[1] == 0xfe) || (d[0] == 0xfe && d[1] == 0xff))) {
        n = (int)((size - 2) / 2);
        wide = rt_alloc(((size_t)n + 1) * sizeof(wchar_t));
        for (int i = 0; wide && i < n; i++)
            wide[i] = d[0] == 0xff ? (wchar_t)(d[2 + 2 * i] | d[3 + 2 * i] << 8) : (wchar_t)(d[2 + 2 * i] << 8 | d[3 + 2 * i]);
        w = wide;
    } else if (cp != CP_UTF8 && size) {
        n = MultiByteToWideChar(cp, 0, (const char *)d, (int)size, NULL, 0);
        if (n <= 0)
            return NULL;
        wide = rt_alloc(((size_t)n + 1) * sizeof(wchar_t));
        if (wide)
            MultiByteToWideChar(cp, 0, (const char *)d, (int)size, wide, n);
        w = wide;
    } else {
        size_t skip = size >= 3 && d[0] == 0xef && d[1] == 0xbb && d[2] == 0xbf ? 3 : 0;
        char *t = rt_alloc(size - skip + 1);
        if (t) {
            memcpy(t, d + skip, size - skip);
            *out_size = size - skip;
        }
        return t;
    }
    if (!w)
        return NULL;
    int bytes = n ? WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL) : 0;
    char *t = rt_alloc((size_t)bytes + 1);
    if (t && bytes)
        *out_size = (size_t)WideCharToMultiByte(CP_UTF8, 0, w, n, t, bytes, NULL, NULL);
    rt_free(wide);
    return t;
}

// ---------------------------------------------------------------------------
// gvg --model-info FILE [--dump OUT]: what a file holds, for the tests (tests/model_check.py). OUT: "GVGM", then
// u32 vertices, triangles, lines, groups; the origin (3 doubles); each vertex (ModelVertex: 3 floats,
// 4 int16, u32, 2 floats), triangle (3 u32), line (6 floats, u32) and group (2 u32, 2 int32)

static bool put_all(HANDLE f, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n) {
        DWORD part = (DWORD)RT_MIN(n, (size_t)1 << 28), put = 0;
        if (!WriteFile(f, b, part, &put, NULL) || put != part)
            return false;
        b += part, n -= part;
    }
    return true;
}

static bool dump(const Model *m, const wchar_t *path)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    uint32_t head[5];
    memcpy(head, "GVGM", 4);
    head[1] = (uint32_t)m->nv, head[2] = (uint32_t)(m->nidx / 3), head[3] = (uint32_t)m->nlines,
    head[4] = (uint32_t)m->ngroups;
    bool ok = put_all(f, head, sizeof(head)) && put_all(f, &m->origin, sizeof(m->origin))
           && put_all(f, m->v, m->nv * sizeof(m->v[0])) && put_all(f, m->idx, m->nidx * sizeof(m->idx[0]))
           && put_all(f, m->lines, m->nlines * sizeof(m->lines[0]));
    for (int i = 0; ok && i < m->ngroups; i++) {
        int32_t g[4] = { (int32_t)m->groups[i].first, (int32_t)m->groups[i].count, m->groups[i].texture,
                         m->groups[i].clear };
        ok = put_all(f, g, sizeof(g));
    }
    CloseHandle(f);
    return ok;
}

int model_info_main(int argc, wchar_t **argv)
{
    if (argc < 3)
        return 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED); // (Windows' picture decoders, for textures)
    const wchar_t *out = NULL;
    for (int i = 3; i + 1 < argc; i++) {
        if (!lstrcmpW(argv[i], L"--dump"))
            out = argv[++i];
    }
    Model m;
    ModelJob job = { 0, 0 };
    int64_t t0 = rt_now_hns();
    if (!model_load(argv[2], &m, &job)) {
        rt_log("model: failed: %s", m.err);
        model_free(&m);
        return 1;
    }
    double area = 0, volume = 0;
    for (size_t t = 0; t + 2 < m.nidx; t += 3) {
        const float *a = m.v[m.idx[t]].p, *b = m.v[m.idx[t + 1]].p, *c = m.v[m.idx[t + 2]].p;
        V3 A = v3(a[0], a[1], a[2]), B = v3(b[0], b[1], b[2]), C = v3(c[0], c[1], c[2]);
        V3 n = v3_cross(v3_sub(B, A), v3_sub(C, A));
        area += v3_len(n) / 2;
        volume += v3_dot(A, n) / 6;
    }
    rt_log("model: %s, %.1f ms", m.format, (double)(rt_now_hns() - t0) / HNS_PER_MS);
    rt_log("model: triangles %zu, vertices %zu, lines %zu, groups %d, textures %d", m.nidx / 3, m.nv, m.nlines, m.ngroups,
           m.ntextures);
    rt_log("model: box %.6f %.6f %.6f to %.6f %.6f %.6f", m.lo.x, m.lo.y, m.lo.z, m.hi.x, m.hi.y, m.hi.z);
    rt_log("model: area %.6f volume %.6f", area, volume);
    rt_log("model: unit [%s], %s up%s", m.unit, m.y_up ? "Y" : "Z", m.flat ? ", flat" : "");
    rt_log("model: note [%s]", m.note);
    size_t solid[3] = { 0 };
    uint32_t *of = rt_alloc(m.nv * sizeof(uint32_t));
    t0 = rt_now_hns();
    if (of && model_shells(&m, of, solid))
        rt_log("model: shells %zu solid, %zu uneven, %zu open, %.1f ms", solid[SHELL_SOLID], solid[SHELL_UNEVEN], solid[SHELL_OPEN],
               (double)(rt_now_hns() - t0) / HNS_PER_MS);
    rt_free(of);
    bool ok = !out || dump(&m, out);
    model_free(&m);
    return ok ? 0 : 1;
}
