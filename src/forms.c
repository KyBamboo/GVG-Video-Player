// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// forms.c - what the faces and edges of a 3D model are. See forms.h.
//
// A model is only triangles by now, a hole's wall a ring of flat strips. But their corners lie on what they were made from,
// to the last figure of the file, so that can be had back:
//
// - A flat face is the triangles round the one asked about that lie in its plane.
// - For something round, a first guess comes from the way the triangles next to it are turned (the normals round a cylinder
//   are all across its axis, those round a cone lean the same way), or from the corners alone (a ball). All the triangles
//   round about that fit it are gathered, it's fitted to their corners again by least squares, and so on, with less and less
//   room for a misfit. An edge that's round is found the same way from the places it goes through.
// - Any curved surface looks like a cylinder if one looks closely enough. What's really one ends somewhere: let a little more
//   be a misfit, and no more triangles come in. On other surfaces they do, and those aren't given a size.
// - A row of a ball's or a ring's triangles does lie on a cone, and ends. So balls are tried first, and a cone or a cylinder
//   whose neighbours go on bending as it does is taken for a piece of a ring (a rounded edge).
#include "forms.h"
#include <objbase.h>

#define SMOOTH_TURN 0.743 // the cosine of 42 degrees: more of a turn from one triangle to the next is an edge of the model,
                          // not something round cut into pieces (so a hole in nine pieces is a hole, one in eight is not)
#define MOST_TRIS 500000  // in one face
#define MOST_PATH 200000
#define MOST_FLAT 3000    // triangles in a piece of something round that are flat with each other
#define PATCH 1024        // triangles round about looked at for a first guess
#define EXACT 2e-5        // of the radius: how far off something round its corners may be, besides the numbers' rounding
#define TWO_PI (2 * RT_PI)

static double magnitude(double x)
{
    return x < 0 ? -x : x;
}

static V3 place(const Forms *f, uint32_t i)
{
    return v3(f->p[i][0], f->p[i][1], f->p[i][2]);
}

// ---------------------------------------------------------------------------
// The triangles and lines, corners at the same place joined

// How far apart two places can be and still be meant as one
static double same_place(const Forms *f)
{
    return RT_MAX(2 * f->grain, 2e-6 * f->size);
}

// Places in a grid of cells a little wider than they may be off, in a hash table of cells
typedef struct Weld {
    float (*p)[3];
    uint32_t *table, *next; // the first place (+ 1) with that hash; the next one after a place
    uint32_t n, mask;
    double cell, same;
} Weld;

static uint32_t cell_hash(const int64_t c[3])
{
    uint64_t h = (uint64_t)c[0] * 0x9E3779B97F4A7C15ull ^ (uint64_t)c[1] * 0xC2B2AE3D27D4EB4Full ^ (uint64_t)c[2] * 0x165667B19E3779F9ull;
    h ^= h >> 32;
    h *= 0xD6E8FEB86659FD93ull;
    return (uint32_t)(h >> 32);
}

static int64_t cell_of(double x, double cell)
{
    double q = x / cell;
    int64_t i = (int64_t)q;
    return q < (double)i ? i - 1 : i;
}

static uint32_t weld(Weld *w, const float p[3])
{
    int64_t lo[3], hi[3], own[3];
    for (int k = 0; k < 3; k++) {
        own[k] = cell_of(p[k], w->cell);
        lo[k] = cell_of(p[k] - w->same, w->cell), hi[k] = cell_of(p[k] + w->same, w->cell);
    }
    for (int64_t x = lo[0]; x <= hi[0]; x++)
        for (int64_t y = lo[1]; y <= hi[1]; y++)
            for (int64_t z = lo[2]; z <= hi[2]; z++) {
                int64_t c[3] = { x, y, z };
                for (uint32_t i = w->table[cell_hash(c) & w->mask]; i; i = w->next[i - 1]) {
                    const float *q = w->p[i - 1];
                    if (magnitude((double)q[0] - p[0]) <= w->same && magnitude((double)q[1] - p[1]) <= w->same
                        && magnitude((double)q[2] - p[2]) <= w->same)
                        return i - 1;
                }
            }
    uint32_t *slot = &w->table[cell_hash(own) & w->mask], i = w->n++;
    memcpy(w->p[i], p, 12);
    w->next[i] = *slot;
    *slot = i + 1;
    return i;
}

static double tens_below(double x) // the power of ten at or below it
{
    double t = 1;
    while (t > x)
        t /= 10;
    while (t * 10 <= x)
        t *= 10;
    return t;
}

// How far off the places are because the file has only some figures after the point, or only some altogether: half the last
// one's worth. 0: it has them all, or it's round numbers that they are
static double decimals_off(const Model *m, double most)
{
    size_t step = RT_MAX(m->nv / 2000, (size_t)1);
    for (int figures = 4; figures <= 6 && most > 1e-30; figures++) {
        double scale = 1, off_most = 0;
        for (int i = 1; i < figures; i++)
            scale *= 10;
        bool all = true;
        for (size_t i = 0; all && i < m->nv; i += step) {
            double at[3] = { m->v[i].p[0] + m->origin.x, m->v[i].p[1] + m->origin.y, m->v[i].p[2] + m->origin.z };
            for (int k = 0; all && k < 3; k++) {
                double x = magnitude(at[k]), unit;
                if (x < 1e-6 * most)
                    continue;
                unit = tens_below(x * (1 + 1e-7)) / scale;
                double room = (x + magnitude(k == 0 ? m->origin.x : k == 1 ? m->origin.y : m->origin.z)) * 1.2e-7 / unit + 1e-3;
                double q = x / unit, off = q - (double)(int64_t)(q + 0.5);
                all = room < 0.2 && magnitude(off) <= room;
                off_most = RT_MAX(off_most, unit / 2);
            }
        }
        if (all)
            return figures > 4 ? off_most : 0;
    }
    double unit = 1e-2;
    for (int figures = 2; figures <= 6; figures++, unit /= 10) {
        bool all = true, some = false;
        for (size_t i = 0; all && i < m->nv; i += step) {
            double at[3] = { m->v[i].p[0] + m->origin.x, m->v[i].p[1] + m->origin.y, m->v[i].p[2] + m->origin.z };
            for (int k = 0; all && k < 3; k++) {
                double q = magnitude(at[k] / unit), off = q - (double)(int64_t)(q + 0.5), room = magnitude(at[k]) * 2.4e-7 / unit + 1e-3;
                all = room < 0.1 && magnitude(off) <= room;
                double tenth = q / 10 - (double)(int64_t)(q / 10 + 0.5);
                some |= magnitude(tenth) > room / 10 + 1e-3;
            }
        }
        if (all)
            return some && figures > 2 ? unit / 2 : 0;
    }
    return 0;
}

bool forms_make(Forms *f, Model *m)
{
    double most = 0, lo[3] = { m->lo.x, m->lo.y, m->lo.z }, hi[3] = { m->hi.x, m->hi.y, m->hi.z };
    for (int k = 0; k < 3; k++)
        most = RT_MAX(most, RT_MAX(magnitude(lo[k]), magnitude(hi[k])));
    f->size = v3_dist(m->hi, m->lo) / 2;
    f->grain = most * 1.2e-7;
    f->slack = (m->edges ? 3 : 6) * f->grain + 2 * decimals_off(m, most);
    f->edges = m->edges;
    size_t ends = m->nv + 2 * (m->nlines + m->ndashed), dashes = 0, next = 0;
    for (size_t i = 0; i < m->ndashed; i++)
        dashes += m->dashed[i].count;
    uint32_t slots = 1024;
    if (ends >= 0x40000000 || !(f->size > 0))
        return false;
    while (slots < ends)
        slots *= 2;
    Weld w = { 0 };
    w.mask = slots - 1;
    w.same = same_place(f), w.cell = 8 * w.same;
    w.p = rt_alloc(RT_MAX(ends, (size_t)1) * sizeof(w.p[0]));
    w.table = rt_alloc(slots * sizeof(uint32_t));
    w.next = rt_alloc(RT_MAX(ends, (size_t)1) * sizeof(uint32_t));
    uint32_t *at = rt_alloc(RT_MAX(m->nv, (size_t)1) * sizeof(uint32_t));
    f->tri = rt_alloc(RT_MAX(m->nidx, (size_t)1) * sizeof(uint32_t));
    f->line = rt_alloc(RT_MAX(m->nlines + m->ndashed, (size_t)1) * 2 * sizeof(uint32_t));
    f->dash = rt_alloc(RT_MAX(dashes, (size_t)1) * sizeof(f->dash[0]));
    f->dash_of = rt_alloc(RT_MAX(dashes, (size_t)1) * sizeof(uint32_t));
    bool ok = w.p && w.table && w.next && at && f->tri && f->line && f->dash && f->dash_of;
    for (size_t i = 0; ok && i < m->nv; i++) {
        if (!(i & 0xffff) && model_cancelled(m))
            ok = false;
        at[i] = weld(&w, m->v[i].p);
    }
    for (size_t t = 0; ok && t + 2 < m->nidx; t += 3) {
        uint32_t a = at[m->idx[t]], b = at[m->idx[t + 1]], c = at[m->idx[t + 2]], *to = f->tri + (size_t)f->ntri * 3;
        if (a == b || b == c || c == a)
            continue;
        to[0] = a, to[1] = b, to[2] = c;
        f->ntri++;
    }
    for (size_t i = 0; ok && i < m->nlines; i++) {
        if (!(i & 0xffff) && model_cancelled(m))
            ok = false;
        const ModelDashed *whole = next < m->ndashed && m->dashed[next].first <= i ? &m->dashed[next] : NULL;
        uint32_t a = weld(&w, whole ? whole->a : m->lines[i].a), b = weld(&w, whole ? whole->b : m->lines[i].b);
        if (whole) {
            for (uint32_t k = 0; k < whole->count && f->ndash < dashes && a != b; k++) {
                memcpy(f->dash[f->ndash][0], m->lines[i + k].a, 12), memcpy(f->dash[f->ndash][1], m->lines[i + k].b, 12);
                f->dash_of[f->ndash++] = f->nline;
            }
            i += whole->count - 1, next++;
        }
        if (a != b)
            f->line[2 * f->nline] = a, f->line[2 * f->nline + 1] = b, f->nline++;
    }
    if (ok) { // (only as many places as there are)
        f->np = w.n;
        f->p = rt_alloc(RT_MAX(w.n, 1u) * sizeof(f->p[0]));
        ok = f->p != NULL;
        if (ok)
            memcpy(f->p, w.p, w.n * sizeof(f->p[0]));
    }
    rt_free(w.p);
    rt_free(w.table);
    rt_free(w.next);
    rt_free(at);
    if (!ok)
        forms_free(f);
    return ok;
}

void forms_free(Forms *f)
{
    rt_free(f->p), rt_free(f->tri), rt_free(f->line), rt_free(f->dash), rt_free(f->dash_of);
    rt_free(f->tri_from), rt_free(f->tri_of), rt_free(f->line_from), rt_free(f->line_of);
    rt_free(f->seen), rt_free(f->tris), rt_free(f->path);
    Forms none = { 0 };
    *f = none;
}

// For each place, which of the n things with `each` places have it: of[from[p]] to of[from[p + 1]]
static bool list_by_place(const uint32_t *things, uint32_t n, uint32_t each, uint32_t np, uint32_t **from, uint32_t **of)
{
    uint32_t *a = rt_alloc(((size_t)np + 2) * sizeof(uint32_t)), *b = rt_alloc(RT_MAX((size_t)n * each, (size_t)1) * sizeof(uint32_t));
    if (!a || !b) {
        rt_free(a);
        rt_free(b);
        return false;
    }
    size_t all = (size_t)n * each;
    for (size_t i = 0; i < all; i++)
        a[things[i] + 2]++;
    for (uint32_t p = 0; p < np; p++)
        a[p + 2] += a[p + 1];
    for (size_t i = 0; i < all; i++)
        b[a[things[i] + 1]++] = (uint32_t)(i / each);
    *from = a, *of = b;
    return true;
}

static bool ready(Forms *f)
{
    if (f->seen)
        return true;
    if (!f->p || !(f->tri_from || list_by_place(f->tri, f->ntri, 3, f->np, &f->tri_from, &f->tri_of))
        || !(f->line_from || list_by_place(f->line, f->nline, 2, f->np, &f->line_from, &f->line_of)))
        return false;
    f->seen = rt_alloc(RT_MAX(f->ntri, 1u) * sizeof(uint32_t));
    return f->seen != NULL;
}

