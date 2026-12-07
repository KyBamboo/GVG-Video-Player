// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmv8.c - WMV 7 and WMV 8 video decoder (see wmv8.h). Every code table, scan and
// rule here was measured by building streams and reading what Windows' decoder made
// of them, then checked to the sample against Windows on random streams and its
// encoder's (tools/wmv8probe, whose README has the evidence for each piece);
// nothing of Microsoft's decoder was looked into, and no other decoder's source.
//
// The layers, as found: WMV 7 key frames code each macroblock's DC and AC by
// prediction from neighbours (H.263 style), with three AC table sets and escapes;
// its P frames add skip bits, motion vectors (median prediction, half pixels,
// alternating rounding) and inter blocks; at low bit rates and sizes intra
// macroblocks in P frames take their DC from neighbouring pixels. WMV 8 keeps the
// macroblock layer and adds a skip map, new macroblock code tables, a deblocking
// filter (MPEG-4 Part 2's), a four-tap sub-pixel filter, 8x4 and 4x8 transforms and a
// choice of vector predictor. Its X8 key frames (another intra coding: spatial
// prediction from neighbouring pixels) are wmv8x8.c's.
//
// Microsoft's MPEG-4 v3 (DivX 3, "version 3" here) is WMV 7's macroblock layer with
// rules of its own, found against Windows' MPEG-4 v3 decoder (tools/mp43probe): a
// shorter picture header (no frame rate, bit rate, rounding flag or per-macroblock
// selectors), MPEG-4 Part 2's DC scaler (luma and chroma apart), a tie of the DC
// gradients predicted from the top, MPEG-4's zigzag and alternate scans, the escape's
// second form adding the longest run without the 1 in intra blocks, its third form of fixed fields
// (last, run 6, level 8), slices that cut DC and AC prediction (as many as the first key frame said), and
// WMV 7's frame rate, bit rate and rounding flag as a trailer after a key frame's macroblocks, read only when 17 bits
// or more are left there (else rounding is always 0).
//
// Its MPEG-4 v2 (MP42, "version 2") and v1 (MPG4, "version 1"), found against Windows' MPEG-4 decoder
// (tools/mp42probe), have H.263's macroblock layer instead, with MPEG-4 Part 2's code tables: luma pattern codes
// (cbpy), vector differences, the intra coefficient table for intra luma blocks and the inter one for every other
// block, DC differences by MPEG-4's size codes with every bit inverted, a DC scale of 8, H.263 dequantisation, and the
// transform, motion compensation (rounding 0) and vector rule (prediction + difference kept to -63..63) of version 3.
// Version 2: its own chroma pattern codes in key frames and its own type and pattern codes in P frames (where an
// inter macroblock with both chroma blocks coded takes cbpy uninverted), a skip-bits flag, AC prediction and DC
// prediction from the neighbours as version 3 has them (slices included), version 3's escapes (the second form
// adding the longest run in inter blocks too). Version 1: 37 unread bits before each picture header (a start code
// and a picture number), H.263's mcbpc codes (every type but plain inter read as intra, with no quantiser change;
// cbpy inverted for every macroblock of a P frame, intra ones too), a skip bit on every macroblock of a P frame, each
// block's DC predicted from the plane's previous block in coding order (128 at each macroblock row's start), no AC
// prediction, H.263's escape (last, run 6, level 8), an uncoded intra block's pixels its DC level kept to 8 bits rather
// than clipped, and slices that change nothing.
#include "wmv8.h"
#include "bits.h"
#include "wmv8_tables.h"
#include "wmv8x8.h"
#include "mpeg4_tables.h"

// ---------------------------------------------------------------------------
// Code tables: trees built once from wmv8_tables.h (and, for versions 1 and 2, mpeg4_tables.h)

enum {
    T_DC = 0,           // 4: luma, chroma of DC table 0; luma, chroma of table 1
    T_AC = T_DC + 4,    // 8: intra luma 0-2, intra chroma 0-2; MPEG-4's intra and inter tables (versions 1, 2)
    T_MBI = T_AC + 8,   // key-frame pattern codes
    T_MBP7,             // WMV 7 P macroblock codes
    T_MBP8,             // 3: WMV 8's tables A, B, C
    T_MV = T_MBP8 + 3,  // 2
    T_M4DC = T_MV + 2,  // 2: versions 1 and 2: DC size, luma and chroma (MPEG-4's codes inverted)
    T_CBPY = T_M4DC + 2, // cbpy (the intra meaning)
    T_MVD,              // vector difference -32..32 (a = the value)
    T_MCBPC_I,          // version 1: H.263's key-frame mcbpc (a = type, b = chroma pattern; a -1 stuffing)
    T_MCBPC_P,          // version 1: H.263's P mcbpc
    T_V2I,              // version 2: key-frame chroma pattern
    T_V2P,              // version 2: P type (a 1 intra) and chroma pattern
    T_COUNT
};

enum { AC_M4_INTRA = 6, AC_M4_INTER = 7 };

// Versions 1 and 2's code tables as trees take them: MPEG-4's coefficient tables with the escape (a = -1) last
static W8Code m4_ac[2][103], m4_dc[2][13], m4_cbpy[16], m4_mvd[65], m4_mcbpc_i[9], m4_mcbpc_p[21];
// version 2's own (m2key.py's CBPC_I, m2p.py's MBTYPE_P): code, length, intra, chroma pattern
static const W8Code v2_cbpc_i[4] = { { 0x1, 1, 0, 0 }, { 0x1, 2, 0, 3 }, { 0x1, 3, 0, 2 }, { 0x0, 3, 0, 1 } };
static const W8Code v2_type_p[8] = { { 0x1, 1, 0, 0 }, { 0x0, 2, 0, 1 }, { 0x3, 3, 0, 2 }, { 0x9, 5, 0, 3 },
                                     { 0x5, 4, 1, 0 }, { 0x21, 7, 1, 1 }, { 0x20, 7, 1, 2 }, { 0x11, 6, 1, 3 } };

static void m4_convert(W8Code *out, const Mp4vCode *in, int n, int kind)
{
    for (int i = 0; i < n; i++) {
        out[i].code = in[i].code;
        out[i].len = in[i].len;
        int v = in[i].value;
        if (kind == 1) { // coefficients: last, run, level
            out[i].a = (int8_t)(v >> 12);
            out[i].b = (int8_t)((v >> 6) & 63);
            out[i].c = (int8_t)(v & 63);
        } else if (kind == 2) { // mcbpc: type, chroma pattern (stuffing: -1)
            out[i].a = (int8_t)(v < 0 ? -1 : v >> 4);
            out[i].b = (int8_t)(v < 0 ? 0 : v & 15);
        } else if (kind == 3) { // DC size, its code's bits inverted
            out[i].code = in[i].code ^ ((1u << in[i].len) - 1);
            out[i].a = (int8_t)v;
        } else {
            out[i].a = (int8_t)v;
        }
    }
}

#define FAST_BITS 9

typedef struct Tree {
    int16_t (*node)[2];
    uint16_t *fast; // by the next FAST_BITS bits: symbol << 4 | length, 0 if longer than that
} Tree;

static Tree trees[T_COUNT];
static const W8Code *tables[T_COUNT];
static uint8_t max_level[8][2][64]; // the largest level of a code with this last and run (escape form 1)
static uint8_t max_run[8][2][128];  // the largest run of a code with this last and level, + 1 (escape form 2)

static bool build_tree(Tree *t, const W8Code *codes, int n)
{
    int total = 1;
    for (int i = 0; i < n; i++)
        total += codes[i].len;
    t->node = rt_alloc((size_t)total * sizeof(t->node[0]));
    t->fast = rt_alloc(sizeof(uint16_t) << FAST_BITS);
    if (!t->node || !t->fast)
        return false;
    int next = 1;
    for (int sym = 0; sym < n; sym++) {
        int node = 0;
        for (int b = codes[sym].len - 1; b >= 0; b--) {
            int bit = (int)((codes[sym].code >> b) & 1);
            if (b == 0) {
                t->node[node][bit] = (int16_t)(-sym - 1);
            } else {
                if (!t->node[node][bit])
                    t->node[node][bit] = (int16_t)next++;
                node = t->node[node][bit];
            }
        }
        if (codes[sym].len <= FAST_BITS) {
            int free_bits = FAST_BITS - codes[sym].len;
            uint32_t first = codes[sym].code << free_bits;
            for (uint32_t k = 0; k < (1u << free_bits); k++)
                t->fast[first + k] = (uint16_t)(sym << 4 | codes[sym].len);
        }
    }
    return true;
}

