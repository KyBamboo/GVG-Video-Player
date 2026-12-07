// SPDX-License-Identifier: BSD-2-Clause
// x86_comp.c - GVG Player: AV1 compound prediction and blending (dav1d 1.5.4
// src/mc_tmpl.c, BSD 2-Clause, notice below) in SSE4.1, at every bit depth:
// the average, the weighted average and the masked blend of two inter
// predictions, the blend that makes its own mask from their difference
// (w_mask, with the mask at 4:4:4, 4:2:2 or 4:2:0), and the blends of a
// prediction into the picture (inter-intra's, and OBMC's vertical and
// horizontal ones).
//
// The two predictions are prep's 16-bit intermediates. Each weighted sum is
// the C's, in 32 bits (pmaddwd of the pair of intermediates against their pair
// of weights); the plain average adds them with saturation, which only changes
// a sum whose result is clipped to 0 or the maximum anyway, and rounds with
// pmulhrsw. So all of them are exact for any 16-bit input, not only for what
// prep produces. The blends into the picture (pixels against weights up to
// 64) fit 16 bits at 8 bits (pmaddubsw) and take 32 above.
//
// Blocks 8 or fewer wide work through their intermediates 16 at a time, which
// is 4 rows of 4 or 2 of 8, since a block's intermediates are contiguous.
// OBMC's vertical blend weights a block's columns with a row of av1_obmc_masks
// whose last quarter is 0, so it blends the whole row: those pixels come out
// unchanged, as the C leaves them.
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

#define BITDEPTH 8
#include "bitdepth.h"
#include "cpu.h"
#include "levels.h"
#include "mc.h"
#include "tables.h"

#define SSE41 __attribute__((target("sse4.1")))
#define INLINE static inline __attribute__((always_inline))
#define LD(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define LDL(p) _mm_loadl_epi64((const __m128i *)(const void *)(p))
#define ST(p, v) _mm_storeu_si128((__m128i *)(void *)(p), v)
#define STL(p, v) _mm_storel_epi64((__m128i *)(void *)(p), v)
#define STH(p, v) _mm_storeh_pd((double *)(void *)(p), _mm_castsi128_pd(v))

enum { AVG, W_AVG, MASK };

// prep's intermediate_bits
INLINE int ibits(const int hbd, const int bitdepth_max)
{
    return hbd ? __builtin_clz((unsigned)bitdepth_max) - 18 : 4;
}

INLINE void st4(void *const p, const int v)
{
    memcpy(p, &v, 4);
}

INLINE int ld4(const void *const p)
{
    int v;
    memcpy(&v, p, 4);
    return v;
}

// --- avg, w_avg, mask ---

// Eight results (before clipping) from intermediates i..i+7: for avg, k0 is
// the rounding multiplier and k1 the bias's share; for the others, k0 the
// weight pairs (w_avg) or 64 (mask), k1 the rounding and k2 the shift
SSE41 INLINE __m128i comp8(const int op, const int16_t *const t1, const int16_t *const t2, const uint8_t *const m,
                           const int i, const __m128i k0, const __m128i k1, const __m128i k2)
{
    const __m128i a = LD(t1 + i), b = LD(t2 + i);
    if (op == AVG)
        return _mm_add_epi16(_mm_mulhrs_epi16(_mm_adds_epi16(a, b), k0), k1);
    __m128i wl = k0, wh = k0;
    if (op == MASK) {
        const __m128i mv = _mm_cvtepu8_epi16(LDL(m + i)), mi = _mm_sub_epi16(k0, mv);
        wl = _mm_unpacklo_epi16(mv, mi);
        wh = _mm_unpackhi_epi16(mv, mi);
    }
    const __m128i lo = _mm_sra_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(a, b), wl), k1), k2);
    const __m128i hi = _mm_sra_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(a, b), wh), k1), k2);
    return _mm_packs_epi32(lo, hi);
}

// Clips and stores 16 results (two vectors of eight): 4 rows of 4 (w 4), 2 rows of 8 (w 8), or 16 of a row
SSE41 INLINE void put16(char *const d, const ptrdiff_t stride, __m128i v0, __m128i v1, const int w, const int hbd,
                        const __m128i pmax)
{
    if (!hbd) {
        const __m128i p = _mm_packus_epi16(v0, v1);
        if (w == 4) {
            st4(d, _mm_cvtsi128_si32(p));
            st4(d + stride, _mm_extract_epi32(p, 1));
            st4(d + 2 * stride, _mm_extract_epi32(p, 2));
            st4(d + 3 * stride, _mm_extract_epi32(p, 3));
        } else if (w == 8) {
            STL(d, p);
            STH(d + stride, p);
        } else {
            ST(d, p);
        }
        return;
    }
    const __m128i z = _mm_setzero_si128();
    v0 = _mm_min_epi16(_mm_max_epi16(v0, z), pmax);
    v1 = _mm_min_epi16(_mm_max_epi16(v1, z), pmax);
    if (w == 4) {
        STL(d, v0);
        STH(d + stride, v0);
        STL(d + 2 * stride, v1);
        STH(d + 3 * stride, v1);
    } else if (w == 8) {
        ST(d, v0);
        ST(d + stride, v1);
    } else {
        ST(d, v0);
        ST(d + 16, v1);
    }
}

