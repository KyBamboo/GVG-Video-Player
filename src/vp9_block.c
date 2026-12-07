// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9_block.c - VP9 block decoding: one tile's partitions, block modes,
// motion vectors and coefficient tokens, reconstructing each block (with
// vp9_recon.c) as it is read. A port of libvpx's vp9_decodemv.c,
// vp9_detokenize.c and the block functions of vp9_decodeframe.c, including
// their quirks: an inter block of 8x8 or more without coefficients counts as
// skipped for the contexts of the blocks after it, and intra-only frames
// read their modes with the key frame probabilities.
#include "vp9_int.h"
#ifndef _MSC_VER
#include <cpuid.h>
#endif

// ---------------------------------------------------------------------------
// Tables built once

uint8_t vp9_pareto_full[255][8];
bool vp9_ssse3;
static uint8_t coefband_8x8plus[1024];
static int16_t nb_4x4[3][34], nb_8x8[3][130], nb_16x16[3][514], nb_32x32[2050];

typedef struct ScanOrder {
    const int16_t *scan, *nb;
} ScanOrder;

static ScanOrder scan_orders[4][4]; // [transform size][transform type]

static const uint8_t coefband_4x4[16] = { 0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 5, 5, 5 };
static const uint8_t intra_mode_to_tx_type[10] = { DCT_DCT, ADST_DCT, DCT_ADST, DCT_DCT, ADST_ADST,
                                                   ADST_DCT, DCT_ADST, DCT_ADST, ADST_DCT, ADST_ADST };
static const int8_t segment_tree[14] = { 2, 4, 6, 8, 10, 12, 0, -1, -2, -3, -4, -5, -6, -7 };
static const uint8_t cat1_prob[1] = { 159 };
static const uint8_t cat2_prob[2] = { 165, 145 };
static const uint8_t cat3_prob[3] = { 173, 148, 140 };
static const uint8_t cat4_prob[4] = { 176, 155, 140, 135 };
static const uint8_t cat5_prob[5] = { 180, 157, 141, 134, 130 };
static const uint8_t cat6_prob[18] = { 255, 255, 255, 255, 254, 254, 254, 252, 249, 243, 230, 196, 177, 153, 140,
                                       133, 130, 129 }; // 12 bits; 10 bits skip 2, 8 bits skip 4

// Each position's two context neighbours (raster positions): above and left
// in the default scans, the one above in the column scans, the one to the
// left in the row scans, and a zero pair after the last position.
static void init_neighbors(const int16_t *scan, int l, int kind, int16_t *nb)
{
    nb[0] = nb[1] = 0;
    for (int n = 1; n < l * l; n++) {
        int rc = scan[n], i = rc / l, j = rc % l, a, b;
        if (i > 0 && j > 0) {
            if (kind == DCT_ADST) // column scan
                a = b = (i - 1) * l + j;
            else if (kind == ADST_DCT) // row scan
                a = b = i * l + j - 1;
            else {
                a = (i - 1) * l + j;
                b = i * l + j - 1;
            }
        } else if (i > 0) {
            a = b = (i - 1) * l + j;
        } else {
            a = b = i * l + j - 1;
        }
        nb[2 * n] = (int16_t)a;
        nb[2 * n + 1] = (int16_t)b;
    }
    nb[2 * l * l] = nb[2 * l * l + 1] = 0;
}

static BOOL CALLBACK init_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
#ifdef _MSC_VER
    int r[4];
    __cpuid(r, 1);
    vp9_ssse3 = (r[2] & (1 << 9)) != 0; // (SSSE3: leaf 1's ECX bit 9)
#else
    unsigned eax, ebx, ecx, edx;
    vp9_ssse3 = __get_cpuid(1, &eax, &ebx, &ecx, &edx) && (ecx & bit_SSSE3);
#endif
    for (int k = 0; k < 128; k++)
        memcpy(vp9_pareto_full[2 * k], pareto8_even[k], 8);
    for (int r = 1; r < 255; r += 2)
        for (int n = 0; n < 8; n++)
            vp9_pareto_full[r][n] = (uint8_t)((vp9_pareto_full[r - 1][n] + vp9_pareto_full[r + 1][n]) >> 1);
    static const uint8_t first[22] = { 0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5 };
    memset(coefband_8x8plus, 5, sizeof(coefband_8x8plus));
    memcpy(coefband_8x8plus, first, sizeof(first));

    static const int16_t *const scans[3][3] = {
        { default_scan_4x4, row_scan_4x4, col_scan_4x4 },
        { default_scan_8x8, row_scan_8x8, col_scan_8x8 },
        { default_scan_16x16, row_scan_16x16, col_scan_16x16 },
    };
    int16_t *const nbs[3][3] = {
        { nb_4x4[0], nb_4x4[1], nb_4x4[2] },
        { nb_8x8[0], nb_8x8[1], nb_8x8[2] },
        { nb_16x16[0], nb_16x16[1], nb_16x16[2] },
    };
    for (int tx = 0; tx < 3; tx++) {
        for (int k = 0; k < 3; k++) // default, row (ADST_DCT), column (DCT_ADST)
            init_neighbors(scans[tx][k], 4 << tx, k == 0 ? DCT_DCT : k == 1 ? ADST_DCT : DCT_ADST, nbs[tx][k]);
        scan_orders[tx][DCT_DCT] = scan_orders[tx][ADST_ADST] = (ScanOrder){ scans[tx][0], nbs[tx][0] };
        scan_orders[tx][ADST_DCT] = (ScanOrder){ scans[tx][1], nbs[tx][1] };
        scan_orders[tx][DCT_ADST] = (ScanOrder){ scans[tx][2], nbs[tx][2] };
    }
    init_neighbors(default_scan_32x32, 32, DCT_DCT, nb_32x32);
    for (int k = 0; k < 4; k++)
        scan_orders[TX_32X32][k] = (ScanOrder){ default_scan_32x32, nb_32x32 };
    return TRUE;
}

void vp9_init_tables(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, init_once, NULL, NULL);
}

// ---------------------------------------------------------------------------
// Contexts (vp9_pred_common.h/.c)

static inline bool is_inter(const Vp9ModeInfo *mi)
{
    return mi->ref_frame[0] > INTRA_FRAME;
}

static inline bool has_second_ref(const Vp9ModeInfo *mi)
{
    return mi->ref_frame[1] > INTRA_FRAME;
}

static inline bool seg_feature_active(const Vp9Decoder *d, int segment_id, int feature)
{
    return d->seg.enabled && (d->seg.feature_mask[segment_id] >> feature & 1);
}

static int intra_inter_context(const Vp9Tile *t)
{
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    if (above && left) {
        bool above_intra = !is_inter(above), left_intra = !is_inter(left);
        return left_intra && above_intra ? 3 : left_intra || above_intra;
    }
    if (above || left)
        return 2 * !is_inter(above ? above : left);
    return 0;
}

static int reference_mode_context(const Vp9Decoder *d, const Vp9Tile *t)
{
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    int fixed = d->comp_fixed_ref;
    if (above && left) {
        if (!has_second_ref(above) && !has_second_ref(left))
            return (above->ref_frame[0] == fixed) ^ (left->ref_frame[0] == fixed);
        if (!has_second_ref(above))
            return 2 + (above->ref_frame[0] == fixed || !is_inter(above));
        if (!has_second_ref(left))
            return 2 + (left->ref_frame[0] == fixed || !is_inter(left));
        return 4;
    }
    if (above || left) {
        const Vp9ModeInfo *edge = above ? above : left;
        return !has_second_ref(edge) ? edge->ref_frame[0] == fixed : 3;
    }
    return 1;
}

