// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw.c - software H.264 decoding: frames, the macroblock layer
// (7.3.5, with SP and SI macroblocks), slice data (7.3.4, in slice groups'
// order, 8.2.2), reference picture lists (8.2.4, for frames and
// fields), the picture driver and frame threading. A field picture is decoded
// as a picture of its own into every other line of its frame (PicView), with
// its own progress for the pictures that refer to it. Syntax elements are in h264_sw_syntax.c,
// prediction in h264_sw_pred.c, transforms in h264_sw_tr.c and deblocking
// in h264_sw_filter.c. Clause numbers refer to ITU-T H.264.
#include "h264_sw_int.h"

// ---------------------------------------------------------------------------
// Frames

static volatile LONG next_frame_id;

bool h264_sw_force_16bit;

H264SwFrame *h264_sw_frame_alloc(const H264Sps *sps)
{
    H264SwFrame *f = rt_alloc(sizeof(*f));
    if (!f)
        return NULL;
    f->width = (int)sps->width;
    f->height = (int)sps->height;
    f->bit_depth[0] = sps->bit_depth_luma;
    f->bit_depth[1] = h264_chroma_depth(sps);
    f->bps = f->bit_depth[0] > 8 || f->bit_depth[1] > 8 || h264_sw_force_16bit ? 2 : 1;
    f->chroma = sps->chroma_format_idc;
    f->interlaced = !sps->frame_mbs_only;
    f->rgb = f->chroma == 3 && sps->matrix_coeffs == 0;
    f->stride[0] = (f->width + 31) & ~31;
    f->stride[1] = f->stride[2] = ((f->chroma == 3 ? f->width : f->width >> 1) + 31) & ~31;
    int ch = f->chroma >= 2 ? f->height : f->height >> 1;
    size_t luma = (size_t)f->stride[0] * f->height * f->bps, chroma = (size_t)f->stride[1] * ch * f->bps;
    f->plane[0] = rt_alloc(luma + 2 * chroma + 64); // SIMD loads may read a few bytes past the last row
    f->out_pitch = f->width * f->bps;
    f->out_uv = rt_alloc((size_t)f->out_pitch * (f->height >> 1));
    if (f->bps == 2 || f->rgb)
        f->out_y = rt_alloc((size_t)f->out_pitch * f->height);
    f->planes = sps->separate_colour_plane ? 3 : 1;
    f->col = rt_alloc((size_t)(f->width >> 2) * (f->height >> 2) * f->planes * sizeof(H264ColMv));
    f->mb_field = rt_alloc((size_t)(f->width >> 4) * (f->height >> 4) * f->planes);
    if (!f->plane[0] || !f->out_uv || ((f->bps == 2 || f->rgb) && !f->out_y) || !f->col || !f->mb_field) {
        h264_sw_frame_free(f);
        return NULL;
    }
    f->plane[1] = f->plane[0] + luma;
    f->plane[2] = f->plane[1] + chroma;
    if (!f->chroma) { // monochrome: chroma of mid-gray, once
        size_t n = (size_t)f->stride[1] * ch * 2;
        if (f->bps == 1) {
            memset(f->plane[1], 128, n);
        } else {
            uint16_t *p = (uint16_t *)f->plane[1], mid = (uint16_t)(1 << (f->bit_depth[1] - 1));
            for (size_t i = 0; i < n; i++)
                p[i] = mid;
        }
    }
    f->progress = f->field_progress[0] = f->field_progress[1] = H264_SW_DONE;
    return f;
}

void h264_sw_frame_free(H264SwFrame *f)
{
    if (!f)
        return;
    rt_free(f->plane[0]);
    rt_free(f->out_y);
    rt_free(f->out_uv);
    rt_free(f->col);
    rt_free(f->mb_field);
    rt_free(f);
}

// The chroma rows that line y of the 4:2:0 picture shown is made of: that row, or (4:2:2, 4:4:4) the two it
// covers, in interlaced video two of its own field (4:2:0 chroma lines alternate between the fields)
static void display_rows(const H264SwFrame *f, int y, int *r0, int *r1)
{
    if (f->chroma < 2) {
        *r0 = *r1 = y;
        return;
    }
    *r0 = f->interlaced ? 4 * (y >> 1) + (y & 1) : 2 * y;
    *r1 = *r0 + (f->interlaced ? 2 : 1);
}

static inline int sample_at(const H264SwFrame *f, int c, int x, int y)
{
    size_t i = (size_t)y * f->stride[c] + x;
    return f->bps == 1 ? f->plane[c][i] : ((const uint16_t *)f->plane[c])[i];
}

// 4:4:4 coded as G, B, R: BT.709 Y, Cb and Cr (full-range coefficients, x 65536), at the luma's depth (B and R
// brought to it); mid is the chroma's zero
static void rgb_to_ycc(const H264SwFrame *f, int x, int y, int *yy, int *cb, int *cr)
{
    int d = f->bit_depth[0] - f->bit_depth[1], g = sample_at(f, 0, x, y);
    int b = d >= 0 ? sample_at(f, 1, x, y) << d : sample_at(f, 1, x, y) >> -d;
    int r = d >= 0 ? sample_at(f, 2, x, y) << d : sample_at(f, 2, x, y) >> -d;
    int v = (13933 * r + 46871 * g + 4732 * b + 32768) >> 16, mid = 1 << (f->bit_depth[0] - 1); // 0.2126, 0.7152, 0.0722
    *yy = v;
    *cb = ((b - v) * 35317 + (mid << 16) + 32768) >> 16; // / 1.8556
    *cr = ((r - v) * 41615 + (mid << 16) + 32768) >> 16; // / 1.5748
}

static void make_display_rgb(H264SwFrame *f)
{
    int s = 16 - f->bit_depth[0], max = (1 << f->bit_depth[0]) - 1, yy, cb, cr;
    for (int y = 0; y < f->height; y++)
        for (int x = 0; x < f->width; x++) {
            rgb_to_ycc(f, x, y, &yy, &cb, &cr);
            if (f->bps == 1)
                f->out_y[(size_t)y * f->out_pitch + x] = (uint8_t)RT_CLAMP(yy, 0, max);
            else
                ((uint16_t *)(f->out_y + (size_t)y * f->out_pitch))[x] = (uint16_t)(RT_CLAMP(yy, 0, max) << s);
        }
    for (int y = 0; y < f->height >> 1; y++) {
        int r[2];
        display_rows(f, y, &r[0], &r[1]);
        for (int x = 0; x < f->width >> 1; x++) {
            int sb = 0, sr = 0;
            for (int k = 0; k < 4; k++) {
                rgb_to_ycc(f, 2 * x + (k & 1), r[k >> 1], &yy, &cb, &cr);
                sb += cb;
                sr += cr;
            }
            sb = RT_CLAMP((sb + 2) >> 2, 0, max);
            sr = RT_CLAMP((sr + 2) >> 2, 0, max);
            if (f->bps == 1) {
                f->out_uv[(size_t)y * f->out_pitch + 2 * x] = (uint8_t)sb;
                f->out_uv[(size_t)y * f->out_pitch + 2 * x + 1] = (uint8_t)sr;
            } else {
                uint16_t *dst = (uint16_t *)(f->out_uv + (size_t)y * f->out_pitch);
                dst[2 * x] = (uint16_t)(sb << s);
                dst[2 * x + 1] = (uint16_t)(sr << s);
            }
        }
    }
}

// The picture as the renderer takes it: NV12, or P010 (samples in the top bits) above 8 bits; 4:2:2 and 4:4:4
// chroma averaged down to 4:2:0.
static void make_display(H264SwFrame *f)
{
    if (f->rgb) {
        make_display_rgb(f);
        return;
    }
    int cw = f->width >> 1, ch = f->height >> 1, full = f->chroma == 3; // (4:4:4: two samples across too)
    if (f->bps == 1) {
        for (int y = 0; y < ch; y++) {
            int r0, r1;
            display_rows(f, y, &r0, &r1);
            const uint8_t *u = f->plane[1] + (size_t)r0 * f->stride[1], *v = f->plane[2] + (size_t)r0 * f->stride[2];
            const uint8_t *u1 = f->plane[1] + (size_t)r1 * f->stride[1], *v1 = f->plane[2] + (size_t)r1 * f->stride[2];
            uint8_t *dst = f->out_uv + (size_t)y * f->out_pitch;
            if (full) {
                for (int x = 0; x < cw; x++) {
                    dst[2 * x] = (uint8_t)((u[2 * x] + u[2 * x + 1] + u1[2 * x] + u1[2 * x + 1] + 2) >> 2);
                    dst[2 * x + 1] = (uint8_t)((v[2 * x] + v[2 * x + 1] + v1[2 * x] + v1[2 * x + 1] + 2) >> 2);
                }
            } else if (r0 == r1) {
                for (int x = 0; x < cw; x++) {
                    dst[2 * x] = u[x];
                    dst[2 * x + 1] = v[x];
                }
            } else {
                for (int x = 0; x < cw; x++) {
                    dst[2 * x] = (uint8_t)((u[x] + u1[x] + 1) >> 1);
                    dst[2 * x + 1] = (uint8_t)((v[x] + v1[x] + 1) >> 1);
                }
            }
        }
        return;
    }
    int sy = 16 - f->bit_depth[0], sc = 16 - f->bit_depth[1];
    for (int y = 0; y < f->height; y++) {
        const uint16_t *s = (const uint16_t *)f->plane[0] + (size_t)y * f->stride[0];
        uint16_t *dst = (uint16_t *)(f->out_y + (size_t)y * f->out_pitch);
        for (int x = 0; x < f->width; x++)
            dst[x] = (uint16_t)(s[x] << sy);
    }
    for (int y = 0; y < ch; y++) {
        int r0, r1;
        display_rows(f, y, &r0, &r1);
        const uint16_t *u = (const uint16_t *)f->plane[1] + (size_t)r0 * f->stride[1];
        const uint16_t *v = (const uint16_t *)f->plane[2] + (size_t)r0 * f->stride[2];
        const uint16_t *u1 = (const uint16_t *)f->plane[1] + (size_t)r1 * f->stride[1];
        const uint16_t *v1 = (const uint16_t *)f->plane[2] + (size_t)r1 * f->stride[2];
        uint16_t *dst = (uint16_t *)(f->out_uv + (size_t)y * f->out_pitch);
        for (int x = 0; x < cw; x++) {
            if (full) {
                dst[2 * x] = (uint16_t)(((u[2 * x] + u[2 * x + 1] + u1[2 * x] + u1[2 * x + 1] + 2) >> 2) << sc);
                dst[2 * x + 1] = (uint16_t)(((v[2 * x] + v[2 * x + 1] + v1[2 * x] + v1[2 * x + 1] + 2) >> 2) << sc);
            } else {
                dst[2 * x] = (uint16_t)(((u[x] + u1[x] + 1) >> 1) << sc);
                dst[2 * x + 1] = (uint16_t)(((v[x] + v1[x] + 1) >> 1) << sc);
            }
        }
    }
}

