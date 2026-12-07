// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// x86_cdef.c - GVG Player: CDEF's filter and direction search (cdef_tmpl.c)
// in SSE4.1 at every bit depth (the decoder's own x86 assembly isn't used
// here). The arithmetic is the C's, eight pixels at a time: the block and its
// two-pixel border in 16 bits, with INT16_MIN where there is no pixel, which
// the unsigned minimum and the signed maximum both pass over and whose
// differences (wrapped to 16 bits) still constrain to nothing: even from a
// 12-bit pixel they are at least 28673, which shifted by at most 6 (the
// damping less the log2 of the smallest strength) leaves 448, above every
// threshold. 10 and 12 bits differ only in loading and storing pixels, in the
// primary tap (taken from the strength at 8-bit scale) and in the direction
// search, which takes the pixels at 8-bit scale. A 4-wide block puts two rows
// in a register.
#include "config.h"

#include <smmintrin.h>
#include <string.h>

#include "bitdepth.h"
#include "cdef.h"
#include "cpu.h"
#include "intops.h"
#include "tables.h"

#define SSE41 __attribute__((target("sse4.1")))
#define INLINE static inline __attribute__((always_inline))
#define TS 16 // int16 elements per row of the padded block

// av1_cdef_directions (for rows of 12) as offsets for rows of TS
static int8_t dirs[12][2];

static void init_dirs(void) {
    for (int i = 0; i < 12; i++)
        for (int k = 0; k < 2; k++) {
            const int off = av1_cdef_directions[i][k]; // dy * 12 + dx, |dx| <= 2
            const int dy = (off + 26) / 12 - 2;
            dirs[i][k] = (int8_t)(dy * TS + off - dy * 12);
        }
}

// pixel x of a row: 8 bits (hbd 0) or 16
INLINE int px_at(const void *const row, const int x, const int hbd) {
    return hbd ? ((const uint16_t *)row)[x] : ((const uint8_t *)row)[x];
}

// The block's pre-filter pixels and border, as the C's padding() (stride in bytes)
SSE41 INLINE void pad(int16_t *const tmp, const void *const src, const ptrdiff_t stride, const void *const left,
                      const void *const top, const void *const bottom, const int w, const int h,
                      const enum CdefEdgeFlags edges, const int hbd)
{
    const int have_left = edges & CDEF_HAVE_LEFT, have_right = edges & CDEF_HAVE_RIGHT;
    for (int y = -2; y < h + 2; y++) {
        int16_t *const row = tmp + y * TS;
        const char *s = NULL;
        if (y < 0) {
            if (edges & CDEF_HAVE_TOP)
                s = (const char *)top + (y + 2) * stride;
        } else if (y >= h) {
            if (edges & CDEF_HAVE_BOTTOM)
                s = (const char *)bottom + (y - h) * stride;
        } else {
            s = (const char *)src + y * stride;
        }
        if (!s) {
            for (int x = -2; x < w + 2; x++)
                row[x] = INT16_MIN;
            continue;
        }
        if (hbd) {
            if (w == 8)
                _mm_storeu_si128((__m128i *)row, _mm_loadu_si128((const __m128i *)s));
            else
                _mm_storel_epi64((__m128i *)row, _mm_loadl_epi64((const __m128i *)s));
        } else if (w == 8) {
            _mm_storeu_si128((__m128i *)row, _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i *)s)));
        } else {
            int32_t v;
            memcpy(&v, s, 4);
            _mm_storel_epi64((__m128i *)row, _mm_cvtepu8_epi16(_mm_cvtsi32_si128(v)));
        }
        if (!have_left) {
            row[-2] = row[-1] = INT16_MIN;
        } else if (y < 0 || y >= h) {
            row[-2] = (int16_t)px_at(s, -2, hbd);
            row[-1] = (int16_t)px_at(s, -1, hbd);
        } else { // left[y][0], left[y][1]
            row[-2] = (int16_t)px_at(left, 2 * y, hbd);
            row[-1] = (int16_t)px_at(left, 2 * y + 1, hbd);
        }
        if (have_right) {
            row[w] = (int16_t)px_at(s, w, hbd);
            row[w + 1] = (int16_t)px_at(s, w + 1, hbd);
        } else {
            row[w] = row[w + 1] = INT16_MIN;
        }
    }
}

