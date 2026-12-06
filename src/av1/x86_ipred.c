// SPDX-License-Identifier: BSD-2-Clause
// x86_ipred.c - GVG Player: AV1 intra prediction (dav1d 1.5.4
// src/ipred_tmpl.c, BSD 2-Clause, notice below) in SSE4.1, at every bit depth:
// every predictor (DC and its variants, vertical, horizontal, Paeth, the three
// smooth ones, the three directional zones and the recursive filter), chroma
// from luma (the AC of each subsampling and the four predictions) and palette.
// Each is the C's arithmetic on 16-bit lanes of pixels (32-bit sums where they
// need them), and each is written once for both depths and specialised by
// the wrappers at the end.
//
// The directional zones work from a 16-bit copy of their edge, filtered or
// upsampled as the C does it and padded with its last pixel: a lane past the
// end then interpolates that pixel with itself, which is what the C fills the
// rest of the row with, so no lane needs masking. Zone 3 predicts columns as
// rows and transposes them. In zone 2, each pixel takes either the top edge
// (along its row, at a fraction fixed per row) or the left one (along its
// column, at a fraction fixed per column): the left part is made column by
// column and transposed, the top part row by row, and the two are blended at
// each row's boundary. The recursive filter keeps each 4x2 block's outputs in
// a register for the next block's left column.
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
#include "ipred.h"
#include "levels.h"
#include "tables.h"

#define SSE41 __attribute__((target("sse4.1")))
#define INLINE static inline __attribute__((always_inline))
#define LD(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define LDL(p) _mm_loadl_epi64((const __m128i *)(const void *)(p))
#define ST(p, v) _mm_storeu_si128((__m128i *)(void *)(p), (v))
#define STL(p, v) _mm_storel_epi64((__m128i *)(void *)(p), (v))

// --- pixels ---
INLINE int px_at(const void *const p, const ptrdiff_t i, const int hbd)
{
    return hbd ? ((const uint16_t *)p)[i] : ((const uint8_t *)p)[i];
}

INLINE const void *px_off(const void *const p, const ptrdiff_t i, const int hbd)
{
    return (const char *)p + i * (1 + hbd);
}

INLINE char *row_px(void *const p, const ptrdiff_t stride, const int y, const int x, const int hbd)
{
    return (char *)p + y * stride + x * (1 + hbd);
}

// 4 or 8 pixels as 16-bit lanes (zeros above 4)
SSE41 INLINE __m128i ld_px(const void *const p, const int n, const int hbd)
{
    if (hbd)
        return n == 4 ? LDL(p) : LD(p);
    if (n == 4) {
        int32_t v;
        memcpy(&v, p, 4);
        return _mm_cvtepu8_epi16(_mm_cvtsi32_si128(v));
    }
    return _mm_cvtepu8_epi16(LDL(p));
}

// The low 4 or all 8 lanes (pixel values) as pixels
SSE41 INLINE void st_px(void *const p, const __m128i v, const int n, const int hbd)
{
    if (hbd) {
        if (n == 4)
            STL(p, v);
        else
            ST(p, v);
        return;
    }
    const __m128i b = _mm_packus_epi16(v, v);
    if (n == 4) {
        const int32_t x = _mm_cvtsi128_si32(b);
        memcpy(p, &x, 4);
    } else {
        STL(p, b);
    }
}

// n pixels into a 16-bit buffer
SSE41 INLINE void copy_px(uint16_t *const d, const void *const s, const int n, const int hbd)
{
    int i = 0;
    for (; i + 8 <= n; i += 8)
        ST(d + i, ld_px(px_off(s, i, hbd), 8, hbd));
    for (; i < n; i++)
        d[i] = (uint16_t)px_at(s, i, hbd);
}

// A row of 4, 8 or a multiple of 16 bytes, all b
SSE41 INLINE void fill_row(char *const d, const __m128i b, const int bytes)
{
    if (bytes == 4) {
        const int32_t x = _mm_cvtsi128_si32(b);
        memcpy(d, &x, 4);
    } else if (bytes == 8) {
        STL(d, b);
    } else {
        for (int i = 0; i < bytes; i += 16)
            ST(d + i, b);
    }
}

SSE41 INLINE __m128i splat_bytes(const int v, const int hbd)
{
    return hbd ? _mm_set1_epi16((short)v) : _mm_set1_epi8((char)v);
}

// --- DC, vertical, horizontal ---
SSE41 INLINE void splat(void *const dst, const ptrdiff_t stride, const int w, const int h, const int v, const int hbd)
{
    const __m128i b = splat_bytes(v, hbd);
    for (int y = 0; y < h; y++)
        fill_row(row_px(dst, stride, y, 0, hbd), b, w << hbd);
}

// The sum of n (4 .. 64) pixels
SSE41 INLINE unsigned sum_px(const void *const p, const int n, const int hbd)
{
    const __m128i z = _mm_setzero_si128();
    __m128i acc = z;
    if (hbd) {
        const __m128i one = _mm_set1_epi16(1);
        if (n == 4)
            acc = _mm_madd_epi16(LDL(p), one);
        else
            for (int i = 0; i < n; i += 8)
                acc = _mm_add_epi32(acc, _mm_madd_epi16(LD((const uint16_t *)p + i), one));
    } else if (n == 4) {
        int32_t v;
        memcpy(&v, p, 4);
        acc = _mm_sad_epu8(_mm_cvtsi32_si128(v), z);
    } else if (n == 8) {
        acc = _mm_sad_epu8(LDL(p), z);
    } else {
        for (int i = 0; i < n; i += 16)
            acc = _mm_add_epi32(acc, _mm_sad_epu8(LD((const uint8_t *)p + i), z));
    }
    acc = _mm_add_epi32(acc, _mm_shuffle_epi32(acc, 0x4e));
    acc = _mm_add_epi32(acc, _mm_shuffle_epi32(acc, 0xb1));
    return (unsigned)_mm_cvtsi128_si32(acc);
}

