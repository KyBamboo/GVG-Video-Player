// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9.c - VP9 video decoder (software): frame headers, probability updates
// and adaptation, frame buffers and the per-frame decoding loop. A port of
// libvpx's decoder (vp9/decoder/vp9_decodeframe.c, vp9_decoder.c,
// vp9_dsubexp.c and vp9/common/vp9_entropy*.c), BSD licensed; blocks are in
// vp9_block.c, reconstruction in vp9_recon.c, the loop filter in vp9_lf.c.
//
// Per frame: the uncompressed header (6.2: size, references, loop filter,
// quantiser, segmentation, tiles), then the compressed header's probability
// updates (6.3), then the tiles, each with its own boolean decoder, block by
// block. The loop filter runs once the frame is reconstructed. Unless the
// frame is error resilient or frame-parallel, the probabilities then adapt
// to the symbols the frame used (8.4), and may be saved into one of four
// contexts for later frames. As in libvpx, decoding starts at a key frame or
// an intra-only frame, and a damaged frame stops it until the next one.
//
// Section numbers refer to the VP9 Bitstream & Decoding Process
// Specification v0.6.
#include "vp9_int.h"
#include "bits.h"

// ---------------------------------------------------------------------------
// Frame buffers

static void free_frame(Vp9Frame *f)
{
    rt_free(f->mem);
    rt_free(f->mvs);
    memset(f, 0, sizeof(*f));
}

// Planes cover whole superblocks: blocks are predicted whole, even where
// they reach past the picture.
static bool alloc_frame(Vp9Decoder *d, Vp9Frame *f, int width, int height)
{
    int bps = d->bit_depth > 8 ? 2 : 1;
    int w64 = (width + 63) & ~63, h64 = (height + 63) & ~63;
    int stride_y = (w64 + 32) * bps, stride_uv = ((w64 >> d->ss_x) + 32) * bps;
    size_t size_y = (size_t)stride_y * (size_t)h64, size_uv = (size_t)stride_uv * (size_t)(h64 >> d->ss_y);
    size_t total = size_y + 2 * size_uv + 64 + 256;
    if (total > f->mem_size) {
        rt_free(f->mem);
        f->mem_size = 0;
        if (!(f->mem = rt_alloc(total)))
            return false;
        f->mem_size = total;
    }
    uint8_t *base = (uint8_t *)(((uintptr_t)f->mem + 63) & ~(uintptr_t)63);
    f->plane[0] = base;
    f->plane[1] = base + size_y;
    f->plane[2] = base + size_y + size_uv;
    f->stride[0] = stride_y;
    f->stride[1] = f->stride[2] = stride_uv;
    f->width = width;
    f->height = height;
    f->uv_width = (width + d->ss_x) >> d->ss_x;
    f->uv_height = (height + d->ss_y) >> d->ss_y;
    f->aligned_width = (width + 7) & ~7;
    f->aligned_height = (height + 7) & ~7;
    f->uv_aligned_width = f->aligned_width >> d->ss_x;
    f->uv_aligned_height = f->aligned_height >> d->ss_y;
    f->bit_depth = d->bit_depth;
    f->ss_x = d->ss_x;
    f->ss_y = d->ss_y;
    f->color_space = d->color_space;
    f->full_range = d->full_range;
    int mis = ((width + 7) >> 3) * ((height + 7) >> 3);
    if (mis > f->mvs_cap) {
        rt_free(f->mvs);
        f->mvs_cap = 0;
        if (!(f->mvs = rt_alloc(sizeof(Vp9MvRef) * (size_t)mis)))
            return false;
        f->mvs_cap = mis;
    }
    return true;
}

// A buffer neither in a reference slot nor holding the previous frame's vectors
static int free_frame_index(const Vp9Decoder *d)
{
    for (int i = 0; i < VP9_POOL; i++) {
        bool used = i == d->prev_frame;
        for (int s = 0; s < 8 && !used; s++)
            used = d->ref_map[s] == i;
        if (!used)
            return i;
    }
    return -1;
}

// Mode info, contexts and segment maps for the frame size (libvpx's
// resize_context_buffers); cleared when the size changes.
static bool alloc_context(Vp9Decoder *d, int width, int height)
{
    int mi_cols = (width + 7) >> 3, mi_rows = (height + 7) >> 3;
    bool resized = width != d->width || height != d->height;
    d->mi_cols = mi_cols;
    d->mi_rows = mi_rows;
    d->sb_cols = (mi_cols + 7) >> 3;
    d->sb_rows = (mi_rows + 7) >> 3;
    if (mi_cols > d->mi_alloc_cols || mi_rows > d->mi_alloc_rows) {
        int cols = RT_MAX(mi_cols, d->mi_alloc_cols), rows = RT_MAX(mi_rows, d->mi_alloc_rows);
        int sb_cols = (cols + 7) >> 3, sb_rows = (rows + 7) >> 3;
        rt_free(d->mi);
        rt_free(d->mi_grid);
        rt_free(d->above_seg_context);
        rt_free(d->lfm);
        for (int i = 0; i < 3; i++)
            rt_free(d->above_context[i]);
        for (int i = 0; i < 2; i++)
            rt_free(d->seg_map[i]);
        d->mi_alloc_cols = d->mi_alloc_rows = 0;
        size_t n = (size_t)cols * (size_t)rows;
        d->mi = rt_alloc(sizeof(Vp9ModeInfo) * n);
        d->mi_grid = rt_alloc(sizeof(Vp9ModeInfo *) * n);
        d->above_seg_context = rt_alloc((size_t)sb_cols * 8 + 16);
        d->lfm = rt_alloc(sizeof(Vp9LoopFilterMask) * (size_t)sb_cols * (size_t)sb_rows);
        for (int i = 0; i < 3; i++)
            d->above_context[i] = rt_alloc((size_t)sb_cols * 16 + 32);
        for (int i = 0; i < 2; i++)
            d->seg_map[i] = rt_alloc(n);
        if (!d->mi || !d->mi_grid || !d->above_seg_context || !d->lfm || !d->above_context[0] ||
            !d->above_context[1] || !d->above_context[2] || !d->seg_map[0] || !d->seg_map[1])
            return false;
        d->mi_alloc_cols = cols;
        d->mi_alloc_rows = rows;
        resized = true;
    }
    if (resized) {
        size_t n = (size_t)d->mi_alloc_cols * (size_t)d->mi_alloc_rows;
        memset(d->mi_grid, 0, sizeof(Vp9ModeInfo *) * n);
        memset(d->seg_map[0], 0, n);
        memset(d->seg_map[1], 0, n);
    }
    d->width = width;
    d->height = height;
    return true;
}

// ---------------------------------------------------------------------------
// Probabilities: defaults (setup_past_independence), delta updates (6.3) and
// adaptation (8.4)