static int comp_ref_context(const Vp9Decoder *d, const Vp9Tile *t)
{
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    int fix_ref_idx = d->sign_bias[d->comp_fixed_ref], var_ref_idx = !fix_ref_idx;
    int var0 = d->comp_var_ref[0], var1 = d->comp_var_ref[1];
    if (above && left) {
        bool above_intra = !is_inter(above), left_intra = !is_inter(left);
        if (above_intra && left_intra)
            return 2;
        if (above_intra || left_intra) {
            const Vp9ModeInfo *edge = above_intra ? left : above;
            if (!has_second_ref(edge))
                return 1 + 2 * (edge->ref_frame[0] != var1);
            return 1 + 2 * (edge->ref_frame[var_ref_idx] != var1);
        }
        bool l_sg = !has_second_ref(left), a_sg = !has_second_ref(above);
        int vrfa = a_sg ? above->ref_frame[0] : above->ref_frame[var_ref_idx];
        int vrfl = l_sg ? left->ref_frame[0] : left->ref_frame[var_ref_idx];
        if (vrfa == vrfl && var1 == vrfa)
            return 0;
        if (l_sg && a_sg) {
            if ((vrfa == d->comp_fixed_ref && vrfl == var0) || (vrfl == d->comp_fixed_ref && vrfa == var0))
                return 4;
            return vrfa == vrfl ? 3 : 1;
        }
        if (l_sg || a_sg) {
            int vrfc = l_sg ? vrfa : vrfl, rfs = a_sg ? vrfa : vrfl;
            if (vrfc == var1 && rfs != var1)
                return 1;
            if (rfs == var1 && vrfc != var1)
                return 2;
            return 4;
        }
        return vrfa == vrfl ? 4 : 2;
    }
    if (above || left) {
        const Vp9ModeInfo *edge = above ? above : left;
        if (!is_inter(edge))
            return 2;
        if (has_second_ref(edge))
            return 4 * (edge->ref_frame[var_ref_idx] != var1);
        return 3 * (edge->ref_frame[0] != var1);
    }
    return 2;
}

static int single_ref_p1_context(const Vp9Tile *t)
{
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    if (above && left) {
        bool above_intra = !is_inter(above), left_intra = !is_inter(left);
        if (above_intra && left_intra)
            return 2;
        if (above_intra || left_intra) {
            const Vp9ModeInfo *edge = above_intra ? left : above;
            if (!has_second_ref(edge))
                return 4 * (edge->ref_frame[0] == LAST_FRAME);
            return 1 + (edge->ref_frame[0] == LAST_FRAME || edge->ref_frame[1] == LAST_FRAME);
        }
        bool above_two = has_second_ref(above), left_two = has_second_ref(left);
        int above0 = above->ref_frame[0], above1 = above->ref_frame[1];
        int left0 = left->ref_frame[0], left1 = left->ref_frame[1];
        if (above_two && left_two)
            return 1 + (above0 == LAST_FRAME || above1 == LAST_FRAME || left0 == LAST_FRAME || left1 == LAST_FRAME);
        if (above_two || left_two) {
            int rfs = !above_two ? above0 : left0;
            int crf1 = above_two ? above0 : left0, crf2 = above_two ? above1 : left1;
            if (rfs == LAST_FRAME)
                return 3 + (crf1 == LAST_FRAME || crf2 == LAST_FRAME);
            return crf1 == LAST_FRAME || crf2 == LAST_FRAME;
        }
        return 2 * (above0 == LAST_FRAME) + 2 * (left0 == LAST_FRAME);
    }
    if (above || left) {
        const Vp9ModeInfo *edge = above ? above : left;
        if (!is_inter(edge))
            return 2;
        if (!has_second_ref(edge))
            return 4 * (edge->ref_frame[0] == LAST_FRAME);
        return 1 + (edge->ref_frame[0] == LAST_FRAME || edge->ref_frame[1] == LAST_FRAME);
    }
    return 2;
}

static int single_ref_p2_context(const Vp9Tile *t)
{
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    if (above && left) {
        bool above_intra = !is_inter(above), left_intra = !is_inter(left);
        if (above_intra && left_intra)
            return 2;
        if (above_intra || left_intra) {
            const Vp9ModeInfo *edge = above_intra ? left : above;
            if (!has_second_ref(edge)) {
                if (edge->ref_frame[0] == LAST_FRAME)
                    return 3;
                return 4 * (edge->ref_frame[0] == GOLDEN_FRAME);
            }
            return 1 + 2 * (edge->ref_frame[0] == GOLDEN_FRAME || edge->ref_frame[1] == GOLDEN_FRAME);
        }
        bool above_two = has_second_ref(above), left_two = has_second_ref(left);
        int above0 = above->ref_frame[0], above1 = above->ref_frame[1];
        int left0 = left->ref_frame[0], left1 = left->ref_frame[1];
        if (above_two && left_two) {
            if (above0 == left0 && above1 == left1)
                return 3 * (above0 == GOLDEN_FRAME || above1 == GOLDEN_FRAME || left0 == GOLDEN_FRAME ||
                            left1 == GOLDEN_FRAME);
            return 2;
        }
        if (above_two || left_two) {
            int rfs = !above_two ? above0 : left0;
            int crf1 = above_two ? above0 : left0, crf2 = above_two ? above1 : left1;
            if (rfs == GOLDEN_FRAME)
                return 3 + (crf1 == GOLDEN_FRAME || crf2 == GOLDEN_FRAME);
            if (rfs == ALTREF_FRAME)
                return crf1 == GOLDEN_FRAME || crf2 == GOLDEN_FRAME;
            return 1 + 2 * (crf1 == GOLDEN_FRAME || crf2 == GOLDEN_FRAME);
        }
        if (above0 == LAST_FRAME && left0 == LAST_FRAME)
            return 3;
        if (above0 == LAST_FRAME || left0 == LAST_FRAME) {
            int edge0 = above0 == LAST_FRAME ? left0 : above0;
            return 4 * (edge0 == GOLDEN_FRAME);
        }
        return 2 * (above0 == GOLDEN_FRAME) + 2 * (left0 == GOLDEN_FRAME);
    }
    if (above || left) {
        const Vp9ModeInfo *edge = above ? above : left;
        if (!is_inter(edge) || (edge->ref_frame[0] == LAST_FRAME && !has_second_ref(edge)))
            return 2;
        if (!has_second_ref(edge))
            return 4 * (edge->ref_frame[0] == GOLDEN_FRAME);
        return 3 * (edge->ref_frame[0] == GOLDEN_FRAME || edge->ref_frame[1] == GOLDEN_FRAME);
    }
    return 2;
}

static int switchable_interp_context(const Vp9Tile *t)
{
    int left = t->left_mi ? t->left_mi->interp_filter : 3;
    int above = t->above_mi ? t->above_mi->interp_filter : 3;
    if (left == above)
        return left;
    if (left == 3)
        return above;
    if (above == 3)
        return left;
    return 3;
}

// ---------------------------------------------------------------------------
// Segment, skip, transform size (vp9_decodemv.c)

static int read_segment_id(Vp9Tile *t)
{
    return vp9_bool_tree(&t->bd, segment_tree, t->d->seg.tree_probs);
}

static void set_segment_id(Vp9Decoder *d, int offset, int x_mis, int y_mis, int id)
{
    uint8_t *map = d->seg_map[d->seg_map_cur] + offset;
    for (int y = 0; y < y_mis; y++, map += d->mi_cols)
        memset(map, id, (size_t)x_mis);
}

static void copy_segment_id(Vp9Decoder *d, int offset, int x_mis, int y_mis)
{
    const uint8_t *last = d->seg_map[!d->seg_map_cur] + offset;
    uint8_t *cur = d->seg_map[d->seg_map_cur] + offset;
    for (int y = 0; y < y_mis; y++, last += d->mi_cols, cur += d->mi_cols)
        memcpy(cur, last, (size_t)x_mis);
}

