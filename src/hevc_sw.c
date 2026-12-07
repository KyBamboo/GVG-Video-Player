// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw.c - software HEVC decoding: CABAC, coding tree syntax, QP, and
// the per-picture driver. Prediction, transforms and loop filters live in
// hevc_sw_pred.c, hevc_sw_tr.c and hevc_sw_filter.c. Clause numbers refer to
// ITU-T H.265.
#include "hevc_sw_int.h"
#include "bits.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

// ---------------------------------------------------------------------------
// Tables

// initValue per context variable for initType 0 (I), 1 and 2 (9.3.2.2).
// Order matches the CTX_* enum. 154 marks contexts unused by that initType.
static const uint8_t init_values[3][NUM_CTX] = {
    {
        153,                                          // sao_merge_left/up_flag
        200,                                          // sao_type_idx
        139, 141, 157,                                // split_cu_flag
        154,                                          // cu_transquant_bypass_flag
        154, 154, 154,                                // cu_skip_flag
        154,                                          // pred_mode_flag
        184, 154, 154, 154,                           // part_mode
        184,                                          // prev_intra_luma_pred_flag
        63,                                           // intra_chroma_pred_mode
        154,                                          // rqt_root_cbf
        154,                                          // merge_flag
        154,                                          // merge_idx
        154, 154, 154, 154, 154,                      // inter_pred_idc
        154, 154,                                     // ref_idx_lX
        154,                                          // mvp_lX_flag
        153, 138, 138,                                // split_transform_flag
        111, 141,                                     // cbf_luma
        94, 138, 182, 154, 154,                       // cbf_cb, cbf_cr
        154,                                          // abs_mvd_greater0_flag
        154,                                          // abs_mvd_greater1_flag
        154, 154,                                     // cu_qp_delta_abs
        139, 139,                                     // transform_skip_flag
        110, 110, 124, 125, 140, 153, 125, 127, 140, // last_sig_coeff_x_prefix
        109, 111, 143, 127, 111, 79, 108, 123, 63,
        110, 110, 124, 125, 140, 153, 125, 127, 140, // last_sig_coeff_y_prefix
        109, 111, 143, 127, 111, 79, 108, 123, 63,
        91, 171, 134, 141,                            // coded_sub_block_flag
        111, 111, 125, 110, 110, 94, 124, 108, 124, 107, 125, 141, 179, 153, // sig_coeff_flag
        125, 107, 125, 141, 179, 153, 125, 107, 125, 141, 179, 153, 125, 140,
        139, 182, 182, 152, 136, 152, 136, 153, 136, 139, 111, 136, 139, 111,
        140, 92, 137, 138, 140, 152, 138, 139, 153, 74, 149, 92, // coeff_abs_level_greater1_flag
        139, 107, 122, 152, 140, 179, 166, 182, 140, 227, 122, 197,
        138, 153, 136, 167, 152, 152, // coeff_abs_level_greater2_flag
        141, 111,                     // sig_coeff_flag, transform skip (range extensions)
        154, 154, 154, 154,           // explicit_rdpcm_flag, explicit_rdpcm_dir_flag (inter only)
        154, 154, 154, 154, 154, 154, 154, 154, 154, 154, // log2_res_scale_abs_plus1, res_scale_sign_flag
        154, 154,                     // cu_chroma_qp_offset_flag, cu_chroma_qp_offset_idx
    },
    {
        153,
        185,
        107, 139, 126,
        154,
        197, 185, 201,
        149,
        154, 139, 154, 154,
        154,
        152,
        79,
        110,
        122,
        95, 79, 63, 31, 31,
        153, 153,
        168,
        124, 138, 94,
        153, 111,
        149, 107, 167, 154, 154,
        140,
        198,
        154, 154,
        139, 139,
        125, 110, 94, 110, 95, 79, 125, 111, 110,
        78, 110, 111, 111, 95, 94, 108, 123, 108,
        125, 110, 94, 110, 95, 79, 125, 111, 110,
        78, 110, 111, 111, 95, 94, 108, 123, 108,
        121, 140, 61, 154,
        155, 154, 139, 153, 139, 123, 123, 63, 153, 166, 183, 140, 136, 153,
        154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 170,
        153, 123, 123, 107, 121, 107, 121, 167, 151, 183, 140, 151, 183, 140,
        154, 196, 196, 167, 154, 152, 167, 182, 182, 134, 149, 136,
        153, 121, 136, 137, 169, 194, 166, 167, 154, 167, 137, 182,
        107, 167, 91, 122, 107, 167,
        140, 140,
        139, 139, 139, 139,
        154, 154, 154, 154, 154, 154, 154, 154, 154, 154,
        154, 154,
    },
    {
        153,
        160,
        107, 139, 126,
        154,
        197, 185, 201,
        134,
        154, 139, 154, 154,
        183,
        152,
        79,
        154,
        137,
        95, 79, 63, 31, 31,
        153, 153,
        168,
        224, 167, 122,
        153, 111,
        149, 92, 167, 154, 154,
        169,
        198,
        154, 154,
        139, 139,
        125, 110, 124, 110, 95, 94, 125, 111, 111,
        79, 125, 126, 111, 111, 79, 108, 123, 93,
        125, 110, 124, 110, 95, 94, 125, 111, 111,
        79, 125, 126, 111, 111, 79, 108, 123, 93,
        121, 140, 61, 154,
        170, 154, 139, 153, 139, 123, 123, 63, 124, 166, 183, 140, 136, 153,
        154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 170,
        153, 138, 138, 122, 121, 122, 121, 167, 151, 183, 140, 151, 183, 140,
        154, 196, 167, 167, 154, 152, 167, 182, 182, 134, 149, 136,
        153, 121, 136, 122, 169, 208, 166, 167, 154, 152, 167, 182,
        107, 167, 91, 107, 107, 167,
        140, 140,
        139, 139, 139, 139,
        154, 154, 154, 154, 154, 154, 154, 154, 154, 154,
        154, 154,
    },
};

// sig_coeff_flag context index (9.3.4.2.5) for every case, precomputed:
// [log2 size - 2][chroma][scanIdx][prevCsbf][first sub-block][position in sub-block]
static uint8_t sig_ctx_table[4][2][3][4][2][16];
static const uint8_t ctx_idx_map_4x4[16] = { 0, 1, 4, 5, 2, 3, 4, 5, 6, 6, 8, 8, 7, 7, 8, 8 };

// ScanOrder[log2 size][scanIdx][pos] = (x, y) for 1x1..8x8 blocks (6.5.3-6.5.5).
uint8_t sw_scan_order[4][3][64][2];
static bool scan_ready;

static void init_scans(void)
{
    if (scan_ready)
        return;
    for (int log2 = 0; log2 < 4; log2++) {
        int size = 1 << log2, i = 0, x = 0, y = 0;
        while (i < size * size) { // up-right diagonal
            while (y >= 0) {
                if (x < size && y < size) {
                    sw_scan_order[log2][0][i][0] = (uint8_t)x;
                    sw_scan_order[log2][0][i][1] = (uint8_t)y;
                    i++;
                }
                y--;
                x++;
            }
            y = x;
            x = 0;
        }
        for (i = 0; i < size * size; i++) {
            sw_scan_order[log2][1][i][0] = (uint8_t)(i % size); // horizontal
            sw_scan_order[log2][1][i][1] = (uint8_t)(i / size);
            sw_scan_order[log2][2][i][0] = (uint8_t)(i / size); // vertical
            sw_scan_order[log2][2][i][1] = (uint8_t)(i % size);
        }
    }
    for (int lg = 2; lg <= 5; lg++)
        for (int chroma = 0; chroma < 2; chroma++)
            for (int scan = 0; scan < 3; scan++)
                for (int prev = 0; prev < 4; prev++)
                    for (int first = 0; first < 2; first++)
                        for (int n = 0; n < 16; n++) {
                            int xp = sw_scan_order[2][scan][n][0], yp = sw_scan_order[2][scan][n][1], ctx;
                            if (lg == 2) {
                                ctx = ctx_idx_map_4x4[(yp << 2) + xp];
                            } else if (first && xp + yp == 0) {
                                ctx = 0;
                            } else {
                                if (prev == 0)
                                    ctx = (xp + yp == 0) ? 2 : (xp + yp < 3) ? 1 : 0;
                                else if (prev == 1)
                                    ctx = yp == 0 ? 2 : yp == 1 ? 1 : 0;
                                else if (prev == 2)
                                    ctx = xp == 0 ? 2 : xp == 1 ? 1 : 0;
                                else
                                    ctx = 2;
                                if (!chroma) {
                                    if (!first)
                                        ctx += 3;
                                    ctx += lg == 3 ? (scan == 0 ? 9 : 15) : 21;
                                } else {
                                    ctx += lg == 3 ? 9 : 12;
                                }
                            }
                            sig_ctx_table[lg - 2][chroma][scan][prev][first][n] = (uint8_t)(ctx + (chroma ? 27 : 0));
                        }
    scan_ready = true;
}

// ---------------------------------------------------------------------------
// CABAC arithmetic decoder (9.3.4.3): the engine is in cabac.h

static inline __attribute__((always_inline)) int decode_bin(HevcSw *d, int ctx_idx)
{
    return cabac_bin(&d->cabac, &d->ctx[ctx_idx]);
}

static inline __attribute__((always_inline)) int decode_bypass(HevcSw *d)
{
    return cabac_bypass(&d->cabac);
}

static uint32_t decode_bypass_bits(HevcSw *d, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = (v << 1) | (uint32_t)decode_bypass(d);
    return v;
}

static int decode_terminate(HevcSw *d)
{
    return cabac_terminate(&d->cabac);
}

// Context initialisation (9.3.2.2).
static void init_contexts(HevcSw *d)
{
    const HevcSliceHeader *sh = d->sh;
    int type = sh->slice_type == HEVC_SLICE_I ? 0 : sh->slice_type == HEVC_SLICE_P ? (sh->cabac_init ? 2 : 1)
                                                                                    : (sh->cabac_init ? 1 : 2);
    for (int i = 0; i < NUM_CTX; i++) {
        int v = init_values[type][i];
        cabac_init_context(&d->ctx[i], (v >> 4) * 5 - 45, ((v & 15) << 3) - 16, sh->qp);
    }
    memset(d->stat_coeff, 0, sizeof(d->stat_coeff)); // StatCoeff starts with the contexts (9.3.2.2)
}

// Exp-Golomb of order k in bypass bins (9.3.3.3).
static uint32_t decode_egk(HevcSw *d, int k)
{
    uint32_t v = 0;
    while (k < 31 && decode_bypass(d)) {
        v += 1u << k;
        k++;
    }
    return v + decode_bypass_bits(d, k);
}

// ---------------------------------------------------------------------------
// Frames

