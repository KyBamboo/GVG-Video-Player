// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc3.h - VC-3 (Avid DNxHD and DNxHR), written from SMPTE ST 2019-1:2026: every compression ID of the HD profile
// (1235 to 1260) and the HR profile (1270 to 1274, 1300, 1301): 4:2:2, 4:2:0, 4:4:4 and RGB at 8, 10 and 12 bits,
// with alpha (DCT-coded, or 1270's lossless run-length coding). A frame is one coding unit, or two (interlaced: a
// field each; 1260 codes both fields in one); every frame is a key frame.
#pragma once
#include "rt.h"

typedef struct Vc3Info {
    uint32_t cid;      // compression ID
    int hvn;           // header version
    int width, height; // the picture's (a frame's: both fields)
    int mb_width;      // macroblocks across
    int mb_rows;       // rows of them in a coding unit (a field's, interlaced)
    int chroma;        // 1 4:2:0, 2 4:2:2, 3 4:4:4
    int bits;          // 8, 10 or 12: the depth the quantization range is for (QRID 1, 2, 3)
    bool rgb;          // R, G, B (else Y, Cb, Cr)
    bool alpha;        // an alpha channel follows each row's macroblocks
    bool rle_alpha;    // 1270's lossless alpha, else DCT-coded
    bool interlaced;   // source scan: interlaced
    bool fields;       // two coding units, a field each (the first the top field), else one
    int clv;           // colour volume: 0 BT.709, 1 BT.2020, 2 BT.2020 constant luminance, 3 said elsewhere
    uint32_t par_num, par_den; // pixel aspect ratio (0 if not said)
    size_t second;     // fields: where the second coding unit starts
} Vc3Info;

// What a frame's (first) coding unit says of it; false if it isn't one we know (header version 1 to 5, a known
// compression ID). size: the bytes there.
bool vc3_frame_info(const uint8_t *data, size_t size, Vc3Info *info);

// A coding unit's size, from its header (size: the bytes there, the header's at least): as the header says (CUS,
// header version 5), else the HD profile's fixed size for its compression ID, else the HR profile's for its raster
// (Formula 9.1); 0 if nothing says (VBR before header version 5) or it isn't a coding unit's header. last_row (if
// not NULL): where its last row of macroblocks starts, as far as the header's row table says, for finding the
// unit's end by looking for the next header.
size_t vc3_unit_size(const uint8_t *data, size_t size, size_t *last_row);

// Where a frame's samples go: 16-bit planes of `depth` bits (8 to 16) sized for whole macroblocks, mb_width * 16
// across (4:2:2 and 4:2:0 chroma: half that) and mb_rows * 16 down (twice that for fields; 4:2:0 chroma: half).
// plane: Y, Cb, Cr or R, G, B, then alpha (NULL: not wanted).
typedef struct Vc3Planes {
    uint16_t *plane[4];
    ptrdiff_t stride[4]; // samples
    int depth;
} Vc3Planes;

typedef struct Vc3Decoder Vc3Decoder;

// threads: how many to decode a frame's rows on (this one included); 0 or less: one per processor
Vc3Decoder *vc3_create(int threads);
void vc3_destroy(Vc3Decoder *d);

// Decodes a frame (as vc3_frame_info read it). Returns the number of macroblock rows whose bits ran out or made no
// sense (left mid grey; 0 if the frame was read cleanly), or -1 if the frame can't be decoded at all.
int vc3_decode(Vc3Decoder *d, const Vc3Info *in, const uint8_t *data, size_t size, const Vc3Planes *out);

#ifdef VC3_TEST
// Test builds: the coefficients going into the inverse transform of each block, in the order and form of the SMPTE
// reference decoder's diagnostic output (RP 2019-2 6.3.1: bitstream order), are written here when it's set.
extern int16_t *vc3_test_dct;
extern uint8_t *vc3_test_acf; // each macroblock's ACF flag (2 if vc3_test_noacf left it unconverted)
extern int vc3_test_noacf;
#endif
