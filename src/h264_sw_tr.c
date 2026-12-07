// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_tr.c - H.264 scaling and inverse transforms (8.5.6-8.5.15): the
// 4x4 and 8x8 integer transforms, and the Hadamard transforms of the
// Intra16x16 luma DC and chroma DC coefficients. Coefficients are kept in 32
// bits: above 8 bits they outgrow 16.
#include "h264_sw_int.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

// QPC as a function of qPI (Table 8-15); below 30 they are equal
static const uint8_t chroma_qp_table[52] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,
    26, 27, 28, 29, 29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39,
};

int h264_chroma_qp(const H264Sw *d, int qp, int c)
{
    int offset = c == 0 ? d->pps->chroma_qp_index_offset : d->pps->second_chroma_qp_index_offset;
    int qpi = RT_CLAMP(qp + offset, -d->qp_off[1], 51); // qPI: below 0 above 8 bits
    return qpi < 30 ? qpi : chroma_qp_table[qpi];
}

// normAdjust4x4 / normAdjust8x8 (8-315, 8-318): v[m][class]
static const uint8_t norm4[6][3] = { { 10, 16, 13 }, { 11, 18, 14 }, { 13, 20, 16 },
                                     { 14, 23, 18 }, { 16, 25, 20 }, { 18, 29, 23 } };
static const uint8_t norm8[6][6] = { { 20, 18, 32, 19, 25, 24 }, { 22, 19, 35, 21, 28, 26 }, { 26, 23, 42, 24, 33, 31 },
                                     { 28, 25, 45, 26, 35, 33 }, { 32, 28, 51, 30, 40, 38 }, { 36, 32, 58, 34, 46, 43 } };

static int class4(int i, int j) // i row, j column
{
    if ((i & 1) == 0 && (j & 1) == 0)
        return 0;
    if ((i & 1) == 1 && (j & 1) == 1)
        return 1;
    return 2;
}

static int class8(int i, int j)
{
    if ((i & 3) == 0 && (j & 3) == 0)
        return 0;
    if ((i & 1) == 1 && (j & 1) == 1)
        return 1;
    if ((i & 3) == 2 && (j & 3) == 2)
        return 2;
    if (((i & 3) == 0 && (j & 1) == 1) || ((i & 1) == 1 && (j & 3) == 0))
        return 3;
    if (((i & 3) == 0 && (j & 3) == 2) || ((i & 3) == 2 && (j & 3) == 0))
        return 4;
    return 5;
}

// LevelScale4x4 / LevelScale8x8 (8.5.9) for the scaling lists of the picture,
// in raster order.
void h264_setup_scaling(H264Sw *d)
{
    uint8_t l4[6][16], l8[6][64];
    h264_scaling_lists(d->sps, d->pps, l4, l8);
    for (int list = 0; list < 6; list++)
        for (int m = 0; m < 6; m++)
            for (int k = 0; k < 16; k++) {
                int pos = h264_zigzag4x4[k];
                d->scale4[list][m][pos] = l4[list][k] * norm4[m][class4(pos >> 2, pos & 3)];
            }
    for (int list = 0; list < (d->sps->chroma_format_idc == 3 ? 6 : 2); list++) // (4:4:4, or its separate planes)
        for (int m = 0; m < 6; m++)
            for (int k = 0; k < 64; k++) {
                int pos = h264_zigzag8x8[k];
                d->scale8[list][m][pos] = l8[list][k] * norm8[m][class8(pos >> 3, pos & 7)];
            }
}

