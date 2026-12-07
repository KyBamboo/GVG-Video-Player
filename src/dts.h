// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dts.h - DTS Coherent Acoustics core decoder, ETSI TS 102 114 clause 5 and
// Annex C.
//
// Decodes core frames into float PCM: up to 5 primary channels and LFE, with
// ADPCM, high-frequency VQ, joint intensity and sum/difference coding, and
// both 32-band filter banks. Extensions (XCH, XXCH, X96, XBR, XLL, LBR) aren't
// read: what a stream carries in them is left out, and its core plays as it
// was made to. The spec doesn't print the two VQ code books; dts_tables.h holds
// them as measured (tools/dtsprobe).
#pragma once
#include "rt.h"

#define DTS_MAX_CHANNELS 6
#define DTS_MAX_SAMPLES 4096 // per channel, per frame

typedef struct DtsHeader {
    int frame_size;  // bytes as stored
    int samples;     // per channel
    int rate;
    int amode;
    bool lfe;
    int channels;    // output channels, with the LFE
    uint32_t mask;   // speakers, in WAVE order
    int bitrate;     // kbit/s; 0: open
    bool ext_audio;  // has an extension in the frame
    bool word14;     // stored in 14 of each 16 bits
} DtsHeader;

// A core frame's header at p, in any of its four stored forms (16 or 14-bit
// words, either byte order). False if there is no frame we can decode there.
bool dts_parse_header(const uint8_t *p, size_t n, DtsHeader *h);

// An extension substream's frame at p: its size in bytes, 0 if it isn't one.
size_t dts_extension_size(const uint8_t *p, size_t n);

typedef struct DtsDecoder DtsDecoder;

// `h`: the first frame's header; frames with another layout are damage.
DtsDecoder *dts_create(const DtsHeader *h);
void dts_destroy(DtsDecoder *d);
// Forget the filters and predictors (after a seek).
void dts_reset(DtsDecoder *d);

// Decodes the frame at p (n bytes) into `out` (DTS_MAX_SAMPLES per channel,
// interleaved in WAVE order): its samples per channel, 0 if there is no whole
// frame at p. *used: bytes consumed. A damaged frame sets *damaged and comes
// out as silence of its length.
int dts_decode(DtsDecoder *d, const uint8_t *p, size_t n, size_t *used, float *out, bool *damaged);
