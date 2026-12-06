// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// x86_lf.c - GVG Player: the deblocking filter (loopfilter_tmpl.c's
// loop_filter_*_sb128*) in SSE2. At 8 bits sixteen pixels of an edge at
// once: four 4-pixel units, each with its own level and filter width,
// applied through per-lane masks. The arithmetic is the C's: the 4-tap
// filter on signed bytes with saturation (adding 3 * (q0 - p0) in three
// saturating steps gives the C's one clip, as the sums move one way), the
// 6-, 8- and 13-tap averages in 16 bits. Vertical edges are filtered across a
// transpose of 16 rows; nothing outside the units the C would filter is
// written. At 10 and 12 bits likewise, eight pixels (two units) in 16-bit lanes.
#include "config.h"

#include <emmintrin.h>
#include <string.h>

#define BITDEPTH 8
#include "bitdepth.h"
#include "cpu.h"
#include "lf_mask.h"
#include "loopfilter.h"

static inline __m128i absdiff(const __m128i a, const __m128i b) {
    return _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a));
}

// a <= b as unsigned bytes: 0xff
static inline __m128i le(const __m128i a, const __m128i b) {
    return _mm_cmpeq_epi8(_mm_subs_epu8(a, b), _mm_setzero_si128());
}

static inline __m128i sel(const __m128i m, const __m128i a, const __m128i b) {
    return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
}

// Signed bytes shifted right (arithmetically) by n
static inline __m128i sra8(const __m128i x, const int n) {
    return _mm_packs_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(x, x), 8 + n), _mm_srai_epi16(_mm_unpackhi_epi8(x, x), 8 + n));
}

// 16-bit sums (lo, hi halves) rounded down by n bits, packed back to bytes
static inline __m128i round_pack(const __m128i lo, const __m128i hi, const int n) {
    const __m128i r = _mm_set1_epi16((short)(1 << (n - 1)));
    return _mm_packus_epi16(_mm_srli_epi16(_mm_add_epi16(lo, r), n), _mm_srli_epi16(_mm_add_epi16(hi, r), n));
}

typedef struct Lanes {
    __m128i e, i, h; // the level's edge, inner and high-variance thresholds
    __m128i on;      // the lane's unit is filtered
    __m128i w6, w8, w16; // its filter width: 6 (chroma), 8 or more, 16
    int maxwd;
} Lanes;