SSE41 INLINE void comp(const int op, void *const dst, const ptrdiff_t stride, const int16_t *t1, const int16_t *t2,
                       const int w, const int h, const uint8_t *m, const int weight, const int hbd,
                       const int bitdepth_max)
{
    const int ib = ibits(hbd, bitdepth_max);
    __m128i k0, k1, k2 = _mm_setzero_si128();
    if (op == AVG) {
        // (t1 + t2 + (1 << ib) + 2 * PREP_BIAS) >> (ib + 1), the bias's part a whole number
        k0 = _mm_set1_epi16((short)(1 << (14 - ib)));
        k1 = _mm_set1_epi16((short)(hbd ? 16384 >> (ib + 1) : 0));
    } else if (op == W_AVG) {
        k0 = _mm_set1_epi32((int)(((unsigned)weight & 0xffff) | (unsigned)(16 - weight) << 16));
        k1 = _mm_set1_epi32((8 << ib) + (hbd ? 8192 * 16 : 0));
        k2 = _mm_cvtsi32_si128(ib + 4);
    } else {
        k0 = _mm_set1_epi16(64);
        k1 = _mm_set1_epi32((32 << ib) + (hbd ? 8192 * 64 : 0));
        k2 = _mm_cvtsi32_si128(ib + 6);
    }
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max);
    char *d = dst;
    if (w == 4) {
        for (int i = 0; i < 4 * h; i += 16, d += 4 * stride)
            put16(d, stride, comp8(op, t1, t2, m, i, k0, k1, k2), comp8(op, t1, t2, m, i + 8, k0, k1, k2), 4, hbd,
                  pmax);
    } else if (w == 8) {
        for (int i = 0; i < 8 * h; i += 16, d += 2 * stride)
            put16(d, stride, comp8(op, t1, t2, m, i, k0, k1, k2), comp8(op, t1, t2, m, i + 8, k0, k1, k2), 8, hbd,
                  pmax);
    } else {
        for (int y = 0; y < h; y++, d += stride, t1 += w, t2 += w, m += op == MASK ? w : 0)
            for (int x = 0; x < w; x += 16)
                put16(d + (x << hbd), stride, comp8(op, t1, t2, m, x, k0, k1, k2),
                      comp8(op, t1, t2, m, x + 8, k0, k1, k2), 16, hbd, pmax);
    }
}

// --- w_mask ---

// Eight results (before clipping) from intermediates i..i+7, and their mask
// values (into *mv): min(38 + (|t1 - t2| + rnd) >> sh, 64). The difference is
// taken with saturation, which only changes it where the mask is 64 anyway.
SSE41 INLINE __m128i wmask8(const int16_t *const t1, const int16_t *const t2, const int i, const int hbd,
                            const __m128i rnd, const __m128i sh, __m128i *const mv)
{
    const __m128i a = LD(t1 + i), b = LD(t2 + i), c64 = _mm_set1_epi16(64);
    const __m128i d = _mm_add_epi16(_mm_abs_epi16(_mm_subs_epi16(a, b)), _mm_set1_epi16(hbd ? 32 : 8));
    const __m128i m = _mm_min_epi16(_mm_add_epi16(hbd ? _mm_srli_epi16(d, 10) : _mm_srli_epi16(d, 8),
                                                  _mm_set1_epi16(38)), c64);
    *mv = m;
    const __m128i mi = _mm_sub_epi16(c64, m);
    const __m128i lo = _mm_sra_epi32(
        _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(a, b), _mm_unpacklo_epi16(m, mi)), rnd), sh);
    const __m128i hi = _mm_sra_epi32(
        _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(a, b), _mm_unpackhi_epi16(m, mi)), rnd), sh);
    return _mm_packs_epi32(lo, hi);
}

