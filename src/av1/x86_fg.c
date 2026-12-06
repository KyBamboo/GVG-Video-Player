// SPDX-License-Identifier: BSD-2-Clause
// x86_fg.c - GVG Player: AV1 film grain synthesis (dav1d 1.5.4
// src/filmgrain_tmpl.c, BSD 2-Clause, notice below) in SSE4.1, at every bit
// depth: the grain templates (luma's, and each chroma subsampling's with its
// luma term) and the grain's application to luma and to each chroma
// subsampling, a row of 32x32 blocks (16 wide or 16 tall for subsampled
// chroma) per call. The application is in AVX2 too.
//
// The templates: the C's random number generator is a 16-bit LFSR stepped
// once per value; we step it 8 times at once (its next 8 states are windows
// of 24 bits, the 8 new ones made together from the 16 old), and with AVX2
// the 8 values' table entries are one gather. The auto-regressive filter that
// follows is serial along a row, each value depending on the last ones it
// made: its part from the rows above (and, for chroma, from the luma
// template) is pmaddwd sums for 8 values at a time. The row's own left taps
// are a chain from value to value, so the rows go in pieces of 8 in diagonal
// order (row r's piece c with row r+1's piece c-2, which needs only what row
// r has made up to piece c-1), and the independent pieces of a diagonal step
// along their chains together, a piece in each 32-bit lane.
//
// Applying grain: the noise is round2(scaling[index] * grain, shift), which is
// pmulhrsw of the scaling value shifted up by 15 - shift (at most 7, so it
// fits 16 bits) against the grain, exactly. The scaling table (256 to 4096
// entries) is read one value at a time, from the pixels (luma) or from the
// chroma's scaling index (SIMD: the luma average, weighted with the pixel,
// offset and clipped). Overlapped columns and rows blend the templates as
// the C does, with pmaddwd, so all of it is exact.
//
// AVX2 applies grain 16 pixels a register. At 8 bits its scaling lookup is
// SIMD too: the 256 entries are 16 pshufb tables of 16, each looked up by an
// index's low nibble, and a tree of 15 byte blends picks one by its high
// nibble (32 lookups in 35 instructions). Above 8 bits the tables are 1024
// or 4096 entries: each call expands its table into dwords, each entry
// shifted for the pmulhrsw and held in both halves, so that two gathers (the
// even lanes' indices, then the odd ones') and a blend fill 16 lanes in
// order, with no packing, shifting or masking.
/*
 * Copyright © 2018, Niklas Haas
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
#include "filmgrain.h"
#include "headers.h"
#include "intops.h"
#include "tables.h"

#define SSE41 __attribute__((target("sse4.1")))
#define AVX2 __attribute__((target("avx2")))
#define INLINE static inline __attribute__((always_inline))
#define LD(p) _mm_loadu_si128((const __m128i *)(const void *)(p))
#define LDL(p) _mm_loadl_epi64((const __m128i *)(const void *)(p))
#define ST(p, v) _mm_storeu_si128((__m128i *)(void *)(p), v)
#define LDY(p) _mm256_loadu_si256((const __m256i *)(const void *)(p))
#define STY(p, v) _mm256_storeu_si256((__m256i *)(void *)(p), v)
#define LO128(v) _mm256_castsi256_si128(v)
#define HI128(v) _mm256_extracti128_si256(v, 1)
#define GW GRAIN_WIDTH

// --- template entries (int8_t at 8 bits, int16_t above) and pixels ---

// Entries i..i+7 as 16-bit lanes
SSE41 INLINE __m128i ld_ent(const void *const p, const ptrdiff_t i, const int hbd)
{
    return hbd ? LD((const int16_t *)p + i) : _mm_cvtepi8_epi16(LDL((const int8_t *)p + i));
}

INLINE int get_ent(const void *const p, const ptrdiff_t i, const int hbd)
{
    return hbd ? ((const int16_t *)p)[i] : ((const int8_t *)p)[i];
}

INLINE void set_ent(void *const p, const ptrdiff_t i, const int v, const int hbd)
{
    if (hbd)
        ((int16_t *)p)[i] = (int16_t)v;
    else
        ((int8_t *)p)[i] = (int8_t)v;
}

// Sums of the pairs of entries i..i+15, as 8 16-bit lanes
SSE41 INLINE __m128i pairs(const void *const p, const ptrdiff_t i, const int hbd)
{
    if (!hbd)
        return _mm_maddubs_epi16(_mm_set1_epi8(1), LD((const int8_t *)p + i));
    const __m128i o = _mm_set1_epi16(1);
    return _mm_packs_epi32(_mm_madd_epi16(LD((const int16_t *)p + i), o),
                           _mm_madd_epi16(LD((const int16_t *)p + i + 8), o));
}

// 8 pixels as 16-bit lanes
SSE41 INLINE __m128i ld_px(const char *const p, const int hbd)
{
    return hbd ? LD(p) : _mm_cvtepu8_epi16(LDL(p));
}

// --- the grain templates ---

// The C's random number generator (a 16-bit LFSR, state s) stepped 8 times:
// 24 bits whose windows k..k+15 are its next 8 states, k = 1..8. Each new bit
// is the XOR of 4 taps of the old state, and the last 4 also take the first 4.
INLINE unsigned lfsr8(const unsigned s)
{
    const unsigned x = (s ^ s >> 1 ^ s >> 3 ^ s >> 12) & 0xff;
    return s | ((x ^ x << 4) & 0xff) << 16;
}

// The template's w x h values of round2(av1_gaussian_sequence[random 11 bits], shift), row by row
INLINE void fill_gauss(void *const buf, const int w, const int h, unsigned s, const int shift, const int hbd)
{
    const int rnd = (1 << shift) >> 1, n = w * h;
    char *row = buf;
    int x = 0, i = 0;
#define PUT(v)                                                                                                         \
    do {                                                                                                               \
        set_ent(row, x, (av1_gaussian_sequence[v] + rnd) >> shift, hbd);                                              \
        if (++x == w)                                                                                                  \
            x = 0, row += GW << hbd;                                                                                   \
    } while (0)
    for (; i + 8 <= n; i += 8) {
        const unsigned win = lfsr8(s);
        for (int k = 1; k <= 8; k++)
            PUT(win >> (k + 5) & 2047);
        s = win >> 8;
    }
    for (; i < n; i++) {
        s = s >> 1 | ((s ^ s >> 1 ^ s >> 3 ^ s >> 12) & 1) << 15;
        PUT(s >> 5 & 2047);
    }
#undef PUT
}

// av1_gaussian_sequence as dwords, for the gathers (set up by the init)
static int32_t gauss32[2048];

// fill_gauss in AVX2: each 8 values' indices (the windows of lfsr8) by one
// variable shift, their table entries by one gather; the values stored 8 at a
// time, through a small buffer where a group crosses the end of a row. The
// 8-bit values are the low bytes, as the C's int8_t keeps them.
AVX2 INLINE void fill_gauss_avx2(void *const buf, const int w, const int h, unsigned s, const int shift, const int hbd)
{
    const int n = w * h, rw = w == GW ? n : w; // rows of GW entries follow each other: one row
    const __m256i shifts = _mm256_setr_epi32(6, 7, 8, 9, 10, 11, 12, 13), m11 = _mm256_set1_epi32(2047);
    const __m256i rnd = _mm256_set1_epi32((1 << shift) >> 1);
    const __m128i shv = _mm_cvtsi32_si128(shift);
    const __m128i lowb = _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
    char *row = buf;
    int x = 0, i = 0;
    for (; i + 8 <= n; i += 8) {
        const unsigned win = lfsr8(s);
        s = win >> 8;
        const __m256i idx = _mm256_and_si256(_mm256_srlv_epi32(_mm256_set1_epi32((int)win), shifts), m11);
        const __m256i g = _mm256_sra_epi32(_mm256_add_epi32(_mm256_i32gather_epi32(gauss32, idx, 4), rnd), shv);
        __m128i v = _mm_packs_epi32(LO128(g), HI128(g)); // within 16 bits
        if (!hbd)
            v = _mm_shuffle_epi8(v, lowb);
        if (x + 8 <= rw) {
            if (hbd)
                ST(row + 2 * x, v);
            else
                _mm_storel_epi64((__m128i *)(void *)(row + x), v);
            if ((x += 8) == rw)
                x = 0, row += GW << hbd;
        } else { // the end of a row, then the start of the next
            _Alignas(16) char t[16];
            ST(t, v);
            const int k = rw - x;
            memcpy(row + (x << hbd), t, (size_t)k << hbd);
            row += GW << hbd;
            memcpy(row, t + (k << hbd), (size_t)(8 - k) << hbd);
            x = 8 - k;
        }
    }
    for (; i < n; i++) {
        s = s >> 1 | ((s ^ s >> 1 ^ s >> 3 ^ s >> 12) & 1) << 15;
        set_ent(row, x, (av1_gaussian_sequence[s >> 5 & 2047] + ((1 << shift) >> 1)) >> shift, hbd);
        if (++x == rw)
            x = 0, row += GW << hbd;
    }
}

// The parts of 8 values' sums (row y, columns x0..x0+7) other than their own
// row's, as 32-bit lanes in s[0] (columns x0..x0+3) and s[1]: the rows above
// and, for chroma, the luma template's value averaged over its subsampling;
// with the rounding constant
SSE41 INLINE void ar_sum(__m128i *const s, const void *const buf, const void *const buf_y, const int y, const int x0,
                         const __m128i (*const wp)[4], const int lag, const int luma, const __m128i cl,
                         const int subx, const int suby, const __m128i rnd, const int hbd)
{
    const ptrdiff_t row = (ptrdiff_t)y * GW;
    // a pair of taps on the entries from column b: lane m is column 2m's sum, and from b + 1 column 2m + 1's
    __m128i ev = rnd, od = rnd;
    for (int r = 0; r < lag; r++) {
        const ptrdiff_t b = row - (ptrdiff_t)(lag - r) * GW + x0 - lag;
        for (int p = 0; p <= lag; p++) {
            ev = _mm_add_epi32(ev, _mm_madd_epi16(ld_ent(buf, b + 2 * p, hbd), wp[r][p]));
            od = _mm_add_epi32(od, _mm_madd_epi16(ld_ent(buf, b + 2 * p + 1, hbd), wp[r][p]));
        }
    }
    __m128i lo = _mm_unpacklo_epi32(ev, od), hi = _mm_unpackhi_epi32(ev, od);
    if (luma) {
        const int ls = subx + suby;
        const ptrdiff_t lb = (ptrdiff_t)(((y - 3) << suby) + 3) * GW + ((x0 - 3) << subx) + 3;
        __m128i l = subx ? pairs(buf_y, lb, hbd) : ld_ent(buf_y, lb, hbd);
        if (suby)
            l = _mm_add_epi16(l, subx ? pairs(buf_y, lb + GW, hbd) : ld_ent(buf_y, lb + GW, hbd));
        if (ls)
            l = _mm_sra_epi16(_mm_add_epi16(l, _mm_set1_epi16((short)((1 << ls) >> 1))), _mm_cvtsi32_si128(ls));
        lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(l, _mm_setzero_si128()), cl));
        hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(l, _mm_setzero_si128()), cl));
    }
    s[0] = lo;
    s[1] = hi;
}

// 4x4 32-bit lanes transposed
SSE41 INLINE void tr4x4(__m128i *const r)
{
    const __m128i t0 = _mm_unpacklo_epi32(r[0], r[1]), t1 = _mm_unpackhi_epi32(r[0], r[1]);
    const __m128i t2 = _mm_unpacklo_epi32(r[2], r[3]), t3 = _mm_unpackhi_epi32(r[2], r[3]);
    r[0] = _mm_unpacklo_epi64(t0, t2);
    r[1] = _mm_unpackhi_epi64(t0, t2);
    r[2] = _mm_unpacklo_epi64(t1, t3);
    r[3] = _mm_unpackhi_epi64(t1, t3);
}

// The entries 1, 2 and 3 before each of up to 4 pieces (at[i] its first; lanes past n 0), as 32-bit lanes
SSE41 INLINE void ent_lanes(const void *const buf, const ptrdiff_t *const at, const int n, __m128i *const p1,
                            __m128i *const p2, __m128i *const p3, const int hbd)
{
    __m128i e[4]; // the 8 entries before each piece
    for (int i = 0; i < 4; i++)
        e[i] = i < n ? ld_ent(buf, at[i] - 8, hbd) : _mm_setzero_si128();
    const __m128i a = _mm_unpackhi_epi16(e[0], e[1]), b = _mm_unpackhi_epi16(e[2], e[3]);
    const __m128i h = _mm_unpackhi_epi32(a, b); // entries -2 of the 4 pieces, then -1
    *p1 = _mm_cvtepi16_epi32(_mm_srli_si128(h, 8));
    *p2 = _mm_cvtepi16_epi32(h);
    *p3 = _mm_cvtepi16_epi32(_mm_srli_si128(_mm_unpacklo_epi32(a, b), 8));
}

// The left taps along n (up to 4 per set, sets 1 or 2) independent pieces of
// 8 values, a piece in each lane: piece i starts at entry at[i] (cnt[i]
// values are its own, the rest are left as they are) with its other parts
// s[i], its own values already in them (shifted up by shift, which the floor
// of the shift then adds back exactly). Each step is a value of every piece:
// the two older left taps' part first, then only the newest value's product
// in the chain from one value to the next, the shift and the clip.
SSE41 INLINE void ar_left8(void *const buf, const ptrdiff_t *const at, const int *const cnt, const int n,
                           const int sets, __m128i (*const s)[2], const __m128i c1, const __m128i c2,
                           const __m128i c3, const __m128i shv, const __m128i vmin, const __m128i vmax, const int hbd)
{
    __m128i t[2][8], p1[2], p2[2], p3[2]; // t[g][k]: value k of set g's pieces
    for (int g = 0; g < sets; g++) {
        const int m = n - 4 * g; // pieces in this set (more than 0)
        for (int i = 0; i < 4; i++) {
            t[g][i] = i < m ? s[4 * g + i][0] : _mm_setzero_si128();
            t[g][i + 4] = i < m ? s[4 * g + i][1] : _mm_setzero_si128();
        }
        tr4x4(t[g]);
        tr4x4(t[g] + 4);
        ent_lanes(buf, at + 4 * g, m, &p1[g], &p2[g], &p3[g], hbd);
    }
    for (int k = 0; k < 8; k++)
        for (int g = 0; g < sets; g++) {
            const __m128i part = _mm_add_epi32(t[g][k], _mm_add_epi32(_mm_mullo_epi32(p2[g], c2),
                                                                      _mm_mullo_epi32(p3[g], c3)));
            const __m128i sum = _mm_add_epi32(part, _mm_mullo_epi32(p1[g], c1));
            const __m128i v = _mm_max_epi32(_mm_min_epi32(_mm_sra_epi32(sum, shv), vmax), vmin);
            p3[g] = p2[g];
            p2[g] = p1[g];
            p1[g] = v;
            t[g][k] = v;
        }
    for (int g = 0; g < sets; g++) {
        tr4x4(t[g]);
        tr4x4(t[g] + 4);
        for (int i = 0; i < 4 && 4 * g + i < n; i++) {
            const int j = 4 * g + i;
            __m128i v = _mm_packs_epi32(t[g][i], t[g][i + 4]);
            if (cnt[j] < 8)
                v = _mm_blendv_epi8(ld_ent(buf, at[j], hbd), v,
                                    _mm_cmpgt_epi16(_mm_set1_epi16((short)cnt[j]),
                                                    _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7)));
            if (hbd)
                ST((int16_t *)buf + at[j], v);
            else
                _mm_storel_epi64((__m128i *)((int8_t *)buf + at[j]), _mm_packs_epi16(v, v));
        }
    }
}

// The auto-regressive filter over rows 3.. and columns 3..w-4: each value plus
// round2 of the taps' sum (the rows above, then this row's left taps, then
// for chroma the luma template's value). With left taps each row is a serial
// chain, made in pieces of 8 values. The pieces go in diagonal order, row r's
// piece c with row r+1's piece c-2 (which needs row r only up to piece c-1),
// and up to 4 pieces of a diagonal, independent of each other, step along
// together in the lanes of ar_left4.
SSE41 INLINE void ar_filter(void *const buf, const void *const buf_y, const int w, const int h,
                            const int8_t *const coef, const int lag, const int luma, const int subx, const int suby,
                            const int shift, const int gmin, const int gmax, const int hbd)
{
    const int nt = 2 * lag + 1;
    __m128i wp[3][4]; // the taps of each row above, in pairs of columns
    for (int r = 0; r < lag; r++)
        for (int p = 0; p <= lag; p++) {
            const int c0 = coef[r * nt + 2 * p], c1 = 2 * p + 1 < nt ? coef[r * nt + 2 * p + 1] : 0;
            wp[r][p] = _mm_set1_epi32((int)(((unsigned)c0 & 0xffff) | (unsigned)c1 << 16));
        }
    const int8_t *const left = coef + lag * nt; // this row's taps, columns -lag..-1, then the luma term's
    const int c1 = lag > 0 ? left[lag - 1] : 0, c2 = lag > 1 ? left[lag - 2] : 0, c3 = lag > 2 ? left[lag - 3] : 0;
    const __m128i cl = _mm_set1_epi32(luma ? (int)((unsigned)left[lag] & 0xffff) : 0);
    const __m128i rnd = _mm_set1_epi32((1 << shift) >> 1);
    if (!lag) { // no chains: each value on its own
        for (int y = 3; y < h; y++) {
            const ptrdiff_t row = (ptrdiff_t)y * GW;
            for (int x0 = 3; x0 < w - 3; x0 += 8) {
                __m128i s[2];
                int32_t a[8];
                ar_sum(s, buf, buf_y, y, x0, (const __m128i(*)[4])wp, lag, luma, cl, subx, suby, rnd, hbd);
                ST(a, s[0]);
                ST(a + 4, s[1]);
                const int xe = imin(x0 + 8, w - 3);
                for (int x = x0; x < xe; x++)
                    set_ent(buf, row + x, iclip(get_ent(buf, row + x, hbd) + (a[x - x0] >> shift), gmin, gmax), hbd);
            }
        }
        return;
    }
    const __m128i c1v = _mm_set1_epi32(c1), c2v = _mm_set1_epi32(c2), c3v = _mm_set1_epi32(c3);
    const __m128i shv = _mm_cvtsi32_si128(shift), vmin = _mm_set1_epi32(gmin), vmax = _mm_set1_epi32(gmax);
    const int nc = (w - 6 + 7) >> 3, nr = h - 3; // pieces per row (up to 10), rows
    for (int d = 0; d < nc + 2 * (nr - 1); d++) {
        __m128i s[8][2];
        ptrdiff_t at[8];
        int cnt[8], n = 0;
        for (int r = d >= nc ? (d - nc + 2) >> 1 : 0; r < nr && 2 * r <= d; r++, n++) {
            const int y = r + 3, x0 = 3 + 8 * (d - 2 * r);
            at[n] = (ptrdiff_t)y * GW + x0;
            cnt[n] = imin(8, w - 3 - x0);
            ar_sum(s[n], buf, buf_y, y, x0, (const __m128i(*)[4])wp, lag, luma, cl, subx, suby, rnd, hbd);
            const __m128i e = ld_ent(buf, at[n], hbd); // the piece's own values, times 1 << shift
            s[n][0] = _mm_add_epi32(s[n][0], _mm_sll_epi32(_mm_cvtepi16_epi32(e), shv));
            s[n][1] = _mm_add_epi32(s[n][1], _mm_sll_epi32(_mm_cvtepi16_epi32(_mm_srli_si128(e, 8)), shv));
        }
        if (n > 4)
            ar_left8(buf, at, cnt, n, 2, s, c1v, c2v, c3v, shv, vmin, vmax, hbd);
        else
            ar_left8(buf, at, cnt, n, 1, s, c1v, c2v, c3v, shv, vmin, vmax, hbd);
    }
}

// A template: luma's (is_uv 0), or chroma plane uv's at subsampling subx, suby, with buf_y luma's; the random
// values by fill_gauss or (generate_avx2) fill_gauss_avx2
#define GENERATE(fill)                                                                                                 \
    const int bdmin8 = hbd ? 24 - __builtin_clz((unsigned)bitdepth_max) : 0, ctr = 128 << bdmin8;                      \
    const int w = is_uv && subx ? 44 : GW, h = is_uv && suby ? 38 : GRAIN_HEIGHT;                                      \
    const unsigned seed = is_uv ? data->seed ^ (uv ? 0x49d8 : 0xb524) : data->seed; /* 16 bits */                      \
    fill(buf, w, h, seed, 4 - bdmin8 + data->grain_scale_shift, hbd);                                                  \
    const int lag = data->ar_coeff_lag, luma = is_uv && data->num_y_points;                                            \
    if (lag || luma)                                                                                                   \
        ar_filter(buf, buf_y, w, h, is_uv ? data->ar_coeffs_uv[uv] : data->ar_coeffs_y, lag, luma, subx, suby,         \
                  (int)data->ar_coeff_shift, -ctr, ctr - 1, hbd)

