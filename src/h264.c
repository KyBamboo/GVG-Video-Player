// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264.c - H.264/AVC bitstream parsing. See h264.h.
#include "h264.h"
#include "bits.h"

const uint8_t h264_zigzag4x4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
const uint8_t h264_field_scan4x4[16] = { 0, 4, 1, 8, 12, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15 };
const uint8_t h264_field_scan8x8[64] = {
    0,  8,  16, 1,  9,  24, 32, 17, 2,  25, 40, 48, 56, 33, 10, 3,  18, 41, 49, 57, 26, 11,
    4,  19, 34, 42, 50, 58, 27, 12, 5,  20, 35, 43, 51, 59, 28, 13, 6,  21, 36, 44, 52, 60,
    29, 14, 22, 37, 45, 53, 61, 30, 7,  15, 38, 46, 54, 62, 23, 31, 39, 47, 55, 63,
};
const uint8_t h264_zigzag8x8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

// ---------------------------------------------------------------------------
// Scaling lists (7.3.2.1.1.1, Tables 7-2 to 7-4), zig-zag order

static const uint8_t default_4x4_intra[16] = { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 };
static const uint8_t default_4x4_inter[16] = { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 };
static const uint8_t default_8x8_intra[64] = {
    6,  10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25,
    25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31,
    31, 31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42,
};
static const uint8_t default_8x8_inter[64] = {
    9,  13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22,
    22, 22, 22, 22, 22, 22, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27,
    27, 27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35,
};

// Reads one scaling_list(); returns true if it said "use the default list".
static bool parse_scaling_list(Bits *b, uint8_t *list, int n)
{
    int last = 8, next = 8;
    for (int j = 0; j < n; j++) {
        if (next) {
            int delta = bits_se(b);
            next = (last + delta + 256) & 255;
            if (j == 0 && next == 0)
                return true;
        }
        list[j] = (uint8_t)(next ? next : last);
        last = list[j];
    }
    return false;
}

// Parse the lists of an SPS (count 8 or 12) or PPS and resolve absent
// lists: fall-back rule A uses the defaults, rule B the SPS's lists (fb).
static void parse_scaling_matrix(Bits *b, int count, bool *present, uint8_t l4[6][16], uint8_t l8[6][64],
                                 const uint8_t (*fb4)[16], const uint8_t (*fb8)[64])
{
    for (int i = 0; i < count; i++) {
        present[i] = bits_u1(b);
        bool use_default = false;
        if (present[i])
            use_default = i < 6 ? parse_scaling_list(b, l4[i], 16) : parse_scaling_list(b, l8[i - 6], 64);
        if (i < 6) {
            if (use_default)
                memcpy(l4[i], i < 3 ? default_4x4_intra : default_4x4_inter, 16);
            else if (!present[i] && (i == 0 || i == 3))
                memcpy(l4[i], fb4 ? fb4[i] : i < 3 ? default_4x4_intra : default_4x4_inter, 16);
            else if (!present[i])
                memcpy(l4[i], l4[i - 1], 16);
        } else {
            int k = i - 6;
            if (use_default)
                memcpy(l8[k], k % 2 == 0 ? default_8x8_intra : default_8x8_inter, 64);
            else if (!present[i] && k < 2)
                memcpy(l8[k], fb8 ? fb8[k] : k == 0 ? default_8x8_intra : default_8x8_inter, 64);
            else if (!present[i])
                memcpy(l8[k], l8[k - 2], 64);
        }
    }
}

static void flat_lists(uint8_t l4[6][16], uint8_t l8[6][64])
{
    memset(l4, 16, 6 * 16);
    memset(l8, 16, 6 * 64);
}

void h264_scaling_lists(const H264Sps *sps, const H264Pps *pps, uint8_t l4[6][16], uint8_t l8[6][64])
{
    if (pps->scaling_matrix_present) {
        memcpy(l4, pps->scaling4x4, sizeof(pps->scaling4x4));
        memcpy(l8, pps->scaling8x8, sizeof(pps->scaling8x8));
    } else {
        memcpy(l4, sps->scaling4x4, sizeof(sps->scaling4x4));
        memcpy(l8, sps->scaling8x8, sizeof(sps->scaling8x8));
    }
}

// ---------------------------------------------------------------------------
// Sequence parameter set (7.3.2.1.1) and VUI (E.1.1)

static void skip_hrd(Bits *b)
{
    uint32_t cpb_cnt = bits_ue(b) + 1;
    bits_skip(b, 8); // bit_rate_scale, cpb_size_scale
    for (uint32_t i = 0; i < cpb_cnt && i < 32 && !b->overrun; i++) {
        bits_ue(b);
        bits_ue(b);
        bits_u1(b);
    }
    bits_skip(b, 20);
}