uint32_t forms_place(const Forms *f, const float p[3])
{
    double same = same_place(f);
    float lo = (float)(p[0] - same), hi = (float)(p[0] + same);
    for (uint32_t i = 0; i < f->np; i++)
        if (f->p[i][0] >= lo && f->p[i][0] <= hi && magnitude((double)f->p[i][1] - p[1]) <= same
            && magnitude((double)f->p[i][2] - p[2]) <= same)
            return i;
    return FORMS_NONE;
}

bool forms_line(const Forms *f, const float from[3], const float to[3], uint32_t *a, uint32_t *b)
{
    for (uint32_t i = 0; i < f->ndash; i++)
        if (!memcmp(f->dash[i][0], from, 12) && !memcmp(f->dash[i][1], to, 12)) {
            *a = f->line[2 * f->dash_of[i]], *b = f->line[2 * f->dash_of[i] + 1];
            return true;
        }
    *a = forms_place(f, from), *b = forms_place(f, to);
    return *a != *b && *a != FORMS_NONE && *b != FORMS_NONE;
}

static bool has(const uint32_t *t, uint32_t p)
{
    return t[0] == p || t[1] == p || t[2] == p;
}

uint32_t forms_triangle(Forms *f, uint32_t a, uint32_t b, uint32_t c)
{
    if (a == FORMS_NONE || b == FORMS_NONE || c == FORMS_NONE || !ready(f))
        return FORMS_NONE;
    for (uint32_t k = f->tri_from[a]; k < f->tri_from[a + 1]; k++) {
        const uint32_t *t = f->tri + (size_t)f->tri_of[k] * 3;
        if (has(t, b) && has(t, c))
            return f->tri_of[k];
    }
    return FORMS_NONE;
}

// The triangles on the other side of t's edge from a to b, one after the other (*it: 0 at first); FORMS_NONE after the last
static uint32_t across(const Forms *f, uint32_t t, uint32_t a, uint32_t b, uint32_t *it)
{
    if (f->tri_from[b + 1] - f->tri_from[b] < f->tri_from[a + 1] - f->tri_from[a]) { // (the place with fewer of them)
        uint32_t s = a;
        a = b, b = s;
    }
    for (uint32_t k = f->tri_from[a] + *it; k < f->tri_from[a + 1]; k++) {
        uint32_t u = f->tri_of[k];
        if (u != t && has(f->tri + (size_t)u * 3, b)) {
            *it = k - f->tri_from[a] + 1;
            return u;
        }
    }
    *it = f->tri_from[a + 1] - f->tri_from[a];
    return FORMS_NONE;
}

// A triangle's normal (by its corners' order) and how high it is over its longest side. False: so thin that rounding may
// have turned it any way
static bool normal_of(const Forms *f, uint32_t t, V3 *n, double *height)
{
    const uint32_t *i = f->tri + (size_t)t * 3;
    V3 a = place(f, i[0]), b = place(f, i[1]), c = place(f, i[2]);
    V3 u = v3_sub(b, a), w = v3_sub(c, a), cross = v3_cross(u, w), o = v3_sub(c, b);
    double area = v3_len(cross), longest = RT_MAX(v3_dot(u, u), RT_MAX(v3_dot(w, w), v3_dot(o, o)));
    *height = area / rt_sqrt(longest);
    if (!(*height > 16 * f->grain))
        return false;
    *n = v3_scale(cross, 1 / area);
    return true;
}

// Whether two triangles go round their common edge the same way: one of them is the wrong way round
static bool same_way(const Forms *f, uint32_t t, uint32_t u, uint32_t a, uint32_t b)
{
    int way[2] = { 0, 0 };
    for (int s = 0; s < 2; s++) {
        const uint32_t *i = f->tri + (size_t)(s ? u : t) * 3;
        for (int k = 0; k < 3; k++)
            if (i[k] == a && i[(k + 1) % 3] == b)
                way[s] = 1;
    }
    return way[0] == way[1];
}

static bool keep_tri(Forms *f, uint32_t t)
{
    if (f->ntris >= MOST_TRIS) {
        f->whole = false;
        return false;
    }
    if (!model_room((void **)&f->tris, &f->ctris, f->ntris + 1, sizeof(uint32_t)))
        return false;
    f->tris[f->ntris++] = t;
    return true;
}

static void start_region(Forms *f)
{
    if (++f->stamp == 0) { // (once in four thousand million times)
        memset(f->seen, 0, (size_t)f->ntri * sizeof(uint32_t));
        f->stamp = 1;
    }
    f->ntris = 0;
    f->whole = true;
}

// ---------------------------------------------------------------------------
// Small equations

// m x = r, n by n (at most 7), m symmetrical and positive; false if it isn't
static bool solve(double m[7][7], double *r, int n)
{
    for (int i = 0; i < n; i++) {
        for (int j = 0; j <= i; j++) {
            double s = m[i][j];
            for (int k = 0; k < j; k++)
                s -= m[i][k] * m[j][k];
            if (i == j) {
                if (!(s > 0))
                    return false;
                m[i][i] = rt_sqrt(s);
            } else {
                m[i][j] = s / m[j][j];
            }
        }
        double s = r[i];
        for (int k = 0; k < i; k++)
            s -= m[i][k] * r[k];
        r[i] = s / m[i][i];
    }
    for (int i = n - 1; i >= 0; i--) {
        double s = r[i];
        for (int k = i + 1; k < n; k++)
            s -= m[k][i] * r[k];
        r[i] = s / m[i][i];
    }
    return true;
}

