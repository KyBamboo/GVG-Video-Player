// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h264_sw_int.h - shared internals of the software H.264 decoder.
#pragma once
#include "h264_sw.h"
#include "cabac.h"
#include "bits.h"
#include "swpool.h"

typedef struct H264Sw H264Sw; // decoding context of one picture (one per worker thread)

typedef struct Mv {
    int16_t x, y;
} Mv;

// Motion of a 4x4 block kept with a decoded picture for direct prediction
// (8.4.1.2.1). References are identified by their key (ref_key) so that later
// pictures can map them onto their own lists.
struct H264ColMv {
    Mv mv[2];
    int8_t ref_idx[2]; // -1 if the list is unused (both -1: intra)
    uint8_t pad[2];
    uint32_t ref_id[2];
};

// A reference picture's key: its frame's id and which of it (H264_SW_FRAME or a field)
static inline uint32_t ref_key(uint32_t id, int structure)
{
    return id << 2 | (uint32_t)(structure & 3);
}

// Where a picture's samples are: a frame, or one field of it (every other line)
typedef struct PicView {
    uint8_t *plane[3]; // bytes, or 16-bit words (bps 2)
    int stride[3];     // in samples
    int width, height; // luma
    int bps;           // bytes per sample
} PicView;

static inline PicView pic_view(const H264SwFrame *f, int structure)
{
    PicView v;
    bool bottom = structure == H264_SW_BOTTOM, field = structure != H264_SW_FRAME;
    for (int c = 0; c < 3; c++) {
        v.plane[c] = f->plane[c] + (bottom ? (size_t)f->stride[c] * f->bps : 0);
        v.stride[c] = f->stride[c] << field;
    }
    v.width = f->width;
    v.height = f->height >> field;
    v.bps = f->bps;
    return v;
}

// Separate colour planes: plane k of a picture as its luma (each plane is decoded as a monochrome picture)
static inline PicView plane_view(const H264SwFrame *f, int structure, int k)
{
    PicView v = pic_view(f, structure);
    v.plane[0] = v.plane[k];
    v.stride[0] = v.stride[k];
    return v;
}

// A frame's motion and macroblock field flags kept for direct prediction: colour plane k's (separate colour planes)
static inline H264ColMv *frame_col(const H264SwFrame *f, int k)
{
    return f->col + (size_t)k * (f->width >> 2) * (f->height >> 2);
}

static inline uint8_t *frame_mb_field(const H264SwFrame *f, int k)
{
    return f->mb_field + (size_t)k * (f->width >> 4) * (f->height >> 4);
}

// The address of sample (x, y) of component c
static inline uint8_t *pv_at(const PicView *v, int c, int x, int y)
{
    return v->plane[c] + ((size_t)y * v->stride[c] + x) * v->bps;
}

// Macroblock kinds
enum {
    MB_I4x4,
    MB_I8x8,
    MB_I16x16,
    MB_IPCM,
    MB_INTER,    // P or B macroblock with coded partitions
    MB_P_SKIP,
    MB_B_DIRECT, // B_Skip or B_Direct_16x16
};

// Per-macroblock information that neighbours and the deblocking filter need.
typedef struct MbInfo {
    int16_t slice; // index into slices[], -1 while not decoded
    uint8_t kind;
    bool skip;   // mb_skip_flag
    bool field;  // a field macroblock: of a field picture, or of a field pair of an MBAFF frame
    bool t8x8;   // transform_size_8x8_flag
    uint8_t cbp; // bits 0-3: luma 8x8 blocks; bits 4-5: CodedBlockPatternChroma
    int8_t qp;   // QPY
    int8_t qpc[2]; // QPC of Cb and Cr for deblocking (from QPY = 0 for I_PCM)
    uint8_t chroma_pred_mode; // 0 for inter and I_PCM macroblocks
    uint8_t cbf_dc;           // coded_block_flag of DC blocks: 1 luma, 2 Cb, 4 Cr
    bool spsi; // in an SP or SI slice (the deblocking filter treats it as intra)
    bool si;   // an SI macroblock (MB_I4x4 predicted, decoded as SP switching pictures are)
    bool bypass; // lossless (TransformBypassModeFlag): the deblocking filter takes its QP as 0, as for I_PCM
} MbInfo;

