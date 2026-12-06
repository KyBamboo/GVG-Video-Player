// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// subrender.h - draws subtitle events (subs.h) over the picture.
//
// Each event is laid out and rasterised once, with GDI's grayscale glyphs,
// into a premultiplied bitmap of its shadow, outline and text, and drawn as
// an image each frame: where it goes (alignment, margins, \pos, \move) and
// how faded (\fad, \fade) are worked out as it is drawn. Bitmaps are kept
// while their events show and the picture keeps its size.
#pragma once
#include "rt.h"
#include "render.h"
#include "subs.h"

typedef struct SubRender SubRender;

SubRender *subrender_create(void);
void subrender_destroy(SubRender *sr);
// Forgets the bitmaps (another track, another file).
void subrender_reset(SubRender *sr);

// Draws what of `s` shows at pos over the picture at (x, y, w, h), in window
// pixels. frame_h: the picture's own height in its pixels (borders of scripts
// that don't scale them are in those), 0 if not known. Lines at the bottom
// (placed by alignment) end above `floor` (a window y: the controls). How
// many it drew.
int subrender_draw(SubRender *sr, Renderer *r, Subs *s, int64_t pos, float x, float y, float w, float h, int frame_h,
                   float floor);
