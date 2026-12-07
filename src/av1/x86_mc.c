// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// x86_mc.c - GVG Player: motion compensation (the unscaled 8-tap put and
// prep of mc_tmpl.c), 8-bit in SSSE3, 10/12-bit in SSE4.1; further down the
// warped and the scaled (reference scaling) ones, edge extension and
// super-resolution upscaling, SSE4.1. Same arithmetic
// as the C, eight pixels at a time. At 8 bits a pass over bytes sums pairs of
// taps (pmaddubsw), and every filter keeps such sums within 16 bits ([-7140,
// 23460] for any bytes); the vertical pass of a 2-D filter runs on 16-bit
// intermediates and sums in 32 bits (pmaddwd). Above 8 bits every pass sums
// pixel pairs in 32 bits (pmaddwd). Blocks 2 pixels wide stay with the C.
#include "config.h"

#include <smmintrin.h>
#include <string.h>

#define BITDEPTH 8
#include "bitdepth.h"
#include "cpu.h"
#include "levels.h"
#include "mc.h"
#include "tables.h"

#define SSSE3 __attribute__((target("ssse3")))

typedef void (*any_mc_fn)(void);
typedef void (*put16_fn)(uint16_t *dst, ptrdiff_t dst_stride, const uint16_t *src, ptrdiff_t src_stride, int w,
                         int h, int mx, int my, int bitdepth_max);
typedef void (*prep16_fn)(int16_t *tmp, const uint16_t *src, ptrdiff_t src_stride, int w, int h, int mx, int my,
                          int bitdepth_max);

static mc_fn c_mc[N_2D_FILTERS];
static mct_fn c_mct[N_2D_FILTERS];

// The filter for a fraction (0: none): 4-tap versions for blocks 4 wide or tall
static const int8_t *subpel_filter(const int type, const int frac, const int size) {
    if (!frac)
        return NULL;
    return av1_mc_subpel_filters[size > 4 ? type : 3 + (type & 1)][frac - 1];
}

// Taps as byte pairs (0,1) (2,3) (4,5) (6,7) for pmaddubsw
SSSE3 static void byte_taps(const int8_t *const f, __m128i t[4]) {
    for (int k = 0; k < 4; k++)
        t[k] = _mm_set1_epi16((short)((uint8_t)f[2 * k] | (uint16_t)((uint8_t)f[2 * k + 1] << 8)));
}

// Taps as 16-bit pairs for pmaddwd
static void word_taps(const int8_t *const f, __m128i t[4]) {
    for (int k = 0; k < 4; k++)
        t[k] = _mm_set1_epi32((int)((uint16_t)f[2 * k] | (uint32_t)(uint16_t)f[2 * k + 1] << 16));
}

// The horizontal sums of eight pixels from s[-3..11]
SSSE3 static inline __m128i h_sum(const uint8_t *const s, const __m128i t[4]) {
    const __m128i v = _mm_loadu_si128((const __m128i *)(s - 3));
    const __m128i a = _mm_maddubs_epi16(_mm_shuffle_epi8(v, _mm_setr_epi8(0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8)), t[0]);
    const __m128i b = _mm_maddubs_epi16(_mm_shuffle_epi8(v, _mm_setr_epi8(2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10)), t[1]);
    const __m128i c = _mm_maddubs_epi16(_mm_shuffle_epi8(v, _mm_setr_epi8(4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12)), t[2]);
    const __m128i d = _mm_maddubs_epi16(_mm_shuffle_epi8(v, _mm_setr_epi8(6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14)), t[3]);
    return _mm_add_epi16(_mm_add_epi16(a, b), _mm_add_epi16(c, d));
}

// The vertical sums of eight pixels from rows s[-3 * stride .. 4 * stride]
SSSE3 static inline __m128i v_sum(const uint8_t *const s, const ptrdiff_t stride, const __m128i t[4]) {
    __m128i sum = _mm_setzero_si128();
    for (int k = 0; k < 4; k++) {
        const __m128i r0 = _mm_loadl_epi64((const __m128i *)(s + (2 * k - 3) * stride));
        const __m128i r1 = _mm_loadl_epi64((const __m128i *)(s + (2 * k - 2) * stride));
        sum = _mm_add_epi16(sum, _mm_maddubs_epi16(_mm_unpacklo_epi8(r0, r1), t[k]));
    }
    return sum;
}

// The vertical sums (32 bits) of eight columns of 16-bit rows m[-3 * 8 .. 4 * 8]
static inline void v_sum32(const int16_t *const m, const __m128i t[4], __m128i *const lo, __m128i *const hi) {
    __m128i a = _mm_setzero_si128(), b = _mm_setzero_si128();
    for (int k = 0; k < 4; k++) {
        const __m128i r0 = _mm_load_si128((const __m128i *)(m + (2 * k - 3) * 8));
        const __m128i r1 = _mm_load_si128((const __m128i *)(m + (2 * k - 2) * 8));
        a = _mm_add_epi32(a, _mm_madd_epi16(_mm_unpacklo_epi16(r0, r1), t[k]));
        b = _mm_add_epi32(b, _mm_madd_epi16(_mm_unpackhi_epi16(r0, r1), t[k]));
    }
    *lo = a;
    *hi = b;
}

static inline void store_pixels(uint8_t *const dst, const __m128i v16, const int w) {
    const __m128i v = _mm_packus_epi16(v16, v16);
    if (w >= 8) {
        _mm_storel_epi64((__m128i *)dst, v);
    } else {
        const int32_t x = _mm_cvtsi128_si32(v);
        memcpy(dst, &x, 4);
    }
}

static inline void store_tmp(int16_t *const tmp, const __m128i v, const int w) {
    if (w >= 8)
        _mm_storeu_si128((__m128i *)tmp, v);
    else
        _mm_storel_epi64((__m128i *)tmp, v);
}

// n bytes (16 to 256) of each of h rows, in 16-byte moves
static inline __attribute__((always_inline)) void copy_wide(char *d, const ptrdiff_t ds, const char *s,
                                                            const ptrdiff_t ss, const int n, int h) {
    for (; h > 0; h--, d += ds, s += ss)
        for (int x = 0; x < n; x += 16)
            _mm_storeu_si128((__m128i *)(d + x), _mm_loadu_si128((const __m128i *)(s + x)));
}

// The put of a block whose motion vector is whole pixels: its rows of n bytes
// (a block's width, 4 to 128 pixels, times 1 or 2 bytes) copied by moves of
// that size, inlined, where memcpy took a call and its size tests per row
static inline __attribute__((always_inline)) void copy_block(void *const dst, const ptrdiff_t ds, const void *const src,
                                                             const ptrdiff_t ss, const int n, int h) {
    char *d = dst;
    const char *s = src;
    switch (n) {
    case 4:
        for (; h > 0; h--, d += ds, s += ss) {
            uint32_t v;
            memcpy(&v, s, 4);
            memcpy(d, &v, 4);
        }
        return;
    case 8:
        for (; h > 0; h--, d += ds, s += ss)
            _mm_storel_epi64((__m128i *)d, _mm_loadl_epi64((const __m128i *)s));
        return;
    case 16: copy_wide(d, ds, s, ss, 16, h); return;
    case 32: copy_wide(d, ds, s, ss, 32, h); return;
    case 64: copy_wide(d, ds, s, ss, 64, h); return;
    case 128: copy_wide(d, ds, s, ss, 128, h); return;
    case 256: copy_wide(d, ds, s, ss, 256, h); return;
    default:
        for (; h > 0; h--, d += ds, s += ss)
            memcpy(d, s, (size_t)n);
    }
}