bool h264_sw_finished(const H264SwFrame *f)
{
    return swpool_finished(&f->progress);
}

void h264_sw_wait(const H264SwFrame *f)
{
    swpool_wait_row(&f->progress, H264_SW_DONE - 1);
}

void h264_sw_end_field(H264SwFrame *f, int structure)
{
    int k = structure == H264_SW_BOTTOM;
    swpool_wait_row(&f->field_progress[k], H264_SW_DONE - 1);
    swpool_set_progress(&f->field_progress[!k], H264_SW_DONE); // (its lines stay as they were)
    make_display(f);
    swpool_set_progress(&f->progress, H264_SW_DONE);
}

// A gray picture without motion stands in for missing references.
static bool ensure_gray(H264Sw *d)
{
    if (d->gray && d->gray->width == d->cur->width && d->gray->height == d->cur->height && d->gray->bps == d->cur->bps
        && d->gray->bit_depth[0] == d->bd[0] && d->gray->bit_depth[1] == d->cur->bit_depth[1]
        && d->gray->chroma == d->cur->chroma)
        return true;
    h264_sw_frame_free(d->gray);
    d->gray = h264_sw_frame_alloc(d->sps);
    if (!d->gray)
        return false;
    H264SwFrame *g = d->gray;
    int ch = g->chroma >= 2 ? g->height : g->height >> 1;
    if (g->bps == 1) {
        memset(g->plane[0], 128, (size_t)g->stride[0] * g->height + (size_t)g->stride[1] * ch * 2);
    } else {
        for (int c = 0; c < 3; c++) {
            uint16_t *p = (uint16_t *)g->plane[c], mid = (uint16_t)(1 << (g->bit_depth[c ? 1 : 0] - 1));
            size_t n = (size_t)g->stride[c] * (c ? ch : g->height);
            for (size_t i = 0; i < n; i++)
                p[i] = mid;
        }
    }
    size_t n = (size_t)(g->width >> 2) * (g->height >> 2) * g->planes;
    for (size_t i = 0; i < n; i++) {
        memset(&g->col[i], 0, sizeof(H264ColMv));
        g->col[i].ref_idx[0] = g->col[i].ref_idx[1] = -1;
    }
    g->id = 0xffffffffu;
    return true;
}

// ---------------------------------------------------------------------------
// Macroblocks

// mbAddrN is available (6.4.8): inside the picture, decoded, and in the current slice.
const MbInfo *h264_mb_at(const H264Sw *d, int mb_x, int mb_y)
{
    if (mb_x < 0 || mb_y < 0 || mb_x >= d->mb_w || mb_y >= d->mb_h)
        return NULL;
    const MbInfo *m = &d->mb[mb_y * d->mb_w + mb_x];
    return m->slice == d->slice_idx ? m : NULL;
}

const MbInfo *h264_nb(const H264Sw *d, int xN, int yN, bool chroma, int *bx, int *by)
{
    int maxw = chroma ? 8 : 16, maxh = chroma ? d->mb_ch : 16, mbx, mby, ym, xw = (xN + maxw) % maxw;
    if (!d->mbaff) {
        mbx = d->mb_x + (xN < 0 ? -1 : xN >= maxw ? 1 : 0);
        mby = d->mb_y + (yN < 0 ? -1 : 0);
        ym = (yN + maxh) % maxh;
    } else { // where the sample lies in the pairs: in frame rows of the pair, then in the pair it falls in
        int py = d->mb_y >> 1, bottom = d->mb_y & 1;
        if (bottom && !d->mb_field && xN >= maxw && yN < 0)
            return NULL; // no C for a bottom frame macroblock (a bottom field one's is the pair above right's)
        int y = d->mb_field ? 2 * yN + bottom : maxh * bottom + yN, qx = d->mb_x + (xN < 0 ? -1 : xN >= maxw ? 1 : 0);
        int qy = py;
        if (y < 0) {
            qy--;
            y += 2 * maxh;
        }
        if (qx < 0 || qx >= d->mb_w || qy < 0)
            return NULL;
        const MbInfo *top = &d->mb[2 * qy * d->mb_w + qx];
        if (top->slice != d->slice_idx)
            return NULL;
        mbx = qx;
        mby = 2 * qy + (top->field ? (y & 1) : y >= maxh);
        ym = top->field ? y >> 1 : y % maxh;
    }
    const MbInfo *m = h264_mb_at(d, mbx, mby);
    if (m) {
        *bx = mbx * (maxw / 4) + xw / 4;
        *by = mby * (maxh / 4) + ym / 4;
    }
    return m;
}

const MbInfo *h264_nb4(const H264Sw *d, int x4, int y4, int *i)
{
    return h264_nb4_row(d, x4, y4, 0, i);
}

const MbInfo *h264_nb4_row(const H264Sw *d, int x4, int y4, int row, int *i)
{
    int rx = x4 - d->mb_x * 4, ry = y4 - d->mb_y * 4, bx, by;
    if (rx >= 0 && rx < 4 && ry >= 0 && ry < 4) {
        *i = idx4(d, x4, y4);
        return d->m;
    }
    const MbInfo *m = h264_nb(d, rx < 0 ? -1 : rx * 4, ry < 0 ? -1 : ry * 4 + row, false, &bx, &by);
    if (m)
        *i = idx4(d, bx, by);
    return m;
}

const H264SwFrame *h264_ref_pic(const H264Sw *d, int list, int ref, int *structure, uint32_t *key)
{
    const SliceInfo *si = d->si;
    if (d->mbaff && d->mb_field) {
        int s = (ref & 1) ? d->mb_parity ^ 3 : d->mb_parity;
        const H264SwFrame *f = si->ref[list][ref >> 1];
        *structure = s;
        *key = ref_key(f->id, s);
        return f;
    }
    *structure = si->ref_struct[list][ref];
    *key = si->ref_key[list][ref];
    return si->ref[list][ref];
}

// The current macroblock's field flag, and with it where its samples are and how many references it has
static void set_mb_field(H264Sw *d, bool field)
{
    d->mb_field = field || d->field;
    d->m->field = d->mb_field;
    int bottom = d->mb_y & 1;
    if (d->mbaff && field) {
        d->mb_parity = bottom ? H264_SW_BOTTOM : H264_SW_TOP;
        d->mbv = plane_view(d->cur, d->mb_parity, d->plane_id);
        d->mb_py = d->mb_y >> 1;
    } else {
        d->mb_parity = d->field ? d->structure : H264_SW_FRAME;
        d->mbv = d->pic;
        d->mb_py = d->mb_y;
    }
    for (int l = 0; l < 2; l++)
        d->nref_mb[l] = d->sh->num_ref_idx[l] << (d->mbaff && field);
    d->scan4 = d->mb_field ? h264_field_scan4x4 : h264_zigzag4x4; // field macroblocks: field scans (8.5.6)
    d->scan8 = d->mb_field ? h264_field_scan8x8 : h264_zigzag8x8;
}

// mb_field_decoding_flag where it isn't coded (7.4.4): the left pair's, else the one above's, else frame
static bool infer_field(const H264Sw *d)
{
    int py = d->mb_y >> 1;
    if (d->mb_x > 0 && d->mb[2 * py * d->mb_w + d->mb_x - 1].slice == d->slice_idx)
        return d->mb[2 * py * d->mb_w + d->mb_x - 1].field;
    if (py > 0 && d->mb[2 * (py - 1) * d->mb_w + d->mb_x].slice == d->slice_idx)
        return d->mb[2 * (py - 1) * d->mb_w + d->mb_x].field;
    return false;
}

static void begin_mb(H264Sw *d, int addr)
{
    d->mb_addr = addr;
    if (d->mbaff) { // pairs in raster order, each top then bottom
        d->mb_x = (addr >> 1) % d->mb_w;
        d->mb_y = 2 * ((addr >> 1) / d->mb_w) + (addr & 1);
    } else {
        d->mb_x = addr % d->mb_w;
        d->mb_y = addr / d->mb_w;
    }
    MbInfo *m = d->m = &d->mb[d->mb_y * d->mb_w + d->mb_x];
    memset(m, 0, sizeof(*m));
    m->slice = (int16_t)d->slice_idx;
    m->qp = (int8_t)d->qp;
    m->spsi = d->sh->slice_type == H264_SLICE_SP || d->sh->slice_type == H264_SLICE_SI;
    // lossless at QP'Y 0 (TransformBypassModeFlag): as far as known; mb_qp_delta may change it
    d->bypass = m->bypass = d->sps->transform_bypass && d->qp + d->qp_off[0] == 0;
    // the field flag: a bottom macroblock's is its pair's; a top one's inferred until it's read
    bool field = false;
    if (d->mbaff)
        field = (d->mb_y & 1) ? d->mb[(d->mb_y - 1) * d->mb_w + d->mb_x].field : infer_field(d);
    set_mb_field(d, field);
    for (int y = 0; y < 4; y++) {
        int i = idx4(d, d->mb_x * 4, d->mb_y * 4 + y);
        memset(&d->nnz[i], 0, 4);
        memset(&d->ipred[i], -1, 4);
        memset(&d->flags4[i], 0, 4);
        memset(&d->mvd[0][i], 0, 4 * 2);
        memset(&d->mvd[1][i], 0, 4 * 2);
    }
    int cw = d->mb_w * 2, cbh = d->mb_ch >> 2;
    for (int c = 0; c < 2; c++)
        for (int y = 0; y < cbh && chroma_sub(d); y++)
            memset(&d->nnz_c[c][(d->mb_y * cbh + y) * cw + d->mb_x * 2], 0, 2);
    for (int c = 0; c < 2 && d->cf == 3; c++)
        for (int y = 0; y < 4; y++)
            memset(&d->nnz3[c][idx4(d, d->mb_x * 4, d->mb_y * 4 + y)], 0, 4);
}

static void set_rect(H264Sw *d, int list, int x4, int y4, int w4, int h4, int ref, Mv mvd)
{
    uint8_t ax = (uint8_t)RT_MIN(iabs(mvd.x), 127), ay = (uint8_t)RT_MIN(iabs(mvd.y), 127);
    for (int y = 0; y < h4; y++)
        for (int x = 0; x < w4; x++) {
            int i = idx4(d, x4 + x, y4 + y);
            d->ref_idx[list][i] = (int8_t)ref;
            d->mvd[list][i][0] = ax;
            d->mvd[list][i][1] = ay;
        }
}

static void no_motion(H264Sw *d)
{
    static const Mv zero = { 0, 0 };
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            int i = idx4(d, d->mb_x * 4 + x, d->mb_y * 4 + y);
            for (int l = 0; l < 2; l++) {
                d->ref_idx[l][i] = -1;
                d->mv[l][i] = zero;
            }
        }
}

