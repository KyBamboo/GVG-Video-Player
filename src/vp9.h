// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9.h - VP9 video decoder, in software.
//
// Decodes one frame at a time (split superframes first: a WebM block may
// pack several) into its Y, U and V planes, keeping the eight reference
// slots later frames predict from. Output matches libvpx bit for bit.
// Profiles 0 to 3: 8, 10 and 12 bits, 4:2:0, 4:2:2, 4:4:0 and 4:4:4.
#pragma once
#include "rt.h"

typedef struct Vp9Image {
    const uint8_t *plane[3]; // Y, U, V; samples are uint16_t above 8 bits. Valid until the next call.
    int stride[3];           // bytes
    int width, height;       // the picture's size
    int bit_depth;           // 8, 10 or 12
    int ss_x, ss_y;          // chroma subsampling: 1 halves that direction
    int color_space;         // 0 unknown, 1 BT.601, 2 BT.709, 3 SMPTE 170, 4 SMPTE 240, 5 BT.2020, 7 sRGB
    bool full_range;
} Vp9Image;

typedef enum Vp9Result {
    VP9_SHOWN,   // a frame to display: *out describes it
    VP9_HIDDEN,  // a frame only for reference, not displayed
    VP9_SKIPPED, // an inter frame with no key frame before it: ignored
    VP9_BAD,     // damaged, or truncated: ignored (decoding resumes at the next key frame)
} Vp9Result;

typedef struct Vp9Decoder Vp9Decoder;

// threads <= 0: one per processor (tile columns and loop filter rows run in parallel)
Vp9Decoder *vp9_create(int threads);
void vp9_destroy(Vp9Decoder *d);
// Forget the reference frames (after a seek): decoding resumes at the next key or intra-only frame.
void vp9_reset(Vp9Decoder *d);
// Decode one frame (not a superframe).
Vp9Result vp9_decode(Vp9Decoder *d, const uint8_t *data, size_t size, Vp9Image *out);

// Which coding tools the frames so far used, as text (for logs).
void vp9_describe(const Vp9Decoder *d, char *buf, size_t cap);
