// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h263.h - H.263 video decoder, written from ITU-T Rec. H.263 (01/2005), and Sorenson H.263 (Flash Video's
// "Sorenson Spark"), from the SWF File Format Specification (version 19), which describes it as H.263 with its own
// picture header.
//
// H.263: the baseline syntax with the GOB layer, and the optional modes of Annex D (unrestricted vectors, both with
// and without PLUSPTYPE), F (advanced prediction: four vectors, overlapped motion compensation), G (PB-frames),
// I (advanced intra coding), J (deblocking filter), K (slices, rectangular and in any order), S (alternative inter
// VLC) and T (modified quantization), custom picture formats and clocks (PLUSPTYPE). Streams using the other modes
// (arithmetic coding, reference picture selection, scalability, resampling, reduced-resolution update, independent
// segments, Annexes U and V) are refused, saying which.
//
// Sorenson H.263: versions 0 and 1 (its escape codes), arbitrary sizes, I, P and disposable P frames, unrestricted
// vectors over picture edges and four vectors per macroblock always allowed.
#pragma once
#include "rt.h"

#define H263_NO_PTS INT64_MIN

typedef enum H263Flavour {
    H263_PLAIN,    // ITU-T H.263 (also MPEG-4 Part 2's short header, which is H.263's baseline)
    H263_SORENSON, // Flash Video's codec 2
} H263Flavour;

typedef struct H263Picture {
    const uint8_t *plane[3]; // Y, Cb, Cr (4:2:0)
    int stride[3];
    int width, height;       // the picture's size (the decoded area is that rounded up to 16)
    int type;                // 0 I, 1 P, 2 the B picture of a PB-frame, 3 a disposable P (Sorenson)
    int64_t pts;             // the packet's timestamp; a PB-frame's B picture before it by TRD - TRB clock ticks
    bool damaged;            // could not be decoded whole (what was lost is copied from the picture before)
} H263Picture;

typedef struct H263Info {
    int width, height;       // 0 until a picture header was read
    int par_num, par_den;    // pixel aspect ratio (12:11 for the standard formats)
    int clock_num, clock_den; // the picture clock: clock_num / clock_den ticks a second (TR counts them)
    int version;             // Sorenson: 0 or 1
    uint32_t modes;          // the optional modes seen (H263_MODE_*), for messages
} H263Info;

#define H263_MODE_UMV (1u << 0)  // Annex D
#define H263_MODE_AP (1u << 1)   // Annex F
#define H263_MODE_PB (1u << 2)   // Annex G
#define H263_MODE_AIC (1u << 3)  // Annex I
#define H263_MODE_DF (1u << 4)   // Annex J
#define H263_MODE_SS (1u << 5)   // Annex K
#define H263_MODE_AIV (1u << 6)  // Annex S
#define H263_MODE_MQ (1u << 7)   // Annex T
#define H263_MODE_PLUS (1u << 8) // PLUSPTYPE pictures

typedef struct H263Decoder H263Decoder;

H263Decoder *h263_create(H263Flavour flavour);
void h263_destroy(H263Decoder *d);
const H263Info *h263_info(const H263Decoder *d);

// Why the last picture could not be decoded at all (a mode we don't decode, a damaged header), or NULL.
const char *h263_unsupported(const H263Decoder *d);

// Forget the reference picture (after a seek): decoding starts again at the next I picture.
void h263_reset(H263Decoder *d);

// Decode a packet: one picture (H.263: every picture whose start code it holds). False if nothing in it could be used.
bool h263_decode(H263Decoder *d, const uint8_t *data, size_t size, int64_t pts);

// The next picture in display order, if one is ready. Valid until the next call to h263_decode.
bool h263_output(H263Decoder *d, H263Picture *out);

// Whether a packet starts with a picture of the flavour (a picture start code and a plausible header).
bool h263_probe(H263Flavour flavour, const uint8_t *data, size_t size);
