// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmv8x8.h - WMV 8's X8 key frames (its other intra coding), for wmv8.c only. Worked out as the rest of wmv8.c was:
// Windows' decoder as a black box (tools/wmv8probe, README "X8", x8model.py the model this follows step by step).
#pragma once
#include "rt.h"
#include "bits.h"

typedef struct X8State X8State;

// Per-stream state for a picture of mbw x mbh macroblocks; NULL on failure.
X8State *wmv8_x8_create(int mbw, int mbh);
void wmv8_x8_destroy(X8State *s);

// Decode one X8 key frame from b, positioned just after the key frame's X8 flag, into the planes (luma mbw * 16 x
// mbh * 16, chroma half that each way; strides in bytes). q is the frame's quantiser, loop the stream's loop filter
// switch (X8 filters inside its decoding loop; the picture needs no other filtering). False if the data is damaged:
// what wasn't decoded is left grey.
bool wmv8_x8_decode(X8State *s, Bits *b, uint8_t *const plane[3], const int stride[3], int q, bool loop);

// MPEG-2's reference inverse transform's passes, from wmv8.c (32-bit wrapping, as Windows').
void wmv8_idct_row(int32_t *b);
void wmv8_idct_col(int32_t *b, int step);
