// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc.c - H.265/HEVC bitstream parsing. See hevc.h.
#include "hevc.h"
#include "bits.h"

static uint32_t ceil_log2(uint32_t v)
{
    uint32_t n = 0;
    while ((1u << n) < v)
        n++;
    return n;
}

// ---------------------------------------------------------------------------
// Scaling lists, 7.3.4 / 7.4.5

// Table 7-6, in up-right diagonal order.
static const uint8_t default_intra_8x8[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18, 17, 18, 18, 17, 18, 21,
    19, 20, 21, 20, 19, 21, 24, 22, 22, 24, 24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29,
    31, 35, 35, 31, 29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115,
};
static const uint8_t default_inter_8x8[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18, 18, 18, 18, 18, 18, 20,
    20, 20, 20, 20, 20, 20, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28,
    28, 28, 28, 28, 28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91,
};
static const uint8_t default_4x4[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
};

const uint8_t *hevc_default_scaling_list(int size_id, int matrix_id)
{
    if (size_id == 0)
        return default_4x4;
    return matrix_id < 3 ? default_intra_8x8 : default_inter_8x8;
}

static void scaling_list_default(HevcScalingList *sl)
{
    for (int size_id = 0; size_id < 4; size_id++) {
        for (int m = 0; m < 6; m++) {
            memcpy(sl->coef[size_id][m], hevc_default_scaling_list(size_id, m), 64);
            sl->dc[size_id][m] = 16;
        }
    }
}