SSE41 INLINE unsigned dc_top(const void *const tl, const int w, const int hbd)
{
    return ((unsigned)(w >> 1) + sum_px(px_off(tl, 1, hbd), w, hbd)) >> ctz(w);
}

SSE41 INLINE unsigned dc_left(const void *const tl, const int h, const int hbd)
{
    return ((unsigned)(h >> 1) + sum_px(px_off(tl, -h, hbd), h, hbd)) >> ctz(h);
}

SSE41 INLINE unsigned dc_both(const void *const tl, const int w, const int h, const int hbd)
{
    unsigned dc = (unsigned)((w + h) >> 1) + sum_px(px_off(tl, 1, hbd), w, hbd) + sum_px(px_off(tl, -h, hbd), h, hbd);
    dc >>= ctz(w + h);
    if (w != h) {
        dc *= (w > h * 2 || h > w * 2) ? (hbd ? 0x6667 : 0x3334) : (hbd ? 0xAAAB : 0x5556);
        dc >>= hbd ? 17 : 16;
    }
    return dc;
}

SSE41 INLINE void pred_v(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                         const int hbd)
{
    const char *const top = px_off(tl, 1, hbd);
    const int bytes = w << hbd;
    for (int y = 0; y < h; y++) {
        char *const d = row_px(dst, stride, y, 0, hbd);
        if (bytes == 4)
            memcpy(d, top, 4);
        else if (bytes == 8)
            STL(d, LDL(top));
        else
            for (int i = 0; i < bytes; i += 16)
                ST(d + i, LD(top + i));
    }
}

SSE41 INLINE void pred_h(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                         const int hbd)
{
    for (int y = 0; y < h; y++)
        fill_row(row_px(dst, stride, y, 0, hbd), splat_bytes(px_at(tl, -(1 + y), hbd), hbd), w << hbd);
}

// --- Paeth and smooth ---
SSE41 INLINE void paeth(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                        const int hbd)
{
    const int n = w < 8 ? 4 : 8;
    const __m128i c = _mm_set1_epi16((short)px_at(tl, 0, hbd)), c2 = _mm_add_epi16(c, c);
    for (int x = 0; x < w; x += n) {
        const __m128i top = ld_px(px_off(tl, 1 + x, hbd), n, hbd);
        const __m128i ldiff = _mm_abs_epi16(_mm_sub_epi16(top, c)); // |left - base|
        for (int y = 0; y < h; y++) {
            const __m128i left = _mm_set1_epi16((short)px_at(tl, -(1 + y), hbd));
            const __m128i tdiff = _mm_abs_epi16(_mm_sub_epi16(left, c)); // |top - base|
            const __m128i tldiff = _mm_abs_epi16(_mm_sub_epi16(_mm_add_epi16(top, left), c2));
            // left if ldiff <= tdiff and ldiff <= tldiff, else top if tdiff <= tldiff, else topleft
            const __m128i not_left = _mm_or_si128(_mm_cmpgt_epi16(ldiff, tdiff), _mm_cmpgt_epi16(ldiff, tldiff));
            const __m128i v = _mm_blendv_epi8(left, _mm_blendv_epi8(top, c, _mm_cmpgt_epi16(tdiff, tldiff)), not_left);
            st_px(row_px(dst, stride, y, x, hbd), v, n, hbd);
        }
    }
}

// mode: 0 both, 1 vertical (smooth_v), 2 horizontal (smooth_h)
SSE41 INLINE void smooth(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                         const int mode, const int hbd)
{
    const uint8_t *const wh = &av1_sm_weights[w], *const wv = &av1_sm_weights[h];
    const int right = px_at(tl, w, hbd), bottom = px_at(tl, -h, hbd);
    const int n = w < 8 ? 4 : 8;
    const __m128i vb = _mm_set1_epi16((short)bottom), r256 = _mm_set1_epi16(256);
    const __m128i round = _mm_set1_epi32(mode ? 128 : 256);
    for (int x = 0; x < w; x += n) {
        const __m128i top = ld_px(px_off(tl, 1 + x, hbd), n, hbd);
        const __m128i tb_lo = _mm_unpacklo_epi16(top, vb), tb_hi = _mm_unpackhi_epi16(top, vb); // with (wv, 256 - wv)
        const __m128i wx = _mm_cvtepu8_epi16(LDL(wh + x));
        const __m128i wx_lo = _mm_unpacklo_epi16(wx, _mm_sub_epi16(r256, wx)); // with (left, right)
        const __m128i wx_hi = _mm_unpackhi_epi16(wx, _mm_sub_epi16(r256, wx));
        for (int y = 0; y < h; y++) {
            const __m128i vw = _mm_set1_epi32(wv[y] | (256 - wv[y]) << 16);
            const __m128i lr = _mm_set1_epi32(px_at(tl, -(1 + y), hbd) | right << 16);
            __m128i lo = round, hi = round;
            if (mode != 2) {
                lo = _mm_add_epi32(lo, _mm_madd_epi16(tb_lo, vw));
                hi = _mm_add_epi32(hi, _mm_madd_epi16(tb_hi, vw));
            }
            if (mode != 1) {
                lo = _mm_add_epi32(lo, _mm_madd_epi16(wx_lo, lr));
                hi = _mm_add_epi32(hi, _mm_madd_epi16(wx_hi, lr));
            }
            const int sh = mode ? 8 : 9;
            st_px(row_px(dst, stride, y, x, hbd), _mm_packus_epi32(_mm_srli_epi32(lo, sh), _mm_srli_epi32(hi, sh)), n,
                  hbd);
        }
    }
}

// --- the directional zones' edges ---
static int get_filter_strength(const int wh, const int angle, const int is_sm)
{
    if (is_sm) {
        if (wh <= 8) {
            if (angle >= 64) return 2;
            if (angle >= 40) return 1;
        } else if (wh <= 16) {
            if (angle >= 48) return 2;
            if (angle >= 20) return 1;
        } else if (wh <= 24) {
            if (angle >= 4) return 3;
        } else {
            return 3;
        }
    } else {
        if (wh <= 8) {
            if (angle >= 56) return 1;
        } else if (wh <= 16) {
            if (angle >= 40) return 1;
        } else if (wh <= 24) {
            if (angle >= 32) return 3;
            if (angle >= 16) return 2;
            if (angle >= 8) return 1;
        } else if (wh <= 32) {
            if (angle >= 32) return 3;
            if (angle >= 4) return 2;
            return 1;
        } else {
            return 3;
        }
    }
    return 0;
}

