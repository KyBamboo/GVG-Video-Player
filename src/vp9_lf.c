// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9_lf.c - the VP9 loop filter, ported from libvpx (vp9/common/
// vp9_loopfilter.c, vpx_dsp/loopfilter.c).
//
// As blocks are decoded, each 64x64 superblock gathers bit masks of the
// 8x8 block edges to filter (vp9_lf_build_mask), sorted by filter size:
// 16-wide on the edges of 16x16 and 32x32 transforms, 8-wide on 8x8 ones
// and on every 32 pixels, 4-wide otherwise, plus the inner edges of 4x4
// transforms. Once the frame is reconstructed, each superblock is filtered
// plane by plane: vertical edges first, then horizontal ones.
#include "vp9_int.h"
#ifdef __SSE2__
#include <emmintrin.h>
#endif

// ---------------------------------------------------------------------------
// Masks

static const uint64_t left_64x64_txform_mask[4] = {
    0xffffffffffffffffULL, 0xffffffffffffffffULL, 0x5555555555555555ULL, 0x1111111111111111ULL,
};
static const uint64_t above_64x64_txform_mask[4] = {
    0xffffffffffffffffULL, 0xffffffffffffffffULL, 0x00ff00ff00ff00ffULL, 0x000000ff000000ffULL,
};
static const uint64_t left_prediction_mask[13] = {
    0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL,
    0x0000000000000101ULL, 0x0000000000000001ULL, 0x0000000000000101ULL, 0x0000000001010101ULL,
    0x0000000000000101ULL, 0x0000000001010101ULL, 0x0101010101010101ULL, 0x0000000001010101ULL,
    0x0101010101010101ULL,
};
static const uint64_t above_prediction_mask[13] = {
    0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL,
    0x0000000000000001ULL, 0x0000000000000003ULL, 0x0000000000000003ULL, 0x0000000000000003ULL,
    0x000000000000000fULL, 0x000000000000000fULL, 0x000000000000000fULL, 0x00000000000000ffULL,
    0x00000000000000ffULL,
};
static const uint64_t size_mask[13] = {
    0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL, 0x0000000000000001ULL,
    0x0000000000000101ULL, 0x0000000000000003ULL, 0x0000000000000303ULL, 0x0000000003030303ULL,
    0x0000000000000f0fULL, 0x000000000f0f0f0fULL, 0x0f0f0f0f0f0f0f0fULL, 0x00000000ffffffffULL,
    0xffffffffffffffffULL,
};
static const uint64_t left_border = 0x1111111111111111ULL;
static const uint64_t above_border = 0x000000ff000000ffULL;

static const uint16_t left_64x64_txform_mask_uv[4] = { 0xffff, 0xffff, 0x5555, 0x1111 };
static const uint16_t above_64x64_txform_mask_uv[4] = { 0xffff, 0xffff, 0x0f0f, 0x000f };
static const uint16_t left_prediction_mask_uv[13] = {
    0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0011, 0x0001, 0x0011, 0x1111, 0x0011, 0x1111,
};
static const uint16_t above_prediction_mask_uv[13] = {
    0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0003, 0x0003, 0x0003, 0x000f, 0x000f,
};
static const uint16_t size_mask_uv[13] = {
    0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0001, 0x0011, 0x0003, 0x0033, 0x3333, 0x00ff, 0xffff,
};
static const uint16_t left_border_uv = 0x1111;
static const uint16_t above_border_uv = 0x000f;

static const uint8_t mode_lf_lut[14] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1 }; // ZEROMV uses mode delta 0

// 8x8 blocks of a superblock that start a 16x16 area (they set the chroma masks)
static const uint8_t first_block_in_16x16[8][8] = {
    { 1, 0, 1, 0, 1, 0, 1, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 }, { 1, 0, 1, 0, 1, 0, 1, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 },
    { 1, 0, 1, 0, 1, 0, 1, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 }, { 1, 0, 1, 0, 1, 0, 1, 0 }, { 0, 0, 0, 0, 0, 0, 0, 0 },
};

static inline int filter_level(const Vp9Decoder *d, const Vp9ModeInfo *mi)
{
    return d->lf_lvl[mi->segment_id][mi->ref_frame[0]][mode_lf_lut[mi->mode]];
}

