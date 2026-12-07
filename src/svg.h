// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svg.h - SVG drawings (and gzip-compressed .svgz), drawn by Windows' Direct2D into a bitmap.
#pragma once
#include "raster.h"

bool svg_is(const uint8_t *data, size_t size);
bool svg_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
