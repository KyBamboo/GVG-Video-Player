// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_sw_int.h - shared internals of the software HEVC decoder.
#pragma once
#include "hevc_sw.h"
#include "cabac.h"
#include "swpool.h"

typedef struct HevcSw HevcSw; // decoding context of one picture (one per worker thread)

#define PF_L0 1
#define PF_L1 2
#define PF_BI 3

typedef struct Mv {
    int16_t x, y;
} Mv;

// Motion of one 4x4 block of the current picture.
typedef struct MvField {
    Mv mv[2];
    int8_t ref_idx[2];
    uint8_t pred; // PF_* flags, 0 for intra
    uint8_t pad;
} MvField;

// Motion stored with a decoded picture for temporal MV prediction (8.5.3.2.8).
// References are kept as POCs so later pictures don't need our slice lists.
struct HevcColMv {
    Mv mv[2];
    int32_t ref_poc[2];
    uint8_t pred; // PF_* flags, 0 for intra/unavailable
    uint8_t lt;   // bit per list: reference was a long-term picture
};

// CABAC context variables, in the order of the initValue tables (9.3.2.2).
enum {
    CTX_SAO_MERGE = 0,
    CTX_SAO_TYPE = 1,
    CTX_SPLIT_CU = 2,
    CTX_TRANSQUANT_BYPASS = 5,
    CTX_CU_SKIP = 6,
    CTX_PRED_MODE = 9,
    CTX_PART_MODE = 10,
    CTX_PREV_INTRA = 14,
    CTX_CHROMA_MODE = 15,
    CTX_RQT_ROOT_CBF = 16,
    CTX_MERGE_FLAG = 17,
    CTX_MERGE_IDX = 18,
    CTX_INTER_PRED = 19,
    CTX_REF_IDX = 24,
    CTX_MVP_FLAG = 26,
    CTX_SPLIT_TRANSFORM = 27,
    CTX_CBF_LUMA = 30,
    CTX_CBF_CHROMA = 32,
    CTX_MVD_GT0 = 37,
    CTX_MVD_GT1 = 38,
    CTX_QP_DELTA = 39,
    CTX_TRANSFORM_SKIP = 41,
    CTX_LAST_X = 43,
    CTX_LAST_Y = 61,
    CTX_CSBF = 79,
    CTX_SIG = 83,
    CTX_GT1 = 125,
    CTX_GT2 = 149,
    // Range extensions (9.3.2.2): sig_coeff_flag's two transform-skip contexts
    // (ctxInc 42 and 43 there, kept apart here), explicit RDPCM, cross-component
    // prediction (per chroma component: four log2_res_scale_abs_plus1 bins and
    // the sign) and the chroma QP offsets.
    CTX_SIG_TS = 155,
    CTX_RDPCM_FLAG = 157,
    CTX_RDPCM_DIR = 159,
    CTX_CCP = 161,
    CTX_CQP_FLAG = 171,
    CTX_CQP_IDX = 172,
    NUM_CTX = 173,
};


typedef struct SaoParams {
    uint8_t type[3]; // 0 off, 1 band, 2 edge
    uint8_t band_position[3];
    uint8_t eo_class[3];
    int16_t offset[3][5]; // SaoOffsetVal[0..4]
} SaoParams;

// One slice segment of the current picture with its reference lists.
typedef struct SliceInfo {
    HevcSliceHeader sh;
    uint32_t slice_addr; // SliceAddrRs: first CTB of the (independent) slice
    HevcSwFrame *ref[2][16];
    int32_t ref_poc[2][16];
    bool ref_lt[2][16];
} SliceInfo;

// Per-4x4 flags (HevcSw.bflags).
enum {
    BF_INTRA = 1,
    BF_SKIP = 2,
    BF_NOFILT = 4, // PCM with the loop filter off, or transquant bypass
    BF_NZ = 8,     // inside a luma transform block with coded coefficients
    BF_TU_V = 16,  // left edge is a transform block edge
    BF_PU_V = 32,  // left edge is a prediction block edge
    BF_TU_H = 64,  // top edge is a transform block edge
    BF_PU_H = 128, // top edge is a prediction block edge
};

struct HevcSw {
    const HevcParams *ps;
    const HevcSps *sps;
    const HevcPps *pps;
    HevcSwFrame *cur;
    int32_t poc;
    HevcSwFrame *gray; // stands in for missing references
    const HevcSwRps *rps;

