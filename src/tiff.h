// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tiff.h - TIFF pictures (Adobe's TIFF 6.0, its technical notes for Deflate, JPEG and the floating point predictor,
// and BigTIFF): any page of the file (the first, or one asked for), in strips or tiles, chunky or planar, little- or big-endian;
// compression none, CCITT modified Huffman, Group 3 (1D and 2D) and Group 4 (ITU-T T.4, T.6), LZW, JPEG (with
// JPEGTables), Deflate and PackBits; predictors 2 and 3; 1-32 bits per sample, signed and unsigned integers, 16, 32
// and 64-bit floats; white or black is zero, RGB, palettes, CMYK, YCbCr (subsampled), CIELab and ICCLab; alpha
// (associated or not); FillOrder 2; Orientation; an ICC profile.
#pragma once
#include "rt.h"

typedef struct TiffImage {
    uint32_t width, height;
    void *pixels;       // RGBA, straight alpha, top-down, as stored (not turned): bytes (depth 8) or 16-bit values;
                        // CMYK: C, M, Y, K ink bytes (0 none)
    int depth;          // 8 or 16
    bool cmyk;
    uint8_t *alpha;     // CMYK's alpha, a plane of its own (8 bits), NULL if none
    bool srgb;          // converted to sRGB here (CIELab, and floats without a profile, which are linear light)
    int orientation;    // its Orientation tag (1-8; 1 without one)
    int pages;          // pages in the file: images of the IFDs' main chain but reduced-resolution ones and masks
                        // (NewSubfileType); all of them if every one is that
    int page, ifd;      // which page this is (0 the first), the IFD it's in (0 the first)
    int bits, samples, photometric, compression;
    bool tiled, damaged;
    const uint8_t *icc; // its ICC profile (in the file's data), NULL if none
    size_t icc_size;
} TiffImage;

bool tiff_is(const uint8_t *data, size_t size);
bool tiff_decode(const uint8_t *data, size_t size, TiffImage *out, char *err, size_t errcap);
// Page `page` (0 the first; one past the last: the first). pages, page and ifd are set even if it won't decode.
bool tiff_decode_page(const uint8_t *data, size_t size, int page, TiffImage *out, char *err, size_t errcap);
// The IFD page `page` is in (0 the first), -1 if there's no such page
int tiff_page_ifd(const uint8_t *data, size_t size, int page);
void tiff_free(TiffImage *im);
