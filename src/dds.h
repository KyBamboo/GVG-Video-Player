// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dds.h - DirectDraw Surface pictures: uncompressed (legacy masks and DXGI formats, floats as HDR) and block
// compressed (BC1-BC7), the first surface.
#pragma once
#include "raster.h"

bool dds_is(const uint8_t *data, size_t size);
bool dds_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap);
