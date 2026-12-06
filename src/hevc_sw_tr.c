// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_tr.c - scaling (8.6.2-8.6.3), inverse transforms (8.6.4) and
// reconstruction of residual blocks.
#include "hevc_sw_int.h"
#include <emmintrin.h> // SSE2: compiler intrinsics, no library behind them

// transMatrix (8-? in 8.6.4.2): row k is the basis function of frequency k.
// Smaller transforms use rows k * (32 / N) and the first N columns.
static int8_t dct32[32][32];
static uint8_t inv_diag4[4][4], inv_diag8[8][8]; // (y, x) -> coded position
// For the SIMD butterflies: basis values of odd coefficient pairs (m, m+2),
// m = 4p + 1, packed as two int16 for _mm_madd_epi16. [log2 n - 3][p][i]
static int32_t odd_pairs[3][8][16];
static bool tables_ready;

static const int8_t dst4[4][4] = {
    { 29, 55, 74, 84 },
    { 74, 74, 0, -74 },
    { 84, -29, -74, 55 },
    { 55, -84, 74, -29 },
};

static void init_tables(void)
{
    if (tables_ready)
        return;
    // |64 * sqrt(2) * cos(m * pi / 64)| as rounded by the standard, m = 0..32.
    static const uint8_t mag[33] = { 64, 90, 90, 90, 89, 88, 87, 85, 83, 82, 80, 78, 75, 73, 70, 67, 64,
                                     61, 57, 54, 50, 46, 43, 38, 36, 31, 25, 22, 18, 13, 9,  4,  0 };
    for (int k = 0; k < 32; k++) {
        for (int n = 0; n < 32; n++) {
            if (k == 0) {
                dct32[k][n] = 64;
                continue;
            }
            int m = (k * (2 * n + 1)) % 128, sign = 1;
            if (m > 64)
                m = 128 - m;
            if (m > 32) {
                m = 64 - m;
                sign = -1;
            }
            dct32[k][n] = (int8_t)(sign * mag[m]);
        }
    }
    for (int i = 0; i < 16; i++)
        inv_diag4[sw_scan_order[2][0][i][1]][sw_scan_order[2][0][i][0]] = (uint8_t)i;
    for (int i = 0; i < 64; i++)
        inv_diag8[sw_scan_order[3][0][i][1]][sw_scan_order[3][0][i][0]] = (uint8_t)i;
    for (int lg = 3; lg <= 5; lg++) {
        int n = 1 << lg, step = 32 >> lg;
        for (int p = 0; p < n / 4; p++)
            for (int i = 0; i < n / 2; i++) {
                int m = 4 * p + 1;
                odd_pairs[lg - 3][p][i] = (int32_t)((uint16_t)dct32[m * step][i] | ((uint32_t)(uint16_t)dct32[(m + 2) * step][i] << 16));
            }
    }
    tables_ready = true;
}

// ---------------------------------------------------------------------------
// SSE2 inverse DCT: the same even/odd butterfly as idct_1d below, on four
// vectors at once (one per 32-bit lane). rows[m * step] points at coefficient
// m of the four vectors (four consecutive int16). Coefficients above `last`
// must read as zero. out[i] receives output sample i of each vector.

static inline __m128i load4(const int16_t *p)
{
    return _mm_loadl_epi64((const __m128i *)p);
}

static inline __m128i pair_const(int16_t a, int16_t b)
{
    return _mm_set1_epi32((int32_t)((uint16_t)a | ((uint32_t)(uint16_t)b << 16)));
}

static void butterfly4v(const int16_t *const *rows, int step, int lg, int last, __m128i *out)
{
    if (lg == 2) {
        __m128i p02 = _mm_unpacklo_epi16(load4(rows[0]), load4(rows[2 * step]));
        __m128i p13 = _mm_unpacklo_epi16(load4(rows[step]), load4(rows[3 * step]));
        __m128i e0 = _mm_madd_epi16(p02, pair_const(64, 64)), e1 = _mm_madd_epi16(p02, pair_const(64, -64));
        __m128i o0 = _mm_madd_epi16(p13, pair_const(83, 36)), o1 = _mm_madd_epi16(p13, pair_const(36, -83));
        out[0] = _mm_add_epi32(e0, o0);
        out[1] = _mm_add_epi32(e1, o1);
        out[2] = _mm_sub_epi32(e1, o1);
        out[3] = _mm_sub_epi32(e0, o0);
        return;
    }
    int n = 1 << lg, half = n / 2;
    __m128i e[16], pairs[8];
    butterfly4v(rows, 2 * step, lg - 1, last / 2, e);
    int np = 0;
    for (int m = 1; m <= last && m < n; m += 4)
        pairs[np++] = _mm_unpacklo_epi16(load4(rows[m * step]), load4(rows[(m + 2) * step]));
    const int32_t (*tab)[16] = odd_pairs[lg - 3];
    for (int i = 0; i < half; i++) {
        __m128i o = _mm_setzero_si128();
        for (int p = 0; p < np; p++)
            o = _mm_add_epi32(o, _mm_madd_epi16(pairs[p], _mm_set1_epi32(tab[p][i])));
        out[i] = _mm_add_epi32(e[i], o);
        out[n - 1 - i] = _mm_sub_epi32(e[i], o);
    }
}

