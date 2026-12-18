// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svg.h - SVG drawings (and gzip-compressed .svgz), drawn by Windows' Direct2D into a bitmap.
#pragma once
#include "raster.h"

bool svg_is(const uint8_t *data, size_t size);
// Drawn by a process of its own (svgproc.h), which is stopped if it takes too long: this waits for it
bool svg_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
void svg_draw_here(void); // from here on drawn in this process: for that one

// Whether a file that starts with these bytes may turn out to be one svg_is takes
bool svg_may_be(const uint8_t *head, size_t n);

// The drawing with what Direct2D passes over (style sheets, text, plain links, symbols and a few more) put the way it
// takes it (svgstyle.c; rt_alloc'd); NULL if there's nothing to change
uint8_t *svg_for_direct2d(const uint8_t *xml, size_t size, size_t *out_size);
