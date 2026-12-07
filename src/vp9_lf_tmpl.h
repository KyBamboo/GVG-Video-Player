// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9_lf_tmpl.h - the pixel code of vp9_lf.c, included once per bit depth
// with BD defined as 8, 10 or 12. Above 8 bits the thresholds scale up and
// the filter arithmetic widens, as in libvpx's vpx_highbd_lpf_*.

#if BD == 8
#define pixel uint8_t
#else
#define pixel uint16_t
#endif
#define SHIFT (BD - 8)
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

// libvpx's signed_char_clamp(_high): the signed range of a sample
static inline int FN(signed_clamp)(int t)
{
    return RT_CLAMP(t, -(128 << SHIFT), (128 << SHIFT) - 1);
}

// Should we apply any filter at all: -1 yes, 0 no
static inline int FN(filter_mask)(int limit, int blimit, int p3, int p2, int p1, int p0, int q0, int q1, int q2,
                                  int q3)
{
    limit <<= SHIFT;
    blimit <<= SHIFT;
    int mask = vp9_abs(p3 - p2) > limit || vp9_abs(p2 - p1) > limit || vp9_abs(p1 - p0) > limit ||
               vp9_abs(q1 - q0) > limit || vp9_abs(q2 - q1) > limit || vp9_abs(q3 - q2) > limit ||
               vp9_abs(p0 - q0) * 2 + vp9_abs(p1 - q1) / 2 > blimit;
    return mask - 1;
}

// Flat enough for the 8-wide filter
static inline int FN(flat_mask4)(int p3, int p2, int p1, int p0, int q0, int q1, int q2, int q3)
{
    const int thresh = 1 << SHIFT;
    return vp9_abs(p1 - p0) <= thresh && vp9_abs(q1 - q0) <= thresh && vp9_abs(p2 - p0) <= thresh &&
           vp9_abs(q2 - q0) <= thresh && vp9_abs(p3 - p0) <= thresh && vp9_abs(q3 - q0) <= thresh;
}

// And for the 16-wide one, further out
static inline int FN(flat_mask5)(int p4, int p3, int p2, int p1, int p0, int q0, int q1, int q2, int q3, int q4)
{
    const int thresh = 1 << SHIFT;
    return FN(flat_mask4)(p3, p2, p1, p0, q0, q1, q2, q3) && vp9_abs(p4 - p0) <= thresh &&
           vp9_abs(q4 - q0) <= thresh;
}

// High edge variance: -1 yes, 0 no
static inline int FN(hev_mask)(int thresh, int p1, int p0, int q0, int q1)
{
    thresh <<= SHIFT;
    return -(vp9_abs(p1 - p0) > thresh || vp9_abs(q1 - q0) > thresh);
}

static inline void FN(filter4)(int mask, int thresh, pixel *op1, pixel *op0, pixel *oq0, pixel *oq1)
{
    const int offset = 0x80 << SHIFT;
    const int ps1 = *op1 - offset, ps0 = *op0 - offset, qs0 = *oq0 - offset, qs1 = *oq1 - offset;
    const int hev = FN(hev_mask)(thresh, *op1, *op0, *oq0, *oq1);
    int filter = FN(signed_clamp)(ps1 - qs1) & hev; // outer taps where the edge varies
    filter = FN(signed_clamp)(filter + 3 * (qs0 - ps0)) & mask;
    // Round one side +4, the other +3
    int filter1 = FN(signed_clamp)(filter + 4) >> 3;
    int filter2 = FN(signed_clamp)(filter + 3) >> 3;
    *oq0 = (pixel)(FN(signed_clamp)(qs0 - filter1) + offset);
    *op0 = (pixel)(FN(signed_clamp)(ps0 + filter2) + offset);
    filter = ((filter1 + 1) >> 1) & ~hev;
    *oq1 = (pixel)(FN(signed_clamp)(qs1 - filter) + offset);
    *op1 = (pixel)(FN(signed_clamp)(ps1 + filter) + offset);
}

static inline void FN(filter8)(int mask, int thresh, int flat, pixel *s, ptrdiff_t step)
{
    if (flat && mask) {
        const int p3 = s[-4 * step], p2 = s[-3 * step], p1 = s[-2 * step], p0 = s[-step];
        const int q0 = s[0], q1 = s[step], q2 = s[2 * step], q3 = s[3 * step];
        s[-3 * step] = (pixel)((p3 + p3 + p3 + 2 * p2 + p1 + p0 + q0 + 4) >> 3);
        s[-2 * step] = (pixel)((p3 + p3 + p2 + 2 * p1 + p0 + q0 + q1 + 4) >> 3);
        s[-step] = (pixel)((p3 + p2 + p1 + 2 * p0 + q0 + q1 + q2 + 4) >> 3);
        s[0] = (pixel)((p2 + p1 + p0 + 2 * q0 + q1 + q2 + q3 + 4) >> 3);
        s[step] = (pixel)((p1 + p0 + q0 + 2 * q1 + q2 + q3 + q3 + 4) >> 3);
        s[2 * step] = (pixel)((p0 + q0 + q1 + 2 * q2 + q3 + q3 + q3 + 4) >> 3);
    } else {
        FN(filter4)(mask, thresh, s - 2 * step, s - step, s, s + step);
    }
}

