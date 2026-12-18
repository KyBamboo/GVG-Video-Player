// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// nurbs.h - B-spline curves and surfaces, with weights or without: DXF's splines, STEP's free-form edges and faces.
#pragma once
#include "vec3.h"

#define NURBS_MAX_DEGREE 25

typedef struct NurbsCurve {
    int degree, n;  // n points
    double *knots;  // n + degree + 1 of them, never going down
    V3 *p;
    double *w;      // NULL: all 1
} NurbsCurve;

typedef struct NurbsSurface {
    int du, dv, nu, nv;
    double *ku, *kv;
    V3 *p;          // nu rows of nv
    double *w;      // NULL: all 1
} NurbsSurface;

// Whether the degree, the counts and the knots go together, and everything is a number
bool nurbs_curve_ok(const NurbsCurve *c);
bool nurbs_surface_ok(const NurbsSurface *s);
// Where the curve begins and ends (its knots from `degree` to n)
static inline double nurbs_start(const double *knots, int degree)
{
    return knots[degree];
}
static inline double nurbs_end(const double *knots, int n)
{
    return knots[n];
}
// The point at u (held to the range), and how it moves with u (d: may be NULL)
V3 nurbs_curve_point(const NurbsCurve *c, double u, V3 *d);
V3 nurbs_surface_point(const NurbsSurface *s, double u, double v, V3 *su, V3 *sv);
// Knots as many as n points of this degree need, evenly spaced, the curve meeting its end points (rt_alloc'd)
double *nurbs_even_knots(int n, int degree);
