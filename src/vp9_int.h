// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.
// vp9_int.h - the VP9 software decoder's internals, shared by vp9.c
// (bitstream: headers, probabilities, modes, tokens), vp9_recon.c (intra
// and inter prediction, inverse transforms) and vp9_lf.c (loop filter).
//
// Structures follow libvpx's: VP9_COMMON's frame state lives in Vp9Decoder,
// MACROBLOCKD's per-block state in Vp9Tile (one per tile being decoded), and
// MODE_INFO is Vp9ModeInfo, one per block, pointed to from every 8x8
// position (mi) the block covers.
#pragma once
#include "vp9.h"
#include "vp9_tables.h"

#define VP9_POOL 12        // frame buffers: 8 reference slots, the frame being decoded, the shown one, spares
#define VP9_MAX_TILE_COLS 64

enum { INTRA_FRAME, LAST_FRAME, GOLDEN_FRAME, ALTREF_FRAME };
enum { SINGLE_REFERENCE, COMPOUND_REFERENCE, REFERENCE_MODE_SELECT };
enum { SEG_LVL_ALT_Q, SEG_LVL_ALT_LF, SEG_LVL_REF_FRAME, SEG_LVL_SKIP };
#define SWITCHABLE 4 // frame interpolation filter: chosen per block

typedef union Vp9Mv {
    struct {
        int16_t row, col; // eighth pixels
    };
    uint32_t raw;
} Vp9Mv;

// What later frames keep of each mi: candidates for motion vector prediction
typedef struct Vp9MvRef {
    Vp9Mv mv[2];
    int8_t ref_frame[2];
} Vp9MvRef;

typedef struct Vp9ModeInfo {
    uint8_t sb_type;  // block size
    uint8_t mode;     // luma mode (of the last 4x4 block for blocks under 8x8)
    uint8_t uv_mode;
    uint8_t tx_size;
    uint8_t skip;     // no coefficients (set for inter blocks without any, for the loop filter)
    uint8_t segment_id;
    uint8_t seg_id_predicted;
    uint8_t interp_filter;
    int8_t ref_frame[2]; // INTRA_FRAME or LAST..ALTREF; [1] is -1 unless compound
    Vp9Mv mv[2];
    struct {
        uint8_t mode;
        Vp9Mv mv[2];
    } bmi[4]; // the 4x4 blocks of blocks under 8x8
} Vp9ModeInfo;

typedef struct Vp9Frame {
    uint8_t *mem;
    size_t mem_size;
    uint8_t *plane[3];
    int stride[3];            // bytes
    int width, height;        // the picture (libvpx's y_crop)
    int uv_width, uv_height;  // its chroma
    int aligned_width, aligned_height; // whole 8x8 blocks (libvpx's y_width): intra edges extend from here
    int uv_aligned_width, uv_aligned_height;
    int bit_depth, ss_x, ss_y, color_space;
    bool full_range;
    Vp9MvRef *mvs; // per mi, for the next frame's motion vector candidates
    int mvs_cap;
    int refs;
} Vp9Frame;

typedef struct Vp9ScaleFactors {
    int x_scale_fp, y_scale_fp; // 14-bit fixed point, -1 if invalid
    int x_step_q4, y_step_q4;
    bool scaled;
} Vp9ScaleFactors;

// Probabilities (libvpx's FRAME_CONTEXT)
typedef struct Vp9FrameContext {
    uint8_t y_mode_prob[4][9];
    uint8_t uv_mode_prob[10][9];
    uint8_t partition_prob[16][3];
    Vp9CoefProbs coef_probs[4];
    uint8_t switchable_interp_prob[4][2];
    uint8_t inter_mode_probs[7][3];
    uint8_t intra_inter_prob[4];
    uint8_t comp_inter_prob[5];
    uint8_t single_ref_prob[5][2];
    uint8_t comp_ref_prob[5];
    uint8_t tx_p8x8[2][1], tx_p16x16[2][2], tx_p32x32[2][3];
    uint8_t skip_probs[3];
    Vp9MvProbs mv;
    bool initialized;
} Vp9FrameContext;

typedef struct Vp9MvComponentCounts {
    uint32_t sign[2], classes[11], class0[2], bits[10][2], class0_fp[2][4], fp[4], class0_hp[2], hp[2];
} Vp9MvComponentCounts;

// Symbol counts for backward adaptation (libvpx's FRAME_COUNTS)
typedef struct Vp9Counts {
    uint32_t y_mode[4][10];
    uint32_t uv_mode[10][10];
    uint32_t partition[16][4];
    uint32_t coef[4][2][2][6][6][4]; // zero, one, more, end of block
    uint32_t eob_branch[4][2][2][6][6];
    uint32_t switchable_interp[4][3];
    uint32_t inter_mode[7][4];
    uint32_t intra_inter[4][2];
    uint32_t comp_inter[5][2];
    uint32_t single_ref[5][2][2];
    uint32_t comp_ref[5][2];
    uint32_t tx_p8x8[2][2], tx_p16x16[2][3], tx_p32x32[2][4];
    uint32_t skip[3][2];
    uint32_t mv_joints[4];
    Vp9MvComponentCounts mv_comps[2];
} Vp9Counts;