// The edge's samples p6..q6 in r[0..13], filtered in place
static void lf16(__m128i *const r, const Lanes *const k) {
    const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi8(1), all = _mm_set1_epi8(-1);
    const __m128i p3 = r[3], p2 = r[4], p1 = r[5], p0 = r[6], q0 = r[7], q1 = r[8], q2 = r[9], q3 = r[10];
    const __m128i ap1p0 = absdiff(p1, p0), aq1q0 = absdiff(q1, q0);
    const __m128i inner = _mm_max_epu8(ap1p0, aq1q0);
    __m128i m = inner, m6 = inner;
    if (k->maxwd > 4) {
        m6 = _mm_max_epu8(inner, _mm_max_epu8(absdiff(p2, p1), absdiff(q2, q1)));
        m = sel(_mm_or_si128(k->w6, k->w8), m6, m);
        if (k->maxwd > 6)
            m = sel(k->w8, _mm_max_epu8(m6, _mm_max_epu8(absdiff(p3, p2), absdiff(q3, q2))), m);
    }
    const __m128i ap0q0 = absdiff(p0, q0);
    const __m128i edge = _mm_adds_epu8(_mm_adds_epu8(ap0q0, ap0q0),
                                       _mm_and_si128(_mm_srli_epi16(absdiff(p1, q1), 1), _mm_set1_epi8(0x7f)));
    const __m128i fm = _mm_and_si128(_mm_and_si128(le(m, k->i), le(edge, k->e)), k->on);
    if (!_mm_movemask_epi8(fm))
        return;
    const __m128i hev = _mm_xor_si128(le(inner, k->h), all);

    // 4-tap filter on signed samples
    const __m128i t80 = _mm_set1_epi8((char)0x80);
    const __m128i ps1 = _mm_xor_si128(p1, t80), ps0 = _mm_xor_si128(p0, t80);
    const __m128i qs0 = _mm_xor_si128(q0, t80), qs1 = _mm_xor_si128(q1, t80);
    __m128i filt = _mm_and_si128(_mm_subs_epi8(ps1, qs1), hev);
    const __m128i work = _mm_subs_epi8(qs0, ps0);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_and_si128(filt, fm);
    const __m128i f1 = sra8(_mm_adds_epi8(filt, _mm_set1_epi8(4)), 3);
    const __m128i f2 = sra8(_mm_adds_epi8(filt, _mm_set1_epi8(3)), 3);
    __m128i o[14];
    for (int n = 0; n < 14; n++)
        o[n] = r[n];
    o[7] = _mm_xor_si128(_mm_subs_epi8(qs0, f1), t80);
    o[6] = _mm_xor_si128(_mm_adds_epi8(ps0, f2), t80);
    filt = _mm_andnot_si128(hev, sra8(_mm_adds_epi8(f1, one), 1));
    o[8] = _mm_xor_si128(_mm_subs_epi8(qs1, filt), t80);
    o[5] = _mm_xor_si128(_mm_adds_epi8(ps1, filt), t80);

    if (k->maxwd > 4) {
        const __m128i flat_a = le(_mm_max_epu8(inner, _mm_max_epu8(absdiff(p2, p0), absdiff(q2, q0))), one);
        __m128i l[14], h[14];
        for (int n = 0; n < 14; n++) {
            l[n] = _mm_unpacklo_epi8(r[n], zero);
            h[n] = _mm_unpackhi_epi8(r[n], zero);
        }
#define SUM(dst, ...) do { const int w_[] = { __VA_ARGS__ }; dst##l = zero; dst##h = zero;                  \
        for (int s_ = 0; s_ < 14; s_++) if (w_[s_]) {                                                     \
            dst##l = _mm_add_epi16(dst##l, _mm_mullo_epi16(l[s_], _mm_set1_epi16((short)w_[s_])));        \
            dst##h = _mm_add_epi16(dst##h, _mm_mullo_epi16(h[s_], _mm_set1_epi16((short)w_[s_]))); } } while (0)
        const __m128i flat6 = _mm_and_si128(_mm_and_si128(flat_a, k->w6), fm);
        if (_mm_movemask_epi8(flat6)) { // 6-tap, chroma: p1..q1
            __m128i tl, th;
            //              p6 p5 p4 p3 p2 p1 p0 q0 q1 q2 q3 q4 q5 q6
            SUM(t, 0, 0, 0, 0, 3, 2, 2, 1, 0, 0, 0, 0, 0, 0);
            o[5] = sel(flat6, round_pack(tl, th, 3), o[5]);
            SUM(t, 0, 0, 0, 0, 1, 2, 2, 2, 1, 0, 0, 0, 0, 0);
            o[6] = sel(flat6, round_pack(tl, th, 3), o[6]);
            SUM(t, 0, 0, 0, 0, 0, 1, 2, 2, 2, 1, 0, 0, 0, 0);
            o[7] = sel(flat6, round_pack(tl, th, 3), o[7]);
            SUM(t, 0, 0, 0, 0, 0, 0, 1, 2, 2, 3, 0, 0, 0, 0);
            o[8] = sel(flat6, round_pack(tl, th, 3), o[8]);
        }
        if (k->maxwd > 6) {
            const __m128i flat_b = le(_mm_max_epu8(absdiff(p3, p0), absdiff(q3, q0)), one);
            const __m128i flat8 = _mm_and_si128(_mm_and_si128(_mm_and_si128(flat_a, flat_b), k->w8), fm);
            if (_mm_movemask_epi8(flat8)) { // 8-tap: p2..q2
                __m128i tl, th;
                //              p6 p5 p4 p3 p2 p1 p0 q0 q1 q2 q3 q4 q5 q6
                SUM(t, 0, 0, 0, 3, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0);
                o[4] = sel(flat8, round_pack(tl, th, 3), o[4]);
                SUM(t, 0, 0, 0, 2, 1, 2, 1, 1, 1, 0, 0, 0, 0, 0);
                o[5] = sel(flat8, round_pack(tl, th, 3), o[5]);
                SUM(t, 0, 0, 0, 1, 1, 1, 2, 1, 1, 1, 0, 0, 0, 0);
                o[6] = sel(flat8, round_pack(tl, th, 3), o[6]);
                SUM(t, 0, 0, 0, 0, 1, 1, 1, 2, 1, 1, 1, 0, 0, 0);
                o[7] = sel(flat8, round_pack(tl, th, 3), o[7]);
                SUM(t, 0, 0, 0, 0, 0, 1, 1, 1, 2, 1, 2, 0, 0, 0);
                o[8] = sel(flat8, round_pack(tl, th, 3), o[8]);
                SUM(t, 0, 0, 0, 0, 0, 0, 1, 1, 1, 2, 3, 0, 0, 0);
                o[9] = sel(flat8, round_pack(tl, th, 3), o[9]);
            }
            if (k->maxwd > 8) {
                const __m128i flat_o = le(_mm_max_epu8(_mm_max_epu8(_mm_max_epu8(absdiff(r[0], p0), absdiff(r[1], p0)),
                                                                     _mm_max_epu8(absdiff(r[2], p0), absdiff(r[11], q0))),
                                                       _mm_max_epu8(absdiff(r[12], q0), absdiff(r[13], q0))), one);
                const __m128i flat16 = _mm_and_si128(_mm_and_si128(flat_o, flat8), k->w16);
                if (_mm_movemask_epi8(flat16)) { // 13-tap: p5..q5
                    // out(n) = the 13 samples n-6..n+6 (p6/q6 repeated beyond the ends) + samples n-1..n+1
                    __m128i tl, th;
                    SUM(t, 7, 2, 2, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0);
                    for (int n = 1; n <= 12; n++) {
                        if (n > 1) {
                            const int back = n - 7 < 0 ? 0 : n - 7, front = n + 6 > 13 ? 13 : n + 6;
                            tl = _mm_add_epi16(_mm_sub_epi16(tl, _mm_add_epi16(l[back], l[n - 2])), _mm_add_epi16(l[front], l[n + 1]));
                            th = _mm_add_epi16(_mm_sub_epi16(th, _mm_add_epi16(h[back], h[n - 2])), _mm_add_epi16(h[front], h[n + 1]));
                        }
                        o[n] = sel(flat16, round_pack(tl, th, 4), o[n]);
                    }
                }
            }
        }
#undef SUM
    }
    for (int n = 1; n < 13; n++)
        r[n] = o[n];
}

// 16x16 bytes transposed (its own inverse)
static void transpose16(const __m128i *const in, __m128i *const out) {
    __m128i t[16], u[16], v[16];
    for (int k = 0; k < 8; k++) {
        t[k] = _mm_unpacklo_epi8(in[2 * k], in[2 * k + 1]);
        t[k + 8] = _mm_unpackhi_epi8(in[2 * k], in[2 * k + 1]);
    }
    for (int k = 0; k < 4; k++) {
        u[k] = _mm_unpacklo_epi16(t[2 * k], t[2 * k + 1]);
        u[k + 4] = _mm_unpackhi_epi16(t[2 * k], t[2 * k + 1]);
        u[k + 8] = _mm_unpacklo_epi16(t[8 + 2 * k], t[8 + 2 * k + 1]);
        u[k + 12] = _mm_unpackhi_epi16(t[8 + 2 * k], t[8 + 2 * k + 1]);
    }
    for (int g = 0; g < 16; g += 4) {
        v[g] = _mm_unpacklo_epi32(u[g], u[g + 1]);
        v[g + 1] = _mm_unpackhi_epi32(u[g], u[g + 1]);
        v[g + 2] = _mm_unpacklo_epi32(u[g + 2], u[g + 3]);
        v[g + 3] = _mm_unpackhi_epi32(u[g + 2], u[g + 3]);
    }
    for (int g = 0; g < 16; g += 4) {
        out[g] = _mm_unpacklo_epi64(v[g], v[g + 2]);
        out[g + 1] = _mm_unpackhi_epi64(v[g], v[g + 2]);
        out[g + 2] = _mm_unpacklo_epi64(v[g + 1], v[g + 3]);
        out[g + 3] = _mm_unpackhi_epi64(v[g + 1], v[g + 3]);
    }
}

// The lanes of four units from bit `bit0` of the masks: units whose bit is
// set and whose level (or the neighbour's, if 0) isn't 0. *units: how many
// of the four lie before the masks' last unit. False if none is filtered.
static int lanes(Lanes *const k, const uint32_t *const vmask, const int chroma, const uint8_t (*l)[4],
                 const ptrdiff_t lstep, const ptrdiff_t nbr, const Av1FilterLUT *const lut, const int unit0,
                 int *const units)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    _Alignas(16) uint8_t e[16], in[16], hv[16], on[16], w6[16], w8[16], w16[16];
    memset(on, 0, 16);
    memset(w6, 0, 16);
    memset(w8, 0, 16);
    memset(w16, 0, 16);
    memset(e, 0, 16);
    memset(in, 0, 16);
    memset(hv, 0, 16);
    int any = 0, maxwd = 4;
    *units = 0;
    for (int j = 0; j < 4; j++) {
        const unsigned bit = 1u << (unit0 + j);
        if (vm >> (unit0 + j))
            *units = j + 1;
        if (!(vm & bit))
            continue;
        const uint8_t *const lv = l[j * lstep];
        const int L = lv[0] ? lv[0] : l[j * lstep + nbr][0];
        if (!L)
            continue;
        const int wd = chroma ? 4 + 2 * !!(vmask[1] & bit) : 4 << ((vmask[2] & bit) ? 2 : !!(vmask[1] & bit));
        maxwd = wd > maxwd ? wd : maxwd;
        any = 1;
        memset(on + 4 * j, 0xff, 4);
        memset(e + 4 * j, lut->e[L], 4);
        memset(in + 4 * j, lut->i[L], 4);
        memset(hv + 4 * j, L >> 4, 4);
        memset(w6 + 4 * j, wd == 6 ? 0xff : 0, 4);
        memset(w8 + 4 * j, wd >= 8 ? 0xff : 0, 4);
        memset(w16 + 4 * j, wd == 16 ? 0xff : 0, 4);
    }
    k->e = _mm_load_si128((const __m128i *)e);
    k->i = _mm_load_si128((const __m128i *)in);
    k->h = _mm_load_si128((const __m128i *)hv);
    k->on = _mm_load_si128((const __m128i *)on);
    k->w6 = _mm_load_si128((const __m128i *)w6);
    k->w8 = _mm_load_si128((const __m128i *)w8);
    k->w16 = _mm_load_si128((const __m128i *)w16);
    k->maxwd = maxwd;
    return any;
}

