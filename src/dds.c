// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dds.c - DirectDraw Surface pictures, from Microsoft's Programming Guide for DDS (the header, DDS_PIXELFORMAT,
// the "DX10" extension and its DXGI formats, the legacy formats' masks and FourCC codes) and, for the block
// compressed formats, the Khronos Data Format Specification 1.3.1 (S3TC: BC1-BC3, RGTC: BC4 and BC5, BPTC: BC6H and
// BC7, with its tables: BC7's modes, partitions and anchors, BC6H's block layouts). The first surface is shown (the
// largest mipmap, the first array element or cube face, a volume's first slice).
//
// Uncompressed formats: any legacy RGB, luminance or alpha masks (16-bit output where a channel has more than 8
// bits); DXGI's 8, 16 and 32-bit UNORM, SNORM and FLOAT formats, 10:10:10:2, 11:11:10 float, 9:9:9:5 shared
// exponent, 5:6:5, 5:5:5:1 and 4:4:4:4; the legacy numeric FourCCs for the 16-bit and float formats. Floating point
// pictures are high dynamic range: given back as 16-bit PQ (raster.h). SNORM values show as (v + 1) / 2; one-channel
// formats as grey, two-channel ones as red and green. Alpha is straight unless the DX10 header says premultiplied
// (or the FourCC is DXT2 or DXT4), when the colours are divided back, or opaque.
#include "dds.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

bool dds_is(const uint8_t *data, size_t size)
{
    return size >= 128 && !memcmp(data, "DDS ", 4) && le32(data + 4) == 124 && le32(data + 76) == 32;
}

// ------------------------------------------------------------------------------------------- number formats

static float from_half(uint16_t h)
{
    int s = h >> 15, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0)
        v = (float)rt_ldexp(m, -24);
    else if (e == 31)
        v = m ? 0.0f : 65504.0f * 2; // (infinity: far above any display; NaN: nothing)
    else
        v = (float)rt_ldexp(m + 1024, e - 25);
    return s ? -v : v;
}

// unsigned floats of 11 and 10 bits: 5 exponent bits, 6 or 5 mantissa bits (Khronos 10.2, 10.3)
static float from_small_float(uint32_t v, int mbits)
{
    uint32_t e = v >> mbits, m = v & ((1u << mbits) - 1);
    if (e == 0)
        return (float)rt_ldexp(m, -14 - mbits);
    if (e == 31)
        return m ? 0.0f : 131008.0f;
    return (float)rt_ldexp((double)(m + (1u << mbits)), (int)e - 15 - mbits);
}

static float from_f32(const uint8_t *p)
{
    uint32_t u = le32(p);
    float f;
    memcpy(&f, &u, 4);
    return f == f ? f : 0.0f;
}

static float snorm(int v, int bits) // two's complement to [-1, 1], the most negative as -1
{
    int top = (1 << (bits - 1)) - 1;
    float f = (float)v / (float)top;
    return f < -1 ? -1 : f;
}

static int sext(uint32_t v, int bits)
{
    return (int)(v << (32 - bits)) >> (32 - bits);
}

// ------------------------------------------------------------------------------------------- what's stored

enum { OUT8, OUT16, OUTF }; // the result: 8 bits, 16 bits, or floats (high dynamic range)

typedef enum {
    F_NONE,
    F_MASK, // legacy masks
    F_BC1, F_BC2, F_BC3, F_BC4U, F_BC4S, F_BC5U, F_BC5S, F_BC6U, F_BC6S, F_BC7,
    F_RGBA32F, F_RGB32F, F_RG32F, F_R32F, F_RGBA16F, F_RG16F, F_R16F,
    F_RGBA16, F_RGBA16S, F_RG16, F_RG16S, F_R16, F_R16S,
    F_RGBA8, F_RGBA8S, F_BGRA8, F_BGRX8, F_RG8, F_RG8S, F_R8, F_R8S, F_A8,
    F_RGB10A2, F_RG11B10F, F_RGB9E5, F_B5G6R5, F_B5G5R5A1, F_B4G4R4A4,
} Format;

static Format from_dxgi(uint32_t f)
{
    switch (f) {
    case 1: case 2: return F_RGBA32F; // (TYPELESS taken as the format's usual reading)
    case 5: case 6: return F_RGB32F;
    case 9: case 10: return F_RGBA16F;
    case 11: return F_RGBA16;
    case 13: return F_RGBA16S;
    case 15: case 16: return F_RG32F;
    case 23: case 24: return F_RGB10A2;
    case 26: return F_RG11B10F;
    case 27: case 28: case 29: return F_RGBA8;
    case 31: return F_RGBA8S;
    case 33: case 34: return F_RG16F;
    case 35: return F_RG16;
    case 37: return F_RG16S;
    case 39: case 41: return F_R32F;
    case 48: case 49: return F_RG8;
    case 51: return F_RG8S;
    case 53: case 54: return F_R16F;
    case 56: return F_R16;
    case 58: return F_R16S;
    case 60: case 61: return F_R8;
    case 63: return F_R8S;
    case 65: return F_A8;
    case 67: return F_RGB9E5;
    case 70: case 71: case 72: return F_BC1;
    case 73: case 74: case 75: return F_BC2;
    case 76: case 77: case 78: return F_BC3;
    case 79: case 80: return F_BC4U;
    case 81: return F_BC4S;
    case 82: case 83: return F_BC5U;
    case 84: return F_BC5S;
    case 85: return F_B5G6R5;
    case 86: return F_B5G5R5A1;
    case 87: case 90: case 91: return F_BGRA8;
    case 88: case 92: case 93: return F_BGRX8;
    case 94: case 95: return F_BC6U;
    case 96: return F_BC6S;
    case 97: case 98: case 99: return F_BC7;
    case 115: return F_B4G4R4A4;
    }
    return F_NONE;
}

