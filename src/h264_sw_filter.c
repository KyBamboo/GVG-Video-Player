// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_filter.c - the H.264 deblocking filter (8.7), macroblock by
// macroblock in raster order (MBAFF: by pairs, top then bottom): vertical
// edges, then horizontal edges, each filtered macroblock seeing its
// neighbours' already filtered samples. In MBAFF frames a field macroblock is
// filtered in its field; where a frame and a field pair meet, the left edge
// is filtered line by line and a frame macroblock's top edge under a field
// pair once for each field.
//
// Intra prediction of a row reads the unfiltered bottom line of the row
// above, so a row is filtered once the row below it is reconstructed.
//
// The sample code is in h264_sw_filter_tmpl.h, built for 8-bit and for
// 16-bit samples; the edge filters here are the 8-bit ones in SSE2.
#include "h264_sw_int.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

// alpha' and beta' by indexA / indexB (Table 8-16), tC0 by indexA and bS (Table 8-17)
static const uint8_t alpha_table[52] = {
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,   0,   0,   4,   4,   5,   6,   7,   8,   9,   10, 12, 13,
    15, 17, 20, 22, 25, 28, 32, 36, 40, 45, 50, 56, 63, 71, 80, 90, 101, 113, 127, 144, 162, 182, 203, 226, 255, 255,
};
static const uint8_t beta_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0,  0,  2,  2,  2,  3,  3,  3,  3,  4,  4,  4,
    6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18,
};
static const uint8_t tc0_table[52][3] = {
    { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 0 },   { 0, 0, 0 },   { 0, 0, 0 },   { 0, 0, 0 },
    { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 0 },   { 0, 0, 0 },   { 0, 0, 0 },   { 0, 0, 0 },
    { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 0 },  { 0, 0, 1 },   { 0, 0, 1 },   { 0, 0, 1 },   { 0, 0, 1 },
    { 0, 1, 1 },  { 0, 1, 1 },  { 1, 1, 1 },  { 1, 1, 1 },   { 1, 1, 1 },   { 1, 1, 1 },   { 1, 1, 2 },
    { 1, 1, 2 },  { 1, 1, 2 },  { 1, 1, 2 },  { 1, 2, 3 },   { 1, 2, 3 },   { 2, 2, 3 },   { 2, 2, 4 },
    { 2, 3, 4 },  { 2, 3, 4 },  { 3, 3, 5 },  { 3, 4, 6 },   { 3, 4, 6 },   { 4, 5, 7 },   { 4, 5, 8 },
    { 4, 6, 9 },  { 5, 7, 10 }, { 6, 8, 11 }, { 6, 8, 13 },  { 7, 10, 14 }, { 8, 11, 16 }, { 9, 12, 18 },
    { 10, 13, 20 }, { 11, 15, 23 }, { 13, 17, 25 },
};

// Vectors apart by a quarter frame sample or more: 4 in frame units, 2 in field units vertically
static bool mv_far(Mv a, Mv b, int ylimit)
{
    return iabs(a.x - b.x) >= 4 || iabs(a.y - b.y) >= ylimit;
}