static int read_intra_segment_id(Vp9Tile *t, int offset, int x_mis, int y_mis)
{
    Vp9Decoder *d = t->d;
    if (!d->seg.enabled)
        return 0;
    if (!d->seg.update_map) {
        copy_segment_id(d, offset, x_mis, y_mis);
        return 0;
    }
    int id = read_segment_id(t);
    set_segment_id(d, offset, x_mis, y_mis, id);
    return id;
}

static int read_inter_segment_id(Vp9Tile *t, Vp9ModeInfo *mi, int offset, int x_mis, int y_mis)
{
    Vp9Decoder *d = t->d;
    if (!d->seg.enabled)
        return 0;
    int predicted = 7; // the lowest segment of the block in the last frame's map
    const uint8_t *last = d->seg_map[!d->seg_map_cur] + offset;
    for (int y = 0; y < y_mis; y++, last += d->mi_cols)
        for (int x = 0; x < x_mis; x++)
            predicted = RT_MIN(predicted, last[x]);
    if (!d->seg.update_map) {
        copy_segment_id(d, offset, x_mis, y_mis);
        return predicted;
    }
    int id;
    if (d->seg.temporal_update) {
        int ctx = (t->above_mi ? t->above_mi->seg_id_predicted : 0) + (t->left_mi ? t->left_mi->seg_id_predicted : 0);
        mi->seg_id_predicted = (uint8_t)vp9_bool_get(&t->bd, d->seg.pred_probs[ctx]);
        id = mi->seg_id_predicted ? predicted : read_segment_id(t);
    } else {
        id = read_segment_id(t);
    }
    set_segment_id(d, offset, x_mis, y_mis, id);
    return id;
}

static int read_skip(Vp9Tile *t, int segment_id)
{
    if (seg_feature_active(t->d, segment_id, SEG_LVL_SKIP))
        return 1;
    int ctx = (t->above_mi ? t->above_mi->skip : 0) + (t->left_mi ? t->left_mi->skip : 0);
    int skip = vp9_bool_get(&t->bd, t->d->fc.skip_probs[ctx]);
    if (t->counts)
        t->counts->skip[ctx][skip]++;
    return skip;
}

static int read_tx_size(Vp9Tile *t, bool allow_select)
{
    Vp9Decoder *d = t->d;
    int bsize = t->mi[0]->sb_type, max_tx = max_txsize_lookup[bsize];
    if (!allow_select || d->tx_mode != TX_MODE_SELECT || bsize < BLOCK_8X8)
        return RT_MIN(max_tx, tx_mode_to_biggest_tx_size[d->tx_mode]);
    const Vp9ModeInfo *above = t->above_mi, *left = t->left_mi;
    int above_ctx = above && !above->skip ? above->tx_size : max_tx;
    int left_ctx = left && !left->skip ? left->tx_size : max_tx;
    if (!left)
        left_ctx = above_ctx;
    if (!above)
        above_ctx = left_ctx;
    int ctx = above_ctx + left_ctx > max_tx;
    const uint8_t *p = max_tx == TX_8X8 ? d->fc.tx_p8x8[ctx] : max_tx == TX_16X16 ? d->fc.tx_p16x16[ctx]
                                                                                  : d->fc.tx_p32x32[ctx];
    int tx = vp9_bool_get(&t->bd, p[0]);
    if (tx != TX_4X4 && max_tx >= TX_16X16) {
        tx += vp9_bool_get(&t->bd, p[1]);
        if (tx != TX_8X8 && max_tx >= TX_32X32)
            tx += vp9_bool_get(&t->bd, p[2]);
    }
    if (t->counts) {
        if (max_tx == TX_8X8)
            t->counts->tx_p8x8[ctx][tx]++;
        else if (max_tx == TX_16X16)
            t->counts->tx_p16x16[ctx][tx]++;
        else
            t->counts->tx_p32x32[ctx][tx]++;
    }
    return tx;
}

// ---------------------------------------------------------------------------
// Intra modes

static int left_block_mode(const Vp9ModeInfo *cur, const Vp9ModeInfo *left, int b)
{
    if (b == 0 || b == 2) {
        if (!left || is_inter(left))
            return DC_PRED;
        return left->sb_type < BLOCK_8X8 ? left->bmi[b + 1].mode : left->mode;
    }
    return cur->bmi[b - 1].mode;
}

static int above_block_mode(const Vp9ModeInfo *cur, const Vp9ModeInfo *above, int b)
{
    if (b == 0 || b == 1) {
        if (!above || is_inter(above))
            return DC_PRED;
        return above->sb_type < BLOCK_8X8 ? above->bmi[b + 2].mode : above->mode;
    }
    return cur->bmi[b - 2].mode;
}

static int read_kf_mode(Vp9Tile *t, const Vp9ModeInfo *mi, int b)
{
    const uint8_t *p = kf_y_mode_prob[above_block_mode(mi, t->above_mi, b)][left_block_mode(mi, t->left_mi, b)];
    return vp9_bool_tree(&t->bd, intra_mode_tree, p);
}

static void read_intra_frame_mode_info(Vp9Tile *t, Vp9ModeInfo *mi, int offset, int x_mis, int y_mis)
{
    mi->segment_id = (uint8_t)read_intra_segment_id(t, offset, x_mis, y_mis);
    mi->skip = (uint8_t)read_skip(t, mi->segment_id);
    mi->tx_size = (uint8_t)read_tx_size(t, true);
    mi->ref_frame[0] = INTRA_FRAME;
    mi->ref_frame[1] = -1;
    switch (mi->sb_type) {
    case BLOCK_4X4:
        for (int i = 0; i < 4; i++)
            mi->bmi[i].mode = (uint8_t)read_kf_mode(t, mi, i);
        mi->mode = mi->bmi[3].mode;
        break;
    case BLOCK_4X8:
        mi->bmi[0].mode = mi->bmi[2].mode = (uint8_t)read_kf_mode(t, mi, 0);
        mi->bmi[1].mode = mi->bmi[3].mode = mi->mode = (uint8_t)read_kf_mode(t, mi, 1);
        break;
    case BLOCK_8X4:
        mi->bmi[0].mode = mi->bmi[1].mode = (uint8_t)read_kf_mode(t, mi, 0);
        mi->bmi[2].mode = mi->bmi[3].mode = mi->mode = (uint8_t)read_kf_mode(t, mi, 2);
        break;
    default:
        mi->mode = (uint8_t)read_kf_mode(t, mi, 0);
    }
    mi->uv_mode = (uint8_t)vp9_bool_tree(&t->bd, intra_mode_tree, kf_uv_mode_prob[mi->mode]);
}

static int read_intra_mode_y(Vp9Tile *t, int group)
{
    int mode = vp9_bool_tree(&t->bd, intra_mode_tree, t->d->fc.y_mode_prob[group]);
    if (t->counts)
        t->counts->y_mode[group][mode]++;
    return mode;
}

static void read_intra_block_mode_info(Vp9Tile *t, Vp9ModeInfo *mi)
{
    switch (mi->sb_type) {
    case BLOCK_4X4:
        for (int i = 0; i < 4; i++)
            mi->bmi[i].mode = (uint8_t)read_intra_mode_y(t, 0);
        mi->mode = mi->bmi[3].mode;
        break;
    case BLOCK_4X8:
        mi->bmi[0].mode = mi->bmi[2].mode = (uint8_t)read_intra_mode_y(t, 0);
        mi->bmi[1].mode = mi->bmi[3].mode = mi->mode = (uint8_t)read_intra_mode_y(t, 0);
        break;
    case BLOCK_8X4:
        mi->bmi[0].mode = mi->bmi[1].mode = (uint8_t)read_intra_mode_y(t, 0);
        mi->bmi[2].mode = mi->bmi[3].mode = mi->mode = (uint8_t)read_intra_mode_y(t, 0);
        break;
    default:
        mi->mode = (uint8_t)read_intra_mode_y(t, size_group_lookup[mi->sb_type]);
    }
    mi->uv_mode = (uint8_t)vp9_bool_tree(&t->bd, intra_mode_tree, t->d->fc.uv_mode_prob[mi->mode]);
    if (t->counts)
        t->counts->uv_mode[mi->mode][mi->uv_mode]++;
    mi->interp_filter = 3; // none, for the contexts of switchable filters
    mi->ref_frame[0] = INTRA_FRAME;
    mi->ref_frame[1] = -1;
}

