// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpeg4.c - MPEG-4 Part 2 video decoder. See mpeg4.h.
//
// What follows was measured on Windows' MPEG-4 decoder (its MP4V transform,
// post-processing off) with hand-built streams; tools/mp4vprobe has the probes
// and its README the method. In short:
//
// Headers: visual object sequence (B0: profile and level), visual object (B5),
// video object (00-1F), video object layer (20-2F: as the probes' mp4vlib.py
// writes it), group of VOPs (B3), user data (B2: DivX's "...p" means packed
// B frames), VOP (B6: type, modulo time base, increment, coded, rounding for
// P, intra_dc_vlc_thr, quant, f_codes).
//
// Intra blocks: the DC by its size code and difference (or, at a quant from the
// intra_dc_vlc_thr threshold up, the quant before this macroblock's dquant,
// with the coefficients as position 0's level), predicted from the left or the
// above block by the gradient of their DCs (1024 where there's none), as
// F / dc_scaler rounded half away from zero; with ac_pred_flag the first column
// (from the left) or row (from above) of levels comes from that block, scaled
// by its quant over this one (rounded the same), and the scan is column-first or
// row-first instead of zigzag. Inter blocks: coefficients from position 0.
// Coefficient codes: (last, run, level) and an escape (+LMAX, +RMAX+1, or fixed
// length). H.263 dequantisation (odd q: q (2|L|+1), even one less), or MPEG's
// (intra 2 L W q / 16, inter (2 L + sign) W q / 16, toward zero) with mismatch
// control; coefficients clipped to [-2048, 2047]. The inverse DCT is the exact
// one, rounded (Windows' own is a fixed-point one that differs by 1 now and then).
//
// P macroblocks: not_coded, mcbpc, cbpy (inter: 15 minus the code's value),
// dquant (-1 -2 +1 +2), one or four vectors: per component the median of the
// left, above and above-right blocks' vectors (one outside counts 0, two
// outside take the third), plus the difference (f_code - 1 residual bits),
// wrapped into [-32 s, 32 s). Half-pel: averages rounding up less the VOP's
// rounding type. Chroma: one vector (m >> 1) | (m & 1); four: the sum s,
// 2 (|s| >> 4) + R[|s| & 15]. Quarter-pel: the 8-tap (-1 3 -6 20 20 -6 3 -1)/32
// half samples, taps mirrored inside the block's (n+1)^2 area, horizontally first
// to the quarter position then vertically the same; one-vector macroblocks as one
// 16x16 block; chroma from each vector halved toward zero.
//
// B macroblocks: none where the next anchor's was skipped; modb ('1' direct
// with nothing more, '01' type, '00' type and cbpb), type (direct, interpolated,
// backward, forward), dbquant (0 -2 +2), vectors predicted from the last of their
// direction in the row; direct: the next anchor's block vectors V scaled,
// f = TRB V / TRD + d, b = d ? f - V : (TRB - TRD) V / TRD, as four 8x8 blocks.
//
// Interlaced (tools/mp4vprobe/il_check.py): top_field_first and
// alternate_vertical_scan_flag after intra_dc_vlc_thr (the flag puts every block
// in the column-first scan); dct_type after cbpy and dquant (inter: if anything
// is coded), and with it a macroblock's luma blocks 0/1 are its top field's rows,
// 2/3 its bottom field's. P: field_prediction (one-vector macroblocks), the two
// fields' reference fields, two field vectors predicted from (px, py / 2 toward
// zero); kept for the neighbours ((x0 + x1) >> 1 | (x0 + x1) & 1, y0 + y1). Each
// field 16x8 from its reference field, read from the reference padded as a frame;
// chroma per field as a one-vector macroblock's (quarter samples: x / 2 toward
// zero, y >> 1, then so). B: field_prediction (not direct), the reference fields
// of each direction used, field vectors predicted from the row's predictor (its
// vertical halved) or, after field vectors in the row, from those, top from top;
// the row's predictor then the top one with its vertical doubled. Field direct
// mode (the co-located macroblock field-predicted): per field f, its co-located
// field vector V (to field s of the past anchor) scaled by field times TRB = 2 trb
// + o(f) - o(s), TRD = 2 trd + o(f) - o(s) (o: the field's place in time),
// horizontally as frame direct mode, vertically in frame units (2 V and the delta)
// then >> 1; forward from field s of the past anchor, backward from field f.
//
// Global motion compensation (tools/mp4vprobe/gmc_check.py): the layer's
// warping points (1-3), accuracy (1/s, s = 2 << it); an S VOP is a P VOP with
// rounding, the points' codes after the interlaced fields (per point du, dv: a
// dmv_length code, the value as a DC difference's, a marker), and mcsel after
// mcbpc in one-vector inter macroblocks. Skipped and mcsel macroblocks are
// predicted from the warped reference: one point a translation by (du, dv) half
// samples; two and three the affine warp through the points (1 and 2 relative to
// 0) and virtual points at W' and H' (the powers of 2 from W and H), each sample's
// position (a + d/2) >> log2 d; chroma at its samples' centres (one point: the
// luma displacement's (x >> 1) | (x & 1)); bilinear at 1/s with rounding. Such a
// macroblock's vector, for the neighbours and for direct mode in the B frames
// after it (to which it is no skip): the mean displacement of its luma samples,
// halves away from zero, clamped to the f_code range.
//
// The picture edges repeat outward for vectors pointing out of it, from the
// decoded macroblocks (past the picture's size where it isn't a multiple of 16).
//
// Video packets: stuffing to the byte, the resync marker (I 17 bits, P 16 +
// f_code, B 16 + the larger f_code), macroblock_number, quant_scale,
// header_extension_code (time, type, intra_dc_vlc_thr, f_codes); no prediction
// reaches into another packet. Data partitioning (I and P VOPs; B VOPs as
// usual): per packet, every macroblock's first part (I: mcbpc, dquant, DC
// differences; P: not_coded, mcbpc, vectors), the DC marker (110 1011 0000 0000
// 0001) or the motion marker (1 1111 0000 0000 0001), every second part (I:
// ac_pred_flag, cbpy; P: ac_pred_flag if intra, cbpy, dquant, intra DC
// differences), then the coefficients; with reversible_vlc in the reversible
// tables (mp4v_rvlc_*: one set of codewords, an intra and an inter meaning; the
// sign follows; escape 00001, last, run (6), marker, |level| (11), marker, 0000,
// sign).
#include "mpeg4.h"
#include "mpeg4_tables.h"

#define MAX_DIM 4096
#define FRAMES 6        // two anchors, a B frame, and room for what's waiting to go out
#define MAX_OUT 4
#define MAX_PTS 16
#define ESCAPE -2       // a coefficient table's escape entry
#define LUT_BITS 13
#define RLUT_BITS 15     // the reversible codes are up to 15 bits
#define DC_MARKER 0x6b001u     // data partitioning: 19 bits after an I packet's first part
#define MOTION_MARKER 0x1f001u // 17 bits after a P packet's first part
#define NO_DC 0x7fffffff

typedef struct Bits {
    const uint8_t *p;
    size_t size;  // bytes
    size_t pos;   // bits read
    bool over;
} Bits;

static uint32_t peek(Bits *b, int n) // n <= 25
{
    size_t byte = b->pos >> 3;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v = v << 8 | (byte + i < b->size ? b->p[byte + i] : 0);
    return (v << (b->pos & 7)) >> (32 - n);
}

static void skip(Bits *b, int n)
{
    b->pos += (size_t)n;
    if (b->pos > b->size * 8)
        b->over = true;
}

static uint32_t get(Bits *b, int n)
{
    if (!n)
        return 0;
    uint32_t v = peek(b, n);
    skip(b, n);
    return v;
}

static bool get1(Bits *b)
{
    return get(b, 1) != 0;
}

static size_t bits_left(const Bits *b)
{
    return b->pos < b->size * 8 ? b->size * 8 - b->pos : 0;
}

// A code table as a lookup of LUT_BITS: value, and length (0: not a code)
typedef struct Lut {
    int16_t value[1 << LUT_BITS];
    uint8_t len[1 << LUT_BITS];
} Lut;

static void lut_build(Lut *l, const Mp4vCode *codes, int n, bool escape)
{
    memset(l->len, 0, sizeof(l->len));
    for (int i = 0; i <= n; i++) {
        uint32_t code;
        int len, value;
        if (i == n) {
            if (!escape)
                break;
            code = 3, len = 7, value = ESCAPE; // 0000011
        } else {
            code = codes[i].code, len = codes[i].len, value = codes[i].value;
        }
        uint32_t first = code << (LUT_BITS - len), count = 1u << (LUT_BITS - len);
        for (uint32_t k = 0; k < count; k++) {
            l->value[first + k] = (int16_t)value;
            l->len[first + k] = (uint8_t)len;
        }
    }
}

// -1 if no code
static int lut_read(Bits *b, const Lut *l, int *value)
{
    uint32_t i = peek(b, LUT_BITS);
    if (!l->len[i])
        return -1;
    skip(b, l->len[i]);
    *value = l->value[i];
    return 0;
}

// The reversible tables: their codes (and the escape 00001) in a lookup of RLUT_BITS
typedef struct RLut {
    int16_t value[1 << RLUT_BITS];
    uint8_t len[1 << RLUT_BITS];
} RLut;

static void rlut_build(RLut *l, const Mp4vCode *codes, int n)
{
    memset(l->len, 0, sizeof(l->len));
    for (int i = 0; i <= n; i++) {
        uint32_t code = i < n ? codes[i].code : 1, len = i < n ? codes[i].len : 5;
        int value = i < n ? codes[i].value : ESCAPE;
        uint32_t first = code << (RLUT_BITS - len), count = 1u << (RLUT_BITS - len);
        for (uint32_t k = 0; k < count; k++) {
            l->value[first + k] = (int16_t)value;
            l->len[first + k] = (uint8_t)len;
        }
    }
}

typedef struct Tables {
    Lut mcbpc_i, mcbpc_p, cbpy, mvd, dc_luma, dc_chroma, intra, inter;
    RLut rvlc[2]; // [intra]
    uint8_t lmax[2][2][64]; // [intra][last][run]
    uint8_t rmax[2][2][128]; // [intra][last][level] (+1: 0 if none)
} Tables;

static Tables *volatile g_tables;

static Tables *tables(void)
{
    if (g_tables)
        return g_tables;
    Tables *t = rt_alloc(sizeof(Tables));
    if (!t)
        return NULL;
    lut_build(&t->mcbpc_i, mp4v_mcbpc_i, (int)RT_COUNTOF(mp4v_mcbpc_i), false);
    lut_build(&t->mcbpc_p, mp4v_mcbpc_p, (int)RT_COUNTOF(mp4v_mcbpc_p), false);
    lut_build(&t->cbpy, mp4v_cbpy, (int)RT_COUNTOF(mp4v_cbpy), false);
    lut_build(&t->mvd, mp4v_mvd, (int)RT_COUNTOF(mp4v_mvd), false);
    lut_build(&t->dc_luma, mp4v_dc_luma, (int)RT_COUNTOF(mp4v_dc_luma), false);
    lut_build(&t->dc_chroma, mp4v_dc_chroma, (int)RT_COUNTOF(mp4v_dc_chroma), false);
    lut_build(&t->intra, mp4v_tcoef_intra, (int)RT_COUNTOF(mp4v_tcoef_intra), true);
    lut_build(&t->inter, mp4v_tcoef_inter, (int)RT_COUNTOF(mp4v_tcoef_inter), true);
    rlut_build(&t->rvlc[0], mp4v_rvlc_inter, (int)RT_COUNTOF(mp4v_rvlc_inter));
    rlut_build(&t->rvlc[1], mp4v_rvlc_intra, (int)RT_COUNTOF(mp4v_rvlc_intra));
    for (int intra = 0; intra < 2; intra++) {
        const Mp4vCode *c = intra ? mp4v_tcoef_intra : mp4v_tcoef_inter;
        int n = intra ? (int)RT_COUNTOF(mp4v_tcoef_intra) : (int)RT_COUNTOF(mp4v_tcoef_inter);
        for (int i = 0; i < n; i++) {
            int last = c[i].value >> 12, run = c[i].value >> 6 & 63, level = c[i].value & 63;
            if (level > t->lmax[intra][last][run])
                t->lmax[intra][last][run] = (uint8_t)level;
            if (run + 1 > t->rmax[intra][last][level])
                t->rmax[intra][last][level] = (uint8_t)(run + 1);
        }
    }
    if (InterlockedCompareExchangePointer((void *volatile *)&g_tables, t, NULL)) // another thread was first
        rt_free(t);
    return g_tables;
}