SSE41 INLINE void generate(void *const buf, const void *const buf_y, const Av1FilmGrainData *const data, const int uv,
                           const int is_uv, const int subx, const int suby, const int hbd, const int bitdepth_max)
{
    GENERATE(fill_gauss);
}

AVX2 INLINE void generate_avx2(void *const buf, const void *const buf_y, const Av1FilmGrainData *const data,
                               const int uv, const int is_uv, const int subx, const int suby, const int hbd,
                               const int bitdepth_max)
{
    GENERATE(fill_gauss_avx2);
}
#undef GENERATE

// --- applying the grain ---

// The C's get_random_number(8, s)
INLINE int rand8(unsigned *const s)
{
    const unsigned r = *s;
    *s = r >> 1 | ((r ^ r >> 1 ^ r >> 3 ^ r >> 12) & 1) << 15;
    return (int)(*s >> 8 & 0xff);
}

// Where block (bx, by) of a row's blocks starts in the template, for random offset r (sample_lut's)
INLINE ptrdiff_t lut_at(const int r, const int bx, const int by, const int sx, const int sy)
{
    const int offx = 3 + (2 >> sx) * (3 + (r >> 4)), offy = 3 + (2 >> sy) * (3 + (r & 15));
    return (ptrdiff_t)(offy + (FG_BLOCK_SIZE >> sy) * by) * GW + offx + (FG_BLOCK_SIZE >> sx) * bx;
}