// Horizontal edges (filtered vertically): sixteen pixels of a row are four units
static void lpf_v(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                  const ptrdiff_t b4_stride, const Av1FilterLUT *const lut, const int chroma)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    for (int unit0 = 0; unit0 < 32 && (vm >> unit0); unit0 += 4, dst += 16, l += 4) {
        Lanes k;
        int units;
        if (!lanes(&k, vmask, chroma, l, 1, -b4_stride, lut, unit0, &units))
            continue;
        const int reach = k.maxwd == 16 ? 7 : k.maxwd == 8 ? 4 : k.maxwd == 6 ? 3 : 2; // rows each side
        __m128i r[14];
        for (int n = 7 - reach; n < 7 + reach; n++)
            r[n] = _mm_loadu_si128((const __m128i *)(dst + (n - 7) * stride));
        for (int n = 0; n < 7 - reach; n++)
            r[n] = r[13 - n] = _mm_setzero_si128();
        lf16(r, &k);
        const int writes = k.maxwd == 16 ? 6 : k.maxwd == 8 ? 3 : 2; // rows each side the filters change
        for (int n = 7 - writes; n < 7 + writes; n++) {
            uint8_t *const row = dst + (n - 7) * stride;
            if (units == 4) {
                _mm_storeu_si128((__m128i *)row, r[n]);
            } else {
                _Alignas(16) uint8_t b[16];
                _mm_store_si128((__m128i *)b, r[n]);
                memcpy(row, b, 4 * (size_t)units);
            }
        }
    }
}

