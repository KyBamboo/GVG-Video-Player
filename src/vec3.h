// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vec3.h - points, vectors and placements in space, in double precision, for 3D models.
#pragma once
#include "rt.h"

typedef struct V3 {
    double x, y, z;
} V3;

// A placement: p -> x * p.x + y * p.y + z * p.z + o (the axes need not be unit length or at right angles)
typedef struct Xform {
    V3 x, y, z, o;
} Xform;

static inline V3 v3(double x, double y, double z)
{
    V3 r = { x, y, z };
    return r;
}

static inline V3 v3_add(V3 a, V3 b)
{
    return v3(a.x + b.x, a.y + b.y, a.z + b.z);
}

static inline V3 v3_sub(V3 a, V3 b)
{
    return v3(a.x - b.x, a.y - b.y, a.z - b.z);
}

static inline V3 v3_scale(V3 a, double s)
{
    return v3(a.x * s, a.y * s, a.z * s);
}

// a + b * s
static inline V3 v3_mad(V3 a, V3 b, double s)
{
    return v3(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s);
}

static inline double v3_dot(V3 a, V3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline V3 v3_cross(V3 a, V3 b)
{
    return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static inline double v3_len(V3 a)
{
    return rt_sqrt(v3_dot(a, a));
}

static inline double v3_dist(V3 a, V3 b)
{
    return v3_len(v3_sub(a, b));
}

// Unit length, or `other` where a has none
static inline V3 v3_unit_or(V3 a, V3 other)
{
    double n = v3_len(a);
    return n > 1e-300 ? v3_scale(a, 1 / n) : other;
}

static inline V3 v3_lerp(V3 a, V3 b, double t)
{
    return v3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}

// A unit vector at right angles to n (a unit vector)
static inline V3 v3_any_normal(V3 n)
{
    V3 a = n.x * n.x < 0.5 ? v3(1, 0, 0) : v3(0, 1, 0);
    return v3_unit_or(v3_cross(n, a), v3(0, 0, 1));
}

static inline bool v3_finite(V3 a)
{
    return a.x > -1e30 && a.x < 1e30 && a.y > -1e30 && a.y < 1e30 && a.z > -1e30 && a.z < 1e30; // (false for NaN too)
}

static inline Xform xform_identity(void)
{
    Xform m = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 0 } };
    return m;
}

static inline V3 xform_dir(const Xform *m, V3 p)
{
    return v3_add(v3_add(v3_scale(m->x, p.x), v3_scale(m->y, p.y)), v3_scale(m->z, p.z));
}

static inline V3 xform_point(const Xform *m, V3 p)
{
    return v3_add(xform_dir(m, p), m->o);
}

// b first, then a
static inline Xform xform_mul(const Xform *a, const Xform *b)
{
    Xform m = { xform_dir(a, b->x), xform_dir(a, b->y), xform_dir(a, b->z), xform_point(a, b->o) };
    return m;
}

static inline double xform_det(const Xform *m)
{
    return v3_dot(v3_cross(m->x, m->y), m->z);
}

// A surface normal through m: by the inverse transpose, times the determinant (so it turns round where m mirrors:
// then it still points out of triangles whose corners went through m)
static inline V3 xform_normal(const Xform *m, V3 n)
{
    V3 r = v3_add(v3_add(v3_scale(v3_cross(m->y, m->z), n.x), v3_scale(v3_cross(m->z, m->x), n.y)),
                  v3_scale(v3_cross(m->x, m->y), n.z));
    return v3_unit_or(r, n);
}

// The inverse of a placement whose axes are unit vectors at right angles
static inline Xform xform_rigid_inverse(const Xform *m)
{
    Xform r = { { m->x.x, m->y.x, m->z.x }, { m->x.y, m->y.y, m->z.y }, { m->x.z, m->y.z, m->z.z }, { 0, 0, 0 } };
    r.o = v3_scale(xform_dir(&r, m->o), -1);
    return r;
}