// Motion kept for direct prediction by later pictures.
static void store_col(H264Sw *d)
{
    if (!d->field)
        frame_mb_field(d->cur, d->plane_id)[d->mb_y * d->mb_w + d->mb_x] = d->mb_field;
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            int i = idx4(d, d->mb_x * 4 + x, d->mb_y * 4 + y);
            H264ColMv *c = &d->col_out[i];
            for (int l = 0; l < 2; l++) {
                int r = d->ref_idx[l][i], st;
                uint32_t key = 0;
                if (r >= 0)
                    h264_ref_pic(d, l, r, &st, &key);
                c->ref_idx[l] = (int8_t)r;
                c->mv[l] = d->mv[l][i];
                c->ref_id[l] = key;
            }
        }
}

// predIntra4x4PredMode / predIntra8x8PredMode (8.3.1.1, 8.3.2.1) for the
// block whose top-left 4x4 block is at (x4, y4).
static int predicted_intra_mode(const H264Sw *d, int x4, int y4)
{
    int modes[2];
    for (int n = 0; n < 2; n++) {
        int xn = n == 0 ? x4 - 1 : x4, yn = n == 0 ? y4 : y4 - 1, i = 0;
        const MbInfo *m = h264_nb4(d, xn, yn, &i);
        if (!m || (!mb_is_intra(m) && d->pps->constrained_intra_pred))
            return 2; // dcPredModePredictedFlag
        modes[n] = (m->kind == MB_I4x4 || m->kind == MB_I8x8) ? d->ipred[i] : 2;
    }
    return RT_MIN(modes[0], modes[1]);
}

// SP and SI macroblocks (8.6): the prediction (SI: Intra_4x4, block by block), then each block decoded from it and
// the levels
static void reconstruct_sp(H264Sw *d)
{
    const PicView *f = &d->mbv;
    int ls = f->stride[0], lx = d->mb_x * 16, ly = d->mb_py * 16;
    if (d->m->si) {
        for (int blk = 0; blk < 16; blk++) {
            uint8_t *dst = pv_at(f, 0, lx + blk_x(blk) * 4, ly + blk_y(blk) * 4);
            h264_intra_4x4(d, blk, d->intra_modes[blk], dst, ls);
            h264_sp_luma(d, blk, dst, ls);
        }
        h264_intra_chroma(d, d->chroma_mode);
    } else {
        h264_inter_predict(d);
        for (int blk = 0; blk < 16; blk++)
            h264_sp_luma(d, blk, pv_at(f, 0, lx + blk_x(blk) * 4, ly + blk_y(blk) * 4), ls);
    }
    for (int c = 0; c < 2; c++)
        h264_sp_chroma(d, c, pv_at(f, 1 + c, d->mb_x * 8, d->mb_py * 8), f->stride[1 + c]);
    d->coded[0] = d->coded[1] = d->coded[2] = 0;
    d->dc_coded = 0;
}

// Lossless DPCM (8.3.5.1) for an intra prediction mode: 1 down the columns (vertical), 2 across the rows
// (horizontal), 0 none; Intra_4x4, Intra_8x8 and Intra_16x16 modes 0 and 1 are vertical and horizontal
static int dpcm_of(const H264Sw *d, int mode)
{
    return !d->bypass ? 0 : mode == 0 ? 1 : mode == 1 ? 2 : 0;
}

// Lossless 4x4 blocks (or 8x8 ones in the 8x8 transform's place) of component c gathered into one residual of
// w x h and added together, as the DPCM of an Intra_16x16 macroblock, or of chroma, runs across them
static void add_bypass_mb(H264Sw *d, int c, int w, int h, bool t8x8, int dpcm, uint8_t *dst, int stride)
{
    int32_t r[256], *coeff = d->coeff[c];
    for (int b = 0; b < (t8x8 ? 4 : w * h / 16); b++) {
        int bx = t8x8 ? (b & 1) * 8 : c && w == 8 ? (b & 1) * 4 : blk_x(b) * 4; // (4:2:x chroma: raster, 2 wide)
        int by = t8x8 ? (b >> 1) * 8 : c && w == 8 ? (b >> 1) * 4 : blk_y(b) * 4;
        int n = t8x8 ? 8 : 4;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++)
                r[(by + i) * w + bx + j] = coeff[b * n * n + i * n + j];
    }
    memset(coeff, 0, (size_t)w * h * sizeof(int32_t));
    h264_add_bypass(d, c, r, w, h, dpcm, dst, stride);
}

static void reconstruct(H264Sw *d)
{
    MbInfo *m = d->m;
    const PicView *f = &d->mbv;
    int lx = d->mb_x * 16, ly = d->mb_py * 16;
    if (d->sp_mb) {
        reconstruct_sp(d);
        return;
    }
    h264_dequant_dc(d);
    if (!mb_is_intra(m))
        h264_inter_predict(d); // (every component)
    // luma, then 4:4:4's Cb and Cr, which are predicted and coded as luma is
    for (int c = 0; c < (d->cf == 3 ? 3 : 1); c++) {
        d->comp = c;
        int ls = f->stride[c];
        switch (m->kind) {
        case MB_I4x4:
            for (int blk = 0; blk < 16; blk++) {
                uint8_t *dst = pv_at(f, c, lx + blk_x(blk) * 4, ly + blk_y(blk) * 4);
                h264_intra_4x4(d, blk, d->intra_modes[blk], dst, ls);
                if (d->bypass)
                    h264_add_bypass(d, c, &d->coeff[c][blk * 16], 4, 4, dpcm_of(d, d->intra_modes[blk]), dst, ls);
                else if (d->coded[c] & (1 << blk))
                    h264_add_4x4(d, c, &d->coeff[c][blk * 16], dst, ls);
            }
            break;
        case MB_I8x8:
            for (int b8 = 0; b8 < 4; b8++) {
                uint8_t *dst = pv_at(f, c, lx + (b8 & 1) * 8, ly + (b8 >> 1) * 8);
                h264_intra_8x8(d, b8, d->intra_modes[b8], dst, ls);
                if (d->bypass)
                    h264_add_bypass(d, c, &d->coeff[c][b8 * 64], 8, 8, dpcm_of(d, d->intra_modes[b8]), dst, ls);
                else if (d->coded[c] & (0xf << (b8 * 4)))
                    h264_add_8x8(d, c, &d->coeff[c][b8 * 64], dst, ls);
            }
            break;
        default:
            if (m->kind == MB_I16x16)
                h264_intra_16x16(d, d->i16_mode);
            if (d->bypass) { // (an Intra_16x16 macroblock's DPCM runs over all 16 x 16)
                add_bypass_mb(d, c, 16, 16, m->t8x8, m->kind == MB_I16x16 ? dpcm_of(d, d->i16_mode) : 0,
                              pv_at(f, c, lx, ly), ls);
            } else if (m->t8x8) {
                for (int b8 = 0; b8 < 4; b8++)
                    if (d->coded[c] & (0xf << (b8 * 4)))
                        h264_add_8x8(d, c, &d->coeff[c][b8 * 64], pv_at(f, c, lx + (b8 & 1) * 8, ly + (b8 >> 1) * 8), ls);
            } else {
                for (int blk = 0; blk < 16; blk++)
                    if (d->coded[c] & (1 << blk))
                        h264_add_4x4(d, c, &d->coeff[c][blk * 16], pv_at(f, c, lx + blk_x(blk) * 4, ly + blk_y(blk) * 4), ls);
            }
        }
    }
    d->comp = 0;
    if (chroma_sub(d)) {
        if (mb_is_intra(m))
            h264_intra_chroma(d, d->chroma_mode);
        // lossless intra chroma: DPCM over the macroblock's chroma for modes horizontal (1) and vertical (2)
        int dpcm = d->bypass && mb_is_intra(m) ? (d->chroma_mode == 1 ? 2 : d->chroma_mode == 2 ? 1 : 0) : 0;
        for (int c = 0; c < 2; c++) {
            int cs = f->stride[1 + c];
            if (d->bypass) {
                add_bypass_mb(d, 1 + c, 8, d->mb_ch, false, dpcm, pv_at(f, 1 + c, d->mb_x * 8, d->mb_py * d->mb_ch), cs);
                continue;
            }
            for (int blk = 0; blk < 2 * (d->mb_ch >> 2); blk++)
                if (d->coded[1 + c] & (1 << blk))
                    h264_add_4x4(d, 1 + c, &d->coeff[1 + c][blk * 16],
                                 pv_at(f, 1 + c, d->mb_x * 8 + (blk & 1) * 4, d->mb_py * d->mb_ch + (blk >> 1) * 4), cs);
        }
    }
    d->coded[0] = d->coded[1] = d->coded[2] = 0;
}

// I_PCM samples (7.3.5): pcm_sample_luma[256], then pcm_sample_chroma[2 * MbWidthC * MbHeightC] (Cb, then Cr; none
// in monochrome), BitDepthY or BitDepthC bits each; byte-aligned, as their sizes add up to whole bytes. (Data
// partitioning: they and their alignment are partition B's.)
static bool decode_pcm(H264Sw *d)
{
    MbInfo *m = d->m;
    const uint8_t *src;
    int cw = d->mb_cw, nc = d->cf ? cw * d->mb_ch : 0, ch = d->cf ? d->mb_ch : 0; // chroma samples of each component, lines
    size_t bytes = (size_t)(256 * d->bd[0] + 2 * nc * d->bd[1]) / 8;
    if (d->cabac_mode) {
        src = d->cabac.p;
        if ((size_t)(d->cabac.end - src) < bytes)
            return false;
    } else {
        Bits *b = d->dp ? &d->dp_bits[0] : &d->bits;
        if (d->dp && !d->dp_ok[0])
            return false;
        b->pos = (b->pos + 7) & ~(size_t)7;
        if (bits_left(b) < bytes * 8)
            return false;
        src = b->data + (b->pos >> 3);
        b->pos += bytes * 8;
    }
    const PicView *f = &d->mbv;
    if (!d->hbd) {
        for (int y = 0; y < 16; y++)
            memcpy(pv_at(f, 0, d->mb_x * 16, d->mb_py * 16 + y), src + y * 16, 16);
        for (int c = 0; c < 2; c++)
            for (int y = 0; y < ch; y++)
                memcpy(pv_at(f, 1 + c, d->mb_x * cw, d->mb_py * ch + y), src + 256 + c * nc + y * cw, (size_t)cw);
    } else {
        Bits pb;
        bits_init(&pb, src, bytes);
        for (int y = 0; y < 16; y++) {
            uint16_t *row = (uint16_t *)pv_at(f, 0, d->mb_x * 16, d->mb_py * 16 + y);
            for (int x = 0; x < 16; x++)
                row[x] = (uint16_t)bits_u(&pb, d->bd[0]);
        }
        for (int c = 0; c < 2; c++)
            for (int y = 0; y < ch; y++) {
                uint16_t *row = (uint16_t *)pv_at(f, 1 + c, d->mb_x * cw, d->mb_py * ch + y);
                for (int x = 0; x < cw; x++)
                    row[x] = (uint16_t)bits_u(&pb, d->bd[1]);
            }
    }
    if (d->cabac_mode)
        cabac_start(&d->cabac, src + bytes, d->cabac.end);
    m->kind = MB_IPCM;
    m->cbp = 0x2f;
    m->cbf_dc = 7;
    d->prev_qp_delta_nz = false;
    for (int y = 0; y < 4; y++) {
        memset(&d->nnz[idx4(d, d->mb_x * 4, d->mb_y * 4 + y)], 16, 4);
        for (int c = 0; c < 2 && d->cf == 3; c++)
            memset(&d->nnz3[c][idx4(d, d->mb_x * 4, d->mb_y * 4 + y)], 16, 4);
    }
    int ccw = d->mb_w * 2, cbh = d->mb_ch >> 2;
    for (int c = 0; c < 2 && chroma_sub(d); c++)
        for (int y = 0; y < cbh; y++)
            memset(&d->nnz_c[c][(d->mb_y * cbh + y) * ccw + d->mb_x * 2], 16, 2);
    no_motion(d);
    return true;
}