// round2(old * w_old + new * w_new, 5) clipped to the grain's range, w holding (w_old, w_new) pairs
SSE41 INLINE __m128i ovl(const __m128i old, const __m128i nw, const __m128i w, const __m128i gmin, const __m128i gmax)
{
    const __m128i r = _mm_set1_epi32(16);
    const __m128i lo = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(old, nw), w), r), 5);
    const __m128i hi = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(old, nw), w), r), 5);
    return _mm_min_epi16(_mm_max_epi16(_mm_packs_epi32(lo, hi), gmin), gmax);
}

// 8 averages (l[2i] + l[2i+1] + 1) >> 1 of 16 luma pixels
SSE41 INLINE __m128i luma_avg(const char *const p, const int hbd)
{
    if (!hbd) {
        const __m128i b = LD(p);
        return _mm_avg_epu16(_mm_and_si128(b, _mm_set1_epi16(0xff)), _mm_srli_epi16(b, 8));
    }
    const __m128i z = _mm_setzero_si128(), a = LD(p), b = LD(p + 16);
    return _mm_packus_epi32(_mm_avg_epu16(_mm_blend_epi16(a, z, 0xaa), _mm_srli_epi32(a, 16)),
                            _mm_avg_epu16(_mm_blend_epi16(b, z, 0xaa), _mm_srli_epi32(b, 16)));
}

