// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// pnm.h - netpbm's pictures: PBM, PGM, PPM (plain and raw) and PAM, at up to 16 bits a sample.
#pragma once
#include "raster.h"

bool pnm_is(const uint8_t *data, size_t size);
// The file's first image. False, with why, if it can't; a raster cut short gives what there is (damaged).
bool pnm_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
