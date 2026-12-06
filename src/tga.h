// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tga.h - Truevision TGA pictures (version 2.0): colour-mapped, true-colour and grey, raw and run-length encoded.
#pragma once
#include "raster.h"

// TGA has no signature at its start: a header whose fields all make sense (or version 2.0's footer and that)
bool tga_is(const uint8_t *data, size_t size);
bool tga_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