// The direction a set of them has least of: the eigenvector of the smallest eigenvalue of sum(d d^T) (Jacobi's rotations)
static V3 least_of(const double s[6])
{
    double a[3][3] = { { s[0], s[1], s[2] }, { s[1], s[3], s[4] }, { s[2], s[4], s[5] } };
    double e[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    for (int sweep = 0; sweep < 12; sweep++)
        for (int p = 0; p < 2; p++)
            for (int q = p + 1; q < 3; q++) {
                if (magnitude(a[p][q]) < 1e-300)
                    continue;
                double t = (a[q][q] - a[p][p]) / (2 * a[p][q]);
                t = (t < 0 ? -1 : 1) / (magnitude(t) + rt_sqrt(t * t + 1));
                double c = 1 / rt_sqrt(t * t + 1), d = t * c;
                for (int k = 0; k < 3; k++) {
                    double x = a[k][p], y = a[k][q];
                    a[k][p] = c * x - d * y, a[k][q] = d * x + c * y;
                }
                for (int k = 0; k < 3; k++) {
                    double x = a[p][k], y = a[q][k];
                    a[p][k] = c * x - d * y, a[q][k] = d * x + c * y;
                    x = e[k][p], y = e[k][q];
                    e[k][p] = c * x - d * y, e[k][q] = d * x + c * y;
                }
            }
    int k = a[0][0] < a[1][1] ? 0 : 1;
    k = a[2][2] < a[k][k] ? 2 : k;
    return v3_unit_or(v3(e[0][k], e[1][k], e[2][k]), v3(0, 0, 1));
}

static void add_product(double s[6], V3 d)
{
    s[0] += d.x * d.x, s[1] += d.x * d.y, s[2] += d.x * d.z, s[3] += d.y * d.y, s[4] += d.y * d.z, s[5] += d.z * d.z;
}

// ---------------------------------------------------------------------------
// Flat

typedef struct Plane {
    V3 n, middle; // (the middle of what's of it)
    double area;
} Plane;

// The triangles round t in its plane. The plane is worked out again from all of them, as a small triangle's own can be off
static bool grow_flat(Forms *f, uint32_t t0, Plane *out)
{
    V3 n0;
    double height;
    const uint32_t *i0 = f->tri + (size_t)t0 * 3;
    if (!normal_of(f, t0, &n0, &height))
        n0 = v3_unit_or(v3_cross(v3_sub(place(f, i0[1]), place(f, i0[0])), v3_sub(place(f, i0[2]), place(f, i0[0]))), v3(0, 0, 1));
    V3 start = v3_scale(v3_add(v3_add(place(f, i0[0]), place(f, i0[1])), place(f, i0[2])), 1.0 / 3), n = n0, on = start;
    double room = RT_MAX(f->slack, 3e-6 * f->size), lean = 1e-3 + 4 * f->grain / RT_MAX(height, 1e-300);
    size_t last = 0;
    for (int pass = 0; pass < 5; pass++) {
        start_region(f);
        f->seen[t0] = f->stamp;
        if (!keep_tri(f, t0))
            return false;
        V3 sum = v3(0, 0, 0), middle = v3(0, 0, 0);
        double area = 0, next = 0;
        for (size_t q = 0; q < f->ntris; q++) {
            uint32_t t = f->tris[q];
            const uint32_t *i = f->tri + (size_t)t * 3;
            V3 a = v3_sub(place(f, i[0]), start), b = v3_sub(place(f, i[1]), start), c = v3_sub(place(f, i[2]), start);
            V3 cross = v3_scale(v3_cross(v3_sub(b, a), v3_sub(c, a)), 0.5);
            double own = v3_len(cross);
            sum = v3_dot(cross, n) < 0 ? v3_sub(sum, cross) : v3_add(sum, cross);
            middle = v3_mad(middle, v3_add(v3_add(a, b), c), own / 3);
            area += own;
            if (pass == 0 && q + 1 >= next) { // (the first time round, as it grows)
                next = q * 2 + 2;
                if (v3_len(sum) > 0)
                    n = v3_unit_or(sum, n), on = v3_mad(start, middle, 1 / area);
                lean = RT_MIN(lean, 1e-3 + 8 * f->grain / rt_sqrt(RT_MAX(area, 1e-300)));
            }
            for (int k = 0; k < 3; k++) {
                uint32_t it = 0, u;
                while ((u = across(f, t, i[k], i[(k + 1) % 3], &it)) != FORMS_NONE) {
                    if (f->seen[u] == f->stamp)
                        continue;
                    const uint32_t *j = f->tri + (size_t)u * 3;
                    bool in = true;
                    for (int m = 0; in && m < 3; m++) {
                        V3 d = v3_sub(place(f, j[m]), on);
                        in = magnitude(v3_dot(d, n)) <= RT_MAX(room, lean * v3_len(d));
                    }
                    V3 nu;
                    double hu;
                    if (in && normal_of(f, u, &nu, &hu)) {
                        double turn = 2e-3 + 4 * f->grain / hu;
                        V3 off = v3_cross(n, nu);
                        in = turn > 1 || v3_dot(off, off) <= turn * turn;
                    }
                    if (!in)
                        continue;
                    f->seen[u] = f->stamp;
                    if (!keep_tri(f, u))
                        goto full;
                }
            }
        }
    full:
        out->n = n = v3_unit_or(sum, n);
        out->middle = on = area > 0 ? v3_mad(start, middle, 1 / area) : start;
        out->area = area;
        lean = 1e-3;
        if (f->ntris == last || f->ntris < 2)
            break;
        last = f->ntris;
    }
    if (v3_dot(out->n, n0) < 0) // (which way it faces: as the one asked about)
        out->n = v3_scale(out->n, -1);
    return true;
}

// ---------------------------------------------------------------------------
// Round

typedef struct Round {
    FormKind kind;
    V3 c, a;    // the centre (or a place on the axis), the axis
    double r, k; // the radius, at c; how much wider a cone gets along the axis
    double big; // a ring's: how far from the axis the middle of what goes round is
} Round;

// How far outside its surface a place is
static double outside(const Round *s, V3 p)
{
    V3 d = v3_sub(p, s->c);
    if (s->kind == FORM_BALL)
        return v3_len(d) - s->r;
    double z = v3_dot(d, s->a), off = v3_len(v3_mad(d, s->a, -z));
    if (s->kind == FORM_ROUNDING)
        return rt_sqrt((off - s->big) * (off - s->big) + z * z) - s->r;
    return (off - s->r - s->k * z) / rt_sqrt(1 + s->k * s->k);
}

static V3 round_normal(const Round *s, V3 p)
{
    V3 d = v3_sub(p, s->c);
    if (s->kind == FORM_BALL)
        return v3_unit_or(d, v3(0, 0, 1));
    double z = v3_dot(d, s->a);
    V3 u = v3_unit_or(v3_mad(d, s->a, -z), v3(0, 0, 0));
    if (s->kind == FORM_ROUNDING)
        return v3_unit_or(v3_mad(v3_scale(u, v3_len(v3_mad(d, s->a, -z)) - s->big), s->a, z), v3(0, 0, 1));
    return v3_unit_or(v3_mad(u, s->a, -s->k), v3(0, 0, 1));
}

static bool fits(const Forms *f, const Round *s, uint32_t t, double room)
{
    const uint32_t *i = f->tri + (size_t)t * 3;
    V3 a = place(f, i[0]), b = place(f, i[1]), c = place(f, i[2]), n;
    if (!(magnitude(outside(s, a)) <= room && magnitude(outside(s, b)) <= room && magnitude(outside(s, c)) <= room))
        return false;
    double height;
    if (!normal_of(f, t, &n, &height)) // (a hole's end lies on its rim too, but faces another way)
        return true;
    return magnitude(v3_dot(n, round_normal(s, v3_scale(v3_add(v3_add(a, b), c), 1.0 / 3)))) > 0.86;
}

// Whether it goes on from t over its edge from a to b to u with no more of a turn than that (its cosine)
static bool goes_on(const Forms *f, uint32_t t, uint32_t u, uint32_t a, uint32_t b, double turn)
{
    V3 nt, nu;
    double h;
    return !normal_of(f, t, &nt, &h) || !normal_of(f, u, &nu, &h) || v3_dot(nt, nu) * (same_way(f, t, u, a, b) ? -1 : 1) >= turn;
}

static double area_of(const Forms *f, uint32_t t)
{
    const uint32_t *i = f->tri + (size_t)t * 3;
    V3 a = place(f, i[0]);
    return v3_len(v3_cross(v3_sub(place(f, i[1]), a), v3_sub(place(f, i[2]), a))) / 2;
}

// The triangles round t that fit it, until there are `most` of them or f->area gets over most_area; how many
static size_t grow_round(Forms *f, const Round *s, uint32_t t0, double room, size_t most, double most_area)
{
    start_region(f);
    f->area = area_of(f, t0);
    if (!fits(f, s, t0, room))
        return 0;
    f->seen[t0] = f->stamp;
    if (!keep_tri(f, t0))
        return 0;
    for (size_t q = 0; q < f->ntris; q++) {
        uint32_t t = f->tris[q];
        const uint32_t *i = f->tri + (size_t)t * 3;
        for (int k = 0; k < 3; k++) {
            uint32_t it = 0, u;
            while ((u = across(f, t, i[k], i[(k + 1) % 3], &it)) != FORMS_NONE) {
                if (f->seen[u] == f->stamp || !fits(f, s, u, room) || !goes_on(f, t, u, i[k], i[(k + 1) % 3], SMOOTH_TURN))
                    continue;
                f->seen[u] = f->stamp;
                f->area += area_of(f, u);
                if (f->ntris >= most || !keep_tri(f, u) || f->area > most_area)
                    return f->ntris;
            }
        }
    }
    return f->ntris;
}

// Some corners of triangles, to fit it to
typedef struct Corners {
    const Forms *f;
    const uint32_t *tris;
    size_t n, step;
    V3 middle;
} Corners;

// How badly it fits them (squares added up) and, where m isn't NULL, which changes to it would help: m x = g, x being the
// centre across the axis (2), its lean (2), r, then k, or big and the centre along the axis; for a ball the centre and r
static double misfit(const Corners *o, const Round *s, int np, double m[7][7], double g[7])
{
    V3 e1 = v3_any_normal(s->a), e2 = v3_cross(s->a, e1);
    double cost = 0, w = 1 / rt_sqrt(1 + s->k * s->k);
    for (int a = 0; m && a < 7; a++) {
        g[a] = 0;
        for (int b = 0; b < 7; b++)
            m[a][b] = 0;
    }
    for (size_t q = 0; q < o->n; q += o->step)
        for (int c = 0; c < 3; c++) {
            V3 d = v3_sub(place(o->f, o->f->tri[(size_t)o->tris[q] * 3 + (size_t)c]), s->c);
            double j[7] = { 0 }, r;
            if (s->kind == FORM_BALL) {
                V3 u = v3_unit_or(d, v3(0, 0, 1));
                r = v3_len(d) - s->r;
                j[0] = -u.x, j[1] = -u.y, j[2] = -u.z, j[3] = -1;
            } else {
                double z = v3_dot(d, s->a), x = v3_dot(d, e1), y = v3_dot(d, e2), off = rt_sqrt(x * x + y * y);
                double ux = off > 0 ? x / off : 1, uy = off > 0 ? y / off : 0;
                if (s->kind == FORM_ROUNDING) {
                    double h = off - s->big, len = rt_sqrt(h * h + z * z), dh = len > 0 ? h / len : 1, dz = len > 0 ? z / len : 0;
                    r = len - s->r;
                    j[0] = -dh * ux, j[1] = -dh * uy;
                    j[2] = -dh * z * ux + dz * x, j[3] = -dh * z * uy + dz * y;
                    j[4] = -1, j[5] = -dh, j[6] = -dz;
                } else {
                    r = (off - s->r - s->k * z) * w;
                    j[0] = -ux * w, j[1] = -uy * w;
                    j[2] = (-z * ux - s->k * x) * w, j[3] = (-z * uy - s->k * y) * w;
                    j[4] = -w, j[5] = -z * w;
                }
            }
            cost += r * r;
            for (int a = 0; m && a < np; a++) {
                g[a] -= j[a] * r;
                for (int b = 0; b <= a; b++)
                    m[a][b] += j[a] * j[b];
            }
        }
    return cost;
}

typedef enum Effort { ROUGHLY, EXACTLY } Effort;

// Fits it to the corners of n triangles (Levenberg and Marquardt's least squares; some of them, if there are many)
static bool fit_round(const Forms *f, Round *s, const uint32_t *tris, size_t n, Effort effort)
{
    Corners o = { f, tris, n, RT_MAX(n / (effort == ROUGHLY ? 80 : 300), (size_t)1), { 0, 0, 0 } };
    int np = s->kind == FORM_BALL ? 4 : s->kind == FORM_CYLINDER ? 5 : s->kind == FORM_CONE ? 6 : 7;
    size_t count = 0;
    for (size_t q = 0; q < n; q += o.step)
        for (int c = 0; c < 3; c++, count++)
            o.middle = v3_add(o.middle, place(f, f->tri[(size_t)tris[q] * 3 + (size_t)c]));
    o.middle = v3_scale(o.middle, 1.0 / (double)count);
    double lambda = 1e-3, m[7][7], g[7], tiny = 1e-30 * f->size * f->size;
    for (int turn = 0; turn < 40; turn++) {
        if (s->kind == FORM_CYLINDER || s->kind == FORM_CONE) { // (its place on the axis: beside the middle of them)
            double z = v3_dot(v3_sub(o.middle, s->c), s->a);
            s->c = v3_mad(s->c, s->a, z);
            s->r += s->k * z;
        }
        double cost = misfit(&o, s, np, m, g), now = cost;
        if (!(cost >= 0 && cost < 1e300))
            return false;
        if (cost <= tiny)
            break;
        V3 e1 = v3_any_normal(s->a), e2 = v3_cross(s->a, e1);
        for (; lambda < 1e8; lambda *= 10) { // (shorter steps until one helps)
            double mm[7][7], x[7];
            memcpy(mm, m, sizeof(mm));
            memcpy(x, g, sizeof(x));
            for (int a = 0; a < np; a++)
                mm[a][a] += lambda * m[a][a] + 1e-300;
            if (!solve(mm, x, np))
                continue;
            Round t = *s;
            if (t.kind == FORM_BALL) {
                t.c = v3_add(t.c, v3(x[0], x[1], x[2])), t.r += x[3];
            } else {
                t.c = v3_mad(v3_mad(t.c, e1, x[0]), e2, x[1]);
                t.a = v3_unit_or(v3_mad(v3_mad(t.a, e1, x[2]), e2, x[3]), t.a);
                t.r += x[4];
                if (t.kind == FORM_CONE)
                    t.k += x[5];
                if (t.kind == FORM_ROUNDING)
                    t.big += x[5], t.c = v3_mad(t.c, t.a, x[6]);
            }
            now = misfit(&o, &t, np, NULL, NULL);
            if (now < cost) {
                *s = t;
                lambda = RT_MAX(lambda * 0.1, 1e-12);
                break;
            }
        }
        if (!(now < cost * (effort == ROUGHLY ? 0.99 : 1 - 1e-6)))
            break;
    }
    return s->r > 0 && v3_finite(s->c);
}

// A ball through the corners of n triangles, or a cylinder with that axis, or a cone that gets wider by k: as squares, which
// needs no guess
static bool guess_by_squares(const Forms *f, Round *s, const uint32_t *tris, size_t n)
{
    V3 mid = v3(0, 0, 0), e1 = v3_any_normal(s->a), e2 = v3_cross(s->a, e1);
    for (size_t q = 0; q < n; q++)
        for (int c = 0; c < 3; c++)
            mid = v3_add(mid, place(f, f->tri[(size_t)tris[q] * 3 + (size_t)c]));
    mid = v3_scale(mid, 1.0 / (3 * (double)n));
    int np = s->kind == FORM_CYLINDER ? 3 : 4;
    double m[7][7] = { { 0 } }, g[7] = { 0 };
    for (size_t q = 0; q < n; q++)
        for (int c = 0; c < 3; c++) {
            V3 d = v3_sub(place(f, f->tri[(size_t)tris[q] * 3 + (size_t)c]), mid);
            double x = v3_dot(d, e1), y = v3_dot(d, e2), z = v3_dot(d, s->a) * s->k, j[4] = { x, y, 1, 2 * z }, r = x * x + y * y - z * z;
            if (s->kind == FORM_BALL)
                j[0] = d.x, j[1] = d.y, j[2] = d.z, j[3] = 1, r = v3_dot(d, d);
            for (int a = 0; a < np; a++) {
                g[a] += j[a] * r;
                for (int b = 0; b <= a; b++)
                    m[a][b] += j[a] * j[b];
            }
        }
    double most = 0;
    for (int a = 0; a < np; a++)
        most = RT_MAX(most, m[a][a]);
    for (int a = 0; a < np; a++)
        m[a][a] += 1e-14 * most;
    if (!solve(m, g, np))
        return false;
    double x = g[0] / 2, y = g[1] / 2, rr = s->kind == FORM_BALL ? g[3] : g[2];
    if (s->kind == FORM_BALL) {
        double z = g[2] / 2;
        s->c = v3_add(mid, v3(x, y, z));
        rr += x * x + y * y + z * z;
    } else {
        s->c = v3_mad(v3_mad(mid, e1, x), e2, y);
        rr += x * x + y * y;
    }
    if (!(rr > 0))
        return false;
    s->r = rt_sqrt(rr);
    return true;
}

static bool guess_round(const Forms *f, Round *s, const uint32_t *tris, size_t n)
{
    if (s->kind != FORM_CONE)
        return guess_by_squares(f, s, tris, n);
    // how much wider: by how its triangles lean. Which way round is tried out
    double lean = 0, count = 0, h;
    V3 nt;
    for (size_t q = 0; q < n; q++)
        if (normal_of(f, tris[q], &nt, &h))
            lean += v3_dot(nt, s->a), count++;
    lean = magnitude(lean) / RT_MAX(count, 1.0);
    if (lean > 0.9999)
        return false;
    Round way[2] = { *s, *s };
    Corners o = { f, tris, n, 1, { 0, 0, 0 } };
    double off[2] = { -1, -1 };
    for (int i = 0; i < 2; i++) {
        way[i].k = (i ? -1 : 1) * lean / rt_sqrt(1 - lean * lean);
        if (guess_by_squares(f, &way[i], tris, n))
            off[i] = misfit(&o, &way[i], 6, NULL, NULL);
    }
    if (off[0] < 0 && off[1] < 0)
        return false;
    *s = way[off[0] < 0 || (off[1] >= 0 && off[1] < off[0]) ? 1 : 0];
    return true;
}

// Which angles there are, of those marked in bins all the way round
#define BINS 1440
typedef struct Angles {
    uint8_t bin[BINS];
    int distinct; // how many (those beside each other count for half)
    double arc;   // how much of the way round they go
    bool even;    // all as far from the next
} Angles;

static void mark_angle(Angles *o, double y, double x)
{
    int b = (int)((rt_atan2(y, x) + RT_PI) / TWO_PI * BINS);
    o->bin[RT_CLAMP(b, 0, BINS - 1)] = 1;
}

static void count_angles(Angles *o)
{
    int first = 0, gap = 0, most = 0, run = 0, lasts = -1, least_step = BINS, most_step = 0;
    for (int i = 0, off = 0, longest = 0; i < 2 * BINS; i++) { // (from the end of the longest gap, which is no step)
        if (!o->bin[i % BINS]) {
            off++;
            continue;
        }
        if (off > longest)
            longest = off, first = i % BINS;
        off = 0;
    }
    o->distinct = 0;
    int widest = 0;
    for (int i = 0; i <= BINS; i++) {
        bool on = i < BINS && o->bin[(first + i) % BINS];
        if (on) {
            run++;
            most = RT_MAX(most, gap);
            gap = 0;
        } else {
            if (run) {
                int middle = i - (run + 1) / 2;
                if (lasts >= 0) {
                    least_step = RT_MIN(least_step, middle - lasts), most_step = RT_MAX(most_step, middle - lasts);
                }
                lasts = middle;
                o->distinct += (run + 1) / 2;
                widest = RT_MAX(widest, run);
            }
            run = 0;
            gap++;
        }
    }
    most = RT_MAX(most, gap - 1);
    o->even = widest <= 2 && most_step - least_step <= 2 + most_step / 20;
    double open = (double)(most + 1) / BINS * TWO_PI;
    o->arc = open <= RT_PI / 4 + 0.02 ? TWO_PI : TWO_PI - open;
}

typedef struct Extent {
    double lo, hi;   // along the axis
    double arc;
    double widest;   // the radius of a cone there
    double room;     // how far off its places may be
} Extent;

// Whether there are n different corners in what was gathered (more than it takes to fit anything)
static bool has_corners(const Forms *f, size_t n)
{
    uint32_t had[24];
    size_t count = 0;
    for (size_t q = 0; q < f->ntris && count < n; q++)
        for (int c = 0; c < 3 && count < n; c++) {
            uint32_t p = f->tri[(size_t)f->tris[q] * 3 + (size_t)c];
            bool known = false;
            for (size_t k = 0; k < count; k++)
                known |= had[k] == p;
            if (!known)
                had[count++] = p;
        }
    return count >= n;
}

// How many places have triangles of what was gathered all the way round
static size_t count_inner(const Forms *f, size_t enough)
{
    size_t n = 0;
    for (size_t q = 0; q < f->ntris && n < 3 * enough; q++)
        for (int c = 0; c < 3; c++) {
            uint32_t p = f->tri[(size_t)f->tris[q] * 3 + (size_t)c];
            bool all = true;
            for (uint32_t k = f->tri_from[p]; all && k < f->tri_from[p + 1]; k++) {
                uint32_t t = f->tri_of[k], it = 0;
                const uint32_t *i = f->tri + (size_t)t * 3;
                all = f->seen[t] == f->stamp;
                for (int m = 0; all && m < 3; m++, it = 0)
                    all = i[m] == p || across(f, t, p, i[m], &it) != FORMS_NONE;
            }
            n += all; // (once for each triangle there: three at least)
        }
    return n / 3;
}

#define PIECES 2.9 // of the way round, no piece may be more than one in three: else it's a flat face and the edges beside it
#define BEND 100 // how much more a face has to bend than its places may be off it

// How far round a ball what was gathered goes
static bool ball_enough(const Forms *f, const Round *s, double room, Extent *e)
{
    V3 way = v3(0, 0, 0);
    double sum = 0, most = 0;
    for (size_t q = 0; q < f->ntris; q++)
        for (int c = 0; c < 3; c++)
            way = v3_add(way, v3_sub(place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)c]), s->c));
    way = v3_unit_or(way, v3(0, 0, 1));
    double longest = 0;
    for (size_t q = 0; q < f->ntris; q++)
        for (int c = 0; c < 3; c++) {
            V3 p = place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)c]), d = v3_sub(p, s->c);
            double off = outside(s, p);
            longest = RT_MAX(longest, v3_dist(p, place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)((c + 1) % 3)])));
            sum += off * off;
            most = RT_MAX(most, rt_atan2(v3_len(v3_cross(way, d)), v3_dot(way, d)));
        }
    e->arc = 2 * most;
    if (longest * PIECES > e->arc * s->r)
        return false;
    double bend = s->r * (1 - rt_cos(RT_MIN(most, RT_PI / 2)));
    return bend > 25 * RT_MAX(rt_sqrt(sum / (3 * (double)f->ntris)), f->grain) && bend > BEND * (room - f->slack) && most > 0.05
        && has_corners(f, 10) && count_inner(f, 3) >= 3;
}

