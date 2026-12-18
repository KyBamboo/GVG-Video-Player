// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// step_geom.c - STEP's curves and surfaces (ISO 10303-42): where a parameter's point is, and which parameter a point
// has. Lines, conics, planes, cylinders, cones, spheres and tori are worked out directly; splines, and surfaces made by
// moving or turning a curve, are searched: a coarse look round first, then Newton's method from the nearest place.
#include "step.h"

#define TWO_PI (2 * RT_PI)
#define WIDE 1e9 // the range of something without ends

// ---------------------------------------------------------------------------
// Points and placements

static bool three(const Step *s, uint32_t item, const char *name, V3 *p)
{
    StepCursor c;
    double v[3] = { 0, 0, 0 };
    if (item == STEP_NONE || (name && !step_is(&s->items[item], name)) || !step_value(s, item, 1, &c) || !step_open(&c))
        return false;
    for (int i = 0; i < 3 && step_more(&c); i++)
        if (!step_real(&c, &v[i]))
            return false;
    *p = v3(v[0], v[1], v[2]);
    return v3_finite(*p);
}

bool step_point(const Step *s, uint32_t item, V3 *p)
{
    StepCursor c;
    if (item == STEP_NONE)
        return false;
    if (s->items[item].type == S_VERTEX && (!step_value(s, item, 1, &c) || !step_ref(s, &c, &item) || item == STEP_NONE))
        return false;
    return s->items[item].type == S_POINT && three(s, item, NULL, p);
}

static bool direction(const Step *s, uint32_t item, V3 *d)
{
    V3 v;
    if (!three(s, item, "DIRECTION", &v) || !(v3_len(v) > 1e-30))
        return false;
    *d = v3_unit_or(v, v3(0, 0, 1));
    return true;
}

// VECTOR: a direction and how long
static bool vector(const Step *s, uint32_t item, V3 *d)
{
    StepCursor c;
    uint32_t dir;
    double len;
    if (item == STEP_NONE || !step_value(s, item, 1, &c) || !step_ref(s, &c, &dir) || !direction(s, dir, d) || !step_real(&c, &len))
        return false;
    *d = v3_scale(*d, len);
    return v3_finite(*d) && len != 0;
}

bool step_placement(const Step *s, uint32_t item, Xform *m)
{
    StepCursor c;
    uint32_t at, axis = STEP_NONE, ref = STEP_NONE;
    *m = xform_identity();
    if (item == STEP_NONE || !step_value(s, item, 1, &c) || !step_ref(s, &c, &at) || !step_point(s, at, &m->o))
        return false;
    if (step_more(&c) && step_ref(s, &c, &axis))
        direction(s, axis, &m->z);
    V3 x = v3(1, 0, 0);
    bool given = step_more(&c) && step_ref(s, &c, &ref) && direction(s, ref, &x);
    V3 across = v3_mad(x, m->z, -v3_dot(x, m->z));
    if (!given || !(v3_len(across) > 1e-9)) // (none, or along the axis: x where that's possible, else z)
        across = m->z.x * m->z.x < 0.999999 ? v3_mad(v3(1, 0, 0), m->z, -m->z.x) : v3(0, 0, 1);
    m->x = v3_unit_or(across, v3(1, 0, 0));
    m->y = v3_cross(m->z, m->x);
    return true;
}

// ---------------------------------------------------------------------------
// Reading splines

static bool is_complex(const Step *s, uint32_t item)
{
    return s->items[item].name_len == 0;
}

// The values of one of a spline's kinds: its own part if it's complex, else the one list after its name
static bool spline_values(const Step *s, uint32_t item, const char *part, StepCursor *c)
{
    if (is_complex(s, item))
        return step_values(s, item, part, c);
    if (!step_values(s, item, NULL, c))
        return false;
    step_skip(c); // (its name)
    return true;
}

// A list of numbers, rt_alloc'd
static double *numbers(StepCursor *c, int *n)
{
    double *v = NULL;
    size_t cap = 0;
    *n = 0;
    if (!step_open(c))
        return NULL;
    while (step_more(c)) {
        if (*n >= 10000000 || !model_room((void **)&v, &cap, (size_t)*n + 1, sizeof(double))) {
            rt_free(v);
            return NULL;
        }
        if (!step_real(c, &v[*n]))
            v[*n] = 0;
        ++*n;
    }
    step_close(c);
    return v;
}

// A list of points, added to those in *p
static bool points(const Step *s, StepCursor *c, V3 **p, size_t *cap, int *n)
{
    if (!step_open(c))
        return false;
    while (step_more(c)) {
        uint32_t item;
        if (*n >= 10000000 || !step_ref(s, c, &item) || !model_room((void **)p, cap, (size_t)*n + 1, sizeof(V3))
            || !step_point(s, item, &(*p)[*n]))
            return false;
        ++*n;
    }
    step_close(c);
    return true;
}

// Knots as the file has them (how often each is there, and what it is) written out
static double *knots_of(StepCursor *times, StepCursor *values, int want)
{
    int nt, nv, n = 0;
    double *t = numbers(times, &nt), *v = numbers(values, &nv);
    double *k = t && v && nt == nv && want > 0 && want < 10000000 ? rt_alloc((size_t)want * sizeof(double)) : NULL;
    for (int i = 0; k && i < nt; i++)
        for (int j = 0; j < (int)RT_CLAMP(t[i], 0, 1e6) && n <= want; j++, n++)
            if (n < want)
                k[n] = v[i];
    rt_free(t);
    rt_free(v);
    if (n != want) {
        rt_free(k);
        return NULL;
    }
    return k;
}

// Those the kinds without any have: 0 even, all the way; 1 even, but meeting the ends; 2 Bezier pieces
static double *knots_made(int n, int degree, int how)
{
    if (n < degree + 1 || degree < 1 || degree > NURBS_MAX_DEGREE)
        return NULL;
    double *k = nurbs_even_knots(n, degree);
    for (int i = 0; k && how != 1 && i < n + degree + 1; i++)
        k[i] = how ? RT_CLAMP((i - 1) / degree, 0, (n - 1) / degree) : i - degree;
    return k;
}

static bool load_spline(Step *s, uint32_t item, NurbsCurve *c)
{
    StepCursor a, b;
    int64_t degree;
    size_t cap = 0;
    int type = s->items[item].type;
    if (!spline_values(s, item, "B_SPLINE_CURVE", &a) || !step_int(&a, &degree) || degree < 1 || degree > NURBS_MAX_DEGREE
        || !points(s, &a, &c->p, &cap, &c->n))
        return false;
    c->degree = (int)degree;
    if (type == S_SPLINE_CURVE) {
        for (int i = 0; i < 3; i++)
            step_skip(&a); // (its shape, whether closed, whether it crosses itself)
        if (is_complex(s, item) && !step_values(s, item, "B_SPLINE_CURVE_WITH_KNOTS", &a))
            return false;
        b = a;
        step_skip(&b);
        c->knots = knots_of(&a, &b, c->n + c->degree + 1);
    } else {
        c->knots = knots_made(c->n, c->degree, type == S_EVEN_CURVE ? 0 : type == S_QUASI_CURVE ? 1 : 2);
    }
    if (is_complex(s, item) && step_values(s, item, "RATIONAL_B_SPLINE_CURVE", &a)) {
        int n;
        c->w = numbers(&a, &n);
        if (!c->w || n != c->n)
            return false;
    }
    return nurbs_curve_ok(c);
}

