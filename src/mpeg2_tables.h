// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpeg2_tables.h - the variable-length codes and fixed tables of MPEG-1 and
// MPEG-2 video (ISO/IEC 11172-2 Annex B; ITU-T H.262 | ISO/IEC 13818-2
// Annex B), as code strings that mpeg2.c turns into lookup tables. Spaces
// in a code are only for reading.
#pragma once
#include <stdint.h>

typedef struct Mpeg2Code {
    const char *code;
    int16_t value;
} Mpeg2Code;

// Table B.1: macroblock_address_increment. 34: macroblock_escape (+33),
// 35: macroblock_stuffing (MPEG-1).
static const Mpeg2Code mpeg2_mba[] = {
    { "1", 1 },              { "011", 2 },            { "010", 3 },            { "0011", 4 },
    { "0010", 5 },           { "0001 1", 6 },         { "0001 0", 7 },         { "0000 111", 8 },
    { "0000 110", 9 },       { "0000 1011", 10 },     { "0000 1010", 11 },     { "0000 1001", 12 },
    { "0000 1000", 13 },     { "0000 0111", 14 },     { "0000 0110", 15 },     { "0000 0101 11", 16 },
    { "0000 0101 10", 17 },  { "0000 0101 01", 18 },  { "0000 0101 00", 19 },  { "0000 0100 11", 20 },
    { "0000 0100 10", 21 },  { "0000 0100 011", 22 }, { "0000 0100 010", 23 }, { "0000 0100 001", 24 },
    { "0000 0100 000", 25 }, { "0000 0011 111", 26 }, { "0000 0011 110", 27 }, { "0000 0011 101", 28 },
    { "0000 0011 100", 29 }, { "0000 0011 011", 30 }, { "0000 0011 010", 31 }, { "0000 0011 001", 32 },
    { "0000 0011 000", 33 }, { "0000 0001 000", 34 }, { "0000 0001 111", 35 }, { NULL, 0 },
};

// macroblock_type flags
#define MB_QUANT 1
#define MB_FORWARD 2
#define MB_BACKWARD 4
#define MB_PATTERN 8
#define MB_INTRA 16

// Tables B.2 to B.4: macroblock_type in I, P and B pictures; D pictures (MPEG-1) have only intra.
static const Mpeg2Code mpeg2_mbtype_i[] = {
    { "1", MB_INTRA }, { "01", MB_INTRA | MB_QUANT }, { NULL, 0 },
};
static const Mpeg2Code mpeg2_mbtype_p[] = {
    { "1", MB_FORWARD | MB_PATTERN },
    { "01", MB_PATTERN },
    { "001", MB_FORWARD },
    { "0001 1", MB_INTRA },
    { "0001 0", MB_QUANT | MB_FORWARD | MB_PATTERN },
    { "0000 1", MB_QUANT | MB_PATTERN },
    { "0000 01", MB_QUANT | MB_INTRA },
    { NULL, 0 },
};
static const Mpeg2Code mpeg2_mbtype_b[] = {
    { "10", MB_FORWARD | MB_BACKWARD },
    { "11", MB_FORWARD | MB_BACKWARD | MB_PATTERN },
    { "010", MB_BACKWARD },
    { "011", MB_BACKWARD | MB_PATTERN },
    { "0010", MB_FORWARD },
    { "0011", MB_FORWARD | MB_PATTERN },
    { "0001 1", MB_INTRA },
    { "0001 0", MB_QUANT | MB_FORWARD | MB_BACKWARD | MB_PATTERN },
    { "0000 11", MB_QUANT | MB_FORWARD | MB_PATTERN },
    { "0000 10", MB_QUANT | MB_BACKWARD | MB_PATTERN },
    { "0000 01", MB_QUANT | MB_INTRA },
    { NULL, 0 },
};
static const Mpeg2Code mpeg2_mbtype_d[] = {
    { "1", MB_INTRA }, { NULL, 0 },
};