static inline int get_upsample(const int wh, const int angle, const int is_sm)
{
    return angle < 40 && wh <= 16 >> is_sm;
}

// p[j] = in[iclip(j, from, to - 1)] for j = first .. end - 1, as the edge functions read their input; it may write
// up to p[end + 6]
SSE41 INLINE void pad_edge(uint16_t *const p, const int first, const int end, const void *const in, const int from,
                           const int to, const int hbd)
{
    const int lo = iclip(from, first, end), hi = iclip(to, lo, end);
    const __m128i vf = _mm_set1_epi16((short)px_at(in, from, hbd)), vt = _mm_set1_epi16((short)px_at(in, to - 1, hbd));
    for (int j = first; j < lo; j += 8)
        ST(p + j, vf); // what runs past lo is copied over next
    copy_px(p + lo, px_off(in, lo, hbd), hi - lo, hbd);
    for (int j = hi; j < end; j += 8)
        ST(p + j, vt);
}

// filter_edge into out[0 .. sz) (it may write up to out[sz + 6]): the input padded as the C reads it, then the
// 5-tap kernel eight at a time in unsigned 16-bit lanes (at most 16 * 4095 + 8), kept where the C filters
SSE41 static void filter_edge(uint16_t *const out, const int sz, const int lim_from, const int lim_to,
                              const void *const in, const int from, const int to, const int strength, const int hbd)
{
    static const uint8_t kernel[3][3] = { { 0, 4, 8 }, { 0, 5, 6 }, { 2, 4, 4 } };
    uint16_t pb[2 + 128 + 2 + 16];
    uint16_t *const p = pb + 2;
    pad_edge(p, -2, ((sz + 7) & ~7) + 2, in, from, to, hbd);
    const uint8_t *const k = kernel[strength - 1];
    const __m128i k0 = _mm_set1_epi16(k[0]), k1 = _mm_set1_epi16(k[1]), k2 = _mm_set1_epi16(k[2]);
    const __m128i r8 = _mm_set1_epi16(8), eight = _mm_set1_epi16(8);
    const int a = imax(0, imin(sz, lim_from)), b = imax(a, imin(lim_to, sz));
    const __m128i va = _mm_set1_epi16((short)a), vb = _mm_set1_epi16((short)b);
    __m128i idx = _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7);
    for (int i = 0; i < sz; i += 8, idx = _mm_add_epi16(idx, eight)) {
        const __m128i s0 = _mm_mullo_epi16(_mm_add_epi16(LD(p + i - 2), LD(p + i + 2)), k0);
        const __m128i s1 = _mm_mullo_epi16(_mm_add_epi16(LD(p + i - 1), LD(p + i + 1)), k1);
        const __m128i s2 = _mm_add_epi16(_mm_mullo_epi16(LD(p + i), k2), r8);
        const __m128i fl = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(s0, s1), s2), 4);
        const __m128i filtered = _mm_andnot_si128(_mm_cmpgt_epi16(va, idx), _mm_cmpgt_epi16(vb, idx)); // a <= i < b
        ST(out + i, _mm_blendv_epi8(LD(p + i), fl, filtered));
    }
}

// upsample_edge into out[0 .. 2 * hsz - 1) (hsz at most 17; it may write up to out[31]): the input padded as the C
// reads it, the (-1, 9, 9, -1) kernel in 32-bit lanes, and the pixels interleaved with the new values
SSE41 static void upsample_edge(uint16_t *const out, const int hsz, const void *const in, const int from, const int to,
                                const int hbd, const int pmax)
{
    uint16_t pb[1 + 16 + 2 + 8];
    uint16_t *const p = pb + 1;
    const int n = hsz - 1;
    pad_edge(p, -1, ((n + 7) & ~7) + 2, in, from, to, hbd);
    const __m128i k9 = _mm_set1_epi32(9 | 9 << 16), k1 = _mm_set1_epi32(-1), r8 = _mm_set1_epi32(8);
    const __m128i vmax = _mm_set1_epi16((short)pmax);
    for (int i = 0; i < n; i += 8) {
        const __m128i a = LD(p + i - 1), b = LD(p + i), c = LD(p + i + 1), d = LD(p + i + 2);
        const __m128i s0 = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(b, c), k9),
                                         _mm_madd_epi16(_mm_unpacklo_epi16(a, d), k1));
        const __m128i s1 = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(b, c), k9),
                                         _mm_madd_epi16(_mm_unpackhi_epi16(a, d), k1));
        const __m128i v = _mm_min_epu16(_mm_packus_epi32(_mm_srai_epi32(_mm_add_epi32(s0, r8), 4),
                                                         _mm_srai_epi32(_mm_add_epi32(s1, r8), 4)), vmax);
        ST(out + 2 * i, _mm_unpacklo_epi16(b, v));
        ST(out + 2 * i + 8, _mm_unpackhi_epi16(b, v));
    }
    out[2 * n] = p[n];
}

// (a * (64 - f) + b * f + 32) >> 6 for interleaved pairs (a, b), fp being (64 - f, f) in each 32-bit lane
SSE41 INLINE __m128i interp_pairs(const __m128i pairs, const __m128i fp)
{
    return _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(pairs, fp), _mm_set1_epi32(32)), 6);
}