// Vertical edges (filtered horizontally): four units of four rows, transposed
static void lpf_h(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                  const ptrdiff_t b4_stride, const Av1FilterLUT *const lut, const int chroma)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    for (int unit0 = 0; unit0 < 32 && (vm >> unit0); unit0 += 4, dst += 16 * stride, l += 4 * b4_stride) {
        Lanes k;
        int units;
        if (!lanes(&k, vmask, chroma, l, b4_stride, -1, lut, unit0, &units))
            continue;
        const int rows = 4 * units, wide = k.maxwd == 16;
        __m128i x[16], c[16];
        for (int y = 0; y < 16; y++) {
            if (y >= rows)
                x[y] = _mm_setzero_si128();
            else if (wide) // p7..q7
                x[y] = _mm_loadu_si128((const __m128i *)(dst + y * stride - 8));
            else // p3..q3
                x[y] = _mm_loadl_epi64((const __m128i *)(dst + y * stride - 4));
        }
        transpose16(x, c);
        __m128i r[14];
        if (wide) {
            for (int n = 0; n < 14; n++)
                r[n] = c[n + 1];
        } else {
            for (int n = 0; n < 14; n++)
                r[n] = n >= 3 && n < 11 ? c[n - 3] : _mm_setzero_si128();
        }
        lf16(r, &k);
        if (wide) {
            for (int n = 0; n < 14; n++)
                c[n + 1] = r[n];
        } else {
            for (int n = 3; n < 11; n++)
                c[n - 3] = r[n];
        }
        transpose16(c, x);
        for (int y = 0; y < rows; y++) {
            if (wide)
                _mm_storeu_si128((__m128i *)(dst + y * stride - 8), x[y]);
            else
                _mm_storel_epi64((__m128i *)(dst + y * stride - 4), x[y]);
        }
    }
}

static void lpf_h_sb_y_sse2(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                            ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int h)
{
    lpf_h(dst, stride, vmask, l, b4_stride, lut, 0);
}

static void lpf_v_sb_y_sse2(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                            ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int w)
{
    lpf_v(dst, stride, vmask, l, b4_stride, lut, 0);
}

static void lpf_h_sb_uv_sse2(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                             ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int h)
{
    lpf_h(dst, stride, vmask, l, b4_stride, lut, 1);
}

static void lpf_v_sb_uv_sse2(pixel *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                             ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int w)
{
    lpf_v(dst, stride, vmask, l, b4_stride, lut, 1);
}

// --- 10 and 12 bits: eight pixels (two units) at a time in 16-bit lanes.
// The C's thresholds scaled to the bit depth, its clips done as they are
// written (no saturation is relied on), and the 6-, 8- and 13-tap averages
// as unsigned 16-bit sums (at most 16 * 4095 + 8).

typedef struct Lanes16 {
    __m128i e, i, h;     // the level's thresholds, << bitdepth - 8
    __m128i on;          // the lane's unit is filtered
    __m128i w6, w8, w16; // its filter width: 6 (chroma), 8 or more, 16
    int maxwd;
} Lanes16;

