// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmv8.h - WMV 7 and WMV 8 video decoder (fourccs WMV1 and WMV2), worked out with
// Windows' own encoder and decoder as black boxes (tools/wmv8probe), as is every
// code table in wmv8_tables.h. Also Microsoft's MPEG-4 v3 (MP43, "DivX 3"), the same
// macroblock layer with a few rules of its own, worked out with Windows' MPEG-4 v3
// decoder (tools/mp43probe); and its MPEG-4 v2 (MP42) and v1 (MPG4), H.263's
// macroblock layer with MPEG-4 Part 2's tables, worked out with Windows' MPEG-4
// decoder (tools/mp42probe).
//
// It takes one access unit at a time, as ASF carries them; neither format has B
// frames, so each frame decoded is the next one shown.
#pragma once
#include "rt.h"

#define WMV8_NO_PTS INT64_MIN
#define WMV8_FOURCC_WMV1 0x31564d57 // WMV 7: no private data needed
#define WMV8_FOURCC_WMV2 0x32564d57 // WMV 8: its 4 bytes of settings
#define WMV8_FOURCC_MP43 0x3334504d // Microsoft MPEG-4 v3 (DivX 3): no private data needed
#define WMV8_FOURCC_MP42 0x3234504d // Microsoft MPEG-4 v2: no private data needed
#define WMV8_FOURCC_MPG4 0x3447504d // Microsoft MPEG-4 v1: no private data needed

typedef struct Wmv8Picture {
    const uint8_t *plane[3]; // Y, Cb, Cr (4:2:0)
    int stride[3];
    int width, height;
    int type;                // 0 key frame, 1 P frame
    int64_t pts;             // given with the frame's data, or WMV8_NO_PTS
    bool damaged;            // could not be decoded whole
} Wmv8Picture;

typedef struct Wmv8Decoder Wmv8Decoder;

// A decoder for this stream (WMV 8: the settings bytes as private data). NULL if it isn't one we decode.
Wmv8Decoder *wmv8_create(uint32_t fourcc, int width, int height, const uint8_t *priv, size_t priv_size);
void wmv8_destroy(Wmv8Decoder *d);

// Whether the stream's settings allow X8 key frames (WMV 8's other intra coding, wmv8x8.c).
bool wmv8_may_use_x8(const Wmv8Decoder *d);

// Forget the reference (after a seek): decoding starts again at the next key frame.
void wmv8_reset(Wmv8Decoder *d);

// Decode one access unit: 1 a picture is ready (damaged if it couldn't be decoded whole), 0 nothing usable in it.
int wmv8_decode(Wmv8Decoder *d, const uint8_t *data, size_t size, int64_t pts);

// The picture decoded last, once. It stays valid until the next call to wmv8_decode.
bool wmv8_output(Wmv8Decoder *d, Wmv8Picture *out);
