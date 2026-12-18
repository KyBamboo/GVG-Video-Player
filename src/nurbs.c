// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// nurbs.c - B-spline curves and surfaces. See nurbs.h. The basis functions come from the Cox and de Boor recurrence, a
// degree at a time; their slopes from those one degree lower.
#include "nurbs.h"

static bool knots_ok(const double *k, int n, int degree)
{
    if (!k || degree < 1 || degree > NURBS_MAX_DEGREE || n < degree + 1)
        return false;
    for (int i = 0; i < n + degree + 1; i++)
        if (!(k[i] > -1e30 && k[i] < 1e30) || (i && k[i] < k[i - 1]))
            return false;
    return k[n] > k[degree];
}

static bool points_ok(const V3 *p, const double *w, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!v3_finite(p[i]) || (w && !(w[i] > 0 && w[i] < 1e30)))
            return false;
    return p != NULL;
}

bool nurbs_curve_ok(const NurbsCurve *c)
{
    return knots_ok(c->knots, c->n, c->degree) && points_ok(c->p, c->w, (size_t)c->n);
}

bool nurbs_surface_ok(const NurbsSurface *s)
{
    return knots_ok(s->ku, s->nu, s->du) && knots_ok(s->kv, s->nv, s->dv) && points_ok(s->p, s->w, (size_t)s->nu * s->nv);
}

// The span u is in: knots[span] <= u < knots[span + 1], not an empty one
static int span_of(const double *k, int n, int degree, double u)
{
    int lo = degree, hi = n; // (u is from k[lo] to k[hi])
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (u < k[mid])
            hi = mid;
        else
            lo = mid;
    }
    while (lo > degree && k[lo + 1] <= k[lo]) // (u at the very end, past repeated knots)
        lo--;
    return lo;
}

// The degree + 1 basis functions that aren't 0 in the span, and their slopes
static void basis(const double *k, int span, int degree, double u, double *f, double *d)
{
    double lower[NURBS_MAX_DEGREE + 1] = { 1 }; // those of one degree less
    f[0] = 1;
    for (int p = 1; p <= degree; p++) {
        if (p == degree)
            memcpy(lower, f, (size_t)p * sizeof(double));
        double carried = 0;
        for (int i = 0; i < p; i++) {
            double left = k[span + 1 - p + i], right = k[span + 1 + i], part = right > left ? f[i] / (right - left) : 0;
            f[i] = carried + (right - u) * part;
            carried = (u - left) * part;
        }
        f[p] = carried;
    }
    for (int i = 0; i <= degree; i++) {
        double up = 0, down = 0;
        if (i > 0) {
            double len = k[span + i] - k[span + i - degree];
            up = len > 0 ? lower[i - 1] / len : 0;
        }
        if (i < degree) {
            double len = k[span + i + 1] - k[span + i + 1 - degree];
            down = len > 0 ? lower[i] / len : 0;
        }
        d[i] = degree * (up - down);
    }
}

V3 nurbs_curve_point(const NurbsCurve *c, double u, V3 *d)
{
    double f[NURBS_MAX_DEGREE + 1], s[NURBS_MAX_DEGREE + 1];
    u = RT_CLAMP(u, c->knots[c->degree], c->knots[c->n]);
    int span = span_of(c->knots, c->n, c->degree, u), first = span - c->degree;
    basis(c->knots, span, c->degree, u, f, s);
    V3 p = v3(0, 0, 0), q = v3(0, 0, 0);
    double w = 0, dw = 0;
    for (int i = 0; i <= c->degree; i++) {
        double wi = c->w ? c->w[first + i] : 1;
        p = v3_mad(p, c->p[first + i], f[i] * wi);
        q = v3_mad(q, c->p[first + i], s[i] * wi);
        w += f[i] * wi;
        dw += s[i] * wi;
    }
    p = v3_scale(p, 1 / w);
    if (d)
        *d = v3_scale(v3_mad(q, p, -dw), 1 / w);
    return p;
}

V3 nurbs_surface_point(const NurbsSurface *s, double u, double v, V3 *su, V3 *sv)
{
    double fu[NURBS_MAX_DEGREE + 1], du[NURBS_MAX_DEGREE + 1], fv[NURBS_MAX_DEGREE + 1], dv[NURBS_MAX_DEGREE + 1];
    u = RT_CLAMP(u, s->ku[s->du], s->ku[s->nu]);
    v = RT_CLAMP(v, s->kv[s->dv], s->kv[s->nv]);
    int iu = span_of(s->ku, s->nu, s->du, u), iv = span_of(s->kv, s->nv, s->dv, v);
    basis(s->ku, iu, s->du, u, fu, du);
    basis(s->kv, iv, s->dv, v, fv, dv);
    V3 p = v3(0, 0, 0), pu = v3(0, 0, 0), pv = v3(0, 0, 0);
    double w = 0, wu = 0, wv = 0;
    for (int i = 0; i <= s->du; i++) {
        size_t row = (size_t)(iu - s->du + i) * s->nv + (size_t)(iv - s->dv);
        for (int j = 0; j <= s->dv; j++) {
            double wi = s->w ? s->w[row + j] : 1, a = fu[i] * fv[j] * wi, b = du[i] * fv[j] * wi, c = fu[i] * dv[j] * wi;
            V3 q = s->p[row + j];
            p = v3_mad(p, q, a), pu = v3_mad(pu, q, b), pv = v3_mad(pv, q, c);
            w += a, wu += b, wv += c;
        }
    }
    p = v3_scale(p, 1 / w);
    if (su)
        *su = v3_scale(v3_mad(pu, p, -wu), 1 / w);
    if (sv)
        *sv = v3_scale(v3_mad(pv, p, -wv), 1 / w);
    return p;
}

double *nurbs_even_knots(int n, int degree)
{
    double *k = rt_alloc((size_t)(n + degree + 1) * sizeof(double));
    for (int i = 0; k && i < n + degree + 1; i++)
        k[i] = i <= degree ? 0 : i >= n ? n - degree : i - degree;
    return k;
}