// Sub-macroblock types of B slices (Table 7-18): shape and prediction flags.
static const uint8_t b_sub_shape[13] = { 0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 3, 3, 3 };
static const uint8_t b_sub_pred[13] = { 0, 1, 2, 3, 1, 1, 2, 2, 3, 3, 1, 2, 3 };
// Prediction flags of both partitions of B_X_Y_16x8/8x16 (Table 7-14), by (mb_type - 4) / 2
static const uint8_t b_pair_pred[9][2] = { { 1, 1 }, { 2, 2 }, { 1, 2 }, { 2, 1 }, { 1, 3 }, { 2, 3 }, { 3, 1 }, { 3, 2 }, { 3, 3 } };

static bool parse_inter(H264Sw *d, int t, bool *small_parts)
{
    const H264SliceHeader *sh = d->sh;
    bool b_slice = sh->slice_type == H264_SLICE_B, ref0 = false;
    int mx = d->mb_x * 4, my = d->mb_y * 4;
    *small_parts = false;
    if (b_slice) {
        if (t == 0) { // B_Direct_16x16
            d->m->kind = MB_B_DIRECT;
            for (int k = 0; k < 16; k++)
                d->flags4[idx4(d, mx + (k & 3), my + (k >> 2))] |= F4_DIRECT;
            return true;
        }
        if (t <= 3) {
            d->part = 0;
            d->part_pred[0] = (uint8_t)t;
        } else if (t < 22) {
            d->part = (t - 4) & 1 ? 2 : 1;
            d->part_pred[0] = b_pair_pred[(t - 4) >> 1][0];
            d->part_pred[1] = b_pair_pred[(t - 4) >> 1][1];
        } else if (t == 22) {
            d->part = 3;
        } else {
            return false;
        }
    } else {
        if (t > 4)
            return false;
        d->part = t == 0 ? 0 : t == 1 ? 1 : t == 2 ? 2 : 3;
        d->part_pred[0] = d->part_pred[1] = 1;
        ref0 = t == 4; // P_8x8ref0
    }
    d->m->kind = MB_INTER;
    int nref[2] = { d->nref_mb[0], d->nref_mb[1] };
    static const Mv zero = { 0, 0 };

    if (d->part < 3) {
        int n = d->part == 0 ? 1 : 2;
        for (int l = 0; l < 2; l++)
            for (int p = 0; p < n; p++) {
                int px = mx + (d->part == 2 ? 2 * p : 0), py = my + (d->part == 1 ? 2 * p : 0);
                int pw = d->part == 2 ? 2 : 4, ph = d->part == 1 ? 2 : 4;
                int r = -1;
                if (d->part_pred[p] & (1 << l))
                    r = nref[l] > 1 ? h264_read_ref_idx(d, l, px, py, nref[l]) : 0;
                d->part_ref[l][p] = (int8_t)r;
                set_rect(d, l, px, py, pw, ph, r, zero);
            }
        for (int l = 0; l < 2; l++)
            for (int p = 0; p < n; p++) {
                int px = mx + (d->part == 2 ? 2 * p : 0), py = my + (d->part == 1 ? 2 * p : 0);
                int pw = d->part == 2 ? 2 : 4, ph = d->part == 1 ? 2 : 4;
                d->part_mvd[l][p] = zero;
                if (!(d->part_pred[p] & (1 << l)))
                    continue;
                d->part_mvd[l][p] = h264_read_mvd(d, l, px, py);
                set_rect(d, l, px, py, pw, ph, d->part_ref[l][p], d->part_mvd[l][p]);
            }
        return true;
    }

    // 8x8 partitions (sub_mb_pred, 7.3.5.2)
    for (int b8 = 0; b8 < 4; b8++) {
        int s = h264_read_sub_mb_type(d);
        if (s < 0 || s > (b_slice ? 12 : 3))
            return false;
        d->sub_direct[b8] = b_slice && s == 0;
        d->sub_shape[b8] = b_slice ? b_sub_shape[s] : (uint8_t)s;
        d->part_pred[b8] = b_slice ? b_sub_pred[s] : 1;
        if (d->sub_direct[b8]) {
            for (int k = 0; k < 4; k++)
                d->flags4[idx4(d, mx + (b8 & 1) * 2 + (k & 1), my + (b8 >> 1) * 2 + (k >> 1))] |= F4_DIRECT;
            if (!d->sps->direct_8x8_inference)
                *small_parts = true;
        } else if (d->sub_shape[b8]) {
            *small_parts = true;
        }
    }
    for (int l = 0; l < 2; l++)
        for (int b8 = 0; b8 < 4; b8++) {
            if (d->sub_direct[b8])
                continue;
            int bx = mx + (b8 & 1) * 2, by = my + (b8 >> 1) * 2, r = -1;
            if (d->part_pred[b8] & (1 << l))
                r = nref[l] > 1 && !ref0 ? h264_read_ref_idx(d, l, bx, by, nref[l]) : 0;
            d->part_ref[l][b8] = (int8_t)r;
            set_rect(d, l, bx, by, 2, 2, r, zero);
        }
    static const uint8_t count[4] = { 1, 2, 2, 4 }, width[4] = { 2, 2, 1, 1 }, height[4] = { 2, 1, 2, 1 };
    for (int l = 0; l < 2; l++)
        for (int b8 = 0; b8 < 4; b8++) {
            for (int s = 0; s < 4; s++)
                d->part_mvd[l][b8 * 4 + s] = zero;
            if (d->sub_direct[b8] || !(d->part_pred[b8] & (1 << l)))
                continue;
            int shape = d->sub_shape[b8], w = width[shape], h = height[shape];
            for (int s = 0; s < count[shape]; s++) {
                int sx = mx + (b8 & 1) * 2 + (w == 2 ? 0 : s & 1);
                int sy = my + (b8 >> 1) * 2 + (h == 2 ? 0 : shape == 1 ? s : s >> 1);
                Mv mvd = h264_read_mvd(d, l, sx, sy);
                d->part_mvd[l][b8 * 4 + s] = mvd;
                set_rect(d, l, sx, sy, w, h, d->part_ref[l][b8], mvd);
            }
        }
    return true;
}

static bool parse_and_reconstruct_mb(H264Sw *d);

// The macroblock's residual (7.3.5.3): from the slice data, or (data partitioning) partition B if it is intra, C if
// not. Where that partition is missing, decoded without its residual (as the JM reference decoder does).
static bool read_residual(H264Sw *d)
{
    if (!d->dp)
        return h264_read_residual(d);
    int k = !mb_is_intra(d->m);
    if (!d->dp_ok[k]) {
        d->m->cbp = 0;
        return true;
    }
    Bits a = d->bits;
    d->bits = d->dp_bits[k];
    bool ok = h264_read_residual(d);
    d->dp_bits[k] = d->bits;
    d->bits = a;
    return ok;
}

// A macroblock that fails to decode (a damaged stream) counts as not decoded: neighbours and the deblocking filter
// must not take its half-written motion and modes, some of them left from an earlier picture.
static bool decode_mb(H264Sw *d)
{
    if (parse_and_reconstruct_mb(d))
        return true;
    d->m->slice = -1;
    return false;
}

static bool parse_and_reconstruct_mb(H264Sw *d)
{
    MbInfo *m = d->m;
    const H264SliceHeader *sh = d->sh;
    int st = sh->slice_type, t = h264_read_mb_type(d), itype = -1;
    bool si = false; // SI slices: mb_type 0 is SI, the I types follow (Table 7-12)
    if (st == H264_SLICE_I)
        itype = t;
    else if (st == H264_SLICE_SI)
        si = t == 0, itype = t - 1;
    else if ((st == H264_SLICE_P || st == H264_SLICE_SP) && t >= 5)
        itype = t - 5;
    else if (st == H264_SLICE_B && t >= 23)
        itype = t - 23;
    if (itype > 25 || t < 0)
        return false;
    bool small_parts = false;
    d->sp_mb = si;

    if (itype == 25)
        return decode_pcm(d);
    if (itype >= 0 || si) {
        if (itype == 0 || si) { // I_NxN, or SI (Intra_4x4 prediction, no transform_size_8x8_flag)
            m->t8x8 = !si && d->pps->transform_8x8_mode && h264_read_t8x8(d);
            m->kind = m->t8x8 ? MB_I8x8 : MB_I4x4;
            m->si = si;
            for (int b = 0; b < (m->t8x8 ? 4 : 16); b++) {
                int x4 = d->mb_x * 4 + (m->t8x8 ? (b & 1) * 2 : blk_x(b));
                int y4 = d->mb_y * 4 + (m->t8x8 ? (b >> 1) * 2 : blk_y(b));
                int mode = h264_read_intra_mode(d, predicted_intra_mode(d, x4, y4));
                d->intra_modes[b] = (uint8_t)mode;
                for (int k = 0; k < (m->t8x8 ? 4 : 1); k++)
                    d->ipred[idx4(d, x4 + (k & 1), y4 + (k >> 1))] = (int8_t)mode;
            }
        } else {
            m->kind = MB_I16x16;
            d->i16_mode = (itype - 1) & 3;
            // (monochrome and 4:4:4: no chroma bits, Cb and Cr following the luma ones)
            m->cbp = (uint8_t)((chroma_sub(d) ? ((itype - 1) >> 2) % 3 : 0) << 4 | (itype >= 13 ? 15 : 0));
        }
        d->chroma_mode = chroma_sub(d) ? h264_read_chroma_mode(d) : 0; // (monochrome, 4:4:4: not coded)
        m->chroma_pred_mode = (uint8_t)d->chroma_mode;
        no_motion(d);
    } else if (!parse_inter(d, t, &small_parts)) {
        return false;
    } else {
        d->sp_mb = st == H264_SLICE_SP; // P macroblocks of SP slices
    }

    if (m->kind != MB_I16x16) {
        int cbp = h264_read_cbp(d);
        if (cbp < 0)
            return false;
        m->cbp = (uint8_t)cbp;
        if ((cbp & 15) && d->pps->transform_8x8_mode && !mb_is_intra(m) && !small_parts
            && (m->kind != MB_B_DIRECT || d->sps->direct_8x8_inference))
            m->t8x8 = h264_read_t8x8(d);
        if (m->t8x8 && d->sp_mb)
            return false; // (no profile has both)
    }
    if ((m->cbp & 0x3f) || m->kind == MB_I16x16) {
        int dqp = h264_read_qp_delta(d), off = d->qp_off[0]; // QPY wraps in [-QpBdOffsetY, 51] (7.4.5)
        if (dqp < -(26 + off / 2) || dqp > 25 + off / 2)
            return false;
        d->qp = (d->qp + dqp + 52 + 2 * off) % (52 + off) - off;
        d->prev_qp_delta_nz = dqp != 0;
        m->qp = (int8_t)d->qp;
        d->bypass = m->bypass = d->sps->transform_bypass && d->qp + off == 0;
        if (!read_residual(d))
            return false;
    } else {
        d->prev_qp_delta_nz = false;
    }

    // Motion: direct blocks first (they only depend on other macroblocks), then the coded partitions.
    if (m->kind == MB_B_DIRECT) {
        h264_mvs_direct(d, 0xf);
    } else if (m->kind == MB_INTER) {
        int mask = 0;
        for (int b8 = 0; b8 < 4 && d->part == 3; b8++)
            if (d->sub_direct[b8])
                mask |= 1 << b8;
        if (mask)
            h264_mvs_direct(d, mask);
        h264_mvs_inter(d);
    }
    if (!mb_is_intra(m)) // luma blocks with coefficients, for deblocking
        for (int blk = 0; blk < 16; blk++)
            if (d->coded[0] & (1 << blk))
                d->flags4[idx4(d, d->mb_x * 4 + blk_x(blk), d->mb_y * 4 + blk_y(blk))] |= F4_NZ;
    reconstruct(d);
    return true;
}