// ---------------------------------------------------------------------------
// Inter modes, references, motion vectors

static int read_inter_mode(Vp9Tile *t, int ctx)
{
    int mode = vp9_bool_tree(&t->bd, inter_mode_tree, t->d->fc.inter_mode_probs[ctx]);
    if (t->counts)
        t->counts->inter_mode[ctx][mode]++;
    return NEARESTMV + mode;
}

static void read_ref_frames(Vp9Tile *t, int segment_id, int8_t ref_frame[2])
{
    Vp9Decoder *d = t->d;
    Vp9BoolDecoder *b = &t->bd;
    if (seg_feature_active(d, segment_id, SEG_LVL_REF_FRAME)) {
        ref_frame[0] = (int8_t)d->seg.feature_data[segment_id][SEG_LVL_REF_FRAME];
        ref_frame[1] = -1;
        return;
    }
    int mode = d->reference_mode;
    if (mode == REFERENCE_MODE_SELECT) {
        int ctx = reference_mode_context(d, t);
        mode = vp9_bool_get(b, d->fc.comp_inter_prob[ctx]);
        if (t->counts)
            t->counts->comp_inter[ctx][mode]++;
    }
    if (mode == COMPOUND_REFERENCE) {
        int idx = d->sign_bias[d->comp_fixed_ref];
        int ctx = comp_ref_context(d, t);
        int bit = vp9_bool_get(b, d->fc.comp_ref_prob[ctx]);
        if (t->counts)
            t->counts->comp_ref[ctx][bit]++;
        ref_frame[idx] = (int8_t)d->comp_fixed_ref;
        ref_frame[!idx] = (int8_t)d->comp_var_ref[bit];
    } else {
        int ctx0 = single_ref_p1_context(t);
        int bit0 = vp9_bool_get(b, d->fc.single_ref_prob[ctx0][0]);
        if (t->counts)
            t->counts->single_ref[ctx0][0][bit0]++;
        if (bit0) {
            int ctx1 = single_ref_p2_context(t);
            int bit1 = vp9_bool_get(b, d->fc.single_ref_prob[ctx1][1]);
            if (t->counts)
                t->counts->single_ref[ctx1][1][bit1]++;
            ref_frame[0] = bit1 ? ALTREF_FRAME : GOLDEN_FRAME;
        } else {
            ref_frame[0] = LAST_FRAME;
        }
        ref_frame[1] = -1;
    }
}

static inline bool use_mv_hp(const Vp9Mv *mv)
{
    return vp9_abs(mv->row) < 64 && vp9_abs(mv->col) < 64;
}

static inline void lower_mv_precision(Vp9Mv *mv, bool allow_hp)
{
    if (!(allow_hp && use_mv_hp(mv))) {
        if (mv->row & 1)
            mv->row += mv->row > 0 ? -1 : 1;
        if (mv->col & 1)
            mv->col += mv->col > 0 ? -1 : 1;
    }
}

static void inc_mv_component(int v, Vp9MvComponentCounts *c)
{
    int s = v < 0;
    c->sign[s]++;
    int z = (s ? -v : v) - 1; // magnitude - 1
    int cls = z >= 2 * 4096 ? 10 : (z >> 3) ? 31 - __builtin_clz((unsigned)(z >> 3)) : 0;
    int o = z - (cls ? 2 << (cls + 2) : 0);
    c->classes[cls]++;
    int dd = o >> 3, f = (o >> 1) & 3, e = o & 1;
    if (cls == 0) {
        c->class0[dd]++;
        c->class0_fp[dd][f]++;
        c->class0_hp[e]++;
    } else {
        for (int i = 0; i < cls; i++)
            c->bits[i][(dd >> i) & 1]++;
        c->fp[f]++;
        c->hp[e]++;
    }
}

static int read_mv_component(Vp9BoolDecoder *b, const Vp9MvComponentProbs *c, bool use_hp)
{
    int sign = vp9_bool_get(b, c->sign);
    int cls = vp9_bool_tree(b, mv_class_tree, c->classes);
    bool class0 = cls == 0;
    int d, mag;
    if (class0) {
        d = vp9_bool_get(b, c->class0[0]);
        mag = 0;
    } else {
        d = 0;
        for (int i = 0; i < cls; i++)
            d |= vp9_bool_get(b, c->bits[i]) << i;
        mag = 2 << (cls + 2);
    }
    int fr = vp9_bool_tree(b, mv_fp_tree, class0 ? c->class0_fp[d] : c->fp);
    int hp = use_hp ? vp9_bool_get(b, class0 ? c->class0_hp : c->hp) : 1;
    mag += ((d << 3) | (fr << 1) | hp) + 1;
    return sign ? -mag : mag;
}

static void read_mv(Vp9Tile *t, Vp9Mv *mv, const Vp9Mv *ref, bool allow_hp)
{
    const Vp9MvProbs *p = &t->d->fc.mv;
    int joint = vp9_bool_tree(&t->bd, mv_joint_tree, p->joints);
    bool use_hp = allow_hp && use_mv_hp(ref);
    int row = 0, col = 0;
    if (joint == 2 || joint == 3)
        row = read_mv_component(&t->bd, &p->comps[0], use_hp);
    if (joint == 1 || joint == 3)
        col = read_mv_component(&t->bd, &p->comps[1], use_hp);
    if (t->counts) {
        t->counts->mv_joints[joint]++;
        if (row)
            inc_mv_component(row, &t->counts->mv_comps[0]);
        if (col)
            inc_mv_component(col, &t->counts->mv_comps[1]);
    }
    mv->row = (int16_t)(ref->row + row);
    mv->col = (int16_t)(ref->col + col);
}

static bool assign_mv(Vp9Tile *t, int mode, Vp9Mv mv[2], const Vp9Mv ref_mv[2], const Vp9Mv near_nearest[2],
                      bool is_compound, bool allow_hp)
{
    bool ok = true;
    switch (mode) {
    case NEWMV:
        for (int i = 0; i < 1 + is_compound; i++) {
            read_mv(t, &mv[i], &ref_mv[i], allow_hp);
            ok = ok && mv[i].row > -(1 << 14) && mv[i].row < (1 << 14) - 1 && mv[i].col > -(1 << 14) &&
                 mv[i].col < (1 << 14) - 1;
        }
        break;
    case NEARMV:
    case NEARESTMV:
        mv[0] = near_nearest[0];
        mv[1] = near_nearest[1];
        break;
    case ZEROMV:
        mv[0].raw = mv[1].raw = 0;
        break;
    default:
        return false;
    }
    return ok;
}

static inline bool is_inside(const Vp9Tile *t, int mi_col, int mi_row, const int8_t pos[2])
{
    return !(mi_row + pos[0] < 0 || mi_col + pos[1] < t->mi_col_start || mi_row + pos[0] >= t->d->mi_rows ||
             mi_col + pos[1] >= t->mi_col_end);
}

static inline Vp9Mv scale_mv(const Vp9Decoder *d, const Vp9ModeInfo *mi, int idx, int ref_frame)
{
    Vp9Mv mv = mi->mv[idx];
    if (d->sign_bias[mi->ref_frame[idx]] != d->sign_bias[ref_frame]) {
        mv.row = (int16_t)-mv.row;
        mv.col = (int16_t)-mv.col;
    }
    return mv;
}