static inline __m128i absd16(const __m128i a, const __m128i b) {
    return _mm_max_epi16(_mm_sub_epi16(a, b), _mm_sub_epi16(b, a));
}

// a <= b (signed 16-bit): all ones
static inline __m128i le16(const __m128i a, const __m128i b) {
    return _mm_xor_si128(_mm_cmpgt_epi16(a, b), _mm_set1_epi16(-1));
}

static inline __m128i clip16(const __m128i v, const __m128i lo, const __m128i hi) {
    return _mm_min_epi16(_mm_max_epi16(v, lo), hi);
}

// (sum + 2^(n-1)) >> n of an unsigned 16-bit sum
static inline __m128i round16(const __m128i sum, const int n) {
    return _mm_srli_epi16(_mm_add_epi16(sum, _mm_set1_epi16((short)(1 << (n - 1)))), n);
}

// The edge's samples p6..q6 in r[0..13], filtered in place
static void lf8_16(__m128i *const r, const Lanes16 *const k, const int b8, const int bitdepth_max) {
    const __m128i zero = _mm_setzero_si128(), f = _mm_set1_epi16((short)(1 << b8));
    const __m128i p3 = r[3], p2 = r[4], p1 = r[5], p0 = r[6], q0 = r[7], q1 = r[8], q2 = r[9], q3 = r[10];
    const __m128i inner = _mm_max_epi16(absd16(p1, p0), absd16(q1, q0));
    __m128i m = inner, m6 = inner;
    if (k->maxwd > 4) {
        m6 = _mm_max_epi16(inner, _mm_max_epi16(absd16(p2, p1), absd16(q2, q1)));
        m = sel(_mm_or_si128(k->w6, k->w8), m6, m);
        if (k->maxwd > 6)
            m = sel(k->w8, _mm_max_epi16(m6, _mm_max_epi16(absd16(p3, p2), absd16(q3, q2))), m);
    }
    const __m128i ap0q0 = absd16(p0, q0);
    const __m128i edge = _mm_add_epi16(_mm_add_epi16(ap0q0, ap0q0), _mm_srli_epi16(absd16(p1, q1), 1));
    const __m128i fm = _mm_and_si128(_mm_and_si128(le16(m, k->i), le16(edge, k->e)), k->on);
    if (!_mm_movemask_epi8(fm))
        return;
    const __m128i hev = _mm_cmpgt_epi16(inner, k->h);

    // 4-tap filter: f = clip_diff(3 * (q0 - p0) + (hev ? clip_diff(p1 - q1) : 0)), 0 where not filtered
    const __m128i dmin = _mm_set1_epi16((short)(-128 * (1 << b8))), dmax = _mm_set1_epi16((short)((128 << b8) - 1));
    const __m128i pmax = _mm_set1_epi16((short)bitdepth_max);
    const __m128i d = _mm_sub_epi16(q0, p0);
    __m128i filt = _mm_and_si128(clip16(_mm_sub_epi16(p1, q1), dmin, dmax), hev);
    filt = _mm_and_si128(clip16(_mm_add_epi16(_mm_add_epi16(_mm_add_epi16(d, d), d), filt), dmin, dmax), fm);
    const __m128i f1 = _mm_srai_epi16(_mm_min_epi16(_mm_add_epi16(filt, _mm_set1_epi16(4)), dmax), 3);
    const __m128i f2 = _mm_srai_epi16(_mm_min_epi16(_mm_add_epi16(filt, _mm_set1_epi16(3)), dmax), 3);
    __m128i o[14];
    for (int n = 0; n < 14; n++)
        o[n] = r[n];
    o[6] = clip16(_mm_add_epi16(p0, f2), zero, pmax);
    o[7] = clip16(_mm_sub_epi16(q0, f1), zero, pmax);
    const __m128i f3 = _mm_andnot_si128(hev, _mm_srai_epi16(_mm_add_epi16(f1, _mm_set1_epi16(1)), 1));
    o[5] = clip16(_mm_add_epi16(p1, f3), zero, pmax);
    o[8] = clip16(_mm_sub_epi16(q1, f3), zero, pmax);

    if (k->maxwd > 4) {
        const __m128i flat_a = le16(_mm_max_epi16(inner, _mm_max_epi16(absd16(p2, p0), absd16(q2, q0))), f);
#define SUM16(dst, ...) do { const int w_[] = { __VA_ARGS__ }; dst = zero;                                   \
        for (int s_ = 0; s_ < 14; s_++) if (w_[s_])                                                         \
            dst = _mm_add_epi16(dst, _mm_mullo_epi16(r[s_], _mm_set1_epi16((short)w_[s_]))); } while (0)
        const __m128i flat6 = _mm_and_si128(_mm_and_si128(flat_a, k->w6), fm);
        if (_mm_movemask_epi8(flat6)) { // 6-tap, chroma: p1..q1
            __m128i t;
            //           p6 p5 p4 p3 p2 p1 p0 q0 q1 q2 q3 q4 q5 q6
            SUM16(t, 0, 0, 0, 0, 3, 2, 2, 1, 0, 0, 0, 0, 0, 0);
            o[5] = sel(flat6, round16(t, 3), o[5]);
            SUM16(t, 0, 0, 0, 0, 1, 2, 2, 2, 1, 0, 0, 0, 0, 0);
            o[6] = sel(flat6, round16(t, 3), o[6]);
            SUM16(t, 0, 0, 0, 0, 0, 1, 2, 2, 2, 1, 0, 0, 0, 0);
            o[7] = sel(flat6, round16(t, 3), o[7]);
            SUM16(t, 0, 0, 0, 0, 0, 0, 1, 2, 2, 3, 0, 0, 0, 0);
            o[8] = sel(flat6, round16(t, 3), o[8]);
        }
        if (k->maxwd > 6) {
            const __m128i flat_b = le16(_mm_max_epi16(absd16(p3, p0), absd16(q3, q0)), f);
            const __m128i flat8 = _mm_and_si128(_mm_and_si128(_mm_and_si128(flat_a, flat_b), k->w8), fm);
            if (_mm_movemask_epi8(flat8)) { // 8-tap: p2..q2
                __m128i t;
                //           p6 p5 p4 p3 p2 p1 p0 q0 q1 q2 q3 q4 q5 q6
                SUM16(t, 0, 0, 0, 3, 2, 1, 1, 1, 0, 0, 0, 0, 0, 0);
                o[4] = sel(flat8, round16(t, 3), o[4]);
                SUM16(t, 0, 0, 0, 2, 1, 2, 1, 1, 1, 0, 0, 0, 0, 0);
                o[5] = sel(flat8, round16(t, 3), o[5]);
                SUM16(t, 0, 0, 0, 1, 1, 1, 2, 1, 1, 1, 0, 0, 0, 0);
                o[6] = sel(flat8, round16(t, 3), o[6]);
                SUM16(t, 0, 0, 0, 0, 1, 1, 1, 2, 1, 1, 1, 0, 0, 0);
                o[7] = sel(flat8, round16(t, 3), o[7]);
                SUM16(t, 0, 0, 0, 0, 0, 1, 1, 1, 2, 1, 2, 0, 0, 0);
                o[8] = sel(flat8, round16(t, 3), o[8]);
                SUM16(t, 0, 0, 0, 0, 0, 0, 1, 1, 1, 2, 3, 0, 0, 0);
                o[9] = sel(flat8, round16(t, 3), o[9]);
            }
            if (k->maxwd > 8) {
                const __m128i flat_o = le16(_mm_max_epi16(_mm_max_epi16(_mm_max_epi16(absd16(r[0], p0), absd16(r[1], p0)),
                                                                        _mm_max_epi16(absd16(r[2], p0), absd16(r[11], q0))),
                                                          _mm_max_epi16(absd16(r[12], q0), absd16(r[13], q0))), f);
                const __m128i flat16 = _mm_and_si128(_mm_and_si128(flat_o, flat8), k->w16);
                if (_mm_movemask_epi8(flat16)) { // 13-tap: p5..q5
                    // out(n) = the 13 samples n-6..n+6 (p6/q6 repeated beyond the ends) + samples n-1..n+1
                    __m128i t;
                    SUM16(t, 7, 2, 2, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0);
                    for (int n = 1; n <= 12; n++) {
                        if (n > 1) {
                            const int back = n - 7 < 0 ? 0 : n - 7, front = n + 6 > 13 ? 13 : n + 6;
                            t = _mm_add_epi16(_mm_sub_epi16(t, _mm_add_epi16(r[back], r[n - 2])),
                                              _mm_add_epi16(r[front], r[n + 1]));
                        }
                        o[n] = sel(flat16, round16(t, 4), o[n]);
                    }
                }
            }
        }
#undef SUM16
    }
    for (int n = 1; n < 13; n++)
        r[n] = o[n];
}

