// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// flac.h - FLAC decoder (RFC 9639): the frames of a FLAC stream.
//
// Decodes frame headers (checked with their CRC-8), CONSTANT, VERBATIM,
// FIXED and LPC subframes with wasted bits, partitioned Rice residuals
// (4- and 5-bit parameters, escapes) and left/side, side/right and
// mid/side stereo, then checks the frame's CRC-16. Output is the exact
// integer samples, interleaved.
//
// Not handled: 32-bit streams that use stereo decorrelation (their side
// channel needs 33 bits).
#pragma once
#include "rt.h"

#define FLAC_MAX_BLOCK 65536
#define FLAC_MAX_CHANNELS 8

typedef struct FlacInfo { // STREAMINFO (RFC 9639 8.2)
    int min_block, max_block; // samples
    int min_frame, max_frame; // bytes, 0 if unknown
    int sample_rate, channels, bits;
    uint64_t total_samples; // 0 if unknown
} FlacInfo;

bool flac_parse_streaminfo(const uint8_t *p, size_t size, FlacInfo *out);

typedef struct FlacFrame {
    uint64_t first_sample; // position in the stream of the frame's first sample
    int block_size, sample_rate, channels, bits;
    int assignment; // channel assignment code: 0-7 independent, 8 left/side, 9 side/right, 10 mid/side
    bool variable;  // variable block size stream (the header codes a sample number)
} FlacFrame;

// Parse a frame header at p (its CRC-8 must match); returns its length in
// bytes, or 0 if there is no valid header there. Values the header leaves
// to STREAMINFO come from info.
int flac_frame_header(const uint8_t *p, size_t avail, const FlacInfo *info, FlacFrame *f);

typedef struct FlacDecoder FlacDecoder;

FlacDecoder *flac_create(const FlacInfo *info);
void flac_destroy(FlacDecoder *d);

typedef enum FlacResult {
    FLAC_OK,
    FLAC_NEED_DATA, // the frame goes on past avail
    FLAC_BAD_FRAME, // no valid frame here, or its data or CRC-16 is wrong (*size is still set if known)
} FlacResult;

// Decode the frame starting at data. On FLAC_OK, *size is its length and
// out (room for FLAC_MAX_BLOCK * channels) holds block_size * channels
// samples, interleaved (FLAC's channel order is WAVE's). The channel count
// must be STREAMINFO's.
FlacResult flac_decode_frame(FlacDecoder *d, const uint8_t *data, size_t avail, FlacFrame *f, size_t *size,
                             int32_t *out);