static void default_probs(Vp9FrameContext *fc)
{
    memcpy(fc->coef_probs[TX_4X4], default_coef_4x4, sizeof(Vp9CoefProbs));
    memcpy(fc->coef_probs[TX_8X8], default_coef_8x8, sizeof(Vp9CoefProbs));
    memcpy(fc->coef_probs[TX_16X16], default_coef_16x16, sizeof(Vp9CoefProbs));
    memcpy(fc->coef_probs[TX_32X32], default_coef_32x32, sizeof(Vp9CoefProbs));
    memcpy(fc->uv_mode_prob, default_if_uv_probs, sizeof(fc->uv_mode_prob));
    memcpy(fc->y_mode_prob, default_if_y_probs, sizeof(fc->y_mode_prob));
    memcpy(fc->switchable_interp_prob, default_switchable_interp_prob, sizeof(fc->switchable_interp_prob));
    memcpy(fc->partition_prob, default_partition_probs, sizeof(fc->partition_prob));
    memcpy(fc->intra_inter_prob, default_intra_inter_p, sizeof(fc->intra_inter_prob));
    memcpy(fc->comp_inter_prob, default_comp_inter_p, sizeof(fc->comp_inter_prob));
    memcpy(fc->comp_ref_prob, default_comp_ref_p, sizeof(fc->comp_ref_prob));
    memcpy(fc->single_ref_prob, default_single_ref_p, sizeof(fc->single_ref_prob));
    memcpy(fc->tx_p8x8, default_tx_p8x8, sizeof(fc->tx_p8x8));
    memcpy(fc->tx_p16x16, default_tx_p16x16, sizeof(fc->tx_p16x16));
    memcpy(fc->tx_p32x32, default_tx_p32x32, sizeof(fc->tx_p32x32));
    memcpy(fc->skip_probs, default_skip_probs, sizeof(fc->skip_probs));
    memcpy(fc->inter_mode_probs, default_inter_mode_probs, sizeof(fc->inter_mode_probs));
    fc->mv = default_mv_probs;
    fc->initialized = true;
}

// Key, intra-only and error resilient frames forget what came before
// (vp9_setup_past_independence).
static void setup_past_independence(Vp9Decoder *d)
{
    memset(d->seg.feature_mask, 0, sizeof(d->seg.feature_mask));
    memset(d->seg.feature_data, 0, sizeof(d->seg.feature_data));
    d->seg.abs_delta = false;
    if (d->seg_map[0]) {
        size_t n = (size_t)d->mi_alloc_cols * (size_t)d->mi_alloc_rows;
        memset(d->seg_map[0], 0, n);
        memset(d->seg_map[1], 0, n);
    }
    static const int8_t ref_deltas[4] = { 1, 0, -1, -1 };
    memcpy(d->lf_ref_deltas, ref_deltas, sizeof(ref_deltas));
    memset(d->lf_mode_deltas, 0, sizeof(d->lf_mode_deltas));
    default_probs(&d->fc);
    if (d->key || d->error_res || d->reset_ctx == 3) {
        for (int i = 0; i < 4; i++)
            d->frame_contexts[i] = d->fc;
    } else if (d->reset_ctx == 2) {
        d->frame_contexts[d->ctx_idx] = d->fc;
    }
    memset(d->sign_bias, 0, sizeof(d->sign_bias));
    d->ctx_idx = 0;
}

static int inv_recenter_nonneg(int v, int m)
{
    if (v > 2 * m)
        return v;
    return (v & 1) ? m - ((v + 1) >> 1) : m + (v >> 1);
}

// Delta-coded probability updates: multiples of 13 (from 7) first, then the rest in order
static const uint8_t inv_map_table[255] = {
    7,   20,  33,  46,  59,  72,  85,  98,  111, 124, 137, 150, 163, 176, 189, 202, 215, 228, 241, 254, 1,
    2,   3,   4,   5,   6,   8,   9,   10,  11,  12,  13,  14,  15,  16,  17,  18,  19,  21,  22,  23,  24,
    25,  26,  27,  28,  29,  30,  31,  32,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,  44,  45,  47,
    48,  49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,
    70,  71,  73,  74,  75,  76,  77,  78,  79,  80,  81,  82,  83,  84,  86,  87,  88,  89,  90,  91,  92,
    93,  94,  95,  96,  97,  99,  100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 112, 113, 114, 115,
    116, 117, 118, 119, 120, 121, 122, 123, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 138,
    139, 140, 141, 142, 143, 144, 145, 146, 147, 148, 149, 151, 152, 153, 154, 155, 156, 157, 158, 159, 160,
    161, 162, 164, 165, 166, 167, 168, 169, 170, 171, 172, 173, 174, 175, 177, 178, 179, 180, 181, 182, 183,
    184, 185, 186, 187, 188, 190, 191, 192, 193, 194, 195, 196, 197, 198, 199, 200, 201, 203, 204, 205, 206,
    207, 208, 209, 210, 211, 212, 213, 214, 216, 217, 218, 219, 220, 221, 222, 223, 224, 225, 226, 227, 229,
    230, 231, 232, 233, 234, 235, 236, 237, 238, 239, 240, 242, 243, 244, 245, 246, 247, 248, 249, 250, 251,
    252, 253, 253,
};

static int inv_remap_prob(int v, int m)
{
    v = inv_map_table[v];
    m--;
    if ((m << 1) <= 255)
        return 1 + inv_recenter_nonneg(v, m);
    return 255 - inv_recenter_nonneg(v, 255 - 1 - m);
}

static int decode_term_subexp(Vp9BoolDecoder *b)
{
    if (!vp9_bool_get(b, 128))
        return vp9_bool_literal(b, 4);
    if (!vp9_bool_get(b, 128))
        return vp9_bool_literal(b, 4) + 16;
    if (!vp9_bool_get(b, 128))
        return vp9_bool_literal(b, 5) + 32;
    int v = vp9_bool_literal(b, 7); // decode_uniform
    return (v < 65 ? v : (v << 1) - 65 + vp9_bool_get(b, 128)) + 64;
}

static void diff_update_prob(Vp9BoolDecoder *b, uint8_t *p)
{
    if (vp9_bool_get(b, 252))
        *p = (uint8_t)inv_remap_prob(decode_term_subexp(b), *p);
}

static void update_mv_probs(Vp9BoolDecoder *b, uint8_t *p, int n)
{
    for (int i = 0; i < n; i++)
        if (vp9_bool_get(b, 252))
            p[i] = (uint8_t)((vp9_bool_literal(b, 7) << 1) | 1);
}