// ---------------------------------------------------------------------------
// Frames and per-macroblock state

typedef struct MbInfo {
    uint8_t kind;        // 0 skipped, 1 inter (one vector), 2 four vectors, 3 intra
    int16_t mv[4][2];    // block vectors (half or quarter samples)
    uint8_t field;       // interlaced: field-predicted (kind 1), with
    uint8_t fsel[2];     // each field's reference field
    int16_t fmv[2][2];   // and vector
} MbInfo;

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3];
    int stride[3];
    int type;
    bool damaged;
    int64_t time;        // in ticks: for direct mode
    MbInfo *mb;          // an anchor's macroblocks, for the B frames after it
    bool ref, queued;    // an anchor in use; waiting to be output
} Frame;

typedef struct DpMb {      // data partitioning: a macroblock's first and second parts, until its third
    uint8_t mtype, cbpc, cbpy, qp;
    bool skip, ac_pred, dc_sep;
    int16_t dc[6];
} DpMb;

typedef struct PredBlock { // what an intra block leaves for the ones after it
    int16_t dc;            // its DC coefficient F
    int16_t row[8], col[8]; // its first row's and column's levels (index 1-7)
    uint8_t qp;
    uint32_t stamp;        // the VOP (and video packet) it belongs to; else not there
} PredBlock;

struct Mp4vDecoder {
    Tables *t;
    Mp4vInfo info;
    char unsupported[120];
    bool have_vol;
    // the layer
    int verid, time_bits, fixed_inc;
    bool low_delay, interlaced, quarter, resync, mpeg_quant, partitioned, reversible;
    bool use_rvlc;        // this VOP's coefficients in the reversible tables
    bool tff, alt_scan;   // interlaced: top_field_first, alternate_vertical_scan_flag
    bool gmc;             // the layer's sprite_enable is GMC
    int warp_points, warp_acc;
    struct {              // the S VOP's warp (see gmc_setup)
        int s, ls, sh, csh;
        int64_t i0, j0, ax, bx, ay, by, ccx, ccy;
    } g;
    bool field_dct;       // the macroblock's dct_type
    uint8_t intra_w[64], inter_w[64]; // raster
    int w, h, mbw, mbh, mb_bits;
    // VOP timing (ticks): as decoded order goes
    int64_t time_base, last_time_base, last_anchor_time, anchor_gap;
    // frames
    Frame frames[FRAMES];
    int past, future;     // anchors, -1 if none
    int queue[MAX_OUT], nqueue, pending; // display order; the anchor not yet output
    int placeholders;     // packets of k VOPs (DivX's packed B frames) owe k - 1 empty VOPs after them, standing in
    bool need_key;
    // the timestamps of the VOPs decoded and not yet out, and of DivX's placeholders: each frame out takes the earliest
    int64_t pts_pool[MAX_PTS];
    int npts;
    // the VOP being decoded
    int type, qp, fcode_f, fcode_b, rounding, dc_thr;
    int64_t time;
    Frame *cur;
    MbInfo *mb;           // its macroblocks
    uint32_t *packet;     // per macroblock: the stamp of the VOP and video packet it belongs to
    PredBlock *pred[3];   // luma 2mbw x 2mbh, chroma mbw x mbh
    DpMb *dp;             // data partitioning, per macroblock
    uint32_t stamp;
    int damaged_mbs;
    int16_t blk[64];
    uint8_t scratch[2][24 * 24];
    int last_packet_vops;
};

static int div_round(int a, int b)
{
    int q = (abs(a) + b / 2) / b;
    return a >= 0 ? q : -q;
}

static int div_trunc(int a, int b)
{
    return a / b; // C division truncates toward zero
}

static int dc_scaler(int qp, bool chroma)
{
    if (chroma)
        return qp <= 4 ? 8 : qp <= 24 ? (qp + 13) / 2 : qp - 6;
    return qp <= 4 ? 8 : qp <= 8 ? 2 * qp : qp <= 24 ? qp + 8 : 2 * qp - 16;
}

static void unsupported(Mp4vDecoder *d, const char *why)
{
    if (!d->unsupported[0])
        rt_strcpy(d->unsupported, sizeof(d->unsupported), why);
}

static void frame_free(Frame *f)
{
    rt_free(f->mem);
    rt_free(f->mb);
    memset(f, 0, sizeof(*f));
}

static bool frame_alloc(Mp4vDecoder *d, Frame *f)
{
    int W = d->mbw * 16, H = d->mbh * 16;
    if (f->mem && f->stride[0] == W && f->mb)
        return true;
    frame_free(f);
    f->mem = rt_alloc((size_t)W * H * 3 / 2);
    f->mb = rt_alloc((size_t)d->mbw * d->mbh * sizeof(MbInfo));
    if (!f->mem || !f->mb) {
        frame_free(f);
        return false;
    }
    f->plane[0] = f->mem;
    f->plane[1] = f->mem + (size_t)W * H;
    f->plane[2] = f->plane[1] + (size_t)(W / 2) * (H / 2);
    f->stride[0] = W;
    f->stride[1] = f->stride[2] = W / 2;
    return true;
}

static void free_state(Mp4vDecoder *d)
{
    for (int i = 0; i < FRAMES; i++)
        frame_free(&d->frames[i]);
    rt_free(d->packet);
    rt_free(d->dp);
    d->dp = NULL;
    for (int i = 0; i < 3; i++)
        rt_free(d->pred[i]);
    d->packet = NULL;
    memset(d->pred, 0, sizeof(d->pred));
}

static bool alloc_state(Mp4vDecoder *d)
{
    free_state(d);
    size_t n = (size_t)d->mbw * d->mbh;
    d->packet = rt_alloc(n * sizeof(uint32_t));
    d->pred[0] = rt_alloc(4 * n * sizeof(PredBlock));
    d->pred[1] = rt_alloc(n * sizeof(PredBlock));
    d->pred[2] = rt_alloc(n * sizeof(PredBlock));
    d->dp = rt_alloc(n * sizeof(DpMb));
    d->past = d->future = d->pending = -1;
    d->nqueue = 0;
    return d->packet && d->pred[0] && d->pred[1] && d->pred[2] && d->dp;
}

// ---------------------------------------------------------------------------
// Headers

static void read_matrix(Bits *b, uint8_t *w)
{
    int last = 8;
    for (int i = 0; i < 64; i++) {
        int v = (int)get(b, 8);
        if (!v) { // the rest repeat the last one
            for (int j = i; j < 64; j++)
                w[mp4v_zigzag[j]] = (uint8_t)last;
            return;
        }
        w[mp4v_zigzag[i]] = (uint8_t)v;
        last = v;
    }
}

static void parse_vol(Mp4vDecoder *d, Bits *b)
{
    get(b, 1); // random_accessible_vol
    int vot = (int)get(b, 8);
    if (vot == 0x12) {
        unsupported(d, "MPEG-4 fine granularity scalable video");
        return;
    }
    d->verid = 1;
    if (get1(b)) {
        d->verid = (int)get(b, 4);
        get(b, 3);
    }
    int ar = (int)get(b, 4);
    static const int pars[6][2] = { { 1, 1 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 } };
    if (ar == 15) {
        d->info.par_num = (int)get(b, 8);
        d->info.par_den = (int)get(b, 8);
    } else if (ar < 6) {
        d->info.par_num = pars[ar][0];
        d->info.par_den = pars[ar][1];
    }
    if (!d->info.par_num || !d->info.par_den)
        d->info.par_num = d->info.par_den = 1;
    d->low_delay = false;
    if (get1(b)) { // vol_control_parameters
        get(b, 2); // chroma_format
        d->low_delay = get1(b);
        if (get1(b)) // vbv_parameters
            skip(b, 15 + 1 + 15 + 1 + 15 + 1 + 3 + 11 + 1 + 15 + 1);
    }
    int shape = (int)get(b, 2);
    if (shape) {
        unsupported(d, "MPEG-4 video of shapes other than rectangles");
        return;
    }
    get(b, 1);
    int res = (int)get(b, 16);
    get(b, 1);
    if (!res) {
        unsupported(d, "MPEG-4 video with no time resolution");
        return;
    }
    d->info.time_resolution = res;
    d->time_bits = 1;
    while ((1 << d->time_bits) < res)
        d->time_bits++;
    d->fixed_inc = 0;
    if (get1(b))
        d->fixed_inc = (int)get(b, d->time_bits);
    d->info.fixed_increment = d->fixed_inc;
    get(b, 1);
    int w = (int)get(b, 13);
    get(b, 1);
    int h = (int)get(b, 13);
    get(b, 1);
    d->interlaced = get1(b);
    bool obmc_disable = get1(b);
    int sprite = (int)get(b, d->verid == 1 ? 1 : 2);
    bool brightness = false;
    if (sprite == 1 || sprite == 2) { // GMC (2): its warping points; a static sprite (1) is refused below
        if (sprite == 1)
            skip(b, 13 + 1 + 13 + 1 + 13 + 1 + 13 + 1); // its size and place
        d->warp_points = (int)get(b, 6);
        d->warp_acc = (int)get(b, 2);
        brightness = get1(b);
        if (sprite == 1)
            get(b, 1); // low_latency_sprite_enable
    }
    if (get1(b)) { // not_8_bit
        unsupported(d, "MPEG-4 video of other than 8 bits");
        return;
    }
    d->mpeg_quant = get1(b);
    memcpy(d->intra_w, mp4v_default_intra, 64);
    memcpy(d->inter_w, mp4v_default_inter, 64);
    if (d->mpeg_quant) {
        if (get1(b))
            read_matrix(b, d->intra_w);
        if (get1(b))
            read_matrix(b, d->inter_w);
    }
    d->quarter = d->verid != 1 && get1(b);
    bool complexity_disable = get1(b);
    d->resync = !get1(b);
    bool partitioned = get1(b), reversible = partitioned && get1(b);
    bool newpred = false, reduced = false;
    if (d->verid != 1) {
        newpred = get1(b);
        if (!newpred)
            reduced = get1(b);
    }
    bool scalable = !newpred && get1(b);
    if (b->over || w < 16 || h < 16 || w > MAX_DIM || h > MAX_DIM)
        unsupported(d, "a damaged or outsized MPEG-4 video object layer header");
    else if (d->interlaced && partitioned)
        unsupported(d, "interlaced MPEG-4 video with data partitioning");
    else if (!obmc_disable)
        unsupported(d, "MPEG-4 video with overlapped motion compensation");
    else if (sprite == 1 || sprite == 3)
        unsupported(d, "MPEG-4 sprite video");
    else if (sprite == 2 && (d->warp_points > 3 || brightness))
        unsupported(d, "MPEG-4 global motion compensation with more than 3 points or brightness changes");
    else if (sprite == 2 && (d->interlaced || partitioned))
        unsupported(d, "MPEG-4 global motion compensation with interlacing or data partitioning");
    else if (!complexity_disable)
        unsupported(d, "MPEG-4 video with complexity estimation headers");
    else if (newpred || reduced || scalable)
        unsupported(d, "MPEG-4 video with newpred, reduced resolution or scalability");
    if (d->unsupported[0])
        return;
    bool resize = !d->have_vol || w != d->w || h != d->h;
    d->w = w;
    d->h = h;
    d->mbw = (w + 15) / 16;
    d->mbh = (h + 15) / 16;
    d->mb_bits = 1;
    while ((1 << d->mb_bits) < d->mbw * d->mbh)
        d->mb_bits++;
    d->info.width = w;
    d->info.height = h;
    d->info.quarter = d->quarter;
    d->info.mpeg_quant = d->mpeg_quant;
    d->info.interlaced = d->interlaced;
    d->gmc = d->info.gmc = sprite == 2;
    d->partitioned = d->info.partitioned = partitioned;
    d->reversible = d->info.reversible = reversible;
    if (resize && !alloc_state(d))
        unsupported(d, "out of memory");
    d->have_vol = !d->unsupported[0];
}

