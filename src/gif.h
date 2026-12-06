// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// gif.h - GIF pictures and animations (CompuServe's GIF89a specification, GIF87a too): LZW-coded frames with
// global or local colour tables, interlacing, transparency, and the Graphic Control Extension's delays and disposal
// methods, composed onto the logical screen frame after frame as browsers show them.
#pragma once
#include "rt.h"

typedef struct Gif Gif;

// Reads the file's structure (its frames' places; nothing decoded yet). data must outlive the Gif. NULL, with why
// in err, if it isn't a GIF with a frame.
Gif *gif_open(const uint8_t *data, size_t size, char *err, size_t errcap);
void gif_close(Gif *g);
uint32_t gif_width(const Gif *g);
uint32_t gif_height(const Gif *g);
int gif_frames(const Gif *g);
bool gif_damaged(const Gif *g); // a frame cut short or broken (shown as far as it goes)

// The next frame composed onto the screen (RGBA, straight alpha, width x height; valid until the next call), and how
// long it shows (ms: delays under 20 ms, as browsers take them, count as 100). After the last frame it starts again
// from the first, the screen cleared.
const uint8_t *gif_next(Gif *g, int *delay_ms);

// For tests: frame i on its own (RGBA at its own size and place, transparent pixels 0), as Windows' decoder gives
// frames (rt_alloc'd; *x, *y, *w, *h its rectangle)
uint8_t *gif_frame_alone(Gif *g, int i, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h);