static bool load_spline_surface(Step *s, uint32_t item, NurbsSurface *f)
{
    StepCursor a, b;
    int64_t du, dv;
    size_t cap = 0;
    int type = s->items[item].type, n = 0;
    if (!spline_values(s, item, "B_SPLINE_SURFACE", &a) || !step_int(&a, &du) || !step_int(&a, &dv) || du < 1 || dv < 1
        || du > NURBS_MAX_DEGREE || dv > NURBS_MAX_DEGREE || !step_open(&a))
        return false;
    f->du = (int)du, f->dv = (int)dv;
    while (step_more(&a)) {
        int before = n;
        if (!points(s, &a, &f->p, &cap, &n))
            return false;
        if (!f->nu)
            f->nv = n;
        else if (n - before != f->nv)
            return false;
        f->nu++;
    }
    step_close(&a);
    if (type == S_SPLINE_SURFACE) {
        for (int i = 0; i < 4; i++)
            step_skip(&a);
        if (is_complex(s, item) && !step_values(s, item, "B_SPLINE_SURFACE_WITH_KNOTS", &a))
            return false;
        StepCursor at[4]; // how often each knot is there in u, in v, then the knots
        for (int i = 0; i < 4; i++) {
            at[i] = a;
            step_skip(&a);
        }
        f->ku = knots_of(&at[0], &at[2], f->nu + f->du + 1);
        f->kv = knots_of(&at[1], &at[3], f->nv + f->dv + 1);
    } else {
        int how = type == S_EVEN_SURFACE ? 0 : type == S_QUASI_SURFACE ? 1 : 2;
        f->ku = knots_made(f->nu, f->du, how);
        f->kv = knots_made(f->nv, f->dv, how);
    }
    if (is_complex(s, item) && step_values(s, item, "RATIONAL_B_SPLINE_SURFACE", &b)) {
        f->w = rt_alloc((size_t)n * sizeof(double));
        if (!f->w || !step_open(&b))
            return false;
        for (int i = 0; i < f->nu; i++) {
            int m;
            double *row = numbers(&b, &m);
            if (!row || m != f->nv) {
                rt_free(row);
                return false;
            }
            memcpy(f->w + (size_t)i * f->nv, row, (size_t)m * sizeof(double));
            rt_free(row);
        }
    }
    return nurbs_surface_ok(f);
}

// ---------------------------------------------------------------------------
// Curves

void step_curve_free(StepCurve *c)
{
    rt_free(c->n.knots);
    rt_free(c->n.p);
    rt_free(c->n.w);
    memset(c, 0, sizeof(*c));
}

static double hyperbolic(double t, double *sinh)
{
    t = RT_CLAMP(t, -300, 300);
    double e = rt_exp2(t * 1.4426950408889634), r = 1 / e; // (log2 of e)
    *sinh = (e - r) / 2;
    return (e + r) / 2;
}

V3 step_curve_point(const StepCurve *c, double t, V3 *d)
{
    V3 p = c->at.o, q = v3(0, 0, 0);
    switch (c->kind) {
    case C_LINE:
        p = v3_mad(p, c->at.x, t);
        q = c->at.x;
        break;
    case C_CIRCLE:
    case C_ELLIPSE: {
        double x = rt_cos(t), y = rt_sin(t);
        p = v3_mad(v3_mad(p, c->at.x, c->a * x), c->at.y, c->b * y);
        q = v3_mad(v3_scale(c->at.x, -c->a * y), c->at.y, c->b * x);
        break;
    }
    case C_PARABOLA:
        p = v3_mad(v3_mad(p, c->at.x, c->a * t * t), c->at.y, 2 * c->a * t);
        q = v3_mad(v3_scale(c->at.x, 2 * c->a * t), c->at.y, 2 * c->a);
        break;
    case C_HYPERBOLA: {
        double sh, ch = hyperbolic(t, &sh);
        p = v3_mad(v3_mad(p, c->at.x, c->a * ch), c->at.y, c->b * sh);
        q = v3_mad(v3_scale(c->at.x, c->a * sh), c->at.y, c->b * ch);
        break;
    }
    case C_SPLINE:
        if (c->closed && (t < c->from || t > c->to)) {
            double turns = (t - c->from) / (c->to - c->from), whole = (double)(int64_t)turns;
            t = c->from + (turns - whole + (turns < whole)) * (c->to - c->from);
        }
        return nurbs_curve_point(&c->n, t, d);
    case C_POINTS: {
        if (c->closed) {
            double turns = t / c->to, whole = (double)(int64_t)turns;
            if (t < 0 || t > c->to)
                t = (turns - whole + (turns < whole)) * c->to;
        }
        int i = (int)RT_CLAMP(t, 0, c->n.n - 2);
        p = v3_lerp(c->n.p[i], c->n.p[i + 1], RT_CLAMP(t - i, 0, 1));
        q = v3_sub(c->n.p[i + 1], c->n.p[i]);
        break;
    }
    }
    if (d)
        *d = q;
    return p;
}

// How near a curve's point is to p: as it is, or only across a direction, or only by distance from an axis and place
// along it (for surfaces made by moving the curve along the direction, or turning it round the axis)
typedef enum Nearness { PLAIN, ACROSS, ROUND } Nearness;

typedef struct Search {
    const StepCurve *c;
    Nearness how;
    V3 o, axis; // (a unit vector)
    V3 p;
    double rp, zp; // p's distance from the axis and place along it
} Search;

// What's left between the curve at t and p, and how that moves with t
static V3 gap(const Search *s, double t, V3 *moves)
{
    V3 d, q = step_curve_point(s->c, t, &d);
    if (s->how == ROUND) {
        V3 f = v3_sub(q, s->o);
        double z = v3_dot(f, s->axis);
        V3 out = v3_mad(f, s->axis, -z);
        double r = v3_len(out);
        *moves = v3(r > 0 ? v3_dot(out, d) / r : v3_len(d), v3_dot(d, s->axis), 0);
        return v3(r - s->rp, z - s->zp, 0);
    }
    V3 f = v3_sub(q, s->p);
    if (s->how == ACROSS) {
        f = v3_mad(f, s->axis, -v3_dot(f, s->axis));
        d = v3_mad(d, s->axis, -v3_dot(d, s->axis));
    }
    *moves = d;
    return f;
}