static inline void FN(filter16)(int mask, int thresh, int flat, int flat2, pixel *s, ptrdiff_t step)
{
    if (flat2 && flat && mask) {
        int p7 = s[-8 * step], p6 = s[-7 * step], p5 = s[-6 * step], p4 = s[-5 * step];
        int p3 = s[-4 * step], p2 = s[-3 * step], p1 = s[-2 * step], p0 = s[-step];
        int q0 = s[0], q1 = s[step], q2 = s[2 * step], q3 = s[3 * step];
        int q4 = s[4 * step], q5 = s[5 * step], q6 = s[6 * step], q7 = s[7 * step];
        s[-7 * step] = (pixel)((p7 * 7 + p6 * 2 + p5 + p4 + p3 + p2 + p1 + p0 + q0 + 8) >> 4);
        s[-6 * step] = (pixel)((p7 * 6 + p6 + p5 * 2 + p4 + p3 + p2 + p1 + p0 + q0 + q1 + 8) >> 4);
        s[-5 * step] = (pixel)((p7 * 5 + p6 + p5 + p4 * 2 + p3 + p2 + p1 + p0 + q0 + q1 + q2 + 8) >> 4);
        s[-4 * step] = (pixel)((p7 * 4 + p6 + p5 + p4 + p3 * 2 + p2 + p1 + p0 + q0 + q1 + q2 + q3 + 8) >> 4);
        s[-3 * step] = (pixel)((p7 * 3 + p6 + p5 + p4 + p3 + p2 * 2 + p1 + p0 + q0 + q1 + q2 + q3 + q4 + 8) >> 4);
        s[-2 * step] =
            (pixel)((p7 * 2 + p6 + p5 + p4 + p3 + p2 + p1 * 2 + p0 + q0 + q1 + q2 + q3 + q4 + q5 + 8) >> 4);
        s[-step] = (pixel)((p7 + p6 + p5 + p4 + p3 + p2 + p1 + p0 * 2 + q0 + q1 + q2 + q3 + q4 + q5 + q6 + 8) >> 4);
        s[0] = (pixel)((p6 + p5 + p4 + p3 + p2 + p1 + p0 + q0 * 2 + q1 + q2 + q3 + q4 + q5 + q6 + q7 + 8) >> 4);
        s[step] = (pixel)((p5 + p4 + p3 + p2 + p1 + p0 + q0 + q1 * 2 + q2 + q3 + q4 + q5 + q6 + q7 * 2 + 8) >> 4);
        s[2 * step] =
            (pixel)((p4 + p3 + p2 + p1 + p0 + q0 + q1 + q2 * 2 + q3 + q4 + q5 + q6 + q7 * 3 + 8) >> 4);
        s[3 * step] = (pixel)((p3 + p2 + p1 + p0 + q0 + q1 + q2 + q3 * 2 + q4 + q5 + q6 + q7 * 4 + 8) >> 4);
        s[4 * step] = (pixel)((p2 + p1 + p0 + q0 + q1 + q2 + q3 + q4 * 2 + q5 + q6 + q7 * 5 + 8) >> 4);
        s[5 * step] = (pixel)((p1 + p0 + q0 + q1 + q2 + q3 + q4 + q5 * 2 + q6 + q7 * 6 + 8) >> 4);
        s[6 * step] = (pixel)((p0 + q0 + q1 + q2 + q3 + q4 + q5 + q6 * 2 + q7 * 7 + 8) >> 4);
    } else {
        FN(filter8)(mask, thresh, flat, s, step);
    }
}

#if BD == 8 && defined(__SSE2__)
// The filters on 16 lanes at once, as libvpx's SSE2 versions do: the masks
// and the 4-tap filter in saturating byte arithmetic (which gives the C
// results exactly), the 8- and 15-tap smoothing in 16-bit running sums.

static inline __m128i lf_abs(__m128i a, __m128i b)
{
    return _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a));
}

// Signed bytes shifted right by 1 or 3
static inline __m128i lf_sra1(__m128i v)
{
    return _mm_packs_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(v, v), 9), _mm_srai_epi16(_mm_unpackhi_epi8(v, v), 9));
}

static inline __m128i lf_sra3(__m128i v)
{
    return _mm_packs_epi16(_mm_srai_epi16(_mm_unpacklo_epi8(v, v), 11), _mm_srai_epi16(_mm_unpackhi_epi8(v, v), 11));
}

static inline __m128i lf_blend(__m128i m, __m128i a, __m128i b) // m ? a : b
{
    return _mm_or_si128(_mm_and_si128(m, a), _mm_andnot_si128(m, b));
}

static inline __m128i lf_round(__m128i lo, __m128i hi, int bits)
{
    __m128i r = _mm_set1_epi16((short)(1 << (bits - 1)));
    lo = _mm_srli_epi16(_mm_add_epi16(lo, r), bits);
    hi = _mm_srli_epi16(_mm_add_epi16(hi, r), bits);
    return _mm_packus_epi16(lo, hi);
}

#define LF_SUM(s, sub1, sub2, add1, add2)                                                                          \
    (s = _mm_add_epi16(_mm_sub_epi16(s, _mm_add_epi16(sub1, sub2)), _mm_add_epi16(add1, add2)))