// Eight lanes at tap offset off: one row of an 8-wide block, two of a 4-wide one
INLINE __m128i taps(const int16_t *const t, const int off, const int w) {
    if (w == 8)
        return _mm_loadu_si128((const __m128i *)(t + off));
    return _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(t + off)),
                              _mm_loadl_epi64((const __m128i *)(t + TS + off)));
}

// constrain(): sign(diff) * min(|diff|, max(0, threshold - (|diff| >> shift)))
SSE41 INLINE __m128i constrain(const __m128i p, const __m128i px, const __m128i threshold, const __m128i shift)
{
    const __m128i diff = _mm_sub_epi16(p, px);
    const __m128i adiff = _mm_abs_epi16(diff);
    const __m128i room = _mm_subs_epu16(threshold, _mm_srl_epi16(adiff, shift));
    return _mm_sign_epi16(_mm_min_epu16(adiff, room), diff);
}

SSE41 INLINE void filter(void *dst, const ptrdiff_t stride, const int16_t *tmp, const int pri_strength,
                         const int sec_strength, const int dir, const int damping, const int w, const int h,
                         const int hbd, const int bitdepth_min_8)
{
    const __m128i pri = _mm_set1_epi16((short)pri_strength), sec = _mm_set1_epi16((short)sec_strength);
    const __m128i pri_shift = _mm_cvtsi32_si128(pri_strength ? imax(0, damping - ulog2(pri_strength)) : 0);
    const __m128i sec_shift = _mm_cvtsi32_si128(sec_strength ? damping - ulog2(sec_strength) : 0);
    const int pri_tap = 4 - ((pri_strength >> bitdepth_min_8) & 1);
    const __m128i tap0 = _mm_set1_epi16((short)pri_tap), tap1 = _mm_set1_epi16((short)((pri_tap & 3) | 2));
    const int p0 = dirs[dir + 2][0], p1 = dirs[dir + 2][1];
    const int s0 = dirs[dir + 4][0], s1 = dirs[dir + 4][1], s2 = dirs[dir][0], s3 = dirs[dir][1];
    const int rows = w == 8 ? 1 : 2;
    for (int y = 0; y < h; y += rows, tmp += rows * TS, dst = (char *)dst + rows * stride) {
        const __m128i px = taps(tmp, 0, w);
        __m128i sum = _mm_setzero_si128(), mn = px, mx = px;
        if (pri_strength) {
            const __m128i a = taps(tmp, p0, w), b = taps(tmp, -p0, w);
            const __m128i c = taps(tmp, p1, w), d = taps(tmp, -p1, w);
            sum = _mm_add_epi16(sum, _mm_mullo_epi16(tap0, _mm_add_epi16(constrain(a, px, pri, pri_shift),
                                                                         constrain(b, px, pri, pri_shift))));
            sum = _mm_add_epi16(sum, _mm_mullo_epi16(tap1, _mm_add_epi16(constrain(c, px, pri, pri_shift),
                                                                         constrain(d, px, pri, pri_shift))));
            if (sec_strength) {
                mn = _mm_min_epu16(_mm_min_epu16(mn, a), _mm_min_epu16(b, _mm_min_epu16(c, d)));
                mx = _mm_max_epi16(_mm_max_epi16(mx, a), _mm_max_epi16(b, _mm_max_epi16(c, d)));
            }
        }
        if (sec_strength) {
            const int off[2][2] = { { s0, s2 }, { s1, s3 } };
            for (int k = 0; k < 2; k++) {
                const __m128i a = taps(tmp, off[k][0], w), b = taps(tmp, -off[k][0], w);
                const __m128i c = taps(tmp, off[k][1], w), d = taps(tmp, -off[k][1], w);
                __m128i s = _mm_add_epi16(_mm_add_epi16(constrain(a, px, sec, sec_shift), constrain(b, px, sec, sec_shift)),
                                          _mm_add_epi16(constrain(c, px, sec, sec_shift), constrain(d, px, sec, sec_shift)));
                sum = _mm_add_epi16(sum, k ? s : _mm_add_epi16(s, s)); // taps 2, then 1
                if (pri_strength) {
                    mn = _mm_min_epu16(_mm_min_epu16(mn, a), _mm_min_epu16(b, _mm_min_epu16(c, d)));
                    mx = _mm_max_epi16(_mm_max_epi16(mx, a), _mm_max_epi16(b, _mm_max_epi16(c, d)));
                }
            }
        }
        // px + ((sum - (sum < 0) + 8) >> 4), clipped to the taps' range when both filters ran
        __m128i v = _mm_add_epi16(px, _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(sum, _mm_srai_epi16(sum, 15)),
                                                                   _mm_set1_epi16(8)), 4));
        if (pri_strength && sec_strength)
            v = _mm_max_epi16(_mm_min_epi16(v, mx), mn);
        if (hbd) { // within the pixels' range already, as in the C
            if (w == 8) {
                _mm_storeu_si128((__m128i *)dst, v);
            } else {
                _mm_storel_epi64((__m128i *)dst, v);
                _mm_storel_epi64((__m128i *)((char *)dst + stride), _mm_srli_si128(v, 8));
            }
            continue;
        }
        v = _mm_packus_epi16(v, v);
        if (w == 8) {
            _mm_storel_epi64((__m128i *)dst, v);
        } else {
            const int32_t lo = _mm_cvtsi128_si32(v), hi = _mm_cvtsi128_si32(_mm_srli_si128(v, 4));
            memcpy(dst, &lo, 4);
            memcpy((char *)dst + stride, &hi, 4);
        }
    }
}

