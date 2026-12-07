// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// pcm.h - uncompressed audio: what its samples look like, and turning them
// into the interleaved float the player takes.
//
// A container describes its track with a PcmFormat, whichever way the file
// says it (a WAVEFORMATEX, a QuickTime sound description, a DVD packet
// header...): media_pcm.c for files that are nothing but audio, media_track.c
// for tracks of the others.
#pragma once
#include "rt.h"
#include <mmreg.h>

#define PCM_MAX_CHANNELS 8

typedef enum PcmKind {
    PCM_INT,   // signed integers, left-justified in their containers
    PCM_UINT,  // offset binary, 8-bit WAV's
    PCM_FLOAT, // IEEE 754, in 4 or 8 bytes
    PCM_ALAW,  // ITU-T G.711, a byte each
    PCM_MULAW,
    PCM_DVD20, // DVD-Video's groups of two frames: the top 16 bits of each sample, then the low bits (see pcm.c)
    PCM_DVD24,
} PcmKind;

typedef struct PcmFormat {
    uint8_t kind;
    uint8_t bytes;                     // a sample's container (not for the DVD groups)
    uint8_t bits;                      // significant bits, for the log
    bool big_endian;
    uint8_t channels;                  // output channels
    uint8_t stored;                    // samples in a frame of the stream (Blu-ray stores an even number)
    uint8_t order[PCM_MAX_CHANNELS];   // each output channel's place in a frame
    uint32_t rate;
    uint32_t mask;                     // speakers of the output channels, in WAVE order
} PcmFormat;

// Fills in what follows from kind, bytes and channels: as many samples stored
// as there are channels, in order, and the usual speakers for that many.
void pcm_finish(PcmFormat *f);

// The smallest whole piece of the stream, and the frames in it (2 in DVD's groups).
uint32_t pcm_block_bytes(const PcmFormat *f);
uint32_t pcm_block_frames(const PcmFormat *f);

// `blocks` blocks into frames * channels floats, full scale 1.0, not clipped.
// Stored infinities and NaNs (in float files) come out as 0.
void pcm_decode(const PcmFormat *f, const uint8_t *src, size_t blocks, float *dst);

// A WAVEFORMAT, WAVEFORMATEX or WAVEFORMATEXTENSIBLE as RIFF and the
// containers derived from it hold it (big-endian in RIFX files). False if it
// isn't uncompressed audio we read.
bool pcm_from_wave(const uint8_t *w, size_t n, bool big_endian, PcmFormat *f);

// A sample layout by its AIFC or QuickTime name; fills kind, bytes, bits and
// big_endian (bits: the file's sample size, for the names that don't say).
bool pcm_layout_by_name(const uint8_t *name, int bits, PcmFormat *f);

// The codec's name for the player.
const char *pcm_name(const PcmFormat *f);

// What pcm_decode's output is.
void pcm_output_format(const PcmFormat *f, WAVEFORMATEXTENSIBLE *w);