static void decode_skip(H264Sw *d)
{
    MbInfo *m = d->m;
    m->skip = true;
    d->prev_qp_delta_nz = false;
    if (d->sh->slice_type == H264_SLICE_B) {
        m->kind = MB_B_DIRECT;
        h264_mvs_direct(d, 0xf);
    } else {
        m->kind = MB_P_SKIP;
        h264_mvs_p_skip(d);
    }
    if (d->sh->slice_type == H264_SLICE_SP) { // P_Skip of an SP slice: decoded from its prediction as SP (no levels)
        d->sp_mb = true;
        reconstruct_sp(d);
        d->sp_mb = false;
        return;
    }
    h264_inter_predict(d);
}

// Rows [0, decoded) are reconstructed: deblock what can be, publish the rows that became final.
static void finish_rows(H264Sw *d, int decoded)
{
    int step = d->mbaff ? 2 : 1; // MBAFF: pair rows (deblocking one changes the lines above it)
    int to = decoded >= d->mb_h ? d->mb_h : decoded - step;
    while (d->rows_deblocked < to) {
        h264_deblock_row(d, d->rows_deblocked);
        d->rows_deblocked += step;
    }
    int final_rows = d->rows_deblocked >= d->mb_h ? d->mb_h : d->rows_deblocked - step;
    if (final_rows > d->rows_published && !d->hold_progress) {
        d->rows_published = final_rows;
        if (d->field) {
            swpool_set_progress(&d->cur->field_progress[d->structure == H264_SW_BOTTOM], final_rows);
        } else { // a field's macroblock row k is lines of frame rows 2k and 2k + 1
            swpool_set_progress(&d->cur->field_progress[0], final_rows >> 1);
            swpool_set_progress(&d->cur->field_progress[1], final_rows >> 1);
            swpool_set_progress(&d->cur->progress, final_rows);
        }
    }
}

static void end_mb(H264Sw *d)
{
    MbInfo *m = d->m;
    for (int c = 0; c < 2; c++) // (I_PCM and lossless macroblocks: from QPY 0, 8.7.2.2)
        m->qpc[c] = (int8_t)h264_chroma_qp(d, m->kind == MB_IPCM || m->bypass ? 0 : m->qp, c);
    store_col(d);
    if (!d->defer_rows && d->mb_x == d->mb_w - 1 && (!d->mbaff || (d->mb_y & 1)))
        finish_rows(d, d->mb_y + 1);
}

// NextMbAddress (8.2.2): the next macroblock of the slice group
static inline int next_mb(const H264Sw *d, int addr)
{
    return d->fmo ? d->mb_next[addr] : addr + 1;
}

// colPic (8.4.1.2.1, Table 8-6) and how its motion lines up with the current picture's (Table 8-8): a field
// picture's is RefPicList1[0], decoded as a field or as part of a frame; a frame's, when RefPicList1[0] was
// decoded as two fields, is the one of them nearer in order count
static void set_colocated(H264Sw *d, const SliceInfo *si)
{
    const H264SwFrame *f = si->ref[1][0];
    size_t half = (size_t)(f->width >> 2) * (f->height >> 3);
    d->col_pic = f;
    if (d->field) {
        d->col_struct = si->ref_struct[1][0];
        d->col_mode = f->fields ? COL_SAME : COL_FRM_TO_FLD;
    } else if (f->fields) {
        int32_t top = f->poc_field[0] - d->poc, bottom = f->poc_field[1] - d->poc;
        d->col_struct = iabs(top) < iabs(bottom) ? H264_SW_TOP : H264_SW_BOTTOM;
        d->col_mode = COL_FLD_TO_FRM;
    } else {
        d->col_struct = H264_SW_FRAME;
        d->col_mode = COL_SAME;
    }
    bool col_field = f->fields && d->col_struct != H264_SW_FRAME;
    d->col_grid = frame_col(f, d->plane_id) + (col_field && d->col_struct == H264_SW_BOTTOM ? half : 0);
    d->col_progress = col_field ? &f->field_progress[d->col_struct == H264_SW_BOTTOM] : &f->progress;
}

// An MBAFF slice (7.3.4): pairs, the field flag coded with a pair's first coded macroblock. A skipped top
// macroblock takes its pair's flag, so the bottom's skip and field flags are read before it is predicted.
static bool decode_slice_mbaff(H264Sw *d, const uint8_t *rbsp, size_t size, int addr, int total)
{
    const H264SliceHeader *sh = d->sh;
    bool intra_slice = h264_slice_is_intra(sh->slice_type), field_read = false, top_skipped = false;
    if (d->cabac_mode) {
        size_t start = (sh->data_bit_offset + 7) >> 3;
        if (start > size)
            return false;
        cabac_start(&d->cabac, rbsp + start, rbsp + size);
        h264_init_cabac(d);
        bool next_known = false, next_skip = false;
        for (;;) {
            if (addr >= total)
                return false;
            bool top = !(addr & 1);
            if (top)
                field_read = false;
            begin_mb(d, addr);
            bool skip = !intra_slice && (!top && next_known ? next_skip : h264_read_mb_skip(d));
            next_known = false;
            if (top && skip) { // the bottom's skip flag (at its place), and its field flag when it's coded
                d->m->skip = true;
                int my = d->mb_y;
                MbInfo *cur = d->m;
                d->mb_y = my + 1;
                d->m = &d->mb[d->mb_y * d->mb_w + d->mb_x];
                memset(d->m, 0, sizeof(*d->m));
                d->m->field = d->mb_field;
                next_skip = h264_read_mb_skip(d);
                d->m->slice = -1;
                d->mb_y = my;
                d->m = cur;
                next_known = true;
                if (!next_skip) {
                    set_mb_field(d, h264_read_mb_field(d));
                    field_read = true;
                }
            }
            if (skip) {
                decode_skip(d);
            } else {
                if (!field_read) {
                    set_mb_field(d, h264_read_mb_field(d));
                    field_read = true;
                }
                if (!decode_mb(d))
                    return false;
            }
            end_mb(d);
            addr = next_mb(d, addr);
            if (top)
                continue; // (no end_of_slice_flag between a pair's macroblocks)
            if (h264_read_end_of_slice(d))
                return true;
            if (d->cabac.p > d->cabac.end + 2)
                return false;
        }
    }
    bits_init(&d->bits, rbsp, size);
    d->bits.pos = sh->data_bit_offset;
    for (;;) {
        if (!intra_slice) {
            uint32_t run = bits_ue(&d->bits);
            if (d->bits.overrun || run > (uint32_t)(total - addr))
                return false;
            for (uint32_t i = 0; i < run; i++) {
                if (addr >= total)
                    return false;
                bool top = !(addr & 1);
                if (top)
                    field_read = false;
                begin_mb(d, addr);
                // a skipped top macroblock whose bottom is coded: that one's field flag comes next
                if (top && i + 1 == run && h264_more_rbsp_data(d)) {
                    set_mb_field(d, bits_u1(&d->bits));
                    field_read = true;
                }
                decode_skip(d);
                end_mb(d);
                top_skipped = top;
                addr = next_mb(d, addr);
            }
            if (run > 0 && !h264_more_rbsp_data(d))
                return true;
        }
        if (addr >= total)
            return false;
        bool top = !(addr & 1);
        if (top) {
            field_read = false;
            top_skipped = false;
        }
        begin_mb(d, addr);
        if (!field_read && (top || top_skipped)) {
            set_mb_field(d, bits_u1(&d->bits));
            field_read = true;
        }
        if (!decode_mb(d))
            return false;
        end_mb(d);
        top_skipped = false;
        addr = next_mb(d, addr);
        if (!h264_more_rbsp_data(d))
            return true;
        if (d->bits.overrun)
            return false;
    }
}

static bool decode_slice(H264Sw *d, int slice_idx, const uint8_t *rbsp, size_t size)
{
    SliceInfo *si = &d->slices[slice_idx];
    d->si = si;
    d->sh = &si->sh;
    d->slice_idx = slice_idx;
    const H264SliceHeader *sh = d->sh;
    d->qp = sh->qp;
    d->prev_qp_delta_nz = false;
    d->cabac_mode = d->pps->cabac;
    d->col_pic = NULL;
    // (a macroblock that failed in the slice before may have left levels: SP decoding takes every coefficient)
    memset(d->coeff, 0, sizeof(d->coeff));
    memset(d->dc, 0, sizeof(d->dc));
    d->coded[0] = d->coded[1] = d->coded[2] = 0;
    d->dc_coded = 0;
    d->sp_mb = false;
    if (sh->slice_type == H264_SLICE_B)
        set_colocated(d, si);
    int total = d->mb_w * d->mb_h, addr = (int)sh->first_mb * (1 + d->mbaff);
    if (d->mbaff)
        return decode_slice_mbaff(d, rbsp, size, addr, total);
    bool intra_slice = h264_slice_is_intra(sh->slice_type);
    if (d->cabac_mode) {
        size_t start = (sh->data_bit_offset + 7) >> 3;
        if (start > size)
            return false;
        cabac_start(&d->cabac, rbsp + start, rbsp + size);
        h264_init_cabac(d);
        for (;;) {
            if (addr >= total)
                return false;
            begin_mb(d, addr);
            if (!intra_slice && h264_read_mb_skip(d))
                decode_skip(d);
            else if (!decode_mb(d))
                return false;
            end_mb(d);
            addr = next_mb(d, addr);
            if (h264_read_end_of_slice(d))
                return true;
            if (d->cabac.p > d->cabac.end + 2)
                return false;
        }
    }
    bits_init(&d->bits, rbsp, size);
    d->bits.pos = sh->data_bit_offset;
    for (;;) {
        if (!intra_slice) {
            uint32_t run = bits_ue(&d->bits);
            if (d->bits.overrun || run > (uint32_t)(total - addr))
                return false;
            for (uint32_t i = 0; i < run; i++) {
                if (addr >= total)
                    return false;
                begin_mb(d, addr);
                decode_skip(d);
                end_mb(d);
                addr = next_mb(d, addr);
            }
            if (run > 0 && !h264_more_rbsp_data(d))
                return true;
        }
        if (addr >= total)
            return false;
        begin_mb(d, addr);
        if (!decode_mb(d))
            return false;
        end_mb(d);
        addr = next_mb(d, addr);
        if (!h264_more_rbsp_data(d))
            return true;
        if (d->bits.overrun)
            return false;
    }
}