#define CDEF_FN(w, h)                                                                                       \
SSE41 static void cdef_filter_##w##x##h##_8bpc_sse41(uint8_t *const dst, const ptrdiff_t stride,            \
                                                     const uint8_t (*left)[2], const uint8_t *const top,    \
                                                     const uint8_t *const bottom, const int pri_strength,   \
                                                     const int sec_strength, const int dir,                 \
                                                     const int damping, const enum CdefEdgeFlags edges)     \
{                                                                                                           \
    int16_t tmp_buf[(h + 4) * TS + 8];                                                                      \
    int16_t *const tmp = tmp_buf + 2 * TS + 2;                                                              \
    pad(tmp, dst, stride, left, top, bottom, w, h, edges, 0);                                               \
    filter(dst, stride, tmp, pri_strength, sec_strength, dir, damping, w, h, 0, 0);                         \
}                                                                                                           \
SSE41 static void cdef_filter_##w##x##h##_16bpc_sse41(uint16_t *const dst, const ptrdiff_t stride,          \
                                                      const uint16_t (*left)[2], const uint16_t *const top, \
                                                      const uint16_t *const bottom, const int pri_strength,  \
                                                      const int sec_strength, const int dir,                \
                                                      const int damping, const enum CdefEdgeFlags edges,    \
                                                      const int bitdepth_max)                               \
{                                                                                                           \
    int16_t tmp_buf[(h + 4) * TS + 8];                                                                      \
    int16_t *const tmp = tmp_buf + 2 * TS + 2;                                                              \
    pad(tmp, dst, stride, left, top, bottom, w, h, edges, 1);                                               \
    filter(dst, stride, tmp, pri_strength, sec_strength, dir, damping, w, h, 1,                             \
           24 - __builtin_clz((unsigned)bitdepth_max));                                                     \
}

CDEF_FN(8, 8)
CDEF_FN(4, 8)
CDEF_FN(4, 4)

// cdef_find_dir: the eight directions' line sums of the 8x8 block (pixels at
// 8-bit scale, - 128) as 16-bit lanes, each direction's cost as the C's sum
// of weighted squares (pmaddwd against a zero partner gives the 32-bit squares).

