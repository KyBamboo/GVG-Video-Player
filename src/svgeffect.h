// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgeffect.h - what Direct2D has nothing like in an SVG: masks, patterns, markers (arrowheads and such), filters, and
// drawings that are pictures in it.
#pragma once
#include "svggeom.h"

typedef struct SvgPainter SvgPainter;
struct SvgPainter { // draws an SVG that has none of them
    // One whose units go to pixels by m, w x h of them, into out (premultiplied BGRA). false: it can't be drawn
    bool (*draw)(const SvgPainter *p, const char *xml, size_t n, double view_w, double view_h, const double m[6], int w,
                 int h, uint8_t *out);
};

// xml, which is to be view_w x view_h units large and scale pixels to a unit, w x h in all, with them put another way
// (rt_alloc'd). NULL: it has none, or they can't be
uint8_t *svg_effects(const uint8_t *xml, size_t size, double view_w, double view_h, double scale, int w, int h,
                     const SvgPainter *painter, size_t *out_size);
