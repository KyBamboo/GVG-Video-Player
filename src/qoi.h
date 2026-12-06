// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// qoi.h - QOI pictures (the Quite OK Image Format, specification 1.0): RGB and RGBA, sRGB or linear.
#pragma once
#include "raster.h"

bool qoi_is(const uint8_t *data, size_t size);
bool qoi_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
