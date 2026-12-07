// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_pred.c - H.264 prediction: intra 4x4/8x8/16x16 and chroma
// (8.3), motion vector prediction including P_Skip and the direct modes
// (8.4.1), and motion-compensated prediction with weighting (8.4.2). The
// sample code is in h264_sw_pred_tmpl.h, built for 8-bit and for 16-bit
// samples.
#include "h264_sw_int.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

// ---------------------------------------------------------------------------
// Intra prediction

// A neighbouring macroblock's samples for intra prediction: with constrained_intra_pred_flag, an intra one's, and
// an SI one's only for an SI macroblock (8.3.1.2)
static bool intra_source(const H264Sw *d, const MbInfo *n)
{
    return n && (!d->pps->constrained_intra_pred || (mb_is_intra(n) && (!n->si || d->m->si)));
}

// Are the samples at (x, y), relative to the current macroblock, available
// for intra prediction of the block with luma4x4BlkIdx cur_blk (6.4.11.4)?
static bool intra_avail(const H264Sw *d, int x, int y, int cur_blk)
{
    if (y >= 16 || (x >= 16 && y >= 0))
        return false;
    if (x >= 0 && y >= 0)
        return blk_z(x >> 2, y >> 2) < cur_blk; // inside: decoded earlier
    int bx, by;
    const MbInfo *n = d->mbaff ? h264_nb(d, x, y, false, &bx, &by)
                               : h264_mb_at(d, d->mb_x + (x < 0 ? -1 : x >= 16 ? 1 : 0), d->mb_y + (y < 0 ? -1 : 0));
    return intra_source(d, n);
}