HevcSwFrame *hevc_sw_frame_alloc(const HevcSps *sps)
{
    HevcSwFrame *f = rt_alloc(sizeof(*f));
    if (!f)
        return NULL;
    f->width = (int)sps->width;
    f->height = (int)sps->height;
    f->bit_depth[0] = sps->bit_depth_luma;
    f->bit_depth[1] = sps->bit_depth_chroma;
    f->bps = sps->bit_depth_luma > 8 || sps->bit_depth_chroma > 8 ? 2 : 1;
    f->chroma = sps->chroma_format_idc;
    f->sx = f->chroma == 3 ? 0 : 1;
    f->sy = f->chroma <= 1 ? 1 : 0;
    f->rgb = f->chroma == 3 && sps->matrix_coeffs == 0;
    f->stride[0] = (f->width + 31) & ~31;
    f->stride[1] = f->stride[2] = ((f->width >> f->sx) + 31) & ~31;
    int ch = f->height >> f->sy;
    size_t luma = (size_t)f->stride[0] * f->height * f->bps, chroma = (size_t)f->stride[1] * ch * f->bps;
    f->plane[0] = rt_alloc(luma + 2 * chroma + 64); // SIMD loads may read a little past the last row
    f->col_stride = (f->width + 15) >> 4;
    f->col = rt_alloc((size_t)f->col_stride * ((f->height + 15) >> 4) * sizeof(HevcColMv));
    f->out_pitch = f->width * f->bps;
    f->out_uv = rt_alloc((size_t)f->out_pitch * (f->height >> 1));
    if (f->bps == 2 || f->rgb)
        f->out_y = rt_alloc((size_t)f->out_pitch * f->height);
    if (!f->plane[0] || !f->col || !f->out_uv || ((f->bps == 2 || f->rgb) && !f->out_y)) {
        hevc_sw_frame_free(f);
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
    f->progress = HEVC_SW_DONE;
    return f;
}

void hevc_sw_frame_free(HevcSwFrame *f)
{
    if (!f)
        return;
    rt_free(f->plane[0]);
    rt_free(f->col);
    rt_free(f->out_y);
    rt_free(f->out_uv);
    rt_free(f);
}

static inline int sample_at(const HevcSwFrame *f, int c, int x, int y)
{
    size_t i = (size_t)y * f->stride[c] + x;
    return f->bps == 1 ? f->plane[c][i] : ((const uint16_t *)f->plane[c])[i];
}

// 4:4:4 coded as G, B, R: BT.709 Y, Cb and Cr (full-range coefficients, x 65536) at the luma's depth (B and R
// brought to it); mid is the chroma's zero.
static void rgb_to_ycc(const HevcSwFrame *f, int x, int y, int *yy, int *cb, int *cr)
{
    int d = f->bit_depth[0] - f->bit_depth[1], g = sample_at(f, 0, x, y);
    int b = d >= 0 ? sample_at(f, 1, x, y) << d : sample_at(f, 1, x, y) >> -d;
    int r = d >= 0 ? sample_at(f, 2, x, y) << d : sample_at(f, 2, x, y) >> -d;
    int v = (int)((13933LL * r + 46871LL * g + 4732LL * b + 32768) >> 16), mid = 1 << (f->bit_depth[0] - 1);
    *yy = v;
    *cb = (int)(((int64_t)(b - v) * 35317 + ((int64_t)mid << 16) + 32768) >> 16); // / 1.8556
    *cr = (int)(((int64_t)(r - v) * 41615 + ((int64_t)mid << 16) + 32768) >> 16); // / 1.5748
}

static void put_display(HevcSwFrame *f, uint8_t *row, int x, int v, int s)
{
    if (f->bps == 1)
        row[x] = (uint8_t)v;
    else
        ((uint16_t *)row)[x] = (uint16_t)(v << s);
}

// 4:2:2, 4:4:4 and RGB pictures for display: luma (or Y from RGB) and chroma
// averaged down to 4:2:0.
static void make_display_other(HevcSwFrame *f)
{
    int sy = f->bps == 2 ? 16 - f->bit_depth[0] : 0, sc = f->bps == 2 ? 16 - f->bit_depth[1] : 0;
    int maxy = (1 << f->bit_depth[0]) - 1, cw = f->width >> 1, ch = f->height >> 1;
    if (f->rgb) {
        int yy, cb, cr;
        for (int y = 0; y < f->height; y++)
            for (int x = 0; x < f->width; x++) {
                rgb_to_ycc(f, x, y, &yy, &cb, &cr);
                put_display(f, f->out_y + (size_t)y * f->out_pitch, x, RT_CLAMP(yy, 0, maxy), sy);
            }
        for (int y = 0; y < ch; y++) {
            uint8_t *dst = f->out_uv + (size_t)y * f->out_pitch;
            for (int x = 0; x < cw; x++) {
                int sb = 0, sr = 0;
                for (int k = 0; k < 4; k++) {
                    rgb_to_ycc(f, RT_MIN(2 * x + (k & 1), f->width - 1), RT_MIN(2 * y + (k >> 1), f->height - 1), &yy,
                               &cb, &cr);
                    sb += cb;
                    sr += cr;
                }
                put_display(f, dst, 2 * x, RT_CLAMP((sb + 2) >> 2, 0, maxy), sy);
                put_display(f, dst, 2 * x + 1, RT_CLAMP((sr + 2) >> 2, 0, maxy), sy);
            }
        }
        return;
    }
    if (f->bps == 2)
        for (int y = 0; y < f->height; y++)
            for (int x = 0; x < f->width; x++)
                put_display(f, f->out_y + (size_t)y * f->out_pitch, x, sample_at(f, 0, x, y), sy);
    bool full = f->chroma == 3; // two samples across too
    for (int y = 0; y < ch; y++) {
        uint8_t *dst = f->out_uv + (size_t)y * f->out_pitch;
        int r0 = 2 * y, r1 = RT_MIN(2 * y + 1, (f->height >> f->sy) - 1);
        for (int x = 0; x < cw; x++) {
            for (int c = 1; c <= 2; c++) {
                int v;
                if (full) {
                    int x1 = RT_MIN(2 * x + 1, f->width - 1);
                    v = (sample_at(f, c, 2 * x, r0) + sample_at(f, c, x1, r0) + sample_at(f, c, 2 * x, r1)
                         + sample_at(f, c, x1, r1) + 2) >> 2;
                } else {
                    v = (sample_at(f, c, x, r0) + sample_at(f, c, x, r1) + 1) >> 1;
                }
                put_display(f, dst, 2 * x + c - 1, v, sc);
            }
        }
    }
}

// The picture as the renderer takes it: NV12, or P010 above 8 bits.
void sw_make_display(HevcSwFrame *f)
{
    if (f->chroma >= 2) {
        make_display_other(f);
        return;
    }
    int cw = f->width >> 1, ch = f->height >> 1;
    if (f->bps == 1) {
        for (int y = 0; y < ch; y++) {
            const uint8_t *u = f->plane[1] + (size_t)y * f->stride[1], *v = f->plane[2] + (size_t)y * f->stride[2];
            uint8_t *dst = f->out_uv + (size_t)y * f->out_pitch;
            int x = 0;
            for (; x + 16 <= cw; x += 16) {
                __m128i a = _mm_loadu_si128((const __m128i *)(u + x)), b = _mm_loadu_si128((const __m128i *)(v + x));
                _mm_storeu_si128((__m128i *)(dst + 2 * x), _mm_unpacklo_epi8(a, b));
                _mm_storeu_si128((__m128i *)(dst + 2 * x + 16), _mm_unpackhi_epi8(a, b));
            }
            for (; x < cw; x++) {
                dst[2 * x] = u[x];
                dst[2 * x + 1] = v[x];
            }
        }
        return;
    }
    int sy = 16 - f->bit_depth[0], sc = 16 - f->bit_depth[1];
    __m128i vsy = _mm_cvtsi32_si128(sy), vsc = _mm_cvtsi32_si128(sc);
    for (int y = 0; y < f->height; y++) {
        const uint16_t *s = (const uint16_t *)f->plane[0] + (size_t)y * f->stride[0];
        uint16_t *dst = (uint16_t *)(f->out_y + (size_t)y * f->out_pitch);
        int x = 0;
        for (; x + 8 <= f->width; x += 8)
            _mm_storeu_si128((__m128i *)(dst + x), _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(s + x)), vsy));
        for (; x < f->width; x++)
            dst[x] = (uint16_t)(s[x] << sy);
    }
    for (int y = 0; y < ch; y++) {
        const uint16_t *u = (const uint16_t *)f->plane[1] + (size_t)y * f->stride[1];
        const uint16_t *v = (const uint16_t *)f->plane[2] + (size_t)y * f->stride[2];
        uint16_t *dst = (uint16_t *)(f->out_uv + (size_t)y * f->out_pitch);
        int x = 0;
        for (; x + 8 <= cw; x += 8) {
            __m128i a = _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(u + x)), vsc);
            __m128i b = _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(v + x)), vsc);
            _mm_storeu_si128((__m128i *)(dst + 2 * x), _mm_unpacklo_epi16(a, b));
            _mm_storeu_si128((__m128i *)(dst + 2 * x + 8), _mm_unpackhi_epi16(a, b));
        }
        for (; x < cw; x++) {
            dst[2 * x] = (uint16_t)(u[x] << sc);
            dst[2 * x + 1] = (uint16_t)(v[x] << sc);
        }
    }
}

// ---------------------------------------------------------------------------
// Scan tables (6.5.1, 6.5.2) and availability (6.4.1)

static void build_tables(HevcSw *d)
{
    const HevcSps *sps = d->sps;
    const HevcPps *pps = d->pps;
    int w = d->w_ctb, h = d->h_ctb, n = w * h;
    rt_free(d->rs2ts);
    rt_free(d->ts2rs);
    rt_free(d->tile_id);
    rt_free(d->min_tb_zs);
    d->rs2ts = rt_alloc((size_t)n * sizeof(int));
    d->ts2rs = rt_alloc((size_t)n * sizeof(int));
    d->tile_id = rt_alloc((size_t)n * sizeof(int));

    int cols = pps->num_tile_columns, rows = pps->num_tile_rows;
    int col_width[20], row_height[22];
    for (int i = 0; i < cols; i++) {
        if (pps->uniform_spacing)
            col_width[i] = ((i + 1) * w) / cols - (i * w) / cols;
        else
            col_width[i] = i + 1 < cols ? pps->column_width[i] : 0;
    }
    for (int j = 0; j < rows; j++) {
        if (pps->uniform_spacing)
            row_height[j] = ((j + 1) * h) / rows - (j * h) / rows;
        else
            row_height[j] = j + 1 < rows ? pps->row_height[j] : 0;
    }
    if (!pps->uniform_spacing) { // the last column/row takes the rest
        int used = 0;
        for (int i = 0; i + 1 < cols; i++)
            used += col_width[i];
        col_width[cols - 1] = w - used;
        used = 0;
        for (int j = 0; j + 1 < rows; j++)
            used += row_height[j];
        row_height[rows - 1] = h - used;
    }
    d->col_bd[0] = 0;
    for (int i = 0; i < cols; i++)
        d->col_bd[i + 1] = d->col_bd[i] + col_width[i];
    d->row_bd[0] = 0;
    for (int j = 0; j < rows; j++)
        d->row_bd[j + 1] = d->row_bd[j] + row_height[j];

    for (int rs = 0; rs < n; rs++) {
        int tx = rs % w, ty = rs / w, tile_x = 0, tile_y = 0;
        for (int i = 0; i < cols; i++)
            if (tx >= d->col_bd[i])
                tile_x = i;
        for (int j = 0; j < rows; j++)
            if (ty >= d->row_bd[j])
                tile_y = j;
        int v = 0;
        for (int i = 0; i < tile_x; i++)
            v += row_height[tile_y] * col_width[i];
        for (int j = 0; j < tile_y; j++)
            v += w * row_height[j];
        v += (ty - d->row_bd[tile_y]) * col_width[tile_x] + tx - d->col_bd[tile_x];
        d->rs2ts[rs] = v;
        d->ts2rs[v] = rs;
        d->tile_id[v] = tile_y * cols + tile_x;
    }

    // MinTbAddrZs (6-10)
    int shift = d->ctb_log2 - d->min_tb_log2;
    d->zs_stride = w << shift;
    int zs_h = h << shift;
    d->min_tb_zs = rt_alloc((size_t)d->zs_stride * zs_h * sizeof(int));
    for (int y = 0; y < zs_h; y++) {
        for (int x = 0; x < d->zs_stride; x++) {
            int ctb_rs = w * (y >> shift) + (x >> shift);
            int v = d->rs2ts[ctb_rs] << (shift * 2);
            for (int i = 0; i < shift; i++) {
                int m = 1 << i;
                v += (m & x ? m * m : 0) + (m & y ? 2 * m * m : 0);
            }
            d->min_tb_zs[y * d->zs_stride + x] = v;
        }
    }
    d->tables_sps = *sps;
    d->tables_pps = *pps;
    d->tables_valid = true;
}