static bool tables_ok;

// MPEG-4 v3's scans (tools/mp43probe: scan_probe.py, the AC prediction ones from random frames): the zigzag (intra
// blocks without AC prediction, and inter blocks), the alternate-horizontal (predicting from the top) and the
// alternate-vertical (from the left)
static const uint8_t v3_scan_zigzag[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48,
                                            41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22,
                                            15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55,
                                            62, 63 };
static const uint8_t v3_scan_top[64] = { 0, 1, 2, 3, 8, 9, 16, 17, 10, 11, 4, 5, 6, 7, 15, 14, 13, 12, 19, 18, 24, 25,
                                         32, 33, 26, 27, 20, 21, 22, 23, 28, 29, 30, 31, 34, 35, 40, 41, 48, 49, 42, 43,
                                         36, 37, 38, 39, 44, 45, 46, 47, 50, 51, 56, 57, 58, 59, 52, 53, 54, 55, 60, 61,
                                         62, 63 };
static const uint8_t v3_scan_left[64] = { 0, 8, 16, 24, 1, 9, 2, 10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3,
                                          11, 4, 12, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5, 13, 6, 14, 21, 29,
                                          36, 44, 52, 60, 37, 45, 53, 61, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47,
                                          55, 63 };

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    bool ok = true;
    for (int i = 0; i < 4; i++) {
        tables[T_DC + i] = w8_dc[i];
        ok &= build_tree(&trees[T_DC + i], w8_dc[i], 120);
    }
    m4_convert(m4_ac[0], mp4v_tcoef_intra, 102, 1);
    m4_convert(m4_ac[1], mp4v_tcoef_inter, 102, 1);
    for (int i = 0; i < 2; i++)
        m4_ac[i][102] = (W8Code){ 0x3, 7, -1, 0, 0 }; // the escape, 0000011
    m4_convert(m4_dc[0], mp4v_dc_luma, 13, 3);
    m4_convert(m4_dc[1], mp4v_dc_chroma, 13, 3);
    m4_convert(m4_cbpy, mp4v_cbpy, 16, 0);
    m4_convert(m4_mvd, mp4v_mvd, 65, 0);
    m4_convert(m4_mcbpc_i, mp4v_mcbpc_i, 9, 2);
    m4_convert(m4_mcbpc_p, mp4v_mcbpc_p, 21, 2);
    for (int i = 0; i < 8; i++) {
        const W8Code *t = i < 6 ? w8_ac[i] : m4_ac[i - 6];
        int count = i < 6 ? w8_ac_count[i] : 103;
        tables[T_AC + i] = t;
        ok &= build_tree(&trees[T_AC + i], t, count);
        for (int k = 0; k < count; k++) {
            const W8Code *c = &t[k];
            if (c->a < 0)
                continue;
            if (c->c > max_level[i][c->a][c->b])
                max_level[i][c->a][c->b] = (uint8_t)c->c;
            if (c->b + 1 > max_run[i][c->a][c->c])
                max_run[i][c->a][c->c] = (uint8_t)(c->b + 1);
        }
    }
    tables[T_MBI] = w8_mb_i;
    ok &= build_tree(&trees[T_MBI], w8_mb_i, 64);
    tables[T_MBP7] = w8_mb_p7;
    ok &= build_tree(&trees[T_MBP7], w8_mb_p7, 128);
    for (int i = 0; i < 3; i++) {
        tables[T_MBP8 + i] = w8_mb_p8[i];
        ok &= build_tree(&trees[T_MBP8 + i], w8_mb_p8[i], 128);
    }
    for (int i = 0; i < 2; i++) {
        tables[T_MV + i] = w8_mv[i];
        ok &= build_tree(&trees[T_MV + i], w8_mv[i], 1100);
    }
    static const struct { int t; const W8Code *codes; int n; } m4[] = {
        { T_M4DC, m4_dc[0], 13 }, { T_M4DC + 1, m4_dc[1], 13 }, { T_CBPY, m4_cbpy, 16 }, { T_MVD, m4_mvd, 65 },
        { T_MCBPC_I, m4_mcbpc_i, 9 }, { T_MCBPC_P, m4_mcbpc_p, 21 }, { T_V2I, v2_cbpc_i, 4 }, { T_V2P, v2_type_p, 8 },
    };
    for (size_t i = 0; i < ARRAY_COUNT(m4); i++) {
        tables[m4[i].t] = m4[i].codes;
        ok &= build_tree(&trees[m4[i].t], m4[i].codes, m4[i].n);
    }
    tables_ok = ok;
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

// The next symbol of a code, or -1 if the bits are no codeword.
static inline int vlc(Bits *b, int table)
{
    const Tree *t = &trees[table];
    uint32_t e = t->fast[bits_peek(b, FAST_BITS)];
    if (e) {
        bits_skip(b, e & 15);
        return (int)(e >> 4);
    }
    int node = 0;
    for (;;) {
        int v = t->node[node][bits_u1(b)];
        if (v < 0)
            return -v - 1;
        if (v == 0 || b->overrun)
            return -1;
        node = v;
    }
}

// 0, 10, 11 -> 0, 1, 2
static inline int code012(Bits *b)
{
    return !bits_u1(b) ? 0 : 1 + (int)bits_u1(b);
}

// ---------------------------------------------------------------------------
// Transforms

// A C int's value (32 bits, wrapping): Windows' transform wraps on extreme blocks as C's int does (idct_fit.py).
static inline int32_t wr(int64_t v)
{
    return (int32_t)(uint32_t)(uint64_t)v;
}

enum { W1 = 2841, W2 = 2676, W3 = 2408, W5 = 1609, W6 = 1108, W7 = 565 };