// put (prep: !dst, the 16-bit intermediates into tmp) for one filter pair
SSSE3 static inline __attribute__((always_inline)) void
mc_8tap(uint8_t *dst, const ptrdiff_t dst_stride, int16_t *tmp, const uint8_t *src, const ptrdiff_t src_stride,
        const int w, const int h, const int mx, const int my, const int filter_type)
{
    const int8_t *const fh = subpel_filter(filter_type & 3, mx, w);
    const int8_t *const fv = subpel_filter(filter_type >> 2, my, h);
    const int step = w < 8 ? 4 : 8;
    __m128i th[4], tv[4];
    if (fh && fv) {
        __m128i tv32[4];
        byte_taps(fh, th);
        word_taps(fv, tv32);
        // An 8-column strip at a time: the rows' horizontal pass into mid, then down it
        _Alignas(16) int16_t mid[(128 + 7) * 8];
        for (int x = 0; x < w; x += step) {
            const uint8_t *s = src + x - 3 * src_stride;
            for (int y = 0; y < h + 7; y++, s += src_stride)
                _mm_store_si128((__m128i *)(mid + y * 8),
                                _mm_srai_epi16(_mm_add_epi16(h_sum(s, th), _mm_set1_epi16(2)), 2));
            for (int y = 0; y < h; y++) {
                __m128i lo, hi;
                v_sum32(mid + (y + 3) * 8, tv32, &lo, &hi);
                if (dst) { // (sum + 512) >> 10
                    const __m128i r = _mm_set1_epi32(512);
                    lo = _mm_srai_epi32(_mm_add_epi32(lo, r), 10);
                    hi = _mm_srai_epi32(_mm_add_epi32(hi, r), 10);
                    store_pixels(dst + y * dst_stride + x, _mm_packs_epi32(lo, hi), w);
                } else { // (sum + 32) >> 6
                    const __m128i r = _mm_set1_epi32(32);
                    lo = _mm_srai_epi32(_mm_add_epi32(lo, r), 6);
                    hi = _mm_srai_epi32(_mm_add_epi32(hi, r), 6);
                    store_tmp(tmp + y * w + x, _mm_packs_epi32(lo, hi), w);
                }
            }
        }
    } else if (fh) {
        byte_taps(fh, th);
        for (int y = 0; y < h; y++, src += src_stride)
            for (int x = 0; x < w; x += step) {
                const __m128i s = h_sum(src + x, th);
                if (dst)
                    store_pixels(dst + y * dst_stride + x, _mm_srai_epi16(_mm_add_epi16(s, _mm_set1_epi16(34)), 6), w);
                else
                    store_tmp(tmp + y * w + x, _mm_srai_epi16(_mm_add_epi16(s, _mm_set1_epi16(2)), 2), w);
            }
    } else if (fv) {
        byte_taps(fv, tv);
        for (int y = 0; y < h; y++, src += src_stride)
            for (int x = 0; x < w; x += step) {
                const __m128i s = v_sum(src + x, src_stride, tv);
                if (dst)
                    store_pixels(dst + y * dst_stride + x, _mm_srai_epi16(_mm_add_epi16(s, _mm_set1_epi16(32)), 6), w);
                else
                    store_tmp(tmp + y * w + x, _mm_srai_epi16(_mm_add_epi16(s, _mm_set1_epi16(2)), 2), w);
            }
    } else if (dst) {
        copy_block(dst, dst_stride, src, src_stride, w, h);
    } else {
        for (int y = 0; y < h; y++, src += src_stride)
            for (int x = 0; x < w; x += step) { // src << 4
                const __m128i s = _mm_loadl_epi64((const __m128i *)(src + x));
                store_tmp(tmp + y * w + x, _mm_slli_epi16(_mm_unpacklo_epi8(s, _mm_setzero_si128()), 4), w);
            }
    }
}

