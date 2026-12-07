// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc1.h - WMV 9 and VC-1 video decoder: Simple and Main profile streams (fourcc
// WMV3) and Advanced profile ones (WVC1), worked out with Windows' own encoder
// and decoder as black boxes (tools/wmvprobe), as is every code table in
// vc1_tables.h.
//
// It takes one access unit at a time, as ASF carries them, and hands back
// frames in display order.
#pragma once
#include "rt.h"

#define VC1_NO_PTS INT64_MIN
#define VC1_FOURCC_WMV3 0x33564d57 // Simple and Main profile: the 4-byte sequence header
#define VC1_FOURCC_WVC1 0x31435657 // Advanced profile: the sequence header and entry point behind start codes

typedef struct Vc1Picture {
    const uint8_t *plane[3]; // Y, Cb, Cr (4:2:0)
    int stride[3];
    int width, height;
    int type;                // 0 I, 1 P, 2 B
    int64_t pts;             // given with the frame's data, or VC1_NO_PTS
    bool damaged;            // could not be decoded whole
    uint8_t interlaced;      // an interlaced frame or field pair: 1 the top field first, 2 the bottom; 0 progressive
} Vc1Picture;

// The frame's size, and what Advanced profile's sequence header says besides; zeros where it says nothing (and always in
// Main profile).
typedef struct Vc1Info {
    int width, height;
    int fps_num, fps_den;
    int par_num, par_den;
    bool bt709; // its colour matrix, if it gives one
    bool interlace; // Advanced profile's INTERLACE: pictures may be interlaced frames or field pairs
} Vc1Info;

typedef struct Vc1Decoder Vc1Decoder;

// A decoder for this sequence header (the stream's private data). NULL if it isn't a stream we decode.
Vc1Decoder *vc1_create(uint32_t fourcc, int width, int height, const uint8_t *priv, size_t priv_size);
void vc1_destroy(Vc1Decoder *d);
const Vc1Info *vc1_info(const Vc1Decoder *d);

// Forget the frames held (after a seek): decoding starts again at the next I frame.
void vc1_reset(Vc1Decoder *d);

// Decode one access unit. False if nothing in it could be used.
bool vc1_decode(Vc1Decoder *d, const uint8_t *data, size_t size, int64_t pts);

// The next frame in display order, if one is ready; at the end of the stream
// (flush) also the last anchor frame. It stays valid until the next call to vc1_decode.
bool vc1_output(Vc1Decoder *d, Vc1Picture *out, bool flush);