// n (4 or 8) interpolated outputs from edge E at positions s, s + inc, ... (inc 1, or 2 for an upsampled edge,
// whose pairs are then adjacent)
SSE41 INLINE __m128i interp(const uint16_t *const E, const int s, const int inc, const __m128i fp, const int n)
{
    __m128i lo, hi;
    if (inc == 1) {
        const __m128i a = LD(E + s), b = LD(E + s + 1);
        lo = interp_pairs(_mm_unpacklo_epi16(a, b), fp);
        hi = n == 8 ? interp_pairs(_mm_unpackhi_epi16(a, b), fp) : lo;
    } else {
        lo = interp_pairs(LD(E + s), fp);
        hi = n == 8 ? interp_pairs(LD(E + s + 8), fp) : lo;
    }
    return _mm_packus_epi32(lo, hi);
}

INLINE __m128i frac_pair(const int f)
{
    return _mm_set1_epi32((64 - f) | f << 16);
}

// The 4x4 transpose of the low four 16-bit lanes of r0 .. r3, into o0 .. o3
SSE41 INLINE void transpose4(const __m128i r0, const __m128i r1, const __m128i r2, const __m128i r3, __m128i *const o)
{
    const __m128i a = _mm_unpacklo_epi16(r0, r1), b = _mm_unpacklo_epi16(r2, r3);
    const __m128i c = _mm_unpacklo_epi32(a, b), d = _mm_unpackhi_epi32(a, b);
    o[0] = c;
    o[1] = _mm_unpackhi_epi64(c, c);
    o[2] = d;
    o[3] = _mm_unpackhi_epi64(d, d);
}

// --- zone 1 (above 0 and below 90 degrees): along the top edge ---
SSE41 INLINE void z1(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                     int angle, const int hbd, const int pmax)
{
    const int is_sm = (angle >> 9) & 1, ef = angle >> 10;
    angle &= 511;
    int dx = av1_dr_intra_derivative[angle >> 1];
    uint16_t E[128 + 32];
    int max_base_x;
    const int up = ef ? get_upsample(w + h, 90 - angle, is_sm) : 0;
    if (up) {
        upsample_edge(E, w + h, px_off(tl, 1, hbd), -1, w + imin(w, h), hbd, pmax);
        max_base_x = 2 * (w + h) - 2;
        dx <<= 1;
    } else {
        const int fs = ef ? get_filter_strength(w + h, 90 - angle, is_sm) : 0;
        if (fs) {
            filter_edge(E, w + h, 0, w + h, px_off(tl, 1, hbd), -1, w + imin(w, h), fs, hbd);
            max_base_x = w + h - 1;
        } else {
            copy_px(E, px_off(tl, 1, hbd), w + imin(w, h), hbd);
            max_base_x = w + imin(w, h) - 1;
        }
    }
    const int inc = 1 + up, n = w < 8 ? 4 : 8;
    const __m128i last = _mm_set1_epi16((short)E[max_base_x]);
    for (int i = 1; i <= 24; i += 8)
        ST(E + max_base_x + i, last);
    for (int y = 0, xpos = dx; y < h; y++, xpos += dx) {
        const int base = xpos >> 6;
        const __m128i fp = frac_pair(xpos & 0x3E);
        for (int x = 0; x < w; x += n) {
            const int s = base + x * inc;
            st_px(row_px(dst, stride, y, x, hbd), s < max_base_x ? interp(E, s, inc, fp, n) : last, n, hbd);
        }
    }
}

// --- zone 3 (above 180 degrees): along the left edge, a column at a time, then transposed ---
SSE41 INLINE void z3(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                     int angle, const int hbd, const int pmax)
{
    const int is_sm = (angle >> 9) & 1, ef = angle >> 10;
    angle &= 511;
    int dy = av1_dr_intra_derivative[(270 - angle) >> 1];
    // the edge in memory order (after 8 entries its reversal reads), then from the corner down (the C's left[-k])
    uint16_t fb[8 + 128 + 16], L[128 + 40], *const F = fb + 8;
    int max_base_y;
    const int up = ef ? get_upsample(w + h, angle - 180, is_sm) : 0;
    if (up) {
        upsample_edge(F, w + h, px_off(tl, -(w + h), hbd), imax(w - h, 0), w + h + 1, hbd, pmax);
        max_base_y = 2 * (w + h) - 2;
        dy <<= 1;
    } else {
        const int fs = ef ? get_filter_strength(w + h, angle - 180, is_sm) : 0;
        if (fs) {
            filter_edge(F, w + h, 0, w + h, px_off(tl, -(w + h), hbd), imax(w - h, 0), w + h + 1, fs, hbd);
            max_base_y = w + h - 1;
        } else {
            max_base_y = h + imin(w, h) - 1;
            copy_px(F, px_off(tl, -(max_base_y + 1), hbd), max_base_y + 1, hbd);
        }
    }
    const __m128i rev = _mm_setr_epi8(14, 15, 12, 13, 10, 11, 8, 9, 6, 7, 4, 5, 2, 3, 0, 1);
    for (int k = 0; k <= max_base_y; k += 8)
        ST(L + k, _mm_shuffle_epi8(LD(F + max_base_y - 7 - k), rev));
    const __m128i last = _mm_set1_epi16((short)L[max_base_y]);
    for (int i = 1; i <= 24; i += 8)
        ST(L + max_base_y + i, last);
    // Four columns at a time (as rows of C4, which stays small enough to need no stack probe), then transposed
    uint16_t C4[4 * 64];
    const int inc = 1 + up, n = h < 8 ? 4 : 8;
    for (int x = 0; x < w; x += 4) {
        for (int i = 0; i < 4; i++) {
            const int ypos = (x + i + 1) * dy, base = ypos >> 6;
            const __m128i fp = frac_pair(ypos & 0x3E);
            for (int y = 0; y < h; y += n) {
                const int s = base + y * inc;
                const __m128i v = s < max_base_y ? interp(L, s, inc, fp, n) : last;
                if (n == 4)
                    STL(C4 + i * 64 + y, v);
                else
                    ST(C4 + i * 64 + y, v);
            }
        }
        for (int y = 0; y < h; y += 4) {
            __m128i o[4];
            transpose4(LDL(C4 + y), LDL(C4 + 64 + y), LDL(C4 + 128 + y), LDL(C4 + 192 + y), o);
            for (int i = 0; i < 4; i++)
                st_px(row_px(dst, stride, y + i, x, hbd), o[i], 4, hbd);
        }
    }
}