static double refine(const Search *s, double t, double lo, double hi, bool round, double *away)
{
    V3 d, f = gap(s, t, &d);
    double best = v3_len(f), range = hi - lo;
    for (int i = 0; i < 24; i++) {
        double g = v3_dot(d, d);
        if (!(g > 0))
            break;
        double step = RT_CLAMP(-v3_dot(f, d) / g, -range / 4, range / 4);
        bool better = false;
        for (int half = 0; half < 6 && !better; half++, step /= 2) {
            double n = t + step;
            if (!round)
                n = RT_CLAMP(n, lo, hi);
            V3 nd, nf = gap(s, n, &nd);
            double len = v3_len(nf);
            if (len < best) {
                better = n - t > range * 1e-14 || t - n > range * 1e-14;
                best = len, t = n, f = nf, d = nd;
            }
        }
        if (!better)
            break;
    }
    *away = best;
    return t;
}

// The nearest of a row of places looked at, each nearer than those beside it: they're where to look closer
enum { PLACES = 6 };
typedef struct Nearest {
    double far_off[PLACES];
    int at[PLACES], n;
} Nearest;

static void keep_nearest(Nearest *k, double far_off, int at)
{
    int i = k->n < PLACES ? k->n++ : PLACES;
    if (i == PLACES) {
        if (far_off >= k->far_off[--i])
            return;
    }
    for (; i > 0 && k->far_off[i - 1] > far_off; i--)
        k->far_off[i] = k->far_off[i - 1], k->at[i] = k->at[i - 1];
    k->far_off[i] = far_off, k->at[i] = at;
}

static double search(const Search *s, const double *near_t, double enough, double *away)
{
    const StepCurve *c = s->c;
    double lo = c->from, hi = c->to;
    if (near_t) {
        double t = refine(s, *near_t, lo, hi, c->closed || c->endless, away);
        if (*away <= enough)
            return t;
    }
    if (c->endless) {
        if (c->kind == C_LINE) {
            double len = v3_len(c->at.x), t = v3_dot(v3_sub(s->p, c->at.o), c->at.x) / (len * len);
            double w = (v3_dist(step_curve_point(c, t, NULL), s->p) + v3_dist(s->p, s->o) + len) * 2 / len;
            lo = t - w, hi = t + w;
        } else {
            lo = -8, hi = 8;
        }
    }
    int n = 24;
    if (c->kind == C_SPLINE) // (a coil's turns may be close together)
        n = RT_CLAMP((c->n.n - c->n.degree) * 4, 12, 6000);
    else if (c->kind == C_POINTS)
        n = RT_CLAMP(2 * c->n.n, 4, 4000);
    Nearest k = { .n = 0 };
    double before = 1e300, here = 1e300;
    for (int i = 0; i <= n + 1; i++) {
        V3 d;
        double next = i <= n ? v3_len(gap(s, lo + (hi - lo) * i / n, &d)) : 1e300;
        if (i && here <= before && here <= next)
            keep_nearest(&k, here, i - 1);
        before = here, here = next;
    }
    double best = lo;
    *away = 1e300;
    for (int i = 0; i < k.n && *away > enough; i++) {
        double a, t = refine(s, lo + (hi - lo) * k.at[i] / n, lo, hi, c->closed || c->endless, &a);
        if (a < *away)
            *away = a, best = t;
    }
    return best;
}

double step_curve_nearest(const StepCurve *c, V3 p, double *away)
{
    V3 f = v3_sub(p, c->at.o);
    double t = 0;
    switch (c->kind) {
    case C_LINE:
        t = v3_dot(f, c->at.x) / v3_dot(c->at.x, c->at.x);
        break;
    case C_CIRCLE:
        t = rt_atan2(v3_dot(f, c->at.y), v3_dot(f, c->at.x));
        break;
    case C_PARABOLA:
        t = v3_dot(f, c->at.y) / (2 * c->a);
        break;
    case C_HYPERBOLA: {
        double y = v3_dot(f, c->at.y) / c->b;
        t = rt_log2((y < 0 ? -y : y) + rt_sqrt(y * y + 1)) / 1.4426950408889634 * (y < 0 ? -1 : 1);
        break;
    }
    default: {
        Search s = { c, PLAIN, p, v3(0, 0, 1), p, 0, 0 };
        if (c->kind == C_ELLIPSE) {
            t = rt_atan2(v3_dot(f, c->at.y) / c->b, v3_dot(f, c->at.x) / c->a);
            return refine(&s, t, 0, TWO_PI, true, away);
        }
        return search(&s, NULL, v3_len(p) * 1e-12, away);
    }
    }
    *away = v3_dist(step_curve_point(c, t, NULL), p);
    return t;
}

static void set_range(StepCurve *c)
{
    if (c->kind == C_CIRCLE || c->kind == C_ELLIPSE) {
        c->from = 0, c->to = TWO_PI;
        c->closed = true;
    } else if (c->kind == C_SPLINE) {
        c->from = nurbs_start(c->n.knots, c->n.degree), c->to = nurbs_end(c->n.knots, c->n.n);
    } else if (c->kind == C_POINTS) {
        c->from = 0, c->to = c->n.n - 1;
    } else {
        c->from = -WIDE, c->to = WIDE;
        c->endless = true;
    }
    if (c->kind == C_SPLINE || c->kind == C_POINTS) {
        V3 a = step_curve_point(c, c->from, NULL), b = step_curve_point(c, c->to, NULL), mid = step_curve_point(c, (c->from + c->to) / 2, NULL);
        double gap = v3_dist(a, b);
        c->closed = gap <= 1e-6 * (v3_dist(a, mid) + v3_dist(b, mid));
    }
}

// The points s->points has from `from` on, taken over as a curve of straight pieces
static bool take_points(Step *s, size_t from, StepCurve *c)
{
    size_t n = s->npoints - from;
    c->kind = C_POINTS;
    c->n.p = n >= 2 && n < 10000000 ? rt_alloc(n * sizeof(V3)) : NULL;
    if (c->n.p)
        memcpy(c->n.p, s->points + from, n * sizeof(V3));
    c->n.n = (int)n;
    s->npoints = from;
    return c->n.p != NULL;
}