// Boundary strength (8.7.2.1) between 4x4 blocks ip (in mp) and iq (in mq).
static int boundary_strength(const H264Sw *d, const MbInfo *mp, const MbInfo *mq, int ip, int iq, bool mb_edge,
                             bool horizontal)
{
    if (mb_strong_edge(mp) || mb_strong_edge(mq)) // (intra, SP, SI) a field's horizontal macroblock edges: 3
        return mb_edge && !(d->field && horizontal) ? 4 : 3;
    if ((d->flags4[ip] | d->flags4[iq]) & F4_NZ)
        return 2;
    int yl = d->field ? 2 : 4;
    const SliceInfo *sp = &d->slices[mp->slice], *sq = &d->slices[mq->slice];
    int rp0 = d->ref_idx[0][ip], rp1 = d->ref_idx[1][ip], rq0 = d->ref_idx[0][iq], rq1 = d->ref_idx[1][iq];
    // the reference pictures (fields of one frame are different pictures): their keys, 0 for none
    uint32_t p0 = rp0 >= 0 ? sp->ref_key[0][rp0] | 0x80000000u : 0, p1 = rp1 >= 0 ? sp->ref_key[1][rp1] | 0x80000000u : 0;
    uint32_t q0 = rq0 >= 0 ? sq->ref_key[0][rq0] | 0x80000000u : 0, q1 = rq1 >= 0 ? sq->ref_key[1][rq1] | 0x80000000u : 0;
    int np = (p0 != 0) + (p1 != 0), nq = (q0 != 0) + (q1 != 0);
    if (np != nq)
        return 1;
    if (np == 1) {
        uint32_t fp = p0 ? p0 : p1, fq = q0 ? q0 : q1;
        if (fp != fq)
            return 1;
        return mv_far(p0 ? d->mv[0][ip] : d->mv[1][ip], q0 ? d->mv[0][iq] : d->mv[1][iq], yl);
    }
    Mv mp0 = d->mv[0][ip], mp1 = d->mv[1][ip], mq0 = d->mv[0][iq], mq1 = d->mv[1][iq];
    if (!((p0 == q0 && p1 == q1) || (p0 == q1 && p1 == q0)))
        return 1;
    if (p0 != p1) {
        if (p0 == q0)
            return mv_far(mp0, mq0, yl) || mv_far(mp1, mq1, yl);
        return mv_far(mp0, mq1, yl) || mv_far(mp1, mq0, yl);
    }
    return (mv_far(mp0, mq0, yl) || mv_far(mp1, mq1, yl)) && (mv_far(mp0, mq1, yl) || mv_far(mp1, mq0, yl));
}

// ---------------------------------------------------------------------------
// Luma edges (8.7.2.3, 8.7.2.4) in SSE2: all 16 lines of a macroblock edge at once, one lane per
// line. v[0..7] = p3, p2, p1, p0, q0, q1, q2, q3.

static inline __m128i absdiff(__m128i a, __m128i b)
{
    return _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a));
}

// Lanes where x < t (unsigned bytes, 0 <= t <= 255).
static inline __m128i less_than(__m128i x, int t)
{
    if (t <= 0)
        return _mm_setzero_si128();
    return _mm_cmpeq_epi8(_mm_subs_epu8(x, _mm_set1_epi8((char)(t - 1))), _mm_setzero_si128());
}

static inline __m128i select(__m128i mask, __m128i a, __m128i b)
{
    return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
}

// 16-bit halves of a byte vector
static inline __m128i lo16(__m128i v)
{
    return _mm_unpacklo_epi8(v, _mm_setzero_si128());
}

static inline __m128i hi16(__m128i v)
{
    return _mm_unpackhi_epi8(v, _mm_setzero_si128());
}