static inline void transpose4(__m128i *a, __m128i *b, __m128i *c, __m128i *d)
{
    __m128i t0 = _mm_unpacklo_epi32(*a, *b), t1 = _mm_unpacklo_epi32(*c, *d);
    __m128i t2 = _mm_unpackhi_epi32(*a, *b), t3 = _mm_unpackhi_epi32(*c, *d);
    *a = _mm_unpacklo_epi64(t0, t1);
    *b = _mm_unpackhi_epi64(t0, t1);
    *c = _mm_unpacklo_epi64(t2, t3);
    *d = _mm_unpackhi_epi64(t2, t3);
}

// Stage 1 of the inverse DCT (8.6.4.2): columns (vertical 1-D transforms),
// four at a time, rounded and clipped to 16 bits into tmp, transposed
// (tmp[x * n + y]).
static void idct_cols_sse2(const int16_t *coeff, int16_t *tmp, int lg, int max_x, int max_y)
{
    int n = 1 << lg;
    const int16_t *rows[32];
    __m128i out[32];
    int cols = ((max_x >> 2) + 1) * 4;
    for (int x = 0; x < cols; x += 4) {
        for (int m = 0; m < n; m++)
            rows[m] = coeff + m * n + x;
        butterfly4v(rows, 1, lg, max_y, out);
        for (int i = 0; i < n; i += 4) {
            transpose4(&out[i], &out[i + 1], &out[i + 2], &out[i + 3]); // now out[i + c] = column x + c
            for (int c = 0; c < 4; c++) {
                __m128i v = _mm_srai_epi32(_mm_add_epi32(out[i + c], _mm_set1_epi32(64)), 7);
                _mm_storel_epi64((__m128i *)(tmp + (x + c) * n + i), _mm_packs_epi32(v, v)); // clip to int16
            }
        }
    }
    if (cols < n)
        memset(tmp + cols * n, 0, (size_t)(n - cols) * n * sizeof(int16_t));
}

// Inverse DCT of an n x n block of an 8-bit picture added to the prediction at px.
static void idct_add_sse2(const int16_t *coeff, uint8_t *px, int stride, int lg, int max_x, int max_y)
{
    int n = 1 << lg;
    int16_t tmp[32 * 32];
    const int16_t *rows[32];
    __m128i out[32];
    idct_cols_sse2(coeff, tmp, lg, max_x, max_y);

    // Stage 2: rows, four at a time, then round (bdShift 12) and add to the picture.
    __m128i zero = _mm_setzero_si128(), round = _mm_set1_epi32(2048);
    for (int y = 0; y < n; y += 4) {
        for (int k = 0; k < n; k++)
            rows[k] = tmp + k * n + y;
        butterfly4v(rows, 1, lg, max_x, out);
        for (int i = 0; i < n; i += 4) {
            transpose4(&out[i], &out[i + 1], &out[i + 2], &out[i + 3]); // now out[i + r] = row y + r
            for (int r = 0; r < 4; r++) {
                __m128i res = _mm_srai_epi32(_mm_add_epi32(out[i + r], round), 12);
                uint8_t *p = px + (size_t)(y + r) * stride + i;
                int32_t word;
                memcpy(&word, p, 4);
                __m128i pix = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(word), zero), zero);
                __m128i sum = _mm_packs_epi32(_mm_add_epi32(pix, res), zero);
                word = _mm_cvtsi128_si32(_mm_packus_epi16(sum, zero));
                memcpy(p, &word, 4);
            }
        }
    }
}

