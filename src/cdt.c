// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// cdt.c - constrained Delaunay triangulation. See cdt.h.
//
// Points go in one at a time: the triangle each falls in is split, and sides are flipped until every circle through a
// triangle's corners is empty again (Lawson, 1977). Outline goes in by flipping the sides that cross it (Sloan, 1993).
// Points are put on a grid of whole numbers, so that which side of a line one is on comes out exactly (in 64 bits);
// only the circle test is in floating point, and it flips nothing it isn't sure of, so it always comes to an end.
#include "cdt.h"

#define HALF ((double)(1 << 25)) // the box given goes from -HALF to HALF
#define FAR_OUT (1 << 28)        // the surrounding square's corners

static bool room(Cdt *c, void **p, size_t *cap, size_t need, size_t size)
{
    if (need <= *cap)
        return true;
    size_t n = RT_MAX(*cap * 2, (size_t)64);
    n = RT_MAX(n, need);
    void *bigger = n < ((size_t)1 << 40) / size ? rt_realloc(*p, n * size) : NULL;
    if (!bigger) {
        c->failed = true;
        return false;
    }
    *p = bigger;
    *cap = n;
    return true;
}

// Above 0 where a, b, c turn left, below where they turn right, 0 on one line
static int64_t turn(const Cdt *c, uint32_t a, uint32_t b, uint32_t q)
{
    const CdtPoint *A = &c->p[a], *B = &c->p[b], *Q = &c->p[q];
    return (int64_t)(B->x - A->x) * (Q->y - A->y) - (int64_t)(B->y - A->y) * (Q->x - A->x);
}

// Whether d is surely inside the circle through a, b, c (counter-clockwise)
static bool in_circle(const Cdt *c, uint32_t a, uint32_t b, uint32_t q, uint32_t d)
{
    const CdtPoint *A = &c->p[a], *B = &c->p[b], *Q = &c->p[q], *D = &c->p[d];
    double ax = A->x - D->x, ay = A->y - D->y, bx = B->x - D->x, by = B->y - D->y, cx = Q->x - D->x, cy = Q->y - D->y;
    double a2 = ax * ax + ay * ay, b2 = bx * bx + by * by, c2 = cx * cx + cy * cy;
    double p1 = bx * cy, p2 = by * cx, p3 = cx * ay, p4 = cy * ax, p5 = ax * by, p6 = ay * bx;
    double det = a2 * (p1 - p2) + b2 * (p3 - p4) + c2 * (p5 - p6);
#define MAGNITUDE(v) ((v) < 0 ? -(v) : (v))
    double size = a2 * (MAGNITUDE(p1) + MAGNITUDE(p2)) + b2 * (MAGNITUDE(p3) + MAGNITUDE(p4))
                + c2 * (MAGNITUDE(p5) + MAGNITUDE(p6));
    return det > size * 1.5e-15;
}

static int side_from(const CdtTri *t, uint32_t v)
{
    return t->v[0] == v ? 0 : t->v[1] == v ? 1 : t->v[2] == v ? 2 : -1;
}

static void set_side(CdtTri *t, int i, uint32_t n, int w, bool fixed)
{
    t->n[i] = n;
    t->w[i] = (int16_t)w;
    t->fixed = (uint8_t)((t->fixed & ~(1 << i)) | (fixed ? 1 << i : 0));
}

// Tells the triangle across a side (which starts at v here, so ends at v there) that its neighbour is now `is`
static void relink(Cdt *c, uint32_t n, uint32_t from, uint32_t is)
{
    if (n == CDT_NONE)
        return;
    for (int i = 0; i < 3; i++)
        if (c->t[n].v[(i + 1) % 3] == from) {
            c->t[n].n[i] = is;
            return;
        }
}

static void push(Cdt *c, size_t *n, uint32_t a, uint32_t b)
{
    if (room(c, (void **)&c->stack, &c->cstack, *n + 1, sizeof(c->stack[0]))) {
        c->stack[*n].a = a, c->stack[*n].b = b;
        ++*n;
    }
}