// --- zone 2 (between 90 and 180 degrees): from the top edge or the left one ---
SSE41 INLINE void z2(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                     int angle, const int max_width, const int max_height, const int hbd, const int pmax)
{
    const int is_sm = (angle >> 9) & 1, ef = angle >> 10;
    angle &= 511;
    int dy = av1_dr_intra_derivative[(angle - 90) >> 1], dx = av1_dr_intra_derivative[(180 - angle) >> 1];
    const int ul = ef ? get_upsample(w + h, 180 - angle, is_sm) : 0;
    const int ua = ef ? get_upsample(w + h, angle - 90, is_sm) : 0;
    // The C's topleft[0 ..] (the corner, then the top), after 16 entries that chunks starting left of it read
    uint16_t tb[16 + 2 * 64 + 1 + 16], *const T = tb + 16;
    // The C's topleft[-(h << ul) .. -1], in memory order (after 8 entries that its reversal reads)
    uint16_t eb[8 + 2 * 64 + 1 + 8], *const E = eb + 8;
    if (ua) {
        upsample_edge(T, w + 1, tl, 0, w + 1, hbd, pmax);
        dx <<= 1;
    } else {
        const int fs = ef ? get_filter_strength(w + h, angle - 90, is_sm) : 0;
        if (fs)
            filter_edge(T + 1, w, 0, max_width, px_off(tl, 1, hbd), -1, w, fs, hbd);
        else
            copy_px(T + 1, px_off(tl, 1, hbd), w, hbd);
    }
    const int nl = h << ul;
    if (ul) {
        upsample_edge(E, h + 1, px_off(tl, -h, hbd), 0, h + 1, hbd, pmax);
        dy <<= 1;
    } else {
        const int fs = ef ? get_filter_strength(w + h, 180 - angle, is_sm) : 0;
        if (fs)
            filter_edge(E, h, h - max_height, h, px_off(tl, -h, hbd), 0, h + 1, fs, hbd);
        else
            copy_px(E, px_off(tl, -h, hbd), h, hbd);
    }
    T[0] = (uint16_t)px_at(tl, 0, hbd);

    // The C's left[-k] (left = &topleft[-(1 + ul)]) at Lf[k + 2] for k = -(1 + ul) .. nl - 1 - ul: the corner, then
    // E backwards. The entries around them (16 before, some after) are read only by lanes that take the top edge.
    uint16_t lb[16 + 2 * 64 + 2 + 32], *const Lf = lb + 16;
    const __m128i rev = _mm_setr_epi8(14, 15, 12, 13, 10, 11, 8, 9, 6, 7, 4, 5, 2, 3, 0, 1);
    for (int m = 0; m < nl; m += 8)
        ST(Lf + 2 - ul + m, _mm_shuffle_epi8(LD(E + nl - 8 - m), rev));
    Lf[1 - ul] = T[0];

    // How many pixels of each row come from the left: those where the C's base_x is negative
    const int inc_x = 1 + ua;
    int x0[64];
    for (int y = 0; y < h; y++) {
        const int bx = (((1 + ua) << 6) - (y + 1) * dx) >> 6;
        x0[y] = bx >= 0 ? 0 : imin(w, ua ? (1 - bx) >> 1 : -bx);
    }

    // A strip of 4 or 8 rows at a time (its buffers small enough to need no stack probe). First its left part a
    // column at a time, as rows of S: along a column the C's base_y steps by 1 + ul and frac_y stays the same. Then
    // that transposed into R, and the rows: the top part, blended with R where the row starts from the left.
    uint16_t S[64 * 8], R[8 * 64];
    const int n_y = h < 8 ? 4 : 8, inc_y = 1 + ul, n = w < 8 ? 4 : 8;
    const __m128i lane = _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7);
    for (int y0 = 0; y0 < h; y0 += n_y) {
        for (int x = 0; x < x0[y0 + n_y - 1]; x++) { // the columns some row of the strip takes from the left
            const int c = -(x + 1) * dy;
            const __m128i v = interp(Lf, (y0 << ul) + (c >> 6) + 2, inc_y, frac_pair(c & 0x3E), n_y);
            if (n_y == 4)
                STL(S + x * 8, v);
            else
                ST(S + x * 8, v);
        }
        for (int yy = 0; yy < n_y; yy += 4)
            for (int x = 0; x < x0[y0 + yy + 3]; x += 4) {
                __m128i o[4];
                transpose4(LDL(S + x * 8 + yy), LDL(S + (x + 1) * 8 + yy), LDL(S + (x + 2) * 8 + yy),
                           LDL(S + (x + 3) * 8 + yy), o);
                for (int i = 0; i < 4; i++)
                    STL(R + (yy + i) * 64 + x, o[i]);
            }
        for (int y = y0; y < y0 + n_y; y++) {
            const int xpos = ((1 + ua) << 6) - (y + 1) * dx, bx = xpos >> 6, xl = x0[y];
            const __m128i fp = frac_pair(xpos & 0x3E);
            for (int x = 0; x < w; x += n) {
                const uint16_t *const lp = R + (y - y0) * 64 + x;
                __m128i v;
                if (x + n <= xl) {
                    v = n == 4 ? LDL(lp) : LD(lp);
                } else {
                    v = interp(T, bx + x * inc_x, inc_x, fp, n);
                    if (x < xl)
                        v = _mm_blendv_epi8(v, n == 4 ? LDL(lp) : LD(lp),
                                            _mm_cmpgt_epi16(_mm_set1_epi16((short)(xl - x)), lane));
                }
                st_px(row_px(dst, stride, y, x, hbd), v, n, hbd);
            }
        }
    }
}