// ss: the mask's subsampling, 0 (4:4:4), 1 (4:2:2) or 2 (4:2:0)
SSE41 INLINE void w_mask(const int ss, void *const dst, const ptrdiff_t stride, const int16_t *t1,
                         const int16_t *t2, const int w, const int h, uint8_t *mask, const int sign, const int hbd,
                         const int bitdepth_max)
{
    const int ib = ibits(hbd, bitdepth_max);
    const __m128i rnd = _mm_set1_epi32((32 << ib) + (hbd ? 8192 * 64 : 0)), sh = _mm_cvtsi32_si128(ib + 6);
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max);
    const __m128i mr = _mm_set1_epi16((short)(ss == 2 ? 2 - sign : 1 - sign)); // the mask's rounding
    char *d = dst;
    __m128i m0, m1, m2, m3;
    if (w <= 8) {
        // 16 intermediates a step, 4 rows of 4 or 2 of 8; the mask's 4:2:0 values are a quarter as many, in order
        for (int i = 0; i < w * h; i += 16, d += (16 / w) * stride) {
            const __m128i v0 = wmask8(t1, t2, i, hbd, rnd, sh, &m0), v1 = wmask8(t1, t2, i + 8, hbd, rnd, sh, &m1);
            if (w == 4)
                put16(d, stride, v0, v1, 4, hbd, pmax);
            else
                put16(d, stride, v0, v1, 8, hbd, pmax);
            if (ss == 0) {
                ST(mask + i, _mm_packus_epi16(m0, m1));
            } else if (ss == 1) {
                const __m128i s = _mm_srli_epi16(_mm_add_epi16(_mm_hadd_epi16(m0, m1), mr), 1);
                STL(mask + i / 2, _mm_packus_epi16(s, s));
            } else {
                // the two rows of each pair in one vector: w 4 has rows 0, 1 in m0 and 2, 3 in m1
                const __m128i c = w == 4 ? _mm_add_epi16(_mm_unpacklo_epi64(m0, m1), _mm_unpackhi_epi64(m0, m1))
                                         : _mm_add_epi16(m0, m1);
                const __m128i s = _mm_srli_epi16(_mm_add_epi16(_mm_hadd_epi16(c, c), mr), 2);
                st4(mask + i / 4, _mm_cvtsi128_si32(_mm_packus_epi16(s, s)));
            }
        }
        return;
    }
    const int rows = ss == 2 ? 2 : 1;
    for (int y = 0; y < h; y += rows, d += rows * stride, t1 += rows * w, t2 += rows * w) {
        for (int x = 0; x < w; x += 16) {
            const __m128i v0 = wmask8(t1, t2, x, hbd, rnd, sh, &m0), v1 = wmask8(t1, t2, x + 8, hbd, rnd, sh, &m1);
            put16(d + (x << hbd), stride, v0, v1, 16, hbd, pmax);
            if (ss == 0) {
                ST(mask + x, _mm_packus_epi16(m0, m1));
            } else if (ss == 1) {
                const __m128i s = _mm_srli_epi16(_mm_add_epi16(_mm_hadd_epi16(m0, m1), mr), 1);
                STL(mask + x / 2, _mm_packus_epi16(s, s));
            } else {
                const __m128i v2 = wmask8(t1 + w, t2 + w, x, hbd, rnd, sh, &m2);
                const __m128i v3 = wmask8(t1 + w, t2 + w, x + 8, hbd, rnd, sh, &m3);
                put16(d + stride + (x << hbd), stride, v2, v3, 16, hbd, pmax);
                const __m128i s = _mm_srli_epi16(
                    _mm_add_epi16(_mm_hadd_epi16(_mm_add_epi16(m0, m2), _mm_add_epi16(m1, m3)), mr), 2);
                STL(mask + x / 2, _mm_packus_epi16(s, s));
            }
        }
        mask += w >> (ss != 0);
    }
}

// --- blend, blend_v, blend_h: dst = (dst * (64 - m) + tmp * m + 32) >> 6 ---

// 8 bits: 16 pixels (only the low 8 if half) against weight pairs (64 - m, m) as bytes, p0 for the low 8, p1 the high
SSE41 INLINE __m128i blend16_8(const __m128i d, const __m128i t, const __m128i p0, const __m128i p1, const int half)
{
    const __m128i r = _mm_set1_epi16(512); // pmulhrsw by 512: (x + 32) >> 6
    const __m128i lo = _mm_mulhrs_epi16(_mm_maddubs_epi16(_mm_unpacklo_epi8(d, t), p0), r);
    if (half)
        return _mm_packus_epi16(lo, lo);
    return _mm_packus_epi16(lo, _mm_mulhrs_epi16(_mm_maddubs_epi16(_mm_unpackhi_epi8(d, t), p1), r));
}

