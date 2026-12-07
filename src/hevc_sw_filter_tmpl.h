// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_filter_tmpl.h - the sample code of hevc_sw_filter.c, included once
// per sample size: BD 8 for 8-bit pictures (bytes), BD 16 for deeper ones
// (16-bit words, the bit depth passed in at run time).

#if BD == 8
#define pixel uint8_t
#define DEPTH(bd) 8
#define CLIP(v) clip_pixel(v)
#else
#define pixel uint16_t
#define DEPTH(bd) (bd)
#define CLIP(v) clip_hbd(v, max)
#endif
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

// Filter one 4-sample luma edge segment. `pix` points at q0 of the first
// line; `xs` steps across the edge, `ls` steps along it (8.7.2.5.3, 8.7.2.5.7).
static void FN(filter_luma)(pixel *pix, int xs, int ls, int bs, int qp, int beta_offset, int tc_offset, bool no_p,
                            bool no_q, int bd)
{
    int bits = DEPTH(bd), max = (1 << bits) - 1;
    (void)max;
    int beta = beta_table[RT_CLAMP(qp + beta_offset * 2, 0, 51)] * (1 << (bits - 8));
    int tc = tc_table[RT_CLAMP(qp + 2 * (bs - 1) + tc_offset * 2, 0, 53)] * (1 << (bits - 8));
#define P(i, k) pix[(k) * ls - ((i) + 1) * xs]
#define Q(i, k) pix[(k) * ls + (i) * xs]
    int dp0 = iabs(P(2, 0) - 2 * P(1, 0) + P(0, 0)), dp3 = iabs(P(2, 3) - 2 * P(1, 3) + P(0, 3));
    int dq0 = iabs(Q(2, 0) - 2 * Q(1, 0) + Q(0, 0)), dq3 = iabs(Q(2, 3) - 2 * Q(1, 3) + Q(0, 3));
    int dpq0 = dp0 + dq0, dpq3 = dp3 + dq3, dp = dp0 + dp3, dq = dq0 + dq3;
    if (dpq0 + dpq3 >= beta)
        return;
    bool strong0 = 2 * dpq0 < (beta >> 2) && iabs(P(3, 0) - P(0, 0)) + iabs(Q(0, 0) - Q(3, 0)) < (beta >> 3)
                && iabs(P(0, 0) - Q(0, 0)) < ((5 * tc + 1) >> 1);
    bool strong3 = 2 * dpq3 < (beta >> 2) && iabs(P(3, 3) - P(0, 3)) + iabs(Q(0, 3) - Q(3, 3)) < (beta >> 3)
                && iabs(P(0, 3) - Q(0, 3)) < ((5 * tc + 1) >> 1);
    bool dep = dp < ((beta + (beta >> 1)) >> 3), deq = dq < ((beta + (beta >> 1)) >> 3);

    for (int k = 0; k < 4; k++) {
        int p0 = P(0, k), p1 = P(1, k), p2 = P(2, k), p3 = P(3, k);
        int q0 = Q(0, k), q1 = Q(1, k), q2 = Q(2, k), q3 = Q(3, k);
        if (strong0 && strong3) {
            if (!no_p) {
                P(0, k) = CLIP(RT_CLAMP((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3, p0 - 2 * tc, p0 + 2 * tc));
                P(1, k) = CLIP(RT_CLAMP((p2 + p1 + p0 + q0 + 2) >> 2, p1 - 2 * tc, p1 + 2 * tc));
                P(2, k) = CLIP(RT_CLAMP((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3, p2 - 2 * tc, p2 + 2 * tc));
            }
            if (!no_q) {
                Q(0, k) = CLIP(RT_CLAMP((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3, q0 - 2 * tc, q0 + 2 * tc));
                Q(1, k) = CLIP(RT_CLAMP((p0 + q0 + q1 + q2 + 2) >> 2, q1 - 2 * tc, q1 + 2 * tc));
                Q(2, k) = CLIP(RT_CLAMP((p0 + q0 + q1 + 3 * q2 + 2 * q3 + 4) >> 3, q2 - 2 * tc, q2 + 2 * tc));
            }
        } else {
            int delta = (9 * (q0 - p0) - 3 * (q1 - p1) + 8) >> 4;
            if (iabs(delta) >= tc * 10)
                continue;
            delta = RT_CLAMP(delta, -tc, tc);
            if (!no_p) {
                P(0, k) = CLIP(p0 + delta);
                if (dep)
                    P(1, k) = CLIP(p1 + RT_CLAMP((((p2 + p0 + 1) >> 1) - p1 + delta) >> 1, -(tc >> 1), tc >> 1));
            }
            if (!no_q) {
                Q(0, k) = CLIP(q0 - delta);
                if (deq)
                    Q(1, k) = CLIP(q1 + RT_CLAMP((((q2 + q0 + 1) >> 1) - q1 - delta) >> 1, -(tc >> 1), tc >> 1));
            }
        }
    }
#undef P
#undef Q
}

// Chroma edge segment of 4 samples (8.7.2.5.5), only for bS == 2.
static void FN(filter_chroma)(pixel *pix, int xs, int ls, int qpc, int tc_offset, bool no_p, bool no_q, int bd)
{
    int bits = DEPTH(bd), max = (1 << bits) - 1;
    (void)max;
    int tc = tc_table[RT_CLAMP(qpc + 2 + tc_offset * 2, 0, 53)] * (1 << (bits - 8));
    for (int k = 0; k < 4; k++) {
        pixel *q = pix + k * ls;
        int p0 = q[-xs], p1 = q[-2 * xs], q0 = q[0], q1 = q[xs];
        int delta = RT_CLAMP((((q0 - p0) * 4) + p1 - q1 + 4) >> 3, -tc, tc);
        if (!no_p)
            q[-xs] = CLIP(p0 + delta);
        if (!no_q)
            q[0] = CLIP(q0 - delta);
    }
}

// Edge offset over a rectangle whose samples all have both neighbours
// (at offsets da and db) available. eo[] is indexed by 2 + sign + sign.
static void FN(sao_edge_rows)(const pixel *src, pixel *dst, int stride, int xs, int xe, int ys, int ye, int da, int db,
                              const int16_t *eo, int bd)
{
    int bits = DEPTH(bd), max = (1 << bits) - 1;
    (void)max;
#if BD == 8
    // SSE2, 16 samples at a time: saturating add/sub of the offset's positive
    // and negative parts is exactly Clip1(v + offset). (8-bit offsets are at
    // most 7: log2_sao_offset_scale is 0 up to 10 bits.)
    __m128i bias = _mm_set1_epi8((char)0x80), two = _mm_set1_epi8(2);
    __m128i pos[5], neg[5], idx[5];
    for (int k = 0; k < 5; k++) {
        pos[k] = _mm_set1_epi8((char)(eo[k] > 0 ? eo[k] : 0));
        neg[k] = _mm_set1_epi8((char)(eo[k] < 0 ? -eo[k] : 0));
        idx[k] = _mm_set1_epi8((char)k);
    }
#endif
    for (int y = ys; y < ye; y++) {
        const pixel *s = src + (size_t)y * stride;
        pixel *o = dst + (size_t)y * stride;
        int x = xs;
#if BD == 8
        for (; x + 16 <= xe; x += 16) {
            __m128i v = _mm_loadu_si128((const __m128i *)(s + x));
            __m128i a = _mm_loadu_si128((const __m128i *)(s + x + da));
            __m128i b = _mm_loadu_si128((const __m128i *)(s + x + db));
            __m128i vs = _mm_xor_si128(v, bias), as = _mm_xor_si128(a, bias), bs = _mm_xor_si128(b, bias);
            // Compare masks are -1 when true: (a > v) - (v > a) = sign(v - a).
            __m128i sa = _mm_sub_epi8(_mm_cmpgt_epi8(as, vs), _mm_cmpgt_epi8(vs, as));
            __m128i sb = _mm_sub_epi8(_mm_cmpgt_epi8(bs, vs), _mm_cmpgt_epi8(vs, bs));
            __m128i e = _mm_add_epi8(_mm_add_epi8(two, sa), sb);
            __m128i p = _mm_setzero_si128(), m = _mm_setzero_si128();
            for (int k = 0; k < 5; k++) {
                __m128i sel = _mm_cmpeq_epi8(e, idx[k]);
                p = _mm_or_si128(p, _mm_and_si128(sel, pos[k]));
                m = _mm_or_si128(m, _mm_and_si128(sel, neg[k]));
            }
            _mm_storeu_si128((__m128i *)(o + x), _mm_subs_epu8(_mm_adds_epu8(v, p), m));
        }
#endif
        for (; x < xe; x++) {
            int v = s[x], a = s[x + da], b = s[x + db];
            int e = 2 + (v > a) - (v < a) + (v > b) - (v < b);
            o[x] = CLIP(v + eo[e]);
        }
    }
}

// SAO of component c of CTB (rx, ry) from the deblocked copy (8.7.3).
// allow[dy + 1][dx + 1]: whether the neighbouring CTB's samples may be read.
static void FN(sao_ctb)(HevcSw *d, int c, int rx, int ry, const SaoParams *p, bool allow[3][3], const pixel *src)
{
    static const int8_t eo_dx[4][2] = { { -1, 1 }, { 0, 0 }, { -1, 1 }, { 1, -1 } };
    static const int8_t eo_dy[4][2] = { { 0, 0 }, { -1, 1 }, { -1, 1 }, { -1, 1 } };
    HevcSwFrame *f = d->cur;
    int bd = d->bd[c ? 1 : 0], bits = DEPTH(bd), max = (1 << bits) - 1;
    (void)max;
    int sx = c ? d->sx : 0, sy = c ? d->sy : 0;
    int ctb_w = d->ctb_size >> sx, ctb_h = d->ctb_size >> sy;
    int x0 = (rx << d->ctb_log2) >> sx, y0 = (ry << d->ctb_log2) >> sy;
    int pw = c ? d->cw : d->w, ph = c ? d->ch : d->h;
    int x1 = RT_MIN(x0 + ctb_w, pw), y1 = RT_MIN(y0 + ctb_h, ph);
    int stride = f->stride[c];
    pixel *dst = (pixel *)f->plane[c];
    const int16_t *off = p->offset[c];

    if (p->type[c] == 1) { // band offset
        int16_t band[32] = { 0 };
        for (int k = 0; k < 4; k++)
            band[(k + p->band_position[c]) & 31] = off[k + 1];
        int band_shift = bits - 5;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                if (d->has_nofilt && (d->bflags[sw_idx4(d, x << sx, y << sy)] & BF_NOFILT))
                    continue;
                int v = src[(size_t)y * stride + x];
                dst[(size_t)y * stride + x] = CLIP(v + band[v >> band_shift]);
            }
        return;
    }

    int cls = p->eo_class[c];
    bool all_allowed = !d->has_nofilt;
    for (int k = 0; k < 9; k++)
        all_allowed = all_allowed && allow[k / 3][k % 3];
    if (all_allowed || rx == 0 || ry == 0 || rx == d->w_ctb - 1 || ry == d->h_ctb - 1) {
        // Neighbouring CTBs outside the picture show up as "not allowed";
        // only the picture edge matters then, so recheck ignoring them.
        all_allowed = !d->has_nofilt;
        for (int k = 0; k < 9; k++) {
            int nx = rx + k % 3 - 1, ny = ry + k / 3 - 1;
            bool inside = nx >= 0 && ny >= 0 && nx < d->w_ctb && ny < d->h_ctb;
            all_allowed = all_allowed && (allow[k / 3][k % 3] || !inside);
        }
    }
    if (all_allowed) {
        // Fast path: only the picture edge limits which samples have both neighbours.
        int xs = x0, xe = x1, ys = y0, ye = y1;
        if (eo_dx[cls][0] || eo_dx[cls][1]) {
            xs = RT_MAX(xs, 1);
            xe = RT_MIN(xe, pw - 1);
        }
        if (eo_dy[cls][0] || eo_dy[cls][1]) {
            ys = RT_MAX(ys, 1);
            ye = RT_MIN(ye, ph - 1);
        }
        int da = eo_dy[cls][0] * stride + eo_dx[cls][0], db = eo_dy[cls][1] * stride + eo_dx[cls][1];
        // Indexed by 2 + sign + sign; categories 1..4 from 8.7.3.2 (edgeIdx 2 -> 0).
        int16_t eo[5] = { off[1], off[2], off[0], off[3], off[4] };
        FN(sao_edge_rows)(src, dst, stride, xs, xe, ys, ye, da, db, eo, bd);
        return;
    }
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if (d->has_nofilt && (d->bflags[sw_idx4(d, x << sx, y << sy)] & BF_NOFILT))
                continue;
            int ax = x + eo_dx[cls][0], ay = y + eo_dy[cls][0];
            int bx = x + eo_dx[cls][1], by = y + eo_dy[cls][1];
            if (ax < 0 || ay < 0 || bx < 0 || by < 0 || ax >= pw || bx >= pw || ay >= ph || by >= ph)
                continue;
            int adx = ax < x0 ? -1 : ax >= x0 + ctb_w ? 1 : 0, ady = ay < y0 ? -1 : ay >= y0 + ctb_h ? 1 : 0;
            int bdx = bx < x0 ? -1 : bx >= x0 + ctb_w ? 1 : 0, bdy = by < y0 ? -1 : by >= y0 + ctb_h ? 1 : 0;
            if (!allow[ady + 1][adx + 1] || !allow[bdy + 1][bdx + 1])
                continue;
            int v = src[(size_t)y * stride + x];
            int e = 2 + sign3(v - src[(size_t)ay * stride + ax]) + sign3(v - src[(size_t)by * stride + bx]);
            if (e <= 2)
                e = e == 2 ? 0 : e + 1;
            dst[(size_t)y * stride + x] = CLIP(v + off[e]);
        }
    }
}

#undef pixel
#undef DEPTH
#undef CLIP
#undef CAT_
#undef CAT
#undef FN
