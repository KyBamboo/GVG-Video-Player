// SPDX-License-Identifier: BSD-2-Clause
// x86_lr.c - GVG Player: loop restoration (dav1d 1.5.4
// src/looprestoration_tmpl.c, BSD 2-Clause, notice below) at every bit depth:
// the Wiener filter in SSE4.1 and AVX2, and the self-guided filters (5x5, 3x3
// and both, sgr_*_c) in AVX2, described where they begin below.
//
// Wiener (wiener_c): the driver is the C's, row for row and with the
// same window of row pointers; its three row functions work eight pixels at
// a time (sixteen in AVX2) with the C's arithmetic: the taps on pairs of samples (pmaddwd)
// summed in 32 bits, the C's rounding, offsets and clips. The horizontal pass
// first pads its row (to the left from the left column, the picture or its
// first pixel, to the right from beyond the unit or its last pixel) exactly as
// wiener_filter_h's edge cases read it, so one loop covers them all; at 8 bits
// the C's separate src[x] * 128 is folded into the centre tap. A new
// horizontal row is stored into the window after the vertical pass has read
// the same columns of the row it replaces, as the C's comment allows.
/*
 * Copyright © 2018, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include "config.h"

#include <immintrin.h>
#include <string.h>

#include "bitdepth.h"
#include "cpu.h"
#include "intops.h"
#include "looprestoration.h"

#define SSE41 __attribute__((target("sse4.1")))
#define INLINE static inline __attribute__((always_inline))
#define AVX2 __attribute__((target("avx2")))
#define REST_UNIT_STRIDE (390)
#define PAD_W (3 + 384 + 32) // a padded row: 3 before, the unit, its reads beyond

// What a row filter needs: its taps as pairs, the bit depth's rounding
typedef struct Wiener {
    __m128i h[4], v[4];         // taps (0,1) (2,3) (4,5) (6,0) as 16-bit pairs
    __m128i h_add, v_add;       // the horizontal and vertical passes' constants, rounding included
    __m128i h_shift, v_shift;
    __m128i h_max, pmax;        // clip_limit - 1, bitdepth_max
    int hbd;
} Wiener;

static void pair_taps(const int16_t *const f, const int centre_add, __m128i t[4]) {
    int16_t g[8];
    for (int i = 0; i < 7; i++)
        g[i] = f[i];
    g[3] = (int16_t)(g[3] + centre_add);
    g[7] = 0;
    for (int k = 0; k < 4; k++)
        t[k] = _mm_set1_epi32((int)((uint16_t)g[2 * k] | (uint32_t)(uint16_t)g[2 * k + 1] << 16));
}

static void wiener_setup(Wiener *const k, const int16_t (*const filter)[8], const int hbd, const int bitdepth_max) {
    const int bitdepth = hbd ? 32 - __builtin_clz((unsigned)bitdepth_max) : 8;
    const int round_bits_h = 3 + (bitdepth == 12) * 2, round_bits_v = 11 - (bitdepth == 12) * 2;
    pair_taps(filter[0], hbd ? 0 : 128, k->h);
    pair_taps(filter[1], 0, k->v);
    k->h_add = _mm_set1_epi32((1 << (bitdepth + 6)) + (1 << (round_bits_h - 1)));
    k->v_add = _mm_set1_epi32((1 << (round_bits_v - 1)) - (1 << (bitdepth + (round_bits_v - 1))));
    k->h_shift = _mm_cvtsi32_si128(round_bits_h);
    k->v_shift = _mm_cvtsi32_si128(round_bits_v);
    k->h_max = _mm_set1_epi32((1 << (bitdepth + 1 + 7 - round_bits_h)) - 1);
    k->pmax = _mm_set1_epi16((short)(hbd ? bitdepth_max : 255));
    k->hbd = hbd;
}

INLINE int px_at(const void *const row, const int x, const int hbd) {
    return hbd ? ((const uint16_t *)row)[x] : ((const uint8_t *)row)[x];
}

// The row as wiener_filter_h reads it, P[-3 .. w + 3), then filler to w + 24 (the furthest reads are w + 9 in
// SSE4.1, w + 17 in AVX2)
SSE41 static void pad_row(uint16_t *const P, const void *const left, const void *const src, const int w,
                          const enum LrEdgeFlags edges, const int hbd)
{
    for (int j = -3; j < 0; j++)
        P[j] = (uint16_t)(!(edges & LR_HAVE_LEFT) ? px_at(src, 0, hbd) : left ? px_at(left, 4 + j, hbd)
                                                                            : px_at(src, j, hbd));
    int x = 0;
    if (hbd) {
        memcpy(P, src, (size_t)w * 2);
        x = w;
    } else {
        for (; x + 8 <= w; x += 8)
            _mm_storeu_si128((__m128i *)(P + x),
                             _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i *)((const uint8_t *)src + x))));
        for (; x < w; x++)
            P[x] = ((const uint8_t *)src)[x];
    }
    for (int j = w; j < w + 3; j++)
        P[j] = (uint16_t)((edges & LR_HAVE_RIGHT) ? px_at(src, j, hbd) : px_at(src, w - 1, hbd));
    for (int j = w + 3; j < w + 24; j++)
        P[j] = P[w + 2];
}

// Eight outputs of the horizontal pass from P[x - 3 ..], clipped to [0, clip_limit)
SSE41 INLINE __m128i h8(const uint16_t *const P, const int x, const Wiener *const k) {
    __m128i lo = k->h_add, hi = k->h_add;
    for (int j = 0; j < 4; j++) {
        const __m128i a = _mm_loadu_si128((const __m128i *)(P + x - 3 + 2 * j));
        const __m128i b = j < 3 ? _mm_loadu_si128((const __m128i *)(P + x - 2 + 2 * j)) : _mm_setzero_si128();
        lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(a, b), k->h[j]));
        hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(a, b), k->h[j]));
    }
    lo = _mm_min_epi32(_mm_max_epi32(_mm_sra_epi32(lo, k->h_shift), _mm_setzero_si128()), k->h_max);
    hi = _mm_min_epi32(_mm_max_epi32(_mm_sra_epi32(hi, k->h_shift), _mm_setzero_si128()), k->h_max);
    return _mm_packus_epi32(lo, hi);
}

// Eight output pixels of the vertical pass from the rows' columns x.. (r[6] the newest)
SSE41 INLINE __m128i v8(const __m128i r[7], const Wiener *const k) {
    __m128i lo = k->v_add, hi = k->v_add;
    for (int j = 0; j < 4; j++) {
        const __m128i a = r[2 * j], b = j < 3 ? r[2 * j + 1] : _mm_setzero_si128();
        lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(a, b), k->v[j]));
        hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(a, b), k->v[j]));
    }
    const __m128i v = _mm_packus_epi32(_mm_sra_epi32(lo, k->v_shift), _mm_sra_epi32(hi, k->v_shift));
    return _mm_min_epu16(v, k->pmax);
}

// n (<= 8) pixels of v into a row
INLINE void store_px(void *const p, const int x, const __m128i v, const int n, const int hbd) {
    if (hbd) {
        uint16_t *const d = (uint16_t *)p + x;
        if (n == 8) {
            _mm_storeu_si128((__m128i *)d, v);
        } else {
            uint16_t b[8];
            _mm_storeu_si128((__m128i *)b, v);
            memcpy(d, b, (size_t)n * 2);
        }
    } else {
        uint8_t *const d = (uint8_t *)p + x;
        const __m128i b8 = _mm_packus_epi16(v, v);
        if (n == 8) {
            _mm_storel_epi64((__m128i *)d, b8);
        } else {
            uint8_t b[16];
            _mm_storeu_si128((__m128i *)b, b8);
            memcpy(d, b, (size_t)n);
        }
    }
}

// wiener_filter_h
SSE41 static void filter_h(uint16_t *const dst, const void *const left, const void *const src, const int w,
                           const enum LrEdgeFlags edges, const Wiener *const k)
{
    uint16_t pad[PAD_W];
    uint16_t *const P = pad + 3;
    pad_row(P, left, src, w, edges, k->hbd);
    for (int x = 0; x < w; x += 8)
        _mm_storeu_si128((__m128i *)(dst + x), h8(P, x, k));
}

// wiener_filter_v: the 7th row is the 6th
SSE41 static void filter_v(void *const p, uint16_t **const ptrs, const int w, const Wiener *const k)
{
    for (int x = 0; x < w; x += 8) {
        __m128i r[7];
        for (int i = 0; i < 6; i++)
            r[i] = _mm_loadu_si128((const __m128i *)(ptrs[i] + x));
        r[6] = r[5];
        store_px(p, x, v8(r, k), w - x < 8 ? w - x : 8, k->hbd);
    }
    for (int i = 0; i < 5; i++)
        ptrs[i] = ptrs[i + 1];
}

// wiener_filter_hv
SSE41 static void filter_hv(void *const p, uint16_t **const ptrs, const void *const left, const void *const src,
                            const int w, const enum LrEdgeFlags edges, const Wiener *const k)
{
    uint16_t pad[PAD_W];
    uint16_t *const P = pad + 3;
    pad_row(P, left, src, w, edges, k->hbd);
    for (int x = 0; x < w; x += 8) {
        __m128i r[7];
        for (int i = 0; i < 6; i++)
            r[i] = _mm_loadu_si128((const __m128i *)(ptrs[i] + x));
        r[6] = h8(P, x, k);
        store_px(p, x, v8(r, k), w - x < 8 ? w - x : 8, k->hbd);
        _mm_storeu_si128((__m128i *)(ptrs[6] + x), r[6]); // after this column's reads of ptrs[0]
    }
    for (int i = 0; i < 6; i++)
        ptrs[i] = ptrs[i + 1];
    ptrs[6] = ptrs[0];
}

// The same three in AVX2, sixteen pixels at a time; each takes its constants into registers first (GCC would
// otherwise read them from k again after every store)
typedef struct WienerY {
    __m256i h[4], v[4], h_add, v_add, h_max, pmax;
    __m128i h_shift, v_shift;
} WienerY;

AVX2 INLINE void wiener_y(WienerY *const y, const Wiener *const k)
{
    for (int j = 0; j < 4; j++) {
        y->h[j] = _mm256_broadcastsi128_si256(k->h[j]);
        y->v[j] = _mm256_broadcastsi128_si256(k->v[j]);
    }
    y->h_add = _mm256_broadcastsi128_si256(k->h_add);
    y->v_add = _mm256_broadcastsi128_si256(k->v_add);
    y->h_max = _mm256_broadcastsi128_si256(k->h_max);
    y->pmax = _mm256_broadcastsi128_si256(k->pmax);
    y->h_shift = k->h_shift;
    y->v_shift = k->v_shift;
}

// Sixteen outputs of the horizontal pass from P[x - 3 ..]; unpacking and packing within each half keeps them in order
AVX2 INLINE __m256i h16(const uint16_t *const P, const int x, const WienerY *const k)
{
    __m256i lo = k->h_add, hi = k->h_add;
    for (int j = 0; j < 4; j++) {
        const __m256i a = _mm256_loadu_si256((const __m256i *)(P + x - 3 + 2 * j));
        const __m256i b = j < 3 ? _mm256_loadu_si256((const __m256i *)(P + x - 2 + 2 * j)) : _mm256_setzero_si256();
        lo = _mm256_add_epi32(lo, _mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), k->h[j]));
        hi = _mm256_add_epi32(hi, _mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), k->h[j]));
    }
    const __m256i z = _mm256_setzero_si256();
    lo = _mm256_min_epi32(_mm256_max_epi32(_mm256_sra_epi32(lo, k->h_shift), z), k->h_max);
    hi = _mm256_min_epi32(_mm256_max_epi32(_mm256_sra_epi32(hi, k->h_shift), z), k->h_max);
    return _mm256_packus_epi32(lo, hi);
}

AVX2 INLINE __m256i v16(const __m256i r[7], const WienerY *const k)
{
    __m256i lo = k->v_add, hi = k->v_add;
    for (int j = 0; j < 4; j++) {
        const __m256i a = r[2 * j], b = j < 3 ? r[2 * j + 1] : _mm256_setzero_si256();
        lo = _mm256_add_epi32(lo, _mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), k->v[j]));
        hi = _mm256_add_epi32(hi, _mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), k->v[j]));
    }
    const __m256i v = _mm256_packus_epi32(_mm256_sra_epi32(lo, k->v_shift), _mm256_sra_epi32(hi, k->v_shift));
    return _mm256_min_epu16(v, k->pmax);
}

// n (<= 16) pixels of v into a row
AVX2 INLINE void store16(void *const p, const int x, const __m256i v, const int n, const int hbd)
{
    if (hbd) {
        uint16_t *const d = (uint16_t *)p + x;
        if (n == 16) {
            _mm256_storeu_si256((__m256i *)d, v);
        } else {
            uint16_t b[16];
            _mm256_storeu_si256((__m256i *)b, v);
            memcpy(d, b, (size_t)n * 2);
        }
    } else {
        uint8_t *const d = (uint8_t *)p + x;
        const __m128i b8 = _mm_packus_epi16(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
        if (n == 16) {
            _mm_storeu_si128((__m128i *)d, b8);
        } else {
            uint8_t b[16];
            _mm_storeu_si128((__m128i *)b, b8);
            memcpy(d, b, (size_t)n);
        }
    }
}

AVX2 static void filter_h_avx2(uint16_t *const dst, const void *const left, const void *const src, const int w,
                               const enum LrEdgeFlags edges, const Wiener *const k)
{
    WienerY y;
    wiener_y(&y, k);
    uint16_t pad[PAD_W];
    uint16_t *const P = pad + 3;
    pad_row(P, left, src, w, edges, k->hbd);
    for (int x = 0; x < w; x += 16)
        _mm256_storeu_si256((__m256i *)(dst + x), h16(P, x, &y));
}

AVX2 static void filter_v_avx2(void *const p, uint16_t **const ptrs, const int w, const Wiener *const k)
{
    WienerY y;
    wiener_y(&y, k);
    const int hbd = k->hbd;
    uint16_t *const r0 = ptrs[0], *const r1 = ptrs[1], *const r2 = ptrs[2], *const r3 = ptrs[3], *const r4 = ptrs[4],
                   *const r5 = ptrs[5];
    for (int x = 0; x < w; x += 16) {
        __m256i r[7];
        r[0] = _mm256_loadu_si256((const __m256i *)(r0 + x));
        r[1] = _mm256_loadu_si256((const __m256i *)(r1 + x));
        r[2] = _mm256_loadu_si256((const __m256i *)(r2 + x));
        r[3] = _mm256_loadu_si256((const __m256i *)(r3 + x));
        r[4] = _mm256_loadu_si256((const __m256i *)(r4 + x));
        r[5] = _mm256_loadu_si256((const __m256i *)(r5 + x));
        r[6] = r[5];
        store16(p, x, v16(r, &y), w - x < 16 ? w - x : 16, hbd);
    }
    for (int i = 0; i < 5; i++)
        ptrs[i] = ptrs[i + 1];
}

AVX2 static void filter_hv_avx2(void *const p, uint16_t **const ptrs, const void *const left, const void *const src,
                                const int w, const enum LrEdgeFlags edges, const Wiener *const k)
{
    WienerY y;
    wiener_y(&y, k);
    const int hbd = k->hbd;
    uint16_t pad[PAD_W];
    uint16_t *const P = pad + 3;
    pad_row(P, left, src, w, edges, hbd);
    uint16_t *const r0 = ptrs[0], *const r1 = ptrs[1], *const r2 = ptrs[2], *const r3 = ptrs[3], *const r4 = ptrs[4],
                   *const r5 = ptrs[5], *const r6 = ptrs[6];
    for (int x = 0; x < w; x += 16) {
        __m256i r[7];
        r[0] = _mm256_loadu_si256((const __m256i *)(r0 + x));
        r[1] = _mm256_loadu_si256((const __m256i *)(r1 + x));
        r[2] = _mm256_loadu_si256((const __m256i *)(r2 + x));
        r[3] = _mm256_loadu_si256((const __m256i *)(r3 + x));
        r[4] = _mm256_loadu_si256((const __m256i *)(r4 + x));
        r[5] = _mm256_loadu_si256((const __m256i *)(r5 + x));
        r[6] = h16(P, x, &y);
        store16(p, x, v16(r, &y), w - x < 16 ? w - x : 16, hbd);
        _mm256_storeu_si256((__m256i *)(r6 + x), r[6]); // after this column's reads of ptrs[0]
    }
    for (int i = 0; i < 6; i++)
        ptrs[i] = ptrs[i + 1];
    ptrs[6] = ptrs[0];
}

// wiener_c, with byte pointers and strides (ps: bytes per pixel), with the SSE4.1 or the AVX2 row functions
SSE41 INLINE void wiener(char *p, const ptrdiff_t stride, const char *left, const char *lpf, const int w, int h,
                         const LooprestorationParams *const params, const enum LrEdgeFlags edges, const int hbd,
                         const int bitdepth_max, const int avx2)
{
#define filter_h(...) (avx2 ? filter_h_avx2(__VA_ARGS__) : filter_h(__VA_ARGS__))
#define filter_v(...) (avx2 ? filter_v_avx2(__VA_ARGS__) : filter_v(__VA_ARGS__))
#define filter_hv(...) (avx2 ? filter_hv_avx2(__VA_ARGS__) : filter_hv(__VA_ARGS__))
    const ptrdiff_t lstep = hbd ? 8 : 4; // a row of left[][4]
    Wiener k;
    wiener_setup(&k, params->filter, hbd, bitdepth_max);
    // Values stored between horizontal and vertical filtering don't
    // fit in a uint8_t.
    uint16_t hor[6 * REST_UNIT_STRIDE + 8];
    uint16_t *ptrs[7], *rows[6];
    for (int i = 0; i < 6; i++)
        rows[i] = &hor[i * REST_UNIT_STRIDE];
    const char *lpf_bottom = lpf + 6 * stride;

    const char *src = p;
    if (edges & LR_HAVE_TOP) {
        ptrs[0] = rows[0];
        ptrs[1] = rows[0];
        ptrs[2] = rows[1];
        ptrs[3] = rows[2];
        ptrs[4] = rows[2];
        ptrs[5] = rows[2];

        filter_h(rows[0], NULL, lpf, w, edges, &k);
        lpf += stride;
        filter_h(rows[1], NULL, lpf, w, edges, &k);

        filter_h(rows[2], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v1;

        ptrs[4] = ptrs[5] = rows[3];
        filter_h(rows[3], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v2;

        ptrs[5] = rows[4];
        filter_h(rows[4], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v3;
    } else {
        ptrs[0] = rows[0];
        ptrs[1] = rows[0];
        ptrs[2] = rows[0];
        ptrs[3] = rows[0];
        ptrs[4] = rows[0];
        ptrs[5] = rows[0];

        filter_h(rows[0], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v1;

        ptrs[4] = ptrs[5] = rows[1];
        filter_h(rows[1], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v2;

        ptrs[5] = rows[2];
        filter_h(rows[2], left, src, w, edges, &k);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto v3;

        ptrs[6] = rows[3];
        filter_hv(p, ptrs, left, src, w, edges, &k);
        left += lstep;
        src += stride;
        p += stride;

        if (--h <= 0)
            goto v3;

        ptrs[6] = rows[4];
        filter_hv(p, ptrs, left, src, w, edges, &k);
        left += lstep;
        src += stride;
        p += stride;

        if (--h <= 0)
            goto v3;
    }

    ptrs[6] = ptrs[5] + REST_UNIT_STRIDE;
    do {
        filter_hv(p, ptrs, left, src, w, edges, &k);
        left += lstep;
        src += stride;
        p += stride;
    } while (--h > 0);

    if (!(edges & LR_HAVE_BOTTOM))
        goto v3;

    filter_hv(p, ptrs, NULL, lpf_bottom, w, edges, &k);
    lpf_bottom += stride;
    p += stride;

    filter_hv(p, ptrs, NULL, lpf_bottom, w, edges, &k);
    p += stride;
v1:
    filter_v(p, ptrs, w, &k);

    return;

v3:
    filter_v(p, ptrs, w, &k);
    p += stride;
v2:
    filter_v(p, ptrs, w, &k);
    p += stride;
    goto v1;
#undef filter_h
#undef filter_v
#undef filter_hv
}

SSE41 static void wiener_8bpc_sse41(uint8_t *const p, const ptrdiff_t stride, const uint8_t (*const left)[4],
                                    const uint8_t *const lpf, const int w, const int h,
                                    const LooprestorationParams *const params, const enum LrEdgeFlags edges)
{
    wiener((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 0, 255, 0);
}

SSE41 static void wiener_16bpc_sse41(uint16_t *const p, const ptrdiff_t stride, const uint16_t (*const left)[4],
                                     const uint16_t *const lpf, const int w, const int h,
                                     const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                                     const int bitdepth_max)
{
    wiener((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 1, bitdepth_max, 0);
}

AVX2 static void wiener_8bpc_avx2(uint8_t *const p, const ptrdiff_t stride, const uint8_t (*const left)[4],
                                  const uint8_t *const lpf, const int w, const int h,
                                  const LooprestorationParams *const params, const enum LrEdgeFlags edges)
{
    wiener((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 0, 255, 1);
}

AVX2 static void wiener_16bpc_avx2(uint16_t *const p, const ptrdiff_t stride, const uint16_t (*const left)[4],
                                   const uint16_t *const lpf, const int w, const int h,
                                   const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                                   const int bitdepth_max)
{
    wiener((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 1, bitdepth_max, 1);
}

// --- Self-guided restoration: sgr_5x5_c, sgr_3x3_c and sgr_mix_c, in AVX2 ---
// The three drivers further down are the C's, written out by tools\av1simd\gen_sgr_drivers.py with byte
// pointers. Their sums, squares and A and B coefficients are int32_t at every bit depth (the C's coef is int16_t at
// 8 bits, and every value fits it). The row functions work eight columns at a time with the C's arithmetic:
// squares and small products by pmaddwd, the unsigned 32-bit products wrapping as the C's do, and
// av1_sgr_x_by_x[z] as round(256 / (z + 1)) (z = 0 and 255 aside), which is that table exactly (a correctly
// rounded division is never within 1 / 512 of a half). Each row of A and B is stored as the terms the finishing
// filters take from it, so that each output pixel reads three of them instead of nine. Columns past a row's end
// are worked on but never stored.
#define AVX2 __attribute__((target("avx2")))
#define LD(p) _mm_loadu_si128((const __m128i *)(p))
#define LD8(p) _mm256_loadu_si256((const __m256i *)(p))
#define ST8(p, v) _mm256_storeu_si256((__m256i *)(p), (v))
#define AB_STRIDE (2 * (384 + 16)) // a row of A or B for the 3x3 filter: its X, then its Y

typedef struct Sgr {
    int rnd_a, rnd_b, sh_a, sh_b; // the sums of squares and the sums brought to the 8-bit scale
    int s3, s5, w0, w1;           // the 3x3 and 5x5 strengths (s1, s0), the weights
    int pmax, hbd;                // bitdepth_max
} Sgr;

static void sgr_setup(Sgr *const g, const LooprestorationParams *const p, const int hbd, const int bitdepth_max)
{
    const int b8 = hbd ? 32 - __builtin_clz((unsigned)bitdepth_max) - 8 : 0;
    g->rnd_a = (1 << (2 * b8)) >> 1;
    g->rnd_b = (1 << b8) >> 1;
    g->sh_a = 2 * b8;
    g->sh_b = b8;
    g->s3 = (int)p->sgr.s1;
    g->s5 = (int)p->sgr.s0;
    g->w0 = p->sgr.w0;
    g->w1 = p->sgr.w1;
    g->pmax = hbd ? bitdepth_max : 255;
    g->hbd = hbd;
}

// v * v for lanes below 2^15
AVX2 INLINE __m256i sq32(const __m256i v) { return _mm256_madd_epi16(v, v); }

// Eight 16-bit pixels as 32-bit lanes
AVX2 INLINE __m256i px8(const uint16_t *const p) { return _mm256_cvtepu16_epi32(LD(p)); }

// sgr_box3_row_h and sgr_box5_row_h, either or both: the sums of 3 and 5 pixels across and of their squares for
// x = -1 .. w, stored from index 0. The padded row is what both read (wiener_filter_h's padding is the same).
AVX2 INLINE void box_h(int32_t *const sq3, int32_t *const s3, int32_t *const sq5, int32_t *const s5,
                       const char *const left, const char *const src, const int w, const enum LrEdgeFlags edges,
                       const int hbd)
{
    uint16_t pad[PAD_W];
    uint16_t *const P = pad + 3;
    pad_row(P, left, src, w, edges, hbd);
    for (int i = 0; i < w + 2; i += 8) { // index i is centred on pixel i - 1
        const __m256i p1 = px8(P + i - 2), p2 = px8(P + i - 1), p3 = px8(P + i);
        const __m256i s = _mm256_add_epi32(_mm256_add_epi32(p1, p2), p3);
        const __m256i q = _mm256_add_epi32(_mm256_add_epi32(sq32(p1), sq32(p2)), sq32(p3));
        if (s3) {
            ST8(s3 + i, s);
            ST8(sq3 + i, q);
        }
        if (s5) {
            const __m256i p0 = px8(P + i - 3), p4 = px8(P + i + 1);
            ST8(s5 + i, _mm256_add_epi32(s, _mm256_add_epi32(p0, p4)));
            ST8(sq5 + i, _mm256_add_epi32(q, _mm256_add_epi32(sq32(p0), sq32(p4))));
        }
    }
}

// x * 6 + y * 5
AVX2 INLINE __m256i six_five(const __m256i x, const __m256i y)
{
    return _mm256_add_epi32(_mm256_add_epi32(_mm256_slli_epi32(x, 2), _mm256_add_epi32(x, x)),
                            _mm256_add_epi32(_mm256_slli_epi32(y, 2), y));
}

// What the finishing filters take from a row P of A or B, for pixels i .. i + 7 (centred on index i + 1): for the
// 3x3 filter X = 3 * H + P[i + 1] and Y = 4 * H, H the three across, since EIGHT_NEIGHBORS is X0 + Y1 + X2; for the
// 5x5 filter Z = 6 * P[i + 1] + 5 * (P[i] + P[i + 2]), since SIX_NEIGHBORS is Z0 + Z1 and the odd row's sum Z1
AVX2 INLINE void terms(int32_t *const out, const int32_t *const P, const int i, const int rows)
{
    const __m256i l = LD8(P + i), c = LD8(P + i + 1), r = LD8(P + i + 2);
    if (rows == 3) {
        const __m256i h = _mm256_add_epi32(_mm256_add_epi32(l, c), r);
        ST8(out + i, _mm256_add_epi32(_mm256_add_epi32(_mm256_add_epi32(h, h), h), c));
        ST8(out + AB_STRIDE / 2 + i, _mm256_slli_epi32(h, 2));
    } else {
        ST8(out + i, six_five(c, _mm256_add_epi32(l, r)));
    }
}

// sgr_box3_row_v or sgr_box5_row_v and then sgr_calc_row_ab, over indices 0 .. w + 1: the rows' sums of squares
// and sums become A and B, then their terms for pixels 0 .. w - 1. The row pointers are copied first: the vector
// stores may alias anything else, and they would be read again for every column.
AVX2 INLINE void vert(int32_t *const *const sq_ptrs, int32_t *const *const s_ptrs, const int rows, int32_t *const AA,
                      int32_t *const BB, const int w, const Sgr *const g)
{
    const int32_t *sq[5], *s[5];
    for (int j = 0; j < rows; j++)
        sq[j] = sq_ptrs[j], s[j] = s_ptrs[j];
    const __m128i sh_a = _mm_cvtsi32_si128(g->sh_a), sh_b = _mm_cvtsi32_si128(g->sh_b);
    const __m256i rnd_a = _mm256_set1_epi32(g->rnd_a), rnd_b = _mm256_set1_epi32(g->rnd_b);
    const __m256i strength = _mm256_set1_epi32(rows == 3 ? g->s3 : g->s5);
    const __m256i one_by_x = _mm256_set1_epi32(rows == 3 ? 455 : 164);
    const __m256i zero = _mm256_setzero_si256(), one = _mm256_set1_epi32(1), c255 = _mm256_set1_epi32(255);
    const __m256i round_z = _mm256_set1_epi32(1 << 19), round_a = _mm256_set1_epi32(1 << 11);
    const __m256 c256 = _mm256_set1_ps(256.f), half = _mm256_set1_ps(.5f);
    int32_t ta[384 + 16], tb[384 + 16];
    for (int i = 0; i < w + 2; i += 8) {
        __m256i a = LD8(sq[0] + i), b = LD8(s[0] + i);
        for (int k = 1; k < rows; k++) {
            a = _mm256_add_epi32(a, LD8(sq[k] + i));
            b = _mm256_add_epi32(b, LD8(s[k] + i));
        }
        const __m256i ar = _mm256_sra_epi32(_mm256_add_epi32(a, rnd_a), sh_a);
        const __m256i br = _mm256_sra_epi32(_mm256_add_epi32(b, rnd_b), sh_b); // below 2^15
        const __m256i an = rows == 3 ? _mm256_add_epi32(_mm256_slli_epi32(ar, 3), ar)
                                     : _mm256_add_epi32(_mm256_add_epi32(_mm256_slli_epi32(ar, 4),
                                                                         _mm256_slli_epi32(ar, 3)), ar);
        const __m256i p = _mm256_max_epi32(_mm256_sub_epi32(an, sq32(br)), zero);
        __m256i z = _mm256_add_epi32(_mm256_mullo_epi32(p, strength), round_z);
        z = _mm256_min_epu32(_mm256_srli_epi32(z, 20), c255);
        const __m256 q = _mm256_div_ps(c256, _mm256_cvtepi32_ps(_mm256_add_epi32(z, one)));
        __m256i x = _mm256_min_epi32(_mm256_cvttps_epi32(_mm256_add_ps(q, half)), c255);
        x = _mm256_add_epi32(x, _mm256_cmpeq_epi32(z, c255)); // the table's last entry is 0
        const __m256i xb = _mm256_mullo_epi32(_mm256_madd_epi16(x, one_by_x), b);
        ST8(ta + i, _mm256_srli_epi32(_mm256_add_epi32(xb, round_a), 12));
        ST8(tb + i, x);
    }
    for (int i = 0; i < w; i += 8) {
        terms(AA, ta, i, rows);
        terms(BB, tb, i, rows);
    }
}

static void rotate(int32_t **const sumsq_ptrs, int32_t **const sum_ptrs, const int n)
{
    int32_t *const tmp32 = sumsq_ptrs[0], *const tmpc = sum_ptrs[0];
    for (int i = 0; i < n - 1; i++) {
        sumsq_ptrs[i] = sumsq_ptrs[i + 1];
        sum_ptrs[i] = sum_ptrs[i + 1];
    }
    sumsq_ptrs[n - 1] = tmp32;
    sum_ptrs[n - 1] = tmpc;
}

static void rotate5_x2(int32_t **const sumsq_ptrs, int32_t **const sum_ptrs)
{
    int32_t *tmp32[2], *tmpc[2];
    for (int i = 0; i < 2; i++) {
        tmp32[i] = sumsq_ptrs[i];
        tmpc[i] = sum_ptrs[i];
    }
    for (int i = 0; i < 3; i++) {
        sumsq_ptrs[i] = sumsq_ptrs[i + 2];
        sum_ptrs[i] = sum_ptrs[i + 2];
    }
    for (int i = 0; i < 2; i++) {
        sumsq_ptrs[3 + i] = tmp32[i];
        sum_ptrs[3 + i] = tmpc[i];
    }
}

AVX2 static void box3_row_h(const Sgr *const g, int32_t *const sumsq, int32_t *const sum, const char *const left,
                            const char *const src, const int w, const enum LrEdgeFlags edges)
{
    box_h(sumsq, sum, NULL, NULL, left, src, w, edges, g->hbd);
}

AVX2 static void box5_row_h(const Sgr *const g, int32_t *const sumsq, int32_t *const sum, const char *const left,
                            const char *const src, const int w, const enum LrEdgeFlags edges)
{
    box_h(NULL, NULL, sumsq, sum, left, src, w, edges, g->hbd);
}

AVX2 static void box35_row_h(const Sgr *const g, int32_t *const sumsq3, int32_t *const sum3, int32_t *const sumsq5,
                             int32_t *const sum5, const char *const left, const char *const src, const int w,
                             const enum LrEdgeFlags edges)
{
    box_h(sumsq3, sum3, sumsq5, sum5, left, src, w, edges, g->hbd);
}

AVX2 static void box3_vert(const Sgr *const g, int32_t **const sumsq, int32_t **const sum, int32_t *const AA,
                           int32_t *const BB, const int w)
{
    vert(sumsq, sum, 3, AA, BB, w, g);
    rotate(sumsq, sum, 3);
}

AVX2 static void box5_vert(const Sgr *const g, int32_t **const sumsq, int32_t **const sum, int32_t *const AA,
                           int32_t *const BB, const int w)
{
    vert(sumsq, sum, 5, AA, BB, w, g);
    rotate5_x2(sumsq, sum);
}

AVX2 static void box3_hv(const Sgr *const g, int32_t **const sumsq, int32_t **const sum, int32_t *const AA,
                         int32_t *const BB, const char *const left, const char *const src, const int w,
                         const enum LrEdgeFlags edges)
{
    box3_row_h(g, sumsq[2], sum[2], left, src, w, edges);
    box3_vert(g, sumsq, sum, AA, BB, w);
}

// EIGHT_NEIGHBORS (sgr_finish_filter_row1) of rows P[0 .. 2] for pixels i .. i + 7, from their terms
AVX2 INLINE __m256i eight(int32_t *const *const P, const int i)
{
    return _mm256_add_epi32(_mm256_add_epi32(LD8(P[0] + i), LD8(P[1] + AB_STRIDE / 2 + i)), LD8(P[2] + i));
}

// SIX_NEIGHBORS (sgr_finish_filter2's first row) of rows P[0 .. 1]
AVX2 INLINE __m256i six(int32_t *const *const P, const int i) { return _mm256_add_epi32(LD8(P[0] + i), LD8(P[1] + i)); }

// sgr_finish_filter2's second row, of row P
AVX2 INLINE __m256i three(const int32_t *const P, const int i) { return LD8(P + i); }

// (b - a * src + rounding) >> shift; a (a weighted sum of B, at most 32 * 255) and src are below 2^15
AVX2 INLINE __m256i filt(const __m256i b, const __m256i a, const __m256i src, const int shift)
{
    const __m256i v = _mm256_sub_epi32(b, _mm256_madd_epi16(a, src));
    return _mm256_srai_epi32(_mm256_add_epi32(v, _mm256_set1_epi32(1 << (shift - 1))), shift);
}

// n (<= 8) pixels of a row from x as 32-bit lanes
AVX2 INLINE __m256i load_px8(const void *const p, const int x, const int n, const int hbd)
{
    if (n == 8)
        return hbd ? px8((const uint16_t *)p + x)
                   : _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)((const uint8_t *)p + x)));
    uint16_t b[8] = { 0 };
    for (int i = 0; i < n; i++)
        b[i] = (uint16_t)px_at(p, x + i, hbd);
    return px8(b);
}

// The constants of the finishing functions, and their rows: the weighted filter output v added to the pixels as
// (v + (1 << 10)) >> 11, clipped
#define FINISH_SETUP                                                                                                 \
    const int hbd = g->hbd;                                                                                          \
    const __m256i w0 = _mm256_set1_epi32(g->w0), w1 = _mm256_set1_epi32(g->w1);                                     \
    const __m256i pmax = _mm256_set1_epi32(g->pmax), zero = _mm256_setzero_si256(), r10 = _mm256_set1_epi32(1 << 10)
#define FINISH_ROW(row, V)                                                                                           \
    for (int i = 0; i < w; i += 8) {                                                                                 \
        const int n = w - i < 8 ? w - i : 8;                                                                         \
        const __m256i px = load_px8(row, i, n, hbd);                                                                 \
        const __m256i v = (V);                                                                                       \
        __m256i o = _mm256_add_epi32(px, _mm256_srai_epi32(_mm256_add_epi32(v, r10), 11));                          \
        o = _mm256_min_epi32(_mm256_max_epi32(o, zero), pmax);                                                       \
        store_px(row, i, _mm_packus_epi32(_mm256_castsi256_si128(o), _mm256_extracti128_si256(o, 1)), n, hbd);     \
    }

// sgr_finish1: the 3x3 filter's row weighted into the picture (the row pointers copied, as in vert)
AVX2 static void finish1(const Sgr *const g, char **const dst, const ptrdiff_t stride, int32_t **const A,
                         int32_t **const B, const int w)
{
    FINISH_SETUP;
    (void)w0;
    int32_t *const a[3] = { A[0], A[1], A[2] }, *const b[3] = { B[0], B[1], B[2] };
    char *const d = *dst;
    FINISH_ROW(d, _mm256_mullo_epi32(w1, filt(eight(a, i), eight(b, i), px, 9)))
    *dst += stride;
    rotate(A, B, 3);
}

// sgr_finish2: the 5x5 filter's one or two rows
AVX2 static void finish2(const Sgr *const g, char **const dst, const ptrdiff_t stride, int32_t **const A,
                         int32_t **const B, const int w, const int h)
{
    FINISH_SETUP;
    (void)w1;
    int32_t *const a[2] = { A[0], A[1] }, *const b[2] = { B[0], B[1] };
    char *const d = *dst;
    FINISH_ROW(d, _mm256_mullo_epi32(w0, filt(six(a, i), six(b, i), px, 9)))
    if (h > 1) {
        char *const d1 = d + stride;
        FINISH_ROW(d1, _mm256_mullo_epi32(w0, filt(three(a[1], i), three(b[1], i), px, 8)))
    }
    *dst += (h > 1 ? 2 : 1) * stride;
    rotate(A, B, 2);
}

// sgr_finish_mix: both filters' one or two rows
AVX2 static void finish_mix(const Sgr *const g, char **const dst, const ptrdiff_t stride, int32_t **const A5,
                            int32_t **const B5, int32_t **const A3, int32_t **const B3, const int w, const int h)
{
    FINISH_SETUP;
    int32_t *const a5[2] = { A5[0], A5[1] }, *const b5[2] = { B5[0], B5[1] };
    int32_t *const a3[4] = { A3[0], A3[1], A3[2], A3[3] }, *const b3[4] = { B3[0], B3[1], B3[2], B3[3] };
    char *const d = *dst;
#define MIX(T5, T3) _mm256_add_epi32(_mm256_mullo_epi32(w0, T5), _mm256_mullo_epi32(w1, T3))
    FINISH_ROW(d, MIX(filt(six(a5, i), six(b5, i), px, 9), filt(eight(a3, i), eight(b3, i), px, 9)))
    if (h > 1) {
        char *const d1 = d + stride;
        FINISH_ROW(d1, MIX(filt(three(a5[1], i), three(b5[1], i), px, 8), filt(eight(a3 + 1, i), eight(b3 + 1, i), px, 9)))
    }
#undef MIX
    *dst += h * stride;
    rotate(A5, B5, 2);
    rotate(A3, B3, 4);
}

// --- begin: the C's drivers, written by tools\av1simd\gen_sgr_drivers.py ---
AVX2 static void sgr_3x3(char *dst, const ptrdiff_t stride, const char *left, const char *lpf, const int w,
                         int h, const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                         const int hbd, const int bitdepth_max)
{
    Sgr g;
    sgr_setup(&g, params, hbd, bitdepth_max);
    const ptrdiff_t lstep = hbd ? 8 : 4; // a row of left[][4]
#define BUF_STRIDE (384 + 16)
    ALIGN_STK_16(int32_t, sumsq_buf, BUF_STRIDE * 3 + 16,);
    ALIGN_STK_16(int32_t, sum_buf, BUF_STRIDE * 3 + 16,);
    int32_t *sumsq_ptrs[3], *sumsq_rows[3];
    int32_t *sum_ptrs[3], *sum_rows[3];
    for (int i = 0; i < 3; i++) {
        sumsq_rows[i] = &sumsq_buf[i * BUF_STRIDE];
        sum_rows[i] = &sum_buf[i * BUF_STRIDE];
    }

    ALIGN_STK_16(int32_t, A_buf, AB_STRIDE * 3 + 16,);
    ALIGN_STK_16(int32_t, B_buf, AB_STRIDE * 3 + 16,);
    int32_t *A_ptrs[3];
    int32_t *B_ptrs[3];
    for (int i = 0; i < 3; i++) {
        A_ptrs[i] = &A_buf[i * AB_STRIDE];
        B_ptrs[i] = &B_buf[i * AB_STRIDE];
    }
    const char *src = dst;
    const char *lpf_bottom = lpf + 6*stride;

    if (edges & LR_HAVE_TOP) {
        sumsq_ptrs[0] = sumsq_rows[0];
        sumsq_ptrs[1] = sumsq_rows[1];
        sumsq_ptrs[2] = sumsq_rows[2];
        sum_ptrs[0] = sum_rows[0];
        sum_ptrs[1] = sum_rows[1];
        sum_ptrs[2] = sum_rows[2];

        box3_row_h(&g, sumsq_rows[0], sum_rows[0], NULL, lpf, w, edges);
        lpf += stride;
        box3_row_h(&g, sumsq_rows[1], sum_rows[1], NULL, lpf, w, edges);

        box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                    left, src, w, edges);
        left += lstep;
        src += stride;
        rotate(A_ptrs, B_ptrs, 3);

        if (--h <= 0)
            goto vert_1;

        box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                    left, src, w, edges);
        left += lstep;
        src += stride;
        rotate(A_ptrs, B_ptrs, 3);

        if (--h <= 0)
            goto vert_2;
    } else {
        sumsq_ptrs[0] = sumsq_rows[0];
        sumsq_ptrs[1] = sumsq_rows[0];
        sumsq_ptrs[2] = sumsq_rows[0];
        sum_ptrs[0] = sum_rows[0];
        sum_ptrs[1] = sum_rows[0];
        sum_ptrs[2] = sum_rows[0];

        box3_row_h(&g, sumsq_rows[0], sum_rows[0], left, src, w, edges);
        left += lstep;
        src += stride;

        box3_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                      w);
        rotate(A_ptrs, B_ptrs, 3);

        if (--h <= 0)
            goto vert_1;

        sumsq_ptrs[2] = sumsq_rows[1];
        sum_ptrs[2] = sum_rows[1];

        box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                    left, src, w, edges);
        left += lstep;
        src += stride;
        rotate(A_ptrs, B_ptrs, 3);

        if (--h <= 0)
            goto vert_2;

        sumsq_ptrs[2] = sumsq_rows[2];
        sum_ptrs[2] = sum_rows[2];
    }

    do {
        box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                    left, src, w, edges);
        left += lstep;
        src += stride;

        finish1(&g, &dst, stride, A_ptrs, B_ptrs,
                    w);
    } while (--h > 0);

    if (!(edges & LR_HAVE_BOTTOM))
        goto vert_2;

    box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                NULL, lpf_bottom, w, edges);
    lpf_bottom += stride;

    finish1(&g, &dst, stride, A_ptrs, B_ptrs,
                w);

    box3_hv(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                NULL, lpf_bottom, w, edges);

    finish1(&g, &dst, stride, A_ptrs, B_ptrs,
                w);
    return;

vert_2:
    sumsq_ptrs[2] = sumsq_ptrs[1];
    sum_ptrs[2] = sum_ptrs[1];
    box3_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                  w);

    finish1(&g, &dst, stride, A_ptrs, B_ptrs,
                w);

output_1:
    sumsq_ptrs[2] = sumsq_ptrs[1];
    sum_ptrs[2] = sum_ptrs[1];
    box3_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                  w);

    finish1(&g, &dst, stride, A_ptrs, B_ptrs,
                w);
    return;

vert_1:
    sumsq_ptrs[2] = sumsq_ptrs[1];
    sum_ptrs[2] = sum_ptrs[1];
    box3_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[2], B_ptrs[2],
                  w);
    rotate(A_ptrs, B_ptrs, 3);
    goto output_1;
}

AVX2 static void sgr_5x5(char *dst, const ptrdiff_t stride, const char *left, const char *lpf, const int w,
                         int h, const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                         const int hbd, const int bitdepth_max)
{
    Sgr g;
    sgr_setup(&g, params, hbd, bitdepth_max);
    const ptrdiff_t lstep = hbd ? 8 : 4; // a row of left[][4]
    ALIGN_STK_16(int32_t, sumsq_buf, BUF_STRIDE * 5 + 16,);
    ALIGN_STK_16(int32_t, sum_buf, BUF_STRIDE * 5 + 16,);
    int32_t *sumsq_ptrs[5], *sumsq_rows[5];
    int32_t *sum_ptrs[5], *sum_rows[5];
    for (int i = 0; i < 5; i++) {
        sumsq_rows[i] = &sumsq_buf[i * BUF_STRIDE];
        sum_rows[i] = &sum_buf[i * BUF_STRIDE];
    }

    ALIGN_STK_16(int32_t, A_buf, BUF_STRIDE * 2 + 16,);
    ALIGN_STK_16(int32_t, B_buf, BUF_STRIDE * 2 + 16,);
    int32_t *A_ptrs[2];
    int32_t *B_ptrs[2];
    for (int i = 0; i < 2; i++) {
        A_ptrs[i] = &A_buf[i * BUF_STRIDE];
        B_ptrs[i] = &B_buf[i * BUF_STRIDE];
    }
    const char *src = dst;
    const char *lpf_bottom = lpf + 6*stride;

    if (edges & LR_HAVE_TOP) {
        sumsq_ptrs[0] = sumsq_rows[0];
        sumsq_ptrs[1] = sumsq_rows[0];
        sumsq_ptrs[2] = sumsq_rows[1];
        sumsq_ptrs[3] = sumsq_rows[2];
        sumsq_ptrs[4] = sumsq_rows[3];
        sum_ptrs[0] = sum_rows[0];
        sum_ptrs[1] = sum_rows[0];
        sum_ptrs[2] = sum_rows[1];
        sum_ptrs[3] = sum_rows[2];
        sum_ptrs[4] = sum_rows[3];

        box5_row_h(&g, sumsq_rows[0], sum_rows[0], NULL, lpf, w, edges);
        lpf += stride;
        box5_row_h(&g, sumsq_rows[1], sum_rows[1], NULL, lpf, w, edges);

        box5_row_h(&g, sumsq_rows[2], sum_rows[2], left, src, w, edges);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto vert_1;

        box5_row_h(&g, sumsq_rows[3], sum_rows[3], left, src, w, edges);
        left += lstep;
        src += stride;
        box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                      w);
        rotate(A_ptrs, B_ptrs, 2);

        if (--h <= 0)
            goto vert_2;

        // ptrs are rotated by 2; both [3] and [4] now point at rows[0]; set
        // one of them to point at the previously unused rows[4].
        sumsq_ptrs[3] = sumsq_rows[4];
        sum_ptrs[3] = sum_rows[4];
    } else {
        sumsq_ptrs[0] = sumsq_rows[0];
        sumsq_ptrs[1] = sumsq_rows[0];
        sumsq_ptrs[2] = sumsq_rows[0];
        sumsq_ptrs[3] = sumsq_rows[0];
        sumsq_ptrs[4] = sumsq_rows[0];
        sum_ptrs[0] = sum_rows[0];
        sum_ptrs[1] = sum_rows[0];
        sum_ptrs[2] = sum_rows[0];
        sum_ptrs[3] = sum_rows[0];
        sum_ptrs[4] = sum_rows[0];

        box5_row_h(&g, sumsq_rows[0], sum_rows[0], left, src, w, edges);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto vert_1;

        sumsq_ptrs[4] = sumsq_rows[1];
        sum_ptrs[4] = sum_rows[1];

        box5_row_h(&g, sumsq_rows[1], sum_rows[1], left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                      w);
        rotate(A_ptrs, B_ptrs, 2);

        if (--h <= 0)
            goto vert_2;

        sumsq_ptrs[3] = sumsq_rows[2];
        sumsq_ptrs[4] = sumsq_rows[3];
        sum_ptrs[3] = sum_rows[2];
        sum_ptrs[4] = sum_rows[3];

        box5_row_h(&g, sumsq_rows[2], sum_rows[2], left, src, w, edges);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto odd;

        box5_row_h(&g, sumsq_rows[3], sum_rows[3], left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                      w);
        finish2(&g, &dst, stride, A_ptrs, B_ptrs,
                    w, 2);

        if (--h <= 0)
            goto vert_2;

        // ptrs are rotated by 2; both [3] and [4] now point at rows[0]; set
        // one of them to point at the previously unused rows[4].
        sumsq_ptrs[3] = sumsq_rows[4];
        sum_ptrs[3] = sum_rows[4];
    }

    do {
        box5_row_h(&g, sumsq_ptrs[3], sum_ptrs[3], left, src, w, edges);
        left += lstep;
        src += stride;

        if (--h <= 0)
            goto odd;

        box5_row_h(&g, sumsq_ptrs[4], sum_ptrs[4], left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                      w);
        finish2(&g, &dst, stride, A_ptrs, B_ptrs,
                    w, 2);
    } while (--h > 0);

    if (!(edges & LR_HAVE_BOTTOM))
        goto vert_2;

    box5_row_h(&g, sumsq_ptrs[3], sum_ptrs[3], NULL, lpf_bottom, w, edges);
    lpf_bottom += stride;
    box5_row_h(&g, sumsq_ptrs[4], sum_ptrs[4], NULL, lpf_bottom, w, edges);

output_2:
    box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                  w);
    finish2(&g, &dst, stride, A_ptrs, B_ptrs,
                w, 2);
    return;

vert_2:
    // Duplicate the last row twice more
    sumsq_ptrs[3] = sumsq_ptrs[2];
    sumsq_ptrs[4] = sumsq_ptrs[2];
    sum_ptrs[3] = sum_ptrs[2];
    sum_ptrs[4] = sum_ptrs[2];
    goto output_2;

odd:
    // Copy the last row as padding once
    sumsq_ptrs[4] = sumsq_ptrs[3];
    sum_ptrs[4] = sum_ptrs[3];

    box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                  w);
    finish2(&g, &dst, stride, A_ptrs, B_ptrs,
                w, 2);

output_1:
    // Duplicate the last row twice more
    sumsq_ptrs[3] = sumsq_ptrs[2];
    sumsq_ptrs[4] = sumsq_ptrs[2];
    sum_ptrs[3] = sum_ptrs[2];
    sum_ptrs[4] = sum_ptrs[2];

    box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                  w);
    // Output only one row
    finish2(&g, &dst, stride, A_ptrs, B_ptrs,
                w, 1);
    return;

vert_1:
    // Copy the last row as padding once
    sumsq_ptrs[4] = sumsq_ptrs[3];
    sum_ptrs[4] = sum_ptrs[3];

    box5_vert(&g, sumsq_ptrs, sum_ptrs, A_ptrs[1], B_ptrs[1],
                  w);
    rotate(A_ptrs, B_ptrs, 2);

    goto output_1;
}

AVX2 static void sgr_mix(char *dst, const ptrdiff_t stride, const char *left, const char *lpf, const int w,
                         int h, const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                         const int hbd, const int bitdepth_max)
{
    Sgr g;
    sgr_setup(&g, params, hbd, bitdepth_max);
    const ptrdiff_t lstep = hbd ? 8 : 4; // a row of left[][4]
    ALIGN_STK_16(int32_t, sumsq5_buf, BUF_STRIDE * 5 + 16,);
    ALIGN_STK_16(int32_t, sum5_buf, BUF_STRIDE * 5 + 16,);
    int32_t *sumsq5_ptrs[5], *sumsq5_rows[5];
    int32_t *sum5_ptrs[5], *sum5_rows[5];
    for (int i = 0; i < 5; i++) {
        sumsq5_rows[i] = &sumsq5_buf[i * BUF_STRIDE];
        sum5_rows[i] = &sum5_buf[i * BUF_STRIDE];
    }
    ALIGN_STK_16(int32_t, sumsq3_buf, BUF_STRIDE * 3 + 16,);
    ALIGN_STK_16(int32_t, sum3_buf, BUF_STRIDE * 3 + 16,);
    int32_t *sumsq3_ptrs[3], *sumsq3_rows[3];
    int32_t *sum3_ptrs[3], *sum3_rows[3];
    for (int i = 0; i < 3; i++) {
        sumsq3_rows[i] = &sumsq3_buf[i * BUF_STRIDE];
        sum3_rows[i] = &sum3_buf[i * BUF_STRIDE];
    }

    ALIGN_STK_16(int32_t, A5_buf, BUF_STRIDE * 2 + 16,);
    ALIGN_STK_16(int32_t, B5_buf, BUF_STRIDE * 2 + 16,);
    int32_t *A5_ptrs[2];
    int32_t *B5_ptrs[2];
    for (int i = 0; i < 2; i++) {
        A5_ptrs[i] = &A5_buf[i * BUF_STRIDE];
        B5_ptrs[i] = &B5_buf[i * BUF_STRIDE];
    }
    ALIGN_STK_16(int32_t, A3_buf, AB_STRIDE * 4 + 16,);
    ALIGN_STK_16(int32_t, B3_buf, AB_STRIDE * 4 + 16,);
    int32_t *A3_ptrs[4];
    int32_t *B3_ptrs[4];
    for (int i = 0; i < 4; i++) {
        A3_ptrs[i] = &A3_buf[i * AB_STRIDE];
        B3_ptrs[i] = &B3_buf[i * AB_STRIDE];
    }
    const char *src = dst;
    const char *lpf_bottom = lpf + 6*stride;

    if (edges & LR_HAVE_TOP) {
        sumsq5_ptrs[0] = sumsq5_rows[0];
        sumsq5_ptrs[1] = sumsq5_rows[0];
        sumsq5_ptrs[2] = sumsq5_rows[1];
        sumsq5_ptrs[3] = sumsq5_rows[2];
        sumsq5_ptrs[4] = sumsq5_rows[3];
        sum5_ptrs[0] = sum5_rows[0];
        sum5_ptrs[1] = sum5_rows[0];
        sum5_ptrs[2] = sum5_rows[1];
        sum5_ptrs[3] = sum5_rows[2];
        sum5_ptrs[4] = sum5_rows[3];

        sumsq3_ptrs[0] = sumsq3_rows[0];
        sumsq3_ptrs[1] = sumsq3_rows[1];
        sumsq3_ptrs[2] = sumsq3_rows[2];
        sum3_ptrs[0] = sum3_rows[0];
        sum3_ptrs[1] = sum3_rows[1];
        sum3_ptrs[2] = sum3_rows[2];

        box35_row_h(&g, sumsq3_rows[0], sum3_rows[0],
                        sumsq5_rows[0], sum5_rows[0],
                        NULL, lpf, w, edges);
        lpf += stride;
        box35_row_h(&g, sumsq3_rows[1], sum3_rows[1],
                        sumsq5_rows[1], sum5_rows[1],
                        NULL, lpf, w, edges);

        box35_row_h(&g, sumsq3_rows[2], sum3_rows[2],
                        sumsq5_rows[2], sum5_rows[2],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto vert_1;

        box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                        sumsq5_rows[3], sum5_rows[3],
                        left, src, w, edges);
        left += lstep;
        src += stride;
        box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                      w);
        rotate(A5_ptrs, B5_ptrs, 2);
        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto vert_2;

        // ptrs are rotated by 2; both [3] and [4] now point at rows[0]; set
        // one of them to point at the previously unused rows[4].
        sumsq5_ptrs[3] = sumsq5_rows[4];
        sum5_ptrs[3] = sum5_rows[4];
    } else {
        sumsq5_ptrs[0] = sumsq5_rows[0];
        sumsq5_ptrs[1] = sumsq5_rows[0];
        sumsq5_ptrs[2] = sumsq5_rows[0];
        sumsq5_ptrs[3] = sumsq5_rows[0];
        sumsq5_ptrs[4] = sumsq5_rows[0];
        sum5_ptrs[0] = sum5_rows[0];
        sum5_ptrs[1] = sum5_rows[0];
        sum5_ptrs[2] = sum5_rows[0];
        sum5_ptrs[3] = sum5_rows[0];
        sum5_ptrs[4] = sum5_rows[0];

        sumsq3_ptrs[0] = sumsq3_rows[0];
        sumsq3_ptrs[1] = sumsq3_rows[0];
        sumsq3_ptrs[2] = sumsq3_rows[0];
        sum3_ptrs[0] = sum3_rows[0];
        sum3_ptrs[1] = sum3_rows[0];
        sum3_ptrs[2] = sum3_rows[0];

        box35_row_h(&g, sumsq3_rows[0], sum3_rows[0],
                        sumsq5_rows[0], sum5_rows[0],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto vert_1;

        sumsq5_ptrs[4] = sumsq5_rows[1];
        sum5_ptrs[4] = sum5_rows[1];

        sumsq3_ptrs[2] = sumsq3_rows[1];
        sum3_ptrs[2] = sum3_rows[1];

        box35_row_h(&g, sumsq3_rows[1], sum3_rows[1],
                        sumsq5_rows[1], sum5_rows[1],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                      w);
        rotate(A5_ptrs, B5_ptrs, 2);
        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto vert_2;

        sumsq5_ptrs[3] = sumsq5_rows[2];
        sumsq5_ptrs[4] = sumsq5_rows[3];
        sum5_ptrs[3] = sum5_rows[2];
        sum5_ptrs[4] = sum5_rows[3];

        sumsq3_ptrs[2] = sumsq3_rows[2];
        sum3_ptrs[2] = sum3_rows[2];

        box35_row_h(&g, sumsq3_rows[2], sum3_rows[2],
                        sumsq5_rows[2], sum5_rows[2],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto odd;

        box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                        sumsq5_rows[3], sum5_rows[3],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                      w);
        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        finish_mix(&g, &dst, stride, A5_ptrs, B5_ptrs, A3_ptrs, B3_ptrs,
                       w, 2);

        if (--h <= 0)
            goto vert_2;

        // ptrs are rotated by 2; both [3] and [4] now point at rows[0]; set
        // one of them to point at the previously unused rows[4].
        sumsq5_ptrs[3] = sumsq5_rows[4];
        sum5_ptrs[3] = sum5_rows[4];
    }

    do {
        box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                        sumsq5_ptrs[3], sum5_ptrs[3],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        rotate(A3_ptrs, B3_ptrs, 4);

        if (--h <= 0)
            goto odd;

        box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                        sumsq5_ptrs[4], sum5_ptrs[4],
                        left, src, w, edges);
        left += lstep;
        src += stride;

        box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                      w);
        box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                      w);
        finish_mix(&g, &dst, stride, A5_ptrs, B5_ptrs, A3_ptrs, B3_ptrs,
                       w, 2);
    } while (--h > 0);

    if (!(edges & LR_HAVE_BOTTOM))
        goto vert_2;

    box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                    sumsq5_ptrs[3], sum5_ptrs[3],
                    NULL, lpf_bottom, w, edges);
    lpf_bottom += stride;
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    rotate(A3_ptrs, B3_ptrs, 4);

    box35_row_h(&g, sumsq3_ptrs[2], sum3_ptrs[2],
                    sumsq5_ptrs[4], sum5_ptrs[4],
                    NULL, lpf_bottom, w, edges);

output_2:
    box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                  w);
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    finish_mix(&g, &dst, stride, A5_ptrs, B5_ptrs, A3_ptrs, B3_ptrs,
                   w, 2);
    return;

vert_2:
    // Duplicate the last row twice more
    sumsq5_ptrs[3] = sumsq5_ptrs[2];
    sumsq5_ptrs[4] = sumsq5_ptrs[2];
    sum5_ptrs[3] = sum5_ptrs[2];
    sum5_ptrs[4] = sum5_ptrs[2];

    sumsq3_ptrs[2] = sumsq3_ptrs[1];
    sum3_ptrs[2] = sum3_ptrs[1];
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    rotate(A3_ptrs, B3_ptrs, 4);

    sumsq3_ptrs[2] = sumsq3_ptrs[1];
    sum3_ptrs[2] = sum3_ptrs[1];

    goto output_2;

odd:
    // Copy the last row as padding once
    sumsq5_ptrs[4] = sumsq5_ptrs[3];
    sum5_ptrs[4] = sum5_ptrs[3];

    sumsq3_ptrs[2] = sumsq3_ptrs[1];
    sum3_ptrs[2] = sum3_ptrs[1];

    box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                  w);
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    finish_mix(&g, &dst, stride, A5_ptrs, B5_ptrs, A3_ptrs, B3_ptrs,
                   w, 2);

output_1:
    // Duplicate the last row twice more
    sumsq5_ptrs[3] = sumsq5_ptrs[2];
    sumsq5_ptrs[4] = sumsq5_ptrs[2];
    sum5_ptrs[3] = sum5_ptrs[2];
    sum5_ptrs[4] = sum5_ptrs[2];

    sumsq3_ptrs[2] = sumsq3_ptrs[1];
    sum3_ptrs[2] = sum3_ptrs[1];

    box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                  w);
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    rotate(A3_ptrs, B3_ptrs, 4);
    // Output only one row
    finish_mix(&g, &dst, stride, A5_ptrs, B5_ptrs, A3_ptrs, B3_ptrs,
                   w, 1);
    return;

vert_1:
    // Copy the last row as padding once
    sumsq5_ptrs[4] = sumsq5_ptrs[3];
    sum5_ptrs[4] = sum5_ptrs[3];

    sumsq3_ptrs[2] = sumsq3_ptrs[1];
    sum3_ptrs[2] = sum3_ptrs[1];

    box5_vert(&g, sumsq5_ptrs, sum5_ptrs, A5_ptrs[1], B5_ptrs[1],
                  w);
    rotate(A5_ptrs, B5_ptrs, 2);
    box3_vert(&g, sumsq3_ptrs, sum3_ptrs, A3_ptrs[3], B3_ptrs[3],
                  w);
    rotate(A3_ptrs, B3_ptrs, 4);

    goto output_1;
}
// --- end of the C's drivers ---

AVX2 static void sgr_5x5_8bpc_avx2(uint8_t *const p, const ptrdiff_t stride, const uint8_t (*const left)[4],
                                     const uint8_t *const lpf, const int w, const int h,
                                     const LooprestorationParams *const params, const enum LrEdgeFlags edges)
{
    sgr_5x5((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 0, 255);
}

AVX2 static void sgr_3x3_8bpc_avx2(uint8_t *const p, const ptrdiff_t stride, const uint8_t (*const left)[4],
                                     const uint8_t *const lpf, const int w, const int h,
                                     const LooprestorationParams *const params, const enum LrEdgeFlags edges)
{
    sgr_3x3((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 0, 255);
}

AVX2 static void sgr_mix_8bpc_avx2(uint8_t *const p, const ptrdiff_t stride, const uint8_t (*const left)[4],
                                     const uint8_t *const lpf, const int w, const int h,
                                     const LooprestorationParams *const params, const enum LrEdgeFlags edges)
{
    sgr_mix((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 0, 255);
}

AVX2 static void sgr_5x5_16bpc_avx2(uint16_t *const p, const ptrdiff_t stride, const uint16_t (*const left)[4],
                                      const uint16_t *const lpf, const int w, const int h,
                                      const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                                      const int bitdepth_max)
{
    sgr_5x5((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 1, bitdepth_max);
}

AVX2 static void sgr_3x3_16bpc_avx2(uint16_t *const p, const ptrdiff_t stride, const uint16_t (*const left)[4],
                                      const uint16_t *const lpf, const int w, const int h,
                                      const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                                      const int bitdepth_max)
{
    sgr_3x3((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 1, bitdepth_max);
}

AVX2 static void sgr_mix_16bpc_avx2(uint16_t *const p, const ptrdiff_t stride, const uint16_t (*const left)[4],
                                      const uint16_t *const lpf, const int w, const int h,
                                      const LooprestorationParams *const params, const enum LrEdgeFlags edges,
                                      const int bitdepth_max)
{
    sgr_mix((char *)p, stride, (const char *)left, (const char *)lpf, w, h, params, edges, 1, bitdepth_max);
}

// Av1LoopRestorationDSPContext, whichever bit depth's
typedef void (*any_lr_fn)(void);
typedef struct LrTable {
    any_lr_fn wiener[2];
    any_lr_fn sgr[3];
} LrTable;

COLD void av1_loop_restoration_dsp_init_x86_8bpc(void *const ctx) {
    const unsigned flags = av1_get_cpu_flags();
    if (!(flags & AV1_X86_CPU_FLAG_SSE41))
        return;
    LrTable *const c = ctx;
    c->wiener[0] = c->wiener[1] = (any_lr_fn)wiener_8bpc_sse41;
    if (!(flags & AV1_X86_CPU_FLAG_AVX2))
        return;
    c->wiener[0] = c->wiener[1] = (any_lr_fn)wiener_8bpc_avx2;
    c->sgr[0] = (any_lr_fn)sgr_5x5_8bpc_avx2;
    c->sgr[1] = (any_lr_fn)sgr_3x3_8bpc_avx2;
    c->sgr[2] = (any_lr_fn)sgr_mix_8bpc_avx2;
}

COLD void av1_loop_restoration_dsp_init_x86_16bpc(void *const ctx) {
    const unsigned flags = av1_get_cpu_flags();
    if (!(flags & AV1_X86_CPU_FLAG_SSE41))
        return;
    LrTable *const c = ctx;
    c->wiener[0] = c->wiener[1] = (any_lr_fn)wiener_16bpc_sse41;
    if (!(flags & AV1_X86_CPU_FLAG_AVX2))
        return;
    c->wiener[0] = c->wiener[1] = (any_lr_fn)wiener_16bpc_avx2;
    c->sgr[0] = (any_lr_fn)sgr_5x5_16bpc_avx2;
    c->sgr[1] = (any_lr_fn)sgr_3x3_16bpc_avx2;
    c->sgr[2] = (any_lr_fn)sgr_mix_16bpc_avx2;
}