static inline Vp9Mv sub_block_mv(const Vp9ModeInfo *cand, int which, int search_col, int block)
{
    return block >= 0 && cand->sb_type < BLOCK_8X8 ? cand->bmi[idx_n_column_to_subblock[block][search_col == 0]].mv[which]
                                                    : cand->mv[which];
}

static inline void clamp_mv_ref(const Vp9Tile *t, Vp9Mv *mv)
{
    const int border = 16 << 3;
    mv->col = (int16_t)RT_CLAMP(mv->col, t->mb_to_left_edge - border, t->mb_to_right_edge + border);
    mv->row = (int16_t)RT_CLAMP(mv->row, t->mb_to_top_edge - border, t->mb_to_bottom_edge + border);
}

// Add a candidate unless it repeats the first; stop at the second, or at the
// first when only the nearest is wanted.
#define ADD_MV_REF(mv)                                                                                             \
    do {                                                                                                           \
        Vp9Mv m_ = (mv);                                                                                           \
        if (count) {                                                                                               \
            if (m_.raw != list[0].raw) {                                                                           \
                list[count++] = m_;                                                                                \
                goto done;                                                                                         \
            }                                                                                                      \
        } else {                                                                                                   \
            list[count++] = m_;                                                                                    \
            if (early_break)                                                                                       \
                goto done;                                                                                         \
        }                                                                                                          \
    } while (0)

// The candidate motion vectors of a block for one reference frame
// (libvpx's dec_find_mv_refs): from its neighbours, the previous frame's
// vector at the same place, then neighbours using other reference frames.
static int find_mv_refs(Vp9Tile *t, int mode, int ref_frame, const int8_t (*search)[2], Vp9Mv list[2], int mi_row,
                        int mi_col, int block)
{
    Vp9Decoder *d = t->d;
    int count = 0, i = 0;
    bool different_ref_found = false, early_break = mode != NEARMV;
    const Vp9MvRef *prev = d->use_prev_frame_mvs ? d->frames[d->prev_frame].mvs + mi_row * d->mi_cols + mi_col : NULL;
    list[0].raw = list[1].raw = 0;

    if (block >= 0) { // blocks under 8x8: the nearest two neighbours' 4x4 blocks
        for (i = 0; i < 2; i++) {
            if (!is_inside(t, mi_col, mi_row, search[i]))
                continue;
            const Vp9ModeInfo *cand = t->mi[search[i][1] + search[i][0] * d->mi_cols];
            different_ref_found = true;
            if (cand->ref_frame[0] == ref_frame)
                ADD_MV_REF(sub_block_mv(cand, 0, search[i][1], block));
            else if (cand->ref_frame[1] == ref_frame)
                ADD_MV_REF(sub_block_mv(cand, 1, search[i][1], block));
        }
    }
    for (; i < 8; i++) {
        if (!is_inside(t, mi_col, mi_row, search[i]))
            continue;
        const Vp9ModeInfo *cand = t->mi[search[i][1] + search[i][0] * d->mi_cols];
        different_ref_found = true;
        if (cand->ref_frame[0] == ref_frame)
            ADD_MV_REF(cand->mv[0]);
        else if (cand->ref_frame[1] == ref_frame)
            ADD_MV_REF(cand->mv[1]);
    }
    if (prev) {
        if (prev->ref_frame[0] == ref_frame)
            ADD_MV_REF(prev->mv[0]);
        else if (prev->ref_frame[1] == ref_frame)
            ADD_MV_REF(prev->mv[1]);
    }
    if (different_ref_found) {
        for (i = 0; i < 8; i++) {
            if (!is_inside(t, mi_col, mi_row, search[i]))
                continue;
            const Vp9ModeInfo *cand = t->mi[search[i][1] + search[i][0] * d->mi_cols];
            if (!is_inter(cand))
                continue;
            if (cand->ref_frame[0] != ref_frame)
                ADD_MV_REF(scale_mv(d, cand, 0, ref_frame));
            if (has_second_ref(cand) && cand->ref_frame[1] != ref_frame && cand->mv[1].raw != cand->mv[0].raw)
                ADD_MV_REF(scale_mv(d, cand, 1, ref_frame));
        }
    }
    if (prev) {
        if (prev->ref_frame[0] != ref_frame && prev->ref_frame[0] > INTRA_FRAME) {
            Vp9Mv mv = prev->mv[0];
            if (d->sign_bias[prev->ref_frame[0]] != d->sign_bias[ref_frame]) {
                mv.row = (int16_t)-mv.row;
                mv.col = (int16_t)-mv.col;
            }
            ADD_MV_REF(mv);
        }
        if (prev->ref_frame[1] > INTRA_FRAME && prev->ref_frame[1] != ref_frame && prev->mv[1].raw != prev->mv[0].raw) {
            Vp9Mv mv = prev->mv[1];
            if (d->sign_bias[prev->ref_frame[1]] != d->sign_bias[ref_frame]) {
                mv.row = (int16_t)-mv.row;
                mv.col = (int16_t)-mv.col;
            }
            ADD_MV_REF(mv);
        }
    }
    count = mode == NEARMV ? 2 : 1;
done:
    for (i = 0; i < count; i++)
        clamp_mv_ref(t, &list[i]);
    return count;
}

// The nearest or near vector of a 4x4 block of a block under 8x8
static void append_sub8x8_mvs(Vp9Tile *t, const int8_t (*search)[2], int b_mode, int block, int ref, int mi_row,
                              int mi_col, Vp9Mv *best)
{
    Vp9ModeInfo *mi = t->mi[0];
    Vp9Mv list[2];
    int ref_frame = mi->ref_frame[ref];
    switch (block) {
    case 0: {
        int n = find_mv_refs(t, b_mode, ref_frame, search, list, mi_row, mi_col, block);
        *best = list[n - 1];
        break;
    }
    case 1:
    case 2:
        if (b_mode == NEARESTMV) {
            *best = mi->bmi[0].mv[ref];
        } else {
            find_mv_refs(t, b_mode, ref_frame, search, list, mi_row, mi_col, block);
            best->raw = 0;
            for (int n = 0; n < 2; n++)
                if (mi->bmi[0].mv[ref].raw != list[n].raw) {
                    *best = list[n];
                    break;
                }
        }
        break;
    default:
        if (b_mode == NEARESTMV) {
            *best = mi->bmi[2].mv[ref];
        } else {
            best->raw = 0;
            if (mi->bmi[2].mv[ref].raw != mi->bmi[1].mv[ref].raw) {
                *best = mi->bmi[1].mv[ref];
                break;
            }
            if (mi->bmi[2].mv[ref].raw != mi->bmi[0].mv[ref].raw) {
                *best = mi->bmi[0].mv[ref];
                break;
            }
            find_mv_refs(t, b_mode, ref_frame, search, list, mi_row, mi_col, block);
            for (int n = 0; n < 2; n++)
                if (mi->bmi[2].mv[ref].raw != list[n].raw) {
                    *best = list[n];
                    break;
                }
        }
    }
}