// Limits for the frame's sharpness, and filter levels by segment, reference
// and mode (vp9_loop_filter_frame_init).
void vp9_lf_frame_init(Vp9Decoder *d)
{
    int sharp = d->lf_sharpness;
    for (int lvl = 0; lvl < 64; lvl++) {
        int limit = lvl >> ((sharp > 0) + (sharp > 4));
        if (sharp > 0 && limit > 9 - sharp)
            limit = 9 - sharp;
        if (limit < 1)
            limit = 1;
        d->lf_lim[lvl] = (uint8_t)limit;
        d->lf_mblim[lvl] = (uint8_t)(2 * (lvl + 2) + limit);
        d->lf_hev_thr[lvl] = (uint8_t)(lvl >> 4);
    }
    int scale = 1 << (d->lf_level >> 5);
    for (int seg = 0; seg < 8; seg++) {
        int lvl_seg = d->lf_level;
        if (d->seg.enabled && (d->seg.feature_mask[seg] >> SEG_LVL_ALT_LF & 1)) {
            int data = d->seg.feature_data[seg][SEG_LVL_ALT_LF];
            lvl_seg = RT_CLAMP(d->seg.abs_delta ? data : d->lf_level + data, 0, 63);
        }
        if (!d->lf_delta_enabled) {
            memset(d->lf_lvl[seg], lvl_seg, sizeof(d->lf_lvl[seg]));
        } else {
            int intra_lvl = lvl_seg + d->lf_ref_deltas[INTRA_FRAME] * scale;
            d->lf_lvl[seg][INTRA_FRAME][0] = (uint8_t)RT_CLAMP(intra_lvl, 0, 63);
            for (int ref = LAST_FRAME; ref <= ALTREF_FRAME; ++ref)
                for (int mode = 0; mode < 2; ++mode) {
                    int inter_lvl = lvl_seg + d->lf_ref_deltas[ref] * scale + d->lf_mode_deltas[mode] * scale;
                    d->lf_lvl[seg][ref][mode] = (uint8_t)RT_CLAMP(inter_lvl, 0, 63);
                }
        }
    }
    memset(d->lfm, 0, sizeof(Vp9LoopFilterMask) * (size_t)d->sb_rows * (size_t)d->sb_cols);
}

// Add a decoded block's edges to its superblock's masks (vp9_build_mask).
void vp9_lf_build_mask(Vp9Decoder *d, const Vp9ModeInfo *mi, int mi_row, int mi_col, int bw, int bh)
{
    int block_size = mi->sb_type, tx_size_y = mi->tx_size;
    int tx_size_uv = uv_txsize_lookup[block_size][tx_size_y][1][1];
    int level = filter_level(d, mi);
    Vp9LoopFilterMask *lfm = &d->lfm[(mi_row >> 3) * d->sb_cols + (mi_col >> 3)];
    int row_in_sb = mi_row & 7, col_in_sb = mi_col & 7;
    int shift_y = col_in_sb + (row_in_sb << 3), shift_uv = (col_in_sb >> 1) + ((row_in_sb >> 1) << 2);
    bool build_uv = first_block_in_16x16[row_in_sb][col_in_sb];
    if (!level)
        return;
    for (int i = 0, index = shift_y; i < bh; i++, index += 8)
        memset(&lfm->lfl_y[index], level, (size_t)bw);

    // The block's own edges
    lfm->above_y[tx_size_y] |= above_prediction_mask[block_size] << shift_y;
    lfm->left_y[tx_size_y] |= left_prediction_mask[block_size] << shift_y;
    if (build_uv) {
        lfm->above_uv[tx_size_uv] |= (uint16_t)(above_prediction_mask_uv[block_size] << shift_uv);
        lfm->left_uv[tx_size_uv] |= (uint16_t)(left_prediction_mask_uv[block_size] << shift_uv);
    }
    // Skipped inter blocks have no transform edges inside
    if (mi->skip && mi->ref_frame[0] > INTRA_FRAME)
        return;
    lfm->above_y[tx_size_y] |= (size_mask[block_size] & above_64x64_txform_mask[tx_size_y]) << shift_y;
    lfm->left_y[tx_size_y] |= (size_mask[block_size] & left_64x64_txform_mask[tx_size_y]) << shift_y;
    if (build_uv) {
        lfm->above_uv[tx_size_uv] |=
            (uint16_t)((size_mask_uv[block_size] & above_64x64_txform_mask_uv[tx_size_uv]) << shift_uv);
        lfm->left_uv[tx_size_uv] |=
            (uint16_t)((size_mask_uv[block_size] & left_64x64_txform_mask_uv[tx_size_uv]) << shift_uv);
    }
    if (tx_size_y == TX_4X4)
        lfm->int_4x4_y |= size_mask[block_size] << shift_y;
    if (build_uv && tx_size_uv == TX_4X4)
        lfm->int_4x4_uv |= (uint16_t)((size_mask_uv[block_size] & 0xffff) << shift_uv);
}