bool sw_available(const HevcSw *d, int x_cur, int y_cur, int x_n, int y_n)
{
    if (x_n < 0 || y_n < 0 || x_n >= d->w || y_n >= d->h)
        return false;
    int ctb_n = (y_n >> d->ctb_log2) * d->w_ctb + (x_n >> d->ctb_log2);
    int ctb_c = (y_cur >> d->ctb_log2) * d->w_ctb + (x_cur >> d->ctb_log2);
    int sn = d->ctb_slice[ctb_n];
    if (sn < 0)
        return false;
    if (ctb_n != ctb_c) {
        if (d->slices[sn].slice_addr != d->slices[d->ctb_slice[ctb_c]].slice_addr)
            return false;
        if (d->tile_id[d->rs2ts[ctb_n]] != d->tile_id[d->rs2ts[ctb_c]])
            return false;
    }
    int t = d->min_tb_log2;
    return d->min_tb_zs[(y_n >> t) * d->zs_stride + (x_n >> t)] <= d->min_tb_zs[(y_cur >> t) * d->zs_stride + (x_cur >> t)];
}

// ---------------------------------------------------------------------------
// Grids of per-4x4 information

static void set_grid8(uint8_t *grid, const HevcSw *d, int x0, int y0, int w, int h, uint8_t v)
{
    for (int y = y0 >> 2; y < (y0 + h) >> 2; y++)
        memset(grid + (size_t)y * d->w4 + (x0 >> 2), v, (size_t)(w >> 2));
}

static void or_grid8(uint8_t *grid, const HevcSw *d, int x0, int y0, int w, int h, uint8_t v)
{
    for (int y = y0 >> 2; y < (y0 + h) >> 2; y++)
        for (int x = x0 >> 2; x < (x0 + w) >> 2; x++)
            grid[y * d->w4 + x] |= v;
}

// Mark the left and top edges of a block (8.7.2: transform/prediction edges).
static void mark_edges(HevcSw *d, int x0, int y0, int w, int h, uint8_t vflag, uint8_t hflag)
{
    int x_end = RT_MIN(x0 + w, d->w), y_end = RT_MIN(y0 + h, d->h);
    for (int y = y0; y < y_end; y += 4)
        d->bflags[sw_idx4(d, x0, y)] |= vflag;
    for (int x = x0; x < x_end; x += 4)
        d->bflags[sw_idx4(d, x, y0)] |= hflag;
}

// ---------------------------------------------------------------------------
// Quantization parameters (8.6.1)

static const uint8_t chroma_qp_table[14] = { 29, 30, 31, 32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37 };

static int chroma_qp(int qpi)
{
    return qpi < 30 ? qpi : qpi > 43 ? qpi - 6 : chroma_qp_table[qpi - 30];
}

// Called for every coding quadtree node at or above the quantization group
// size; nodes sharing a top-left corner all see the same qPY_PREV because no
// CU is decoded between them. first_qg clears once the first CU is done.
static void start_quant_group(HevcSw *d, int x0, int y0)
{
    int prev = d->first_qg ? d->sh->qp : d->last_qp;
    int mask = d->ctb_size - 1;
    int a = (x0 & mask) ? d->qp[sw_idx4(d, x0 - 1, y0)] : prev;
    int b = (y0 & mask) ? d->qp[sw_idx4(d, x0, y0 - 1)] : prev;
    d->qp_prev = prev;
    d->qp_pred = (a + b + 1) >> 1;
    d->cu_qp_delta_coded = false;
    d->cu_qp_delta = 0;
}

static void update_cu_qp(HevcSw *d)
{
    if (!d->pps->cu_qp_delta_enabled) {
        d->qp_y = d->sh->qp;
        return;
    }
    int off = d->qp_bd[0]; // QpBdOffsetY
    d->qp_y = ((d->qp_pred + d->cu_qp_delta + 52 + 2 * off) % (52 + off)) - off;
}

// ---------------------------------------------------------------------------
// Residual coding (7.3.8.11, 9.3.4.2.4-9.3.4.2.7)

static int decode_last_prefix(HevcSw *d, int base, int log2, int c_idx)
{
    int offset, shift;
    if (c_idx == 0) {
        offset = 3 * (log2 - 2) + ((log2 - 1) >> 2);
        shift = (log2 + 1) >> 2;
    } else {
        offset = 15;
        shift = log2 - 2;
    }
    int max = (log2 << 1) - 1, i = 0;
    while (i < max && decode_bin(d, base + offset + (i >> shift)))
        i++;
    return i;
}

static int last_suffix(HevcSw *d, int prefix)
{
    if (prefix <= 3)
        return prefix;
    int nb = (prefix >> 1) - 1;
    return (1 << nb) * (2 + (prefix & 1)) + (int)decode_bypass_bits(d, nb);
}

// coeff_abs_level_remaining (9.3.3.11). With extended_precision_processing_flag
// (ext_range = log2TransformRange, else 0) the prefix is limited and its
// longest form escapes to a suffix of log2TransformRange bits.
static uint32_t decode_abs_remaining(HevcSw *d, int rice, int ext_range)
{
    int prefix = 0, longest = ext_range ? 32 - ext_range : 32;
    while (prefix < longest && decode_bypass(d))
        prefix++;
    if (prefix < 4)
        return ((uint32_t)prefix << rice) + decode_bypass_bits(d, rice);
    int n = prefix - 3;
    if (ext_range && n == 29 - ext_range)
        return ((((1u << n) - 1) + 3) << rice) + decode_bypass_bits(d, ext_range);
    return (((1u << n) + 2) << rice) + decode_bypass_bits(d, n + rice);
}