// The compressed header (6.3): transform mode, reference mode and
// probability updates. False if damaged.
static bool read_compressed_header(Vp9Decoder *d, const uint8_t *data, size_t size)
{
    Vp9BoolDecoder bd, *b = &bd;
    Vp9FrameContext *fc = &d->fc;
    if (!vp9_bool_init(b, data, size))
        return false;
    if (d->lossless) {
        d->tx_mode = ONLY_4X4;
    } else {
        d->tx_mode = vp9_bool_literal(b, 2);
        if (d->tx_mode == ALLOW_32X32)
            d->tx_mode += vp9_bool_get(b, 128);
    }
    if (d->tx_mode == TX_MODE_SELECT) {
        for (int i = 0; i < 2; i++)
            diff_update_prob(b, &fc->tx_p8x8[i][0]);
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++)
                diff_update_prob(b, &fc->tx_p16x16[i][j]);
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 3; j++)
                diff_update_prob(b, &fc->tx_p32x32[i][j]);
    }
    for (int tx = TX_4X4; tx <= tx_mode_to_biggest_tx_size[d->tx_mode]; tx++) {
        if (!vp9_bool_get(b, 128))
            continue;
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++)
                for (int k = 0; k < 6; k++)
                    for (int l = 0; l < (k == 0 ? 3 : 6); l++)
                        for (int m = 0; m < 3; m++)
                            diff_update_prob(b, &fc->coef_probs[tx][i][j][k][l][m]);
    }
    for (int k = 0; k < 3; k++)
        diff_update_prob(b, &fc->skip_probs[k]);

    if (!d->key && !d->intra_only) {
        for (int i = 0; i < 7; i++)
            for (int j = 0; j < 3; j++)
                diff_update_prob(b, &fc->inter_mode_probs[i][j]);
        if (d->interp_filter == SWITCHABLE)
            for (int j = 0; j < 4; j++)
                for (int i = 0; i < 2; i++)
                    diff_update_prob(b, &fc->switchable_interp_prob[j][i]);
        for (int i = 0; i < 4; i++)
            diff_update_prob(b, &fc->intra_inter_prob[i]);

        // Compound prediction needs references on both sides in time
        bool compound_allowed = d->sign_bias[GOLDEN_FRAME] != d->sign_bias[LAST_FRAME] ||
                                d->sign_bias[ALTREF_FRAME] != d->sign_bias[LAST_FRAME];
        d->reference_mode = SINGLE_REFERENCE;
        if (compound_allowed && vp9_bool_get(b, 128))
            d->reference_mode = vp9_bool_get(b, 128) ? REFERENCE_MODE_SELECT : COMPOUND_REFERENCE;
        if (d->reference_mode != SINGLE_REFERENCE) {
            if (d->sign_bias[LAST_FRAME] == d->sign_bias[GOLDEN_FRAME]) {
                d->comp_fixed_ref = ALTREF_FRAME;
                d->comp_var_ref[0] = LAST_FRAME;
                d->comp_var_ref[1] = GOLDEN_FRAME;
            } else if (d->sign_bias[LAST_FRAME] == d->sign_bias[ALTREF_FRAME]) {
                d->comp_fixed_ref = GOLDEN_FRAME;
                d->comp_var_ref[0] = LAST_FRAME;
                d->comp_var_ref[1] = ALTREF_FRAME;
            } else {
                d->comp_fixed_ref = LAST_FRAME;
                d->comp_var_ref[0] = GOLDEN_FRAME;
                d->comp_var_ref[1] = ALTREF_FRAME;
            }
        }
        if (d->reference_mode == REFERENCE_MODE_SELECT)
            for (int i = 0; i < 5; i++)
                diff_update_prob(b, &fc->comp_inter_prob[i]);
        if (d->reference_mode != COMPOUND_REFERENCE)
            for (int i = 0; i < 5; i++) {
                diff_update_prob(b, &fc->single_ref_prob[i][0]);
                diff_update_prob(b, &fc->single_ref_prob[i][1]);
            }
        if (d->reference_mode != SINGLE_REFERENCE)
            for (int i = 0; i < 5; i++)
                diff_update_prob(b, &fc->comp_ref_prob[i]);

        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 9; i++)
                diff_update_prob(b, &fc->y_mode_prob[j][i]);
        for (int j = 0; j < 16; j++)
            for (int i = 0; i < 3; i++)
                diff_update_prob(b, &fc->partition_prob[j][i]);

        Vp9MvProbs *mv = &fc->mv;
        update_mv_probs(b, mv->joints, 3);
        for (int i = 0; i < 2; i++) {
            Vp9MvComponentProbs *c = &mv->comps[i];
            update_mv_probs(b, &c->sign, 1);
            update_mv_probs(b, c->classes, 10);
            update_mv_probs(b, c->class0, 1);
            update_mv_probs(b, c->bits, 10);
        }
        for (int i = 0; i < 2; i++) {
            Vp9MvComponentProbs *c = &mv->comps[i];
            for (int j = 0; j < 2; j++)
                update_mv_probs(b, c->class0_fp[j], 3);
            update_mv_probs(b, c->fp, 3);
        }
        if (d->allow_hp)
            for (int i = 0; i < 2; i++) {
                update_mv_probs(b, &mv->comps[i].class0_hp, 1);
                update_mv_probs(b, &mv->comps[i].hp, 1);
            }
    }
    return !vp9_bool_error(b);
}

static uint8_t get_prob(uint32_t num, uint32_t den)
{
    int p = (int)(((uint64_t)num * 256 + (den >> 1)) / den);
    return (uint8_t)(p > 255 ? 255 : p < 1 ? 1 : p);
}

static uint8_t weighted_prob(int prob1, int prob2, int factor)
{
    return (uint8_t)((prob1 * (256 - factor) + prob2 * factor + 128) >> 8);
}

static uint8_t merge_probs(uint8_t pre, uint32_t ct0, uint32_t ct1, uint32_t count_sat, uint32_t max_update_factor)
{
    uint32_t den = ct0 + ct1;
    uint8_t prob = den ? get_prob(ct0, den) : 128;
    uint32_t count = RT_MIN(den, count_sat);
    return weighted_prob(pre, prob, (int)(max_update_factor * count / count_sat));
}

static uint8_t mode_mv_merge_probs(uint8_t pre, uint32_t ct0, uint32_t ct1)
{
    static const uint8_t count_to_update_factor[21] = { 0,  6,  12, 19, 25, 32,  38,  44,  51,  57, 64,
                                                        70, 76, 83, 89, 96, 102, 108, 115, 121, 128 };
    uint32_t den = ct0 + ct1;
    if (!den)
        return pre;
    return weighted_prob(pre, get_prob(ct0, den), count_to_update_factor[RT_MIN(den, 20u)]);
}

static uint32_t tree_merge_probs(int i, const int8_t *tree, const uint8_t *pre, const uint32_t *counts,
                                 uint8_t *probs)
{
    int l = tree[i], r = tree[i + 1];
    uint32_t left = l <= 0 ? counts[-l] : tree_merge_probs(l, tree, pre, counts, probs);
    uint32_t right = r <= 0 ? counts[-r] : tree_merge_probs(r, tree, pre, counts, probs);
    probs[i >> 1] = mode_mv_merge_probs(pre[i >> 1], left, right);
    return left + right;
}