// Table B.9: coded_block_pattern (4:2:0: Y0 Y1 Y2 Y3 Cb Cr from the top bit down).
static const Mpeg2Code mpeg2_cbp[] = {
    { "111", 60 },        { "1101", 4 },        { "1100", 8 },        { "1011", 16 },       { "1010", 32 },
    { "1001 1", 12 },     { "1001 0", 48 },     { "1000 1", 20 },     { "1000 0", 40 },     { "0111 1", 28 },
    { "0111 0", 44 },     { "0110 1", 52 },     { "0110 0", 56 },     { "0101 1", 1 },      { "0101 0", 61 },
    { "0100 1", 2 },      { "0100 0", 62 },     { "0011 11", 24 },    { "0011 10", 36 },    { "0011 01", 3 },
    { "0011 00", 63 },    { "0010 111", 5 },    { "0010 110", 9 },    { "0010 101", 17 },   { "0010 100", 33 },
    { "0010 011", 6 },    { "0010 010", 10 },   { "0010 001", 18 },   { "0010 000", 34 },   { "0001 1111", 7 },
    { "0001 1110", 11 },  { "0001 1101", 19 },  { "0001 1100", 35 },  { "0001 1011", 13 },  { "0001 1010", 49 },
    { "0001 1001", 21 },  { "0001 1000", 41 },  { "0001 0111", 14 },  { "0001 0110", 50 },  { "0001 0101", 22 },
    { "0001 0100", 42 },  { "0001 0011", 15 },  { "0001 0010", 51 },  { "0001 0001", 23 },  { "0001 0000", 43 },
    { "0000 1111", 25 },  { "0000 1110", 37 },  { "0000 1101", 26 },  { "0000 1100", 38 },  { "0000 1011", 29 },
    { "0000 1010", 45 },  { "0000 1001", 53 },  { "0000 1000", 57 },  { "0000 0111", 30 },  { "0000 0110", 46 },
    { "0000 0101", 54 },  { "0000 0100", 58 },  { "0000 0011 1", 31 }, { "0000 0011 0", 47 }, { "0000 0010 1", 55 },
    { "0000 0010 0", 59 }, { "0000 0001 1", 27 }, { "0000 0001 0", 39 }, { "0000 0000 1", 0 }, { NULL, 0 },
};

// Table B.10: motion_code magnitude; a sign bit follows every code but "1" (0).
static const Mpeg2Code mpeg2_motion[] = {
    { "1", 0 },            { "01", 1 },           { "001", 2 },          { "0001", 3 },
    { "0000 11", 4 },      { "0000 101", 5 },     { "0000 100", 6 },     { "0000 011", 7 },
    { "0000 0101 1", 8 },  { "0000 0101 0", 9 },  { "0000 0100 1", 10 }, { "0000 0100 01", 11 },
    { "0000 0100 00", 12 }, { "0000 0011 11", 13 }, { "0000 0011 10", 14 }, { "0000 0011 01", 15 },
    { "0000 0011 00", 16 }, { NULL, 0 },
};

// Table B.11: dmvector.
static const Mpeg2Code mpeg2_dmv[] = {
    { "0", 0 }, { "10", 1 }, { "11", -1 }, { NULL, 0 },
};

// Tables B.12 and B.13: dct_dc_size_luminance and dct_dc_size_chrominance.
static const Mpeg2Code mpeg2_dc_luma[] = {
    { "100", 0 },      { "00", 1 },        { "01", 2 },          { "101", 3 },
    { "110", 4 },      { "1110", 5 },      { "1111 0", 6 },      { "1111 10", 7 },
    { "1111 110", 8 }, { "1111 1110", 9 }, { "1111 1111 0", 10 }, { "1111 1111 1", 11 }, { NULL, 0 },
};
static const Mpeg2Code mpeg2_dc_chroma[] = {
    { "00", 0 },        { "01", 1 },          { "10", 2 },           { "110", 3 },
    { "1110", 4 },      { "1111 0", 5 },      { "1111 10", 6 },      { "1111 110", 7 },
    { "1111 1110", 8 }, { "1111 1111 0", 9 }, { "1111 1111 10", 10 }, { "1111 1111 11", 11 }, { NULL, 0 },
};

// DCT coefficients: value = run << 8 | level; a sign bit follows (not after EOB or escape).
#define DCT_EOB (64 << 8)
#define DCT_ESC (65 << 8)
#define RL(run, level) ((run) << 8 | (level))