// MPEG-2's reference decoder's fast inverse transform, row pass (in place on 8 values).
static void idct_row(int32_t *b)
{
    int64_t x1 = wr((int64_t)b[4] * 2048), x2 = b[6], x3 = b[2], x4 = b[1], x5 = b[7], x6 = b[5], x7 = b[3], x0, x8;
    if (!(x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        int32_t v = wr((int64_t)b[0] * 8);
        for (int i = 0; i < 8; i++)
            b[i] = v;
        return;
    }
    x0 = wr((int64_t)b[0] * 2048 + 128);
    x8 = wr(W7 * (x4 + x5));
    x4 = wr(x8 + (W1 - W7) * x4);
    x5 = wr(x8 - (W1 + W7) * x5);
    x8 = wr(W3 * (x6 + x7));
    x6 = wr(x8 - (W3 - W5) * x6);
    x7 = wr(x8 - (W3 + W5) * x7);
    x8 = wr(x0 + x1);
    x0 = wr(x0 - x1);
    x1 = wr(W6 * (x3 + x2));
    x2 = wr(x1 - (W2 + W6) * x2);
    x3 = wr(x1 + (W2 - W6) * x3);
    x1 = wr(x4 + x6);
    x4 = wr(x4 - x6);
    x6 = wr(x5 + x7);
    x5 = wr(x5 - x7);
    x7 = wr(x8 + x3);
    x8 = wr(x8 - x3);
    x3 = wr(x0 + x2);
    x0 = wr(x0 - x2);
    x2 = wr(wr(181 * wr(x4 + x5)) + 128) >> 8;
    x4 = wr(wr(181 * wr(x4 - x5)) + 128) >> 8;
    b[0] = wr(x7 + x1) >> 8;
    b[1] = wr(x3 + x2) >> 8;
    b[2] = wr(x0 + x4) >> 8;
    b[3] = wr(x8 + x6) >> 8;
    b[4] = wr(x8 - x6) >> 8;
    b[5] = wr(x0 - x4) >> 8;
    b[6] = wr(x3 - x2) >> 8;
    b[7] = wr(x7 - x1) >> 8;
}

// Its column pass, on 8 values `step` apart.
static void idct_col(int32_t *b, int step)
{
    int64_t x1 = wr((int64_t)b[4 * step] * 256), x2 = b[6 * step], x3 = b[2 * step], x4 = b[1 * step], x5 = b[7 * step],
            x6 = b[5 * step], x7 = b[3 * step], x0, x8;
    if (!(x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        int32_t v = wr((int64_t)b[0] + 32) >> 6;
        for (int i = 0; i < 8; i++)
            b[i * step] = v;
        return;
    }
    x0 = wr((int64_t)b[0] * 256 + 8192);
    x8 = wr(W7 * (x4 + x5) + 4);
    x4 = wr(x8 + (W1 - W7) * x4) >> 3;
    x5 = wr(x8 - (W1 + W7) * x5) >> 3;
    x8 = wr(W3 * (x6 + x7) + 4);
    x6 = wr(x8 - (W3 - W5) * x6) >> 3;
    x7 = wr(x8 - (W3 + W5) * x7) >> 3;
    x8 = wr(x0 + x1);
    x0 = wr(x0 - x1);
    x1 = wr(W6 * (x3 + x2) + 4);
    x2 = wr(x1 - (W2 + W6) * x2) >> 3;
    x3 = wr(x1 + (W2 - W6) * x3) >> 3;
    x1 = wr(x4 + x6);
    x4 = wr(x4 - x6);
    x6 = wr(x5 + x7);
    x5 = wr(x5 - x7);
    x7 = wr(x8 + x3);
    x8 = wr(x8 - x3);
    x3 = wr(x0 + x2);
    x0 = wr(x0 - x2);
    x2 = wr(wr(181 * wr(x4 + x5)) + 128) >> 8;
    x4 = wr(wr(181 * wr(x4 - x5)) + 128) >> 8;
    b[0 * step] = wr(x7 + x1) >> 14;
    b[1 * step] = wr(x3 + x2) >> 14;
    b[2 * step] = wr(x0 + x4) >> 14;
    b[3 * step] = wr(x8 + x6) >> 14;
    b[4 * step] = wr(x8 - x6) >> 14;
    b[5 * step] = wr(x0 - x4) >> 14;
    b[6 * step] = wr(x3 - x2) >> 14;
    b[7 * step] = wr(x7 - x1) >> 14;
}

void wmv8_idct_row(int32_t *b)
{
    idct_row(b);
}

void wmv8_idct_col(int32_t *b, int step)
{
    idct_col(b, step);
}

static void idct8x8(int32_t *c)
{
    for (int y = 0; y < 8; y++)
        idct_row(c + 8 * y);
    for (int x = 0; x < 8; x++)
        idct_col(c + x, 8);
}

// WMV 8's 4-point pass (abt_fit5.py): W4 2896, W2 3784, W6 1568, on 4 values `step` apart.
static void p4(int32_t *x, int step, int64_t rnd, int shift)
{
    int64_t x0 = x[0], x1 = x[step], x2 = x[2 * step], x3 = x[3 * step];
    int64_t a0 = 2896 * (x0 + x2), a1 = 2896 * (x0 - x2), b0 = 3784 * x1 + 1568 * x3, b1 = 1568 * x1 - 3784 * x3;
    x[0] = (int32_t)((a0 + b0 + rnd) >> shift);
    x[step] = (int32_t)((a1 + b1 + rnd) >> shift);
    x[2 * step] = (int32_t)((a1 - b1 + rnd) >> shift);
    x[3 * step] = (int32_t)((a0 - b0 + rnd) >> shift);
}

// 8 wide, 4 high (rows of 8): MPEG-2's row pass on each row, then the 4-point pass down the columns.
static void idct8x4(int32_t *c)
{
    for (int y = 0; y < 4; y++)
        idct_row(c + 8 * y);
    for (int x = 0; x < 8; x++)
        p4(c + x, 8, 1 << 16, 17);
}

// 4 wide, 8 high (rows of 4): the 4-point pass along each row, then MPEG-2's column pass.
static void idct4x8(int32_t *c)
{
    for (int y = 0; y < 8; y++)
        p4(c + 4 * y, 1, 128, 8);
    for (int x = 0; x < 4; x++)
        idct_col(c + x, 4);
}

static inline uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// ---------------------------------------------------------------------------
// The decoder's state

#define BORDER 48 // luma pixels of edge extension around each picture (vectors reach 32 and a filter's taps beyond)

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3]; // the top-left coded pixel of each plane
} Frame;

// What a block's neighbours predict from: its DC level, its final first row and column of levels, and the stamp of the
// frame in which it was an intra block (else it doesn't count).
typedef struct BlockInfo {
    int16_t dc;
    int16_t row[8], col[8]; // levels at (0, 1..7) and (1..7, 0); [0] unused
    uint32_t stamp;
    uint8_t coded; // key frames: has AC, for the pattern prediction
} BlockInfo;

struct Wmv8Decoder {
    int version; // 7 or 8; 3, 2, 1 for Microsoft MPEG-4 v3, v2, v1
    int width, height, mbw, mbh;
    int stride[3];
    Frame frame[2];
    int cur;          // the frame decoded last
    bool have_ref, ready;
    int64_t pts;
    int type;
    bool damaged;
    uint32_t stamp;   // per frame decoded

    // WMV 8's settings
    bool sw_mspel, sw_loop, sw_abt, sw_x8, sw_tlmv, sw_permb;
    int slices8;
    // from the last key frame
    int kbit;         // WMV 7: the key frame's bit rate field (WMV 8: the settings')
    bool flip;        // WMV 7: the rounding flag
    int slice_rows;
    int v3_slices; // MPEG-4 v3, v2: the slice count of the first key frame decoded, which later ones keep (as Windows')
    bool inter_intra; // WMV 7: intra macroblocks in P frames take DC from neighbouring pixels
    int rnd_last;
    int prev_dc[3];   // MPEG-4 v1: each plane's previous intra block's DC level on this macroblock row

    // this frame
    int q, scale, p0, scale_c, p0_c; // (luma; chroma: MPEG-4 v3's own, else the same)
    int dc_table, rl, rl_chroma, mv_table, cbp_table;
    bool per_mb, skip_bits, mspel;
    int abt_mode;     // 0 off, 1 one type for the frame, 2 per macroblock
    int abt_type;
    int rnd;
    bool esc3_known;
    int esc3_ll, esc3_rl;

    BlockInfo *blk[3]; // luma (2 mbw x 2 mbh), chroma (mbw x mbh)
    int bw[3];
    int8_t (*mv)[2];   // per macroblock, this frame
    uint8_t *skip;     // WMV 8's skip map
    X8State *x8;       // WMV 8 streams whose settings allow X8 key frames
};

static bool alloc_frame(Wmv8Decoder *d, Frame *f)
{
    int lw = d->stride[0], lh = d->mbh * 16 + 2 * BORDER, cw = d->stride[1], ch = d->mbh * 8 + BORDER;
    f->mem = rt_alloc((size_t)lw * lh + 2 * (size_t)cw * ch);
    if (!f->mem)
        return false;
    f->plane[0] = f->mem + (size_t)BORDER * lw + BORDER;
    f->plane[1] = f->mem + (size_t)lw * lh + (size_t)(BORDER / 2) * cw + BORDER / 2;
    f->plane[2] = f->mem + (size_t)lw * lh + (size_t)cw * ch + (size_t)(BORDER / 2) * cw + BORDER / 2;
    return true;
}

Wmv8Decoder *wmv8_create(uint32_t fourcc, int width, int height, const uint8_t *priv, size_t priv_size)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    if (!tables_ok || width <= 0 || height <= 0 || width > 4096 || height > 4096)
        return NULL;
    int version = fourcc == WMV8_FOURCC_WMV1 ? 7 : fourcc == WMV8_FOURCC_WMV2 ? 8 : fourcc == WMV8_FOURCC_MP43 ? 3
                : fourcc == WMV8_FOURCC_MP42 ? 2 : fourcc == WMV8_FOURCC_MPG4 ? 1 : 0;
    if (!version)
        return NULL;
    Wmv8Decoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->version = version;
    if (d->version == 8) {
        // frame rate (5), bit rate (11), six switches, a slice count (3), 7 bits (w8_survey.py)
        if (priv_size < 4) {
            rt_free(d);
            return NULL;
        }
        Bits b;
        bits_init(&b, priv, priv_size);
        bits_skip(&b, 5);
        d->kbit = (int)bits_u(&b, 11);
        d->sw_mspel = bits_u1(&b);
        d->sw_loop = bits_u1(&b);
        d->sw_abt = bits_u1(&b);
        d->sw_x8 = bits_u1(&b);
        d->sw_tlmv = bits_u1(&b);
        d->sw_permb = bits_u1(&b);
        d->slices8 = (int)bits_u(&b, 3);
        if (!d->slices8) { // (Windows refuses such a stream)
            rt_free(d);
            return NULL;
        }
    }
    d->width = width;
    d->height = height;
    d->mbw = (width + 15) / 16;
    d->mbh = (height + 15) / 16;
    d->stride[0] = d->mbw * 16 + 2 * BORDER;
    d->stride[1] = d->stride[2] = d->mbw * 8 + BORDER;
    d->bw[0] = 2 * d->mbw;
    d->bw[1] = d->bw[2] = d->mbw;
    bool ok = alloc_frame(d, &d->frame[0]) && alloc_frame(d, &d->frame[1]);
    for (int p = 0; p < 3 && ok; p++)
        ok = (d->blk[p] = rt_alloc((size_t)d->bw[p] * (p ? d->mbh : 2 * d->mbh) * sizeof(BlockInfo))) != NULL;
    ok = ok && (d->mv = rt_alloc((size_t)d->mbw * d->mbh * sizeof(d->mv[0]))) && (d->skip = rt_alloc((size_t)d->mbw * d->mbh));
    if (ok && d->version == 8 && d->sw_x8)
        ok = (d->x8 = wmv8_x8_create(d->mbw, d->mbh)) != NULL;
    if (!ok) {
        wmv8_destroy(d);
        return NULL;
    }
    return d;
}

