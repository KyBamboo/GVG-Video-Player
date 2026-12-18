// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// step_face.c - a STEP solid's trimmed faces into triangles.
//
// Each edge becomes a row of points once, and both faces beside it use the same ones, so the solid has no gaps. A
// face's outlines are laid out in its surface's own two coordinates (u, v). Where the surface goes round (a cylinder's
// u), an outline may go all the way round and not end where it began: two of those are joined by a cut into one that
// does, and one by itself is closed at the surface's end (a cone's tip, a sphere's pole, which are a whole side of the
// (u, v) plane). The outlines are then filled in that plane, with points in between wherever flat triangles would be
// too far off the surface.
#include "step.h"

#define MAX_FACE_POINTS 400000
#define MAX_PASS_POINTS 50000 // added to one in one go (real parts need 30,000; damage can ask for any number)

typedef struct FacePoint {
    double uv[2];
    V3 p;
} FacePoint;

typedef struct FaceLoop {
    size_t from, n;        // its points
    int wind[2];           // how many times it goes round in u and v
    double lo[2], hi[2];
    double area;           // in (u, v); below 0: clockwise
    bool done;             // (a winding one: joined already)
} FaceLoop;

typedef struct StepFaceWork {
    Cdt c;
    V3 *ring;              // the outline being read
    FacePoint *pts;
    FaceLoop *loops;       // as read, then from `nread` on as they're filled
    double (*xy)[2];
    uint32_t *ids, *vert, *edges;
    V3 *pos, *nor;
    uint8_t *have, *mark;
    int32_t *row;
    size_t nring, cring, npts, cpts, nloops, cloops, nread, cxy, cids, cvert, nedges, cedges, cpos, cnor, chave, cmark, crow;
    uint32_t serial;       // counts faces
    bool against;          // the outlines go round the other way to what the face's direction says
} StepFaceWork;

void step_face_free(Step *s)
{
    StepFaceWork *w = s->work;
    if (!w)
        return;
    cdt_free(&w->c);
    void *all[] = { w->ring, w->pts, w->loops, w->xy, w->ids, w->vert, w->edges, w->pos, w->nor, w->have, w->mark, w->row };
    for (size_t i = 0; i < ARRAY_COUNT(all); i++)
        rt_free(all[i]);
    rt_free(w);
    s->work = NULL;
}

bool step_mesh_room(Step *s, StepMesh *m, size_t nv, size_t nt, size_t nlines)
{
    return (model_room((void **)&m->v, &m->cv, m->nv + nv, sizeof(m->v[0]))
            && model_room((void **)&m->t, &m->ct, (m->nt + nt) * 3, sizeof(m->t[0]))
            && model_room((void **)&m->lines, &m->clines, (m->nlines + nlines) * 2, sizeof(m->lines[0])))
        || step_no_memory(s);
}

static double down(double v) // the whole number below
{
    double w = (double)(int64_t)RT_CLAMP(v, -1e15, 1e15);
    return v < w ? w - 1 : w;
}

static int up(double v)
{
    return (int)RT_CLAMP(-down(-v), -1e9, 1e9);
}

static double size_of(double v)
{
    return v < 0 ? -v : v;
}

// ---------------------------------------------------------------------------
// Edges