static void adapt_coef_probs(Vp9Decoder *d)
{
    const Vp9FrameContext *pre = &d->frame_contexts[d->ctx_idx];
    // Faster after a key frame
    uint32_t update_factor = !d->key && !d->intra_only && d->last_key ? 128 : 112, count_sat = 24;
    for (int t = 0; t < 4; t++)
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++)
                for (int k = 0; k < 6; k++)
                    for (int l = 0; l < (k == 0 ? 3 : 6); l++) {
                        const uint32_t *c = d->counts.coef[t][i][j][k][l];
                        uint32_t n0 = c[0], n1 = c[1], n2 = c[2], neob = c[3];
                        uint32_t eob = d->counts.eob_branch[t][i][j][k][l];
                        const uint8_t *p = pre->coef_probs[t][i][j][k][l];
                        uint8_t *q = d->fc.coef_probs[t][i][j][k][l];
                        q[0] = merge_probs(p[0], neob, eob - neob, count_sat, update_factor);
                        q[1] = merge_probs(p[1], n0, n1 + n2, count_sat, update_factor);
                        q[2] = merge_probs(p[2], n1, n2, count_sat, update_factor);
                    }
}

static void adapt_mode_probs(Vp9Decoder *d)
{
    Vp9FrameContext *fc = &d->fc;
    const Vp9FrameContext *pre = &d->frame_contexts[d->ctx_idx];
    const Vp9Counts *c = &d->counts;
    for (int i = 0; i < 4; i++)
        fc->intra_inter_prob[i] = mode_mv_merge_probs(pre->intra_inter_prob[i], c->intra_inter[i][0],
                                                      c->intra_inter[i][1]);
    for (int i = 0; i < 5; i++) {
        fc->comp_inter_prob[i] = mode_mv_merge_probs(pre->comp_inter_prob[i], c->comp_inter[i][0], c->comp_inter[i][1]);
        fc->comp_ref_prob[i] = mode_mv_merge_probs(pre->comp_ref_prob[i], c->comp_ref[i][0], c->comp_ref[i][1]);
        for (int j = 0; j < 2; j++)
            fc->single_ref_prob[i][j] = mode_mv_merge_probs(pre->single_ref_prob[i][j], c->single_ref[i][j][0],
                                                            c->single_ref[i][j][1]);
    }
    for (int i = 0; i < 7; i++)
        tree_merge_probs(0, inter_mode_tree, pre->inter_mode_probs[i], c->inter_mode[i], fc->inter_mode_probs[i]);
    for (int i = 0; i < 4; i++)
        tree_merge_probs(0, intra_mode_tree, pre->y_mode_prob[i], c->y_mode[i], fc->y_mode_prob[i]);
    for (int i = 0; i < 10; i++)
        tree_merge_probs(0, intra_mode_tree, pre->uv_mode_prob[i], c->uv_mode[i], fc->uv_mode_prob[i]);
    for (int i = 0; i < 16; i++)
        tree_merge_probs(0, partition_tree, pre->partition_prob[i], c->partition[i], fc->partition_prob[i]);
    if (d->interp_filter == SWITCHABLE)
        for (int i = 0; i < 4; i++)
            tree_merge_probs(0, switchable_interp_tree, pre->switchable_interp_prob[i], c->switchable_interp[i],
                             fc->switchable_interp_prob[i]);
    if (d->tx_mode == TX_MODE_SELECT) {
        for (int i = 0; i < 2; i++) {
            const uint32_t *c8 = c->tx_p8x8[i], *c16 = c->tx_p16x16[i], *c32 = c->tx_p32x32[i];
            fc->tx_p8x8[i][0] = mode_mv_merge_probs(pre->tx_p8x8[i][0], c8[0], c8[1]);
            fc->tx_p16x16[i][0] = mode_mv_merge_probs(pre->tx_p16x16[i][0], c16[0], c16[1] + c16[2]);
            fc->tx_p16x16[i][1] = mode_mv_merge_probs(pre->tx_p16x16[i][1], c16[1], c16[2]);
            fc->tx_p32x32[i][0] = mode_mv_merge_probs(pre->tx_p32x32[i][0], c32[0], c32[1] + c32[2] + c32[3]);
            fc->tx_p32x32[i][1] = mode_mv_merge_probs(pre->tx_p32x32[i][1], c32[1], c32[2] + c32[3]);
            fc->tx_p32x32[i][2] = mode_mv_merge_probs(pre->tx_p32x32[i][2], c32[2], c32[3]);
        }
    }
    for (int i = 0; i < 3; i++)
        fc->skip_probs[i] = mode_mv_merge_probs(pre->skip_probs[i], c->skip[i][0], c->skip[i][1]);
}

static void adapt_mv_probs(Vp9Decoder *d)
{
    Vp9MvProbs *fc = &d->fc.mv;
    const Vp9MvProbs *pre = &d->frame_contexts[d->ctx_idx].mv;
    tree_merge_probs(0, mv_joint_tree, pre->joints, d->counts.mv_joints, fc->joints);
    for (int i = 0; i < 2; i++) {
        Vp9MvComponentProbs *comp = &fc->comps[i];
        const Vp9MvComponentProbs *pc = &pre->comps[i];
        const Vp9MvComponentCounts *c = &d->counts.mv_comps[i];
        comp->sign = mode_mv_merge_probs(pc->sign, c->sign[0], c->sign[1]);
        tree_merge_probs(0, mv_class_tree, pc->classes, c->classes, comp->classes);
        comp->class0[0] = mode_mv_merge_probs(pc->class0[0], c->class0[0], c->class0[1]);
        for (int j = 0; j < 10; j++)
            comp->bits[j] = mode_mv_merge_probs(pc->bits[j], c->bits[j][0], c->bits[j][1]);
        for (int j = 0; j < 2; j++)
            tree_merge_probs(0, mv_fp_tree, pc->class0_fp[j], c->class0_fp[j], comp->class0_fp[j]);
        tree_merge_probs(0, mv_fp_tree, pc->fp, c->fp, comp->fp);
        if (d->allow_hp) {
            comp->class0_hp = mode_mv_merge_probs(pc->class0_hp, c->class0_hp[0], c->class0_hp[1]);
            comp->hp = mode_mv_merge_probs(pc->hp, c->hp[0], c->hp[1]);
        }
    }
}

// ---------------------------------------------------------------------------
// The uncompressed header (6.2)

static int read_signed(Bits *b, int n) // magnitude, then sign
{
    int v = (int)bits_u(b, n);
    return bits_u1(b) ? -v : v;
}

static bool read_sync_code(Bits *b)
{
    return bits_u(b, 8) == 0x49 && bits_u(b, 8) == 0x83 && bits_u(b, 8) == 0x42;
}

