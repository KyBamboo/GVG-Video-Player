// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpeg4.h - MPEG-4 Part 2 video decoder (Simple and Advanced Simple profile:
// DivX 4/5/6, Xvid and the like), worked out with Windows' own decoder as a
// black box (tools/mp4vprobe), as is every code table in mpeg4_tables.h.
//
// It takes a container's packets (a VOP each, or as DivX packs them, an anchor
// and a B VOP together, with an empty VOP later standing in for the one sent
// early) and hands back frames in display order. Streams using what it doesn't
// decode (static sprites, shapes other than rectangles) are refused, for
// Media Foundation to take.
#pragma once
#include "rt.h"

#define MP4V_NO_PTS INT64_MIN

typedef struct Mp4vPicture {
    const uint8_t *plane[3]; // Y, Cb, Cr (4:2:0)
    int stride[3];
    int width, height;
    int type;                // 0 I, 1 P, 2 B, 3 S, 4 a repeat (an empty VOP)
    int64_t pts;             // the earliest given with the VOPs decoded and not yet out, or MP4V_NO_PTS:
                             // timestamps in display order or in decode order both come out right
    bool damaged;            // could not be decoded whole
} Mp4vPicture;

typedef struct Mp4vInfo {
    int width, height;       // 0 until a video object layer header was read
    int par_num, par_den;
    int time_resolution;     // ticks per second
    int fixed_increment;     // ticks per VOP when the rate is fixed, else 0
    int profile;             // profile_and_level_indication, -1 if not given
    bool quarter, mpeg_quant, packed, partitioned, reversible, interlaced, gmc;
} Mp4vInfo;

typedef struct Mp4vDecoder Mp4vDecoder;

// A decoder; config is the stream's headers (MP4's decoder specific info,
// Matroska's CodecPrivate), or NULL to find them in the stream.
Mp4vDecoder *mp4v_create(const uint8_t *config, size_t size);
void mp4v_destroy(Mp4vDecoder *d);
const Mp4vInfo *mp4v_info(const Mp4vDecoder *d);

// Reads the headers in data (a packet) without decoding pictures, as at open.
void mp4v_headers(Mp4vDecoder *d, const uint8_t *data, size_t size);

// Why the stream can't be decoded here, or NULL.
const char *mp4v_unsupported(const Mp4vDecoder *d);

// Forget the frames held (after a seek): decoding starts again at the next I VOP.
void mp4v_reset(Mp4vDecoder *d);

// Decode one packet. False if nothing in it could be used.
bool mp4v_decode(Mp4vDecoder *d, const uint8_t *data, size_t size, int64_t pts);

// The next frame in display order, if one is ready; at the end of the stream
// (flush) also the last anchor. Valid until the next call to mp4v_decode.
bool mp4v_output(Mp4vDecoder *d, Mp4vPicture *out, bool flush);
