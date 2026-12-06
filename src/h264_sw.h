// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw.h - software H.264 picture reconstruction (4:2:0, 4:2:2, 4:4:4
// and monochrome, lossless too, 8 to 14 bits: samples above 8 bits are
// 16-bit words; progressive frames, and the field pictures and MBAFF frames
// of interlaced video).
//
// media_h264.c owns the bitstream, picture order counts, reference marking
// and output order; this decoder turns the slices of one picture into
// pixels: CAVLC/CABAC parsing, intra/inter prediction (including direct
// modes and weighted prediction), inverse transforms and deblocking. It is
// written to be bit-exact with the standard, which `gvg --compare` checks
// against the GPU's decoder.
#pragma once
#include "h264.h"

#define H264_SW_DONE 0x7fffffff // H264SwFrame.progress of a finished picture

// A picture's structure, and which fields of a frame are references: a field, or both (the frame)
enum { H264_SW_TOP = 1, H264_SW_BOTTOM = 2, H264_SW_FRAME = 3 };

typedef struct H264ColMv H264ColMv;

typedef struct H264SwFrame {
    uint8_t *plane[3]; // Y, Cb, Cr: bytes, or 16-bit words when either bit depth is above 8
    int stride[3];     // in samples
    int width, height; // luma samples
    int bit_depth[2];  // luma, chroma (h264_chroma_depth)
    int bps;           // bytes per sample: 1 or 2
    int chroma;        // chroma_format_idc: 1 4:2:0; 2 4:2:2 (chroma planes of full height); 3 4:4:4 (chroma planes
                       // of the luma's size); 0 monochrome (4:2:0 planes of mid-gray, which decoding never writes)
    bool interlaced;   // !frame_mbs_only_flag: for display, chroma is averaged down within each field
    bool rgb;          // 4:4:4 coded as G, B, R (matrix_coefficients 0): for display, turned into BT.709 YCbCr
    // For display: NV12 (luma is plane[0], unless rgb) or, above 8 bits, P010 (samples in the top bits of 16) with
    // a luma copy of its own; 4:2:0 whatever the chroma.
    uint8_t *out_y, *out_uv;
    int out_pitch;     // bytes, of both
    H264ColMv *col;    // motion per 4x4 block, for direct prediction by later pictures: the frame's, or
                       // (decoded as fields) the top field's rows, then the bottom field's; with separate colour
                       // planes, each plane's in turn (planes)
    uint32_t id;       // unique per decoded frame
    bool fields;       // decoded as two field pictures
    uint8_t *mb_field; // decoded as a frame: each macroblock's mb_field_decoding_flag (MBAFF), 0 otherwise (per plane)
    int planes;        // 3 with separate colour planes (each coded as a monochrome picture of its own), else 1
    int32_t poc;       // PicOrderCnt of the frame (the smaller of its fields')
    int32_t poc_field[2]; // TopFieldOrderCnt, BottomFieldOrderCnt
    int32_t progress;  // frame macroblock rows final so far, H264_SW_DONE when finished (atomic)
    int32_t field_progress[2]; // the same in each field's macroblock rows (atomic)
} H264SwFrame;

// A reference frame (or field pair, or field) as the decoded picture buffer holds it (8.2.4.1).
typedef struct H264SwRef {
    H264SwFrame *frame; // shared by non-existing frames; NULL if missing (a gray frame stands in)
    uint32_t frame_num;
    bool long_term;
    int32_t long_term_idx;
    int32_t poc;          // of the frame: the smaller of its reference fields'
    uint8_t fields;       // which fields are references: H264_SW_TOP, H264_SW_BOTTOM or both (H264_SW_FRAME)
    int32_t poc_field[2]; // TopFieldOrderCnt, BottomFieldOrderCnt
} H264SwRef;

typedef struct H264SwNal {
    const uint8_t *data; // escaped NAL unit, header included
    size_t size;
} H264SwNal;

// One picture to decode. Parameter sets, references and NAL units are
// copied, so the caller may reuse them once h264_sw_submit returns. `out`
// and the reference frames must stay alive until `done` is called.
typedef struct H264SwPicture {
    const H264Params *ps;
    int pps_id;
    int structure;      // H264_SW_FRAME, or the field (decoded into every other line of `out`)
    bool second_field;  // a field that completes its frame (the other decoded before it)
    int32_t poc;        // PicOrderCnt of the current picture (a field: its own)
    int32_t poc_field[2]; // the frame's TopFieldOrderCnt and BottomFieldOrderCnt, as far as decoded
    uint32_t frame_num; // of the current picture
    H264SwFrame *out;
    const H264SwRef *refs; // every reference frame in the DPB before this picture
    int ref_count;
    const H264SwNal *nals;
    int nal_count;
    bool display;                      // also fill out->out_y/out_uv
    void (*done)(void *user, int tag); // called on the decoding thread once `out` is finished
    void *user;
    int tag;
} H264SwPicture;

typedef struct H264SwDecoder H264SwDecoder;

// threads <= 0 means one per processor; 1 decodes on the calling thread.
H264SwDecoder *h264_sw_create(int threads);
void h264_sw_destroy(H264SwDecoder *dec); // finishes pictures in flight first
int h264_sw_threads(const H264SwDecoder *dec);
void h264_sw_submit(H264SwDecoder *dec, const H264SwPicture *pic);
bool h264_sw_worker_idle(H264SwDecoder *dec);
bool h264_sw_finished(const H264SwFrame *f);
void h264_sw_wait(const H264SwFrame *f);

// A first field that won't get its second: once it is decoded, the frame counts as finished.
void h264_sw_end_field(H264SwFrame *f, int structure);

H264SwFrame *h264_sw_frame_alloc(const H264Sps *sps);
void h264_sw_frame_free(H264SwFrame *f);

// Developer check (gvg --compare --16bit): decode 8-bit streams in 16-bit
// samples too, so the deeper code is tested against the 8-bit conformance
// streams. Set before any frame is allocated.
extern bool h264_sw_force_16bit;
