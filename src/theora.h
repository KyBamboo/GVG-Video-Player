// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// theora.h - Theora video decoder, written from Xiph.Org's "Theora Specification" (version 3.2.1).
//
// The three header packets set it up (identification, comment, setup); each data packet then decodes one frame,
// exact to the specification (its integer inverse DCT, DC prediction, loop filter and all). Frames are kept as the
// specification keeps them, the bottom row first; the whole coded frame comes out (16 x 16 macro blocks), with the
// picture region inside it for the caller to crop.
#pragma once
#include "rt.h"

typedef struct TheoraInfo {
    int vrev;              // the minor revision: 0 means granule positions count from 0, not 1
    int fmbw, fmbh;        // the coded frame in macro blocks
    uint32_t picw, pich;   // the picture region, its offset from the lower left corner of the frame
    uint32_t picx, picy;
    uint32_t frn, frd;     // frames per second: frn / frd
    uint32_t parn, pard;   // pixel aspect ratio (0: not said)
    int cs;                // colour space: 0 undefined, 1 Rec. 470M, 2 Rec. 470BG
    int pf;                // pixel format: 0 4:2:0, 2 4:2:2, 3 4:4:4
    int kfgshift;          // granule position split
} TheoraInfo;

typedef struct TheoraImage {
    const uint8_t *plane[3]; // Y, Cb, Cr: the bottom row; rows upwards are `stride` bytes on
    int stride[3];
    int width[3], height[3]; // each plane's size (the whole coded frame)
} TheoraImage;

typedef struct TheoraDecoder TheoraDecoder;

TheoraDecoder *theora_create(void);
void theora_destroy(TheoraDecoder *d);

// Feed the header packets in order: 1 once the setup header has been read (frames can be decoded), 0 for more, -1
// for a packet that isn't the expected header or can't be decoded (err says why).
int theora_header(TheoraDecoder *d, const uint8_t *p, size_t n, char *err, size_t errcap);
const TheoraInfo *theora_info(const TheoraDecoder *d);

// Whether a data packet holds an intra (key) frame. A 0-byte packet repeats the previous frame: not one.
bool theora_is_intra(const uint8_t *p, size_t n);

// Decode a data packet: true with *out the decoded frame (valid until the next call). False for a packet that
// isn't a frame, or an inter frame with no intra frame before it (after theora_reset, say); out is then untouched.
bool theora_decode(TheoraDecoder *d, const uint8_t *p, size_t n, TheoraImage *out);

// Forget the reference frames (after a seek): decoding resumes at the next intra frame.
void theora_reset(TheoraDecoder *d);