static void parse_vui(Bits *b, H264Sps *s)
{
    static const uint8_t sar_table[17][2] = {
        { 0, 1 },   { 1, 1 },   { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 }, { 32, 11 },
        { 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 },  { 3, 2 },   { 2, 1 },
    };
    if (bits_u1(b)) { // aspect_ratio_info_present_flag
        uint32_t idc = bits_u(b, 8);
        if (idc == 255) {
            s->sar_num = bits_u(b, 16);
            s->sar_den = bits_u(b, 16);
        } else if (idc < 17) {
            s->sar_num = sar_table[idc][0];
            s->sar_den = sar_table[idc][1];
        }
    }
    if (bits_u1(b)) // overscan_info_present_flag
        bits_u1(b);
    if (bits_u1(b)) { // video_signal_type_present_flag
        bits_skip(b, 3);
        s->full_range = bits_u1(b);
        if (bits_u1(b)) {
            s->colour_primaries = (uint8_t)bits_u(b, 8);
            s->transfer = (uint8_t)bits_u(b, 8);
            s->matrix_coeffs = (uint8_t)bits_u(b, 8);
        }
    }
    if (bits_u1(b)) { // chroma_loc_info_present_flag
        bits_ue(b);
        bits_ue(b);
    }
    if (bits_u1(b)) { // timing_info_present_flag
        s->num_units_in_tick = bits_u(b, 32);
        s->time_scale = bits_u(b, 32);
        bits_u1(b);
    }
    bool nal_hrd = bits_u1(b);
    if (nal_hrd)
        skip_hrd(b);
    bool vcl_hrd = bits_u1(b);
    if (vcl_hrd)
        skip_hrd(b);
    if (nal_hrd || vcl_hrd)
        bits_u1(b); // low_delay_hrd_flag
    bits_u1(b);     // pic_struct_present_flag
    if (bits_u1(b)) { // bitstream_restriction_flag
        bits_u1(b);
        bits_ue(b);
        bits_ue(b);
        bits_ue(b);
        bits_ue(b);
        uint32_t reorder = bits_ue(b), dpb = bits_ue(b);
        if (!b->overrun) { // some encoders cut the VUI short
            s->bitstream_restriction = true;
            s->max_num_reorder_frames = reorder;
            s->max_dec_frame_buffering = dpb;
        }
    }
}

// MaxDpbMbs from Table A-1.
static uint32_t max_dpb_mbs(const H264Sps *s)
{
    switch (s->level_idc) {
    case 9: case 10: return 396;
    case 11: return (s->constraint_flags & 0x10) && s->profile_idc != 100 ? 396 : 900; // level 1b
    case 12: case 13: case 20: return 2376;
    case 21: return 4752;
    case 22: case 30: return 8100;
    case 31: return 18000;
    case 32: return 20480;
    case 40: case 41: return 32768;
    case 42: return 34816;
    case 50: return 110400;
    case 51: case 52: return 184320;
    default: return 696320; // level 6 and anything unknown
    }
}