// Above 8 bits: 8 pixels (only the low 4 if half) against 32-bit weight pairs, p0 for the low 4, p1 the high
SSE41 INLINE __m128i blend8_16(const __m128i d, const __m128i t, const __m128i p0, const __m128i p1, const int half)
{
    const __m128i r = _mm_set1_epi32(32);
    const __m128i lo = _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(d, t), p0), r), 6);
    if (half)
        return _mm_packus_epi32(lo, lo);
    return _mm_packus_epi32(lo, _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(d, t), p1), r), 6));
}

// Blends rows of w pixels: with a mask whose rows are mstride apart (blend; blend_v's mask has one row, mstride 0),
// or, if mask is NULL, with OBMC's weight av1_obmc_masks[oh + y] for row y (blend_h)
SSE41 INLINE void blend(const int hbd, void *const dst, const ptrdiff_t stride, const void *const tmp, const int w,
                        const int rows, const uint8_t *mask, const ptrdiff_t mstride, const int oh)
{
    char *d = dst;
    const char *t = tmp;
    const ptrdiff_t tstride = (ptrdiff_t)w << hbd;
    const __m128i c64 = _mm_set1_epi8(64);
    for (int y = 0; y < rows; y++, d += stride, t += tstride, mask += mask ? mstride : 0) {
        __m128i p0 = _mm_setzero_si128(), p1 = p0;
        if (!mask) {
            const int m = av1_obmc_masks[oh + y];
            p0 = p1 = hbd ? _mm_set1_epi32((64 - m) | m << 16) : _mm_set1_epi16((short)((64 - m) | m << 8));
        }
        if (w == 2) { // OBMC only
            for (int x = 0; x < 2; x++) {
                const int m = mask ? mask[x] : av1_obmc_masks[oh + y];
                if (hbd)
                    ((uint16_t *)d)[x] =
                        (uint16_t)((((const uint16_t *)d)[x] * (64 - m) + ((const uint16_t *)t)[x] * m + 32) >> 6);
                else
                    ((uint8_t *)d)[x] = (uint8_t)((((uint8_t *)d)[x] * (64 - m) + ((const uint8_t *)t)[x] * m + 32) >> 6);
            }
            continue;
        }
        if (!hbd) {
            if (w == 4) {
                if (mask) {
                    const __m128i m = _mm_cvtsi32_si128(ld4(mask));
                    p0 = _mm_unpacklo_epi8(_mm_sub_epi8(c64, m), m);
                }
                st4(d, _mm_cvtsi128_si32(
                           blend16_8(_mm_cvtsi32_si128(ld4(d)), _mm_cvtsi32_si128(ld4(t)), p0, p0, 1)));
            } else if (w == 8) {
                if (mask) {
                    const __m128i m = LDL(mask);
                    p0 = _mm_unpacklo_epi8(_mm_sub_epi8(c64, m), m);
                }
                STL(d, blend16_8(LDL(d), LDL(t), p0, p0, 1));
            } else {
                for (int x = 0; x < w; x += 16) {
                    if (mask) {
                        const __m128i m = LD(mask + x), mi = _mm_sub_epi8(c64, m);
                        p0 = _mm_unpacklo_epi8(mi, m);
                        p1 = _mm_unpackhi_epi8(mi, m);
                    }
                    ST(d + x, blend16_8(LD(d + x), LD(t + x), p0, p1, 0));
                }
            }
        } else {
            const __m128i c64w = _mm_set1_epi16(64);
            if (w == 4) {
                if (mask) {
                    const __m128i m = _mm_cvtepu8_epi16(_mm_cvtsi32_si128(ld4(mask)));
                    p0 = _mm_unpacklo_epi16(_mm_sub_epi16(c64w, m), m);
                }
                STL(d, blend8_16(LDL(d), LDL(t), p0, p0, 1));
            } else {
                for (int x = 0; x < w; x += 8) {
                    if (mask) {
                        const __m128i m = _mm_cvtepu8_epi16(LDL(mask + x)), mi = _mm_sub_epi16(c64w, m);
                        p0 = _mm_unpacklo_epi16(mi, m);
                        p1 = _mm_unpackhi_epi16(mi, m);
                    }
                    ST(d + 2 * x, blend8_16(LD(d + 2 * x), LD(t + 2 * x), p0, p1, 0));
                }
            }
        }
    }
}

// --- AVX2: the same, 16 intermediates or 32 pixels (16 above 8 bits) to a register ---
// Narrower blocks (4 wide; for the blends, under 32 pixels or 16 at higher depths) take the SSE4.1 code above.
// Unpacking and packing work within each 128-bit half, so a pack of results made from unpacked pairs comes out in
// order; only packs of separate vectors (and hadd) need their quarters put back in order.

#define AVX2 __attribute__((target("avx2")))
#define LDY(p) _mm256_loadu_si256((const __m256i *)(const void *)(p))
#define STY(p, v) _mm256_storeu_si256((__m256i *)(void *)(p), v)
#define LO128(v) _mm256_castsi256_si128(v)
#define HI128(v) _mm256_extracti128_si256(v, 1)

