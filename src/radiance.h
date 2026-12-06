// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// radiance.h - Radiance's high dynamic range pictures (.hdr, .pic): RGBE and XYZE, flat and run-length encoded,
// every scanline order; given back as 16-bit PQ (raster.h).
#pragma once
#include "raster.h"

bool radiance_is(const uint8_t *data, size_t size);
bool radiance_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