// ---------------------------------------------------------------------------
// Reference picture lists (8.2.4)

typedef struct ListCtx {
    const H264Sw *d;
    int32_t picnum[H264_MAX_DPB]; // PicNum or LongTermPicNum
} ListCtx;

static void sort_refs(int *e, int n, const int32_t *key, bool descending)
{
    for (int i = 1; i < n; i++) // insertion sort; at most 16 entries
        for (int j = i; j > 0 && (descending ? key[e[j]] > key[e[j - 1]] : key[e[j]] < key[e[j - 1]]); j--) {
            int t = e[j];
            e[j] = e[j - 1];
            e[j - 1] = t;
        }
}

// An entry of a reference list: a frame store of d->refs, and which of it (the frame or a field)
typedef struct ListEntry {
    int store, structure;
} ListEntry;

// 8.2.4.2.5: the fields of frame stores in order, alternating parity from the current field's; when one parity
// runs out, the rest of the other follow in order
static int alternate_fields(const H264Sw *d, const int *stores, int n, ListEntry *out)
{
    int k = 0, next[2] = { 0, 0 }, want[2] = { d->structure, d->structure ^ 3 }, turn = 0;
    for (;;) {
        int p = turn;
        while (next[p] < n && !(d->refs[stores[next[p]]].fields & want[p]))
            next[p]++;
        if (next[p] >= n) {
            p ^= 1;
            for (; next[p] < n; next[p]++)
                if (d->refs[stores[next[p]]].fields & want[p])
                    out[k++] = (ListEntry){ stores[next[p]], want[p] };
            return k;
        }
        out[k++] = (ListEntry){ stores[next[p]++], want[p] };
        turn ^= 1;
    }
}

// PicOrderCnt of a frame store as the B lists of a field order them: of its reference fields
static int32_t store_poc(const H264SwRef *r)
{
    if (r->fields == H264_SW_FRAME)
        return RT_MIN(r->poc_field[0], r->poc_field[1]);
    return r->poc_field[r->fields == H264_SW_BOTTOM];
}

