// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// png.h - PNG pictures (ISO/IEC 15948; the W3C's PNG specification, third edition): every colour type and bit
// depth, Adam7 interlacing, palettes and tRNS transparency, and APNG animations. Other ancillary chunks (gamma,
// colour spaces, text) are passed over: the picture is the default image, its samples as stored.
#pragma once
#include "rt.h"

typedef struct PngImage {
    uint32_t width, height;
    int depth;    // 8 or 16: the size of the samples below
    void *pixels; // RGBA, straight alpha, top-down rows: bytes (depth 8) or 16-bit values (depth 16)
    // as the file has it, for telling what it is
    int bit_depth, color_type;
    bool interlaced;
    bool damaged; // cut short or broken: the rest of the picture is left transparent black
} PngImage;

// Whether data starts with PNG's signature
bool png_is(const uint8_t *data, size_t size);
// What its chunks before the picture data say of its colours (cICP, iCCP inflated into *icc (rt_alloc'd, NULL if
// none), sRGB, gAMA, cHRM)
struct ColourInfo;
void png_colour(const uint8_t *data, size_t size, struct ColourInfo *ci, uint8_t **icc);
// False (and why in err) when it isn't a PNG it can decode at all; a damaged one comes out as far as it goes.
bool png_decode(const uint8_t *data, size_t size, PngImage *out, char *err, size_t errcap);
void png_free(PngImage *im);

// An APNG's animation (acTL, fcTL, fdAT): its frames' places read and their data checked; data must outlive it.
// NULL, with why in err, when it isn't animated ("not animated") or its animation has an error (chunks out of
// sequence, a frame outside the picture, num_frames not the number of frames, a CRC, data or a file cut short...):
// the default image is then what there is to show, as the specification says (13.1).
typedef struct PngAnim PngAnim;
PngAnim *png_anim_open(const uint8_t *data, size_t size, char *err, size_t errcap);
void png_anim_close(PngAnim *a);
uint32_t png_anim_width(const PngAnim *a);
uint32_t png_anim_height(const PngAnim *a);
int png_anim_frames(const PngAnim *a);
int png_anim_plays(const PngAnim *a); // how many times it plays, 0: forever
bool png_anim_damaged(const PngAnim *a);
// The next frame rendered into the output buffer (RGBA, 8 bits, straight alpha, width x height; valid until the
// next call), and how long it shows (ms: 10 or less shown for 100, as browsers do). After the last frame it starts
// again from the first, the buffer cleared.
const uint8_t *png_anim_next(PngAnim *a, int *delay_ms);