// Inverse DCT of an n x n block into res (row-major), rounded by bdShift = shift.
static void idct_res_sse2(const int16_t *coeff, int32_t *res, int lg, int max_x, int max_y, int shift)
{
    int n = 1 << lg;
    int16_t tmp[32 * 32];
    const int16_t *rows[32];
    __m128i out[32];
    idct_cols_sse2(coeff, tmp, lg, max_x, max_y);
    __m128i round = _mm_set1_epi32(1 << (shift - 1));
    __m128i sh = _mm_cvtsi32_si128(shift);
    for (int y = 0; y < n; y += 4) {
        for (int k = 0; k < n; k++)
            rows[k] = tmp + k * n + y;
        butterfly4v(rows, 1, lg, max_x, out);
        for (int i = 0; i < n; i += 4) {
            transpose4(&out[i], &out[i + 1], &out[i + 2], &out[i + 3]);
            for (int r = 0; r < 4; r++)
                _mm_storeu_si128((__m128i *)(res + (y + r) * n + i), _mm_sra_epi32(_mm_add_epi32(out[i + r], round), sh));
        }
    }
}

// ScalingFactor (7.4.5) from lists stored in coded order. 32x32 chroma
// (4:4:4) takes the 16x16 list of its matrixId, upsampled.
static int scaling_factor(const HevcScalingList *sl, int size_id, int matrix, int x, int y)
{
    if (size_id == 3 && matrix % 3) {
        if (x == 0 && y == 0)
            return sl->dc[2][matrix];
        return sl->coef[2][matrix][inv_diag8[y >> 2][x >> 2]];
    }
    if (size_id == 0)
        return sl->coef[0][matrix][inv_diag4[y][x]];
    if (size_id == 1)
        return sl->coef[1][matrix][inv_diag8[y][x]];
    if (x == 0 && y == 0)
        return sl->dc[size_id][matrix];
    int r = size_id == 2 ? 1 : 2; // 16x16 and 32x32 upsample the 8x8 list
    return sl->coef[size_id][matrix][inv_diag8[y >> r][x >> r]];
}