// Table B.14, DCT coefficients table zero. "11" (0, 1) is "1" for the first
// coefficient of a non-intra block, where "10" can't be end of block.
static const Mpeg2Code mpeg2_dct0[] = {
    { "10", DCT_EOB },
    { "11", RL(0, 1) },
    { "011", RL(1, 1) },
    { "0100", RL(0, 2) },
    { "0101", RL(2, 1) },
    { "0010 1", RL(0, 3) },
    { "0011 1", RL(3, 1) },
    { "0011 0", RL(4, 1) },
    { "0001 10", RL(1, 2) },
    { "0001 11", RL(5, 1) },
    { "0001 01", RL(6, 1) },
    { "0001 00", RL(7, 1) },
    { "0000 110", RL(0, 4) },
    { "0000 100", RL(2, 2) },
    { "0000 111", RL(8, 1) },
    { "0000 101", RL(9, 1) },
    { "0000 01", DCT_ESC },
    { "0010 0110", RL(0, 5) },
    { "0010 0001", RL(0, 6) },
    { "0010 0101", RL(1, 3) },
    { "0010 0100", RL(3, 2) },
    { "0010 0111", RL(10, 1) },
    { "0010 0011", RL(11, 1) },
    { "0010 0010", RL(12, 1) },
    { "0010 0000", RL(13, 1) },
    { "0000 0010 10", RL(0, 7) },
    { "0000 0011 00", RL(1, 4) },
    { "0000 0010 11", RL(2, 3) },
    { "0000 0011 11", RL(4, 2) },
    { "0000 0010 01", RL(5, 2) },
    { "0000 0011 10", RL(14, 1) },
    { "0000 0011 01", RL(15, 1) },
    { "0000 0010 00", RL(16, 1) },
    // the codes from here on are the same in table one
    { "0000 0001 1101", RL(0, 8) },
    { "0000 0001 1000", RL(0, 9) },
    { "0000 0001 0011", RL(0, 10) },
    { "0000 0001 0000", RL(0, 11) },
    { "0000 0001 1011", RL(1, 5) },
    { "0000 0001 0100", RL(2, 4) },
    { "0000 0001 1100", RL(3, 3) },
    { "0000 0001 0010", RL(4, 3) },
    { "0000 0001 1110", RL(6, 2) },
    { "0000 0001 0101", RL(7, 2) },
    { "0000 0001 0001", RL(8, 2) },
    { "0000 0001 1111", RL(17, 1) },
    { "0000 0001 1010", RL(18, 1) },
    { "0000 0001 1001", RL(19, 1) },
    { "0000 0001 0111", RL(20, 1) },
    { "0000 0001 0110", RL(21, 1) },
    { "0000 0000 1101 0", RL(0, 12) },
    { "0000 0000 1100 1", RL(0, 13) },
    { "0000 0000 1100 0", RL(0, 14) },
    { "0000 0000 1011 1", RL(0, 15) },
    { "0000 0000 1011 0", RL(1, 6) },
    { "0000 0000 1010 1", RL(1, 7) },
    { "0000 0000 1010 0", RL(2, 5) },
    { "0000 0000 1001 1", RL(3, 4) },
    { "0000 0000 1001 0", RL(5, 3) },
    { "0000 0000 1000 1", RL(9, 2) },
    { "0000 0000 1000 0", RL(10, 2) },
    { "0000 0000 1111 1", RL(22, 1) },
    { "0000 0000 1111 0", RL(23, 1) },
    { "0000 0000 1110 1", RL(24, 1) },
    { "0000 0000 1110 0", RL(25, 1) },
    { "0000 0000 1101 1", RL(26, 1) },
    { "0000 0000 0111 11", RL(0, 16) },
    { "0000 0000 0111 10", RL(0, 17) },
    { "0000 0000 0111 01", RL(0, 18) },
    { "0000 0000 0111 00", RL(0, 19) },
    { "0000 0000 0110 11", RL(0, 20) },
    { "0000 0000 0110 10", RL(0, 21) },
    { "0000 0000 0110 01", RL(0, 22) },
    { "0000 0000 0110 00", RL(0, 23) },
    { "0000 0000 0101 11", RL(0, 24) },
    { "0000 0000 0101 10", RL(0, 25) },
    { "0000 0000 0101 01", RL(0, 26) },
    { "0000 0000 0101 00", RL(0, 27) },
    { "0000 0000 0100 11", RL(0, 28) },
    { "0000 0000 0100 10", RL(0, 29) },
    { "0000 0000 0100 01", RL(0, 30) },
    { "0000 0000 0100 00", RL(0, 31) },
    { "0000 0000 0011 000", RL(0, 32) },
    { "0000 0000 0010 111", RL(0, 33) },
    { "0000 0000 0010 110", RL(0, 34) },
    { "0000 0000 0010 101", RL(0, 35) },
    { "0000 0000 0010 100", RL(0, 36) },
    { "0000 0000 0010 011", RL(0, 37) },
    { "0000 0000 0010 010", RL(0, 38) },
    { "0000 0000 0010 001", RL(0, 39) },
    { "0000 0000 0010 000", RL(0, 40) },
    { "0000 0000 0011 111", RL(1, 8) },
    { "0000 0000 0011 110", RL(1, 9) },
    { "0000 0000 0011 101", RL(1, 10) },
    { "0000 0000 0011 100", RL(1, 11) },
    { "0000 0000 0011 011", RL(1, 12) },
    { "0000 0000 0011 010", RL(1, 13) },
    { "0000 0000 0011 001", RL(1, 14) },
    { "0000 0000 0001 0011", RL(1, 15) },
    { "0000 0000 0001 0010", RL(1, 16) },
    { "0000 0000 0001 0001", RL(1, 17) },
    { "0000 0000 0001 0000", RL(1, 18) },
    { "0000 0000 0001 0100", RL(6, 3) },
    { "0000 0000 0001 1010", RL(11, 2) },
    { "0000 0000 0001 1001", RL(12, 2) },
    { "0000 0000 0001 1000", RL(13, 2) },
    { "0000 0000 0001 0111", RL(14, 2) },
    { "0000 0000 0001 0110", RL(15, 2) },
    { "0000 0000 0001 0101", RL(16, 2) },
    { "0000 0000 0001 1111", RL(27, 1) },
    { "0000 0000 0001 1110", RL(28, 1) },
    { "0000 0000 0001 1101", RL(29, 1) },
    { "0000 0000 0001 1100", RL(30, 1) },
    { "0000 0000 0001 1011", RL(31, 1) },
    { NULL, 0 },
};
#define MPEG2_DCT0_SHARED 33 // index of the first code table one shares