// Intra16x16 luma DC (8.5.10; 4:4:4: Cb's and Cr's too) and chroma DC (8.5.11.2): inverse Hadamard transforms and
// scaling; the results become coefficient 0 of each block. Lossless macroblocks take the levels as they are.
void h264_dequant_dc(H264Sw *d)
{
    MbInfo *m = d->m;
    bool intra = mb_is_intra(m);
    int32_t cmax = d->coeff_max;
    if (d->bypass) { // dcY = c, dcC = c: each block's DC its level (8.5.10, 8.5.11.2)
        for (int c = 0; c < 3; c++) {
            if (!(d->dc_coded & (1 << c)))
                continue;
            bool luma_like = c == 0 || d->cf == 3, i16 = luma_like && m->kind == MB_I16x16;
            for (int k = 0; k < (i16 ? 16 : 2 * (d->mb_ch >> 2)); k++) {
                int blk = i16 ? blk_z(k & 3, k >> 2) : k;
                d->coeff[c][blk * 16] = d->dc[c][k];
                d->dc[c][k] = 0;
            }
        }
        d->dc_coded = 0;
        return;
    }
    for (int cc = 0; cc < (d->cf == 3 ? 3 : 1) && m->kind == MB_I16x16; cc++) {
        int32_t *c = d->dc[cc];
        if (d->dc_coded & (1 << cc)) {
            int f[16], t[16];
            for (int i = 0; i < 4; i++) { // rows
                int a = c[i * 4], b = c[i * 4 + 1], e = c[i * 4 + 2], g = c[i * 4 + 3];
                t[i * 4] = a + b + e + g;
                t[i * 4 + 1] = a + b - e - g;
                t[i * 4 + 2] = a - b - e + g;
                t[i * 4 + 3] = a - b + e - g;
            }
            for (int j = 0; j < 4; j++) { // columns
                int a = t[j], b = t[4 + j], e = t[8 + j], g = t[12 + j];
                f[j] = a + b + e + g;
                f[4 + j] = a + b - e - g;
                f[8 + j] = a - b - e + g;
                f[12 + j] = a - b + e - g;
            }
            // qP = QP'Y, or (4:4:4 Cb, Cr, and the Cb and Cr colour planes) QP'C, at the component's intra 4x4 list
            int qc = cc ? cc : d->plane_id;
            int qp = qc ? h264_chroma_qp(d, d->qp, qc - 1) + d->qp_off[1] : d->qp + d->qp_off[0];
            int q6 = qp / 6, ls = d->scale4[qc][qp % 6][0];
            for (int k = 0; k < 16; k++) {
                int64_t v = (int64_t)f[k] * ls;
                v = qp >= 36 ? v << (q6 - 6) : (v + (1 << (5 - q6))) >> (6 - q6);
                int blk = blk_z(k & 3, k >> 2);
                d->coeff[cc][blk * 16] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
                if (v)
                    d->coded[cc] |= (uint16_t)(1 << blk);
                c[k] = 0;
            }
        }
    }
    for (int cc = 0; cc < (chroma_sub(d) ? 2 : 0); cc++) {
        if (!(d->dc_coded & (2 << cc)))
            continue;
        int32_t *c = d->dc[1 + cc];
        if (d->cf == 2) { // 4:2:2: c is 4 rows of 2; f = A c B with A the 4x4 and B the 2x2 Hadamard matrix (8-329)
            int t[8], f[8];
            for (int i = 0; i < 4; i++) {
                t[2 * i] = c[2 * i] + c[2 * i + 1];
                t[2 * i + 1] = c[2 * i] - c[2 * i + 1];
            }
            for (int j = 0; j < 2; j++) {
                int a = t[j], b = t[2 + j], e = t[4 + j], g = t[6 + j];
                f[j] = a + b + e + g;
                f[2 + j] = a + b - e - g;
                f[4 + j] = a - b - e + g;
                f[6 + j] = a - b + e - g;
            }
            // qP,DC = QP'C + 3 (8.5.11.2), at LevelScale4x4(qP,DC % 6, 0, 0)
            int qp = h264_chroma_qp(d, d->qp, cc) + d->qp_off[1] + 3, q6 = qp / 6;
            int ls = d->scale4[(intra ? 1 : 4) + cc][qp % 6][0];
            for (int k = 0; k < 8; k++) {
                int64_t v = (int64_t)f[k] * ls;
                v = qp >= 36 ? v << (q6 - 6) : (v + (1 << (5 - q6))) >> (6 - q6);
                d->coeff[1 + cc][k * 16] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
                if (v)
                    d->coded[1 + cc] |= (uint16_t)(1 << k);
                c[k] = 0;
            }
            continue;
        }
        int f0 = c[0] + c[1] + c[2] + c[3], f1 = c[0] - c[1] + c[2] - c[3];
        int f2 = c[0] + c[1] - c[2] - c[3], f3 = c[0] - c[1] - c[2] + c[3];
        int f[4] = { f0, f1, f2, f3 };
        int qpc = h264_chroma_qp(d, d->qp, cc) + d->qp_off[1], ls = d->scale4[(intra ? 1 : 4) + cc][qpc % 6][0]; // QP'C
        for (int k = 0; k < 4; k++) {
            int64_t v = (((int64_t)f[k] * ls) << (qpc / 6)) >> 5;
            d->coeff[1 + cc][k * 16] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
            if (v)
                d->coded[1 + cc] |= (uint16_t)(1 << k);
            c[k] = 0;
        }
    }
    d->dc_coded = 0;
}