static bool same_point(V3 a, V3 b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

// EDGE_CURVE: two vertices, the curve, whether it goes along it
static bool make_edge(Step *s, uint32_t item, StepEdge *e)
{
    StepCursor a;
    uint32_t v[2], curve = STEP_NONE;
    V3 p[2];
    if (!step_value(s, item, 1, &a) || !step_ref(s, &a, &v[0]) || !step_ref(s, &a, &v[1]) || !step_point(s, v[0], &p[0])
        || !step_point(s, v[1], &p[1]))
        return false;
    step_ref(s, &a, &curve);
    bool along = step_yes(&a, true), ok = false;
    e->from = s->npoints;
    StepCurve c;
    if (curve != STEP_NONE && step_curve(s, curve, &c, 0)) {
        double t[2], away[2];
        bool whole = v[0] == v[1] || v3_dist(p[0], p[1]) <= s->size * 1e-12; // (a hair's breadth can be all there is to it)
        t[0] = step_curve_nearest(&c, p[0], &away[0]);
        t[1] = whole ? t[0] : step_curve_nearest(&c, p[1], &away[1]);
        along ^= c.backwards;
        bool off = away[0] > s->size * 0.02 || (!whole && away[1] > s->size * 0.02); // (its ends aren't on it)
        if (whole && !c.closed) {
            off |= c.endless || v3_dist(step_curve_point(&c, c.from, NULL), step_curve_point(&c, c.to, NULL)) > s->same * 100;
            t[0] = c.from, t[1] = c.to;
        }
        double lo = along ? t[0] : t[1], hi = along ? t[1] : t[0];
        if (c.closed) {
            double period = c.to - c.from;
            if (whole)
                hi = lo + period;
            for (int i = 0; i < 16 && hi <= lo; i++)
                hi += period;
        } else if (hi < lo) { // (the flag is wrong)
            double x = lo;
            lo = hi, hi = x;
            along = !along;
        }
        if (!off && hi > lo && c.kind == C_LINE && (s->flags[item] & STEP_FINE)) {
            enum { PIECES = 12 };
            ok = model_room((void **)&s->points, &s->cpoints, s->npoints + PIECES + 1, sizeof(V3)) || step_no_memory(s);
            for (int i = 0; ok && i <= PIECES; i++)
                s->points[s->npoints++] = step_curve_point(&c, lo + (hi - lo) * i / PIECES, NULL);
        } else if (!off && hi > lo) {
            ok = step_curve_points(s, &c, lo, hi);
        }
        step_curve_free(&c);
        if (ok && !along)
            for (size_t i = e->from, j = s->npoints - 1; i < j; i++, j--) {
                V3 x = s->points[i];
                s->points[i] = s->points[j], s->points[j] = x;
            }
    }
    if (!ok) { // no curve to go by: straight
        s->npoints = e->from;
        if (!model_room((void **)&s->points, &s->cpoints, s->npoints + 2, sizeof(V3)))
            return step_no_memory(s);
        s->npoints += 2;
    }
    e->n = s->npoints - e->from;
    s->points[e->from] = p[0]; // (exactly where the vertices are, so that edges meet)
    s->points[s->npoints - 1] = p[1];
    return !s->m->failed;
}

StepEdge *step_edge(Step *s, uint32_t item)
{
    if (item == STEP_NONE || s->items[item].type != S_EDGE_CURVE)
        return NULL;
    // (each solid's edges are let go of after it: one made for another doesn't count)
    if (!s->made[item] || s->made[item] > s->nedges || s->edges[s->made[item] - 1].item != item) {
        StepEdge e = { 0 };
        if (!model_room((void **)&s->edges, &s->cedges, s->nedges + 1, sizeof(e))) {
            step_no_memory(s);
            return NULL;
        }
        if (!make_edge(s, item, &e))
            e.n = 0;
        e.item = item;
        s->edges[s->nedges++] = e;
        s->made[item] = (uint32_t)s->nedges;
    }
    StepEdge *e = &s->edges[s->made[item] - 1];
    return e->n ? e : NULL;
}

// ---------------------------------------------------------------------------
// Outlines: first as points in space

static void ring_add(Step *s, V3 p)
{
    StepFaceWork *w = s->work;
    if (w->nring && same_point(w->ring[w->nring - 1], p))
        return;
    if (!model_room((void **)&w->ring, &w->cring, w->nring + 1, sizeof(V3))) {
        step_no_memory(s);
        return;
    }
    w->ring[w->nring++] = p;
}

static bool read_ring(Step *s, uint32_t loop, bool along)
{
    StepFaceWork *w = s->work;
    StepCursor c;
    w->nring = 0;
    if (loop == STEP_NONE || !step_value(s, loop, 1, &c))
        return false;
    int type = s->items[loop].type;
    if (type == S_VERTEX_LOOP || type == S_POLY_LOOP) {
        bool many = type == S_POLY_LOOP;
        if (many && !step_open(&c))
            return false;
        do {
            uint32_t v;
            V3 p;
            if (step_ref(s, &c, &v) && step_point(s, v, &p))
                ring_add(s, p);
        } while (many && step_more(&c));
    } else if (type == S_EDGE_LOOP) {
        if (!step_open(&c))
            return false;
        while (step_more(&c) && !s->m->failed) {
            uint32_t edge;
            if (!step_ref(s, &c, &edge) || edge == STEP_NONE)
                return false;
            bool forward = true;
            if (s->items[edge].type != S_EDGE_CURVE) { // ORIENTED_EDGE
                StepCursor o;
                if (!step_value(s, edge, 3, &o) || !step_ref(s, &o, &edge))
                    return false;
                forward = step_yes(&o, true);
            }
            StepEdge *e = step_edge(s, edge);
            if (!e)
                return false;
            const V3 *p = s->points + e->from;
            if (w->nring) { // (if only its other end meets what came before, the flag is wrong)
                V3 last = w->ring[w->nring - 1];
                if (v3_dist(last, p[forward ? 0 : e->n - 1]) > s->same * 10 && v3_dist(last, p[forward ? e->n - 1 : 0]) <= s->same * 10)
                    forward = !forward;
            }
            for (size_t i = 0; i < e->n; i++)
                ring_add(s, p[forward ? i : e->n - 1 - i]);
            // An edge met twice in one face is a seam: the surface's, not the solid's. The rest are drawn
            if (e->seen == w->serial) {
                e->seam = w->serial;
            } else {
                e->seen = w->serial;
                if (!model_room((void **)&w->edges, &w->cedges, w->nedges + 1, sizeof(uint32_t)))
                    return step_no_memory(s);
                w->edges[w->nedges++] = s->made[edge] - 1;
            }
        }
    } else {
        return false;
    }
    while (w->nring > 1 && same_point(w->ring[0], w->ring[w->nring - 1]))
        w->nring--;
    if (!along)
        for (size_t i = 0, j = w->nring; i + 1 < j; i++) {
            j--;
            V3 x = w->ring[i];
            w->ring[i] = w->ring[j], w->ring[j] = x;
        }
    return w->nring > 0 && !s->m->failed;
}

// ---------------------------------------------------------------------------
// Then in (u, v)

static void put(Step *s, double u, double v, V3 p)
{
    StepFaceWork *w = s->work;
    if (w->npts >= MAX_FACE_POINTS * 4 || !model_room((void **)&w->pts, &w->cpts, w->npts + 1, sizeof(w->pts[0]))) {
        step_no_memory(s);
        return;
    }
    FacePoint *q = &w->pts[w->npts++];
    q->uv[0] = u, q->uv[1] = v;
    q->p = p;
}

static const StepPole *pole_at(const Step *s, const StepSurface *f, V3 p)
{
    for (int i = 0; i < f->npoles; i++)
        if (v3_dist(f->poles[i].p, p) <= s->same * 4)
            return &f->poles[i];
    return NULL;
}

// uv less whole turns, nearest `by`
static void unwrap(const StepSurface *f, const double by[2], double uv[2])
{
    for (int k = 0; k < 2; k++)
        if (f->period[k] > 0)
            uv[k] -= down((uv[k] - by[k]) / f->period[k] + 0.5) * f->period[k];
}

static void locate(const Step *s, StepSurface *f, V3 p, const double *from, double uv[2])
{
    double away = step_surface_uv(f, p, from, uv);
    if (away > f->enough && away < s->size * 1e-3) // (the file's points are only this near its surfaces)
        f->enough = away * 1.5;
}

// Past a point that's a whole side of the plane: on to it, along it with the face on the left, and off again
static void pass_pole(Step *s, const StepSurface *f, const StepPole *pole, const double from[2], double to[2])
{
    int k = pole->held, o = 1 - k;
    double period = f->period[o];
    if (period > 0) {
        bool rising = (k == 1) != pole->high;
        double d = (to[o] - from[o]) / period;
        d -= down(d);          // 0..1
        if (d < 1e-6)
            d = 1;
        if (!rising)
            d = d > 1 - 1e-6 ? -1 : d - 1;
        to[o] = from[o] + d * period;
    }
    double a[2], b[2];
    a[k] = b[k] = pole->at;
    a[o] = from[o], b[o] = to[o];
    put(s, a[0], a[1], pole->p);
    put(s, b[0], b[1], pole->p);
}

// From a, already there, to b, whose uv comes out as that of the same turn
static void walk(Step *s, StepSurface *f, const FacePoint *a, FacePoint *b, int depth)
{
    unwrap(f, a->uv, b->uv);
    int far_off = -1;
    for (int k = 0; k < 2; k++)
        if (f->period[k] > 0 && size_of(b->uv[k] - a->uv[k]) > f->period[k] / 6)
            far_off = k;
    if (far_off >= 0 && depth < 12) { // (near a pole a short way is many degrees: which way round, the middle tells)
        FacePoint m;
        m.p = v3_lerp(a->p, b->p, 0.5);
        locate(s, f, m.p, NULL, m.uv);
        walk(s, f, a, &m, depth + 1);
        walk(s, f, &m, b, depth + 1);
        return;
    }
    if (far_off >= 0)
        for (int i = 0; i < f->npoles; i++)
            if (f->poles[i].held != far_off && v3_dist(f->poles[i].p, b->p) < s->size * 1e-2) {
                pass_pole(s, f, &f->poles[i], a->uv, b->uv);
                break;
            }
    put(s, b->uv[0], b->uv[1], b->p);
}

static void measure(StepFaceWork *w, FaceLoop *l)
{
    const FacePoint *p = w->pts + l->from;
    l->area = 0;
    for (int k = 0; k < 2; k++)
        l->lo[k] = 1e300, l->hi[k] = -1e300;
    for (size_t i = 0; i < l->n; i++) {
        const FacePoint *a = &p[i], *b = &p[i + 1 == l->n ? 0 : i + 1];
        l->area += ((a->uv[0] - p->uv[0]) * (b->uv[1] - p->uv[1]) - (b->uv[0] - p->uv[0]) * (a->uv[1] - p->uv[1])) / 2;
        for (int k = 0; k < 2; k++)
            l->lo[k] = RT_MIN(l->lo[k], a->uv[k]), l->hi[k] = RT_MAX(l->hi[k], a->uv[k]);
    }
}

static FaceLoop *new_loop(Step *s)
{
    StepFaceWork *w = s->work;
    if (!model_room((void **)&w->loops, &w->cloops, w->nloops + 1, sizeof(w->loops[0]))) {
        step_no_memory(s);
        return NULL;
    }
    FaceLoop *l = &w->loops[w->nloops++];
    memset(l, 0, sizeof(*l));
    l->from = w->npts;
    return l;
}

static void lay_out(Step *s, StepSurface *f)
{
    StepFaceWork *w = s->work;
    size_t n = w->nring, start = 0;
    while (start < n && pole_at(s, f, w->ring[start]))
        start++;
    if (start == n || n < 2) // (nothing but a pole, or a vertex by itself)
        return;
    FaceLoop *l = new_loop(s);
    if (!l)
        return;
    FacePoint first, a;
    first.p = w->ring[start];
    locate(s, f, first.p, NULL, first.uv);
    put(s, first.uv[0], first.uv[1], first.p);
    a = first;
    const StepPole *pole = NULL;
    for (size_t i = 1; i <= n && !s->m->failed; i++) {
        FacePoint b;
        b.p = w->ring[(start + i) % n];
        const StepPole *at = i < n ? pole_at(s, f, b.p) : NULL;
        if (at) {
            pole = at;
            continue;
        }
        if (i == n)
            b = first;
        else
            locate(s, f, b.p, a.uv, b.uv);
        if (pole) {
            unwrap(f, a.uv, b.uv);
            pass_pole(s, f, pole, a.uv, b.uv);
            put(s, b.uv[0], b.uv[1], b.p);
            pole = NULL;
        } else {
            walk(s, f, &a, &b, 0);
        }
        a = b;
    }
    if (s->m->failed)
        return;
    w->npts--; // (the first again)
    l->n = w->npts - l->from;
    for (int k = 0; k < 2; k++)
        if (f->period[k] > 0)
            l->wind[k] = (int)down((a.uv[k] - first.uv[k]) / f->period[k] + 0.5);
    if (l->n < 2) {
        w->npts = l->from;
        w->nloops--;
        return;
    }
    measure(w, l);
}

// ---------------------------------------------------------------------------
// How close together points have to be: so many to a unit of u and of v (0: any distance will do)

static void density(const Step *s, const StepSurface *f, const double lo[2], const double hi[2], double per[2])
{
    per[0] = per[1] = 0;
    switch (f->kind) {
    case F_PLANE:
        return;
    case F_CYLINDER:
        per[0] = 1 / step_turn(s, f->r);
        return;
    case F_CONE:
        per[0] = 1 / step_turn(s, RT_MAX(size_of(f->r + lo[1] * f->slope), size_of(f->r + hi[1] * f->slope)));
        return;
    case F_SPHERE:
        per[0] = per[1] = 1 / step_turn(s, f->r);
        return;
    case F_TORUS:
        per[0] = 1 / step_turn(s, f->big + f->r);
        per[1] = 1 / step_turn(s, f->r);
        return;
    default:
        break;
    }
    for (int k = 0; k < (f->kind == F_EXTRUSION ? 1 : 2); k++) { // from how far it bends along three lines each way
        enum { N = 16 };
        double range = hi[k] - lo[k], bend = 0, turn = 0;
        if (!(range > 0))
            continue;
        for (int line = 0; line < 3; line++) {
            V3 p[N + 1], n[N + 1];
            for (int i = 0; i <= N; i++) {
                double at[2];
                at[k] = lo[k] + range * i / N;
                at[1 - k] = lo[1 - k] + (hi[1 - k] - lo[1 - k]) * (1 + 2 * line) / 6;
                step_surface_point(f, at[0], at[1], &p[i], &n[i]);
                if (i)
                    turn = RT_MAX(turn, v3_dist(n[i], n[i - 1]));
                if (i > 1) {
                    double b = v3_dot(v3_sub(v3_add(p[i], p[i - 2]), v3_scale(p[i - 1], 2)), n[i - 1]);
                    bend = RT_MAX(bend, size_of(b));
                }
            }
        }
        double need = RT_MAX(N * rt_sqrt(bend / (8 * s->chord)), N * turn / 0.32);
        per[k] = need < 0.3 ? 0 : RT_MIN(need, 100) / range;
    }
}

// ---------------------------------------------------------------------------
// Outlines that go round, made into ones that don't

static void copy_point(Step *s, size_t i, const double shift[2])
{
    FacePoint p = s->work->pts[i]; // (the list may move)
    put(s, p.uv[0] + shift[0], p.uv[1] + shift[1], p.p);
}

static void surface_point(Step *s, const StepSurface *f, double u, double v)
{
    V3 p, n;
    step_surface_point(f, u, v, &p, &n);
    put(s, u, v, p);
}

// Whether the line from a to b crosses the loop, or the loop a turn over
static bool crosses(const StepFaceWork *w, const StepSurface *f, const FaceLoop *l, const double a[2], const double b[2])
{
    const FacePoint *p = w->pts + l->from;
    double d[2] = { b[0] - a[0], b[1] - a[1] };
    for (size_t i = 0; i < l->n; i++) {
        double q[2], r[2];
        bool last = i + 1 == l->n;
        for (int k = 0; k < 2; k++) {
            double period = f->period[k];
            q[k] = p[i].uv[k], r[k] = p[last ? 0 : i + 1].uv[k] + (last ? l->wind[k] * period : 0);
            if (period > 0) {
                double turns = down(((a[k] + b[k]) - (q[k] + r[k])) / 2 / period + 0.5) * period;
                q[k] += turns, r[k] += turns;
            }
        }
        double s0 = d[0] * (q[1] - a[1]) - d[1] * (q[0] - a[0]), s1 = d[0] * (r[1] - a[1]) - d[1] * (r[0] - a[0]);
        double e[2] = { r[0] - q[0], r[1] - q[1] };
        double t0 = e[0] * (a[1] - q[1]) - e[1] * (a[0] - q[0]), t1 = e[0] * (b[1] - q[1]) - e[1] * (b[0] - q[0]);
        if ((s0 < 0) != (s1 < 0) && (t0 < 0) != (t1 < 0) && s0 != 0 && s1 != 0 && t0 != 0 && t1 != 0)
            return true;
    }
    return false;
}

static bool cut_clear(const StepFaceWork *w, const StepSurface *f, const double a[2], const double b[2])
{
    for (size_t i = 0; i < w->nread; i++)
        if (crosses(w, f, &w->loops[i], a, b))
            return false;
    return true;
}

// A cut's points between its ends: from a to b, a turn back along k (out); then home again, at a's own turn
static void cut_points(Step *s, const StepSurface *f, const double a[2], const double b[2], const double per[2], int k,
                       double turn, bool there)
{
    int n = RT_CLAMP(up(RT_MAX(size_of(b[0] - a[0]) * per[0], size_of(b[1] - a[1]) * per[1])), 1, 500);
    for (int i = 1; i < n; i++) {
        double t = (double)(there ? i : n - i) / n, uv[2] = { a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t };
        V3 p, normal;
        step_surface_point(f, uv[0], uv[1], &p, &normal);
        uv[k] += there ? turn : 0;
        put(s, uv[0], uv[1], p);
    }
}

// One loop that goes round in k by itself: closed at the surface's end beyond it
static bool close_alone(Step *s, const StepSurface *f, size_t which, int k, const double per[2])
{
    StepFaceWork *w = s->work;
    FaceLoop a = w->loops[which];
    int o = 1 - k;
    double turn = a.wind[k] * f->period[k];
    if (a.wind[k] != 1 && a.wind[k] != -1)
        return false;
    bool high = (k == 0) == (a.wind[k] > 0); // (the face is on its left)
    const StepPole *pole = NULL;
    for (int round = 0; round < 2 && !pole; round++, high = !high) {
        for (int i = 0; i < f->npoles; i++)
            if (f->poles[i].held == o && f->poles[i].high == high)
                pole = &f->poles[i];
        if (pole || !f->endless[o])
            break;
    }
    if (!pole && (f->endless[o] || f->period[o] > 0))
        return false;
    double end = pole ? pole->at : high ? f->hi[o] : f->lo[o];
    size_t best = 0;
    for (size_t i = 0; i < a.n; i += a.n / 64 + 1) { // where the cut meets no hole
        const double *p = w->pts[a.from + i].uv;
        double q[2];
        q[k] = p[k], q[o] = end;
        if (cut_clear(w, f, p, q)) {
            best = i;
            break;
        }
    }
    FaceLoop *l = new_loop(s);
    if (!l)
        return false;
    double zero[2] = { 0, 0 }, over[2] = { 0, 0 };
    over[k] = turn;
    for (size_t i = 0; i <= a.n; i++)
        copy_point(s, a.from + (best + i) % a.n, best + i >= a.n ? over : zero);
    double p[2] = { w->pts[a.from + best].uv[0], w->pts[a.from + best].uv[1] }, q[2];
    q[k] = p[k], q[o] = end;
    cut_points(s, f, p, q, per, k, turn, true);
    int n = pole ? 1 : RT_CLAMP(up(size_of(turn) * per[k]), 8, 500);
    for (int i = 0; i <= n; i++) {
        double r[2];
        r[o] = end;
        r[k] = q[k] + turn * (n - i) / n;
        if (pole)
            put(s, r[0], r[1], pole->p);
        else if (i == 0) { // (the same place as the last)
            V3 at, normal;
            step_surface_point(f, q[0], q[1], &at, &normal);
            put(s, r[0], r[1], at);
        } else
            surface_point(s, f, r[0], r[1]);
    }
    cut_points(s, f, p, q, per, k, turn, false);
    l->n = w->npts - l->from;
    return !s->m->failed;
}

// Two that go round opposite ways, the face between them
static bool join_pair(Step *s, const StepSurface *f, size_t ia, size_t ib, int k, double beyond, const double per[2],
                      const double metric[2])
{
    StepFaceWork *w = s->work;
    FaceLoop a = w->loops[ia], b = w->loops[ib];
    int o = 1 - k;
    double period = f->period[k], least = 1e300, shift[2] = { 0, 0 };
    size_t bi = 0, bj = 0;
    double bm = 0;
    bool clear = false;
    for (size_t i = 0; i < a.n; i += a.n / 48 + 1) { // the shortest cut that meets nothing
        const double *p = w->pts[a.from + i].uv;
        size_t j = 0;
        double near_by = 1e300, turns = 0;
        for (size_t x = 0; x < b.n; x++) {
            const double *q = w->pts[b.from + x].uv;
            double m = down((p[k] - q[k]) / period + 0.5) * period;
            double dk = (q[k] + m - p[k]) * metric[k], d = (q[o] + beyond - p[o]) * metric[o];
            if (dk * dk + d * d < near_by)
                near_by = dk * dk + d * d, j = x, turns = m;
        }
        double q[2];
        q[k] = w->pts[b.from + j].uv[k] + turns, q[o] = w->pts[b.from + j].uv[o] + beyond;
        bool free_way = cut_clear(w, f, p, q);
        if ((free_way && !clear) || (free_way == clear && near_by < least))
            least = near_by, bi = i, bj = j, bm = turns, clear = free_way;
    }
    FaceLoop *l = new_loop(s);
    if (!l)
        return false;
    for (size_t i = 0; i <= a.n; i++) {
        shift[k] = bi + i >= a.n ? period : 0;
        copy_point(s, a.from + (bi + i) % a.n, shift);
    }
    double p[2] = { w->pts[a.from + bi].uv[0], w->pts[a.from + bi].uv[1] }, q[2];
    q[k] = w->pts[b.from + bj].uv[k] + bm, q[o] = w->pts[b.from + bj].uv[o] + beyond;
    cut_points(s, f, p, q, per, k, period, true);
    shift[o] = beyond;
    for (size_t i = 0; i <= b.n; i++) {
        shift[k] = bm + (bj + i >= b.n ? 0 : period);
        copy_point(s, b.from + (bj + i) % b.n, shift);
    }
    cut_points(s, f, p, q, per, k, period, false);
    l->n = w->npts - l->from;
    return !s->m->failed;
}

static void turn_round(StepFaceWork *w, FaceLoop *l)
{
    FacePoint *p = w->pts + l->from;
    for (size_t i = 0, j = l->n - 1; i < j; i++, j--) {
        FacePoint x = p[i];
        p[i] = p[j], p[j] = x;
    }
    l->wind[0] = -l->wind[0], l->wind[1] = -l->wind[1];
    l->area = -l->area;
}

// (a winding loop, turned round, has to go on from its new first point: its points' turns follow)
static void turn_winding(StepFaceWork *w, const StepSurface *f, FaceLoop *l)
{
    turn_round(w, l);
    for (size_t i = 1; i < l->n; i++)
        for (int k = 0; k < 2; k++)
            if (f->period[k] > 0) {
                FacePoint *p = w->pts + l->from;
                p[i].uv[k] -= down((p[i].uv[k] - p[i - 1].uv[k]) / f->period[k] + 0.5) * f->period[k];
            }
}

static double middle(const StepFaceWork *w, const FaceLoop *l, int k)
{
    double sum = 0;
    for (size_t i = 0; i < l->n; i++)
        sum += w->pts[l->from + i].uv[k];
    return sum / (double)l->n;
}

static bool join_winding(Step *s, const StepSurface *f, int k, const double per[2], const double metric[2])
{
    StepFaceWork *w = s->work;
    int o = 1 - k;
    double side = k == 0 ? 1 : -1; // (which way "left" of one going up k is)
    size_t count = 0, only[2] = { 0, 0 };
    for (size_t i = 0; i < w->nread; i++)
        if (w->loops[i].wind[k]) {
            if (w->loops[i].wind[o] || w->loops[i].wind[k] > 1 || w->loops[i].wind[k] < -1)
                return false;
            if (count < 2)
                only[count] = i;
            count++;
        }
    if (count == 1)
        return close_alone(s, f, only[0], k, per);
    if (count == 2 && !(f->period[o] > 0)) { // the lower one has to go up k, the other down it
        FaceLoop *a = &w->loops[only[0]], *b = &w->loops[only[1]];
        bool a_low = (middle(w, a, o) - middle(w, b, o)) * side < 0;
        w->against = (a->wind[k] > 0) != a_low && (b->wind[k] > 0) == a_low;
        if ((a->wind[k] > 0) != a_low)
            turn_winding(w, f, a);
        if ((b->wind[k] > 0) == a_low)
            turn_winding(w, f, b);
    }
    bool any = false;
    for (size_t i = 0; i < w->nread; i++) {
        if (w->loops[i].wind[k] != 1)
            continue;
        double at = middle(w, &w->loops[i], o), least = 1e300, beyond = 0;
        size_t other = w->nread;
        for (size_t j = 0; j < w->nread; j++) {
            if (w->loops[j].wind[k] != -1 || w->loops[j].done)
                continue;
            double d = (middle(w, &w->loops[j], o) - at) * side, turns = 0;
            if (f->period[o] > 0) {
                turns = -down(d / f->period[o]) * f->period[o];
                d += turns;
            }
            if (d >= 0 && d < least)
                least = d, other = j, beyond = turns * side;
        }
        if (other == w->nread || !join_pair(s, f, i, other, k, beyond, per, metric))
            return false;
        w->loops[other].done = true;
        any = true;
    }
    return any;
}

// The whole surface
static bool whole_surface(Step *s, const StepSurface *f, const double per[2])
{
    StepFaceWork *w = s->work;
    double at[2];
    int n[2];
    for (int k = 0; k < 2; k++) {
        if (f->endless[k])
            return false;
        at[k] = f->lo[k];
        n[k] = RT_CLAMP(up((f->hi[k] - f->lo[k]) * per[k]), 1, 500);
        if (f->period[k] > 0)
            n[k] = RT_MAX(n[k], 3);
        for (size_t i = 0; f->period[k] > 0 && i < w->nread; i++) { // beginning where no hole is in the way
            bool ok = true;
            double a = w->loops[i].hi[k] + (f->hi[k] - f->lo[k]) * 1e-3;
            for (size_t j = 0; ok && j < w->nread; j++) {
                double lo = w->loops[j].lo[k], wide = w->loops[j].hi[k] - lo, d = (a - lo) / f->period[k];
                ok = (d - down(d)) * f->period[k] > wide;
            }
            if (ok) {
                at[k] = a;
                break;
            }
        }
    }
    FaceLoop *l = new_loop(s);
    if (!l)
        return false;
    for (int side = 0; side < 4; side++) { // the bottom, the right, the top, the left
        int k = side & 1, o = 1 - k;
        bool far_side = side == 1 || side == 2, back = side >= 2;
        for (int i = 0; i < n[k]; i++) {
            double range = f->hi[k] - f->lo[k], across = f->hi[o] - f->lo[o], uv[2], same[2];
            int step = back ? n[k] - i : i;
            uv[k] = at[k] + range * step / n[k];
            uv[o] = at[o] + (far_side ? across : 0);
            same[k] = f->period[k] > 0 && step == n[k] ? at[k] : uv[k];
            same[o] = f->period[o] > 0 ? at[o] : uv[o];
            V3 p, normal;
            step_surface_point(f, same[0], same[1], &p, &normal);
            for (int j = 0; j < f->npoles; j++)
                if (f->poles[j].held == o && f->poles[j].high == far_side && !(f->period[o] > 0))
                    p = f->poles[j].p;
                else if (f->poles[j].held == k && !(f->period[k] > 0) && step == (f->poles[j].high ? n[k] : 0))
                    p = f->poles[j].p;
            put(s, uv[0], uv[1], p);
        }
    }
    l->n = w->npts - l->from;
    measure(w, l);
    return !s->m->failed;
}

// Whether the faces beside this one go along the edges they share the other way, as they should: else it's the outline
// that's written wrong, not the face's direction
static bool outlines_agree(const Step *s)
{
    const StepFaceWork *w = s->work;
    int agree = 0, differ = 0;
    for (size_t i = 0; i < w->nedges; i++) {
        const StepEdge *e = &s->edges[w->edges[i]];
        if (e->seam == w->serial)
            continue;
        agree += s->uses[e->item] == 0;
        differ += s->uses[e->item] == 2 || s->uses[e->item] == -2;
    }
    return agree > differ;
}

// Whether a clockwise outline can mean all of the surface but what's in it. Not where the outline goes round the whole
// of it and back (along a seam), nor where that would be a ball far bigger than the solid
static bool all_but(const Step *s, const StepSurface *f, const FaceLoop *l)
{
    for (int k = 0; k < 2; k++)
        if (f->period[k] > 0 && l->hi[k] - l->lo[k] > f->period[k] * 0.999)
            return false;
    if (s->work->nedges && !outlines_agree(s))
        return false;
    for (int k = 0; k < 2; k++) {
        int ends = 0;
        for (int i = 0; i < f->npoles; i++)
            ends |= f->poles[i].held == k ? 1 << f->poles[i].high : 0;
        if (!(f->period[k] > 0) && ends != 3)
            return false;
    }
    return true;
}

// The loops as they're to be filled, from w->nread on: outer ones anticlockwise, holes the other way
static bool arrange(Step *s, const StepSurface *f, const double per[2], const double metric[2])
{
    StepFaceWork *w = s->work;
    w->nread = w->nloops;
    int round = -1;
    size_t outer = w->nread;
    double most = -1;
    for (size_t i = 0; i < w->nread; i++) {
        FaceLoop *l = &w->loops[i];
        if (l->wind[0] || l->wind[1]) {
            int k = l->wind[0] ? 0 : 1;
            if (round >= 0 && round != k)
                return false;
            round = k;
            continue;
        }
        double size = (l->hi[0] - l->lo[0]) * (l->hi[1] - l->lo[1]);
        if (size > most)
            most = size, outer = i;
    }
    if (round >= 0) {
        outer = w->nread;
        if (!join_winding(s, f, round, per, metric))
            return false;
    } else if (outer == w->nread) {
        return whole_surface(s, f, per);
    } else if (w->loops[outer].area < 0 && all_but(s, f, &w->loops[outer])) { // all but what's inside the loops
        outer = w->nread;
        if (!whole_surface(s, f, per))
            return false;
    } else {
        w->against = w->loops[outer].area < 0;
        if (w->against)
            turn_round(w, &w->loops[outer]);
        FaceLoop from = w->loops[outer], *l = new_loop(s);
        if (!l)
            return false;
        l->from = from.from, l->n = from.n;
    }
    size_t filled = w->nloops;
    for (size_t i = w->nread; i < filled; i++)
        measure(w, &w->loops[i]);
    for (size_t i = 0; i < w->nread; i++) {
        FaceLoop *l = &w->loops[i];
        if (i == outer || l->wind[0] || l->wind[1])
            continue;
        if (l->area > 0)
            turn_round(w, l);
        FaceLoop hole = *l;
        for (size_t j = w->nread; j < filled; j++) {
            int from[2] = { 0, 0 }, to[2] = { 0, 0 };
            for (int k = 0; k < 2; k++)
                if (f->period[k] > 0) { // every turn of it that comes over this one
                    double slack = f->period[k] * 1e-9;
                    from[k] = up((w->loops[j].lo[k] - hole.hi[k] + slack) / f->period[k]);
                    to[k] = -up(-(w->loops[j].hi[k] - hole.lo[k] - slack) / f->period[k]);
                }
            for (int a = from[0]; a <= to[0]; a++)
                for (int b = from[1]; b <= to[1]; b++) {
                    double shift[2] = { a * f->period[0], b * f->period[1] };
                    FaceLoop *h = new_loop(s);
                    if (!h)
                        return false;
                    for (size_t x = 0; x < hole.n; x++)
                        copy_point(s, hole.from + x, shift);
                    h = &w->loops[w->nloops - 1];
                    h->n = hole.n;
                    if (s->m->failed)
                        return false;
                    measure(w, h);
                }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Filling

typedef struct Plane { // (u, v) to the triangulator's x, y and back
    double org[2], by[2];
} Plane;

static bool add_xy(Step *s, size_t *n, const Plane *q, double u, double v)
{
    StepFaceWork *w = s->work;
    if (!model_room((void **)&w->xy, &w->cxy, *n + 1, sizeof(w->xy[0])))
        return step_no_memory(s);
    w->xy[*n][0] = (u - q->org[0]) * q->by[0];
    w->xy[*n][1] = (v - q->org[1]) * q->by[1];
    ++*n;
    return true;
}

// Points inside, in rows and columns `per` unit, where they're not right beside an outline
static bool add_grid(Step *s, const Plane *q, const double lo[2], const double hi[2], const double per[2], size_t *count)
{
    StepFaceWork *w = s->work;
    double nu = (hi[0] - lo[0]) * per[0], nv = (hi[1] - lo[1]) * per[1];
    if (nu * nv > 40000) {
        double less = rt_sqrt(40000 / (nu * nv));
        nu *= less, nv *= less;
    }
    int n = RT_CLAMP(up(nu), 1, 4000), m = RT_CLAMP(up(nv), 1, 4000);
    if (n < 2 || m < 2)
        return true;
    double du = (hi[0] - lo[0]) / n, dv = (hi[1] - lo[1]) / m;
    size_t cells = (size_t)(n + 1) * (m + 1);
    if (!model_room((void **)&w->mark, &w->cmark, cells, 1) || !model_room((void **)&w->row, &w->crow, cells, sizeof(int32_t)))
        return step_no_memory(s);
    memset(w->mark, 0, cells);
    memset(w->row, 0, cells * sizeof(int32_t));
    for (size_t i = w->nread; i < w->nloops; i++) {
        const FaceLoop *l = &w->loops[i];
        for (size_t j = 0; j < l->n; j++) {
            const double *a = w->pts[l->from + j].uv, *b = w->pts[l->from + (j + 1 == l->n ? 0 : j + 1)].uv;
            double x0 = (a[0] - lo[0]) / du, y0 = (a[1] - lo[1]) / dv, x1 = (b[0] - lo[0]) / du, y1 = (b[1] - lo[1]) / dv;
            int parts = RT_CLAMP(up(2 * RT_MAX(size_of(x1 - x0), size_of(y1 - y0))), 1, 20000);
            for (int k = 0; k <= parts; k++) {
                int x = (int)RT_CLAMP(down(x0 + (x1 - x0) * k / parts + 0.5), -1, n + 1);
                int y = (int)RT_CLAMP(down(y0 + (y1 - y0) * k / parts + 0.5), -1, m + 1);
                if (x >= 0 && x <= n && y >= 0 && y <= m)
                    w->mark[(size_t)y * (n + 1) + x] = 1;
            }
            // Rows it crosses: everything to its left is inside once more, or once less
            int from = RT_CLAMP(up(RT_MIN(y0, y1)), 0, m + 1), to = RT_CLAMP(up(RT_MAX(y0, y1)), 0, m + 1);
            for (int y = from; y < to; y++) {
                int x = RT_CLAMP(up(x0 + (x1 - x0) * (y - y0) / (y1 - y0)), 0, n + 1); // (columns below x)
                if (x > 0)
                    w->row[(size_t)y * (n + 1) + x - 1] += y1 > y0 ? 1 : -1;
            }
        }
    }
    for (int y = 1; y < m; y++) {
        int inside = 0;
        for (int x = n; x > 0; x--) {
            inside += w->row[(size_t)y * (n + 1) + x];
            if (x < n && inside > 0 && !w->mark[(size_t)y * (n + 1) + x]
                && !add_xy(s, count, q, lo[0] + x * du, lo[1] + y * dv))
                return false;
        }
    }
    return true;
}

// Every point's place and normal
static bool point_rooms(Step *s)
{
    StepFaceWork *w = s->work;
    size_t n = w->c.np;
    return (model_room((void **)&w->pos, &w->cpos, n, sizeof(V3)) && model_room((void **)&w->nor, &w->cnor, n, sizeof(V3))
            && model_room((void **)&w->have, &w->chave, n, 1)) || step_no_memory(s);
}

static void work_out(Step *s, const StepSurface *f, const Plane *q)
{
    StepFaceWork *w = s->work;
    for (size_t i = CDT_OUTER; i < w->c.np; i++) {
        if (w->have[i] == 2)
            continue;
        V3 p;
        step_surface_point(f, w->c.at[i][0] / q->by[0] + q->org[0], w->c.at[i][1] / q->by[1] + q->org[1], &p, &w->nor[i]);
        if (!w->have[i])
            w->pos[i] = p;
        w->have[i] = 2;
    }
}

// Which of u and v says nothing about a point, as it's on a side that's all one point; -1: neither
static int free_side(const StepSurface *f, V3 p)
{
    for (int i = 0; i < f->npoles; i++)
        if (same_point(f->poles[i].p, p))
            return 1 - f->poles[i].held;
    return -1;
}

// More points where sides lie too far off the surface; whether there were any
static bool refine(Step *s, const StepSurface *f, const Plane *q)
{
    StepFaceWork *w = s->work;
    Cdt *c = &w->c;
    size_t n = 0;
    for (size_t t = 0; t < c->nt; t++) {
        const CdtTri *a = &c->t[t];
        if (a->wind <= 0 || a->v[0] < CDT_OUTER || a->v[1] < CDT_OUTER || a->v[2] < CDT_OUTER)
            continue;
        for (int i = 0; i < 3; i++) {
            if ((a->fixed >> i & 1) || a->n[i] < t)
                continue;
            uint32_t p0 = a->v[i], p1 = a->v[(i + 1) % 3];
            double at[2];
            int f0 = free_side(f, w->pos[p0]), f1 = free_side(f, w->pos[p1]);
            if (f0 >= 0 && f1 >= 0)
                continue;
            for (int k = 0; k < 2; k++)
                at[k] = f0 == k ? c->at[p1][k] : f1 == k ? c->at[p0][k] : (c->at[p0][k] + c->at[p1][k]) / 2;
            V3 p, normal, middle = v3_lerp(w->pos[p0], w->pos[p1], 0.5);
            step_surface_point(f, at[0] / q->by[0] + q->org[0], at[1] / q->by[1] + q->org[1], &p, &normal);
            V3 d = v3_sub(p, middle);
            double off = size_of(v3_dot(d, normal)), bend = v3_dot(w->nor[p0], w->nor[p1]);
            if (off > s->chord * 1.6 || (off > s->chord * 0.1 && bend < 0.86)
                || (v3_len(d) > s->chord && v3_len(d) > v3_dist(w->pos[p0], w->pos[p1]) * 0.25)) {
                if (!model_room((void **)&w->xy, &w->cxy, n + 1, sizeof(w->xy[0])))
                    return step_no_memory(s);
                w->xy[n][0] = at[0], w->xy[n++][1] = at[1];
            }
        }
    }
    if (!n || n > MAX_PASS_POINTS || c->np + n > MAX_FACE_POINTS)
        return false;
    for (size_t i = 0; i < n && !c->failed; i++)
        cdt_point(c, w->xy[i][0], w->xy[i][1]);
    return !c->failed;
}

static bool fill(Step *s, const StepSurface *f, StepMesh *mesh, const double per[2], const double metric[2], bool same, bool turned,
                 uint32_t rgba)
{
    StepFaceWork *w = s->work;
    double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
    size_t total = 0;
    for (size_t i = w->nread; i < w->nloops; i++) {
        for (int k = 0; k < 2; k++)
            lo[k] = RT_MIN(lo[k], w->loops[i].lo[k]), hi[k] = RT_MAX(hi[k], w->loops[i].hi[k]);
        total += w->loops[i].n;
    }
    if (!(hi[0] > lo[0]) || !(hi[1] > lo[1]) || total > MAX_FACE_POINTS)
        return false;
    Plane q = { { lo[0], lo[1] }, { metric[0], metric[1] } };
    double wide = (hi[0] - lo[0]) * q.by[0], high = (hi[1] - lo[1]) * q.by[1];
    if (!(wide > 0 && wide < 1e30) || !(high > 0 && high < 1e30)) // (a surface whose u or v hardly changes at all)
        return false;
    Cdt *c = &w->c;
    if (!cdt_start(c, 0, 0, wide, high))
        return false;

    // The outlines' points; a pole's side gets as many as the rest of the surface needs
    size_t n = 0;
    for (size_t i = w->nread; i < w->nloops; i++) {
        FaceLoop l = w->loops[i];
        size_t from = w->npts;
        for (size_t j = 0; j < l.n; j++) {
            FacePoint a = w->pts[l.from + j], b = w->pts[l.from + (j + 1 == l.n ? 0 : j + 1)];
            put(s, a.uv[0], a.uv[1], a.p);
            if (!same_point(a.p, b.p))
                continue;
            int more = RT_CLAMP(up(RT_MAX(size_of(b.uv[0] - a.uv[0]) * per[0], size_of(b.uv[1] - a.uv[1]) * per[1])), 1, 500);
            for (int k = 1; k < more; k++)
                put(s, a.uv[0] + (b.uv[0] - a.uv[0]) * k / more, a.uv[1] + (b.uv[1] - a.uv[1]) * k / more, a.p);
        }
        if (s->m->failed)
            return false;
        w->loops[i].from = from;
        w->loops[i].n = w->npts - from;
        for (size_t j = from; j < w->npts; j++)
            if (!add_xy(s, &n, &q, w->pts[j].uv[0], w->pts[j].uv[1]))
                return false;
    }
    if (per[0] > 0 && per[1] > 0 && !add_grid(s, &q, lo, hi, per, &n))
        return false;
    if (!model_room((void **)&w->ids, &w->cids, n, sizeof(uint32_t)))
        return step_no_memory(s);
    if (!cdt_points(c, (const double (*)[2])w->xy, n, w->ids))
        return false;
    if (w->chave)
        memset(w->have, 0, w->chave);
    size_t k = 0;
    for (size_t i = w->nread; i < w->nloops; i++) {
        const FaceLoop *l = &w->loops[i];
        for (size_t j = 0; j < l->n && !c->failed; j++)
            cdt_edge(c, w->ids[k + j], w->ids[k + (j + 1 == l->n ? 0 : j + 1)], 1);
        k += l->n;
    }
    cdt_classify(c);
    if (c->failed || !point_rooms(s))
        return false;
    k = 0;
    for (size_t i = w->nread; i < w->nloops; i++)
        for (size_t j = 0; j < w->loops[i].n; j++, k++)
            if (!w->have[w->ids[k]]) {
                w->have[w->ids[k]] = 1; // (where the edge has it, rather than the surface)
                w->pos[w->ids[k]] = w->pts[w->loops[i].from + j].p;
            }
    work_out(s, f, &q);
    for (int pass = 0; f->kind != F_PLANE && pass < 9 && refine(s, f, &q); pass++) {
        if (!point_rooms(s))
            return false;
        work_out(s, f, &q);
        if (model_cancelled(s->m))
            return false;
    }
    if (c->failed)
        return false;

    // Into the mesh: anticlockwise in (u, v) is seen from the side the surface's own (u, v) normal points to
    bool reversed = (same == f->flipped) != turned, inward = same == turned;
    if (!model_room((void **)&w->vert, &w->cvert, c->np, sizeof(uint32_t)))
        return step_no_memory(s);
    memset(w->vert, 0, c->np * sizeof(uint32_t));
    if (!step_mesh_room(s, mesh, c->np, c->nt, 0))
        return false;
    bool any = false;
    for (size_t t = 0; t < c->nt; t++) {
        const CdtTri *a = &c->t[t];
        if (a->wind <= 0 || a->v[0] < CDT_OUTER || a->v[1] < CDT_OUTER || a->v[2] < CDT_OUTER)
            continue;
        V3 p[3] = { w->pos[a->v[0]], w->pos[a->v[1]], w->pos[a->v[2]] };
        if (same_point(p[0], p[1]) || same_point(p[1], p[2]) || same_point(p[2], p[0]))
            continue;
        uint32_t *out = mesh->t + mesh->nt * 3;
        for (int i = 0; i < 3; i++) {
            uint32_t v = a->v[reversed ? 2 - i : i];
            if (!w->vert[v]) {
                StepCorner corner = { w->pos[v], inward ? v3_scale(w->nor[v], -1) : w->nor[v], rgba };
                mesh->v[mesh->nv++] = corner;
                w->vert[v] = (uint32_t)mesh->nv;
            }
            out[i] = w->vert[v] - 1;
        }
        mesh->nt++;
        any = true;
    }
    return any;
}

// ---------------------------------------------------------------------------

// The plane a loop of points lies in, for faces without a surface
static bool plane_of_ring(StepFaceWork *w, StepSurface *f)
{
    V3 n = v3(0, 0, 0), o = w->ring[0];
    for (size_t i = 1; i + 1 < w->nring; i++)
        n = v3_add(n, v3_cross(v3_sub(w->ring[i], o), v3_sub(w->ring[i + 1], o)));
    if (!(v3_len(n) > 0))
        return false;
    memset(f, 0, sizeof(*f));
    f->kind = F_PLANE;
    f->at.o = o;
    f->at.z = v3_unit_or(n, v3(0, 0, 1));
    f->at.x = v3_any_normal(f->at.z);
    f->at.y = v3_cross(f->at.z, f->at.x);
    f->endless[0] = f->endless[1] = true;
    return true;
}

bool step_face(Step *s, StepMesh *mesh, uint32_t item, bool turned, uint32_t rgba, uint32_t solid)
{
    if (!s->work && !(s->work = rt_alloc(sizeof(*s->work))))
        return step_no_memory(s);
    StepFaceWork *w = s->work;
    for (int deep = 0; item != STEP_NONE && s->items[item].type == S_ORIENTED_FACE && deep < 8; deep++) {
        StepCursor c;
        if (!step_value(s, item, 2, &c) || !step_ref(s, &c, &item))
            return true;
        turned ^= !step_yes(&c, true);
    }
    StepCursor c, bounds;
    if (item == STEP_NONE || !step_value(s, item, 1, &bounds))
        return true;
    s->faces++;
    w->serial++;
    w->npts = w->nloops = w->nread = w->nedges = 0;
    w->against = false;
    if (s->color[item])
        rgba = s->color[item];
    c = bounds;
    step_skip(&c);
    StepSurface f;
    bool same = true, made = false;
    if (s->items[item].type == S_FACE) {
        uint32_t surface;
        if (!step_ref(s, &c, &surface) || !step_surface(s, surface, &f, 0)) {
            s->faces_bad++;
            return !s->m->failed;
        }
        same = step_yes(&c, true);
        made = true;
    }
    bool along = !made || same != f.flipped, ok = step_open(&bounds); // (along: the loops go anticlockwise in (u, v))
    while (ok && step_more(&bounds)) {
        uint32_t bound, loop;
        StepCursor b;
        if (!step_ref(s, &bounds, &bound) || bound == STEP_NONE || !step_value(s, bound, 1, &b) || !step_ref(s, &b, &loop))
            continue;
        bool forward = step_yes(&b, true);
        if (!read_ring(s, loop, forward == along)) {
            ok = !s->m->failed && w->nring == 0 && loop != STEP_NONE && s->items[loop].type == S_VERTEX_LOOP;
            continue;
        }
        if (!made) {
            made = plane_of_ring(w, &f);
            ok = made;
        }
        if (ok)
            lay_out(s, &f);
    }
    ok = ok && made && !s->m->failed;
    if (ok) {
        double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 }, per[2], scale[2], metric[2], least = 1e300;
        for (int k = 0; k < 2; k++) {
            for (size_t i = 0; i < w->nloops; i++)
                lo[k] = RT_MIN(lo[k], w->loops[i].lo[k]), hi[k] = RT_MAX(hi[k], w->loops[i].hi[k]);
            for (int i = 0; i < f.npoles; i++) // (a loop round a pole takes in all up to it)
                if (w->nloops == 1 && f.poles[i].held == k && w->loops[0].wind[1 - k])
                    lo[k] = RT_MIN(lo[k], f.poles[i].at), hi[k] = RT_MAX(hi[k], f.poles[i].at);
            if (!w->nloops || (f.period[k] > 0 && hi[k] - lo[k] > f.period[k] / 2))
                lo[k] = f.lo[k], hi[k] = f.hi[k];
        }
        density(s, &f, lo, hi, per);
        step_surface_scale(&f, (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, scale);
        for (int k = 0; k < 2; k++) {
            if (!(scale[k] > s->size * 1e-12))
                scale[k] = s->size / RT_MAX(hi[k] - lo[k], 1e-9);
            if (per[k] > 0)
                least = RT_MIN(least, scale[k] / per[k]); // (how long one step is)
        }
        // The plane is drawn together the way the surface is straight, so that triangles lie along it
        for (int k = 0; k < 2; k++)
            metric[k] = least < 1e299 ? RT_MAX(per[k], scale[k] / (8 * least)) : scale[k];
        ok = arrange(s, &f, per, metric) && fill(s, &f, mesh, per, metric, same != (w->against && outlines_agree(s)), turned, rgba);
    }
    if (made)
        step_surface_free(&f);
    if (!ok && w->nloops) { // (an outline with nothing inside, like a flattened sliver, isn't a fault)
        ok = true;
        for (size_t i = 0; i < w->nread; i++) {
            const FaceLoop *l = &w->loops[i];
            ok &= !l->wind[0] && !l->wind[1] && size_of(l->area) <= (l->hi[0] - l->lo[0]) * (l->hi[1] - l->lo[1]) * 1e-9;
        }
    }
    if (ok)
        s->faces_done++;
    else if (!s->m->failed && !model_cancelled(s->m))
        s->faces_bad++;
    for (size_t i = 0; i < w->nedges && !s->m->failed; i++) {
        StepEdge *e = &s->edges[w->edges[i]];
        if (e->drawn == solid + 1 || e->seam == w->serial)
            continue;
        e->drawn = solid + 1;
        if (!step_mesh_room(s, mesh, 0, 0, e->n))
            return false;
        for (size_t j = 0; j + 1 < e->n; j++) {
            mesh->lines[mesh->nlines * 2] = s->points[e->from + j];
            mesh->lines[mesh->nlines++ * 2 + 1] = s->points[e->from + j + 1];
        }
    }
    return !s->m->failed;
}