// Table B.15, DCT coefficients table one (intra blocks with
// intra_vlc_format): its own short codes, then table zero's from
// MPEG2_DCT0_SHARED on.
static const Mpeg2Code mpeg2_dct1[] = {
    { "0110", DCT_EOB },
    { "10", RL(0, 1) },
    { "010", RL(1, 1) },
    { "110", RL(0, 2) },
    { "0010 1", RL(2, 1) },
    { "0111", RL(0, 3) },
    { "0011 1", RL(3, 1) },
    { "0001 10", RL(4, 1) },
    { "0011 0", RL(1, 2) },
    { "0001 11", RL(5, 1) },
    { "0000 110", RL(6, 1) },
    { "0000 100", RL(7, 1) },
    { "1110 0", RL(0, 4) },
    { "0000 111", RL(2, 2) },
    { "0000 101", RL(8, 1) },
    { "1111 000", RL(9, 1) },
    { "0000 01", DCT_ESC },
    { "1110 1", RL(0, 5) },
    { "0001 01", RL(0, 6) },
    { "1111 001", RL(1, 3) },
    { "0010 0110", RL(3, 2) },
    { "1111 010", RL(10, 1) },
    { "0010 0001", RL(11, 1) },
    { "0010 0101", RL(12, 1) },
    { "0010 0100", RL(13, 1) },
    { "0001 00", RL(0, 7) },
    { "0010 0111", RL(1, 4) },
    { "1111 1100", RL(2, 3) },
    { "1111 1101", RL(4, 2) },
    { "0000 0010 0", RL(5, 2) },
    { "0000 0010 1", RL(14, 1) },
    { "0000 0011 1", RL(15, 1) },
    { "0000 0011 01", RL(16, 1) },
    { "1111 011", RL(0, 8) },
    { "1111 100", RL(0, 9) },
    { "0010 0011", RL(0, 10) },
    { "0010 0010", RL(0, 11) },
    { "0010 0000", RL(1, 5) },
    { "0000 0011 00", RL(2, 4) },
    { "1111 1010", RL(0, 12) },
    { "1111 1011", RL(0, 13) },
    { "1111 1110", RL(0, 14) },
    { "1111 1111", RL(0, 15) },
    { NULL, 0 },
};