static void luma_filter16(__m128i *v, const uint8_t *bs, int qp, int offset_a, int offset_b)
{
    int ia = RT_CLAMP(qp + offset_a, 0, 51), ib = RT_CLAMP(qp + offset_b, 0, 51);
    int alpha = alpha_table[ia], beta = beta_table[ib];
    __m128i p3 = v[0], p2 = v[1], p1 = v[2], p0 = v[3], q0 = v[4], q1 = v[5], q2 = v[6], q3 = v[7];
    __m128i on = _mm_set_epi32(bs[3] ? -1 : 0, bs[2] ? -1 : 0, bs[1] ? -1 : 0, bs[0] ? -1 : 0);
    __m128i mask = _mm_and_si128(on, less_than(absdiff(p0, q0), alpha));
    mask = _mm_and_si128(mask, less_than(absdiff(p1, p0), beta));
    mask = _mm_and_si128(mask, less_than(absdiff(q1, q0), beta));
    if (_mm_movemask_epi8(mask) == 0)
        return;
    __m128i ap = less_than(absdiff(p2, p0), beta), aq = less_than(absdiff(q2, q0), beta);
    if (bs[0] < 4) {
        __m128i tc0 = _mm_set_epi32(tc0_table[ia][bs[3] ? bs[3] - 1 : 0] * 0x01010101,
                                    tc0_table[ia][bs[2] ? bs[2] - 1 : 0] * 0x01010101,
                                    tc0_table[ia][bs[1] ? bs[1] - 1 : 0] * 0x01010101,
                                    tc0_table[ia][bs[0] ? bs[0] - 1 : 0] * 0x01010101);
        __m128i one = _mm_set1_epi8(1);
        __m128i tc = _mm_add_epi8(tc0, _mm_add_epi8(_mm_and_si128(ap, one), _mm_and_si128(aq, one)));
        __m128i avg = _mm_avg_epu8(p0, q0); // (p0 + q0 + 1) >> 1
        __m128i np0[2], nq0[2], np1[2], nq1[2];
        for (int h = 0; h < 2; h++) {
            __m128i (*w)(__m128i) = h ? hi16 : lo16;
            __m128i P0 = w(p0), Q0 = w(q0), P1 = w(p1), Q1 = w(q1), P2 = w(p2), Q2 = w(q2), T = w(tc), T0 = w(tc0), A = w(avg);
            __m128i delta = _mm_add_epi16(_mm_slli_epi16(_mm_sub_epi16(Q0, P0), 2), _mm_sub_epi16(P1, Q1));
            delta = _mm_srai_epi16(_mm_add_epi16(delta, _mm_set1_epi16(4)), 3);
            delta = _mm_max_epi16(_mm_min_epi16(delta, T), _mm_sub_epi16(_mm_setzero_si128(), T));
            np0[h] = _mm_add_epi16(P0, delta);
            nq0[h] = _mm_sub_epi16(Q0, delta);
            __m128i dp = _mm_srai_epi16(_mm_sub_epi16(_mm_add_epi16(P2, A), _mm_slli_epi16(P1, 1)), 1);
            __m128i dq = _mm_srai_epi16(_mm_sub_epi16(_mm_add_epi16(Q2, A), _mm_slli_epi16(Q1, 1)), 1);
            __m128i nt0 = _mm_sub_epi16(_mm_setzero_si128(), T0);
            np1[h] = _mm_add_epi16(P1, _mm_max_epi16(_mm_min_epi16(dp, T0), nt0));
            nq1[h] = _mm_add_epi16(Q1, _mm_max_epi16(_mm_min_epi16(dq, T0), nt0));
        }
        v[3] = select(mask, _mm_packus_epi16(np0[0], np0[1]), p0);
        v[4] = select(mask, _mm_packus_epi16(nq0[0], nq0[1]), q0);
        v[2] = select(_mm_and_si128(mask, ap), _mm_packus_epi16(np1[0], np1[1]), p1);
        v[5] = select(_mm_and_si128(mask, aq), _mm_packus_epi16(nq1[0], nq1[1]), q1);
        return;
    }
    // bS == 4
    __m128i small = less_than(absdiff(p0, q0), (alpha >> 2) + 2);
    __m128i sp = _mm_and_si128(mask, _mm_and_si128(ap, small)), sq = _mm_and_si128(mask, _mm_and_si128(aq, small));
    __m128i r[6][2]; // strong p0, p1, p2, q0, q1, q2
    __m128i wp[2], wq[2]; // weak p0, q0
    __m128i two = _mm_set1_epi16(2), four = _mm_set1_epi16(4);
    for (int h = 0; h < 2; h++) {
        __m128i (*w)(__m128i) = h ? hi16 : lo16;
        __m128i P0 = w(p0), P1 = w(p1), P2 = w(p2), P3 = w(p3), Q0 = w(q0), Q1 = w(q1), Q2 = w(q2), Q3 = w(q3);
        __m128i s = _mm_add_epi16(_mm_add_epi16(P1, P0), Q0); // p1 + p0 + q0
        __m128i t = _mm_add_epi16(_mm_add_epi16(Q1, Q0), P0); // q1 + q0 + p0
        r[0][h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(P2, _mm_slli_epi16(s, 1)), _mm_add_epi16(Q1, four)), 3);
        r[1][h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(P2, s), two), 2);
        r[2][h] = _mm_srli_epi16(
            _mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(P3, 1), _mm_add_epi16(_mm_slli_epi16(P2, 1), P2)), _mm_add_epi16(s, four)), 3);
        r[3][h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(Q2, _mm_slli_epi16(t, 1)), _mm_add_epi16(P1, four)), 3);
        r[4][h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(Q2, t), two), 2);
        r[5][h] = _mm_srli_epi16(
            _mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(Q3, 1), _mm_add_epi16(_mm_slli_epi16(Q2, 1), Q2)), _mm_add_epi16(t, four)), 3);
        wp[h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(P1, 1), P0), _mm_add_epi16(Q1, two)), 2);
        wq[h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(Q1, 1), Q0), _mm_add_epi16(P1, two)), 2);
    }
    __m128i weak_p = _mm_andnot_si128(sp, mask), weak_q = _mm_andnot_si128(sq, mask);
    v[3] = select(sp, _mm_packus_epi16(r[0][0], r[0][1]), select(weak_p, _mm_packus_epi16(wp[0], wp[1]), p0));
    v[2] = select(sp, _mm_packus_epi16(r[1][0], r[1][1]), p1);
    v[1] = select(sp, _mm_packus_epi16(r[2][0], r[2][1]), p2);
    v[4] = select(sq, _mm_packus_epi16(r[3][0], r[3][1]), select(weak_q, _mm_packus_epi16(wq[0], wq[1]), q0));
    v[5] = select(sq, _mm_packus_epi16(r[4][0], r[4][1]), q1);
    v[6] = select(sq, _mm_packus_epi16(r[5][0], r[5][1]), q2);
}

