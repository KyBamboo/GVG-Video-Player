// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// exr.h - OpenEXR pictures, uncompressed (the compressed kinds aren't published outside OpenEXR's source code):
// scan lines or tiles, HALF, FLOAT and UINT channels, RGB(A), luminance or luminance/chroma; HDR through PQ.
#pragma once
#include "raster.h"

bool exr_is(const uint8_t *data, size_t size);
bool exr_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