static void read_inter_block_mode_info(Vp9Tile *t, Vp9ModeInfo *mi, int mi_row, int mi_col)
{
    Vp9Decoder *d = t->d;
    int bsize = mi->sb_type;
    bool allow_hp = d->allow_hp;
    Vp9Mv best_ref_mvs[2] = { { .raw = 0 }, { .raw = 0 } };
    const int8_t (*search)[2] = mv_ref_blocks[bsize];

    read_ref_frames(t, mi->segment_id, mi->ref_frame);
    bool is_compound = has_second_ref(mi);
    int counter = 0;
    for (int i = 0; i < 2; i++)
        if (is_inside(t, mi_col, mi_row, search[i]))
            counter += mode_2_counter[t->mi[search[i][1] + search[i][0] * d->mi_cols]->mode];
    int mode_ctx = counter_to_context[counter];

    if (seg_feature_active(d, mi->segment_id, SEG_LVL_SKIP)) {
        mi->mode = ZEROMV;
        if (bsize < BLOCK_8X8) {
            t->corrupted = true;
            return;
        }
    } else if (bsize >= BLOCK_8X8) {
        mi->mode = (uint8_t)read_inter_mode(t, mode_ctx);
    }
    if (d->interp_filter == SWITCHABLE) {
        int ctx = switchable_interp_context(t);
        mi->interp_filter = (uint8_t)vp9_bool_tree(&t->bd, switchable_interp_tree, d->fc.switchable_interp_prob[ctx]);
        if (t->counts)
            t->counts->switchable_interp[ctx][mi->interp_filter]++;
    } else {
        mi->interp_filter = (uint8_t)d->interp_filter;
    }

    if (bsize < BLOCK_8X8) {
        int num_4x4_w = 1 << t->bmode_blocks_wl, num_4x4_h = 1 << t->bmode_blocks_hl;
        bool got_mv_refs_for_new = false;
        Vp9Mv best_sub8x8[2] = { { .raw = 0 }, { .raw = 0x80008000u } };
        int b_mode = ZEROMV;
        for (int idy = 0; idy < 2; idy += num_4x4_h) {
            for (int idx = 0; idx < 2; idx += num_4x4_w) {
                int j = idy * 2 + idx;
                b_mode = read_inter_mode(t, mode_ctx);
                if (b_mode == NEARESTMV || b_mode == NEARMV) {
                    for (int ref = 0; ref < 1 + is_compound; ref++)
                        append_sub8x8_mvs(t, search, b_mode, j, ref, mi_row, mi_col, &best_sub8x8[ref]);
                } else if (b_mode == NEWMV && !got_mv_refs_for_new) {
                    for (int ref = 0; ref < 1 + is_compound; ref++) {
                        Vp9Mv tmp[2];
                        find_mv_refs(t, NEWMV, mi->ref_frame[ref], search, tmp, mi_row, mi_col, -1);
                        lower_mv_precision(&tmp[0], allow_hp);
                        best_ref_mvs[ref] = tmp[0];
                        got_mv_refs_for_new = true;
                    }
                }
                if (!assign_mv(t, b_mode, mi->bmi[j].mv, best_ref_mvs, best_sub8x8, is_compound, allow_hp)) {
                    t->corrupted = true;
                    return;
                }
                if (num_4x4_h == 2)
                    mi->bmi[j + 2] = mi->bmi[j];
                if (num_4x4_w == 2)
                    mi->bmi[j + 1] = mi->bmi[j];
            }
        }
        mi->mode = (uint8_t)b_mode;
        mi->mv[0] = mi->bmi[3].mv[0];
        mi->mv[1] = mi->bmi[3].mv[1];
    } else {
        if (mi->mode != ZEROMV) {
            for (int ref = 0; ref < 1 + is_compound; ref++) {
                Vp9Mv tmp[2];
                int n = find_mv_refs(t, mi->mode, mi->ref_frame[ref], search, tmp, mi_row, mi_col, -1);
                lower_mv_precision(&tmp[n - 1], allow_hp);
                best_ref_mvs[ref] = tmp[n - 1];
            }
        }
        if (!assign_mv(t, mi->mode, mi->mv, best_ref_mvs, best_ref_mvs, is_compound, allow_hp))
            t->corrupted = true;
    }
}

static void read_inter_frame_mode_info(Vp9Tile *t, Vp9ModeInfo *mi, int mi_row, int mi_col, int x_mis, int y_mis)
{
    Vp9Decoder *d = t->d;
    mi->segment_id = (uint8_t)read_inter_segment_id(t, mi, mi_row * d->mi_cols + mi_col, x_mis, y_mis);
    mi->skip = (uint8_t)read_skip(t, mi->segment_id);
    bool inter_block;
    if (seg_feature_active(d, mi->segment_id, SEG_LVL_REF_FRAME)) {
        inter_block = d->seg.feature_data[mi->segment_id][SEG_LVL_REF_FRAME] != INTRA_FRAME;
    } else {
        int ctx = intra_inter_context(t);
        inter_block = vp9_bool_get(&t->bd, d->fc.intra_inter_prob[ctx]);
        if (t->counts)
            t->counts->intra_inter[ctx][inter_block]++;
    }
    mi->tx_size = (uint8_t)read_tx_size(t, !mi->skip || !inter_block);
    if (inter_block)
        read_inter_block_mode_info(t, mi, mi_row, mi_col);
    else
        read_intra_block_mode_info(t, mi);
}

static void read_mode_info(Vp9Tile *t, int mi_row, int mi_col, int x_mis, int y_mis)
{
    Vp9Decoder *d = t->d;
    Vp9ModeInfo *mi = t->mi[0];
    if (d->key || d->intra_only) {
        read_intra_frame_mode_info(t, mi, mi_row * d->mi_cols + mi_col, x_mis, y_mis);
        return;
    }
    read_inter_frame_mode_info(t, mi, mi_row, mi_col, x_mis, y_mis);
    // Keep the vectors for the next frame's candidates
    Vp9MvRef ref = { { mi->mv[0], mi->mv[1] }, { mi->ref_frame[0], mi->ref_frame[1] } };
    Vp9MvRef *mvs = d->frames[d->cur].mvs + mi_row * d->mi_cols + mi_col;
    for (int h = 0; h < y_mis; h++, mvs += d->mi_cols)
        for (int w = 0; w < x_mis; w++)
            mvs[w] = ref;
}

// ---------------------------------------------------------------------------
// Coefficient tokens (vp9_detokenize.c)

static inline int read_coeff(Vp9BoolDecoder *b, const uint8_t *probs, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++)
        v = (v << 1) | vp9_bool_get(b, probs[i]);
    return v;
}