// The left samples (-1, y) for y0 <= y < y0 + n (luma, or chroma) all available: in an MBAFF frame they can lie in
// both macroblocks of the pair beside
static bool left_avail(const H264Sw *d, int y0, int n, int cur_blk, bool chroma)
{
    if (!chroma && !intra_avail(d, -1, y0, cur_blk))
        return false;
    if (!d->mbaff || (!chroma && !d->pps->constrained_intra_pred))
        return chroma ? intra_avail(d, -1, 0, 0) : true;
    for (int y = y0; y < y0 + n; y++) {
        int bx, by;
        const MbInfo *m = h264_nb(d, -1, y, chroma, &bx, &by);
        if (!intra_source(d, m))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Motion vector prediction (8.4.1.3)

typedef struct Nb {
    bool avail;
    int ref;
    Mv mv;
} Nb;

// Motion of the partition covering 4x4 position (x4, y4) (sample row `row` of it: 3 for D, the sample above left
// of a partition, 6.4.11.7); positions in the current macroblock count only if decoded before the 4x4 block cur_z.
static Nb nb_motion_row(const H264Sw *d, int list, int x4, int y4, int row, int cur_z)
{
    Nb n = { false, -1, { 0, 0 } };
    int rx = x4 - d->mb_x * 4, ry = y4 - d->mb_y * 4, i = 0;
    const MbInfo *m;
    if (rx >= 0 && rx < 4 && ry >= 0 && ry < 4) {
        if (blk_z(rx, ry) >= cur_z)
            return n;
        m = d->m;
        i = idx4(d, x4, y4);
    } else if (!(m = h264_nb4_row(d, x4, y4, row, &i))) {
        return n;
    }
    n.avail = true;
    if (mb_is_intra(m))
        return n;
    n.ref = d->ref_idx[list][i];
    if (n.ref >= 0) {
        n.mv = d->mv[list][i];
        if (d->mbaff && m->field != d->mb_field) { // a frame neighbour of a field macroblock, or the other way (8.4.1.3.1)
            if (d->mb_field) {
                n.mv.y = (int16_t)(n.mv.y / 2);
                n.ref *= 2;
            } else {
                n.mv.y = (int16_t)(n.mv.y * 2);
                n.ref >>= 1;
            }
        }
    }
    return n;
}

static Nb nb_motion(const H264Sw *d, int list, int x4, int y4, int cur_z)
{
    return nb_motion_row(d, list, x4, y4, 0, cur_z);
}

static int median3(int a, int b, int c)
{
    return RT_MAX(RT_MIN(a, b), RT_MIN(RT_MAX(a, b), c));
}

enum { SHAPE_ANY, SHAPE_16x8_TOP, SHAPE_16x8_BOTTOM, SHAPE_8x16_LEFT, SHAPE_8x16_RIGHT };

static Mv mv_pred(const H264Sw *d, int list, int ref, int x4, int y4, int w4, int shape)
{
    int z = blk_z(x4 & 3, y4 & 3);
    Nb a = nb_motion(d, list, x4 - 1, y4, z), b = nb_motion(d, list, x4, y4 - 1, z);
    Nb c = nb_motion(d, list, x4 + w4, y4 - 1, z);
    if (!c.avail)
        c = nb_motion_row(d, list, x4 - 1, y4 - 1, 3, z); // D: the sample above left, in the last row of its block
    if (shape == SHAPE_16x8_TOP && b.ref == ref)
        return b.mv;
    if ((shape == SHAPE_16x8_BOTTOM || shape == SHAPE_8x16_LEFT) && a.ref == ref)
        return a.mv;
    if (shape == SHAPE_8x16_RIGHT && c.ref == ref)
        return c.mv;
    if (!b.avail && !c.avail && a.avail) {
        b = a;
        c = a;
    }
    int match = (a.ref == ref) + (b.ref == ref) + (c.ref == ref);
    if (match == 1)
        return a.ref == ref ? a.mv : b.ref == ref ? b.mv : c.mv;
    Mv r = { (int16_t)median3(a.mv.x, b.mv.x, c.mv.x), (int16_t)median3(a.mv.y, b.mv.y, c.mv.y) };
    return r;
}

static void fill_motion(H264Sw *d, int list, int x4, int y4, int w4, int h4, int ref, Mv mv)
{
    for (int y = 0; y < h4; y++)
        for (int x = 0; x < w4; x++) {
            int i = idx4(d, x4 + x, y4 + y);
            d->ref_idx[list][i] = (int8_t)ref;
            d->mv[list][i] = mv;
        }
}

static void predict_part(H264Sw *d, int x4, int y4, int w4, int h4, int shape, int pred, const int8_t *ref,
                         const Mv *mvd)
{
    static const Mv zero = { 0, 0 };
    for (int l = 0; l < 2; l++) {
        if (!(pred & (1 << l))) {
            fill_motion(d, l, x4, y4, w4, h4, -1, zero);
            continue;
        }
        Mv p = mv_pred(d, l, ref[l], x4, y4, w4, shape);
        Mv mv = { (int16_t)(p.x + mvd[l].x), (int16_t)(p.y + mvd[l].y) };
        fill_motion(d, l, x4, y4, w4, h4, ref[l], mv);
    }
}

// Motion vectors of a P or B macroblock with coded partitions, in decoding order.
void h264_mvs_inter(H264Sw *d)
{
    int mx = d->mb_x * 4, my = d->mb_y * 4;
    int8_t ref[2];
    Mv mvd[2];
    if (d->part < 3) {
        int n = d->part == 0 ? 1 : 2;
        for (int p = 0; p < n; p++) {
            ref[0] = d->part_ref[0][p];
            ref[1] = d->part_ref[1][p];
            mvd[0] = d->part_mvd[0][p];
            mvd[1] = d->part_mvd[1][p];
            if (d->part == 0)
                predict_part(d, mx, my, 4, 4, SHAPE_ANY, d->part_pred[p], ref, mvd);
            else if (d->part == 1)
                predict_part(d, mx, my + 2 * p, 4, 2, p ? SHAPE_16x8_BOTTOM : SHAPE_16x8_TOP, d->part_pred[p], ref, mvd);
            else
                predict_part(d, mx + 2 * p, my, 2, 4, p ? SHAPE_8x16_RIGHT : SHAPE_8x16_LEFT, d->part_pred[p], ref, mvd);
        }
        return;
    }
    for (int b8 = 0; b8 < 4; b8++) {
        if (d->sub_direct[b8])
            continue; // derived already
        int bx = mx + (b8 & 1) * 2, by = my + (b8 >> 1) * 2;
        ref[0] = d->part_ref[0][b8];
        ref[1] = d->part_ref[1][b8];
        // 8x8, 8x4, 4x8, 4x4: sub-partition count and size in 4x4 blocks
        static const uint8_t count[4] = { 1, 2, 2, 4 }, width[4] = { 2, 2, 1, 1 }, height[4] = { 2, 1, 2, 1 };
        int shape = d->sub_shape[b8], n = count[shape], w = width[shape], h = height[shape];
        for (int s = 0; s < n; s++) {
            int sx = w == 2 ? 0 : s & 1, sy = h == 2 ? 0 : shape == 1 ? s : s >> 1;
            mvd[0] = d->part_mvd[0][b8 * 4 + s];
            mvd[1] = d->part_mvd[1][b8 * 4 + s];
            predict_part(d, bx + sx, by + sy, w, h, SHAPE_ANY, d->part_pred[b8], ref, mvd);
        }
    }
}

// P_Skip (8.4.1.1)
void h264_mvs_p_skip(H264Sw *d)
{
    int mx = d->mb_x * 4, my = d->mb_y * 4;
    Mv mv = { 0, 0 };
    Nb a = nb_motion(d, 0, mx - 1, my, 0), b = nb_motion(d, 0, mx, my - 1, 0);
    if (a.avail && b.avail && !(a.ref == 0 && !a.mv.x && !a.mv.y) && !(b.ref == 0 && !b.mv.x && !b.mv.y))
        mv = mv_pred(d, 0, 0, mx, my, 4, SHAPE_ANY);
    fill_motion(d, 0, mx, my, 4, 4, 0, mv);
    static const Mv zero = { 0, 0 };
    fill_motion(d, 1, mx, my, 4, 4, -1, zero);
}

// The colocated 4x4 block for 4x4 position (x, y) of the current macroblock (8.4.1.2.1).
static const H264ColMv *colocated(const H264Sw *d, int x, int y, int *mode)
{
    if (d->sps->direct_8x8_inference) { // the outer corner of each 8x8 block
        x = x < 2 ? 0 : 3;
        y = y < 2 ? 0 : 3;
    }
    const H264SwFrame *f = d->col_pic;
    size_t half = (size_t)(f->width >> 2) * (f->height >> 3);
    const H264ColMv *grid = d->col_grid;
    int row, py = d->mb_y >> 1, m = d->col_mode;
    if (d->mbaff) { // MBAFF: as each macroblock and colPic's pair at its place are (Tables 8-6, 8-8)
        if (f->fields) {
            if (d->mb_field) { // the field of the macroblock's parity
                grid = frame_col(f, d->plane_id) + (d->mb_parity == H264_SW_BOTTOM ? half : 0);
                m = COL_SAME;
                row = py * 4 + y;
            } else { // the nearer field in order count, as for frames
                m = COL_FLD_TO_FRM;
                row = py * 4 + 2 * (d->mb_y & 1) + (y >> 1);
            }
        } else {
            bool col_field = frame_mb_field(f, d->plane_id)[2 * py * d->mb_w + d->mb_x];
            grid = frame_col(f, d->plane_id);
            if (col_field == d->mb_field) {
                m = COL_SAME;
                row = d->mb_y * 4 + y;
            } else if (d->mb_field) { // a frame pair: both its macroblocks
                m = COL_FRM_TO_FLD;
                row = (2 * py + (y >> 1)) * 4 + (2 * y) % 4;
            } else { // a field pair: its field nearer in order count
                int bottom = iabs(f->poc_field[0] - d->poc) >= iabs(f->poc_field[1] - d->poc);
                m = COL_FLD_TO_FRM;
                row = (2 * py + bottom) * 4 + 2 * (d->mb_y & 1) + (y >> 1);
            }
        }
    } else if (d->col_mode == COL_FRM_TO_FLD && frame_mb_field(f, d->plane_id)[2 * d->mb_y * d->mb_w + d->mb_x]) {
        // a field picture's colPic an MBAFF frame whose pair here is a field pair: its macroblock of this parity
        m = COL_SAME;
        row = (2 * d->mb_y + (d->structure == H264_SW_BOTTOM)) * 4 + y;
    } else if (m == COL_FRM_TO_FLD) { // a field's macroblock over two frame macroblocks: yM = (2 yCol) % 16
        row = (2 * d->mb_y + (y >> 1)) * 4 + (2 * y) % 4;
    } else if (m == COL_FLD_TO_FRM) { // a frame's macroblock in half a field's: yM = 8 (mb_y % 2) + 4 (yCol / 8)
        row = (d->mb_y >> 1) * 4 + 2 * (d->mb_y & 1) + (y >> 1);
    } else {
        row = d->mb_y * 4 + y;
    }
    *mode = m;
    return &grid[row * d->w4 + d->mb_x * 4 + x];
}

// The macroblock row of colPic the current macroblock's direct prediction needs decoded
static void wait_col(const H264Sw *d)
{
    const H264SwFrame *f = d->col_pic;
    if (d->mbaff) { // the pair: of the frame, or of the field
        if (f->fields)
            swpool_wait_row(&f->field_progress[d->mb_field ? d->mb_parity == H264_SW_BOTTOM : d->col_struct == H264_SW_BOTTOM],
                            d->mb_y >> 1);
        else
            swpool_wait_row(&f->progress, (d->mb_y | 1));
        return;
    }
    swpool_wait_row(d->col_progress, d->col_mode == COL_FRM_TO_FLD ? 2 * d->mb_y + 1
                                     : d->col_mode == COL_FLD_TO_FRM ? d->mb_y >> 1 : d->mb_y);
}

// The order count of the current macroblock's picture (an MBAFF field macroblock: of its field) and of a reference
static int32_t cur_poc(const H264Sw *d)
{
    return d->mbaff && d->mb_field ? d->cur->poc_field[d->mb_parity == H264_SW_BOTTOM] : d->poc;
}

static int32_t ref_poc(const H264Sw *d, int list, int r)
{
    if (d->mbaff && d->mb_field)
        return d->si->ref_fpoc[list][r >> 1][(r & 1) ? d->mb_parity == H264_SW_TOP : d->mb_parity == H264_SW_BOTTOM];
    return d->si->ref_poc[list][r];
}

static int min_positive(int a, int b)
{
    return a >= 0 && b >= 0 ? RT_MIN(a, b) : RT_MAX(a, b);
}

// Direct prediction (8.4.1.2) for the 8x8 blocks in b8_mask.
void h264_mvs_direct(H264Sw *d, int b8_mask)
{
    const SliceInfo *si = d->si;
    int mx = d->mb_x * 4, my = d->mb_y * 4;
    wait_col(d);
    if (d->sh->direct_spatial_mv_pred) {
        int ref[2];
        Mv mvp[2] = { { 0, 0 }, { 0, 0 } };
        for (int l = 0; l < 2; l++) {
            Nb a = nb_motion(d, l, mx - 1, my, 0), b = nb_motion(d, l, mx, my - 1, 0);
            Nb c = nb_motion(d, l, mx + 4, my - 1, 0);
            if (!c.avail)
                c = nb_motion(d, l, mx - 1, my - 1, 0);
            ref[l] = min_positive(a.ref, min_positive(b.ref, c.ref));
        }
        bool zero_pred = ref[0] < 0 && ref[1] < 0;
        if (zero_pred) {
            ref[0] = ref[1] = 0;
        } else {
            for (int l = 0; l < 2; l++)
                if (ref[l] >= 0)
                    mvp[l] = mv_pred(d, l, ref[l], mx, my, 4, SHAPE_ANY);
        }
        bool col_short = !si->ref_lt[1][0];
        for (int b8 = 0; b8 < 4; b8++) {
            if (!(b8_mask & (1 << b8)))
                continue;
            for (int k = 0; k < 4; k++) {
                int x = (b8 & 1) * 2 + (k & 1), y = (b8 >> 1) * 2 + (k >> 1), cm;
                const H264ColMv *col = colocated(d, x, y, &cm);
                int cl = col->ref_idx[0] >= 0 ? 0 : 1;
                bool col_zero = col_short && col->ref_idx[cl] == 0 && iabs(col->mv[cl].x) <= 1 && iabs(col->mv[cl].y) <= 1;
                int i = idx4(d, mx + x, my + y);
                for (int l = 0; l < 2; l++) {
                    d->ref_idx[l][i] = (int8_t)ref[l];
                    Mv mv = { 0, 0 };
                    if (ref[l] >= 0 && !zero_pred && !(ref[l] == 0 && col_zero))
                        mv = mvp[l];
                    d->mv[l][i] = mv;
                }
                d->flags4[i] |= F4_DIRECT;
            }
        }
        return;
    }
    // Temporal
    for (int b8 = 0; b8 < 4; b8++) {
        if (!(b8_mask & (1 << b8)))
            continue;
        for (int k = 0; k < 4; k++) {
            int x = (b8 & 1) * 2 + (k & 1), y = (b8 >> 1) * 2 + (k >> 1), cm;
            const H264ColMv *col = colocated(d, x, y, &cm);
            Mv mv_col = { 0, 0 };
            int ref0 = 0;
            if (col->ref_idx[0] >= 0 || col->ref_idx[1] >= 0) {
                int cl = col->ref_idx[0] >= 0 ? 0 : 1;
                mv_col = col->mv[cl];
                // refPicCol in the current list 0: as it is; a frame's field of the current parity; a field's frame
                uint32_t key = col->ref_id[cl];
                if (cm == COL_FRM_TO_FLD) {
                    key = (key & ~3u) | (uint32_t)d->mb_parity;
                    mv_col.y = (int16_t)(mv_col.y / 2);
                } else if (cm == COL_FLD_TO_FRM) {
                    key = (key & ~3u) | H264_SW_FRAME;
                    mv_col.y = (int16_t)(mv_col.y * 2);
                }
                for (int r = 0; r < d->nref_mb[0]; r++) {
                    int st;
                    uint32_t k2;
                    h264_ref_pic(d, 0, r, &st, &k2);
                    if (k2 == key) {
                        ref0 = r;
                        break;
                    }
                }
            }
            Mv mv0 = mv_col, mv1 = { 0, 0 };
            int32_t poc0 = ref_poc(d, 0, ref0), poc1 = ref_poc(d, 1, 0);
            bool lt0 = si->ref_lt[0][d->mbaff && d->mb_field ? ref0 >> 1 : ref0];
            if (!lt0 && poc1 - poc0 != 0) {
                int tb = RT_CLAMP(cur_poc(d) - poc0, -128, 127), td = RT_CLAMP(poc1 - poc0, -128, 127);
                int tx = (16384 + iabs(td / 2)) / td;
                int dsf = RT_CLAMP((tb * tx + 32) >> 6, -1024, 1023);
                mv0.x = (int16_t)((dsf * mv_col.x + 128) >> 8);
                mv0.y = (int16_t)((dsf * mv_col.y + 128) >> 8);
                mv1.x = (int16_t)(mv0.x - mv_col.x);
                mv1.y = (int16_t)(mv0.y - mv_col.y);
            }
            int i = idx4(d, mx + x, my + y);
            d->ref_idx[0][i] = (int8_t)ref0;
            d->ref_idx[1][i] = 0;
            d->mv[0][i] = mv0;
            d->mv[1][i] = mv1;
            d->flags4[i] |= F4_DIRECT;
        }
    }
}

// ---------------------------------------------------------------------------
// Motion-compensated prediction (8.4.2)

// Luma sample interpolation (8.4.2.2.1) of a w x h block at (x, y) with a
// quarter-sample motion vector; out has a stride of 16. SSE2, 8 samples at
// a time: 6-tap sums of 8-bit samples fit in 16 bits, the centre position
// (j) is summed in 32 bits, and _mm_avg_epu8 is exactly (a + b + 1) >> 1.
static inline __m128i widen8(const uint8_t *p)
{
    return _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)p), _mm_setzero_si128());
}