// --- the recursive filter (up to 32x32), a 4x2 block at a time ---
SSE41 INLINE void filter_pred(void *const dst, const ptrdiff_t stride, const void *const tl, const int w, const int h,
                              int filt_idx, const int hbd, const int pmax)
{
    filt_idx &= 511;
    const int8_t *const f = av1_filter_intra_taps[filt_idx];
    // The taps of inputs (2g, 2g + 1) for outputs 0 .. 3 (row 0) and 4 .. 7 (row 1), as pmaddwd pairs
    __m128i K[4][2];
    for (int g = 0; g < 4; g++)
        for (int half = 0; half < 2; half++) {
            int16_t t[8];
            for (int o = 0; o < 4; o++) {
                t[2 * o] = f[2 * g * 8 + o + 4 * half];
                t[2 * o + 1] = (int16_t)(g < 3 ? f[(2 * g + 1) * 8 + o + 4 * half] : 0);
            }
            K[g][half] = LD(t);
        }
    const __m128i r8 = _mm_set1_epi32(8), vmax = _mm_set1_epi16((short)pmax);
    // the last column of a block's outputs (row 0's in lane 3, row 1's in lane 7) as the next block's p5 and p6
    const __m128i to_left = _mm_setr_epi8(-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 6, 7, 14, 15, -1, -1);
    for (int y = 0; y < h; y += 2) {
        const void *const top = y ? row_px(dst, stride, y - 1, 0, hbd) : px_off(tl, 1, hbd);
        char *const d0 = row_px(dst, stride, y, 0, hbd), *const d1 = d0 + stride;
        __m128i left = _mm_insert_epi16(_mm_insert_epi16(_mm_setzero_si128(), px_at(tl, -(y + 1), hbd), 5),
                                        px_at(tl, -(y + 2), hbd), 6);
        for (int x = 0; x < w; x += 4) {
            const int p0 = x ? px_at(top, x - 1, hbd) : px_at(tl, -y, hbd);
            // p0 .. p6 and a zero
            const __m128i P = _mm_or_si128(
                _mm_insert_epi16(_mm_slli_si128(ld_px(px_off(top, x, hbd), 4, hbd), 2), p0, 0), left);
            const __m128i q0 = _mm_shuffle_epi32(P, 0x00), q1 = _mm_shuffle_epi32(P, 0x55);
            const __m128i q2 = _mm_shuffle_epi32(P, 0xaa), q3 = _mm_shuffle_epi32(P, 0xff);
            const __m128i a0 = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(q0, K[0][0]), _mm_madd_epi16(q1, K[1][0])),
                                             _mm_add_epi32(_mm_madd_epi16(q2, K[2][0]), _mm_madd_epi16(q3, K[3][0])));
            const __m128i a1 = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(q0, K[0][1]), _mm_madd_epi16(q1, K[1][1])),
                                             _mm_add_epi32(_mm_madd_epi16(q2, K[2][1]), _mm_madd_epi16(q3, K[3][1])));
            const __m128i out = _mm_min_epu16(_mm_packus_epi32(_mm_srai_epi32(_mm_add_epi32(a0, r8), 4),
                                                               _mm_srai_epi32(_mm_add_epi32(a1, r8), 4)), vmax);
            st_px(d0 + (x << hbd), out, 4, hbd);
            st_px(d1 + (x << hbd), _mm_unpackhi_epi64(out, out), 4, hbd);
            left = _mm_shuffle_epi8(out, to_left);
        }
    }
}

// --- chroma from luma ---
SSE41 INLINE void cfl_pred(void *const dst, const ptrdiff_t stride, const int w, const int h, const int dc,
                           const int16_t *ac, const int alpha, const int hbd, const int pmax)
{
    const __m128i va = _mm_set1_epi16((short)alpha), vdc = _mm_set1_epi32(dc), r32 = _mm_set1_epi32(32);
    const __m128i vmax = _mm_set1_epi32(pmax), z = _mm_setzero_si128();
    const int n = w < 8 ? 4 : 8;
    for (int y = 0; y < h; y++, ac += w)
        for (int x = 0; x < w; x += n) {
            const __m128i a = n == 4 ? LDL(ac + x) : LD(ac + x);
            const __m128i pl = _mm_mullo_epi16(a, va), ph = _mm_mulhi_epi16(a, va);
            __m128i d0 = _mm_unpacklo_epi16(pl, ph), d1 = _mm_unpackhi_epi16(pl, ph); // alpha * ac
            d0 = _mm_add_epi32(vdc, _mm_sign_epi32(_mm_srli_epi32(_mm_add_epi32(_mm_abs_epi32(d0), r32), 6), d0));
            d1 = _mm_add_epi32(vdc, _mm_sign_epi32(_mm_srli_epi32(_mm_add_epi32(_mm_abs_epi32(d1), r32), 6), d1));
            d0 = _mm_min_epi32(_mm_max_epi32(d0, z), vmax);
            d1 = _mm_min_epi32(_mm_max_epi32(d1, z), vmax);
            st_px(row_px(dst, stride, y, x, hbd), _mm_packus_epi32(d0, d1), n, hbd);
        }
}