// 16 rows of 8 bytes (row k at src + k * stride) to 8 vectors of 16 lanes, and back.
static void transpose_in(const uint8_t *src, int stride, __m128i *v)
{
    __m128i t[8], u[8], w[8];
    for (int k = 0; k < 8; k++)
        t[k] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(src + 2 * k * stride)),
                                 _mm_loadl_epi64((const __m128i *)(src + (2 * k + 1) * stride)));
    for (int k = 0; k < 4; k++) {
        u[k] = _mm_unpacklo_epi16(t[2 * k], t[2 * k + 1]);     // rows 4k..4k+3, columns 0..3
        u[k + 4] = _mm_unpackhi_epi16(t[2 * k], t[2 * k + 1]); // columns 4..7
    }
    for (int k = 0; k < 2; k++) {
        w[4 * k] = _mm_unpacklo_epi32(u[4 * k], u[4 * k + 1]);     // rows 0..7: columns (0, 1) or (4, 5)
        w[4 * k + 1] = _mm_unpackhi_epi32(u[4 * k], u[4 * k + 1]); // columns (2, 3) or (6, 7)
        w[4 * k + 2] = _mm_unpacklo_epi32(u[4 * k + 2], u[4 * k + 3]); // rows 8..15
        w[4 * k + 3] = _mm_unpackhi_epi32(u[4 * k + 2], u[4 * k + 3]);
    }
    for (int k = 0; k < 2; k++) {
        v[4 * k] = _mm_unpacklo_epi64(w[4 * k], w[4 * k + 2]);
        v[4 * k + 1] = _mm_unpackhi_epi64(w[4 * k], w[4 * k + 2]);
        v[4 * k + 2] = _mm_unpacklo_epi64(w[4 * k + 1], w[4 * k + 3]);
        v[4 * k + 3] = _mm_unpackhi_epi64(w[4 * k + 1], w[4 * k + 3]);
    }
}

