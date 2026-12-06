// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wma.h - Windows Media Audio 2 ("WMA Standard", WAVE_FORMAT 0x161) and its
// predecessor WMA 1 (0x160) from ASF files. Microsoft never published the
// format: what wma.c does was worked out against Windows' own WMA decoder as
// a black box (see wma_tables.h).
//
// The stream comes in superframes of block_align bytes. A superframe holds
// frames of frame_len samples (2048 at 32-48 kHz), and with the bit
// reservoir a frame may begin in one superframe and end in the next. Each
// frame is a run of MDCT blocks of 2048 down to 128 samples with sine
// windows; the coefficients are run/level coded and scaled by per-band
// exponents (AAC's scalefactor code, or ten line spectral pairs at low
// rates) and a gain, with mid/side stereo. At low bit rates the high bands
// may be sent as noise levels instead (noise coding): that noise is ours,
// so such streams match Windows' output in level and spectrum there, not
// sample for sample. WMA 1 has no superframes: each block_align bytes are
// one frame of a single block.
#pragma once
#include "rt.h"

typedef struct WmaFormat {
    int tag;              // 0x160 (WMA 1) or 0x161 (WMA 2)
    int rate, channels;   // 1 or 2 channels
    int bitrate;          // bits per second (the WAVEFORMATEX's nAvgBytesPerSec * 8)
    int block_align;      // bytes in a superframe (WMA 1: a frame)
    const uint8_t *extra; // the codec data after the WAVEFORMATEX (WMA 1: 4 bytes, 2: 10)
    int extra_size;
} WmaFormat;

typedef struct WmaDecoder WmaDecoder;

// NULL if the stream is one we don't decode; `err` says why.
WmaDecoder *wma_create(const WmaFormat *f, char *err, size_t errcap);
void wma_destroy(WmaDecoder *d);

// After a seek: the next superframe starts afresh.
void wma_reset(WmaDecoder *d);

int wma_frame_len(const WmaDecoder *d);

// Whether the stream comes in superframes (the bit reservoir); else every
// block_align bytes are one frame.
bool wma_superframes(const WmaDecoder *d);

// Frames of output dropped at the stream's start (1, or 2 after a priming
// frame), once the first superframe is decoded.
int wma_start_drop(const WmaDecoder *d);
int wma_max_samples(const WmaDecoder *d); // per channel, out of one superframe

// Decodes one superframe into interleaved float samples (full scale 1.0) and
// returns how many per channel: the frames that end in it. As Windows'
// decoder does, a stream's first frame of output is dropped (it holds only
// the first block's ramp), and so is the frame before it when it is the
// encoder's empty priming frame (every channel coded, nothing in it); after
// wma_reset, the first frame. Damaged data decodes as silence of the
// frames' length and sets *damaged.
int wma_decode(WmaDecoder *d, const uint8_t *data, size_t size, float *out, bool *damaged);