// 8x8 16-bit values transposed (its own inverse)
static void transpose8x8_16(const __m128i *const in, __m128i *const out) {
    __m128i a[8], b[8];
    for (int k = 0; k < 4; k++) {
        a[k] = _mm_unpacklo_epi16(in[2 * k], in[2 * k + 1]);
        a[k + 4] = _mm_unpackhi_epi16(in[2 * k], in[2 * k + 1]);
    }
    for (int k = 0; k < 2; k++) {
        b[k] = _mm_unpacklo_epi32(a[2 * k], a[2 * k + 1]);
        b[k + 2] = _mm_unpackhi_epi32(a[2 * k], a[2 * k + 1]);
        b[k + 4] = _mm_unpacklo_epi32(a[4 + 2 * k], a[4 + 2 * k + 1]);
        b[k + 6] = _mm_unpackhi_epi32(a[4 + 2 * k], a[4 + 2 * k + 1]);
    }
    out[0] = _mm_unpacklo_epi64(b[0], b[1]);
    out[1] = _mm_unpackhi_epi64(b[0], b[1]);
    out[2] = _mm_unpacklo_epi64(b[2], b[3]);
    out[3] = _mm_unpackhi_epi64(b[2], b[3]);
    out[4] = _mm_unpacklo_epi64(b[4], b[5]);
    out[5] = _mm_unpackhi_epi64(b[4], b[5]);
    out[6] = _mm_unpacklo_epi64(b[6], b[7]);
    out[7] = _mm_unpackhi_epi64(b[6], b[7]);
}