static bool build_ref_lists(H264Sw *d, SliceInfo *si)
{
    const H264SliceHeader *sh = &si->sh;
    if (h264_slice_is_intra(sh->slice_type))
        return true;
    bool field = d->field;
    uint32_t max_fn = 1u << d->sps->log2_max_frame_num;
    int32_t picnum[H264_MAX_DPB], poc[H264_MAX_DPB]; // FrameNumWrap or LongTermFrameIdx; the store's POC
    int st[H264_MAX_DPB], lt[H264_MAX_DPB], nst = 0, nlt = 0;
    for (int i = 0; i < d->ref_count; i++) {
        const H264SwRef *r = &d->refs[i];
        if (!field && r->fields != H264_SW_FRAME)
            continue; // a frame refers to frames and complementary reference field pairs only
        poc[i] = field ? store_poc(r) : r->poc;
        if (r->long_term) {
            picnum[i] = r->long_term_idx;
            lt[nlt++] = i;
        } else {
            picnum[i] = r->frame_num > d->frame_num ? (int32_t)r->frame_num - (int32_t)max_fn : (int32_t)r->frame_num;
            st[nst++] = i;
        }
    }
    sort_refs(lt, nlt, picnum, false);
    ListEntry init[2][2 * H264_MAX_DPB + 2];
    int len[2] = { 0, 0 };
    int frames[2][H264_MAX_DPB], nf[2] = { 0, 0 }; // short-term frame stores in each list's order
    if (sh->slice_type == H264_SLICE_P || sh->slice_type == H264_SLICE_SP) {
        sort_refs(st, nst, picnum, true);
        memcpy(frames[0], st, (size_t)nst * sizeof(int));
        nf[0] = nst;
    } else {
        int before[H264_MAX_DPB], after[H264_MAX_DPB], nb = 0, na = 0;
        for (int i = 0; i < nst; i++) {
            if (field ? poc[st[i]] <= d->poc : poc[st[i]] < d->poc)
                before[nb++] = st[i];
            else
                after[na++] = st[i];
        }
        sort_refs(before, nb, poc, true);
        sort_refs(after, na, poc, false);
        for (int i = 0; i < nb; i++)
            frames[0][nf[0]++] = before[i];
        for (int i = 0; i < na; i++)
            frames[0][nf[0]++] = after[i];
        for (int i = 0; i < na; i++)
            frames[1][nf[1]++] = after[i];
        for (int i = 0; i < nb; i++)
            frames[1][nf[1]++] = before[i];
    }
    int lists = sh->slice_type == H264_SLICE_B ? 2 : 1;
    for (int l = 0; l < lists; l++) {
        if (field) {
            len[l] = alternate_fields(d, frames[l], nf[l], init[l]);
            len[l] += alternate_fields(d, lt, nlt, init[l] + len[l]);
        } else {
            for (int i = 0; i < nf[l]; i++)
                init[l][len[l]++] = (ListEntry){ frames[l][i], H264_SW_FRAME };
            for (int i = 0; i < nlt; i++)
                init[l][len[l]++] = (ListEntry){ lt[i], H264_SW_FRAME };
        }
    }
    if (sh->slice_type == H264_SLICE_B && len[1] > 1 && len[0] == len[1]
        && !memcmp(init[0], init[1], (size_t)len[0] * sizeof(ListEntry))) {
        ListEntry t = init[1][0];
        init[1][0] = init[1][1];
        init[1][1] = t;
    }

    // Modification (8.2.4.3): field picture numbers are 2 FrameNumWrap + 1 for the current parity, 2 FrameNumWrap
    // for the other (long-term likewise from LongTermFrameIdx)
    int32_t cur_pic_num = field ? 2 * (int32_t)d->frame_num + 1 : (int32_t)d->frame_num;
    int32_t max_pic_num = field ? 2 * (int32_t)max_fn : (int32_t)max_fn;
    for (int l = 0; l < lists; l++) {
        int n = sh->num_ref_idx[l];
        ListEntry list[H264_MAX_REFS + 1];
        for (int i = 0; i <= n; i++)
            list[i] = i < len[l] ? init[l][i] : (ListEntry){ -1, H264_SW_FRAME };
        int32_t pred = cur_pic_num;
        int ref_idx = 0;
        for (int k = 0; k < sh->ref_mod_count[l] && ref_idx < n; k++) {
            const H264RefMod *mod = &sh->ref_mod[l][k];
            bool long_term = mod->idc == 2;
            int32_t num;
            if (!long_term) {
                int32_t abs_diff = (int32_t)mod->value + 1;
                int32_t no_wrap = mod->idc == 0 ? pred - abs_diff : pred + abs_diff;
                if (no_wrap < 0)
                    no_wrap += max_pic_num;
                else if (no_wrap >= max_pic_num)
                    no_wrap -= max_pic_num;
                pred = no_wrap;
                num = no_wrap > cur_pic_num ? no_wrap - max_pic_num : no_wrap;
            } else {
                num = (int32_t)mod->value;
            }
            ListEntry target = { -1, H264_SW_FRAME };
            for (int i = 0; i < d->ref_count && target.store < 0; i++) {
                const H264SwRef *r = &d->refs[i];
                if (r->long_term != long_term || (!field && r->fields != H264_SW_FRAME))
                    continue;
                int32_t base = long_term ? r->long_term_idx
                             : r->frame_num > d->frame_num ? (int32_t)r->frame_num - (int32_t)max_fn : (int32_t)r->frame_num;
                if (!field && base == num)
                    target = (ListEntry){ i, H264_SW_FRAME };
                for (int f = H264_SW_TOP; field && f <= H264_SW_BOTTOM && target.store < 0; f++)
                    if ((r->fields & f) && 2 * base + (f == d->structure) == num)
                        target = (ListEntry){ i, f };
            }
            for (int c = n; c > ref_idx; c--)
                list[c] = list[c - 1];
            list[ref_idx++] = target;
            int m = ref_idx;
            for (int c = ref_idx; c <= n; c++)
                if (!(target.store >= 0 && list[c].store == target.store && list[c].structure == target.structure))
                    list[m++] = list[c];
        }
        for (int i = 0; i < n; i++) {
            ListEntry e = list[i];
            const H264SwRef *r = e.store >= 0 ? &d->refs[e.store] : NULL;
            si->ref_fpoc[l][i][0] = r ? r->poc_field[0] : d->poc - 1;
            si->ref_fpoc[l][i][1] = r ? r->poc_field[1] : d->poc - 1;
            if (r && r->frame) {
                si->ref[l][i] = r->frame;
                si->ref_poc[l][i] = e.structure == H264_SW_FRAME ? r->poc : r->poc_field[e.structure == H264_SW_BOTTOM];
                si->ref_lt[l][i] = r->long_term;
            } else {
                if (!ensure_gray(d))
                    return false;
                si->ref[l][i] = d->gray;
                si->ref_poc[l][i] = r ? r->poc : d->poc - 1;
                si->ref_lt[l][i] = false;
            }
            si->ref_struct[l][i] = (uint8_t)e.structure;
            si->ref_key[l][i] = ref_key(si->ref[l][i]->id, e.structure);
        }
    }

    // Implicit bi-prediction weights (8.4.2.3.1): the current picture's or field's count
    if (sh->slice_type == H264_SLICE_B && d->pps->weighted_bipred_idc == 2) {
        for (int i0 = 0; i0 < sh->num_ref_idx[0]; i0++)
            for (int i1 = 0; i1 < sh->num_ref_idx[1]; i1++) {
                int32_t poc0 = si->ref_poc[0][i0], poc1 = si->ref_poc[1][i1];
                int w1 = 32;
                if (!si->ref_lt[0][i0] && !si->ref_lt[1][i1] && poc1 != poc0) {
                    int tb = RT_CLAMP(d->poc - poc0, -128, 127), td = RT_CLAMP(poc1 - poc0, -128, 127);
                    int tx = (16384 + iabs(td / 2)) / td;
                    int dsf = RT_CLAMP((tb * tx + 32) >> 6, -1024, 1023);
                    if ((dsf >> 2) >= -64 && (dsf >> 2) <= 128)
                        w1 = dsf >> 2;
                }
                si->implicit_w1[i0][i1] = (int16_t)w1;
            }
        if (d->sps->mbaff && !field) // MBAFF field macroblocks: fields of the frame lists, the current field's count
            for (int p = 0; p < 2; p++) {
                int32_t cur = d->cur->poc_field[p];
                for (int i0 = 0; i0 < 2 * sh->num_ref_idx[0] && i0 < 2 * H264_MAX_DPB; i0++)
                    for (int i1 = 0; i1 < 2 * sh->num_ref_idx[1] && i1 < 2 * H264_MAX_DPB; i1++) {
                        int s0 = (i0 & 1) ? p ^ 1 : p, s1 = (i1 & 1) ? p ^ 1 : p;
                        int32_t poc0 = si->ref_fpoc[0][i0 >> 1][s0], poc1 = si->ref_fpoc[1][i1 >> 1][s1];
                        int w1 = 32;
                        if (!si->ref_lt[0][i0 >> 1] && !si->ref_lt[1][i1 >> 1] && poc1 != poc0) {
                            int tb = RT_CLAMP(cur - poc0, -128, 127), td = RT_CLAMP(poc1 - poc0, -128, 127);
                            int tx = (16384 + iabs(td / 2)) / td;
                            int dsf = RT_CLAMP((tb * tx + 32) >> 6, -1024, 1023);
                            if ((dsf >> 2) >= -64 && (dsf >> 2) <= 128)
                                w1 = dsf >> 2;
                        }
                        si->implicit_fw1[p][i0][i1] = (int16_t)w1;
                    }
            }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Picture driver

static void free_grids(H264Sw *d)
{
    rt_free(d->mb);
    for (int l = 0; l < 2; l++) {
        rt_free(d->ref_idx[l]);
        rt_free(d->mv[l]);
        rt_free(d->mvd[l]);
        rt_free(d->nnz_c[l]);
        rt_free(d->nnz3[l]);
        d->ref_idx[l] = NULL;
        d->mv[l] = NULL;
        d->mvd[l] = NULL;
        d->nnz_c[l] = NULL;
        d->nnz3[l] = NULL;
    }
    rt_free(d->nnz);
    rt_free(d->ipred);
    rt_free(d->flags4);
    rt_free(d->sg_map);
    rt_free(d->mb_next);
    d->mb = NULL;
    d->nnz = NULL;
    d->ipred = NULL;
    d->flags4 = NULL;
    d->sg_map = NULL;
    d->mb_next = NULL;
}

// Slice groups (8.2.2): the macroblocks of each in order, as NextMbAddress goes
static bool setup_slice_groups(H264Sw *d, const H264SliceHeader *sh)
{
    d->fmo = d->pps->num_slice_groups > 1;
    if (!d->fmo)
        return true;
    int n = d->mb_w * d->mb_h, last[8];
    if (!h264_slice_group_map(d->sps, d->pps, sh->slice_group_change_cycle, d->field, d->sg_map))
        return false;
    for (int g = 0; g < 8; g++)
        last[g] = -1;
    for (int i = 0; i < n; i++) {
        int g = d->sg_map[i] & 7;
        if (last[g] >= 0)
            d->mb_next[last[g]] = i;
        last[g] = i;
    }
    for (int g = 0; g < 8; g++)
        if (last[g] >= 0)
            d->mb_next[last[g]] = n;
    return true;
}

static bool setup_picture(H264Sw *d, const H264Sps *sps, const H264Pps *pps, const H264SliceHeader *sh)
{
    H264SwFrame *cur = d->cur;
    if ((int)sps->width != cur->width || (int)sps->height != cur->height || sps->bit_depth_luma != cur->bit_depth[0]
        || h264_chroma_depth(sps) != cur->bit_depth[1] || sps->chroma_format_idc != cur->chroma
        || cur->planes != (sps->separate_colour_plane ? 3 : 1))
        return false;
    d->hbd = cur->bps == 2;
    d->bd[0] = sps->bit_depth_luma;
    d->bd[1] = h264_chroma_depth(sps);
    d->cf = sps->separate_colour_plane ? 0 : sps->chroma_format_idc; // ChromaArrayType (separate planes: each as luma)
    d->mb_cw = d->cf == 3 ? 16 : 8;
    d->mb_ch = d->cf >= 2 ? 16 : 8;
    d->csx = d->cf == 3 ? 0 : 1;
    d->csy = d->cf >= 2 ? 0 : 1;
    d->qp_off[0] = 6 * (d->bd[0] - 8);
    d->qp_off[1] = 6 * (d->bd[1] - 8);
    // within 16 bits for 8-bit pictures (8.5.12.1), which the 8x8 transform's SSE2 relies on; 2^(7 + bitDepth) above
    d->coeff_max = d->hbd ? (1 << (7 + RT_MAX(d->bd[0], d->bd[1]))) - 1 : 32767;
    int fh = d->field ? (int)sps->height >> 1 : (int)sps->height;
    bool resize = !d->mb || d->w != (int)sps->width || d->h != fh;
    d->sps = sps;
    d->pps = pps;
    d->w = (int)sps->width;
    d->h = fh;
    d->mb_w = (int)sps->width_mbs;
    d->mb_h = (int)sps->height_mbs >> d->field;
    d->mbaff = sps->mbaff && !d->field;
    d->w4 = d->mb_w * 4;
    d->h4 = d->mb_h * 4;
    if (resize) {
        free_grids(d);
        size_t n4 = (size_t)d->w4 * d->h4, nmb = (size_t)d->mb_w * d->mb_h;
        d->mb = rt_alloc(nmb * sizeof(MbInfo));
        d->nnz = rt_alloc(n4);
        d->ipred = rt_alloc(n4);
        d->flags4 = rt_alloc(n4);
        d->sg_map = rt_alloc(nmb);
        d->mb_next = rt_alloc(nmb * sizeof(int32_t));
        bool ok = d->mb && d->nnz && d->ipred && d->flags4 && d->sg_map && d->mb_next;
        for (int l = 0; l < 2; l++) {
            d->ref_idx[l] = rt_alloc(n4);
            d->mv[l] = rt_alloc(n4 * sizeof(Mv));
            d->mvd[l] = rt_alloc(n4 * 2);
            d->nnz_c[l] = rt_alloc(nmb * 8); // (4:2:2: 2 x 4 blocks per macroblock)
            d->nnz3[l] = rt_alloc(n4);       // (4:4:4's Cb and Cr)
            ok = ok && d->ref_idx[l] && d->mv[l] && d->mvd[l] && d->nnz_c[l] && d->nnz3[l];
        }
        if (!ok)
            return false;
    }
    for (int i = 0; i < d->mb_w * d->mb_h; i++)
        d->mb[i].slice = -1;
    h264_setup_scaling(d);
    d->rows_deblocked = d->rows_published = 0;
    d->any_deblock = false;
    return setup_slice_groups(d, sh);
}

// Slices in an order other than their first macroblocks' (arbitrary slice order, Baseline and Extended profiles):
// rows can't be deblocked as the slices come
static bool slices_out_of_order(const H264SwNal *nals, int n)
{
    uint32_t prev = 0;
    for (int i = 0; i < n; i++) {
        uint8_t buf[16];
        int type = nals[i].size ? nals[i].data[0] & 31 : 0;
        if (nals[i].size < 2 || type == H264_NAL_DPB || type == H264_NAL_DPC) // (partitions B, C: no slice header)
            continue;
        Bits b;
        bits_init(&b, buf, bits_unescape(nals[i].data + 1, RT_MIN(nals[i].size - 1, sizeof(buf)), buf));
        uint32_t first = bits_ue(&b); // first_mb_in_slice
        if (i && first < prev)
            return true;
        prev = first;
    }
    return false;
}


// Data partitioning: the partitions B and C of partition A (sh), the NAL units after it (from `from` on) that name
// its slice_id and colour plane, made ready to read; part_ok says which there are. False if out of memory.
static bool find_partitions(H264Sw *d, const H264Params *ps, const H264SliceHeader *sh, const H264SwNal *nals,
                            int from, int nal_count)
{
    const H264Pps *pps = &ps->pps[sh->pps_id];
    const H264Sps *sps = &ps->sps[pps->sps_id];
    d->dp_ok[0] = d->dp_ok[1] = false;
    for (int j = from; j < nal_count && !(d->dp_ok[0] && d->dp_ok[1]); j++) {
        int type = nals[j].size >= 2 ? nals[j].data[0] & 31 : 0, k = type == H264_NAL_DPC;
        if ((type != H264_NAL_DPB && type != H264_NAL_DPC) || d->dp_ok[k])
            continue;
        uint8_t head[16]; // (the header's few fields)
        H264PartHeader ph;
        if (!h264_parse_part_header(sps, pps, head, bits_unescape(nals[j].data, RT_MIN(nals[j].size, sizeof(head)), head), &ph)
            || ph.slice_id != sh->slice_id || ph.colour_plane_id != sh->colour_plane_id || ph.redundant_pic_cnt)
            continue;
        if (nals[j].size > d->dp_cap[k]) {
            rt_free(d->dp_rbsp[k]);
            d->dp_cap[k] = nals[j].size + 4096;
            d->dp_rbsp[k] = rt_alloc(d->dp_cap[k]);
            if (!d->dp_rbsp[k]) {
                d->dp_cap[k] = 0;
                return false;
            }
        }
        bits_init(&d->dp_bits[k], d->dp_rbsp[k], bits_unescape(nals[j].data, nals[j].size, d->dp_rbsp[k]));
        d->dp_bits[k].pos = ph.data_bit_offset;
        d->dp_ok[k] = true;
    }
    return true;
}

static bool decode_slices(H264Sw *d, const H264Params *ps, int structure, const H264SwNal *nals, int nal_count,
                          int plane, bool *started, bool *ok);

static bool decode_picture(H264Sw *d, const H264Params *ps, int structure, int32_t poc, const int32_t *poc_field,
                           uint32_t frame_num, H264SwFrame *out, bool second_field, const H264SwRef *refs, int ref_count,
                           const H264SwNal *nals, int nal_count)
{
    d->ps = ps;
    d->cur = out;
    d->structure = structure;
    d->field = structure != H264_SW_FRAME;
    d->poc = poc;
    d->frame_num = frame_num;
    d->refs = refs;
    d->ref_count = ref_count;
    d->slice_count = 0;
    d->scan4 = d->field ? h264_field_scan4x4 : h264_zigzag4x4;
    d->scan8 = d->field ? h264_field_scan8x8 : h264_zigzag8x8;
    (void)poc_field, (void)second_field; // (the frame's id, counts and kind were set when it was submitted)
    bool ok = true, started = false;
    // Separate colour planes: the slices of each plane (colour_plane_id) as a monochrome picture of its own in turn,
    // its macroblocks, motion and deblocking its own; the picture is published once all three are done
    int planes = out->planes;
    d->hold_progress = planes > 1;
    for (int plane = 0; plane < planes; plane++) {
        d->plane_id = plane;
        d->pic = plane_view(out, structure, plane);
        // its motion: the frame's 4x4 grid, or a field's half of it
        d->col_out = frame_col(out, plane) + (structure == H264_SW_BOTTOM ? (size_t)(out->width >> 2) * (out->height >> 3) : 0);
        if (started) { // the next plane: no macroblocks decoded yet, rows to deblock again
            for (int i = 0; i < d->mb_w * d->mb_h; i++)
                d->mb[i].slice = -1;
            d->rows_deblocked = 0;
        }
        if (!decode_slices(d, ps, structure, nals, nal_count, plane, &started, &ok))
            return false;
        if (started && plane + 1 < planes)
            finish_rows(d, d->mb_h); // (this plane deblocked; held from the pictures that wait for it)
    }
    if (!started)
        return false;
    d->hold_progress = false;
    finish_rows(d, d->mb_h);
    return ok;
}

// The picture's slices of colour plane `plane` (0 without separate planes), the first setting the picture up;
// false if the picture can't be decoded at all, *ok false if a slice failed
static bool decode_slices(H264Sw *d, const H264Params *ps, int structure, const H264SwNal *nals, int nal_count,
                          int plane, bool *started, bool *ok)
{
    for (int i = 0; i < nal_count; i++) {
        int type = nals[i].size ? nals[i].data[0] & 31 : 0;
        if (type == H264_NAL_DPB || type == H264_NAL_DPC)
            continue; // (read with their partition A)
        if (nals[i].size > d->rbsp_cap) {
            rt_free(d->rbsp);
            d->rbsp_cap = nals[i].size + 4096;
            d->rbsp = rt_alloc(d->rbsp_cap);
            if (!d->rbsp)
                return false;
        }
        size_t n = bits_unescape(nals[i].data, nals[i].size, d->rbsp);
        if (d->slice_count == d->slice_cap) {
            d->slice_cap = d->slice_cap ? d->slice_cap * 2 : 8;
            SliceInfo *grown = rt_alloc((size_t)d->slice_cap * sizeof(SliceInfo));
            if (!grown)
                return false;
            if (d->slices)
                memcpy(grown, d->slices, (size_t)d->slice_count * sizeof(SliceInfo));
            rt_free(d->slices);
            d->slices = grown;
        }
        SliceInfo *si = &d->slices[d->slice_count];
        memset(si, 0, sizeof(*si));
        if (!h264_parse_slice_header(ps, d->rbsp, n, &si->sh)) {
            *ok = false;
            continue;
        }
        if (si->sh.redundant_pic_cnt || si->sh.colour_plane_id != plane)
            continue;
        const H264Pps *pps = &ps->pps[si->sh.pps_id];
        const H264Sps *sps = &ps->sps[pps->sps_id];
        bool sp = si->sh.slice_type == H264_SLICE_SP || si->sh.slice_type == H264_SLICE_SI;
        if ((sp && (pps->cabac || sps->chroma_format_idc != 1 || sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8))
            || si->sh.field_pic != d->field || (d->field && si->sh.bottom_field != (structure == H264_SW_BOTTOM))) {
            *ok = false; // (SP and SI slices: only the Extended profile has them, 8-bit 4:2:0 CAVLC)
            continue;
        }
        if (!*started) {
            if (!setup_picture(d, sps, pps, &si->sh))
                return false;
            d->defer_rows = d->fmo || d->cur->planes > 1 || slices_out_of_order(nals, nal_count);
            *started = true;
        }
        if (!build_ref_lists(d, si)) {
            *ok = false;
            continue;
        }
        if (si->sh.disable_deblocking_filter_idc != 1)
            d->any_deblock = true;
        d->dp = si->sh.nal_type == H264_NAL_DPA;
        d->dp_cip = d->dp && pps->constrained_intra_pred;
        if (d->dp && !find_partitions(d, ps, &si->sh, nals, i + 1, nal_count))
            return false;
        int idx = d->slice_count++;
        if (!decode_slice(d, idx, d->rbsp, n))
            *ok = false;
    }
    return true;
}

static H264Sw *context_create(void)
{
    return rt_alloc(sizeof(H264Sw));
}

static void context_destroy(H264Sw *d)
{
    if (!d)
        return;
    free_grids(d);
    rt_free(d->slices);
    rt_free(d->rbsp);
    rt_free(d->dp_rbsp[0]);
    rt_free(d->dp_rbsp[1]);
    h264_sw_frame_free(d->gray);
    rt_free(d);
}

// ---------------------------------------------------------------------------
// Frame threading (swpool.c): each worker owns a context and a private copy
// of its picture.

typedef struct Job {
    H264Sw *ctx;
    H264Params *ps;
    int structure;
    bool second_field;
    int32_t poc_field[2];
    int32_t poc;
    uint32_t frame_num;
    H264SwFrame *out;
    H264SwRef refs[H264_MAX_DPB];
    int ref_count;
    H264SwNal *nals;
    int nal_count, nal_cap;
    uint8_t *data;
    size_t data_cap;
    bool display;
    void (*done)(void *user, int tag);
    void *user;
    int tag;
} Job;

static void *make_job(void)
{
    Job *j = rt_alloc(sizeof(*j));
    if (!j)
        return NULL;
    j->ctx = context_create();
    j->ps = rt_alloc(sizeof(H264Params));
    if (!j->ctx || !j->ps) {
        context_destroy(j->ctx);
        rt_free(j->ps);
        rt_free(j);
        return NULL;
    }
    return j;
}

static void free_job(void *state)
{
    Job *j = state;
    context_destroy(j->ctx);
    h264_params_free(j->ps);
    rt_free(j->ps);
    rt_free(j->nals);
    rt_free(j->data);
    rt_free(j);
}

static volatile LONG errors_logged;

static void run_job(void *state)
{
    Job *j = state;
    if (!decode_picture(j->ctx, j->ps, j->structure, j->poc, j->poc_field, j->frame_num, j->out, j->second_field,
                        j->refs, j->ref_count, j->nals, j->nal_count)
        && InterlockedIncrement(&errors_logged) <= 5)
        rt_log("h264: software decode of POC %d had errors", j->poc);
    bool whole = j->structure == H264_SW_FRAME || j->second_field;
    if (j->structure != H264_SW_FRAME) {
        int k = j->structure == H264_SW_BOTTOM;
        swpool_set_progress(&j->out->field_progress[k], H264_SW_DONE);
        if (whole) // the other field may still be decoding on another thread
            swpool_wait_row(&j->out->field_progress[!k], H264_SW_DONE - 1);
    } else {
        swpool_set_progress(&j->out->field_progress[0], H264_SW_DONE);
        swpool_set_progress(&j->out->field_progress[1], H264_SW_DONE);
    }
    if (whole) {
        if (j->display)
            make_display(j->out);
        swpool_set_progress(&j->out->progress, H264_SW_DONE);
    }
    if (j->done)
        j->done(j->user, j->tag);
}

H264SwDecoder *h264_sw_create(int threads)
{
    if (!h264_syntax_init())
        return NULL;
    return (H264SwDecoder *)swpool_create(threads, make_job, free_job, run_job);
}

void h264_sw_destroy(H264SwDecoder *dec)
{
    swpool_destroy((SwPool *)dec);
}

int h264_sw_threads(const H264SwDecoder *dec)
{
    return swpool_threads((const SwPool *)dec);
}

bool h264_sw_worker_idle(H264SwDecoder *dec)
{
    return swpool_worker_idle((SwPool *)dec);
}

static bool take_picture(Job *j, const H264SwPicture *pic)
{
    j->poc = pic->poc;
    j->structure = pic->structure ? pic->structure : H264_SW_FRAME;
    j->second_field = pic->second_field;
    j->poc_field[0] = pic->poc_field[0];
    j->poc_field[1] = pic->poc_field[1];
    j->frame_num = pic->frame_num;
    j->out = pic->out;
    j->display = pic->display;
    j->done = pic->done;
    j->user = pic->user;
    j->tag = pic->tag;
    j->ref_count = RT_MIN(pic->ref_count, H264_MAX_DPB);
    memcpy(j->refs, pic->refs, (size_t)j->ref_count * sizeof(H264SwRef));
    j->nal_count = 0;
    const H264Pps *pps = &pic->ps->pps[pic->pps_id];
    if (!h264_pps_copy(&j->ps->pps[pic->pps_id], pps))
        return false;
    j->ps->sps[pps->sps_id] = pic->ps->sps[pps->sps_id];
    size_t total = 0;
    for (int i = 0; i < pic->nal_count; i++)
        total += pic->nals[i].size;
    if (total > j->data_cap) {
        rt_free(j->data);
        j->data_cap = total + total / 2;
        j->data = rt_alloc(j->data_cap);
        if (!j->data) {
            j->data_cap = 0;
            return false;
        }
    }
    if (pic->nal_count > j->nal_cap) {
        rt_free(j->nals);
        j->nal_cap = pic->nal_count + 16;
        j->nals = rt_alloc((size_t)j->nal_cap * sizeof(H264SwNal));
        if (!j->nals) {
            j->nal_cap = 0;
            return false;
        }
    }
    uint8_t *p = j->data;
    for (int i = 0; i < pic->nal_count; i++) {
        memcpy(p, pic->nals[i].data, pic->nals[i].size);
        j->nals[i].data = p;
        j->nals[i].size = pic->nals[i].size;
        p += pic->nals[i].size;
    }
    j->nal_count = pic->nal_count;
    return true;
}

void h264_sw_submit(H264SwDecoder *dec, const H264SwPicture *pic)
{
    Job *j = swpool_begin((SwPool *)dec);
    int structure = pic->structure ? pic->structure : H264_SW_FRAME;
    // What later pictures read of this one, set now (in decoding order) as their jobs may run before its own: its
    // id (a second field keeps its frame's: references to either field name it), counts and kind
    H264SwFrame *out = pic->out;
    if (!pic->second_field)
        out->id = (uint32_t)InterlockedIncrement(&next_frame_id);
    out->poc_field[0] = pic->poc_field[0];
    out->poc_field[1] = pic->poc_field[1];
    out->poc = structure != H264_SW_FRAME && !pic->second_field ? pic->poc
             : RT_MIN(pic->poc_field[0], pic->poc_field[1]);
    out->fields = structure != H264_SW_FRAME;
    __atomic_store_n(&pic->out->progress, 0, __ATOMIC_RELEASE); // (a frame's fields: until its second is done)
    if (structure & H264_SW_TOP)
        __atomic_store_n(&pic->out->field_progress[0], 0, __ATOMIC_RELEASE);
    if (structure & H264_SW_BOTTOM)
        __atomic_store_n(&pic->out->field_progress[1], 0, __ATOMIC_RELEASE);
    if (!take_picture(j, pic))
        rt_log("h264: out of memory for a picture");
    swpool_commit((SwPool *)dec, j);
}