static void transpose_out(const __m128i *v, uint8_t *dst, int stride)
{
    for (int half = 0; half < 2; half++) {
        __m128i t[4];
        for (int j = 0; j < 4; j++)
            t[j] = half ? _mm_unpackhi_epi8(v[2 * j], v[2 * j + 1]) : _mm_unpacklo_epi8(v[2 * j], v[2 * j + 1]);
        for (int q = 0; q < 2; q++) {
            __m128i a = q ? _mm_unpackhi_epi16(t[0], t[1]) : _mm_unpacklo_epi16(t[0], t[1]); // columns 0..3
            __m128i b = q ? _mm_unpackhi_epi16(t[2], t[3]) : _mm_unpacklo_epi16(t[2], t[3]); // columns 4..7
            __m128i r01 = _mm_unpacklo_epi32(a, b), r23 = _mm_unpackhi_epi32(a, b);
            uint8_t *row = dst + (size_t)(half * 8 + q * 4) * stride;
            _mm_storel_epi64((__m128i *)row, r01);
            _mm_storel_epi64((__m128i *)(row + stride), _mm_srli_si128(r01, 8));
            _mm_storel_epi64((__m128i *)(row + 2 * stride), r23);
            _mm_storel_epi64((__m128i *)(row + 3 * stride), _mm_srli_si128(r23, 8));
        }
    }
}

// Lanes where x < t, per lane.
static inline __m128i less_than_v(__m128i x, __m128i t)
{
    return _mm_andnot_si128(_mm_cmpeq_epi8(_mm_subs_epu8(t, x), _mm_setzero_si128()), _mm_set1_epi8(-1));
}

// 16 rows of 8 bytes from separate row pointers to 8 vectors of 16 lanes, and back.
static void transpose_rows_in(uint8_t *const *rows, __m128i *v)
{
    __m128i t[8], u[8], w[8];
    for (int k = 0; k < 8; k++)
        t[k] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)rows[2 * k]),
                                 _mm_loadl_epi64((const __m128i *)rows[2 * k + 1]));
    for (int k = 0; k < 4; k++) {
        u[k] = _mm_unpacklo_epi16(t[2 * k], t[2 * k + 1]);
        u[k + 4] = _mm_unpackhi_epi16(t[2 * k], t[2 * k + 1]);
    }
    for (int k = 0; k < 2; k++) {
        w[4 * k] = _mm_unpacklo_epi32(u[4 * k], u[4 * k + 1]);
        w[4 * k + 1] = _mm_unpackhi_epi32(u[4 * k], u[4 * k + 1]);
        w[4 * k + 2] = _mm_unpacklo_epi32(u[4 * k + 2], u[4 * k + 3]);
        w[4 * k + 3] = _mm_unpackhi_epi32(u[4 * k + 2], u[4 * k + 3]);
    }
    for (int k = 0; k < 2; k++) {
        v[4 * k] = _mm_unpacklo_epi64(w[4 * k], w[4 * k + 2]);
        v[4 * k + 1] = _mm_unpackhi_epi64(w[4 * k], w[4 * k + 2]);
        v[4 * k + 2] = _mm_unpacklo_epi64(w[4 * k + 1], w[4 * k + 3]);
        v[4 * k + 3] = _mm_unpackhi_epi64(w[4 * k + 1], w[4 * k + 3]);
    }
}

static void transpose_rows_out(const __m128i *v, uint8_t *const *rows)
{
    for (int half = 0; half < 2; half++) {
        __m128i t[4];
        for (int j = 0; j < 4; j++)
            t[j] = half ? _mm_unpackhi_epi8(v[2 * j], v[2 * j + 1]) : _mm_unpacklo_epi8(v[2 * j], v[2 * j + 1]);
        for (int q = 0; q < 2; q++) {
            __m128i a = q ? _mm_unpackhi_epi16(t[0], t[1]) : _mm_unpacklo_epi16(t[0], t[1]);
            __m128i b = q ? _mm_unpackhi_epi16(t[2], t[3]) : _mm_unpacklo_epi16(t[2], t[3]);
            __m128i r01 = _mm_unpacklo_epi32(a, b), r23 = _mm_unpackhi_epi32(a, b);
            int k = half * 8 + q * 4;
            _mm_storel_epi64((__m128i *)rows[k], r01);
            _mm_storel_epi64((__m128i *)rows[k + 1], _mm_srli_si128(r01, 8));
            _mm_storel_epi64((__m128i *)rows[k + 2], r23);
            _mm_storel_epi64((__m128i *)rows[k + 3], _mm_srli_si128(r23, 8));
        }
    }
}