// color_config (6.2.2)
static bool read_bitdepth_colorspace(Vp9Decoder *d, Bits *b, int profile)
{
    d->bit_depth = profile >= 2 ? (bits_u1(b) ? 12 : 10) : 8;
    d->color_space = (int)bits_u(b, 3);
    if (d->color_space != 7) { // not sRGB
        d->full_range = bits_u1(b);
        if (profile == 1 || profile == 3) {
            d->ss_x = (int)bits_u1(b);
            d->ss_y = (int)bits_u1(b);
            if ((d->ss_x && d->ss_y) || bits_u1(b))
                return false; // 4:2:0 belongs to profiles 0 and 2; a reserved bit
        } else {
            d->ss_x = d->ss_y = 1;
        }
    } else {
        d->full_range = true;
        if (profile != 1 && profile != 3)
            return false; // 4:4:4 needs profile 1 or 3
        d->ss_x = d->ss_y = 0;
        if (bits_u1(b))
            return false;
    }
    return true;
}

static inline int dc_q(int bit_depth, int q, int delta)
{
    return dc_qlookup[(bit_depth - 8) >> 1][RT_CLAMP(q + delta, 0, 255)];
}

static inline int ac_q(int bit_depth, int q, int delta)
{
    return ac_qlookup[(bit_depth - 8) >> 1][RT_CLAMP(q + delta, 0, 255)];
}

static void setup_scale_factors(Vp9ScaleFactors *sf, int other_w, int other_h, int this_w, int this_h)
{
    // Each reference at most twice as large and sixteen times as small
    if (!(2 * this_w >= other_w && 2 * this_h >= other_h && this_w <= 16 * other_w && this_h <= 16 * other_h)) {
        sf->x_scale_fp = sf->y_scale_fp = -1;
        sf->scaled = false;
        return;
    }
    sf->x_scale_fp = (other_w << 14) / this_w;
    sf->y_scale_fp = (other_h << 14) / this_h;
    sf->x_step_q4 = (int)((int64_t)16 * sf->x_scale_fp >> 14);
    sf->y_step_q4 = (int)((int64_t)16 * sf->y_scale_fp >> 14);
    sf->scaled = sf->x_scale_fp != 1 << 14 || sf->y_scale_fp != 1 << 14;
}

typedef enum HeaderResult { HDR_OK, HDR_SHOW_EXISTING, HDR_SKIP, HDR_BAD } HeaderResult;

static HeaderResult header_error(Vp9Decoder *d, const char *why)
{
    d->error = why;
    return HDR_BAD;
}

