// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// bmp.h - BMP pictures (Windows' device-independent bitmaps, as Microsoft documents them) and icons and cursors
// (ICO, CUR): every header (BITMAPCOREHEADER, BITMAPINFOHEADER and its V2-V5 extensions, OS/2's 64-byte one), 1, 2,
// 4 and 8 bits with palettes, 16, 24 and 32 bits, bitfields (and alpha bitfields), RLE8 and RLE4, embedded JPEG and
// PNG, top-down and bottom-up rows; V4/V5 colour spaces (sRGB, calibrated, embedded profiles).
#pragma once
#include "rt.h"
#include "icc.h"

typedef struct BmpImage {
    uint32_t width, height;
    uint8_t *pixels;    // RGBA, 8 bits, straight alpha, top-down rows
    int bpp, compression;
    bool alpha;         // its pixels have alpha of their own
    bool damaged;       // cut short or broken: what there is, the rest transparent black
    ColourInfo colour;  // from a V4/V5 header (an embedded profile points into the file's data)
    int entries;        // an icon's or cursor's images; which was taken
    int entry;
    char what[24];      // "BMP", "ICO", "CUR"
} BmpImage;

bool bmp_is(const uint8_t *data, size_t size);
bool ico_is(const uint8_t *data, size_t size);
// A BMP, or (ico_decode) an icon or cursor's largest image (the deepest at that size). False, with why, if it can't.
bool bmp_decode(const uint8_t *data, size_t size, BmpImage *out, char *err, size_t errcap);
bool ico_decode(const uint8_t *data, size_t size, BmpImage *out, char *err, size_t errcap);
void bmp_free(BmpImage *im);