bool h264_parse_sps(H264Params *ps, const uint8_t *rbsp, size_t size)
{
    Bits b;
    bits_init(&b, rbsp + 1, size - 1);
    H264Sps s;
    memset(&s, 0, sizeof(s));
    s.profile_idc = (uint8_t)bits_u(&b, 8);
    s.constraint_flags = (uint8_t)bits_u(&b, 8);
    s.level_idc = (uint8_t)bits_u(&b, 8);
    uint32_t id = bits_ue(&b);
    if (id >= H264_MAX_SPS)
        return false;
    s.chroma_format_idc = 1;
    s.bit_depth_luma = s.bit_depth_chroma = 8;
    flat_lists(s.scaling4x4, s.scaling8x8);
    switch (s.profile_idc) {
    case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139:
    case 134: case 135:
        s.chroma_format_idc = (uint8_t)bits_ue(&b);
        if (s.chroma_format_idc > 3)
            return false;
        if (s.chroma_format_idc == 3)
            s.separate_colour_plane = bits_u1(&b);
        s.bit_depth_luma = (uint8_t)(bits_ue(&b) + 8);
        s.bit_depth_chroma = (uint8_t)(bits_ue(&b) + 8);
        if (s.bit_depth_luma > 14 || s.bit_depth_chroma > 14)
            return false;
        s.transform_bypass = bits_u1(&b);
        s.scaling_matrix_present = bits_u1(&b);
        if (s.scaling_matrix_present)
            parse_scaling_matrix(&b, s.chroma_format_idc != 3 ? 8 : 12, s.scaling_list_present, s.scaling4x4,
                                 s.scaling8x8, NULL, NULL);
        break;
    }
    s.log2_max_frame_num = (uint8_t)(bits_ue(&b) + 4);
    s.poc_type = (uint8_t)bits_ue(&b);
    if (s.log2_max_frame_num > 16 || s.poc_type > 2)
        return false;
    if (s.poc_type == 0) {
        s.log2_max_poc_lsb = (uint8_t)(bits_ue(&b) + 4);
        if (s.log2_max_poc_lsb > 16)
            return false;
    } else if (s.poc_type == 1) {
        s.delta_pic_order_always_zero = bits_u1(&b);
        s.offset_for_non_ref_pic = bits_se(&b);
        s.offset_for_top_to_bottom_field = bits_se(&b);
        uint32_t n = bits_ue(&b);
        if (n > 255)
            return false;
        s.num_ref_frames_in_poc_cycle = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++)
            s.offset_for_ref_frame[i] = bits_se(&b);
    }
    uint32_t refs = bits_ue(&b);
    if (refs > H264_MAX_DPB)
        return false;
    s.max_num_ref_frames = (uint8_t)refs;
    s.gaps_in_frame_num_allowed = bits_u1(&b);
    s.width_mbs = bits_ue(&b) + 1;
    s.height_map_units = bits_ue(&b) + 1;
    s.frame_mbs_only = bits_u1(&b);
    if (!s.frame_mbs_only)
        s.mbaff = bits_u1(&b);
    s.direct_8x8_inference = bits_u1(&b);
    s.height_mbs = s.height_map_units * (s.frame_mbs_only ? 1 : 2);
    if (s.width_mbs > 1024 || s.height_mbs > 1024)
        return false;
    s.width = s.width_mbs * 16;
    s.height = s.height_mbs * 16;
    if (bits_u1(&b)) { // frame_cropping_flag
        int chroma_array_type = s.separate_colour_plane ? 0 : s.chroma_format_idc;
        uint32_t cx = chroma_array_type == 1 || chroma_array_type == 2 ? 2 : 1;
        uint32_t cy = (chroma_array_type == 1 ? 2 : 1) * (s.frame_mbs_only ? 1 : 2);
        s.crop_left = bits_ue(&b) * cx;
        s.crop_right = bits_ue(&b) * cx;
        s.crop_top = bits_ue(&b) * cy;
        s.crop_bottom = bits_ue(&b) * cy;
        if (s.crop_left + s.crop_right >= s.width || s.crop_top + s.crop_bottom >= s.height)
            s.crop_left = s.crop_right = s.crop_top = s.crop_bottom = 0;
    }
    s.colour_primaries = s.transfer = s.matrix_coeffs = 2;
    if (bits_u1(&b))
        parse_vui(&b, &s);
    if (b.overrun && !s.bitstream_restriction)
        return false;

    uint32_t frames = max_dpb_mbs(&s) / (s.width_mbs * s.height_mbs);
    frames = RT_CLAMP(frames, 1u, 16u);
    if (!s.bitstream_restriction) {
        s.max_dec_frame_buffering = frames;
        // Intra-only profiles and POC type 2 never reorder.
        bool intra_only = s.profile_idc == 44
                       || ((s.profile_idc == 110 || s.profile_idc == 122 || s.profile_idc == 244)
                           && (s.constraint_flags & 0x10));
        s.max_num_reorder_frames = intra_only || s.poc_type == 2 ? 0 : frames;
    }
    s.max_dec_frame_buffering = RT_CLAMP(s.max_dec_frame_buffering, (uint32_t)s.max_num_ref_frames, 16u);
    s.max_num_reorder_frames = RT_MIN(s.max_num_reorder_frames, s.max_dec_frame_buffering);
    s.valid = true;
    ps->sps[id] = s;
    return true;
}

// ---------------------------------------------------------------------------
// Picture parameter set (7.3.2.2)

// more_rbsp_data(): is there anything before the rbsp_stop_one_bit?
static bool more_rbsp_data(const Bits *b)
{
    size_t n = b->size;
    while (n && b->data[n - 1] == 0)
        n--;
    if (!n)
        return false;
    int trailing = 0;
    while (!((b->data[n - 1] >> trailing) & 1))
        trailing++;
    size_t stop_bit = n * 8 - 1 - (size_t)trailing;
    return b->pos < stop_bit;
}

static uint32_t ceil_log2(uint32_t v)
{
    uint32_t n = 0;
    while ((1u << n) < v)
        n++;
    return n;
}