static inline __m128i tap6_16(__m128i a, __m128i b, __m128i c, __m128i d, __m128i e, __m128i f)
{
    __m128i s = _mm_add_epi16(a, f);
    s = _mm_sub_epi16(s, _mm_mullo_epi16(_mm_add_epi16(b, e), _mm_set1_epi16(5)));
    return _mm_add_epi16(s, _mm_mullo_epi16(_mm_add_epi16(c, d), _mm_set1_epi16(20)));
}

// Horizontal 6-tap sums (unclipped) at 8 positions; taps p[k..k+5] for output k.
static inline __m128i htap8(const uint8_t *p)
{
    __m128i z = _mm_setzero_si128(), v = _mm_loadu_si128((const __m128i *)p);
    return tap6_16(_mm_unpacklo_epi8(v, z), _mm_unpacklo_epi8(_mm_srli_si128(v, 1), z),
                   _mm_unpacklo_epi8(_mm_srli_si128(v, 2), z), _mm_unpacklo_epi8(_mm_srli_si128(v, 3), z),
                   _mm_unpacklo_epi8(_mm_srli_si128(v, 4), z), _mm_unpacklo_epi8(_mm_srli_si128(v, 5), z));
}

// Vertical 6-tap sums at 8 columns; taps at rows p, p + ss, ... p + 5 ss.
static inline __m128i vtap8(const uint8_t *p, int ss)
{
    return tap6_16(widen8(p), widen8(p + ss), widen8(p + 2 * ss), widen8(p + 3 * ss), widen8(p + 4 * ss),
                   widen8(p + 5 * ss));
}