// User data: DivX's "DivX503b1393p" (a build, then 'p' for packed B frames)
static void parse_user(Mp4vDecoder *d, const uint8_t *p, size_t n)
{
    if (n >= 5 && !memcmp(p, "DivX", 4)) {
        size_t e = 4;
        while (e < n && p[e] && !(e + 2 < n && !p[e] && !p[e + 1]))
            e++;
        if (e > 4 && p[e - 1] == 'p')
            d->info.packed = true;
    }
}

// ---------------------------------------------------------------------------
// Inverse DCT: the exact one in doubles, rounded

static double g_cos[8][8]; // [x][u]: C(u) / 2 cos((2x + 1) u pi / 16)

static void idct_init(void)
{
    if (g_cos[0][0] != 0)
        return;
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            g_cos[x][u] = (u ? 1.0 : rt_sqrt(0.5)) / 2 * rt_cos((2 * x + 1) * u * RT_PI / 16);
}

// blk (raster) to pixels: intra values written to out (clipped), else added to out
static void idct_put(const int16_t *blk, uint8_t *out, int stride, bool add)
{
    bool dc_only = true;
    for (int i = 1; i < 64 && dc_only; i++)
        dc_only = !blk[i];
    if (dc_only) {
        int v = (blk[0] + 4) >> 3; // floor(F / 8 + 1/2): exact for the DC alone
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) {
                int p = add ? out[y * stride + x] + v : v;
                out[y * stride + x] = (uint8_t)RT_CLAMP(p, 0, 255);
            }
        return;
    }
    double tmp[8][8]; // rows transformed: [v][x]
    for (int v = 0; v < 8; v++) {
        const int16_t *r = blk + 8 * v;
        bool zero = true;
        for (int u = 0; u < 8 && zero; u++)
            zero = !r[u];
        for (int x = 0; x < 8; x++) {
            double s = 0;
            if (!zero)
                for (int u = 0; u < 8; u++)
                    s += g_cos[x][u] * r[u];
            tmp[v][x] = s;
        }
    }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++) {
            double s = 0;
            for (int v = 0; v < 8; v++)
                s += g_cos[y][v] * tmp[v][x];
            int r = (int)(s + 0.5 + 1e-9 + 4096.0) - 4096; // floor(s + 0.5) for |s| < 4096: exact halves up (a hair over .5 for doubles that land a hair under)
            int p = add ? out[y * stride + x] + r : r;
            out[y * stride + x] = (uint8_t)RT_CLAMP(p, 0, 255);
        }
}

// ---------------------------------------------------------------------------
// Coefficients

// One event in the reversible tables.
static bool read_event_rvlc(Mp4vDecoder *d, Bits *b, int intra, int *last, int *run, int *level)
{
    const RLut *l = &d->t->rvlc[intra];
    uint32_t i = peek(b, RLUT_BITS);
    if (!l->len[i])
        return false;
    skip(b, l->len[i]);
    int v = l->value[i];
    if (v == ESCAPE) {
        *last = get1(b);
        *run = (int)get(b, 6);
        get(b, 1);
        int lv = (int)get(b, 11);
        get(b, 1);
        if (get(b, 4) || !lv) // 0000, the escape again
            return false;
        *level = get1(b) ? -lv : lv;
        return true;
    }
    *last = v >> 12, *run = v >> 6 & 63, *level = v & 63;
    if (get1(b))
        *level = -*level;
    return true;
}

// One (last, run, level) event; false on a broken code.
static bool read_event(Mp4vDecoder *d, Bits *b, int intra, int *last, int *run, int *level)
{
    if (d->use_rvlc)
        return read_event_rvlc(d, b, intra, last, run, level);
    const Lut *l = intra ? &d->t->intra : &d->t->inter;
    int v;
    if (lut_read(b, l, &v) < 0)
        return false;
    if (v != ESCAPE) {
        *last = v >> 12, *run = v >> 6 & 63, *level = v & 63;
    } else if (!get1(b)) { // escape: the level beyond the table's for its run
        if (lut_read(b, l, &v) < 0 || v == ESCAPE)
            return false;
        *last = v >> 12, *run = v >> 6 & 63;
        *level = (v & 63) + d->t->lmax[intra][*last][*run];
    } else if (!get1(b)) { // escape: the run beyond the table's for its level
        if (lut_read(b, l, &v) < 0 || v == ESCAPE)
            return false;
        *last = v >> 12, *level = v & 63;
        *run = (v >> 6 & 63) + d->t->rmax[intra][*last][*level];
    } else { // escape: fixed length
        *last = get1(b);
        *run = (int)get(b, 6);
        get(b, 1);
        int lv = (int)get(b, 12);
        get(b, 1);
        if (lv >= 2048)
            lv -= 4096;
        if (!lv)
            return false;
        *level = lv;
        return true;
    }
    if (get1(b))
        *level = -*level;
    return true;
}

// Levels from scan position `start` into L (raster); false if broken.
static bool read_levels(Mp4vDecoder *d, Bits *b, int intra, int start, const uint8_t *scan, int16_t *L)
{
    int pos = start;
    for (;;) {
        int last, run, level;
        if (!read_event(d, b, intra, &last, &run, &level) || b->over)
            return false;
        pos += run;
        if (pos > 63)
            return false;
        L[scan[pos++]] = (int16_t)RT_CLAMP(level, -2048, 2047);
        if (last)
            return true;
    }
}

// Levels to coefficients (raster); dc: the intra DC's F.
static void dequant(const Mp4vDecoder *d, int16_t *F, const int16_t *L, int qp, bool intra, int dc)
{
    int sum = 0;
    for (int i = 0; i < 64; i++) {
        int l = L[i], f = 0;
        if (intra && !i) {
            f = dc;
        } else if (l) {
            int a;
            if (d->mpeg_quant)
                a = (2 * abs(l) + (intra ? 0 : 1)) * (intra ? d->intra_w[i] : d->inter_w[i]) * qp / 16;
            else
                a = qp * (2 * abs(l) + 1) - (qp & 1 ? 0 : 1);
            f = l > 0 ? a : -a;
        }
        f = RT_CLAMP(f, -2048, 2047);
        F[i] = (int16_t)f;
        sum += f;
    }
    if (d->mpeg_quant && !(sum & 1))
        F[63] += (F[63] & 1) ? -1 : 1;
}

// ---------------------------------------------------------------------------
// Intra blocks

static PredBlock *pred_at(Mp4vDecoder *d, int plane, int bx, int by)
{
    int bw = plane ? d->mbw : 2 * d->mbw;
    if (bx < 0 || by < 0)
        return NULL;
    PredBlock *p = &d->pred[plane][by * bw + bx];
    return p->stamp == d->stamp ? p : NULL;
}

static void invalidate_pred(Mp4vDecoder *d, int mx, int my)
{
    for (int k = 0; k < 4; k++)
        d->pred[0][(2 * my + (k >> 1)) * 2 * d->mbw + 2 * mx + (k & 1)].stamp = 0;
    d->pred[1][my * d->mbw + mx].stamp = 0;
    d->pred[2][my * d->mbw + mx].stamp = 0;
}

// An intra DC difference: its size code and bits.
static bool read_dc(Mp4vDecoder *d, Bits *b, bool chroma, int *diff)
{
    int size;
    if (lut_read(b, chroma ? &d->t->dc_chroma : &d->t->dc_luma, &size) < 0)
        return false;
    *diff = 0;
    if (size) {
        int v = (int)get(b, size);
        *diff = v >> (size - 1) ? v : v - (1 << size) + 1;
        if (size > 8)
            get(b, 1);
    }
    return true;
}

// The quant before the macroblock's dquant reaches intra_dc_vlc_thr's: the DC goes with the coefficients.
static bool dc_with_coefs(const Mp4vDecoder *d, int qp_before)
{
    return d->dc_thr == 7 || (d->dc_thr && qp_before >= 11 + 2 * d->dc_thr); // 13, 15 ... 23
}

// An intra block; dc_given: its DC difference read already (data partitioning), else NO_DC.
static bool intra_block(Mp4vDecoder *d, Bits *b, int mx, int my, int k, bool coded, bool ac_pred, bool dc_with_ac, int qp,
                        int dc_given)
{
    bool chroma = k >= 4;
    int plane = chroma ? k - 3 : 0;
    int bx = chroma ? mx : 2 * mx + (k & 1), by = chroma ? my : 2 * my + (k >> 1);
    PredBlock *A = pred_at(d, plane, bx - 1, by), *B = pred_at(d, plane, bx - 1, by - 1), *C = pred_at(d, plane, bx, by - 1);
    int fa = A ? A->dc : 1024, fb = B ? B->dc : 1024, fc = C ? C->dc : 1024;
    bool from_above = abs(fa - fb) < abs(fb - fc);
    int sc = dc_scaler(qp, chroma);
    int16_t L[64];
    memset(L, 0, sizeof(L));
    int diff = 0;
    if (!dc_with_ac) {
        if (dc_given != NO_DC)
            diff = dc_given;
        else if (!read_dc(d, b, chroma, &diff))
            return false;
    }
    const uint8_t *scan = ac_pred ? (from_above ? mp4v_scan_above : mp4v_scan_left) : mp4v_zigzag;
    if (d->alt_scan)
        scan = mp4v_scan_left; // the alternate vertical scan, for every block
    if (coded) {
        if (!read_levels(d, b, 1, dc_with_ac ? 0 : 1, scan, L))
            return false;
        if (dc_with_ac) {
            diff = L[0];
            L[0] = 0;
        }
    }
    int dcl = div_round(from_above ? fc : fa, sc) + diff;
    PredBlock *N = from_above ? C : A;
    if (ac_pred && N)
        for (int i = 1; i < 8; i++) {
            if (from_above)
                L[i] = (int16_t)(L[i] + div_round(N->row[i] * N->qp, qp));
            else
                L[8 * i] = (int16_t)(L[8 * i] + div_round(N->col[i] * N->qp, qp));
        }
    int bw = plane ? d->mbw : 2 * d->mbw;
    PredBlock *me = &d->pred[plane][by * bw + bx];
    int F0 = RT_CLAMP(dcl * sc, -32768, 32767);
    me->dc = (int16_t)F0;
    for (int i = 1; i < 8; i++) {
        me->row[i] = L[i];
        me->col[i] = L[8 * i];
    }
    me->qp = (uint8_t)qp;
    me->stamp = d->stamp;
    dequant(d, d->blk, L, qp, true, F0);
    Frame *f = d->cur;
    int st = f->stride[plane];
    uint8_t *dst = chroma ? f->plane[plane] + 8 * by * st + 8 * bx : f->plane[0] + 8 * by * st + 8 * bx;
    if (!chroma && d->field_dct) { // field DCT: blocks 0/1 the top field's rows, 2/3 the bottom's
        dst = f->plane[0] + (16 * my + (k >> 1)) * st + 16 * mx + 8 * (k & 1);
        st *= 2;
    }
    idct_put(d->blk, dst, st, false);
    return true;
}

