// SPDX-License-Identifier: BSD-3-Clause
// Ported from RFC 6386's reference decoder (and libvpx where the two differ), under their licences: see NOTICE.
// vp8.h - VP8 video decoder (RFC 6386).
//
// Decodes one compressed frame at a time (a WebM/Matroska block) into its
// Y, U and V planes, keeping the last, golden and alt-ref frames that
// later frames predict from. Output is 8-bit 4:2:0, exact to the
// specification.
#pragma once
#include "rt.h"

typedef struct Vp8Image {
    const uint8_t *plane[3]; // Y, U, V; valid until the next vp8_decode or vp8_reset
    int stride[3];
    int width, height;         // the picture's size (the key frame header's)
    int coded_width, coded_height; // the planes' size: whole macroblocks
} Vp8Image;

typedef enum Vp8Result {
    VP8_SHOWN,   // a frame to display: *out describes it
    VP8_HIDDEN,  // a frame only for reference (an alt-ref frame), not displayed
    VP8_SKIPPED, // an inter frame with no key frame before it: ignored
    VP8_BAD,     // damaged, or a format variant we don't decode: ignored
} Vp8Result;

// A key frame's picture size; false if `data` doesn't start a key frame.
bool vp8_key_frame_size(const uint8_t *data, size_t size, int *width, int *height);

typedef struct Vp8Decoder Vp8Decoder;

Vp8Decoder *vp8_create(void);
void vp8_destroy(Vp8Decoder *d);
// Forget the reference frames (after a seek): decoding resumes at the next key frame.
void vp8_reset(Vp8Decoder *d);
Vp8Result vp8_decode(Vp8Decoder *d, const uint8_t *data, size_t size, Vp8Image *out);

// Which coding tools the frames so far used, as text (for logs).
void vp8_describe(const Vp8Decoder *d, char *buf, size_t cap);