void wmv8_destroy(Wmv8Decoder *d)
{
    if (!d)
        return;
    for (int i = 0; i < 2; i++)
        rt_free(d->frame[i].mem);
    for (int p = 0; p < 3; p++)
        rt_free(d->blk[p]);
    rt_free(d->mv);
    rt_free(d->skip);
    wmv8_x8_destroy(d->x8);
    rt_free(d);
}

bool wmv8_may_use_x8(const Wmv8Decoder *d)
{
    return d->version == 8 && d->sw_x8;
}

void wmv8_reset(Wmv8Decoder *d)
{
    d->have_ref = false;
    d->ready = false;
}

bool wmv8_output(Wmv8Decoder *d, Wmv8Picture *out)
{
    if (!d->ready)
        return false;
    d->ready = false;
    const Frame *f = &d->frame[d->cur];
    for (int p = 0; p < 3; p++) {
        out->plane[p] = f->plane[p];
        out->stride[p] = d->stride[p];
    }
    out->width = d->width;
    out->height = d->height;
    out->type = d->type;
    out->pts = d->pts;
    out->damaged = d->damaged;
    return true;
}

// ---------------------------------------------------------------------------
// Coefficients

// A block's coefficient codes into lv (raster places): positions from `pos` + 1 on in `scan`, up to `last_pos`. False
// on bits that make no sense.
static bool read_ac(Wmv8Decoder *d, Bits *b, int table, const uint8_t *scan, int pos, int last_pos, int32_t *lv)
{
    const W8Code *t = tables[T_AC + table];
    // the escape's second form without the 1: MPEG-4 v3's intra blocks, every block of v2's
    int run_less = (d->version == 3 && pos >= 0) || d->version == 2;
    for (;;) {
        int sym = vlc(b, T_AC + table);
        if (sym < 0)
            return false;
        int last, run, level, sign;
        if (t[sym].a < 0 && d->version == 1) { // MPEG-4 v1's escape, H.263's: last, run (6), level (8, two's complement)
            last = (int)bits_u1(b);
            run = (int)bits_u(b, 6);
            level = (int)bits_u(b, 8);
            sign = level >= 128;
            level = sign ? 256 - level : level; // (0 and -128 taken as they are, as Windows does)
        } else if (t[sym].a < 0) { // the escape
            if (bits_u1(b)) { // form 1: the code's level plus the table's largest for its last and run
                if ((sym = vlc(b, T_AC + table)) < 0 || t[sym].a < 0)
                    return false;
                last = t[sym].a;
                run = t[sym].b;
                level = t[sym].c + max_level[table][last][run];
                sign = (int)bits_u1(b);
            } else if (bits_u1(b)) { // form 2: the run plus the table's largest for its last and level, plus 1
                if ((sym = vlc(b, T_AC + table)) < 0 || t[sym].a < 0)
                    return false;
                last = t[sym].a;
                level = t[sym].c;
                run = t[sym].b + max_run[table][last][level] - run_less;
                sign = (int)bits_u1(b);
            } else if (d->version <= 3) { // MPEG-4 v3's (and v2's) form 3: last, run (6), level (8, two's complement)
                last = (int)bits_u1(b);
                run = (int)bits_u(b, 6);
                level = (int)bits_u(b, 8);
                sign = level >= 128;
                level = sign ? 256 - level : level;
                if (!level && d->version == 3)
                    return false; // (v2: a level of 0 taken, as Windows does)
            } else { // form 3: last, the lengths on the frame's first such escape, run, sign, level
                last = (int)bits_u1(b);
                if (!d->esc3_known) {
                    if (d->q < 8) {
                        int v = (int)bits_u(b, 3);
                        d->esc3_ll = v ? v : 8 + (int)bits_u1(b);
                    } else {
                        int n = 0;
                        while (n < 6 && !bits_u1(b))
                            n++;
                        d->esc3_ll = 2 + n;
                    }
                    d->esc3_rl = (int)bits_u(b, 2) + 3;
                    d->esc3_known = true;
                }
                run = (int)bits_u(b, d->esc3_rl);
                sign = (int)bits_u1(b);
                level = (int)bits_u(b, d->esc3_ll);
            }
        } else {
            last = t[sym].a;
            run = t[sym].b;
            level = t[sym].c;
            sign = (int)bits_u1(b);
        }
        pos += run + 1;
        if (pos > last_pos || b->overrun)
            return false;
        lv[scan[pos]] = sign ? -level : level;
        if (last)
            return true;
    }
}

static inline int32_t dequant(int32_t level, int q)
{
    if (!level)
        return 0;
    int32_t v = 2 * q * (level < 0 ? -level : level) + ((q - 1) | 1);
    return level < 0 ? -v : v;
}

// ---------------------------------------------------------------------------
// Intra blocks

static inline BlockInfo *binfo(Wmv8Decoder *d, int p, int bx, int by)
{
    return &d->blk[p][(size_t)by * d->bw[p] + bx];
}

// The neighbour at (bx, by) if inside the picture and an intra block of this frame; NULL otherwise.
static inline BlockInfo *intra_nb(Wmv8Decoder *d, int p, int bx, int by)
{
    if (bx < 0 || by < 0)
        return NULL;
    BlockInfo *n = binfo(d, p, bx, by);
    return n->stamp == d->stamp ? n : NULL;
}

// The DC predictor inter-intra prediction takes from a neighbouring block (aic_fit*.py, p_debug.py): an intra block's
// DC level, any other block's decoded pixels as ((sum + 4) >> 3) / scale; the default outside the picture.
static int neighbour_dc(Wmv8Decoder *d, int p, int bx, int by)
{
    if (bx < 0 || by < 0)
        return d->p0;
    const BlockInfo *n = intra_nb(d, p, bx, by);
    if (n)
        return n->dc;
    const uint8_t *px = d->frame[d->cur].plane[p] + (size_t)by * 8 * d->stride[p] + (size_t)bx * 8;
    int sum = 0;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            sum += px[(size_t)y * d->stride[p] + x];
    return ((sum + 4) >> 3) / d->scale;
}