#define FILTER_FNS(type, type_h, type_v)                                                                   \
SSSE3 static void put_8tap_##type##_ssse3(pixel *const dst, const ptrdiff_t dst_stride,                    \
                                          const pixel *const src, const ptrdiff_t src_stride,              \
                                          const int w, const int h, const int mx, const int my)            \
{                                                                                                          \
    if (w < 4)                                                                                             \
        c_mc[FILTER_2D_8TAP_##type](dst, dst_stride, src, src_stride, w, h, mx, my);                       \
    else                                                                                                   \
        mc_8tap(dst, dst_stride, NULL, src, src_stride, w, h, mx, my, type_h | (type_v << 2));             \
}                                                                                                          \
SSSE3 static void prep_8tap_##type##_ssse3(int16_t *const tmp, const pixel *const src,                     \
                                           const ptrdiff_t src_stride, const int w, const int h,           \
                                           const int mx, const int my)                                     \
{                                                                                                          \
    if (w < 4)                                                                                             \
        c_mct[FILTER_2D_8TAP_##type](tmp, src, src_stride, w, h, mx, my);                                  \
    else                                                                                                   \
        mc_8tap(NULL, 0, tmp, src, src_stride, w, h, mx, my, type_h | (type_v << 2));                      \
}

FILTER_FNS(REGULAR,        AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_REGULAR)
FILTER_FNS(REGULAR_SHARP,  AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_SHARP)
FILTER_FNS(REGULAR_SMOOTH, AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_SMOOTH)
FILTER_FNS(SMOOTH,         AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_SMOOTH)
FILTER_FNS(SMOOTH_REGULAR, AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_REGULAR)
FILTER_FNS(SMOOTH_SHARP,   AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_SHARP)
FILTER_FNS(SHARP,          AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_SHARP)
FILTER_FNS(SHARP_REGULAR,  AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_REGULAR)
FILTER_FNS(SHARP_SMOOTH,   AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_SMOOTH)

// --- 10 and 12 bits (SSE4.1): 16-bit pixels, the taps applied to pairs of
// them (pmaddwd) with 32-bit sums. intermediate_bits ib is 14 - bitdepth; as
// in the C the first pass of a 2-D filter is kept in 16 bits (wrapping like
// the C's int16_t), and prep's output is biased by -8192 and kept likewise.
#define SSE41 __attribute__((target("sse4.1")))
#define INLINE static inline __attribute__((always_inline))

static any_mc_fn c16_mc[N_2D_FILTERS], c16_mct[N_2D_FILTERS];

// Tap pairs (0,1) (2,3) (4,5) (6,7) as 16-bit pairs for pmaddwd
static void pair_taps(const int8_t *const f, __m128i t[4]) {
    for (int k = 0; k < 4; k++)
        t[k] = _mm_set1_epi32((int)((uint16_t)f[2 * k] | (uint32_t)(uint16_t)f[2 * k + 1] << 16));
}

// Sums over the pairs of rows (or shifted loads) a[k], b[k]: lanes 0-3 into lo, 4-7 into hi
INLINE void madd4(const __m128i a[4], const __m128i b[4], const __m128i t[4], __m128i *const lo, __m128i *const hi) {
    __m128i l = _mm_setzero_si128(), h = _mm_setzero_si128();
    for (int k = 0; k < 4; k++) {
        l = _mm_add_epi32(l, _mm_madd_epi16(_mm_unpacklo_epi16(a[k], b[k]), t[k]));
        h = _mm_add_epi32(h, _mm_madd_epi16(_mm_unpackhi_epi16(a[k], b[k]), t[k]));
    }
    *lo = l;
    *hi = h;
}

// Eight (n 8) or four 16-bit values at p
INLINE __m128i load16(const void *const p, const int n) {
    return n == 8 ? _mm_loadu_si128((const __m128i *)p) : _mm_loadl_epi64((const __m128i *)p);
}

// The horizontal 8-tap sums of n pixels s[0..n-1] (reading s[-3 .. n + 3])
INLINE void h_sum16(const uint16_t *const s, const __m128i t[4], const int n, __m128i *const lo, __m128i *const hi) {
    __m128i a[4], b[4];
    for (int k = 0; k < 4; k++) {
        a[k] = load16(s + 2 * k - 3, n);
        b[k] = load16(s + 2 * k - 2, n);
    }
    madd4(a, b, t, lo, hi);
}

// The vertical 8-tap sums of n 16-bit values from rows p[-3 * stride .. 4 * stride] (stride in elements)
INLINE void v_sum16(const void *const p, const ptrdiff_t stride, const __m128i t[4], const int n, __m128i *const lo,
                    __m128i *const hi) {
    const int16_t *const s = p;
    __m128i a[4], b[4];
    for (int k = 0; k < 4; k++) {
        a[k] = load16(s + (2 * k - 3) * stride, n);
        b[k] = load16(s + (2 * k - 2) * stride, n);
    }
    madd4(a, b, t, lo, hi);
}

// (v + rnd) >> sh in each 32-bit lane
SSE41 INLINE __m128i round32(const __m128i v, const __m128i rnd, const __m128i sh) {
    return _mm_sra_epi32(_mm_add_epi32(v, rnd), sh);
}

// 32-bit lanes cut to their low 16 bits, as the C's int16_t keeps them
SSE41 INLINE __m128i cut16(const __m128i lo, const __m128i hi) {
    return _mm_packs_epi32(_mm_srai_epi32(_mm_slli_epi32(lo, 16), 16), _mm_srai_epi32(_mm_slli_epi32(hi, 16), 16));
}

INLINE void store16(void *const p, const __m128i v, const int n) {
    if (n == 8)
        _mm_storeu_si128((__m128i *)p, v);
    else
        _mm_storel_epi64((__m128i *)p, v);
}

// put (prep: !dst, into tmp) for one filter pair at 16 bits per pixel; strides in bytes
SSE41 INLINE void mc_8tap16(uint16_t *dst, const ptrdiff_t dst_stride, int16_t *tmp, const uint16_t *src,
                            const ptrdiff_t src_stride, const int w, const int h, const int mx, const int my,
                            const int filter_type, const int bitdepth_max)
{
    const int8_t *const fh = subpel_filter(filter_type & 3, mx, w);
    const int8_t *const fv = subpel_filter(filter_type >> 2, my, h);
    const int ib = __builtin_clz((unsigned)bitdepth_max) - 18; // intermediate_bits
    const int n = w < 8 ? 4 : 8;
    const ptrdiff_t ss = src_stride >> 1, ds = dst_stride >> 1;
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max), bias = _mm_set1_epi16(8192);
    const __m128i sh0 = _mm_cvtsi32_si128(6 - ib), rnd0 = _mm_set1_epi32((1 << (6 - ib)) >> 1);
    __m128i th[4], tv[4], lo, hi;
    if (fh && fv) {
        pair_taps(fh, th);
        pair_taps(fv, tv);
        const __m128i sh = _mm_cvtsi32_si128(dst ? 6 + ib : 6), rnd = _mm_set1_epi32(dst ? 1 << (5 + ib) : 32);
        _Alignas(16) int16_t mid[(128 + 7) * 8];
        for (int x = 0; x < w; x += n) {
            const uint16_t *s = src + x - 3 * ss;
            for (int y = 0; y < h + 7; y++, s += ss) {
                h_sum16(s, th, n, &lo, &hi);
                _mm_store_si128((__m128i *)(mid + y * 8), cut16(round32(lo, rnd0, sh0), round32(hi, rnd0, sh0)));
            }
            for (int y = 0; y < h; y++) {
                v_sum16(mid + (y + 3) * 8, 8, tv, 8, &lo, &hi);
                lo = round32(lo, rnd, sh);
                hi = round32(hi, rnd, sh);
                if (dst)
                    store16(dst + y * ds + x, _mm_min_epu16(_mm_packus_epi32(lo, hi), pmax), n);
                else
                    store16(tmp + y * w + x, _mm_sub_epi16(cut16(lo, hi), bias), n);
            }
        }
    } else if (fh) {
        pair_taps(fh, th);
        const __m128i rnd = _mm_set1_epi32(32 + ((1 << (6 - ib)) >> 1)), sh = _mm_cvtsi32_si128(6);
        for (int y = 0; y < h; y++, src += ss)
            for (int x = 0; x < w; x += n) {
                h_sum16(src + x, th, n, &lo, &hi);
                if (dst)
                    store16(dst + y * ds + x,
                            _mm_min_epu16(_mm_packus_epi32(round32(lo, rnd, sh), round32(hi, rnd, sh)), pmax), n);
                else
                    store16(tmp + y * w + x, _mm_sub_epi16(cut16(round32(lo, rnd0, sh0), round32(hi, rnd0, sh0)), bias), n);
            }
    } else if (fv) {
        pair_taps(fv, tv);
        const __m128i rnd = _mm_set1_epi32(32), sh = _mm_cvtsi32_si128(6);
        for (int y = 0; y < h; y++, src += ss)
            for (int x = 0; x < w; x += n) {
                v_sum16(src + x, ss, tv, n, &lo, &hi);
                if (dst)
                    store16(dst + y * ds + x,
                            _mm_min_epu16(_mm_packus_epi32(round32(lo, rnd, sh), round32(hi, rnd, sh)), pmax), n);
                else
                    store16(tmp + y * w + x, _mm_sub_epi16(cut16(round32(lo, rnd0, sh0), round32(hi, rnd0, sh0)), bias), n);
            }
    } else if (dst) {
        copy_block(dst, dst_stride, src, src_stride, 2 * w, h);
    } else {
        const __m128i shl = _mm_cvtsi32_si128(ib);
        for (int y = 0; y < h; y++, src += ss)
            for (int x = 0; x < w; x += n) // (src << ib) - 8192
                store16(tmp + y * w + x, _mm_sub_epi16(_mm_sll_epi16(load16(src + x, n), shl), bias), n);
    }
}

