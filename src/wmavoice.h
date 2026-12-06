// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmavoice.h - Windows Media Audio Voice (WMA Voice, "WMA 9 Voice",
// WAVE_FORMAT 0x000a) from ASF files. Microsoft never published the format:
// what wmavoice.c does was worked out against Windows' own Voice decoder as
// a black box, with Windows' own encoder making real streams (see
// tools/wmaprobe).
//
// A CELP speech codec: mono, 8 to 22.05 kHz, 4 to 20 kbit/s. Packets of
// block_align bytes carry superframes of 480 samples (three frames of 160)
// that may continue from one packet into the next. Each frame is synthesized
// from line spectral pairs and an excitation (comfort noise, a fixed
// codebook, or pitch-predicted pulses), then postfiltered.
#pragma once
#include "rt.h"

typedef struct WmaVoiceFormat {
    int rate;
    int bitrate;          // bits per second
    int block_align;      // bytes in a packet
    const uint8_t *extra; // the codec data after the WAVEFORMATEX (46 bytes)
    int extra_size;
} WmaVoiceFormat;

typedef struct WmaVoiceDecoder WmaVoiceDecoder;

// NULL if the stream is one we don't decode; `err` says why.
WmaVoiceDecoder *wmavoice_create(const WmaVoiceFormat *f, char *err, size_t errcap);
void wmavoice_destroy(WmaVoiceDecoder *d);

// After a seek: whatever was pending goes; decoding starts again at the
// next packet in which a superframe begins, with fresh decoder state.
void wmavoice_reset(WmaVoiceDecoder *d);

// The most samples one wmavoice_frame call returns.
#define WMAVOICE_MAX_FRAME 480

// Takes the next packet (block_align bytes); NULL at the stream's end. The
// superframes that begin in a packet come out of wmavoice_frame once the
// packet that finishes the last of them has come (or the end).
void wmavoice_packet(WmaVoiceDecoder *d, const uint8_t *data, size_t size);

// The next superframe ready, as floats (full scale 1.0): its samples (480,
// or fewer when the superframe says so), or -1 when none is ready. A
// superframe that doesn't decode gives 480 samples of silence and sets
// *damaged.
int wmavoice_frame(WmaVoiceDecoder *d, float *out, bool *damaged);

// How many superframes begin in a packet (from its header), for an index
// of where they start: Windows' encoder stamps a packet with the time of
// the first that begins in it, 480 samples a superframe from the first.
int wmavoice_superframes_begun(const uint8_t *packet, size_t size);