static int16_t clip16(int v)
{
    return (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

// One-dimensional inverse DCT of n coefficients (in[0..last] may be non-zero).
// Even/odd decomposition ("partial butterfly"): the basis functions are
// symmetric, so out[i] = E[i] + O[i] and out[n-1-i] = E[i] - O[i], where E is
// the n/2-point transform of the even coefficients. Same integer sums as the
// direct matrix product, in a different order, so the result is identical.
static void idct_1d(const int32_t *in, int n, int last, int32_t *out)
{
    if (n == 4) {
        int32_t o0 = 83 * in[1] + 36 * in[3], o1 = 36 * in[1] - 83 * in[3];
        int32_t e0 = 64 * in[0] + 64 * in[2], e1 = 64 * in[0] - 64 * in[2];
        out[0] = e0 + o0;
        out[1] = e1 + o1;
        out[2] = e1 - o1;
        out[3] = e0 - o0;
        return;
    }
    int half = n / 2, step = 32 / n;
    int32_t even[16], e[16];
    for (int k = 0; k < half; k++)
        even[k] = in[2 * k];
    idct_1d(even, half, last / 2, e);
    for (int i = 0; i < half; i++) {
        int32_t o = 0;
        for (int j = 1; j <= last; j += 2)
            o += dct32[j * step][i] * in[j];
        out[i] = e[i] + o;
        out[n - 1 - i] = e[i] - o;
    }
}

static void idst_1d(const int32_t *in, int32_t *out)
{
    for (int i = 0; i < 4; i++)
        out[i] = dst4[0][i] * in[0] + dst4[1][i] * in[1] + dst4[2][i] * in[2] + dst4[3][i] * in[3];
}

// Two-stage inverse transform (8.6.4.2): columns, clip, then rows, whose
// output is rounded by bdShift = 20 - BitDepth (`shift`).
static void inverse_transform(const int16_t *coeff, int32_t *res, int log2, bool dst, int max_x, int max_y, int shift)
{
    int n = 1 << log2;
    int32_t col[32], out[32];
    int16_t tmp[32 * 32];
    for (int x = 0; x < n; x++) {
        if (x > max_x) { // zero column
            for (int i = 0; i < n; i++)
                tmp[i * n + x] = 0;
            continue;
        }
        for (int j = 0; j < n; j++)
            col[j] = j <= max_y ? coeff[j * n + x] : 0;
        if (dst)
            idst_1d(col, out);
        else
            idct_1d(col, n, max_y, out);
        for (int i = 0; i < n; i++)
            tmp[i * n + x] = clip16((out[i] + 64) >> 7);
    }
    for (int y = 0; y < n; y++) {
        for (int j = 0; j < n; j++)
            col[j] = tmp[y * n + j];
        if (dst)
            idst_1d(col, out);
        else
            idct_1d(col, n, max_x, out);
        for (int i = 0; i < n; i++)
            res[y * n + i] = (out[i] + (1 << (shift - 1))) >> shift;
    }
}

// Inverse transform with extended_precision_processing_flag (8.6.4.2): 64-bit
// sums, the intermediate clipped to log2TransformRange bits. A direct matrix
// product: only the range extensions' highest-precision streams come here.
static void inverse_transform_ext(const int32_t *coef, int32_t *res, int log2, bool dst, int bd_shift, int range)
{
    int n = 1 << log2, step = 32 >> log2;
    int64_t lo = -((int64_t)1 << range), hi = ((int64_t)1 << range) - 1;
    int64_t local[32 * 32];
    for (int x = 0; x < n; x++)
        for (int i = 0; i < n; i++) {
            int64_t s = 0;
            for (int k = 0; k < n; k++)
                s += (int64_t)(dst ? dst4[k][i] : dct32[k * step][i]) * coef[k * n + x];
            s = (s + 64) >> 7;
            local[i * n + x] = s < lo ? lo : s > hi ? hi : s;
        }
    for (int y = 0; y < n; y++)
        for (int i = 0; i < n; i++) {
            int64_t s = 0;
            for (int k = 0; k < n; k++)
                s += (int64_t)(dst ? dst4[k][i] : dct32[k * step][i]) * local[y * n + k];
            res[y * n + i] = (int32_t)((s + ((int64_t)1 << (bd_shift - 1))) >> bd_shift);
        }
}

// Add a residual to the prediction, clipped to the bit depth.
static void add_to_picture(HevcSw *d, int c_idx, uint8_t *px, int stride, int n, const int32_t *res)
{
    if (d->hbd) {
        int max = (1 << d->bd[c_idx ? 1 : 0]) - 1;
        for (int y = 0; y < n; y++) {
            uint16_t *p = (uint16_t *)px + y * stride;
            for (int x = 0; x < n; x++)
                p[x] = clip_hbd(p[x] + res[y * n + x], max);
        }
    } else {
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                px[y * stride + x] = clip_pixel(px[y * stride + x] + res[y * n + x]);
    }
}

// Cross-component prediction (8.6.6): the chroma residual plus the luma one, scaled.
static void add_ccp(const HevcSw *d, int32_t *res, int n, int res_scale)
{
    int bdy = d->bd[0], bdc = d->bd[1];
    for (int i = 0; i < n * n; i++)
        res[i] += (int32_t)((res_scale * (((int64_t)d->res_y[i] * (1 << bdc)) >> bdy)) >> 3);
}

void sw_add_ccp(HevcSw *d, int c_idx, int x0, int y0, int log2, int res_scale)
{
    int n = 1 << log2;
    int32_t res[32 * 32];
    memset(res, 0, (size_t)n * n * sizeof(int32_t));
    add_ccp(d, res, n, res_scale);
    HevcSwFrame *f = d->cur;
    add_to_picture(d, c_idx, sw_px(f, c_idx, x0, y0), f->stride[c_idx], n, res);
}

void sw_add_residual(HevcSw *d, int c_idx, int x0, int y0, int log2, const TbInfo *tb)
{
    static const int level_scale[6] = { 40, 45, 51, 57, 64, 72 };
    init_tables();
    int n = 1 << log2, nn = n * n;
    const int32_t *lv = d->level;
    int16_t *c = d->coeff;
    int32_t res[32 * 32];
    HevcSwFrame *f = d->cur;
    int stride = f->stride[c_idx];
    uint8_t *px = sw_px(f, c_idx, x0, y0);
    bool ext = d->sps->extended_precision, dst = tb->dst, ts = tb->ts;
    int bd = d->bd[c_idx ? 1 : 0], range = d->log2_range[c_idx ? 1 : 0];
    int shift = RT_MAX(20 - bd, ext ? 11 : 0), round = 1 << (shift - 1); // bdShift of 8.6.2
    int max_x = tb->max_x, max_y = tb->max_y, qp = tb->qp;
    bool post = tb->rdpcm || tb->rotate || tb->keep || tb->res_scale; // the residual itself is needed
    bool have_res = true;

    if (d->cu_bypass) {
        for (int i = 0; i < nn; i++)
            res[i] = lv[tb->rotate ? nn - 1 - i : i];
    } else {
        // Scaling (8.6.3), only where residual_coding() put a coefficient; flat
        // for transform-skipped blocks above 4x4.
        const HevcScalingList *sl = NULL;
        if (d->sps->scaling_list_enabled && !(ts && n > 4))
            sl = d->pps->scaling_list_present ? &d->pps->scaling : &d->sps->scaling;
        int size_id = log2 - 2, matrix = (tb->intra ? 0 : 3) + c_idx;
        int bd_shift = bd + log2 + 10 - range;
        int64_t scale = (int64_t)level_scale[qp % 6] << (qp / 6), add = (int64_t)1 << (bd_shift - 1);
        int64_t cmin = -((int64_t)1 << range), cmax = ((int64_t)1 << range) - 1;
        if (ext) { // coefficients of up to log2TransformRange + 1 bits: all in 32/64-bit arithmetic
            int32_t sc[32 * 32];
            memset(sc, 0, (size_t)nn * sizeof(int32_t));
            for (int k = 0; k < d->nz_count; k++) {
                int pos = d->nz_pos[k];
                int m = sl ? scaling_factor(sl, size_id, matrix, pos & (n - 1), pos >> log2) : 16;
                int64_t s = ((int64_t)lv[pos] * m * scale + add) >> bd_shift;
                sc[pos] = (int32_t)(s < cmin ? cmin : s > cmax ? cmax : s);
            }
            if (ts) {
                int ts_shift = 5 + log2;
                for (int i = 0; i < nn; i++)
                    res[i] = (int32_t)(((int64_t)sc[tb->rotate ? nn - 1 - i : i] * ((int64_t)1 << ts_shift) + round) >> shift);
            } else {
                inverse_transform_ext(sc, res, log2, dst, shift, range);
            }
            goto residual;
        }
        for (int k = 0; k < d->nz_count; k++) {
            int pos = d->nz_pos[k];
            int m = sl ? scaling_factor(sl, size_id, matrix, pos & (n - 1), pos >> log2) : 16;
            int64_t s = ((int64_t)lv[pos] * m * scale + add) >> bd_shift;
            c[pos] = (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
        }
        if (ts) { // tsShift = 5 + Log2(nTbS)
            int ts_shift = 5 + log2;
            for (int i = 0; i < nn; i++)
                res[i] = ((int32_t)c[tb->rotate ? nn - 1 - i : i] * (1 << ts_shift) + round) >> shift;
        } else if (!dst && max_x == 0 && max_y == 0 && !post) { // DC only: one value for the whole block
            int32_t g = clip16((64 * c[0] + 64) >> 7);
            int32_t r = (64 * g + round) >> shift;
            if (d->hbd) {
                int max = (1 << bd) - 1;
                for (int y = 0; y < n; y++) {
                    uint16_t *p = (uint16_t *)px + y * stride;
                    for (int x = 0; x < n; x++)
                        p[x] = clip_hbd(p[x] + r, max);
                }
            } else {
                for (int y = 0; y < n; y++)
                    for (int x = 0; x < n; x++)
                        px[y * stride + x] = clip_pixel(px[y * stride + x] + r);
            }
            have_res = false;
        } else if (dst) {
            inverse_transform(c, res, log2, dst, max_x, max_y, shift);
        } else if (d->hbd || post) {
            idct_res_sse2(c, res, log2, max_x, max_y, shift);
        } else {
            idct_add_sse2(c, px, stride, log2, max_x, max_y);
            have_res = false;
        }
    }

residual:
    if (have_res) {
        if (tb->rdpcm == 1) { // horizontal: each sample adds the one to its left (8.6.8)
            for (int y = 0; y < n; y++)
                for (int x = 1; x < n; x++)
                    res[y * n + x] += res[y * n + x - 1];
        } else if (tb->rdpcm == 2) { // vertical
            for (int y = 1; y < n; y++)
                for (int x = 0; x < n; x++)
                    res[y * n + x] += res[(y - 1) * n + x];
        }
        if (tb->keep)
            memcpy(d->res_y, res, (size_t)nn * sizeof(int32_t));
        if (tb->res_scale)
            add_ccp(d, res, n, tb->res_scale);
        add_to_picture(d, c_idx, px, stride, n, res);
    }
    for (int k = 0; k < d->nz_count; k++) { // leave the coefficient buffers all-zero
        d->level[d->nz_pos[k]] = 0;
        c[d->nz_pos[k]] = 0;
    }
    d->nz_count = 0;
}