static inline bool mb_is_intra(const MbInfo *m)
{
    return m->kind <= MB_IPCM;
}

// Intra, or in an SP or SI slice: the strongest boundary strengths (8.7.2.1)
static inline bool mb_strong_edge(const MbInfo *m)
{
    return m->kind <= MB_IPCM || m->spsi;
}

// Per-4x4 flags (H264Sw.flags4)
enum {
    F4_DIRECT = 1, // predicted in direct mode (B_Skip, B_Direct_16x16, B_Direct_8x8)
    F4_NZ = 2,     // luma transform block (4x4 or 8x8) with non-zero coefficients
};

typedef struct SliceInfo {
    H264SliceHeader sh;
    H264SwFrame *ref[2][H264_MAX_REFS];
    uint8_t ref_struct[2][H264_MAX_REFS]; // H264_SW_FRAME, or the field of ref that is the reference
    uint32_t ref_key[2][H264_MAX_REFS];   // ref_key() of each: different keys, different pictures
    int32_t ref_poc[2][H264_MAX_REFS];
    bool ref_lt[2][H264_MAX_REFS];
    int32_t ref_fpoc[2][H264_MAX_REFS][2]; // the frame entries' TopFieldOrderCnt and BottomFieldOrderCnt
    int16_t implicit_w1[H264_MAX_REFS][H264_MAX_REFS]; // implicit bi-prediction weight w1 (w0 = 64 - w1)
    // MBAFF field macroblocks: the same by field reference index, for the top and the bottom field
    int16_t implicit_fw1[2][2 * H264_MAX_DPB][2 * H264_MAX_DPB];
} SliceInfo;

// Partition of a macroblock or 8x8 block into prediction blocks.
typedef struct PartShape {
    uint8_t count, w, h; // in 4x4 units
} PartShape;

// Colocated pictures (8.4.1.2.1): the current picture and colPic both frames or both fields, or the current a
// field and colPic a frame (rows two to one), or the other way round
enum { COL_SAME, COL_FRM_TO_FLD, COL_FLD_TO_FRM };

struct H264Sw {
    const H264Params *ps;
    const H264Sps *sps;
    const H264Pps *pps;
    H264SwFrame *cur;
    int structure;            // H264_SW_FRAME, or the field being decoded
    bool field;               // a field picture: field macroblocks throughout
    bool mbaff;               // an MBAFF frame: macroblocks in pairs, each pair frame or field
    PicView pic;              // where the current picture's samples go
    H264ColMv *col_out;       // where its motion is kept for later pictures (its part of cur->col)
    const uint8_t *scan4, *scan8; // coefficient scans: zig-zag, or the field scans
    int32_t poc;
    uint32_t frame_num;
    const H264SwRef *refs;
    int ref_count;
    H264SwFrame *gray; // stands in for missing references

    // Sample depth
    bool hbd;           // samples are 16-bit words (either bit depth above 8, or h264_sw_force_16bit)
    int bd[2];          // BitDepthY, BitDepthC
    int qp_off[2];      // QpBdOffsetY, QpBdOffsetC
    int32_t coeff_max;  // dequantised coefficients are clamped to [-coeff_max - 1, coeff_max]

