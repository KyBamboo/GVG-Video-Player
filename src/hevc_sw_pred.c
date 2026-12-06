// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_pred.c - intra prediction (8.4.4.2), motion vector derivation
// (8.5.3.2) and motion compensation (8.5.3.3).
#include "hevc_sw_int.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

// The sample code is in hevc_sw_pred_tmpl.h, built for 8-bit and for
// 16-bit samples.

static const int8_t intra_angle[35] = {
    0,   0,   32,  26,  21,  17,  13,  9,  5,  2,  0,  -2, -5, -9, -13, -17, -21, -26,
    -32, -26, -21, -17, -13, -9,  -5, -2, 0,  2,  5,  9,  13, 17, 21,  26,  32,
};
static const int16_t inv_angle[35] = {
    0,     0,    0,    0,    0,    0,    0,    0,     0,     0,     0,     -4096, -1638, -910, -630, -482, -390, -315,
    -256, -315, -390, -482, -630, -910, -1638, -4096, 0,     0,     0,     0,     0,     0,    0,    0,    0,
};

static const int8_t luma_filter[4][8] = {
    { 0, 0, 0, 64, 0, 0, 0, 0 },
    { -1, 4, -10, 58, 17, -5, 1, 0 },
    { -1, 4, -11, 40, 40, -11, 4, -1 },
    { 0, 1, -5, 17, 58, -10, 4, -1 },
};
static const int8_t chroma_filter[8][4] = {
    { 0, 64, 0, 0 },    { -2, 58, 10, -2 }, { -4, 54, 16, -2 }, { -6, 46, 28, -4 },
    { -4, 36, 36, -4 }, { -4, 28, 46, -6 }, { -2, 16, 54, -4 }, { -2, 10, 58, -2 },
};

#define BD 8
#include "hevc_sw_pred_tmpl.h"
#undef BD
#define BD 16
#include "hevc_sw_pred_tmpl.h"
#undef BD

void sw_intra_predict(HevcSw *d, int c_idx, int x0, int y0, int log2, int mode)
{
    if (d->hbd)
        intra_predict_16(d, c_idx, x0, y0, log2, mode);
    else
        intra_predict_8(d, c_idx, x0, y0, log2, mode);
}

// ---------------------------------------------------------------------------
// Motion vector prediction

static bool same_motion(const MvField *a, const MvField *b)
{
    if (a->pred != b->pred)
        return false;
    for (int l = 0; l < 2; l++)
        if ((a->pred & (1 << l))
            && (a->ref_idx[l] != b->ref_idx[l] || a->mv[l].x != b->mv[l].x || a->mv[l].y != b->mv[l].y))
            return false;
    return true;
}

// Prediction block availability (6.4.2).
static bool pb_available(HevcSw *d, int x_cb, int y_cb, int n_cb, int x_pb, int y_pb, int w, int h, int part_idx,
                         int xn, int yn)
{
    bool avail;
    if (xn >= x_cb && yn >= y_cb && xn < x_cb + n_cb && yn < y_cb + n_cb) {
        avail = !((w << 1) == n_cb && (h << 1) == n_cb && part_idx == 1 && y_cb + h <= yn && x_cb + w > xn);
    } else {
        avail = sw_available(d, x_pb, y_pb, xn, yn);
    }
    return avail && !(d->bflags[sw_idx4(d, xn, yn)] & BF_INTRA);
}

static Mv scale_mv(Mv mv, int tb_raw, int td_raw)
{
    int td = RT_CLAMP(td_raw, -128, 127), tb = RT_CLAMP(tb_raw, -128, 127);
    if (!td)
        return mv;
    int tx = (16384 + (iabs(td) >> 1)) / td;
    int f = RT_CLAMP((tb * tx + 32) >> 6, -4096, 4095);
    int vx = f * mv.x, vy = f * mv.y;
    Mv r;
    r.x = (int16_t)RT_CLAMP((vx < 0 ? -1 : 1) * ((iabs(vx) + 127) >> 8), -32768, 32767);
    r.y = (int16_t)RT_CLAMP((vy < 0 ? -1 : 1) * ((iabs(vy) + 127) >> 8), -32768, 32767);
    return r;
}

