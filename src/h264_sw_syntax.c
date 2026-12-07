// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_syntax.c - macroblock-level syntax elements of H.264, in both
// entropy coding modes: CAVLC (9.2, Exp-Golomb) and CABAC (9.3), including
// residual blocks, which are dequantised on the way (8.5.12.1, 8.5.13.1).
#include "h264_sw_int.h"
#include "h264_cabac_init.h"
#include "h264_cabac_init444.h"

// ctxIdxOffset of each syntax element (Table 9-34), frame coding
enum {
    CTX_MB_TYPE_I = 3,
    CTX_SKIP_P = 11,
    CTX_MB_TYPE_P = 14,
    CTX_MB_TYPE_P_INTRA = 17,
    CTX_SUB_P = 21,
    CTX_SKIP_B = 24,
    CTX_MB_TYPE_B = 27,
    CTX_MB_TYPE_B_INTRA = 32,
    CTX_SUB_B = 36,
    CTX_MVD_X = 40,
    CTX_MVD_Y = 47,
    CTX_REF_IDX = 54,
    CTX_QP_DELTA = 60,
    CTX_CHROMA_MODE = 64,
    CTX_PREV_INTRA = 68,
    CTX_REM_INTRA = 69,
    CTX_CBP_LUMA = 73,
    CTX_CBP_CHROMA = 77,
    CTX_CBF = 85,
    CTX_SIG = 105,
    CTX_LAST = 166,
    CTX_SIG_FIELD = 277, // field coded blocks' (field pictures and field macroblocks)
    CTX_LAST_FIELD = 338,
    CTX_ABS = 227,
    CTX_T8x8 = 399,
    CTX_SIG8 = 402,
    CTX_LAST8 = 417,
    CTX_SIG8_FIELD = 436,
    CTX_LAST8_FIELD = 451,
    CTX_ABS8 = 426,
};

// What 4:4:4 adds (h264_cabac_init444.h), after ctxIdx 459: coded_block_flag of luma 8x8 blocks, then Cb's and
// Cr's residual contexts, each by block kind (0 Intra16x16 DC, 1 Intra16x16 AC, 2 4x4, 3 8x8)
enum { CTX_CBF8 = 460, CTX_444 = 464, CTX_444_SIZE = 296 };
enum { C444_CBF = 0, C444_SIG = 16, C444_SIG_FIELD = 76, C444_LAST = 136, C444_LAST_FIELD = 196, C444_ABS = 256 };
_Static_assert(CTX_444 + 2 * CTX_444_SIZE == 460 + H264_CABAC_444_COUNT, "4:4:4 contexts");
_Static_assert(sizeof(((H264Sw *)0)->ctx) / sizeof(CtxModel) == 460 + H264_CABAC_444_COUNT, "context array");

// ctxBlockCatOffset per ctxBlockCat 0..4 (Table 9-40)
static const uint8_t cbf_cat_offset[5] = { 0, 4, 8, 12, 16 };
static const uint8_t sig_cat_offset[5] = { 0, 15, 29, 44, 47 };
static const uint8_t abs_cat_offset[5] = { 0, 10, 20, 30, 39 };

// ctxIdxInc of significant_coeff_flag and last_significant_coeff_flag in
// 8x8 blocks, frame coded (Table 9-43)
static const uint8_t sig8_inc[63] = {
    0,  1,  2,  3,  4,  5,  5,  4,  4,  3,  3,  4,  4,  4,  5,  5,  4,  4,  4,  4,  3,
    3,  6,  7,  7,  7,  8,  9,  10, 9,  8,  7,  7,  6,  11, 12, 13, 11, 6,  7,  8,  9,
    14, 10, 9,  8,  6,  11, 12, 13, 11, 6,  9,  14, 10, 9,  11, 12, 13, 11, 14, 10, 12,
};
// field coded (Table 9-43)
static const uint8_t sig8_inc_field[63] = {
    0, 1, 1, 2, 2, 3, 3, 4, 5, 6, 7, 7, 7, 8, 4, 5, 6, 9, 10, 10, 8, 11, 12, 11, 9, 9, 10, 10, 8, 11, 12, 11,
    9, 9, 10, 10, 8, 11, 12, 11, 9, 9, 10, 10, 8, 13, 13, 9, 9, 10, 10, 8, 13, 13, 9, 9, 10, 10, 14, 14, 14, 14, 14,
};
static const uint8_t last8_inc[63] = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8,
};

// coded_block_pattern for CAVLC me(v), 4:2:0 (Table 9-4)
static const uint8_t cbp_intra[48] = {
    47, 31, 15, 0,  23, 27, 29, 30, 7,  11, 13, 14, 39, 43, 45, 46, 16, 3,  5,  10, 12, 19, 21, 26,
    28, 35, 37, 42, 44, 1,  2,  4,  8,  17, 18, 20, 24, 6,  9,  22, 25, 32, 33, 34, 36, 40, 38, 41,
};
static const uint8_t cbp_inter[48] = {
    0,  16, 1,  2,  4,  8,  32, 3,  5,  10, 12, 15, 47, 7,  11, 13, 14, 6,  9,  31, 35, 37, 42, 44,
    33, 34, 36, 40, 39, 43, 45, 46, 17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41,
};
// monochrome (and 4:4:4): luma bits only (Table 9-4)
static const uint8_t cbp_intra_gray[16] = { 15, 0, 7, 11, 13, 14, 3, 5, 10, 12, 1, 2, 4, 8, 6, 9 };
static const uint8_t cbp_inter_gray[16] = { 0, 1, 2, 4, 8, 3, 5, 10, 12, 15, 7, 11, 13, 14, 6, 9 };

// 4:2:2 chroma DC: list position to raster position of the 2 x 4 array c (8-330)
static const uint8_t chroma422_dc_scan[8] = { 0, 2, 1, 4, 6, 3, 5, 7 };

static inline int bin(H264Sw *d, int ctx)
{
    return cabac_bin(&d->cabac, &d->ctx[ctx]);
}

static inline int bypass(H264Sw *d)
{
    return cabac_bypass(&d->cabac);
}

void h264_init_cabac(H264Sw *d)
{
    int col = h264_slice_is_intra(d->sh->slice_type) ? 0 : 1 + d->sh->cabac_init_idc;
    for (int i = 0; i < 460; i++)
        cabac_init_context(&d->ctx[i], h264_cabac_init[i][col][0], h264_cabac_init[i][col][1], d->sh->qp);
    for (int i = 0; i < (d->cf == 3 ? H264_CABAC_444_COUNT : 0); i++)
        cabac_init_context(&d->ctx[460 + i], h264_cabac_init444[i][col][0], h264_cabac_init444[i][col][1], d->sh->qp);
}

// Neighbouring macroblocks A (left) and B (above), NULL if unavailable (6.4.10.1: those of the samples (-1, 0)
// and (0, -1)).
static const MbInfo *mb_a(const H264Sw *d)
{
    int bx, by;
    return d->mbaff ? h264_nb(d, -1, 0, false, &bx, &by) : h264_mb_at(d, d->mb_x - 1, d->mb_y);
}