// The triangle with a side from a to b, and which of its sides that is; false if there's none
static bool find_side(Cdt *c, uint32_t a, uint32_t b, uint32_t *tri, int *side)
{
    uint32_t first = c->p[a].tri, t = first;
    // round a, counter-clockwise: across the side that ends at a
    for (size_t n = 0; n <= c->nt; n++) {
        c->steps++;
        int i = side_from(&c->t[t], a);
        if (i < 0)
            return false;
        if (c->t[t].v[(i + 1) % 3] == b) {
            *tri = t, *side = i;
            return true;
        }
        t = c->t[t].n[(i + 2) % 3];
        if (t == first)
            return false;
        if (t == CDT_NONE)
            break;
    }
    // (a corner of the square round everything has a gap: the other way round then)
    t = first;
    for (size_t n = 0; n <= c->nt; n++) {
        int i = side_from(&c->t[t], a);
        if (i < 0)
            return false;
        if (c->t[t].v[(i + 1) % 3] == b) {
            *tri = t, *side = i;
            return true;
        }
        t = c->t[t].n[i];
        if (t == CDT_NONE)
            return false;
    }
    return false;
}

// The side i of t, a to b with apexes q (t's) and d, becomes d to q. The four must make a convex shape.
static void flip(Cdt *c, uint32_t t, int i)
{
    CdtTri *T = &c->t[t];
    uint32_t t2 = T->n[i];
    CdtTri *U = &c->t[t2];
    uint32_t a = T->v[i], b = T->v[(i + 1) % 3], q = T->v[(i + 2) % 3];
    int j = side_from(U, b);
    uint32_t d = U->v[(j + 2) % 3];
    CdtTri o = *T, p = *U;
    int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
    T->v[0] = q, T->v[1] = a, T->v[2] = d;
    set_side(T, 0, o.n[i2], o.w[i2], o.fixed >> i2 & 1);
    set_side(T, 1, p.n[j1], p.w[j1], p.fixed >> j1 & 1);
    set_side(T, 2, t2, 0, false);
    U->v[0] = d, U->v[1] = b, U->v[2] = q;
    set_side(U, 0, p.n[j2], p.w[j2], p.fixed >> j2 & 1);
    set_side(U, 1, o.n[i1], o.w[i1], o.fixed >> i1 & 1);
    set_side(U, 2, t, 0, false);
    relink(c, p.n[j1], a, t);
    relink(c, o.n[i1], b, t2);
    c->p[a].tri = t, c->p[b].tri = t2, c->p[q].tri = t, c->p[d].tri = t2;
    c->steps++;
}

// Flips the sides on the stack, and those round each flip, until no circle has another point in it
static void legalize(Cdt *c, size_t n)
{
    while (n && !c->failed) {
        CdtSide s = c->stack[--n];
        uint32_t t;
        int i;
        if (++c->steps > c->limit) {
            c->failed = true;
            return;
        }
        if (!find_side(c, s.a, s.b, &t, &i) || (c->t[t].fixed >> i & 1) || c->t[t].n[i] == CDT_NONE)
            continue;
        uint32_t u = c->t[t].n[i], q = c->t[t].v[(i + 2) % 3];
        int j = side_from(&c->t[u], s.b);
        uint32_t d = c->t[u].v[(j + 2) % 3];
        if (!in_circle(c, s.a, s.b, q, d) || turn(c, q, s.a, d) <= 0 || turn(c, d, s.b, q) <= 0)
            continue;
        flip(c, t, i);
        push(c, &n, q, s.a), push(c, &n, s.a, d), push(c, &n, d, s.b), push(c, &n, s.b, q);
    }
}

static uint32_t new_point(Cdt *c, int32_t x, int32_t y, double ax, double ay)
{
    if (c->np >= CDT_NONE || !room(c, (void **)&c->p, &c->cp, c->np + 1, sizeof(c->p[0]))
        || !room(c, (void **)&c->at, &c->cat, c->np + 1, sizeof(c->at[0]))) {
        c->failed = true;
        return CDT_NONE;
    }
    c->p[c->np].x = x, c->p[c->np].y = y;
    c->at[c->np][0] = ax, c->at[c->np][1] = ay;
    return (uint32_t)c->np++;
}