// One transform block's tokens, dequantised into t->dqcoeff; returns the
// end of block position.
static int decode_coefs(Vp9Tile *t, int type, int ref, int tx_size, const int16_t *dq, int ctx, const ScanOrder *so)
{
    Vp9Decoder *d = t->d;
    Vp9BoolDecoder *b = &t->bd;
    const int max_eob = 16 << (tx_size << 1);
    const uint8_t(*coef_probs)[6][3] = d->fc.coef_probs[tx_size][type][ref];
    uint32_t(*coef_counts)[6][4] = t->counts ? t->counts->coef[tx_size][type][ref] : NULL;
    uint32_t(*eob_branch)[6] = t->counts ? t->counts->eob_branch[tx_size][type][ref] : NULL;
    const uint8_t *band_translate = tx_size == TX_4X4 ? coefband_4x4 : coefband_8x8plus;
    const int16_t *scan = so->scan, *nb = so->nb;
    const int dq_shift = tx_size == TX_32X32;
    const int cat6_bits = d->bit_depth == 12 ? 18 : d->bit_depth == 10 ? 16 : 14;
    const uint8_t *cat6 = cat6_prob + 18 - cat6_bits;
    int32_t *dqcoeff = t->dqcoeff;
    uint8_t token_cache[32 * 32];
    int dqv = dq[0], c = 0;

    while (c < max_eob) {
        int band = *band_translate++;
        const uint8_t *prob = coef_probs[band][ctx];
        if (eob_branch)
            eob_branch[band][ctx]++;
        if (!vp9_bool_get(b, prob[0])) {
            if (coef_counts)
                coef_counts[band][ctx][3]++;
            break;
        }
        while (!vp9_bool_get(b, prob[1])) {
            if (coef_counts)
                coef_counts[band][ctx][0]++;
            dqv = dq[1];
            token_cache[scan[c]] = 0;
            if (++c >= max_eob)
                return c; // zeros to the end, no end of block token
            ctx = (1 + token_cache[nb[2 * c]] + token_cache[nb[2 * c + 1]]) >> 1;
            band = *band_translate++;
            prob = coef_probs[band][ctx];
        }
        int v;
        if (vp9_bool_get(b, prob[2])) {
            const uint8_t *p = vp9_pareto_full[prob[2] - 1];
            int val;
            if (coef_counts)
                coef_counts[band][ctx][2]++;
            if (vp9_bool_get(b, p[0])) {
                if (vp9_bool_get(b, p[3])) {
                    token_cache[scan[c]] = 5;
                    if (vp9_bool_get(b, p[5])) {
                        if (vp9_bool_get(b, p[7]))
                            val = 67 + read_coeff(b, cat6, cat6_bits);
                        else
                            val = 35 + read_coeff(b, cat5_prob, 5);
                    } else if (vp9_bool_get(b, p[6])) {
                        val = 19 + read_coeff(b, cat4_prob, 4);
                    } else {
                        val = 11 + read_coeff(b, cat3_prob, 3);
                    }
                } else {
                    token_cache[scan[c]] = 4;
                    if (vp9_bool_get(b, p[4]))
                        val = 7 + read_coeff(b, cat2_prob, 2);
                    else
                        val = 5 + read_coeff(b, cat1_prob, 1);
                }
                v = (int)(((int64_t)val * dqv) >> dq_shift);
            } else if (vp9_bool_get(b, p[1])) {
                token_cache[scan[c]] = 3;
                v = ((3 + vp9_bool_get(b, p[2])) * dqv) >> dq_shift;
            } else {
                token_cache[scan[c]] = 2;
                v = (2 * dqv) >> dq_shift;
            }
        } else {
            if (coef_counts)
                coef_counts[band][ctx][1]++;
            token_cache[scan[c]] = 1;
            v = dqv >> dq_shift;
        }
        dqcoeff[scan[c]] = vp9_bool_get(b, 128) ? -v : v;
        c++;
        ctx = (1 + token_cache[nb[2 * c]] + token_cache[nb[2 * c + 1]]) >> 1;
        dqv = dq[1];
    }
    return c;
}

static int decode_block_tokens(Vp9Tile *t, int plane, const ScanOrder *so, int x, int y, int tx_size, int segment_id,
                               int ref)
{
    uint8_t *a = t->plane[plane].above_context + x, *l = t->plane[plane].left_context + y;
    int n = 1 << tx_size, above = 0, left = 0;
    for (int i = 0; i < n; i++) {
        above |= a[i];
        left |= l[i];
    }
    PROF_BEGIN();
    int eob = decode_coefs(t, plane > 0, ref, tx_size, t->plane[plane].seg_dequant + 2 * segment_id,
                           (above != 0) + (left != 0), so);
    PROF_END(PROF_TOKENS);
    // Contexts past the picture's edge stay zero
    int na = t->max_blocks_wide && x + n > t->max_blocks_wide ? t->max_blocks_wide - x : n;
    int nl = t->max_blocks_high && y + n > t->max_blocks_high ? t->max_blocks_high - y : n;
    for (int i = 0; i < n; i++) {
        a[i] = (uint8_t)(i < na && eob > 0);
        l[i] = (uint8_t)(i < nl && eob > 0);
    }
    return eob;
}

static void clear_coefs(Vp9Tile *t, const int16_t *scan, int eob)
{
    for (int i = 0; i < eob; i++)
        t->dqcoeff[scan[i]] = 0;
}

// ---------------------------------------------------------------------------
// Blocks and partitions (vp9_decodeframe.c)

static Vp9ModeInfo *set_offsets(Vp9Tile *t, int bsize, int mi_row, int mi_col, int bw, int bh, int x_mis, int y_mis,
                                int bwl, int bhl)
{
    Vp9Decoder *d = t->d;
    int offset = mi_row * d->mi_cols + mi_col;
    Vp9ModeInfo *mi = &d->mi[offset];
    t->mi = d->mi_grid + offset;
    t->mi[0] = mi;
    mi->sb_type = (uint8_t)bsize;
    for (int y = 0; y < y_mis; y++)
        for (int x = !y; x < x_mis; x++)
            t->mi[y * d->mi_cols + x] = mi;

    const Vp9Frame *f = &d->frames[d->cur];
    int bps = d->bit_depth > 8 ? 2 : 1;
    for (int i = 0; i < 3; i++) {
        int ss_x = t->plane[i].ss_x, ss_y = t->plane[i].ss_y;
        t->plane[i].n4_w = (bw << 1) >> ss_x;
        t->plane[i].n4_h = (bh << 1) >> ss_y;
        t->plane[i].n4_wl = bwl - ss_x;
        t->plane[i].n4_hl = bhl - ss_y;
        t->plane[i].above_context = d->above_context[i] + ((mi_col * 2) >> ss_x);
        t->plane[i].left_context = t->left_context[i] + (((mi_row * 2) & 15) >> ss_y);
        t->plane[i].dst = f->plane[i] + (ptrdiff_t)((mi_row * 8) >> ss_y) * f->stride[i] + ((mi_col * 8) >> ss_x) * bps;
        t->plane[i].stride = f->stride[i];
    }
    t->mb_to_top_edge = -((mi_row * 8) * 8);
    t->mb_to_bottom_edge = ((d->mi_rows - bh - mi_row) * 8) * 8;
    t->mb_to_left_edge = -((mi_col * 8) * 8);
    t->mb_to_right_edge = ((d->mi_cols - bw - mi_col) * 8) * 8;
    t->above_mi = mi_row ? t->mi[-d->mi_cols] : NULL;
    t->left_mi = mi_col > t->mi_col_start ? t->mi[-1] : NULL;
    t->mi_row = mi_row;
    t->mi_col = mi_col;
    return mi;
}

// The transform blocks of a plane inside the picture
static void plane_extent(Vp9Tile *t, int plane, int *wide, int *high)
{
    int ss_x = t->plane[plane].ss_x, ss_y = t->plane[plane].ss_y;
    int w = t->plane[plane].n4_w + (t->mb_to_right_edge >= 0 ? 0 : t->mb_to_right_edge >> (5 + ss_x));
    int h = t->plane[plane].n4_h + (t->mb_to_bottom_edge >= 0 ? 0 : t->mb_to_bottom_edge >> (5 + ss_y));
    t->max_blocks_wide = t->mb_to_right_edge >= 0 ? 0 : w;
    t->max_blocks_high = t->mb_to_bottom_edge >= 0 ? 0 : h;
    *wide = w;
    *high = h;
}

