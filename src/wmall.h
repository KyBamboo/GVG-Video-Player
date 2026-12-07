// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmall.h - Windows Media Audio Lossless (WMA Lossless, "WMA 9 Lossless",
// WAVE_FORMAT 0x163) from ASF files. Microsoft never published the format:
// what wmall.c does was worked out against Windows' own WMA decoder as a
// black box, with Windows' own encoder making real streams (see
// tools/wmaprobe).
//
// The stream comes in packets of block_align bytes holding frames of
// frame_len samples (2048 at 44.1/48 kHz, 4096 at 88.2/96 kHz) that may
// continue from one packet into the next. A frame doesn't say how long it
// is: its end is found by decoding it. Each channel's samples are
// predicted by a cascade of sign-sign LMS filters (and optionally a
// multichannel one, mid/side, a fixed filter and LPC) from residues coded
// with an adaptive Golomb-Rice code, or sent as raw PCM. A seekable frame
// starts every filter afresh; the frames after it need what came before. 1
// to 8 channels, 16 to 24 bits. Not decoded (Windows doesn't either): the
// arithmetic-coding mode, frame length prefixes, and different subframe
// layouts in different channels.
#pragma once
#include "rt.h"

typedef struct WmaLlFormat {
    int rate, channels;
    int bitrate;          // bits per second (the WAVEFORMATEX's nAvgBytesPerSec * 8)
    int block_align;      // bytes in a packet
    const uint8_t *extra; // the codec data after the WAVEFORMATEX (18 bytes)
    int extra_size;
} WmaLlFormat;

typedef struct WmaLlDecoder WmaLlDecoder;

// NULL if the stream is one we don't decode; `err` says why.
WmaLlDecoder *wmall_create(const WmaLlFormat *f, char *err, size_t errcap);
void wmall_destroy(WmaLlDecoder *d);

// After a seek: whatever was pending goes, and decoding starts again at the
// first packet in which a seekable frame begins; its first frame is the
// stream's frame `frame` unless wmall_packet says otherwise.
void wmall_reset(WmaLlDecoder *d, int64_t frame);

int wmall_frame_len(const WmaLlDecoder *d);
int wmall_bits(const WmaLlDecoder *d);

// Takes the next packet (block_align bytes); NULL at the stream's end. The
// frames that begin in a packet come out of wmall_frame once the packet
// after it has come (it finishes the last of them), or the end. `first`:
// the index in the stream of the first frame that begins in this packet,
// when the caller knows it (from the packet's time), else -1; it places
// the output after a seek or a loss.
void wmall_packet(WmaLlDecoder *d, const uint8_t *data, size_t size, int64_t first);

// The next frame ready, as interleaved floats (full scale 1.0): its samples
// per channel (a frame_len, less an end skip), or -1 when none is ready. A
// frame that doesn't decode gives a frame of silence and sets *damaged;
// decoding then waits for the next seekable frame.
int wmall_frame(WmaLlDecoder *d, float *out, bool *damaged);

// Where the samples wmall_frame returned last end, counting frame k's from
// k * frame_len.
int64_t wmall_position(const WmaLlDecoder *d);

// Whether a packet says a seekable frame begins in it (the first frame that
// begins in it is then that one): where to start decoding after a seek.
bool wmall_seekable_packet(const uint8_t *data, size_t size);