// The triangle a place is in, or on the side of
static uint32_t locate(Cdt *c, int32_t x, int32_t y)
{
    uint32_t t = c->last < c->nt ? c->last : 0;
    size_t cap = 100 + 4 * c->nt;
    for (size_t step = 0; step < cap; step++) {
        c->steps++;
        const CdtTri *T = &c->t[t];
        c->rand = c->rand * 1664525u + 1013904223u; // (which side is tried first changes, so a walk can't go in a ring)
        int first = (int)((c->rand >> 16) % 3), k = 0;
        for (; k < 3; k++) {
            int i = (first + k) % 3;
            const CdtPoint *A = &c->p[T->v[i]], *B = &c->p[T->v[(i + 1) % 3]];
            if ((int64_t)(B->x - A->x) * (y - A->y) - (int64_t)(B->y - A->y) * (x - A->x) < 0 && T->n[i] != CDT_NONE) {
                t = T->n[i];
                break;
            }
        }
        if (k == 3)
            return c->last = t;
    }
    c->failed = true;
    return 0;
}

static uint32_t insert_at(Cdt *c, int32_t x, int32_t y, double ax, double ay)
{
    uint32_t t = locate(c, x, y);
    if (c->failed)
        return CDT_NONE;
    int on = -1;
    for (int i = 0; i < 3; i++) {
        const CdtPoint *A = &c->p[c->t[t].v[i]], *B = &c->p[c->t[t].v[(i + 1) % 3]];
        if (A->x == x && A->y == y)
            return c->t[t].v[i];
        if ((int64_t)(B->x - A->x) * (y - A->y) - (int64_t)(B->y - A->y) * (x - A->x) == 0)
            on = i;
    }
    if (!room(c, (void **)&c->t, &c->ct, c->nt + 2, sizeof(c->t[0])))
        return CDT_NONE;
    uint32_t p = new_point(c, x, y, ax, ay);
    if (p == CDT_NONE)
        return p;
    size_t n = 0;
    CdtTri o = c->t[t];
    if (on < 0 || o.n[on] == CDT_NONE) { // inside: three triangles in place of one
        uint32_t t1 = (uint32_t)c->nt, t2 = t1 + 1, id[3] = { t, t1, t2 };
        c->nt += 2;
        for (int i = 0; i < 3; i++) {
            CdtTri *T = &c->t[id[i]];
            T->v[0] = o.v[i], T->v[1] = o.v[(i + 1) % 3], T->v[2] = p;
            T->wind = o.wind;
            set_side(T, 0, o.n[i], o.w[i], o.fixed >> i & 1);
            set_side(T, 1, id[(i + 1) % 3], 0, false);
            set_side(T, 2, id[(i + 2) % 3], 0, false);
            relink(c, o.n[i], o.v[i], id[i]);
            c->p[o.v[i]].tri = id[i];
            push(c, &n, o.v[i], o.v[(i + 1) % 3]);
        }
        c->p[p].tri = t;
    } else { // on a side: each of the two triangles there in two
        uint32_t u = o.n[on], a = o.v[on], b = o.v[(on + 1) % 3], q = o.v[(on + 2) % 3];
        CdtTri s = c->t[u];
        int j = side_from(&s, b), w = o.w[on];
        bool fixed = o.fixed >> on & 1;
        uint32_t d = s.v[(j + 2) % 3], t1 = (uint32_t)c->nt, u1 = t1 + 1;
        int i1 = (on + 1) % 3, i2 = (on + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
        c->nt += 2;
        CdtTri *T = &c->t[t], *T1 = &c->t[t1], *U = &c->t[u], *U1 = &c->t[u1];
        // t: a p q; t1: p b q; u: b p d; u1: p a d
        T->v[0] = a, T->v[1] = p, T->v[2] = q;
        set_side(T, 0, u1, w, fixed), set_side(T, 1, t1, 0, false), set_side(T, 2, o.n[i2], o.w[i2], o.fixed >> i2 & 1);
        T1->v[0] = p, T1->v[1] = b, T1->v[2] = q, T1->wind = o.wind;
        set_side(T1, 0, u, w, fixed), set_side(T1, 1, o.n[i1], o.w[i1], o.fixed >> i1 & 1), set_side(T1, 2, t, 0, false);
        U->v[0] = b, U->v[1] = p, U->v[2] = d;
        set_side(U, 0, t1, -w, fixed), set_side(U, 1, u1, 0, false), set_side(U, 2, s.n[j2], s.w[j2], s.fixed >> j2 & 1);
        U1->v[0] = p, U1->v[1] = a, U1->v[2] = d, U1->wind = s.wind;
        set_side(U1, 0, t, -w, fixed), set_side(U1, 1, s.n[j1], s.w[j1], s.fixed >> j1 & 1), set_side(U1, 2, u, 0, false);
        relink(c, o.n[i1], b, t1);
        relink(c, s.n[j1], a, u1);
        c->p[a].tri = t, c->p[b].tri = u, c->p[q].tri = t, c->p[d].tri = u, c->p[p].tri = t;
        push(c, &n, b, q), push(c, &n, q, a), push(c, &n, a, d), push(c, &n, d, b);
    }
    legalize(c, n);
    c->last = c->p[p].tri;
    return c->failed ? CDT_NONE : p;
}

bool cdt_start(Cdt *c, double x0, double y0, double x1, double y1)
{
    c->nt = c->np = 0;
    c->failed = false;
    c->last = 0;
    c->rand = 12345;
    c->steps = 0;
    c->limit = 2000000;
    double size = RT_MAX(x1 - x0, y1 - y0);
    if (!(size > 0) || !(size < 1e300))
        size = 1;
    c->x0 = (x0 + x1) / 2, c->y0 = (y0 + y1) / 2;
    c->scale = 2 * HALF / size;
    if (!room(c, (void **)&c->t, &c->ct, 2, sizeof(c->t[0])))
        return false;
    static const int8_t corner[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
    for (int i = 0; i < 4; i++)
        if (new_point(c, corner[i][0] * FAR_OUT, corner[i][1] * FAR_OUT, 0, 0) == CDT_NONE)
            return false;
    memset(c->t, 0, 2 * sizeof(c->t[0]));
    c->nt = 2;
    CdtTri *t = c->t;
    t[0].v[0] = 0, t[0].v[1] = 1, t[0].v[2] = 2;
    t[1].v[0] = 0, t[1].v[1] = 2, t[1].v[2] = 3;
    t[0].n[0] = t[0].n[1] = t[1].n[1] = t[1].n[2] = CDT_NONE;
    t[0].n[2] = 1, t[1].n[0] = 0;
    c->p[0].tri = c->p[1].tri = c->p[2].tri = 0, c->p[3].tri = 1;
    return true;
}

void cdt_free(Cdt *c)
{
    rt_free(c->t);
    rt_free(c->p);
    rt_free(c->at);
    rt_free(c->stack);
    rt_free(c->cross);
    rt_free(c->jobs);
    memset(c, 0, sizeof(*c));
}

static int32_t on_grid(double v)
{
    v = v > -HALF * 2 ? v < HALF * 2 ? v : HALF * 2 : -HALF * 2;
    return (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
}

uint32_t cdt_point(Cdt *c, double x, double y)
{
    if (c->failed || !(x - x == 0) || !(y - y == 0))
        return CDT_NONE;
    c->limit += 5000;
    return insert_at(c, on_grid((x - c->x0) * c->scale), on_grid((y - c->y0) * c->scale), x, y);
}

// Sorts n keys, `tmp` as long: by bytes, from the lowest up
static uint64_t *sort_keys(uint64_t *k, uint64_t *tmp, size_t n)
{
    for (int shift = 0; shift < 64; shift += 8) {
        size_t count[257] = { 0 };
        for (size_t i = 0; i < n; i++)
            count[(k[i] >> shift & 255) + 1]++;
        for (int b = 0; b < 256; b++)
            count[b + 1] += count[b];
        for (size_t i = 0; i < n; i++)
            tmp[count[k[i] >> shift & 255]++] = k[i];
        uint64_t *s = k;
        k = tmp, tmp = s;
    }
    return k;
}

// How far along a curve that fills the square (Hilbert's, 13 bits a side) a place is
static uint32_t along_curve(uint32_t x, uint32_t y)
{
    uint32_t d = 0;
    for (uint32_t s = 1 << 12; s; s >>= 1) {
        uint32_t rx = (x & s) != 0, ry = (y & s) != 0;
        d = d << 2 | ((3 * rx) ^ ry);
        if (!ry) {
            if (rx)
                x = 8191 - x, y = 8191 - y;
            uint32_t z = x;
            x = y, y = z;
        }
    }
    return d;
}

bool cdt_points(Cdt *c, const double (*xy)[2], size_t n, uint32_t *ids)
{
    if (n > 0x7fffffff)
        c->failed = true;
    uint64_t *k = n > 32 && !c->failed ? rt_alloc(n * 2 * sizeof(uint64_t)) : NULL, *order = NULL;
    if (k) {
        // A few picked by chance, then twice as many, and so on, each lot along a curve: each point is then near the
        // one before it, and none has to flip more than a few sides whatever the outline's shape
        uint32_t r = 1;
        for (size_t i = 0; i < n; i++) {
            r = r * 1664525u + 1013904223u;
            uint32_t lot = 0;
            while (lot < 6 && (r >> (30 - lot) & 1))
                lot++;
            int32_t x = on_grid((xy[i][0] - c->x0) * c->scale), y = on_grid((xy[i][1] - c->y0) * c->scale);
            uint32_t d = along_curve((uint32_t)(x + (int32_t)(2 * HALF)) >> 14, (uint32_t)(y + (int32_t)(2 * HALF)) >> 14);
            k[i] = (uint64_t)(6 - lot) << 58 | (uint64_t)(d & 0x3ffffff) << 32 | i;
        }
        order = sort_keys(k, k + n, n);
    }
    for (size_t i = 0; i < n && !c->failed; i++) {
        size_t j = order ? (size_t)(order[i] & 0xffffffff) : i;
        ids[j] = cdt_point(c, xy[j][0], xy[j][1]);
        if (ids[j] == CDT_NONE) // (not a number: whoever asked counts on every one of them being there)
            c->failed = true;
    }
    rt_free(k);
    return !c->failed;
}

static bool push_job(Cdt *c, size_t *n, uint32_t a, uint32_t b, int w)
{
    if (a == b)
        return true;
    if (!room(c, (void **)&c->jobs, &c->cjobs, *n + 1, sizeof(c->jobs[0])))
        return false;
    CdtJob j = { a, b, w };
    c->jobs[(*n)++] = j;
    return true;
}

static void mark(Cdt *c, uint32_t t, int i, int w)
{
    CdtTri *T = &c->t[t];
    uint32_t a = T->v[i], u = T->n[i];
    set_side(T, i, u, T->w[i] + w, true);
    if (u != CDT_NONE) {
        CdtTri *U = &c->t[u];
        int j = (side_from(U, a) + 2) % 3;
        set_side(U, j, t, U->w[j] - w, true);
    }
}

static void nearest(const Cdt *c, uint32_t v, int32_t x, int32_t y, uint32_t *best, int64_t *dist)
{
    int64_t dx = (int64_t)c->p[v].x - x, dy = (int64_t)c->p[v].y - y;
    if (dx * dx + dy * dy < *dist) {
        *best = v;
        *dist = dx * dx + dy * dy;
    }
}

// Where the segments ab and uv cross, as a new point, or the one that's there already: one a step or two away will do,
// as three lines meant to cross at one place would otherwise cross each other again and again beside it
static uint32_t cross_point(Cdt *c, uint32_t a, uint32_t b, uint32_t u, uint32_t v)
{
    double s = (double)turn(c, a, b, u), e = (double)turn(c, a, b, v), f = s / (s - e); // (they're on opposite sides)
    const CdtPoint *U = &c->p[u], *V = &c->p[v];
    double fx = U->x + ((double)V->x - U->x) * f, fy = U->y + ((double)V->y - U->y) * f;
    double ax = c->at[u][0] + (c->at[v][0] - c->at[u][0]) * f, ay = c->at[u][1] + (c->at[v][1] - c->at[u][1]) * f;
    int32_t x = (int32_t)(fx < 0 ? fx - 0.5 : fx + 0.5), y = (int32_t)(fy < 0 ? fy - 0.5 : fy + 0.5);
    c->last = c->p[u].tri;
    uint32_t t = locate(c, x, y), best = CDT_NONE;
    if (c->failed)
        return CDT_NONE;
    int64_t dist = 10;
    nearest(c, u, x, y, &best, &dist), nearest(c, v, x, y, &best, &dist);
    nearest(c, a, x, y, &best, &dist), nearest(c, b, x, y, &best, &dist);
    for (int i = 0; i < 3; i++) {
        nearest(c, c->t[t].v[i], x, y, &best, &dist);
        if (c->t[t].n[i] != CDT_NONE)
            for (int j = 0; j < 3; j++)
                nearest(c, c->t[c->t[t].n[i]].v[j], x, y, &best, &dist);
    }
    return best != CDT_NONE ? best : insert_at(c, x, y, ax, ay);
}

bool cdt_edge(Cdt *c, uint32_t from, uint32_t to, int w)
{
    size_t njobs = 0;
    if (from == CDT_NONE || to == CDT_NONE || !push_job(c, &njobs, from, to, w))
        return false;
    c->limit += 20000;
    while (njobs && !c->failed) {
        CdtJob job = c->jobs[--njobs];
        uint32_t a = job.a, b = job.b, t;
        int i;
        if (++c->steps > c->limit) {
            c->failed = true;
            break;
        }
        if (find_side(c, a, b, &t, &i)) {
            mark(c, t, i, job.w);
            continue;
        }
        if (find_side(c, b, a, &t, &i)) { // (only where nothing lies on the other side)
            mark(c, t, i, -job.w);
            continue;
        }
        // The triangle at a that it leaves through, or the point beside a that it goes through
        uint32_t first = c->p[a].tri, p = 0, q = 0, through = CDT_NONE;
        bool found = false;
        t = first;
        for (size_t n = 0; n <= c->nt; n++) {
            c->steps++;
            i = side_from(&c->t[t], a);
            if (i < 0)
                break;
            p = c->t[t].v[(i + 1) % 3], q = c->t[t].v[(i + 2) % 3];
            int64_t op = turn(c, a, b, p), oq = turn(c, a, b, q);
            const CdtPoint *A = &c->p[a], *B = &c->p[b], *P = &c->p[p];
            if (op == 0 && (int64_t)(P->x - A->x) * (B->x - A->x) + (int64_t)(P->y - A->y) * (B->y - A->y) > 0) {
                through = p;
                break;
            }
            if (op < 0 && oq > 0) {
                found = true;
                break;
            }
            t = c->t[t].n[(i + 2) % 3];
            if (t == first || t == CDT_NONE)
                break;
        }
        if (through != CDT_NONE) {
            push_job(c, &njobs, through, b, job.w);
            push_job(c, &njobs, a, through, job.w);
            continue;
        }
        if (!found) {
            c->failed = true;
            break;
        }
        // The sides it crosses on its way (p right of it, q left), up to b or a point that lies on it
        size_t ncross = 0;
        uint32_t end = b;
        bool split = false;
        for (;;) {
            int s = side_from(&c->t[t], p);
            if (++c->steps > c->limit || s < 0) {
                c->failed = true;
                break;
            }
            if (c->t[t].fixed >> s & 1) { // other outline: both are cut where they cross
                int ow = c->t[t].w[s];
                uint32_t u = c->t[t].n[s];
                set_side(&c->t[t], s, u, 0, false);
                if (u != CDT_NONE) {
                    int j = side_from(&c->t[u], q);
                    set_side(&c->t[u], j, t, 0, false);
                }
                uint32_t x = cross_point(c, a, b, p, q);
                if (x != CDT_NONE) {
                    push_job(c, &njobs, x, b, job.w);
                    push_job(c, &njobs, a, x, job.w);
                    push_job(c, &njobs, p, x, ow);
                    push_job(c, &njobs, x, q, ow);
                }
                split = true;
                break;
            }
            if (!room(c, (void **)&c->cross, &c->ccross, ncross + 1, sizeof(c->cross[0])))
                break;
            c->cross[ncross].a = p, c->cross[ncross++].b = q;
            t = c->t[t].n[s];
            if (t == CDT_NONE) {
                c->failed = true;
                break;
            }
            uint32_t r = c->t[t].v[(side_from(&c->t[t], q) + 2) % 3];
            if (r == b)
                break;
            int64_t o = turn(c, a, b, r);
            if (o == 0) {
                end = r;
                break;
            }
            if (o > 0)
                q = r;
            else
                p = r;
        }
        if (split || c->failed)
            continue;
        if (end != b)
            push_job(c, &njobs, end, b, job.w);
        // Flip them away: each where its two triangles make a convex shape, the rest again later
        size_t nnew = 0, head = 0, tail = ncross, waited = 0;
        while (head != tail && !c->failed) {
            CdtSide s = c->cross[head++];
            if (++c->steps > c->limit) {
                c->failed = true;
                break;
            }
            if (!find_side(c, s.a, s.b, &t, &i)) {
                c->failed = true;
                break;
            }
            uint32_t u = c->t[t].n[i], l = c->t[t].v[(i + 2) % 3];
            int j = side_from(&c->t[u], s.b);
            uint32_t d = c->t[u].v[(j + 2) % 3];
            bool again = true;
            CdtSide next = s;
            if (turn(c, l, s.a, d) > 0 && turn(c, d, s.b, l) > 0) {
                flip(c, t, i);
                waited = 0;
                // (the new side is d to l)
                int64_t od = d == a || d == end ? 0 : turn(c, a, end, d), ol = l == a || l == end ? 0 : turn(c, a, end, l);
                if ((od < 0 && ol > 0) || (od > 0 && ol < 0)) {
                    next.a = d, next.b = l;
                } else {
                    again = false;
                    push(c, &nnew, d, l);
                }
            } else if (++waited > 2 * (tail - head) + 8) {
                c->failed = true; // (it can't be: some side can always be flipped)
                break;
            }
            if (again) {
                if (head > 4096 && head > (tail - head)) { // (the list's used part is let go of now and then)
                    memmove(c->cross, c->cross + head, (tail - head) * sizeof(c->cross[0]));
                    tail -= head, head = 0;
                }
                if (!room(c, (void **)&c->cross, &c->ccross, tail + 1, sizeof(c->cross[0])))
                    break;
                c->cross[tail++] = next;
            }
        }
        if (c->failed || !find_side(c, a, end, &t, &i)) {
            c->failed = true;
            break;
        }
        mark(c, t, i, job.w);
        legalize(c, nnew);
    }
    return !c->failed;
}

void cdt_classify(Cdt *c)
{
    if (c->failed || !room(c, (void **)&c->stack, &c->cstack, c->nt, sizeof(c->stack[0])))
        return;
    uint8_t *seen = rt_alloc(c->nt);
    if (!seen) {
        c->failed = true;
        return;
    }
    size_t n = 0;
    uint32_t first = c->p[0].tri; // (at a corner of the square round everything: outside)
    c->t[first].wind = 0;
    seen[first] = 1;
    c->stack[n++].a = first;
    while (n) {
        uint32_t t = c->stack[--n].a;
        for (int i = 0; i < 3; i++) {
            uint32_t u = c->t[t].n[i];
            if (u == CDT_NONE || seen[u])
                continue;
            seen[u] = 1;
            c->t[u].wind = c->t[t].wind - c->t[t].w[i]; // (t is on the left of its own sides)
            c->stack[n++].a = u;
        }
    }
    rt_free(seen);
}