bool h264_parse_pps(H264Params *ps, const uint8_t *rbsp, size_t size)
{
    Bits b;
    bits_init(&b, rbsp + 1, size - 1);
    H264Pps p;
    memset(&p, 0, sizeof(p));
    uint32_t id = bits_ue(&b), sps_id = bits_ue(&b);
    if (id >= H264_MAX_PPS || sps_id >= H264_MAX_SPS)
        return false;
    p.sps_id = (uint8_t)sps_id;
    p.cabac = bits_u1(&b);
    p.bottom_field_pic_order_in_frame_present = bits_u1(&b);
    uint32_t groups = bits_ue(&b) + 1;
    if (groups > 8)
        return false;
    p.num_slice_groups = (uint8_t)groups;
    if (groups > 1) { // FMO (7.3.2.2)
        uint32_t type = bits_ue(&b);
        if (type > 6)
            return false;
        p.slice_group_map_type = (uint8_t)type;
        if (type == 0) {
            for (uint32_t i = 0; i < groups; i++) {
                uint32_t run = bits_ue(&b); // (read once: RT_MIN evaluates its arguments twice)
                p.run_length[i] = RT_MIN(run, 1u << 20) + 1;
            }
        } else if (type == 2) {
            for (uint32_t i = 0; i + 1 < groups; i++) {
                p.top_left[i] = bits_ue(&b);
                p.bottom_right[i] = bits_ue(&b);
            }
        } else if (type >= 3 && type <= 5) {
            p.slice_group_change_dir = bits_u1(&b);
            uint32_t rate = bits_ue(&b);
            p.slice_group_change_rate = RT_MIN(rate, 1u << 20) + 1;
        } else if (type == 6) {
            uint32_t units = bits_ue(&b) + 1, n = ceil_log2(groups);
            if (units > 1 << 20 || bits_left(&b) < (size_t)units * n)
                return false;
            p.slice_group_units = units;
            p.slice_group_id = rt_alloc(units);
            if (!p.slice_group_id)
                return false;
            for (uint32_t i = 0; i < units; i++)
                p.slice_group_id[i] = (uint8_t)bits_u(&b, (int)n);
        }
    }
    uint32_t r0 = bits_ue(&b) + 1, r1 = bits_ue(&b) + 1;
    if (r0 > 32 || r1 > 32)
        return false;
    p.num_ref_idx_default[0] = (uint8_t)r0;
    p.num_ref_idx_default[1] = (uint8_t)r1;
    p.weighted_pred = bits_u1(&b);
    p.weighted_bipred_idc = (uint8_t)bits_u(&b, 2);
    p.pic_init_qp = (int8_t)(26 + bits_se(&b));
    p.pic_init_qs = (int8_t)(26 + bits_se(&b));
    p.chroma_qp_index_offset = (int8_t)bits_se(&b);
    p.deblocking_filter_control_present = bits_u1(&b);
    p.constrained_intra_pred = bits_u1(&b);
    p.redundant_pic_cnt_present = bits_u1(&b);
    p.second_chroma_qp_index_offset = p.chroma_qp_index_offset;
    const H264Sps *sps = &ps->sps[sps_id];
    flat_lists(p.scaling4x4, p.scaling8x8);
    if (more_rbsp_data(&b)) {
        p.transform_8x8_mode = bits_u1(&b);
        p.scaling_matrix_present = bits_u1(&b);
        if (p.scaling_matrix_present) {
            int chroma = sps->valid ? sps->chroma_format_idc : 1;
            bool rule_b = sps->valid && sps->scaling_matrix_present;
            parse_scaling_matrix(&b, 6 + (chroma != 3 ? 2 : 6) * p.transform_8x8_mode, p.scaling_list_present,
                                 p.scaling4x4, p.scaling8x8, rule_b ? (const uint8_t (*)[16])sps->scaling4x4 : NULL,
                                 rule_b ? (const uint8_t (*)[64])sps->scaling8x8 : NULL);
        }
        p.second_chroma_qp_index_offset = (int8_t)bits_se(&b);
    }
    if (b.overrun || p.pic_init_qp < -26 || p.pic_init_qp > 51) {
        rt_free(p.slice_group_id);
        return false;
    }
    p.valid = true;
    rt_free(ps->pps[id].slice_group_id);
    ps->pps[id] = p;
    return true;
}

bool h264_pps_copy(H264Pps *dst, const H264Pps *src)
{
    uint8_t *ids = dst->slice_group_id;
    *dst = *src;
    dst->slice_group_id = NULL;
    if (!src->slice_group_id) {
        rt_free(ids);
        return true;
    }
    ids = rt_realloc(ids, src->slice_group_units);
    if (!ids) {
        dst->valid = false;
        return false;
    }
    memcpy(ids, src->slice_group_id, src->slice_group_units);
    dst->slice_group_id = ids;
    return true;
}