    // Chroma format
    int cf;    // ChromaArrayType: 0 monochrome (no chroma decoded), 1 4:2:0, 2 4:2:2, 3 4:4:4 (chroma coded as luma is)
    int plane_id; // separate colour planes (ChromaArrayType 0): the plane being decoded as luma, its colour_plane_id
    int mb_cw, mb_ch; // MbWidthC, MbHeightC: 8 x 8, 8 x 16 (4:2:2), 16 x 16 (4:4:4)
    int csx, csy;     // the chroma planes' subsampling: 1 or 0 across (4:4:4), 1 (4:2:0, monochrome's gray planes) or
                      // 0 (4:2:2, 4:4:4) down

    // Geometry
    int w, h, mb_w, mb_h, w4, h4;

    // Per-picture state
    MbInfo *mb;
    int8_t *ref_idx[2];   // per 4x4: ref_idx, -1 when the list is unused
    Mv *mv[2];            // per 4x4
    uint8_t (*mvd[2])[2]; // per 4x4: |mvd| components (CABAC contexts), saturated
    uint8_t *nnz;         // luma per 4x4: coefficients coded (total_coeff, or count for CABAC)
    uint8_t *nnz_c[2];    // chroma AC per 4x4 (stride mb_w * 2; mb_ch / 4 rows per macroblock)
    uint8_t *nnz3[2];     // 4:4:4: Cb and Cr per 4x4, as nnz
    int8_t *ipred;        // Intra4x4/8x8PredMode per 4x4
    uint8_t *flags4;      // F4_*
    SliceInfo *slices;
    int slice_count, slice_cap;
    int rows_deblocked, rows_published;
    bool any_deblock;
    // Slice groups (FMO): each macroblock address's group, and the next address of the same group (PicSizeInMbs
    // after the last); used when fmo
    bool fmo;
    uint8_t *sg_map;
    int32_t *mb_next;
    bool defer_rows; // slice groups or slices out of order: rows are deblocked and published once all are decoded
    bool hold_progress; // separate colour planes: rows aren't published until the last plane's are deblocked
    uint8_t *rbsp;
    size_t rbsp_cap;
    // LevelScale per list and qP % 6, raster order (8.5.9): 4x4 Y, Cb, Cr intra, then inter; 8x8 intra Y, inter
    // Y, then (4:4:4) Cb's and Cr's
    int32_t scale4[6][6][16], scale8[6][6][64];

    // Current slice and macroblock
    SliceInfo *si;
    const H264SliceHeader *sh;
    int slice_idx;
    bool cabac_mode;
    Bits bits;   // CAVLC (data partitioning: partition A)
    // Data partitioning (7.3.2.9): the residual data of intra macroblocks (and I_PCM samples) is in partition B, of
    // inter ones in partition C, each read in macroblock order by a reader of its own; where a partition is missing,
    // its macroblocks are decoded without their residual
    bool dp;
    bool dp_cip;    // with constrained_intra_pred: intra macroblocks' CAVLC nC counts inter neighbours as 0 (9.2.1)
    Bits dp_bits[2]; // B, C
    bool dp_ok[2];
    uint8_t *dp_rbsp[2];
    size_t dp_cap[2];
    Cabac cabac; // CABAC
    CtxModel ctx[460 + 596]; // ctxIdx 0..459, then what 4:4:4 adds (h264_cabac_init444.h)
    int mb_x, mb_y, mb_addr; // mb_y: the row in the grids (MBAFF: 2 x the pair's row, + 1 for the bottom macroblock)
    MbInfo *m; // current macroblock
    bool mb_field;   // it is a field macroblock (d->field, or of an MBAFF field pair)
    int mb_parity;   // a field macroblock's field: H264_SW_TOP or H264_SW_BOTTOM; else H264_SW_FRAME
    PicView mbv;     // where its samples are: the picture's view, or (MBAFF field pair) its field's
    int mb_py;       // its macroblock row in mbv
    int nref_mb[2];  // reference indices it may use (MBAFF field macroblocks: twice the slice's)
    int qp;    // QPY
    bool prev_qp_delta_nz;
    const H264SwFrame *col_pic; // colocated picture (RefPicList1[0]'s frame) for direct prediction
    int col_struct;             // which of col_pic: H264_SW_FRAME or a field
    int col_mode;               // COL_*
    const H264ColMv *col_grid;  // its motion: the frame's 4x4 grid, or the field's
    const int32_t *col_progress; // and how far it is decoded (frame or field macroblock rows)