static const MbInfo *mb_b(const H264Sw *d)
{
    int bx, by;
    return d->mbaff ? h264_nb(d, 0, -1, false, &bx, &by) : h264_mb_at(d, d->mb_x, d->mb_y - 1);
}

// The chroma 4x4 block at chroma block grid position (cx, cy) beside the current macroblock: its macroblock
// (NULL if unavailable) and grid index
static const MbInfo *mb_of_chroma(const H264Sw *d, int cx, int cy, int *i)
{
    int rx = cx - d->mb_x * 2, ry = cy - d->mb_y * (d->mb_ch >> 2), bx, by;
    const MbInfo *m = h264_nb(d, rx < 0 ? -1 : rx * 4, ry < 0 ? -1 : ry * 4, true, &bx, &by);
    if (m)
        *i = by * d->mb_w * 2 + bx;
    return m;
}

bool h264_read_mb_field(H264Sw *d)
{
    if (!d->cabac_mode)
        return bits_u1(&d->bits);
    int py = d->mb_y >> 1, inc = 0; // the left and the above pair: field pairs
    if (d->mb_x > 0) {
        const MbInfo *a = &d->mb[2 * py * d->mb_w + d->mb_x - 1];
        inc += a->slice == d->slice_idx && a->field;
    }
    if (py > 0) {
        const MbInfo *b = &d->mb[2 * (py - 1) * d->mb_w + d->mb_x];
        inc += b->slice == d->slice_idx && b->field;
    }
    return bin(d, 70 + inc);
}

// ---------------------------------------------------------------------------
// Macroblock header

int h264_read_mb_skip(H264Sw *d)
{
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    int inc = (a && !a->skip) + (b && !b->skip);
    return bin(d, (d->sh->slice_type == H264_SLICE_B ? CTX_SKIP_B : CTX_SKIP_P) + inc);
}

// mb_type of an intra macroblock (Table 7-11 numbering), 9.3.3.1.2.
static int cabac_intra_type(H264Sw *d, int base, bool islice)
{
    int s = base;
    if (islice) {
        const MbInfo *a = mb_a(d), *b = mb_b(d);
        int inc = (a && (a->kind == MB_I16x16 || a->kind == MB_IPCM)) + (b && (b->kind == MB_I16x16 || b->kind == MB_IPCM));
        if (!bin(d, s + inc))
            return 0; // I_NxN
        s += 2;
    } else if (!bin(d, s)) {
        return 0;
    }
    if (cabac_terminate(&d->cabac))
        return 25; // I_PCM
    int t = 1 + 12 * bin(d, s + 1); // CodedBlockPatternLuma 15
    if (bin(d, s + 2))
        t += 4 + 4 * bin(d, s + 2 + islice); // CodedBlockPatternChroma 1 or 2
    t += 2 * bin(d, s + 3 + islice);
    t += bin(d, s + 3 + 2 * islice);
    return t;
}

// mb_type in the numbering of the slice type (Tables 7-11, 7-13, 7-14):
// intra types follow the inter ones in P (5..30) and B slices (23..48).
int h264_read_mb_type(H264Sw *d)
{
    int st = d->sh->slice_type;
    if (!d->cabac_mode)
        return (int)bits_ue(&d->bits);
    if (st == H264_SLICE_I)
        return cabac_intra_type(d, CTX_MB_TYPE_I, true);
    if (st == H264_SLICE_P) {
        if (bin(d, CTX_MB_TYPE_P))
            return 5 + cabac_intra_type(d, CTX_MB_TYPE_P_INTRA, false);
        if (!bin(d, CTX_MB_TYPE_P + 1))
            return 3 * bin(d, CTX_MB_TYPE_P + 2); // P_L0_16x16 or P_8x8
        return 2 - bin(d, CTX_MB_TYPE_P + 3);   // P_L0_L0_8x16 or P_L0_L0_16x8
    }
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    int inc = (a && a->kind != MB_B_DIRECT) + (b && b->kind != MB_B_DIRECT);
    if (!bin(d, CTX_MB_TYPE_B + inc))
        return 0; // B_Direct_16x16
    if (!bin(d, CTX_MB_TYPE_B + 3))
        return 1 + bin(d, CTX_MB_TYPE_B + 5); // B_L0_16x16, B_L1_16x16
    int bits = bin(d, CTX_MB_TYPE_B + 4) << 3;
    bits |= bin(d, CTX_MB_TYPE_B + 5) << 2;
    bits |= bin(d, CTX_MB_TYPE_B + 5) << 1;
    bits |= bin(d, CTX_MB_TYPE_B + 5);
    if (bits < 8)
        return bits + 3;
    if (bits == 13)
        return 23 + cabac_intra_type(d, CTX_MB_TYPE_B_INTRA, false);
    if (bits == 14)
        return 11; // B_L1_L0_8x16
    if (bits == 15)
        return 22; // B_8x8
    return ((bits << 1) | bin(d, CTX_MB_TYPE_B + 5)) - 4;
}

int h264_read_sub_mb_type(H264Sw *d)
{
    if (!d->cabac_mode)
        return (int)bits_ue(&d->bits);
    if (d->sh->slice_type != H264_SLICE_B) {
        if (bin(d, CTX_SUB_P))
            return 0; // P_L0_8x8
        if (!bin(d, CTX_SUB_P + 1))
            return 1; // P_L0_8x4
        return bin(d, CTX_SUB_P + 2) ? 2 : 3;
    }
    if (!bin(d, CTX_SUB_B))
        return 0; // B_Direct_8x8
    if (!bin(d, CTX_SUB_B + 1))
        return 1 + bin(d, CTX_SUB_B + 3); // B_L0_8x8, B_L1_8x8
    int t = 3;
    if (bin(d, CTX_SUB_B + 2)) {
        if (bin(d, CTX_SUB_B + 3))
            return 11 + bin(d, CTX_SUB_B + 3); // B_L1_4x4, B_Bi_4x4
        t += 4;
    }
    t += 2 * bin(d, CTX_SUB_B + 3);
    t += bin(d, CTX_SUB_B + 3);
    return t;
}

// ref_idx_lX > 0 at 4x4 position (x4, y4), for the ref_idx contexts (9.3.3.1.1.6); > 1 for a field
// macroblock's beside a frame macroblock of an MBAFF frame
static int ref_cond(const H264Sw *d, int list, int x4, int y4)
{
    int i = 0;
    const MbInfo *n = h264_nb4(d, x4, y4, &i);
    if (!n || n->skip || mb_is_intra(n))
        return 0;
    int limit = d->mbaff && !d->mb_field && n->field ? 1 : 0;
    return !(d->flags4[i] & F4_DIRECT) && d->ref_idx[list][i] > limit;
}