// ---------------------------------------------------------------------------
// Motion compensation

// A w x h area of a plane at (x, y), its edges repeated outward: a pointer and its stride. The plane is the decoded
// macroblocks, past the picture's size where that isn't a multiple of 16: vectors reach into them before the edges
// repeat (tools/mp4vprobe/edge_check.py).
static const uint8_t *fetch(const uint8_t *plane, int stride, int pw, int ph, int x, int y, int w, int h, uint8_t *scratch,
                            int *out_stride)
{
    if (x >= 0 && y >= 0 && x + w <= pw && y + h <= ph) {
        *out_stride = stride;
        return plane + (ptrdiff_t)y * stride + x;
    }
    for (int j = 0; j < h; j++) {
        int yy = RT_CLAMP(y + j, 0, ph - 1);
        for (int i = 0; i < w; i++)
            scratch[j * w + i] = plane[(ptrdiff_t)yy * stride + RT_CLAMP(x + i, 0, pw - 1)];
    }
    *out_stride = w;
    return scratch;
}

static void mc_half(uint8_t *dst, int ds, const uint8_t *s, int ss, int n, int nh, int fx, int fy, int rnd)
{
    for (int y = 0; y < nh; y++, dst += ds, s += ss) {
        const uint8_t *t = s + ss;
        for (int x = 0; x < n; x++) {
            if (fx && fy)
                dst[x] = (uint8_t)((s[x] + s[x + 1] + t[x] + t[x + 1] + 2 - rnd) >> 2);
            else if (fx)
                dst[x] = (uint8_t)((s[x] + s[x + 1] + 1 - rnd) >> 1);
            else if (fy)
                dst[x] = (uint8_t)((s[x] + t[x] + 1 - rnd) >> 1);
            else
                dst[x] = s[x];
        }
    }
}

// The 8-tap half sample between samples i and i+1 of s[0..n], taps mirrored inside.
static int tap8(const int *s, int i, int n, int rnd)
{
    static const int c[8] = { -1, 3, -6, 20, 20, -6, 3, -1 };
    int acc = 0;
    for (int k = 0; k < 8; k++) {
        int j = i - 3 + k;
        if (j < 0)
            j = -j - 1;
        else if (j > n)
            j = 2 * n - j + 1;
        acc += c[k] * s[j];
    }
    acc = (acc + 16 - rnd) >> 5;
    return RT_CLAMP(acc, 0, 255);
}

// Quarter-pel from the (w+1) x (h+1) area: horizontally to the quarter position first, then vertically.
static void mc_quarter(uint8_t *dst, int ds, const uint8_t *s, int ss, int w, int hh, int fx, int fy, int rnd)
{
    int R[17][16], row[17], col[17];
    for (int r = 0; r <= hh; r++) {
        for (int i = 0; i <= w; i++)
            row[i] = s[r * ss + i];
        for (int i = 0; i < w; i++) {
            int a = row[i], v = a;
            if (fx) {
                int h = tap8(row, i, w, rnd);
                v = fx == 2 ? h : fx == 1 ? (a + h + 1 - rnd) >> 1 : (h + row[i + 1] + 1 - rnd) >> 1;
            }
            R[r][i] = v;
        }
    }
    for (int i = 0; i < w; i++) {
        for (int r = 0; r <= hh; r++)
            col[r] = R[r][i];
        for (int j = 0; j < hh; j++) {
            int a = col[j], v = a;
            if (fy) {
                int h = tap8(col, j, hh, rnd);
                v = fy == 2 ? h : fy == 1 ? (a + h + 1 - rnd) >> 1 : (h + col[j + 1] + 1 - rnd) >> 1;
            }
            dst[j * ds + i] = (uint8_t)v;
        }
    }
}

// A luma block n x n at (x0, y0) of the picture moved by (mvx, mvy).
static void luma_block(Mp4vDecoder *d, const Frame *ref, int x0, int y0, int n, int mvx, int mvy, int rnd, uint8_t *dst, int ds)
{
    int st;
    if (d->quarter) {
        const uint8_t *s = fetch(ref->plane[0], ref->stride[0], 16 * d->mbw, 16 * d->mbh, x0 + (mvx >> 2), y0 + (mvy >> 2), n + 1, n + 1,
                                 d->scratch[0], &st);
        if (!(mvx & 3) && !(mvy & 3))
            mc_half(dst, ds, s, st, n, n, 0, 0, rnd);
        else
            mc_quarter(dst, ds, s, st, n, n, mvx & 3, mvy & 3, rnd);
    } else {
        const uint8_t *s = fetch(ref->plane[0], ref->stride[0], 16 * d->mbw, 16 * d->mbh, x0 + (mvx >> 1), y0 + (mvy >> 1), n + 1, n + 1,
                                 d->scratch[0], &st);
        mc_half(dst, ds, s, st, n, n, mvx & 1, mvy & 1, rnd);
    }
}

static int chroma1(int m)
{
    return (m >> 1) | (m & 1);
}

// A w x h area of field `sel` (0 the top: the even rows) at field row y: the reference padded as a frame, so above the
// top either field reads frame row 0, below the bottom the last row.
static const uint8_t *fetch_field(const uint8_t *plane, int stride, int pw, int ph, int sel, int x, int y, int w, int h,
                                  uint8_t *scratch, int *out_stride)
{
    if (x >= 0 && y >= 0 && x + w <= pw && 2 * (y + h - 1) + sel <= ph - 1) {
        *out_stride = 2 * stride;
        return plane + (ptrdiff_t)(2 * y + sel) * stride + x;
    }
    for (int j = 0; j < h; j++) {
        int fr = RT_CLAMP(2 * (y + j) + sel, 0, ph - 1);
        for (int i = 0; i < w; i++)
            scratch[j * w + i] = plane[(ptrdiff_t)fr * stride + RT_CLAMP(x + i, 0, pw - 1)];
    }
    *out_stride = w;
    return scratch;
}

// Field prediction: each field of the macroblock (16x8 luma, 8x4 chroma) from a reference field by a field vector.
static void predict_fields(Mp4vDecoder *d, const Frame *ref, int mx, int my, const int16_t fv[2][2], const uint8_t sel[2],
                           int rnd, uint8_t *y, int ys, uint8_t *u, uint8_t *v, int cs)
{
    for (int f = 0; f < 2; f++) {
        int fx = fv[f][0], fy = fv[f][1], st;
        if (d->quarter) {
            const uint8_t *s = fetch_field(ref->plane[0], ref->stride[0], 16 * d->mbw, 16 * d->mbh, sel[f], 16 * mx + (fx >> 2),
                                           8 * my + (fy >> 2), 17, 9, d->scratch[0], &st);
            if (!(fx & 3) && !(fy & 3))
                mc_half(y + f * ys, 2 * ys, s, st, 16, 8, 0, 0, rnd);
            else
                mc_quarter(y + f * ys, 2 * ys, s, st, 16, 8, fx & 3, fy & 3, rnd);
        } else {
            const uint8_t *s = fetch_field(ref->plane[0], ref->stride[0], 16 * d->mbw, 16 * d->mbh, sel[f], 16 * mx + (fx >> 1),
                                           8 * my + (fy >> 1), 17, 9, d->scratch[0], &st);
            mc_half(y + f * ys, 2 * ys, s, st, 16, 8, fx & 1, fy & 1, rnd);
        }
        int cx = d->quarter ? chroma1(fx / 2) : chroma1(fx), cy = d->quarter ? chroma1(fy >> 1) : chroma1(fy);
        for (int p = 1; p <= 2; p++) {
            const uint8_t *s = fetch_field(ref->plane[p], ref->stride[p], 8 * d->mbw, 8 * d->mbh, sel[f], 8 * mx + (cx >> 1),
                                           4 * my + (cy >> 1), 9, 5, d->scratch[1], &st);
            mc_half((p == 1 ? u : v) + f * cs, 2 * cs, s, st, 8, 4, cx & 1, cy & 1, rnd);
        }
    }
}

static int chroma4(int s)
{
    static const int R[16] = { 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2 };
    int v = 2 * (abs(s) >> 4) + R[abs(s) & 15];
    return s >= 0 ? v : -v;
}

// A macroblock's prediction from one reference: nv 1 (one vector, one block) or 4 (8x8 blocks).
static void predict_mb(Mp4vDecoder *d, const Frame *ref, int mx, int my, const int16_t mv[4][2], int nv, int rnd,
                       uint8_t *y, int ys, uint8_t *u, uint8_t *v, int cs)
{
    int x0 = 16 * mx, y0 = 16 * my;
    if (nv == 1) {
        luma_block(d, ref, x0, y0, 16, mv[0][0], mv[0][1], rnd, y, ys);
    } else {
        for (int k = 0; k < 4; k++)
            luma_block(d, ref, x0 + 8 * (k & 1), y0 + 8 * (k >> 1), 8, mv[k][0], mv[k][1], rnd, y + 8 * (k >> 1) * ys + 8 * (k & 1), ys);
    }
    int h[4][2];
    for (int k = 0; k < nv; k++)
        for (int c = 0; c < 2; c++)
            h[k][c] = d->quarter ? mv[k][c] / 2 : mv[k][c]; // quarter-pel: halved toward zero first
    int cx, cy;
    if (nv == 1) {
        cx = chroma1(h[0][0]);
        cy = chroma1(h[0][1]);
    } else {
        cx = chroma4(h[0][0] + h[1][0] + h[2][0] + h[3][0]);
        cy = chroma4(h[0][1] + h[1][1] + h[2][1] + h[3][1]);
    }
    int cw = 8 * d->mbw, ch = 8 * d->mbh, st;
    for (int p = 1; p <= 2; p++) {
        const uint8_t *s = fetch(ref->plane[p], ref->stride[p], cw, ch, 8 * mx + (cx >> 1), 8 * my + (cy >> 1), 9, 9,
                                 d->scratch[1], &st);
        mc_half(p == 1 ? u : v, cs, s, st, 8, 8, cx & 1, cy & 1, rnd);
    }
}