#define FILTER_FNS16(type, type_h, type_v)                                                                 \
SSE41 static void put_8tap_##type##_16bpc_sse41(uint16_t *const dst, const ptrdiff_t dst_stride,           \
                                                const uint16_t *const src, const ptrdiff_t src_stride,     \
                                                const int w, const int h, const int mx, const int my,      \
                                                const int bitdepth_max)                                    \
{                                                                                                          \
    if (w < 4)                                                                                             \
        ((put16_fn)(void *)c16_mc[FILTER_2D_8TAP_##type])(dst, dst_stride, src, src_stride, w, h, mx, my,  \
                                                          bitdepth_max);                                   \
    else                                                                                                   \
        mc_8tap16(dst, dst_stride, NULL, src, src_stride, w, h, mx, my, type_h | (type_v << 2),            \
                  bitdepth_max);                                                                           \
}                                                                                                          \
SSE41 static void prep_8tap_##type##_16bpc_sse41(int16_t *const tmp, const uint16_t *const src,            \
                                                 const ptrdiff_t src_stride, const int w, const int h,     \
                                                 const int mx, const int my, const int bitdepth_max)       \
{                                                                                                          \
    if (w < 4)                                                                                             \
        ((prep16_fn)(void *)c16_mct[FILTER_2D_8TAP_##type])(tmp, src, src_stride, w, h, mx, my,            \
                                                            bitdepth_max);                                 \
    else                                                                                                   \
        mc_8tap16(NULL, 0, tmp, src, src_stride, w, h, mx, my, type_h | (type_v << 2), bitdepth_max);      \
}

FILTER_FNS16(REGULAR,        AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_REGULAR)
FILTER_FNS16(REGULAR_SHARP,  AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_SHARP)
FILTER_FNS16(REGULAR_SMOOTH, AV1_FILTER_8TAP_REGULAR, AV1_FILTER_8TAP_SMOOTH)
FILTER_FNS16(SMOOTH,         AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_SMOOTH)
FILTER_FNS16(SMOOTH_REGULAR, AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_REGULAR)
FILTER_FNS16(SMOOTH_SHARP,   AV1_FILTER_8TAP_SMOOTH,  AV1_FILTER_8TAP_SHARP)
FILTER_FNS16(SHARP,          AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_SHARP)
FILTER_FNS16(SHARP_REGULAR,  AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_REGULAR)
FILTER_FNS16(SHARP_SMOOTH,   AV1_FILTER_8TAP_SHARP,   AV1_FILTER_8TAP_SMOOTH)

// --- warped motion (warp_affine_8x8 and _8x8t), every bit depth, SSE4.1: in
// the horizontal pass each output pixel has its own filter, so each is a
// pmaddwd of its eight pixels and taps, the eight sums gathered by phaddd;
// in the vertical pass the eight columns' filters are transposed into one tap
// per lane and applied to pairs of rows. The C's shifts and 16-bit rows.

// 8x8 16-bit values transposed
INLINE void transpose8x8_16(__m128i *const r) {
    __m128i a[8], b[8];
    for (int k = 0; k < 4; k++) {
        a[k] = _mm_unpacklo_epi16(r[2 * k], r[2 * k + 1]);
        a[k + 4] = _mm_unpackhi_epi16(r[2 * k], r[2 * k + 1]);
    }
    for (int k = 0; k < 2; k++) {
        b[k] = _mm_unpacklo_epi32(a[2 * k], a[2 * k + 1]);
        b[k + 2] = _mm_unpackhi_epi32(a[2 * k], a[2 * k + 1]);
        b[k + 4] = _mm_unpacklo_epi32(a[4 + 2 * k], a[4 + 2 * k + 1]);
        b[k + 6] = _mm_unpackhi_epi32(a[4 + 2 * k], a[4 + 2 * k + 1]);
    }
    for (int k = 0; k < 4; k++) {
        r[2 * k] = _mm_unpacklo_epi64(b[2 * k], b[2 * k + 1]);
        r[2 * k + 1] = _mm_unpackhi_epi64(b[2 * k], b[2 * k + 1]);
    }
}

SSE41 INLINE __m128i warp_taps(const int pos) {
    return _mm_cvtepi8_epi16(_mm_loadl_epi64((const __m128i *)av1_mc_warp_filter[64 + ((pos + 512) >> 10)]));
}

// warp_affine_8x8 (dst) or _8x8t (tmp); strides in bytes, tmp_stride in elements
SSE41 INLINE void warp8x8(void *const dst, const ptrdiff_t dst_stride, int16_t *const tmp, const ptrdiff_t tmp_stride,
                          const void *const src, const ptrdiff_t src_stride, const int16_t *const abcd, int mx,
                          int my, const int hbd, const int bitdepth_max)
{
    const int ib = hbd ? __builtin_clz((unsigned)bitdepth_max) - 18 : 4; // intermediate_bits
    const __m128i h_sh = _mm_cvtsi32_si128(7 - ib), h_rnd = _mm_set1_epi32((1 << (7 - ib)) >> 1);
    _Alignas(16) int16_t mid[15 * 8];
    const char *s = (const char *)src - 3 * src_stride;
    for (int y = 0; y < 15; y++, mx += abcd[1], s += src_stride) {
        __m128i m[8];
        for (int x = 0, tmx = mx; x < 8; x++, tmx += abcd[0]) {
            const __m128i p = hbd ? _mm_loadu_si128((const __m128i *)((const uint16_t *)s + x - 3))
                                  : _mm_cvtepu8_epi16(_mm_loadl_epi64((const __m128i *)((const uint8_t *)s + x - 3)));
            m[x] = _mm_madd_epi16(p, warp_taps(tmx));
        }
        const __m128i lo = _mm_hadd_epi32(_mm_hadd_epi32(m[0], m[1]), _mm_hadd_epi32(m[2], m[3]));
        const __m128i hi = _mm_hadd_epi32(_mm_hadd_epi32(m[4], m[5]), _mm_hadd_epi32(m[6], m[7]));
        _mm_store_si128((__m128i *)(mid + y * 8), cut16(round32(lo, h_rnd, h_sh), round32(hi, h_rnd, h_sh)));
    }
    const __m128i v_sh = _mm_cvtsi32_si128(dst ? 7 + ib : 7), v_rnd = _mm_set1_epi32(dst ? 1 << (6 + ib) : 64);
    const __m128i pmax = _mm_set1_epi16((short)(hbd ? bitdepth_max : 255)), bias = _mm_set1_epi16(hbd ? 8192 : 0);
    for (int y = 0; y < 8; y++, my += abcd[3]) {
        __m128i t[8];
        for (int x = 0, tmy = my; x < 8; x++, tmy += abcd[2])
            t[x] = warp_taps(tmy);
        transpose8x8_16(t); // t[k]: tap k of each column's filter
        __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
        for (int j = 0; j < 4; j++) {
            const __m128i r0 = _mm_load_si128((const __m128i *)(mid + (y + 2 * j) * 8));
            const __m128i r1 = _mm_load_si128((const __m128i *)(mid + (y + 2 * j + 1) * 8));
            lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(r0, r1), _mm_unpacklo_epi16(t[2 * j], t[2 * j + 1])));
            hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(r0, r1), _mm_unpackhi_epi16(t[2 * j], t[2 * j + 1])));
        }
        lo = round32(lo, v_rnd, v_sh);
        hi = round32(hi, v_rnd, v_sh);
        if (!dst) {
            _mm_storeu_si128((__m128i *)(tmp + y * tmp_stride), _mm_sub_epi16(cut16(lo, hi), bias));
        } else if (hbd) {
            _mm_storeu_si128((__m128i *)((char *)dst + y * dst_stride), _mm_min_epu16(_mm_packus_epi32(lo, hi), pmax));
        } else {
            const __m128i v = _mm_packus_epi32(lo, hi);
            _mm_storel_epi64((__m128i *)((char *)dst + y * dst_stride), _mm_packus_epi16(v, v));
        }
    }
}

SSE41 static void warp_affine_8x8_8bpc_sse41(uint8_t *const dst, const ptrdiff_t dst_stride, const uint8_t *const src,
                                             const ptrdiff_t src_stride, const int16_t *const abcd, const int mx,
                                             const int my)
{
    warp8x8(dst, dst_stride, NULL, 0, src, src_stride, abcd, mx, my, 0, 255);
}

SSE41 static void warp_affine_8x8t_8bpc_sse41(int16_t *const tmp, const ptrdiff_t tmp_stride, const uint8_t *const src,
                                              const ptrdiff_t src_stride, const int16_t *const abcd, const int mx,
                                              const int my)
{
    warp8x8(NULL, 0, tmp, tmp_stride, src, src_stride, abcd, mx, my, 0, 255);
}

SSE41 static void warp_affine_8x8_16bpc_sse41(uint16_t *const dst, const ptrdiff_t dst_stride,
                                              const uint16_t *const src, const ptrdiff_t src_stride,
                                              const int16_t *const abcd, const int mx, const int my,
                                              const int bitdepth_max)
{
    warp8x8(dst, dst_stride, NULL, 0, src, src_stride, abcd, mx, my, 1, bitdepth_max);
}

SSE41 static void warp_affine_8x8t_16bpc_sse41(int16_t *const tmp, const ptrdiff_t tmp_stride,
                                               const uint16_t *const src, const ptrdiff_t src_stride,
                                               const int16_t *const abcd, const int mx, const int my,
                                               const int bitdepth_max)
{
    warp8x8(NULL, 0, tmp, tmp_stride, src, src_stride, abcd, mx, my, 1, bitdepth_max);
}