static inline __m128i half_pel(__m128i sum) // Clip1((sum + 16) >> 5), 8 samples in the low half
{
    __m128i v = _mm_srai_epi16(_mm_add_epi16(sum, _mm_set1_epi16(16)), 5);
    return _mm_packus_epi16(v, v);
}

// j from six rows of horizontal sums: Clip1((sum + 512) >> 10), in 32 bits.
static inline __m128i centre_pel(const __m128i *r)
{
    __m128i c01 = _mm_set_epi16(-5, 1, -5, 1, -5, 1, -5, 1), c23 = _mm_set1_epi16(20);
    __m128i c45 = _mm_set_epi16(1, -5, 1, -5, 1, -5, 1, -5), round = _mm_set1_epi32(512);
    __m128i lo = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(r[0], r[1]), c01),
                               _mm_madd_epi16(_mm_unpacklo_epi16(r[2], r[3]), c23));
    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(r[4], r[5]), c45));
    __m128i hi = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(r[0], r[1]), c01),
                               _mm_madd_epi16(_mm_unpackhi_epi16(r[2], r[3]), c23));
    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(r[4], r[5]), c45));
    lo = _mm_srai_epi32(_mm_add_epi32(lo, round), 10);
    hi = _mm_srai_epi32(_mm_add_epi32(hi, round), 10);
    __m128i v = _mm_packs_epi32(lo, hi);
    return _mm_packus_epi16(v, v);
}