void h264_params_free(H264Params *ps)
{
    if (!ps)
        return;
    for (int i = 0; i < H264_MAX_PPS; i++) {
        rt_free(ps->pps[i].slice_group_id);
        ps->pps[i].slice_group_id = NULL;
    }
}

// ---------------------------------------------------------------------------
// Slice header (7.3.3)

static bool parse_ref_mods(Bits *b, H264SliceHeader *sh, int list)
{
    sh->ref_mod_present[list] = bits_u1(b);
    sh->ref_mod_count[list] = 0;
    if (!sh->ref_mod_present[list])
        return true;
    for (;;) {
        uint32_t idc = bits_ue(b);
        if (idc == 3)
            return true;
        if (idc > 2 || sh->ref_mod_count[list] > H264_MAX_REFS || b->overrun)
            return false;
        H264RefMod *m = &sh->ref_mod[list][sh->ref_mod_count[list]++];
        m->idc = (uint8_t)idc;
        m->value = bits_ue(b);
    }
}

static bool parse_weights(Bits *b, H264SliceHeader *sh, int chroma_array_type)
{
    sh->has_weights = true;
    sh->luma_log2_wd = (uint8_t)bits_ue(b);
    if (sh->luma_log2_wd > 7)
        return false;
    if (chroma_array_type) {
        sh->chroma_log2_wd = (uint8_t)bits_ue(b);
        if (sh->chroma_log2_wd > 7)
            return false;
    }
    for (int l = 0; l < (sh->slice_type == H264_SLICE_B ? 2 : 1); l++) {
        for (int i = 0; i < sh->num_ref_idx[l]; i++) {
            sh->luma_weight[l][i] = (int16_t)(1 << sh->luma_log2_wd);
            sh->luma_offset[l][i] = 0;
            sh->luma_weight_flag[l][i] = bits_u1(b);
            if (sh->luma_weight_flag[l][i]) {
                sh->luma_weight[l][i] = (int16_t)bits_se(b);
                sh->luma_offset[l][i] = (int16_t)bits_se(b);
            }
            for (int c = 0; c < 2; c++) {
                sh->chroma_weight[l][i][c] = (int16_t)(1 << sh->chroma_log2_wd);
                sh->chroma_offset[l][i][c] = 0;
            }
            if (chroma_array_type) {
                sh->chroma_weight_flag[l][i] = bits_u1(b);
                if (sh->chroma_weight_flag[l][i]) {
                    for (int c = 0; c < 2; c++) {
                        sh->chroma_weight[l][i][c] = (int16_t)bits_se(b);
                        sh->chroma_offset[l][i][c] = (int16_t)bits_se(b);
                    }
                }
            }
        }
    }
    return !b->overrun;
}

static bool parse_marking(Bits *b, H264SliceHeader *sh)
{
    if (sh->nal_type == H264_NAL_IDR) {
        sh->no_output_of_prior_pics = bits_u1(b);
        sh->long_term_reference = bits_u1(b);
        return true;
    }
    sh->adaptive_marking = bits_u1(b);
    if (!sh->adaptive_marking)
        return true;
    for (;;) {
        uint32_t op = bits_ue(b);
        if (op == 0)
            return true;
        if (op > 6 || sh->mmco_count >= H264_MAX_MMCO || b->overrun)
            return false;
        H264Mmco *m = &sh->mmco[sh->mmco_count++];
        m->op = (uint8_t)op;
        if (op == 1 || op == 3)
            m->difference_of_pic_nums_minus1 = bits_ue(b);
        if (op == 2)
            m->long_term_pic_num = bits_ue(b);
        if (op == 3 || op == 6)
            m->long_term_frame_idx = bits_ue(b);
        if (op == 4)
            m->max_long_term_frame_idx_plus1 = bits_ue(b);
    }
}