// --- scaled motion compensation (put_8tap_scaled_c, prep_8tap_scaled_c and
// the bilinear ones), every bit depth, SSE4.1. Each output column has its own
// source position and filter, the same on every row, so the offsets and taps
// are set up once per strip of 64 columns. Each source row's horizontal pass
// takes the 8 pixels at each column's offset (8 bits: two columns per
// pmaddubsw, the sums by phaddw; above: a pmaddwd per column, the sums by
// unpack and add) into a ring of the 8 latest rows, and each output row
// filters down the 8 rows around its position with its own filter, as the C
// does. A fraction of 0 is the filter {0,0,0,64,0,0,0,0}, which gives the C's
// unfiltered values exactly under the 8-tap shifts. Bilinear is this code with
// filter set 5 (the bilinear weights times 4), which equals the C's bilinear
// exactly: each sum is 4 times the C's and each shift 2 larger.
#define SC_STRIP 64

static const int8_t sc_unit[8] = { 0, 0, 0, 64, 0, 0, 0, 0 };

static inline const int8_t *sc_filter(const int set, const int frac) {
    return frac ? av1_mc_subpel_filters[set][frac - 1] : sc_unit;
}

// The sums of the four 32-bit lanes of each of m[0..3]
SSE41 INLINE __m128i hsum4x4(const __m128i *const m) {
    const __m128i a = _mm_add_epi32(_mm_unpacklo_epi32(m[0], m[1]), _mm_unpackhi_epi32(m[0], m[1]));
    const __m128i b = _mm_add_epi32(_mm_unpacklo_epi32(m[2], m[3]), _mm_unpackhi_epi32(m[2], m[3]));
    return _mm_add_epi32(_mm_unpacklo_epi64(a, b), _mm_unpackhi_epi64(a, b));
}

// The first n bytes of v (2, 4, 8 or 16)
INLINE void store_bytes(void *const p, const __m128i v, const int n) {
    if (n == 16) {
        _mm_storeu_si128((__m128i *)p, v);
    } else if (n == 8) {
        _mm_storel_epi64((__m128i *)p, v);
    } else if (n == 4) {
        const int32_t x = _mm_cvtsi128_si32(v);
        memcpy(p, &x, 4);
    } else {
        const int16_t x = (int16_t)_mm_cvtsi128_si32(v);
        memcpy(p, &x, 2);
    }
}

// put (dst) or prep (!dst, into tmp), scaled; filter_type is type_h | type_v << 2, or -1 for bilinear; strides
// in bytes
SSE41 INLINE void mc_scaled(void *const dst, const ptrdiff_t dst_stride, int16_t *const tmp, const void *const src,
                            const ptrdiff_t src_stride, const int w, const int h, const int mx, const int my,
                            const int dx, const int dy, const int filter_type, const int hbd, const int bitdepth_max)
{
    const int hset = filter_type < 0 ? 5 : w > 4 ? filter_type & 3 : 3 + (filter_type & 1);
    const int vset = filter_type < 0 ? 5 : h > 4 ? filter_type >> 2 : 3 + ((filter_type >> 2) & 1);
    const int ib = hbd ? __builtin_clz((unsigned)bitdepth_max) - 18 : 4; // intermediate_bits
    const int ps = hbd ? 2 : 1;                                          // bytes per pixel
    const __m128i h_sh = _mm_cvtsi32_si128(6 - ib), h_rnd = _mm_set1_epi32((1 << (6 - ib)) >> 1);
    const __m128i v_sh = _mm_cvtsi32_si128(dst ? 6 + ib : 6), v_rnd = _mm_set1_epi32(dst ? 1 << (5 + ib) : 32);
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max), bias = _mm_set1_epi16(hbd ? 8192 : 0);
    _Alignas(16) int16_t ring[8][SC_STRIP]; // source row r's horizontal pass in ring[r & 7]
    __m128i taps[SC_STRIP]; // above 8 bits column i's taps; at 8 bits columns 2i and 2i + 1's in taps[i]
    int off[SC_STRIP];      // the byte offset of column i's first tap pixel in a source row
    for (int x0 = 0; x0 < w; x0 += SC_STRIP) {
        const int sw = w - x0 < SC_STRIP ? w - x0 : SC_STRIP;
        const int n = sw < 8 ? 4 : 8, np = sw < 8 ? 4 : sw; // lanes per step; columns set up (past sw: column sw - 1)
        const int8_t *f[2];
        for (int i = 0; i < np; i++) {
            const int pos = mx + (x0 + (i < sw ? i : sw - 1)) * dx;
            off[i] = ((pos >> 10) - 3) * ps;
            f[i & 1] = sc_filter(hset, (pos & 0x3ff) >> 6);
            if (hbd)
                taps[i] = _mm_cvtepi8_epi16(_mm_loadl_epi64((const __m128i *)f[i & 1]));
            else if (i & 1)
                taps[i >> 1] = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)f[0]),
                                                  _mm_loadl_epi64((const __m128i *)f[1]));
        }
        int pos_y = my, next = -3; // next: the next source row (from src) for the horizontal pass
        for (int y = 0; y < h; y++, pos_y += dy) {
            const int sy = pos_y >> 10;
            for (; next <= sy + 4; next++) {
                const char *const row = (const char *)src + next * src_stride;
                int16_t *const r = ring[next & 7];
                for (int i = 0; i < np; i += n) {
                    __m128i v;
                    if (hbd) {
                        __m128i m[8];
                        for (int k = 0; k < n; k++)
                            m[k] = _mm_madd_epi16(_mm_loadu_si128((const __m128i *)(row + off[i + k])), taps[i + k]);
                        const __m128i lo = round32(hsum4x4(m), h_rnd, h_sh);
                        v = cut16(lo, n == 8 ? round32(hsum4x4(m + 4), h_rnd, h_sh) : lo);
                    } else {
                        __m128i m[4];
                        for (int k = 0; k < n / 2; k++)
                            m[k] = _mm_maddubs_epi16(
                                _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(row + off[i + 2 * k])),
                                                   _mm_loadl_epi64((const __m128i *)(row + off[i + 2 * k + 1]))),
                                taps[(i >> 1) + k]);
                        const __m128i a = _mm_hadd_epi16(m[0], m[1]);
                        v = _mm_hadd_epi16(a, n == 8 ? _mm_hadd_epi16(m[2], m[3]) : a); // the 8-tap sums
                        v = _mm_srai_epi16(_mm_add_epi16(v, _mm_set1_epi16(2)), 2);
                    }
                    store16(r + i, v, n);
                }
            }
            __m128i tv[4];
            pair_taps(sc_filter(vset, (pos_y & 0x3ff) >> 6), tv);
            const int16_t *rows[8]; // source rows sy - 3 .. sy + 4
            for (int k = 0; k < 8; k++)
                rows[k] = ring[(sy - 3 + k) & 7];
            for (int i = 0; i < sw; i += n) {
                __m128i lo = _mm_setzero_si128(), hi = _mm_setzero_si128();
                for (int j = 0; j < 4; j++) {
                    const __m128i r0 = load16(rows[2 * j] + i, n), r1 = load16(rows[2 * j + 1] + i, n);
                    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(r0, r1), tv[j]));
                    if (n == 8)
                        hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(r0, r1), tv[j]));
                }
                lo = round32(lo, v_rnd, v_sh);
                hi = round32(hi, v_rnd, v_sh);
                const int cnt = sw - i < n ? sw - i : n; // columns to store
                if (!dst) {
                    store_bytes(tmp + y * w + x0 + i, _mm_sub_epi16(cut16(lo, hi), bias), cnt * 2);
                } else if (hbd) {
                    store_bytes((char *)dst + y * dst_stride + (x0 + i) * 2,
                                _mm_min_epu16(_mm_packus_epi32(lo, hi), pmax), cnt * 2);
                } else {
                    const __m128i v = _mm_packs_epi32(lo, hi);
                    store_bytes((char *)dst + y * dst_stride + x0 + i, _mm_packus_epi16(v, v), cnt);
                }
            }
        }
    }
}