AVX2 INLINE __m256i comp16(const int op, const int16_t *const t1, const int16_t *const t2, const uint8_t *const m,
                           const int i, const __m256i k0, const __m256i k1, const __m128i k2)
{
    const __m256i a = LDY(t1 + i), b = LDY(t2 + i);
    if (op == AVG)
        return _mm256_add_epi16(_mm256_mulhrs_epi16(_mm256_adds_epi16(a, b), k0), k1);
    __m256i wl = k0, wh = k0;
    if (op == MASK) {
        const __m256i mv = _mm256_cvtepu8_epi16(LD(m + i)), mi = _mm256_sub_epi16(k0, mv);
        wl = _mm256_unpacklo_epi16(mv, mi);
        wh = _mm256_unpackhi_epi16(mv, mi);
    }
    const __m256i lo = _mm256_sra_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), wl), k1), k2);
    const __m256i hi = _mm256_sra_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), wh), k1), k2);
    return _mm256_packs_epi32(lo, hi);
}

// Clips and stores 32 results (two vectors of 16): 4 rows of 8 (w 8), 2 rows of 16 (w 16), or 32 of a row
AVX2 INLINE void put32(char *const d, const ptrdiff_t stride, __m256i v0, __m256i v1, const int w, const int hbd,
                       const __m256i pmax)
{
    if (!hbd) {
        const __m256i p = _mm256_permute4x64_epi64(_mm256_packus_epi16(v0, v1), 0xd8);
        if (w >= 32) {
            STY(d, p);
        } else if (w == 16) {
            ST(d, LO128(p));
            ST(d + stride, HI128(p));
        } else {
            STL(d, LO128(p));
            STH(d + stride, LO128(p));
            STL(d + 2 * stride, HI128(p));
            STH(d + 3 * stride, HI128(p));
        }
        return;
    }
    const __m256i z = _mm256_setzero_si256();
    v0 = _mm256_min_epi16(_mm256_max_epi16(v0, z), pmax);
    v1 = _mm256_min_epi16(_mm256_max_epi16(v1, z), pmax);
    if (w >= 32) {
        STY(d, v0);
        STY(d + 32, v1);
    } else if (w == 16) {
        STY(d, v0);
        STY(d + stride, v1);
    } else {
        ST(d, LO128(v0));
        ST(d + stride, HI128(v0));
        ST(d + 2 * stride, LO128(v1));
        ST(d + 3 * stride, HI128(v1));
    }
}

AVX2 INLINE void comp_avx2(const int op, void *const dst, const ptrdiff_t stride, const int16_t *t1,
                           const int16_t *t2, const int w, const int h, const uint8_t *m, const int weight,
                           const int hbd, const int bitdepth_max)
{
    if (w == 4) {
        comp(op, dst, stride, t1, t2, w, h, m, weight, hbd, bitdepth_max);
        return;
    }
    const int ib = ibits(hbd, bitdepth_max);
    __m256i k0, k1;
    __m128i k2 = _mm_setzero_si128();
    if (op == AVG) {
        k0 = _mm256_set1_epi16((short)(1 << (14 - ib)));
        k1 = _mm256_set1_epi16((short)(hbd ? 16384 >> (ib + 1) : 0));
    } else if (op == W_AVG) {
        k0 = _mm256_set1_epi32((int)(((unsigned)weight & 0xffff) | (unsigned)(16 - weight) << 16));
        k1 = _mm256_set1_epi32((8 << ib) + (hbd ? 8192 * 16 : 0));
        k2 = _mm_cvtsi32_si128(ib + 4);
    } else {
        k0 = _mm256_set1_epi16(64);
        k1 = _mm256_set1_epi32((32 << ib) + (hbd ? 8192 * 64 : 0));
        k2 = _mm_cvtsi32_si128(ib + 6);
    }
    const __m256i pmax = _mm256_set1_epi16((short)bitdepth_max);
    char *d = dst;
    if (w <= 16) {
        // 32 intermediates a step: 4 rows of 8 or 2 of 16
        for (int i = 0; i < w * h; i += 32, d += (32 / w) * stride)
            put32(d, stride, comp16(op, t1, t2, m, i, k0, k1, k2), comp16(op, t1, t2, m, i + 16, k0, k1, k2), w, hbd,
                  pmax);
        return;
    }
    for (int y = 0; y < h; y++, d += stride, t1 += w, t2 += w, m += op == MASK ? w : 0)
        for (int x = 0; x < w; x += 32)
            put32(d + (x << hbd), stride, comp16(op, t1, t2, m, x, k0, k1, k2),
                  comp16(op, t1, t2, m, x + 16, k0, k1, k2), 32, hbd, pmax);
}