// r[0..15] = p7..p0, q0..q7 across an edge, 16 lanes along it; type 4, 8
// or 16 is the widest filter allowed. Only r[4..11] are read below 16.
static void lf_sse2(__m128i *r, int type, int blimit, int limit, int thresh)
{
    const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi8(1);
    const __m128i p3 = r[4], p2 = r[5], p1 = r[6], p0 = r[7], q0 = r[8], q1 = r[9], q2 = r[10], q3 = r[11];
    __m128i inner = _mm_max_epu8(lf_abs(p1, p0), lf_abs(q1, q0));
    __m128i m = _mm_max_epu8(_mm_max_epu8(lf_abs(p3, p2), lf_abs(p2, p1)),
                             _mm_max_epu8(lf_abs(q2, q1), lf_abs(q3, q2)));
    m = _mm_max_epu8(m, inner);
    __m128i ap0q0 = lf_abs(p0, q0);
    __m128i edge = _mm_adds_epu8(_mm_adds_epu8(ap0q0, ap0q0),
                                 _mm_and_si128(_mm_srli_epi16(lf_abs(p1, q1), 1), _mm_set1_epi8(0x7f)));
    __m128i mask = _mm_and_si128(_mm_cmpeq_epi8(_mm_subs_epu8(m, _mm_set1_epi8((char)limit)), zero),
                                 _mm_cmpeq_epi8(_mm_subs_epu8(edge, _mm_set1_epi8((char)blimit)), zero));
    if (!_mm_movemask_epi8(mask))
        return;
    __m128i hev = _mm_andnot_si128(_mm_cmpeq_epi8(_mm_subs_epu8(inner, _mm_set1_epi8((char)thresh)), zero),
                                   _mm_set1_epi8(-1));

    // 4-tap filter on signed samples
    const __m128i t80 = _mm_set1_epi8((char)0x80);
    __m128i ps1 = _mm_xor_si128(p1, t80), ps0 = _mm_xor_si128(p0, t80);
    __m128i qs0 = _mm_xor_si128(q0, t80), qs1 = _mm_xor_si128(q1, t80);
    __m128i filt = _mm_and_si128(_mm_subs_epi8(ps1, qs1), hev);
    __m128i work = _mm_subs_epi8(qs0, ps0);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_adds_epi8(filt, work);
    filt = _mm_and_si128(filt, mask);
    __m128i f1 = lf_sra3(_mm_adds_epi8(filt, _mm_set1_epi8(4)));
    __m128i f2 = lf_sra3(_mm_adds_epi8(filt, _mm_set1_epi8(3)));
    __m128i nq0 = _mm_xor_si128(_mm_subs_epi8(qs0, f1), t80);
    __m128i np0 = _mm_xor_si128(_mm_adds_epi8(ps0, f2), t80);
    filt = _mm_andnot_si128(hev, lf_sra1(_mm_adds_epi8(f1, one)));
    __m128i nq1 = _mm_xor_si128(_mm_subs_epi8(qs1, filt), t80);
    __m128i np1 = _mm_xor_si128(_mm_adds_epi8(ps1, filt), t80);
    if (type == 4) {
        r[6] = np1;
        r[7] = np0;
        r[8] = nq0;
        r[9] = nq1;
        return;
    }

    // 7-tap smoothing where flat
    __m128i flat = _mm_max_epu8(_mm_max_epu8(lf_abs(p2, p0), lf_abs(q2, q0)),
                                _mm_max_epu8(lf_abs(p3, p0), lf_abs(q3, q0)));
    flat = _mm_and_si128(_mm_cmpeq_epi8(_mm_subs_epu8(_mm_max_epu8(flat, inner), one), zero), mask);
    if (!_mm_movemask_epi8(flat)) {
        r[6] = np1;
        r[7] = np0;
        r[8] = nq0;
        r[9] = nq1;
        return;
    }
    __m128i l[8], h[8]; // p3..q3 widened
    for (int k = 0; k < 8; k++) {
        l[k] = _mm_unpacklo_epi8(r[4 + k], zero);
        h[k] = _mm_unpackhi_epi8(r[4 + k], zero);
    }
    __m128i sl = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(l[0], _mm_add_epi16(l[0], l[0])), _mm_add_epi16(l[1], l[1])),
                               _mm_add_epi16(_mm_add_epi16(l[2], l[3]), l[4]));
    __m128i sh = _mm_add_epi16(_mm_add_epi16(_mm_add_epi16(h[0], _mm_add_epi16(h[0], h[0])), _mm_add_epi16(h[1], h[1])),
                               _mm_add_epi16(_mm_add_epi16(h[2], h[3]), h[4]));
    __m128i o8[6];
    o8[0] = lf_round(sl, sh, 3); // op2
    LF_SUM(sl, l[0], l[1], l[2], l[5]);
    LF_SUM(sh, h[0], h[1], h[2], h[5]);
    o8[1] = lf_round(sl, sh, 3); // op1
    LF_SUM(sl, l[0], l[2], l[3], l[6]);
    LF_SUM(sh, h[0], h[2], h[3], h[6]);
    o8[2] = lf_round(sl, sh, 3); // op0
    LF_SUM(sl, l[0], l[3], l[4], l[7]);
    LF_SUM(sh, h[0], h[3], h[4], h[7]);
    o8[3] = lf_round(sl, sh, 3); // oq0
    LF_SUM(sl, l[1], l[4], l[5], l[7]);
    LF_SUM(sh, h[1], h[4], h[5], h[7]);
    o8[4] = lf_round(sl, sh, 3); // oq1
    LF_SUM(sl, l[2], l[5], l[6], l[7]);
    LF_SUM(sh, h[2], h[5], h[6], h[7]);
    o8[5] = lf_round(sl, sh, 3); // oq2
    r[5] = lf_blend(flat, o8[0], p2);
    r[6] = lf_blend(flat, o8[1], np1);
    r[7] = lf_blend(flat, o8[2], np0);
    r[8] = lf_blend(flat, o8[3], nq0);
    r[9] = lf_blend(flat, o8[4], nq1);
    r[10] = lf_blend(flat, o8[5], q2);
    if (type == 8)
        return;

    // 15-tap smoothing where flat further out
    __m128i f2m = _mm_max_epu8(_mm_max_epu8(lf_abs(r[3], p0), lf_abs(r[12], q0)),
                               _mm_max_epu8(lf_abs(r[2], p0), lf_abs(r[13], q0)));
    f2m = _mm_max_epu8(f2m, _mm_max_epu8(_mm_max_epu8(lf_abs(r[1], p0), lf_abs(r[14], q0)),
                                         _mm_max_epu8(lf_abs(r[0], p0), lf_abs(r[15], q0))));
    __m128i flat2 = _mm_and_si128(_mm_cmpeq_epi8(_mm_subs_epu8(f2m, one), zero), flat);
    if (!_mm_movemask_epi8(flat2))
        return;
    __m128i L[16], H[16]; // p7..q7 widened, before filtering
    const __m128i orig[16] = { r[0], r[1], r[2], r[3], p3, p2, p1, p0, q0, q1, q2, q3, r[12], r[13], r[14], r[15] };
    for (int k = 0; k < 16; k++) {
        L[k] = _mm_unpacklo_epi8(orig[k], zero);
        H[k] = _mm_unpackhi_epi8(orig[k], zero);
    }
    // op6 = p7 * 7 + p6 * 2 + p5 + p4 + p3 + p2 + p1 + p0 + q0
    __m128i tl = _mm_add_epi16(_mm_sub_epi16(_mm_slli_epi16(L[0], 3), L[0]), _mm_add_epi16(L[1], L[1]));
    __m128i th = _mm_add_epi16(_mm_sub_epi16(_mm_slli_epi16(H[0], 3), H[0]), _mm_add_epi16(H[1], H[1]));
    for (int k = 2; k <= 8; k++) {
        tl = _mm_add_epi16(tl, L[k]);
        th = _mm_add_epi16(th, H[k]);
    }
    r[1] = lf_blend(flat2, lf_round(tl, th, 4), r[1]);
    // Each next output: one sample leaves at the back (p7 until q0's turn), one
    // doubled sample moves on, one enters at the front (q7 from oq0 on)
    for (int k = 2; k <= 14; k++) {
        int back = k <= 8 ? 0 : k - 8, leave = k - 1, enter = k + 7 > 15 ? 15 : k + 7;
        tl = _mm_add_epi16(_mm_sub_epi16(tl, _mm_add_epi16(L[back], L[leave])), _mm_add_epi16(L[k], L[enter]));
        th = _mm_add_epi16(_mm_sub_epi16(th, _mm_add_epi16(H[back], H[leave])), _mm_add_epi16(H[k], H[enter]));
        r[k] = lf_blend(flat2, lf_round(tl, th, 4), r[k]);
    }
}