// One copy per depth and kind; the filter pair is an argument
SSE41 static __attribute__((noinline)) void sc_put8(uint8_t *const dst, const ptrdiff_t dst_stride,
                                                    const uint8_t *const src, const ptrdiff_t src_stride, const int w,
                                                    const int h, const int mx, const int my, const int dx,
                                                    const int dy, const int ft)
{
    mc_scaled(dst, dst_stride, NULL, src, src_stride, w, h, mx, my, dx, dy, ft, 0, 255);
}

SSE41 static __attribute__((noinline)) void sc_prep8(int16_t *const tmp, const uint8_t *const src,
                                                     const ptrdiff_t src_stride, const int w, const int h,
                                                     const int mx, const int my, const int dx, const int dy,
                                                     const int ft)
{
    mc_scaled(NULL, 0, tmp, src, src_stride, w, h, mx, my, dx, dy, ft, 0, 255);
}

SSE41 static __attribute__((noinline)) void sc_put16(uint16_t *const dst, const ptrdiff_t dst_stride,
                                                     const uint16_t *const src, const ptrdiff_t src_stride,
                                                     const int w, const int h, const int mx, const int my,
                                                     const int dx, const int dy, const int ft, const int bitdepth_max)
{
    mc_scaled(dst, dst_stride, NULL, src, src_stride, w, h, mx, my, dx, dy, ft, 1, bitdepth_max);
}

SSE41 static __attribute__((noinline)) void sc_prep16(int16_t *const tmp, const uint16_t *const src,
                                                      const ptrdiff_t src_stride, const int w, const int h,
                                                      const int mx, const int my, const int dx, const int dy,
                                                      const int ft, const int bitdepth_max)
{
    mc_scaled(NULL, 0, tmp, src, src_stride, w, h, mx, my, dx, dy, ft, 1, bitdepth_max);
}

#define SCALED_FNS(type, ft)                                                                                     \
SSE41 static void put_##type##_scaled_8bpc_sse41(uint8_t *const dst, const ptrdiff_t dst_stride,                 \
                                                 const uint8_t *const src, const ptrdiff_t src_stride,           \
                                                 const int w, const int h, const int mx, const int my,           \
                                                 const int dx, const int dy)                                     \
{                                                                                                                \
    sc_put8(dst, dst_stride, src, src_stride, w, h, mx, my, dx, dy, ft);                                         \
}                                                                                                                \
SSE41 static void prep_##type##_scaled_8bpc_sse41(int16_t *const tmp, const uint8_t *const src,                  \
                                                  const ptrdiff_t src_stride, const int w, const int h,          \
                                                  const int mx, const int my, const int dx, const int dy)        \
{                                                                                                                \
    sc_prep8(tmp, src, src_stride, w, h, mx, my, dx, dy, ft);                                                    \
}                                                                                                                \
SSE41 static void put_##type##_scaled_16bpc_sse41(uint16_t *const dst, const ptrdiff_t dst_stride,               \
                                                  const uint16_t *const src, const ptrdiff_t src_stride,         \
                                                  const int w, const int h, const int mx, const int my,          \
                                                  const int dx, const int dy, const int bitdepth_max)            \
{                                                                                                                \
    sc_put16(dst, dst_stride, src, src_stride, w, h, mx, my, dx, dy, ft, bitdepth_max);                          \
}                                                                                                                \
SSE41 static void prep_##type##_scaled_16bpc_sse41(int16_t *const tmp, const uint16_t *const src,                \
                                                   const ptrdiff_t src_stride, const int w, const int h,         \
                                                   const int mx, const int my, const int dx, const int dy,       \
                                                   const int bitdepth_max)                                       \
{                                                                                                                \
    sc_prep16(tmp, src, src_stride, w, h, mx, my, dx, dy, ft, bitdepth_max);                                     \
}

SCALED_FNS(REGULAR,        AV1_FILTER_8TAP_REGULAR | (AV1_FILTER_8TAP_REGULAR << 2))
SCALED_FNS(REGULAR_SHARP,  AV1_FILTER_8TAP_REGULAR | (AV1_FILTER_8TAP_SHARP << 2))
SCALED_FNS(REGULAR_SMOOTH, AV1_FILTER_8TAP_REGULAR | (AV1_FILTER_8TAP_SMOOTH << 2))
SCALED_FNS(SMOOTH,         AV1_FILTER_8TAP_SMOOTH  | (AV1_FILTER_8TAP_SMOOTH << 2))
SCALED_FNS(SMOOTH_REGULAR, AV1_FILTER_8TAP_SMOOTH  | (AV1_FILTER_8TAP_REGULAR << 2))
SCALED_FNS(SMOOTH_SHARP,   AV1_FILTER_8TAP_SMOOTH  | (AV1_FILTER_8TAP_SHARP << 2))
SCALED_FNS(SHARP,          AV1_FILTER_8TAP_SHARP   | (AV1_FILTER_8TAP_SHARP << 2))
SCALED_FNS(SHARP_REGULAR,  AV1_FILTER_8TAP_SHARP   | (AV1_FILTER_8TAP_REGULAR << 2))
SCALED_FNS(SHARP_SMOOTH,   AV1_FILTER_8TAP_SHARP   | (AV1_FILTER_8TAP_SMOOTH << 2))
SCALED_FNS(BILINEAR,       -1)