static inline __m128i load8(const uint8_t *p)
{
    return _mm_loadl_epi64((const __m128i *)p);
}

static inline void store_n(uint8_t *dst, __m128i v, int n)
{
    if (n == 8) {
        _mm_storel_epi64((__m128i *)dst, v);
    } else {
        uint32_t t = (uint32_t)_mm_cvtsi128_si32(v);
        memcpy(dst, &t, 4);
    }
}

// (cp: the component, luma or 4:4:4's Cb or Cr)
static void luma_mc_8(const H264Sw *d, const PicView *f, int cp, int x, int y, int w, int h, Mv mv, uint8_t *out)
{
    (void)d;
    int xi = x + (mv.x >> 2), yi = y + (mv.y >> 2), fx = mv.x & 3, fy = mv.y & 3;
    int W = f->width, H = f->height;
    const uint8_t *src;
    int ss;
    uint8_t edge[21 * 32]; // for blocks near the picture edge: samples with clamped coordinates
    if (xi >= 2 && yi >= 2 && xi + w + 3 <= W && yi + h + 3 <= H) {
        ss = f->stride[cp];
        src = f->plane[cp] + (size_t)(yi - 2) * ss + xi - 2;
    } else {
        for (int r = 0; r < h + 5; r++) {
            const uint8_t *row = f->plane[cp] + (size_t)RT_CLAMP(yi - 2 + r, 0, H - 1) * f->stride[cp];
            for (int c = 0; c < 32; c++)
                edge[r * 32 + c] = row[RT_CLAMP(xi - 2 + c, 0, W - 1)];
        }
        src = edge;
        ss = 32;
    }
    // src[r * ss + c] is the sample at (xi - 2 + c, yi - 2 + r): G(i, j) = src[(i + 2) * ss + j + 2]
    if (!fx && !fy) {
        for (int i = 0; i < h; i++)
            memcpy(out + i * 16, src + (i + 2) * ss + 2, (size_t)w);
        return;
    }
    for (int j0 = 0; j0 < w; j0 += 8) {
        int n = RT_MIN(8, w - j0);
        const uint8_t *s = src + j0;
        __m128i rows[21]; // horizontal sums of rows 0..h+4, for j
        bool need_j = (fx == 2 && fy) || (fy == 2 && fx);
        if (need_j)
            for (int r = 0; r < h + 5; r++)
                rows[r] = htap8(s + r * ss);
        for (int i = 0; i < h; i++) {
            const uint8_t *g = s + (i + 2) * ss + 2; // G(i, j0)
            __m128i v;
            switch (fy * 4 + fx) {
            case 1: v = _mm_avg_epu8(load8(g), half_pel(htap8(g - 2))); break;                  // a
            case 2: v = half_pel(htap8(g - 2)); break;                                          // b
            case 3: v = _mm_avg_epu8(load8(g + 1), half_pel(htap8(g - 2))); break;              // c
            case 4: v = _mm_avg_epu8(load8(g), half_pel(vtap8(g - 2 * ss, ss))); break;         // d
            case 8: v = half_pel(vtap8(g - 2 * ss, ss)); break;                                 // h
            case 12: v = _mm_avg_epu8(load8(g + ss), half_pel(vtap8(g - 2 * ss, ss))); break;   // n
            case 5: v = _mm_avg_epu8(half_pel(htap8(g - 2)), half_pel(vtap8(g - 2 * ss, ss))); break;          // e
            case 7: v = _mm_avg_epu8(half_pel(htap8(g - 2)), half_pel(vtap8(g - 2 * ss + 1, ss))); break;      // g
            case 13: v = _mm_avg_epu8(half_pel(vtap8(g - 2 * ss, ss)), half_pel(htap8(g + ss - 2))); break;    // p
            case 15: v = _mm_avg_epu8(half_pel(vtap8(g - 2 * ss + 1, ss)), half_pel(htap8(g + ss - 2))); break; // r
            case 6: v = _mm_avg_epu8(half_pel(rows[i + 2]), centre_pel(&rows[i])); break;      // f
            case 14: v = _mm_avg_epu8(centre_pel(&rows[i]), half_pel(rows[i + 3])); break;     // q
            case 9: v = _mm_avg_epu8(half_pel(vtap8(g - 2 * ss, ss)), centre_pel(&rows[i])); break;      // i
            case 11: v = _mm_avg_epu8(centre_pel(&rows[i]), half_pel(vtap8(g - 2 * ss + 1, ss))); break; // k
            default: v = centre_pel(&rows[i]); break;                                           // j
            }
            store_n(out + i * 16 + j0, v, n);
        }
    }
}