static int block_bytes(Format f)
{
    return f == F_BC1 || f == F_BC4U || f == F_BC4S ? 8 : f >= F_BC1 && f <= F_BC7 ? 16 : 0;
}

static int pixel_bits(Format f, uint32_t mask_bits)
{
    switch (f) {
    case F_MASK: return (int)mask_bits;
    case F_RGBA32F: return 128;
    case F_RGB32F: return 96;
    case F_RG32F: case F_RGBA16F: case F_RGBA16: case F_RGBA16S: return 64;
    case F_R32F: case F_RG16F: case F_RG16: case F_RG16S: case F_RGBA8: case F_RGBA8S: case F_BGRA8: case F_BGRX8:
    case F_RGB10A2: case F_RG11B10F: case F_RGB9E5:
        return 32;
    case F_R16F: case F_R16: case F_R16S: case F_RG8: case F_RG8S: case F_B5G6R5: case F_B5G5R5A1: case F_B4G4R4A4:
        return 16;
    case F_R8: case F_R8S: case F_A8: return 8;
    default: return 0;
    }
}

// ------------------------------------------------------------------------------------------------- S3TC, RGTC

// a 5 or 6-bit value as 8 bits: v / max (Khronos: R = color15..11 / 31), rounded
static int widen(int v, int max)
{
    return (v * 255 * 2 + max) / (2 * max);
}

// (a * wa + b * wb) / (wa + wb) of two values v / max, as 8 bits, rounded
static int mix(int a, int wa, int b, int wb, int max)
{
    int den = max * (wa + wb);
    return ((a * wa + b * wb) * 255 * 2 + den) / (2 * den);
}

// BC1's colour block into px[16][4]; four colours always if four (BC2, BC3), else as color0 and color1 say
static void bc1_colours(const uint8_t *b, bool four, uint8_t px[16][4])
{
    int c0 = le16(b), c1 = le16(b + 2);
    uint32_t bits = le32(b + 4);
    int e[2][3] = { { c0 >> 11, (c0 >> 5) & 63, c0 & 31 }, { c1 >> 11, (c1 >> 5) & 63, c1 & 31 } };
    static const int maxv[3] = { 31, 63, 31 };
    uint8_t pal[4][4];
    for (int c = 0; c < 3; c++) {
        pal[0][c] = (uint8_t)widen(e[0][c], maxv[c]);
        pal[1][c] = (uint8_t)widen(e[1][c], maxv[c]);
        if (four || c0 > c1) {
            pal[2][c] = (uint8_t)mix(e[0][c], 2, e[1][c], 1, maxv[c]);
            pal[3][c] = (uint8_t)mix(e[0][c], 1, e[1][c], 2, maxv[c]);
        } else {
            pal[2][c] = (uint8_t)mix(e[0][c], 1, e[1][c], 1, maxv[c]);
            pal[3][c] = 0;
        }
    }
    pal[0][3] = pal[1][3] = pal[2][3] = 255;
    pal[3][3] = four || c0 > c1 ? 255 : 0;
    for (int i = 0; i < 16; i++)
        memcpy(px[i], pal[(bits >> (2 * i)) & 3], 4);
}

// BC3's alpha / BC4's channel: two values and 3-bit codes, into out[16] as [0, 1] (or [-1, 1] if sign)
static void bc4_values(const uint8_t *b, bool sign, float out[16])
{
    float v0, v1;
    int r0 = b[0], r1 = b[1];
    bool more; // eight values rather than six and the two ends
    if (sign) {
        int s0 = (int8_t)b[0], s1 = (int8_t)b[1];
        v0 = s0 == -128 ? -1.0f : (float)s0 / 127, v1 = s1 == -128 ? -1.0f : (float)s1 / 127;
        more = s0 > s1;
    } else {
        v0 = (float)r0 / 255, v1 = (float)r1 / 255;
        more = r0 > r1;
    }
    float pal[8] = { v0, v1 };
    for (int k = 2; k < 8; k++) {
        if (more)
            pal[k] = ((8 - k) * v0 + (k - 1) * v1) / 7;
        else if (k < 6)
            pal[k] = ((6 - k) * v0 + (k - 1) * v1) / 5;
        else
            pal[k] = k == 6 ? (sign ? -1.0f : 0.0f) : 1.0f;
    }
    uint64_t bits = (uint64_t)le32(b + 2) | (uint64_t)le16(b + 6) << 32;
    for (int i = 0; i < 16; i++)
        out[i] = pal[(bits >> (3 * i)) & 7];
}

static uint8_t to8(float v) // [0, 1] to 8 bits
{
    if (!(v > 0))
        return 0;
    if (v >= 1)
        return 255;
    return (uint8_t)(v * 255 + 0.5f);
}

// ------------------------------------------------------------------------------------------------------ BPTC

typedef struct Bits128 {
    const uint8_t *b;
    int pos;
} Bits128;

static uint32_t take(Bits128 *r, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++, r->pos++)
        v |= (uint32_t)((r->b[r->pos >> 3] >> (r->pos & 7)) & 1) << i;
    return v;
}

