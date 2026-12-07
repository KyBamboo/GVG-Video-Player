// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc.h - H.265/HEVC bitstream parsing (ITU-T H.265, section 7).
//
// Parameter sets and the slice segment header fields needed to manage
// reference pictures. Clause numbers in comments refer to H.265 (v5+).
#pragma once
#include "rt.h"

#define HEVC_MAX_SPS 16
#define HEVC_MAX_PPS 64
#define HEVC_MAX_ST_RPS 64
#define HEVC_MAX_DPB 16
#define HEVC_MAX_LT 32

enum {
    HEVC_NAL_TRAIL_N = 0,
    HEVC_NAL_RASL_N = 8,
    HEVC_NAL_RASL_R = 9,
    HEVC_NAL_BLA_W_LP = 16,
    HEVC_NAL_IDR_W_RADL = 19,
    HEVC_NAL_IDR_N_LP = 20,
    HEVC_NAL_CRA = 21,
    HEVC_NAL_VPS = 32,
    HEVC_NAL_SPS = 33,
    HEVC_NAL_PPS = 34,
    HEVC_NAL_AUD = 35,
    HEVC_NAL_EOS = 36,
    HEVC_NAL_EOB = 37,
};

static inline bool hevc_is_slice(int t) { return t <= 9 || (t >= 16 && t <= 21); }
static inline bool hevc_is_irap(int t) { return t >= 16 && t <= 23; }
static inline bool hevc_is_idr(int t) { return t == HEVC_NAL_IDR_W_RADL || t == HEVC_NAL_IDR_N_LP; }
static inline bool hevc_is_bla(int t) { return t >= 16 && t <= 18; }
static inline bool hevc_is_rasl(int t) { return t == HEVC_NAL_RASL_N || t == HEVC_NAL_RASL_R; }
// Sub-layer non-reference picture (even types below 16) or RADL/RASL.
static inline bool hevc_is_slnr_or_leading(int t) { return (t < 16 && !(t & 1)) || (t >= 6 && t <= 9); }

// Short-term reference picture set, 7.4.8.
typedef struct HevcStRps {
    uint8_t num_negative, num_positive;
    int32_t delta_s0[HEVC_MAX_DPB], delta_s1[HEVC_MAX_DPB];
    bool used_s0[HEVC_MAX_DPB], used_s1[HEVC_MAX_DPB];
    uint8_t ref_num_delta_pocs; // NumDeltaPocs[RefRpsIdx] if predicted from another set, else 0
} HevcStRps;

// Scaling lists in coded (up-right diagonal) order, 7.3.4.
typedef struct HevcScalingList {
    uint8_t coef[4][6][64]; // [sizeId][matrixId]; sizeId 0 uses 16 entries
    uint8_t dc[4][6];       // DC for sizeId 2 and 3
} HevcScalingList;

typedef struct HevcSps {
    bool valid;
    uint8_t max_sub_layers;
    uint8_t profile_idc;
    uint8_t chroma_format_idc;
    bool separate_colour_plane;
    uint32_t width, height; // pic_width/height_in_luma_samples
    uint32_t crop_left, crop_right, crop_top, crop_bottom; // luma samples
    uint8_t bit_depth_luma, bit_depth_chroma;
    uint8_t log2_max_poc_lsb;
    uint8_t max_dec_pic_buffering[8], max_num_reorder[8];
    uint8_t log2_min_cb, log2_diff_max_min_cb, log2_min_tb, log2_diff_max_min_tb;
    uint8_t max_th_depth_inter, max_th_depth_intra;
    bool scaling_list_enabled;
    HevcScalingList scaling;
    bool amp, sao;
    bool pcm;
    uint8_t pcm_bit_depth_luma, pcm_bit_depth_chroma, log2_min_pcm_cb, log2_diff_max_min_pcm_cb;
    bool pcm_loop_filter_disabled;
    uint8_t num_st_rps;
    HevcStRps st_rps[HEVC_MAX_ST_RPS];
    bool long_term_refs_present;
    uint8_t num_lt_sps;
    uint16_t lt_poc_lsb_sps[HEVC_MAX_LT];
    bool lt_used_sps[HEVC_MAX_LT];
    bool temporal_mvp, strong_intra_smoothing;
    // Range extension (7.3.2.2.2): all false without one
    bool range_extension;
    bool transform_skip_rotation, transform_skip_context, implicit_rdpcm, explicit_rdpcm;
    bool extended_precision, intra_smoothing_disabled, high_precision_offsets, persistent_rice;
    bool cabac_bypass_alignment;
    // VUI
    uint16_t sar_num, sar_den; // 0 if unknown
    bool full_range;
    uint8_t colour_primaries, transfer, matrix_coeffs; // 2 = unspecified
    // Derived
    uint8_t chroma_array_type; // ChromaArrayType: 0 with separate colour planes
    uint32_t ctb_log2, width_in_ctbs, height_in_ctbs;
    uint32_t min_cb_width, min_cb_height;
} HevcSps;