// 4x4 inverse transform (8.5.12.2): rows, then columns; r gets the residual
// (raster) and the coefficients are cleared.
static void idct4(int32_t *coeff, int *r)
{
    int t[16];
    for (int i = 0; i < 4; i++) {
        const int32_t *d = coeff + i * 4;
        int e0 = d[0] + d[2], e1 = d[0] - d[2], e2 = (d[1] >> 1) - d[3], e3 = d[1] + (d[3] >> 1);
        t[i * 4] = e0 + e3;
        t[i * 4 + 1] = e1 + e2;
        t[i * 4 + 2] = e1 - e2;
        t[i * 4 + 3] = e0 - e3;
    }
    for (int j = 0; j < 4; j++) {
        int f0 = t[j], f1 = t[4 + j], f2 = t[8 + j], f3 = t[12 + j];
        int g0 = f0 + f2, g1 = f0 - f2, g2 = (f1 >> 1) - f3, g3 = f1 + (f3 >> 1);
        r[j] = (g0 + g3 + 32) >> 6;
        r[4 + j] = (g1 + g2 + 32) >> 6;
        r[8 + j] = (g1 - g2 + 32) >> 6;
        r[12 + j] = (g0 - g3 + 32) >> 6;
    }
    memset(coeff, 0, 16 * sizeof(int32_t));
}

void h264_add_bypass(const H264Sw *d, int c, int32_t *coeff, int w, int h, int dpcm, uint8_t *dst, int stride)
{
    if (dpcm == 1) // vertical prediction: r[x][y] the sum of the residual down to y (8.3.5.1)
        for (int y = 1; y < h; y++)
            for (int x = 0; x < w; x++)
                coeff[y * w + x] += coeff[(y - 1) * w + x];
    else if (dpcm == 2) // horizontal: across to x
        for (int y = 0; y < h; y++)
            for (int x = 1; x < w; x++)
                coeff[y * w + x] += coeff[y * w + x - 1];
    int max = (1 << d->bd[c ? 1 : 0]) - 1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (d->hbd) {
                uint16_t *p = (uint16_t *)dst + (size_t)y * stride + x;
                *p = (uint16_t)clip_hbd(*p + coeff[y * w + x], max);
            } else {
                uint8_t *p = dst + (size_t)y * stride + x;
                *p = (uint8_t)clip_pixel(*p + coeff[y * w + x]);
            }
        }
    memset(coeff, 0, (size_t)w * h * sizeof(int32_t));
}

void h264_add_4x4(const H264Sw *d, int c, int32_t *coeff, uint8_t *dst, int stride)
{
    int r[16];
    idct4(coeff, r);
    if (!d->hbd) {
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                dst[i * stride + j] = (uint8_t)clip_pixel(dst[i * stride + j] + r[i * 4 + j]);
        return;
    }
    uint16_t *p = (uint16_t *)dst;
    int max = (1 << d->bd[c ? 1 : 0]) - 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            p[i * stride + j] = (uint16_t)clip_hbd(p[i * stride + j] + r[i * 4 + j], max);
}

// ---------------------------------------------------------------------------
// SP and SI decoding (8.6). The prediction is transformed and its coefficients requantised at QS together with the
// levels (8.6.1; switching pictures and SI macroblocks add the levels to the quantised prediction, 8.6.2); that is
// then decoded at QS like a residual, and what comes out is the samples themselves. Only the Extended profile has
// SP and SI slices: 8-bit 4:2:0 with flat scaling lists (in bytes, or in 16-bit words with h264_sw_force_16bit).

static const int32_t quant4[6][3] = { // LevelScale2(m, i, j) by class4 (8.6.1)
    { 13107, 5243, 8066 }, { 11916, 4660, 7490 }, { 10082, 4194, 6554 },
    { 9362, 3647, 5825 },  { 8192, 3355, 5243 },  { 7282, 2893, 4559 },
};
static const int32_t sp_a[3] = { 16, 25, 20 }; // A(i, j) by class4