// BC7's partitions (Tables 114, 115: a texel's subset) and anchor indices (Tables 116-118)
static const char bc7_part2[64][17] = {
    "0011001100110011", "0001000100010001", "0111011101110111", "0001001100110111",
    "0000000100010011", "0011011101111111", "0001001101111111", "0000000100110111",
    "0000000000010011", "0011011111111111", "0000000101111111", "0000000000010111",
    "0001011111111111", "0000000011111111", "0000111111111111", "0000000000001111",
    "0000100011101111", "0111000100000000", "0000000010001110", "0111001100010000",
    "0011000100000000", "0000100011001110", "0000000010001100", "0111001100110001",
    "0011000100010000", "0000100010001100", "0110011001100110", "0011011001101100",
    "0001011111101000", "0000111111110000", "0111000110001110", "0011100110011100",
    "0101010101010101", "0000111100001111", "0101101001011010", "0011001111001100",
    "0011110000111100", "0101010110101010", "0110100101101001", "0101101010100101",
    "0111001111001110", "0001001111001000", "0011001001001100", "0011101111011100",
    "0110100110010110", "0011110011000011", "0110011010011001", "0000011001100000",
    "0100111001000000", "0010011100100000", "0000001001110010", "0000010011100100",
    "0110110010010011", "0011011011001001", "0110001110011100", "0011100111000110",
    "0110110011001001", "0110001100111001", "0111111010000001", "0001100011100111",
    "0000111100110011", "0011001111110000", "0010001011101110", "0100010001110111",
};
static const char bc7_part3[64][17] = {
    "0011001102212222", "0001001122112221", "0000200122112211", "0222002200110111",
    "0000000011221122", "0011001100220022", "0022002211111111", "0011001122112211",
    "0000000011112222", "0000111111112222", "0000111122222222", "0012001200120012",
    "0112011201120112", "0122012201220122", "0011011211221222", "0011200122002220",
    "0001001101121122", "0111001120012200", "0000112211221122", "0022002200221111",
    "0111011102220222", "0001000122212221", "0000001101220122", "0000110022102210",
    "0122012200110000", "0012001211222222", "0110122112210110", "0000011012211221",
    "0022110211020022", "0110011020022222", "0011012201220011", "0000200022112221",
    "0000000211221222", "0222002200120011", "0011001200220222", "0120012001200120",
    "0000111122220000", "0120120120120120", "0120201212010120", "0011220011220011",
    "0011112222000011", "0101010122222222", "0000000021212121", "0022112200221122",
    "0022001100220011", "0220122102201221", "0101222222220101", "0000212121212121",
    "0101010101012222", "0222011102220111", "0002111200021112", "0000211221122112",
    "0222011101110222", "0002111211120002", "0110011001102222", "0000000021122112",
    "0110011022222222", "0022001100110022", "0022112211220022", "0000000000002112",
    "0002000100020001", "0222122202221222", "0101222222222222", "0111201122012220",
};
static const uint8_t bc7_anchor2[64] = {
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6,
    6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
};
static const uint8_t bc7_anchor3a[64] = {
    3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3,
    3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15,
    8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15,
    3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3,
};
static const uint8_t bc7_anchor3b[64] = {
    15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8,
    15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15, 10, 8,
    15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8,
    15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8,
};
static const uint8_t weights2[4] = { 0, 21, 43, 64 }, weights3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 },
                     weights4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

static int weight(int bits, int index)
{
    return bits == 2 ? weights2[index] : bits == 3 ? weights3[index] : weights4[index];
}

static int subset_of(int ns, int part, int i)
{
    return ns == 2 ? bc7_part2[part][i] - '0' : ns == 3 ? bc7_part3[part][i] - '0' : 0;
}

static bool is_anchor(int ns, int part, int i)
{
    return i == 0 || (ns == 2 && i == bc7_anchor2[part])
        || (ns == 3 && (i == bc7_anchor3a[part] || i == bc7_anchor3b[part]));
}

// Table 109: NS, PB, RB, ISB, CB, AB, EPB, SPB, IB, IB2 by mode
static const uint8_t bc7_modes[8][10] = {
    { 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 }, { 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 }, { 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 },
    { 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 }, { 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 }, { 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 },
    { 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 }, { 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 },
};

static void bc7_block(const uint8_t *b, uint8_t px[16][4])
{
    int mode = 0;
    while (mode < 8 && !((b[0] >> mode) & 1))
        mode++;
    if (mode == 8) { // (reserved: zero)
        memset(px, 0, 64);
        return;
    }
    const uint8_t *m = bc7_modes[mode];
    int ns = m[0], cb = m[4], ab = m[5], ib = m[8], ib2 = m[9];
    Bits128 r = { b, mode + 1 };
    int part = (int)take(&r, m[1]), rot = (int)take(&r, m[2]), isb = (int)take(&r, m[3]);
    int e[6][4]; // endpoints: subset * 2 + 0/1, channel
    for (int c = 0; c < 3; c++)
        for (int k = 0; k < 2 * ns; k++)
            e[k][c] = (int)take(&r, cb);
    for (int k = 0; k < 2 * ns; k++)
        e[k][3] = ab ? (int)take(&r, ab) : 255;
    int cbits = cb, abits = ab;
    if (m[6]) { // a P-bit per endpoint, below every channel it has
        for (int k = 0; k < 2 * ns; k++) {
            int p = (int)take(&r, 1);
            for (int c = 0; c < (ab ? 4 : 3); c++)
                e[k][c] = e[k][c] << 1 | p;
        }
        cbits++, abits += ab ? 1 : 0;
    } else if (m[7]) { // a P-bit per subset, shared by its two endpoints
        for (int s = 0; s < ns; s++) {
            int p = (int)take(&r, 1);
            for (int c = 0; c < 3; c++)
                e[2 * s][c] = e[2 * s][c] << 1 | p, e[2 * s + 1][c] = e[2 * s + 1][c] << 1 | p;
        }
        cbits++;
    }
    for (int k = 0; k < 2 * ns; k++) { // to 8 bits, the top bits repeated below
        for (int c = 0; c < 3; c++)
            e[k][c] = (e[k][c] << (8 - cbits)) | (e[k][c] << (8 - cbits)) >> cbits;
        if (ab)
            e[k][3] = (e[k][3] << (8 - abits)) | (e[k][3] << (8 - abits)) >> abits;
    }
    int idx1[16], idx2[16];
    for (int i = 0; i < 16; i++)
        idx1[i] = (int)take(&r, ib - (is_anchor(ns, part, i) ? 1 : 0));
    for (int i = 0; i < 16 && ib2; i++)
        idx2[i] = (int)take(&r, ib2 - (i == 0 ? 1 : 0));
    for (int i = 0; i < 16; i++) {
        int s = subset_of(ns, part, i);
        int ci = ib2 && isb ? idx2[i] : idx1[i], cbit = ib2 && isb ? ib2 : ib;
        int ai = ib2 && !isb ? idx2[i] : idx1[i], abit = ib2 && !isb ? ib2 : ib;
        int out[4];
        for (int c = 0; c < 4; c++) {
            int w = c < 3 ? weight(cbit, ci) : weight(abit, ai);
            out[c] = ((64 - w) * e[2 * s][c] + w * e[2 * s + 1][c] + 32) >> 6;
        }
        if (rot) { // Table 120: swap alpha with red, green or blue
            int t = out[3];
            out[3] = out[rot - 1], out[rot - 1] = t;
        }
        for (int c = 0; c < 4; c++)
            px[i][c] = (uint8_t)out[c];
    }
}