// Chroma sample interpolation (8.4.2.2.2), eighth-sample vectors; stride 16.
// The weights sum to 64, so 16-bit arithmetic is exact.
static void chroma_mc_8(const H264Sw *d, const PicView *f, int c, int x, int y, int w, int h, Mv mv, uint8_t *out)
{
    int xi = x + (mv.x >> 3), yi = y + (mv.y >> 3), fx = mv.x & 7, fy = mv.y & 7;
    int W = f->width >> d->csx, H = f->height >> d->csy;
    const uint8_t *src;
    int ss;
    uint8_t edge[17 * 16]; // (4:2:2 blocks are up to 16 lines)
    if (xi >= 0 && yi >= 0 && xi + w + 1 <= W && yi + h + 1 <= H) {
        ss = f->stride[c];
        src = f->plane[c] + (size_t)yi * ss + xi;
    } else {
        for (int r = 0; r < h + 1; r++) {
            const uint8_t *row = f->plane[c] + (size_t)RT_CLAMP(yi + r, 0, H - 1) * f->stride[c];
            for (int k = 0; k < 16; k++)
                edge[r * 16 + k] = row[RT_CLAMP(xi + k, 0, W - 1)];
        }
        src = edge;
        ss = 16;
    }
    if (w < 4) { // 2x2 blocks (from 4x4 luma partitions)
        for (int i = 0; i < h; i++)
            for (int j = 0; j < w; j++) {
                const uint8_t *p = src + i * ss + j;
                out[i * 16 + j] = (uint8_t)(((8 - fx) * (8 - fy) * p[0] + fx * (8 - fy) * p[1] + (8 - fx) * fy * p[ss]
                                             + fx * fy * p[ss + 1] + 32) >> 6);
            }
        return;
    }
    __m128i wa = _mm_set1_epi16((short)((8 - fx) * (8 - fy))), wb = _mm_set1_epi16((short)(fx * (8 - fy)));
    __m128i wc = _mm_set1_epi16((short)((8 - fx) * fy)), wd = _mm_set1_epi16((short)(fx * fy));
    __m128i round = _mm_set1_epi16(32);
    for (int i = 0; i < h; i++) {
        const uint8_t *p = src + i * ss;
        __m128i v = _mm_add_epi16(_mm_mullo_epi16(widen8(p), wa), _mm_mullo_epi16(widen8(p + 1), wb));
        v = _mm_add_epi16(v, _mm_mullo_epi16(widen8(p + ss), wc));
        v = _mm_add_epi16(v, _mm_mullo_epi16(widen8(p + ss + 1), wd));
        v = _mm_srli_epi16(_mm_add_epi16(v, round), 6);
        store_n(out + i * 16, _mm_packus_epi16(v, v), w);
    }
}