// Parse the coefficients of one transform block into d->level (raster order)
// and fill in the transform skip, RDPCM and rotation fields of *tb and the
// bound of the non-zero coefficients. `mode` is the block's intra prediction
// mode (IntraPredModeY or IntraPredModeC; -1 in inter CUs).
static void residual_coding(HevcSw *d, int log2, int c_idx, int mode, TbInfo *tb)
{
    const HevcSps *sps = d->sps;
    int size = 1 << log2;
    int32_t *coeff = d->level; // zero on entry; the caller clears what we set
    d->nz_count = 0;
    bool ts = false;
    if (d->pps->transform_skip && !d->cu_bypass && log2 <= d->pps->log2_max_transform_skip_size)
        ts = decode_bin(d, CTX_TRANSFORM_SKIP + (c_idx ? 1 : 0));
    bool raw = ts || d->cu_bypass; // the residual isn't transformed
    int rdpcm = 0, explicit_rdpcm = 0;
    if (!d->cu_intra && sps->explicit_rdpcm && raw && decode_bin(d, CTX_RDPCM_FLAG + (c_idx ? 1 : 0)))
        explicit_rdpcm = rdpcm = 1 + decode_bin(d, CTX_RDPCM_DIR + (c_idx ? 1 : 0)); // 1 horizontal, 2 vertical
    if (d->cu_intra && sps->implicit_rdpcm && raw && (mode == 10 || mode == 26))
        rdpcm = mode == 10 ? 1 : 2;
    tb->ts = ts;
    tb->rdpcm = rdpcm;
    tb->rotate = sps->transform_skip_rotation && log2 == 2 && d->cu_intra && raw;

    int last_x = decode_last_prefix(d, CTX_LAST_X, log2, c_idx);
    int last_y = decode_last_prefix(d, CTX_LAST_Y, log2, c_idx);
    last_x = last_suffix(d, last_x);
    last_y = last_suffix(d, last_y);

    int scan = 0; // 7.4.9.11: intra 4x4 (and 8x8 luma, and in 4:4:4 chroma) blocks may scan horizontally/vertically
    if (d->cu_intra && (log2 == 2 || (log2 == 3 && (c_idx == 0 || d->chroma == 3)))) {
        if (mode >= 6 && mode <= 14)
            scan = 2;
        else if (mode >= 22 && mode <= 30)
            scan = 1;
    }
    if (scan == 2) {
        int t = last_x;
        last_x = last_y;
        last_y = t;
    }

    int sb_log2 = log2 - 2, sb_width = 1 << sb_log2;
    const uint8_t (*sb_scan)[2] = sw_scan_order[sb_log2][scan];
    const uint8_t (*pos_scan)[2] = sw_scan_order[2][scan];
    int last_sb = 0, last_pos = 0;
    for (int i = 0; i < (1 << (2 * sb_log2)); i++)
        if (sb_scan[i][0] == (last_x >> 2) && sb_scan[i][1] == (last_y >> 2))
            last_sb = i;
    for (int n = 0; n < 16; n++)
        if (pos_scan[n][0] == (last_x & 3) && pos_scan[n][1] == (last_y & 3))
            last_pos = n;

    uint8_t csbf[8][8];
    memset(csbf, 0, sizeof(csbf));
    int greater1_ctx = 1;
    // Sign data hiding is off for lossless and RDPCM blocks.
    bool sdh = d->pps->sign_data_hiding && !d->cu_bypass && !explicit_rdpcm && !(d->cu_intra && rdpcm);
    bool single_sig = sps->transform_skip_context && raw; // one sig_coeff_flag context (ctxInc 42 / 43)
    int ext_range = sps->extended_precision ? d->log2_range[c_idx ? 1 : 0] : 0;
    int cmax = (1 << d->log2_range[c_idx ? 1 : 0]) - 1, cmin = -cmax - 1; // CoeffMax/CoeffMin
    uint8_t *stat = &d->stat_coeff[(c_idx ? 0 : 2) + (raw ? 1 : 0)]; // StatCoeff[sbType]
    int mx = 0, my = 0;

    for (int i = last_sb; i >= 0; i--) {
        int xs = sb_scan[i][0], ys = sb_scan[i][1];
        bool infer_dc = false;
        if (i < last_sb && i > 0) {
            int c = 0;
            if (xs < sb_width - 1)
                c += csbf[xs + 1][ys];
            if (ys < sb_width - 1)
                c += csbf[xs][ys + 1];
            csbf[xs][ys] = (uint8_t)decode_bin(d, CTX_CSBF + RT_MIN(c, 1) + (c_idx ? 2 : 0));
            infer_dc = true;
        } else {
            csbf[xs][ys] = 1;
        }

        int sig[16], n_sig = 0; // scan positions of significant coefficients, descending
        if (i == last_sb)
            sig[n_sig++] = last_pos;
        if (csbf[xs][ys]) {
            int prev_csbf = 0;
            if (xs < sb_width - 1)
                prev_csbf |= csbf[xs + 1][ys];
            if (ys < sb_width - 1)
                prev_csbf |= csbf[xs][ys + 1] << 1;
            const uint8_t *sig_tab = sig_ctx_table[log2 - 2][c_idx ? 1 : 0][scan][prev_csbf][i == 0];
            int ts_ctx = CTX_SIG_TS + (c_idx ? 1 : 0);
            for (int n = (i == last_sb ? last_pos - 1 : 15); n >= 0; n--) {
                if (n == 0 && infer_dc) {
                    sig[n_sig++] = 0;
                    break;
                }
                if (decode_bin(d, single_sig ? ts_ctx : CTX_SIG + sig_tab[n])) {
                    sig[n_sig++] = n;
                    infer_dc = false;
                }
            }
        }
        if (!n_sig)
            continue;

        // Greater-than-1 flags for the first 8 coefficients (9.3.4.2.6).
        int ctx_set = (i == 0 || c_idx > 0) ? 0 : 2;
        if (i != last_sb && greater1_ctx == 0)
            ctx_set++;
        greater1_ctx = 1;
        uint8_t gt1[16] = { 0 };
        int first_gt1 = -1;
        bool escape = n_sig > 8; // escapeDataPresent: some coeff_abs_level_remaining follows
        for (int m = 0; m < RT_MIN(n_sig, 8); m++) {
            gt1[m] = (uint8_t)decode_bin(d, CTX_GT1 + (c_idx ? 16 : 0) + ctx_set * 4 + greater1_ctx);
            if (gt1[m]) {
                greater1_ctx = 0;
                if (first_gt1 < 0)
                    first_gt1 = m;
                else
                    escape = true;
            } else if (greater1_ctx > 0 && greater1_ctx < 3) {
                greater1_ctx++;
            }
        }
        int gt2 = first_gt1 >= 0 ? decode_bin(d, CTX_GT2 + (c_idx ? 4 : 0) + ctx_set) : 0;
        if (gt2)
            escape = true;
        if (escape && sps->cabac_bypass_alignment)
            d->cabac.range = 256; // alignment before the bypass bins (9.3.4.3.6)

        bool hidden = sdh && sig[0] - sig[n_sig - 1] > 3;
        uint32_t signs = 0;
        for (int m = 0; m < n_sig; m++)
            if (!hidden || m != n_sig - 1)
                signs |= (uint32_t)decode_bypass(d) << m;

        // cRiceParam (9.3.3.11): from StatCoeff with persistent_rice_adaptation_enabled_flag,
        // which the first coeff_abs_level_remaining of the sub-block updates.
        int rice = *stat >> 2, sum = 0;
        bool first_escape = sps->persistent_rice;
        for (int m = 0; m < n_sig; m++) {
            int base = 1 + gt1[m] + (m == first_gt1 ? gt2 : 0);
            int threshold = m < 8 ? (m == first_gt1 ? 3 : 2) : 1;
            int64_t level = base;
            if (base == threshold) {
                uint32_t rem = decode_abs_remaining(d, rice, ext_range);
                level += rem;
                if (level > 3 * ((int64_t)1 << rice))
                    rice = sps->persistent_rice ? RT_MIN(rice + 1, 24) : RT_MIN(rice + 1, 4);
                if (first_escape) {
                    int init = *stat >> 2;
                    if (rem >= (3u << init))
                        (*stat)++;
                    else if (2 * (uint64_t)rem < (1u << init) && *stat > 0)
                        (*stat)--;
                    first_escape = false;
                }
            }
            sum += (int)level;
            if ((signs >> m) & 1)
                level = -level;
            if (hidden && m == n_sig - 1 && (sum & 1))
                level = -level;
            int xc = (xs << 2) + pos_scan[sig[m]][0], yc = (ys << 2) + pos_scan[sig[m]][1];
            coeff[yc * size + xc] = (int32_t)RT_CLAMP(level, cmin, cmax);
            d->nz_pos[d->nz_count++] = (uint16_t)(yc * size + xc);
            mx = RT_MAX(mx, xc);
            my = RT_MAX(my, yc);
        }
    }
    tb->max_x = mx;
    tb->max_y = my;
}

// ---------------------------------------------------------------------------
// Transform tree (7.3.8.8, 7.3.8.10)

// Qp'Cb or Qp'Cr (8.6.1): only 4:2:0 maps the QP through Table 8-10.
static int chroma_qp_prime(const HevcSw *d, int c_idx)
{
    int offset = c_idx == 1 ? d->pps->cb_qp_offset + d->sh->cb_qp_offset + d->cu_qp_offset[0]
                            : d->pps->cr_qp_offset + d->sh->cr_qp_offset + d->cu_qp_offset[1];
    int qpi = RT_CLAMP(d->qp_y + offset, -d->qp_bd[1], 57);
    return (d->chroma == 1 ? chroma_qp(qpi) : RT_MIN(qpi, 51)) + d->qp_bd[1];
}

// One transform block: its residual_coding(), then the residual added to the
// prediction. keep: luma whose residual cross-component prediction uses.
static void decode_residual(HevcSw *d, int x0, int y0, int log2, int c_idx, int mode, bool keep, int res_scale)
{
    TbInfo tb;
    memset(&tb, 0, sizeof(tb));
    residual_coding(d, log2, c_idx, mode, &tb);
    tb.qp = c_idx == 0 ? d->qp_y + d->qp_bd[0] : chroma_qp_prime(d, c_idx);
    tb.dst = c_idx == 0 && log2 == 2 && d->cu_intra;
    tb.intra = d->cu_intra;
    tb.keep = keep;
    tb.res_scale = res_scale;
    sw_add_residual(d, c_idx, x0, y0, log2, &tb);
}

// The intra partition of the current CU at luma (x, y): 4:4:4 NxN CUs have
// a chroma mode per partition, the others one.
static int chroma_part(const HevcSw *d, int x, int y)
{
    if (!d->intra_split || d->chroma != 3)
        return 0;
    int half = 1 << (d->cu_log2 - 1);
    return ((y - d->cu_y) >= half ? 2 : 0) + ((x - d->cu_x) >= half ? 1 : 0);
}

// cross_comp_pred() (7.3.8.12): ResScaleVal of chroma component c (0 Cb, 1 Cr).
static int decode_res_scale(HevcSw *d, int c)
{
    int base = CTX_CCP + 5 * c, v = 0; // log2_res_scale_abs_plus1: TR, cMax 4, a context per bin
    while (v < 4 && decode_bin(d, base + v))
        v++;
    if (!v)
        return 0;
    return decode_bin(d, base + 4) ? -(1 << (v - 1)) : 1 << (v - 1);
}

// cbf_cb/cbf_cr: [1] is the lower square block of 4:2:2 chroma (else false).
static bool transform_unit(HevcSw *d, int x0, int y0, int x_base, int y_base, int log2, int blk_idx, bool cbf_luma,
                           const bool *cbf_cb, const bool *cbf_cr)
{
    const HevcPps *pps = d->pps;
    int size = 1 << log2;
    mark_edges(d, x0, y0, size, size, BF_TU_V, BF_TU_H);
    bool cbf_chroma = cbf_cb[0] || cbf_cr[0] || cbf_cb[1] || cbf_cr[1];

    if ((cbf_luma || cbf_chroma) && pps->cu_qp_delta_enabled && !d->cu_qp_delta_coded) {
        int v = 0; // cu_qp_delta_abs: TR prefix (cMax 5) + EG0 suffix
        while (v < 5 && decode_bin(d, CTX_QP_DELTA + (v ? 1 : 0)))
            v++;
        if (v == 5)
            v += (int)decode_egk(d, 0);
        if (v && decode_bypass(d))
            v = -v;
        if (v < -(26 + d->qp_bd[0] / 2) || v > 25 + d->qp_bd[0] / 2)
            return false;
        d->cu_qp_delta = v;
        d->cu_qp_delta_coded = true;
        update_cu_qp(d);
    }
    if (cbf_chroma && d->sh->cu_chroma_qp_offset_enabled && !d->cu_bypass && !d->cu_chroma_qp_offset_coded) {
        bool flag = decode_bin(d, CTX_CQP_FLAG); // cu_chroma_qp_offset_flag, then _idx (TR, one context)
        int idx = 0;
        while (flag && idx < pps->chroma_qp_offset_list_len - 1 && decode_bin(d, CTX_CQP_IDX))
            idx++;
        d->cu_qp_offset[0] = flag ? pps->cb_qp_offset_list[idx] : 0;
        d->cu_qp_offset[1] = flag ? pps->cr_qp_offset_list[idx] : 0;
        d->cu_chroma_qp_offset_coded = true;
    }

    int luma_mode = d->cu_intra ? d->ipm[sw_idx4(d, x0, y0)] : -1;
    if (d->cu_intra)
        sw_intra_predict(d, 0, x0, y0, log2, luma_mode);
    // Cross-component prediction (4:4:4): chroma residuals plus a scaled luma residual.
    bool ccp = pps->cross_component_prediction && cbf_luma && d->chroma == 3
            && (!d->cu_intra || d->chroma_icpm[chroma_part(d, x0, y0)] == 4);
    if (cbf_luma) {
        decode_residual(d, x0, y0, log2, 0, luma_mode, ccp, 0);
        or_grid8(d->bflags, d, x0, y0, size, size, BF_NZ);
    }
    if (!d->chroma)
        return true;

    // 4:2:0 and 4:2:2 chroma for four 4x4 luma blocks is coded with the last one.
    bool here = log2 > 2 || d->chroma == 3;
    if (!here && blk_idx != 3)
        return true;
    int xl = here ? x0 : x_base, yl = here ? y0 : y_base;
    int log2c = here ? log2 - (d->chroma == 3 ? 0 : 1) : 2;
    int xc = xl >> d->sx, yc = yl >> d->sy;
    int mode_c = d->cu_intra ? d->chroma_modes[chroma_part(d, xl, yl)] : -1;
    for (int c = 1; c <= 2; c++) {
        int scale = ccp ? decode_res_scale(d, c - 1) : 0;
        const bool *cbf = c == 1 ? cbf_cb : cbf_cr;
        for (int t = 0; t < (d->chroma == 2 ? 2 : 1); t++) { // 4:2:2: two square blocks, the upper first
            int yt = yc + (t << log2c);
            if (d->cu_intra)
                sw_intra_predict(d, c, xc, yt, log2c, mode_c);
            if (cbf[t])
                decode_residual(d, xc, yt, log2c, c, mode_c, false, scale);
            else if (scale)
                sw_add_ccp(d, c, xc, yt, log2c, scale);
        }
    }
    return true;
}