// One intra block: DC difference, AC if coded, prediction, dequantisation, transform. aic: inter-intra direction for
// this block (-1 none; 0 left, 1 top), n its number in the macroblock.
static bool intra_block(Wmv8Decoder *d, Bits *b, int p, int bx, int by, bool coded, bool acpred, int table, int aic, int n)
{
    int a, c, pred;
    bool from_top = false;
    bool v3ish = d->version <= 3 && d->version != 1; // (MPEG-4 v3 and v2's prediction rules)
    if (d->version == 1) { // the plane's previous intra block on this macroblock row
        pred = d->prev_dc[p];
    } else if (aic >= 0 && (n == 0 || n >= 4)) {
        from_top = aic == 1;
        pred = from_top ? neighbour_dc(d, p, bx, by - 1) : neighbour_dc(d, p, bx - 1, by);
    } else if (aic >= 0 && (n == 1 || n == 2)) {
        from_top = n == 2;
        pred = binfo(d, p, from_top ? bx : bx - 1, from_top ? by - 1 : by)->dc; // block 0
    } else {
        int p0 = p && d->version == 3 ? d->p0_c : d->p0;
        bool above = !v3ish || by % ((p ? 1 : 2) * d->slice_rows); // (MPEG-4 v3, v2: nothing above a slice)
        const BlockInfo *na = intra_nb(d, p, bx - 1, by), *nb = above ? intra_nb(d, p, bx - 1, by - 1) : NULL,
                        *nc = above ? intra_nb(d, p, bx, by - 1) : NULL;
        a = na ? na->dc : p0;
        int bb = nb ? nb->dc : p0;
        c = nc ? nc->dc : p0;
        // (a tie: MPEG-4 v3 and v2 take the top, WMV 7 and 8 the left)
        from_top = v3ish ? abs(a - bb) <= abs(bb - c) : abs(a - bb) < abs(bb - c);
        pred = from_top ? c : a;
    }
    // the DC difference
    int diff;
    if (d->version <= 2) { // MPEG-4's size code (inverted), then MPEG-4's differential bits
        int sym = vlc(b, T_M4DC + (p > 0));
        if (sym < 0)
            return false;
        int size = m4_dc[p > 0][sym].a;
        diff = 0;
        if (size) {
            int v = (int)bits_u(b, size);
            diff = v >= 1 << (size - 1) ? v : v - (1 << size) + 1;
            if (size > 8)
                bits_skip(b, 1); // (a marker bit)
        }
    } else {
        int sym = vlc(b, T_DC + 2 * d->dc_table + (p > 0));
        if (sym < 0)
            return false;
        int mag = sym == 119 ? (int)bits_u(b, 8) : sym;
        diff = mag && bits_u1(b) ? -mag : mag;
    }
    int32_t lv[64] = { 0 };
    if (coded) {
        const uint8_t *scan = d->version <= 3 ? (!acpred ? v3_scan_zigzag : from_top ? v3_scan_top : v3_scan_left)
                                              : (!acpred ? w8_scan_intra : from_top ? w8_scan_top : w8_scan_left);
        int t = d->version <= 2 ? (p ? AC_M4_INTER : AC_M4_INTRA) : (p ? 3 : 0) + table;
        if (!read_ac(d, b, t, scan, 0, 63, lv))
            return false;
    }
    BlockInfo *me = binfo(d, p, bx, by);
    if (acpred) {
        const BlockInfo *nb = intra_nb(d, p, from_top ? bx : bx - 1, from_top ? by - 1 : by);
        if (nb && from_top && v3ish && !(by % ((p ? 1 : 2) * d->slice_rows)))
            nb = NULL;
        if (nb) {
            if (from_top)
                for (int u = 1; u < 8; u++)
                    lv[u] += nb->row[u];
            else
                for (int v = 1; v < 8; v++)
                    lv[8 * v] += nb->col[v];
        }
    }
    me->dc = (int16_t)(pred + diff);
    if (d->version == 1)
        d->prev_dc[p] = me->dc;
    for (int k = 1; k < 8; k++) {
        me->row[k] = (int16_t)lv[k];
        me->col[k] = (int16_t)lv[8 * k];
    }
    me->stamp = d->stamp;
    me->coded = coded;
    uint8_t *dst = d->frame[d->cur].plane[p] + (size_t)by * 8 * d->stride[p] + (size_t)bx * 8;
    if (d->version == 1 && !coded) { // MPEG-4 v1: an uncoded block's pixels are its DC level kept to 8 bits, unclipped
        for (int y = 0; y < 8; y++)
            memset(dst + (size_t)y * d->stride[p], (uint8_t)me->dc, 8);
        return !b->overrun;
    }
    int32_t co[64];
    co[0] = me->dc * (p && d->version == 3 ? d->scale_c : d->scale);
    for (int k = 1; k < 64; k++)
        co[k] = dequant(lv[k], d->q);
    idct8x8(co);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            dst[(size_t)y * d->stride[p] + x] = clip8(co[8 * y + x]);
    return !b->overrun;
}

// An intra macroblock: pattern (actual coded flags, block 0 the highest), AC prediction, table, inter-intra code.
static bool intra_mb(Wmv8Decoder *d, Bits *b, int mbx, int mby, int pattern, bool acpred, int luma_table, int chroma_table,
                     int aic_code)
{
    int ld = aic_code < 0 ? -1 : (int[]){ 0, 1, 0, 1 }[aic_code], cd = aic_code < 0 ? -1 : (int[]){ 0, 0, 1, 1 }[aic_code];
    for (int i = 0; i < 6; i++) {
        bool coded = (pattern >> (5 - i)) & 1;
        bool ok = i < 4 ? intra_block(d, b, 0, 2 * mbx + (i & 1), 2 * mby + (i >> 1), coded, acpred, luma_table, ld, i)
                        : intra_block(d, b, i - 3, mbx, mby, coded, acpred, chroma_table, cd, i);
        if (!ok)
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Motion compensation

// size x size of a plane displaced by (mx, my) half pixels, bilinear with rounding rnd (mc_check.py).
static void mc_bilinear(const uint8_t *src, int sstride, uint8_t *dst, int dstride, int mx, int my, int size, int rnd)
{
    const uint8_t *s = src + (ptrdiff_t)(my >> 1) * sstride + (mx >> 1);
    int hx = mx & 1, hy = my & 1;
    for (int y = 0; y < size; y++) {
        const uint8_t *r = s + (ptrdiff_t)y * sstride, *r2 = r + sstride;
        uint8_t *o = dst + (ptrdiff_t)y * dstride;
        if (hx && hy)
            for (int x = 0; x < size; x++)
                o[x] = (uint8_t)((r[x] + r[x + 1] + r2[x] + r2[x + 1] + 2 - rnd) >> 2);
        else if (hx)
            for (int x = 0; x < size; x++)
                o[x] = (uint8_t)((r[x] + r[x + 1] + 1 - rnd) >> 1);
        else if (hy)
            for (int x = 0; x < size; x++)
                o[x] = (uint8_t)((r[x] + r2[x] + 1 - rnd) >> 1);
        else
            memcpy(o, r, (size_t)size);
    }
}

static inline int h4(int a, int b, int c, int e)
{
    return clip8((-a + 9 * b + 9 * c - e + 8) >> 4);
}

// WMV 8's sub-pixel luma prediction (mspel_fit2.py): whole pixels copied; half in x, the 4-tap filter along the row;
// half in y, down the column; both, down the column of row values; hshift a quarter pixel further right, the average
// with the value half a pixel to the right.
static void mc_mspel(const uint8_t *src, int sstride, uint8_t *dst, int dstride, int mx, int my, int size, int hshift)
{
    const uint8_t *s = src + (ptrdiff_t)(my >> 1) * sstride + (mx >> 1);
    int hx = mx & 1, hy = my & 1;
#define PX(dy, dx) s[(ptrdiff_t)(y + (dy)) * sstride + x + (dx)]
#define HR(dy) h4(PX(dy, -1), PX(dy, 0), PX(dy, 1), PX(dy, 2))
#define VC(dx) h4(PX(-1, dx), PX(0, dx), PX(1, dx), PX(2, dx))
    for (int y = 0; y < size; y++) {
        uint8_t *o = dst + (ptrdiff_t)y * dstride;
        for (int x = 0; x < size; x++) {
            int v;
            if (!hx && !hy) {
                v = PX(0, 0);
            } else if (hx && !hy) {
                v = HR(0);
                if (hshift)
                    v = (v + PX(0, 1) + 1) >> 1;
            } else {
                int hv = h4(HR(-1), HR(0), HR(1), HR(2));
                if (!hx)
                    v = hshift ? (VC(0) + hv + 1) >> 1 : VC(0);
                else
                    v = hshift ? (hv + VC(1) + 1) >> 1 : hv;
            }
            o[x] = (uint8_t)v;
        }
    }
#undef PX
#undef HR
#undef VC
}

static inline int median3(int a, int b, int c)
{
    int lo = a < b ? a : b, hi = a < b ? b : a;
    return c < lo ? lo : c > hi ? hi : c;
}

static inline bool slice_top(const Wmv8Decoder *d, int mby)
{
    return mby % d->slice_rows == 0;
}

// ---------------------------------------------------------------------------
// Inter blocks

// One inter block's coefficients (dequantised, transformed) added to the prediction already in place. type: 0 8x8, 1
// 8x4 halves, 2 4x8 halves (abt_*.py).
static bool inter_block(Wmv8Decoder *d, Bits *b, int p, int bx, int by, int table, int type)
{
    int32_t res[64] = { 0 };
    if (!type) {
        int32_t lv[64] = { 0 };
        int t = d->version <= 2 ? AC_M4_INTER : 3 + table;
        if (!read_ac(d, b, t, d->version <= 3 ? v3_scan_zigzag : w8_scan_inter, -1, 63, lv))
            return false;
        for (int k = 0; k < 64; k++)
            res[k] = dequant(lv[k], d->q);
        idct8x8(res);
    } else {
        // the half code: 0 the second half only, 10 both, 11 the first only
        int which = !bits_u1(b) ? 2 : !bits_u1(b) ? 3 : 1;
        for (int h = 0; h < 2; h++) {
            if (!(which & (1 << h)))
                continue;
            int32_t lv[32] = { 0 };
            if (!read_ac(d, b, 3 + table, type == 1 ? w8_scan_84 : w8_scan_48, -1, 31, lv))
                return false;
            for (int k = 0; k < 32; k++)
                lv[k] = dequant(lv[k], d->q);
            if (type == 1) {
                idct8x4(lv);
                memcpy(res + 32 * h, lv, sizeof(lv));
            } else {
                idct4x8(lv);
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 4; x++)
                        res[8 * y + 4 * h + x] = lv[4 * y + x];
            }
        }
    }
    uint8_t *dst = d->frame[d->cur].plane[p] + (size_t)by * 8 * d->stride[p] + (size_t)bx * 8;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            uint8_t *o = &dst[(size_t)y * d->stride[p] + x];
            *o = clip8(*o + res[8 * y + x]);
        }
    return !b->overrun;
}