    // The macroblock being decoded
    int part;           // P/B partitioning: 0 16x16, 1 16x8, 2 8x16, 3 8x8
    uint8_t part_pred[4]; // prediction flags (1 L0, 2 L1) per partition or 8x8 block
    uint8_t sub_shape[4]; // sub-macroblock partition shape per 8x8: 0 8x8, 1 8x4, 2 4x8, 3 4x4
    bool sub_direct[4];
    int8_t part_ref[2][4];
    Mv part_mvd[2][16]; // per partition (or 4x4 sub-partition index b8 * 4 + sub)
    uint8_t intra_modes[16]; // Intra4x4PredMode (or 8x8, per 8x8 block)
    int i16_mode;
    int chroma_mode;
    int32_t coeff[3][256]; // dequantised; luma 16 4x4 blocks of 16 (or 4 8x8 blocks of 64), chroma 4 or (4:2:2) 8
                           // 4x4 blocks (chroma4x4BlkIdx: raster, 2 wide), raster
    int32_t dc[3][16];     // luma DC (Intra16x16) and chroma DC levels, raster (chroma 2 wide, 2 or 4 high)
    uint16_t coded[3];     // 4x4 blocks with coefficients (all 4 set for an 8x8 block)
    uint8_t dc_coded;      // 1 luma DC, 2 Cb DC, 4 Cr DC
    bool sp_mb;            // decoded as SP (8.6): a P macroblock of an SP slice, or SI; coeff and dc hold levels
    bool bypass;           // lossless (TransformBypassModeFlag, QP'Y 0): coeff and dc hold levels, the residual itself
    int comp;              // the colour component luma's prediction code works on: 0, or (4:4:4) Cb 1 or Cr 2
};

// The 4:2:0 / 4:2:2 chroma syntax and processes (ChromaArrayType 1 or 2); 4:4:4 codes its chroma as luma
static inline bool chroma_sub(const H264Sw *d)
{
    return d->cf == 1 || d->cf == 2;
}