// BC6H's block layouts (Table 122), the variable and its bits in block order: "a..b" puts the first block bit in
// bit b, then on towards a (reversed where a < b)
static const char *const bc6_layouts[14] = {
    "M:1..0 G2:4 B2:4 B3:4 R0:9..0 G0:9..0 B0:9..0 R1:4..0 G3:4 G2:3..0 G1:4..0 B3:0 G3:3..0 B1:4..0 B3:1 B2:3..0 "
    "R2:4..0 B3:2 R3:4..0 B3:3 PB:4..0",
    "M:1..0 G2:5 G3:4 G3:5 R0:6..0 B3:0 B3:1 B2:4 G0:6..0 B2:5 B3:2 G2:4 B0:6..0 B3:3 B3:5 B3:4 R1:5..0 G2:3..0 "
    "G1:5..0 G3:3..0 B1:5..0 B2:3..0 R2:5..0 R3:5..0 PB:4..0",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:4..0 R0:10 G2:3..0 G1:3..0 G0:10 B3:0 G3:3..0 B1:3..0 B0:10 B3:1 B2:3..0 "
    "R2:4..0 B3:2 R3:4..0 B3:3 PB:4..0",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:3..0 R0:10 G3:4 G2:3..0 G1:4..0 G0:10 G3:3..0 B1:3..0 B0:10 B3:1 B2:3..0 "
    "R2:3..0 B3:0 B3:2 R3:3..0 G2:4 B3:3 PB:4..0",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:3..0 R0:10 B2:4 G2:3..0 G1:3..0 G0:10 B3:0 G3:3..0 B1:4..0 B0:10 B2:3..0 "
    "R2:3..0 B3:1 B3:2 R3:3..0 B3:4 B3:3 PB:4..0",
    "M:4..0 R0:8..0 B2:4 G0:8..0 G2:4 B0:8..0 B3:4 R1:4..0 G3:4 G2:3..0 G1:4..0 B3:0 G3:3..0 B1:4..0 B3:1 B2:3..0 "
    "R2:4..0 B3:2 R3:4..0 B3:3 PB:4..0",
    "M:4..0 R0:7..0 G3:4 B2:4 G0:7..0 B3:2 G2:4 B0:7..0 B3:3 B3:4 R1:5..0 G2:3..0 G1:4..0 B3:0 G3:3..0 B1:4..0 "
    "B3:1 B2:3..0 R2:5..0 R3:5..0 PB:4..0",
    "M:4..0 R0:7..0 B3:0 B2:4 G0:7..0 G2:5 G2:4 B0:7..0 G3:5 B3:4 R1:4..0 G3:4 G2:3..0 G1:5..0 G3:3..0 B1:4..0 "
    "B3:1 B2:3..0 R2:4..0 B3:2 R3:4..0 B3:3 PB:4..0",
    "M:4..0 R0:7..0 B3:1 B2:4 G0:7..0 B2:5 G2:4 B0:7..0 B3:5 B3:4 R1:4..0 G3:4 G2:3..0 G1:4..0 B3:0 G3:3..0 "
    "B1:5..0 B2:3..0 R2:4..0 B3:2 R3:4..0 B3:3 PB:4..0",
    "M:4..0 R0:5..0 G3:4 B3:0 B3:1 B2:4 G0:5..0 G2:5 B2:5 B3:2 G2:4 B0:5..0 G3:5 B3:3 B3:5 B3:4 R1:5..0 G2:3..0 "
    "G1:5..0 G3:3..0 B1:5..0 B2:3..0 R2:5..0 R3:5..0 PB:4..0",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:9..0 G1:9..0 B1:9..0",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:8..0 R0:10 G1:8..0 G0:10 B1:8..0 B0:10",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:7..0 R0:10..11 G1:7..0 G0:10..11 B1:7..0 B0:10..11",
    "M:4..0 R0:9..0 G0:9..0 B0:9..0 R1:3..0 R0:10..15 G1:3..0 G0:10..15 B1:3..0 B0:10..15",
};
// Table 121, in the same order: the mode number, transformed endpoints, subsets, endpoint bits, delta bits (R, G, B)
static const uint8_t bc6_modes[14][7] = {
    { 0, 1, 2, 10, 5, 5, 5 }, { 1, 1, 2, 7, 6, 6, 6 }, { 2, 1, 2, 11, 5, 4, 4 }, { 6, 1, 2, 11, 4, 5, 4 },
    { 10, 1, 2, 11, 4, 4, 5 }, { 14, 1, 2, 9, 5, 5, 5 }, { 18, 1, 2, 8, 6, 5, 5 }, { 22, 1, 2, 8, 5, 6, 5 },
    { 26, 1, 2, 8, 5, 5, 6 }, { 30, 0, 2, 6, 6, 6, 6 }, { 3, 0, 1, 10, 10, 10, 10 }, { 7, 1, 1, 11, 9, 9, 9 },
    { 11, 1, 1, 12, 8, 8, 8 }, { 15, 1, 1, 16, 4, 4, 4 },
};