// Byte transpose of 8 rows, their low or high 8 bytes: e[k] holds column 2k
// in its low half and column 2k + 1 in its high half.
static inline void lf_tr8(const __m128i *x, bool high, __m128i *e)
{
    __m128i w0, w1, w2, w3;
    if (high) {
        w0 = _mm_unpackhi_epi8(x[0], x[1]);
        w1 = _mm_unpackhi_epi8(x[2], x[3]);
        w2 = _mm_unpackhi_epi8(x[4], x[5]);
        w3 = _mm_unpackhi_epi8(x[6], x[7]);
    } else {
        w0 = _mm_unpacklo_epi8(x[0], x[1]);
        w1 = _mm_unpacklo_epi8(x[2], x[3]);
        w2 = _mm_unpacklo_epi8(x[4], x[5]);
        w3 = _mm_unpacklo_epi8(x[6], x[7]);
    }
    __m128i d0 = _mm_unpacklo_epi16(w0, w1), d1 = _mm_unpackhi_epi16(w0, w1);
    __m128i d2 = _mm_unpacklo_epi16(w2, w3), d3 = _mm_unpackhi_epi16(w2, w3);
    e[0] = _mm_unpacklo_epi32(d0, d2);
    e[1] = _mm_unpackhi_epi32(d0, d2);
    e[2] = _mm_unpacklo_epi32(d1, d3);
    e[3] = _mm_unpackhi_epi32(d1, d3);
}