// The forward core transform c = T p T^T (rows, then columns), raster
static void fwd4(const int *p, int *c)
{
    int t[16];
    for (int i = 0; i < 4; i++) {
        int s0 = p[i * 4] + p[i * 4 + 3], s1 = p[i * 4 + 1] + p[i * 4 + 2];
        int d0 = p[i * 4] - p[i * 4 + 3], d1 = p[i * 4 + 1] - p[i * 4 + 2];
        t[i * 4] = s0 + s1;
        t[i * 4 + 1] = 2 * d0 + d1;
        t[i * 4 + 2] = s0 - s1;
        t[i * 4 + 3] = d0 - 2 * d1;
    }
    for (int j = 0; j < 4; j++) {
        int s0 = t[j] + t[12 + j], s1 = t[4 + j] + t[8 + j], d0 = t[j] - t[12 + j], d1 = t[4 + j] - t[8 + j];
        c[j] = s0 + s1;
        c[4 + j] = 2 * d0 + d1;
        c[8 + j] = s0 - s1;
        c[12 + j] = d0 - 2 * d1;
    }
}

static void read4(const H264Sw *d, const uint8_t *src, int stride, int *p)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            p[i * 4 + j] = d->hbd ? ((const uint16_t *)src)[i * stride + j] : src[i * stride + j];
}

static void write4(const H264Sw *d, int c, uint8_t *dst, int stride, const int *r)
{
    int max = (1 << d->bd[c ? 1 : 0]) - 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            int v = clip_hbd(r[i * 4 + j], max);
            if (d->hbd)
                ((uint16_t *)dst)[i * stride + j] = (uint16_t)v;
            else
                dst[i * stride + j] = (uint8_t)v;
        }
}

static int64_t abs64(int64_t v)
{
    return v < 0 ? -v : v;
}

// Quantised at qs (8-xxx: Sign(v) ((Abs(v) LevelScale2 + 2^(q - 1)) >> q), q = 15 + qs / 6, or 16 + for chroma DC)
static int64_t quantise(int64_t v, int32_t scale, int q)
{
    int64_t a = (abs64(v) * scale + ((int64_t)1 << (q - 1))) >> q;
    return v < 0 ? -a : a;
}

// A coefficient of class cls: the prediction's cp with the level lv, as the level at QS
static int64_t sp_level(int64_t cp, int lv, int cls, int qp, int qs, bool sw)
{
    if (sw)
        return quantise(cp, quant4[qs % 6][cls], 15 + qs / 6) + lv;
    int64_t cs = cp + (((int64_t)lv * norm4[qp % 6][cls] * sp_a[cls] * (1 << (qp / 6))) >> 6);
    return quantise(cs, quant4[qs % 6][cls], 15 + qs / 6);
}

void h264_sp_luma(H264Sw *d, int blk, uint8_t *dst, int stride)
{
    bool sw = d->sh->sp_for_switch || d->m->si;
    int qp = d->qp, qs = d->sh->qs, p[16], cp[16], r[16];
    int32_t *lv = &d->coeff[0][blk * 16], cmax = d->coeff_max;
    read4(d, dst, stride, p);
    fwd4(p, cp);
    for (int k = 0; k < 16; k++) { // the levels at QS, scaled as 8.5.12.1 does (flat: LevelScale4x4 = 16 normAdjust)
        int cls = class4(k >> 2, k & 3);
        int64_t v = sp_level(cp[k], lv[k], cls, qp, qs, sw) * norm4[qs % 6][cls] * (1 << (qs / 6));
        lv[k] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
    }
    idct4(lv, r);
    write4(d, 0, dst, stride, r);
}

