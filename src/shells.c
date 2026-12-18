// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// shells.c - which parts of a 3D model are solids. See shells.h.
//
// Parts are told apart by their corners: triangles with a corner at the same place belong together (a union-find over
// the vertices). Whether a part is closed is asked without a list of its edges, which a big model has no room for:
//
// - Every edge of a closed part that's facing one way is there once in each direction. A number is made of each directed
//   edge that turns its sign with the direction; they add up to 0 (in 64 bits, so by chance once in 2^64).
// - Where some triangles face the other way that fails, but every edge is still there an even number of times, so the
//   same numbers without a sign cancel out when XORed.
// - Solids whose neighbouring faces have different corners along an edge, or tiny gaps, fail both. Then the surface is
//   measured: over a closed one the areas of its triangles, as vectors, add up to nothing, and the places times those
//   areas to its volume in each of the three directions and nothing across them.
// - What's left then is measured once more, all of it together: where rounding has left every triangle with corners of its
//   own, the parts are scraps of a solid.
#include "shells.h"

#define MOST_MEASURED 1000000 // parts measured: more than that are loose triangles, not solids

typedef struct Part {
    uint64_t signed_sum, even; // its edges' numbers
    size_t triangles;
    uint32_t rgba; // the colour ahead so far, by how much area (each other colour's taken off it)
    float ahead;
    ShellKind kind;
} Part;

typedef struct Surface {
    double area, a[3]; // in all, and as a vector
    double t[3][3];    // places (from the part's first vertex) times areas
    uint32_t first;    // that vertex
} Surface;

static uint64_t mix(uint64_t h)
{
    h ^= h >> 32;
    h *= 0xD6E8FEB86659FD93ull;
    h ^= h >> 32;
    h *= 0xD6E8FEB86659FD93ull;
    return h ^ h >> 32;
}

static uint64_t place_number(const ModelVertex *v)
{
    uint32_t k[3];
    memcpy(k, v->p, sizeof(k));
    return mix((k[0] | (uint64_t)k[1] << 32) * 0x9E3779B97F4A7C15ull ^ mix(k[2] + 0x165667B19E3779F9ull));
}

static uint32_t root(uint32_t *up, uint32_t i)
{
    while (up[i] != i) {
        up[i] = up[up[i]];
        i = up[i];
    }
    return i;
}

static float area_of(const ModelVertex *v, const uint32_t *i)
{
    const float *a = v[i[0]].p, *b = v[i[1]].p, *c = v[i[2]].p;
    V3 u = v3((double)b[0] - a[0], (double)b[1] - a[1], (double)b[2] - a[2]);
    V3 w = v3((double)c[0] - a[0], (double)c[1] - a[1], (double)c[2] - a[2]);
    return (float)v3_len(v3_cross(u, w));
}

static void measure(Surface *s, const ModelVertex *v, const uint32_t *i)
{
    const float *o = v[s->first].p;
    double p[3][3];
    for (int k = 0; k < 3; k++)
        for (int c = 0; c < 3; c++)
            p[k][c] = (double)v[i[k]].p[c] - o[c];
    V3 a = v3(p[0][0], p[0][1], p[0][2]), b = v3(p[1][0], p[1][1], p[1][2]), d = v3(p[2][0], p[2][1], p[2][2]);
    V3 n = v3_scale(v3_cross(v3_sub(b, a), v3_sub(d, a)), 0.5);
    double nn[3] = { n.x, n.y, n.z };
    s->area += v3_len(n);
    for (int r = 0; r < 3; r++) {
        s->a[r] += nn[r];
        for (int c = 0; c < 3; c++)
            s->t[r][c] += (p[0][r] + p[1][r] + p[2][r]) / 3 * nn[c];
    }
}

static bool closes(const Surface *s)
{
    double size = rt_sqrt(s->area), out = rt_sqrt(s->a[0] * s->a[0] + s->a[1] * s->a[1] + s->a[2] * s->a[2]), off = 0;
    double volume = (s->t[0][0] + s->t[1][1] + s->t[2][2]) / 3;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            double d = s->t[r][c] - (r == c ? volume : 0);
            off += d * d;
        }
    return s->area > 0 && out <= s->area * 1e-3 && rt_sqrt(off) <= s->area * size * 1e-3;
}

