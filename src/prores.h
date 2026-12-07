// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// prores.h - Apple ProRes, written from SMPTE RDD 36:2022 (bitstream versions 0 and 1): 4:2:2 and 4:4:4 Y'CbCr
// (422 Proxy, LT, 422, HQ; 4444 and 4444 XQ), progressive frames and field pairs, any size, with 8 or 16-bit alpha.
// Every frame is a key frame.
#pragma once
#include "rt.h"

typedef struct ProresInfo {
    int version;          // bitstream_version: 0 or 1
    uint32_t encoder;     // encoder_identifier: four characters, the first in the top byte ('apl0' is Apple's)
    int width, height;    // the frame's
    int chroma;           // 2 4:2:2, 3 4:4:4
    int interlace;        // 0 progressive; two fields: 1 the top one first, 2 the bottom one first
    int alpha;            // 0 none, 1 8 bits a sample, 2 16 bits
    int aspect;           // 0 not said, 1 square pixels, 2 a 4:3 picture, 3 a 16:9 picture
    int rate;             // frame_rate_code (table 4): 0 not said, 1 23.976 ... 11 120
    int primaries, transfer, matrix; // H.273's code points (0 or 2: not said)
    int mb_width;         // macroblocks across
    int mb_rows[2];       // rows of them in the first and second picture (fields; 0 for a progressive frame's second)
    int lines;            // lines the planes need: whole macroblocks (both fields)
    size_t start;         // where the frame header is in the data: 8 (past frame_size and 'icpf') or 0 (stripped)
} ProresInfo;

// What a frame says of itself; false if it isn't one we know (bitstream version 0 or 1, 4:2:2 or 4:4:4). size: the
// bytes there. The data may start with frame_size and 'icpf' or (Matroska's) with the frame header itself.
bool prores_frame_info(const uint8_t *data, size_t size, ProresInfo *info);

// Where a frame's samples go: 16-bit planes of `depth` bits (8 to 16) sized for whole macroblocks, mb_width * 16
// across (4:2:2 chroma: half that) and info.lines down. plane: Y, Cb, Cr, then alpha (NULL: not wanted; written only
// where the frame has alpha). Samples are 7.5.1's with full-range clamping (0 to 2^depth - 1); alpha is 7.5.2's.
typedef struct ProresPlanes {
    uint16_t *plane[4];
    ptrdiff_t stride[4]; // samples
    int depth;
} ProresPlanes;

typedef struct ProresDecoder ProresDecoder;

// threads: how many to decode a picture's rows of slices on (this one included); 0 or less: one per processor
ProresDecoder *prores_create(int threads);
void prores_destroy(ProresDecoder *d);

// Decodes a frame (as prores_frame_info read it). Returns the number of slices whose bits ran out or made no sense
// (left mid grey, alpha opaque; 0 if the frame was read cleanly), or -1 if the frame can't be decoded at all.
int prores_decode(ProresDecoder *d, const ProresInfo *in, const uint8_t *data, size_t size, const ProresPlanes *out);

#ifdef PRORES_TEST
// Test builds: each block's quantized coefficients after inverse scanning (QF[v][u], raster order), written here
// when it's set: picture by picture, macroblock by macroblock as they lie in the picture, each macroblock's blocks
// Y 0-3, then Cb's and Cr's (2 or 4 each) in their block order; and each slice's quantization_index, slice by slice.
extern int32_t *prores_test_coef;
extern uint8_t *prores_test_qindex;
#endif