// cfl_ac_c: the subsampled luma (as a sum scaled to 8 times a pixel), padded right and down, less its average
SSE41 INLINE void cfl_ac(int16_t *const ac0, const void *const ypx0, const ptrdiff_t stride, const int w_pad,
                         const int h_pad, const int cw, const int ch, const int ss_hor, const int ss_ver, const int hbd)
{
    const int wv = cw - 4 * w_pad, hv = ch - 4 * h_pad, shift = 1 + !ss_ver + !ss_hor;
    int16_t *ac = ac0;
    const char *ypx = ypx0;
    for (int y = 0; y < hv; y++, ac += cw, ypx += stride << ss_ver) {
        int x = 0;
        for (; x < wv; x += 4) {
            const int n = wv - x >= 8 ? 8 : 4;
            __m128i v;
            if (ss_hor) {
                __m128i a = ld_px(px_off(ypx, 2 * x, hbd), 8, hbd);
                __m128i b = n == 8 ? ld_px(px_off(ypx, 2 * x + 8, hbd), 8, hbd) : a;
                if (ss_ver) {
                    a = _mm_add_epi16(a, ld_px(px_off(ypx + stride, 2 * x, hbd), 8, hbd));
                    if (n == 8)
                        b = _mm_add_epi16(b, ld_px(px_off(ypx + stride, 2 * x + 8, hbd), 8, hbd));
                }
                v = _mm_hadd_epi16(a, b);
            } else {
                v = ld_px(px_off(ypx, x, hbd), n, hbd);
            }
            v = _mm_slli_epi16(v, shift);
            if (n == 8) {
                ST(ac + x, v);
                x += 4;
            } else {
                STL(ac + x, v);
            }
        }
        const __m128i last = _mm_set1_epi16(ac[wv - 1]);
        for (; x < cw; x += 4)
            STL(ac + x, last);
    }
    for (int y = hv; y < ch; y++, ac += cw)
        memcpy(ac, ac - cw, (size_t)cw * 2);

    const int log2sz = ctz(cw) + ctz(ch), n = cw * ch;
    __m128i acc = _mm_setzero_si128();
    for (int i = 0; i < n; i += 8)
        acc = _mm_add_epi32(acc, _mm_madd_epi16(LD(ac0 + i), _mm_set1_epi16(1)));
    acc = _mm_add_epi32(acc, _mm_shuffle_epi32(acc, 0x4e));
    acc = _mm_add_epi32(acc, _mm_shuffle_epi32(acc, 0xb1));
    const int sum = (_mm_cvtsi128_si32(acc) + ((1 << log2sz) >> 1)) >> log2sz;
    const __m128i vs = _mm_set1_epi16((short)sum);
    for (int i = 0; i < n; i += 8)
        ST(ac0 + i, _mm_sub_epi16(LD(ac0 + i), vs));
}

// --- palette: two indices to a byte, looked up eight at a time ---
SSE41 INLINE void pal_pred(void *const dst, const ptrdiff_t stride, const void *const pal, const uint8_t *idx,
                           const int w, const int h, const int hbd)
{
    const __m128i P = hbd ? LD(pal) : LDL(pal), m = _mm_set1_epi8(0x0f), one = _mm_set1_epi8(1);
    const int n = w < 8 ? 4 : 8;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x += n, idx += n / 2) {
            int32_t b4 = 0;
            memcpy(&b4, idx, (size_t)n / 2);
            const __m128i b = _mm_cvtsi32_si128(b4);
            const __m128i i8 = _mm_unpacklo_epi8(_mm_and_si128(b, m), _mm_and_si128(_mm_srli_epi16(b, 4), m));
            char *const d = row_px(dst, stride, y, x, hbd);
            if (hbd) {
                const __m128i i2 = _mm_add_epi8(i8, i8);
                st_px(d, _mm_shuffle_epi8(P, _mm_unpacklo_epi8(i2, _mm_add_epi8(i2, one))), n, 1);
            } else {
                const __m128i v = _mm_shuffle_epi8(P, i8);
                if (n == 4) {
                    const int32_t x4 = _mm_cvtsi128_si32(v);
                    memcpy(d, &x4, 4);
                } else {
                    STL(d, v);
                }
            }
        }
}

// --- the functions at each depth ---
#define ANGULAR(name, call)                                                                                          \
    SSE41 static void name##_8bpc_sse41(uint8_t *dst, ptrdiff_t stride, const uint8_t *tl, int w, int h, int a,       \
                                        int mw, int mh)                                                              \
    {                                                                                                                \
        const int hbd = 0, pmax = 255;                                                                               \
        (void)pmax;                                                                                                  \
        call;                                                                                                        \
    }                                                                                                                \
    SSE41 static void name##_16bpc_sse41(uint16_t *dst, ptrdiff_t stride, const uint16_t *tl, int w, int h, int a,   \
                                         int mw, int mh, int bitdepth_max)                                           \
    {                                                                                                                \
        const int hbd = 1, pmax = bitdepth_max;                                                                      \
        (void)pmax;                                                                                                  \
        call;                                                                                                        \
    }

ANGULAR(ipred_dc, splat(dst, stride, w, h, (int)dc_both(tl, w, h, hbd), hbd))
ANGULAR(ipred_dc_128, splat(dst, stride, w, h, (pmax + 1) >> 1, hbd))
ANGULAR(ipred_dc_top, splat(dst, stride, w, h, (int)dc_top(tl, w, hbd), hbd))
ANGULAR(ipred_dc_left, splat(dst, stride, w, h, (int)dc_left(tl, h, hbd), hbd))
ANGULAR(ipred_h, pred_h(dst, stride, tl, w, h, hbd))
ANGULAR(ipred_v, pred_v(dst, stride, tl, w, h, hbd))
ANGULAR(ipred_paeth, paeth(dst, stride, tl, w, h, hbd))
ANGULAR(ipred_smooth, smooth(dst, stride, tl, w, h, 0, hbd))
ANGULAR(ipred_smooth_v, smooth(dst, stride, tl, w, h, 1, hbd))
ANGULAR(ipred_smooth_h, smooth(dst, stride, tl, w, h, 2, hbd))
ANGULAR(ipred_z1, z1(dst, stride, tl, w, h, a, hbd, pmax))
ANGULAR(ipred_z2, z2(dst, stride, tl, w, h, a, mw, mh, hbd, pmax))
ANGULAR(ipred_z3, z3(dst, stride, tl, w, h, a, hbd, pmax))
ANGULAR(ipred_filter, filter_pred(dst, stride, tl, w, h, a, hbd, pmax))

#define CFL_PRED(name, dc)                                                                                           \
    SSE41 static void name##_8bpc_sse41(uint8_t *dst, ptrdiff_t stride, const uint8_t *tl, int w, int h,            \
                                        const int16_t *ac, int alpha)                                                \
    {                                                                                                                \
        const int hbd = 0, pmax = 255;                                                                               \
        cfl_pred(dst, stride, w, h, (int)(dc), ac, alpha, hbd, pmax);                                                \
    }                                                                                                                \
    SSE41 static void name##_16bpc_sse41(uint16_t *dst, ptrdiff_t stride, const uint16_t *tl, int w, int h,         \
                                         const int16_t *ac, int alpha, int bitdepth_max)                             \
    {                                                                                                                \
        const int hbd = 1, pmax = bitdepth_max;                                                                      \
        cfl_pred(dst, stride, w, h, (int)(dc), ac, alpha, hbd, pmax);                                                \
    }