bool h264_parse_slice_header(const H264Params *ps, const uint8_t *rbsp, size_t size, H264SliceHeader *sh)
{
    memset(sh, 0, sizeof(*sh));
    if (size < 2)
        return false;
    sh->nal_ref_idc = (rbsp[0] >> 5) & 3;
    sh->nal_type = rbsp[0] & 31;
    Bits b;
    bits_init(&b, rbsp + 1, size - 1);
    sh->first_mb = bits_ue(&b);
    uint32_t type = bits_ue(&b);
    if (type > 9)
        return false;
    sh->slice_type = (uint8_t)(type % 5);
    uint32_t pps_id = bits_ue(&b);
    if (pps_id >= H264_MAX_PPS || !ps->pps[pps_id].valid)
        return false;
    sh->pps_id = (uint8_t)pps_id;
    const H264Pps *pps = &ps->pps[pps_id];
    const H264Sps *sps = &ps->sps[pps->sps_id];
    if (!sps->valid)
        return false;
    if (sps->separate_colour_plane)
        sh->colour_plane_id = (uint8_t)bits_u(&b, 2);
    sh->frame_num = bits_u(&b, sps->log2_max_frame_num);
    if (!sps->frame_mbs_only) {
        sh->field_pic = bits_u1(&b);
        if (sh->field_pic)
            sh->bottom_field = bits_u1(&b);
    }
    if (sh->nal_type == H264_NAL_IDR)
        sh->idr_pic_id = bits_ue(&b);
    if (sps->poc_type == 0) {
        sh->poc_lsb = bits_u(&b, sps->log2_max_poc_lsb);
        if (pps->bottom_field_pic_order_in_frame_present && !sh->field_pic)
            sh->delta_poc_bottom = bits_se(&b);
    }
    if (sps->poc_type == 1 && !sps->delta_pic_order_always_zero) {
        sh->delta_poc[0] = bits_se(&b);
        if (pps->bottom_field_pic_order_in_frame_present && !sh->field_pic)
            sh->delta_poc[1] = bits_se(&b);
    }
    if (pps->redundant_pic_cnt_present)
        sh->redundant_pic_cnt = bits_ue(&b);
    if (sh->slice_type == H264_SLICE_B)
        sh->direct_spatial_mv_pred = bits_u1(&b);
    sh->num_ref_idx[0] = sh->num_ref_idx[1] = 0;
    if (!h264_slice_is_intra(sh->slice_type)) {
        sh->num_ref_idx[0] = pps->num_ref_idx_default[0];
        if (sh->slice_type == H264_SLICE_B)
            sh->num_ref_idx[1] = pps->num_ref_idx_default[1];
        if (bits_u1(&b)) { // num_ref_idx_active_override_flag
            sh->num_ref_idx[0] = (uint8_t)(bits_ue(&b) + 1);
            if (sh->slice_type == H264_SLICE_B)
                sh->num_ref_idx[1] = (uint8_t)(bits_ue(&b) + 1);
        }
        int max = sh->field_pic ? 32 : 16;
        if (sh->num_ref_idx[0] > max || sh->num_ref_idx[1] > max)
            return false;
        if (!parse_ref_mods(&b, sh, 0))
            return false;
        if (sh->slice_type == H264_SLICE_B && !parse_ref_mods(&b, sh, 1))
            return false;
    }
    sh->ref_mod_present[1] &= sh->slice_type == H264_SLICE_B;
    int chroma_array_type = sps->separate_colour_plane ? 0 : sps->chroma_format_idc;
    if ((pps->weighted_pred && (sh->slice_type == H264_SLICE_P || sh->slice_type == H264_SLICE_SP))
        || (pps->weighted_bipred_idc == 1 && sh->slice_type == H264_SLICE_B)) {
        if (!parse_weights(&b, sh, chroma_array_type))
            return false;
    }
    if (sh->nal_ref_idc && !parse_marking(&b, sh))
        return false;
    if (pps->cabac && !h264_slice_is_intra(sh->slice_type)) {
        sh->cabac_init_idc = (uint8_t)bits_ue(&b);
        if (sh->cabac_init_idc > 2)
            return false;
    }
    int qp = pps->pic_init_qp + bits_se(&b);
    int qp_min = -6 * (sps->bit_depth_luma - 8);
    if (qp < qp_min || qp > 51)
        return false;
    sh->qp = (int8_t)qp;
    if (sh->slice_type == H264_SLICE_SP || sh->slice_type == H264_SLICE_SI) {
        if (sh->slice_type == H264_SLICE_SP)
            sh->sp_for_switch = bits_u1(&b);
        sh->qs = (int8_t)(pps->pic_init_qs + bits_se(&b));
    }
    if (pps->deblocking_filter_control_present) {
        sh->disable_deblocking_filter_idc = (uint8_t)bits_ue(&b);
        if (sh->disable_deblocking_filter_idc > 2)
            return false;
        if (sh->disable_deblocking_filter_idc != 1) {
            sh->alpha_offset_div2 = (int8_t)bits_se(&b);
            sh->beta_offset_div2 = (int8_t)bits_se(&b);
            if (sh->alpha_offset_div2 < -6 || sh->alpha_offset_div2 > 6 || sh->beta_offset_div2 < -6
                || sh->beta_offset_div2 > 6)
                return false;
        }
    }
    if (pps->num_slice_groups > 1 && pps->slice_group_map_type >= 3 && pps->slice_group_map_type <= 5) {
        // Ceil(Log2(PicSizeInMapUnits / SliceGroupChangeRate + 1)), without truncating the division
        uint32_t units = sps->width_mbs * sps->height_map_units, rate = pps->slice_group_change_rate, n = 0;
        while (((uint64_t)rate << n) < (uint64_t)units + rate)
            n++;
        sh->slice_group_change_cycle = bits_u(&b, (int)n);
    }
    if (sh->nal_type == H264_NAL_DPA) {
        if (pps->cabac)
            return false; // (partitions are CAVLC only: the Extended profile has no CABAC)
        sh->slice_id = bits_ue(&b);
    }
    if (b.overrun || sh->first_mb >= sps->width_mbs * sps->height_mbs)
        return false;
    sh->data_bit_offset = (uint32_t)(8 + b.pos);
    return true;
}