// Rows shifted toward higher lanes by n (0-7) across a pair of registers
INLINE void shift_lanes(const __m128i v, const int n, __m128i *const lo, __m128i *const hi) {
    switch (n) { // the shifts take constants
    case 0: *lo = v; *hi = _mm_setzero_si128(); break;
    case 1: *lo = _mm_slli_si128(v, 2); *hi = _mm_srli_si128(v, 14); break;
    case 2: *lo = _mm_slli_si128(v, 4); *hi = _mm_srli_si128(v, 12); break;
    case 3: *lo = _mm_slli_si128(v, 6); *hi = _mm_srli_si128(v, 10); break;
    case 4: *lo = _mm_slli_si128(v, 8); *hi = _mm_srli_si128(v, 8); break;
    case 5: *lo = _mm_slli_si128(v, 10); *hi = _mm_srli_si128(v, 6); break;
    case 6: *lo = _mm_slli_si128(v, 12); *hi = _mm_srli_si128(v, 4); break;
    default: *lo = _mm_slli_si128(v, 14); *hi = _mm_srli_si128(v, 2); break;
    }
}

// Sum over lanes of v[i]^2 * w[i] (w: 8 32-bit weights for the 8 lanes)
SSE41 INLINE uint32_t weighted_squares(const __m128i v, const int32_t *const w) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i a = _mm_madd_epi16(_mm_unpacklo_epi16(v, zero), _mm_unpacklo_epi16(v, zero));
    const __m128i b = _mm_madd_epi16(_mm_unpackhi_epi16(v, zero), _mm_unpackhi_epi16(v, zero));
    __m128i s = _mm_add_epi32(_mm_mullo_epi32(a, _mm_loadu_si128((const __m128i *)w)),
                              _mm_mullo_epi32(b, _mm_loadu_si128((const __m128i *)(w + 4))));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0x4e));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0xb1));
    return (uint32_t)_mm_cvtsi128_si32(s);
}

static const int32_t w_hv[8] = { 105, 105, 105, 105, 105, 105, 105, 105 };
static const int32_t w_diag[16] = { 840, 420, 280, 210, 168, 140, 120, 105, 120, 140, 168, 210, 280, 420, 840, 0 };
static const int32_t w_alt[16] = { 420, 210, 140, 105, 105, 105, 105, 105, 140, 210, 420, 0, 0, 0, 0, 0 };