static bool load_trimmed(Step *s, uint32_t item, StepCurve *c, int depth)
{
    StepCursor a;
    uint32_t basis;
    double t[2];
    if (!step_value(s, item, 1, &a) || !step_ref(s, &a, &basis) || !step_curve(s, basis, c, depth + 1))
        return false;
    StepCursor master = a; // (which of a point and a parameter counts, where both are given)
    for (int i = 0; i < 3; i++)
        step_skip(&master);
    const char *w = "";
    size_t n = 0;
    step_name(&master, &w, &n);
    bool by_point = text_is(w, n, "CARTESIAN");
    for (int i = 0; i < 2; i++) {
        bool have = false;
        if (!step_open(&a))
            return false;
        while (step_more(&a)) {
            StepCursor before = a;
            uint32_t p;
            V3 at;
            double v, away;
            if (step_ref(s, &a, &p)) {
                if (step_point(s, p, &at) && (by_point || !have))
                    t[i] = step_curve_nearest(c, at, &away), have = true;
            } else {
                a = before;
                if (step_real(&a, &v) && (!by_point || !have)) {
                    t[i] = c->kind == C_CIRCLE || c->kind == C_ELLIPSE ? v * s->angle : v;
                    have = true;
                }
            }
        }
        step_close(&a);
        if (!have)
            return false;
    }
    bool along = step_yes(&a, true);
    double lo = along ? t[0] : t[1], hi = along ? t[1] : t[0], period = c->closed ? c->to - c->from : 0;
    if (period > 0) { // (the end comes within a turn after the start, however many turns the file has between them)
        double turns = (hi - lo) / period;
        if (!(turns > -1e6 && turns < 1e6) || !(lo > -1e6 * period && lo < 1e6 * period))
            return false;
        hi -= (double)(int64_t)turns * period;
        if (hi <= lo + period * 1e-9)
            hi += period;
    } else if (hi < lo) {
        double x = lo;
        lo = hi, hi = x;
    }
    if (!(hi - lo < WIDE) || !(hi > lo))
        return false;
    c->from = lo, c->to = hi;
    c->endless = false;
    c->closed = period > 0 && hi - lo > period * (1 - 1e-9);
    c->backwards ^= !along;
    return true;
}

bool step_curve(Step *s, uint32_t item, StepCurve *c, int depth)
{
    memset(c, 0, sizeof(*c));
    StepCursor a;
    uint32_t ref;
    if (item == STEP_NONE || depth > 8)
        return false;
    int type = s->items[item].type;
    bool ok = false;
    c->at = xform_identity();
    switch (type) {
    case S_LINE:
        c->kind = C_LINE;
        ok = step_value(s, item, 1, &a) && step_ref(s, &a, &ref) && step_point(s, ref, &c->at.o) && step_ref(s, &a, &ref)
          && vector(s, ref, &c->at.x);
        break;
    case S_CIRCLE:
    case S_ELLIPSE:
    case S_PARABOLA:
    case S_HYPERBOLA:
        c->kind = type == S_CIRCLE ? C_CIRCLE : type == S_ELLIPSE ? C_ELLIPSE : type == S_PARABOLA ? C_PARABOLA : C_HYPERBOLA;
        ok = step_value(s, item, 1, &a) && step_ref(s, &a, &ref) && step_placement(s, ref, &c->at) && step_real(&a, &c->a);
        c->b = c->a;
        if (ok && (type == S_ELLIPSE || type == S_HYPERBOLA))
            ok = step_real(&a, &c->b);
        ok &= c->a > 0 && c->b > 0 && c->a < 1e15 && c->b < 1e15;
        break;
    case S_SPLINE_CURVE:
    case S_EVEN_CURVE:
    case S_QUASI_CURVE:
    case S_BEZIER_CURVE:
        c->kind = C_SPLINE;
        ok = load_spline(s, item, &c->n);
        break;
    case S_POLYLINE: {
        size_t cap = 0;
        c->kind = C_POINTS;
        ok = step_value(s, item, 1, &a) && points(s, &a, &c->n.p, &cap, &c->n.n) && c->n.n >= 2;
        break;
    }
    case S_SURFACE_CURVE: // (the curve itself; the same on the surfaces follows)
        return step_value(s, item, 1, &a) && step_ref(s, &a, &ref) && step_curve(s, ref, c, depth + 1);
    case S_TRIMMED_CURVE:
        ok = load_trimmed(s, item, c, depth);
        if (!ok)
            step_curve_free(c);
        return ok;
    case S_COMPOSITE_CURVE: {
        size_t from = s->npoints;
        ok = step_curve_whole(s, item) && take_points(s, from, c);
        break;
    }
    case S_OFFSET_CURVE: { // sideways: across the curve and a direction given
        size_t from = s->npoints;
        StepCurve base;
        V3 up;
        double by;
        if (step_value(s, item, 1, &a) && step_ref(s, &a, &ref) && step_real(&a, &by) && step_curve(s, ref, &base, depth + 1)) {
            step_skip(&a);
            if (step_ref(s, &a, &ref) && direction(s, ref, &up) && !base.endless) {
                for (int i = 0; i <= 256; i++) {
                    V3 d, p = step_curve_point(&base, base.from + (base.to - base.from) * i / 256, &d);
                    p = v3_mad(p, v3_unit_or(v3_cross(up, d), v3(0, 0, 0)), by);
                    if (!model_room((void **)&s->points, &s->cpoints, s->npoints + 1, sizeof(V3)))
                        break;
                    s->points[s->npoints++] = p;
                }
                ok = take_points(s, from, c);
            }
            step_curve_free(&base);
        }
        break;
    }
    default:
        break;
    }
    if (!ok) {
        step_curve_free(c);
        return false;
    }
    set_range(c);
    return true;
}

static bool add_point(Step *s, V3 p)
{
    if (!model_room((void **)&s->points, &s->cpoints, s->npoints + 1, sizeof(V3)))
        return step_no_memory(s);
    s->points[s->npoints++] = p;
    return true;
}

typedef struct Place {
    double t;
    V3 p, d;
} Place;

static Place place_at(const StepCurve *c, double t)
{
    Place a;
    a.t = t;
    a.p = step_curve_point(c, t, &a.d);
    return a;
}

// Halves the piece from a to b until it's as good as straight; adds each part's end
static void halve(Step *s, const StepCurve *c, const Place *a, const Place *b, int depth)
{
    Place m = place_at(c, (a->t + b->t) / 2);
    V3 chord = v3_sub(b->p, a->p), f = v3_sub(m.p, a->p);
    double len = v3_len(chord);
    double off = len > 0 ? v3_len(v3_cross(chord, f)) / len : v3_len(f);
    double turn = v3_dot(v3_unit_or(a->d, v3(0, 0, 0)), v3_unit_or(b->d, v3(0, 0, 0)));
    if (depth < 12 && (off > s->chord || (turn < 0.94 && off > s->chord * 0.05))) {
        halve(s, c, a, &m, depth + 1);
        halve(s, c, &m, b, depth + 1);
    } else {
        add_point(s, b->p);
    }
}

double step_turn(const Step *s, double r)
{
    // (one of a few numbers of pieces, so that a thin ring's two circles have the same)
    static const uint8_t pieces[] = { 20, 24, 32, 40, 48, 64, 80, 96, 120, 144 };
    double most = r > 0 ? 2 * rt_acos(1 - RT_MIN(s->chord / r, 0.5)) : 1;
    size_t i = 0;
    while (i + 1 < ARRAY_COUNT(pieces) && TWO_PI / pieces[i] > most)
        i++;
    return TWO_PI / pieces[i];
}