// Parse the uncompressed header; *header_size receives its length in bytes
// and *compressed_size the compressed header's.
static HeaderResult read_uncompressed_header(Vp9Decoder *d, const uint8_t *data, size_t size, int *show_idx,
                                             size_t *header_size, int *compressed_size)
{
    Bits bits, *b = &bits;
    bits_init(b, data, size);
    if (bits_u(b, 2) != 2) // frame marker
        return header_error(d, "no frame marker");
    int profile = (int)bits_u1(b);
    profile |= (int)bits_u1(b) << 1;
    if (profile > 2)
        profile += (int)bits_u1(b);
    if (profile > 3)
        return header_error(d, "unknown profile");
    if (bits_u1(b)) { // show_existing_frame
        *show_idx = (int)bits_u(b, 3);
        return d->ref_map[*show_idx] >= 0 && !b->overrun ? HDR_SHOW_EXISTING
                                                          : header_error(d, "showing an empty reference slot");
    }
    d->profile = profile;
    d->last_key = d->key;
    d->last_intra_only = d->intra_only;
    d->key = !bits_u1(b);
    d->show_frame = bits_u1(b);
    d->error_res = bits_u1(b);
    int width, height;
    if (d->key) {
        if (!read_sync_code(b) || !read_bitdepth_colorspace(d, b, profile))
            return header_error(d, "bad key frame header");
        d->refresh_flags = 0xff;
        width = (int)bits_u(b, 16) + 1;
        height = (int)bits_u(b, 16) + 1;
        if (bits_u1(b)) // render size: a display hint
            bits_u(b, 32);
        if (!d->have_key)
            for (int i = 0; i < 8; i++)
                d->ref_map[i] = -1;
        d->have_key = true;
    } else {
        d->intra_only = d->show_frame ? false : bits_u1(b);
        d->reset_ctx = d->error_res ? 0 : (int)bits_u(b, 2);
        if (d->intra_only) {
            if (!read_sync_code(b))
                return header_error(d, "bad intra-only frame header");
            if (profile > 0) {
                if (!read_bitdepth_colorspace(d, b, profile))
                    return header_error(d, "bad intra-only frame header");
            } else { // profile 0 intra-only frames are 8-bit 4:2:0 BT.601
                d->color_space = 1;
                d->full_range = false;
                d->ss_x = d->ss_y = 1;
                d->bit_depth = 8;
            }
            d->refresh_flags = (int)bits_u(b, 8);
            width = (int)bits_u(b, 16) + 1;
            height = (int)bits_u(b, 16) + 1;
            if (bits_u1(b))
                bits_u(b, 32);
            if (!d->have_key)
                for (int i = 0; i < 8; i++)
                    d->ref_map[i] = -1;
            d->have_key = true;
        } else {
            if (!d->have_key)
                return HDR_SKIP;
            d->refresh_flags = (int)bits_u(b, 8);
            for (int i = 0; i < 3; i++) {
                d->ref_slot[i] = (int)bits_u(b, 3);
                int idx = d->ref_map[d->ref_slot[i]];
                if (idx < 0)
                    return header_error(d, "reference to an empty slot");
                d->refs[i].buf = &d->frames[idx];
                d->sign_bias[LAST_FRAME + i] = (int)bits_u1(b);
            }
            // The size of a reference, or explicit (6.2.6)
            int found = -1;
            for (int i = 0; i < 3 && found < 0; i++)
                if (bits_u1(b))
                    found = i;
            if (found >= 0) {
                width = d->refs[found].buf->width;
                height = d->refs[found].buf->height;
            } else {
                width = (int)bits_u(b, 16) + 1;
                height = (int)bits_u(b, 16) + 1;
            }
            bool any_valid = false;
            for (int i = 0; i < 3; i++) {
                const Vp9Frame *r = d->refs[i].buf;
                any_valid |= 2 * width >= r->width && 2 * height >= r->height && width <= 16 * r->width &&
                             height <= 16 * r->height;
                if (r->bit_depth != d->bit_depth || r->ss_x != d->ss_x || r->ss_y != d->ss_y)
                    return header_error(d, "reference of another format");
            }
            if (!any_valid)
                return header_error(d, "no reference of a usable size");
            if (bits_u1(b))
                bits_u(b, 32);
            d->allow_hp = bits_u1(b);
            static const int literal_to_filter[4] = { 1, 0, 2, 3 };
            d->interp_filter = bits_u1(b) ? SWITCHABLE : literal_to_filter[bits_u(b, 2)];
            for (int i = 0; i < 3; i++)
                setup_scale_factors(&d->refs[i].sf, d->refs[i].buf->width, d->refs[i].buf->height, width, height);
        }
    }
    if (!alloc_context(d, width, height))
        return header_error(d, "out of memory");

    if (!d->error_res) {
        d->refresh_ctx = bits_u1(b);
        d->parallel = bits_u1(b);
    } else {
        d->refresh_ctx = false;
        d->parallel = true;
    }
    d->ctx_idx = (int)bits_u(b, 2);
    if (d->key || d->intra_only || d->error_res)
        setup_past_independence(d);

    // loop_filter_params (6.2.8)
    d->lf_level = (int)bits_u(b, 6);
    d->lf_sharpness = (int)bits_u(b, 3);
    d->lf_delta_enabled = bits_u1(b);
    if (d->lf_delta_enabled && bits_u1(b)) {
        for (int i = 0; i < 4; i++)
            if (bits_u1(b))
                d->lf_ref_deltas[i] = (int8_t)read_signed(b, 6);
        for (int i = 0; i < 2; i++)
            if (bits_u1(b))
                d->lf_mode_deltas[i] = (int8_t)read_signed(b, 6);
    }

    // quantization_params (6.2.9)
    d->base_q = (int)bits_u(b, 8);
    d->dq_y_dc = bits_u1(b) ? read_signed(b, 4) : 0;
    d->dq_uv_dc = bits_u1(b) ? read_signed(b, 4) : 0;
    d->dq_uv_ac = bits_u1(b) ? read_signed(b, 4) : 0;
    d->lossless = !d->base_q && !d->dq_y_dc && !d->dq_uv_dc && !d->dq_uv_ac;

    // segmentation_params (6.2.11)
    d->seg.update_map = d->seg.update_data = false;
    if ((d->seg.enabled = bits_u1(b))) {
        if ((d->seg.update_map = bits_u1(b))) {
            for (int i = 0; i < 7; i++)
                d->seg.tree_probs[i] = (uint8_t)(bits_u1(b) ? bits_u(b, 8) : 255);
            d->seg.temporal_update = bits_u1(b);
            for (int i = 0; i < 3; i++)
                d->seg.pred_probs[i] = (uint8_t)(d->seg.temporal_update && bits_u1(b) ? bits_u(b, 8) : 255);
        }
        if ((d->seg.update_data = bits_u1(b))) {
            static const int feature_bits[4] = { 8, 6, 2, 0 }, feature_max[4] = { 255, 63, 3, 0 };
            d->seg.abs_delta = bits_u1(b);
            memset(d->seg.feature_mask, 0, sizeof(d->seg.feature_mask));
            memset(d->seg.feature_data, 0, sizeof(d->seg.feature_data));
            for (int i = 0; i < 8; i++)
                for (int j = 0; j < 4; j++) {
                    int v = 0;
                    if (bits_u1(b)) {
                        d->seg.feature_mask[i] |= (uint8_t)(1 << j);
                        v = (int)bits_u(b, feature_bits[j]);
                        v = RT_MIN(v, feature_max[j]);
                        if (j < 2 && bits_u1(b))
                            v = -v;
                    }
                    d->seg.feature_data[i][j] = (int16_t)v;
                }
        }
    }
    // Quantisers by segment (setup_segmentation_dequant)
    for (int i = 0; i < (d->seg.enabled ? 8 : 1); i++) {
        int q = d->base_q;
        if (d->seg.enabled && (d->seg.feature_mask[i] & 1 << SEG_LVL_ALT_Q)) {
            int data = d->seg.feature_data[i][SEG_LVL_ALT_Q];
            q = RT_CLAMP(d->seg.abs_delta ? data : d->base_q + data, 0, 255);
        }
        d->y_dequant[i][0] = (int16_t)dc_q(d->bit_depth, q, d->dq_y_dc);
        d->y_dequant[i][1] = (int16_t)ac_q(d->bit_depth, q, 0);
        d->uv_dequant[i][0] = (int16_t)dc_q(d->bit_depth, q, d->dq_uv_dc);
        d->uv_dequant[i][1] = (int16_t)ac_q(d->bit_depth, q, d->dq_uv_ac);
    }

    // tile_info (6.2.12)
    int sb_cols = (d->mi_cols + 7) >> 3, min_log2 = 0, max_log2 = 1;
    while ((64 << min_log2) < sb_cols)
        min_log2++;
    while ((sb_cols >> max_log2) >= 4)
        max_log2++;
    max_log2--;
    d->tile_cols_log2 = min_log2;
    for (int ones = max_log2 - min_log2; ones > 0 && bits_u1(b); ones--)
        d->tile_cols_log2++;
    d->tile_rows_log2 = (int)bits_u1(b);
    if (d->tile_rows_log2)
        d->tile_rows_log2 += (int)bits_u1(b);

    *compressed_size = (int)bits_u(b, 16);
    *header_size = (b->pos + 7) >> 3;
    if (b->overrun || !*compressed_size || *header_size + (size_t)*compressed_size > size)
        return header_error(d, "truncated header");
    return HDR_OK;
}

// ---------------------------------------------------------------------------
// Decoding

static void fill_image(const Vp9Frame *f, Vp9Image *out)
{
    for (int i = 0; i < 3; i++) {
        out->plane[i] = f->plane[i];
        out->stride[i] = f->stride[i];
    }
    out->width = f->width;
    out->height = f->height;
    out->bit_depth = f->bit_depth;
    out->ss_x = f->ss_x;
    out->ss_y = f->ss_y;
    out->color_space = f->color_space;
    out->full_range = f->full_range;
}

// ---------------------------------------------------------------------------
// Threads: a job list run by the caller and the workers it wakes

static void work(Vp9Worker *w)
{
    Vp9Decoder *d = w->d;
    for (;;) {
        LONG j = InterlockedIncrement(&d->next_job) - 1;
        if (j >= d->job_count)
            break;
        d->job(d, (int)j, w);
    }
}

static DWORD WINAPI worker_main(LPVOID param)
{
    Vp9Worker *w = param;
    for (;;) {
        WaitForSingleObject(w->go, INFINITE);
        if (w->d->quit)
            return 0;
        work(w);
        SetEvent(w->idle);
    }
}

// Run jobs 0..count-1, in order of starting, on as many threads as help.
static void run_jobs(Vp9Decoder *d, void (*job)(Vp9Decoder *, int, Vp9Worker *), int count)
{
    d->job = job;
    d->job_count = count;
    d->next_job = 0;
    int helpers = RT_MIN(d->threads, count) - 1;
    HANDLE idle[64];
    for (int i = 1; i <= helpers; i++) {
        idle[i - 1] = d->workers[i].idle;
        SetEvent(d->workers[i].go);
    }
    work(&d->workers[0]);
    if (helpers > 0)
        WaitForMultipleObjects((DWORD)helpers, idle, TRUE, INFINITE);
}

