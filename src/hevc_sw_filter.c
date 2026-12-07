// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_filter.c - in-loop filters: deblocking (8.7.2) and sample
// adaptive offset (8.7.3), one CTB row at a time.
//
// The filters trail reconstruction: intra prediction of row r+1 reads the
// unfiltered bottom line of row r, so row r is deblocked once row r+1 is
// reconstructed; its horizontal edges, the last of which reach 3 lines up
// into row r-1, then complete row r-1, which SAO can process next (it reads
// the deblocked samples one line into the neighbouring rows).
#include "hevc_sw_int.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

static const uint8_t beta_table[52] = {
    0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15,
    16, 17, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64,
};
static const uint8_t tc_table[54] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0,  1,  1,  1,  1,  1,  1,  1,  1,  1,
    2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 9, 10, 11, 13, 14, 16, 18, 20, 22, 24,
};
static const uint8_t chroma_qp_table[14] = { 29, 30, 31, 32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37 };

static const SliceInfo *slice_at(const HevcSw *d, int x, int y)
{
    return &d->slices[d->ctb_slice[(y >> d->ctb_log2) * d->w_ctb + (x >> d->ctb_log2)]];
}

static int tile_at(const HevcSw *d, int x, int y)
{
    return d->tile_id[d->rs2ts[(y >> d->ctb_log2) * d->w_ctb + (x >> d->ctb_log2)]];
}

// Whether the edge between p (xp, yp) and q (xq, yq) is filtered at all:
// q's slice must allow deblocking, and slice/tile crossings must be allowed.
static bool edge_enabled(const HevcSw *d, int xp, int yp, int xq, int yq)
{
    const SliceInfo *sq = slice_at(d, xq, yq), *sp = slice_at(d, xp, yp);
    if (sq->sh.deblocking_disabled)
        return false;
    if (sp->slice_addr != sq->slice_addr && !sq->sh.loop_filter_across_slices)
        return false;
    if (!d->pps->loop_filter_across_tiles && tile_at(d, xp, yp) != tile_at(d, xq, yq))
        return false;
    return true;
}

static const HevcSwFrame *ref_pic(const HevcSw *d, int x, int y, const MvField *m, int l)
{
    return slice_at(d, x, y)->ref[l][m->ref_idx[l]];
}

static bool mv_far(Mv a, Mv b)
{
    return iabs(a.x - b.x) >= 4 || iabs(a.y - b.y) >= 4;
}

// Boundary strength (8.7.2.4).
static int boundary_strength(const HevcSw *d, int xp, int yp, int xq, int yq, bool tu_edge)
{
    uint8_t fp = d->bflags[sw_idx4(d, xp, yp)], fq = d->bflags[sw_idx4(d, xq, yq)];
    if ((fp | fq) & BF_INTRA)
        return 2;
    if (tu_edge && ((fp | fq) & BF_NZ))
        return 1;
    const MvField *mp = &d->mvf[sw_idx4(d, xp, yp)], *mq = &d->mvf[sw_idx4(d, xq, yq)];
    int np = (mp->pred & 1) + (mp->pred >> 1), nq = (mq->pred & 1) + (mq->pred >> 1);
    if (np != nq)
        return 1;
    if (np == 1) {
        int lp = (mp->pred & PF_L0) ? 0 : 1, lq = (mq->pred & PF_L0) ? 0 : 1;
        if (ref_pic(d, xp, yp, mp, lp) != ref_pic(d, xq, yq, mq, lq))
            return 1;
        return mv_far(mp->mv[lp], mq->mv[lq]);
    }
    const HevcSwFrame *p0 = ref_pic(d, xp, yp, mp, 0), *p1 = ref_pic(d, xp, yp, mp, 1);
    const HevcSwFrame *q0 = ref_pic(d, xq, yq, mq, 0), *q1 = ref_pic(d, xq, yq, mq, 1);
    if (!((p0 == q0 && p1 == q1) || (p0 == q1 && p1 == q0)))
        return 1;
    if (p0 != p1) {
        if (p0 == q0)
            return mv_far(mp->mv[0], mq->mv[0]) || mv_far(mp->mv[1], mq->mv[1]);
        return mv_far(mp->mv[0], mq->mv[1]) || mv_far(mp->mv[1], mq->mv[0]);
    }
    return (mv_far(mp->mv[0], mq->mv[0]) || mv_far(mp->mv[1], mq->mv[1]))
        && (mv_far(mp->mv[0], mq->mv[1]) || mv_far(mp->mv[1], mq->mv[0]));
}