bool h264_parse_part_header(const H264Sps *sps, const H264Pps *pps, const uint8_t *rbsp, size_t size,
                            H264PartHeader *ph)
{
    memset(ph, 0, sizeof(*ph));
    if (size < 2)
        return false;
    Bits b;
    bits_init(&b, rbsp + 1, size - 1);
    ph->slice_id = bits_ue(&b);
    if (sps->separate_colour_plane)
        ph->colour_plane_id = (uint8_t)bits_u(&b, 2);
    if (pps->redundant_pic_cnt_present)
        ph->redundant_pic_cnt = bits_ue(&b);
    ph->data_bit_offset = (uint32_t)(8 + b.pos);
    return !b.overrun;
}

bool h264_parse_pic_id(const H264Params *ps, const uint8_t *rbsp, size_t size, H264PicId *id)
{
    memset(id, 0, sizeof(*id));
    if (size < 2)
        return false;
    id->nal_ref_idc = (rbsp[0] >> 5) & 3;
    id->nal_type = rbsp[0] & 31;
    Bits b;
    bits_init(&b, rbsp + 1, size - 1);
    id->first_mb = bits_ue(&b);
    uint32_t type = bits_ue(&b), pps_id = bits_ue(&b);
    if (type > 9 || pps_id >= H264_MAX_PPS || !ps->pps[pps_id].valid)
        return false;
    id->pps_id = (uint8_t)pps_id;
    const H264Pps *pps = &ps->pps[pps_id];
    const H264Sps *sps = &ps->sps[pps->sps_id];
    if (!sps->valid)
        return false;
    if (sps->separate_colour_plane)
        id->colour_plane_id = (uint8_t)bits_u(&b, 2);
    id->frame_num = bits_u(&b, sps->log2_max_frame_num);
    if (!sps->frame_mbs_only) {
        id->field_pic = bits_u1(&b);
        if (id->field_pic)
            id->bottom_field = bits_u1(&b);
    }
    if (id->nal_type == H264_NAL_IDR)
        id->idr_pic_id = bits_ue(&b);
    id->poc_type = sps->poc_type;
    if (sps->poc_type == 0) {
        id->poc_lsb = bits_u(&b, sps->log2_max_poc_lsb);
        if (pps->bottom_field_pic_order_in_frame_present && !id->field_pic)
            id->delta_poc_bottom = bits_se(&b);
    }
    if (sps->poc_type == 1 && !sps->delta_pic_order_always_zero) {
        id->delta_poc[0] = bits_se(&b);
        if (pps->bottom_field_pic_order_in_frame_present && !id->field_pic)
            id->delta_poc[1] = bits_se(&b);
    }
    if (pps->redundant_pic_cnt_present)
        id->redundant_pic_cnt = bits_ue(&b);
    return !b.overrun;
}

bool h264_new_picture(const H264PicId *a, const H264PicId *b)
{
    if (b->redundant_pic_cnt) // (a redundant picture's slices follow its primary picture's)
        return false;
    bool idr_a = a->nal_type == H264_NAL_IDR, idr_b = b->nal_type == H264_NAL_IDR;
    return a->frame_num != b->frame_num || a->pps_id != b->pps_id || a->field_pic != b->field_pic
        || a->bottom_field != b->bottom_field || (a->nal_ref_idc == 0) != (b->nal_ref_idc == 0)
        || (a->poc_type == 0 && b->poc_type == 0
            && (a->poc_lsb != b->poc_lsb || a->delta_poc_bottom != b->delta_poc_bottom))
        || (a->poc_type == 1 && b->poc_type == 1
            && (a->delta_poc[0] != b->delta_poc[0] || a->delta_poc[1] != b->delta_poc[1]))
        || idr_a != idr_b || (idr_a && a->idr_pic_id != b->idr_pic_id);
}

// ---------------------------------------------------------------------------
// Slice group maps (8.2.2)