// A row of blocks of luma (is_uv 0) or of chroma plane uv at subsampling sx, sy
SSE41 INLINE void apply(const int is_uv, const int sx, const int sy, const int hbd, char *const dst_row,
                        const char *const src_row, const ptrdiff_t stride, const Av1FilmGrainData *const data,
                        const size_t pw, const uint8_t *const scaling, const void *const lut, const int bh,
                        const int row_num, const char *const luma_row, const ptrdiff_t luma_stride, const int uv,
                        const int is_id, const int bitdepth_max)
{
    const int bdmin8 = hbd ? 24 - __builtin_clz((unsigned)bitdepth_max) : 0, pmax = hbd ? bitdepth_max : 255;
    const int ctr = 128 << bdmin8;
    int lo_v = 0, hi_v = pmax;
    if (data->clip_to_restricted_range) {
        lo_v = 16 << bdmin8;
        hi_v = (is_uv && !is_id ? 240 : 235) << bdmin8;
    }
    const __m128i gmin = _mm_set1_epi16((short)-ctr), gmax = _mm_set1_epi16((short)(ctr - 1));
    const __m128i vlo = _mm_set1_epi16((short)lo_v), vhi = _mm_set1_epi16((short)hi_v);
    const __m128i z = _mm_setzero_si128(), vpmax = _mm_set1_epi16((short)pmax);
    const __m128i shc = _mm_cvtsi32_si128(15 - data->scaling_shift);
    // the overlap weights (old, new): per column (lanes 0 and 1, or 0), and per row
    const __m128i wcol = sx ? _mm_setr_epi16(23, 22, 0, 0, 0, 0, 0, 0) : _mm_setr_epi16(27, 17, 17, 27, 0, 0, 0, 0);
    const __m128i wrow0 = _mm_set1_epi32(sy ? 23 | 22 << 16 : 27 | 17 << 16), wrow1 = _mm_set1_epi32(17 | 27 << 16);
    // chroma's scaling index: (luma * luma_mult + pixel * mult) >> 6, plus the offset, clipped
    const int csfl = data->chroma_scaling_from_luma;
    const __m128i cm = _mm_set1_epi32(
        is_uv ? (int)(((unsigned)data->uv_luma_mult[uv] & 0xffff) | (unsigned)data->uv_mult[uv] << 16) : 0);
    const __m128i coff = _mm_set1_epi32(is_uv ? data->uv_offset[uv] * (1 << bdmin8) : 0);

    const int overlap = data->overlap_flag, rows = 1 + (overlap && row_num > 0);
    unsigned seed[2]; // [0] this row's, [1] the row above's
    for (int i = 0; i < rows; i++)
        seed[i] = data->seed ^ (unsigned)(((row_num - i) * 37 + 178) & 0xff) << 8 ^
                  (unsigned)(((row_num - i) * 173 + 105) & 0xff);
    int off[2][2] = { { 0, 0 }, { 0, 0 } }; // [0 this block, 1 the left one][0 this row, 1 the row above]
    const int bsz = FG_BLOCK_SIZE >> sx, nv = bsz >> 3;
    uint8_t sc[32];
    uint16_t vt[32];
    memset(sc, 0, sizeof(sc));
    for (int bx = 0; bx < (int)pw; bx += bsz) {
        const int bw = imin(bsz, (int)pw - bx);
        if (overlap && bx)
            for (int i = 0; i < rows; i++)
                off[1][i] = off[0][i];
        for (int i = 0; i < rows; i++)
            off[0][i] = rand8(&seed[i]);
        const int ystart = overlap && row_num ? imin(2 >> sy, bh) : 0;
        const int xstart = overlap && bx ? imin(2 >> sx, bw) : 0;
        const ptrdiff_t ic = lut_at(off[0][0], 0, 0, sx, sy), il = lut_at(off[1][0], 1, 0, sx, sy);
        const ptrdiff_t it = lut_at(off[0][1], 0, 1, sx, sy), itl = lut_at(off[1][1], 1, 1, sx, sy);
        for (int y = 0; y < bh; y++) {
            const char *const s = src_row + y * stride + ((ptrdiff_t)bx << hbd);
            char *const d = dst_row + y * stride + ((ptrdiff_t)bx << hbd);
            const ptrdiff_t gy = (ptrdiff_t)y * GW;
            __m128i g[4], p[4], o[4];
            for (int v = 0; v < nv; v++)
                g[v] = ld_ent(lut, ic + gy + 8 * v, hbd);
            if (xstart) {
                const __m128i b = ovl(ld_ent(lut, il + gy, hbd), g[0], wcol, gmin, gmax);
                g[0] = sx ? _mm_blend_epi16(g[0], b, 1) : _mm_blend_epi16(g[0], b, 3);
            }
            if (y < ystart) {
                __m128i t[4];
                for (int v = 0; v < nv; v++)
                    t[v] = ld_ent(lut, it + gy + 8 * v, hbd);
                if (xstart) {
                    const __m128i b = ovl(ld_ent(lut, itl + gy, hbd), t[0], wcol, gmin, gmax);
                    t[0] = sx ? _mm_blend_epi16(t[0], b, 1) : _mm_blend_epi16(t[0], b, 3);
                }
                const __m128i wr = y ? wrow1 : wrow0;
                for (int v = 0; v < nv; v++)
                    g[v] = ovl(t[v], g[v], wr, gmin, gmax);
            }
            for (int v = 0; v < nv; v++)
                p[v] = ld_px(s + ((ptrdiff_t)(8 * v) << hbd), hbd);
            if (!is_uv) {
                if (hbd)
                    for (int i = 0; i < bw; i++)
                        sc[i] = scaling[((const uint16_t *)s)[i]];
                else
                    for (int i = 0; i < bw; i++)
                        sc[i] = scaling[((const uint8_t *)s)[i]];
            } else {
                const char *const l = luma_row + (ptrdiff_t)(y << sy) * luma_stride + ((ptrdiff_t)bx << (sx + hbd));
                for (int v = 0; v < nv; v++) {
                    __m128i a = sx ? luma_avg(l + ((ptrdiff_t)(16 * v) << hbd), hbd)
                                   : ld_px(l + ((ptrdiff_t)(8 * v) << hbd), hbd);
                    if (!csfl) {
                        const __m128i lo =
                            _mm_add_epi32(_mm_srai_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(a, p[v]), cm), 6), coff);
                        const __m128i hi =
                            _mm_add_epi32(_mm_srai_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(a, p[v]), cm), 6), coff);
                        a = _mm_min_epi16(_mm_max_epi16(_mm_packs_epi32(lo, hi), z), vpmax);
                    }
                    ST(vt + 8 * v, a);
                }
                for (int i = 0; i < bw; i++)
                    sc[i] = scaling[vt[i]];
            }
            for (int v = 0; v < nv; v++) {
                const __m128i n = _mm_mulhrs_epi16(_mm_sll_epi16(_mm_cvtepu8_epi16(LDL(sc + 8 * v)), shc), g[v]);
                o[v] = _mm_min_epi16(_mm_max_epi16(_mm_add_epi16(p[v], n), vlo), vhi);
            }
            char tb[64];
            char *const out = bw == bsz ? d : tb;
            if (hbd)
                for (int v = 0; v < nv; v++)
                    ST(out + 16 * v, o[v]);
            else
                for (int v = 0; v < nv; v += 2)
                    ST(out + 8 * v, _mm_packus_epi16(o[v], o[v + 1]));
            if (bw != bsz)
                memcpy(d, tb, (size_t)bw << hbd);
        }
    }
}