    // Sample format
    bool hbd;     // samples are 16-bit words (a bit depth above 8)
    int bps;      // bytes per sample
    int bd[2];    // BitDepthY, BitDepthC
    int qp_bd[2]; // QpBdOffsetY, QpBdOffsetC
    int chroma;   // ChromaArrayType: 0 monochrome, 1 4:2:0, 2 4:2:2, 3 4:4:4
    int sx, sy;   // log2 SubWidthC, SubHeightC (1, 1 in monochrome: the gray planes)
    int log2_range[2]; // log2TransformRange (CoeffMinY/C): 15, or Max(15, BitDepth + 6) with extended precision

    // Geometry
    int w, h, cw, ch;
    int ctb_log2, ctb_size, w_ctb, h_ctb;
    int min_cb_log2, min_tb_log2, max_tb_log2;
    int qg_log2; // Log2MinCuQpDeltaSize
    int w4, h4;  // size of the 4x4 grids

    // Scan tables for the active SPS/PPS (6.5), rebuilt when those change
    bool tables_valid;
    HevcSps tables_sps;
    HevcPps tables_pps;
    int *rs2ts, *ts2rs, *tile_id; // tile_id indexed by tile-scan address
    int col_bd[21], row_bd[23];
    int *min_tb_zs; // MinTbAddrZs, indexed [y * zs_stride + x]
    int zs_stride;

    // Per-picture state
    int16_t *ctb_slice; // index into slices[], -1 while not decoded
    SaoParams *sao;
    uint8_t *bflags, *ct_depth, *ipm;
    int8_t *qp;
    MvField *mvf;
    SliceInfo *slices;
    int slice_count, slice_cap;
    bool no_backward_pred; // every reference precedes the current picture
    bool has_nofilt;       // some block is PCM-without-filter or lossless
    const HevcSwFrame *col_pic; // collocated picture of the current slice (TMVP), or NULL

    // Loop filters run a CTB row or two behind decoding, so that later
    // pictures can start on the rows that are final (frame threading).
    bool row_filter;        // CTBs arrive in raster order (no tile columns)
    bool any_deblock;       // some slice so far has deblocking enabled
    int rows_col, rows_deblocked, rows_sao; // CTB rows done per stage
    bool sao_prev_copied;   // filter_copy holds the deblocked row above
    uint8_t *bs;            // boundary strengths of the current direction, per 4x4

    // Entropy decoding
    Cabac cabac;
    CtxModel ctx[NUM_CTX];
    CtxModel ctx_wpp[NUM_CTX]; // saved after the 2nd CTB of a row (WPP)
    CtxModel ctx_ds[NUM_CTX];  // saved at the end of a slice segment (dependent slices)
    bool ctx_wpp_valid, ctx_ds_valid;
    uint8_t stat_coeff[4], stat_wpp[4], stat_ds[4]; // StatCoeff (persistent Rice adaptation), kept with the contexts
    uint8_t *rbsp;
    size_t rbsp_cap;

    // Current slice and CTB
    SliceInfo *si;
    const HevcSliceHeader *sh;
    int ctb_rs, ctb_ts;

    // QP state (8.6.1)
    int qp_y;         // QpY of the current CU
    int qp_prev;      // qPY_PREV for the current quantization group
    int qp_pred;      // qPY_PRED for the current quantization group
    int last_qp;      // QpY of the last CU decoded
    bool first_qg;    // next quantization group is the first in its slice/tile/row
    bool cu_qp_delta_coded;
    int cu_qp_delta;

    // Current CU
    int cu_x, cu_y, cu_log2;
    bool cu_bypass;
    bool cu_intra;
    int part_mode;
    int chroma_modes[4];       // derived IntraPredModeC, per partition (4:4:4 NxN has four)
    uint8_t chroma_icpm[4];    // intra_chroma_pred_mode as coded (4: luma's mode)
    int cu_qp_offset[2];       // CuQpOffsetCb, CuQpOffsetCr
    bool cu_chroma_qp_offset_coded; // IsCuChromaQpOffsetCoded
    int max_trafo_depth;
    bool intra_split;
    bool merge_2Nx2N; // PART_2Nx2N with merge_flag set