AVX2 INLINE __m256i wmask16(const int16_t *const t1, const int16_t *const t2, const int i, const int hbd,
                            const __m256i rnd, const __m128i sh, __m256i *const mv)
{
    const __m256i a = LDY(t1 + i), b = LDY(t2 + i), c64 = _mm256_set1_epi16(64);
    const __m256i d = _mm256_add_epi16(_mm256_abs_epi16(_mm256_subs_epi16(a, b)), _mm256_set1_epi16(hbd ? 32 : 8));
    const __m256i m = _mm256_min_epi16(
        _mm256_add_epi16(hbd ? _mm256_srli_epi16(d, 10) : _mm256_srli_epi16(d, 8), _mm256_set1_epi16(38)), c64);
    *mv = m;
    const __m256i mi = _mm256_sub_epi16(c64, m);
    const __m256i lo = _mm256_sra_epi32(
        _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), _mm256_unpacklo_epi16(m, mi)), rnd), sh);
    const __m256i hi = _mm256_sra_epi32(
        _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), _mm256_unpackhi_epi16(m, mi)), rnd), sh);
    return _mm256_packs_epi32(lo, hi);
}

// Pair sums of 32 mask values (m0 then m1) in order
AVX2 INLINE __m256i hadd32(const __m256i m0, const __m256i m1)
{
    return _mm256_permute4x64_epi64(_mm256_hadd_epi16(m0, m1), 0xd8);
}

AVX2 INLINE void w_mask_avx2(const int ss, void *const dst, const ptrdiff_t stride, const int16_t *t1,
                             const int16_t *t2, const int w, const int h, uint8_t *mask, const int sign,
                             const int hbd, const int bitdepth_max)
{
    if (w == 4) {
        w_mask(ss, dst, stride, t1, t2, w, h, mask, sign, hbd, bitdepth_max);
        return;
    }
    const int ib = ibits(hbd, bitdepth_max);
    const __m256i rnd = _mm256_set1_epi32((32 << ib) + (hbd ? 8192 * 64 : 0));
    const __m128i sh = _mm_cvtsi32_si128(ib + 6);
    const __m256i pmax = _mm256_set1_epi16((short)bitdepth_max);
    const __m256i mr = _mm256_set1_epi16((short)(ss == 2 ? 2 - sign : 1 - sign)); // the mask's rounding
    char *d = dst;
    __m256i m0, m1, m2, m3;
    if (w <= 16) {
        // 32 intermediates a step, 4 rows of 8 or 2 of 16
        for (int i = 0; i < w * h; i += 32, d += (32 / w) * stride) {
            const __m256i v0 = wmask16(t1, t2, i, hbd, rnd, sh, &m0), v1 = wmask16(t1, t2, i + 16, hbd, rnd, sh, &m1);
            put32(d, stride, v0, v1, w, hbd, pmax);
            if (ss == 0) {
                STY(mask + i, _mm256_permute4x64_epi64(_mm256_packus_epi16(m0, m1), 0xd8));
            } else if (ss == 1) {
                const __m256i s = _mm256_srli_epi16(_mm256_add_epi16(hadd32(m0, m1), mr), 1);
                ST(mask + i / 2, _mm_packus_epi16(LO128(s), HI128(s)));
            } else {
                // each pair of rows summed: w 16 has rows 0 and 1 in m0 and m1; w 8 has them in m0's halves, 2 and 3 in m1's
                __m128i s;
                if (w == 16) {
                    const __m256i c = _mm256_add_epi16(m0, m1);
                    s = _mm_hadd_epi16(LO128(c), HI128(c));
                } else {
                    s = _mm_hadd_epi16(_mm_add_epi16(LO128(m0), HI128(m0)), _mm_add_epi16(LO128(m1), HI128(m1)));
                }
                s = _mm_srli_epi16(_mm_add_epi16(s, LO128(mr)), 2);
                STL(mask + i / 4, _mm_packus_epi16(s, s));
            }
        }
        return;
    }
    const int rows = ss == 2 ? 2 : 1;
    for (int y = 0; y < h; y += rows, d += rows * stride, t1 += rows * w, t2 += rows * w) {
        for (int x = 0; x < w; x += 32) {
            const __m256i v0 = wmask16(t1, t2, x, hbd, rnd, sh, &m0), v1 = wmask16(t1, t2, x + 16, hbd, rnd, sh, &m1);
            put32(d + (x << hbd), stride, v0, v1, 32, hbd, pmax);
            if (ss == 0) {
                STY(mask + x, _mm256_permute4x64_epi64(_mm256_packus_epi16(m0, m1), 0xd8));
            } else if (ss == 1) {
                const __m256i s = _mm256_srli_epi16(_mm256_add_epi16(hadd32(m0, m1), mr), 1);
                ST(mask + x / 2, _mm_packus_epi16(LO128(s), HI128(s)));
            } else {
                const __m256i v2 = wmask16(t1 + w, t2 + w, x, hbd, rnd, sh, &m2);
                const __m256i v3 = wmask16(t1 + w, t2 + w, x + 16, hbd, rnd, sh, &m3);
                put32(d + stride + (x << hbd), stride, v2, v3, 32, hbd, pmax);
                const __m256i s = _mm256_srli_epi16(
                    _mm256_add_epi16(hadd32(_mm256_add_epi16(m0, m2), _mm256_add_epi16(m1, m3)), mr), 2);
                ST(mask + x / 2, _mm_packus_epi16(LO128(s), HI128(s)));
            }
        }
        mask += w >> (ss != 0);
    }
}