// Where the loop filter goes in one 64x64 superblock: a bit per 8x8 block
// (4x4 in chroma) whose left or top edge is filtered, by filter size.
typedef struct Vp9LoopFilterMask {
    uint64_t left_y[4], above_y[4], int_4x4_y;
    uint16_t left_uv[4], above_uv[4], int_4x4_uv;
    uint8_t lfl_y[64]; // filter level of each 8x8 block
} Vp9LoopFilterMask;

typedef struct Vp9BoolDecoder {
    const uint8_t *p, *end;
    uint64_t value; // the next bits, the current window in the top byte
    int count;      // valid bits below the top byte
    uint32_t range;
} Vp9BoolDecoder;

typedef struct Vp9Decoder Vp9Decoder;

// A thread decoding tiles or filtering rows, with its own scratch buffers
// and symbol counts (summed after the frame). Worker 0 is the caller.
typedef struct Vp9Worker {
    Vp9Decoder *d;
    HANDLE thread, go, idle;
    int32_t *dqcoeff; // one transform block's coefficients, 32x32, zero between uses
    uint8_t *mc_buf;  // reference pixels with the picture's edges extended
    Vp9Counts counts;
} Vp9Worker;

// One tile's decoding state (libvpx's MACROBLOCKD and TileWorkerData)
typedef struct Vp9Tile {
    Vp9Decoder *d;
    Vp9BoolDecoder bd;
    Vp9Counts *counts; // NULL in frames that don't adapt probabilities
    int mi_row_start, mi_row_end, mi_col_start, mi_col_end;
    bool corrupted;

    // The block being decoded
    Vp9ModeInfo **mi; // its position in the grid
    Vp9ModeInfo *above_mi, *left_mi;
    int mi_row, mi_col;
    int mb_to_left_edge, mb_to_right_edge, mb_to_top_edge, mb_to_bottom_edge; // eighth pixels, <= 0 left/top
    int max_blocks_wide, max_blocks_high; // 4x4 blocks inside the picture, 0 if all
    int bmode_blocks_wl, bmode_blocks_hl;
    struct {
        int n4_w, n4_h, n4_wl, n4_hl; // block size in 4x4 units
        int ss_x, ss_y;
        uint8_t *dst; // the block in the frame being decoded
        int stride;
        uint8_t *above_context, *left_context;
        const int16_t *seg_dequant; // [segment][dc, ac]
    } plane[3];
    uint8_t left_context[3][16];
    uint8_t left_seg_context[8];
    int32_t *dqcoeff;       // one transform block's coefficients, 32x32, zero between uses
    uint8_t *mc_buf;        // reference pixels with the picture's edges extended
} Vp9Tile;

struct Vp9Decoder {
    Vp9Frame frames[VP9_POOL];
    int ref_map[8];   // frame in each reference slot, -1 if none
    int cur;          // frame being decoded
    int prev_frame;   // the last decoded frame, for motion vector candidates
    int shown;        // the last frame output

    // Stream state carried between frames
    int profile, bit_depth, ss_x, ss_y, color_space;
    bool full_range;
    bool have_key; // a key or intra-only frame was decoded since the last reset
    const char *error; // why the last frame couldn't be decoded
    Vp9FrameContext frame_contexts[4];
    int8_t lf_ref_deltas[4], lf_mode_deltas[2];
    int lf_last_sharpness;
    struct {
        bool enabled, update_map, update_data, temporal_update, abs_delta;
        uint8_t tree_probs[7], pred_probs[3];
        uint8_t feature_mask[8];
        int16_t feature_data[8][4];
    } seg;
    uint8_t *seg_map[2]; // current, last: per mi
    int seg_map_cur;
    int last_width, last_height;
    bool last_show_frame, last_key, last_intra_only;

    // The frame being decoded: uncompressed header
    bool key, show_frame, error_res, intra_only, refresh_ctx, parallel, allow_hp, lossless;
    int reset_ctx, refresh_flags, ctx_idx, interp_filter;
    int width, height;
    int ref_slot[3];
    int sign_bias[4];
    int lf_level, lf_sharpness;
    bool lf_delta_enabled;
    int base_q, dq_y_dc, dq_uv_dc, dq_uv_ac;
    int tile_cols_log2, tile_rows_log2;
    // compressed header
    int tx_mode, reference_mode, comp_fixed_ref, comp_var_ref[2];
    Vp9FrameContext fc;
    Vp9Counts counts;
    bool use_prev_frame_mvs;
    struct {
        Vp9Frame *buf;
        Vp9ScaleFactors sf;
    } refs[3];
    int16_t y_dequant[8][2], uv_dequant[8][2];
    // loop filter
    uint8_t lf_lim[64], lf_mblim[64], lf_hev_thr[64];
    uint8_t lf_lvl[8][4][2]; // [segment][reference][mode is not ZEROMV]

    // Per-frame arrays, sized by the frame
    int mi_rows, mi_cols, sb_rows, sb_cols, mi_alloc_rows, mi_alloc_cols;
    Vp9ModeInfo *mi;
    Vp9ModeInfo **mi_grid; // mi_rows x mi_cols
    uint8_t *above_context[3]; // per 4x4 column
    uint8_t *above_seg_context; // per mi column
    Vp9LoopFilterMask *lfm; // per superblock