int h264_read_ref_idx(H264Sw *d, int list, int x4, int y4, int num_ref)
{
    if (!d->cabac_mode) {
        uint32_t v = num_ref == 2 ? !bits_u1(&d->bits) : bits_ue(&d->bits);
        return (int)RT_MIN(v, (uint32_t)num_ref - 1);
    }
    int inc = ref_cond(d, list, x4 - 1, y4) + 2 * ref_cond(d, list, x4, y4 - 1);
    int v = 0;
    if (bin(d, CTX_REF_IDX + inc)) {
        v = 1;
        while (v < 32 && bin(d, CTX_REF_IDX + (v == 1 ? 4 : 5)))
            v++;
    }
    return RT_MIN(v, num_ref - 1);
}

// absMvdComp of a neighbour (9.3.3.1.1.7): vertical ones scaled between frame and field macroblocks
static int mvd_abs(const H264Sw *d, int list, int x4, int y4, int comp)
{
    int i = 0;
    const MbInfo *n = h264_nb4(d, x4, y4, &i);
    if (!n)
        return 0;
    int v = d->mvd[list][i][comp];
    if (comp && d->mbaff && n->field != d->mb_field)
        v = d->mb_field ? v >> 1 : v * 2;
    return v;
}

Mv h264_read_mvd(H264Sw *d, int list, int x4, int y4)
{
    Mv r;
    if (!d->cabac_mode) {
        r.x = (int16_t)bits_se(&d->bits);
        r.y = (int16_t)bits_se(&d->bits);
        return r;
    }
    int v[2];
    for (int comp = 0; comp < 2; comp++) {
        int base = comp ? CTX_MVD_Y : CTX_MVD_X;
        int sum = mvd_abs(d, list, x4 - 1, y4, comp) + mvd_abs(d, list, x4, y4 - 1, comp);
        int val = 0;
        if (bin(d, base + (sum < 3 ? 0 : sum > 32 ? 2 : 1))) {
            int ctx = base + 3;
            val = 1;
            while (val < 9 && bin(d, ctx)) {
                val++;
                if (ctx < base + 6)
                    ctx++;
            }
            if (val >= 9) { // UEG3 suffix
                int k = 3;
                while (bypass(d)) {
                    val += 1 << k;
                    if (++k > 24)
                        break;
                }
                while (k--)
                    val += bypass(d) << k;
            }
            if (bypass(d))
                val = -val;
        }
        v[comp] = val;
    }
    r.x = (int16_t)v[0];
    r.y = (int16_t)v[1];
    return r;
}

int h264_read_intra_mode(H264Sw *d, int predicted)
{
    int rem;
    if (d->cabac_mode) {
        if (bin(d, CTX_PREV_INTRA))
            return predicted;
        rem = bin(d, CTX_REM_INTRA);
        rem |= bin(d, CTX_REM_INTRA) << 1;
        rem |= bin(d, CTX_REM_INTRA) << 2;
    } else {
        if (bits_u1(&d->bits))
            return predicted;
        rem = (int)bits_u(&d->bits, 3);
    }
    return rem < predicted ? rem : rem + 1;
}

int h264_read_chroma_mode(H264Sw *d)
{
    if (!d->cabac_mode) {
        uint32_t mode = bits_ue(&d->bits); // not inside RT_MIN: it evaluates twice
        return (int)RT_MIN(mode, 3u);
    }
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    int inc = (a && a->chroma_pred_mode) + (b && b->chroma_pred_mode);
    if (!bin(d, CTX_CHROMA_MODE + inc))
        return 0;
    if (!bin(d, CTX_CHROMA_MODE + 3))
        return 1;
    return bin(d, CTX_CHROMA_MODE + 3) ? 3 : 2;
}

// coded_block_pattern of a neighbour for the CABAC contexts: all luma bits
// set when unavailable (condTermFlag 0), I_PCM counts as 0x2f.
static int nb_cbp(const MbInfo *n)
{
    if (!n)
        return 0x0f;
    return n->kind == MB_IPCM ? 0x2f : n->cbp;
}

int h264_read_cbp(H264Sw *d)
{
    if (!d->cabac_mode) {
        uint32_t code = bits_ue(&d->bits);
        bool nxn = d->m->kind == MB_I4x4 || d->m->kind == MB_I8x8;
        if (!chroma_sub(d)) // (monochrome and 4:4:4: luma bits only)
            return code > 15 ? -1 : nxn ? cbp_intra_gray[code] : cbp_inter_gray[code];
        if (code > 47)
            return -1;
        return nxn ? cbp_intra[code] : cbp_inter[code];
    }
    // each 8x8 block's neighbours' bits: of the 8x8 block holding the sample left of it and the one above it
    int left[2], top[2];
    for (int k = 0; k < 2; k++) {
        int ax = 0, ay = 0, bx = 0, by = 0;
        const MbInfo *a = h264_nb(d, -1, 8 * k, false, &ax, &ay), *b = h264_nb(d, 8 * k, -1, false, &bx, &by);
        left[k] = (nb_cbp(a) >> (((ay & 3) >> 1) * 2 + 1)) & 1; // its 8x8 block in the right column (unavailable: 1)
        top[k] = (nb_cbp(b) >> (2 + ((bx & 3) >> 1))) & 1;      // in the bottom row
    }
    int cbp = bin(d, CTX_CBP_LUMA + !left[0] + 2 * !top[0]);
    cbp |= bin(d, CTX_CBP_LUMA + !(cbp & 1) + 2 * !top[1]) << 1;
    cbp |= bin(d, CTX_CBP_LUMA + !left[1] + 2 * !(cbp & 1)) << 2;
    cbp |= bin(d, CTX_CBP_LUMA + !(cbp & 4) + 2 * !(cbp & 2)) << 3;
    if (!chroma_sub(d))
        return cbp; // (no chroma bins)
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    int ca = a ? (nb_cbp(a) >> 4) & 3 : 0, cb = b ? (nb_cbp(b) >> 4) & 3 : 0;
    if (bin(d, CTX_CBP_CHROMA + (ca > 0) + 2 * (cb > 0)))
        cbp |= (1 + bin(d, CTX_CBP_CHROMA + 4 + (ca == 2) + 2 * (cb == 2))) << 4;
    return cbp;
}

bool h264_read_t8x8(H264Sw *d)
{
    if (!d->cabac_mode)
        return bits_u1(&d->bits);
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    return bin(d, CTX_T8x8 + (a && a->t8x8) + (b && b->t8x8));
}

int h264_read_qp_delta(H264Sw *d)
{
    if (!d->cabac_mode)
        return bits_se(&d->bits);
    if (!bin(d, CTX_QP_DELTA + d->prev_qp_delta_nz))
        return 0;
    int k = 1;
    if (bin(d, CTX_QP_DELTA + 2)) {
        k = 2;
        while (k < 104 && bin(d, CTX_QP_DELTA + 3))
            k++;
    }
    return (k & 1) ? (k + 1) / 2 : -(k / 2);
}