static inline int clip_pixel(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static inline int clip_hbd(int v, int max) // Clip1 to [0, max]
{
    return v < 0 ? 0 : v > max ? max : v;
}

static inline int iabs(int v)
{
    return v < 0 ? -v : v;
}

static inline int idx4(const H264Sw *d, int x4, int y4)
{
    return y4 * d->w4 + x4;
}

// The 4x4 block index (luma4x4BlkIdx, z-order) of 4x4 position (x, y) in a macroblock.
static inline int blk_z(int x, int y)
{
    return ((y >> 1) << 3) | ((x >> 1) << 2) | ((y & 1) << 1) | (x & 1);
}

// Position of luma4x4BlkIdx (in 4x4 units).
static inline int blk_x(int b)
{
    return (b & 1) | ((b >> 1) & 2);
}

static inline int blk_y(int b)
{
    return ((b >> 1) & 1) | ((b >> 2) & 2);
}

// h264_sw.c
const MbInfo *h264_mb_at(const H264Sw *d, int mb_x, int mb_y); // NULL unless available (6.4.8)
// The macroblock holding the sample (xN, yN) relative to the current macroblock (6.4.12; MBAFF: 6.4.12.2) of luma,
// or of chroma (8 x mb_ch): NULL unless available; *bx, *by its 4x4 block (chroma: 4x4 chroma block) in the grids
const MbInfo *h264_nb(const H264Sw *d, int xN, int yN, bool chroma, int *bx, int *by);
// The same for the 4x4 block at grid position (x4, y4) beside the current macroblock (or in it: the current
// macroblock), *i its grid index: by the block's top sample row, or (h264_nb4_row) its sample row `row`. In MBAFF
// frames the row matters beside a pair of the other kind, where a block's rows lie in different macroblocks.
const MbInfo *h264_nb4(const H264Sw *d, int x4, int y4, int *i);
const MbInfo *h264_nb4_row(const H264Sw *d, int x4, int y4, int row, int *i);
// A reference of the current macroblock: its frame and which of it (MBAFF field macroblocks: the field of the
// frame list's entry ref >> 1, of the macroblock's parity for even ref), and its key
const H264SwFrame *h264_ref_pic(const H264Sw *d, int list, int ref, int *structure, uint32_t *key);

// h264_sw_syntax.c: syntax elements, CAVLC or CABAC
bool h264_syntax_init(void); // once, before any decoding thread starts
void h264_init_cabac(H264Sw *d);
int h264_read_mb_skip(H264Sw *d);
bool h264_read_mb_field(H264Sw *d);
int h264_read_mb_type(H264Sw *d);
int h264_read_sub_mb_type(H264Sw *d);
int h264_read_ref_idx(H264Sw *d, int list, int x4, int y4, int num_ref);
Mv h264_read_mvd(H264Sw *d, int list, int x4, int y4);
int h264_read_intra_mode(H264Sw *d, int predicted);
int h264_read_chroma_mode(H264Sw *d);
int h264_read_cbp(H264Sw *d);
bool h264_read_t8x8(H264Sw *d);
int h264_read_qp_delta(H264Sw *d);
bool h264_read_residual(H264Sw *d);
bool h264_read_end_of_slice(H264Sw *d);
bool h264_more_rbsp_data(H264Sw *d);

// h264_sw_pred.c (dst: the address of the block's first sample, as pv_at gives it; stride in samples)
void h264_intra_4x4(H264Sw *d, int blk, int mode, uint8_t *dst, int stride);
void h264_intra_8x8(H264Sw *d, int b8, int mode, uint8_t *dst, int stride);
void h264_intra_16x16(H264Sw *d, int mode);
void h264_intra_chroma(H264Sw *d, int mode);
void h264_mvs_inter(H264Sw *d);
void h264_mvs_p_skip(H264Sw *d);
void h264_mvs_direct(H264Sw *d, int b8_mask);
void h264_inter_predict(H264Sw *d);

// h264_sw_tr.c
void h264_setup_scaling(H264Sw *d);
void h264_dequant_dc(H264Sw *d);
// The inverse transform of a block of component c added to its samples (dst as for prediction), the coefficients cleared
void h264_add_4x4(const H264Sw *d, int c, int32_t *coeff, uint8_t *dst, int stride);
void h264_add_8x8(const H264Sw *d, int c, int32_t *coeff, uint8_t *dst, int stride);
// Lossless: the w x h residual block coeff (raster, stride w) added as it stands, after DPCM down the columns
// (dpcm 1: vertical intra prediction) or across the rows (2: horizontal) as 8.3.5.1 says; the block cleared
void h264_add_bypass(const H264Sw *d, int c, int32_t *coeff, int w, int h, int dpcm, uint8_t *dst, int stride);
int h264_chroma_qp(const H264Sw *d, int qp, int c); // QPC of Cb (c 0) or Cr for QPY (8.5.8; without QpBdOffsetC)
// SP and SI decoding (8.6.1, 8.6.2) of a luma 4x4 block and of a component's 8x8 chroma block (4:2:0): the prediction
// at dst transformed, its coefficients requantised with the levels (coeff, dc) at QSY, decoded back into dst
void h264_sp_luma(H264Sw *d, int blk, uint8_t *dst, int stride);
void h264_sp_chroma(H264Sw *d, int c, uint8_t *dst, int stride);

// h264_sw_filter.c
void h264_deblock_row(H264Sw *d, int mb_y);
