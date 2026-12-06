// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw.h - software HEVC picture reconstruction: the Main and Main 10
// profiles and the range extensions' (monochrome, 4:2:0, 4:2:2 and 4:4:4
// at up to 16 bits; samples above 8 bits are 16-bit words).
//
// media_hevc.c owns the bitstream, picture order counts and the decoded
// picture buffer; this decoder turns the slice segments of one picture into
// pixels: CABAC parsing, intra/inter prediction, inverse transforms,
// deblocking and SAO. It is written to be bit-exact with the standard, which
// `gvg --hevc-compare` checks against the GPU's decoder.
#pragma once
#include "hevc.h"

typedef struct HevcColMv HevcColMv;

#define HEVC_SW_DONE 0x7fffffff // HevcSwFrame.progress of a finished picture

typedef struct HevcSwFrame {
    uint8_t *plane[3]; // Y, Cb, Cr: bytes, or 16-bit words when either bit depth is above 8
    int stride[3];     // in samples
    int width, height; // luma samples
    int bit_depth[2];  // luma, chroma
    int bps;           // bytes per sample: 1 or 2
    int chroma;        // chroma_format_idc: 0 (monochrome: 4:2:0 planes of mid-gray), 1, 2 or 3
    int sx, sy;        // chroma planes' subsampling: log2 SubWidthC, SubHeightC
    bool rgb;          // 4:4:4 coded as G, B, R (matrix_coeffs 0)
    int32_t poc;
    HevcColMv *col; // motion kept for temporal MV prediction (one entry per 16x16)
    int col_stride;
    // For display: NV12 (luma is plane[0]) or, above 8 bits, P010 (samples
    // in the top bits of 16) with a luma copy of its own; 4:2:2 and 4:4:4
    // chroma averaged down to 4:2:0, RGB turned into BT.709 YCbCr.
    uint8_t *out_y, *out_uv;
    int out_pitch;    // bytes, of both
    int32_t progress; // CTB rows final so far, HEVC_SW_DONE when finished (atomic)
} HevcSwFrame;

// The reference picture set of the current picture as frames (8.3.2).
// A NULL frame is a missing reference; the decoder substitutes a gray one.
typedef struct HevcSwRps {
    HevcSwFrame *st_before[HEVC_MAX_DPB], *st_after[HEVC_MAX_DPB], *lt_curr[HEVC_MAX_DPB];
    int32_t poc_before[HEVC_MAX_DPB], poc_after[HEVC_MAX_DPB], poc_lt[HEVC_MAX_DPB];
    int n_before, n_after, n_lt;
} HevcSwRps;

typedef struct HevcSwNal {
    const uint8_t *data; // escaped NAL unit, header included
    size_t size;
} HevcSwNal;

// One picture to decode. The parameter sets, reference picture set and NAL
// units are copied, so the caller may reuse them once hevc_sw_submit returns.
// `out` and the reference frames must stay alive until `done` is called.
typedef struct HevcSwPicture {
    const HevcParams *ps;
    int pps_id; // of the picture's slices
    int32_t poc;
    HevcSwFrame *out;
    const HevcSwRps *rps;
    const HevcSwNal *nals;
    int nal_count;
    bool display;                      // also fill out->out_y/out_uv
    void (*done)(void *user, int tag); // called on the decoding thread once `out` is finished
    void *user;
    int tag;
} HevcSwPicture;

typedef struct HevcSwDecoder HevcSwDecoder;

// Frame threading: every worker thread decodes a picture of its own, and
// waits for just the rows of the reference pictures that it reads.
// threads <= 0 means one per processor; 1 decodes on the calling thread.
HevcSwDecoder *hevc_sw_create(int threads);
void hevc_sw_destroy(HevcSwDecoder *dec); // finishes pictures in flight first
int hevc_sw_threads(const HevcSwDecoder *dec);

// Start decoding a picture; blocks while every worker is busy.
void hevc_sw_submit(HevcSwDecoder *dec, const HevcSwPicture *pic);
// Whether a picture can be submitted without waiting.
bool hevc_sw_worker_idle(HevcSwDecoder *dec);
// Whether the picture decoding into f is finished, and waiting for it.
bool hevc_sw_finished(const HevcSwFrame *f);
void hevc_sw_wait(const HevcSwFrame *f);

HevcSwFrame *hevc_sw_frame_alloc(const HevcSps *sps);
void hevc_sw_frame_free(HevcSwFrame *f);
