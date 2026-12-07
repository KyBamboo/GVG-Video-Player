// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 include/dav1d/headers.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018-2020, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef AV1_HEADERS_H
#define AV1_HEADERS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Constants from Section 3. "Symbols and abbreviated terms"
#define AV1_MAX_CDEF_STRENGTHS 8
#define AV1_MAX_OPERATING_POINTS 32
#define AV1_MAX_TILE_COLS 64
#define AV1_MAX_TILE_ROWS 64
#define AV1_MAX_SEGMENTS 8
#define AV1_NUM_REF_FRAMES 8
#define AV1_PRIMARY_REF_NONE 7
#define AV1_REFS_PER_FRAME 7
#define AV1_TOTAL_REFS_PER_FRAME (AV1_REFS_PER_FRAME + 1)

enum Av1ObuType {
    AV1_OBU_SEQ_HDR   = 1,
    AV1_OBU_TD        = 2,
    AV1_OBU_FRAME_HDR = 3,
    AV1_OBU_TILE_GRP  = 4,
    AV1_OBU_METADATA  = 5,
    AV1_OBU_FRAME     = 6,
    AV1_OBU_REDUNDANT_FRAME_HDR = 7,
    AV1_OBU_PADDING   = 15,
};

enum Av1TxfmMode {
    AV1_TX_4X4_ONLY,
    AV1_TX_LARGEST,
    AV1_TX_SWITCHABLE,
    AV1_N_TX_MODES,
};

enum Av1FilterMode {
    AV1_FILTER_8TAP_REGULAR,
    AV1_FILTER_8TAP_SMOOTH,
    AV1_FILTER_8TAP_SHARP,
    AV1_N_SWITCHABLE_FILTERS,
    AV1_FILTER_BILINEAR = AV1_N_SWITCHABLE_FILTERS,
    AV1_N_FILTERS,
    AV1_FILTER_SWITCHABLE = AV1_N_FILTERS,
};

enum Av1AdaptiveBoolean {
    AV1_OFF = 0,
    AV1_ON = 1,
    AV1_ADAPTIVE = 2,
};

enum Av1RestorationType {
    AV1_RESTORATION_NONE,
    AV1_RESTORATION_SWITCHABLE,
    AV1_RESTORATION_WIENER,
    AV1_RESTORATION_SGRPROJ,
};

enum Av1WarpedMotionType {
    AV1_WM_TYPE_IDENTITY,
    AV1_WM_TYPE_TRANSLATION,
    AV1_WM_TYPE_ROT_ZOOM,
    AV1_WM_TYPE_AFFINE,
};

typedef struct Av1WarpedMotionParams {
    enum Av1WarpedMotionType type;
    int32_t matrix[6];
    union {
        struct {
            int16_t alpha, beta, gamma, delta;
        } p;
        int16_t abcd[4];
    } u;
} Av1WarpedMotionParams;

enum Av1PixelLayout {
    AV1_PIXEL_LAYOUT_I400, ///< monochrome
    AV1_PIXEL_LAYOUT_I420, ///< 4:2:0 planar
    AV1_PIXEL_LAYOUT_I422, ///< 4:2:2 planar
    AV1_PIXEL_LAYOUT_I444, ///< 4:4:4 planar
};

enum Av1FrameType {
    AV1_FRAME_TYPE_KEY = 0,    ///< Key Intra frame
    AV1_FRAME_TYPE_INTER = 1,  ///< Inter frame
    AV1_FRAME_TYPE_INTRA = 2,  ///< Non key Intra frame
    AV1_FRAME_TYPE_SWITCH = 3, ///< Switch Inter frame
};

enum Av1ColorPrimaries {
    AV1_COLOR_PRI_BT709 = 1,
    AV1_COLOR_PRI_UNKNOWN = 2,
    AV1_COLOR_PRI_BT470M = 4,
    AV1_COLOR_PRI_BT470BG = 5,
    AV1_COLOR_PRI_BT601 = 6,
    AV1_COLOR_PRI_SMPTE240 = 7,
    AV1_COLOR_PRI_FILM = 8,
    AV1_COLOR_PRI_BT2020 = 9,
    AV1_COLOR_PRI_XYZ = 10,
    AV1_COLOR_PRI_SMPTE431 = 11,
    AV1_COLOR_PRI_SMPTE432 = 12,
    AV1_COLOR_PRI_EBU3213 = 22,
    AV1_COLOR_PRI_RESERVED = 255,
};