// a layout as (variable, bit) pairs in block order: variable 0 the mode, 1 the partition, 2 + 3 * endpoint +
// channel the endpoints' components
typedef struct Bc6Layout {
    uint8_t var[82], bit[82];
    int n;
} Bc6Layout;

static void bc6_parse(const char *s, Bc6Layout *l)
{
    l->n = 0;
    while (*s && l->n < 82) {
        while (*s == ' ')
            s++;
        int var;
        if (s[0] == 'M')
            var = 0, s += 1;
        else if (s[0] == 'P' && s[1] == 'B')
            var = 1, s += 2;
        else
            var = 2 + 3 * (s[1] - '0') + (s[0] == 'R' ? 0 : s[0] == 'G' ? 1 : 2), s += 2;
        s++; // ':'
        int a = 0, b;
        while (*s >= '0' && *s <= '9')
            a = a * 10 + (*s++ - '0');
        b = a;
        if (s[0] == '.' && s[1] == '.') {
            s += 2;
            b = 0;
            while (*s >= '0' && *s <= '9')
                b = b * 10 + (*s++ - '0');
        }
        for (int k = b;; k += a >= b ? 1 : -1) { // from bit b towards a
            l->var[l->n] = (uint8_t)var, l->bit[l->n] = (uint8_t)k, l->n++;
            if (k == a || l->n >= 82)
                break;
        }
    }
}

static int bc6_unquantize(int x, int bits, bool sign)
{
    if (!sign) {
        if (bits >= 15)
            return x;
        if (!x)
            return 0;
        if (x == (1 << bits) - 1)
            return 0xffff;
        return ((x << 15) + 0x4000) >> (bits - 1);
    }
    if (bits >= 16)
        return x;
    int s = 0, u;
    if (x < 0)
        s = 1, x = -x;
    if (!x)
        u = 0;
    else if (x >= (1 << (bits - 1)) - 1)
        u = 0x7fff;
    else
        u = ((x << 15) + 0x4000) >> (bits - 1);
    return s ? -u : u;
}

static void bc6_block(const uint8_t *b, bool sign, const Bc6Layout layouts[14], float px[16][3])
{
    int mnum = b[0] & 3;
    if (mnum >= 2)
        mnum = b[0] & 31;
    int mi = 0;
    while (mi < 14 && bc6_modes[mi][0] != mnum)
        mi++;
    if (mi == 14) { // reserved: (0, 0, 0, 1)
        memset(px, 0, sizeof(float) * 48);
        return;
    }
    const uint8_t *m = bc6_modes[mi];
    bool transformed = m[1];
    int ns = m[2], epb = m[3];
    uint32_t v[14] = { 0 };
    const Bc6Layout *l = &layouts[mi];
    Bits128 r = { b, 0 };
    for (int k = 0; k < l->n; k++)
        v[l->var[k]] |= take(&r, 1) << l->bit[k];
    int part = (int)v[1];
    int e[4][3];
    for (int c = 0; c < 3; c++) {
        int bits0 = epb, bitsd = transformed ? m[4 + c] : epb;
        e[0][c] = sign ? sext(v[2 + c], bits0) : (int)v[2 + c];
        for (int k = 1; k < 2 * ns; k++) {
            uint32_t raw = v[2 + 3 * k + c];
            e[k][c] = sign || transformed ? sext(raw, bitsd) : (int)raw;
            if (transformed) {
                e[k][c] = (e[0][c] + e[k][c]) & ((1 << epb) - 1);
                if (sign)
                    e[k][c] = sext((uint32_t)e[k][c], epb);
            }
        }
        for (int k = 0; k < 2 * ns; k++)
            e[k][c] = bc6_unquantize(e[k][c], epb, sign);
    }
    int ibits = ns == 2 ? 3 : 4;
    r.pos = ns == 2 ? 82 : 65;
    for (int i = 0; i < 16; i++) {
        bool anchor = i == 0 || (ns == 2 && i == bc7_anchor2[part]);
        int idx = (int)take(&r, ibits - (anchor ? 1 : 0));
        int s = ns == 2 ? bc7_part2[part][i] - '0' : 0;
        int w = weight(ibits, idx);
        for (int c = 0; c < 3; c++) {
            int x = ((64 - w) * e[2 * s][c] + w * e[2 * s + 1][c] + 32) >> 6;
            uint16_t h;
            if (!sign)
                h = (uint16_t)((x * 31) >> 6);
            else
                h = (uint16_t)(x < 0 ? (((-x) * 31) >> 5) | 0x8000 : (x * 31) >> 5);
            px[i][c] = from_half(h);
        }
    }
}

// --------------------------------------------------------------------------------------------------- decode