// Collocated motion vector (8.5.3.2.9) from the 16x16 block at (x, y).
static bool col_mv(HevcSw *d, int x, int y, int list, int ref_idx, Mv *out)
{
    const HevcSliceHeader *sh = d->sh;
    int cl = (sh->slice_type == HEVC_SLICE_B && !sh->collocated_from_l0) ? 1 : 0;
    const HevcSwFrame *col_pic = d->si->ref[cl][sh->collocated_ref_idx];
    int32_t col_poc = d->si->ref_poc[cl][sh->collocated_ref_idx];
    if (!col_pic || x >= col_pic->width || y >= col_pic->height)
        return false;
    const HevcColMv *c = &col_pic->col[(y >> 4) * col_pic->col_stride + (x >> 4)];
    if (!c->pred)
        return false;
    int lc;
    if (!(c->pred & PF_L0))
        lc = 1;
    else if (c->pred == PF_L0)
        lc = 0;
    else
        lc = d->no_backward_pred ? list : (sh->collocated_from_l0 ? 1 : 0);
    bool cur_lt = d->si->ref_lt[list][ref_idx], col_lt = (c->lt >> lc) & 1;
    if (cur_lt != col_lt)
        return false;
    int col_diff = col_poc - c->ref_poc[lc];
    int cur_diff = d->poc - d->si->ref_poc[list][ref_idx];
    *out = (cur_lt || col_diff == cur_diff) ? c->mv[lc] : scale_mv(c->mv[lc], cur_diff, col_diff);
    return true;
}

// Temporal luma motion vector prediction (8.5.3.2.8).
static bool temporal_mv(HevcSw *d, int x_pb, int y_pb, int w, int h, int list, int ref_idx, Mv *out)
{
    if (!d->sh->temporal_mvp)
        return false;
    int xbr = x_pb + w, ybr = y_pb + h;
    if ((y_pb >> d->ctb_log2) == (ybr >> d->ctb_log2) && ybr < d->h && xbr < d->w
        && col_mv(d, (xbr >> 4) << 4, (ybr >> 4) << 4, list, ref_idx, out))
        return true;
    int xc = x_pb + (w >> 1), yc = y_pb + (h >> 1);
    return col_mv(d, (xc >> 4) << 4, (yc >> 4) << 4, list, ref_idx, out);
}