// Wide filters on 32x32 transforms as on 16x16, 8-wide on every 32 pixels,
// nothing outside the picture or on its left edge (vp9_adjust_mask).
static void adjust_mask(const Vp9Decoder *d, int mi_row, int mi_col, Vp9LoopFilterMask *lfm)
{
    lfm->left_y[TX_16X16] |= lfm->left_y[TX_32X32];
    lfm->above_y[TX_16X16] |= lfm->above_y[TX_32X32];
    lfm->left_uv[TX_16X16] |= lfm->left_uv[TX_32X32];
    lfm->above_uv[TX_16X16] |= lfm->above_uv[TX_32X32];

    lfm->left_y[TX_8X8] |= lfm->left_y[TX_4X4] & left_border;
    lfm->left_y[TX_4X4] &= ~left_border;
    lfm->above_y[TX_8X8] |= lfm->above_y[TX_4X4] & above_border;
    lfm->above_y[TX_4X4] &= ~above_border;
    lfm->left_uv[TX_8X8] |= lfm->left_uv[TX_4X4] & left_border_uv;
    lfm->left_uv[TX_4X4] &= (uint16_t)~left_border_uv;
    lfm->above_uv[TX_8X8] |= lfm->above_uv[TX_4X4] & above_border_uv;
    lfm->above_uv[TX_4X4] &= (uint16_t)~above_border_uv;

    if (mi_row + 8 > d->mi_rows) {
        uint64_t rows = (uint64_t)(d->mi_rows - mi_row);
        uint64_t mask_y = ((uint64_t)1 << (rows << 3)) - 1;
        uint16_t mask_uv = (uint16_t)(((uint16_t)1 << (((rows + 1) >> 1) << 2)) - 1);
        for (int i = 0; i < TX_32X32; i++) {
            lfm->left_y[i] &= mask_y;
            lfm->above_y[i] &= mask_y;
            lfm->left_uv[i] &= mask_uv;
            lfm->above_uv[i] &= mask_uv;
        }
        lfm->int_4x4_y &= mask_y;
        lfm->int_4x4_uv &= mask_uv;
        // No wide filter on the last chroma row
        if (rows == 1) {
            lfm->above_uv[TX_8X8] |= lfm->above_uv[TX_16X16];
            lfm->above_uv[TX_16X16] = 0;
        }
        if (rows == 5) {
            lfm->above_uv[TX_8X8] |= lfm->above_uv[TX_16X16] & 0xff00;
            lfm->above_uv[TX_16X16] &= (uint16_t)~(lfm->above_uv[TX_16X16] & 0xff00);
        }
    }
    if (mi_col + 8 > d->mi_cols) {
        uint64_t columns = (uint64_t)(d->mi_cols - mi_col);
        uint64_t mask_y = ((1u << columns) - 1) * 0x0101010101010101ULL;
        uint16_t mask_uv = (uint16_t)(((1u << ((columns + 1) >> 1)) - 1) * 0x1111);
        uint16_t mask_uv_int = (uint16_t)(((1u << (columns >> 1)) - 1) * 0x1111); // inner edges: one more column off
        for (int i = 0; i < TX_32X32; i++) {
            lfm->left_y[i] &= mask_y;
            lfm->above_y[i] &= mask_y;
            lfm->left_uv[i] &= mask_uv;
            lfm->above_uv[i] &= mask_uv;
        }
        lfm->int_4x4_y &= mask_y;
        lfm->int_4x4_uv &= mask_uv_int;
        if (columns == 1) {
            lfm->left_uv[TX_8X8] |= lfm->left_uv[TX_16X16];
            lfm->left_uv[TX_16X16] = 0;
        }
        if (columns == 5) {
            lfm->left_uv[TX_8X8] |= (lfm->left_uv[TX_16X16] & 0xcccc);
            lfm->left_uv[TX_16X16] &= (uint16_t)~(lfm->left_uv[TX_16X16] & 0xcccc);
        }
    }
    if (mi_col == 0) {
        for (int i = 0; i < TX_32X32; i++) {
            lfm->left_y[i] &= 0xfefefefefefefefeULL;
            lfm->left_uv[i] &= 0xeeee;
        }
    }
}

#define BD 8
#include "vp9_lf_tmpl.h"
#undef BD
#define BD 10
#include "vp9_lf_tmpl.h"
#undef BD
#define BD 12
#include "vp9_lf_tmpl.h"
#undef BD

// Filter one superblock (libvpx's loop_filter_rows, a superblock at a time).
// Its edges reach into the superblocks above and to the left: those, and the
// one above and to the right, must be done.
void vp9_lf_sb(Vp9Decoder *d, int mi_row, int mi_col)
{
    Vp9LoopFilterMask *lfm = &d->lfm[(mi_row >> 3) * d->sb_cols + (mi_col >> 3)];
    adjust_mask(d, mi_row, mi_col, lfm);
    if (d->bit_depth == 8)
        filter_sb_8(d, mi_row, mi_col, lfm);
    else if (d->bit_depth == 10)
        filter_sb_10(d, mi_row, mi_col, lfm);
    else
        filter_sb_12(d, mi_row, mi_col, lfm);
}
