// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// webp.h - WebP pictures and animations (RFC 9649): lossy (a VP8 key frame, vp8.c) with or without an ALPH alpha
// plane, lossless (VP8L: transforms, colour cache, LZ77, meta prefix codes), and animation (ANIM, ANMF) composed as
// browsers show it.
#pragma once
#include "rt.h"

typedef struct WebP WebP;

// Reads the file's structure; data must outlive the WebP. NULL, with why in err, if it isn't a WebP we read.
WebP *webp_open(const uint8_t *data, size_t size, char *err, size_t errcap);
void webp_close(WebP *w);
uint32_t webp_width(const WebP *w);  // the canvas
uint32_t webp_height(const WebP *w);
int webp_frames(const WebP *w);
bool webp_lossless(const WebP *w);   // its (first) frame
const uint8_t *webp_icc(const WebP *w, size_t *size); // its ICCP chunk's profile, NULL if none
bool webp_frame_lossless(const WebP *w, int i);
bool webp_damaged(const WebP *w);

// The next frame composed onto the canvas (RGBA, straight alpha; valid until the next call) and how long it shows
// (ms; 10 or less count as 100, as browsers take them). After the last frame it starts again from the first.
// NULL if a frame can't be decoded at all.
const uint8_t *webp_next(WebP *w, int *delay_ms);

// For tests: a lossy frame's planes as VP8 decodes them: u32 width, height, then Y (w x h), U and V (each half size,
// rounded up); rt_alloc'd. False for a lossless frame.
bool webp_frame_yuv(WebP *w, int i, uint8_t **out, size_t *len);

// For tests: frame i decoded on its own (RGBA at its own size and place; rt_alloc'd)
uint8_t *webp_frame_alone(WebP *w, int i, uint32_t *x, uint32_t *y, uint32_t *fw, uint32_t *fh);