// Whether what was gathered (f->tris) says enough: goes round far enough, in enough steps
static bool is_enough(const Forms *f, const Round *s, double room, Extent *e)
{
    if (s->kind == FORM_BALL)
        return ball_enough(f, s, room, e);
    if (!has_corners(f, s->kind == FORM_CYLINDER ? 8 : s->kind == FORM_CONE ? 10 : 16))
        return false;
    Angles round = { { 0 } }, over = { { 0 } };
    V3 e1 = v3_any_normal(s->a), e2 = v3_cross(s->a, e1);
    double sum = 0, widest = 0, at[3][2];
    e->lo = 1e300, e->hi = -1e300, e->widest = 0;
    if (f->ntris < 3)
        return false;
    for (size_t q = 0; q < f->ntris; q++)
        for (int c = 0; c < 3; c++) {
            V3 p = place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)c]), d = v3_sub(p, s->c);
            double x = v3_dot(d, e1), y = v3_dot(d, e2), z = v3_dot(d, s->a), off = rt_sqrt(x * x + y * y), r = outside(s, p);
            sum += r * r;
            e->lo = RT_MIN(e->lo, z), e->hi = RT_MAX(e->hi, z), e->widest = RT_MAX(e->widest, off);
            if (off > 1e-3 * e->widest) // (not a cone's tip)
                mark_angle(&round, y, x);
            if (s->kind == FORM_ROUNDING)
                mark_angle(&over, z, off - s->big);
            at[c][0] = s->kind == FORM_ROUNDING ? off - s->big : x, at[c][1] = s->kind == FORM_ROUNDING ? z : y;
            if (c == 2) // how far round the triangle goes
                for (int k = 0; k < 3; k++) {
                    const double *a = at[k], *b = at[(k + 1) % 3];
                    double la = a[0] * a[0] + a[1] * a[1], lb = b[0] * b[0] + b[1] * b[1], least = 1e-6 * e->widest * e->widest;
                    if (s->kind == FORM_ROUNDING || (la > least && lb > least))
                        widest = RT_MAX(widest, magnitude(rt_atan2(a[0] * b[1] - a[1] * b[0], a[0] * b[0] + a[1] * b[1])));
                }
        }
    double rms = rt_sqrt(sum / (3 * (double)f->ntris));
    count_angles(&round);
    e->arc = round.arc;
    const Angles *a = &round;
    double r = s->r;
    if (s->kind == FORM_ROUNDING) {
        if (round.distinct < 4)
            return false;
        count_angles(&over);
        a = &over;
        e->arc = over.arc;
    } else if (s->kind == FORM_CONE) {
        r = e->widest;
    }
    if (a->distinct < 4 || (a->distinct == 4 && !a->even) || widest * PIECES > a->arc)
        return false;
    if (s->kind == FORM_CONE && widest > 0.7331) // (42 degrees: the bevel round something square)
        return false;
    // what it bends by, against how far off its places are
    double bend = r * (1 - rt_cos(RT_MIN(a->arc, RT_PI) / 2));
    if (s->kind == FORM_CONE) // (a cone that's nearly flat bends little)
        bend /= rt_sqrt(1 + s->k * s->k);
    return bend > 25 * RT_MAX(rms, f->grain) && bend > BEND * (room - f->slack) && a->arc > 0.1;
}

// From a guess to the thing itself, with all its triangles in f->tris; false if it isn't one. A good guess is spoilt by what
// fits it only loosely (the first rows of a ball at a cylinder's end), a poor one needs that
typedef enum Guess { POOR, FAIR = 2, GOOD } Guess;
static bool refine(Forms *f, Round *s, uint32_t t0, Extent *e, Guess guess)
{
    static const double loose[3] = { 2e-2, 5e-3, 1e-3 };
    for (int i = guess; i < 3; i++) {
        if (!(s->r > 0) || s->r > 50 * f->size || (s->kind == FORM_ROUNDING && s->big > 50 * f->size))
            return false;
        if (grow_round(f, s, t0, loose[i] * s->r + f->slack, 3000, 1e300) < 3 || !fit_round(f, s, f->tris, f->ntris, ROUGHLY))
            return false;
    }
    double r = s->kind == FORM_BALL || s->kind == FORM_ROUNDING ? s->r : RT_MIN(s->r, f->size);
    double room = EXACT * r + f->slack, more = 10 * EXACT * r + f->slack;
    size_t n = grow_round(f, s, t0, room, MOST_TRIS, 1e300);
    for (int i = 0; i < (guess == GOOD ? 5 : 1); i++) { // (a good guess from little: what fits it is found bit by bit)
        size_t had = n;
        if (n < 3 || !fit_round(f, s, f->tris, n, EXACTLY))
            return false;
        n = grow_round(f, s, t0, room, MOST_TRIS, 1e300);
        if (n <= had)
            break;
    }
    if (n < 3 || !is_enough(f, s, room, e) || (s->kind == FORM_ROUNDING && s->r > s->big * 20))
        return false;
    // with more room, and fitted to what comes in then: does it go on?
    double most = 1.04 * f->area;
    Round wider = *s;
    for (int k = 0; k < 3; k++) {
        if (k && !fit_round(f, &wider, f->tris, f->ntris, EXACTLY))
            break;
        size_t then = grow_round(f, &wider, t0, more, MOST_TRIS, most);
        if (f->area > most)
            return false;
        if (then < n)
            break;
    }
    grow_round(f, s, t0, room, MOST_TRIS, 1e300);
    e->room = room;
    return true;
}

// The triangles round about t0 that go on from it without more of a turn than that, `most` of them at most
static size_t patch_round(Forms *f, uint32_t t0, uint32_t *out, size_t most, double turn)
{
    if (++f->stamp == 0)
        memset(f->seen, 0, (size_t)f->ntri * sizeof(uint32_t)), f->stamp = 1;
    size_t n = 1;
    out[0] = t0;
    f->seen[t0] = f->stamp;
    for (size_t q = 0; q < n && n < most; q++) {
        uint32_t t = out[q];
        const uint32_t *i = f->tri + (size_t)t * 3;
        for (int k = 0; k < 3; k++) {
            uint32_t it = 0, u;
            while (n < most && (u = across(f, t, i[k], i[(k + 1) % 3], &it)) != FORMS_NONE) {
                if (f->seen[u] == f->stamp || !goes_on(f, t, u, i[k], i[(k + 1) % 3], turn))
                    continue;
                f->seen[u] = f->stamp;
                out[n++] = u;
            }
        }
    }
    return n;
}

// The axis the normals of n triangles say: what they're all across, or (a cone) what they all lean to as much
static bool axis_by_normals(const Forms *f, const uint32_t *tris, size_t n, bool lean, V3 *axis)
{
    V3 first = v3(0, 0, 0), mid = v3(0, 0, 0), nt;
    double s[6] = { 0 }, h;
    size_t count = 0;
    for (int pass = lean ? 0 : 1; pass < 2; pass++) {
        for (size_t q = 0; q < n; q++) {
            if (!normal_of(f, tris[q], &nt, &h))
                continue;
            if (v3_len(first) == 0)
                first = nt;
            if (v3_dot(nt, first) < -0.999) // (one the wrong way round would be in the way)
                nt = v3_scale(nt, -1);
            if (pass)
                add_product(s, v3_sub(nt, mid));
            else
                mid = v3_add(mid, nt), count++;
        }
        if (!pass && count)
            mid = v3_scale(mid, 1.0 / (double)count);
    }
    *axis = least_of(s);
    return s[0] + s[3] + s[5] > 0;
}