// --- applying the grain in AVX2 ---

// Entries i..i+15 as 16-bit lanes
AVX2 INLINE __m256i ld_ent16(const void *const p, const ptrdiff_t i, const int hbd)
{
    return hbd ? LDY((const int16_t *)p + i) : _mm256_cvtepi8_epi16(LD((const int8_t *)p + i));
}

// 16 pixels as 16-bit lanes
AVX2 INLINE __m256i ld_px16(const char *const p, const int hbd)
{
    return hbd ? LDY(p) : _mm256_cvtepu8_epi16(LD(p));
}

// ovl() on 16 lanes
AVX2 INLINE __m256i ovl16(const __m256i old, const __m256i nw, const __m256i w, const __m256i gmin, const __m256i gmax)
{
    const __m256i r = _mm256_set1_epi32(16);
    const __m256i lo = _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(old, nw), w), r), 5);
    const __m256i hi = _mm256_srai_epi32(_mm256_add_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(old, nw), w), r), 5);
    return _mm256_min_epi16(_mm256_max_epi16(_mm256_packs_epi32(lo, hi), gmin), gmax);
}

// luma_avg() for 16 averages of 32 luma pixels
AVX2 INLINE __m256i luma_avg16(const char *const p, const int hbd)
{
    if (!hbd) {
        const __m256i b = LDY(p);
        return _mm256_avg_epu16(_mm256_and_si256(b, _mm256_set1_epi16(0xff)), _mm256_srli_epi16(b, 8));
    }
    const __m256i z = _mm256_setzero_si256(), a = LDY(p), b = LDY(p + 32);
    const __m256i s = _mm256_packus_epi32(_mm256_avg_epu16(_mm256_blend_epi16(a, z, 0xaa), _mm256_srli_epi32(a, 16)),
                                          _mm256_avg_epu16(_mm256_blend_epi16(b, z, 0xaa), _mm256_srli_epi32(b, 16)));
    return _mm256_permute4x64_epi64(s, 0xd8);
}

// scaling[v] for 32 byte indices v (8 bits), tbl[k] holding entries 16k..16k+15 in both lanes
AVX2 INLINE __m256i lut256(const __m256i *const tbl, const __m256i v)
{
    const __m256i lo = _mm256_and_si256(v, _mm256_set1_epi8(15));
    // bits 4, 5 and 6 of each byte moved up to bit 7, which blendv tests
    const __m256i b4 = _mm256_slli_epi16(v, 3), b5 = _mm256_slli_epi16(v, 2), b6 = _mm256_slli_epi16(v, 1);
    __m256i r[8];
    for (int k = 0; k < 8; k++)
        r[k] = _mm256_blendv_epi8(_mm256_shuffle_epi8(tbl[2 * k], lo), _mm256_shuffle_epi8(tbl[2 * k + 1], lo), b4);
    for (int k = 0; k < 4; k++)
        r[k] = _mm256_blendv_epi8(r[2 * k], r[2 * k + 1], b5);
    for (int k = 0; k < 2; k++)
        r[k] = _mm256_blendv_epi8(r[2 * k], r[2 * k + 1], b6);
    return _mm256_blendv_epi8(r[0], r[1], v);
}

