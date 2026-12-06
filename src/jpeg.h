// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// jpeg.h - JPEG pictures (ITU-T T.81 / ISO/IEC 10918-1, JFIF as T.871 has it): baseline and extended sequential
// Huffman coding at 8 bits, and progressive (spectral selection and successive approximation), any sampling
// factors, restart intervals, greyscale, YCbCr, RGB, CMYK and YCCK; the Exif orientation and an ICC profile.
// Arithmetic coding, lossless, hierarchical and 12-bit pictures are refused (the Windows Imaging Component then
// decodes them). Motion JPEG frames without their Huffman tables use T.81's Annex K tables.
#pragma once
#include "rt.h"

typedef struct JpegImage {
    uint32_t width, height;
    uint8_t *pixels;    // RGBA (alpha 255), top-down rows, as stored: the orientation isn't applied; CMYK: C, M, Y, K
                        // ink (0 none), Adobe's inversion undone
    int components;     // 1, 3 or 4
    bool cmyk;
    int orientation;    // Exif's: 1 as stored, 2-8 flipped and turned (1 without Exif)
    bool progressive;
    int h[3], v[3];     // sampling factors
    bool damaged;       // cut short or broken: what decoded, the rest grey
    uint8_t *icc;       // its ICC profile (APP2's pieces together), NULL if none
    size_t icc_size;
} JpegImage;

// Planes as decoded, before colour conversion, for Motion JPEG: each component at its own resolution
typedef struct JpegPlanes {
    uint32_t width, height;
    int components;
    uint8_t *plane[4];
    uint32_t pw[4], ph[4], stride[4]; // the component's own size (rounded up) and row length
    int h[4], v[4], hmax, vmax;
    int adobe_transform; // APP14's, -1 without one
    bool rgb;     // the components are R, G, B (Adobe's transform 0, or named so), not Y, Cb, Cr
    bool damaged;
    void *mem;    // what the planes live in
} JpegPlanes;

bool jpeg_is(const uint8_t *data, size_t size);
bool jpeg_decode(const uint8_t *data, size_t size, JpegImage *out, char *err, size_t errcap);
void jpeg_free(JpegImage *im);
bool jpeg_decode_planes(const uint8_t *data, size_t size, JpegPlanes *out, char *err, size_t errcap);
void jpeg_free_planes(JpegPlanes *p);

// The quantized coefficients the entropy decoding gives (rt_alloc'd, *len bytes), for gvg --jpeg-coefs: "JCOF", u16
// components, then each component's u16 block columns and rows and its blocks' 64 int16 in natural order (all
// little-endian), only the blocks of the component's own extent.
bool jpeg_coefficients(const uint8_t *data, size_t size, uint8_t **out, size_t *len, char *err, size_t errcap);

// Chroma upsampling: false replicates samples (what decoders without "fancy" upsampling do); true interpolates
// between the nearest two (or four), the samples sited as JFIF has them (in the middle), where the ratio each way
// is 1 or 2, and replicates them at 3 and 4 and where chroma halved across is at most 2 samples wide: what Windows'
// decoder does, measured. Default true.
extern bool jpeg_smooth_upsampling;