static int sign3(int v)
{
    return v > 0 ? 1 : v < 0 ? -1 : 0;
}

// The sample code: hevc_sw_filter_tmpl.h, built for 8-bit and for 16-bit samples.
#define BD 8
#include "hevc_sw_filter_tmpl.h"
#undef BD
#define BD 16
#include "hevc_sw_filter_tmpl.h"
#undef BD

static int chroma_qp_for_deblock(int qpi)
{
    return qpi < 30 ? qpi : qpi > 43 ? qpi - 6 : chroma_qp_table[qpi - 30];
}

// One direction: vertical edges (dir 0) or horizontal edges (dir 1), for
// the edges whose q side lies in luma lines y0..y1-1.
static void deblock_dir(HevcSw *d, int dir, int y0, int y1)
{
    HevcSwFrame *f = d->cur;
    uint8_t *bs = d->bs;
    uint8_t edge_flags = dir == 0 ? (BF_TU_V | BF_PU_V) : (BF_TU_H | BF_PU_H);
    uint8_t tu_flag = dir == 0 ? BF_TU_V : BF_TU_H;

    // Luma: edges on the 8x8 grid, 4-sample segments.
    for (int y = y0; y < y1; y += (dir == 0 ? 4 : 8)) {
        for (int x = 0; x < d->w; x += (dir == 0 ? 8 : 4)) {
            int i4 = sw_idx4(d, x, y);
            bs[i4] = 0;
            if ((dir == 0 && x == 0) || (dir == 1 && y == 0) || !(d->bflags[i4] & edge_flags))
                continue;
            int xp = dir == 0 ? x - 1 : x, yp = dir == 0 ? y : y - 1;
            if (!edge_enabled(d, xp, yp, x, y))
                continue;
            int s = boundary_strength(d, xp, yp, x, y, (d->bflags[i4] & tu_flag) != 0);
            bs[i4] = (uint8_t)s;
            if (!s)
                continue;
            const SliceInfo *sq = slice_at(d, x, y);
            int qp = (d->qp[sw_idx4(d, xp, yp)] + d->qp[i4] + 1) >> 1;
            uint8_t *pix = sw_px(f, 0, x, y);
            int xs = dir == 0 ? 1 : f->stride[0], ls = dir == 0 ? f->stride[0] : 1;
            bool no_p = (d->bflags[sw_idx4(d, xp, yp)] & BF_NOFILT) != 0, no_q = (d->bflags[i4] & BF_NOFILT) != 0;
            if (d->hbd)
                filter_luma_16((uint16_t *)pix, xs, ls, s, qp, sq->sh.beta_offset_div2, sq->sh.tc_offset_div2, no_p,
                               no_q, d->bd[0]);
            else
                filter_luma_8(pix, xs, ls, s, qp, sq->sh.beta_offset_div2, sq->sh.tc_offset_div2, no_p, no_q, 8);
        }
    }

    // Chroma: edges on the 8x8 chroma grid (16 luma where subsampled), 4-sample
    // segments whose bS comes from the luma segment at the same (luma) position.
    if (!d->chroma)
        return;
    for (int yc = y0 >> d->sy; yc < y1 >> d->sy; yc += (dir == 0 ? 4 : 8)) {
        for (int xc = 0; xc < d->cw; xc += (dir == 0 ? 8 : 4)) {
            if ((dir == 0 && xc == 0) || (dir == 1 && yc == 0))
                continue;
            int x = xc << d->sx, y = yc << d->sy;
            int i4 = sw_idx4(d, x, y);
            if (bs[i4] != 2)
                continue;
            int xp = dir == 0 ? x - 1 : x, yp = dir == 0 ? y : y - 1;
            const SliceInfo *sq = slice_at(d, x, y);
            int qpl = (d->qp[sw_idx4(d, xp, yp)] + d->qp[i4] + 1) >> 1;
            bool no_p = (d->bflags[sw_idx4(d, xp, yp)] & BF_NOFILT) != 0, no_q = (d->bflags[i4] & BF_NOFILT) != 0;
            for (int c = 1; c <= 2; c++) {
                int offset = c == 1 ? d->pps->cb_qp_offset : d->pps->cr_qp_offset;
                int qpc = d->chroma == 1 ? chroma_qp_for_deblock(qpl + offset) : RT_MIN(qpl + offset, 51);
                uint8_t *pix = sw_px(f, c, xc, yc);
                int xs = dir == 0 ? 1 : f->stride[c], ls = dir == 0 ? f->stride[c] : 1;
                if (d->hbd)
                    filter_chroma_16((uint16_t *)pix, xs, ls, qpc, sq->sh.tc_offset_div2, no_p, no_q, d->bd[1]);
                else
                    filter_chroma_8(pix, xs, ls, qpc, sq->sh.tc_offset_div2, no_p, no_q, 8);
            }
        }
    }
}