void h264_sp_chroma(H264Sw *d, int c, uint8_t *dst, int stride)
{
    bool sw = d->sh->sp_for_switch || d->m->si;
    int qp = h264_chroma_qp(d, d->qp, c), qs = h264_chroma_qp(d, d->sh->qs, c), cp[4][16], bps = d->hbd ? 2 : 1;
    int32_t *coeff = d->coeff[1 + c], *dcr = d->dc[1 + c], cmax = d->coeff_max;
    for (int b = 0; b < 4; b++) {
        int p[16];
        read4(d, dst + ((size_t)(b >> 1) * 4 * stride + (b & 1) * 4) * bps, stride, p);
        fwd4(p, cp[b]);
    }
    // DC: the 2x2 transform of the blocks' DC coefficients (chroma4x4BlkIdx raster), requantised with the DC levels
    int a = cp[0][0], b1 = cp[1][0], e = cp[2][0], g = cp[3][0];
    int dcp[4] = { a + b1 + e + g, a - b1 + e - g, a + b1 - e - g, a - b1 - e + g };
    int64_t dc[4];
    for (int k = 0; k < 4; k++) {
        if (sw) {
            dc[k] = quantise(dcp[k], quant4[qs % 6][0], 16 + qs / 6) + dcr[k];
        } else {
            int64_t dcs = dcp[k] + (((int64_t)dcr[k] * norm4[qp % 6][0] * sp_a[0] * (1 << (qp / 6))) >> 5);
            dc[k] = quantise(dcs, quant4[qs % 6][0], 16 + qs / 6);
        }
        dcr[k] = 0;
    }
    for (int b = 0; b < 4; b++)
        for (int k = 1; k < 16; k++) {
            int cls = class4(k >> 2, k & 3);
            int64_t v = sp_level(cp[b][k], coeff[b * 16 + k], cls, qp, qs, sw) * norm4[qs % 6][cls] * (1 << (qs / 6));
            coeff[b * 16 + k] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
        }
    // the DC levels decoded at QSC as 8.5.11.2 does: f = H dc H, ((f LevelScale4x4(QSC % 6, 0, 0)) << (QSC / 6)) >> 5
    int64_t f[4] = { dc[0] + dc[1] + dc[2] + dc[3], dc[0] - dc[1] + dc[2] - dc[3], dc[0] + dc[1] - dc[2] - dc[3],
                     dc[0] - dc[1] - dc[2] + dc[3] };
    for (int b = 0; b < 4; b++) {
        int64_t v = (f[b] * 16 * norm4[qs % 6][0] * (1 << (qs / 6))) >> 5;
        coeff[b * 16] = (int32_t)RT_CLAMP(v, -cmax - 1, cmax);
        int r[16];
        uint8_t *at = dst + ((size_t)(b >> 1) * 4 * stride + (b & 1) * 4) * bps;
        idct4(&coeff[b * 16], r);
        write4(d, 1 + c, at, stride, r);
    }
}

static inline void transpose8x8_16(__m128i *r)
{
    __m128i a0 = _mm_unpacklo_epi16(r[0], r[1]), a1 = _mm_unpackhi_epi16(r[0], r[1]);
    __m128i a2 = _mm_unpacklo_epi16(r[2], r[3]), a3 = _mm_unpackhi_epi16(r[2], r[3]);
    __m128i a4 = _mm_unpacklo_epi16(r[4], r[5]), a5 = _mm_unpackhi_epi16(r[4], r[5]);
    __m128i a6 = _mm_unpacklo_epi16(r[6], r[7]), a7 = _mm_unpackhi_epi16(r[6], r[7]);
    __m128i b0 = _mm_unpacklo_epi32(a0, a2), b1 = _mm_unpackhi_epi32(a0, a2);
    __m128i b2 = _mm_unpacklo_epi32(a1, a3), b3 = _mm_unpackhi_epi32(a1, a3);
    __m128i b4 = _mm_unpacklo_epi32(a4, a6), b5 = _mm_unpackhi_epi32(a4, a6);
    __m128i b6 = _mm_unpacklo_epi32(a5, a7), b7 = _mm_unpackhi_epi32(a5, a7);
    r[0] = _mm_unpacklo_epi64(b0, b4);
    r[1] = _mm_unpackhi_epi64(b0, b4);
    r[2] = _mm_unpacklo_epi64(b1, b5);
    r[3] = _mm_unpackhi_epi64(b1, b5);
    r[4] = _mm_unpacklo_epi64(b2, b6);
    r[5] = _mm_unpackhi_epi64(b2, b6);
    r[6] = _mm_unpacklo_epi64(b3, b7);
    r[7] = _mm_unpackhi_epi64(b3, b7);
}