bool step_curve_points(Step *s, const StepCurve *c, double from, double to)
{
    size_t before = s->npoints;
    Place a = place_at(c, from);
    add_point(s, a.p);
    if (c->kind == C_LINE) {
        add_point(s, step_curve_point(c, to, NULL));
    } else if (c->kind == C_CIRCLE || c->kind == C_ELLIPSE) {
        int n = RT_CLAMP((int)((to - from) / step_turn(s, RT_MAX(c->a, c->b)) + 0.9999), 1, 100000);
        for (int i = 1; i <= n; i++)
            add_point(s, step_curve_point(c, from + (to - from) * i / n, NULL));
    } else if (c->kind == C_POINTS) {
        for (double t = (double)(int64_t)from + 1; t < to && !s->m->failed; t++)
            add_point(s, step_curve_point(c, t, NULL));
        add_point(s, step_curve_point(c, to, NULL));
    } else { // a piece for each span between knots, at least eight in all
        int spans = c->kind == C_SPLINE ? c->n.n - c->n.degree : 1, least = c->kind == C_SPLINE && c->n.degree == 1 ? 1 : 2;
        double period = c->to - c->from;
        double t = from;
        for (int round = 0; round < (c->closed ? 3 : 1) && t < to; round++)
            for (int i = 0; i < spans && t < to && !s->m->failed; i++) {
                double end = c->kind == C_SPLINE ? c->n.knots[c->n.degree + i + 1] + round * period : to;
                end = RT_MIN(end, to);
                if (!(end > t))
                    continue;
                int parts = RT_MAX(least, (8 + spans - 1) / spans);
                double start = t;
                for (int k = 1; k <= parts; k++) {
                    Place b = place_at(c, k == parts ? end : start + (end - start) * k / parts);
                    halve(s, c, &a, &b, 0);
                    a = b;
                }
                t = end;
            }
        if (t < to)
            add_point(s, step_curve_point(c, to, NULL));
    }
    return !s->m->failed && s->npoints > before + 1;
}

bool step_curve_whole(Step *s, uint32_t item)
{
    static int deep; // (composites of composites; one thread loads)
    StepCursor a;
    if (item == STEP_NONE)
        return false;
    size_t start = s->npoints;
    if (s->items[item].type == S_COMPOSITE_CURVE) { // its pieces one after another, some the other way round
        if (deep >= 8 || !step_value(s, item, 1, &a) || !step_open(&a))
            return false;
        deep++;
        bool ok = true;
        while (ok && step_more(&a)) {
            uint32_t piece, curve;
            StepCursor b;
            size_t from = s->npoints;
            ok = step_ref(s, &a, &piece) && piece != STEP_NONE && step_values(s, piece, NULL, &b);
            if (!ok)
                break;
            step_skip(&b);
            bool along = step_yes(&b, true);
            ok = step_ref(s, &b, &curve) && step_curve_whole(s, curve);
            if (ok && !along)
                for (size_t i = from, j = s->npoints - 1; i < j; i++, j--) {
                    V3 x = s->points[i];
                    s->points[i] = s->points[j], s->points[j] = x;
                }
        }
        deep--;
        return ok && s->npoints > start;
    }
    StepCurve c;
    if (!step_curve(s, item, &c, 0))
        return false;
    bool ok = !c.endless && step_curve_points(s, &c, c.from, c.to);
    if (ok && c.backwards)
        for (size_t i = start, j = s->npoints - 1; i < j; i++, j--) {
            V3 x = s->points[i];
            s->points[i] = s->points[j], s->points[j] = x;
        }
    step_curve_free(&c);
    return ok;
}

// ---------------------------------------------------------------------------
// Surfaces

void step_surface_free(StepSurface *f)
{
    rt_free(f->n.ku);
    rt_free(f->n.kv);
    rt_free(f->n.p);
    rt_free(f->n.w);
    rt_free(f->grid);
    step_curve_free(&f->c);
    memset(f, 0, sizeof(*f));
}

static double wrapped(double v, double lo, double period)
{
    double turns = (v - lo) / period, whole = (double)(int64_t)turns;
    if (turns < whole)
        whole -= 1;
    return turns >= 0 && turns <= 1 ? v : lo + (turns - whole) * period;
}

static V3 turned(const Xform *at, V3 p, double cos_u, double sin_u) // round at.z, about the origin
{
    double z = v3_dot(p, at->z);
    V3 flat = v3_mad(p, at->z, -z), side = v3_cross(at->z, flat);
    return v3_mad(v3_mad(v3_scale(at->z, z), flat, cos_u), side, sin_u);
}

// The place, and how it moves with u and v
static V3 slopes(const StepSurface *f, double u, double v, V3 *su, V3 *sv)
{
    const Xform *m = &f->at;
    double cu = 1, sn = 0;
    if (f->kind != F_PLANE && f->kind != F_SPLINE && f->kind != F_EXTRUSION)
        cu = rt_cos(u), sn = rt_sin(u);
    V3 out = v3_mad(v3_scale(m->x, cu), m->y, sn), along = v3_mad(v3_scale(m->y, cu), m->x, -sn);
    switch (f->kind) {
    case F_PLANE:
        *su = m->x, *sv = m->y;
        return v3_mad(v3_mad(m->o, m->x, u), m->y, v);
    case F_CYLINDER:
        *su = v3_scale(along, f->r), *sv = m->z;
        return v3_mad(v3_mad(m->o, out, f->r), m->z, v);
    case F_CONE: {
        double r = f->r + v * f->slope;
        *su = v3_scale(along, r), *sv = v3_mad(m->z, out, f->slope);
        return v3_mad(v3_mad(m->o, out, r), m->z, v);
    }
    case F_SPHERE: {
        double cv = rt_cos(v), s = rt_sin(v);
        *su = v3_scale(along, f->r * cv), *sv = v3_mad(v3_scale(m->z, f->r * cv), out, -f->r * s);
        return v3_mad(v3_mad(m->o, out, f->r * cv), m->z, f->r * s);
    }
    case F_TORUS: {
        double cv = rt_cos(v), s = rt_sin(v), r = f->big + f->r * cv;
        *su = v3_scale(along, r), *sv = v3_mad(v3_scale(m->z, f->r * cv), out, -f->r * s);
        return v3_mad(v3_mad(m->o, out, r), m->z, f->r * s);
    }
    case F_SPLINE:
        if (f->period[0] > 0)
            u = wrapped(u, f->lo[0], f->period[0]);
        if (f->period[1] > 0)
            v = wrapped(v, f->lo[1], f->period[1]);
        return nurbs_surface_point(&f->n, u, v, su, sv);
    case F_EXTRUSION: {
        V3 p = step_curve_point(&f->c, u, su);
        *sv = m->z;
        return v3_mad(p, m->z, v);
    }
    default: { // F_REVOLUTION
        V3 d, p = turned(m, v3_sub(step_curve_point(&f->c, v, &d), m->o), cu, sn);
        *su = v3_cross(m->z, p);
        *sv = turned(m, d, cu, sn);
        return v3_add(m->o, p);
    }
    }
}