// Scan orders (7.3): scan position -> raster index. Zigzag, then the alternate scan.
static const uint8_t mpeg2_scan[2][64] = {
    { 0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
      41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
      30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 },
    { 0,  8,  16, 24, 1,  9,  2,  10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3,  11,
      4,  12, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5,  13, 6,  14, 21, 29, 36, 44,
      52, 60, 37, 45, 53, 61, 22, 30, 7,  15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63 },
};

// The default intra quantiser matrix (raster order); the non-intra one is all 16.
static const uint8_t mpeg2_default_intra_q[64] = {
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34,
    34, 38, 22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32,
    35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83,
};

// Table 7-6: quantiser_scale for q_scale_type 1 (non-linear).
static const uint8_t mpeg2_nonlinear_q[32] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112,
};

// The reference IDCT's matrix (13818-2 Annex A, as mpeg2decode's idctref.c
// computes it): c[freq][time] = scale * cos(pi / 8 * freq * (time + 0.5)),
// scale sqrt(0.125) for freq 0 and 0.5 otherwise, each double as the C
// library's cos gives it (Python's math.cos agrees bit for bit).
#define MPEG2_IDCT_MATRIX \
    { \
        { 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull, 0x3fd6a09e667f3bcdull }, \
        { 0x3fdf6297cff75cb0ull, 0x3fda9b66290ea1a3ull, 0x3fd1c73b39ae68c9ull, 0x3fb8f8b83c69a60dull, 0xbfb8f8b83c69a608ull, 0xbfd1c73b39ae68c6ull, 0xbfda9b66290ea1a4ull, 0xbfdf6297cff75cb0ull }, \
        { 0x3fdd906bcf328d46ull, 0x3fc87de2a6aea964ull, 0xbfc87de2a6aea962ull, 0xbfdd906bcf328d46ull, 0xbfdd906bcf328d47ull, 0xbfc87de2a6aea96dull, 0x3fc87de2a6aea967ull, 0x3fdd906bcf328d44ull }, \
        { 0x3fda9b66290ea1a3ull, 0xbfb8f8b83c69a608ull, 0xbfdf6297cff75cb0ull, 0xbfd1c73b39ae68c8ull, 0x3fd1c73b39ae68c5ull, 0x3fdf6297cff75cb0ull, 0x3fb8f8b83c69a61dull, 0xbfda9b66290ea1a2ull }, \
        { 0x3fd6a09e667f3bcdull, 0xbfd6a09e667f3bccull, 0xbfd6a09e667f3bceull, 0x3fd6a09e667f3bcbull, 0x3fd6a09e667f3bceull, 0xbfd6a09e667f3bc5ull, 0xbfd6a09e667f3bc9ull, 0x3fd6a09e667f3bc4ull }, \
        { 0x3fd1c73b39ae68c9ull, 0xbfdf6297cff75cb0ull, 0x3fb8f8b83c69a60cull, 0x3fda9b66290ea1a6ull, 0xbfda9b66290ea1a2ull, 0xbfb8f8b83c69a602ull, 0x3fdf6297cff75cb2ull, 0xbfd1c73b39ae68c2ull }, \
        { 0x3fc87de2a6aea964ull, 0xbfdd906bcf328d47ull, 0x3fdd906bcf328d44ull, 0xbfc87de2a6aea965ull, 0xbfc87de2a6aea971ull, 0x3fdd906bcf328d46ull, 0xbfdd906bcf328d43ull, 0x3fc87de2a6aea95full }, \
        { 0x3fb8f8b83c69a60dull, 0xbfd1c73b39ae68c8ull, 0x3fda9b66290ea1a6ull, 0xbfdf6297cff75cb2ull, 0x3fdf6297cff75cb1ull, 0xbfda9b66290ea1a1ull, 0x3fd1c73b39ae68c2ull, 0xbfb8f8b83c69a616ull }, \
    }
