// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgfilter.h - an SVG's filters, for svgeffect.c: what an element's filter property says, Filter Effects 1's primitives
// (blurs, shadows, colour changes, lighting and the rest) and CSS's shorthand functions, done on pixels.
#pragma once
#include "svgtree.h"

typedef struct SvgFilterDraw SvgFilterDraw;
struct SvgFilterDraw { // what svgeffect.c draws for a filter
    // What's filtered (node -1: the element, without its filter, clip, mask and opacity) or what an <feImage> shows (node:
    // the <feImage>; area: where, x, y, width and height in the element's units), m taking the element's units to the
    // filter's pixels, into the pixels r of those (left, top, right, bottom): premultiplied BGRA, rt_alloc'd. NULL: it
    // can't be
    uint8_t *(*draw)(SvgFilterDraw *d, int node, const double area[4], const double m[6], const int r[4]);
    bool (*late)(SvgFilterDraw *d); // whether there's no time left
};

typedef struct SvgFiltered {
    uint8_t *pixels; // premultiplied BGRA, rt_alloc'd (NULL: nothing shows)
    int r[4];        // which of the filter's pixels they are
    double back[6];  // those to the element's units
} SvgFiltered;

enum {
    SVG_UNFILTERED,    // it's drawn as if it had no filter: it's none, it links to no filter, it's not as CSS writes it
    SVG_FILTER_HIDES,  // it's not drawn at all
    SVG_FILTERED,      // it's *out
    SVG_FILTER_FAILED, // it couldn't be done: too much, too long
};
// The filter property v, of an element of t whose units m takes to the pixels it's shown in, of which those in clip are
// seen. box: how large it is in its units; root: the root's viewport; colour: its color property
int svg_filter(SvgTree *t, SvgStr v, SvgStr colour, const SvgBox *box, const SvgView *root, const double m[6],
               const int clip[4], SvgFilterDraw *d, SvgFiltered *out);