// The flat pieces beside the flat piece f->tris that go on from it without an edge: a triangle of each, and its normal
#define MOST_BESIDE 12
#define MOST_THREES 12
static int pieces_beside(const Forms *f, V3 n0, uint32_t *tri, V3 *normal)
{
    int n = 0;
    for (size_t q = 0; q < f->ntris; q++) {
        const uint32_t *i = f->tri + (size_t)f->tris[q] * 3;
        V3 nt, nu;
        double h;
        if (!normal_of(f, f->tris[q], &nt, &h))
            continue;
        for (int k = 0; k < 3; k++) {
            uint32_t it = 0, u;
            while ((u = across(f, f->tris[q], i[k], i[(k + 1) % 3], &it)) != FORMS_NONE) {
                if (f->seen[u] == f->stamp || !normal_of(f, u, &nu, &h))
                    continue;
                if (same_way(f, f->tris[q], u, i[k], i[(k + 1) % 3]))
                    nu = v3_scale(nu, -1);
                if (v3_dot(nt, n0) < 0)
                    nu = v3_scale(nu, -1);
                bool known = v3_dot(nu, n0) < SMOOTH_TURN;
                for (int m = 0; !known && m < n; m++)
                    known = v3_dot(normal[m], nu) > 0.9999995;
                if (known)
                    continue;
                if (n == MOST_BESIDE)
                    return n;
                tri[n] = u, normal[n++] = nu;
            }
        }
    }
    return n;
}

// A cylinder from the flat piece f->tris and the one beside it: the circle through the first's two sides and the other's
static bool cylinder_by_pair(const Forms *f, V3 n0, V3 n1, uint32_t beside, Round *s)
{
    V3 a = v3_cross(n0, n1);
    if (!(v3_len(a) > 1e-9))
        return false;
    a = v3_unit_or(a, n0);
    V3 t = v3_cross(a, n0), o = place(f, f->tri[(size_t)f->tris[0] * 3]);
    double lo = 1e300, hi = -1e300, x2 = 0, y2 = 0;
    for (size_t q = 0; q < f->ntris; q++)
        for (int c = 0; c < 3; c++) {
            double x = v3_dot(v3_sub(place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)c]), o), t);
            lo = RT_MIN(lo, x), hi = RT_MAX(hi, x);
        }
    for (int c = 0; c < 3; c++) {
        V3 d = v3_sub(place(f, f->tri[(size_t)beside * 3 + (size_t)c]), o);
        double y = v3_dot(d, n0);
        if (magnitude(y) > magnitude(y2))
            y2 = y, x2 = v3_dot(d, t);
    }
    // the centre (x, y) is as far from (lo, 0) as from (x2, y2)
    double x = (lo + hi) / 2;
    if (y2 == 0)
        return false;
    double y = ((x2 - x) * (x2 - x) + y2 * y2 - (lo - x) * (lo - x)) / (2 * y2);
    s->kind = FORM_CYLINDER;
    s->a = a;
    s->c = v3_mad(v3_mad(o, t, x), n0, y);
    s->r = rt_sqrt((lo - x) * (lo - x) + y * y);
    s->k = s->big = 0;
    return s->r > 0;
}

// A ball through a triangle's corners and the furthest one of the piece beside it
static bool ball_by_pair(const Forms *f, uint32_t t0, V3 n0, uint32_t beside, Round *s)
{
    const uint32_t *i = f->tri + (size_t)t0 * 3, *j = f->tri + (size_t)beside * 3;
    V3 a = place(f, i[0]), u = v3_sub(place(f, i[1]), a), w = v3_sub(place(f, i[2]), a), n = v3_cross(u, w);
    double nn = v3_dot(n, n), deep = 0;
    if (!(nn > 0))
        return false;
    V3 c = v3_add(a, v3_scale(v3_add(v3_scale(v3_cross(n, u), v3_dot(w, w)), v3_scale(v3_cross(w, n), v3_dot(u, u))), 0.5 / nn)), d = c;
    for (int k = 0; k < 3; k++) {
        V3 e = v3_sub(c, place(f, j[k]));
        if (magnitude(v3_dot(e, n0)) > magnitude(deep))
            deep = v3_dot(e, n0), d = e;
    }
    if (deep == 0)
        return false;
    double across_it = v3_dot(v3_sub(a, c), v3_sub(a, c)), h = (v3_dot(d, d) - across_it) / (2 * deep);
    Round o = { FORM_BALL, v3_mad(c, n0, -h), { 0, 0, 1 }, rt_sqrt(h * h + across_it), 0, 0 };
    *s = o;
    return o.r > 0;
}

// A cone from the flat piece f->tris and two beside it: their normals all lean to its axis as much
static bool cone_by_three(const Forms *f, V3 n0, V3 n1, V3 n2, uint32_t t1, uint32_t t2, Round *s)
{
    V3 a = v3_cross(v3_sub(n1, n0), v3_sub(n2, n0));
    if (!(v3_len(a) > 1e-9))
        return false;
    Round o = { FORM_CONE, { 0, 0, 0 }, v3_unit_or(a, n0), 0, 0, 0 };
    uint32_t tris[10];
    size_t n = 0;
    for (; n < 8 && n < f->ntris; n++)
        tris[n] = f->tris[n];
    tris[n++] = t1, tris[n++] = t2;
    *s = o;
    return guess_round(f, s, tris, n);
}

// A ring that the triangle goes round, given the axis of the row of triangles it's in: its corners, and those round about,
// by how far they are from the axis and along it
static bool guess_ring(const Forms *f, const Round *row, uint32_t t0, const uint32_t *patch, size_t n, Round *s)
{
    double p[2][2] = { { 0 } };
    const uint32_t *i = f->tri + (size_t)t0 * 3;
    double xs[3], zs[3], apart = -1;
    for (int c = 0; c < 3; c++) {
        V3 d = v3_sub(place(f, i[c]), row->c);
        zs[c] = v3_dot(d, row->a), xs[c] = v3_len(v3_mad(d, row->a, -zs[c]));
    }
    for (int c = 0; c < 3; c++) { // its two that are furthest apart so
        int e = (c + 1) % 3;
        double dx = xs[c] - xs[e], dz = zs[c] - zs[e], d = dx * dx + dz * dz;
        if (d > apart)
            apart = d, p[0][0] = xs[c], p[0][1] = zs[c], p[1][0] = xs[e], p[1][1] = zs[e];
    }
    double side = rt_sqrt(apart), best = 0;
    if (!(side > 0))
        return false;
    size_t step = RT_MAX(n / 64, (size_t)1);
    for (size_t q = 0; q < n; q += step)
        for (int c = 0; c < 3; c++) {
            V3 d = v3_sub(place(f, f->tri[(size_t)patch[q] * 3 + (size_t)c]), row->c);
            double z = v3_dot(d, row->a), x = v3_len(v3_mad(d, row->a, -z));
            // the circle through the two and (x, z): its centre is on the line through the middle between the two
            double mx = (p[0][0] + p[1][0]) / 2, mz = (p[0][1] + p[1][1]) / 2, ux = -(p[1][1] - p[0][1]) / side,
                   uz = (p[1][0] - p[0][0]) / side, dx = x - mx, dz = z - mz, across_it = dx * ux + dz * uz;
            if (magnitude(across_it) < 0.02 * side)
                continue;
            double h = (dx * dx + dz * dz - side * side / 4) / (2 * across_it), r = rt_sqrt(h * h + side * side / 4);
            double cx = mx + ux * h, cz = mz + uz * h, score = 0;
            if (cx < 0 || r > 50 * f->size)
                continue;
            for (size_t w = 0; w < n; w++) {
                V3 e = v3_sub(place(f, f->tri[(size_t)patch[w] * 3]), row->c);
                double ez = v3_dot(e, row->a), ex = v3_len(v3_mad(e, row->a, -ez));
                double off = magnitude(rt_sqrt((ex - cx) * (ex - cx) + (ez - cz) * (ez - cz)) - r);
                score += off < 0.01 * RT_MIN(r, side);
            }
            if (score > best) {
                best = score;
                s->kind = FORM_ROUNDING;
                s->a = row->a;
                s->c = v3_mad(row->c, row->a, cz);
                s->big = cx, s->r = r, s->k = 0;
            }
        }
    return best >= 4;
}

// The ring of which a piece from side to side was taken for the cylinder s (f->tris): both ends of that lie in planes through
// the ring's axis
static bool ring_by_strip(const Forms *f, const Round *s, const Extent *e, Round *o)
{
    double half = (e->lo + e->hi) / 2, sums[2][6] = { { 0 } }, count[2] = { 0, 0 };
    V3 mid[2] = { { 0 } }, c = v3_mad(s->c, s->a, half), n[2];
    for (int pass = 0; pass < 2; pass++) {
        for (size_t q = 0; q < f->ntris; q++)
            for (int k = 0; k < 3; k++) {
                V3 p = v3_sub(place(f, f->tri[(size_t)f->tris[q] * 3 + (size_t)k]), c);
                int end = v3_dot(p, s->a) > 0;
                if (pass)
                    add_product(sums[end], v3_sub(p, mid[end]));
                else
                    mid[end] = v3_add(mid[end], p), count[end]++;
            }
        for (int end = 0; end < 2 && !pass; end++)
            mid[end] = v3_scale(mid[end], 1 / RT_MAX(count[end], 1.0));
    }
    n[0] = least_of(sums[0]), n[1] = least_of(sums[1]);
    V3 a = v3_cross(n[0], n[1]);
    if (!(v3_len(a) > 1e-6))
        return false;
    a = v3_unit_or(a, s->a);
    V3 to = v3_unit_or(v3_cross(a, s->a), n[0]);
    double lean = v3_dot(to, n[1]);
    if (magnitude(lean) < 1e-9)
        return false;
    double big = v3_dot(mid[1], n[1]) / lean;
    Round ring = { FORM_ROUNDING, v3_mad(c, to, big), a, s->r, 0, magnitude(big) };
    *o = ring;
    return ring.big > 0 && v3_finite(ring.c);
}

static bool refine_either(Forms *f, Round *s, uint32_t t0, Extent *e, Guess first, Guess then)
{
    Round again = *s;
    if (refine(f, s, t0, e, first))
        return true;
    *s = again;
    return refine(f, s, t0, e, then);
}

// Something finely divided bends too little from one piece to the next for a row of it to stand out. How it bends at t0
// says what ring it may be, but for one angle: how far round its thickness t0 is. The triangles are those round t0.
typedef struct Bend {
    V3 p, n;         // a place, and the way it faces
    V3 way[2];       // the ways it bends most and least,
    double curve[2]; // and how much (1 / the radius; above 0: towards n)
} Bend;

static bool bend_at(const Forms *f, uint32_t t0, const uint32_t *tris, size_t n, Bend *o)
{
    const uint32_t *i = f->tri + (size_t)t0 * 3;
    double h, m[7][7] = { { 0 } }, g[7] = { 0 }, most = 0;
    if (!normal_of(f, t0, &o->n, &h))
        return false;
    o->p = v3_scale(v3_add(v3_add(place(f, i[0]), place(f, i[1])), place(f, i[2])), 1.0 / 3);
    V3 e1 = v3_any_normal(o->n), e2 = v3_cross(o->n, e1);
    size_t step = RT_MAX(n / 300, (size_t)1);
    for (size_t q = 0; q < n; q++)
        for (int c = 0; c < 3; c++) // (in units of the furthest, so that the squares are like the rest)
            most = RT_MAX(most, v3_dist(place(f, f->tri[(size_t)tris[q] * 3 + (size_t)c]), o->p));
    for (size_t q = 0; q < n; q += step)
        for (int c = 0; c < 3; c++) {
            V3 d = v3_scale(v3_sub(place(f, f->tri[(size_t)tris[q] * 3 + (size_t)c]), o->p), 1 / most);
            double x = v3_dot(d, e1), y = v3_dot(d, e2), j[6] = { x * x, x * y, y * y, x, y, 1 }, w = v3_dot(d, o->n);
            for (int a = 0; a < 6; a++) {
                g[a] += j[a] * w;
                for (int b = 0; b <= a; b++)
                    m[a][b] += j[a] * j[b];
            }
        }
    if (!solve(m, g, 6))
        return false;
    // the two ways it bends along: those of the symmetric matrix 2a b / b 2c
    double a = 2 * g[0] / most, b = g[1] / most, c = 2 * g[2] / most, turn = rt_atan2(2 * b, a - c) / 2;
    for (int k = 0; k < 2; k++) {
        double x = rt_cos(turn + k * RT_PI / 2), y = rt_sin(turn + k * RT_PI / 2);
        o->way[k] = v3_mad(v3_scale(e1, x), e2, y);
        o->curve[k] = a * x * x + 2 * b * x * y + c * y * y;
    }
    o->p = v3_mad(o->p, o->n, g[5] * most);
    o->n = v3_unit_or(v3_mad(v3_mad(o->n, e1, -g[3]), e2, -g[4]), o->n);
    return true;
}