// The scaling table's n entries (above 8 bits) as dwords, each shifted up
// by sh (15 - scaling_shift, as the noise's pmulhrsw takes it) and held in
// both halves, for lut_dw(). 1024 or 4096 entries a call, a few percent of it.
AVX2 INLINE void expand_scaling(int32_t *const t, const uint8_t *const scaling, const int n, const int sh)
{
    const __m128i s = _mm_cvtsi32_si128(sh);
    for (int i = 0; i < n; i += 8) {
        const __m256i v = _mm256_sll_epi32(_mm256_cvtepu8_epi32(LDL(scaling + i)), s);
        STY(t + i, _mm256_or_si256(v, _mm256_slli_epi32(v, 16)));
    }
}

// expand_scaling()'s entries for 16 16-bit indices v, as 16-bit lanes: one
// gather for the even lanes (their index in the low half of each dword) and
// one for the odd, blended, so they come out in order with no packing or
// shifting. Lanes past the picture's width hold whatever its padding does,
// so the indices are clamped to the table first.
AVX2 INLINE __m256i lut_dw(const int32_t *const t, __m256i v, const __m256i vmax)
{
    v = _mm256_min_epu16(v, vmax);
    const __m256i e = _mm256_i32gather_epi32((const int *)t, _mm256_and_si256(v, _mm256_set1_epi32(0xffff)), 4);
    const __m256i o = _mm256_i32gather_epi32((const int *)t, _mm256_srli_epi32(v, 16), 4);
    return _mm256_blend_epi16(e, o, 0xaa);
}

// apply() with 16 pixels a register

AVX2 INLINE void apply_avx2(const int is_uv, const int sx, const int sy, const int hbd, char *const dst_row,
                            const char *const src_row, const ptrdiff_t stride, const Av1FilmGrainData *const data,
                            const size_t pw, const uint8_t *const scaling, const void *const lut, const int bh,
                            const int row_num, const char *const luma_row, const ptrdiff_t luma_stride, const int uv,
                            const int is_id, const int bitdepth_max)
{
    const int bdmin8 = hbd ? 24 - __builtin_clz((unsigned)bitdepth_max) : 0, pmax = hbd ? bitdepth_max : 255;
    const int ctr = 128 << bdmin8;
    int lo_v = 0, hi_v = pmax;
    if (data->clip_to_restricted_range) {
        lo_v = 16 << bdmin8;
        hi_v = (is_uv && !is_id ? 240 : 235) << bdmin8;
    }
    const __m256i gmin = _mm256_set1_epi16((short)-ctr), gmax = _mm256_set1_epi16((short)(ctr - 1));
    const __m256i vlo = _mm256_set1_epi16((short)lo_v), vhi = _mm256_set1_epi16((short)hi_v);
    const __m256i z = _mm256_setzero_si256(), vpmax = _mm256_set1_epi16((short)pmax);
    const __m128i shc = _mm_cvtsi32_si128(15 - data->scaling_shift);
    const __m128i wcol = sx ? _mm_setr_epi16(23, 22, 0, 0, 0, 0, 0, 0) : _mm_setr_epi16(27, 17, 17, 27, 0, 0, 0, 0);
    const __m256i wrow0 = _mm256_set1_epi32(sy ? 23 | 22 << 16 : 27 | 17 << 16), wrow1 = _mm256_set1_epi32(17 | 27 << 16);
    const int csfl = data->chroma_scaling_from_luma;
    const __m256i cm = _mm256_set1_epi32(
        is_uv ? (int)(((unsigned)data->uv_luma_mult[uv] & 0xffff) | (unsigned)data->uv_mult[uv] << 16) : 0);
    const __m256i coff = _mm256_set1_epi32(is_uv ? data->uv_offset[uv] * (1 << bdmin8) : 0);
    __m256i tbl[16];                                // 8 bits: lut256()'s tables
    _Alignas(32) int32_t t32[4096]; // above: lut_dw()'s
    if (!hbd)
        for (int k = 0; k < 16; k++)
            tbl[k] = _mm256_broadcastsi128_si256(LD(scaling + 16 * k));
    else
        expand_scaling(t32, scaling, bitdepth_max + 1, 15 - data->scaling_shift);

    const int overlap = data->overlap_flag, rows = 1 + (overlap && row_num > 0);
    unsigned seed[2];
    for (int i = 0; i < rows; i++)
        seed[i] = data->seed ^ (unsigned)(((row_num - i) * 37 + 178) & 0xff) << 8 ^
                  (unsigned)(((row_num - i) * 173 + 105) & 0xff);
    int off[2][2] = { { 0, 0 }, { 0, 0 } };
    const int bsz = FG_BLOCK_SIZE >> sx, nv = bsz >> 4;
    // 8-bit chroma blocks 16 wide look up two rows' scaling at once (32 lanes)
    const int nrows = 1 + (is_uv && !hbd && nv == 1);
    for (int bx = 0; bx < (int)pw; bx += bsz) {
        const int bw = imin(bsz, (int)pw - bx);
        if (overlap && bx)
            for (int i = 0; i < rows; i++)
                off[1][i] = off[0][i];
        for (int i = 0; i < rows; i++)
            off[0][i] = rand8(&seed[i]);
        const int ystart = overlap && row_num ? imin(2 >> sy, bh) : 0;
        const int xstart = overlap && bx ? imin(2 >> sx, bw) : 0;
        const ptrdiff_t ic = lut_at(off[0][0], 0, 0, sx, sy), il = lut_at(off[1][0], 1, 0, sx, sy);
        const ptrdiff_t it = lut_at(off[0][1], 0, 1, sx, sy), itl = lut_at(off[1][1], 1, 1, sx, sy);
        for (int y0 = 0; y0 < bh; y0 += nrows) {
            const int nr = imin(nrows, bh - y0);
            __m256i p[2][2], sc[2][2], a[2][2];
            // the pixels and their scaling
            for (int r = 0; r < nr; r++) {
                const int y = y0 + r;
                const char *const s = src_row + y * stride + ((ptrdiff_t)bx << hbd);
                for (int v = 0; v < nv; v++)
                    p[r][v] = ld_px16(s + ((ptrdiff_t)(16 * v) << hbd), hbd);
                if (!is_uv) { // luma blocks are 32 wide
                    if (hbd) { // already shifted
                        sc[r][0] = lut_dw(t32, p[r][0], vpmax);
                        sc[r][1] = lut_dw(t32, p[r][1], vpmax);
                    } else {
                        const __m256i s8 = lut256(tbl, LDY(s));
                        sc[r][0] = _mm256_sll_epi16(_mm256_cvtepu8_epi16(LO128(s8)), shc);
                        sc[r][1] = _mm256_sll_epi16(_mm256_cvtepu8_epi16(HI128(s8)), shc);
                    }
                    continue;
                }
                const char *const l = luma_row + (ptrdiff_t)(y << sy) * luma_stride + ((ptrdiff_t)bx << (sx + hbd));
                for (int v = 0; v < nv; v++) {
                    __m256i av = sx ? luma_avg16(l + ((ptrdiff_t)(32 * v) << hbd), hbd)
                                    : ld_px16(l + ((ptrdiff_t)(16 * v) << hbd), hbd);
                    if (!csfl) {
                        const __m256i lo = _mm256_add_epi32(
                            _mm256_srai_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi16(av, p[r][v]), cm), 6), coff);
                        const __m256i hi = _mm256_add_epi32(
                            _mm256_srai_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi16(av, p[r][v]), cm), 6), coff);
                        av = _mm256_min_epi16(_mm256_max_epi16(_mm256_packs_epi32(lo, hi), z), vpmax);
                    }
                    if (hbd) // already shifted
                        sc[r][v] = lut_dw(t32, av, vpmax);
                    a[r][v] = av;
                }
            }
            if (is_uv && !hbd) { // packed in lane order, so unpacking against zero puts each back
                const __m256i second = nv > 1 ? a[0][1] : nr > 1 ? a[1][0] : a[0][0];
                const __m256i s8 = lut256(tbl, _mm256_packus_epi16(a[0][0], second));
                sc[0][0] = _mm256_sll_epi16(_mm256_unpacklo_epi8(s8, z), shc);
                sc[nv > 1 ? 0 : 1][nv > 1 ? 1 : 0] = _mm256_sll_epi16(_mm256_unpackhi_epi8(s8, z), shc);
            }
            // the grain, and the pixels with its noise
            for (int r = 0; r < nr; r++) {
                const int y = y0 + r;
                char *const d = dst_row + y * stride + ((ptrdiff_t)bx << hbd);
                const ptrdiff_t gy = (ptrdiff_t)y * GW;
                __m256i g[2], o[2];
                for (int v = 0; v < nv; v++)
                    g[v] = ld_ent16(lut, ic + gy + 16 * v, hbd);
                if (xstart) {
                    const __m128i g0 = LO128(g[0]);
                    const __m128i b = ovl(ld_ent(lut, il + gy, hbd), g0, wcol, LO128(gmin), LO128(gmax));
                    g[0] = _mm256_inserti128_si256(g[0], sx ? _mm_blend_epi16(g0, b, 1) : _mm_blend_epi16(g0, b, 3), 0);
                }
                if (y < ystart) {
                    __m256i t[2];
                    for (int v = 0; v < nv; v++)
                        t[v] = ld_ent16(lut, it + gy + 16 * v, hbd);
                    if (xstart) {
                        const __m128i t0 = LO128(t[0]);
                        const __m128i b = ovl(ld_ent(lut, itl + gy, hbd), t0, wcol, LO128(gmin), LO128(gmax));
                        t[0] = _mm256_inserti128_si256(t[0], sx ? _mm_blend_epi16(t0, b, 1) : _mm_blend_epi16(t0, b, 3),
                                                       0);
                    }
                    const __m256i wr = y ? wrow1 : wrow0;
                    for (int v = 0; v < nv; v++)
                        g[v] = ovl16(t[v], g[v], wr, gmin, gmax);
                }
                for (int v = 0; v < nv; v++) {
                    const __m256i n = _mm256_mulhrs_epi16(sc[r][v], g[v]); // scaling << (15 - shift), times grain
                    o[v] = _mm256_min_epi16(_mm256_max_epi16(_mm256_add_epi16(p[r][v], n), vlo), vhi);
                }
                char tb[64];
                char *const out = bw == bsz ? d : tb;
                if (hbd) {
                    for (int v = 0; v < nv; v++)
                        STY(out + 32 * v, o[v]);
                } else {
                    const __m256i b = _mm256_permute4x64_epi64(_mm256_packus_epi16(o[0], nv > 1 ? o[1] : o[0]), 0xd8);
                    if (nv > 1)
                        STY(out, b);
                    else
                        ST(out, LO128(b));
                }
                if (bw != bsz)
                    memcpy(d, tb, (size_t)bw << hbd);
            }
        }
    }
}