enum Av1TransferCharacteristics {
    AV1_TRC_BT709 = 1,
    AV1_TRC_UNKNOWN = 2,
    AV1_TRC_BT470M = 4,
    AV1_TRC_BT470BG = 5,
    AV1_TRC_BT601 = 6,
    AV1_TRC_SMPTE240 = 7,
    AV1_TRC_LINEAR = 8,
    AV1_TRC_LOG100 = 9,         ///< logarithmic (100:1 range)
    AV1_TRC_LOG100_SQRT10 = 10, ///< lograithmic (100*sqrt(10):1 range)
    AV1_TRC_IEC61966 = 11,
    AV1_TRC_BT1361 = 12,
    AV1_TRC_SRGB = 13,
    AV1_TRC_BT2020_10BIT = 14,
    AV1_TRC_BT2020_12BIT = 15,
    AV1_TRC_SMPTE2084 = 16,     ///< PQ
    AV1_TRC_SMPTE428 = 17,
    AV1_TRC_HLG = 18,           ///< hybrid log/gamma (BT.2100 / ARIB STD-B67)
    AV1_TRC_RESERVED = 255,
};

enum Av1MatrixCoefficients {
    AV1_MC_IDENTITY = 0,
    AV1_MC_BT709 = 1,
    AV1_MC_UNKNOWN = 2,
    AV1_MC_FCC = 4,
    AV1_MC_BT470BG = 5,
    AV1_MC_BT601 = 6,
    AV1_MC_SMPTE240 = 7,
    AV1_MC_SMPTE_YCGCO = 8,
    AV1_MC_BT2020_NCL = 9,
    AV1_MC_BT2020_CL = 10,
    AV1_MC_SMPTE2085 = 11,
    AV1_MC_CHROMAT_NCL = 12, ///< Chromaticity-derived
    AV1_MC_CHROMAT_CL = 13,
    AV1_MC_ICTCP = 14,
    AV1_MC_RESERVED = 255,
};

enum Av1ChromaSamplePosition {
    AV1_CHR_UNKNOWN = 0,
    AV1_CHR_VERTICAL = 1,  ///< Horizontally co-located with luma(0, 0)
                           ///< sample, between two vertical samples
    AV1_CHR_COLOCATED = 2, ///< Co-located with luma(0, 0) sample
};

typedef struct Av1ContentLightLevel {
    uint16_t max_content_light_level;
    uint16_t max_frame_average_light_level;
} Av1ContentLightLevel;

typedef struct Av1MasteringDisplay {
    uint16_t primaries[3][2]; ///< 0.16 fixed point
    uint16_t white_point[2]; ///< 0.16 fixed point
    uint32_t max_luminance; ///< 24.8 fixed point
    uint32_t min_luminance; ///< 18.14 fixed point
} Av1MasteringDisplay;

typedef struct Av1ITUTT35 {
    uint8_t  country_code;
    uint8_t  country_code_extension_byte;
    size_t   payload_size;
    uint8_t *payload;
} Av1ITUTT35;