// An edge `count` (8 or 16) pixels long, filtered across `step`: horizontal
// edges have their rows in memory order, vertical ones are transposed.
static void lf_edge_sse2(uint8_t *s, ptrdiff_t step, ptrdiff_t pitch, int count, int type, int blimit, int limit,
                         int thresh)
{
    __m128i r[16];
    if (step != 1) { // horizontal edge: a row per tap
        int first = type == 16 ? 0 : 4, last = type == 16 ? 16 : 12;
        for (int k = first; k < last; k++) {
            const uint8_t *row = s + (k - 8) * step;
            r[k] = count == 16 ? _mm_loadu_si128((const __m128i *)row) : _mm_loadl_epi64((const __m128i *)row);
        }
        lf_sse2(r, type, blimit, limit, thresh);
        int wfirst = type == 16 ? 1 : type == 8 ? 5 : 6, wlast = type == 16 ? 15 : type == 8 ? 11 : 10;
        for (int k = wfirst; k < wlast; k++) {
            uint8_t *row = s + (k - 8) * step;
            if (count == 16)
                _mm_storeu_si128((__m128i *)row, r[k]);
            else
                _mm_storel_epi64((__m128i *)row, r[k]);
        }
        return;
    }
    // Vertical edge: rows along it, 8 bytes around a narrow edge or 16 around a wide one
    __m128i x[16], e[4], f[4], g[4], k4[4];
    int back = type == 16 ? 8 : 4;
    for (int i = 0; i < count; i++) {
        const uint8_t *row = s + i * pitch - back;
        x[i] = type == 16 ? _mm_loadu_si128((const __m128i *)row) : _mm_loadl_epi64((const __m128i *)row);
    }
    int col0 = type == 16 ? 0 : 4; // r[] index of the first column
    lf_tr8(x, false, e);
    if (count == 16)
        lf_tr8(x + 8, false, f);
    else
        f[0] = f[1] = f[2] = f[3] = e[0];
    for (int k = 0; k < 4; k++) {
        r[col0 + 2 * k] = _mm_unpacklo_epi64(e[k], f[k]);
        r[col0 + 2 * k + 1] = _mm_unpackhi_epi64(e[k], f[k]);
    }
    if (type == 16) {
        lf_tr8(x, true, g);
        if (count == 16)
            lf_tr8(x + 8, true, k4);
        else
            k4[0] = k4[1] = k4[2] = k4[3] = g[0];
        for (int k = 0; k < 4; k++) {
            r[8 + 2 * k] = _mm_unpacklo_epi64(g[k], k4[k]);
            r[8 + 2 * k + 1] = _mm_unpackhi_epi64(g[k], k4[k]);
        }
    }
    lf_sse2(r, type, blimit, limit, thresh);
    // Back to rows
    for (int half = 0; half < count / 8; half++) {
        lf_tr8(r + col0, half, e);
        if (type == 16)
            lf_tr8(r + 8, half, g);
        for (int k = 0; k < 4; k++) {
            uint8_t *row0 = s + (half * 8 + 2 * k) * pitch - back, *row1 = row0 + pitch;
            if (type == 16) {
                _mm_storeu_si128((__m128i *)row0, _mm_unpacklo_epi64(e[k], g[k]));
                _mm_storeu_si128((__m128i *)row1, _mm_unpackhi_epi64(e[k], g[k]));
            } else {
                _mm_storel_epi64((__m128i *)row0, e[k]);
                _mm_storel_epi64((__m128i *)row1, _mm_unpackhi_epi64(e[k], e[k]));
            }
        }
    }
}

static void FN(lpf4)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    lf_edge_sse2(s, step, pitch, count, 4, blimit, limit, thresh);
}

static void FN(lpf8)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    lf_edge_sse2(s, step, pitch, count, 8, blimit, limit, thresh);
}

static void FN(lpf16)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    lf_edge_sse2(s, step, pitch, count, 16, blimit, limit, thresh);
}
#else
// One edge of `count` pixels: `step` crosses the edge, `pitch` runs along it.
static void FN(lpf4)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    for (int i = 0; i < count; ++i, s += pitch) {
        int mask = FN(filter_mask)(limit, blimit, s[-4 * step], s[-3 * step], s[-2 * step], s[-step], s[0], s[step],
                                   s[2 * step], s[3 * step]);
        FN(filter4)(mask, thresh, s - 2 * step, s - step, s, s + step);
    }
}

static void FN(lpf8)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    for (int i = 0; i < count; ++i, s += pitch) {
        int p3 = s[-4 * step], p2 = s[-3 * step], p1 = s[-2 * step], p0 = s[-step];
        int q0 = s[0], q1 = s[step], q2 = s[2 * step], q3 = s[3 * step];
        int mask = FN(filter_mask)(limit, blimit, p3, p2, p1, p0, q0, q1, q2, q3);
        FN(filter8)(mask, thresh, FN(flat_mask4)(p3, p2, p1, p0, q0, q1, q2, q3), s, step);
    }
}

static void FN(lpf16)(pixel *s, ptrdiff_t step, ptrdiff_t pitch, int count, int blimit, int limit, int thresh)
{
    for (int i = 0; i < count; ++i, s += pitch) {
        int p3 = s[-4 * step], p2 = s[-3 * step], p1 = s[-2 * step], p0 = s[-step];
        int q0 = s[0], q1 = s[step], q2 = s[2 * step], q3 = s[3 * step];
        int mask = FN(filter_mask)(limit, blimit, p3, p2, p1, p0, q0, q1, q2, q3);
        int flat = FN(flat_mask4)(p3, p2, p1, p0, q0, q1, q2, q3);
        int flat2 = FN(flat_mask5)(s[-8 * step], s[-7 * step], s[-6 * step], s[-5 * step], p0, q0, s[4 * step],
                                   s[5 * step], s[6 * step], s[7 * step]);
        FN(filter16)(mask, thresh, flat, flat2, s, step);
    }
}
#endif

// Vertical edges (filtering across columns) and horizontal ones, 8 pixels along
#if BD == 8
#define VERT(f, s, pitch, lvl, n) f((s), 1, (pitch), (n), d->lf_mblim[lvl], d->lf_lim[lvl], d->lf_hev_thr[lvl])
#define HORIZ(f, s, pitch, lvl, n) f((s), (pitch), 1, (n), d->lf_mblim[lvl], d->lf_lim[lvl], d->lf_hev_thr[lvl])
#endif