static bool transform_tree(HevcSw *d, int x0, int y0, int x_base, int y_base, int log2, int depth, int blk_idx,
                           const bool *parent_cb, const bool *parent_cr)
{
    bool split;
    if (log2 <= d->max_tb_log2 && log2 > d->min_tb_log2 && depth < d->max_trafo_depth && !(d->intra_split && depth == 0)) {
        split = decode_bin(d, CTX_SPLIT_TRANSFORM + 5 - log2);
    } else {
        bool inter_split = d->sps->max_th_depth_inter == 0 && !d->cu_intra && d->part_mode != PART_2Nx2N && depth == 0;
        split = log2 > d->max_tb_log2 || (d->intra_split && depth == 0) || inter_split;
    }

    // 4x4 luma blocks of 4:2:0 and 4:2:2 keep the parent's chroma flags.
    bool cb[2] = { parent_cb[0], parent_cb[1] }, cr[2] = { parent_cr[0], parent_cr[1] };
    if ((log2 > 2 && d->chroma) || d->chroma == 3) {
        bool two = d->chroma == 2 && (!split || log2 == 3); // 4:2:2: a flag per square chroma block
        cb[0] = cb[1] = cr[0] = cr[1] = false;
        if (depth == 0 || parent_cb[0]) {
            cb[0] = decode_bin(d, CTX_CBF_CHROMA + depth);
            if (two)
                cb[1] = decode_bin(d, CTX_CBF_CHROMA + depth);
        }
        if (depth == 0 || parent_cr[0]) {
            cr[0] = decode_bin(d, CTX_CBF_CHROMA + depth);
            if (two)
                cr[1] = decode_bin(d, CTX_CBF_CHROMA + depth);
        }
    }

    if (split) {
        int half = 1 << (log2 - 1);
        return transform_tree(d, x0, y0, x0, y0, log2 - 1, depth + 1, 0, cb, cr)
            && transform_tree(d, x0 + half, y0, x0, y0, log2 - 1, depth + 1, 1, cb, cr)
            && transform_tree(d, x0, y0 + half, x0, y0, log2 - 1, depth + 1, 2, cb, cr)
            && transform_tree(d, x0 + half, y0 + half, x0, y0, log2 - 1, depth + 1, 3, cb, cr);
    }
    bool cbf_luma = true;
    if (d->cu_intra || depth != 0 || cb[0] || cr[0] || cb[1] || cr[1])
        cbf_luma = decode_bin(d, CTX_CBF_LUMA + (depth == 0 ? 1 : 0));
    return transform_unit(d, x0, y0, x_base, y_base, log2, blk_idx, cbf_luma, cb, cr);
}

// ---------------------------------------------------------------------------
// Prediction units (7.3.8.6)

static int decode_merge_idx(HevcSw *d)
{
    int max = d->sh->max_num_merge_cand;
    if (max <= 1 || !decode_bin(d, CTX_MERGE_IDX))
        return 0;
    int i = 1;
    while (i < max - 1 && decode_bypass(d))
        i++;
    return i;
}

static int decode_ref_idx(HevcSw *d, int n)
{
    int i = 0;
    while (i < n - 1 && (i < 2 ? decode_bin(d, CTX_REF_IDX + i) : decode_bypass(d)))
        i++;
    return i;
}

static Mv decode_mvd(HevcSw *d)
{
    int gt0x = decode_bin(d, CTX_MVD_GT0), gt0y = decode_bin(d, CTX_MVD_GT0);
    int gt1x = gt0x ? decode_bin(d, CTX_MVD_GT1) : 0, gt1y = gt0y ? decode_bin(d, CTX_MVD_GT1) : 0;
    int x = 0, y = 0;
    if (gt0x) {
        x = gt1x ? 2 + (int)decode_egk(d, 1) : 1;
        if (decode_bypass(d))
            x = -x;
    }
    if (gt0y) {
        y = gt1y ? 2 + (int)decode_egk(d, 1) : 1;
        if (decode_bypass(d))
            y = -y;
    }
    Mv mvd = { (int16_t)RT_CLAMP(x, -32768, 32767), (int16_t)RT_CLAMP(y, -32768, 32767) };
    return mvd;
}

static void store_motion(HevcSw *d, int x0, int y0, int w, int h, const MvField *mv)
{
    for (int y = y0 >> 2; y < (y0 + h) >> 2; y++)
        for (int x = x0 >> 2; x < (x0 + w) >> 2; x++)
            d->mvf[y * d->w4 + x] = *mv;
}

static void prediction_unit(HevcSw *d, int x_pb, int y_pb, int w, int h, int part_idx, bool skip)
{
    const HevcSliceHeader *sh = d->sh;
    int n_cb = 1 << d->cu_log2;
    MvField mv;
    memset(&mv, 0, sizeof(mv));
    mv.ref_idx[0] = mv.ref_idx[1] = -1;

    bool merge = skip || decode_bin(d, CTX_MERGE_FLAG);
    if (merge) {
        int idx = decode_merge_idx(d);
        if (part_idx == 0 && d->part_mode == PART_2Nx2N)
            d->merge_2Nx2N = true;
        sw_derive_merge(d, d->cu_x, d->cu_y, n_cb, x_pb, y_pb, w, h, part_idx, idx, &mv);
    } else {
        int idc = PF_L0;
        if (sh->slice_type == HEVC_SLICE_B) {
            if (w + h != 12 && decode_bin(d, CTX_INTER_PRED + d->ct_depth[sw_idx4(d, d->cu_x, d->cu_y)]))
                idc = PF_BI;
            else
                idc = decode_bin(d, CTX_INTER_PRED + 4) ? PF_L1 : PF_L0;
        }
        Mv mvd[2] = { { 0, 0 }, { 0, 0 } };
        int mvp[2] = { 0, 0 };
        for (int l = 0; l < 2; l++) {
            if (!(idc & (1 << l)))
                continue;
            mv.ref_idx[l] = (int8_t)(sh->num_ref_idx[l] > 1 ? decode_ref_idx(d, sh->num_ref_idx[l]) : 0);
            if (!(l == 1 && sh->mvd_l1_zero && idc == PF_BI))
                mvd[l] = decode_mvd(d);
            mvp[l] = decode_bin(d, CTX_MVP_FLAG);
        }
        mv.pred = (uint8_t)idc;
        for (int l = 0; l < 2; l++) {
            if (!(idc & (1 << l)))
                continue;
            Mv p = sw_derive_amvp(d, d->cu_x, d->cu_y, n_cb, x_pb, y_pb, w, h, part_idx, l, mv.ref_idx[l], mvp[l]);
            mv.mv[l].x = (int16_t)(uint16_t)(p.x + mvd[l].x); // wraps modulo 2^16 (8-272)
            mv.mv[l].y = (int16_t)(uint16_t)(p.y + mvd[l].y);
        }
    }
    store_motion(d, x_pb, y_pb, w, h, &mv);
    mark_edges(d, x_pb, y_pb, w, h, BF_PU_V, BF_PU_H);
    sw_motion_compensate(d, x_pb, y_pb, w, h, &mv);
}

// ---------------------------------------------------------------------------
// Coding units (7.3.8.5)

static int decode_part_mode(HevcSw *d, int log2)
{
    if (decode_bin(d, CTX_PART_MODE))
        return PART_2Nx2N;
    if (d->cu_intra)
        return PART_NxN;
    if (log2 == d->min_cb_log2) {
        if (decode_bin(d, CTX_PART_MODE + 1))
            return PART_2NxN;
        if (log2 == 3)
            return PART_Nx2N;
        return decode_bin(d, CTX_PART_MODE + 2) ? PART_Nx2N : PART_NxN;
    }
    if (!d->sps->amp)
        return decode_bin(d, CTX_PART_MODE + 1) ? PART_2NxN : PART_Nx2N;
    if (decode_bin(d, CTX_PART_MODE + 1)) {
        if (decode_bin(d, CTX_PART_MODE + 3))
            return PART_2NxN;
        return decode_bypass(d) ? PART_2NxnD : PART_2NxnU;
    }
    if (decode_bin(d, CTX_PART_MODE + 3))
        return PART_Nx2N;
    return decode_bypass(d) ? PART_nRx2N : PART_nLx2N;
}

// Luma intra mode from the most probable modes (8.4.2).
static int derive_intra_mode(HevcSw *d, int x_pb, int y_pb, bool prev_flag, int idx_or_rem)
{
    int cand[3], cand_a = 1, cand_b = 1;
    if (sw_available(d, x_pb, y_pb, x_pb - 1, y_pb) && (d->bflags[sw_idx4(d, x_pb - 1, y_pb)] & BF_INTRA))
        cand_a = d->ipm[sw_idx4(d, x_pb - 1, y_pb)];
    if (sw_available(d, x_pb, y_pb, x_pb, y_pb - 1) && (d->bflags[sw_idx4(d, x_pb, y_pb - 1)] & BF_INTRA)
        && y_pb - 1 >= ((y_pb >> d->ctb_log2) << d->ctb_log2))
        cand_b = d->ipm[sw_idx4(d, x_pb, y_pb - 1)];
    if (cand_a == cand_b) {
        if (cand_a < 2) {
            cand[0] = 0;
            cand[1] = 1;
            cand[2] = 26;
        } else {
            cand[0] = cand_a;
            cand[1] = 2 + ((cand_a + 29) % 32);
            cand[2] = 2 + ((cand_a - 2 + 1) % 32);
        }
    } else {
        cand[0] = cand_a;
        cand[1] = cand_b;
        cand[2] = (cand_a != 0 && cand_b != 0) ? 0 : (cand_a != 1 && cand_b != 1) ? 1 : 26;
    }
    if (prev_flag)
        return cand[idx_or_rem];
    for (int i = 0; i < 2; i++) // sort ascending
        for (int j = i + 1; j < 3; j++)
            if (cand[i] > cand[j]) {
                int t = cand[i];
                cand[i] = cand[j];
                cand[j] = t;
            }
    int mode = idx_or_rem;
    for (int i = 0; i < 3; i++)
        if (mode >= cand[i])
            mode++;
    return mode;
}

