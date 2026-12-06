// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_filter_tmpl.h - the sample code of h264_sw_filter.c, included once
// per sample size: BD 8 for 8-bit pictures (bytes; whole edges in SSE2), BD 16
// for deeper ones (16-bit words, line by line; alpha, beta and tC0 scaled to
// the bit depth, 8.7.2.2).

#if BD == 8
#define pixel uint8_t
#define DEPTH(c) 8
#define CLIP(v, max) clip_pixel(v)
#else
#define pixel uint16_t
#define DEPTH(c) (d->bd[(c) ? 1 : 0])
#define CLIP(v, max) clip_hbd(v, max)
#endif
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

// One line across an edge (8.7.2.3, 8.7.2.4) of component c: luma, or 4:4:4's Cb or Cr, which are filtered as luma
// is (chromaStyleFilteringFlag 0); q0 at q, p0 at q - step
static void FN(luma_line)(const H264Sw *d, int c, pixel *q, int step, int bs, int qp, int offset_a, int offset_b)
{
    (void)d, (void)c;
    if (!bs)
        return;
    int sh = DEPTH(c) - 8, max = (1 << DEPTH(c)) - 1;
    (void)max;
    int ia = RT_CLAMP(qp + offset_a, 0, 51), ib = RT_CLAMP(qp + offset_b, 0, 51);
    int alpha = alpha_table[ia] << sh, beta = beta_table[ib] << sh;
    int p0 = q[-step], p1 = q[-2 * step], p2 = q[-3 * step], p3 = q[-4 * step];
    int q0 = q[0], q1 = q[step], q2 = q[2 * step], q3 = q[3 * step];
    if (iabs(p0 - q0) >= alpha || iabs(p1 - p0) >= beta || iabs(q1 - q0) >= beta)
        return;
    bool ap = iabs(p2 - p0) < beta, aq = iabs(q2 - q0) < beta;
    if (bs < 4) {
        int tc0 = tc0_table[ia][bs - 1] << sh, tc = tc0 + ap + aq;
        int delta = RT_CLAMP((((q0 - p0) * 4) + (p1 - q1) + 4) >> 3, -tc, tc);
        q[-step] = (pixel)CLIP(p0 + delta, max);
        q[0] = (pixel)CLIP(q0 - delta, max);
        if (ap)
            q[-2 * step] = (pixel)(p1 + RT_CLAMP((p2 + ((p0 + q0 + 1) >> 1) - 2 * p1) >> 1, -tc0, tc0));
        if (aq)
            q[step] = (pixel)(q1 + RT_CLAMP((q2 + ((p0 + q0 + 1) >> 1) - 2 * q1) >> 1, -tc0, tc0));
        return;
    }
    bool small = iabs(p0 - q0) < ((alpha >> 2) + 2);
    if (ap && small) {
        q[-step] = (pixel)((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3);
        q[-2 * step] = (pixel)((p2 + p1 + p0 + q0 + 2) >> 2);
        q[-3 * step] = (pixel)((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3);
    } else {
        q[-step] = (pixel)((2 * p1 + p0 + q1 + 2) >> 2);
    }
    if (aq && small) {
        q[0] = (pixel)((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3);
        q[step] = (pixel)((p0 + q0 + q1 + q2 + 2) >> 2);
        q[2 * step] = (pixel)((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3);
    } else {
        q[0] = (pixel)((2 * q1 + q0 + p1 + 2) >> 2);
    }
}

static void FN(chroma_line)(const H264Sw *d, pixel *q, int step, int bs, int qp, int offset_a, int offset_b)
{
    (void)d;
    if (!bs)
        return;
    int sh = DEPTH(1) - 8, max = (1 << DEPTH(1)) - 1;
    (void)max;
    int ia = RT_CLAMP(qp + offset_a, 0, 51), ib = RT_CLAMP(qp + offset_b, 0, 51);
    int alpha = alpha_table[ia] << sh, beta = beta_table[ib] << sh;
    int p0 = q[-step], p1 = q[-2 * step], q0 = q[0], q1 = q[step];
    if (iabs(p0 - q0) >= alpha || iabs(p1 - p0) >= beta || iabs(q1 - q0) >= beta)
        return;
    if (bs < 4) {
        int tc = (tc0_table[ia][bs - 1] << sh) + 1;
        int delta = RT_CLAMP((((q0 - p0) * 4) + (p1 - q1) + 4) >> 3, -tc, tc);
        q[-step] = (pixel)CLIP(p0 + delta, max);
        q[0] = (pixel)CLIP(q0 - delta, max);
    } else {
        q[-step] = (pixel)((2 * p1 + p0 + q1 + 2) >> 2);
        q[0] = (pixel)((2 * q1 + q0 + p1 + 2) >> 2);
    }
}

// A whole luma macroblock edge (or a 4:4:4 Cb or Cr one, c 1 or 2); q points at q0 of the first line.
static void FN(luma_edge)(const H264Sw *d, int c, pixel *q, int stride, int dir, const uint8_t *bs, int qp,
                          int offset_a, int offset_b)
{
#if BD == 8
    (void)d, (void)c;
    __m128i v[8];
    if (dir == 0) { // vertical edge: lines are rows
        transpose_in(q - 4, stride, v);
        luma_filter16(v, bs, qp, offset_a, offset_b);
        transpose_out(v, q - 4, stride);
    } else {
        for (int k = 0; k < 8; k++)
            v[k] = _mm_loadu_si128((const __m128i *)(q + (k - 4) * stride));
        luma_filter16(v, bs, qp, offset_a, offset_b);
        for (int k = 1; k < 7; k++)
            _mm_storeu_si128((__m128i *)(q + (k - 4) * stride), v[k]);
    }
#else
    for (int l = 0; l < 16; l++) // segment k: lines 4k..4k+3
        FN(luma_line)(d, c, dir == 0 ? q + (size_t)l * stride : q + l, dir == 0 ? 1 : stride, bs[l >> 2], qp, offset_a,
                      offset_b);
#endif
}

// 8 lines across a chroma edge of both components with the first q samples at qb, qr and these strides (a field's
// lines: twice the frame's); segment k of bs covers lines 2k and 2k + 1.
static void FN(chroma_edge8)(const H264Sw *d, pixel *qb, pixel *qr, int sb, int sr, int dir, const uint8_t *bs,
                             const int *qp, int offset_a, int offset_b)
{
    pixel *q[2] = { qb, qr };
    int s[2] = { sb, sr };
#if BD == 8
    (void)d;
    __m128i v[8];
    if (dir == 0) {
        uint8_t *rows[16];
        for (int c = 0; c < 2; c++)
            for (int l = 0; l < 8; l++)
                rows[c * 8 + l] = q[c] + l * s[c] - 4;
        transpose_rows_in(rows, v);
        chroma_filter16(&v[2], bs, qp, offset_a, offset_b);
        transpose_rows_out(v, rows);
    } else {
        for (int k = 0; k < 4; k++)
            v[k] = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(q[0] + (k - 2) * s[0])),
                                      _mm_loadl_epi64((const __m128i *)(q[1] + (k - 2) * s[1])));
        chroma_filter16(v, bs, qp, offset_a, offset_b);
        for (int k = 1; k < 3; k++) {
            _mm_storel_epi64((__m128i *)(q[0] + (k - 2) * s[0]), v[k]);
            _mm_storel_epi64((__m128i *)(q[1] + (k - 2) * s[1]), _mm_srli_si128(v[k], 8));
        }
    }
#else
    for (int c = 0; c < 2; c++)
        for (int l = 0; l < 8; l++)
            FN(chroma_line)(d, dir == 0 ? q[c] + (size_t)l * s[c] : q[c] + l, dir == 0 ? 1 : s[c], bs[l >> 1], qp[c],
                            offset_a, offset_b);
#endif
}

// A chroma macroblock edge of both components (none in monochrome), with the strengths bs of the luma edge's
// segments: a vertical edge has a line per luma line in 4:2:2 (16), else per two (8); a horizontal one is 8 wide.
// 4:4:4's chroma edges are the luma's, filtered as luma.
static void FN(chroma_edge_at)(const H264Sw *d, pixel *qb, pixel *qr, int sb, int sr, int dir, const uint8_t *bs,
                               const int *qp, int offset_a, int offset_b)
{
    if (!d->cf)
        return;
    if (d->cf == 3) {
        FN(luma_edge)(d, 1, qb, sb, dir, bs, qp[0], offset_a, offset_b);
        FN(luma_edge)(d, 2, qr, sr, dir, bs, qp[1], offset_a, offset_b);
        return;
    }
    if (dir == 0 && d->cf == 2) { // lines 4k..4k+3 take segment k: as two edges of 8 lines
        const uint8_t b0[4] = { bs[0], bs[0], bs[1], bs[1] }, b1[4] = { bs[2], bs[2], bs[3], bs[3] };
        FN(chroma_edge8)(d, qb, qr, sb, sr, 0, b0, qp, offset_a, offset_b);
        FN(chroma_edge8)(d, qb + (size_t)8 * sb, qr + (size_t)8 * sr, sb, sr, 0, b1, qp, offset_a, offset_b);
        return;
    }
    FN(chroma_edge8)(d, qb, qr, sb, sr, dir, bs, qp, offset_a, offset_b);
}

// Chroma edge ce (0 or 4 chroma samples in; horizontally in 4:2:2 0, 4, 8 or 12) of a macroblock, both components.
static void FN(chroma_edge)(const H264Sw *d, const PicView *f, int mbx, int mby, int dir, int ce, const uint8_t *bs,
                            const int *qp, int offset_a, int offset_b)
{
    int x = mbx * 8 + (dir == 0 ? ce * 4 : 0), y = mby * d->mb_ch + (dir == 0 ? 0 : ce * 4);
    FN(chroma_edge_at)(d, (pixel *)f->plane[1] + (size_t)y * f->stride[1] + x,
                       (pixel *)f->plane[2] + (size_t)y * f->stride[2] + x, f->stride[1], f->stride[2], dir, bs, qp,
                       offset_a, offset_b);
}

// A horizontal macroblock edge of the macroblock at grid row mqy whose first q lines are at ly (luma) and cb, cr
// (chroma), the lines of one field or the frame as the strides say, against mp (grid row mpy) whose 4x4 blocks
// beside it are its bottom row
static void FN(top_edge)(H264Sw *d, const MbInfo *mp, int mpy, const MbInfo *mq, int mqy, int mbx, pixel *ly, int ls,
                         pixel *cb, pixel *cr, int cs, bool mixed, int offset_a, int offset_b)
{
    uint8_t bs[4];
    for (int k = 0; k < 4; k++)
        bs[k] = (uint8_t)strength_mbaff(d, mp, mpy, mq, mqy, idx4(d, mbx * 4 + k, mpy * 4 + 3), idx4(d, mbx * 4 + k, mqy * 4),
                                        true, true, mixed);
    if (!(bs[0] | bs[1] | bs[2] | bs[3]))
        return;
    FN(luma_edge)(d, 0, ly, ls, 1, bs, (luma_qp(mp) + luma_qp(mq) + 1) >> 1, offset_a, offset_b);
    int qp[2] = { (mp->qpc[0] + mq->qpc[0] + 1) >> 1, (mp->qpc[1] + mq->qpc[1] + 1) >> 1 };
    FN(chroma_edge_at)(d, cb, cr, cs, cs, 1, bs, qp, offset_a, offset_b);
}

static void FN(deblock_mb_mbaff)(H264Sw *d, int mbx, int mby)
{
    const MbInfo *mq = &d->mb[mby * d->mb_w + mbx];
    if (mq->slice < 0)
        return;
    const H264SliceHeader *sh = &d->slices[mq->slice].sh;
    if (sh->disable_deblocking_filter_idc == 1)
        return;
    int offset_a = sh->alpha_offset_div2 * 2, offset_b = sh->beta_offset_div2 * 2;
    int py = mby >> 1, bottom = mby & 1;
    bool fq = mq->field;
    PicView v = fq ? plane_view(d->cur, bottom ? H264_SW_BOTTOM : H264_SW_TOP, d->plane_id) : d->pic;
    int vy = fq ? py : mby, ls = v.stride[0], cs = v.stride[1];
    pixel *ly = (pixel *)v.plane[0] + (size_t)vy * 16 * ls + mbx * 16;
    pixel *cb = (pixel *)v.plane[1] + (size_t)vy * d->mb_ch * cs + mbx * d->mb_cw;
    pixel *cr = (pixel *)v.plane[2] + (size_t)vy * d->mb_ch * v.stride[2] + mbx * d->mb_cw;
    #define USABLE(m) ((m)->slice >= 0 && !(sh->disable_deblocking_filter_idc == 2 && (m)->slice != mq->slice))
    const MbInfo *lt = mbx > 0 ? &d->mb[2 * py * d->mb_w + mbx - 1] : NULL; // the left pair's top macroblock
    const MbInfo *at = py > 0 ? &d->mb[2 * (py - 1) * d->mb_w + mbx] : NULL; // the above pair's
    if (lt && !USABLE(lt))
        lt = NULL;
    if (at && !USABLE(at))
        at = NULL;

    // Vertical edges: the left one
    uint8_t bs[4][4];
    if (lt && lt->field == fq) { // a pair of the same kind: the macroblock of the same place
        const MbInfo *mp = &d->mb[mby * d->mb_w + mbx - 1];
        for (int k = 0; k < 4; k++)
            bs[0][k] = (uint8_t)strength_mbaff(d, mp, mby, mq, mby, idx4(d, mbx * 4 - 1, mby * 4 + k), idx4(d, mbx * 4, mby * 4 + k),
                                               true, false, false);
        if (bs[0][0] | bs[0][1] | bs[0][2] | bs[0][3]) {
            FN(luma_edge)(d, 0, ly, ls, 0, bs[0], (luma_qp(mp) + luma_qp(mq) + 1) >> 1, offset_a, offset_b);
            int qp[2] = { (mp->qpc[0] + mq->qpc[0] + 1) >> 1, (mp->qpc[1] + mq->qpc[1] + 1) >> 1 };
            FN(chroma_edge_at)(d, cb, cr, cs, v.stride[2], 0, bs[0], qp, offset_a, offset_b);
        }
    } else if (lt) { // a frame and a field pair: line by line, each against the macroblock its line lies in
        uint8_t line_bs[16];
        for (int r = 0; r < 16; r++) {
            int y = fq ? 2 * r + bottom : 16 * bottom + r, lmby = 2 * py + (lt->field ? (y & 1) : y >= 16);
            int lrow = lt->field ? y >> 1 : y & 15;
            const MbInfo *mp = &d->mb[lmby * d->mb_w + mbx - 1];
            line_bs[r] = (uint8_t)strength_mbaff(d, mp, lmby, mq, mby, idx4(d, mbx * 4 - 1, lmby * 4 + (lrow >> 2)),
                                                 idx4(d, mbx * 4, mby * 4 + (r >> 2)), true, false, true);
            FN(luma_line)(d, 0, ly + (size_t)r * ls, 1, line_bs[r], (luma_qp(mp) + luma_qp(mq) + 1) >> 1, offset_a, offset_b);
        }
        int ch = d->cf ? d->mb_ch : 0;
        for (int k = 0; k < ch; k++) { // chroma: the qp of the macroblock beside the line, and the strength of a luma
            // line beside the same macroblock: in 4:2:2 and 4:4:4 its own; else 2k for a field macroblock, and for a
            // frame one, whose chroma lines alternate between the field macroblocks beside it, line 4 (k / 2) + k % 2
            // (as the JM reference decoder does)
            int y = fq ? 2 * k + bottom : ch * bottom + k, lmby = 2 * py + (lt->field ? (y & 1) : y >= ch);
            const MbInfo *mp = &d->mb[lmby * d->mb_w + mbx - 1];
            int bs = line_bs[ch == 16 ? k : fq ? 2 * k : ((k >> 1) << 2) + (k & 1)];
            int qb = (mp->qpc[0] + mq->qpc[0] + 1) >> 1, qr = (mp->qpc[1] + mq->qpc[1] + 1) >> 1;
            if (d->cf == 3) {
                FN(luma_line)(d, 1, cb + (size_t)k * cs, 1, bs, qb, offset_a, offset_b);
                FN(luma_line)(d, 2, cr + (size_t)k * v.stride[2], 1, bs, qr, offset_a, offset_b);
            } else {
                FN(chroma_line)(d, cb + (size_t)k * cs, 1, bs, qb, offset_a, offset_b);
                FN(chroma_line)(d, cr + (size_t)k * v.stride[2], 1, bs, qr, offset_a, offset_b);
            }
        }
    }
    // the inner ones
    for (int e = 1; e < 4; e++) {
        for (int k = 0; k < 4; k++)
            bs[e][k] = 0;
        if (mq->t8x8 && (e & 1))
            continue;
        for (int k = 0; k < 4; k++)
            bs[e][k] = (uint8_t)strength_mbaff(d, mq, mby, mq, mby, idx4(d, mbx * 4 + e - 1, mby * 4 + k), idx4(d, mbx * 4 + e, mby * 4 + k),
                                               false, false, false);
        if (!(bs[e][0] | bs[e][1] | bs[e][2] | bs[e][3]))
            continue;
        FN(luma_edge)(d, 0, ly + e * 4, ls, 0, bs[e], luma_qp(mq), offset_a, offset_b);
        if (e == 2 || d->cf == 3) { // (4:4:4: beside each luma edge)
            int qp[2] = { mq->qpc[0], mq->qpc[1] }, cx = d->cf == 3 ? e * 4 : 4;
            FN(chroma_edge_at)(d, cb + cx, cr + cx, cs, v.stride[2], 0, bs[e], qp, offset_a, offset_b);
        }
    }

    // Horizontal edges: the top one
    if (!fq && bottom) { // a frame pair's bottom macroblock: against its top one
        FN(top_edge)(d, &d->mb[(mby - 1) * d->mb_w + mbx], mby - 1, mq, mby, mbx, ly, ls, cb, cr, cs, false, offset_a, offset_b);
    } else if (at && !fq && at->field) { // a frame macroblock under a field pair: each field's lines against its own
        for (int par = 0; par < 2; par++) {
            int pmby = 2 * (py - 1) + par;
            FN(top_edge)(d, &d->mb[pmby * d->mb_w + mbx], pmby, mq, mby, mbx, ly + par * ls, 2 * ls, cb + par * cs,
                         cr + par * v.stride[2], 2 * cs, true, offset_a, offset_b);
        }
    } else if (at && !fq) { // under a frame pair: its bottom macroblock
        FN(top_edge)(d, &d->mb[(mby - 1) * d->mb_w + mbx], mby - 1, mq, mby, mbx, ly, ls, cb, cr, cs, false, offset_a, offset_b);
    } else if (at) { // a field macroblock: the lines of its field above, of the pair's field macroblock of that parity or
                     // of a frame pair's bottom macroblock
        int pmby = 2 * (py - 1) + (at->field ? bottom : 1);
        FN(top_edge)(d, &d->mb[pmby * d->mb_w + mbx], pmby, mq, mby, mbx, ly, ls, cb, cr, cs, !at->field, offset_a, offset_b);
    }
    // the inner ones; 4:2:2 chroma has one beside each luma edge (lines 4, 8 and 12), also where an 8x8 transform
    // leaves the luma edge out
    for (int e = 1; e < 4; e++) {
        uint8_t hb[4] = { 0, 0, 0, 0 };
        bool luma = !(mq->t8x8 && (e & 1));
        bool chroma = d->cf == 3 ? luma : d->cf == 2 || (d->cf && e == 2); // (4:4:4: the luma's edges)
        if (!luma && !chroma)
            continue;
        for (int k = 0; k < 4; k++)
            hb[k] = (uint8_t)strength_mbaff(d, mq, mby, mq, mby, idx4(d, mbx * 4 + k, mby * 4 + e - 1), idx4(d, mbx * 4 + k, mby * 4 + e),
                                            false, true, false);
        if (!(hb[0] | hb[1] | hb[2] | hb[3]))
            continue;
        if (luma)
            FN(luma_edge)(d, 0, ly + (size_t)e * 4 * ls, ls, 1, hb, luma_qp(mq), offset_a, offset_b);
        if (chroma) {
            int qp[2] = { mq->qpc[0], mq->qpc[1] }, ce = d->cf >= 2 ? e : 1;
            FN(chroma_edge_at)(d, cb + (size_t)4 * ce * cs, cr + (size_t)4 * ce * v.stride[2], cs, v.stride[2], 1, hb, qp,
                               offset_a, offset_b);
        }
    }
    #undef USABLE
}

static void FN(deblock_mb)(H264Sw *d, int mbx, int mby)
{
    const MbInfo *mq = &d->mb[mby * d->mb_w + mbx];
    if (mq->slice < 0)
        return;
    const H264SliceHeader *sh = &d->slices[mq->slice].sh;
    if (sh->disable_deblocking_filter_idc == 1)
        return;
    const MbInfo *left = mbx > 0 ? mq - 1 : NULL, *top = mby > 0 ? mq - d->mb_w : NULL;
    if (left && (left->slice < 0 || (sh->disable_deblocking_filter_idc == 2 && left->slice != mq->slice)))
        left = NULL;
    if (top && (top->slice < 0 || (sh->disable_deblocking_filter_idc == 2 && top->slice != mq->slice)))
        top = NULL;
    int offset_a = sh->alpha_offset_div2 * 2, offset_b = sh->beta_offset_div2 * 2;
    const PicView *f = &d->pic;
    int x4 = mbx * 4, y4 = mby * 4;

    for (int dir = 0; dir < 2; dir++) { // vertical edges, then horizontal edges
        const MbInfo *nb = dir == 0 ? left : top;
        // 4:2:2 chroma has a horizontal edge beside each luma edge, also where an 8x8 transform leaves the luma one out
        bool chroma_all = dir == 1 && d->cf == 2;
        uint8_t bs[4][4]; // [edge][segment]
        for (int e = 0; e < 4; e++) {
            for (int k = 0; k < 4; k++)
                bs[e][k] = 0;
            bool luma = !(e && mq->t8x8 && (e & 1));
            if ((e == 0 && !nb) || (!luma && !chroma_all))
                continue;
            const MbInfo *mp = e == 0 ? nb : mq;
            for (int k = 0; k < 4; k++) {
                int xq = dir == 0 ? x4 + e : x4 + k, yq = dir == 0 ? y4 + k : y4 + e;
                int xp = dir == 0 ? xq - 1 : xq, yp = dir == 0 ? yq : yq - 1;
                bs[e][k] = (uint8_t)boundary_strength(d, mp, mq, idx4(d, xp, yp), idx4(d, xq, yq), e == 0, dir == 1);
            }
            if (!luma || !(bs[e][0] | bs[e][1] | bs[e][2] | bs[e][3]))
                continue;
            int qp = (luma_qp(mp) + luma_qp(mq) + 1) >> 1;
            int x = mbx * 16 + (dir == 0 ? e * 4 : 0), y = mby * 16 + (dir == 0 ? 0 : e * 4);
            FN(luma_edge)(d, 0, (pixel *)f->plane[0] + (size_t)y * f->stride[0] + x, f->stride[0], dir, bs[e], qp,
                          offset_a, offset_b);
            if (d->cf == 3) { // 4:4:4: the chroma edges are the luma's
                int qpc[2] = { (mp->qpc[0] + mq->qpc[0] + 1) >> 1, (mp->qpc[1] + mq->qpc[1] + 1) >> 1 };
                FN(chroma_edge_at)(d, (pixel *)f->plane[1] + (size_t)y * f->stride[1] + x,
                                   (pixel *)f->plane[2] + (size_t)y * f->stride[2] + x, f->stride[1], f->stride[2], dir,
                                   bs[e], qpc, offset_a, offset_b);
            }
        }
        // Chroma edges 0 and 4 use the strengths of luma edges 0 and 8; 4:2:2's horizontal ones 0, 4, 8 and 12 those
        // of luma edges 0, 4, 8 and 12.
        for (int ce = 0; ce < (!chroma_sub(d) ? 0 : chroma_all ? 4 : 2); ce++) {
            int e = chroma_all ? ce : ce * 2;
            if ((e == 0 && !nb) || !(bs[e][0] | bs[e][1] | bs[e][2] | bs[e][3]))
                continue;
            const MbInfo *mp = e == 0 ? nb : mq;
            int qp[2] = { (mp->qpc[0] + mq->qpc[0] + 1) >> 1, (mp->qpc[1] + mq->qpc[1] + 1) >> 1 };
            FN(chroma_edge)(d, f, mbx, mby, dir, ce, bs[e], qp, offset_a, offset_b);
        }
    }
}

#undef pixel
#undef DEPTH
#undef CLIP
#undef FN