#define BD 8
#include "h264_sw_pred_tmpl.h"
#undef BD
#define BD 16
#include "h264_sw_pred_tmpl.h"
#undef BD

void h264_intra_4x4(H264Sw *d, int blk, int mode, uint8_t *dst, int stride)
{
    if (d->hbd)
        intra_4x4_16(d, blk, mode, (uint16_t *)dst, stride);
    else
        intra_4x4_8(d, blk, mode, dst, stride);
}

void h264_intra_8x8(H264Sw *d, int b8, int mode, uint8_t *dst, int stride)
{
    if (d->hbd)
        intra_8x8_16(d, b8, mode, (uint16_t *)dst, stride);
    else
        intra_8x8_8(d, b8, mode, dst, stride);
}

void h264_intra_16x16(H264Sw *d, int mode)
{
    if (d->hbd)
        intra_16x16_16(d, mode);
    else
        intra_16x16_8(d, mode);
}

void h264_intra_chroma(H264Sw *d, int mode)
{
    if (d->hbd)
        intra_chroma_16(d, mode);
    else
        intra_chroma_8(d, mode);
}

static void predict_rect(H264Sw *d, int x4, int y4, int w4, int h4)
{
    if (d->hbd)
        predict_rect_16(d, x4, y4, w4, h4);
    else
        predict_rect_8(d, x4, y4, w4, h4);
}