CFL_PRED(ipred_cfl, dc_both(tl, w, h, hbd))
CFL_PRED(ipred_cfl_128, (pmax + 1) >> 1)
CFL_PRED(ipred_cfl_top, dc_top(tl, w, hbd))
CFL_PRED(ipred_cfl_left, dc_left(tl, h, hbd))

#define CFL_AC(fmt, ss_hor, ss_ver)                                                                                  \
    SSE41 static void cfl_ac_##fmt##_8bpc_sse41(int16_t *ac, const uint8_t *y, ptrdiff_t stride, int w_pad,          \
                                                int h_pad, int cw, int ch)                                           \
    {                                                                                                                \
        cfl_ac(ac, y, stride, w_pad, h_pad, cw, ch, ss_hor, ss_ver, 0);                                              \
    }                                                                                                                \
    SSE41 static void cfl_ac_##fmt##_16bpc_sse41(int16_t *ac, const uint16_t *y, ptrdiff_t stride, int w_pad,        \
                                                 int h_pad, int cw, int ch)                                          \
    {                                                                                                                \
        cfl_ac(ac, y, stride, w_pad, h_pad, cw, ch, ss_hor, ss_ver, 1);                                              \
    }

CFL_AC(420, 1, 1)
CFL_AC(422, 1, 0)
CFL_AC(444, 0, 0)

SSE41 static void pal_pred_8bpc_sse41(uint8_t *dst, ptrdiff_t stride, const uint8_t *pal, const uint8_t *idx, int w,
                                      int h)
{
    pal_pred(dst, stride, pal, idx, w, h, 0);
}

SSE41 static void pal_pred_16bpc_sse41(uint16_t *dst, ptrdiff_t stride, const uint16_t *pal, const uint8_t *idx,
                                       int w, int h)
{
    pal_pred(dst, stride, pal, idx, w, h, 1);
}

// Av1IntraPredDSPContext, whichever bit depth's
typedef void (*any_ipred_fn)(void);
typedef struct IpredTable {
    any_ipred_fn intra_pred[N_IMPL_INTRA_PRED_MODES];
    any_ipred_fn cfl_ac[3];
    any_ipred_fn cfl_pred[DC_128_PRED + 1];
    any_ipred_fn pal_pred;
} IpredTable;

#define ASSIGN(c, bpc)                                                                                               \
    do {                                                                                                             \
        c->intra_pred[DC_PRED] = (any_ipred_fn)ipred_dc_##bpc##_sse41;                                               \
        c->intra_pred[DC_128_PRED] = (any_ipred_fn)ipred_dc_128_##bpc##_sse41;                                       \
        c->intra_pred[TOP_DC_PRED] = (any_ipred_fn)ipred_dc_top_##bpc##_sse41;                                       \
        c->intra_pred[LEFT_DC_PRED] = (any_ipred_fn)ipred_dc_left_##bpc##_sse41;                                     \
        c->intra_pred[HOR_PRED] = (any_ipred_fn)ipred_h_##bpc##_sse41;                                               \
        c->intra_pred[VERT_PRED] = (any_ipred_fn)ipred_v_##bpc##_sse41;                                              \
        c->intra_pred[PAETH_PRED] = (any_ipred_fn)ipred_paeth_##bpc##_sse41;                                         \
        c->intra_pred[SMOOTH_PRED] = (any_ipred_fn)ipred_smooth_##bpc##_sse41;                                       \
        c->intra_pred[SMOOTH_V_PRED] = (any_ipred_fn)ipred_smooth_v_##bpc##_sse41;                                   \
        c->intra_pred[SMOOTH_H_PRED] = (any_ipred_fn)ipred_smooth_h_##bpc##_sse41;                                   \
        c->intra_pred[Z1_PRED] = (any_ipred_fn)ipred_z1_##bpc##_sse41;                                               \
        c->intra_pred[Z2_PRED] = (any_ipred_fn)ipred_z2_##bpc##_sse41;                                               \
        c->intra_pred[Z3_PRED] = (any_ipred_fn)ipred_z3_##bpc##_sse41;                                               \
        c->intra_pred[FILTER_PRED] = (any_ipred_fn)ipred_filter_##bpc##_sse41;                                       \
        c->cfl_ac[AV1_PIXEL_LAYOUT_I420 - 1] = (any_ipred_fn)cfl_ac_420_##bpc##_sse41;                               \
        c->cfl_ac[AV1_PIXEL_LAYOUT_I422 - 1] = (any_ipred_fn)cfl_ac_422_##bpc##_sse41;                               \
        c->cfl_ac[AV1_PIXEL_LAYOUT_I444 - 1] = (any_ipred_fn)cfl_ac_444_##bpc##_sse41;                               \
        c->cfl_pred[DC_PRED] = (any_ipred_fn)ipred_cfl_##bpc##_sse41;                                                \
        c->cfl_pred[DC_128_PRED] = (any_ipred_fn)ipred_cfl_128_##bpc##_sse41;                                        \
        c->cfl_pred[TOP_DC_PRED] = (any_ipred_fn)ipred_cfl_top_##bpc##_sse41;                                        \
        c->cfl_pred[LEFT_DC_PRED] = (any_ipred_fn)ipred_cfl_left_##bpc##_sse41;                                      \
        c->pal_pred = (any_ipred_fn)pal_pred_##bpc##_sse41;                                                          \
    } while (0)

COLD void av1_intra_pred_dsp_init_x86_8bpc(void *const ctx)
{
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    IpredTable *const c = ctx;
    ASSIGN(c, 8bpc);
}

COLD void av1_intra_pred_dsp_init_x86_16bpc(void *const ctx)
{
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    IpredTable *const c = ctx;
    ASSIGN(c, 16bpc);
}