// --- Edge extension and super-resolution upscaling, both depths ---
// emu_edge builds the block one row at a time from its source row, the nearest
// one inside the picture: the part left of the picture is its first pixel, the
// part inside a copy, the part right of it its last pixel. It moves 16 bytes at
// a time, with moves that overlap at the ends of each part and never pass them.
// That is the C's result exactly (the C copies the rows above and below the
// picture from the nearest row inside).
//
// resize gives each output column a source position and filter that are the
// same on every row, so they are set up once per strip of 64 columns; then the
// strip's rows are filtered. At 8 bits two columns go per pmaddubsw. In every
// row of the filter table, each tap pair (0,1) (2,3) (4,5) (6,7) has one tap
// >= 0 and one <= 0, so no pair sum leaves 16 bits. The total can, but only
// within a range 2^16 wide ([-43860, 11220]), and an offset recovers it from
// the wrapped 16-bit sum. Above 8 bits it is a pmaddwd per column. A strip
// whose taps reach past either end of the source row reads a copy of the part
// of the row it needs, padded with the edge pixels.
static inline int clampi(const int v, const int lo, const int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

// n bytes from s to d
INLINE void copy_n(char *const d, const char *const s, const int n) {
    if (n >= 16) {
        for (int i = 0; i + 16 < n; i += 16)
            _mm_storeu_si128((__m128i *)(d + i), _mm_loadu_si128((const __m128i *)(s + i)));
        _mm_storeu_si128((__m128i *)(d + n - 16), _mm_loadu_si128((const __m128i *)(s + n - 16)));
    } else if (n >= 8) {
        _mm_storel_epi64((__m128i *)d, _mm_loadl_epi64((const __m128i *)s));
        _mm_storel_epi64((__m128i *)(d + n - 8), _mm_loadl_epi64((const __m128i *)(s + n - 8)));
    } else if (n >= 4) {
        uint32_t a, b;
        memcpy(&a, s, 4), memcpy(&b, s + n - 4, 4);
        memcpy(d, &a, 4), memcpy(d + n - 4, &b, 4);
    } else if (n >= 2) {
        uint16_t a, b;
        memcpy(&a, s, 2), memcpy(&b, s + n - 2, 2);
        memcpy(d, &a, 2), memcpy(d + n - 2, &b, 2);
    } else if (n) {
        *d = *s;
    }
}

// n bytes of v (one pixel repeated) at d; n a whole number of pixels
INLINE void fill_n(char *const d, const __m128i v, const int n) {
    if (n >= 16) {
        for (int i = 0; i + 16 < n; i += 16)
            _mm_storeu_si128((__m128i *)(d + i), v);
        _mm_storeu_si128((__m128i *)(d + n - 16), v);
    } else if (n >= 8) {
        _mm_storel_epi64((__m128i *)d, v);
        _mm_storel_epi64((__m128i *)(d + n - 8), v);
    } else if (n >= 4) {
        const uint32_t a = (uint32_t)_mm_cvtsi128_si32(v);
        memcpy(d, &a, 4), memcpy(d + n - 4, &a, 4);
    } else if (n >= 2) {
        const uint16_t a = (uint16_t)_mm_cvtsi128_si32(v);
        memcpy(d, &a, 2), memcpy(d + n - 2, &a, 2);
    } else if (n) {
        *d = (char)_mm_cvtsi128_si32(v);
    }
}

// The pixel at p in every lane
INLINE __m128i splat(const char *const p, const int hbd) {
    return hbd ? _mm_set1_epi16((short)*(const uint16_t *)p) : _mm_set1_epi8(*p);
}

// Strides in bytes
INLINE void emu_edge(const intptr_t bw, const intptr_t bh, const intptr_t iw, const intptr_t ih, const intptr_t x,
                     const intptr_t y, char *const dst, const ptrdiff_t dst_stride, const char *const ref,
                     const ptrdiff_t ref_stride, const int hbd)
{
    const int ps = hbd ? 2 : 1;
    const int left = clampi((int)-x, 0, (int)bw - 1), right = clampi((int)(x + bw - iw), 0, (int)bw - 1);
    const int cw = (int)bw - left - right; // pixels inside the picture
    const char *const r0 = ref + clampi((int)x, 0, (int)iw - 1) * ps;
    for (int j = 0; j < bh; j++) {
        const char *const r = r0 + clampi((int)y + j, 0, (int)ih - 1) * ref_stride;
        char *const d = dst + j * dst_stride;
        if (left)
            fill_n(d, splat(r, hbd), left * ps);
        copy_n(d + left * ps, r, cw * ps);
        if (right)
            fill_n(d + (left + cw) * ps, splat(r + (cw - 1) * ps, hbd), right * ps);
    }
}

#define RS_STRIP 64
#define RS_SPAN 144 // the source pixels a strip may read

// pad[j] = row[clip(lo + j, 0, src_w - 1)] for j < span
INLINE void pad_row(void *const pad, const char *const row, const int lo, const int span, const int src_w,
                    const int hbd)
{
    const int ps = hbd ? 2 : 1;
    const int a = -lo, b = src_w - lo; // pad[j] is row[0] below a, row[src_w - 1] from b on
    int j = 0;
    for (; j < span && j < a; j++)
        memcpy((char *)pad + j * ps, row, (size_t)ps);
    const int e = b < span ? b : span;
    if (e > j) {
        memcpy((char *)pad + j * ps, row + (lo + j) * ps, (size_t)((e - j) * ps));
        j = e;
    }
    for (; j < span; j++)
        memcpy((char *)pad + j * ps, row + (src_w - 1) * ps, (size_t)ps);
}

// The first n bytes of v (n < 16)
INLINE void store_part(char *p, __m128i v, int n) {
    if (n >= 8) {
        _mm_storel_epi64((__m128i *)p, v);
        v = _mm_srli_si128(v, 8), p += 8, n -= 8;
    }
    if (n >= 4) {
        const int32_t a = _mm_cvtsi128_si32(v);
        memcpy(p, &a, 4);
        v = _mm_srli_si128(v, 4), p += 4, n -= 4;
    }
    if (n >= 2) {
        const int16_t a = (int16_t)_mm_cvtsi128_si32(v);
        memcpy(p, &a, 2);
        v = _mm_srli_si128(v, 2), p += 2, n -= 2;
    }
    if (n)
        *p = (char)_mm_cvtsi128_si32(v);
}

// Strides in bytes
SSE41 INLINE void resize(char *const dst, const ptrdiff_t dst_stride, const char *const src,
                         const ptrdiff_t src_stride, const int dst_w, const int h, const int src_w, const int dx,
                         const int mx0, const int hbd, const int bitdepth_max)
{
    const int ps = hbd ? 2 : 1, n = hbd ? 8 : 16; // bytes per pixel; columns per step
    // Columns per strip: the source positions of its first and last may be at most RS_SPAN - 8 apart
    const int adv = (int)(((unsigned)dx + 16383) >> 14); // the most a column's position can advance
    const int cs = adv && (RS_SPAN - 8) / adv + 1 < RS_STRIP ? (RS_SPAN - 8) / adv + 1 : RS_STRIP;
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max), k64 = _mm_set1_epi32(64);
    const __m128i k0 = _mm_set1_epi16(64 + 88 * 128), k88 = _mm_set1_epi16(88);
    _Alignas(16) uint16_t pad[RS_SPAN];
    __m128i taps[RS_STRIP]; // above 8 bits column i's (16-bit); at 8 bits columns 2i and 2i + 1's in taps[i]
    int off[RS_STRIP];      // column i's first tap: its byte offset in the row (or in pad)
    int mx = mx0, src_x = -1;
    for (int x0 = 0; x0 < dst_w; x0 += cs) {
        const int sw = dst_w - x0 < cs ? dst_w - x0 : cs, np = (sw + n - 1) & -n; // columns past sw: sw - 1's
        const int8_t *fl = NULL;
        __m128i prev = _mm_setzero_si128();
        for (int i = 0; i < np; i++) {
            if (i < sw) {
                off[i] = src_x - 3;
                fl = av1_resize_filter[mx >> 8];
                mx += dx;
                src_x += mx >> 14;
                mx &= 0x3fff;
            } else {
                off[i] = off[sw - 1];
            }
            const __m128i t = _mm_loadl_epi64((const __m128i *)fl);
            if (hbd)
                taps[i] = _mm_cvtepi8_epi16(t);
            else if (i & 1)
                taps[i >> 1] = _mm_unpacklo_epi64(prev, t);
            prev = t;
        }
        const int lo = off[0], hi = off[sw - 1] + 7, direct = lo >= 0 && hi < src_w;
        for (int i = 0; i < np; i++)
            off[i] = (off[i] - (direct ? 0 : lo)) * ps;
        for (int y = 0; y < h; y++) {
            const char *b = src + y * src_stride;
            if (!direct) {
                pad_row(pad, b, lo, hi - lo + 1, src_w, hbd);
                b = (const char *)pad;
            }
            char *const out = dst + y * dst_stride + x0 * ps;
            for (int i = 0; i < sw; i += n) {
                __m128i v;
                if (hbd) {
                    __m128i m[8];
                    for (int k = 0; k < 8; k++)
                        m[k] = _mm_madd_epi16(_mm_loadu_si128((const __m128i *)(b + off[i + k])), taps[i + k]);
                    const __m128i l = _mm_srai_epi32(_mm_sub_epi32(k64, hsum4x4(m)), 7);
                    const __m128i r = _mm_srai_epi32(_mm_sub_epi32(k64, hsum4x4(m + 4)), 7);
                    v = _mm_min_epu16(_mm_packus_epi32(l, r), pmax);
                } else {
                    __m128i m[8];
                    for (int k = 0; k < 8; k++)
                        m[k] = _mm_maddubs_epi16(
                            _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(b + off[i + 2 * k])),
                                               _mm_loadl_epi64((const __m128i *)(b + off[i + 2 * k + 1]))),
                            taps[(i >> 1) + k]);
                    // s, the sums mod 2^16: 64 - s + 88 * 128 is in [108, 55188], so unsigned >> 7 gives
                    // ((64 - s) >> 7) + 88
                    const __m128i s0 = _mm_hadd_epi16(_mm_hadd_epi16(m[0], m[1]), _mm_hadd_epi16(m[2], m[3]));
                    const __m128i s1 = _mm_hadd_epi16(_mm_hadd_epi16(m[4], m[5]), _mm_hadd_epi16(m[6], m[7]));
                    v = _mm_packus_epi16(_mm_sub_epi16(_mm_srli_epi16(_mm_sub_epi16(k0, s0), 7), k88),
                                         _mm_sub_epi16(_mm_srli_epi16(_mm_sub_epi16(k0, s1), 7), k88));
                }
                if (sw - i >= n)
                    _mm_storeu_si128((__m128i *)(out + i * ps), v);
                else
                    store_part(out + i * ps, v, (sw - i) * ps);
            }
        }
    }
}