static bool read_pcm(HevcSw *d, int x0, int y0, int log2)
{
    const HevcSps *sps = d->sps;
    int size = 1 << log2;
    Bits b;
    bits_init(&b, d->cabac.p, (size_t)(d->cabac.end - d->cabac.p));
    HevcSwFrame *f = d->cur;
    for (int c = 0; c < (d->chroma ? 3 : 1); c++) {
        int w = c ? size >> d->sx : size, h = c ? size >> d->sy : size, xc = c ? x0 >> d->sx : x0, yc = c ? y0 >> d->sy : y0;
        int bits = c ? sps->pcm_bit_depth_chroma : sps->pcm_bit_depth_luma, shift = d->bd[c ? 1 : 0] - bits;
        if (shift < 0)
            return false;
        for (int y = 0; y < h; y++) {
            uint8_t *row = sw_px(f, c, xc, yc + y);
            for (int x = 0; x < w; x++) {
                uint32_t v = bits_u(&b, bits) << shift;
                if (d->hbd)
                    ((uint16_t *)row)[x] = (uint16_t)v;
                else
                    row[x] = (uint8_t)v;
            }
        }
    }
    if (b.overrun)
        return false;
    cabac_start(&d->cabac, d->cabac.p + ((b.pos + 7) >> 3), d->cabac.end);
    return true;
}

static bool coding_unit(HevcSw *d, int x0, int y0, int log2, int depth)
{
    const HevcSliceHeader *sh = d->sh;
    int n = 1 << log2;
    d->cu_x = x0;
    d->cu_y = y0;
    d->cu_log2 = log2;
    d->cu_bypass = d->pps->transquant_bypass && decode_bin(d, CTX_TRANSQUANT_BYPASS);
    d->part_mode = PART_2Nx2N;
    d->intra_split = false;
    d->merge_2Nx2N = false;
    update_cu_qp(d);
    set_grid8(d->ct_depth, d, x0, y0, n, n, (uint8_t)depth);

    bool skip = false;
    if (sh->slice_type != HEVC_SLICE_I) {
        int ctx = 0;
        if (sw_available(d, x0, y0, x0 - 1, y0) && (d->bflags[sw_idx4(d, x0 - 1, y0)] & BF_SKIP))
            ctx++;
        if (sw_available(d, x0, y0, x0, y0 - 1) && (d->bflags[sw_idx4(d, x0, y0 - 1)] & BF_SKIP))
            ctx++;
        skip = decode_bin(d, CTX_CU_SKIP + ctx);
    }
    uint8_t flags = (uint8_t)((skip ? BF_SKIP : 0) | (d->cu_bypass ? BF_NOFILT : 0));
    if (d->cu_bypass)
        d->has_nofilt = true;
    mark_edges(d, x0, y0, n, n, BF_TU_V | BF_PU_V, BF_TU_H | BF_PU_H);

    if (skip) {
        d->cu_intra = false;
        or_grid8(d->bflags, d, x0, y0, n, n, flags);
        prediction_unit(d, x0, y0, n, n, 0, true);
    } else {
        d->cu_intra = sh->slice_type == HEVC_SLICE_I || decode_bin(d, CTX_PRED_MODE);
        if (!d->cu_intra || log2 == d->min_cb_log2)
            d->part_mode = decode_part_mode(d, log2);
        if (d->cu_intra)
            flags |= BF_INTRA;
        or_grid8(d->bflags, d, x0, y0, n, n, flags);

        if (d->cu_intra) {
            MvField none;
            memset(&none, 0, sizeof(none));
            none.ref_idx[0] = none.ref_idx[1] = -1;
            store_motion(d, x0, y0, n, n, &none);
            d->intra_split = d->part_mode == PART_NxN;
            const HevcSps *sps = d->sps;
            bool pcm = false;
            if (d->part_mode == PART_2Nx2N && sps->pcm && log2 >= sps->log2_min_pcm_cb
                && log2 <= sps->log2_min_pcm_cb + sps->log2_diff_max_min_pcm_cb)
                pcm = decode_terminate(d);
            if (pcm) {
                set_grid8(d->ipm, d, x0, y0, n, n, 1);
                if (sps->pcm_loop_filter_disabled) {
                    or_grid8(d->bflags, d, x0, y0, n, n, BF_NOFILT);
                    d->has_nofilt = true;
                }
                if (!read_pcm(d, x0, y0, log2))
                    return false;
                goto done;
            }
            int parts = d->intra_split ? 4 : 1, pb = d->intra_split ? n / 2 : n;
            bool prev[4];
            int val[4];
            for (int i = 0; i < parts; i++)
                prev[i] = decode_bin(d, CTX_PREV_INTRA);
            for (int i = 0; i < parts; i++) {
                if (prev[i]) {
                    val[i] = 0;
                    if (decode_bypass(d))
                        val[i] = decode_bypass(d) ? 2 : 1;
                } else {
                    val[i] = (int)decode_bypass_bits(d, 5);
                }
            }
            for (int i = 0; i < parts; i++) { // modes depend on the earlier ones: derive in order
                int xp = x0 + (i & 1) * pb, yp = y0 + (i >> 1) * pb;
                int mode = derive_intra_mode(d, xp, yp, prev[i], val[i]);
                set_grid8(d->ipm, d, xp, yp, pb, pb, (uint8_t)mode);
            }
            // Chroma modes (8.4.3): one, or in 4:4:4 NxN one per partition from its luma mode;
            // 4:2:2 maps the result through Table 8-3 (its chroma is twice as tall as wide).
            static const uint8_t chroma_modes[4] = { 0, 26, 10, 1 };
            static const uint8_t mode_422[35] = { 0,  1,  2,  2,  2,  2,  3,  5,  7,  8,  10, 12,
                                                  13, 15, 17, 18, 19, 20, 21, 22, 23, 23, 24, 24,
                                                  25, 25, 26, 27, 27, 28, 28, 29, 29, 30, 31 };
            int nc = !d->chroma ? 0 : d->chroma == 3 && d->intra_split ? 4 : 1;
            for (int i = 0; i < nc; i++) {
                int icpm = decode_bin(d, CTX_CHROMA_MODE) ? (int)decode_bypass_bits(d, 2) : 4;
                int luma = d->ipm[sw_idx4(d, x0 + (i & 1) * pb, y0 + (i >> 1) * pb)];
                int m = icpm == 4 ? luma : (chroma_modes[icpm] == luma ? 34 : chroma_modes[icpm]);
                d->chroma_icpm[i] = (uint8_t)icpm;
                d->chroma_modes[i] = d->chroma == 2 ? mode_422[m] : m;
            }
        } else {
            switch (d->part_mode) {
            case PART_2Nx2N: prediction_unit(d, x0, y0, n, n, 0, false); break;
            case PART_2NxN:
                prediction_unit(d, x0, y0, n, n / 2, 0, false);
                prediction_unit(d, x0, y0 + n / 2, n, n / 2, 1, false);
                break;
            case PART_Nx2N:
                prediction_unit(d, x0, y0, n / 2, n, 0, false);
                prediction_unit(d, x0 + n / 2, y0, n / 2, n, 1, false);
                break;
            case PART_2NxnU:
                prediction_unit(d, x0, y0, n, n / 4, 0, false);
                prediction_unit(d, x0, y0 + n / 4, n, n * 3 / 4, 1, false);
                break;
            case PART_2NxnD:
                prediction_unit(d, x0, y0, n, n * 3 / 4, 0, false);
                prediction_unit(d, x0, y0 + n * 3 / 4, n, n / 4, 1, false);
                break;
            case PART_nLx2N:
                prediction_unit(d, x0, y0, n / 4, n, 0, false);
                prediction_unit(d, x0 + n / 4, y0, n * 3 / 4, n, 1, false);
                break;
            case PART_nRx2N:
                prediction_unit(d, x0, y0, n * 3 / 4, n, 0, false);
                prediction_unit(d, x0 + n * 3 / 4, y0, n / 4, n, 1, false);
                break;
            default: // PART_NxN
                prediction_unit(d, x0, y0, n / 2, n / 2, 0, false);
                prediction_unit(d, x0 + n / 2, y0, n / 2, n / 2, 1, false);
                prediction_unit(d, x0, y0 + n / 2, n / 2, n / 2, 2, false);
                prediction_unit(d, x0 + n / 2, y0 + n / 2, n / 2, n / 2, 3, false);
                break;
            }
        }

        bool rqt_root_cbf = true;
        if (!d->cu_intra && !(d->part_mode == PART_2Nx2N && d->merge_2Nx2N))
            rqt_root_cbf = decode_bin(d, CTX_RQT_ROOT_CBF);
        if (rqt_root_cbf) {
            d->max_trafo_depth = d->cu_intra ? d->sps->max_th_depth_intra + d->intra_split : d->sps->max_th_depth_inter;
            static const bool none[2] = { false, false };
            if (!transform_tree(d, x0, y0, x0, y0, log2, 0, 0, none, none))
                return false;
        }
    }
done:
    set_grid8((uint8_t *)d->qp, d, x0, y0, n, n, (uint8_t)d->qp_y);
    d->last_qp = d->qp_y;
    d->first_qg = false;
    return true;
}

static bool coding_quadtree(HevcSw *d, int x0, int y0, int log2, int depth)
{
    int size = 1 << log2;
    bool split;
    if (x0 + size <= d->w && y0 + size <= d->h && log2 > d->min_cb_log2) {
        int ctx = 0;
        if (sw_available(d, x0, y0, x0 - 1, y0) && d->ct_depth[sw_idx4(d, x0 - 1, y0)] > depth)
            ctx++;
        if (sw_available(d, x0, y0, x0, y0 - 1) && d->ct_depth[sw_idx4(d, x0, y0 - 1)] > depth)
            ctx++;
        split = decode_bin(d, CTX_SPLIT_CU + ctx);
    } else {
        split = log2 > d->min_cb_log2;
    }
    if (log2 >= d->qg_log2)
        start_quant_group(d, x0, y0);
    if (d->sh->cu_chroma_qp_offset_enabled && log2 >= d->ctb_log2 - d->pps->diff_cu_chroma_qp_offset_depth)
        d->cu_chroma_qp_offset_coded = false; // a chroma QP offset group starts
    if (!split)
        return coding_unit(d, x0, y0, log2, depth);
    int half = size >> 1;
    if (!coding_quadtree(d, x0, y0, log2 - 1, depth + 1))
        return false;
    if (x0 + half < d->w && !coding_quadtree(d, x0 + half, y0, log2 - 1, depth + 1))
        return false;
    if (y0 + half < d->h && !coding_quadtree(d, x0, y0 + half, log2 - 1, depth + 1))
        return false;
    if (x0 + half < d->w && y0 + half < d->h && !coding_quadtree(d, x0 + half, y0 + half, log2 - 1, depth + 1))
        return false;
    return true;
}

// ---------------------------------------------------------------------------
// SAO syntax (7.3.8.3)

static int decode_sao_type(HevcSw *d)
{
    if (!decode_bin(d, CTX_SAO_TYPE))
        return 0;
    return decode_bypass(d) ? 2 : 1;
}