bool h264_read_end_of_slice(H264Sw *d)
{
    return cabac_terminate(&d->cabac);
}

// more_rbsp_data(): anything left before the rbsp_stop_one_bit?
bool h264_more_rbsp_data(H264Sw *d)
{
    const Bits *b = &d->bits;
    size_t n = b->size;
    while (n && b->data[n - 1] == 0)
        n--;
    if (!n)
        return false;
    int trailing = 0;
    while (!((b->data[n - 1] >> trailing) & 1))
        trailing++;
    return b->pos < n * 8 - 1 - (size_t)trailing;
}

// ---------------------------------------------------------------------------
// CAVLC tables (9.2), turned into lookup tables on first use

typedef struct Vlc {
    uint16_t *table; // indexed by the next `bits` bits: symbol << 5 | length
    int bits;
} Vlc;

static Vlc coeff_token_vlc[4], total_zeros_vlc[15], chroma_dc_tz_vlc[3], run_vlc[7];
static Vlc chroma422_dc_token_vlc, chroma422_dc_tz_vlc[7];
static bool vlc_ready;

static const uint8_t coeff_token_len[3][68] = {
    { 1,  0,  0,  0,  6,  2,  0,  0,  8,  6,  3,  0,  9,  8,  7,  5,  10, 9,  8,  6,  11, 10, 9,
      7,  13, 11, 10, 8,  13, 13, 11, 9,  13, 13, 13, 10, 14, 14, 13, 11, 14, 14, 14, 13, 15, 15,
      14, 14, 15, 15, 15, 14, 16, 15, 15, 15, 16, 16, 16, 15, 16, 16, 16, 16, 16, 16, 16, 16 },
    { 2,  0,  0,  0,  6,  2,  0,  0,  6,  5,  3,  0,  7,  6,  6,  4,  8,  6,  6,  4,  8,  7,  7,
      5,  9,  8,  8,  6,  11, 9,  9,  6,  11, 11, 11, 7,  12, 11, 11, 9,  12, 12, 12, 11, 12, 12,
      12, 11, 13, 13, 13, 12, 13, 13, 13, 13, 13, 14, 13, 13, 14, 14, 14, 13, 14, 14, 14, 14 },
    { 4, 0, 0, 0, 6, 4, 0, 0, 6, 5, 4, 0, 6, 5, 5, 4, 7, 5, 5, 4, 7, 5, 5, 4, 7,  6,  6,  4,
      7, 6, 6, 4, 8, 7, 7, 5, 8, 8, 7, 6, 9, 8, 8, 7, 9, 9, 8, 8, 9, 9, 9, 8, 10, 9,  9,  9,
      10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10 },
};
static const uint8_t coeff_token_code[3][68] = {
    { 1,  0,  0, 0, 5,  1,  0,  0,  7,  4,  1,  0,  7,  6,  5,  3,  7,  6,  5,  3,  7,  6,  5,
      4,  15, 6, 5, 4,  11, 14, 5,  4,  8,  10, 13, 4,  15, 14, 9,  4,  11, 10, 13, 12, 15, 14,
      9,  12, 11, 10, 13, 8, 15, 1, 9, 12, 11, 14, 13, 8, 7, 10, 9, 12, 4, 6, 5, 8 },
    { 3,  0, 0, 0,  11, 2,  0,  0,  7,  7,  3,  0,  7,  10, 9,  5,  7,  6,  5,  4,  4,  6,  5,
      6,  7, 6, 5,  8,  15, 6,  5,  4,  11, 14, 13, 4,  15, 10, 9,  4,  11, 14, 13, 12, 8,  10,
      9,  8, 15, 14, 13, 12, 11, 10, 9, 12, 7, 11, 6, 8, 9, 8, 10, 1, 7, 6, 5, 4 },
    { 15, 0,  0,  0,  15, 14, 0,  0,  11, 15, 13, 0,  8,  12, 14, 12, 15, 10, 11, 11, 11, 8,  9,
      10, 9,  14, 13, 9,  8,  10, 9,  8,  15, 14, 13, 13, 11, 14, 10, 12, 15, 10, 13, 12, 11, 14,
      9,  12, 8,  10, 13, 8,  13, 7,  9,  12, 9,  12, 11, 10, 5,  8,  7,  6,  1,  4,  3,  2 },
};
static const uint8_t chroma_dc_token_len[20] = { 2, 0, 0, 0, 6, 1, 0, 0, 6, 6, 3, 0, 6, 7, 7, 6, 6, 8, 8, 7 };
static const uint8_t chroma_dc_token_code[20] = { 1, 0, 0, 0, 7, 1, 0, 0, 4, 6, 1, 0, 3, 3, 2, 5, 2, 3, 2, 0 };