// Two rows of 8x8 blocks at once (libvpx's filter_selectively_vert_row2),
// the second row's bits `lfl_forward` above the first's.
static void FN(filter_selectively_vert_row2)(const Vp9Decoder *d, int subsampling_factor, pixel *s, ptrdiff_t pitch,
                                         unsigned mask_16x16, unsigned mask_8x8, unsigned mask_4x4,
                                         unsigned mask_4x4_int, const uint8_t *lfl)
{
    const unsigned dual_mask_cutoff = subsampling_factor ? 0xff : 0xffff;
    const int lfl_forward = subsampling_factor ? 4 : 8;
    const unsigned dual_one = 1 | (1u << lfl_forward);
    pixel *ss[2];
    ss[0] = s;
    for (unsigned mask = (mask_16x16 | mask_8x8 | mask_4x4 | mask_4x4_int) & dual_mask_cutoff; mask;
         mask = (mask & ~dual_one) >> 1) {
        if (mask & dual_one) {
            int lvl[2] = { lfl[0], lfl[lfl_forward] };
            ss[1] = ss[0] + 8 * pitch;
            if (mask_16x16 & dual_one) {
                if ((mask_16x16 & dual_one) == dual_one) {
                    VERT(FN(lpf16), ss[0], pitch, lvl[0], 16); // both rows with the first row's level
                } else {
                    int i = !(mask_16x16 & 1);
                    VERT(FN(lpf16), ss[i], pitch, lvl[i], 8);
                }
            }
            if (mask_8x8 & dual_one) {
                if ((mask_8x8 & dual_one) == dual_one) {
                    VERT(FN(lpf8), ss[0], pitch, lvl[0], 8);
                    VERT(FN(lpf8), ss[1], pitch, lvl[1], 8);
                } else {
                    int i = !(mask_8x8 & 1);
                    VERT(FN(lpf8), ss[i], pitch, lvl[i], 8);
                }
            }
            if (mask_4x4 & dual_one) {
                if ((mask_4x4 & dual_one) == dual_one) {
                    VERT(FN(lpf4), ss[0], pitch, lvl[0], 8);
                    VERT(FN(lpf4), ss[1], pitch, lvl[1], 8);
                } else {
                    int i = !(mask_4x4 & 1);
                    VERT(FN(lpf4), ss[i], pitch, lvl[i], 8);
                }
            }
            if (mask_4x4_int & dual_one) {
                if ((mask_4x4_int & dual_one) == dual_one) {
                    VERT(FN(lpf4), ss[0] + 4, pitch, lvl[0], 8);
                    VERT(FN(lpf4), ss[1] + 4, pitch, lvl[1], 8);
                } else {
                    int i = !(mask_4x4_int & 1);
                    VERT(FN(lpf4), ss[i] + 4, pitch, lvl[i], 8);
                }
            }
        }
        ss[0] += 8;
        lfl += 1;
        mask_16x16 >>= 1;
        mask_8x8 >>= 1;
        mask_4x4 >>= 1;
        mask_4x4_int >>= 1;
    }
}

static void FN(filter_selectively_horiz)(const Vp9Decoder *d, pixel *s, ptrdiff_t pitch, unsigned mask_16x16,
                                     unsigned mask_8x8, unsigned mask_4x4, unsigned mask_4x4_int, const uint8_t *lfl)
{
    int count;
    for (unsigned mask = mask_16x16 | mask_8x8 | mask_4x4 | mask_4x4_int; mask; mask >>= count) {
        count = 1;
        if (mask & 1) {
            int lvl = lfl[0];
            if (mask_16x16 & 1) {
                if ((mask_16x16 & 3) == 3) {
                    HORIZ(FN(lpf16), s, pitch, lvl, 16);
                    count = 2;
                } else {
                    HORIZ(FN(lpf16), s, pitch, lvl, 8);
                }
            } else if (mask_8x8 & 1) {
                if ((mask_8x8 & 3) == 3) {
                    int lvln = lfl[1]; // the next block's
                    HORIZ(FN(lpf8), s, pitch, lvl, 8);
                    HORIZ(FN(lpf8), s + 8, pitch, lvln, 8);
                    if ((mask_4x4_int & 3) == 3) {
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                        HORIZ(FN(lpf4), s + 8 + 4 * pitch, pitch, lvln, 8);
                    } else if (mask_4x4_int & 1) {
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                    } else if (mask_4x4_int & 2) {
                        HORIZ(FN(lpf4), s + 8 + 4 * pitch, pitch, lvln, 8);
                    }
                    count = 2;
                } else {
                    HORIZ(FN(lpf8), s, pitch, lvl, 8);
                    if (mask_4x4_int & 1)
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                }
            } else if (mask_4x4 & 1) {
                if ((mask_4x4 & 3) == 3) {
                    int lvln = lfl[1];
                    HORIZ(FN(lpf4), s, pitch, lvl, 8);
                    HORIZ(FN(lpf4), s + 8, pitch, lvln, 8);
                    if ((mask_4x4_int & 3) == 3) {
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                        HORIZ(FN(lpf4), s + 8 + 4 * pitch, pitch, lvln, 8);
                    } else if (mask_4x4_int & 1) {
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                    } else if (mask_4x4_int & 2) {
                        HORIZ(FN(lpf4), s + 8 + 4 * pitch, pitch, lvln, 8);
                    }
                    count = 2;
                } else {
                    HORIZ(FN(lpf4), s, pitch, lvl, 8);
                    if (mask_4x4_int & 1)
                        HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
                }
            } else {
                HORIZ(FN(lpf4), s + 4 * pitch, pitch, lvl, 8);
            }
        }
        s += 8 * count;
        lfl += count;
        mask_16x16 >>= count;
        mask_8x8 >>= count;
        mask_4x4 >>= count;
        mask_4x4_int >>= count;
    }
}