    // Threads: tile columns decode in parallel, then superblock rows filter
    // in a wavefront, each a superblock behind the row above.
    int threads, worker_slots;
    Vp9Worker *workers;
    volatile bool quit;
    void (*job)(Vp9Decoder *d, int index, Vp9Worker *w);
    int job_count;
    volatile LONG next_job;
    Vp9Tile tiles[VP9_MAX_TILE_COLS];
    struct {
        const uint8_t *data;
        size_t size;
    } tile_data[4][VP9_MAX_TILE_COLS];
    int tile_row;
    volatile LONG *lf_progress; // superblocks filtered in each row
    int lf_progress_rows;

    struct {
        uint32_t frames, keys, intra_only, hidden, shown_again, error_res, switchable, compound, scaled;
        uint32_t lossless, segmented, tx_select, high_mv, refresh_ctx, parallel, bad;
        int max_tile_cols, max_tile_rows;
    } stats;
};

static inline int vp9_abs(int x)
{
    return x < 0 ? -x : x;
}

// ---------------------------------------------------------------------------
// The boolean decoder (9.2): libvpx's vpx_reader. Past the end of its data
// it reads zeros; count then stays far above 64 until those run out.

static inline void vp9_bool_fill(Vp9BoolDecoder *b)
{
    for (int shift = 48 - b->count; shift >= 0; shift -= 8) {
        if (b->p >= b->end) {
            b->count += 0x40000000;
            return;
        }
        b->value |= (uint64_t)*b->p++ << shift;
        b->count += 8;
    }
}

static inline int vp9_bool_get(Vp9BoolDecoder *b, int prob)
{
    uint32_t split = (b->range * (uint32_t)prob + (256 - (uint32_t)prob)) >> 8;
    if (b->count < 0)
        vp9_bool_fill(b);
    uint64_t big = (uint64_t)split << 56;
    int bit = b->value >= big;
    if (bit) {
        b->range -= split;
        b->value -= big;
    } else {
        b->range = split;
    }
    int shift = __builtin_clz(b->range) - 24;
    b->range <<= shift;
    b->value <<= shift;
    b->count -= shift;
    return bit;
}

// False if the marker bit, which must be zero, isn't.
static inline bool vp9_bool_init(Vp9BoolDecoder *b, const uint8_t *p, size_t n)
{
    b->p = p;
    b->end = p + n;
    b->value = 0;
    b->count = -8;
    b->range = 255;
    vp9_bool_fill(b);
    return vp9_bool_get(b, 128) == 0;
}

static inline int vp9_bool_literal(Vp9BoolDecoder *b, int bits)
{
    int v = 0;
    while (bits-- > 0)
        v = (v << 1) | vp9_bool_get(b, 128);
    return v;
}

static inline int vp9_bool_tree(Vp9BoolDecoder *b, const int8_t *tree, const uint8_t *probs)
{
    int i = 0;
    while ((i = tree[i + vp9_bool_get(b, probs[i >> 1])]) > 0)
        ;
    return -i;
}

// Bits were read past the end of the data.
static inline bool vp9_bool_error(const Vp9BoolDecoder *b)
{
    return b->count > 64 && b->count < 0x40000000;
}

// Cycle counts by stage, for profiling builds (-DVP9_PROFILE)
#ifdef VP9_PROFILE
enum { PROF_MODES, PROF_TOKENS, PROF_INTRA, PROF_ITX, PROF_INTER, PROF_LF, PROF_TILES, PROF_MC, PROF_BORDER, PROF_COUNT };
extern uint64_t vp9_prof[PROF_COUNT];
#define PROF_BEGIN() uint64_t prof_t0_ = __builtin_ia32_rdtsc()
#define PROF_END(i) (vp9_prof[i] += __builtin_ia32_rdtsc() - prof_t0_)
#else
#define PROF_BEGIN() ((void)0)
#define PROF_END(i) ((void)0)
#endif

// vp9_block.c
void vp9_init_tables(void); // once per process, before decoding
extern bool vp9_ssse3;      // the CPU has SSSE3 (set by vp9_init_tables)
void vp9_decode_tile(Vp9Tile *t);
extern uint8_t vp9_pareto_full[255][8];

// vp9_recon.c
void vp9_predict_intra(Vp9Tile *t, int plane, int tx_size, int mode, int col, int row, uint8_t *dst, int stride);
void vp9_inverse_transform(Vp9Tile *t, int plane, int tx_type, int tx_size, uint8_t *dst, int stride, int eob);
void vp9_predict_inter(Vp9Tile *t, int mi_row, int mi_col);

// vp9_lf.c
void vp9_lf_frame_init(Vp9Decoder *d);
void vp9_lf_build_mask(Vp9Decoder *d, const Vp9ModeInfo *mi, int mi_row, int mi_col, int bw, int bh);
void vp9_lf_sb(Vp9Decoder *d, int mi_row, int mi_col); // one superblock, after those above and left