static bool ring_by_bend(Forms *f, uint32_t t0, const uint32_t *patch, size_t n, Round *s, Extent *e)
{
    Bend b;
    Corners o = { f, patch, n, RT_MAX(n / 100, (size_t)1), { 0, 0, 0 } };
    Round best[3];
    double cost[3] = { 1e300, 1e300, 1e300 };
    if (!bend_at(f, t0, patch, n, &b))
        return false;
    for (int k = 0; k < 2; k++) { // its thickness: the way it bends most, or the other
        double r = 1 / magnitude(b.curve[k]), side = b.curve[k] > 0 ? -1 : 1, other = -side * b.curve[1 - k];
        V3 out = v3_scale(b.n, side), along = v3_unit_or(v3_mad(b.way[k], out, -v3_dot(b.way[k], out)), b.way[k]);
        if (!(r > 0 && r < 50 * f->size))
            continue;
        V3 core = v3_mad(b.p, out, -r); // the middle of its thickness there
        Round near_by = { FORM_ROUNDING, { 0, 0, 0 }, { 0, 0, 1 }, 0, 0, 0 };
        double last = 1e300;
        for (int i = 0; i <= 72 + 14; i++) {
            double a = i <= 72 ? (i - 36) * RT_PI / 36 : i & 1 ? RT_PI / 2 : -RT_PI / 2, big;
            if (i <= 72)
                big = rt_cos(a) * (1 / other - r);
            else // at its top or bottom it bends in one way only, whatever its size
                big = r * rt_exp2(0.5 * ((i - 73) / 2 + 1));
            if (!(big > 0.02 * r && big < 50 * f->size) || (i > 72 && magnitude(other) * r > 0.1)) {
                last = 1e300;
                continue;
            }
            V3 from_axis = v3_mad(v3_scale(out, rt_cos(a)), along, -rt_sin(a));
            Round t = { FORM_ROUNDING, v3_mad(core, from_axis, -big), v3_mad(v3_scale(out, rt_sin(a)), along, rt_cos(a)), r, 0, big };
            double off = misfit(&o, &t, 7, NULL, NULL);
            if (off < last)
                near_by = t;
            else if (last < 1e300 && last < cost[2]) { // (it was the least thereabouts)
                int at = last < cost[0] ? 0 : last < cost[1] ? 1 : 2;
                for (int m = 2; m > at; m--)
                    best[m] = best[m - 1], cost[m] = cost[m - 1];
                best[at] = near_by, cost[at] = last;
            }
            last = off;
        }
    }
    for (int i = 0; i < 3 && cost[i] < 1e300; i++) {
        Round t = best[i];
        if (!fit_round(f, &t, patch, n, ROUGHLY))
            continue;
        double off = rt_sqrt(misfit(&o, &t, 7, NULL, NULL) / (3 * (double)(n / o.step)));
        if (off > 1e-4 * t.r + f->slack)
            continue;
        *s = t;
        if (refine_either(f, s, t0, e, GOOD, FAIR))
            return true;
    }
    return false;
}

static bool round_of(Forms *f, uint32_t t0, const Plane *flat, Round *s, Extent *e)
{
    uint32_t *patch = rt_alloc(2 * PATCH * sizeof(uint32_t)), pairs[MOST_BESIDE];
    V3 beside[MOST_BESIDE];
    Round by_pair[MOST_BESIDE], by_three[MOST_THREES], balls[MOST_BESIDE];
    if (!patch)
        return false;
    int npairs = 0, nthrees = 0, nballs = 0, nbeside = pieces_beside(f, flat->n, pairs, beside);
    for (int i = 0; i < nbeside; i++)
        for (int j = i + 1; j < nbeside && nthrees < MOST_THREES; j++)
            if (cone_by_three(f, flat->n, beside[i], beside[j], pairs[i], pairs[j], &by_three[nthrees]))
                nthrees++;
    for (int i = 0; i < nbeside; i++)
        if (ball_by_pair(f, t0, flat->n, pairs[i], &balls[nballs]))
            nballs++;
    for (int i = 0; i < nbeside; i++)
        if (cylinder_by_pair(f, flat->n, beside[i], pairs[i], &by_pair[npairs]))
            npairs++;
    bool found = false;
    // round about, to guess from: first only over turns like those at its own sides, which keeps to one row of something round,
    // then over all that aren't an edge
    double nearest = SMOOTH_TURN;
    for (int i = 0; i < nbeside; i++)
        nearest = RT_MAX(nearest, v3_dot(flat->n, beside[i]));
    nearest = RT_MAX(rt_cos(1.6 * rt_acos(RT_MIN(nearest, 1.0))), SMOOTH_TURN);
    size_t npatch[2] = { nbeside ? patch_round(f, t0, patch, PATCH, nearest) : 0, 0 }, last = 0;
    npatch[1] = nbeside ? patch_round(f, t0, patch + PATCH, PATCH, SMOOTH_TURN) : 0;
    static const FormKind kinds[3] = { FORM_BALL, FORM_CYLINDER, FORM_CONE };
    for (int k = 0; k < 3 && !found; k++) {
        for (int i = 0; i < (k == 0 ? nballs : k == 1 ? npairs : nthrees) && !found; i++) {
            *s = k == 0 ? balls[i] : k == 1 ? by_pair[i] : by_three[i];
            found = refine_either(f, s, t0, e, GOOD, FAIR);
        }
        for (int w = npatch[0] == npatch[1] ? 1 : 0; w < 2; w++) {
            const uint32_t *from = patch + (w ? PATCH : 0);
            last = 0;
            for (size_t n = 12; n <= PATCH && !found && last < npatch[w]; n *= 3) {
                last = RT_MIN(n, npatch[w]);
                Round o = { kinds[k], { 0, 0, 0 }, { 0, 0, 1 }, 0, 0, 0 };
                if ((k && !axis_by_normals(f, from, last, k == 2, &o.a)) || !guess_round(f, &o, from, last)
                    || !fit_round(f, &o, from, last, ROUGHLY))
                    continue;
                *s = o;
                found = refine(f, s, t0, e, POOR);
            }
        }
    }
    if (found && s->kind != FORM_BALL) { // a row of a ring?
        Round o;
        Extent oe;
        size_t own = f->ntris;
        bool ring = s->kind == FORM_CYLINDER && ring_by_strip(f, s, e, &o) && fit_round(f, &o, f->tris, own, EXACTLY);
        ring = ring && refine_either(f, &o, t0, &oe, GOOD, POOR) && f->ntris > own;
        last = 0;
        for (size_t n = 48; n <= PATCH && !ring && last < npatch[1]; n *= 4) {
            last = RT_MIN(n, npatch[1]);
            ring = guess_ring(f, s, t0, patch + PATCH, last, &o) && refine_either(f, &o, t0, &oe, FAIR, POOR);
        }
        if (ring) {
            *s = o, *e = oe;
        } else { // (its triangles again)
            grow_round(f, s, t0, e->room, MOST_TRIS, 1e300);
        }
    }
    last = 0;
    for (size_t n = 64; n <= PATCH && !found && last < npatch[1]; n *= 4) {
        last = RT_MIN(n, npatch[1]);
        found = last >= 32 && ring_by_bend(f, t0, patch + PATCH, last, s, e);
    }
    rt_free(patch);
    return found;
}

// The same. A few triangles in a row may be a strip of a ring that can't be told from just there: what's beside it is asked too
static bool round_or_more(Forms *f, uint32_t t0, const Plane *flat, Round *s, Extent *e)
{
    if (!round_of(f, t0, flat, s, e))
        return false;
    if (f->ntris > 40 || (s->kind != FORM_CYLINDER && s->kind != FORM_CONE))
        return true;
    uint32_t next[4];
    int n = 0;
    for (size_t q = 0; q < f->ntris; q++) {
        const uint32_t *i = f->tri + (size_t)f->tris[q] * 3;
        for (int k = 0; k < 3; k++) {
            uint32_t it = 0, u;
            while (n < 4 && (u = across(f, f->tris[q], i[k], i[(k + 1) % 3], &it)) != FORMS_NONE)
                if (f->seen[u] != f->stamp && goes_on(f, f->tris[q], u, i[k], i[(k + 1) % 3], 0.94)) // (20 degrees)
                    next[n++] = u;
        }
    }
    double own = f->area;
    for (int m = 0; m < n; m++) {
        Plane beside;
        Round o;
        Extent oe;
        if (grow_flat(f, next[m], &beside) && round_of(f, next[m], &beside, &o, &oe) && f->seen[t0] == f->stamp && f->area > 1.5 * own) {
            *s = o, *e = oe;
            return true;
        }
    }
    grow_round(f, s, t0, e->room, MOST_TRIS, 1e300);
    return true;
}

// ---------------------------------------------------------------------------
// Faces

// Whether a flat piece (f->tris) is only one of those something curved is cut into: most of its sides go on, with a little
// turn, in flat pieces not much smaller than itself. (A flat face with rounded edges goes on in narrow strips.) f->tris is
// another piece's then
#define MOST_SIDES 12
static bool is_curved(Forms *f, const Plane *flat)
{
    double all = 0, smooth = 0, after = 0;
    uint32_t next[MOST_SIDES];
    int n = 0;
    for (size_t q = 0; q < f->ntris; q++) {
        const uint32_t *i = f->tri + (size_t)f->tris[q] * 3;
        for (int k = 0; k < 3; k++) {
            uint32_t it = 0, u, on = FORMS_NONE, a = i[k], b = i[(k + 1) % 3];
            bool inner = false;
            while ((u = across(f, f->tris[q], a, b, &it)) != FORMS_NONE) {
                inner |= f->seen[u] == f->stamp;
                if (goes_on(f, f->tris[q], u, a, b, 0.94)) // (20 degrees)
                    on = u;
            }
            if (inner)
                continue;
            double len = v3_dist(place(f, a), place(f, b));
            all += len;
            if (on == FORMS_NONE)
                continue;
            smooth += len;
            if (smooth >= after) { // (some of them, all round: further and further apart)
                if (n == MOST_SIDES) {
                    for (int m = 0; m < MOST_SIDES / 2; m++)
                        next[m] = next[2 * m];
                    n = MOST_SIDES / 2;
                }
                next[n++] = on;
                after = smooth + smooth / (MOST_SIDES / 2);
            }
        }
    }
    if (!n || !(smooth > 0.6 * all))
        return false;
    int big = 0;
    for (int m = 0; m < n; m++) {
        Plane beside;
        big += grow_flat(f, next[m], &beside) && beside.area > 0.2 * flat->area;
    }
    return 2 * big > n;
}