// blend(): rows of 32 pixels and more at 8 bits, 16 and more above, a register at a time
AVX2 INLINE void blend_avx2(const int hbd, void *const dst, const ptrdiff_t stride, const void *const tmp,
                            const int w, const int rows, const uint8_t *mask, const ptrdiff_t mstride, const int oh)
{
    if (w < (hbd ? 16 : 32)) {
        blend(hbd, dst, stride, tmp, w, rows, mask, mstride, oh);
        return;
    }
    char *d = dst;
    const char *t = tmp;
    const ptrdiff_t tstride = (ptrdiff_t)w << hbd;
    for (int y = 0; y < rows; y++, d += stride, t += tstride, mask += mask ? mstride : 0) {
        __m256i p0 = _mm256_setzero_si256(), p1 = p0;
        if (!mask) {
            const int m = av1_obmc_masks[oh + y];
            p0 = p1 = hbd ? _mm256_set1_epi32((64 - m) | m << 16) : _mm256_set1_epi16((short)((64 - m) | m << 8));
        }
        if (!hbd) {
            const __m256i r = _mm256_set1_epi16(512); // pmulhrsw by 512: (x + 32) >> 6
            for (int x = 0; x < w; x += 32) {
                if (mask) {
                    const __m256i m = LDY(mask + x), mi = _mm256_sub_epi8(_mm256_set1_epi8(64), m);
                    p0 = _mm256_unpacklo_epi8(mi, m);
                    p1 = _mm256_unpackhi_epi8(mi, m);
                }
                const __m256i a = LDY(d + x), b = LDY(t + x);
                const __m256i lo = _mm256_mulhrs_epi16(_mm256_maddubs_epi16(_mm256_unpacklo_epi8(a, b), p0), r);
                const __m256i hi = _mm256_mulhrs_epi16(_mm256_maddubs_epi16(_mm256_unpackhi_epi8(a, b), p1), r);
                STY(d + x, _mm256_packus_epi16(lo, hi));
            }
        } else {
            const __m256i r = _mm256_set1_epi32(32);
            for (int x = 0; x < w; x += 16) {
                if (mask) {
                    const __m256i m = _mm256_cvtepu8_epi16(LD(mask + x)), mi = _mm256_sub_epi16(_mm256_set1_epi16(64), m);
                    p0 = _mm256_unpacklo_epi16(mi, m);
                    p1 = _mm256_unpackhi_epi16(mi, m);
                }
                const __m256i a = LDY(d + 2 * x), b = LDY(t + 2 * x);
                const __m256i lo = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(a, b), p0), r), 6);
                const __m256i hi = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(a, b), p1), r), 6);
                STY(d + 2 * x, _mm256_packus_epi32(lo, hi));
            }
        }
    }
}

// --- the functions ---