SSE41 static void emu_edge_8bpc_sse41(const intptr_t bw, const intptr_t bh, const intptr_t iw, const intptr_t ih,
                                      const intptr_t x, const intptr_t y, uint8_t *const dst,
                                      const ptrdiff_t dst_stride, const uint8_t *const ref,
                                      const ptrdiff_t ref_stride)
{
    emu_edge(bw, bh, iw, ih, x, y, (char *)dst, dst_stride, (const char *)ref, ref_stride, 0);
}

SSE41 static void emu_edge_16bpc_sse41(const intptr_t bw, const intptr_t bh, const intptr_t iw, const intptr_t ih,
                                       const intptr_t x, const intptr_t y, uint16_t *const dst,
                                       const ptrdiff_t dst_stride, const uint16_t *const ref,
                                       const ptrdiff_t ref_stride)
{
    emu_edge(bw, bh, iw, ih, x, y, (char *)dst, dst_stride, (const char *)ref, ref_stride, 1);
}

SSE41 static void resize_8bpc_sse41(uint8_t *const dst, const ptrdiff_t dst_stride, const uint8_t *const src,
                                    const ptrdiff_t src_stride, const int dst_w, const int h, const int src_w,
                                    const int dx, const int mx)
{
    resize((char *)dst, dst_stride, (const char *)src, src_stride, dst_w, h, src_w, dx, mx, 0, 255);
}

SSE41 static void resize_16bpc_sse41(uint16_t *const dst, const ptrdiff_t dst_stride, const uint16_t *const src,
                                     const ptrdiff_t src_stride, const int dst_w, const int h, const int src_w,
                                     const int dx, const int mx, const int bitdepth_max)
{
    resize((char *)dst, dst_stride, (const char *)src, src_stride, dst_w, h, src_w, dx, mx, 1, bitdepth_max);
}

// The 16-bit Av1MCDSPContext
typedef struct McTable16 {
    any_mc_fn mc[N_2D_FILTERS];
    any_mc_fn mc_scaled[N_2D_FILTERS];
    any_mc_fn mct[N_2D_FILTERS];
    any_mc_fn mct_scaled[N_2D_FILTERS];
    any_mc_fn avg, w_avg, mask, w_mask[3], blend, blend_v, blend_h;
    any_mc_fn warp8x8, warp8x8t;
    any_mc_fn emu_edge, resize;
} McTable16;

COLD void av1_mc_dsp_init_x86_16bpc(void *const ctx) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41))
        return;
    McTable16 *const c = ctx;
#define INIT16(type)                                                       \
    c16_mc[FILTER_2D_8TAP_##type] = c->mc[FILTER_2D_8TAP_##type];          \
    c16_mct[FILTER_2D_8TAP_##type] = c->mct[FILTER_2D_8TAP_##type];        \
    c->mc[FILTER_2D_8TAP_##type] = (any_mc_fn)put_8tap_##type##_16bpc_sse41; \
    c->mct[FILTER_2D_8TAP_##type] = (any_mc_fn)prep_8tap_##type##_16bpc_sse41
    INIT16(REGULAR);
    INIT16(REGULAR_SHARP);
    INIT16(REGULAR_SMOOTH);
    INIT16(SMOOTH);
    INIT16(SMOOTH_REGULAR);
    INIT16(SMOOTH_SHARP);
    INIT16(SHARP);
    INIT16(SHARP_REGULAR);
    INIT16(SHARP_SMOOTH);
#undef INIT16
    c->warp8x8 = (any_mc_fn)warp_affine_8x8_16bpc_sse41;
    c->warp8x8t = (any_mc_fn)warp_affine_8x8t_16bpc_sse41;
#define INIT16S(type, name)                                                         \
    c->mc_scaled[type] = (any_mc_fn)put_##name##_scaled_16bpc_sse41;   \
    c->mct_scaled[type] = (any_mc_fn)prep_##name##_scaled_16bpc_sse41
    INIT16S(FILTER_2D_8TAP_REGULAR, REGULAR);
    INIT16S(FILTER_2D_8TAP_REGULAR_SHARP, REGULAR_SHARP);
    INIT16S(FILTER_2D_8TAP_REGULAR_SMOOTH, REGULAR_SMOOTH);
    INIT16S(FILTER_2D_8TAP_SMOOTH, SMOOTH);
    INIT16S(FILTER_2D_8TAP_SMOOTH_REGULAR, SMOOTH_REGULAR);
    INIT16S(FILTER_2D_8TAP_SMOOTH_SHARP, SMOOTH_SHARP);
    INIT16S(FILTER_2D_8TAP_SHARP, SHARP);
    INIT16S(FILTER_2D_8TAP_SHARP_REGULAR, SHARP_REGULAR);
    INIT16S(FILTER_2D_8TAP_SHARP_SMOOTH, SHARP_SMOOTH);
    INIT16S(FILTER_2D_BILINEAR, BILINEAR);
#undef INIT16S
    c->emu_edge = (any_mc_fn)emu_edge_16bpc_sse41;
    c->resize = (any_mc_fn)resize_16bpc_sse41;
}

COLD void av1_mc_dsp_init_x86_8bpc(Av1MCDSPContext *const c) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSSE3))
        return;
#define INIT(type)                                       \
    c_mc[FILTER_2D_8TAP_##type] = c->mc[FILTER_2D_8TAP_##type];   \
    c_mct[FILTER_2D_8TAP_##type] = c->mct[FILTER_2D_8TAP_##type]; \
    c->mc[FILTER_2D_8TAP_##type] = put_8tap_##type##_ssse3;       \
    c->mct[FILTER_2D_8TAP_##type] = prep_8tap_##type##_ssse3
    INIT(REGULAR);
    INIT(REGULAR_SHARP);
    INIT(REGULAR_SMOOTH);
    INIT(SMOOTH);
    INIT(SMOOTH_REGULAR);
    INIT(SMOOTH_SHARP);
    INIT(SHARP);
    INIT(SHARP_REGULAR);
    INIT(SHARP_SMOOTH);
#undef INIT
    if (av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE41) {
        c->warp8x8 = warp_affine_8x8_8bpc_sse41;
        c->warp8x8t = warp_affine_8x8t_8bpc_sse41;
#define INITS(type, name)                                        \
    c->mc_scaled[type] = put_##name##_scaled_8bpc_sse41;         \
    c->mct_scaled[type] = prep_##name##_scaled_8bpc_sse41
        INITS(FILTER_2D_8TAP_REGULAR, REGULAR);
        INITS(FILTER_2D_8TAP_REGULAR_SHARP, REGULAR_SHARP);
        INITS(FILTER_2D_8TAP_REGULAR_SMOOTH, REGULAR_SMOOTH);
        INITS(FILTER_2D_8TAP_SMOOTH, SMOOTH);
        INITS(FILTER_2D_8TAP_SMOOTH_REGULAR, SMOOTH_REGULAR);
        INITS(FILTER_2D_8TAP_SMOOTH_SHARP, SMOOTH_SHARP);
        INITS(FILTER_2D_8TAP_SHARP, SHARP);
        INITS(FILTER_2D_8TAP_SHARP_REGULAR, SHARP_REGULAR);
        INITS(FILTER_2D_8TAP_SHARP_SMOOTH, SHARP_SMOOTH);
        INITS(FILTER_2D_BILINEAR, BILINEAR);
#undef INITS
        c->emu_edge = emu_edge_8bpc_sse41;
        c->resize = resize_8bpc_sse41;
    }
}