// The triangles of the parts that count as open so far, each part's into its own of s, or all into the one
static void measure_open(const Model *m, const uint32_t *up, const Part *e, Surface *s, bool each)
{
    for (int g = 0; g < m->ngroups; g++) {
        const ModelGroup *gr = &m->groups[g];
        for (uint32_t t = 0; !gr->clear && t + 2 < gr->count; t += 3) {
            if (!(t & 0xffff) && model_cancelled(m))
                return;
            const uint32_t *i = m->idx + gr->first + t;
            if (e[up[i[0]]].kind == SHELL_OPEN)
                measure(each ? &s[up[i[0]]] : s, m->v, i);
        }
    }
}

bool model_shells(Model *m, uint32_t *of, size_t found[3])
{
    uint32_t *up = rt_alloc(m->nv * sizeof(uint32_t));
    Part *e = NULL;
    Surface *s = NULL, all = { 0 };
    found[0] = found[1] = found[2] = 0;
    // the vertices at one place joined, then each triangle's
    bool ok = up && model_same_places(m, up) && !model_cancelled(m);
    for (int g = 0; ok && g < m->ngroups; g++) {
        const ModelGroup *gr = &m->groups[g];
        for (uint32_t t = 0; !gr->clear && t + 2 < gr->count; t += 3) {
            if (!(t & 0xffff) && model_cancelled(m))
                break;
            const uint32_t *i = m->idx + gr->first + t;
            uint32_t a = root(up, i[0]), b = root(up, i[1]), c = root(up, i[2]), low = RT_MIN(a, RT_MIN(b, c));
            up[a] = up[b] = up[c] = low;
        }
    }
    // numbered: up[v] becomes the number of its part (a part's lowest vertex is its root, so it's met first)
    uint32_t parts = 0;
    for (size_t i = 0; ok && i < m->nv; i++)
        up[i] = up[i] == i ? parts++ : up[up[i]];
    ok = ok && parts && !model_cancelled(m) && (e = rt_alloc(parts * sizeof(Part)));
    for (int g = 0; ok && g < m->ngroups; g++) {
        const ModelGroup *gr = &m->groups[g];
        for (uint32_t t = 0; !gr->clear && t + 2 < gr->count; t += 3) {
            if (!(t & 0xffff) && model_cancelled(m))
                break;
            const uint32_t *i = m->idx + gr->first + t;
            uint64_t n[3] = { place_number(&m->v[i[0]]), place_number(&m->v[i[1]]), place_number(&m->v[i[2]]) };
            Part *to = &e[up[i[0]]];
            to->triangles++;
            uint32_t rgba = gr->texture >= 0 ? 0 : m->v[i[0]].rgba;
            float area = area_of(m->v, i);
            to->ahead += rgba == to->rgba ? area : -area;
            if (to->ahead < 0)
                to->rgba = rgba, to->ahead = -to->ahead;
            for (int k = 0; k < 3; k++) {
                uint64_t a = n[k], b = n[(k + 1) % 3];
                if (a == b)
                    continue; // (no edge at all)
                uint64_t there = mix(a * 0xC2B2AE3D27D4EB4Full + b), back = mix(b * 0xC2B2AE3D27D4EB4Full + a);
                to->signed_sum += there - back;
                to->even ^= there ^ back;
            }
        }
    }
    for (uint32_t p = 0; ok && p < parts; p++)
        e[p].kind = !e[p].signed_sum ? SHELL_SOLID : !e[p].even ? SHELL_UNEVEN : SHELL_OPEN;
    // the rest measured, each part on its own, then what's still left as one
    if (ok && parts <= MOST_MEASURED && (s = rt_alloc(parts * sizeof(Surface)))) {
        for (size_t i = m->nv; i-- > 0;)
            s[up[i]].first = (uint32_t)i;
        measure_open(m, up, e, s, true);
        for (uint32_t p = 0; p < parts; p++)
            if (e[p].kind == SHELL_OPEN && closes(&s[p]))
                e[p].kind = SHELL_SOLID;
    }
    if (ok) {
        measure_open(m, up, e, &all, false);
        ok = !model_cancelled(m);
    }
    bool scraps = closes(&all);
    for (uint32_t p = 0; ok && p < parts; p++) {
        ShellKind k = e[p].kind == SHELL_OPEN && scraps ? SHELL_SOLID : e[p].kind;
        found[k] += e[p].triangles;
        e[p].rgba = ((e[p].rgba ? e[p].rgba : SHELL_COLOURLESS) & 0xffffff) | (uint32_t)k << 24;
    }
    for (size_t i = 0; ok && i < m->nv; i++)
        of[i] = e[up[i]].rgba;
    rt_free(up);
    rt_free(e);
    rt_free(s);
    return ok;
}