// Decode one tile of the current tile row
static void tile_job(Vp9Decoder *d, int col, Vp9Worker *w)
{
    Vp9Tile *t = &d->tiles[col];
    int row = d->tile_row;
    t->d = d;
    t->counts = d->parallel ? NULL : &w->counts;
    t->dqcoeff = w->dqcoeff;
    t->mc_buf = w->mc_buf;
    // Tile edges in mi: superblocks split evenly (vp9_tile_init)
    t->mi_row_start = RT_MIN(((row * d->sb_rows) >> d->tile_rows_log2) << 3, d->mi_rows);
    t->mi_row_end = RT_MIN((((row + 1) * d->sb_rows) >> d->tile_rows_log2) << 3, d->mi_rows);
    t->mi_col_start = RT_MIN(((col * d->sb_cols) >> d->tile_cols_log2) << 3, d->mi_cols);
    t->mi_col_end = RT_MIN((((col + 1) * d->sb_cols) >> d->tile_cols_log2) << 3, d->mi_cols);
    t->corrupted = !vp9_bool_init(&t->bd, d->tile_data[row][col].data, d->tile_data[row][col].size);
    if (!t->corrupted)
        vp9_decode_tile(t);
}

// Filter a superblock row, a superblock behind the row above
static void lf_job(Vp9Decoder *d, int row, Vp9Worker *w)
{
    (void)w;
    volatile LONG *above = row ? &d->lf_progress[row - 1] : NULL;
    for (int col = 0; col < d->sb_cols; col++) {
        if (above) {
            LONG need = RT_MIN(col + 2, d->sb_cols);
            for (int spins = 0; __atomic_load_n(above, __ATOMIC_ACQUIRE) < need; spins++)
                if (spins < 256)
                    YieldProcessor();
                else
                    SwitchToThread();
        }
        vp9_lf_sb(d, row * 8, col * 8);
        __atomic_store_n(&d->lf_progress[row], col + 1, __ATOMIC_RELEASE);
    }
}

// The tiles of the frame, each in its own part of the data (6.4). Tile
// columns are independent; tile rows follow each other.
static bool decode_tiles(Vp9Decoder *d, const uint8_t *data, const uint8_t *end)
{
    int tile_cols = 1 << d->tile_cols_log2, tile_rows = 1 << d->tile_rows_log2;
    for (int row = 0; row < tile_rows; row++) {
        for (int col = 0; col < tile_cols; col++) {
            bool last = row == tile_rows - 1 && col == tile_cols - 1;
            size_t size;
            if (!last) {
                if (end - data < 4)
                    return false;
                size = (size_t)data[0] << 24 | (size_t)data[1] << 16 | (size_t)data[2] << 8 | data[3];
                data += 4;
                if (size > (size_t)(end - data))
                    return false;
            } else {
                size = (size_t)(end - data);
            }
            if (!size)
                return false;
            d->tile_data[row][col].data = data;
            d->tile_data[row][col].size = size;
            data += size;
        }
    }
    int aligned_cols = d->sb_cols * 8;
    for (int i = 0; i < 3; i++)
        memset(d->above_context[i], 0, (size_t)aligned_cols * 2);
    memset(d->above_seg_context, 0, (size_t)aligned_cols);
    if (!d->parallel)
        for (int i = 0; i < d->threads; i++)
            memset(&d->workers[i].counts, 0, sizeof(Vp9Counts));
    for (int row = 0; row < tile_rows; row++) {
        d->tile_row = row;
        run_jobs(d, tile_job, tile_cols);
        for (int col = 0; col < tile_cols; col++)
            if (d->tiles[col].corrupted)
                return false;
    }
    if (!d->parallel) { // the workers' counts, summed
        uint32_t *sum = (uint32_t *)&d->counts;
        memset(sum, 0, sizeof(Vp9Counts));
        for (int i = 0; i < d->threads; i++) {
            const uint32_t *c = (const uint32_t *)&d->workers[i].counts;
            for (size_t k = 0; k < sizeof(Vp9Counts) / sizeof(uint32_t); k++)
                sum[k] += c[k];
        }
    }
    return true;
}

static void loop_filter(Vp9Decoder *d)
{
    if (d->sb_rows > d->lf_progress_rows) {
        rt_free((void *)d->lf_progress);
        d->lf_progress_rows = 0;
        if (!(d->lf_progress = rt_alloc(sizeof(LONG) * (size_t)d->sb_rows)))
            return;
        d->lf_progress_rows = d->sb_rows;
    }
    for (int i = 0; i < d->sb_rows; i++)
        d->lf_progress[i] = 0;
    run_jobs(d, lf_job, d->sb_rows);
}

Vp9Result vp9_decode(Vp9Decoder *d, const uint8_t *data, size_t size, Vp9Image *out)
{
    int show_idx = 0, compressed_size = 0;
    size_t header_size = 0;
    memset(out, 0, sizeof(*out));
    HeaderResult hr = read_uncompressed_header(d, data, size, &show_idx, &header_size, &compressed_size);
    if (hr == HDR_SHOW_EXISTING) {
        d->stats.shown_again++;
        fill_image(&d->frames[d->ref_map[show_idx]], out);
        return VP9_SHOWN;
    }
    if (hr == HDR_SKIP)
        return VP9_SKIPPED;
    if (hr == HDR_BAD)
        goto bad;

    d->error = "out of memory";
    if ((d->cur = free_frame_index(d)) < 0)
        goto bad;
    Vp9Frame *f = &d->frames[d->cur];
    if (!alloc_frame(d, f, d->width, d->height))
        goto bad;
    d->use_prev_frame_mvs = !d->error_res && d->width == d->last_width && d->height == d->last_height &&
                            !d->last_intra_only && d->last_show_frame && !d->last_key && d->prev_frame >= 0;

    d->fc = d->frame_contexts[d->ctx_idx];
    d->error = "probabilities never initialised";
    if (!d->fc.initialized)
        goto bad;
    if (!d->parallel)
        memset(&d->counts, 0, sizeof(d->counts));
    d->error = "damaged compressed header";
    if (!read_compressed_header(d, data + header_size, (size_t)compressed_size))
        goto bad;
    if (d->lf_level)
        vp9_lf_frame_init(d);
    d->error = "damaged tile data";
    {
        PROF_BEGIN();
        if (!decode_tiles(d, data + header_size + compressed_size, data + size))
            goto bad;
        PROF_END(PROF_TILES);
    }
    if (d->lf_level) {
        PROF_BEGIN();
        loop_filter(d);
        PROF_END(PROF_LF);
    }

    if (!d->error_res && !d->parallel) {
        adapt_coef_probs(d);
        if (!d->key && !d->intra_only) {
            adapt_mode_probs(d);
            adapt_mv_probs(d);
        }
    }
    if (d->refresh_ctx)
        d->frame_contexts[d->ctx_idx] = d->fc;

    for (int i = 0; i < 8; i++)
        if (d->refresh_flags >> i & 1)
            d->ref_map[i] = d->cur;
    d->last_show_frame = d->show_frame;
    d->prev_frame = d->cur;
    if (d->seg.enabled)
        d->seg_map_cur ^= 1;
    d->last_width = d->width;
    d->last_height = d->height;

    d->stats.frames++;
    d->stats.keys += d->key;
    d->stats.intra_only += !d->key && d->intra_only;
    d->stats.hidden += !d->show_frame;
    d->stats.error_res += d->error_res;
    d->stats.switchable += !d->key && !d->intra_only && d->interp_filter == SWITCHABLE;
    d->stats.compound += !d->key && !d->intra_only && d->reference_mode != SINGLE_REFERENCE;
    d->stats.scaled += !d->key && !d->intra_only && (d->refs[0].sf.scaled || d->refs[1].sf.scaled ||
                                                       d->refs[2].sf.scaled);
    d->stats.lossless += d->lossless;
    d->stats.segmented += d->seg.enabled;
    d->stats.tx_select += d->tx_mode == TX_MODE_SELECT;
    d->stats.high_mv += !d->key && !d->intra_only && d->allow_hp;
    d->stats.refresh_ctx += d->refresh_ctx;
    d->stats.parallel += d->parallel;
    d->stats.max_tile_cols = RT_MAX(d->stats.max_tile_cols, 1 << d->tile_cols_log2);
    d->stats.max_tile_rows = RT_MAX(d->stats.max_tile_rows, 1 << d->tile_rows_log2);
    if (!d->show_frame)
        return VP9_HIDDEN;
    fill_image(f, out);
    return VP9_SHOWN;

bad:
    if (d->stats.bad++ < 5)
        rt_log("vp9: frame %u: %s", d->stats.frames + d->stats.bad, d->error);
    d->have_key = false; // libvpx's need_resync
    for (int i = 0; i < d->threads; i++) // a block may have stopped halfway
        memset(d->workers[i].dqcoeff, 0, sizeof(int32_t) * 32 * 32);
    return VP9_BAD;
}