static void copy_mb(Wmv8Decoder *d, int mbx, int mby)
{
    const Frame *ref = &d->frame[d->cur ^ 1];
    Frame *cur = &d->frame[d->cur];
    for (int p = 0; p < 3; p++) {
        int n = p ? 8 : 16;
        for (int y = 0; y < n; y++)
            memcpy(cur->plane[p] + (size_t)(mby * n + y) * d->stride[p] + mbx * n,
                   ref->plane[p] + (size_t)(mby * n + y) * d->stride[p] + mbx * n, (size_t)n);
    }
}

static inline int wrap64(int v)
{
    return v <= -64 ? v + 64 : v >= 64 ? v - 64 : v;
}

// An inter macroblock after its code: [predictor choice], [selector], [transform-size field], vector, [sub-pixel bit],
// blocks.
static bool inter_mb(Wmv8Decoder *d, Bits *b, int mbx, int mby, int pattern)
{
    int8_t (*mv)[2] = d->mv;
    int k = mby * d->mbw + mbx;
    int ax = mbx ? mv[k - 1][0] : 0, ay = mbx ? mv[k - 1][1] : 0, px, py;
    bool top = slice_top(d, mby);
    bool chosen = false;
    if (d->version == 8 && d->sw_tlmv && mbx && !top && !d->mspel) {
        int bx = mv[k - d->mbw][0], by = mv[k - d->mbw][1];
        if (abs(ax - bx) >= 8 || abs(ay - by) >= 8) { // a bit takes the left (0) or top (1) vector
            bool t = bits_u1(b);
            px = t ? bx : ax;
            py = t ? by : ay;
            chosen = true;
        }
    }
    if (!chosen) {
        if (top) {
            px = ax;
            py = ay;
        } else {
            int bx = mv[k - d->mbw][0], by = mv[k - d->mbw][1];
            int cx = mbx + 1 < d->mbw ? mv[k - d->mbw + 1][0] : 0, cy = mbx + 1 < d->mbw ? mv[k - d->mbw + 1][1] : 0;
            px = median3(ax, bx, cx);
            py = median3(ay, by, cy);
        }
    }
    int table = d->rl;
    if (d->per_mb && pattern)
        table = code012(b);
    int type = d->abt_type;
    bool per_block = false;
    if (d->abt_mode == 2 && pattern) {
        per_block = bits_u1(b);
        if (!per_block)
            type = code012(b);
    }
    int sym = vlc(b, d->version <= 2 ? T_MVD : T_MV + d->mv_table);
    if (sym < 0)
        return false;
    int dx, dy;
    if (d->version <= 2) { // MPEG-4 v1, v2: x, then y, each -32..32
        dx = m4_mvd[sym].a;
        if ((sym = vlc(b, T_MVD)) < 0)
            return false;
        dy = m4_mvd[sym].a;
    } else if (w8_mv[d->mv_table][sym].c) {
        dx = (int)bits_u(b, 6) - 32;
        dy = (int)bits_u(b, 6) - 32;
    } else {
        dx = w8_mv[d->mv_table][sym].a;
        dy = w8_mv[d->mv_table][sym].b;
    }
    int vx = wrap64(px + dx), vy = wrap64(py + dy);
    mv[k][0] = (int8_t)vx;
    mv[k][1] = (int8_t)vy;
    int hshift = d->mspel && ((vx | vy) & 1) ? (int)bits_u1(b) : 0;
    // the prediction
    const Frame *ref = &d->frame[d->cur ^ 1];
    Frame *cur = &d->frame[d->cur];
    size_t lo = (size_t)mby * 16 * d->stride[0] + (size_t)mbx * 16;
    if (d->mspel)
        mc_mspel(ref->plane[0] + lo, d->stride[0], cur->plane[0] + lo, d->stride[0], vx, vy, 16, hshift);
    else
        mc_bilinear(ref->plane[0] + lo, d->stride[0], cur->plane[0] + lo, d->stride[0], vx, vy, 16, d->rnd);
    int cvx = (vx >> 1) | (vx & 1), cvy = (vy >> 1) | (vy & 1);
    for (int p = 1; p < 3; p++) {
        size_t co = (size_t)mby * 8 * d->stride[p] + (size_t)mbx * 8;
        mc_bilinear(ref->plane[p] + co, d->stride[p], cur->plane[p] + co, d->stride[p], cvx, cvy, 8, d->rnd);
    }
    for (int i = 0; i < 6; i++) {
        if (!((pattern >> (5 - i)) & 1))
            continue;
        int t = type;
        if (per_block)
            t = code012(b);
        bool ok = i < 4 ? inter_block(d, b, 0, 2 * mbx + (i & 1), 2 * mby + (i >> 1), table, t)
                        : inter_block(d, b, i - 3, mbx, mby, table, t);
        if (!ok)
            return false;
    }
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Frames

// WMV 8's loop filter (lf_sweep.py): MPEG-4 Part 2's deblocking filter in its default mode, at every 8x8 block edge
// of a plane, horizontal edges first.
static inline void lf_edge(uint8_t *v4p, ptrdiff_t step, int q)
{
    int v1 = v4p[-3 * step], v2 = v4p[-2 * step], v3 = v4p[-step], v4 = v4p[0];
    int v5 = v4p[step], v6 = v4p[2 * step], v7 = v4p[3 * step], v8 = v4p[4 * step];
    int a0 = (2 * v3 - 5 * v4 + 5 * v5 - 2 * v6 + 4) >> 3;
    if (abs(a0) >= q)
        return;
    int a1 = (2 * v1 - 5 * v2 + 5 * v3 - 2 * v4 + 4) >> 3, a2 = (2 * v5 - 5 * v6 + 5 * v7 - 2 * v8 + 4) >> 3;
    int m = abs(a0);
    if (abs(a1) < m)
        m = abs(a1);
    if (abs(a2) < m)
        m = abs(a2);
    int a0p = a0 > 0 ? m : a0 < 0 ? -m : 0;
    int dd = 5 * (a0p - a0) / 8, lim = (v4 - v5) / 2;
    int lo = lim < 0 ? lim : 0, hi = lim < 0 ? 0 : lim;
    dd = dd < lo ? lo : dd > hi ? hi : dd;
    v4p[0] = (uint8_t)(v4 - dd);
    v4p[step] = (uint8_t)(v5 + dd);
}

static void loop_filter(Wmv8Decoder *d)
{
    Frame *f = &d->frame[d->cur];
    for (int p = 0; p < 3; p++) {
        int w = (p ? 8 : 16) * d->mbw, h = (p ? 8 : 16) * d->mbh;
        ptrdiff_t st = d->stride[p];
        uint8_t *base = f->plane[p];
        for (int y = 8; y + 4 <= h; y += 8)
            for (int x = 0; x < w; x++)
                lf_edge(base + (y - 1) * st + x, st, d->q);
        for (int x = 8; x + 4 <= w; x += 8)
            for (int y = 0; y < h; y++)
                lf_edge(base + y * st + x - 1, 1, d->q);
    }
}

// The coded picture's edges copied outwards, for vectors reaching past them.
static void extend_edges(Wmv8Decoder *d)
{
    Frame *f = &d->frame[d->cur];
    for (int p = 0; p < 3; p++) {
        int w = (p ? 8 : 16) * d->mbw, h = (p ? 8 : 16) * d->mbh, bord = p ? BORDER / 2 : BORDER;
        ptrdiff_t st = d->stride[p];
        uint8_t *base = f->plane[p];
        for (int y = 0; y < h; y++) {
            uint8_t *r = base + y * st;
            memset(r - bord, r[0], (size_t)bord);
            memset(r + w, r[w - 1], (size_t)bord);
        }
        for (int y = 1; y <= bord; y++) {
            memcpy(base - y * st - bord, base - bord, (size_t)(w + 2 * bord));
            memcpy(base + (h - 1 + y) * st - bord, base + (h - 1) * st - bord, (size_t)(w + 2 * bord));
        }
    }
}

static void set_q(Wmv8Decoder *d, int q)
{
    d->q = q;
    if (d->version == 3) { // MPEG-4 Part 2's DC scaler (m3key.py)
        d->scale = q < 5 ? 8 : q < 9 ? 2 * q : q < 25 ? q + 8 : 2 * q - 16;
        d->scale_c = q < 5 ? 8 : q < 25 ? (q + 13) / 2 : q - 6;
    } else if (d->version <= 2) { // (MPEG-4 v1, v2: 8 at every quantiser, as H.263's)
        d->scale = d->scale_c = 8;
    } else {
        d->scale = d->scale_c = q < 4 ? 8 : (q >> 1) + 6;
    }
    d->p0 = (1024 + d->scale / 2) / d->scale;
    d->p0_c = (1024 + d->scale_c / 2) / d->scale_c;
}

// The luma pattern prediction of key frames (block_pred.py): c if b != c, else a (0 outside).
static inline int coded_pred(Wmv8Decoder *d, int bx, int by)
{
    const BlockInfo *a = bx ? binfo(d, 0, bx - 1, by) : NULL, *b = bx && by ? binfo(d, 0, bx - 1, by - 1) : NULL,
                    *c = by ? binfo(d, 0, bx, by - 1) : NULL;
    int fa = a && a->stamp == d->stamp ? a->coded : 0, fb = b && b->stamp == d->stamp ? b->coded : 0,
        fc = c && c->stamp == d->stamp ? c->coded : 0;
    return fb != fc ? fc : fa;
}

// MPEG-4 v1 and v2: a macroblock's chroma pattern code (v1 H.263's mcbpc, v2 its own), [AC prediction], cbpy. False
// on bits that make no sense; intra says whether it is an intra macroblock (P frames).
static bool m4_mb_header(Wmv8Decoder *d, Bits *b, bool key, bool *intra, bool *acpred, int *pattern)
{
    int t = d->version == 1 ? (key ? T_MCBPC_I : T_MCBPC_P) : (key ? T_V2I : T_V2P);
    int sym = vlc(b, t);
    if (sym < 0)
        return false;
    const W8Code *c = &tables[t][sym];
    if (d->version == 1) {
        // Windows reads type 0 as inter and every other code as intra with that code's chroma pattern, with no
        // quantiser change: types 1 (inter + quantiser change), 2 (four vectors), 3, 4 (intra + quantiser change) and
        // in P frames the stuffing code (pattern 0); key frames' stuffing it refuses (tools/mp42probe/v1_types.py)
        if (key && c->a < 0)
            return false;
        *intra = c->a != 0;
    } else {
        *intra = key || c->a;
    }
    *acpred = d->version == 2 && *intra && bits_u1(b);
    int y = vlc(b, T_CBPY);
    if (y < 0)
        return false;
    int cbpy = m4_cbpy[y].a;
    // inverted: every macroblock of a v1 P frame; a v2 P frame's inter macroblocks unless both chroma blocks are coded
    if (!key && (d->version == 1 || (!*intra && c->b != 3)))
        cbpy = 15 - cbpy;
    *pattern = cbpy << 2 | c->b;
    return true;
}

static bool key_frame(Wmv8Decoder *d, Bits *b, int *done)
{
    if (d->version <= 2) {
        for (int mby = 0; mby < d->mbh; mby++) {
            d->prev_dc[0] = d->prev_dc[1] = d->prev_dc[2] = d->p0;
            for (int mbx = 0; mbx < d->mbw; mbx++) {
                bool intra, acpred;
                int pattern;
                if (!m4_mb_header(d, b, true, &intra, &acpred, &pattern) ||
                    !intra_mb(d, b, mbx, mby, pattern, acpred, 0, 0, -1))
                    return false;
                d->mv[mby * d->mbw + mbx][0] = d->mv[mby * d->mbw + mbx][1] = 0;
                (*done)++;
            }
        }
        return true;
    }
    for (int mby = 0; mby < d->mbh; mby++)
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            int sym = vlc(b, T_MBI);
            if (sym < 0)
                return false;
            int own = w8_mb_i[sym].a, pattern = own & 3;
            for (int i = 0; i < 4; i++) {
                int bx = 2 * mbx + (i & 1), by = 2 * mby + (i >> 1);
                int bit = ((own >> (5 - i)) & 1) ^ coded_pred(d, bx, by);
                pattern |= bit << (5 - i);
                BlockInfo *me = binfo(d, 0, bx, by); // (its flag is wanted by the next blocks' predictions)
                me->coded = (uint8_t)bit;
                me->stamp = d->stamp;
            }
            bool acpred = bits_u1(b);
            int lt = d->rl, ct = d->rl_chroma;
            if (d->per_mb && pattern)
                lt = ct = code012(b);
            if (!intra_mb(d, b, mbx, mby, pattern, acpred, lt, ct, -1))
                return false;
            d->mv[mby * d->mbw + mbx][0] = d->mv[mby * d->mbw + mbx][1] = 0;
            (*done)++;
        }
    return true;
}

