// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vorbis.h - the Vorbis I audio decoder (Xiph.Org's Vorbis I specification):
// codebooks, floors 0 and 1, residues 0-2, channel coupling, the inverse
// MDCT and the window overlap.
//
// Each audio packet yields the audio between the centres of the previous
// block and its own: (previous block size + block size) / 4 samples per
// channel, and nothing for the first packet after a reset, which only
// primes the overlap.
#pragma once
#include "rt.h"

typedef struct VorbisDecoder VorbisDecoder;

// From the identification and setup headers (the comment header isn't
// needed). On failure `err` says why.
VorbisDecoder *vorbis_create(const uint8_t *ident, size_t ident_len, const uint8_t *setup, size_t setup_len,
                             char *err, size_t errcap);
void vorbis_destroy(VorbisDecoder *d);

int vorbis_channels(const VorbisDecoder *d);
uint32_t vorbis_rate(const VorbisDecoder *d);
int vorbis_long_block(const VorbisDecoder *d); // the larger block size

// The block size of an audio packet, 0 if it isn't one (a header, or damaged).
int vorbis_packet_blocksize(const VorbisDecoder *d, const uint8_t *p, size_t n);

// Decode an audio packet into `pcm`, channels interleaved in WAVE order (see
// vorbis_channel_mask); returns the samples per channel, at most
// vorbis_long_block / 2.
int vorbis_decode(VorbisDecoder *d, const uint8_t *p, size_t n, float *pcm);

// Forget the previous block, as after a seek.
void vorbis_reset(VorbisDecoder *d);

// Speaker positions of Vorbis's channel layouts for 1-8 channels (4.3.9).
uint32_t vorbis_channel_mask(int channels);