typedef struct HevcPps {
    bool valid;
    uint8_t sps_id;
    bool dependent_slice_segments, output_flag_present;
    uint8_t num_extra_slice_header_bits;
    bool sign_data_hiding, cabac_init_present;
    uint8_t num_ref_idx_l0_default, num_ref_idx_l1_default;
    int8_t init_qp_minus26;
    bool constrained_intra_pred, transform_skip, cu_qp_delta_enabled;
    uint8_t diff_cu_qp_delta_depth;
    int8_t cb_qp_offset, cr_qp_offset;
    bool slice_chroma_qp_offsets_present, weighted_pred, weighted_bipred, transquant_bypass;
    bool tiles_enabled, entropy_coding_sync;
    uint8_t num_tile_columns, num_tile_rows;
    bool uniform_spacing;
    uint16_t column_width[20], row_height[22]; // explicit sizes in CTBs (all but the last)
    bool loop_filter_across_tiles, loop_filter_across_slices;
    bool deblocking_override_enabled, deblocking_disabled;
    int8_t beta_offset_div2, tc_offset_div2;
    bool scaling_list_present;
    HevcScalingList scaling;
    bool lists_modification_present;
    uint8_t log2_parallel_merge_level;
    bool slice_header_extension_present;
    // Range extension (7.3.2.3.2)
    bool range_extension;
    uint8_t log2_max_transform_skip_size; // Log2MaxTransformSkipSize (2 without the extension)
    bool cross_component_prediction, chroma_qp_offset_list;
    uint8_t diff_cu_chroma_qp_offset_depth, chroma_qp_offset_list_len; // len: 1-6 entries
    int8_t cb_qp_offset_list[6], cr_qp_offset_list[6];
    uint8_t log2_sao_offset_scale_luma, log2_sao_offset_scale_chroma;
} HevcPps;

enum { HEVC_SLICE_B = 0, HEVC_SLICE_P = 1, HEVC_SLICE_I = 2 };

// Explicit weighted prediction, 7.3.6.3 (derived weights and offsets).
typedef struct HevcPredWeights {
    uint8_t luma_log2_denom, chroma_log2_denom;
    int16_t luma_weight[2][16], luma_offset[2][16];
    int16_t chroma_weight[2][16][2], chroma_offset[2][16][2];
} HevcPredWeights;

// Slice segment header, 7.3.6.1. A dependent slice segment only codes the
// fields up to segment_address plus the entry points; the decoder copies
// the rest from the preceding independent segment.
typedef struct HevcSliceHeader {
    uint8_t nal_type, temporal_id;
    bool first_slice_in_pic;
    bool no_output_of_prior_pics;
    bool dependent;
    uint8_t pps_id;
    uint32_t segment_address;
    uint8_t slice_type;
    bool pic_output;
    uint32_t poc_lsb;
    bool st_rps_from_sps;
    HevcStRps st_rps; // the active set (copied from the SPS or coded here)
    uint32_t st_rps_bits; // size of st_ref_pic_set() coded in this header
    uint8_t num_lt;
    uint16_t lt_poc_lsb[HEVC_MAX_LT];
    bool lt_used[HEVC_MAX_LT];
    bool lt_msb_present[HEVC_MAX_LT];
    uint32_t lt_msb_cycle[HEVC_MAX_LT]; // DeltaPocMsbCycleLt
    bool temporal_mvp;
    bool sao_luma, sao_chroma;
    uint8_t num_ref_idx[2]; // active entries per list
    bool list_modification[2];
    uint8_t list_entry[2][16];
    bool mvd_l1_zero;
    bool cabac_init;
    bool collocated_from_l0;
    uint8_t collocated_ref_idx;
    bool weighted; // explicit weighted prediction for this slice
    HevcPredWeights pw;
    uint8_t max_num_merge_cand;
    int8_t qp; // SliceQpY
    int8_t cb_qp_offset, cr_qp_offset;
    bool cu_chroma_qp_offset_enabled;
    bool deblocking_disabled;
    int8_t beta_offset_div2, tc_offset_div2;
    bool loop_filter_across_slices;
    uint32_t num_entry_points;
    uint32_t num_pic_total_curr;
    uint32_t data_offset; // first byte of slice_segment_data() in the RBSP
} HevcSliceHeader;

typedef struct HevcParams {
    HevcSps sps[HEVC_MAX_SPS];
    HevcPps pps[HEVC_MAX_PPS];
} HevcParams;

// Each takes the NAL unit's RBSP (emulation prevention removed), header included.
bool hevc_parse_sps(HevcParams *ps, const uint8_t *rbsp, size_t size);
bool hevc_parse_pps(HevcParams *ps, const uint8_t *rbsp, size_t size);
// Parses the complete slice segment header. For a dependent segment pass the
// preceding independent segment's header as `prev` (it may be NULL otherwise).
bool hevc_parse_slice_header(const HevcParams *ps, const uint8_t *rbsp, size_t size, const HevcSliceHeader *prev,
                             HevcSliceHeader *sh);

// Default scaling list for (sizeId, matrixId) in coded order, Table 7-5/7-6.
const uint8_t *hevc_default_scaling_list(int size_id, int matrix_id);
