// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgembed.h - what's packed in an SVG as data: addresses: drawings that are pictures in it, and (for svgface.c) fonts.
#pragma once
#include "svggeom.h"

// What a data: address holds (an attribute's value or one in a style sheet, as written), rt_alloc'd and with a NUL after
// it; type: its type, in small letters. NULL: it's an address of another kind, or broken
uint8_t *svg_data(SvgStr address, size_t *size, char type[48]);
bool svg_data_is_svg(SvgStr address); // whether it says it's an SVG

// An SVG that's a picture in another
typedef struct SvgEmbedded {
    char *text; // rt_alloc'd
    size_t size;
    double w, h;   // its own size, 0: it has none
    double box[4]; // its viewBox
    bool has_box;
} SvgEmbedded;
bool svg_embedded(SvgStr address, SvgEmbedded *e); // false: it can't be drawn (e is as {0} then)

// How large it is where nothing says: in a place of w x h
void svg_embedded_size(const SvgEmbedded *e, double w, double h, double size[2]);
// The drawing as one that's as large as it's to be laid out for, *view_w x *view_h, to be stretched over the w x h of its
// place. stretched: it's to fill that whatever its shape (preserveAspectRatio="none"). rt_alloc'd
char *svg_embedded_text(const SvgEmbedded *e, double w, double h, bool stretched, double *view_w, double *view_h,
                        size_t *size);
