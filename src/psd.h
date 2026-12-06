// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// psd.h - Photoshop documents (PSD, PSB): the merged image, in every colour mode, at 1, 8, 16 and 32 bits.
#pragma once
#include "raster.h"

bool psd_is(const uint8_t *data, size_t size);
bool psd_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