void sw_derive_merge(HevcSw *d, int x_cb, int y_cb, int n_cb, int x_pb, int y_pb, int w, int h, int part_idx,
                     int merge_idx, MvField *out)
{
    const HevcSliceHeader *sh = d->sh;
    int orig_w = w, orig_h = h;
    int plevel = d->pps->log2_parallel_merge_level;
    int part_mode = d->part_mode;
    if (plevel > 2 && n_cb == 8) { // all PUs of an 8x8 CU share one merge list
        x_pb = x_cb;
        y_pb = y_cb;
        w = h = n_cb;
        part_idx = 0;
    }
    int max = sh->max_num_merge_cand;
    MvField cand[5];
    int n = 0;

#define SAME_MER(xn, yn) (((x_pb >> plevel) == ((xn) >> plevel)) && ((y_pb >> plevel) == ((yn) >> plevel)))
#define AVAIL(xn, yn) (!SAME_MER(xn, yn) && pb_available(d, x_cb, y_cb, n_cb, x_pb, y_pb, w, h, part_idx, xn, yn))
#define MVF(xn, yn) (&d->mvf[sw_idx4(d, xn, yn)])

    // Spatial candidates (8.5.3.2.3): A1, B1, B0, A0, B2. Pruning compares
    // with a neighbour whenever that neighbour is *available* (availableN),
    // even if it was itself pruned as a candidate (availableFlagN = 0).
    int xa1 = x_pb - 1, ya1 = y_pb + h - 1;
    bool avail_a1 = !(part_idx == 1 && (part_mode == PART_Nx2N || part_mode == PART_nLx2N || part_mode == PART_nRx2N))
                 && AVAIL(xa1, ya1);
    const MvField *ma1 = avail_a1 ? MVF(xa1, ya1) : NULL;
    bool a1 = avail_a1;
    if (a1)
        cand[n++] = *ma1;

    int xb1 = x_pb + w - 1, yb1 = y_pb - 1;
    bool avail_b1 = !(part_idx == 1 && (part_mode == PART_2NxN || part_mode == PART_2NxnU || part_mode == PART_2NxnD))
                 && AVAIL(xb1, yb1);
    const MvField *mb1 = avail_b1 ? MVF(xb1, yb1) : NULL;
    bool b1 = avail_b1 && !(avail_a1 && same_motion(ma1, mb1));
    if (b1)
        cand[n++] = *mb1;

    int xb0 = x_pb + w, yb0 = y_pb - 1;
    bool avail_b0 = AVAIL(xb0, yb0);
    const MvField *mb0 = avail_b0 ? MVF(xb0, yb0) : NULL;
    bool b0 = avail_b0 && !(avail_b1 && same_motion(mb1, mb0));
    if (b0)
        cand[n++] = *mb0;

    int xa0 = x_pb - 1, ya0 = y_pb + h;
    bool avail_a0 = AVAIL(xa0, ya0);
    const MvField *ma0 = avail_a0 ? MVF(xa0, ya0) : NULL;
    bool a0 = avail_a0 && !(avail_a1 && same_motion(ma1, ma0));
    if (a0)
        cand[n++] = *ma0;

    int xb2 = x_pb - 1, yb2 = y_pb - 1;
    bool avail_b2 = AVAIL(xb2, yb2);
    const MvField *mb2 = avail_b2 ? MVF(xb2, yb2) : NULL;
    bool b2 = avail_b2 && !(avail_a1 && same_motion(ma1, mb2)) && !(avail_b1 && same_motion(mb1, mb2))
           && (a0 + a1 + b0 + b1) != 4;
    if (b2)
        cand[n++] = *mb2;
#undef SAME_MER
#undef AVAIL
#undef MVF

    // Temporal candidate with reference index 0.
    if (n < 5) {
        MvField col;
        memset(&col, 0, sizeof(col));
        col.ref_idx[0] = col.ref_idx[1] = -1;
        if (temporal_mv(d, x_pb, y_pb, w, h, 0, 0, &col.mv[0])) {
            col.pred |= PF_L0;
            col.ref_idx[0] = 0;
        }
        if (sh->slice_type == HEVC_SLICE_B && temporal_mv(d, x_pb, y_pb, w, h, 1, 0, &col.mv[1])) {
            col.pred |= PF_L1;
            col.ref_idx[1] = 0;
        }
        if (col.pred)
            cand[n++] = col;
    }
    if (n > max)
        n = max;

    // Combined bi-predictive candidates (8.5.3.2.4).
    if (sh->slice_type == HEVC_SLICE_B && n > 1 && n < max) {
        static const uint8_t l0[12] = { 0, 1, 0, 2, 1, 2, 0, 3, 1, 3, 2, 3 };
        static const uint8_t l1[12] = { 1, 0, 2, 0, 2, 1, 3, 0, 3, 1, 3, 2 };
        int orig = n;
        for (int i = 0; i < orig * (orig - 1) && n < max; i++) {
            const MvField *c0 = &cand[l0[i]], *c1 = &cand[l1[i]];
            if (!(c0->pred & PF_L0) || !(c1->pred & PF_L1))
                continue;
            if (d->si->ref_poc[0][c0->ref_idx[0]] == d->si->ref_poc[1][c1->ref_idx[1]] && c0->mv[0].x == c1->mv[1].x
                && c0->mv[0].y == c1->mv[1].y)
                continue;
            MvField *c = &cand[n++];
            c->mv[0] = c0->mv[0];
            c->ref_idx[0] = c0->ref_idx[0];
            c->mv[1] = c1->mv[1];
            c->ref_idx[1] = c1->ref_idx[1];
            c->pred = PF_BI;
            c->pad = 0;
        }
    }

    // Zero candidates (8.5.3.2.5).
    int num_ref = sh->slice_type == HEVC_SLICE_P ? sh->num_ref_idx[0] : RT_MIN(sh->num_ref_idx[0], sh->num_ref_idx[1]);
    for (int zero = 0; n < max; zero++) {
        MvField *c = &cand[n++];
        memset(c, 0, sizeof(*c));
        c->ref_idx[0] = (int8_t)(zero < num_ref ? zero : 0);
        c->ref_idx[1] = sh->slice_type == HEVC_SLICE_B ? c->ref_idx[0] : -1;
        c->pred = sh->slice_type == HEVC_SLICE_B ? PF_BI : PF_L0;
    }

    *out = cand[merge_idx < n ? merge_idx : 0];
    if (out->pred == PF_BI && orig_w + orig_h == 12) { // no bi-prediction for 8x4 and 4x8
        out->pred = PF_L0;
        out->ref_idx[1] = -1;
        out->mv[1].x = out->mv[1].y = 0;
    }
}