static void decode_block(Vp9Tile *t, int mi_row, int mi_col, int bsize, int bwl, int bhl)
{
    Vp9Decoder *d = t->d;
    int bw = 1 << (bwl - 1), bh = 1 << (bhl - 1);
    int x_mis = RT_MIN(bw, d->mi_cols - mi_col), y_mis = RT_MIN(bh, d->mi_rows - mi_row);
    Vp9ModeInfo *mi = set_offsets(t, bsize, mi_row, mi_col, bw, bh, x_mis, y_mis, bwl, bhl);
    int bps = d->bit_depth > 8 ? 2 : 1;

    if (bsize >= BLOCK_8X8 && (d->ss_x || d->ss_y) && ss_size_lookup[bsize][d->ss_x][d->ss_y] == BLOCK_INVALID) {
        t->corrupted = true;
        return;
    }
    {
        PROF_BEGIN();
        read_mode_info(t, mi_row, mi_col, x_mis, y_mis);
        PROF_END(PROF_MODES);
    }
    if (t->corrupted)
        return;
    if (mi->skip) {
        for (int i = 0; i < 3; i++) {
            memset(t->plane[i].above_context, 0, (size_t)t->plane[i].n4_w);
            memset(t->plane[i].left_context, 0, (size_t)t->plane[i].n4_h);
        }
    }

    if (!is_inter(mi)) {
        for (int plane = 0; plane < 3; plane++) {
            int tx_size = plane ? uv_txsize_lookup[mi->sb_type][mi->tx_size][d->ss_x][d->ss_y] : mi->tx_size;
            int step = 1 << tx_size, wide, high;
            plane_extent(t, plane, &wide, &high);
            uint8_t *base = t->plane[plane].dst;
            int stride = t->plane[plane].stride;
            for (int row = 0; row < high; row += step) {
                for (int col = 0; col < wide; col += step) {
                    int mode = plane ? mi->uv_mode : mi->mode;
                    if (mi->sb_type < BLOCK_8X8 && plane == 0)
                        mode = mi->bmi[(row << 1) + col].mode;
                    uint8_t *dst = base + (ptrdiff_t)4 * row * stride + 4 * col * bps;
                    {
                        PROF_BEGIN();
                        vp9_predict_intra(t, plane, tx_size, mode, col, row, dst, stride);
                        PROF_END(PROF_INTRA);
                    }
                    if (mi->skip)
                        continue;
                    int tx_type = plane || d->lossless ? DCT_DCT : intra_mode_to_tx_type[mode];
                    const ScanOrder *so = &scan_orders[tx_size][tx_type];
                    int eob = decode_block_tokens(t, plane, so, col, row, tx_size, mi->segment_id, 0);
                    if (eob > 0) {
                        PROF_BEGIN();
                        vp9_inverse_transform(t, plane, tx_type, tx_size, dst, stride, eob);
                        PROF_END(PROF_ITX);
                        clear_coefs(t, so->scan, eob);
                    }
                }
            }
        }
    } else {
        {
            PROF_BEGIN();
            vp9_predict_inter(t, mi_row, mi_col);
            PROF_END(PROF_INTER);
        }
        if (!mi->skip) {
            int eobtotal = 0;
            for (int plane = 0; plane < 3; plane++) {
                int tx_size = plane ? uv_txsize_lookup[mi->sb_type][mi->tx_size][d->ss_x][d->ss_y] : mi->tx_size;
                int step = 1 << tx_size, wide, high;
                plane_extent(t, plane, &wide, &high);
                const ScanOrder *so = &scan_orders[tx_size][DCT_DCT];
                uint8_t *base = t->plane[plane].dst;
                int stride = t->plane[plane].stride;
                for (int row = 0; row < high; row += step) {
                    for (int col = 0; col < wide; col += step) {
                        int eob = decode_block_tokens(t, plane, so, col, row, tx_size, mi->segment_id, 1);
                        if (eob > 0) {
                            uint8_t *dst = base + (ptrdiff_t)4 * row * stride + 4 * col * bps;
                            PROF_BEGIN();
                            vp9_inverse_transform(t, plane, DCT_DCT, tx_size, dst, stride, eob);
                            PROF_END(PROF_ITX);
                            clear_coefs(t, so->scan, eob);
                        }
                        eobtotal += eob;
                    }
                }
            }
            if (bsize >= BLOCK_8X8 && eobtotal == 0)
                mi->skip = 1; // for the loop filter, and the contexts that follow
        }
    }
    t->corrupted |= vp9_bool_error(&t->bd);
    if (d->lf_level)
        vp9_lf_build_mask(d, mi, mi_row, mi_col, bw, bh);
}

static int read_partition(Vp9Tile *t, int mi_row, int mi_col, bool has_rows, bool has_cols, int bsl)
{
    Vp9Decoder *d = t->d;
    int above = (d->above_seg_context[mi_col] >> bsl) & 1, left = (t->left_seg_context[mi_row & 7] >> bsl) & 1;
    int ctx = left * 2 + above + bsl * 4;
    const uint8_t *probs = d->key || d->intra_only ? kf_partition_probs[ctx] : d->fc.partition_prob[ctx];
    int p;
    if (has_rows && has_cols)
        p = vp9_bool_tree(&t->bd, partition_tree, probs);
    else if (!has_rows && has_cols)
        p = vp9_bool_get(&t->bd, probs[1]) ? PARTITION_SPLIT : PARTITION_HORZ;
    else if (has_rows && !has_cols)
        p = vp9_bool_get(&t->bd, probs[2]) ? PARTITION_SPLIT : PARTITION_VERT;
    else
        p = PARTITION_SPLIT;
    if (t->counts)
        t->counts->partition[ctx][p]++;
    return p;
}

static void decode_partition(Vp9Tile *t, int mi_row, int mi_col, int bsize, int n4x4_l2)
{
    Vp9Decoder *d = t->d;
    int n8x8_l2 = n4x4_l2 - 1, num_8x8_wh = 1 << n8x8_l2, hbs = num_8x8_wh >> 1;
    if (mi_row >= d->mi_rows || mi_col >= d->mi_cols || t->corrupted)
        return;
    bool has_rows = mi_row + hbs < d->mi_rows, has_cols = mi_col + hbs < d->mi_cols;
    int partition = read_partition(t, mi_row, mi_col, has_rows, has_cols, n8x8_l2);
    int subsize = subsize_lookup[partition][bsize];
    if (!hbs) {
        t->bmode_blocks_wl = 1 >> !!(partition & PARTITION_VERT);
        t->bmode_blocks_hl = 1 >> !!(partition & PARTITION_HORZ);
        decode_block(t, mi_row, mi_col, subsize, 1, 1);
    } else {
        switch (partition) {
        case PARTITION_NONE:
            decode_block(t, mi_row, mi_col, subsize, n4x4_l2, n4x4_l2);
            break;
        case PARTITION_HORZ:
            decode_block(t, mi_row, mi_col, subsize, n4x4_l2, n8x8_l2);
            if (has_rows)
                decode_block(t, mi_row + hbs, mi_col, subsize, n4x4_l2, n8x8_l2);
            break;
        case PARTITION_VERT:
            decode_block(t, mi_row, mi_col, subsize, n8x8_l2, n4x4_l2);
            if (has_cols)
                decode_block(t, mi_row, mi_col + hbs, subsize, n8x8_l2, n4x4_l2);
            break;
        default:
            decode_partition(t, mi_row, mi_col, subsize, n8x8_l2);
            decode_partition(t, mi_row, mi_col + hbs, subsize, n8x8_l2);
            decode_partition(t, mi_row + hbs, mi_col, subsize, n8x8_l2);
            decode_partition(t, mi_row + hbs, mi_col + hbs, subsize, n8x8_l2);
        }
    }
    if (bsize >= BLOCK_8X8 && (bsize == BLOCK_8X8 || partition != PARTITION_SPLIT)) {
        memset(d->above_seg_context + mi_col, partition_context_above[subsize], (size_t)num_8x8_wh);
        memset(t->left_seg_context + (mi_row & 7), partition_context_left[subsize], (size_t)num_8x8_wh);
    }
}

// Decode a tile whose bool decoder, extent and buffers are set up.
void vp9_decode_tile(Vp9Tile *t)
{
    Vp9Decoder *d = t->d;
    for (int i = 0; i < 3; i++) {
        t->plane[i].ss_x = i ? d->ss_x : 0;
        t->plane[i].ss_y = i ? d->ss_y : 0;
        t->plane[i].seg_dequant = i ? &d->uv_dequant[0][0] : &d->y_dequant[0][0];
    }
    for (int mi_row = t->mi_row_start; mi_row < t->mi_row_end && !t->corrupted; mi_row += 8) {
        memset(t->left_context, 0, sizeof(t->left_context));
        memset(t->left_seg_context, 0, sizeof(t->left_seg_context));
        for (int mi_col = t->mi_col_start; mi_col < t->mi_col_end; mi_col += 8)
            decode_partition(t, mi_row, mi_col, BLOCK_64X64, 4);
    }
}
