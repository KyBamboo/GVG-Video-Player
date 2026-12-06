// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264.h - H.264/AVC bitstream parsing: NAL units, parameter sets and slice
// headers (ITU-T H.264 clause 7). Parsing only; the decoding process is in
// media_h264.c (reference pictures, output) and h264_sw*.c (pixels).
#pragma once
#include "rt.h"

#define H264_MAX_SPS 32
#define H264_MAX_PPS 256
#define H264_MAX_DPB 16
#define H264_MAX_REFS 32 // per list (fields can use 32)
#define H264_MAX_MMCO 66

enum {
    H264_NAL_SLICE = 1,
    H264_NAL_DPA = 2, // data partitioning (Extended profile): partition A, the slice header and all but the residual
    H264_NAL_DPB = 3, // partition B: intra macroblocks' residual data
    H264_NAL_DPC = 4, // partition C: inter macroblocks' residual data
    H264_NAL_IDR = 5,
    H264_NAL_SEI = 6,
    H264_NAL_SPS = 7,
    H264_NAL_PPS = 8,
    H264_NAL_AUD = 9,
    H264_NAL_END_SEQ = 10,
    H264_NAL_END_STREAM = 11,
};

enum { H264_SLICE_P = 0, H264_SLICE_B = 1, H264_SLICE_I = 2, H264_SLICE_SP = 3, H264_SLICE_SI = 4 };

typedef struct H264Sps {
    bool valid;
    uint8_t profile_idc, constraint_flags, level_idc;
    uint8_t chroma_format_idc; // 0 monochrome, 1 4:2:0, 2 4:2:2, 3 4:4:4
    bool separate_colour_plane;
    uint8_t bit_depth_luma, bit_depth_chroma;
    bool transform_bypass; // qpprime_y_zero_transform_bypass_flag
    bool scaling_matrix_present;
    bool scaling_list_present[12];
    uint8_t scaling4x4[6][16]; // resolved with fall-back rule A, zig-zag order
    uint8_t scaling8x8[6][64];

    uint8_t log2_max_frame_num;
    uint8_t poc_type;
    uint8_t log2_max_poc_lsb;
    bool delta_pic_order_always_zero;
    int32_t offset_for_non_ref_pic, offset_for_top_to_bottom_field;
    uint8_t num_ref_frames_in_poc_cycle;
    int32_t offset_for_ref_frame[256];
    uint8_t max_num_ref_frames;
    bool gaps_in_frame_num_allowed;
    uint32_t width_mbs, height_map_units, height_mbs; // FrameHeightInMbs
    bool frame_mbs_only, mbaff, direct_8x8_inference;
    uint32_t width, height; // luma samples, whole macroblocks
    uint32_t crop_left, crop_right, crop_top, crop_bottom; // luma samples

    // VUI
    uint32_t sar_num, sar_den;
    bool full_range;
    uint8_t colour_primaries, transfer, matrix_coeffs; // 2 = unspecified
    uint32_t num_units_in_tick, time_scale;
    bool bitstream_restriction;
    uint32_t max_num_reorder_frames, max_dec_frame_buffering; // from the level if absent
} H264Sps;

typedef struct H264Pps {
    bool valid;
    uint8_t sps_id;
    bool cabac; // entropy_coding_mode_flag
    bool bottom_field_pic_order_in_frame_present;
    // Slice groups (FMO, 7.4.2.2): their map's parameters; see h264_slice_group_map()
    uint8_t num_slice_groups;
    uint8_t slice_group_map_type;
    bool slice_group_change_dir;
    uint32_t slice_group_change_rate;
    uint32_t run_length[8];                 // type 0: run_length_minus1 + 1
    uint32_t top_left[8], bottom_right[8];  // type 2
    uint32_t slice_group_units;             // type 6: pic_size_in_map_units_minus1 + 1 ids,
    uint8_t *slice_group_id;                // owned by the H264Params holding the PPS (h264_pps_copy, h264_params_free)
    uint8_t num_ref_idx_default[2];
    bool weighted_pred;
    uint8_t weighted_bipred_idc;
    int8_t pic_init_qp, pic_init_qs; // 26 + pic_init_qp_minus26
    int8_t chroma_qp_index_offset, second_chroma_qp_index_offset;
    bool deblocking_filter_control_present, constrained_intra_pred, redundant_pic_cnt_present;
    bool transform_8x8_mode;
    bool scaling_matrix_present;
    bool scaling_list_present[12];
    uint8_t scaling4x4[6][16]; // as coded; see h264_scaling_lists()
    uint8_t scaling8x8[6][64];
} H264Pps;

typedef struct H264Params {
    H264Sps sps[H264_MAX_SPS];
    H264Pps pps[H264_MAX_PPS];
} H264Params;

// ref_pic_list_modification() entry
typedef struct H264RefMod {
    uint8_t idc;    // modification_of_pic_nums_idc: 0/1 short-term, 2 long-term
    uint32_t value; // abs_diff_pic_num_minus1 or long_term_pic_num
} H264RefMod;

// dec_ref_pic_marking() operation
typedef struct H264Mmco {
    uint8_t op;
    uint32_t difference_of_pic_nums_minus1, long_term_pic_num, long_term_frame_idx, max_long_term_frame_idx_plus1;
} H264Mmco;