void vp9_reset(Vp9Decoder *d)
{
    for (int i = 0; i < 8; i++)
        d->ref_map[i] = -1;
    d->prev_frame = -1;
    d->have_key = false;
    d->key = d->intra_only = false;
    d->last_show_frame = false;
    d->last_width = d->last_height = 0;
    for (int i = 0; i < 4; i++)
        d->frame_contexts[i].initialized = false;
}

Vp9Decoder *vp9_create(int threads)
{
    vp9_init_tables();
    Vp9Decoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    if (threads <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        threads = (int)si.dwNumberOfProcessors;
    }
    threads = RT_CLAMP(threads, 1, 32);
    if (!(d->workers = rt_alloc(sizeof(Vp9Worker) * (size_t)threads))) {
        rt_free(d);
        return NULL;
    }
    d->worker_slots = threads;
    for (int i = 0; i < threads; i++, d->threads++) {
        Vp9Worker *w = &d->workers[i];
        w->d = d;
        w->dqcoeff = rt_alloc(sizeof(int32_t) * 32 * 32);
        w->mc_buf = rt_alloc(160 * 160 * 2);
        if (!w->dqcoeff || !w->mc_buf)
            break;
        if (i) {
            w->go = CreateEventW(NULL, FALSE, FALSE, NULL);
            w->idle = CreateEventW(NULL, FALSE, FALSE, NULL);
            if (!w->go || !w->idle || !(w->thread = CreateThread(NULL, 0, worker_main, w, 0, NULL)))
                break;
        }
    }
    if (!d->threads) {
        vp9_destroy(d);
        return NULL;
    }
    vp9_reset(d);
    return d;
}

void vp9_destroy(Vp9Decoder *d)
{
    if (!d)
        return;
    for (int i = 0; i < VP9_POOL; i++)
        free_frame(&d->frames[i]);
    rt_free(d->mi);
    rt_free(d->mi_grid);
    rt_free(d->above_seg_context);
    rt_free(d->lfm);
    for (int i = 0; i < 3; i++)
        rt_free(d->above_context[i]);
    for (int i = 0; i < 2; i++)
        rt_free(d->seg_map[i]);
    d->quit = true;
    for (int i = 0; i < d->threads; i++) {
        Vp9Worker *w = &d->workers[i];
        if (w->thread) {
            SetEvent(w->go);
            WaitForSingleObject(w->thread, INFINITE);
            CloseHandle(w->thread);
        }
    }
    for (int i = 0; i < d->worker_slots; i++) { // including one left half made
        Vp9Worker *w = &d->workers[i];
        if (w->go)
            CloseHandle(w->go);
        if (w->idle)
            CloseHandle(w->idle);
        rt_free(w->dqcoeff);
        rt_free(w->mc_buf);
    }
    rt_free(d->workers);
    rt_free((void *)d->lf_progress);
    rt_free(d);
}

#ifdef VP9_PROFILE
uint64_t vp9_prof[PROF_COUNT];
#endif

void vp9_describe(const Vp9Decoder *d, char *buf, size_t cap)
{
#ifdef VP9_PROFILE
    rt_log("vp9 profile (Mcycles): modes %u, tokens %u, intra %u, transforms %u, inter %u, tiles total %u, loop filter %u",
           (unsigned)(vp9_prof[PROF_MODES] >> 20), (unsigned)(vp9_prof[PROF_TOKENS] >> 20),
           (unsigned)(vp9_prof[PROF_INTRA] >> 20), (unsigned)(vp9_prof[PROF_ITX] >> 20),
           (unsigned)(vp9_prof[PROF_INTER] >> 20), (unsigned)(vp9_prof[PROF_TILES] >> 20),
           (unsigned)(vp9_prof[PROF_LF] >> 20));
    rt_log("vp9 profile (Mcycles): inter filtering %u, edge extension %u", (unsigned)(vp9_prof[PROF_MC] >> 20),
           (unsigned)(vp9_prof[PROF_BORDER] >> 20));
    memset(vp9_prof, 0, sizeof(vp9_prof));
#endif
    rt_snprintf(buf, cap,
                "%u frames (%u key, %u intra-only, %u hidden, %u shown again, %u damaged), error resilient %u, "
                "switchable filters %u, compound %u, scaled references %u, lossless %u, segmentation %u, "
                "transform select %u, high-precision vectors %u, context refresh %u, parallel %u, tiles up to %dx%d",
                d->stats.frames, d->stats.keys, d->stats.intra_only, d->stats.hidden, d->stats.shown_again,
                d->stats.bad, d->stats.error_res, d->stats.switchable, d->stats.compound, d->stats.scaled,
                d->stats.lossless, d->stats.segmented, d->stats.tx_select, d->stats.high_mv, d->stats.refresh_ctx,
                d->stats.parallel, d->stats.max_tile_cols, d->stats.max_tile_rows);
}