static void parse_sao(HevcSw *d, int rx, int ry)
{
    const HevcSliceHeader *sh = d->sh;
    SaoParams *p = &d->sao[d->ctb_rs];
    memset(p, 0, sizeof(*p));
    if (!sh->sao_luma && !sh->sao_chroma)
        return;
    bool merge_left = false, merge_up = false;
    if (rx > 0) {
        bool in_slice = (uint32_t)d->ctb_rs > d->si->slice_addr;
        bool in_tile = d->tile_id[d->ctb_ts] == d->tile_id[d->rs2ts[d->ctb_rs - 1]];
        if (in_slice && in_tile)
            merge_left = decode_bin(d, CTX_SAO_MERGE);
    }
    if (ry > 0 && !merge_left) {
        bool in_slice = (uint32_t)(d->ctb_rs - d->w_ctb) >= d->si->slice_addr;
        bool in_tile = d->tile_id[d->ctb_ts] == d->tile_id[d->rs2ts[d->ctb_rs - d->w_ctb]];
        if (in_slice && in_tile)
            merge_up = decode_bin(d, CTX_SAO_MERGE);
    }
    if (merge_left || merge_up) {
        *p = d->sao[merge_left ? d->ctb_rs - 1 : d->ctb_rs - d->w_ctb];
    } else {
        for (int c = 0; c < 3; c++) {
            if (!(c == 0 ? sh->sao_luma : sh->sao_chroma))
                continue;
            p->type[c] = (uint8_t)(c == 2 ? p->type[1] : decode_sao_type(d));
            if (!p->type[c])
                continue;
            // SaoOffsetVal = offset << log2OffsetScale (7-xx: the range extension's PPS scale, 0 without one)
            int bd = d->bd[c ? 1 : 0], cmax = (1 << (RT_MIN(bd, 10) - 5)) - 1;
            int scale = c ? d->pps->log2_sao_offset_scale_chroma : d->pps->log2_sao_offset_scale_luma;
            int abs[4];
            for (int i = 0; i < 4; i++) {
                abs[i] = 0;
                while (abs[i] < cmax && decode_bypass(d))
                    abs[i]++;
                abs[i] <<= scale;
            }
            if (p->type[c] == 1) {
                for (int i = 0; i < 4; i++)
                    p->offset[c][i + 1] = (int16_t)(abs[i] && decode_bypass(d) ? -abs[i] : abs[i]);
                p->band_position[c] = (uint8_t)decode_bypass_bits(d, 5);
            } else {
                p->offset[c][1] = (int16_t)abs[0];
                p->offset[c][2] = (int16_t)abs[1];
                p->offset[c][3] = (int16_t)-abs[2];
                p->offset[c][4] = (int16_t)-abs[3];
                p->eo_class[c] = (uint8_t)(c == 2 ? p->eo_class[1] : decode_bypass_bits(d, 2));
            }
        }
    }
    if (!sh->sao_luma)
        p->type[0] = 0;
    if (!sh->sao_chroma)
        p->type[1] = p->type[2] = 0;
}

// ---------------------------------------------------------------------------
// Slices

static bool ensure_gray(HevcSw *d);

static bool build_ref_lists(HevcSw *d, SliceInfo *si)
{
    const HevcSliceHeader *sh = &si->sh;
    const HevcSwRps *rps = d->rps;
    if (sh->slice_type == HEVC_SLICE_I)
        return true;
    for (int l = 0; l < (sh->slice_type == HEVC_SLICE_B ? 2 : 1); l++) {
        HevcSwFrame *tf[32];
        int32_t tp[32];
        bool tlt[32];
        int total = (int)sh->num_pic_total_curr, n = RT_MAX((int)sh->num_ref_idx[l], total), r = 0;
        while (r < n) {
            for (int pass = 0; pass < 3; pass++) {
                int which = l == 0 ? pass : (pass == 0 ? 1 : pass == 1 ? 0 : 2); // L1 starts with "after"
                int count = which == 0 ? rps->n_before : which == 1 ? rps->n_after : rps->n_lt;
                for (int i = 0; i < count && r < n && r < 32; i++) {
                    tf[r] = which == 0 ? rps->st_before[i] : which == 1 ? rps->st_after[i] : rps->lt_curr[i];
                    tp[r] = which == 0 ? rps->poc_before[i] : which == 1 ? rps->poc_after[i] : rps->poc_lt[i];
                    tlt[r] = which == 2;
                    r++;
                }
            }
            if (!rps->n_before && !rps->n_after && !rps->n_lt)
                break;
        }
        for (int i = 0; i < sh->num_ref_idx[l]; i++) {
            int k = sh->list_modification[l] ? sh->list_entry[l][i] : i;
            if ((k >= r || !tf[k]) && !ensure_gray(d))
                return false;
            if (k >= r) { // no reference at all: use the gray frame
                si->ref[l][i] = d->gray;
                si->ref_poc[l][i] = d->poc - 1;
                si->ref_lt[l][i] = false;
                continue;
            }
            si->ref[l][i] = tf[k] ? tf[k] : d->gray;
            si->ref_poc[l][i] = tp[k];
            si->ref_lt[l][i] = tlt[k];
        }
    }
    return true;
}

static bool ensure_gray(HevcSw *d)
{
    const HevcSwFrame *cur = d->cur;
    if (d->gray && d->gray->width == cur->width && d->gray->height == cur->height && d->gray->bps == cur->bps
        && d->gray->chroma == cur->chroma && d->gray->bit_depth[0] == cur->bit_depth[0]
        && d->gray->bit_depth[1] == cur->bit_depth[1])
        return true;
    hevc_sw_frame_free(d->gray);
    d->gray = hevc_sw_frame_alloc(d->sps);
    if (!d->gray)
        return false;
    HevcSwFrame *g = d->gray;
    size_t luma = (size_t)g->stride[0] * g->height, chroma = (size_t)g->stride[1] * (g->height >> g->sy) * 2;
    if (g->bps == 1) {
        memset(g->plane[0], 128, luma + chroma);
    } else {
        uint16_t *p = (uint16_t *)g->plane[0], y = (uint16_t)(1 << (g->bit_depth[0] - 1));
        uint16_t c = (uint16_t)(1 << (g->bit_depth[1] - 1));
        for (size_t i = 0; i < luma + chroma; i++)
            p[i] = i < luma ? y : c;
    }
    memset(g->col, 0, (size_t)g->col_stride * ((g->height + 15) >> 4) * sizeof(HevcColMv)); // no motion
    return true;
}

// Context variables at the start of a CTB that begins a substream or segment (9.3.1).
static void setup_contexts(HevcSw *d, bool segment_start)
{
    int rx = d->ctb_rs % d->w_ctb, ry = d->ctb_rs / d->w_ctb;
    bool tile_start = d->ctb_ts == 0 || d->tile_id[d->ctb_ts] != d->tile_id[d->ctb_ts - 1];
    bool row_start = false;
    for (int i = 0; i < d->pps->num_tile_columns; i++)
        if (rx == d->col_bd[i])
            row_start = true;
    if (tile_start) {
        init_contexts(d);
    } else if (d->pps->entropy_coding_sync && row_start) {
        int x = rx << d->ctb_log2, y = ry << d->ctb_log2;
        if (d->ctx_wpp_valid && sw_available(d, x, y, x + d->ctb_size, y - d->ctb_size)) {
            memcpy(d->ctx, d->ctx_wpp, sizeof(d->ctx));
            memcpy(d->stat_coeff, d->stat_wpp, sizeof(d->stat_coeff));
        } else {
            init_contexts(d);
        }
    } else if (segment_start && d->sh->dependent && d->ctx_ds_valid) {
        memcpy(d->ctx, d->ctx_ds, sizeof(d->ctx));
        memcpy(d->stat_coeff, d->stat_ds, sizeof(d->stat_coeff));
    } else {
        init_contexts(d);
    }
}

static void filter_rows(HevcSw *d, int decoded);