// A chroma macroblock edge of both components (8.7.2.3, 8.7.2.4): lanes
// 0..7 are the Cb lines, 8..15 the Cr lines; segment k of the luma edge
// covers lines 2k and 2k + 1. v = p1, p0, q0, q1.
static void chroma_filter16(__m128i *v, const uint8_t *bs, const int *qp, int offset_a, int offset_b)
{
    int ia[2], ib[2];
    for (int c = 0; c < 2; c++) {
        ia[c] = RT_CLAMP(qp[c] + offset_a, 0, 51);
        ib[c] = RT_CLAMP(qp[c] + offset_b, 0, 51);
    }
    // Per lane: Cb in lanes 0..7, Cr in 8..15; segment k in lanes 2k, 2k + 1 of each.
    short t[8], o[8];
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 4; k++) {
            int tc = bs[k] && bs[k] < 4 ? tc0_table[ia[c]][bs[k] - 1] + 1 : 0;
            t[c * 4 + k] = (short)(tc | tc << 8);
            o[c * 4 + k] = (short)(bs[k] ? -1 : 0);
        }
    __m128i va = _mm_unpacklo_epi64(_mm_set1_epi8((char)alpha_table[ia[0]]), _mm_set1_epi8((char)alpha_table[ia[1]]));
    __m128i vb = _mm_unpacklo_epi64(_mm_set1_epi8((char)beta_table[ib[0]]), _mm_set1_epi8((char)beta_table[ib[1]]));
    __m128i vt = _mm_set_epi16(t[7], t[6], t[5], t[4], t[3], t[2], t[1], t[0]);
    __m128i von = _mm_set_epi16(o[7], o[6], o[5], o[4], o[3], o[2], o[1], o[0]);
    __m128i p1 = v[0], p0 = v[1], q0 = v[2], q1 = v[3];
    __m128i mask = _mm_and_si128(von, less_than_v(absdiff(p0, q0), va));
    mask = _mm_and_si128(mask, less_than_v(absdiff(p1, p0), vb));
    mask = _mm_and_si128(mask, less_than_v(absdiff(q1, q0), vb));
    if (_mm_movemask_epi8(mask) == 0)
        return;
    __m128i np0[2], nq0[2];
    if (bs[0] < 4) {
        for (int h = 0; h < 2; h++) {
            __m128i (*w)(__m128i) = h ? hi16 : lo16;
            __m128i P0 = w(p0), Q0 = w(q0), P1 = w(p1), Q1 = w(q1), T = w(vt);
            __m128i delta = _mm_add_epi16(_mm_slli_epi16(_mm_sub_epi16(Q0, P0), 2), _mm_sub_epi16(P1, Q1));
            delta = _mm_srai_epi16(_mm_add_epi16(delta, _mm_set1_epi16(4)), 3);
            delta = _mm_max_epi16(_mm_min_epi16(delta, T), _mm_sub_epi16(_mm_setzero_si128(), T));
            np0[h] = _mm_add_epi16(P0, delta);
            nq0[h] = _mm_sub_epi16(Q0, delta);
        }
    } else {
        __m128i two = _mm_set1_epi16(2);
        for (int h = 0; h < 2; h++) {
            __m128i (*w)(__m128i) = h ? hi16 : lo16;
            __m128i P0 = w(p0), Q0 = w(q0), P1 = w(p1), Q1 = w(q1);
            np0[h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(P1, 1), P0), _mm_add_epi16(Q1, two)), 2);
            nq0[h] = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_slli_epi16(Q1, 1), Q0), _mm_add_epi16(P1, two)), 2);
        }
    }
    v[1] = select(mask, _mm_packus_epi16(np0[0], np0[1]), p0);
    v[2] = select(mask, _mm_packus_epi16(nq0[0], nq0[1]), q0);
}

// qPp / qPq (8.7.2.2): QPY, 0 for I_PCM and lossless macroblocks
static int luma_qp(const MbInfo *m)
{
    return m->kind == MB_IPCM || m->bypass ? 0 : m->qp;
}