// --- the functions ---

SSE41 static void generate_grain_y_8bpc_sse41(int8_t buf[][GW], const Av1FilmGrainData *const data)
{
    generate(buf, NULL, data, 0, 0, 0, 0, 0, 255);
}

SSE41 static void generate_grain_y_16bpc_sse41(int16_t buf[][GW], const Av1FilmGrainData *const data,
                                               const int bitdepth_max)
{
    generate(buf, NULL, data, 0, 0, 0, 0, 1, bitdepth_max);
}

AVX2 static void generate_grain_y_8bpc_avx2(int8_t buf[][GW], const Av1FilmGrainData *const data)
{
    generate_avx2(buf, NULL, data, 0, 0, 0, 0, 0, 255);
}

AVX2 static void generate_grain_y_16bpc_avx2(int16_t buf[][GW], const Av1FilmGrainData *const data,
                                             const int bitdepth_max)
{
    generate_avx2(buf, NULL, data, 0, 0, 0, 0, 1, bitdepth_max);
}

#define FG_FNS(nm, ssx, ssy)                                                                                          \
SSE41 static void generate_grain_uv_##nm##_8bpc_sse41(int8_t buf[][GW], const int8_t buf_y[][GW],                    \
                                                      const Av1FilmGrainData *const data, const intptr_t uv)          \
{                                                                                                                      \
    generate(buf, buf_y, data, (int)uv, 1, ssx, ssy, 0, 255);                                                          \
}                                                                                                                      \
SSE41 static void generate_grain_uv_##nm##_16bpc_sse41(int16_t buf[][GW], const int16_t buf_y[][GW],                 \
                                                       const Av1FilmGrainData *const data, const intptr_t uv,         \
                                                       const int bitdepth_max)                                        \
{                                                                                                                      \
    generate(buf, buf_y, data, (int)uv, 1, ssx, ssy, 1, bitdepth_max);                                                 \
}                                                                                                                      \
AVX2 static void generate_grain_uv_##nm##_8bpc_avx2(int8_t buf[][GW], const int8_t buf_y[][GW],                       \
                                                    const Av1FilmGrainData *const data, const intptr_t uv)            \
{                                                                                                                      \
    generate_avx2(buf, buf_y, data, (int)uv, 1, ssx, ssy, 0, 255);                                                     \
}                                                                                                                      \
AVX2 static void generate_grain_uv_##nm##_16bpc_avx2(int16_t buf[][GW], const int16_t buf_y[][GW],                    \
                                                     const Av1FilmGrainData *const data, const intptr_t uv,           \
                                                     const int bitdepth_max)                                          \
{                                                                                                                      \
    generate_avx2(buf, buf_y, data, (int)uv, 1, ssx, ssy, 1, bitdepth_max);                                            \
}                                                                                                                      \
SSE41 static void fguv_32x32xn_##nm##_8bpc_sse41(uint8_t *const dst_row, const uint8_t *const src_row,               \
                                                 const ptrdiff_t stride, const Av1FilmGrainData *const data,          \
                                                 const size_t pw, const uint8_t *const scaling,                       \
                                                 const int8_t grain_lut[][GW], const int bh, const int row_num,       \
                                                 const uint8_t *const luma_row, const ptrdiff_t luma_stride,          \
                                                 const int uv_pl, const int is_id)                                    \
{                                                                                                                      \
    apply(1, ssx, ssy, 0, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num,  \
          (const char *)luma_row, luma_stride, uv_pl, is_id, 255);                                                     \
}                                                                                                                      \
SSE41 static void fguv_32x32xn_##nm##_16bpc_sse41(uint16_t *const dst_row, const uint16_t *const src_row,            \
                                                  const ptrdiff_t stride, const Av1FilmGrainData *const data,         \
                                                  const size_t pw, const uint8_t *const scaling,                      \
                                                  const int16_t grain_lut[][GW], const int bh, const int row_num,     \
                                                  const uint16_t *const luma_row, const ptrdiff_t luma_stride,        \
                                                  const int uv_pl, const int is_id, const int bitdepth_max)           \
{                                                                                                                      \
    apply(1, ssx, ssy, 1, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num,  \
          (const char *)luma_row, luma_stride, uv_pl, is_id, bitdepth_max);                                            \
}                                                                                                                      \
AVX2 static void fguv_32x32xn_##nm##_8bpc_avx2(uint8_t *const dst_row, const uint8_t *const src_row,                 \
                                               const ptrdiff_t stride, const Av1FilmGrainData *const data,            \
                                               const size_t pw, const uint8_t *const scaling,                         \
                                               const int8_t grain_lut[][GW], const int bh, const int row_num,         \
                                               const uint8_t *const luma_row, const ptrdiff_t luma_stride,            \
                                               const int uv_pl, const int is_id)                                      \
{                                                                                                                      \
    apply_avx2(1, ssx, ssy, 0, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh,      \
               row_num, (const char *)luma_row, luma_stride, uv_pl, is_id, 255);                                       \
}                                                                                                                      \
AVX2 static void fguv_32x32xn_##nm##_16bpc_avx2(uint16_t *const dst_row, const uint16_t *const src_row,              \
                                                const ptrdiff_t stride, const Av1FilmGrainData *const data,           \
                                                const size_t pw, const uint8_t *const scaling,                        \
                                                const int16_t grain_lut[][GW], const int bh, const int row_num,       \
                                                const uint16_t *const luma_row, const ptrdiff_t luma_stride,          \
                                                const int uv_pl, const int is_id, const int bitdepth_max)             \
{                                                                                                                      \
    apply_avx2(1, ssx, ssy, 1, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh,      \
               row_num, (const char *)luma_row, luma_stride, uv_pl, is_id, bitdepth_max);                              \
}

