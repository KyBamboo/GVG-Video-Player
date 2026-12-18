// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgpicture.h - pixels put into an SVG, as <image>s with a PNG in them.
#pragma once
#include "svggeom.h"

// w x h pixels (premultiplied BGRA), with the first at x, y of a place that back takes the units there are to. What it comes to:
// pixels, without stretches that are clear
size_t svg_put_picture(SvgBuf *to, const uint8_t *bgra, int w, int h, int x, int y, const double back[6]);