Mv sw_derive_amvp(HevcSw *d, int x_cb, int y_cb, int n_cb, int x_pb, int y_pb, int w, int h, int part_idx, int list,
                  int ref_idx, int mvp_flag)
{
    const SliceInfo *si = d->si;
    int32_t target = si->ref_poc[list][ref_idx];
    bool target_lt = si->ref_lt[list][ref_idx];
    int other = 1 - list;

    // Neighbours A0, A1 and B0, B1, B2 (8.5.3.2.7).
    int xa[2] = { x_pb - 1, x_pb - 1 }, ya[2] = { y_pb + h, y_pb + h - 1 };
    int xb[3] = { x_pb + w, x_pb + w - 1, x_pb - 1 }, yb[3] = { y_pb - 1, y_pb - 1, y_pb - 1 };
    bool avail_a[2], avail_b[3];
    for (int k = 0; k < 2; k++)
        avail_a[k] = pb_available(d, x_cb, y_cb, n_cb, x_pb, y_pb, w, h, part_idx, xa[k], ya[k]);
    for (int k = 0; k < 3; k++)
        avail_b[k] = pb_available(d, x_cb, y_cb, n_cb, x_pb, y_pb, w, h, part_idx, xb[k], yb[k]);
    bool is_scaled = avail_a[0] || avail_a[1];

    // Pass 1: a neighbour that already points at the target picture.
#define SAME_PIC(m, l) (((m)->pred & (1 << (l))) && si->ref_poc[l][(m)->ref_idx[l]] == target)
    // Pass 2: a neighbour whose reference has the same long-term-ness; scaled if both short-term.
#define SAME_LT(m, l) (((m)->pred & (1 << (l))) && si->ref_lt[l][(m)->ref_idx[l]] == target_lt)

    Mv mva = { 0, 0 }, mvb = { 0, 0 };
    bool found_a = false, found_b = false;
    for (int k = 0; k < 2 && !found_a; k++) {
        if (!avail_a[k])
            continue;
        const MvField *m = &d->mvf[sw_idx4(d, xa[k], ya[k])];
        if (SAME_PIC(m, list)) {
            mva = m->mv[list];
            found_a = true;
        } else if (SAME_PIC(m, other)) {
            mva = m->mv[other];
            found_a = true;
        }
    }
    for (int k = 0; k < 2 && !found_a; k++) {
        if (!avail_a[k])
            continue;
        const MvField *m = &d->mvf[sw_idx4(d, xa[k], ya[k])];
        int l = SAME_LT(m, list) ? list : SAME_LT(m, other) ? other : -1;
        if (l < 0)
            continue;
        mva = m->mv[l];
        found_a = true;
        int32_t poc = si->ref_poc[l][m->ref_idx[l]];
        if (!si->ref_lt[l][m->ref_idx[l]] && !target_lt)
            mva = scale_mv(mva, d->poc - target, d->poc - poc);
    }

    for (int k = 0; k < 3 && !found_b; k++) {
        if (!avail_b[k])
            continue;
        const MvField *m = &d->mvf[sw_idx4(d, xb[k], yb[k])];
        if (SAME_PIC(m, list)) {
            mvb = m->mv[list];
            found_b = true;
        } else if (SAME_PIC(m, other)) {
            mvb = m->mv[other];
            found_b = true;
        }
    }
    if (!is_scaled && found_b) {
        mva = mvb;
        found_a = true;
    }
    if (!is_scaled) {
        found_b = false;
        for (int k = 0; k < 3 && !found_b; k++) {
            if (!avail_b[k])
                continue;
            const MvField *m = &d->mvf[sw_idx4(d, xb[k], yb[k])];
            int l = SAME_LT(m, list) ? list : SAME_LT(m, other) ? other : -1;
            if (l < 0)
                continue;
            mvb = m->mv[l];
            found_b = true;
            int32_t poc = si->ref_poc[l][m->ref_idx[l]];
            if (!si->ref_lt[l][m->ref_idx[l]] && !target_lt)
                mvb = scale_mv(mvb, d->poc - target, d->poc - poc);
        }
    }
#undef SAME_PIC
#undef SAME_LT

    Mv cands[3];
    int n = 0;
    bool differ = found_a && found_b && (mva.x != mvb.x || mva.y != mvb.y);
    if (found_a)
        cands[n++] = mva;
    if (found_b && (!found_a || differ))
        cands[n++] = mvb;
    if (!differ && n < 2) {
        Mv col;
        if (temporal_mv(d, x_pb, y_pb, w, h, list, ref_idx, &col))
            cands[n++] = col;
    }
    while (n < 2) {
        cands[n].x = cands[n].y = 0;
        n++;
    }
    return cands[mvp_flag];
}

// ---------------------------------------------------------------------------
// Motion compensation

void sw_motion_compensate(HevcSw *d, int x_pb, int y_pb, int w, int h, const MvField *mv)
{
    const SliceInfo *si = d->si;
    // Frame threading: wait for the reference rows this block reads. Luma
    // reads 4 lines below the integer position, chroma never further.
    for (int l = 0; l < 2; l++) {
        const HevcSwFrame *ref = (mv->pred & (1 << l)) ? si->ref[l][mv->ref_idx[l]] : NULL;
        if (ref)
            sw_wait_row(ref, RT_CLAMP(y_pb + h + 3 + (mv->mv[l].y >> 2), 0, d->h - 1) >> d->ctb_log2);
    }
    if (d->hbd)
        predict_inter_16(d, x_pb, y_pb, w, h, mv);
    else
        predict_inter_8(d, x_pb, y_pb, w, h, mv);
}