    // Scratch
    int32_t level[32 * 32];   // TransCoeffLevel of the last residual_coding(); all zero between transform blocks
    int16_t coeff[32 * 32];   // scaled coefficients; all zero between transform blocks
    uint16_t nz_pos[32 * 32]; // positions written by the last residual_coding()
    int nz_count;
    int32_t res_y[32 * 32];   // the luma residual of the current transform unit (cross-component prediction)
    int16_t inter[2][64 * 64];
    uint8_t *filter_copy; // deblocked picture kept for SAO (in the picture's layout)
    size_t filter_copy_size;
};

enum { PART_2Nx2N, PART_2NxN, PART_Nx2N, PART_NxN, PART_2NxnU, PART_2NxnD, PART_nLx2N, PART_nRx2N };

// hevc_sw.c
HevcSw *sw_context_create(void);
void sw_context_destroy(HevcSw *d);
bool sw_decode_picture(HevcSw *d, const HevcParams *ps, int32_t poc, HevcSwFrame *out, const HevcSwRps *rps,
                       const HevcSwNal *nals, int nal_count);
void sw_make_display(HevcSwFrame *f);
bool sw_available(const HevcSw *d, int x_cur, int y_cur, int x_n, int y_n);

static inline int sw_idx4(const HevcSw *d, int x, int y)
{
    return (y >> 2) * d->w4 + (x >> 2);
}

static inline uint8_t clip_pixel(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Clip1 at a bit depth: max is (1 << BitDepth) - 1.
static inline uint16_t clip_hbd(int v, int max)
{
    return (uint16_t)(v < 0 ? 0 : v > max ? max : v);
}

// Byte address of sample (x, y) of component c.
static inline uint8_t *sw_px(const HevcSwFrame *f, int c, int x, int y)
{
    return f->plane[c] + ((size_t)y * f->stride[c] + x) * f->bps;
}

static inline int iabs(int v)
{
    return v < 0 ? -v : v;
}

// ScanOrder[log2 block size][scanIdx][pos] = (x, y), for 1x1..8x8 (6.5.3-6.5.5).
extern uint8_t sw_scan_order[4][3][64][2];

// hevc_sw_pred.c
void sw_intra_predict(HevcSw *d, int c_idx, int x0, int y0, int log2_size, int mode);
void sw_derive_merge(HevcSw *d, int x_cb, int y_cb, int n_cb, int x_pb, int y_pb, int w, int h, int part_idx,
                     int merge_idx, MvField *out);
Mv sw_derive_amvp(HevcSw *d, int x_cb, int y_cb, int n_cb, int x_pb, int y_pb, int w, int h, int part_idx, int list,
                  int ref_idx, int mvp_flag);
void sw_motion_compensate(HevcSw *d, int x_pb, int y_pb, int w, int h, const MvField *mv);

// hevc_sw_tr.c: one transform block's residual (8.6.2), from d->level, added to the prediction
typedef struct TbInfo {
    int qp;           // Qp'Y, Qp'Cb or Qp'Cr
    bool ts;          // transform_skip_flag
    bool dst;         // 4x4 intra luma: DST
    bool intra;       // scaling list of intra blocks
    int max_x, max_y; // bound of the non-zero coefficients
    int rdpcm;        // directional residual modification (8.6.8): 0 none, 1 horizontal, 2 vertical
    bool rotate;      // transform_skip_rotation_enabled_flag: the 4x4 residual turned by 180 degrees
    bool keep;        // also keep the residual in d->res_y (luma, before cross-component prediction)
    int res_scale;    // chroma: ResScaleVal of cross-component prediction (0 none)
} TbInfo;
void sw_add_residual(HevcSw *d, int c_idx, int x0, int y0, int log2_size, const TbInfo *tb);
// Cross-component prediction of a chroma block without coefficients of its own.
void sw_add_ccp(HevcSw *d, int c_idx, int x0, int y0, int log2_size, int res_scale);

// hevc_sw_filter.c: one CTB row at a time
void sw_deblock_row(HevcSw *d, int row);
void sw_sao_row(HevcSw *d, int row);

// Progress of pictures being decoded (swpool.h)
static inline void sw_set_progress(HevcSwFrame *f, int32_t rows)
{
    swpool_set_progress(&f->progress, rows);
}

// Wait until CTB row `row` of a reference picture is final.
static inline void sw_wait_row(const HevcSwFrame *f, int row)
{
    swpool_wait_row(&f->progress, row);
}