typedef struct Av1SequenceHeader {
    /**
     * Stream profile, 0 for 8-10 bits/component 4:2:0 or monochrome;
     * 1 for 8-10 bits/component 4:4:4; 2 for 4:2:2 at any bits/component,
     * or 12 bits/component at any chroma subsampling.
     */
    uint8_t profile;
    /**
     * Maximum dimensions for this stream. In non-scalable streams, these
     * are often the actual dimensions of the stream, although that is not
     * a normative requirement.
     */
    int max_width, max_height;
    enum Av1PixelLayout layout; ///< format of the picture
    enum Av1ColorPrimaries pri; ///< color primaries (av1)
    enum Av1TransferCharacteristics trc; ///< transfer characteristics (av1)
    enum Av1MatrixCoefficients mtrx; ///< matrix coefficients (av1)
    enum Av1ChromaSamplePosition chr; ///< chroma sample position (av1)
    /**
     * 0, 1 and 2 mean 8, 10 or 12 bits/component, respectively. This is not
     * exactly the same as 'hbd' from the spec; the spec's hbd distinguishes
     * between 8 (0) and 10-12 (1) bits/component, and another element
     * (twelve_bit) to distinguish between 10 and 12 bits/component. To get
     * the spec's hbd, use !!our_hbd, and to get twelve_bit, use hbd == 2.
     */
    uint8_t hbd;
    /**
     * Pixel data uses JPEG pixel range ([0,255] for 8bits) instead of
     * MPEG pixel range ([16,235] for 8bits luma, [16,240] for 8bits chroma).
     */
    uint8_t color_range;

    uint8_t num_operating_points;
    struct Av1SequenceHeaderOperatingPoint {
        uint8_t major_level, minor_level;
        uint8_t initial_display_delay;
        uint16_t idc;
        uint8_t tier;
        uint8_t decoder_model_param_present;
        uint8_t display_model_param_present;
    } operating_points[AV1_MAX_OPERATING_POINTS];

    uint8_t still_picture;
    uint8_t reduced_still_picture_header;
    uint8_t timing_info_present;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint8_t equal_picture_interval;
    uint32_t num_ticks_per_picture;
    uint8_t decoder_model_info_present;
    uint8_t encoder_decoder_buffer_delay_length;
    uint32_t num_units_in_decoding_tick;
    uint8_t buffer_removal_delay_length;
    uint8_t frame_presentation_delay_length;
    uint8_t display_model_info_present;
    uint8_t width_n_bits, height_n_bits;
    uint8_t frame_id_numbers_present;
    uint8_t delta_frame_id_n_bits;
    uint8_t frame_id_n_bits;
    uint8_t sb128;
    uint8_t filter_intra;
    uint8_t intra_edge_filter;
    uint8_t inter_intra;
    uint8_t masked_compound;
    uint8_t warped_motion;
    uint8_t dual_filter;
    uint8_t order_hint;
    uint8_t jnt_comp;
    uint8_t ref_frame_mvs;
    enum Av1AdaptiveBoolean screen_content_tools;
    enum Av1AdaptiveBoolean force_integer_mv;
    uint8_t order_hint_n_bits;
    uint8_t super_res;
    uint8_t cdef;
    uint8_t restoration;
    uint8_t ss_hor, ss_ver, monochrome;
    uint8_t color_description_present;
    uint8_t separate_uv_delta_q;
    uint8_t film_grain_present;

    // Av1SequenceHeaders of the same sequence are required to be
    // bit-identical until this offset. See 7.5 "Ordering of OBUs":
    //   Within a particular coded video sequence, the contents of
    //   sequence_header_obu must be bit-identical each time the
    //   sequence header appears except for the contents of
    //   operating_parameters_info.
    struct Av1SequenceHeaderOperatingParameterInfo {
        uint32_t decoder_buffer_delay;
        uint32_t encoder_buffer_delay;
        uint8_t low_delay_mode;
    } operating_parameter_info[AV1_MAX_OPERATING_POINTS];
} Av1SequenceHeader;

typedef struct Av1SegmentationData {
    int16_t delta_q;
    int8_t delta_lf_y_v, delta_lf_y_h, delta_lf_u, delta_lf_v;
    int8_t ref;
    uint8_t skip;
    uint8_t globalmv;
    uint8_t enabled; ///< GVG Player: bit j set when feature j is on (FeatureEnabled), for GPU decoding
} Av1SegmentationData;

typedef struct Av1SegmentationDataSet {
    Av1SegmentationData d[AV1_MAX_SEGMENTS];
    uint8_t preskip;
    int8_t last_active_segid;
} Av1SegmentationDataSet;

typedef struct Av1LoopfilterModeRefDeltas {
    int8_t mode_delta[2 /* is_zeromv */];
    int8_t ref_delta[AV1_TOTAL_REFS_PER_FRAME];
} Av1LoopfilterModeRefDeltas;

typedef struct Av1FilmGrainData {
    unsigned seed;
    int num_y_points;
    uint8_t y_points[14][2 /* value, scaling */];
    int chroma_scaling_from_luma;
    int num_uv_points[2];
    uint8_t uv_points[2][10][2 /* value, scaling */];
    int scaling_shift;
    int ar_coeff_lag;
    int8_t ar_coeffs_y[24];
    int8_t ar_coeffs_uv[2][25 + 3 /* padding for alignment purposes */];
    uint64_t ar_coeff_shift;
    int grain_scale_shift;
    int uv_mult[2];
    int uv_luma_mult[2];
    int uv_offset[2];
    int overlap_flag;
    int clip_to_restricted_range;
} Av1FilmGrainData;