static bool p_frame(Wmv8Decoder *d, Bits *b, int *done)
{
    if (d->version <= 2) {
        for (int mby = 0; mby < d->mbh; mby++) {
            d->prev_dc[0] = d->prev_dc[1] = d->prev_dc[2] = d->p0;
            for (int mbx = 0; mbx < d->mbw; mbx++) {
                int k = mby * d->mbw + mbx;
                if ((d->version == 1 || d->skip_bits) && bits_u1(b)) { // (v1: a skip bit on every macroblock)
                    copy_mb(d, mbx, mby);
                    d->mv[k][0] = d->mv[k][1] = 0;
                    (*done)++;
                    continue;
                }
                bool intra, acpred;
                int pattern;
                if (!m4_mb_header(d, b, false, &intra, &acpred, &pattern))
                    return false;
                if (intra) {
                    d->mv[k][0] = d->mv[k][1] = 0;
                    if (!intra_mb(d, b, mbx, mby, pattern, acpred, 0, 0, -1))
                        return false;
                } else if (!inter_mb(d, b, mbx, mby, pattern)) {
                    return false;
                }
                (*done)++;
            }
        }
        return true;
    }
    for (int mby = 0; mby < d->mbh; mby++)
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            int k = mby * d->mbw + mbx;
            bool skipped = d->version != 8 ? d->skip_bits && bits_u1(b) : d->skip[k]; // (WMV 7, MPEG-4 v3: a bit each)
            if (skipped) {
                copy_mb(d, mbx, mby);
                d->mv[k][0] = d->mv[k][1] = 0;
                (*done)++;
                continue;
            }
            int sym = vlc(b, d->version != 8 ? T_MBP7 : T_MBP8 + d->cbp_table);
            if (sym < 0)
                return false;
            const W8Code *c = &tables[d->version != 8 ? T_MBP7 : T_MBP8 + d->cbp_table][sym];
            int pattern = c->b;
            if (c->a) { // intra
                d->mv[k][0] = d->mv[k][1] = 0;
                bool acpred = bits_u1(b);
                int aic = -1;
                if (d->inter_intra)
                    aic = !bits_u1(b) ? 0 : !bits_u1(b) ? 1 : !bits_u1(b) ? 2 : 3;
                int t = d->rl;
                if (d->per_mb && pattern)
                    t = code012(b);
                if (!intra_mb(d, b, mbx, mby, pattern, acpred, t, t, aic))
                    return false;
            } else if (!inter_mb(d, b, mbx, mby, pattern)) {
                return false;
            }
            (*done)++;
        }
    return true;
}

