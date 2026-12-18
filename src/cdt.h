// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// cdt.h - fills outlines in the plane with well-shaped triangles (a constrained Delaunay triangulation): polygons with
// holes, letters, hatches, and the trimmed faces of STEP solids in their surface's own two coordinates.
//
// Use: cdt_start with the box everything lies in, cdt_points for the corners, cdt_edge for each piece of outline (its
// direction counted), cdt_classify; then each triangle's `wind` says how many times the outline goes round it. More
// points may follow (cdt_point): the triangles they split keep their winding.
#pragma once
#include "rt.h"

#define CDT_NONE UINT32_MAX

typedef struct CdtTri {
    uint32_t v[3]; // counter-clockwise; below CDT_OUTER: a corner of the square round everything
    uint32_t n[3]; // the triangle across the side from v[i] to v[i + 1]; CDT_NONE: none
    int16_t w[3];  // how many times the outline runs along that side, from v[i] to v[i + 1] less the other way
    uint8_t fixed; // bit i: that side is outline (even where w[i] comes to 0)
    int32_t wind;  // how many times the outline goes round it, counter-clockwise
} CdtTri;
#define CDT_OUTER 4 // the first point that isn't the surrounding square's

typedef struct CdtPoint {
    int32_t x, y; // where it was put: whole numbers, so that which side of a line it's on is always known exactly
    uint32_t tri; // a triangle it's a corner of
} CdtPoint;

typedef struct CdtSide { // a side by its two ends
    uint32_t a, b;
} CdtSide;

typedef struct CdtJob { // a piece of outline still to be put in
    uint32_t a, b;
    int w;
} CdtJob;

typedef struct Cdt {
    CdtTri *t;
    CdtPoint *p;
    double (*at)[2]; // each point as it was given
    size_t nt, np;
    bool failed;     // out of memory, or it took far longer than it should: nothing in it is to be used

    size_t ct, cp, cat, cstack, cjobs, ccross;
    CdtSide *stack, *cross;
    CdtJob *jobs;
    uint32_t last, rand;
    double x0, y0, scale;
    uint64_t steps, limit; // work done, and how much there may be
} Cdt;

// Begins afresh (memory from before is kept for the next one)
bool cdt_start(Cdt *c, double x0, double y0, double x1, double y1);
void cdt_free(Cdt *c);
// A point, its number returned: that of one already there where they fall together; CDT_NONE if it failed
uint32_t cdt_point(Cdt *c, double x, double y);
// Many, in an order that keeps it quick; ids[i] gets each one's number. False, and nothing in it or in ids is to be
// used, if any of them failed.
bool cdt_points(Cdt *c, const double (*xy)[2], size_t n, uint32_t *ids);
// Outline from a to b, w times (sides that cross are cut where they do, by a new point)
bool cdt_edge(Cdt *c, uint32_t a, uint32_t b, int w);
void cdt_classify(Cdt *c);