// A block's reference as its macroblock (at grid row mby) took it: 0 for none
static uint32_t blk_key(const H264Sw *d, const MbInfo *m, int mby, int list, int i)
{
    int r = d->ref_idx[list][i];
    if (r < 0)
        return 0;
    const SliceInfo *s = &d->slices[m->slice];
    if (m->field && !d->field) { // an MBAFF field macroblock's: a field of the frame list's entry
        int par = (mby & 1) ? H264_SW_BOTTOM : H264_SW_TOP, st = (r & 1) ? par ^ 3 : par;
        const H264SwFrame *f = (r >> 1) < H264_MAX_REFS ? s->ref[list][r >> 1] : NULL;
        return f ? ref_key(f->id, st) | 0x80000000u : 0x80000000u; // (none: a damaged stream)
    }
    return r < H264_MAX_REFS ? s->ref_key[list][r] | 0x80000000u : 0x80000000u;
}

// Boundary strength in an MBAFF frame (8.7.2.1): intra gives 4 on macroblock edges vertically, and horizontally
// between frame macroblocks; edges between a frame and a field pair (mixed) 1 at least; field macroblocks'
// vectors apart by 2 vertically (quarter field samples)
static int strength_mbaff(const H264Sw *d, const MbInfo *mp, int mpy, const MbInfo *mq, int mqy, int ip, int iq, bool mb_edge,
                          bool horizontal, bool mixed)
{
    if (mb_strong_edge(mp) || mb_strong_edge(mq))
        return mb_edge && (!horizontal || (!mp->field && !mq->field)) ? 4 : 3;
    if ((d->flags4[ip] | d->flags4[iq]) & F4_NZ)
        return 2;
    if (mixed)
        return 1;
    int yl = mq->field ? 2 : 4;
    uint32_t p0 = blk_key(d, mp, mpy, 0, ip), p1 = blk_key(d, mp, mpy, 1, ip);
    uint32_t q0 = blk_key(d, mq, mqy, 0, iq), q1 = blk_key(d, mq, mqy, 1, iq);
    int np = (p0 != 0) + (p1 != 0), nq = (q0 != 0) + (q1 != 0);
    if (np != nq)
        return 1;
    if (np == 1) {
        if ((p0 ? p0 : p1) != (q0 ? q0 : q1))
            return 1;
        return mv_far(p0 ? d->mv[0][ip] : d->mv[1][ip], q0 ? d->mv[0][iq] : d->mv[1][iq], yl);
    }
    Mv mp0 = d->mv[0][ip], mp1 = d->mv[1][ip], mq0 = d->mv[0][iq], mq1 = d->mv[1][iq];
    if (!((p0 == q0 && p1 == q1) || (p0 == q1 && p1 == q0)))
        return 1;
    if (p0 != p1) {
        if (p0 == q0)
            return mv_far(mp0, mq0, yl) || mv_far(mp1, mq1, yl);
        return mv_far(mp0, mq1, yl) || mv_far(mp1, mq0, yl);
    }
    return (mv_far(mp0, mq0, yl) || mv_far(mp1, mq1, yl)) && (mv_far(mp0, mq1, yl) || mv_far(mp1, mq0, yl));
}

#define BD 8
#include "h264_sw_filter_tmpl.h"
#undef BD
#define BD 16
#include "h264_sw_filter_tmpl.h"
#undef BD

void h264_deblock_row(H264Sw *d, int mb_y)
{
    if (!d->any_deblock)
        return;
    if (d->mbaff) { // a row of pairs (mb_y: their top macroblocks' row)
        for (int x = 0; x < d->mb_w; x++) {
            if (d->hbd) {
                deblock_mb_mbaff_16(d, x, mb_y);
                deblock_mb_mbaff_16(d, x, mb_y + 1);
            } else {
                deblock_mb_mbaff_8(d, x, mb_y);
                deblock_mb_mbaff_8(d, x, mb_y + 1);
            }
        }
        return;
    }
    for (int x = 0; x < d->mb_w; x++) {
        if (d->hbd)
            deblock_mb_16(d, x, mb_y);
        else
            deblock_mb_8(d, x, mb_y);
    }
}