// Adds the residual blocks (cbp: block 0 the high bit of 6) to the macroblock at (mx, my) of the current frame.
static bool residual(Mp4vDecoder *d, Bits *b, int mx, int my, int cbp, int qp)
{
    Frame *f = d->cur;
    for (int k = 0; k < 6; k++) {
        if (!(cbp >> (5 - k) & 1))
            continue;
        int16_t L[64];
        memset(L, 0, sizeof(L));
        if (!read_levels(d, b, 0, 0, d->alt_scan ? mp4v_scan_left : mp4v_zigzag, L))
            return false;
        dequant(d, d->blk, L, qp, false, 0);
        uint8_t *dst;
        int st;
        if (k < 4 && d->field_dct) {
            st = 2 * f->stride[0];
            dst = f->plane[0] + (16 * my + (k >> 1)) * f->stride[0] + 16 * mx + 8 * (k & 1);
        } else if (k < 4) {
            st = f->stride[0];
            dst = f->plane[0] + (16 * my + 8 * (k >> 1)) * st + 16 * mx + 8 * (k & 1);
        } else {
            st = f->stride[k - 3];
            dst = f->plane[k - 3] + 8 * my * st + 8 * mx;
        }
        idct_put(d->blk, dst, st, true);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Global motion compensation

static const Mp4vCode dmv_length[15] = {
    { 0x0, 2, 0 }, { 0x2, 3, 1 }, { 0x3, 3, 2 }, { 0x4, 3, 3 }, { 0x5, 3, 4 }, { 0x6, 3, 5 }, { 0xe, 4, 6 }, { 0x1e, 5, 7 },
    { 0x3e, 6, 8 }, { 0x7e, 7, 9 }, { 0xfe, 8, 10 }, { 0x1fe, 9, 11 }, { 0x3fe, 10, 12 }, { 0x7fe, 11, 13 }, { 0xffe, 12, 14 },
};

// One component of a warping point: its length code, the value, a marker.
static bool read_dmv(Bits *b, int *out)
{
    int len = -1;
    for (int i = 0; i < 15 && len < 0; i++)
        if (peek(b, dmv_length[i].len) == dmv_length[i].code) {
            skip(b, dmv_length[i].len);
            len = dmv_length[i].value;
        }
    if (len < 0)
        return false;
    int v = 0;
    if (len) {
        v = (int)get(b, len);
        if (!(v >> (len - 1)))
            v = v - (1 << len) + 1;
    }
    get(b, 1); // marker
    *out = v;
    return true;
}

static int64_t div_away(int64_t a, int64_t b)
{
    int64_t q = (2 * (a < 0 ? -a : a) + (b < 0 ? -b : b)) / (2 * (b < 0 ? -b : b));
    return (a < 0) != (b < 0) ? -q : q;
}

static int ilog2(int64_t v)
{
    int n = 0;
    while (((int64_t)1 << n) < v)
        n++;
    return n;
}

// The S VOP's warp from its points' codes (du, dv in half samples; points 1 and 2 relative to point 0).
static void gmc_setup(Mp4vDecoder *d, const int du[3], const int dv[3])
{
    int s = 2 << d->warp_acc, r = 16 / s, n = d->warp_points;
    int64_t W = d->w, H = d->h, Wp = 1, Hp = 1;
    while (Wp < W)
        Wp *= 2;
    while (Hp < H)
        Hp *= 2;
    int64_t i0 = (int64_t)du[0] * s / 2, j0 = (int64_t)dv[0] * s / 2;
    d->g.s = s;
    d->g.ls = ilog2(s);
    d->g.i0 = i0;
    d->g.j0 = j0;
    if (n <= 1)
        return;
    int64_t i1 = s * W + (int64_t)(du[1] + du[0]) * s / 2, j1 = (int64_t)(dv[1] + dv[0]) * s / 2;
    int64_t i1v = 16 * Wp + div_away((W - Wp) * r * i0 + Wp * (r * i1 - 16 * W), W);
    int64_t j1v = div_away((W - Wp) * r * j0 + Wp * r * j1, W);
    if (n == 2) {
        int64_t D = Wp * r;
        d->g.ax = i1v - r * i0;
        d->g.bx = r * j0 - j1v;
        d->g.ay = j1v - r * j0;
        d->g.by = i1v - r * i0;
        d->g.sh = ilog2(D);
        d->g.csh = ilog2(4 * D);
        d->g.ccx = 2 * Wp * r * i0 - 16 * Wp;
        d->g.ccy = 2 * Wp * r * j0 - 16 * Wp;
        return;
    }
    int64_t i2 = (int64_t)(du[2] + du[0]) * s / 2, j2 = s * H + (int64_t)(dv[2] + dv[0]) * s / 2;
    int64_t i2v = div_away((H - Hp) * r * i0 + Hp * r * i2, H);
    int64_t j2v = 16 * Hp + div_away((H - Hp) * r * j0 + Hp * (r * j2 - 16 * H), H);
    int64_t D = Wp * Hp * r;
    d->g.ax = (i1v - r * i0) * Hp;
    d->g.bx = (i2v - r * i0) * Wp;
    d->g.ay = (j1v - r * j0) * Hp;
    d->g.by = (j2v - r * j0) * Wp;
    d->g.sh = ilog2(D);
    d->g.csh = ilog2(4 * D);
    d->g.ccx = 2 * Wp * Hp * r * i0 - 16 * Wp * Hp;
    d->g.ccy = 2 * Wp * Hp * r * j0 - 16 * Wp * Hp;
}

// A luma sample's position in the reference (1/s), and a chroma sample's in the reference chroma.
static void gmc_luma_pos(const Mp4vDecoder *d, int i, int j, int64_t *F, int64_t *G)
{
    if (d->warp_points <= 1) {
        *F = d->g.i0 + (int64_t)d->g.s * i;
        *G = d->g.j0 + (int64_t)d->g.s * j;
        return;
    }
    int64_t half = (int64_t)1 << (d->g.sh - 1);
    *F = d->g.i0 + ((d->g.ax * i + d->g.bx * j + half) >> d->g.sh);
    *G = d->g.j0 + ((d->g.ay * i + d->g.by * j + half) >> d->g.sh);
}

static void gmc_chroma_pos(const Mp4vDecoder *d, int i, int j, int64_t *F, int64_t *G)
{
    if (d->warp_points <= 1) {
        int64_t x = d->g.i0, y = d->g.j0;
        *F = (int64_t)d->g.s * i + ((x >> 1) | (x & 1));
        *G = (int64_t)d->g.s * j + ((y >> 1) | (y & 1));
        return;
    }
    int64_t half = (int64_t)1 << (d->g.csh - 1);
    *F = (d->g.ax * (4 * i + 1) + d->g.bx * (4 * j + 1) + d->g.ccx + half) >> d->g.csh;
    *G = (d->g.ay * (4 * i + 1) + d->g.by * (4 * j + 1) + d->g.ccy + half) >> d->g.csh;
}

// A sample of a plane (pw x ph, edges repeated) at (F, G) / s, bilinear.
static int gmc_sample(const Mp4vDecoder *d, const uint8_t *p, int stride, int pw, int ph, int64_t F, int64_t G)
{
    int s = d->g.s, ls = d->g.ls;
    int64_t ix = F >> ls, iy = G >> ls;
    int fx = (int)(F & (s - 1)), fy = (int)(G & (s - 1));
    int x0 = (int)RT_CLAMP(ix, 0, pw - 1), x1 = (int)RT_CLAMP(ix + 1, 0, pw - 1);
    int y0 = (int)RT_CLAMP(iy, 0, ph - 1), y1 = (int)RT_CLAMP(iy + 1, 0, ph - 1);
    int a = p[y0 * stride + x0], bb = p[y0 * stride + x1], c = p[y1 * stride + x0], e = p[y1 * stride + x1];
    int v = (s - fx) * (s - fy) * a + fx * (s - fy) * bb + (s - fx) * fy * c + fx * fy * e;
    return (v + s * s / 2 - d->rounding) >> (2 * ls);
}

// A macroblock of the current frame from the warped reference, and its vector for the neighbours.
static void gmc_mb(Mp4vDecoder *d, const Frame *ref, int mx, int my, MbInfo *m)
{
    Frame *f = d->cur;
    int pw = 16 * d->mbw, ph = 16 * d->mbh;
    int64_t sx = 0, sy = 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int i = 16 * mx + x, j = 16 * my + y;
            int64_t F, G;
            gmc_luma_pos(d, i, j, &F, &G);
            sx += F - (int64_t)d->g.s * i;
            sy += G - (int64_t)d->g.s * j;
            f->plane[0][j * f->stride[0] + i] = (uint8_t)gmc_sample(d, ref->plane[0], ref->stride[0], pw, ph, F, G);
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            int i = 8 * mx + x, j = 8 * my + y;
            int64_t F, G;
            gmc_chroma_pos(d, i, j, &F, &G);
            for (int p = 1; p <= 2; p++)
                f->plane[p][j * f->stride[p] + i] = (uint8_t)gmc_sample(d, ref->plane[p], ref->stride[p], pw / 2, ph / 2, F, G);
        }
    int units = d->quarter ? 4 : 2, lo = -(32 << (d->fcode_f - 1)), hi = (32 << (d->fcode_f - 1)) - 1;
    int vx = (int)div_away(sx * units, (int64_t)256 * d->g.s), vy = (int)div_away(sy * units, (int64_t)256 * d->g.s);
    m->kind = 1; // to the neighbours and the B frames after, an inter macroblock with this vector
    m->field = 0;
    for (int k = 0; k < 4; k++) {
        m->mv[k][0] = (int16_t)RT_CLAMP(vx, lo, hi);
        m->mv[k][1] = (int16_t)RT_CLAMP(vy, lo, hi);
    }
}

// ---------------------------------------------------------------------------
// Macroblocks

static int median3(int a, int b, int c)
{
    return RT_MAX(RT_MIN(a, b), RT_MIN(RT_MAX(a, b), c));
}

static void mv_predictor(Mp4vDecoder *d, int mx, int my, int k, int *px, int *py)
{
    static const int8_t where[4][3][3] = { { { 0, -1, 1 }, { -1, 0, 2 }, { -1, 1, 2 } },
                                           { { 0, 0, 0 }, { -1, 0, 3 }, { -1, 1, 2 } },
                                           { { 0, -1, 3 }, { 0, 0, 0 }, { 0, 0, 1 } },
                                           { { 0, 0, 2 }, { 0, 0, 0 }, { 0, 0, 1 } } };
    int cx[3], cy[3], valid = -1, outside = 0;
    for (int i = 0; i < 3; i++) {
        int y = my + where[k][i][0], x = mx + where[k][i][1], blk = where[k][i][2];
        if (x < 0 || y < 0 || x >= d->mbw || d->packet[y * d->mbw + x] != d->stamp) {
            cx[i] = cy[i] = 0;
            outside++;
            continue;
        }
        const MbInfo *m = &d->mb[y * d->mbw + x];
        cx[i] = m->mv[blk][0];
        cy[i] = m->mv[blk][1];
        valid = i;
    }
    if (outside == 3) {
        *px = *py = 0;
    } else if (outside == 2) {
        *px = cx[valid];
        *py = cy[valid];
    } else {
        *px = median3(cx[0], cx[1], cx[2]);
        *py = median3(cy[0], cy[1], cy[2]);
    }
}

static bool read_mvd(Mp4vDecoder *d, Bits *b, int fcode, int *mvd)
{
    int v;
    if (lut_read(b, &d->t->mvd, &v) < 0)
        return false;
    if (v && fcode > 1) {
        int s = 1 << (fcode - 1), a = (abs(v) - 1) * s + (int)get(b, fcode - 1) + 1;
        v = v > 0 ? a : -a;
    }
    *mvd = v;
    return true;
}

static int wrap_mv(int m, int fcode)
{
    int s = 1 << (fcode - 1);
    if (m < -32 * s)
        m += 64 * s;
    else if (m > 32 * s - 1)
        m -= 64 * s;
    return m;
}

static bool read_mv(Mp4vDecoder *d, Bits *b, int fcode, int px, int py, int16_t out[2])
{
    int dx, dy;
    if (!read_mvd(d, b, fcode, &dx) || !read_mvd(d, b, fcode, &dy))
        return false;
    out[0] = (int16_t)wrap_mv(px + dx, fcode);
    out[1] = (int16_t)wrap_mv(py + dy, fcode);
    return true;
}

static void copy_mb(Mp4vDecoder *d, const Frame *ref, int mx, int my)
{
    Frame *f = d->cur;
    for (int p = 0; p < 3; p++) {
        int n = p ? 8 : 16;
        for (int r = 0; r < n; r++)
            memcpy(f->plane[p] + (n * my + r) * f->stride[p] + n * mx, ref->plane[p] + (n * my + r) * ref->stride[p] + n * mx,
                   (size_t)n);
    }
}

static void fill_mb(Mp4vDecoder *d, int mx, int my)
{
    Frame *f = d->cur;
    for (int p = 0; p < 3; p++) {
        int n = p ? 8 : 16;
        for (int r = 0; r < n; r++)
            memset(f->plane[p] + (n * my + r) * f->stride[p] + n * mx, 128, (size_t)n);
    }
}

static bool intra_mb(Mp4vDecoder *d, Bits *b, int mx, int my, int mtype, int cbpc)
{
    bool ac_pred = get1(b);
    int cbpy;
    if (lut_read(b, &d->t->cbpy, &cbpy) < 0)
        return false;
    bool dc_with_ac = dc_with_coefs(d, d->qp);
    if (mtype == 4) {
        static const int dq[4] = { -1, -2, 1, 2 };
        int q = d->qp + dq[get(b, 2)]; // (not inside RT_CLAMP: it evaluates twice)
        d->qp = RT_CLAMP(q, 1, 31);
    }
    d->field_dct = d->interlaced && get1(b);
    MbInfo *m = &d->mb[my * d->mbw + mx];
    m->kind = 3;
    memset(m->mv, 0, sizeof(m->mv));
    int cbp = cbpy << 2 | cbpc;
    for (int k = 0; k < 6; k++)
        if (!intra_block(d, b, mx, my, k, cbp >> (5 - k) & 1, ac_pred, dc_with_ac, d->qp, NO_DC))
            return false;
    return true;
}

static bool i_mb(Mp4vDecoder *d, Bits *b, int mx, int my)
{
    int v;
    do {
        if (lut_read(b, &d->t->mcbpc_i, &v) < 0)
            return false;
    } while (v == -1);
    return intra_mb(d, b, mx, my, v >> 4, v & 15);
}

static bool p_mb(Mp4vDecoder *d, Bits *b, int mx, int my)
{
    Frame *past = &d->frames[d->future]; // the last anchor is the P frame's reference
    MbInfo *m = &d->mb[my * d->mbw + mx];
    int v;
    for (;;) {
        if (get1(b)) { // not coded: in an S VOP from the warped reference
            invalidate_pred(d, mx, my);
            if (d->type == 3) {
                gmc_mb(d, past, mx, my, m);
                return true;
            }
            m->kind = 0;
            memset(m->mv, 0, sizeof(m->mv));
            copy_mb(d, past, mx, my);
            return true;
        }
        if (lut_read(b, &d->t->mcbpc_p, &v) < 0)
            return false;
        if (v != -1)
            break;
    }
    int mtype = v >> 4, cbpc = v & 15;
    bool mcsel = d->type == 3 && mtype < 2 && get1(b); // an S VOP's macroblock from the warped reference
    if (mtype >= 3)
        return intra_mb(d, b, mx, my, mtype, cbpc);
    invalidate_pred(d, mx, my);
    int cbpy;
    if (lut_read(b, &d->t->cbpy, &cbpy) < 0)
        return false;
    cbpy = 15 - cbpy;
    if (mtype == 1) {
        static const int dq[4] = { -1, -2, 1, 2 };
        int q = d->qp + dq[get(b, 2)]; // (not inside RT_CLAMP: it evaluates twice)
        d->qp = RT_CLAMP(q, 1, 31);
    }
    int nv = mtype == 2 ? 4 : 1;
    m->kind = (uint8_t)(mtype == 2 ? 2 : 1);
    Frame *f = d->cur;
    uint8_t *py0 = f->plane[0] + 16 * my * f->stride[0] + 16 * mx, *pu = f->plane[1] + 8 * my * f->stride[1] + 8 * mx,
            *pv = f->plane[2] + 8 * my * f->stride[2] + 8 * mx;
    if (mcsel) {
        gmc_mb(d, past, mx, my, m);
        return residual(d, b, mx, my, cbpy << 2 | cbpc, d->qp);
    }
    d->field_dct = false;
    bool fieldp = false;
    if (d->interlaced) {
        if (cbpy || cbpc)
            d->field_dct = get1(b);
        if (mtype != 2)
            fieldp = get1(b);
        if (fieldp) {
            m->fsel[0] = (uint8_t)get1(b);
            m->fsel[1] = (uint8_t)get1(b);
        }
    }
    if (fieldp) { // two field vectors from the frame predictor, its vertical halved
        int px, py;
        mv_predictor(d, mx, my, 0, &px, &py);
        for (int fi = 0; fi < 2; fi++)
            if (!read_mv(d, b, d->fcode_f, px, py / 2, m->fmv[fi]))
                return false;
        m->field = 1;
        int sx = m->fmv[0][0] + m->fmv[1][0];
        for (int k = 0; k < 4; k++) { // kept for the neighbours
            m->mv[k][0] = (int16_t)((sx >> 1) | (sx & 1));
            m->mv[k][1] = (int16_t)(m->fmv[0][1] + m->fmv[1][1]);
        }
        predict_fields(d, past, mx, my, m->fmv, m->fsel, d->rounding, py0, f->stride[0], pu, pv, f->stride[1]);
        return residual(d, b, mx, my, cbpy << 2 | cbpc, d->qp);
    }
    for (int k = 0; k < nv; k++) {
        int px, py;
        mv_predictor(d, mx, my, k, &px, &py);
        if (!read_mv(d, b, d->fcode_f, px, py, m->mv[k]))
            return false;
    }
    for (int k = nv; k < 4; k++)
        memcpy(m->mv[k], m->mv[0], sizeof(m->mv[0]));
    predict_mb(d, past, mx, my, m->mv, nv, d->rounding, py0, f->stride[0], pu, pv, f->stride[1]);
    return residual(d, b, mx, my, cbpy << 2 | cbpc, d->qp);
}

static void apply_dquant(Mp4vDecoder *d, Bits *b)
{
    static const int dq[4] = { -1, -2, 1, 2 };
    int q = d->qp + dq[get(b, 2)]; // (not inside RT_CLAMP: it evaluates twice)
    d->qp = RT_CLAMP(q, 1, 31);
}

// A data-partitioned I or P video packet from macroblock `first`: the number of its macroblocks, or -1 if broken.
static int dp_packet(Mp4vDecoder *d, Bits *b, int first)
{
    int count = d->mbw * d->mbh, n = 0;
    bool p = d->type == 1;
    uint32_t marker = p ? MOTION_MARKER : DC_MARKER;
    int mlen = p ? 17 : 19;
    Frame *ref = p ? &d->frames[d->future] : NULL;
    // the first parts, up to the marker
    for (;;) {
        int mbi = first + n;
        if (n > 0 && peek(b, mlen) == marker)
            break;
        if (mbi >= count || b->over)
            return -1;
        int mx = mbi % d->mbw, my = mbi / d->mbw, v;
        DpMb *e = &d->dp[mbi];
        MbInfo *m = &d->mb[mbi];
        memset(e, 0, sizeof(*e));
        d->packet[mbi] = d->stamp;
        if (p) {
            for (;;) {
                if (get1(b)) { // not coded
                    e->skip = true;
                    break;
                }
                if (lut_read(b, &d->t->mcbpc_p, &v) < 0)
                    return -1;
                if (v != -1)
                    break;
            }
        } else {
            do {
                if (lut_read(b, &d->t->mcbpc_i, &v) < 0)
                    return -1;
            } while (v == -1);
        }
        n++;
        if (e->skip) {
            m->kind = 0;
            memset(m->mv, 0, sizeof(m->mv));
            continue;
        }
        e->mtype = (uint8_t)(v >> 4);
        e->cbpc = (uint8_t)(v & 15);
        if (e->mtype >= 3) {
            m->kind = 3;
            memset(m->mv, 0, sizeof(m->mv));
            if (!p) { // dquant and the DC differences
                int before = d->qp;
                if (e->mtype == 4)
                    apply_dquant(d, b);
                e->qp = (uint8_t)d->qp;
                e->dc_sep = !dc_with_coefs(d, before);
                for (int k = 0; e->dc_sep && k < 6; k++) {
                    int diff;
                    if (!read_dc(d, b, k >= 4, &diff))
                        return -1;
                    e->dc[k] = (int16_t)diff;
                }
            }
        } else {
            int nv = e->mtype == 2 ? 4 : 1;
            m->kind = (uint8_t)(nv == 4 ? 2 : 1);
            for (int k = 0; k < nv; k++) {
                int px, py;
                mv_predictor(d, mx, my, k, &px, &py);
                if (!read_mv(d, b, d->fcode_f, px, py, m->mv[k]))
                    return -1;
            }
            for (int k = nv; k < 4; k++)
                memcpy(m->mv[k], m->mv[0], sizeof(m->mv[0]));
        }
    }
    skip(b, mlen);
    // the second parts
    for (int i = 0; i < n; i++) {
        DpMb *e = &d->dp[first + i];
        if (e->skip)
            continue;
        bool intra = e->mtype >= 3;
        int cbpy;
        if (p) {
            if (intra)
                e->ac_pred = get1(b);
            if (lut_read(b, &d->t->cbpy, &cbpy) < 0)
                return -1;
            e->cbpy = (uint8_t)(intra ? cbpy : 15 - cbpy);
            int before = d->qp;
            if (e->mtype == 1 || e->mtype == 4)
                apply_dquant(d, b);
            e->qp = (uint8_t)d->qp;
            if (intra) {
                e->dc_sep = !dc_with_coefs(d, before);
                for (int k = 0; e->dc_sep && k < 6; k++) {
                    int diff;
                    if (!read_dc(d, b, k >= 4, &diff))
                        return -1;
                    e->dc[k] = (int16_t)diff;
                }
            }
        } else {
            e->ac_pred = get1(b);
            if (lut_read(b, &d->t->cbpy, &cbpy) < 0)
                return -1;
            e->cbpy = (uint8_t)cbpy;
        }
    }
    // the coefficients, and the pictures
    Frame *f = d->cur;
    for (int i = 0; i < n; i++) {
        int mbi = first + i, mx = mbi % d->mbw, my = mbi / d->mbw;
        DpMb *e = &d->dp[mbi];
        if (e->skip) {
            invalidate_pred(d, mx, my);
            copy_mb(d, ref, mx, my);
            continue;
        }
        int cbp = e->cbpy << 2 | e->cbpc;
        if (e->mtype >= 3) {
            for (int k = 0; k < 6; k++)
                if (!intra_block(d, b, mx, my, k, cbp >> (5 - k) & 1, e->ac_pred, !e->dc_sep, e->qp, e->dc_sep ? e->dc[k] : NO_DC))
                    return -1;
        } else {
            invalidate_pred(d, mx, my);
            predict_mb(d, ref, mx, my, d->mb[mbi].mv, d->mb[mbi].kind == 2 ? 4 : 1, d->rounding,
                       f->plane[0] + 16 * my * f->stride[0] + 16 * mx, f->stride[0], f->plane[1] + 8 * my * f->stride[1] + 8 * mx,
                       f->plane[2] + 8 * my * f->stride[2] + 8 * mx, f->stride[1]);
            if (!residual(d, b, mx, my, cbp, e->qp))
                return -1;
        }
    }
    return b->over ? -1 : n;
}

typedef struct BState {
    int16_t pf[2], pb[2]; // the row's last forward and backward vectors
    int16_t lf[2][2][2];  // interlaced: [direction] the last field vectors in the row, if
    bool has_lf[2];       // the direction's last vectors were field vectors
    int trb, trd;
} BState;

static void b_row_start(BState *s)
{
    s->pf[0] = s->pf[1] = s->pb[0] = s->pb[1] = 0;
    s->has_lf[0] = s->has_lf[1] = false;
}

// A B macroblock's vectors in one direction (0 forward, 1 backward): one, or two field vectors.
static bool b_vectors(Mp4vDecoder *d, Bits *b, BState *s, int dir, bool fieldp, int16_t out[2][2])
{
    int16_t *pr = dir ? s->pb : s->pf;
    int fcode = dir ? d->fcode_b : d->fcode_f;
    if (!fieldp) {
        if (!read_mv(d, b, fcode, pr[0], pr[1], out[0]))
            return false;
        memcpy(pr, out[0], sizeof(out[0]));
        s->has_lf[dir] = false;
        return true;
    }
    for (int fi = 0; fi < 2; fi++) {
        int px = s->has_lf[dir] ? s->lf[dir][fi][0] : pr[0], py = s->has_lf[dir] ? s->lf[dir][fi][1] : pr[1] / 2;
        if (!read_mv(d, b, fcode, px, py, out[fi]))
            return false;
    }
    memcpy(s->lf[dir], out, sizeof(s->lf[dir]));
    s->has_lf[dir] = true;
    pr[0] = out[0][0];
    pr[1] = (int16_t)(2 * out[0][1]);
    return true;
}

static bool b_mb(Mp4vDecoder *d, Bits *b, int mx, int my, BState *s)
{
    const Frame *past = &d->frames[d->past], *fut = &d->frames[d->future];
    const MbInfo *col = &fut->mb[my * d->mbw + mx];
    if (col->kind == 0) { // skipped in the next anchor: the past one, unmoved
        copy_mb(d, past, mx, my);
        return true;
    }
    int type = 0, cbpb = 0; // 0 direct, 1 interpolated, 2 backward, 3 forward
    bool delta = true;
    if (get1(b)) {
        delta = false;
    } else {
        bool with_cbp = !get1(b);
        while (type < 3 && !get1(b))
            type++;
        if (type == 3 && !get1(b))
            return false; // 0000: not a type
        if (with_cbp)
            cbpb = (int)get(b, 6);
        if (cbpb && type) {
            if (get1(b))
            {
                int q = d->qp + (get1(b) ? 2 : -2);
                d->qp = RT_CLAMP(q, 1, 31);
            }
        }
    }
    d->field_dct = false;
    bool fieldp = false;
    uint8_t fsel[2] = { 0, 0 }, bsel[2] = { 0, 0 };
    if (d->interlaced && delta) {
        if (cbpb)
            d->field_dct = get1(b);
        if (type)
            fieldp = get1(b);
        if (fieldp && (type == 1 || type == 3)) {
            fsel[0] = (uint8_t)get1(b);
            fsel[1] = (uint8_t)get1(b);
        }
        if (fieldp && (type == 1 || type == 2)) {
            bsel[0] = (uint8_t)get1(b);
            bsel[1] = (uint8_t)get1(b);
        }
    }
    int16_t fv[4][2], bv[4][2];
    if ((type == 1 || type == 3) && !b_vectors(d, b, s, 0, fieldp, fv))
        return false;
    if ((type == 1 || type == 2) && !b_vectors(d, b, s, 1, fieldp, bv))
        return false;
    Frame *f = d->cur;
    uint8_t *y = f->plane[0] + 16 * my * f->stride[0] + 16 * mx;
    uint8_t *u = f->plane[1] + 8 * my * f->stride[1] + 8 * mx, *v = f->plane[2] + 8 * my * f->stride[2] + 8 * mx;
    int ys = f->stride[0], cs = f->stride[1];
    uint8_t ty[256], tu[64], tv[64];
    if (type == 0 && d->interlaced && col->field) { // field direct mode
        int dx = 0, dy = 0;
        if (delta && (!read_mvd(d, b, 1, &dx) || !read_mvd(d, b, 1, &dy)))
            return false;
        uint8_t fs[2], bs_[2] = { 0, 1 };
        for (int fi = 0; fi < 2; fi++) {
            int sel = col->fsel[fi], vx = col->fmv[fi][0], vy = 2 * col->fmv[fi][1]; // vertical in frame units
            int op = (d->tff ? fi : 1 - fi) - (d->tff ? sel : 1 - sel); // the fields' places in time
            int trb = 2 * s->trb + op, trd = 2 * s->trd + op;
            if (trd == 0)
                trd = 1;
            int fx = div_trunc(trb * vx, trd) + dx, fyf = div_trunc(trb * vy, trd) + dy;
            int bx = dx ? fx - vx : div_trunc((trb - trd) * vx, trd), byf = dy ? fyf - vy : div_trunc((trb - trd) * vy, trd);
            fv[fi][0] = (int16_t)fx;
            fv[fi][1] = (int16_t)(fyf >> 1);
            bv[fi][0] = (int16_t)bx;
            bv[fi][1] = (int16_t)(byf >> 1);
            fs[fi] = (uint8_t)sel;
        }
        predict_fields(d, past, mx, my, fv, fs, 0, y, ys, u, v, cs);
        predict_fields(d, fut, mx, my, bv, bs_, 0, ty, 16, tu, tv, 8);
    } else if (type == 0) {
        int dx = 0, dy = 0;
        if (delta && (!read_mvd(d, b, 1, &dx) || !read_mvd(d, b, 1, &dy)))
            return false;
        for (int k = 0; k < 4; k++) {
            int vx = col->mv[k][0], vy = col->mv[k][1];
            fv[k][0] = (int16_t)(div_trunc(s->trb * vx, s->trd) + dx);
            fv[k][1] = (int16_t)(div_trunc(s->trb * vy, s->trd) + dy);
            bv[k][0] = (int16_t)(dx ? fv[k][0] - vx : div_trunc((s->trb - s->trd) * vx, s->trd));
            bv[k][1] = (int16_t)(dy ? fv[k][1] - vy : div_trunc((s->trb - s->trd) * vy, s->trd));
        }
        predict_mb(d, past, mx, my, fv, 4, 0, y, ys, u, v, cs);
        predict_mb(d, fut, mx, my, bv, 4, 0, ty, 16, tu, tv, 8);
    } else if (fieldp) {
        if (type == 1) {
            predict_fields(d, past, mx, my, fv, fsel, 0, y, ys, u, v, cs);
            predict_fields(d, fut, mx, my, bv, bsel, 0, ty, 16, tu, tv, 8);
        } else {
            predict_fields(d, type == 3 ? past : fut, mx, my, type == 3 ? fv : bv, type == 3 ? fsel : bsel, 0, y, ys, u, v, cs);
        }
    } else if (type == 1) {
        predict_mb(d, past, mx, my, fv, 1, 0, y, ys, u, v, cs);
        predict_mb(d, fut, mx, my, bv, 1, 0, ty, 16, tu, tv, 8);
    } else {
        predict_mb(d, type == 3 ? past : fut, mx, my, type == 3 ? fv : bv, 1, 0, y, ys, u, v, cs);
    }
    if (type <= 1) { // the average of the two
        for (int r = 0; r < 16; r++)
            for (int c = 0; c < 16; c++)
                y[r * ys + c] = (uint8_t)((y[r * ys + c] + ty[r * 16 + c] + 1) >> 1);
        for (int r = 0; r < 8; r++)
            for (int c = 0; c < 8; c++) {
                u[r * cs + c] = (uint8_t)((u[r * cs + c] + tu[r * 8 + c] + 1) >> 1);
                v[r * cs + c] = (uint8_t)((v[r * cs + c] + tv[r * 8 + c] + 1) >> 1);
            }
    }
    return residual(d, b, mx, my, cbpb, d->qp);
}

// ---------------------------------------------------------------------------
// VOPs

// The resync marker's length (tools/mp4vprobe/video_check.py): I 17, P 16 + f_code, B 16 + the larger f_code.
static int resync_length(const Mp4vDecoder *d)
{
    if (d->type == 0)
        return 17;
    if (d->type == 2)
        return 16 + RT_MAX(d->fcode_f, d->fcode_b);
    return 16 + d->fcode_f;
}

// At a macroblock boundary: a video packet's start (stuffing to the byte, then the resync marker)? The marker's
// length, else 0. In B VOPs with both f_codes 1 an 18-bit marker is taken too, as some encoders may write it (Windows
// doesn't take it).
static int at_resync(const Mp4vDecoder *d, Bits *b)
{
    int n = 8 - (int)(b->pos & 7), len = resync_length(d);
    if (bits_left(b) < (size_t)(n + len) || peek(b, n) != (1u << (n - 1)) - 1)
        return 0;
    Bits t = *b;
    skip(&t, n);
    if (peek(&t, len) == 1)
        return len;
    if (d->type == 2 && len == 17 && bits_left(&t) >= 18 && peek(&t, 18) == 1)
        return 18;
    return 0;
}

static void skip_time(Mp4vDecoder *d, Bits *b)
{
    while (get1(b) && !b->over)
        ;
    get(b, 1);
    get(b, d->time_bits);
    get(b, 1);
}

// A video packet's header after its stuffing and marker (len bits); the macroblock it starts at.
static int packet_header(Mp4vDecoder *d, Bits *b, int len)
{
    int n = 8 - (int)(b->pos & 7);
    skip(b, n + len);
    int mb = (int)get(b, d->mb_bits);
    d->qp = (int)get(b, 5);
    if (!d->qp)
        d->qp = 1;
    if (get1(b)) { // header_extension_code
        skip_time(d, b);
        get(b, 2);
        get(b, 3);
        if (d->type != 0)
            get(b, 3);
        if (d->type == 2)
            get(b, 3);
    }
    d->stamp++;
    return mb;
}

static void pts_add(Mp4vDecoder *d, int64_t pts)
{
    if (pts == MP4V_NO_PTS)
        return;
    if (d->npts == MAX_PTS) { // one left behind (a frame that never came out): the earliest goes
        int m = 0;
        for (int i = 1; i < d->npts; i++)
            if (d->pts_pool[i] < d->pts_pool[m])
                m = i;
        d->pts_pool[m] = d->pts_pool[--d->npts];
    }
    d->pts_pool[d->npts++] = pts;
}

// A VOP left out (nothing to predict from). Its time after the earliest waiting one's: times come in decode order
// (AVI's chunks), where the frames still to come own the later slots; it takes the earliest one's place.
static void pts_dropped(Mp4vDecoder *d, int64_t pts)
{
    if (pts == MP4V_NO_PTS || !d->npts)
        return;
    int m = 0;
    for (int i = 1; i < d->npts; i++)
        if (d->pts_pool[i] < d->pts_pool[m])
            m = i;
    if (pts > d->pts_pool[m])
        d->pts_pool[m] = pts;
}

static int64_t pts_take(Mp4vDecoder *d)
{
    if (!d->npts)
        return MP4V_NO_PTS;
    int m = 0;
    for (int i = 1; i < d->npts; i++)
        if (d->pts_pool[i] < d->pts_pool[m])
            m = i;
    int64_t pts = d->pts_pool[m];
    d->pts_pool[m] = d->pts_pool[--d->npts];
    return pts;
}

static int free_frame(Mp4vDecoder *d)
{
    for (int i = 0; i < FRAMES; i++)
        if (!d->frames[i].ref && !d->frames[i].queued && i != d->pending)
            return i;
    return -1;
}

static void enqueue(Mp4vDecoder *d, int i)
{
    if (d->nqueue < MAX_OUT) {
        d->queue[d->nqueue++] = i;
        d->frames[i].queued = true;
    }
}

// A decoded (or repeated) anchor: the one before it can go out, and the references move on.
static void new_anchor(Mp4vDecoder *d, int i)
{
    if (d->pending >= 0)
        enqueue(d, d->pending);
    d->pending = i;
    if (d->past >= 0)
        d->frames[d->past].ref = false;
    d->past = d->future;
    d->future = i;
    d->frames[i].ref = true;
}

#ifdef MP4V_PROBES
int mp4v_probe_fail[3]; // the last failure: macroblock, bit position, whether the macroblock itself read
#endif

static bool decode_vop(Mp4vDecoder *d, Bits *b, int64_t pts, bool *coded_out)
{
    int type = (int)get(b, 2);
    int secs = 0;
    while (get1(b) && !b->over)
        secs++;
    get(b, 1);
    int inc = (int)get(b, d->time_bits);
    get(b, 1);
    bool coded = get1(b);
    *coded_out = coded;
    if (!coded && d->placeholders > 0) {
        d->placeholders--;
        pts_add(d, pts); // DivX's stand-in for a VOP sent early: no picture, no time, but its packet's timestamp
        return true;
    }
    // times: anchors from their own base, B frames from the base before the last anchor
    int64_t res = d->info.time_resolution;
    int64_t time;
    if (type != 2) {
        d->last_time_base = d->time_base;
        d->time_base += secs;
        time = d->time_base * res + inc;
        d->anchor_gap = time - d->last_anchor_time;
        d->last_anchor_time = time;
    } else {
        time = (d->last_time_base + secs) * res + inc;
    }
    if (b->over)
        return false;
    if (!coded) { // an empty VOP (not a placeholder): the last picture again
        if (d->future < 0 || type == 2) {
            pts_dropped(d, pts);
            return true;
        }
        int i = free_frame(d);
        if (i < 0)
            return false;
        Frame *f = &d->frames[i], *src = &d->frames[d->future];
        if (!frame_alloc(d, f))
            return false;
        memcpy(f->mem, src->mem, (size_t)f->stride[0] * d->mbh * 16 * 3 / 2);
        memset(f->mb, 0, (size_t)d->mbw * d->mbh * sizeof(MbInfo)); // as if every macroblock were skipped
        pts_add(d, pts);
        f->type = 4;
        f->damaged = src->damaged;
        f->time = time;
        new_anchor(d, i);
        return true;
    }
    if (type == 3 && !d->gmc) {
        unsupported(d, "MPEG-4 video with sprite (S) VOPs");
        return false;
    }
    d->type = type;
    d->rounding = type == 1 || type == 3 ? (int)get(b, 1) : 0;
    d->dc_thr = (int)get(b, 3);
    d->tff = d->alt_scan = false;
    if (d->interlaced) {
        d->tff = get1(b);
        d->alt_scan = get1(b);
    }
    if (type == 3) { // the warping points
        int du[3] = { 0, 0, 0 }, dv[3] = { 0, 0, 0 };
        for (int k = 0; k < d->warp_points; k++)
            if (!read_dmv(b, &du[k]) || !read_dmv(b, &dv[k]))
                return false;
        gmc_setup(d, du, dv);
    }
    d->qp = (int)get(b, 5);
    if (!d->qp)
        d->qp = 1;
    d->fcode_f = d->fcode_b = 1;
    if (type != 0)
        d->fcode_f = (int)get(b, 3);
    if (type == 2)
        d->fcode_b = (int)get(b, 3);
    if (!d->fcode_f)
        d->fcode_f = 1;
    if (!d->fcode_b)
        d->fcode_b = 1;
    if (b->over)
        return false;
    if ((d->need_key && type != 0) || // after a seek: from the next I VOP
        ((type == 1 || type == 3) && d->future < 0) || (type == 2 && (d->past < 0 || d->future < 0))) { // nothing to predict from
        pts_dropped(d, pts);
        return true;
    }
    d->need_key = false;
    int i = free_frame(d);
    if (i < 0)
        return false;
    Frame *f = &d->frames[i];
    if (!frame_alloc(d, f))
        return false;
    pts_add(d, pts);
    f->type = type;
    f->damaged = false;
    f->time = time;
    d->cur = f;
    d->mb = f->mb;
    d->stamp++;
    BState bs;
    memset(&bs, 0, sizeof(bs));
    if (type == 2) {
        bs.trd = (int)RT_MAX(d->anchor_gap, 1);
        bs.trb = (int)(d->anchor_gap - (d->last_anchor_time - time));
    }
    d->use_rvlc = d->partitioned && d->reversible && type != 2;
    int count = d->mbw * d->mbh, mbi = 0;
    bool ok = true;
    while (mbi < count) {
        int marker;
        if (d->resync && mbi > 0 && (marker = at_resync(d, b)) > 0) {
            int at = packet_header(d, b, marker);
            if (at < mbi || at >= count) {
                ok = false;
                break;
            }
            for (; mbi < at; mbi++) { // macroblocks the packets skipped over: lost
                if (type != 0 && d->future >= 0)
                    copy_mb(d, &d->frames[type == 2 ? d->past : d->future], mbi % d->mbw, mbi / d->mbw);
                else
                    fill_mb(d, mbi % d->mbw, mbi / d->mbw);
                f->damaged = true;
            }
            b_row_start(&bs);
        }
        int mx = mbi % d->mbw, my = mbi / d->mbw;
        if (!mx)
            b_row_start(&bs);
        d->mb[mbi].field = 0;
        int n = 1;
        bool good;
        if (d->partitioned && type != 2) {
            n = dp_packet(d, b, mbi);
            good = n > 0;
        } else {
            d->packet[mbi] = d->stamp;
            good = type == 0 ? i_mb(d, b, mx, my) : type == 2 ? b_mb(d, b, mx, my, &bs) : p_mb(d, b, mx, my);
        }
        if (!good || b->over) {
#ifdef MP4V_PROBES
            mp4v_probe_fail[0] = mbi;
            mp4v_probe_fail[1] = (int)b->pos;
            mp4v_probe_fail[2] = good;
#endif
            ok = false;
            break;
        }
        mbi += n;
    }
    if (!ok) { // the rest from the reference (or grey)
        f->damaged = true;
        d->damaged_mbs += count - mbi;
        for (; mbi < count; mbi++) {
            int mx = mbi % d->mbw, my = mbi / d->mbw;
            if (type != 0)
                copy_mb(d, &d->frames[type == 2 ? d->past : d->future], mx, my);
            else
                fill_mb(d, mx, my);
            d->mb[mbi].kind = 0;
            memset(d->mb[mbi].mv, 0, sizeof(d->mb[mbi].mv));
        }
    }
    if (type == 2)
        enqueue(d, i);
    else
        new_anchor(d, i);
    return true;
}

// ---------------------------------------------------------------------------
// Packets

// The next start code (00 00 01 xx) from p, or n.
static size_t next_start(const uint8_t *p, size_t n, size_t from)
{
    for (size_t i = from; i + 3 < n; i++)
        if (!p[i] && !p[i + 1] && p[i + 2] == 1)
            return i;
    return n;
}

// The packet's headers and VOPs. Its time goes with its last VOP: DivX packs an anchor with the B frame shown in
// the packet's slot.
static int walk(Mp4vDecoder *d, const uint8_t *data, size_t size, int64_t pts, bool headers_only, int *vops)
{
    int used = 0, total = 0, seen = 0;
    *vops = 0;
    for (size_t at = next_start(data, size, 0); at < size; at = next_start(data, size, at + 3))
        total += data[at + 3] == 0xb6;
    for (size_t at = next_start(data, size, 0); at < size;) {
        size_t end = next_start(data, size, at + 3);
        uint8_t code = data[at + 3];
        Bits b = { data + at + 4, end > at + 4 ? end - at - 4 : 0, 0, false };
        if (code == 0xb0 && end > at + 4) {
            d->info.profile = data[at + 4];
        } else if (code == 0xb2) {
            parse_user(d, data + at + 4, end - at - 4);
        } else if (code >= 0x20 && code <= 0x2f) {
            parse_vol(d, &b);
            used++;
        } else if (code == 0xb6 && !headers_only) {
            if (d->have_vol && !d->unsupported[0]) {
                bool coded = true;
                if (decode_vop(d, &b, ++seen == total ? pts : MP4V_NO_PTS, &coded))
                    used++;
                if (coded)
                    ++*vops;
            }
        } else if ((code & 0xfc) == 0x80 && !d->have_vol) {
            unsupported(d, "H.263 video (MPEG-4's short header)");
        }
        at = end;
    }
    return used;
}

Mp4vDecoder *mp4v_create(const uint8_t *config, size_t size)
{
    Mp4vDecoder *d = rt_alloc(sizeof(*d));
    if (!d || !(d->t = tables())) {
        rt_free(d);
        return NULL;
    }
    idct_init();
    d->info.profile = -1;
    d->past = d->future = d->pending = -1;
    d->need_key = true;
    if (config && size)
        mp4v_headers(d, config, size);
    return d;
}

void mp4v_destroy(Mp4vDecoder *d)
{
    if (!d)
        return;
    free_state(d);
    rt_free(d);
}

const Mp4vInfo *mp4v_info(const Mp4vDecoder *d)
{
    return &d->info;
}

void mp4v_headers(Mp4vDecoder *d, const uint8_t *data, size_t size)
{
    int vops;
    walk(d, data, size, MP4V_NO_PTS, true, &vops);
}

const char *mp4v_unsupported(const Mp4vDecoder *d)
{
    return d->unsupported[0] ? d->unsupported : NULL;
}

void mp4v_reset(Mp4vDecoder *d)
{
    for (int i = 0; i < FRAMES; i++)
        d->frames[i].ref = d->frames[i].queued = false;
    d->past = d->future = d->pending = -1;
    d->nqueue = 0;
    d->need_key = true;
    d->placeholders = 0;
    d->npts = 0;
}

bool mp4v_decode(Mp4vDecoder *d, const uint8_t *data, size_t size, int64_t pts)
{
    int vops;
    int used = walk(d, data, size, pts, false, &vops);
    if (vops > 1) { // packed: as many empty VOPs as were sent early follow, standing in for them
        d->placeholders = RT_MIN(d->placeholders + vops - 1, 8);
        d->info.packed = true;
    }
    return used > 0;
}

bool mp4v_output(Mp4vDecoder *d, Mp4vPicture *out, bool flush)
{
    if (!d->nqueue && flush && d->pending >= 0) {
        enqueue(d, d->pending);
        d->pending = -1;
    }
    if (!d->nqueue)
        return false;
    int i = d->queue[0];
    memmove(d->queue, d->queue + 1, (size_t)(--d->nqueue) * sizeof(d->queue[0]));
    Frame *f = &d->frames[i];
    f->queued = false;
    for (int p = 0; p < 3; p++) {
        out->plane[p] = f->plane[p];
        out->stride[p] = f->stride[p];
    }
    out->width = d->w;
    out->height = d->h;
    out->type = f->type;
    out->pts = pts_take(d);
    out->damaged = f->damaged;
    return true;
}
