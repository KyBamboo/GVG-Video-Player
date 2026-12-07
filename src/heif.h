// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// heif.h - HEIF still pictures (ISO/IEC 23008-12): HEIC (HEVC image items, hevc_still.c) and AVIF (AV1 image items,
// the AV1 decoder): the primary item, grids of tiles, an alpha auxiliary image, the clean aperture, rotation and
// mirroring, colour as the item's colr (or else its bitstream) describes it.
#pragma once
#include "rt.h"

typedef struct HeifImage {
    uint32_t width, height;
    uint8_t *pixels;   // RGBA, straight alpha, top-down, the item's transformations applied
    char codec[8];     // "HEVC" or "AV1"
    int bit_depth;
    int tiles;         // a grid's (1 for a single picture)
    bool alpha;
    bool damaged;      // a tile that wouldn't decode is left transparent
    // its colours: an ICC profile from its colr (in the file's data), else H.273's primaries and transfer (colr
    // nclx's, else the bitstream's; 2 unspecified)
    const uint8_t *icc;
    size_t icc_size;
    int primaries, transfer;
} HeifImage;

// Whether data is an ISOBMFF file with a HEIF still-picture brand (heic, heix, mif1, avif, ...)
bool heif_is(const uint8_t *data, size_t size);
bool heif_decode(const uint8_t *data, size_t size, HeifImage *out, char *err, size_t errcap);
void heif_free(HeifImage *im);

// For tests (gvg --heif-yuv): the primary item's coded picture (a grid's first tile) as decoded, cropped to its
// conformance window: u32 width, height, bit depth, chroma format (0-3), matrix, full range, then the planes (Y, Cb,
// Cr at their own sizes; 16-bit samples above 8 bits). rt_alloc'd.
bool heif_primary_planes(const uint8_t *data, size_t size, uint8_t **out, size_t *len, char *err, size_t errcap);

// Chroma siting for upsampling: by default 4:2:0's horizontally on the left of the pixels it covers (as HEVC and AV1
// video have it), 4:2:2's in the middle; true swaps the two (for gvg --compare-image --cosited).
extern bool heif_chroma_cosited;

// A decoded picture's planes, for heif_planes_to_rgba
typedef struct HeifPlanes {
    int w, h, bits, chroma; // chroma: 0 monochrome, 1 4:2:0, 2 4:2:2, 3 4:4:4
    const void *plane[3];
    ptrdiff_t stride[3];    // in samples (16-bit ones above 8 bits)
    int matrix;             // matrix_coefficients (ISO/IEC 23091-2): 0 identity, 1 BT.709, 9 BT.2020, else BT.601
    bool full_range;
    int primaries, transfer; // what the bitstream (or colr) says of its colours (not used here)
    int chroma_pos;          // where chroma is sited: 0 the default (4:2:0 on the left, 4:2:2 in the middle), 1 in the
                             // middle, 2 on the left, 3 at the top left
} HeifPlanes;
// An AV1 sequence header's chroma_sample_position as HeifPlanes.chroma_pos
int heif_av1_chroma_pos(int chr);
// The planes as RGBA (alpha 255) at (dx, dy) of an image ow x oh (only what fits)
void heif_planes_to_rgba(const HeifPlanes *p, uint8_t *rgba, uint32_t ow, uint32_t oh, uint32_t dx, uint32_t dy);
// Colours that were multiplied by their alpha ('prem') back to straight ones
void heif_unpremultiply(uint8_t *rgba, size_t pixels);

// HEIF image sequences (23008-12 7: a 'pict' track; HEIC sequences, animated AVIF), decoded as they're shown by our
// HEVC and AV1 decoders (media_open_picture_track), an alpha auxiliary track's luma their alpha. A file shows its
// sequence when it has one and its major brand is a sequence brand ('msf1', 'hevc', 'hevx', 'avis', ...) or it
// has no primary image item; else its still (heif_decode). What shows when follows its edit list (pauses, stretches
// of the media, repeats to the track's duration, the last partly; all 1s: forever); without one, every frame,
// forever, as browsers play them.
typedef struct HeifSeq HeifSeq;
bool heif_shows_sequence(const uint8_t *data, size_t size);
HeifSeq *heif_seq_open(const wchar_t *path, char *err, size_t errcap);
void heif_seq_close(HeifSeq *s);
uint32_t heif_seq_width(const HeifSeq *s);
uint32_t heif_seq_height(const HeifSeq *s);
int heif_seq_frames(const HeifSeq *s); // what one play shows (a pause counts as one)
int heif_seq_plays(const HeifSeq *s); // 0: forever (a last partial play counts)
int heif_seq_limit(const HeifSeq *s); // frames shown in all before it comes to rest, 0: forever
const char *heif_seq_codec(const HeifSeq *s); // "HEVC" or "AV1"
int heif_seq_bit_depth(const HeifSeq *s);
bool heif_seq_alpha(const HeifSeq *s);
// Its colours' H.273 primaries and transfer (the track's colr nclx, else the bitstream's; 2 unspecified)
void heif_seq_colour(const HeifSeq *s, int *primaries, int *transfer);
// The next frame (RGBA, straight alpha, width x height; valid until the next call) and how long it shows (ms: 10 or
// less shown for 100, as browsers do); after the last, the first again. NULL if it won't decode.
const uint8_t *heif_seq_next(HeifSeq *s, int *delay_ms);
// For tests (gvg --seq-yuv): the next frame's planes as heif_primary_planes lays them out (the alpha track's with
// alpha), with its delay (ms, as the track has it) after the six u32s. rt_alloc'd; false at the end.
bool heif_seq_next_planes(HeifSeq *s, bool alpha, uint8_t **out, size_t *len, int *delay_ms);
