// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmapro.h - Windows Media Audio Professional (WMA Pro, "WMA 9/10 Pro",
// WAVE_FORMAT 0x162) from ASF files. Microsoft never published the format:
// what wmapro.c does was worked out against Windows' own WMA decoder as a
// black box (see wmapro_tables.h and tools/wmaprobe).
//
// The stream comes in packets of block_align bytes holding frames of
// frame_len samples (2048 at 44.1/48 kHz, 4096 at 88.2/96 kHz) that may
// continue from one packet into the next. A frame splits each channel into
// subframes (MDCT blocks) of frame_len down to frame_len / 16 samples; the
// coefficients come four, two or one at a time from vector codes and then as
// run/level codes, scaled by a quantiser step and per-band scale factors.
// Channels are coded in groups, through a mid/side pair transform or a
// rotation matrix. 1 to 8 channels, 16 or 24 bits. WMA 10 Pro's low bit rate
// extension, at 44.1 and 48 kHz in stereo (the encoder's 16 types there): the
// subframes' extended headers fill the block above the core with copies of it
// and noise. The 32 kHz, 32 kbit/s scheme (codec data 0x20c6): a mono core,
// a high band copied up from it, and stereo made from the mono with
// per-band level, coherence and phase. Exact in whole frames; frames whose
// high band comes as time envelopes (near transients) keep the last high
// band, and the stereo differs from Windows' around transients. Not done: a
// subframe mode marked by a header bit, which Windows' encoder uses now and
// then for sharp transients (never seen in real music): a frame using it
// decodes as silence.
#pragma once
#include "rt.h"

typedef struct WmaProFormat {
    int rate, channels;
    int bitrate;          // bits per second (the WAVEFORMATEX's nAvgBytesPerSec * 8)
    int block_align;      // bytes in a packet
    const uint8_t *extra; // the codec data after the WAVEFORMATEX (18 bytes)
    int extra_size;
} WmaProFormat;

typedef struct WmaProDecoder WmaProDecoder;

// NULL if the stream is one we don't decode; `err` says why.
WmaProDecoder *wmapro_create(const WmaProFormat *f, char *err, size_t errcap);
void wmapro_destroy(WmaProDecoder *d);

// After a seek: the next packet starts afresh, and the first frame that
// begins in it is the stream's frame `frame` (wmapro_frames_begun counts
// them). That frame has no overlap before it, so its output is dropped.
void wmapro_reset(WmaProDecoder *d, int64_t frame);

int wmapro_frame_len(const WmaProDecoder *d);
int wmapro_max_samples(const WmaProDecoder *d); // per channel, out of one wmapro_frame
// Frames to decode before a seek target: the frame dropped after a reset and the overlap (2), or with the 32 kHz low
// bit rate scheme up to the key frame its stereo needs (12).
int wmapro_preroll_frames(const WmaProDecoder *d);

// Takes the next packet (block_align bytes); its frames then come from
// wmapro_frame.
void wmapro_packet(WmaProDecoder *d, const uint8_t *data, size_t size);

// Decodes the packet's next frame (the one finished in it first, then those
// that begin in it) into interleaved float samples (full scale 1.0) and
// returns how many per channel, or -1 when the packet has none left. A frame
// gives the samples it completes, from where the frame before stopped to
// half its longest last subframe before its end (the rest waits for the next
// frame's overlap), less what its start and end skips say. A damaged frame
// gives silence and sets *damaged.
int wmapro_frame(WmaProDecoder *d, float *out, bool *damaged);

// Where the samples wmapro_frame returned last end, counting frame k's
// samples from k * frame_len (so the stream's output, after its first
// frame's start skip of a frame, starts at frame_len): frame k's samples end
// at k * frame_len + frame_len * 3 / 2 - (its longest last subframe) / 2,
// less an end skip. For timing.
int64_t wmapro_position(const WmaProDecoder *d);

// How many frames begin in a packet (frames that run on into the next
// packet included): for an index to seek with.
int wmapro_frames_begun(const WmaProDecoder *d, const uint8_t *data, size_t size);