void step_surface_point(const StepSurface *f, double u, double v, V3 *p, V3 *n)
{
    V3 su, sv, normal;
    *p = slopes(f, u, v, &su, &sv);
    normal = v3_cross(su, sv);
    if (f->kind == F_SPHERE) {
        normal = v3_scale(v3_sub(*p, f->at.o), f->r < 0 ? -1 : 1);
    } else if (f->kind == F_CONE) { // (its apex has one too: that of the side it's come to by)
        V3 out = v3_mad(v3_scale(f->at.x, rt_cos(u)), f->at.y, rt_sin(u));
        normal = v3_scale(v3_mad(out, f->at.z, -f->slope), f->r + v * f->slope < 0 ? -1 : 1);
    } else if (f->kind != F_PLANE) {
        double size = v3_len(su) * v3_len(sv), least = f->enough * 0.1;
        bool point = (!f->endless[0] && v3_len(su) * (f->hi[0] - f->lo[0]) < least)
                  || (!f->endless[1] && v3_len(sv) * (f->hi[1] - f->lo[1]) < least);
        if (point || !(v3_len(normal) > size * 1e-9) || !(size > 0)) { // where a side comes to a point: that of just beside it
            for (int k = 0; k < 4; k++) {
                static const double by[4] = { 1e-5, 1e-4, 1e-3, 1e-2 };
                double w = f->endless[0] || f->period[0] > 0 ? u : u + ((f->lo[0] + f->hi[0]) / 2 - u) * by[k];
                double z = f->endless[1] || f->period[1] > 0 ? v : v + ((f->lo[1] + f->hi[1]) / 2 - v) * by[k];
                slopes(f, w, z, &su, &sv);
                normal = v3_cross(su, sv);
                if (v3_len(normal) > v3_len(su) * v3_len(sv) * 1e-6 && v3_len(normal) > 0)
                    break;
            }
        }
    }
    normal = v3_unit_or(normal, f->at.z);
    if (f->offset != 0)
        *p = v3_mad(*p, normal, f->offset);
    *n = f->flipped ? v3_scale(normal, -1) : normal;
}

void step_surface_scale(const StepSurface *f, double u, double v, double scale[2])
{
    V3 su, sv;
    slopes(f, u, v, &su, &sv);
    scale[0] = f->kind == F_SPHERE ? f->r : f->kind == F_TORUS ? f->big + f->r / 2 : v3_len(su);
    scale[1] = v3_len(sv);
}

// Newton's method in two directions at once, held to the surface's range
static double refine_uv(const StepSurface *f, V3 p, double uv[2])
{
    V3 d[2], q = slopes(f, uv[0], uv[1], &d[0], &d[1]), r = v3_sub(p, q);
    double best = v3_len(r);
    for (int i = 0; i < 30 && best > 0; i++) {
        double a = v3_dot(d[0], d[0]), b = v3_dot(d[0], d[1]), c = v3_dot(d[1], d[1]), g[2] = { v3_dot(r, d[0]), v3_dot(r, d[1]) };
        double det = a * c - b * b, step[2] = { 0, 0 };
        if (det > a * c * 1e-12)
            step[0] = (g[0] * c - g[1] * b) / det, step[1] = (g[1] * a - g[0] * b) / det;
        else if (a > 0 || c > 0)
            step[a < c] = g[a < c] / RT_MAX(a, c);
        for (int k = 0; k < 2; k++) { // (at an edge already, and on outwards: along the edge then)
            bool held = !(f->period[k] > 0) && !f->endless[k];
            if (held && ((uv[k] <= f->lo[k] && step[k] < 0) || (uv[k] >= f->hi[k] && step[k] > 0))) {
                double other = k ? a : c;
                step[k] = 0;
                step[1 - k] = other > 0 ? g[1 - k] / other : 0;
            }
        }
        bool better = false;
        for (int half = 0; half < 8 && !better; half++) {
            double n[2];
            for (int k = 0; k < 2; k++) {
                double range = f->hi[k] - f->lo[k];
                n[k] = uv[k] + RT_CLAMP(step[k], -range / 3, range / 3);
                if (!(f->period[k] > 0) && !f->endless[k])
                    n[k] = RT_CLAMP(n[k], f->lo[k], f->hi[k]);
            }
            V3 nd[2], nq = slopes(f, n[0], n[1], &nd[0], &nd[1]), nr = v3_sub(p, nq);
            double len = v3_len(nr);
            if (len < best) {
                better = best - len > best * 1e-9;
                best = len, r = nr, d[0] = nd[0], d[1] = nd[1], uv[0] = n[0], uv[1] = n[1];
                if (!better)
                    return best;
            }
            step[0] /= 2, step[1] /= 2;
        }
        if (!better)
            break;
    }
    return best;
}