static const uint8_t total_zeros_len[15][16] = {
    { 1, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 9 }, { 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6, 6, 6 },
    { 4, 3, 3, 3, 4, 4, 3, 3, 4, 5, 5, 6, 5, 6 },       { 5, 3, 4, 4, 3, 3, 3, 4, 3, 4, 5, 5, 5 },
    { 4, 4, 4, 3, 3, 3, 3, 3, 4, 5, 4, 5 },             { 6, 5, 3, 3, 3, 3, 3, 3, 4, 3, 6 },
    { 6, 5, 3, 3, 3, 2, 3, 4, 3, 6 },                   { 6, 4, 5, 3, 2, 2, 3, 3, 6 },
    { 6, 6, 4, 2, 2, 3, 2, 5 },                         { 5, 5, 3, 2, 2, 2, 4 },
    { 4, 4, 3, 3, 1, 3 },                               { 4, 4, 2, 1, 3 },
    { 3, 3, 1, 2 },                                     { 2, 2, 1 },
    { 1, 1 },
};
static const uint8_t total_zeros_code[15][16] = {
    { 1, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 1 }, { 7, 6, 5, 4, 3, 5, 4, 3, 2, 3, 2, 3, 2, 1, 0 },
    { 5, 7, 6, 5, 4, 3, 4, 3, 2, 3, 2, 1, 1, 0 },       { 3, 7, 5, 4, 6, 5, 4, 3, 3, 2, 2, 1, 0 },
    { 5, 4, 3, 7, 6, 5, 4, 3, 2, 1, 1, 0 },             { 1, 1, 7, 6, 5, 4, 3, 2, 1, 1, 0 },
    { 1, 1, 5, 4, 3, 3, 2, 1, 1, 0 },                   { 1, 1, 1, 3, 3, 2, 2, 1, 0 },
    { 1, 0, 1, 3, 2, 1, 1, 1 },                         { 1, 0, 1, 3, 2, 1, 1 },
    { 0, 1, 1, 2, 1, 3 },                               { 0, 1, 1, 1, 1 },
    { 0, 1, 1, 1 },                                     { 0, 1, 1 },
    { 0, 1 },
};
static const uint8_t chroma_dc_tz_len[3][4] = { { 1, 2, 3, 3 }, { 1, 2, 2 }, { 1, 1 } };
static const uint8_t chroma_dc_tz_code[3][4] = { { 1, 1, 1, 0 }, { 1, 1, 0 }, { 1, 0 } };
// 4:2:2 chroma DC: coeff_token for nC == -2 (Table 9-5) by TotalCoeff * 4 + TrailingOnes, and total_zeros
// (Table 9-9 b) by TotalCoeff - 1
static const uint8_t chroma422_dc_token_len[36] = {
    1, 0, 0, 0, 7, 2, 0, 0, 7, 7, 3, 0, 9, 7, 7, 5, 9, 9, 7, 6, 10, 10, 9, 7, 11, 11, 10, 7, 12, 12, 11, 10, 13, 12, 12, 11,
};
static const uint8_t chroma422_dc_token_code[36] = {
    1, 0, 0, 0, 15, 1, 0, 0, 14, 13, 1, 0, 7, 12, 11, 1, 6, 5, 10, 1, 7, 6, 4, 9, 7, 6, 5, 8, 7, 6, 5, 4, 7, 5, 4, 4,
};
static const uint8_t chroma422_dc_tz_len[7][8] = {
    { 1, 3, 3, 4, 4, 4, 5, 5 }, { 3, 2, 3, 3, 3, 3, 3 }, { 3, 3, 2, 2, 3, 3 }, { 3, 2, 2, 2, 3 }, { 2, 2, 2, 2 }, { 2, 2, 1 }, { 1, 1 },
};
static const uint8_t chroma422_dc_tz_code[7][8] = {
    { 1, 2, 3, 2, 3, 1, 1, 0 }, { 0, 1, 1, 4, 5, 6, 7 }, { 0, 1, 1, 2, 6, 7 }, { 6, 0, 1, 2, 7 }, { 0, 1, 2, 3 }, { 0, 1, 1 }, { 0, 1 },
};
static const uint8_t run_len[7][16] = {
    { 1, 1 },          { 1, 2, 2 },          { 2, 2, 2, 2 }, { 2, 2, 2, 3, 3 }, { 2, 2, 3, 3, 3, 3 },
    { 2, 3, 3, 3, 3, 3, 3 }, { 3, 3, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
};
static const uint8_t run_code[7][16] = {
    { 1, 0 },          { 1, 1, 0 },          { 3, 2, 1, 0 }, { 3, 2, 1, 1, 0 }, { 3, 2, 3, 2, 1, 0 },
    { 3, 0, 1, 3, 2, 5, 4 }, { 7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
};

static void vlc_add(Vlc *v, int len, uint32_t code, int sym)
{
    uint32_t first = code << (v->bits - len), count = 1u << (v->bits - len);
    for (uint32_t i = 0; i < count; i++)
        v->table[first + i] = (uint16_t)(sym << 5 | len);
}

static bool vlc_alloc(Vlc *v, int bits)
{
    v->bits = bits;
    v->table = rt_alloc(sizeof(uint16_t) << bits);
    return v->table != NULL;
}

static bool build_vlcs(void)
{
    for (int t = 0; t < 3; t++) {
        if (!vlc_alloc(&coeff_token_vlc[t], 16))
            return false;
        for (int i = 0; i < 68; i++)
            if (coeff_token_len[t][i])
                vlc_add(&coeff_token_vlc[t], coeff_token_len[t][i], coeff_token_code[t][i], i);
    }
    // nC >= 8: 6-bit fixed length, xxxxyy = TotalCoeff - 1, TrailingOnes; 000011 = no coefficients
    if (!vlc_alloc(&coeff_token_vlc[3], 6))
        return false;
    vlc_add(&coeff_token_vlc[3], 6, 3, 0);
    for (int tc = 1; tc <= 16; tc++)
        for (int t1 = 0; t1 <= RT_MIN(tc, 3); t1++)
            vlc_add(&coeff_token_vlc[3], 6, (uint32_t)((tc - 1) << 2 | t1), tc * 4 + t1);
    for (int t = 0; t < 15; t++) {
        if (!vlc_alloc(&total_zeros_vlc[t], 9))
            return false;
        for (int i = 0; i < 16 - t; i++)
            vlc_add(&total_zeros_vlc[t], total_zeros_len[t][i], total_zeros_code[t][i], i);
    }
    for (int t = 0; t < 3; t++) {
        if (!vlc_alloc(&chroma_dc_tz_vlc[t], 3))
            return false;
        for (int i = 0; i < 4 - t; i++)
            vlc_add(&chroma_dc_tz_vlc[t], chroma_dc_tz_len[t][i], chroma_dc_tz_code[t][i], i);
    }
    for (int t = 0; t < 7; t++) {
        if (!vlc_alloc(&run_vlc[t], 11))
            return false;
        for (int i = 0; i < (t < 6 ? t + 2 : 15); i++)
            vlc_add(&run_vlc[t], run_len[t][i], run_code[t][i], i);
    }
    if (!vlc_alloc(&chroma422_dc_token_vlc, 13))
        return false;
    for (int i = 0; i < 36; i++)
        if (chroma422_dc_token_len[i])
            vlc_add(&chroma422_dc_token_vlc, chroma422_dc_token_len[i], chroma422_dc_token_code[i], i);
    for (int t = 0; t < 7; t++) {
        if (!vlc_alloc(&chroma422_dc_tz_vlc[t], 5))
            return false;
        for (int i = 0; i < 8 - t; i++)
            vlc_add(&chroma422_dc_tz_vlc[t], chroma422_dc_tz_len[t][i], chroma422_dc_tz_code[t][i], i);
    }
    return true;
}

// Called once before any decoding thread starts.
bool h264_syntax_init(void)
{
    if (!vlc_ready)
        vlc_ready = build_vlcs();
    return vlc_ready;
}

static int read_vlc(Bits *b, const Vlc *v)
{
    uint16_t e = v->table[bits_peek(b, v->bits)];
    int len = e & 31;
    if (!len) {
        b->overrun = true;
        return -1;
    }
    bits_skip(b, (size_t)len);
    return e >> 5;
}

// residual_block_cavlc() (7.3.5.3.2, 9.2): list indices and levels of the
// coefficients; returns TotalCoeff, or -1 on a bitstream error. nC is -1 for 4:2:0 chroma DC, -2 for 4:2:2's.
static int cavlc_block(H264Sw *d, int nc, int max, uint8_t *idx, int32_t *lv)
{
    Bits *b = &d->bits;
    const Vlc *tv;
    if (nc == -2) {
        tv = &chroma422_dc_token_vlc;
    } else if (nc < 0) {
        tv = NULL;
    } else {
        tv = &coeff_token_vlc[nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3];
    }
    int token;
    if (tv) {
        token = read_vlc(b, tv);
    } else { // chroma DC: at most 8 bits, decoded directly
        token = -1;
        uint32_t peek = bits_peek(b, 8);
        for (int i = 0; i < 20 && token < 0; i++) {
            int len = chroma_dc_token_len[i];
            if (len && (peek >> (8 - len)) == chroma_dc_token_code[i]) {
                bits_skip(b, (size_t)len);
                token = i;
            }
        }
    }
    if (token < 0)
        return -1;
    int tc = token >> 2, t1 = token & 3;
    if (tc == 0)
        return 0;
    if (tc > max)
        return -1;

    int level[16];
    int suffix_len = tc > 10 && t1 < 3 ? 1 : 0;
    for (int i = 0; i < tc; i++) {
        if (i < t1) {
            level[i] = bits_u1(b) ? -1 : 1;
            continue;
        }
        int prefix = 0;
        while (!bits_u1(b)) {
            if (++prefix > 32 || b->overrun)
                return -1;
        }
        int code = RT_MIN(15, prefix) << suffix_len;
        if (suffix_len > 0 || prefix >= 14) {
            int size = prefix == 14 && suffix_len == 0 ? 4 : prefix >= 15 ? prefix - 3 : suffix_len;
            if (size > 0)
                code += (int)bits_u(b, size);
        }
        if (prefix >= 15 && suffix_len == 0)
            code += 15;
        if (prefix >= 16)
            code += (1 << (prefix - 3)) - 4096;
        if (i == t1 && t1 < 3)
            code += 2;
        int v = (code & 1) ? (-code - 1) >> 1 : (code + 2) >> 1;
        level[i] = v;
        if (suffix_len == 0)
            suffix_len = 1;
        if (iabs(v) > (3 << (suffix_len - 1)) && suffix_len < 6)
            suffix_len++;
    }
    int zeros = 0;
    if (tc < max) {
        zeros = max == 4   ? read_vlc(b, &chroma_dc_tz_vlc[tc - 1])
              : max == 8 ? read_vlc(b, &chroma422_dc_tz_vlc[tc - 1])
                         : read_vlc(b, &total_zeros_vlc[tc - 1]);
        if (zeros < 0 || tc + zeros > max)
            return -1;
    }
    int run[16];
    for (int i = 0; i < tc - 1; i++) {
        run[i] = 0;
        if (zeros > 0) {
            run[i] = read_vlc(b, &run_vlc[RT_MIN(zeros, 7) - 1]);
            if (run[i] < 0 || run[i] > zeros)
                return -1;
            zeros -= run[i];
        }
    }
    run[tc - 1] = zeros;
    int pos = -1;
    for (int i = tc - 1; i >= 0; i--) {
        pos += run[i] + 1;
        idx[i] = (uint8_t)pos;
        lv[i] = level[i];
    }
    return b->overrun ? -1 : tc;
}

// residual_block_cabac() (7.3.5.3.3, 9.3.3.1.3) of a block of ctxBlockCat cat (0..5 as luma's) of colour component
// comp: luma (and 4:2:0 / 4:2:2 chroma, cats 3 and 4), or 4:4:4's Cb or Cr (their cats 6..13 are luma's 0, 1, 2, 5
// with contexts of their own); cbf_inc < 0: no coded_block_flag.
// Works on a local copy of the decoder state, which the compiler keeps in registers.
static int cabac_block(H264Sw *d, int comp, int cat, int cbf_inc, int max, uint8_t *idx, int32_t *lv)
{
    Cabac c = d->cabac;
    CtxModel *ctx = d->ctx, *cbf, *sig, *last, *abs;
    int n = 0;
    bool fld = d->mb_field; // field coded: of a field picture, or an MBAFF field macroblock (Table 9-34)
    if (comp) {
        int q = cat == 5 ? 3 : cat;
        CtxModel *b = &ctx[CTX_444 + (comp - 1) * CTX_444_SIZE];
        cbf = b + C444_CBF + q * 4;
        sig = b + (fld ? C444_SIG_FIELD : C444_SIG) + q * 15;
        last = b + (fld ? C444_LAST_FIELD : C444_LAST) + q * 15;
        abs = b + C444_ABS + q * 10;
    } else if (cat == 5) {
        cbf = &ctx[CTX_CBF8];
        sig = &ctx[fld ? CTX_SIG8_FIELD : CTX_SIG8];
        last = &ctx[fld ? CTX_LAST8_FIELD : CTX_LAST8];
        abs = &ctx[CTX_ABS8];
    } else {
        cbf = &ctx[CTX_CBF + cbf_cat_offset[cat]];
        sig = &ctx[(fld ? CTX_SIG_FIELD : CTX_SIG) + sig_cat_offset[cat]];
        last = &ctx[(fld ? CTX_LAST_FIELD : CTX_LAST) + sig_cat_offset[cat]];
        abs = &ctx[CTX_ABS + abs_cat_offset[cat]];
    }
    if (cbf_inc >= 0 && !cabac_bin(&c, &cbf[cbf_inc]))
        goto done;
    if (cat == 5) {
        const uint8_t *sig_inc = fld ? sig8_inc_field : sig8_inc;
        for (int i = 0; i < 63; i++) {
            if (cabac_bin(&c, &sig[sig_inc[i]])) {
                idx[n++] = (uint8_t)i;
                if (cabac_bin(&c, &last[last8_inc[i]]))
                    goto levels;
            }
        }
        idx[n++] = 63;
    } else {
        int c8 = cat == 3 && d->cf == 2; // chroma DC: Min(i / NumC8x8, 2), NumC8x8 2 in 4:2:2
        for (int i = 0; i < max - 1; i++) {
            int inc = cat == 3 ? RT_MIN(i >> c8, 2) : i;
            if (cabac_bin(&c, &sig[inc])) {
                idx[n++] = (uint8_t)i;
                if (cabac_bin(&c, &last[inc]))
                    goto levels;
            }
        }
        idx[n++] = (uint8_t)(max - 1);
    }
levels:;
    int eq1 = 0, gt1 = 0, gt1_max = 4 - (cat == 3);
    for (int k = n - 1; k >= 0; k--) {
        int v = 1;
        if (cabac_bin(&c, &abs[gt1 ? 0 : RT_MIN(4, 1 + eq1)])) {
            CtxModel *m = &abs[5 + RT_MIN(gt1_max, gt1)];
            int p = 1;
            while (p < 14 && cabac_bin(&c, m))
                p++;
            if (p == 14) { // Exp-Golomb (k = 0) suffix
                int e = 0;
                while (cabac_bypass(&c)) {
                    p += 1 << e;
                    if (++e > 24)
                        break;
                }
                while (e--)
                    p += cabac_bypass(&c) << e;
            }
            v = p + 1;
        }
        if (v == 1)
            eq1++;
        else
            gt1++;
        lv[k] = cabac_bypass(&c) ? -v : v;
    }
done:
    d->cabac = c;
    return n;
}

// ---------------------------------------------------------------------------
// Residual data (7.3.5.3)

// The coefficient counts per 4x4 block of colour component c: luma's, or 4:4:4's Cb's or Cr's
static inline uint8_t *nnz_of(const H264Sw *d, int c)
{
    return c ? d->nnz3[c - 1] : d->nnz;
}

// Data partitioning with constrained intra prediction: an intra macroblock's nC counts the blocks of an inter
// neighbour as having no coefficients (9.2.1), so that partition B decodes without C
static inline bool nc_cut(const H264Sw *d, const MbInfo *n)
{
    return d->dp_cip && !mb_is_intra(n) && mb_is_intra(d->m);
}

// CAVLC nC for a luma 4x4 block (9.2.1), or a 4:4:4 Cb or Cr one: from the blocks left and above.
static int nc_luma(const H264Sw *d, int c, int blk)
{
    int x4 = d->mb_x * 4 + blk_x(blk), y4 = d->mb_y * 4 + blk_y(blk), ia = 0, ib = 0;
    const MbInfo *a = h264_nb4(d, x4 - 1, y4, &ia), *b = h264_nb4(d, x4, y4 - 1, &ib);
    const uint8_t *nnz = nnz_of(d, c);
    int na = a && !nc_cut(d, a) ? nnz[ia] : 0, nb = b && !nc_cut(d, b) ? nnz[ib] : 0;
    return a && b ? (na + nb + 1) >> 1 : na + nb;
}

static int nc_chroma(const H264Sw *d, int c, int blk)
{
    int cw = d->mb_w * 2, x = d->mb_x * 2 + (blk & 1), y = d->mb_y * (d->mb_ch >> 2) + (blk >> 1), ia = 0, ib = 0;
    const MbInfo *a = (blk & 1) ? d->m : mb_of_chroma(d, x - 1, y, &ia);
    const MbInfo *b = (blk >> 1) ? d->m : mb_of_chroma(d, x, y - 1, &ib);
    if (blk & 1)
        ia = y * cw + x - 1;
    if (blk >> 1)
        ib = (y - 1) * cw + x;
    int na = a && !nc_cut(d, a) ? d->nnz_c[c][ia] : 0, nb = b && !nc_cut(d, b) ? d->nnz_c[c][ib] : 0;
    return a && b ? (na + nb + 1) >> 1 : na + nb;
}

// condTermFlagN of coded_block_flag (9.3.3.1.1.9) given the stored flag of
// the neighbouring block, which is 0 whenever that block isn't coded.
static int cbf_cond(const H264Sw *d, const MbInfo *n, int coded)
{
    if (!n)
        return mb_is_intra(d->m);
    if (n->kind == MB_IPCM)
        return 1;
    return coded != 0;
}

static int cbf_inc_luma(const H264Sw *d, int c, int blk)
{
    int x4 = d->mb_x * 4 + blk_x(blk), y4 = d->mb_y * 4 + blk_y(blk), ia = 0, ib = 0;
    const MbInfo *a = h264_nb4(d, x4 - 1, y4, &ia), *b = h264_nb4(d, x4, y4 - 1, &ib);
    const uint8_t *nnz = nnz_of(d, c);
    return cbf_cond(d, a, a ? nnz[ia] : 0) + 2 * cbf_cond(d, b, b ? nnz[ib] : 0);
}

// An 8x8 block's coded_block_flag (4:4:4 only, ctxBlockCat 5, 9, 13): the neighbouring 8x8 block's, where its
// macroblock has one (coded with the 8x8 transform, that block's coded_block_pattern bit set); 0 where it doesn't
static int cbf_inc_8x8(const H264Sw *d, int c, int b8)
{
    int x4 = d->mb_x * 4 + (b8 & 1) * 2, y4 = d->mb_y * 4 + (b8 >> 1) * 2, inc = 0;
    for (int k = 0; k < 2; k++) {
        int i = 0;
        const MbInfo *n = h264_nb4(d, k ? x4 : x4 - 1, k ? y4 - 1 : y4, &i);
        int cond;
        if (!n || n->kind == MB_IPCM) {
            cond = cbf_cond(d, n, 0);
        } else {
            int b8n = (((i / d->w4) & 3) >> 1) * 2 + (((i % d->w4) & 3) >> 1);
            cond = !n->skip && n->t8x8 && (n->cbp & (1 << b8n)) && nnz_of(d, c)[i] != 0;
        }
        inc += cond << k;
    }
    return inc;
}

static int cbf_inc_dc(const H264Sw *d, int bit)
{
    const MbInfo *a = mb_a(d), *b = mb_b(d);
    return cbf_cond(d, a, a ? a->cbf_dc & bit : 0) + 2 * cbf_cond(d, b, b ? b->cbf_dc & bit : 0);
}

static int cbf_inc_chroma(const H264Sw *d, int c, int blk)
{
    int cw = d->mb_w * 2, x = d->mb_x * 2 + (blk & 1), y = d->mb_y * (d->mb_ch >> 2) + (blk >> 1), ia = 0, ib = 0;
    const MbInfo *a = (blk & 1) ? d->m : mb_of_chroma(d, x - 1, y, &ia);
    const MbInfo *b = (blk >> 1) ? d->m : mb_of_chroma(d, x, y - 1, &ib);
    if (blk & 1)
        ia = y * cw + x - 1;
    if (blk >> 1)
        ib = (y - 1) * cw + x;
    return cbf_cond(d, a, a ? d->nnz_c[c][ia] : 0) + 2 * cbf_cond(d, b, b ? d->nnz_c[c][ib] : 0);
}

// Dequantise coefficients into a block (8.5.12.1, 8.5.13.1) at qP (QP'Y or
// QP'C), clamped to [-cmax - 1, cmax]. scan maps list indices to raster positions.
static void put4(int32_t *dst, const uint8_t *scan, int n, const uint8_t *idx, const int32_t *lv, const int32_t *ls,
                 int qp, int32_t cmax)
{
    int q6 = qp / 6;
    for (int k = 0; k < n; k++) {
        int pos = scan[idx[k]];
        int64_t v = (int64_t)lv[k] * ls[pos];
        v = qp >= 24 ? v << (q6 - 4) : (v + (1 << (3 - q6))) >> (4 - q6);
        dst[pos] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
    }
}

// SP and SI macroblocks: the levels themselves, which SP decoding scales (8.6); lossless ones: the residual
static void put_levels(int32_t *dst, const uint8_t *scan, int n, const uint8_t *idx, const int32_t *lv)
{
    for (int k = 0; k < n; k++)
        dst[scan[idx[k]]] = lv[k];
}

static void put8(int32_t *dst, int pos, int lv, const int32_t *ls, int qp, int32_t cmax)
{
    int q6 = qp / 6;
    int64_t v = (int64_t)lv * ls[pos];
    v = qp >= 36 ? v << (q6 - 6) : (v + (1 << (5 - q6))) >> (6 - q6);
    dst[pos] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
}

// residual_luma() (7.3.5.3) of colour component c: luma, or 4:4:4's Cb (1) or Cr (2), which are coded the same way
// with QP'C, scaling lists and CAVLC counts or CABAC contexts of their own. A separate Cb or Cr colour plane is
// coded as luma, at its QP'C and lists (as the JM reference decoder has it).
static bool residual_luma(H264Sw *d, int c)
{
    MbInfo *m = d->m;
    bool intra = mb_is_intra(m), cabac = d->cabac_mode, raw = d->sp_mb || d->bypass;
    int qc = c ? c : d->plane_id; // the component whose QP and scaling lists apply
    int cbp_l = m->cbp & 15, qp = qc ? h264_chroma_qp(d, d->qp, qc - 1) + d->qp_off[1] : d->qp + d->qp_off[0];
    int32_t cmax = d->coeff_max, *coeff = d->coeff[c];
    uint8_t idx[64], *nnz = nnz_of(d, c);
    int32_t lv[64];
    int n;

    if (m->kind == MB_I16x16) {
        n = cabac ? cabac_block(d, c, 0, cbf_inc_dc(d, 1 << c), 16, idx, lv) : cavlc_block(d, nc_luma(d, c, 0), 16, idx, lv);
        if (n < 0)
            return false;
        for (int k = 0; k < n; k++)
            d->dc[c][d->scan4[idx[k]]] = lv[k];
        if (n) {
            d->dc_coded |= (uint8_t)(1 << c);
            m->cbf_dc |= (uint8_t)(1 << c);
        }
    }
    int list4 = (intra ? 0 : 3) + qc, list8 = (intra ? 0 : 1) + 2 * qc;
    for (int b8 = 0; b8 < 4; b8++) {
        if (!(cbp_l & (1 << b8)))
            continue;
        int x4 = d->mb_x * 4 + (b8 & 1) * 2, y4 = d->mb_y * 4 + (b8 >> 1) * 2;
        if (m->t8x8 && cabac) { // (coded_block_flag of 8x8 blocks only in 4:4:4)
            n = cabac_block(d, c, 5, d->cf == 3 ? cbf_inc_8x8(d, c, b8) : -1, 64, idx, lv);
            for (int k = 0; k < n; k++) {
                if (raw)
                    coeff[b8 * 64 + d->scan8[idx[k]]] = lv[k];
                else
                    put8(&coeff[b8 * 64], d->scan8[idx[k]], lv[k], d->scale8[list8][qp % 6], qp, cmax);
            }
            for (int k = 0; k < 4; k++)
                nnz[idx4(d, x4 + (k & 1), y4 + (k >> 1))] = (uint8_t)n;
            if (n)
                d->coded[c] |= (uint16_t)(0xf << (b8 * 4));
            continue;
        }
        for (int b4 = 0; b4 < 4; b4++) {
            int blk = b8 * 4 + b4;
            bool ac = m->kind == MB_I16x16;
            int max = ac ? 15 : 16;
            n = cabac ? cabac_block(d, c, ac ? 1 : 2, cbf_inc_luma(d, c, blk), max, idx, lv)
                      : cavlc_block(d, nc_luma(d, c, blk), max, idx, lv);
            if (n < 0)
                return false;
            nnz[idx4(d, x4 + (b4 & 1), y4 + (b4 >> 1))] = (uint8_t)n;
            if (!n)
                continue;
            if (m->t8x8) { // CAVLC 8x8: four interleaved 4x4 scans
                for (int k = 0; k < n; k++) {
                    int pos = d->scan8[4 * idx[k] + b4];
                    if (raw)
                        coeff[b8 * 64 + pos] = lv[k];
                    else
                        put8(&coeff[b8 * 64], pos, lv[k], d->scale8[list8][qp % 6], qp, cmax);
                }
                d->coded[c] |= (uint16_t)(0xf << (b8 * 4));
            } else if (raw) {
                put_levels(&coeff[blk * 16], ac ? d->scan4 + 1 : d->scan4, n, idx, lv);
                d->coded[c] |= (uint16_t)(1 << blk);
            } else {
                put4(&coeff[blk * 16], ac ? d->scan4 + 1 : d->scan4, n, idx, lv, d->scale4[list4][qp % 6], qp, cmax);
                d->coded[c] |= (uint16_t)(1 << blk);
            }
        }
    }
    return true;
}

bool h264_read_residual(H264Sw *d)
{
    MbInfo *m = d->m;
    bool intra = mb_is_intra(m), cabac = d->cabac_mode, raw = d->sp_mb || d->bypass;
    int cbp_c = chroma_sub(d) ? m->cbp >> 4 : 0;
    int32_t cmax = d->coeff_max;
    uint8_t idx[64];
    int32_t lv[64];
    int n;
    for (int c = 0; c < (d->cf == 3 ? 3 : 1); c++)
        if (!residual_luma(d, c))
            return false;
    int cbh = d->mb_ch >> 2, ndc = 2 * cbh; // chroma 4x4 block rows; DC coefficients (4, or 8 in 4:2:2)
    if (cbp_c) {
        for (int c = 0; c < 2; c++) {
            n = cabac ? cabac_block(d, 0, 3, cbf_inc_dc(d, 2 << c), ndc, idx, lv)
                      : cavlc_block(d, ndc == 8 ? -2 : -1, ndc, idx, lv);
            if (n < 0)
                return false;
            for (int k = 0; k < n; k++)
                d->dc[1 + c][ndc == 8 ? chroma422_dc_scan[idx[k]] : idx[k]] = lv[k];
            if (n) {
                d->dc_coded |= (uint8_t)(2 << c);
                m->cbf_dc |= (uint8_t)(2 << c);
            }
        }
    }
    if (cbp_c == 2) {
        int cw = d->mb_w * 2;
        for (int c = 0; c < 2; c++) {
            int qpc = h264_chroma_qp(d, d->qp, c) + d->qp_off[1]; // QP'C
            for (int blk = 0; blk < ndc; blk++) {
                n = cabac ? cabac_block(d, 0, 4, cbf_inc_chroma(d, c, blk), 15, idx, lv)
                          : cavlc_block(d, nc_chroma(d, c, blk), 15, idx, lv);
                if (n < 0)
                    return false;
                d->nnz_c[c][(d->mb_y * cbh + (blk >> 1)) * cw + d->mb_x * 2 + (blk & 1)] = (uint8_t)n;
                if (!n)
                    continue;
                if (raw)
                    put_levels(&d->coeff[1 + c][blk * 16], d->scan4 + 1, n, idx, lv);
                else
                    put4(&d->coeff[1 + c][blk * 16], d->scan4 + 1, n, idx, lv,
                         d->scale4[(intra ? 1 : 4) + c][qpc % 6], qpc, cmax);
                d->coded[1 + c] |= (uint16_t)(1 << blk);
            }
        }
    }
    return cabac || !d->bits.overrun;
}