SSE41 INLINE int find_dir(const void *const img, const ptrdiff_t stride, unsigned *const var, const int hbd,
                          const int bitdepth_min_8)
{
    const __m128i zero = _mm_setzero_si128(), bias = _mm_set1_epi16(128);
    const __m128i reverse = _mm_setr_epi8(14, 15, 12, 13, 10, 11, 8, 9, 6, 7, 4, 5, 2, 3, 0, 1);
    const __m128i down = _mm_cvtsi32_si128(bitdepth_min_8);
    __m128i r[8];
    for (int y = 0; y < 8; y++) {
        const char *const row = (const char *)img + y * stride;
        r[y] = _mm_sub_epi16(hbd ? _mm_srl_epi16(_mm_loadu_si128((const __m128i *)row), down)
                                 : _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)row), zero), bias);
    }

    // horizontal and vertical lines
    const __m128i a = _mm_hadd_epi16(r[0], r[1]), b = _mm_hadd_epi16(r[2], r[3]);
    const __m128i c = _mm_hadd_epi16(r[4], r[5]), d = _mm_hadd_epi16(r[6], r[7]);
    const __m128i rows = _mm_hadd_epi16(_mm_hadd_epi16(a, b), _mm_hadd_epi16(c, d));
    __m128i cols = r[0];
    for (int y = 1; y < 8; y++)
        cols = _mm_add_epi16(cols, r[y]);

    // diagonals: [0] at y + x, [1] at 7 + y - x
    __m128i d0lo = zero, d0hi = zero, d1lo = zero, d1hi = zero;
    // alternates: [0] at y + (x >> 1), [1] at 3 + y - (x >> 1), [2] at 3 - (y >> 1) + x, [3] at (y >> 1) + x
    __m128i a0lo = zero, a0hi = zero, a1lo = zero, a1hi = zero, a2lo = zero, a2hi = zero, a3lo = zero, a3hi = zero;
    const __m128i low4 = _mm_setr_epi16(-1, -1, -1, -1, 0, 0, 0, 0);
    for (int y = 0; y < 8; y++) {
        __m128i lo, hi;
        shift_lanes(r[y], y, &lo, &hi);
        d0lo = _mm_add_epi16(d0lo, lo);
        d0hi = _mm_add_epi16(d0hi, hi);
        shift_lanes(_mm_shuffle_epi8(r[y], reverse), y, &lo, &hi);
        d1lo = _mm_add_epi16(d1lo, lo);
        d1hi = _mm_add_epi16(d1hi, hi);
        const __m128i pairs = _mm_and_si128(_mm_hadd_epi16(r[y], r[y]), low4); // lane k: x = 2k, 2k + 1
        shift_lanes(pairs, y, &lo, &hi);
        a0lo = _mm_add_epi16(a0lo, lo);
        a0hi = _mm_add_epi16(a0hi, hi);
        const __m128i rpairs = _mm_shufflelo_epi16(pairs, 0x1b); // lane k: 3 - k
        shift_lanes(rpairs, y, &lo, &hi);
        a1lo = _mm_add_epi16(a1lo, lo);
        a1hi = _mm_add_epi16(a1hi, hi);
    }
    for (int k = 0; k < 4; k++) {
        const __m128i rr = _mm_add_epi16(r[2 * k], r[2 * k + 1]);
        __m128i lo, hi;
        shift_lanes(rr, 3 - k, &lo, &hi);
        a2lo = _mm_add_epi16(a2lo, lo);
        a2hi = _mm_add_epi16(a2hi, hi);
        shift_lanes(rr, k, &lo, &hi);
        a3lo = _mm_add_epi16(a3lo, lo);
        a3hi = _mm_add_epi16(a3hi, hi);
    }

    unsigned cost[8];
    cost[2] = weighted_squares(rows, w_hv);
    cost[6] = weighted_squares(cols, w_hv);
    cost[0] = weighted_squares(d0lo, w_diag) + weighted_squares(d0hi, w_diag + 8);
    cost[4] = weighted_squares(d1lo, w_diag) + weighted_squares(d1hi, w_diag + 8);
    cost[1] = weighted_squares(a0lo, w_alt) + weighted_squares(a0hi, w_alt + 8);
    cost[3] = weighted_squares(a1lo, w_alt) + weighted_squares(a1hi, w_alt + 8);
    cost[5] = weighted_squares(a2lo, w_alt) + weighted_squares(a2hi, w_alt + 8);
    cost[7] = weighted_squares(a3lo, w_alt) + weighted_squares(a3hi, w_alt + 8);

    int best_dir = 0;
    unsigned best_cost = cost[0];
    for (int n = 1; n < 8; n++) {
        if (cost[n] > best_cost) {
            best_cost = cost[n];
            best_dir = n;
        }
    }
    *var = (best_cost - (cost[best_dir ^ 4])) >> 10;
    return best_dir;
}

SSE41 static int cdef_find_dir_8bpc_sse41(const uint8_t *const img, const ptrdiff_t stride, unsigned *const var) {
    return find_dir(img, stride, var, 0, 0);
}

SSE41 static int cdef_find_dir_16bpc_sse41(const uint16_t *const img, const ptrdiff_t stride, unsigned *const var,
                                           const int bitdepth_max) {
    return find_dir(img, stride, var, 1, 24 - __builtin_clz((unsigned)bitdepth_max));
}

// Av1CdefDSPContext, whichever bit depth's
typedef void (*any_fn)(void);
typedef struct CdefTable {
    any_fn dir;
    any_fn fb[3];
} CdefTable;

COLD void av1_cdef_dsp_init_x86_8bpc(void *const ctx) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    CdefTable *const c = ctx;
    init_dirs();
    c->dir = (any_fn)cdef_find_dir_8bpc_sse41;
    c->fb[0] = (any_fn)cdef_filter_8x8_8bpc_sse41;
    c->fb[1] = (any_fn)cdef_filter_4x8_8bpc_sse41;
    c->fb[2] = (any_fn)cdef_filter_4x4_8bpc_sse41;
}

COLD void av1_cdef_dsp_init_x86_16bpc(void *const ctx) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    CdefTable *const c = ctx;
    init_dirs();
    c->dir = (any_fn)cdef_find_dir_16bpc_sse41;
    c->fb[0] = (any_fn)cdef_filter_8x8_16bpc_sse41;
    c->fb[1] = (any_fn)cdef_filter_4x8_16bpc_sse41;
    c->fb[2] = (any_fn)cdef_filter_4x4_16bpc_sse41;
}