static double near_uv_of(const StepSurface *f, V3 p, const double *from, double enough, double uv[2])
{
    V3 d = v3_sub(p, f->at.o);
    double x = v3_dot(d, f->at.x), y = v3_dot(d, f->at.y), z = v3_dot(d, f->at.z), away = 1e300;
    switch (f->kind) {
    case F_PLANE:
        uv[0] = x, uv[1] = y;
        return z < 0 ? -z : z;
    case F_CYLINDER:
        uv[0] = rt_atan2(y, x), uv[1] = z;
        break;
    case F_CONE:
        uv[0] = rt_atan2(y, x), uv[1] = z;
        if (f->r + z * f->slope < 0) // (past the apex: the other half, which is turned half round)
            uv[0] += RT_PI;
        break;
    case F_SPHERE: {
        double flat = rt_sqrt(x * x + y * y);
        uv[0] = rt_atan2(y, x), uv[1] = rt_atan2(z, flat);
        break;
    }
    case F_TORUS:
        uv[0] = rt_atan2(y, x), uv[1] = rt_atan2(z, rt_sqrt(x * x + y * y) - f->big);
        break;
    case F_EXTRUSION: {
        double len = v3_len(f->at.z);
        V3 axis = v3_scale(f->at.z, 1 / len);
        Search s = { &f->c, ACROSS, p, axis, p, 0, 0 };
        uv[0] = search(&s, from, enough, &away);
        uv[1] = v3_dot(v3_sub(p, step_curve_point(&f->c, uv[0], NULL)), axis) / len;
        return away;
    }
    case F_REVOLUTION: {
        V3 flat = v3_mad(d, f->at.z, -z);
        Search s = { &f->c, ROUND, f->at.o, f->at.z, p, v3_len(flat), z };
        uv[1] = search(&s, from ? from + 1 : NULL, enough, &away);
        V3 q = v3_sub(step_curve_point(&f->c, uv[1], NULL), f->at.o);
        uv[0] = rt_atan2(v3_dot(v3_cross(q, d), f->at.z), v3_dot(q, flat));
        return away;
    }
    case F_SPLINE: {
        double best[2] = { 0, 0 };
        if (from) {
            uv[0] = from[0], uv[1] = from[1];
            away = refine_uv(f, p, uv);
            if (away <= enough)
                return away;
            best[0] = uv[0], best[1] = uv[1];
        }
        Nearest k = { .n = 0 };
        for (int i = 0; i < f->gu; i++)
            for (int j = 0; j < f->gv; j++) {
                const V3 *q = &f->grid[i * f->gv + j];
                double g = v3_dist(*q, p);
                if ((i && v3_dist(q[-f->gv], p) < g) || (i + 1 < f->gu && v3_dist(q[f->gv], p) < g)
                    || (j && v3_dist(q[-1], p) < g) || (j + 1 < f->gv && v3_dist(q[1], p) < g))
                    continue;
                keep_nearest(&k, g, i * f->gv + j);
            }
        for (int i = 0; i < k.n && away > enough; i++) {
            double t[2] = { f->lo[0] + (f->hi[0] - f->lo[0]) * (k.at[i] / f->gv) / (f->gu - 1),
                            f->lo[1] + (f->hi[1] - f->lo[1]) * (k.at[i] % f->gv) / (f->gv - 1) };
            double a = refine_uv(f, p, t);
            if (a < away)
                away = a, best[0] = t[0], best[1] = t[1];
        }
        uv[0] = best[0], uv[1] = best[1];
        return away;
    }
    }
    V3 su, sv;
    return v3_dist(slopes(f, uv[0], uv[1], &su, &sv), p);
}

double step_surface_uv(const StepSurface *f, V3 p, const double *from, double uv[2])
{
    double enough = f->enough;
    if (f->offset == 0)
        return near_uv_of(f, p, from, enough, uv);
    V3 q = p, at, n; // off it: the place under p, found by going back along the normal until it stays put
    double away = 0;
    for (int i = 0; i < 12; i++) {
        near_uv_of(f, q, i ? uv : from, enough, uv);
        step_surface_point(f, uv[0], uv[1], &at, &n);
        away = v3_dist(at, p);
        if (away <= enough * 1e-3)
            break;
        q = v3_mad(p, n, f->flipped ? f->offset : -f->offset);
    }
    return away;
}

static void add_pole(StepSurface *f, int held, double at, bool high, V3 p)
{
    if (f->npoles < 4) {
        StepPole q = { held, at, high, p };
        f->poles[f->npoles++] = q;
    }
}

// What comes from the shape rather than the file: whether a spline closes on itself, sides that are one point
static bool finish_spline(const Step *s, StepSurface *f)
{
    f->lo[0] = nurbs_start(f->n.ku, f->n.du), f->hi[0] = nurbs_end(f->n.ku, f->n.nu);
    f->lo[1] = nurbs_start(f->n.kv, f->n.dv), f->hi[1] = nurbs_end(f->n.kv, f->n.nv);
    f->gu = f->n.du == 1 && f->n.nu == 2 ? 3 : RT_CLAMP((f->n.nu - f->n.du) * 3 + 1, 9, 1000);
    f->gv = f->n.dv == 1 && f->n.nv == 2 ? 3 : RT_CLAMP((f->n.nv - f->n.dv) * 3 + 1, 9, 1000);
    while (f->gu * f->gv > 4000) // (a coil's length is worth more than its width)
        *(f->gu > f->gv && f->gv <= 9 ? &f->gu : f->gv > 9 ? &f->gv : &f->gu) -= 1;
    f->grid = rt_alloc((size_t)f->gu * f->gv * sizeof(V3));
    if (!f->grid)
        return false;
    for (int i = 0; i < f->gu; i++)
        for (int j = 0; j < f->gv; j++)
            f->grid[i * f->gv + j] = nurbs_surface_point(&f->n, f->lo[0] + (f->hi[0] - f->lo[0]) * i / (f->gu - 1),
                                                         f->lo[1] + (f->hi[1] - f->lo[1]) * j / (f->gv - 1), NULL, NULL);
    for (int k = 0; k < 2; k++) {
        double apart = 0, wide[2] = { 0, 0 }, size = 0;
        int n = k ? f->gu : f->gv, far_side = k ? f->gv - 1 : (f->gu - 1) * f->gv, step = k ? f->gv : 1;
        for (int i = 0; i < n; i++) {
            apart = RT_MAX(apart, v3_dist(f->grid[i * step], f->grid[i * step + far_side]));
            wide[0] = RT_MAX(wide[0], v3_dist(f->grid[i * step], f->grid[0]));
            wide[1] = RT_MAX(wide[1], v3_dist(f->grid[i * step + far_side], f->grid[far_side]));
        }
        for (int i = 0; i < f->gu * f->gv; i++)
            size = RT_MAX(size, v3_dist(f->grid[i], f->grid[0]));
        double one = RT_MAX(size * 1e-6, s->same);
        for (int e = 0; e < 2; e++)
            if (wide[e] <= one)
                add_pole(f, k, e ? f->hi[k] : f->lo[k], e != 0, f->grid[e ? far_side : 0]);
        if (apart <= one && wide[0] > one)
            f->period[k] = f->hi[k] - f->lo[k];
    }
    return true;
}