bool dds_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!dds_is(data, size)) {
        rt_strcpy(err, errcap, "not a DDS picture");
        return false;
    }
    uint32_t h = le32(data + 12), w = le32(data + 16);
    uint32_t pf_flags = le32(data + 80), fourcc = le32(data + 84), rgb_bits = le32(data + 88);
    uint32_t masks[4] = { le32(data + 92), le32(data + 96), le32(data + 100), le32(data + 104) };
    size_t pos = 128;
    Format f = F_NONE;
    int alpha_mode = 0; // DX10's: 1 straight, 2 premultiplied, 3 opaque (0 or 4: straight if any)
    bool premul = false, lum = false, alpha_only = false;
    char what[48];
    if (pf_flags & 4) { // FourCC
        char cc[5];
        memcpy(cc, data + 84, 4);
        cc[4] = 0;
        if (!memcmp(cc, "DX10", 4)) {
            if (size < 148) {
                rt_strcpy(err, errcap, "its DX10 header is cut short");
                return false;
            }
            uint32_t dxgi = le32(data + 128);
            alpha_mode = le32(data + 144) & 7;
            pos = 148;
            f = from_dxgi(dxgi);
            rt_snprintf(what, sizeof(what), "DXGI format %u", dxgi);
        } else {
            static const struct {
                const char *cc;
                Format f;
                bool premul;
            } codes[] = {
                { "DXT1", F_BC1, false }, { "DXT2", F_BC2, true }, { "DXT3", F_BC2, false }, { "DXT4", F_BC3, true },
                { "DXT5", F_BC3, false }, { "BC4U", F_BC4U, false }, { "ATI1", F_BC4U, false },
                { "BC4S", F_BC4S, false }, { "BC5U", F_BC5U, false }, { "ATI2", F_BC5U, false },
                { "BC5S", F_BC5S, false },
            };
            for (size_t i = 0; i < ARRAY_COUNT(codes); i++)
                if (!memcmp(cc, codes[i].cc, 4))
                    f = codes[i].f, premul = codes[i].premul;
            switch (fourcc) { // the numeric D3DFMT codes the guide lists
            case 36: f = F_RGBA16; break;
            case 110: f = F_RGBA16S; break;
            case 111: f = F_R16F; break;
            case 112: f = F_RG16F; break;
            case 113: f = F_RGBA16F; break;
            case 114: f = F_R32F; break;
            case 115: f = F_RG32F; break;
            case 116: f = F_RGBA32F; break;
            }
            if (fourcc >= 0x20202020)
                rt_snprintf(what, sizeof(what), "%s", cc);
            else
                rt_snprintf(what, sizeof(what), "D3D format %u", fourcc);
        }
        if (f == F_NONE) {
            rt_snprintf(err, errcap, "its format (%s) isn't one we decode", what);
            return false;
        }
    } else if (pf_flags & (0x40 | 0x20000 | 0x2)) { // RGB, luminance or alpha masks
        f = F_MASK;
        lum = pf_flags & 0x20000;
        alpha_only = (pf_flags & 0x2) && !(pf_flags & (0x40 | 0x20000));
        if (!(pf_flags & 1) && !alpha_only)
            masks[3] = 0; // (alpha only where DDPF_ALPHAPIXELS says)
        if (rgb_bits != 8 && rgb_bits != 16 && rgb_bits != 24 && rgb_bits != 32) {
            rt_snprintf(err, errcap, "its pixels are %u bits", rgb_bits);
            return false;
        }
        rt_snprintf(what, sizeof(what), "%u-bit %s", rgb_bits, lum ? "luminance" : alpha_only ? "alpha" : "RGB");
    } else {
        rt_strcpy(err, errcap, "its pixel format says neither FourCC nor masks");
        return false;
    }
    // what the first surface takes
    int bb = block_bytes(f);
    size_t need, pitch = 0;
    if (bb)
        need = (size_t)((w + 3) / 4) * ((h + 3) / 4) * (size_t)bb;
    else
        pitch = ((size_t)w * (size_t)pixel_bits(f, rgb_bits) + 7) / 8, need = pitch * h;
    if (!w || !h || w > 65535 || h > 65535) {
        rt_strcpy(err, errcap, "its size is out of range");
        return false;
    }
    bool damaged = pos + need > size;
    // the output: 8 bits, 16 (16-bit integer formats, masks wider than 8 bits) or floats (to PQ)
    int kind = OUT8;
    if (f == F_BC6U || f == F_BC6S || (f >= F_RGBA32F && f <= F_R16F) || f == F_RG11B10F || f == F_RGB9E5)
        kind = OUTF;
    else if ((f >= F_RGBA16 && f <= F_R16S) || f == F_RGB10A2)
        kind = OUT16;
    else if (f == F_MASK)
        for (int c = 0; c < 4; c++) {
            int n = 0;
            for (uint32_t m = masks[c]; m; m &= m - 1)
                n++;
            if (n > 8)
                kind = OUT16;
        }
    if (!raster_alloc(out, w, h, kind == OUT8 ? 8 : 16)) {
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    float *fl = kind == OUTF ? rt_alloc((size_t)w * h * 16) : NULL;
    if (kind == OUTF && !fl) {
        raster_free(out);
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    uint8_t *o8 = out->pixels;
    uint16_t *o16 = out->pixels;
    const uint8_t *src = data + pos;
    size_t avail = size > pos ? size - pos : 0;
// (r, g, b, a in [0, 1], or any for floats; doubles, so 10 and 16-bit values rescale exactly)
#define PUT(x, y, r, g, b, a)                                                                                          \
    do {                                                                                                               \
        size_t i_ = (size_t)(y) * w + (x);                                                                             \
        double c_[4] = { (r), (g), (b), (a) };                                                                         \
        for (int k_ = 0; k_ < 4; k_++) {                                                                               \
            double v_ = c_[k_];                                                                                        \
            if (kind == OUTF)                                                                                          \
                fl[4 * i_ + k_] = (float)v_;                                                                           \
            else if (kind == OUT16)                                                                                    \
                o16[4 * i_ + k_] = (uint16_t)(v_ <= 0 ? 0 : v_ >= 1 ? 65535 : v_ * 65535 + 0.5);                       \
            else                                                                                                       \
                o8[4 * i_ + k_] = (uint8_t)(v_ <= 0 ? 0 : v_ >= 1 ? 255 : v_ * 255 + 0.5);                             \
        }                                                                                                              \
    } while (0)
    if (bb) {
        Bc6Layout *layouts = NULL;
        if (f == F_BC6U || f == F_BC6S) {
            if (!(layouts = rt_alloc(sizeof(Bc6Layout) * 14))) {
                rt_free(fl);
                raster_free(out);
                rt_strcpy(err, errcap, "out of memory");
                return false;
            }
            for (int k = 0; k < 14; k++)
                bc6_parse(bc6_layouts[k], &layouts[k]);
        }
        uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
        for (uint32_t by = 0; by < bh; by++)
            for (uint32_t bx = 0; bx < bw; bx++) {
                size_t off = ((size_t)by * bw + bx) * (size_t)bb;
                if (off + (size_t)bb > avail)
                    goto blocks_done;
                const uint8_t *b = src + off;
                uint8_t px[16][4];
                float fv[16][3], ch[16], ch2[16];
                switch (f) {
                case F_BC1: bc1_colours(b, false, px); break;
                case F_BC2:
                    bc1_colours(b + 8, true, px);
                    for (int i = 0; i < 16; i++)
                        px[i][3] = (uint8_t)(((b[i / 2] >> (4 * (i & 1))) & 15) * 17);
                    break;
                case F_BC3:
                    bc1_colours(b + 8, true, px);
                    bc4_values(b, false, ch);
                    for (int i = 0; i < 16; i++)
                        px[i][3] = to8(ch[i]);
                    break;
                case F_BC4U: case F_BC4S:
                    bc4_values(b, f == F_BC4S, ch);
                    for (int i = 0; i < 16; i++) {
                        float v = f == F_BC4S ? (ch[i] + 1) / 2 : ch[i];
                        px[i][0] = px[i][1] = px[i][2] = to8(v), px[i][3] = 255;
                    }
                    break;
                case F_BC5U: case F_BC5S:
                    bc4_values(b, f == F_BC5S, ch);
                    bc4_values(b + 8, f == F_BC5S, ch2);
                    for (int i = 0; i < 16; i++) {
                        float r = f == F_BC5S ? (ch[i] + 1) / 2 : ch[i], g = f == F_BC5S ? (ch2[i] + 1) / 2 : ch2[i];
                        px[i][0] = to8(r), px[i][1] = to8(g), px[i][2] = 0, px[i][3] = 255;
                    }
                    break;
                case F_BC7: bc7_block(b, px); break;
                case F_BC6U: case F_BC6S: bc6_block(b, f == F_BC6S, layouts, fv); break;
                default: break;
                }
                for (int i = 0; i < 16; i++) {
                    uint32_t x = bx * 4 + (uint32_t)(i & 3), y = by * 4 + (uint32_t)(i >> 2);
                    if (x >= w || y >= h)
                        continue;
                    if (kind == OUTF)
                        PUT(x, y, fv[i][0], fv[i][1], fv[i][2], 1.0f);
                    else
                        memcpy(o8 + ((size_t)y * w + x) * 4, px[i], 4);
                }
            }
    blocks_done:
        rt_free(layouts);
    } else {
        int bytes = pixel_bits(f, rgb_bits) / 8;
        int shift[4] = { 0 }, nbits[4] = { 0 };
        for (int c = 0; c < 4 && f == F_MASK; c++) {
            uint32_t m = masks[c];
            if (!m)
                continue;
            while (!(m & 1))
                m >>= 1, shift[c]++;
            while (m & 1)
                m >>= 1, nbits[c]++;
        }
        for (uint32_t y = 0; y < h; y++) {
            if ((size_t)(y + 1) * pitch > avail)
                break;
            const uint8_t *row = src + (size_t)y * pitch;
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *p = row + (size_t)x * (size_t)bytes;
                double r = 0, g = 0, b = 0, a = 1;
                switch (f) {
                case F_MASK: {
                    uint32_t v = 0;
                    for (int k = 0; k < bytes; k++)
                        v |= (uint32_t)p[k] << (8 * k);
                    double ch[4] = { 0, 0, 0, 1 };
                    for (int c = 0; c < 4; c++)
                        if (nbits[c])
                            ch[c] = (double)((v >> shift[c]) & ((1u << nbits[c]) - 1)) / (double)((1u << nbits[c]) - 1);
                    if (lum)
                        r = g = b = ch[0], a = masks[3] ? ch[3] : 1;
                    else if (alpha_only)
                        r = g = b = 1, a = ch[3];
                    else
                        r = ch[0], g = ch[1], b = ch[2], a = masks[3] ? ch[3] : 1;
                    break;
                }
                case F_RGBA32F: r = from_f32(p), g = from_f32(p + 4), b = from_f32(p + 8), a = from_f32(p + 12); break;
                case F_RGB32F: r = from_f32(p), g = from_f32(p + 4), b = from_f32(p + 8); break;
                case F_RG32F: r = from_f32(p), g = from_f32(p + 4); break;
                case F_R32F: r = g = b = from_f32(p); break;
                case F_RGBA16F:
                    r = from_half(le16(p)), g = from_half(le16(p + 2)), b = from_half(le16(p + 4));
                    a = from_half(le16(p + 6));
                    break;
                case F_RG16F: r = from_half(le16(p)), g = from_half(le16(p + 2)); break;
                case F_R16F: r = g = b = from_half(le16(p)); break;
                case F_RGBA16:
                    r = le16(p) / 65535.0, g = le16(p + 2) / 65535.0, b = le16(p + 4) / 65535.0;
                    a = le16(p + 6) / 65535.0;
                    break;
                case F_RGBA16S:
                    r = (snorm((int16_t)le16(p), 16) + 1) / 2, g = (snorm((int16_t)le16(p + 2), 16) + 1) / 2;
                    b = (snorm((int16_t)le16(p + 4), 16) + 1) / 2, a = (snorm((int16_t)le16(p + 6), 16) + 1) / 2;
                    break;
                case F_RG16: r = le16(p) / 65535.0, g = le16(p + 2) / 65535.0; break;
                case F_RG16S:
                    r = (snorm((int16_t)le16(p), 16) + 1) / 2, g = (snorm((int16_t)le16(p + 2), 16) + 1) / 2;
                    break;
                case F_R16: r = g = b = le16(p) / 65535.0; break;
                case F_R16S: r = g = b = (snorm((int16_t)le16(p), 16) + 1) / 2; break;
                case F_RGBA8: r = p[0] / 255.0, g = p[1] / 255.0, b = p[2] / 255.0, a = p[3] / 255.0; break;
                case F_RGBA8S:
                    r = (snorm((int8_t)p[0], 8) + 1) / 2, g = (snorm((int8_t)p[1], 8) + 1) / 2;
                    b = (snorm((int8_t)p[2], 8) + 1) / 2, a = (snorm((int8_t)p[3], 8) + 1) / 2;
                    break;
                case F_BGRA8: r = p[2] / 255.0, g = p[1] / 255.0, b = p[0] / 255.0, a = p[3] / 255.0; break;
                case F_BGRX8: r = p[2] / 255.0, g = p[1] / 255.0, b = p[0] / 255.0; break;
                case F_RG8: r = p[0] / 255.0, g = p[1] / 255.0; break;
                case F_RG8S: r = (snorm((int8_t)p[0], 8) + 1) / 2, g = (snorm((int8_t)p[1], 8) + 1) / 2; break;
                case F_R8: r = g = b = p[0] / 255.0; break;
                case F_R8S: r = g = b = (snorm((int8_t)p[0], 8) + 1) / 2; break;
                case F_A8: r = g = b = 1, a = p[0] / 255.0; break;
                case F_RGB10A2: {
                    uint32_t v = le32(p);
                    r = (v & 1023) / 1023.0, g = ((v >> 10) & 1023) / 1023.0, b = ((v >> 20) & 1023) / 1023.0;
                    a = (v >> 30) / 3.0;
                    break;
                }
                case F_RG11B10F: {
                    uint32_t v = le32(p);
                    r = from_small_float(v & 2047, 6), g = from_small_float((v >> 11) & 2047, 6);
                    b = from_small_float(v >> 22, 5);
                    break;
                }
                case F_RGB9E5: {
                    uint32_t v = le32(p);
                    double s = rt_ldexp(1.0, (int)(v >> 27) - 15 - 9);
                    r = (v & 511) * s, g = ((v >> 9) & 511) * s, b = ((v >> 18) & 511) * s;
                    break;
                }
                case F_B5G6R5: {
                    uint32_t v = le16(p);
                    r = (v >> 11) / 31.0, g = ((v >> 5) & 63) / 63.0, b = (v & 31) / 31.0;
                    break;
                }
                case F_B5G5R5A1: {
                    uint32_t v = le16(p);
                    r = ((v >> 10) & 31) / 31.0, g = ((v >> 5) & 31) / 31.0, b = (v & 31) / 31.0, a = (double)(v >> 15);
                    break;
                }
                case F_B4G4R4A4: {
                    uint32_t v = le16(p);
                    r = ((v >> 8) & 15) / 15.0, g = ((v >> 4) & 15) / 15.0, b = (v & 15) / 15.0, a = (v >> 12) / 15.0;
                    break;
                }
                default: break;
                }
                PUT(x, y, r, g, b, a);
            }
        }
    }
#undef PUT
    // alpha: premultiplied colours divided back, opaque ones made so
    size_t n = (size_t)w * h;
    if (alpha_mode == 3) {
        for (size_t i = 0; i < n; i++) {
            if (kind == OUTF)
                fl[4 * i + 3] = 1;
            else if (kind == OUT16)
                o16[4 * i + 3] = 65535;
            else
                o8[4 * i + 3] = 255;
        }
    } else if (alpha_mode == 2 || premul) {
        for (size_t i = 0; i < n; i++) {
            if (kind == OUTF) {
                float a = fl[4 * i + 3];
                if (a > 0 && a < 1)
                    for (int c = 0; c < 3; c++)
                        fl[4 * i + c] /= a;
            } else if (kind == OUT16) {
                uint32_t a = o16[4 * i + 3];
                if (a && a < 65535)
                    for (int c = 0; c < 3; c++) {
                        uint32_t v = (o16[4 * i + c] * 65535u + a / 2) / a;
                        o16[4 * i + c] = (uint16_t)(v > 65535 ? 65535 : v);
                    }
            } else {
                uint32_t a = o8[4 * i + 3];
                if (a && a < 255)
                    for (int c = 0; c < 3; c++) {
                        uint32_t v = (o8[4 * i + c] * 255u + a / 2) / a;
                        o8[4 * i + c] = (uint8_t)(v > 255 ? 255 : v);
                    }
            }
        }
    }
    if (kind == OUTF) { // high dynamic range: linear light (1.0 the reference white) as PQ
        for (size_t i = 0; i < n; i++) {
            for (int c = 0; c < 3; c++)
                o16[4 * i + c] = raster_pq(fl[4 * i + c]);
            float a = fl[4 * i + 3];
            o16[4 * i + 3] = (uint16_t)(a <= 0 ? 0 : a >= 1 ? 65535 : a * 65535 + 0.5f);
        }
        rt_free(fl);
        raster_set_pq(out);
    }
    out->alpha = true;
    out->damaged = damaged;
    static const char *const names[] = {
        "", "", "BC1", "BC2", "BC3", "BC4", "BC4 signed", "BC5", "BC5 signed", "BC6H", "BC6H signed", "BC7",
    };
    if (f >= F_BC1 && f <= F_BC7)
        rt_snprintf(out->what, sizeof(out->what), "DDS (%s%s)", names[f], premul || alpha_mode == 2 ? ", premultiplied" : "");
    else
        rt_snprintf(out->what, sizeof(out->what), "DDS (%s%s)", what, kind == OUTF ? ", HDR" : "");
    return true;
}