static void FN(filter_selectively_vert)(const Vp9Decoder *d, pixel *s, ptrdiff_t pitch, unsigned mask_16x16,
                                    unsigned mask_8x8, unsigned mask_4x4, unsigned mask_4x4_int, const uint8_t *lfl)
{
    for (unsigned mask = mask_16x16 | mask_8x8 | mask_4x4 | mask_4x4_int; mask; mask >>= 1) {
        int lvl = lfl[0];
        if (mask & 1) {
            if (mask_16x16 & 1)
                VERT(FN(lpf16), s, pitch, lvl, 8);
            else if (mask_8x8 & 1)
                VERT(FN(lpf8), s, pitch, lvl, 8);
            else if (mask_4x4 & 1)
                VERT(FN(lpf4), s, pitch, lvl, 8);
        }
        if (mask_4x4_int & 1)
            VERT(FN(lpf4), s + 4, pitch, lvl, 8);
        s += 8;
        lfl += 1;
        mask_16x16 >>= 1;
        mask_8x8 >>= 1;
        mask_4x4 >>= 1;
        mask_4x4_int >>= 1;
    }
}

// Luma, or chroma without subsampling
static void FN(filter_block_plane_ss00)(const Vp9Decoder *d, pixel *dst, ptrdiff_t stride, int mi_row,
                                    const Vp9LoopFilterMask *lfm)
{
    uint64_t mask_16x16 = lfm->left_y[TX_16X16], mask_8x8 = lfm->left_y[TX_8X8];
    uint64_t mask_4x4 = lfm->left_y[TX_4X4], mask_4x4_int = lfm->int_4x4_y;
    pixel *s = dst;
    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r += 2) {
        FN(filter_selectively_vert_row2)(d, 0, s, stride, (unsigned)(mask_16x16 & 0xffff), (unsigned)(mask_8x8 & 0xffff),
                                     (unsigned)(mask_4x4 & 0xffff), (unsigned)(mask_4x4_int & 0xffff),
                                     &lfm->lfl_y[r << 3]);
        s += 16 * stride;
        mask_16x16 >>= 16;
        mask_8x8 >>= 16;
        mask_4x4 >>= 16;
        mask_4x4_int >>= 16;
    }
    s = dst;
    mask_16x16 = lfm->above_y[TX_16X16];
    mask_8x8 = lfm->above_y[TX_8X8];
    mask_4x4 = lfm->above_y[TX_4X4];
    mask_4x4_int = lfm->int_4x4_y;
    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r++) {
        unsigned m16 = 0, m8 = 0, m4 = 0;
        if (mi_row + r) { // not the picture's top edge
            m16 = (unsigned)(mask_16x16 & 0xff);
            m8 = (unsigned)(mask_8x8 & 0xff);
            m4 = (unsigned)(mask_4x4 & 0xff);
        }
        FN(filter_selectively_horiz)(d, s, stride, m16, m8, m4, (unsigned)(mask_4x4_int & 0xff), &lfm->lfl_y[r << 3]);
        s += 8 * stride;
        mask_16x16 >>= 8;
        mask_8x8 >>= 8;
        mask_4x4 >>= 8;
        mask_4x4_int >>= 8;
    }
}

// 4:2:0 chroma: levels of the first 8x8 luma block of each 16x16
static void FN(filter_block_plane_ss11)(const Vp9Decoder *d, pixel *dst, ptrdiff_t stride, int mi_row,
                                    const Vp9LoopFilterMask *lfm)
{
    uint8_t lfl_uv[16] = { 0 };
    uint16_t mask_16x16 = lfm->left_uv[TX_16X16], mask_8x8 = lfm->left_uv[TX_8X8];
    uint16_t mask_4x4 = lfm->left_uv[TX_4X4], mask_4x4_int = lfm->int_4x4_uv;
    pixel *s = dst;
    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r += 4) {
        for (int c = 0; c < 4; c++) {
            lfl_uv[(r << 1) + c] = lfm->lfl_y[(r << 3) + (c << 1)];
            lfl_uv[((r + 2) << 1) + c] = lfm->lfl_y[((r + 2) << 3) + (c << 1)];
        }
        FN(filter_selectively_vert_row2)(d, 1, s, stride, mask_16x16 & 0xff, mask_8x8 & 0xff, mask_4x4 & 0xff,
                                     mask_4x4_int & 0xff, &lfl_uv[r << 1]);
        s += 16 * stride;
        mask_16x16 >>= 8;
        mask_8x8 >>= 8;
        mask_4x4 >>= 8;
        mask_4x4_int >>= 8;
    }
    s = dst;
    mask_16x16 = lfm->above_uv[TX_16X16];
    mask_8x8 = lfm->above_uv[TX_8X8];
    mask_4x4 = lfm->above_uv[TX_4X4];
    mask_4x4_int = lfm->int_4x4_uv;
    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r += 2) {
        bool skip_border_4x4_r = mi_row + r == d->mi_rows - 1;
        unsigned m4_int = skip_border_4x4_r ? 0 : (mask_4x4_int & 0xf), m16 = 0, m8 = 0, m4 = 0;
        if (mi_row + r) {
            m16 = mask_16x16 & 0xf;
            m8 = mask_8x8 & 0xf;
            m4 = mask_4x4 & 0xf;
        }
        FN(filter_selectively_horiz)(d, s, stride, m16, m8, m4, m4_int, &lfl_uv[r << 1]);
        s += 8 * stride;
        mask_16x16 >>= 4;
        mask_8x8 >>= 4;
        mask_4x4 >>= 4;
        mask_4x4_int >>= 4;
    }
}