static bool decode_slice_segment(HevcSw *d, int slice_idx, const uint8_t *rbsp, size_t size)
{
    SliceInfo *si = &d->slices[slice_idx];
    d->si = si;
    d->sh = &si->sh;
    const HevcSliceHeader *sh = d->sh;
    // Inter prediction keeps its 14-bit intermediates in 16 bits, which holds
    // samples of up to 12 bits (the 16-bit profiles but Monochrome 16 are intra).
    if (sh->slice_type != HEVC_SLICE_I && (d->bd[0] > 12 || d->bd[1] > 12))
        return false;
    int total = d->w_ctb * d->h_ctb;
    d->ctb_rs = (int)sh->segment_address;
    d->ctb_ts = d->rs2ts[d->ctb_rs];
    cabac_start(&d->cabac, rbsp + sh->data_offset, rbsp + size);
    if (!sh->dependent) {
        d->first_qg = true;
        d->cu_qp_offset[0] = d->cu_qp_offset[1] = 0; // CuQpOffsetCb/Cr start at 0 in each slice
    }
    d->ctb_slice[d->ctb_rs] = (int16_t)slice_idx;
    setup_contexts(d, true);
    d->col_pic = NULL;
    if (sh->temporal_mvp && sh->slice_type != HEVC_SLICE_I)
        d->col_pic = si->ref[sh->slice_type == HEVC_SLICE_B && !sh->collocated_from_l0][sh->collocated_ref_idx];

    for (;;) {
        int rx = d->ctb_rs % d->w_ctb, ry = d->ctb_rs / d->w_ctb;
        if (d->col_pic) // temporal MV prediction reads collocated motion from this CTB row only
            sw_wait_row(d->col_pic, ry);
        d->ctb_slice[d->ctb_rs] = (int16_t)slice_idx;
        if (d->pps->entropy_coding_sync) {
            for (int i = 0; i < d->pps->num_tile_columns; i++)
                if (rx == d->col_bd[i])
                    d->first_qg = true;
        }
        if (d->pps->tiles_enabled && d->ctb_ts > 0 && d->tile_id[d->ctb_ts] != d->tile_id[d->ctb_ts - 1])
            d->first_qg = true;

        parse_sao(d, rx, ry);
        if (!coding_quadtree(d, rx << d->ctb_log2, ry << d->ctb_log2, d->ctb_log2, 0))
            return false;
        int end_of_segment = decode_terminate(d);
        if (d->row_filter && rx == d->w_ctb - 1)
            filter_rows(d, ry + 1);

        if (d->pps->entropy_coding_sync) { // keep contexts after the 2nd CTB of a row
            bool second = false;
            for (int i = 0; i < d->pps->num_tile_columns; i++)
                if (rx == d->col_bd[i] + 1 && d->col_bd[i + 1] > d->col_bd[i] + 1)
                    second = true;
            if (second) {
                memcpy(d->ctx_wpp, d->ctx, sizeof(d->ctx));
                memcpy(d->stat_wpp, d->stat_coeff, sizeof(d->stat_coeff));
                d->ctx_wpp_valid = true;
            }
        }
        d->ctb_ts++;
        if (end_of_segment)
            break;
        if (d->ctb_ts >= total || d->cabac.p > d->cabac.end + 2)
            return false;
        d->ctb_rs = d->ts2rs[d->ctb_ts];
        d->ctb_slice[d->ctb_rs] = (int16_t)slice_idx;

        bool new_tile = d->pps->tiles_enabled && d->tile_id[d->ctb_ts] != d->tile_id[d->ctb_ts - 1];
        bool new_row = false;
        if (d->pps->entropy_coding_sync) {
            int nx = d->ctb_rs % d->w_ctb;
            for (int i = 0; i < d->pps->num_tile_columns; i++)
                if (nx == d->col_bd[i])
                    new_row = true;
        }
        if (new_tile || new_row) {
            decode_terminate(d); // end_of_subset_one_bit, then byte_alignment()
            cabac_start(&d->cabac, d->cabac.p, d->cabac.end);
            setup_contexts(d, false);
        }
    }
    if (d->pps->dependent_slice_segments) {
        memcpy(d->ctx_ds, d->ctx, sizeof(d->ctx));
        memcpy(d->stat_ds, d->stat_coeff, sizeof(d->stat_coeff));
        d->ctx_ds_valid = true;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Picture driver

HevcSw *sw_context_create(void)
{
    init_scans(); // before any thread starts
    return rt_alloc(sizeof(HevcSw));
}

static void free_grids(HevcSw *d)
{
    rt_free(d->ctb_slice);
    rt_free(d->sao);
    rt_free(d->bflags);
    rt_free(d->ct_depth);
    rt_free(d->ipm);
    rt_free(d->qp);
    rt_free(d->mvf);
    d->ctb_slice = NULL;
    d->sao = NULL;
    d->bflags = d->ct_depth = d->ipm = NULL;
    d->qp = NULL;
    d->mvf = NULL;
    rt_free(d->bs);
    d->bs = NULL;
}

void sw_context_destroy(HevcSw *d)
{
    if (!d)
        return;
    free_grids(d);
    rt_free(d->rs2ts);
    rt_free(d->ts2rs);
    rt_free(d->tile_id);
    rt_free(d->min_tb_zs);
    rt_free(d->slices);
    rt_free(d->rbsp);
    rt_free(d->filter_copy);
    hevc_sw_frame_free(d->gray);
    rt_free(d);
}

static bool setup_picture(HevcSw *d, const HevcSps *sps, const HevcPps *pps)
{
    bool resize = !d->sps || d->w != (int)sps->width || d->h != (int)sps->height || d->ctb_log2 != (int)sps->ctb_log2
               || d->min_tb_log2 != sps->log2_min_tb;
    d->sps = sps;
    d->pps = pps;
    d->bd[0] = sps->bit_depth_luma;
    d->bd[1] = sps->bit_depth_chroma;
    d->qp_bd[0] = 6 * (d->bd[0] - 8);
    d->qp_bd[1] = 6 * (d->bd[1] - 8);
    d->hbd = d->bd[0] > 8 || d->bd[1] > 8;
    d->bps = d->hbd ? 2 : 1;
    d->chroma = sps->chroma_array_type;
    if (d->cur->bps != d->bps || d->bd[0] > 16 || d->bd[1] > 16 || sps->separate_colour_plane
        || d->cur->chroma != sps->chroma_format_idc)
        return false; // the frame was made for another format (separate colour planes aren't decoded)
    d->sx = d->cur->sx;
    d->sy = d->cur->sy;
    for (int c = 0; c < 2; c++)
        d->log2_range[c] = sps->extended_precision ? RT_MAX(15, d->bd[c] + 6) : 15;
    d->w = (int)sps->width;
    d->h = (int)sps->height;
    d->cw = d->w >> d->sx;
    d->ch = d->h >> d->sy;
    d->ctb_log2 = (int)sps->ctb_log2;
    d->ctb_size = 1 << d->ctb_log2;
    d->w_ctb = (int)sps->width_in_ctbs;
    d->h_ctb = (int)sps->height_in_ctbs;
    d->min_cb_log2 = sps->log2_min_cb;
    d->min_tb_log2 = sps->log2_min_tb;
    d->max_tb_log2 = sps->log2_min_tb + sps->log2_diff_max_min_tb;
    d->qg_log2 = d->ctb_log2 - pps->diff_cu_qp_delta_depth;
    d->w4 = (d->w + 3) >> 2;
    d->h4 = (d->h + 3) >> 2;
    if (resize) {
        free_grids(d);
        size_t n4 = (size_t)d->w4 * d->h4, nctb = (size_t)d->w_ctb * d->h_ctb;
        d->ctb_slice = rt_alloc(nctb * sizeof(int16_t));
        d->sao = rt_alloc(nctb * sizeof(SaoParams));
        d->bflags = rt_alloc(n4);
        d->ct_depth = rt_alloc(n4);
        d->ipm = rt_alloc(n4);
        d->qp = rt_alloc(n4);
        d->mvf = rt_alloc(n4 * sizeof(MvField));
        d->bs = rt_alloc(n4);
        if (!d->ctb_slice || !d->sao || !d->bflags || !d->ct_depth || !d->ipm || !d->qp || !d->mvf || !d->bs)
            return false;
    }
    if (resize || !d->tables_valid || memcmp(&d->tables_sps, sps, sizeof(*sps))
        || memcmp(&d->tables_pps, pps, sizeof(*pps)))
        build_tables(d);
    size_t copy_size = ((size_t)d->cur->stride[0] * d->h + (size_t)d->cur->stride[1] * d->ch * 2) * d->bps;
    if (d->filter_copy_size < copy_size) {
        rt_free(d->filter_copy);
        d->filter_copy = rt_alloc(copy_size);
        d->filter_copy_size = d->filter_copy ? copy_size : 0;
        if (!d->filter_copy)
            return false;
    }
    for (int i = 0; i < d->w_ctb * d->h_ctb; i++)
        d->ctb_slice[i] = -1;
    memset(d->bflags, 0, (size_t)d->w4 * d->h4);
    d->has_nofilt = false;
    d->ctx_wpp_valid = d->ctx_ds_valid = false;
    d->row_filter = pps->num_tile_columns <= 1;
    d->any_deblock = false;
    d->rows_col = d->rows_deblocked = d->rows_sao = 0;
    d->sao_prev_copied = false;
    return true;
}

// Keep the motion of CTB rows [r0, r1) for temporal MV prediction by later pictures.
static void store_col_motion(HevcSw *d, int r0, int r1)
{
    HevcSwFrame *f = d->cur;
    for (int y = r0 << d->ctb_log2; y < RT_MIN(r1 << d->ctb_log2, d->h); y += 16) {
        for (int x = 0; x < d->w; x += 16) {
            const MvField *m = &d->mvf[sw_idx4(d, x, y)];
            HevcColMv *c = &f->col[(y >> 4) * f->col_stride + (x >> 4)];
            memset(c, 0, sizeof(*c));
            int s = d->ctb_slice[(y >> d->ctb_log2) * d->w_ctb + (x >> d->ctb_log2)];
            if (s < 0 || (d->bflags[sw_idx4(d, x, y)] & BF_INTRA))
                continue;
            const SliceInfo *si = &d->slices[s];
            c->pred = m->pred;
            for (int l = 0; l < 2; l++) {
                if (!(m->pred & (1 << l)))
                    continue;
                c->mv[l] = m->mv[l];
                c->ref_poc[l] = si->ref_poc[l][m->ref_idx[l]];
                if (si->ref_lt[l][m->ref_idx[l]])
                    c->lt |= (uint8_t)(1 << l);
            }
        }
    }
}

// Rows [0, decoded) are reconstructed: run the loop filters as far as they
// can go (see hevc_sw_filter.c) and publish the rows that became final.
static void filter_rows(HevcSw *d, int decoded)
{
    if (decoded > d->rows_col) {
        store_col_motion(d, d->rows_col, decoded);
        d->rows_col = decoded;
    }
    int deblock_to = decoded >= d->h_ctb ? d->h_ctb : decoded - 1;
    while (d->rows_deblocked < deblock_to)
        sw_deblock_row(d, d->rows_deblocked++);
    int sao_to = d->rows_deblocked >= d->h_ctb ? d->h_ctb : d->rows_deblocked - 1;
    if (d->rows_sao >= sao_to)
        return;
    while (d->rows_sao < sao_to)
        sw_sao_row(d, d->rows_sao++);
    sw_set_progress(d->cur, d->rows_sao);
}

bool sw_decode_picture(HevcSw *d, const HevcParams *ps, int32_t poc, HevcSwFrame *out, const HevcSwRps *rps,
                       const HevcSwNal *nals, int nal_count)
{
    d->ps = ps;
    d->cur = out;
    d->poc = poc;
    d->rps = rps;
    d->slice_count = 0;
    out->poc = poc;
    bool ok = true;
    bool started = false;

    for (int i = 0; i < nal_count; i++) {
        if (nals[i].size > d->rbsp_cap) {
            rt_free(d->rbsp);
            d->rbsp_cap = nals[i].size + 4096;
            d->rbsp = rt_alloc(d->rbsp_cap);
            if (!d->rbsp)
                return false;
        }
        size_t n = bits_unescape(nals[i].data, nals[i].size, d->rbsp);
        if (d->slice_count == d->slice_cap) {
            d->slice_cap = d->slice_cap ? d->slice_cap * 2 : 16;
            SliceInfo *grown = rt_alloc((size_t)d->slice_cap * sizeof(SliceInfo));
            if (!grown)
                return false;
            if (d->slices)
                memcpy(grown, d->slices, (size_t)d->slice_count * sizeof(SliceInfo));
            rt_free(d->slices);
            d->slices = grown;
        }
        int prev = -1; // latest independent segment
        for (int k = d->slice_count - 1; k >= 0 && prev < 0; k--)
            if (!d->slices[k].sh.dependent)
                prev = k;
        SliceInfo *si = &d->slices[d->slice_count];
        memset(si, 0, sizeof(*si));
        if (!hevc_parse_slice_header(ps, d->rbsp, n, prev >= 0 ? &d->slices[prev].sh : NULL, &si->sh)) {
            ok = false;
            continue;
        }
        const HevcPps *pps = &ps->pps[si->sh.pps_id];
        if (!started) {
            if (!si->sh.first_slice_in_pic || !setup_picture(d, &ps->sps[pps->sps_id], pps))
                return false;
            started = true;
        }
        if (!si->sh.deblocking_disabled)
            d->any_deblock = true;
        if (si->sh.dependent) {
            const SliceInfo *p = &d->slices[prev];
            si->slice_addr = p->slice_addr;
            memcpy(si->ref, p->ref, sizeof(si->ref));
            memcpy(si->ref_poc, p->ref_poc, sizeof(si->ref_poc));
            memcpy(si->ref_lt, p->ref_lt, sizeof(si->ref_lt));
        } else {
            si->slice_addr = si->sh.segment_address;
            if (!build_ref_lists(d, si)) {
                ok = false;
                continue;
            }
        }
        bool nbp = true; // NoBackwardPredFlag (8.5.3.2.9)
        for (int l = 0; l < 2; l++)
            for (int k = 0; k < si->sh.num_ref_idx[l]; k++)
                if (si->ref_poc[l][k] > poc)
                    nbp = false;
        d->no_backward_pred = nbp;
        int idx = d->slice_count++;
        if (!decode_slice_segment(d, idx, d->rbsp, n))
            ok = false;
    }
    if (!started)
        return false;
    filter_rows(d, d->h_ctb);
    return ok;
}
