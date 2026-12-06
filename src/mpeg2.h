// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpeg2.h - MPEG-1 and MPEG-2 video decoder (ISO/IEC 11172-2; ITU-T H.262 |
// ISO/IEC 13818-2 Main and 4:2:2 profiles: 4:2:0 and 4:2:2, frame and field
// pictures, every prediction mode, up to 4096x4096).
//
// It takes the elementary stream a picture at a time (each piece starting
// at a start code and holding whole pictures, with any headers before them)
// and hands back frames in display order. The IDCT is the standard's
// double-precision reference transform, so pictures match the MPEG
// reference decoder (mpeg2decode -r) exactly.
#pragma once
#include "rt.h"

#define MPEG2_NO_PTS INT64_MIN

typedef struct Mpeg2Info {
    bool mpeg1;
    int width, height;           // horizontal_size and vertical_size: the picture to show
    int frame_rate_num, frame_rate_den;
    int sar_num, sar_den;        // sample aspect ratio, 0 if unknown
    int matrix;                  // matrix_coefficients (ISO/IEC 23091-2), 0 if not given
    int profile_level;           // MPEG-2's profile_and_level_indication
    bool progressive_sequence;
    int chroma_format;           // 1 4:2:0, 2 4:2:2
    int bit_rate;                // bit/s, 0 if not given
} Mpeg2Info;

typedef struct Mpeg2Picture {
    const uint8_t *plane[3]; // Y, Cb, Cr (chroma half width; 4:2:0's half height too)
    int stride[3];
    int width, height;       // as in Mpeg2Info
    int chroma_format;       // 1 4:2:0, 2 4:2:2
    int type;                // picture_coding_type: 1 I, 2 P, 3 B, 4 D
    bool progressive;        // progressive_frame (always for MPEG-1)
    bool top_field_first;
    int fields;              // how long to show it, in fields: 2, 3 (repeat_first_field), or 4 or 6 in progressive sequences
    int64_t pts;             // given with the picture's data, or MPEG2_NO_PTS
    bool damaged;            // some slices could not be decoded
} Mpeg2Picture;

typedef struct Mpeg2Decoder Mpeg2Decoder;

Mpeg2Decoder *mpeg2_create(void);
void mpeg2_destroy(Mpeg2Decoder *d);

// Forget the pictures held (after a seek): decoding starts again at the next I picture.
void mpeg2_reset(Mpeg2Decoder *d);

// Decode the pictures in data. pts belongs to the first picture that
// starts in it. False if nothing in it could be used.
bool mpeg2_decode(Mpeg2Decoder *d, const uint8_t *data, size_t size, int64_t pts);

// The next frame in display order, if one is ready; at the end of the
// stream (flush) also the last reference frame. It stays valid until the
// next call to mpeg2_decode.
bool mpeg2_output(Mpeg2Decoder *d, Mpeg2Picture *out, bool flush);

// The fields of the pictures dropped since the last call for want of the pictures they refer to (after a
// seek into an open GOP, its leading B pictures), for timing frames without timestamps.
int mpeg2_dropped_fields(Mpeg2Decoder *d);

// The sequence's properties, or NULL before its first sequence header.
const Mpeg2Info *mpeg2_info(const Mpeg2Decoder *d);