Form form_of_face(Forms *f, uint32_t t0)
{
    Form o = { 0 };
    Plane flat;
    Round s;
    Extent e;
    if (t0 >= f->ntri || !ready(f) || !grow_flat(f, t0, &flat))
        return o;
    V3 n;
    double height;
    const uint32_t *i = f->tri + (size_t)t0 * 3;
    V3 middle = v3_scale(v3_add(v3_add(place(f, i[0]), place(f, i[1])), place(f, i[2])), 1.0 / 3);
    if (f->ntris <= MOST_FLAT && normal_of(f, t0, &n, &height) && round_or_more(f, t0, &flat, &s, &e)) {
        o.kind = s.kind;
        o.at = s.c, o.dir = s.a, o.r = s.r, o.arc = e.arc;
        o.hollow = v3_dot(n, round_normal(&s, middle)) < 0;
        if (s.kind == FORM_CYLINDER || s.kind == FORM_CONE) {
            o.at = v3_mad(s.c, s.a, (e.lo + e.hi) / 2);
            o.ends[0] = v3_mad(s.c, s.a, e.lo), o.ends[1] = v3_mad(s.c, s.a, e.hi);
            o.size = e.hi - e.lo;
        }
        if (s.kind == FORM_ROUNDING)
            o.size = s.big;
        if (s.kind == FORM_CONE && magnitude(s.k) * o.size < 2 * e.room) { // (one that doesn't get wider at all)
            o.kind = FORM_CYLINDER;
        } else if (s.kind == FORM_CONE) {
            o.r = e.widest;
            o.angle = 2 * rt_atan(magnitude(s.k));
        }
        if (!f->whole && o.kind == FORM_CYLINDER)
            o.size = -1;
        return o;
    }
    if (!grow_flat(f, t0, &flat)) // (its triangles again)
        return o;
    o.kind = is_curved(f, &flat) ? FORM_CURVED : FORM_FLAT;
    if (!grow_flat(f, t0, &flat))
        o.kind = FORM_NONE;
    o.at = flat.middle, o.dir = flat.n;
    o.size = f->whole ? flat.area : -1;
    return o;
}

bool forms_answered(const Forms *f, uint32_t tri)
{
    return f->seen && tri < f->ntri && f->seen[tri] == f->stamp;
}

bool forms_is_edge(Forms *f, uint32_t a, uint32_t b, uint32_t *beside)
{
    *beside = FORMS_NONE;
    if (a >= f->np || b >= f->np || !ready(f))
        return false;
    uint32_t it = 0, u, n = 0;
    bool line = false, turns = false;
    for (uint32_t k = f->line_from[a]; k < f->line_from[a + 1]; k++)
        line |= f->line[2 * f->line_of[k]] == b || f->line[2 * f->line_of[k] + 1] == b;
    while ((u = across(f, FORMS_NONE, a, b, &it)) != FORMS_NONE) {
        if (!n++)
            *beside = u;
        else
            turns |= !goes_on(f, *beside, u, a, b, 0.985); // (10 degrees)
    }
    if (n < 2)
        return true;
    if (!line && !turns)
        return false;
    Form o = form_of_face(f, *beside);
    if (o.kind == FORM_FLAT || o.kind == FORM_CURVED || o.kind == FORM_NONE)
        return true;
    for (it = 0; (u = across(f, FORMS_NONE, a, b, &it)) != FORMS_NONE;)
        if (!forms_answered(f, u))
            return true;
    return false;
}

// ---------------------------------------------------------------------------
// Edges

// Where the edges and lines from a place go to
#define MOST_WAYS 32
static int ways_from(const Forms *f, uint32_t p, uint32_t out[MOST_WAYS])
{
    int n = 0;
    for (uint32_t k = f->line_from[p]; k < f->line_from[p + 1]; k++) {
        const uint32_t *l = f->line + (size_t)f->line_of[k] * 2;
        uint32_t q = l[0] == p ? l[1] : l[0];
        bool known = false;
        for (int m = 0; m < n; m++)
            known |= out[m] == q;
        if (!known && n < MOST_WAYS)
            out[n++] = q;
    }
    if (f->edges)
        return n;
    for (uint32_t k = f->tri_from[p]; k < f->tri_from[p + 1]; k++) {
        uint32_t t = f->tri_of[k];
        const uint32_t *i = f->tri + (size_t)t * 3;
        V3 nt, nu;
        double h;
        if (!normal_of(f, t, &nt, &h))
            continue;
        for (int c = 0; c < 3; c++) {
            uint32_t q = i[c], it = 0, u;
            bool known = q == p, turns = false, ends = true;
            for (int m = 0; m < n; m++)
                known |= out[m] == q;
            if (known)
                continue;
            while ((u = across(f, t, p, q, &it)) != FORMS_NONE)
                ends = false, turns |= normal_of(f, u, &nu, &h) && magnitude(v3_dot(nt, nu)) < 0.9994; // (2 degrees)
            if ((turns || ends) && n < MOST_WAYS)
                out[n++] = q;
        }
    }
    return n;
}

typedef struct Circle {
    V3 c, n;
    double r;
} Circle;

static bool circle_through(V3 a, V3 b, V3 d, Circle *o)
{
    V3 u = v3_sub(b, a), w = v3_sub(d, a), n = v3_cross(u, w);
    double nn = v3_dot(n, n);
    if (!(nn > 0))
        return false;
    V3 to = v3_scale(v3_add(v3_scale(v3_cross(n, u), v3_dot(w, w)), v3_scale(v3_cross(w, n), v3_dot(u, u))), 0.5 / nn);
    o->c = v3_add(a, to);
    o->r = v3_len(to);
    o->n = v3_scale(n, 1 / rt_sqrt(nn));
    return o->r > 0 && v3_finite(o->c);
}

static double off_circle(const Circle *o, V3 p)
{
    V3 d = v3_sub(p, o->c);
    double z = v3_dot(d, o->n), x = v3_len(v3_mad(d, o->n, -z)) - o->r;
    return rt_sqrt(x * x + z * z);
}

// To the places of the path (its plane by least squares, then the circle in it)
static bool fit_circle(const Forms *f, Circle *o)
{
    size_t step = RT_MAX(f->npath / 2000, (size_t)1), count = 0;
    V3 mid = v3(0, 0, 0);
    for (size_t i = 0; i < f->npath; i += step, count++)
        mid = v3_add(mid, place(f, f->path[i]));
    mid = v3_scale(mid, 1.0 / (double)count);
    double s[6] = { 0 };
    for (size_t i = 0; i < f->npath; i += step)
        add_product(s, v3_sub(place(f, f->path[i]), mid));
    V3 n = least_of(s), e1 = v3_any_normal(n), e2 = v3_cross(n, e1);
    if (v3_dot(n, o->n) < 0)
        n = v3_scale(n, -1), e2 = v3_scale(e2, -1);
    double cx = 0, cy = 0, r = 0;
    for (int turn = 0; turn < 12; turn++) {
        double m[7][7] = { { 0 } }, g[7] = { 0 };
        for (size_t i = 0; i < f->npath; i += step) {
            V3 d = v3_sub(place(f, f->path[i]), mid);
            double x = v3_dot(d, e1), y = v3_dot(d, e2), j[3] = { x, y, 1 }, v = x * x + y * y;
            if (turn) { // (the first time as squares, then as they are)
                double dx = x - cx, dy = y - cy, len = rt_sqrt(dx * dx + dy * dy);
                if (!(len > 0))
                    return false;
                j[0] = dx / len, j[1] = dy / len, v = len - r;
            }
            for (int a = 0; a < 3; a++) {
                g[a] += j[a] * v;
                for (int b = 0; b <= a; b++)
                    m[a][b] += j[a] * j[b];
            }
        }
        if (!solve(m, g, 3))
            return false;
        if (turn) {
            cx += g[0], cy += g[1], r += g[2];
        } else {
            cx = g[0] / 2, cy = g[1] / 2;
            double rr = g[2] + cx * cx + cy * cy;
            if (!(rr > 0))
                return false;
            r = rt_sqrt(rr);
        }
    }
    o->c = v3_mad(v3_mad(mid, e1, cx), e2, cy);
    o->n = n, o->r = r;
    return r > 0 && v3_finite(o->c);
}

static bool keep_place(Forms *f, uint32_t p)
{
    if (f->npath >= MOST_PATH || !model_room((void **)&f->path, &f->cpath, f->npath + 1, sizeof(uint32_t)))
        return false;
    f->path[f->npath++] = p;
    return true;
}

static void turn_round(Forms *f)
{
    for (size_t i = 0, j = f->npath - 1; i < j; i++, j--) {
        uint32_t s = f->path[i];
        f->path[i] = f->path[j], f->path[j] = s;
    }
}

// The way round the circle from a over b, as far as there are edges on it (f->path); how many places
static size_t trace_circle(Forms *f, const Circle *o, uint32_t a, uint32_t b, double room)
{
    f->npath = 0, f->closed = false;
    if (!keep_place(f, a) || !keep_place(f, b) || off_circle(o, place(f, a)) > room || off_circle(o, place(f, b)) > room)
        return 0;
    double gone = 0;
    for (int side = 0; side < 2 && !f->closed; side++) {
        for (;;) {
            uint32_t cur = f->path[f->npath - 1], prev = f->path[f->npath - 2], ways[MOST_WAYS], next = FORMS_NONE;
            V3 u = v3_sub(place(f, cur), o->c), w = v3_sub(place(f, cur), place(f, prev));
            double sense = v3_dot(v3_cross(v3_sub(place(f, prev), o->c), u), o->n), best = room, by = 0;
            int n = ways_from(f, cur, ways);
            for (int k = 0; k < n; k++) {
                V3 p = place(f, ways[k]), d = v3_sub(p, o->c), e = v3_sub(p, place(f, cur));
                double off = off_circle(o, p), turn = v3_dot(v3_cross(u, d), o->n), along = v3_dot(u, d);
                if (ways[k] == prev || off > best || turn * sense <= 0 || along <= 0.2 * o->r * o->r
                    || v3_dot(w, e) < 0.6 * v3_len(w) * v3_len(e))
                    continue;
                best = off, next = ways[k], by = rt_atan2(magnitude(turn), along);
            }
            gone += by;
            if (next == FORMS_NONE || gone > TWO_PI + 0.1)
                break;
            if (next == f->path[0]) {
                f->closed = true;
                break;
            }
            if (!keep_place(f, next))
                break;
        }
        if (!f->closed)
            turn_round(f); // (then from its start on the other way; and back)
    }
    return f->npath;
}

static double path_length(const Forms *f)
{
    double all = 0;
    for (size_t i = 0; i + 1 < f->npath + (f->closed ? 1 : 0); i++)
        all += v3_dist(place(f, f->path[i]), place(f, f->path[(i + 1) % f->npath]));
    return all;
}

static double turn_at(const Forms *f, uint32_t a, uint32_t b, uint32_t c)
{
    V3 u = v3_unit_or(v3_sub(place(f, b), place(f, a)), v3(1, 0, 0)), w = v3_unit_or(v3_sub(place(f, c), place(f, b)), v3(1, 0, 0));
    return rt_atan2(v3_len(v3_cross(u, w)), v3_dot(u, w));
}

static bool circle_enough(const Forms *f, const Circle *o, double room, double *arc)
{
    double shortest = 1e300, longest = 0, sum = 0, gone = 0;
    size_t n = f->npath, sides = f->closed ? n : n - 1;
    for (size_t i = 0; i < sides; i++) {
        double d = v3_dist(place(f, f->path[i]), place(f, f->path[(i + 1) % n])), off = off_circle(o, place(f, f->path[i]));
        shortest = RT_MIN(shortest, d), longest = RT_MAX(longest, d);
        sum += off * off;
        gone += 2 * rt_asin(RT_MIN(d / (2 * o->r), 1.0));
    }
    *arc = f->closed ? TWO_PI : RT_MIN(gone, TWO_PI);
    if (n < 4 || (n == 4 && !f->closed && longest > 1.03 * shortest))
        return false;
    if (path_length(f) < 2.4 * longest) // (nearly all one piece: a straight side, with a bit of the rounded corner at each end)
        return false;
    double bend = o->r * (1 - rt_cos(RT_MIN(*arc, RT_PI) / 2));
    return bend > 25 * RT_MAX(rt_sqrt(sum / (double)n), f->grain) && bend > BEND * (room - f->slack) && *arc > 0.1;
}

// A circle from a first one; f->path has its places. False: it isn't one
static bool refine_circle(Forms *f, Circle *o, uint32_t a, uint32_t b, double *arc, Guess guess)
{
    static const double loose[3] = { 1e-2, 3e-3, 1e-3 };
    for (int i = guess; i < 3; i++)
        if (o->r > 50 * f->size || trace_circle(f, o, a, b, loose[i] * o->r + f->slack) < 4 || !fit_circle(f, o))
            return false;
    double room = EXACT * o->r + f->slack;
    for (size_t i = 0, had = 0; i < (guess == GOOD ? 5 : 1); i++) {
        if (trace_circle(f, o, a, b, room) < (guess == GOOD ? 3 : 4) || f->npath == had)
            break;
        had = f->npath;
        if (!fit_circle(f, o))
            return false;
    }
    if (trace_circle(f, o, a, b, room) < 4 || !circle_enough(f, o, room, arc))
        return false;
    double all = path_length(f);
    trace_circle(f, o, a, b, 10 * EXACT * o->r + f->slack);
    if (path_length(f) > 1.04 * all)
        return false;
    trace_circle(f, o, a, b, room);
    return true;
}