bool h264_slice_group_map(const H264Sps *sps, const H264Pps *pps, uint32_t change_cycle, bool field_pic, uint8_t *map)
{
    int w = (int)sps->width_mbs, hm = (int)sps->height_map_units, units = w * hm, groups = pps->num_slice_groups;
    int mbs = field_pic || sps->frame_mbs_only ? units : 2 * units, dir = pps->slice_group_change_dir;
    uint8_t *mu = map; // mapUnitToSliceGroupMap, in the map's first units entries (then spread over it)
    int mu0 = (int)RT_MIN((uint64_t)change_cycle * pps->slice_group_change_rate, (uint64_t)units); // MapUnitsInSliceGroup0
    int upper_left = dir ? units - mu0 : mu0; // sizeOfUpperLeftGroup (types 4 and 5)
    if (groups <= 1) {
        memset(map, 0, (size_t)mbs);
        return true;
    }
    switch (pps->slice_group_map_type) {
    case 0: { // interleaved runs
        int i = 0;
        do {
            for (int g = 0; g < groups && i < units; i += (int)pps->run_length[g], g++)
                for (int j = 0; j < (int)pps->run_length[g] && i + j < units; j++)
                    mu[i + j] = (uint8_t)g;
        } while (i < units);
        break;
    }
    case 1: // dispersed
        for (int i = 0; i < units; i++)
            mu[i] = (uint8_t)(((i % w) + (((i / w) * groups) / 2)) % groups);
        break;
    case 2: // foreground rectangles, the last group left over
        memset(mu, groups - 1, (size_t)units);
        for (int g = groups - 2; g >= 0; g--) {
            uint32_t tl = pps->top_left[g], br = pps->bottom_right[g];
            if (tl > br || br >= (uint32_t)units || tl % w > br % w)
                return false;
            for (int y = (int)tl / w; y <= (int)br / w; y++)
                for (int x = (int)tl % w; x <= (int)br % w; x++)
                    mu[y * w + x] = (uint8_t)g;
        }
        break;
    case 3: { // box-out: a spiral from the centre, clockwise or (dir 1) counter-clockwise
        memset(mu, 1, (size_t)units);
        int x = (w - dir) / 2, y = (hm - dir) / 2, left = x, top = y, right = x, bottom = y;
        int xdir = dir - 1, ydir = dir;
        uint64_t steps = 0, guard = 4 * (uint64_t)(w + hm) * (uint64_t)(w + hm) + 4 * (uint64_t)units;
        for (int k = 0; k < mu0;) {
            bool vacant = mu[y * w + x] == 1;
            if (vacant)
                mu[y * w + x] = 0;
            if (xdir == -1 && x == left) {
                left = RT_MAX(left - 1, 0);
                x = left;
                xdir = 0;
                ydir = 2 * dir - 1;
            } else if (xdir == 1 && x == right) {
                right = RT_MIN(right + 1, w - 1);
                x = right;
                xdir = 0;
                ydir = 1 - 2 * dir;
            } else if (ydir == -1 && y == top) {
                top = RT_MAX(top - 1, 0);
                y = top;
                xdir = 1 - 2 * dir;
                ydir = 0;
            } else if (ydir == 1 && y == bottom) {
                bottom = RT_MIN(bottom + 1, hm - 1);
                y = bottom;
                xdir = 2 * dir - 1;
                ydir = 0;
            } else {
                x += xdir;
                y += ydir;
            }
            k += vacant;
            if (++steps > guard)
                return false;
        }
        break;
    }
    case 4: // raster scan
        for (int i = 0; i < units; i++)
            mu[i] = (uint8_t)(i < upper_left ? dir : 1 - dir);
        break;
    case 5: { // wipe: columns
        int k = 0;
        for (int j = 0; j < w; j++)
            for (int i = 0; i < hm; i++)
                mu[i * w + j] = (uint8_t)(k++ < upper_left ? dir : 1 - dir);
        break;
    }
    case 6: // explicit
        if (!pps->slice_group_id || pps->slice_group_units != (uint32_t)units)
            return false;
        for (int i = 0; i < units; i++) {
            if (pps->slice_group_id[i] >= groups)
                return false;
            mu[i] = pps->slice_group_id[i];
        }
        break;
    default:
        return false;
    }
    // Map units to macroblocks (8.2.2.8): a frame of an interlaced stream has pairs of macroblocks for units, MBAFF
    // as pairs of addresses, otherwise as the two rows. From the end, as a unit's index never exceeds its macroblocks'.
    if (mbs != units)
        for (int i = mbs - 1; i >= 0; i--)
            map[i] = sps->mbaff ? mu[i / 2] : mu[(i / (2 * w)) * w + i % w];
    return true;
}