typedef struct Av1FrameHeader {
    struct {
        Av1FilmGrainData data;
        uint8_t present, update;
    } film_grain; ///< film grain parameters
    enum Av1FrameType frame_type; ///< type of the picture
    int width[2 /* { coded_width, superresolution_upscaled_width } */], height;
    uint8_t frame_offset; ///< frame number
    uint8_t temporal_id; ///< temporal id of the frame for SVC
    uint8_t spatial_id; ///< spatial id of the frame for SVC

    uint8_t show_existing_frame;
    uint8_t existing_frame_idx;
    uint32_t frame_id;
    uint32_t frame_presentation_delay;
    uint8_t show_frame;
    uint8_t showable_frame;
    uint8_t error_resilient_mode;
    uint8_t disable_cdf_update;
    uint8_t allow_screen_content_tools;
    uint8_t force_integer_mv;
    uint8_t frame_size_override;
    uint8_t primary_ref_frame;
    uint8_t buffer_removal_time_present;
    struct Av1FrameHeaderOperatingPoint {
        uint32_t buffer_removal_time;
    } operating_points[AV1_MAX_OPERATING_POINTS];
    uint8_t refresh_frame_flags;
    int render_width, render_height;
    struct {
        uint8_t width_scale_denominator;
        uint8_t enabled;
    } super_res;
    uint8_t have_render_size;
    uint8_t allow_intrabc;
    uint8_t frame_ref_short_signaling;
    int8_t refidx[AV1_REFS_PER_FRAME];
    uint8_t hp;
    enum Av1FilterMode subpel_filter_mode;
    uint8_t switchable_motion_mode;
    uint8_t use_ref_frame_mvs;
    uint8_t refresh_context;
    struct {
        uint8_t uniform;
        uint8_t n_bytes;
        uint8_t min_log2_cols, max_log2_cols, log2_cols, cols;
        uint8_t min_log2_rows, max_log2_rows, log2_rows, rows;
        uint16_t col_start_sb[AV1_MAX_TILE_COLS + 1];
        uint16_t row_start_sb[AV1_MAX_TILE_ROWS + 1];
        uint16_t update;
    } tiling;
    struct {
        uint8_t yac;
        int8_t ydc_delta;
        int8_t udc_delta, uac_delta, vdc_delta, vac_delta;
        uint8_t qm, qm_y, qm_u, qm_v;
    } quant;
    struct {
        uint8_t enabled, update_map, temporal, update_data;
        Av1SegmentationDataSet seg_data;
        uint8_t lossless[AV1_MAX_SEGMENTS], qidx[AV1_MAX_SEGMENTS];
    } segmentation;
    struct {
        struct {
            uint8_t present;
            uint8_t res_log2;
        } q;
        struct {
            uint8_t present;
            uint8_t res_log2;
            uint8_t multi;
        } lf;
    } delta;
    uint8_t all_lossless;
    struct {
        uint8_t level_y[2 /* dir */];
        uint8_t level_u, level_v;
        uint8_t mode_ref_delta_enabled;
        uint8_t mode_ref_delta_update;
        Av1LoopfilterModeRefDeltas mode_ref_deltas;
        uint8_t sharpness;
    } loopfilter;
    struct {
        uint8_t damping;
        uint8_t n_bits;
        uint8_t y_strength[AV1_MAX_CDEF_STRENGTHS];
        uint8_t uv_strength[AV1_MAX_CDEF_STRENGTHS];
    } cdef;
    struct {
        enum Av1RestorationType type[3 /* plane */];
        uint8_t unit_size[2 /* y, uv */];
    } restoration;
    enum Av1TxfmMode txfm_mode;
    uint8_t switchable_comp_refs;
    uint8_t skip_mode_allowed, skip_mode_enabled;
    int8_t skip_mode_refs[2];
    uint8_t warp_motion;
    uint8_t reduced_txtp_set;
    Av1WarpedMotionParams gmv[AV1_REFS_PER_FRAME];
} Av1FrameHeader;

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AV1_HEADERS_H */