FG_FNS(420, 1, 1)
FG_FNS(422, 1, 0)
FG_FNS(444, 0, 0)
#undef FG_FNS

SSE41 static void fgy_32x32xn_8bpc_sse41(uint8_t *const dst_row, const uint8_t *const src_row, const ptrdiff_t stride,
                                         const Av1FilmGrainData *const data, const size_t pw,
                                         const uint8_t *const scaling, const int8_t grain_lut[][GW], const int bh,
                                         const int row_num)
{
    apply(0, 0, 0, 0, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num, NULL,
          0, 0, 0, 255);
}

SSE41 static void fgy_32x32xn_16bpc_sse41(uint16_t *const dst_row, const uint16_t *const src_row,
                                          const ptrdiff_t stride, const Av1FilmGrainData *const data, const size_t pw,
                                          const uint8_t *const scaling, const int16_t grain_lut[][GW], const int bh,
                                          const int row_num, const int bitdepth_max)
{
    apply(0, 0, 0, 1, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num, NULL,
          0, 0, 0, bitdepth_max);
}

AVX2 static void fgy_32x32xn_8bpc_avx2(uint8_t *const dst_row, const uint8_t *const src_row, const ptrdiff_t stride,
                                       const Av1FilmGrainData *const data, const size_t pw,
                                       const uint8_t *const scaling, const int8_t grain_lut[][GW], const int bh,
                                       const int row_num)
{
    apply_avx2(0, 0, 0, 0, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num,
               NULL, 0, 0, 0, 255);
}

AVX2 static void fgy_32x32xn_16bpc_avx2(uint16_t *const dst_row, const uint16_t *const src_row,
                                        const ptrdiff_t stride, const Av1FilmGrainData *const data, const size_t pw,
                                        const uint8_t *const scaling, const int16_t grain_lut[][GW], const int bh,
                                        const int row_num, const int bitdepth_max)
{
    apply_avx2(0, 0, 0, 1, (char *)dst_row, (const char *)src_row, stride, data, pw, scaling, grain_lut, bh, row_num,
               NULL, 0, 0, 0, bitdepth_max);
}

// Av1FilmGrainDSPContext, at either depth
typedef void (*any_fn)(void);
typedef struct FgTable {
    any_fn generate_grain_y, generate_grain_uv[3], fgy_32x32xn, fguv_32x32xn[3];
} FgTable;

COLD void av1_film_grain_dsp_init_x86(void *const ctx, const int hbd)
{
    const unsigned flags = av1_get_cpu_flags();
    if (!(flags & AV1_X86_CPU_FLAG_SSE41))
        return;
    FgTable *const c = ctx;
#define ASSIGN(bpc)                                                                \
    c->generate_grain_y = (any_fn)generate_grain_y_##bpc##_sse41;                  \
    c->generate_grain_uv[0] = (any_fn)generate_grain_uv_420_##bpc##_sse41;         \
    c->generate_grain_uv[1] = (any_fn)generate_grain_uv_422_##bpc##_sse41;         \
    c->generate_grain_uv[2] = (any_fn)generate_grain_uv_444_##bpc##_sse41;         \
    c->fgy_32x32xn = (any_fn)fgy_32x32xn_##bpc##_sse41;                            \
    c->fguv_32x32xn[0] = (any_fn)fguv_32x32xn_420_##bpc##_sse41;                   \
    c->fguv_32x32xn[1] = (any_fn)fguv_32x32xn_422_##bpc##_sse41;                   \
    c->fguv_32x32xn[2] = (any_fn)fguv_32x32xn_444_##bpc##_sse41;                   \
    if (flags & AV1_X86_CPU_FLAG_AVX2) {                                           \
        for (int i = 0; i < 2048; i++)                                             \
            gauss32[i] = av1_gaussian_sequence[i];                                 \
        c->generate_grain_y = (any_fn)generate_grain_y_##bpc##_avx2;               \
        c->generate_grain_uv[0] = (any_fn)generate_grain_uv_420_##bpc##_avx2;      \
        c->generate_grain_uv[1] = (any_fn)generate_grain_uv_422_##bpc##_avx2;      \
        c->generate_grain_uv[2] = (any_fn)generate_grain_uv_444_##bpc##_avx2;      \
        c->fgy_32x32xn = (any_fn)fgy_32x32xn_##bpc##_avx2;                         \
        c->fguv_32x32xn[0] = (any_fn)fguv_32x32xn_420_##bpc##_avx2;                \
        c->fguv_32x32xn[1] = (any_fn)fguv_32x32xn_422_##bpc##_avx2;                \
        c->fguv_32x32xn[2] = (any_fn)fguv_32x32xn_444_##bpc##_avx2;                \
    }
    if (hbd) {
        ASSIGN(16bpc);
    } else {
        ASSIGN(8bpc);
    }
#undef ASSIGN
}
