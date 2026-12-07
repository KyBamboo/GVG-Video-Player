// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// opus.h - Opus packets (RFC 6716): the table of contents, the ways frames
// are packed into a packet, and decoding them to 48 kHz PCM.
//
// Frames are SILK (speech, 8-16 kHz internally; silk.c), CELT (music, full
// band; celt.c) or hybrid (SILK below 8 kHz, CELT above). Switches between
// modes are smoothed as the reference decoder does it, including the
// redundant CELT frames an encoder may add around them.
#pragma once
#include "rt.h"
#include "silk.h"
#include "celt.h"

#define OPUS_MAX_FRAMES 48
#define OPUS_MAX_SAMPLES 5760 // 120 ms at 48 kHz, the most a packet holds

typedef struct OpusPacket {
    int toc;
    int count; // frames
    const uint8_t *frame[OPUS_MAX_FRAMES];
    int size[OPUS_MAX_FRAMES];
    int frame_samples; // per frame, at 48 kHz
} OpusPacket;

typedef struct OpusDecoder {
    int channels; // output channels, 1 or 2
    SilkDecoder silk;
    CeltDecoder celt;
    int prev_mode; // 0 before the first packet
    bool prev_redundancy;
    int mode, bandwidth, frame_size, stream_channels; // of the current packet
    int silk_rate, silk_channels; // SILK's settings, kept for concealment
    int16_t pcm16[2880 * 2]; // one SILK frame of up to 60 ms
} OpusDecoder;

// Split a packet into its frames (3.2); false if it's malformed.
bool opus_parse(const uint8_t *data, size_t len, OpusPacket *p);

// Samples per channel of a packet at 48 kHz, 0 if it's malformed.
int opus_packet_samples(const uint8_t *data, size_t len);

void opus_init(OpusDecoder *d, int channels);

// Decode a packet into `pcm`, `channels` interleaved; returns the samples
// per channel (up to OPUS_MAX_SAMPLES), or -1 if the packet is malformed.
int opus_decode(OpusDecoder *d, const uint8_t *data, size_t len, float *pcm);
