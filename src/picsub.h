// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// picsub.h - picture subtitles: DVD's subpicture units (also in VobSub's .sub files and Matroska's S_VOBSUB) and
// Blu-ray's presentation graphics (PGS: .sup files, Matroska's S_HDMV/PGS, transport streams), decoded into
// premultiplied BGRA pictures placed on the subtitles' canvas, which is the video's frame.
#pragma once
#include "rt.h"

typedef struct SubImage {
    int x, y, w, h;   // where on the canvas
    uint32_t *pixels; // w * h, premultiplied BGRA, top-down
    uint32_t hash;    // of the place and pixels: the same picture read again
} SubImage;

void subimage_free(SubImage *img);

// 0xRRGGBB from Y, Cb, Cr (limited range): BT.709's (HD) or BT.601's matrix
uint32_t picsub_rgb(int y, int cb, int cr, bool bt709);

// ---------------------------------------------------------------------------
// DVD subpicture units

typedef struct SpuSetup {
    int width, height;    // the canvas, the video frame: 0 if not known
    int org_x, org_y;     // VobSub's "org": where the units' (0, 0) is on the canvas
    uint32_t palette[16]; // 0xRRGGBB
    bool have_palette;
} SpuSetup;

// VobSub's .idx text, or Matroska's S_VOBSUB CodecPrivate (the same lines): "size: 720x480", "org: x, y",
// "palette: rrggbb, ..." (16). Lines it doesn't know are passed over.
void spu_setup_parse(SpuSetup *s, const char *text, size_t n);

// One unit (its 2-byte size first): its picture, and when it shows and stops after the unit's time, in 100 ns
// (*stop -1 when it doesn't say). *forced: shown even with subtitles off (a forced start). False if it shows
// nothing or is damaged.
bool spu_decode(const SpuSetup *s, const uint8_t *d, uint32_t n, SubImage *img, int64_t *start, int64_t *stop,
                bool *forced);

// ---------------------------------------------------------------------------
// PGS

typedef struct Pgs Pgs;

Pgs *pgs_create(void);
void pgs_destroy(Pgs *p);
// Forget the epoch (reading again from elsewhere).
void pgs_reset(Pgs *p);

enum { PGS_NOTHING, PGS_SHOW, PGS_CLEAR };

// One segment (its type and body) with its time (the presentation time its display set shows at; 100 ns). When it
// ends a display set: PGS_SHOW with the picture in *img (the caller frees it) and the canvas's size, or PGS_CLEAR
// when the display set takes the picture away; *when: the display set's time.
int pgs_segment(Pgs *p, int type, const uint8_t *d, uint32_t n, int64_t pts, SubImage *img, int *canvas_w,
                int *canvas_h, int64_t *when);