// sfx: sse41 or avx2, with its target ATTR and its versions of comp, w_mask and blend
#define COMP_FNS(bpc, pixel, hbd, BDMAX, BDDECL, ATTR, sfx, COMP, WMASK, BLEND)                                    \
ATTR static void avg_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,             \
                                   const int16_t *const t2, const int w, const int h BDDECL)                      \
{                                                                                                                  \
    COMP(AVG, dst, stride, t1, t2, w, h, NULL, 0, hbd, BDMAX);                                                     \
}                                                                                                                  \
ATTR static void w_avg_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,           \
                                     const int16_t *const t2, const int w, const int h, const int weight BDDECL)  \
{                                                                                                                  \
    COMP(W_AVG, dst, stride, t1, t2, w, h, NULL, weight, hbd, BDMAX);                                              \
}                                                                                                                  \
ATTR static void mask_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,            \
                                    const int16_t *const t2, const int w, const int h, const uint8_t *const m     \
                                    BDDECL)                                                                        \
{                                                                                                                  \
    COMP(MASK, dst, stride, t1, t2, w, h, m, 0, hbd, BDMAX);                                                       \
}                                                                                                                  \
ATTR static void w_mask_444_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,      \
                                          const int16_t *const t2, const int w, const int h, uint8_t *const m,    \
                                          const int sign BDDECL)                                                   \
{                                                                                                                  \
    WMASK(0, dst, stride, t1, t2, w, h, m, sign, hbd, BDMAX);                                                      \
}                                                                                                                  \
ATTR static void w_mask_422_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,      \
                                          const int16_t *const t2, const int w, const int h, uint8_t *const m,    \
                                          const int sign BDDECL)                                                   \
{                                                                                                                  \
    WMASK(1, dst, stride, t1, t2, w, h, m, sign, hbd, BDMAX);                                                      \
}                                                                                                                  \
ATTR static void w_mask_420_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const int16_t *const t1,      \
                                          const int16_t *const t2, const int w, const int h, uint8_t *const m,    \
                                          const int sign BDDECL)                                                   \
{                                                                                                                  \
    WMASK(2, dst, stride, t1, t2, w, h, m, sign, hbd, BDMAX);                                                      \
}                                                                                                                  \
ATTR static void blend_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const pixel *const tmp,            \
                                     const int w, const int h, const uint8_t *const m)                            \
{                                                                                                                  \
    BLEND(hbd, dst, stride, tmp, w, h, m, w, 0);                                                                   \
}                                                                                                                  \
ATTR static void blend_v_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const pixel *const tmp,          \
                                       const int w, const int h)                                                   \
{                                                                                                                  \
    BLEND(hbd, dst, stride, tmp, w, h, &av1_obmc_masks[w], 0, 0);                                                  \
}                                                                                                                  \
ATTR static void blend_h_##bpc##_##sfx(pixel *const dst, const ptrdiff_t stride, const pixel *const tmp,          \
                                       const int w, const int h)                                                   \
{                                                                                                                  \
    BLEND(hbd, dst, stride, tmp, w, (h * 3) >> 2, NULL, 0, h);                                                     \
}

#define BD16 , const int bitdepth_max
COMP_FNS(8bpc, uint8_t, 0, 255, , SSE41, sse41, comp, w_mask, blend)
COMP_FNS(16bpc, uint16_t, 1, bitdepth_max, BD16, SSE41, sse41, comp, w_mask, blend)
COMP_FNS(8bpc, uint8_t, 0, 255, , AVX2, avx2, comp_avx2, w_mask_avx2, blend_avx2)
COMP_FNS(16bpc, uint16_t, 1, bitdepth_max, BD16, AVX2, avx2, comp_avx2, w_mask_avx2, blend_avx2)
#undef BD16
#undef COMP_FNS
// Av1MCDSPContext (at either depth) up to the blends
typedef void (*any_fn)(void);
typedef struct McCompTable {
    any_fn mc[N_2D_FILTERS], mc_scaled[N_2D_FILTERS], mct[N_2D_FILTERS], mct_scaled[N_2D_FILTERS];
    any_fn avg, w_avg, mask, w_mask[3], blend, blend_v, blend_h;
} McCompTable;

COLD void av1_mc_comp_init_x86(void *const ctx, const int hbd)
{
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    McCompTable *const c = ctx;
    const int avx2 = (av1_get_cpu_flags() & AV1_X86_CPU_FLAG_AVX2) != 0;
#define ASSIGN(bpc, sfx)                                     \
    c->avg = (any_fn)avg_##bpc##_##sfx;                      \
    c->w_avg = (any_fn)w_avg_##bpc##_##sfx;                  \
    c->mask = (any_fn)mask_##bpc##_##sfx;                    \
    c->w_mask[0] = (any_fn)w_mask_444_##bpc##_##sfx;         \
    c->w_mask[1] = (any_fn)w_mask_422_##bpc##_##sfx;         \
    c->w_mask[2] = (any_fn)w_mask_420_##bpc##_##sfx;         \
    c->blend = (any_fn)blend_##bpc##_##sfx;                  \
    c->blend_v = (any_fn)blend_v_##bpc##_##sfx;              \
    c->blend_h = (any_fn)blend_h_##bpc##_##sfx
    if (hbd && avx2) {
        ASSIGN(16bpc, avx2);
    } else if (hbd) {
        ASSIGN(16bpc, sse41);
    } else if (avx2) {
        ASSIGN(8bpc, avx2);
    } else {
        ASSIGN(8bpc, sse41);
    }
#undef ASSIGN
}