// Other chroma subsamplings (4:2:2, 4:4:0): masks built from the blocks here
// (vp9_filter_block_plane_non420)
static void FN(filter_block_plane_non420)(const Vp9Decoder *d, int plane, pixel *dst, ptrdiff_t stride, int mi_row,
                                      int mi_col)
{
    const int ss_x = d->ss_x, ss_y = d->ss_y, row_step = 1 << ss_y, col_step = 1 << ss_x;
    unsigned mask_16x16[8] = { 0 }, mask_8x8[8] = { 0 }, mask_4x4[8] = { 0 }, mask_4x4_int[8] = { 0 };
    uint8_t lfl[64] = { 0 };
    pixel *s = dst;
    (void)plane;
    Vp9ModeInfo **mi_8x8 = d->mi_grid + mi_row * d->mi_cols + mi_col;

    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r += row_step) {
        unsigned mask_16x16_c = 0, mask_8x8_c = 0, mask_4x4_c = 0;
        for (int c = 0; c < 8 && mi_col + c < d->mi_cols; c += col_step) {
            const Vp9ModeInfo *mi = mi_8x8[c];
            int sb_type = mi->sb_type;
            bool skip_this = mi->skip && mi->ref_frame[0] > INTRA_FRAME;
            bool block_edge_left = num_4x4_wide[sb_type] > 1 ? !(c & (num_8x8_wide[sb_type] - 1)) : true;
            bool skip_this_c = skip_this && !block_edge_left;
            bool block_edge_above = num_4x4_high[sb_type] > 1 ? !(r & (num_8x8_high[sb_type] - 1)) : true;
            bool skip_this_r = skip_this && !block_edge_above;
            int tx_size = uv_txsize_lookup[sb_type][mi->tx_size][ss_x][ss_y];
            bool skip_border_4x4_c = ss_x && mi_col + c == d->mi_cols - 1;
            bool skip_border_4x4_r = ss_y && mi_row + r == d->mi_rows - 1;
            if (!(lfl[(r << 3) + (c >> ss_x)] = (uint8_t)filter_level(d, mi)))
                continue;
            unsigned bit = 1u << (c >> ss_x);
            if (tx_size == TX_32X32) {
                if (!skip_this_c && ((c >> ss_x) & 3) == 0) {
                    if (!skip_border_4x4_c)
                        mask_16x16_c |= bit;
                    else
                        mask_8x8_c |= bit;
                }
                if (!skip_this_r && ((r >> ss_y) & 3) == 0) {
                    if (!skip_border_4x4_r)
                        mask_16x16[r] |= bit;
                    else
                        mask_8x8[r] |= bit;
                }
            } else if (tx_size == TX_16X16) {
                if (!skip_this_c && ((c >> ss_x) & 1) == 0) {
                    if (!skip_border_4x4_c)
                        mask_16x16_c |= bit;
                    else
                        mask_8x8_c |= bit;
                }
                if (!skip_this_r && ((r >> ss_y) & 1) == 0) {
                    if (!skip_border_4x4_r)
                        mask_16x16[r] |= bit;
                    else
                        mask_8x8[r] |= bit;
                }
            } else {
                // 8x8 filtering on 32x32 boundaries
                if (!skip_this_c) {
                    if (tx_size == TX_8X8 || ((c >> ss_x) & 3) == 0)
                        mask_8x8_c |= bit;
                    else
                        mask_4x4_c |= bit;
                }
                if (!skip_this_r) {
                    if (tx_size == TX_8X8 || ((r >> ss_y) & 3) == 0)
                        mask_8x8[r] |= bit;
                    else
                        mask_4x4[r] |= bit;
                }
                if (!skip_this && tx_size < TX_8X8 && !skip_border_4x4_c)
                    mask_4x4_int[r] |= bit;
            }
        }
        unsigned border_mask = ~(mi_col == 0 ? 1u : 0u); // not the picture's left edge
        FN(filter_selectively_vert)(d, s, stride, mask_16x16_c & border_mask, mask_8x8_c & border_mask,
                                mask_4x4_c & border_mask, mask_4x4_int[r], &lfl[r << 3]);
        s += 8 * stride;
        mi_8x8 += row_step * d->mi_cols;
    }
    s = dst;
    for (int r = 0; r < 8 && mi_row + r < d->mi_rows; r += row_step) {
        bool skip_border_4x4_r = ss_y && mi_row + r == d->mi_rows - 1;
        unsigned m4_int = skip_border_4x4_r ? 0 : mask_4x4_int[r];
        unsigned m16 = 0, m8 = 0, m4 = 0;
        if (mi_row + r) {
            m16 = mask_16x16[r];
            m8 = mask_8x8[r];
            m4 = mask_4x4[r];
        }
        FN(filter_selectively_horiz)(d, s, stride, m16, m8, m4, m4_int, &lfl[r << 3]);
        s += 8 * stride;
    }
}

// One superblock's planes, its masks adjusted
static void FN(filter_sb)(const Vp9Decoder *d, int mi_row, int mi_col, const Vp9LoopFilterMask *lfm)
{
    const Vp9Frame *f = &d->frames[d->cur];
    for (int plane = 0; plane < 3; plane++) {
        int ss_x = plane ? d->ss_x : 0, ss_y = plane ? d->ss_y : 0;
        ptrdiff_t stride = f->stride[plane] / (ptrdiff_t)sizeof(pixel);
        pixel *dst = (pixel *)f->plane[plane] + (ptrdiff_t)((mi_row * 8) >> ss_y) * stride + ((mi_col * 8) >> ss_x);
        if (!plane || (!ss_x && !ss_y))
            FN(filter_block_plane_ss00)(d, dst, stride, mi_row, lfm);
        else if (ss_x && ss_y)
            FN(filter_block_plane_ss11)(d, dst, stride, mi_row, lfm);
        else
            FN(filter_block_plane_non420)(d, plane, dst, stride, mi_row, mi_col);
    }
}

#undef pixel
#undef SHIFT
#undef FN