typedef struct H264SliceHeader {
    uint8_t nal_type, nal_ref_idc;
    uint32_t first_mb;
    uint8_t slice_type; // H264_SLICE_*
    uint8_t pps_id;
    uint8_t colour_plane_id;
    uint32_t frame_num;
    bool field_pic, bottom_field;
    uint32_t idr_pic_id;
    uint32_t poc_lsb;
    int32_t delta_poc_bottom;
    int32_t delta_poc[2];
    uint32_t redundant_pic_cnt;
    bool direct_spatial_mv_pred;
    uint8_t num_ref_idx[2]; // active entries per list
    bool ref_mod_present[2];
    uint8_t ref_mod_count[2];
    H264RefMod ref_mod[2][H264_MAX_REFS + 1];

    // pred_weight_table()
    bool has_weights;
    uint8_t luma_log2_wd, chroma_log2_wd;
    int16_t luma_weight[2][H264_MAX_REFS], luma_offset[2][H264_MAX_REFS];
    int16_t chroma_weight[2][H264_MAX_REFS][2], chroma_offset[2][H264_MAX_REFS][2];
    bool luma_weight_flag[2][H264_MAX_REFS], chroma_weight_flag[2][H264_MAX_REFS];

    // dec_ref_pic_marking()
    bool no_output_of_prior_pics, long_term_reference;
    bool adaptive_marking;
    uint8_t mmco_count;
    H264Mmco mmco[H264_MAX_MMCO];

    uint8_t cabac_init_idc;
    int8_t qp; // SliceQPY
    bool sp_for_switch;
    int8_t qs;
    uint8_t disable_deblocking_filter_idc;
    int8_t alpha_offset_div2, beta_offset_div2;
    uint32_t slice_group_change_cycle;
    uint32_t slice_id;        // partition A: what its partitions B and C name it by
    uint32_t data_bit_offset; // slice_data() starts at this bit of the RBSP
} H264SliceHeader;

// The header of a slice data partition B or C (7.3.2.9.2), read with its partition A's SPS and PPS
typedef struct H264PartHeader {
    uint32_t slice_id, redundant_pic_cnt;
    uint8_t colour_plane_id;
    uint32_t data_bit_offset; // its slice_data() starts at this bit of the RBSP
} H264PartHeader;

static inline bool h264_slice_is_intra(int t)
{
    return t == H264_SLICE_I || t == H264_SLICE_SI;
}

// The depth decoded chroma is kept at: monochrome pictures have none, and are given chroma of mid-gray at the luma's
// depth (as the JM reference decoder writes them)
static inline int h264_chroma_depth(const H264Sps *s)
{
    return s->chroma_format_idc ? s->bit_depth_chroma : s->bit_depth_luma;
}

// Parameter sets, from an RBSP (emulation prevention removed, NAL header
// byte included). Returns false if the set is malformed or unsupported.
bool h264_parse_sps(H264Params *ps, const uint8_t *rbsp, size_t size);
bool h264_parse_pps(H264Params *ps, const uint8_t *rbsp, size_t size);
// A PPS into another H264Params (its slice group ids copied); false if out of memory
bool h264_pps_copy(H264Pps *dst, const H264Pps *src);
// What a set of parameter sets owns besides itself (before freeing it)
void h264_params_free(H264Params *ps);

// Slice header from an RBSP (NAL header byte included): a slice's, or partition A's (and its slice_id).
bool h264_parse_slice_header(const H264Params *ps, const uint8_t *rbsp, size_t size, H264SliceHeader *sh);
// A partition B or C's header from its RBSP (NAL header byte included, as few bytes as hold the header)
bool h264_parse_part_header(const H264Sps *sps, const H264Pps *pps, const uint8_t *rbsp, size_t size,
                            H264PartHeader *ph);

// What tells a slice's picture from the one before (7.4.1.2.4): the slice header's first fields, which the first
// 64 bytes of the RBSP hold
typedef struct H264PicId {
    uint8_t nal_type, nal_ref_idc, pps_id, poc_type;
    uint8_t colour_plane_id; // (separate colour planes: each plane's slices start at macroblock 0 again)
    uint32_t first_mb, frame_num, idr_pic_id, poc_lsb, redundant_pic_cnt;
    bool field_pic, bottom_field;
    int32_t delta_poc_bottom, delta_poc[2];
} H264PicId;
bool h264_parse_pic_id(const H264Params *ps, const uint8_t *rbsp, size_t size, H264PicId *id);
// The slice `b` is the first of a new primary picture after a slice of picture `a` (a redundant slice never is)
bool h264_new_picture(const H264PicId *a, const H264PicId *b);

// mbToSliceGroupMap (8.2.2): the slice group of each macroblock address of a picture (MBAFF: pairs, each top then
// bottom), PicSizeInMbs of them, for the PPS and slice_group_change_cycle given. False if the PPS can't make one.
bool h264_slice_group_map(const H264Sps *sps, const H264Pps *pps, uint32_t change_cycle, bool field_pic,
                          uint8_t *map);

// The scaling lists in force for a picture (8.5.6 with fall-back rule B),
// in zig-zag order: [0..2] intra Y/Cb/Cr, [3..5] inter; 8x8: [0] intra Y,
// [1] inter Y (then Cb/Cr for 4:4:4).
void h264_scaling_lists(const H264Sps *sps, const H264Pps *pps, uint8_t l4[6][16], uint8_t l8[6][64]);

// 4x4 and 8x8 zig-zag scans: position (raster index) of the i-th coefficient.
extern const uint8_t h264_zigzag4x4[16];
extern const uint8_t h264_zigzag8x8[64];
// The field scans (field pictures and field macroblocks): 4x4 (Table 8-13) and 8x8
extern const uint8_t h264_field_scan4x4[16];
extern const uint8_t h264_field_scan8x8[64];