// WMV 8's skip map (p8_survey.py): mode 0 none, 1 a bit per macroblock, 2 by rows, 3 by columns (1: the row or column
// all skipped, else 0 and a bit per macroblock).
static void read_skip_map(Wmv8Decoder *d, Bits *b)
{
    int mode = (int)bits_u(b, 2), n = d->mbw * d->mbh;
    memset(d->skip, 0, (size_t)n);
    if (mode == 1) {
        for (int k = 0; k < n; k++)
            d->skip[k] = (uint8_t)bits_u1(b);
    } else if (mode == 2) {
        for (int y = 0; y < d->mbh; y++) {
            bool all = bits_u1(b);
            for (int x = 0; x < d->mbw; x++)
                d->skip[y * d->mbw + x] = (uint8_t)(all || bits_u1(b));
        }
    } else if (mode == 3) {
        for (int x = 0; x < d->mbw; x++) {
            bool all = bits_u1(b);
            for (int y = 0; y < d->mbh; y++)
                d->skip[y * d->mbw + x] = (uint8_t)(all || bits_u1(b));
        }
    }
}

int wmv8_decode(Wmv8Decoder *d, const uint8_t *data, size_t size, int64_t pts)
{
    if (!size)
        return 0;
    Bits b;
    bits_init(&b, data, size);
    bool key, x8 = false;
    d->esc3_known = false;
    d->per_mb = false;
    d->abt_mode = 0;
    d->abt_type = 0;
    d->mspel = false;
    d->inter_intra = d->inter_intra && d->version == 7;
    if (d->version <= 2) { // (MPEG-4 v1: 37 bits, unread), type (2), quantiser (5); key frames: slice code (5); v2's P
                           // frames: skip bits in use (m2key.py, m2p.py)
        if (d->version == 1)
            bits_skip(&b, 37);
        int type = (int)bits_u(&b, 2);
        if (type > 1)
            return 0;
        key = type == 0;
        set_q(d, (int)bits_u(&b, 5));
        if (key) {
            int slice_code = (int)bits_u(&b, 5);
            if (d->version == 1) { // (no use made of it, but Windows refuses 0)
                if (!slice_code)
                    return 0;
                d->slice_rows = d->mbh;
            } else {
                if (slice_code < 23)
                    return 0;
                if (!d->v3_slices)
                    d->v3_slices = slice_code - 22;
                d->slice_rows = RT_MAX(1, d->mbh / d->v3_slices);
            }
        } else {
            d->skip_bits = d->version == 2 && bits_u1(&b);
        }
        d->rnd_last = 0;
    } else if (d->version == 3) { // type (2), quantiser (5); key frames: slice code (5), chroma and luma table selectors, DC
                           // table; P frames: skip codes in use, table selector, DC table, vector table (m3lib.py)
        int type = (int)bits_u(&b, 2);
        if (type > 1)
            return 0;
        key = type == 0;
        set_q(d, (int)bits_u(&b, 5));
        if (key) {
            int slice_code = (int)bits_u(&b, 5);
            if (slice_code < 23)
                return 0;
            d->rl_chroma = code012(&b);
            d->rl = code012(&b);
            d->dc_table = (int)bits_u1(&b);
            if (!d->v3_slices)
                d->v3_slices = slice_code - 22;
            d->slice_rows = RT_MAX(1, d->mbh / d->v3_slices);
            d->flip = false; // (until the trailer after the macroblocks says otherwise)
            d->rnd_last = 0;
        } else {
            d->skip_bits = bits_u1(&b);
            d->rl = code012(&b);
            d->dc_table = (int)bits_u1(&b);
            d->mv_table = (int)bits_u1(&b);
        }
    } else if (d->version == 7) {
        int type = (int)bits_u(&b, 2);
        if (type > 1)
            return 0;
        key = type == 0;
        set_q(d, (int)bits_u(&b, 5));
        if (key) {
            // quantiser, slice code (5), frame rate (5), bit rate (11), rounding flag (header_survey.py)
            int slice_code = (int)bits_u(&b, 5);
            if (slice_code < 23)
                return 0;
            bits_skip(&b, 5);
            d->kbit = (int)bits_u(&b, 11);
            d->flip = bits_u1(&b);
            d->per_mb = d->kbit > 50 && bits_u1(&b);
            if (!d->per_mb) {
                d->rl_chroma = code012(&b);
                d->rl = code012(&b);
            }
            d->dc_table = (int)bits_u1(&b);
            d->slice_rows = RT_MAX(1, d->mbh / (slice_code - 22));
            // (aic_when.py, aic_size.py)
            d->inter_intra = d->kbit <= 128 && (int64_t)d->width * d->height < 320 * 240;
            if (d->flip)
                d->rnd_last = 1;
        } else {
            d->skip_bits = bits_u1(&b);
            d->per_mb = d->kbit > 50 && bits_u1(&b);
            if (!d->per_mb)
                d->rl = code012(&b);
            d->dc_table = (int)bits_u1(&b);
            d->mv_table = (int)bits_u1(&b);
        }
    } else {
        key = !bits_u1(&b);
        d->slice_rows = RT_MAX(1, d->mbh / d->slices8);
        if (key) {
            bits_skip(&b, 7);
            set_q(d, (int)bits_u(&b, 5));
            x8 = d->sw_x8 && bits_u1(&b); // an X8 key frame: its own syntax from here (wmv8x8.c)
            if (!x8) {
                d->per_mb = d->sw_permb && bits_u1(&b);
                if (!d->per_mb) {
                    d->rl_chroma = code012(&b);
                    d->rl = code012(&b);
                }
                d->dc_table = (int)bits_u1(&b);
            }
            d->rnd_last = 1;
        } else {
            set_q(d, (int)bits_u(&b, 5));
            read_skip_map(d, &b);
            int sel = code012(&b);
            d->cbp_table = (sel + (d->q <= 10 ? 0 : d->q <= 20 ? 2 : 1)) % 3; // (mb8_p_codes.py)
            d->mspel = d->sw_mspel && bits_u1(&b);
            if (d->sw_abt) {
                if (bits_u1(&b)) {
                    d->abt_mode = 1;
                    d->abt_type = code012(&b);
                } else {
                    d->abt_mode = 2;
                }
            }
            d->per_mb = d->sw_permb && bits_u1(&b);
            if (!d->per_mb)
                d->rl = code012(&b);
            d->dc_table = (int)bits_u1(&b);
            d->mv_table = (int)bits_u1(&b);
        }
    }
    if (!d->q || b.overrun)
        return 0;
    if (!key && !d->have_ref)
        return 0;
    if (!key) {
        if (d->version == 8 || d->flip)
            d->rnd_last ^= 1;
        d->rnd = d->rnd_last;
    }
    d->cur ^= 1;
    d->stamp++;
    d->damaged = false;
    int done = 0;
    bool ok;
    if (x8) {
        ok = wmv8_x8_decode(d->x8, &b, d->frame[d->cur].plane, d->stride, d->q, d->sw_loop);
        done = d->mbw * d->mbh; // (what X8 couldn't decode it leaves grey itself)
        for (int k = 0; k < done; k++)
            d->mv[k][0] = d->mv[k][1] = 0;
    } else {
        ok = key ? key_frame(d, &b, &done) : p_frame(d, &b, &done);
        // MPEG-4 v3 key frames end, when 17 bits or more are left after the macroblocks, with a frame rate (5), a bit
        // rate (11) and a rounding flag: set, the P frames up to the next key frame alternate their rounding from 0
        // (tools/mp43probe/trailer.py; Windows reads none of it from fewer bits, and v1 and v2 never)
        if (key && ok && d->version == 3 && !b.overrun && bits_left(&b) >= 17) {
            bits_skip(&b, 5);
            d->kbit = (int)bits_u(&b, 11);
            d->flip = bits_u1(&b);
            d->rnd_last = d->flip;
        }
    }
    if (!ok || b.overrun) {
        d->damaged = true;
        // the rest of the picture: the reference's, or grey
        for (int k = done; k < d->mbw * d->mbh; k++) {
            int mbx = k % d->mbw, mby = k / d->mbw;
            if (d->have_ref && !key) {
                copy_mb(d, mbx, mby);
            } else {
                Frame *f = &d->frame[d->cur];
                for (int p = 0; p < 3; p++) {
                    int n = p ? 8 : 16;
                    for (int y = 0; y < n; y++)
                        memset(f->plane[p] + (size_t)(mby * n + y) * d->stride[p] + mbx * n, 128, (size_t)n);
                }
            }
            d->mv[k][0] = d->mv[k][1] = 0;
        }
    }
    if (d->version == 8 && d->sw_loop && !x8) // (X8 filters as it decodes)
        loop_filter(d);
    extend_edges(d);
    d->have_ref = true;
    d->ready = true;
    d->pts = pts;
    d->type = key ? 0 : 1;
    return 1;
}
