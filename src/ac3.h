// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ac3.h - AC-3 (Dolby Digital) and E-AC-3 (Dolby Digital Plus) decoder,
// ATSC A/52:2018 and its Annex E.
//
// Decodes syncframes into float PCM: bit stream information, exponents,
// the parametric bit allocation (exact integer arithmetic, as specified),
// mantissas, channel coupling, rematrixing, dynamic range control and the
// block-switched IMDCT with the KBD window; for E-AC-3 also frames of 1, 2,
// 3 or 6 blocks, frame-level strategies, spectral extension, the adaptive
// hybrid transform (vector and gain-adaptive quantization) and dependent
// substreams carrying channels beyond 5.1. Output channels follow the
// WAVEFORMATEXTENSIBLE order of the channel mask chosen at creation.
#pragma once
#include "rt.h"

#define AC3_MAX_CHANNELS 16
#define AC3_MAX_SAMPLES 1536 // per channel, per access unit

typedef struct Ac3Header {
    bool eac3;
    int bsid;        // bit stream identification: up to 8 for AC-3, 11 to 16 for E-AC-3
    int strmtyp;     // E-AC-3: 0 independent, 1 dependent, 2 independent converted from AC-3
    int substreamid; // E-AC-3
    int sample_rate; // Hz
    int frame_size;  // bytes
    int blocks;      // audio blocks of 256 samples
    int acmod;       // audio coding mode (channel layout)
    bool lfe;
    int channels;    // channels to output (for an access unit: with its dependent substreams)
    uint32_t mask;   // WAVEFORMATEXTENSIBLE speaker positions
    int bitrate;     // kbit/s
} Ac3Header;

// Reads one syncframe's header from at least 8 bytes at p. False if there
// is no valid AC-3 or E-AC-3 syncframe there.
bool ac3_parse_header(const uint8_t *p, size_t n, Ac3Header *h);

// An access unit: an independent syncframe and the substreams that follow
// it up to the next independent substream 0. Fills h for the whole unit
// (channels and mask include dependent substreams' channels; eac3 is set if
// any of its frames is E-AC-3, and bitrate counts them all) and returns its
// size in bytes, or 0 if p doesn't start a complete unit within n bytes.
size_t ac3_parse_unit(const uint8_t *p, size_t n, Ac3Header *h);

typedef struct Ac3Decoder Ac3Decoder;

// `mask`: the speaker layout to output (from the first unit). Units of
// another layout are placed into it: missing speakers are silent.
Ac3Decoder *ac3_create(uint32_t mask);
void ac3_destroy(Ac3Decoder *d);
// Forget the overlap state (after a seek).
void ac3_reset(Ac3Decoder *d);
// Output level. Dialogue is normalised to `dialogue_db` below full scale
// from the stream's dialnorm (0: leave levels alone). With `heavy`, the
// heavy compression word (compr) is used where the stream has one, as
// louder reproduction needs; else dynrng, of which drc_scale (0..1) is
// applied. Default: dialogue at -20 dB, heavy, full dynrng - the level
// Windows' own decoder plays at.
void ac3_set_output(Ac3Decoder *d, float dialogue_db, bool heavy, float drc_scale);

// Decodes the access unit at p (n bytes). Output runs one unit behind, so
// that transient pre-noise processing (E.3.7) can still rework the audio
// before a transient: `out` (AC3_MAX_SAMPLES per output channel, interleaved
// in the output layout) receives the PREVIOUS unit, and the return value is
// its samples per channel (0 for the first unit after creation or a reset).
// *used: bytes consumed; 0 if there is no complete unit at p. A damaged unit
// sets *damaged and comes out as silence of its length.
int ac3_decode(Ac3Decoder *d, const uint8_t *p, size_t n, size_t *used, float *out, bool *damaged);
// The last unit, still held back: at the end of the stream.
int ac3_flush(Ac3Decoder *d, float *out);