static bool parse_scaling_list(Bits *b, HevcScalingList *sl)
{
    scaling_list_default(sl);
    for (int size_id = 0; size_id < 4; size_id++) {
        int count = size_id == 0 ? 16 : 64;
        for (int m = 0; m < 6; m += size_id == 3 ? 3 : 1) {
            if (!bits_u1(b)) { // scaling_list_pred_mode_flag == 0: copy
                uint32_t delta = bits_ue(b);
                int step = size_id == 3 ? 3 : 1;
                if (delta * (uint32_t)step > (uint32_t)m)
                    return false;
                if (delta) {
                    int ref = m - (int)delta * step;
                    memcpy(sl->coef[size_id][m], sl->coef[size_id][ref], 64);
                    sl->dc[size_id][m] = sl->dc[size_id][ref];
                } else {
                    memcpy(sl->coef[size_id][m], hevc_default_scaling_list(size_id, m), 64);
                    sl->dc[size_id][m] = 16;
                }
            } else {
                int next = 8;
                if (size_id > 1) {
                    int dc = bits_se(b) + 8;
                    if (dc < 1 || dc > 255)
                        return false;
                    next = dc;
                    sl->dc[size_id][m] = (uint8_t)dc;
                }
                for (int i = 0; i < count; i++) {
                    int delta = bits_se(b);
                    if (delta < -128 || delta > 127)
                        return false;
                    next = (next + delta + 256) % 256;
                    sl->coef[size_id][m][i] = (uint8_t)next;
                }
                if (size_id < 2)
                    sl->dc[size_id][m] = sl->coef[size_id][m][0];
            }
        }
    }
    // 32x32 chroma matrices (only used for 4:4:4) copy from 16x16.
    for (int m = 1; m < 6; m++) {
        if (m == 3)
            continue;
        memcpy(sl->coef[3][m], sl->coef[2][m], 64);
        sl->dc[3][m] = sl->dc[2][m];
    }
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Short-term reference picture sets, 7.3.7 / 7.4.8

static bool parse_st_rps(Bits *b, HevcStRps *rps, int idx, int num_in_sps, const HevcStRps *sets, bool in_slice)
{
    memset(rps, 0, sizeof(*rps));
    bool inter = idx != 0 && bits_u1(b);
    if (inter) {
        uint32_t delta_idx = in_slice ? bits_ue(b) + 1 : 1;
        if (delta_idx > (uint32_t)idx)
            return false;
        const HevcStRps *ref = &sets[idx - (int)delta_idx];
        int sign = (int)bits_u1(b);
        int32_t delta_rps = (1 - 2 * sign) * (int32_t)(bits_ue(b) + 1);
        int ref_count = ref->num_negative + ref->num_positive;
        bool used[HEVC_MAX_DPB * 2 + 1], use_delta[HEVC_MAX_DPB * 2 + 1];
        for (int j = 0; j <= ref_count; j++) {
            used[j] = bits_u1(b);
            use_delta[j] = used[j] ? true : bits_u1(b);
        }
        rps->ref_num_delta_pocs = (uint8_t)ref_count;

        // (7-61): negative pictures, closest first.
        int i = 0;
        for (int j = ref->num_positive - 1; j >= 0; j--) {
            int32_t d = ref->delta_s1[j] + delta_rps;
            if (d < 0 && use_delta[ref->num_negative + j] && i < HEVC_MAX_DPB) {
                rps->delta_s0[i] = d;
                rps->used_s0[i++] = used[ref->num_negative + j];
            }
        }
        if (delta_rps < 0 && use_delta[ref_count] && i < HEVC_MAX_DPB) {
            rps->delta_s0[i] = delta_rps;
            rps->used_s0[i++] = used[ref_count];
        }
        for (int j = 0; j < ref->num_negative; j++) {
            int32_t d = ref->delta_s0[j] + delta_rps;
            if (d < 0 && use_delta[j] && i < HEVC_MAX_DPB) {
                rps->delta_s0[i] = d;
                rps->used_s0[i++] = used[j];
            }
        }
        rps->num_negative = (uint8_t)i;

        // (7-62): positive pictures.
        i = 0;
        for (int j = ref->num_negative - 1; j >= 0; j--) {
            int32_t d = ref->delta_s0[j] + delta_rps;
            if (d > 0 && use_delta[j] && i < HEVC_MAX_DPB) {
                rps->delta_s1[i] = d;
                rps->used_s1[i++] = used[j];
            }
        }
        if (delta_rps > 0 && use_delta[ref_count] && i < HEVC_MAX_DPB) {
            rps->delta_s1[i] = delta_rps;
            rps->used_s1[i++] = used[ref_count];
        }
        for (int j = 0; j < ref->num_positive; j++) {
            int32_t d = ref->delta_s1[j] + delta_rps;
            if (d > 0 && use_delta[ref->num_negative + j] && i < HEVC_MAX_DPB) {
                rps->delta_s1[i] = d;
                rps->used_s1[i++] = used[ref->num_negative + j];
            }
        }
        rps->num_positive = (uint8_t)i;
    } else {
        uint32_t neg = bits_ue(b), pos = bits_ue(b);
        if (neg > HEVC_MAX_DPB || pos > HEVC_MAX_DPB || neg + pos > HEVC_MAX_DPB)
            return false;
        rps->num_negative = (uint8_t)neg;
        rps->num_positive = (uint8_t)pos;
        int32_t poc = 0;
        for (uint32_t i = 0; i < neg; i++) {
            poc -= (int32_t)bits_ue(b) + 1;
            rps->delta_s0[i] = poc;
            rps->used_s0[i] = bits_u1(b);
        }
        poc = 0;
        for (uint32_t i = 0; i < pos; i++) {
            poc += (int32_t)bits_ue(b) + 1;
            rps->delta_s1[i] = poc;
            rps->used_s1[i] = bits_u1(b);
        }
    }
    (void)num_in_sps;
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Parameter sets

static void skip_profile_tier_level(Bits *b, HevcSps *sps, int max_sub_layers_minus1)
{
    bits_u(b, 2); // general_profile_space
    bits_u1(b);   // general_tier_flag
    sps->profile_idc = (uint8_t)bits_u(b, 5);
    bits_skip(b, 32 + 4 + 43 + 1); // compatibility flags, constraint flags
    bits_u(b, 8);                  // general_level_idc
    bool profile_present[8] = { 0 }, level_present[8] = { 0 };
    for (int i = 0; i < max_sub_layers_minus1; i++) {
        profile_present[i] = bits_u1(b);
        level_present[i] = bits_u1(b);
    }
    if (max_sub_layers_minus1 > 0)
        for (int i = max_sub_layers_minus1; i < 8; i++)
            bits_u(b, 2);
    for (int i = 0; i < max_sub_layers_minus1; i++) {
        if (profile_present[i])
            bits_skip(b, 88);
        if (level_present[i])
            bits_skip(b, 8);
    }
}

// hrd_parameters() (E.2.2), skipped.
static void skip_hrd(Bits *b, bool common, int max_sub_layers_minus1)
{
    bool nal = false, vcl = false, sub_pic = false;
    if (common) {
        nal = bits_u1(b);
        vcl = bits_u1(b);
        if (nal || vcl) {
            sub_pic = bits_u1(b);
            if (sub_pic)
                bits_skip(b, 8 + 5 + 1 + 5);
            bits_skip(b, 4 + 4); // bit_rate_scale, cpb_size_scale
            if (sub_pic)
                bits_skip(b, 4);
            bits_skip(b, 5 + 5 + 5);
        }
    }
    for (int i = 0; i <= max_sub_layers_minus1 && !b->overrun; i++) {
        bool fixed = bits_u1(b); // fixed_pic_rate_general_flag
        if (!fixed)
            fixed = bits_u1(b); // fixed_pic_rate_within_cvs_flag
        bool low_delay = false;
        if (fixed)
            bits_ue(b); // elemental_duration_in_tc_minus1
        else
            low_delay = bits_u1(b);
        uint32_t cpb_count = low_delay ? 1 : bits_ue(b) + 1;
        if (cpb_count > 32)
            return;
        for (int k = 0; k < (int)nal + (int)vcl; k++) // sub_layer_hrd_parameters()
            for (uint32_t j = 0; j < cpb_count; j++) {
                bits_ue(b);
                bits_ue(b);
                if (sub_pic) {
                    bits_ue(b);
                    bits_ue(b);
                }
                bits_u1(b); // cbr_flag
            }
    }
}

static void parse_vui(Bits *b, HevcSps *sps, int max_sub_layers_minus1)
{
    static const uint16_t sar[17][2] = {
        { 0, 0 },   { 1, 1 },   { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 },  { 20, 11 }, { 32, 11 },
        { 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 },  { 3, 2 },    { 2, 1 },
    };
    if (bits_u1(b)) { // aspect_ratio_info_present_flag
        uint32_t idc = bits_u(b, 8);
        if (idc == 255) {
            sps->sar_num = (uint16_t)bits_u(b, 16);
            sps->sar_den = (uint16_t)bits_u(b, 16);
        } else if (idc < 17) {
            sps->sar_num = sar[idc][0];
            sps->sar_den = sar[idc][1];
        }
    }
    if (bits_u1(b)) // overscan_info_present_flag
        bits_u1(b);
    if (bits_u1(b)) { // video_signal_type_present_flag
        bits_u(b, 3); // video_format
        sps->full_range = bits_u1(b);
        if (bits_u1(b)) { // colour_description_present_flag
            sps->colour_primaries = (uint8_t)bits_u(b, 8);
            sps->transfer = (uint8_t)bits_u(b, 8);
            sps->matrix_coeffs = (uint8_t)bits_u(b, 8);
        }
    }
    // The rest isn't needed for decoding, but the SPS extensions follow it.
    if (bits_u1(b)) { // chroma_loc_info_present_flag
        bits_ue(b);
        bits_ue(b);
    }
    bits_u(b, 3); // neutral_chroma_indication_flag, field_seq_flag, frame_field_info_present_flag
    if (bits_u1(b)) { // default_display_window_flag
        for (int i = 0; i < 4; i++)
            bits_ue(b);
    }
    if (bits_u1(b)) { // vui_timing_info_present_flag
        bits_skip(b, 64);   // num_units_in_tick, time_scale
        if (bits_u1(b))     // vui_poc_proportional_to_timing_flag
            bits_ue(b);
        if (bits_u1(b))     // vui_hrd_parameters_present_flag
            skip_hrd(b, true, max_sub_layers_minus1);
    }
    if (bits_u1(b)) { // bitstream_restriction_flag
        bits_u(b, 3);
        for (int i = 0; i < 5; i++)
            bits_ue(b);
    }
}

bool hevc_parse_sps(HevcParams *ps, const uint8_t *rbsp, size_t size)
{
    Bits b;
    bits_init(&b, rbsp, size);
    bits_skip(&b, 16); // NAL header
    HevcSps sps;
    memset(&sps, 0, sizeof(sps));
    sps.colour_primaries = sps.transfer = sps.matrix_coeffs = 2;

    bits_u(&b, 4); // sps_video_parameter_set_id
    uint32_t max_sub_layers_minus1 = bits_u(&b, 3);
    bits_u1(&b); // sps_temporal_id_nesting_flag
    if (max_sub_layers_minus1 > 6)
        return false;
    sps.max_sub_layers = (uint8_t)(max_sub_layers_minus1 + 1);
    skip_profile_tier_level(&b, &sps, (int)max_sub_layers_minus1);

    uint32_t id = bits_ue(&b);
    if (id >= HEVC_MAX_SPS)
        return false;
    sps.chroma_format_idc = (uint8_t)bits_ue(&b);
    if (sps.chroma_format_idc > 3)
        return false;
    if (sps.chroma_format_idc == 3)
        sps.separate_colour_plane = bits_u1(&b);
    sps.width = bits_ue(&b);
    sps.height = bits_ue(&b);
    if (!sps.width || !sps.height || sps.width > 16384 || sps.height > 16384)
        return false;
    if (bits_u1(&b)) { // conformance_window_flag
        uint32_t sub_w = (sps.chroma_format_idc == 1 || sps.chroma_format_idc == 2) ? 2 : 1;
        uint32_t sub_h = sps.chroma_format_idc == 1 ? 2 : 1;
        sps.crop_left = bits_ue(&b) * sub_w;
        sps.crop_right = bits_ue(&b) * sub_w;
        sps.crop_top = bits_ue(&b) * sub_h;
        sps.crop_bottom = bits_ue(&b) * sub_h;
        if (sps.crop_left + sps.crop_right >= sps.width || sps.crop_top + sps.crop_bottom >= sps.height)
            sps.crop_left = sps.crop_right = sps.crop_top = sps.crop_bottom = 0;
    }
    sps.bit_depth_luma = (uint8_t)(bits_ue(&b) + 8);
    sps.bit_depth_chroma = (uint8_t)(bits_ue(&b) + 8);
    uint32_t log2_poc = bits_ue(&b) + 4;
    if (sps.bit_depth_luma > 16 || sps.bit_depth_chroma > 16 || log2_poc > 16)
        return false;
    sps.log2_max_poc_lsb = (uint8_t)log2_poc;

    bool ordering_all = bits_u1(&b);
    for (uint32_t i = ordering_all ? 0 : max_sub_layers_minus1; i <= max_sub_layers_minus1; i++) {
        uint32_t buffering = bits_ue(&b) + 1, reorder = bits_ue(&b);
        bits_ue(&b); // max_latency_increase_plus1
        if (buffering > HEVC_MAX_DPB || reorder > buffering)
            return false;
        sps.max_dec_pic_buffering[i] = (uint8_t)buffering;
        sps.max_num_reorder[i] = (uint8_t)reorder;
    }
    if (!ordering_all) {
        for (uint32_t i = 0; i < max_sub_layers_minus1; i++) {
            sps.max_dec_pic_buffering[i] = sps.max_dec_pic_buffering[max_sub_layers_minus1];
            sps.max_num_reorder[i] = sps.max_num_reorder[max_sub_layers_minus1];
        }
    }

    sps.log2_min_cb = (uint8_t)(bits_ue(&b) + 3);
    sps.log2_diff_max_min_cb = (uint8_t)bits_ue(&b);
    sps.log2_min_tb = (uint8_t)(bits_ue(&b) + 2);
    sps.log2_diff_max_min_tb = (uint8_t)bits_ue(&b);
    sps.max_th_depth_inter = (uint8_t)bits_ue(&b);
    sps.max_th_depth_intra = (uint8_t)bits_ue(&b);
    sps.ctb_log2 = (uint32_t)sps.log2_min_cb + sps.log2_diff_max_min_cb;
    if (sps.ctb_log2 < 4 || sps.ctb_log2 > 6 || sps.log2_min_tb + sps.log2_diff_max_min_tb > 5
        || (sps.width & ((1u << sps.log2_min_cb) - 1)) || (sps.height & ((1u << sps.log2_min_cb) - 1)))
        return false;

    sps.scaling_list_enabled = bits_u1(&b);
    if (sps.scaling_list_enabled) {
        if (bits_u1(&b)) { // sps_scaling_list_data_present_flag
            if (!parse_scaling_list(&b, &sps.scaling))
                return false;
        } else {
            scaling_list_default(&sps.scaling);
        }
    }
    sps.amp = bits_u1(&b);
    sps.sao = bits_u1(&b);
    sps.pcm = bits_u1(&b);
    if (sps.pcm) {
        sps.pcm_bit_depth_luma = (uint8_t)(bits_u(&b, 4) + 1);
        sps.pcm_bit_depth_chroma = (uint8_t)(bits_u(&b, 4) + 1);
        sps.log2_min_pcm_cb = (uint8_t)(bits_ue(&b) + 3);
        sps.log2_diff_max_min_pcm_cb = (uint8_t)bits_ue(&b);
        sps.pcm_loop_filter_disabled = bits_u1(&b);
    }

    uint32_t num_st_rps = bits_ue(&b);
    if (num_st_rps > HEVC_MAX_ST_RPS)
        return false;
    sps.num_st_rps = (uint8_t)num_st_rps;
    for (uint32_t i = 0; i < num_st_rps; i++)
        if (!parse_st_rps(&b, &sps.st_rps[i], (int)i, (int)num_st_rps, sps.st_rps, false))
            return false;

    sps.long_term_refs_present = bits_u1(&b);
    if (sps.long_term_refs_present) {
        uint32_t n = bits_ue(&b);
        if (n > HEVC_MAX_LT)
            return false;
        sps.num_lt_sps = (uint8_t)n;
        for (uint32_t i = 0; i < n; i++) {
            sps.lt_poc_lsb_sps[i] = (uint16_t)bits_u(&b, sps.log2_max_poc_lsb);
            sps.lt_used_sps[i] = bits_u1(&b);
        }
    }
    sps.temporal_mvp = bits_u1(&b);
    sps.strong_intra_smoothing = bits_u1(&b);
    if (b.overrun)
        return false;
    if (bits_u1(&b)) // vui_parameters_present_flag
        parse_vui(&b, &sps, (int)max_sub_layers_minus1);
    // Extensions (7.3.2.2.1): range, multilayer, 3D, SCC and 4 more flags.
    // Only the range extension changes how a single layer decodes; the
    // others' syntax comes later and is ignored. Its flags are only taken
    // in the range extensions' profiles (4 and up), and not after a VUI that
    // ran past the end: some encoders wrote VUIs we would misread, and
    // version 1 profiles have no extension.
    if (!b.overrun && sps.profile_idc >= 4 && bits_u1(&b) && bits_u1(&b)) { // sps_extension_present_flag, sps_range_extension_flag
        bits_u(&b, 7);
        sps.range_extension = true;
        sps.transform_skip_rotation = bits_u1(&b);
        sps.transform_skip_context = bits_u1(&b);
        sps.implicit_rdpcm = bits_u1(&b);
        sps.explicit_rdpcm = bits_u1(&b);
        sps.extended_precision = bits_u1(&b);
        sps.intra_smoothing_disabled = bits_u1(&b);
        sps.high_precision_offsets = bits_u1(&b);
        sps.persistent_rice = bits_u1(&b);
        sps.cabac_bypass_alignment = bits_u1(&b);
        if (b.overrun) {
            sps.range_extension = sps.transform_skip_rotation = sps.transform_skip_context = false;
            sps.implicit_rdpcm = sps.explicit_rdpcm = sps.extended_precision = sps.intra_smoothing_disabled = false;
            sps.high_precision_offsets = sps.persistent_rice = sps.cabac_bypass_alignment = false;
        }
    }
    sps.chroma_array_type = sps.separate_colour_plane ? 0 : sps.chroma_format_idc;

    sps.width_in_ctbs = (sps.width + (1u << sps.ctb_log2) - 1) >> sps.ctb_log2;
    sps.height_in_ctbs = (sps.height + (1u << sps.ctb_log2) - 1) >> sps.ctb_log2;
    sps.min_cb_width = sps.width >> sps.log2_min_cb;
    sps.min_cb_height = sps.height >> sps.log2_min_cb;
    sps.valid = true;
    ps->sps[id] = sps;
    return true;
}

bool hevc_parse_pps(HevcParams *ps, const uint8_t *rbsp, size_t size)
{
    Bits b;
    bits_init(&b, rbsp, size);
    bits_skip(&b, 16);
    HevcPps pps;
    memset(&pps, 0, sizeof(pps));

    uint32_t id = bits_ue(&b), sps_id = bits_ue(&b);
    if (id >= HEVC_MAX_PPS || sps_id >= HEVC_MAX_SPS)
        return false;
    pps.sps_id = (uint8_t)sps_id;
    pps.dependent_slice_segments = bits_u1(&b);
    pps.output_flag_present = bits_u1(&b);
    pps.num_extra_slice_header_bits = (uint8_t)bits_u(&b, 3);
    pps.sign_data_hiding = bits_u1(&b);
    pps.cabac_init_present = bits_u1(&b);
    uint32_t l0 = bits_ue(&b) + 1, l1 = bits_ue(&b) + 1;
    int32_t qp = bits_se(&b);
    if (l0 > 15 || l1 > 15 || qp < -(26 + 6 * 8) || qp > 25)
        return false;
    pps.num_ref_idx_l0_default = (uint8_t)l0;
    pps.num_ref_idx_l1_default = (uint8_t)l1;
    pps.init_qp_minus26 = (int8_t)qp;
    pps.constrained_intra_pred = bits_u1(&b);
    pps.transform_skip = bits_u1(&b);
    pps.cu_qp_delta_enabled = bits_u1(&b);
    if (pps.cu_qp_delta_enabled)
        pps.diff_cu_qp_delta_depth = (uint8_t)bits_ue(&b);
    int32_t cb = bits_se(&b), cr = bits_se(&b);
    if (cb < -12 || cb > 12 || cr < -12 || cr > 12)
        return false;
    pps.cb_qp_offset = (int8_t)cb;
    pps.cr_qp_offset = (int8_t)cr;
    pps.slice_chroma_qp_offsets_present = bits_u1(&b);
    pps.weighted_pred = bits_u1(&b);
    pps.weighted_bipred = bits_u1(&b);
    pps.transquant_bypass = bits_u1(&b);
    pps.tiles_enabled = bits_u1(&b);
    pps.entropy_coding_sync = bits_u1(&b);
    pps.num_tile_columns = pps.num_tile_rows = 1;
    pps.uniform_spacing = true;
    if (pps.tiles_enabled) {
        uint32_t cols = bits_ue(&b) + 1, rows = bits_ue(&b) + 1;
        if (cols > 20 || rows > 22)
            return false;
        pps.num_tile_columns = (uint8_t)cols;
        pps.num_tile_rows = (uint8_t)rows;
        pps.uniform_spacing = bits_u1(&b);
        if (!pps.uniform_spacing) {
            for (uint32_t i = 0; i + 1 < cols; i++)
                pps.column_width[i] = (uint16_t)(bits_ue(&b) + 1);
            for (uint32_t i = 0; i + 1 < rows; i++)
                pps.row_height[i] = (uint16_t)(bits_ue(&b) + 1);
        }
        pps.loop_filter_across_tiles = bits_u1(&b);
    }
    pps.loop_filter_across_slices = bits_u1(&b);
    if (bits_u1(&b)) { // deblocking_filter_control_present_flag
        pps.deblocking_override_enabled = bits_u1(&b);
        pps.deblocking_disabled = bits_u1(&b);
        if (!pps.deblocking_disabled) {
            pps.beta_offset_div2 = (int8_t)bits_se(&b);
            pps.tc_offset_div2 = (int8_t)bits_se(&b);
        }
    }
    pps.scaling_list_present = bits_u1(&b);
    if (pps.scaling_list_present && !parse_scaling_list(&b, &pps.scaling))
        return false;
    pps.lists_modification_present = bits_u1(&b);
    pps.log2_parallel_merge_level = (uint8_t)(bits_ue(&b) + 2);
    pps.slice_header_extension_present = bits_u1(&b);
    if (b.overrun)
        return false;
    pps.log2_max_transform_skip_size = 2;
    if (bits_u1(&b) && bits_u1(&b)) { // pps_extension_present_flag, pps_range_extension_flag (7.3.2.3.2)
        bits_u(&b, 7); // the multilayer, 3D, SCC and 4 more flags
        pps.range_extension = true;
        if (pps.transform_skip) { // (RT_MIN evaluates its arguments twice: read first)
            uint32_t v = bits_ue(&b) + 2;
            pps.log2_max_transform_skip_size = (uint8_t)RT_MIN(v, 5u);
        }
        pps.cross_component_prediction = bits_u1(&b);
        pps.chroma_qp_offset_list = bits_u1(&b);
        if (pps.chroma_qp_offset_list) {
            uint32_t depth = bits_ue(&b);
            pps.diff_cu_chroma_qp_offset_depth = (uint8_t)RT_MIN(depth, 3u);
            uint32_t len = bits_ue(&b) + 1;
            if (len > 6)
                return false;
            pps.chroma_qp_offset_list_len = (uint8_t)len;
            for (uint32_t i = 0; i < len; i++) {
                int32_t cbo = bits_se(&b), cro = bits_se(&b);
                pps.cb_qp_offset_list[i] = (int8_t)RT_CLAMP(cbo, -12, 12);
                pps.cr_qp_offset_list[i] = (int8_t)RT_CLAMP(cro, -12, 12);
            }
        }
        uint32_t sao_luma = bits_ue(&b), sao_chroma = bits_ue(&b);
        pps.log2_sao_offset_scale_luma = (uint8_t)RT_MIN(sao_luma, 6u);
        pps.log2_sao_offset_scale_chroma = (uint8_t)RT_MIN(sao_chroma, 6u);
        if (b.overrun)
            return false;
    }
    pps.valid = true;
    ps->pps[id] = pps;
    return true;
}

// ---------------------------------------------------------------------------
// Slice segment header, 7.3.6.1

static void parse_pred_weights(Bits *b, const HevcSps *sps, HevcSliceHeader *sh)
{
    HevcPredWeights *pw = &sh->pw;
    bool chroma = sps->chroma_array_type != 0;
    // (7-56): wpOffsetHalfRangeC; offsets are in 8-bit units unless high_precision_offsets_enabled_flag
    int32_t half = 1 << (sps->high_precision_offsets ? sps->bit_depth_chroma - 1 : 7);
    uint32_t luma_denom = bits_ue(b);
    int32_t chroma_denom = (int32_t)luma_denom + (chroma ? bits_se(b) : 0);
    pw->luma_log2_denom = (uint8_t)RT_MIN(luma_denom, 7u);
    pw->chroma_log2_denom = (uint8_t)RT_CLAMP(chroma_denom, 0, 7);
    for (int l = 0; l < (sh->slice_type == HEVC_SLICE_B ? 2 : 1); l++) {
        bool luma_flag[16] = { 0 }, chroma_flag[16] = { 0 };
        int n = sh->num_ref_idx[l];
        for (int i = 0; i < n; i++)
            luma_flag[i] = bits_u1(b);
        if (chroma)
            for (int i = 0; i < n; i++)
                chroma_flag[i] = bits_u1(b);
        for (int i = 0; i < n; i++) {
            pw->luma_weight[l][i] = (int16_t)(1 << pw->luma_log2_denom);
            pw->luma_offset[l][i] = 0;
            if (luma_flag[i]) {
                pw->luma_weight[l][i] = (int16_t)(pw->luma_weight[l][i] + bits_se(b));
                pw->luma_offset[l][i] = (int16_t)bits_se(b);
            }
            for (int j = 0; j < 2; j++) {
                int32_t w = 1 << pw->chroma_log2_denom, o = 0;
                if (chroma_flag[i]) {
                    w += bits_se(b);
                    int32_t delta = bits_se(b);
                    // (7-56): the coded offset is relative to a weight-dependent prediction.
                    o = RT_CLAMP(half - ((half * w) >> pw->chroma_log2_denom) + delta, -half, half - 1);
                }
                pw->chroma_weight[l][i][j] = (int16_t)w;
                pw->chroma_offset[l][i][j] = (int16_t)o;
            }
        }
    }
}

bool hevc_parse_slice_header(const HevcParams *ps, const uint8_t *rbsp, size_t size, const HevcSliceHeader *prev,
                             HevcSliceHeader *sh)
{
    Bits b;
    bits_init(&b, rbsp, size);
    memset(sh, 0, sizeof(*sh));
    bits_u1(&b); // forbidden_zero_bit
    sh->nal_type = (uint8_t)bits_u(&b, 6);
    bits_u(&b, 6); // nuh_layer_id
    sh->temporal_id = (uint8_t)(bits_u(&b, 3) - 1);

    bool first = bits_u1(&b);
    bool no_output_of_prior_pics = hevc_is_irap(sh->nal_type) && bits_u1(&b);
    uint32_t pps_id = bits_ue(&b);
    if (pps_id >= HEVC_MAX_PPS || !ps->pps[pps_id].valid)
        return false;
    const HevcPps *pps = &ps->pps[pps_id];
    const HevcSps *sps = &ps->sps[pps->sps_id];
    if (!sps->valid)
        return false;

    bool dependent = false;
    uint32_t address = 0;
    if (!first) {
        if (pps->dependent_slice_segments)
            dependent = bits_u1(&b);
        address = bits_u(&b, (int)ceil_log2(sps->width_in_ctbs * sps->height_in_ctbs));
        if (address >= sps->width_in_ctbs * sps->height_in_ctbs)
            return false;
    }
    if (dependent) { // everything else comes from the independent segment
        if (!prev)
            return false;
        uint8_t nal_type = sh->nal_type, temporal_id = sh->temporal_id;
        *sh = *prev;
        sh->nal_type = nal_type;
        sh->temporal_id = temporal_id;
    }
    sh->first_slice_in_pic = first;
    sh->no_output_of_prior_pics = no_output_of_prior_pics;
    sh->pps_id = (uint8_t)pps_id;
    sh->dependent = dependent;
    sh->segment_address = address;
    if (dependent)
        goto entry_points;

    sh->pic_output = true;
    bits_skip(&b, pps->num_extra_slice_header_bits);
    sh->slice_type = (uint8_t)bits_ue(&b);
    if (sh->slice_type > 2)
        return false;
    if (pps->output_flag_present)
        sh->pic_output = bits_u1(&b);
    if (sps->separate_colour_plane)
        bits_u(&b, 2);
    if (hevc_is_idr(sh->nal_type))
        goto after_rps;

    sh->poc_lsb = bits_u(&b, sps->log2_max_poc_lsb);
    sh->st_rps_from_sps = bits_u1(&b);
    if (!sh->st_rps_from_sps) {
        size_t start = b.pos;
        if (!parse_st_rps(&b, &sh->st_rps, sps->num_st_rps, sps->num_st_rps, sps->st_rps, true))
            return false;
        sh->st_rps_bits = (uint32_t)(b.pos - start);
    } else {
        if (!sps->num_st_rps)
            return false;
        uint32_t idx = sps->num_st_rps > 1 ? bits_u(&b, (int)ceil_log2(sps->num_st_rps)) : 0;
        if (idx >= sps->num_st_rps)
            return false;
        sh->st_rps = sps->st_rps[idx];
        sh->st_rps.ref_num_delta_pocs = 0;
    }

    if (sps->long_term_refs_present) {
        uint32_t num_sps = sps->num_lt_sps ? bits_ue(&b) : 0;
        uint32_t num_pics = bits_ue(&b);
        if (num_sps > sps->num_lt_sps || num_sps + num_pics > HEVC_MAX_LT)
            return false;
        sh->num_lt = (uint8_t)(num_sps + num_pics);
        for (uint32_t i = 0; i < num_sps + num_pics; i++) {
            if (i < num_sps) {
                uint32_t idx = sps->num_lt_sps > 1 ? bits_u(&b, (int)ceil_log2(sps->num_lt_sps)) : 0;
                sh->lt_poc_lsb[i] = sps->lt_poc_lsb_sps[idx];
                sh->lt_used[i] = sps->lt_used_sps[idx];
            } else {
                sh->lt_poc_lsb[i] = (uint16_t)bits_u(&b, sps->log2_max_poc_lsb);
                sh->lt_used[i] = bits_u1(&b);
            }
            sh->lt_msb_present[i] = bits_u1(&b);
            uint32_t cycle = sh->lt_msb_present[i] ? bits_ue(&b) : 0;
            // (7-52): cycles accumulate within each of the two groups.
            if (i != 0 && i != num_sps)
                cycle += sh->lt_msb_cycle[i - 1];
            sh->lt_msb_cycle[i] = cycle;
        }
    }
    if (sps->temporal_mvp)
        sh->temporal_mvp = bits_u1(&b);

after_rps:
    // NumPicTotalCurr (7-55)
    for (int i = 0; i < sh->st_rps.num_negative; i++)
        sh->num_pic_total_curr += sh->st_rps.used_s0[i];
    for (int i = 0; i < sh->st_rps.num_positive; i++)
        sh->num_pic_total_curr += sh->st_rps.used_s1[i];
    for (int i = 0; i < sh->num_lt; i++)
        sh->num_pic_total_curr += sh->lt_used[i];

    if (sps->sao) {
        sh->sao_luma = bits_u1(&b);
        if (sps->chroma_array_type)
            sh->sao_chroma = bits_u1(&b);
    }
    if (sh->slice_type != HEVC_SLICE_I) {
        bool is_b = sh->slice_type == HEVC_SLICE_B;
        sh->num_ref_idx[0] = pps->num_ref_idx_l0_default;
        sh->num_ref_idx[1] = is_b ? pps->num_ref_idx_l1_default : 0;
        if (bits_u1(&b)) { // num_ref_idx_active_override_flag
            sh->num_ref_idx[0] = (uint8_t)(bits_ue(&b) + 1);
            if (is_b)
                sh->num_ref_idx[1] = (uint8_t)(bits_ue(&b) + 1);
        }
        if (sh->num_ref_idx[0] > 15 || sh->num_ref_idx[1] > 15 || !sh->num_pic_total_curr)
            return false;
        if (pps->lists_modification_present && sh->num_pic_total_curr > 1) {
            int bits = (int)ceil_log2(sh->num_pic_total_curr);
            for (int l = 0; l < (is_b ? 2 : 1); l++) {
                sh->list_modification[l] = bits_u1(&b);
                for (int i = 0; sh->list_modification[l] && i < sh->num_ref_idx[l]; i++) {
                    uint32_t entry = bits_u(&b, bits); // not inside RT_MIN: it evaluates twice
                    sh->list_entry[l][i] = (uint8_t)RT_MIN(entry, sh->num_pic_total_curr - 1);
                }
            }
        }
        if (is_b)
            sh->mvd_l1_zero = bits_u1(&b);
        if (pps->cabac_init_present)
            sh->cabac_init = bits_u1(&b);
        if (sh->temporal_mvp) {
            sh->collocated_from_l0 = is_b ? bits_u1(&b) : true;
            int list = sh->collocated_from_l0 ? 0 : 1;
            if (sh->num_ref_idx[list] > 1)
                sh->collocated_ref_idx = (uint8_t)bits_ue(&b);
            if (sh->collocated_ref_idx >= sh->num_ref_idx[list])
                return false;
        }
        sh->weighted = sh->slice_type == HEVC_SLICE_P ? pps->weighted_pred : pps->weighted_bipred;
        if (sh->weighted)
            parse_pred_weights(&b, sps, sh);
        uint32_t five_minus = bits_ue(&b);
        if (five_minus > 4)
            return false;
        sh->max_num_merge_cand = (uint8_t)(5 - five_minus);
    }
    int32_t qp = 26 + pps->init_qp_minus26 + bits_se(&b);
    if (qp < -6 * (sps->bit_depth_luma - 8) || qp > 51)
        return false;
    sh->qp = (int8_t)qp;
    if (pps->slice_chroma_qp_offsets_present) {
        sh->cb_qp_offset = (int8_t)bits_se(&b);
        sh->cr_qp_offset = (int8_t)bits_se(&b);
    }
    if (pps->chroma_qp_offset_list)
        sh->cu_chroma_qp_offset_enabled = bits_u1(&b);
    sh->deblocking_disabled = pps->deblocking_disabled;
    sh->beta_offset_div2 = pps->beta_offset_div2;
    sh->tc_offset_div2 = pps->tc_offset_div2;
    if (pps->deblocking_override_enabled && bits_u1(&b)) { // deblocking_filter_override_flag
        sh->deblocking_disabled = bits_u1(&b);
        if (!sh->deblocking_disabled) {
            sh->beta_offset_div2 = (int8_t)bits_se(&b);
            sh->tc_offset_div2 = (int8_t)bits_se(&b);
        }
    }
    sh->loop_filter_across_slices = pps->loop_filter_across_slices;
    if (pps->loop_filter_across_slices && (sh->sao_luma || sh->sao_chroma || !sh->deblocking_disabled))
        sh->loop_filter_across_slices = bits_u1(&b);

entry_points:
    sh->num_entry_points = 0;
    if (pps->tiles_enabled || pps->entropy_coding_sync) {
        sh->num_entry_points = bits_ue(&b);
        if (sh->num_entry_points > sps->width_in_ctbs * sps->height_in_ctbs)
            return false;
        if (sh->num_entry_points) {
            uint32_t len = bits_ue(&b) + 1;
            if (len > 32)
                return false;
            bits_skip(&b, (size_t)len * sh->num_entry_points); // we find substreams from the CABAC position
        }
    }
    if (pps->slice_header_extension_present)
        bits_skip(&b, (size_t)bits_ue(&b) * 8);
    bits_u1(&b); // alignment_bit_equal_to_one, then zero bits to the byte boundary
    sh->data_offset = (uint32_t)((b.pos + 7) >> 3);
    return !b.overrun && sh->data_offset <= size;
}