// Vertical, then horizontal edges of CTB row `row`; row+1 must be reconstructed.
void sw_deblock_row(HevcSw *d, int row)
{
    if (!d->any_deblock)
        return;
    int y0 = row << d->ctb_log2, y1 = RT_MIN(y0 + d->ctb_size, d->h);
    deblock_dir(d, 0, y0, y1);
    deblock_dir(d, 1, y0, y1);
}

// ---------------------------------------------------------------------------
// SAO

// SAO of CTB row `row`; rows up to row+1 must be deblocked. SAO reads
// deblocked samples, so the lines it changes are first saved in filter_copy.
void sw_sao_row(HevcSw *d, int ry)
{
    bool any = false;
    for (int rx = 0; rx < d->w_ctb && !any; rx++) {
        const SaoParams *p = &d->sao[ry * d->w_ctb + rx];
        any = d->ctb_slice[ry * d->w_ctb + rx] >= 0 && (p->type[0] || p->type[1] || p->type[2]);
    }
    if (!any) { // the row stays as deblocked
        d->sao_prev_copied = false;
        return;
    }
    HevcSwFrame *f = d->cur;
    uint8_t *copy[3] = { d->filter_copy, d->filter_copy + (f->plane[1] - f->plane[0]),
                         d->filter_copy + (f->plane[2] - f->plane[0]) };
    for (int c = 0; c < (d->chroma ? 3 : 1); c++) {
        int sh = c ? d->sy : 0, ph = c ? d->ch : d->h;
        int y0 = (ry << d->ctb_log2) >> sh, y1 = RT_MIN(y0 + (d->ctb_size >> sh) + 1, ph); // one line below too
        if (!d->sao_prev_copied && y0 > 0)
            y0--; // and the line above, unless the row above saved it before changing it
        size_t off = (size_t)y0 * f->stride[c] * f->bps;
        memcpy(copy[c] + off, f->plane[c] + off, (size_t)(y1 - y0) * f->stride[c] * f->bps);
    }
    d->sao_prev_copied = true;

    for (int rx = 0; rx < d->w_ctb; rx++) {
        int ctb = ry * d->w_ctb + rx;
        const SaoParams *p = &d->sao[ctb];
        int sidx = d->ctb_slice[ctb];
        if (sidx < 0)
            continue;
        const SliceInfo *cur_slice = &d->slices[sidx];

        // Which of the 8 neighbouring CTBs samples may be read across (8.7.3.2).
        bool allow[3][3];
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                int nx = rx + dx, ny = ry + dy;
                bool ok = nx >= 0 && ny >= 0 && nx < d->w_ctb && ny < d->h_ctb;
                if (ok && (dx || dy)) {
                    int nctb = ny * d->w_ctb + nx;
                    int nidx = d->ctb_slice[nctb];
                    ok = nidx >= 0;
                    if (ok) {
                        const SliceInfo *ns = &d->slices[nidx];
                        if (ns->slice_addr != cur_slice->slice_addr) {
                            bool neighbour_first = d->rs2ts[nctb] < d->rs2ts[ctb];
                            ok = neighbour_first ? cur_slice->sh.loop_filter_across_slices
                                                 : ns->sh.loop_filter_across_slices;
                        }
                        if (ok && !d->pps->loop_filter_across_tiles
                            && d->tile_id[d->rs2ts[nctb]] != d->tile_id[d->rs2ts[ctb]])
                            ok = false;
                    }
                }
                allow[dy + 1][dx + 1] = ok;
            }
        }

        for (int c = 0; c < (d->chroma ? 3 : 1); c++) {
            if (!p->type[c])
                continue;
            if (d->hbd)
                sao_ctb_16(d, c, rx, ry, p, allow, (const uint16_t *)copy[c]);
            else
                sao_ctb_8(d, c, rx, ry, p, allow, copy[c]);
        }
    }
}