// The lanes of two units from bit `bit0` of the masks, as lanes() for four
static int lanes16(Lanes16 *const k, const uint32_t *const vmask, const int chroma, const uint8_t (*l)[4],
                   const ptrdiff_t lstep, const ptrdiff_t nbr, const Av1FilterLUT *const lut, const int unit0,
                   const int b8, int *const units)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    _Alignas(16) int16_t e[8], in[8], hv[8], on[8], w6[8], w8[8], w16[8];
    memset(on, 0, 16);
    memset(w6, 0, 16);
    memset(w8, 0, 16);
    memset(w16, 0, 16);
    memset(e, 0, 16);
    memset(in, 0, 16);
    memset(hv, 0, 16);
    int any = 0, maxwd = 4;
    *units = 0;
    for (int j = 0; j < 2; j++) {
        const unsigned bit = 1u << (unit0 + j);
        if (vm >> (unit0 + j))
            *units = j + 1;
        if (!(vm & bit))
            continue;
        const uint8_t *const lv = l[j * lstep];
        const int L = lv[0] ? lv[0] : l[j * lstep + nbr][0];
        if (!L)
            continue;
        const int wd = chroma ? 4 + 2 * !!(vmask[1] & bit) : 4 << ((vmask[2] & bit) ? 2 : !!(vmask[1] & bit));
        maxwd = wd > maxwd ? wd : maxwd;
        any = 1;
        for (int x = 4 * j; x < 4 * j + 4; x++) {
            on[x] = -1;
            e[x] = (int16_t)(lut->e[L] << b8);
            in[x] = (int16_t)(lut->i[L] << b8);
            hv[x] = (int16_t)((L >> 4) << b8);
            w6[x] = wd == 6 ? -1 : 0;
            w8[x] = wd >= 8 ? -1 : 0;
            w16[x] = wd == 16 ? -1 : 0;
        }
    }
    k->e = _mm_load_si128((const __m128i *)e);
    k->i = _mm_load_si128((const __m128i *)in);
    k->h = _mm_load_si128((const __m128i *)hv);
    k->on = _mm_load_si128((const __m128i *)on);
    k->w6 = _mm_load_si128((const __m128i *)w6);
    k->w8 = _mm_load_si128((const __m128i *)w8);
    k->w16 = _mm_load_si128((const __m128i *)w16);
    k->maxwd = maxwd;
    return any;
}

// Horizontal edges (filtered vertically): eight pixels of a row are two units
static void lpf_v16(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                    const ptrdiff_t b4_stride, const Av1FilterLUT *const lut, const int chroma, const int bitdepth_max)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    const int b8 = 24 - __builtin_clz((unsigned)bitdepth_max);
    const ptrdiff_t ss = stride >> 1;
    for (int unit0 = 0; unit0 < 32 && (vm >> unit0); unit0 += 2, dst += 8, l += 2) {
        Lanes16 k;
        int units;
        if (!lanes16(&k, vmask, chroma, l, 1, -b4_stride, lut, unit0, b8, &units))
            continue;
        const int reach = k.maxwd == 16 ? 7 : k.maxwd == 8 ? 4 : k.maxwd == 6 ? 3 : 2; // rows each side
        __m128i r[14];
        for (int n = 7 - reach; n < 7 + reach; n++)
            r[n] = _mm_loadu_si128((const __m128i *)(dst + (n - 7) * ss));
        for (int n = 0; n < 7 - reach; n++)
            r[n] = r[13 - n] = _mm_setzero_si128();
        lf8_16(r, &k, b8, bitdepth_max);
        const int writes = k.maxwd == 16 ? 6 : k.maxwd == 8 ? 3 : 2; // rows each side the filters change
        for (int n = 7 - writes; n < 7 + writes; n++) {
            uint16_t *const row = dst + (n - 7) * ss;
            if (units == 2)
                _mm_storeu_si128((__m128i *)row, r[n]);
            else
                _mm_storel_epi64((__m128i *)row, r[n]);
        }
    }
}