// One-dimensional 8-point inverse transform of eight vectors at once.
static inline void idct8_1d(__m128i *d)
{
#define ADD _mm_add_epi16
#define SUB _mm_sub_epi16
#define SH(v, n) _mm_srai_epi16(v, n)
    __m128i e0 = ADD(d[0], d[4]);
    __m128i e1 = SUB(SUB(SUB(d[5], d[3]), d[7]), SH(d[7], 1));
    __m128i e2 = SUB(d[0], d[4]);
    __m128i e3 = SUB(SUB(ADD(d[1], d[7]), d[3]), SH(d[3], 1));
    __m128i e4 = SUB(SH(d[2], 1), d[6]);
    __m128i e5 = ADD(ADD(SUB(d[7], d[1]), d[5]), SH(d[5], 1));
    __m128i e6 = ADD(d[2], SH(d[6], 1));
    __m128i e7 = ADD(ADD(ADD(d[3], d[5]), d[1]), SH(d[1], 1));
    __m128i f0 = ADD(e0, e6), f1 = ADD(e1, SH(e7, 2)), f2 = ADD(e2, e4), f3 = ADD(e3, SH(e5, 2));
    __m128i f4 = SUB(e2, e4), f5 = SUB(SH(e3, 2), e5), f6 = SUB(e0, e6), f7 = SUB(e7, SH(e1, 2));
    d[0] = ADD(f0, f7);
    d[1] = ADD(f2, f5);
    d[2] = ADD(f4, f3);
    d[3] = ADD(f6, f1);
    d[4] = SUB(f6, f1);
    d[5] = SUB(f4, f3);
    d[6] = SUB(f2, f5);
    d[7] = SUB(f0, f7);
#undef ADD
#undef SUB
#undef SH
}

// The same one-dimensional transform of 8 values v[0], v[step], ... in 32 bits.
static void idct8_scalar(int32_t *v, int step)
{
    int d[8];
    for (int k = 0; k < 8; k++)
        d[k] = v[k * step];
    int e0 = d[0] + d[4], e1 = d[5] - d[3] - d[7] - (d[7] >> 1), e2 = d[0] - d[4], e3 = d[1] + d[7] - d[3] - (d[3] >> 1);
    int e4 = (d[2] >> 1) - d[6], e5 = d[7] - d[1] + d[5] + (d[5] >> 1), e6 = d[2] + (d[6] >> 1);
    int e7 = d[3] + d[5] + d[1] + (d[1] >> 1);
    int f0 = e0 + e6, f1 = e1 + (e7 >> 2), f2 = e2 + e4, f3 = e3 + (e5 >> 2);
    int f4 = e2 - e4, f5 = (e3 >> 2) - e5, f6 = e0 - e6, f7 = e7 - (e1 >> 2);
    v[0] = f0 + f7;
    v[step] = f2 + f5;
    v[2 * step] = f4 + f3;
    v[3 * step] = f6 + f1;
    v[4 * step] = f6 - f1;
    v[5 * step] = f4 - f3;
    v[6 * step] = f2 - f5;
    v[7 * step] = f0 - f7;
}

// 8x8 inverse transform (8.5.13.2): rows, then columns. 8-bit pictures in 16
// bits (the standard keeps every intermediate value within 16 bits then);
// the rounding term 32 goes into the DC coefficient, which reaches every
// output once. Deeper ones in 32 bits.
void h264_add_8x8(const H264Sw *d, int c, int32_t *coeff, uint8_t *dst, int stride)
{
    coeff[0] += 32;
    if (d->hbd) {
        for (int i = 0; i < 8; i++)
            idct8_scalar(coeff + i * 8, 1);
        for (int j = 0; j < 8; j++)
            idct8_scalar(coeff + j, 8);
        uint16_t *p = (uint16_t *)dst;
        int max = (1 << d->bd[c ? 1 : 0]) - 1;
        for (int i = 0; i < 8; i++)
            for (int j = 0; j < 8; j++)
                p[i * stride + j] = (uint16_t)clip_hbd(p[i * stride + j] + (coeff[i * 8 + j] >> 6), max);
        memset(coeff, 0, 64 * sizeof(int32_t));
        return;
    }
    __m128i r[8];
    for (int i = 0; i < 8; i++)
        r[i] = _mm_packs_epi32(_mm_loadu_si128((const __m128i *)(coeff + i * 8)),
                               _mm_loadu_si128((const __m128i *)(coeff + i * 8 + 4)));
    transpose8x8_16(r); // r[k] holds coefficient k of every row
    idct8_1d(r);
    transpose8x8_16(r); // r[i] is row i
    idct8_1d(r);
    __m128i zero = _mm_setzero_si128();
    for (int i = 0; i < 8; i++) {
        __m128i p = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(dst + i * stride)), zero);
        p = _mm_add_epi16(p, _mm_srai_epi16(r[i], 6));
        _mm_storel_epi64((__m128i *)(dst + i * stride), _mm_packus_epi16(p, p));
        _mm_storeu_si128((__m128i *)(coeff + i * 8), zero);
        _mm_storeu_si128((__m128i *)(coeff + i * 8 + 4), zero);
    }
}