static bool finish_revolution(const Step *s, StepSurface *f)
{
    f->period[0] = TWO_PI;
    f->hi[0] = TWO_PI;
    StepCurve *c = &f->c;
    if (c->kind == C_LINE) { // a cylinder, a cone or a plane, if the line and the axis lie in one
        V3 d = c->at.x, p = v3_sub(c->at.o, f->at.o), a = f->at.z;
        double len = v3_len(d), da = v3_dot(d, a), pa = v3_dot(p, a);
        V3 out = v3_mad(p, a, -pa), across = v3_mad(d, a, -da);
        V3 e = v3_len(out) > s->same ? out : across;
        if (v3_len(e) > 0) {
            e = v3_unit_or(e, v3(1, 0, 0));
            V3 skew = v3_cross(a, e);
            double off = v3_dot(p, skew), lean = v3_dot(d, skew);
            if (off < s->same && off > -s->same && lean < len * 1e-9 && lean > -len * 1e-9) {
                double de = v3_dot(d, e), x = v3_dot(p, e);
                f->at.x = e, f->at.y = skew;
                if (da < len * 1e-9 && da > -len * 1e-9) {
                    f->kind = F_PLANE;
                    f->at.o = v3_mad(f->at.o, a, pa);
                    f->flipped ^= de > 0; // (outwards: the normal is down the axis)
                    f->period[0] = 0;
                    f->lo[0] = f->lo[1] = -WIDE, f->hi[0] = f->hi[1] = WIDE;
                    f->endless[0] = f->endless[1] = true;
                } else {
                    f->slope = de / da;
                    f->r = x - f->slope * pa;
                    f->kind = f->slope < 1e-9 && f->slope > -1e-9 ? F_CYLINDER : F_CONE;
                    f->flipped ^= da < 0;
                    f->lo[1] = -WIDE, f->hi[1] = WIDE;
                    f->endless[1] = true;
                }
                return true;
            }
        }
    }
    f->lo[1] = c->from, f->hi[1] = c->to;
    f->endless[1] = c->endless;
    if (c->closed)
        f->period[1] = c->to - c->from;
    for (int e = 0; e < 2 && !c->closed && !c->endless; e++) { // an end on the axis
        V3 p = v3_sub(step_curve_point(c, e ? c->to : c->from, NULL), f->at.o);
        double z = v3_dot(p, f->at.z);
        if (v3_len(v3_mad(p, f->at.z, -z)) <= s->same)
            add_pole(f, 1, e ? c->to : c->from, e != 0, v3_mad(f->at.o, f->at.z, z));
    }
    return true;
}

static bool load_surface(Step *s, uint32_t item, StepSurface *f, int depth)
{
    StepCursor a;
    uint32_t ref;
    int type = s->items[item].type;
    f->at = xform_identity();
    if (type >= S_SPLINE_SURFACE && type <= S_BEZIER_SURFACE) {
        f->kind = F_SPLINE;
        return load_spline_surface(s, item, &f->n) && finish_spline(s, f);
    }
    if (!step_value(s, item, 1, &a) || !step_ref(s, &a, &ref))
        return false;
    for (int k = 0; k < 2; k++)
        f->lo[k] = -WIDE, f->hi[k] = WIDE, f->endless[k] = true;
    if (type >= S_PLANE && type <= S_TORUS) {
        if (!step_placement(s, ref, &f->at))
            return false;
        if (type == S_PLANE) {
            f->kind = F_PLANE;
            return true;
        }
        if (type == S_TORUS && !step_real(&a, &f->big))
            return false;
        if (!step_real(&a, &f->r) || !(f->r < 1e15) || !(f->big < 1e15) || !(f->big >= 0))
            return false;
        f->lo[0] = 0, f->hi[0] = f->period[0] = TWO_PI;
        f->endless[0] = false;
        if (type == S_CYLINDER) {
            f->kind = F_CYLINDER;
        } else if (type == S_CONE) {
            double angle;
            if (!step_real(&a, &angle))
                return false;
            angle *= s->angle;
            if (!(angle > -1.5707962 && angle < 1.5707962))
                return false;
            f->slope = rt_sin(angle) / rt_cos(angle);
            f->kind = angle < 1e-12 && angle > -1e-12 ? F_CYLINDER : F_CONE;
        } else {
            f->kind = type == S_SPHERE ? F_SPHERE : F_TORUS;
            f->endless[1] = false;
            f->lo[1] = type == S_SPHERE ? -RT_PI / 2 : 0, f->hi[1] = type == S_SPHERE ? RT_PI / 2 : TWO_PI;
            if (type == S_TORUS)
                f->period[1] = TWO_PI;
        }
        return f->kind == F_CONE ? f->r >= 0 : f->r > 0;
    }
    if (type == S_EXTRUSION || type == S_REVOLUTION) {
        if (!step_curve(s, ref, &f->c, 0) || !step_ref(s, &a, &ref))
            return false;
        f->flipped = f->c.backwards;
        if (type == S_REVOLUTION) {
            f->kind = F_REVOLUTION;
            f->endless[0] = false;
            f->lo[0] = 0;
            return step_placement(s, ref, &f->at) && finish_revolution(s, f);
        }
        V3 along;
        if (!vector(s, ref, &along))
            return false;
        f->kind = F_EXTRUSION;
        f->at.o = step_curve_point(&f->c, f->c.endless ? 0 : f->c.from, NULL);
        if (f->c.kind == C_LINE) { // (a plane)
            V3 n = v3_cross(f->c.at.x, along);
            if (!(v3_len(n) > 0))
                return false;
            f->kind = F_PLANE;
            f->at.z = v3_unit_or(n, v3(0, 0, 1)), f->at.x = v3_unit_or(f->c.at.x, v3(1, 0, 0));
            f->at.y = v3_cross(f->at.z, f->at.x);
            return true;
        }
        f->at.z = along;
        f->lo[0] = f->c.from, f->hi[0] = f->c.to;
        f->endless[0] = f->c.endless;
        if (f->c.closed)
            f->period[0] = f->c.to - f->c.from;
        return true;
    }
    if (type == S_TRIMMED_SURFACE || type == S_BOUNDED_SURFACE || type == S_OFFSET_SURFACE) {
        // (a piece of another: what's shown of it is up to the face's own bounds)
        if (depth > 6 || ref == STEP_NONE)
            return false;
        memset(f, 0, sizeof(*f));
        if (!load_surface(s, ref, f, depth + 1))
            return false;
        if (type == S_TRIMMED_SURFACE) {
            for (int i = 0; i < 4; i++)
                step_skip(&a);
            bool u = step_yes(&a, true), v = step_yes(&a, true);
            f->flipped ^= u != v;
        } else if (type == S_OFFSET_SURFACE) {
            double by;
            if (!step_real(&a, &by) || f->offset != 0)
                return false;
            f->offset = f->flipped ? -by : by;
        }
        return true;
    }
    return false;
}

bool step_surface(Step *s, uint32_t item, StepSurface *f, int depth)
{
    memset(f, 0, sizeof(*f));
    if (item == STEP_NONE)
        return false;
    bool ok = load_surface(s, item, f, depth);
    f->enough = s->size * 1e-5;
    if (!ok) {
        const StepItem *i = &s->items[item];
        const char *name = i->name_len ? i->name : "FREE-FORM";
        size_t n = i->name_len ? i->name_len : 9;
        uint32_t had = names_find(&s->left_out, name, n);
        names_set(&s->left_out, name, n, had == NAME_NONE ? 1 : had + 1);
        step_surface_free(f);
        return false;
    }
    if (f->kind == F_SPHERE) {
        add_pole(f, 1, -RT_PI / 2, false, v3_mad(f->at.o, f->at.z, -f->r - f->offset));
        add_pole(f, 1, RT_PI / 2, true, v3_mad(f->at.o, f->at.z, f->r + f->offset));
    } else if (f->kind == F_CONE && f->offset == 0) {
        double at = -f->r / f->slope;
        add_pole(f, 1, at, f->slope < 0, v3_mad(f->at.o, f->at.z, at));
    }
    return true;
}