// The straight line from a over b, as far as edges go on in it
static void trace_straight(Forms *f, uint32_t a, uint32_t b)
{
    f->npath = 0, f->closed = false;
    keep_place(f, a);
    keep_place(f, b);
    for (int side = 0; side < 2; side++) {
        for (;;) {
            uint32_t cur = f->path[f->npath - 1], ways[MOST_WAYS], next = FORMS_NONE;
            V3 from = place(f, f->path[0]), d = v3_sub(place(f, cur), from);
            double len = v3_len(d), best = 0;
            d = v3_unit_or(d, v3(1, 0, 0));
            int n = ways_from(f, cur, ways);
            for (int k = 0; k < n; k++) {
                V3 e = v3_sub(place(f, ways[k]), from);
                double z = v3_dot(e, d), off = v3_len(v3_mad(e, d, -z));
                if (z <= len || off > RT_MAX(f->slack, 3e-6 * f->size) + (z - len) * 4e-4 || (next != FORMS_NONE && off >= best))
                    continue;
                best = off, next = ways[k];
            }
            if (next == FORMS_NONE || !keep_place(f, next))
                break;
        }
        turn_round(f);
    }
}

Form form_of_edge(Forms *f, uint32_t a, uint32_t b)
{
    Form o = { 0 };
    if (a >= f->np || b >= f->np || a == b || !ready(f))
        return o;
    // through this piece and one beside it, at either end
    Circle best = { 0 };
    uint32_t *kept = NULL;
    size_t nkept = 0;
    double arc = 0;
    bool closed = false;
    int smooth = 0;
    double own = v3_dist(place(f, a), place(f, b));
    for (int side = 0; side < 2 && !closed; side++) {
        uint32_t ways[MOST_WAYS], from = side ? b : a, at = side ? a : b;
        int n = ways_from(f, at, ways);
        bool goes_on = false;
        for (int k = 0; k < n && !closed; k++) {
            Circle c, again;
            double turn = ways[k] == from ? RT_PI : turn_at(f, from, at, ways[k]), this_arc;
            if (turn > 0.7331) // (42 degrees)
                continue;
            double next = v3_dist(place(f, at), place(f, ways[k]));
            goes_on |= turn > 2e-3 && next < 4 * own && next > own / 4;
            if (turn < 1e-5 || !circle_through(place(f, from), place(f, at), place(f, ways[k]), &c))
                continue;
            again = c;
            if (!refine_circle(f, &c, a, b, &this_arc, GOOD) && !(c = again, refine_circle(f, &c, a, b, &this_arc, POOR)))
                continue;
            if (f->npath <= nkept)
                continue;
            uint32_t *copy = rt_alloc(f->npath * sizeof(uint32_t));
            if (!copy)
                continue;
            memcpy(copy, f->path, f->npath * sizeof(uint32_t));
            rt_free(kept);
            kept = copy, nkept = f->npath, closed = f->closed, arc = this_arc, best = c;
        }
        smooth += goes_on;
    }
    if (kept) {
        f->npath = 0, f->closed = closed;
        for (size_t i = 0; i < nkept; i++)
            keep_place(f, kept[i]);
        rt_free(kept);
        o.kind = FORM_CIRCLE;
        o.at = best.c, o.dir = best.n, o.r = best.r, o.arc = arc;
        return o;
    }
    if (smooth == 2) // (a curve's: how long one piece is says nothing)
        return o;
    trace_straight(f, a, b);
    if (f->npath < 2)
        return o;
    o.kind = FORM_EDGE;
    o.ends[0] = place(f, f->path[0]), o.ends[1] = place(f, f->path[f->npath - 1]);
    o.at = v3_lerp(o.ends[0], o.ends[1], 0.5);
    o.size = v3_dist(o.ends[0], o.ends[1]);
    o.dir = v3_unit_or(v3_sub(o.ends[1], o.ends[0]), v3(1, 0, 0));
    return o;
}

// ---------------------------------------------------------------------------
// From one to the other

typedef enum Extent3 { A_PLACE, A_LINE, A_PLANE } Extent3;

static Extent3 counts_as(const Form *a)
{
    return a->kind == FORM_FLAT ? A_PLANE : a->kind == FORM_CIRCLE || a->kind == FORM_BALL || a->kind == FORM_ROUNDING ? A_PLACE : A_LINE;
}

static double angle_between(V3 a, V3 b)
{
    return rt_atan2(v3_len(v3_cross(a, b)), v3_dot(a, b));
}

#define PARALLEL 5e-4 // radians: a thirtieth of a degree

FormGap form_gap(const Form *a, const Form *b)
{
    FormGap g = { -1, -1, a->at, b->at };
    Extent3 ka = counts_as(a), kb = counts_as(b);
    if (ka > kb) {
        g = form_gap(b, a);
        V3 s = g.from;
        g.from = g.to, g.to = s;
        return g;
    }
    if (kb == A_PLACE) { // two places
        g.distance = v3_dist(a->at, b->at);
    } else if (ka == A_PLACE && kb == A_LINE) {
        g.to = v3_mad(b->at, b->dir, v3_dot(v3_sub(a->at, b->at), b->dir));
        g.distance = v3_dist(g.from, g.to);
    } else if (ka == A_PLACE) {
        double d = v3_dot(v3_sub(a->at, b->at), b->dir);
        g.to = v3_mad(a->at, b->dir, -d);
        g.distance = magnitude(d);
    } else if (kb == A_LINE) {
        V3 n = v3_cross(a->dir, b->dir), d = v3_sub(b->at, a->at);
        double s = v3_dot(n, n);
        if (s <= PARALLEL * PARALLEL) {
            // beside the middle of what they have beside each other, or of the first
            double lo = RT_MAX(-a->size / 2, RT_MIN(v3_dot(v3_sub(b->ends[0], a->at), a->dir), v3_dot(v3_sub(b->ends[1], a->at), a->dir)));
            double hi = RT_MIN(a->size / 2, RT_MAX(v3_dot(v3_sub(b->ends[0], a->at), a->dir), v3_dot(v3_sub(b->ends[1], a->at), a->dir)));
            g.from = lo < hi ? v3_mad(a->at, a->dir, (lo + hi) / 2) : a->at;
            g.to = v3_mad(b->at, b->dir, v3_dot(v3_sub(g.from, b->at), b->dir));
            g.distance = v3_dist(g.from, g.to);
            return g;
        }
        // where they're closest, and the angle between the ways from there to each
        double t = v3_dot(v3_cross(d, b->dir), n) / s, u = v3_dot(v3_cross(d, a->dir), n) / s;
        g.from = v3_mad(a->at, a->dir, t), g.to = v3_mad(b->at, b->dir, u);
        g.distance = v3_dist(g.from, g.to);
        g.angle = angle_between(t > 0 ? v3_scale(a->dir, -1) : a->dir, u > 0 ? v3_scale(b->dir, -1) : b->dir);
    } else if (ka == A_LINE) {
        double lean = RT_PI / 2 - angle_between(a->dir, b->dir);
        if (magnitude(lean) > PARALLEL) {
            g.angle = magnitude(lean);
            return g;
        }
        double d = v3_dot(v3_sub(a->at, b->at), b->dir);
        g.to = v3_mad(a->at, b->dir, -d);
        g.distance = magnitude(d);
    } else {
        double turn = angle_between(a->dir, b->dir);
        if (turn > PARALLEL && turn < RT_PI - PARALLEL) {
            g.angle = RT_PI - turn;
            return g;
        }
        double d = v3_dot(v3_sub(b->at, a->at), a->dir);
        g.from = v3_mad(b->at, a->dir, -d);
        g.distance = magnitude(d);
    }
    return g;
}

// ---------------------------------------------------------------------------
// gvg --model-forms FILE, for the tests

static void print_form(const Form *o, V3 origin, size_t pieces)
{
    static const char *const names[] = { "none", "flat", "edge", "circle", "cylinder", "cone", "ball", "rounding", "curved" };
    V3 p = v3_add(o->at, origin);
    rt_log("form: %s at %.7f %.7f %.7f dir %.7f %.7f %.7f r %.7f size %.7f angle %.5f arc %.3f %s of %zu", names[o->kind], p.x, p.y,
           p.z, o->dir.x, o->dir.y, o->dir.z, o->r, o->size, o->angle * 180 / RT_PI, o->arc * 180 / RT_PI,
           o->hollow ? "hollow" : "full", pieces);
}

int forms_main(const wchar_t *path, uint32_t most)
{
    Model m;
    ModelJob job = { 0, 0 };
    Forms f = { 0 };
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!model_load(path, &m, &job) || !forms_make(&f, &m) || !ready(&f)) {
        rt_log("forms: failed: %s", m.err);
        model_free(&m);
        return 1;
    }
    int64_t t0 = rt_now_hns(), slowest = 0;
    uint32_t asked = 0;
    uint32_t *done = rt_alloc(RT_MAX(f.ntri, 1u) * sizeof(uint32_t)); // the number of its answer; the high bit: it's round
    for (uint32_t t = 0, step = most ? RT_MAX(f.ntri / most, 1u) : 1; done && t < f.ntri; t += step) {
        if (done[t])
            continue;
        int64_t t1 = rt_now_hns();
        Form o = form_of_face(&f, t);
        slowest = RT_MAX(slowest, rt_now_hns() - t1);
        asked++;
        done[t] = asked;
        for (size_t i = 0; i < f.ntris; i++)
            done[f.tris[i]] = asked | (o.kind >= FORM_CYLINDER && o.kind <= FORM_ROUNDING ? 0x80000000u : 0);
        print_form(&o, m.origin, f.ntris);
    }
    rt_log("forms: %u faces of %u triangles, %.4f ms each, the slowest %.2f ms", asked, f.ntri,
           (double)(rt_now_hns() - t0) / HNS_PER_MS / RT_MAX(asked, 1u), (double)slowest / HNS_PER_MS);
    // the edges: from each place, those to a higher one; one that's in an answer already isn't asked for again
    t0 = rt_now_hns(), slowest = 0, asked = 0;
    uint64_t *had = rt_alloc((size_t)1 << 23); // (2^20 slots, by both ends)
    for (uint32_t p = 0; had && p < f.np && !most; p++) {
        uint32_t ways[MOST_WAYS];
        int n = ways_from(&f, p, ways);
        for (int k = 0; k < n; k++) {
            uint64_t key = (uint64_t)p << 32 | ways[k], h = key * 0x9E3779B97F4A7C15ull >> 44;
            if (ways[k] < p || had[h] == key)
                continue;
            uint32_t it = 0, first = across(&f, FORMS_NONE, p, ways[k], &it), u = first;
            while (done && u != FORMS_NONE && (done[u] & 0x80000000u) && done[u] == done[first])
                u = across(&f, FORMS_NONE, p, ways[k], &it);
            if (first != FORMS_NONE && u == FORMS_NONE) // (inside something round: as forms_is_edge)
                continue;
            int64_t t1 = rt_now_hns();
            Form o = form_of_edge(&f, p, ways[k]);
            slowest = RT_MAX(slowest, rt_now_hns() - t1);
            asked++;
            if (o.kind != FORM_NONE)
                for (size_t i = 0; i + 1 < f.npath + (f.closed ? 1 : 0); i++) {
                    uint32_t a = f.path[i], b = f.path[(i + 1) % f.npath];
                    key = (uint64_t)RT_MIN(a, b) << 32 | RT_MAX(a, b), had[key * 0x9E3779B97F4A7C15ull >> 44] = key;
                }
            print_form(&o, m.origin, o.kind == FORM_NONE ? 1 : f.npath);
        }
    }
    rt_free(had);
    rt_free(done);
    rt_log("forms: %u edges, %.4f ms each, the slowest %.2f ms", asked, (double)(rt_now_hns() - t0) / HNS_PER_MS / RT_MAX(asked, 1u),
           (double)slowest / HNS_PER_MS);
    forms_free(&f);
    model_free(&m);
    return 0;
}