static void predict_direct_8x8(H264Sw *d, int bx, int by)
{
    if (d->sps->direct_8x8_inference) {
        predict_rect(d, bx, by, 2, 2);
        return;
    }
    for (int k = 0; k < 4; k++)
        predict_rect(d, bx + (k & 1), by + (k >> 1), 1, 1);
}

// Inter prediction of the whole current macroblock.
void h264_inter_predict(H264Sw *d)
{
    int mx = d->mb_x * 4, my = d->mb_y * 4;
    const MbInfo *m = d->m;
    if (m->kind == MB_P_SKIP) {
        predict_rect(d, mx, my, 4, 4);
        return;
    }
    if (m->kind == MB_B_DIRECT) {
        for (int b8 = 0; b8 < 4; b8++)
            predict_direct_8x8(d, mx + (b8 & 1) * 2, my + (b8 >> 1) * 2);
        return;
    }
    if (d->part == 0) {
        predict_rect(d, mx, my, 4, 4);
    } else if (d->part == 1) {
        predict_rect(d, mx, my, 4, 2);
        predict_rect(d, mx, my + 2, 4, 2);
    } else if (d->part == 2) {
        predict_rect(d, mx, my, 2, 4);
        predict_rect(d, mx + 2, my, 2, 4);
    } else {
        for (int b8 = 0; b8 < 4; b8++) {
            int bx = mx + (b8 & 1) * 2, by = my + (b8 >> 1) * 2;
            if (d->sub_direct[b8]) {
                predict_direct_8x8(d, bx, by);
                continue;
            }
            switch (d->sub_shape[b8]) {
            case 0: predict_rect(d, bx, by, 2, 2); break;
            case 1:
                predict_rect(d, bx, by, 2, 1);
                predict_rect(d, bx, by + 1, 2, 1);
                break;
            case 2:
                predict_rect(d, bx, by, 1, 2);
                predict_rect(d, bx + 1, by, 1, 2);
                break;
            default:
                for (int k = 0; k < 4; k++)
                    predict_rect(d, bx + (k & 1), by + (k >> 1), 1, 1);
            }
        }
    }
}