// Vertical edges (filtered horizontally): two units of four rows, transposed
static void lpf_h16(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask, const uint8_t (*l)[4],
                    const ptrdiff_t b4_stride, const Av1FilterLUT *const lut, const int chroma, const int bitdepth_max)
{
    const unsigned vm = vmask[0] | vmask[1] | (chroma ? 0 : vmask[2]);
    const int b8 = 24 - __builtin_clz((unsigned)bitdepth_max);
    const ptrdiff_t ss = stride >> 1;
    for (int unit0 = 0; unit0 < 32 && (vm >> unit0); unit0 += 2, dst += 8 * ss, l += 2 * b4_stride) {
        Lanes16 k;
        int units;
        if (!lanes16(&k, vmask, chroma, l, b4_stride, -1, lut, unit0, b8, &units))
            continue;
        const int rows = 4 * units, wide = k.maxwd == 16;
        __m128i x[8], y[8], c[8], d[8];
        for (int j = 0; j < 8; j++) {
            if (j >= rows) {
                x[j] = y[j] = _mm_setzero_si128();
            } else if (wide) { // p7..p0, q0..q7
                x[j] = _mm_loadu_si128((const __m128i *)(dst + j * ss - 8));
                y[j] = _mm_loadu_si128((const __m128i *)(dst + j * ss));
            } else { // p3..q3
                x[j] = _mm_loadu_si128((const __m128i *)(dst + j * ss - 4));
            }
        }
        transpose8x8_16(x, c);
        __m128i r[14];
        if (wide) {
            transpose8x8_16(y, d);
            for (int n = 0; n < 7; n++) {
                r[n] = c[n + 1];
                r[n + 7] = d[n];
            }
        } else {
            for (int n = 0; n < 14; n++)
                r[n] = n >= 3 && n < 11 ? c[n - 3] : _mm_setzero_si128();
        }
        lf8_16(r, &k, b8, bitdepth_max);
        if (wide) {
            for (int n = 0; n < 7; n++) {
                c[n + 1] = r[n];
                d[n] = r[n + 7];
            }
            transpose8x8_16(c, x);
            transpose8x8_16(d, y);
        } else {
            for (int n = 3; n < 11; n++)
                c[n - 3] = r[n];
            transpose8x8_16(c, x);
        }
        for (int j = 0; j < rows; j++) {
            if (wide) {
                _mm_storeu_si128((__m128i *)(dst + j * ss - 8), x[j]);
                _mm_storeu_si128((__m128i *)(dst + j * ss), y[j]);
            } else {
                _mm_storeu_si128((__m128i *)(dst + j * ss - 4), x[j]);
            }
        }
    }
}

static void lpf_h_sb_y_16bpc_sse2(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask,
                                  const uint8_t (*l)[4], ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int h,
                                  const int bitdepth_max)
{
    lpf_h16(dst, stride, vmask, l, b4_stride, lut, 0, bitdepth_max);
}

static void lpf_v_sb_y_16bpc_sse2(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask,
                                  const uint8_t (*l)[4], ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int w,
                                  const int bitdepth_max)
{
    lpf_v16(dst, stride, vmask, l, b4_stride, lut, 0, bitdepth_max);
}

static void lpf_h_sb_uv_16bpc_sse2(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask,
                                   const uint8_t (*l)[4], ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int h,
                                   const int bitdepth_max)
{
    lpf_h16(dst, stride, vmask, l, b4_stride, lut, 1, bitdepth_max);
}

static void lpf_v_sb_uv_16bpc_sse2(uint16_t *dst, const ptrdiff_t stride, const uint32_t *const vmask,
                                   const uint8_t (*l)[4], ptrdiff_t b4_stride, const Av1FilterLUT *lut, const int w,
                                   const int bitdepth_max)
{
    lpf_v16(dst, stride, vmask, l, b4_stride, lut, 1, bitdepth_max);
}

// The 16-bit Av1LoopFilterDSPContext
typedef void (*any_lf_fn)(void);
typedef struct LfTable16 {
    any_lf_fn loop_filter_sb[2][2];
} LfTable16;

COLD void av1_loop_filter_dsp_init_x86_16bpc(void *const ctx) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE2))
        return;
    LfTable16 *const c = ctx;
    c->loop_filter_sb[0][0] = (any_lf_fn)lpf_h_sb_y_16bpc_sse2;
    c->loop_filter_sb[0][1] = (any_lf_fn)lpf_v_sb_y_16bpc_sse2;
    c->loop_filter_sb[1][0] = (any_lf_fn)lpf_h_sb_uv_16bpc_sse2;
    c->loop_filter_sb[1][1] = (any_lf_fn)lpf_v_sb_uv_16bpc_sse2;
}

COLD void av1_loop_filter_dsp_init_x86_8bpc(Av1LoopFilterDSPContext *const c) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_SSE2))
        return;
    c->loop_filter_sb[0][0] = lpf_h_sb_y_sse2;
    c->loop_filter_sb[0][1] = lpf_v_sb_y_sse2;
    c->loop_filter_sb[1][0] = lpf_h_sb_uv_sse2;
    c->loop_filter_sb[1][1] = lpf_v_sb_uv_sse2;
}
