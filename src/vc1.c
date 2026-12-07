// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc1.c - WMV 9 and VC-1 video decoder (see vc1.h): Simple, Main and Advanced
// profile, in Advanced progressive pictures, interlaced frames and field pairs
// (tools/wmvprobe/README.md says how far each is the same as Windows).
// Its code tables and scan orders were measured by building
// streams and reading what Windows' decoder made of them, and its rules checked
// the same way, against Windows' encoder's streams and random ones
// (tools/wmvprobe says how); nothing of that decoder is looked into. The VC-1
// specification wasn't used: the syntax came from what's generally known of the
// format, every piece of it tested against Windows, which corrected it often.
#include "vc1.h"
#include "bits.h"
#include "vc1_tables.h"

// ---------------------------------------------------------------------------
// Code tables: trees built once from vc1_tables.h

enum {
    T_DC = 0,
    T_AC = T_DC + 4,
    T_CBP_INTRA = T_AC + 8,
    T_CBP_INTER,
    T_MV = T_CBP_INTER + 4,
    T_TTMB = T_MV + 4,
    T_TTBLK = T_TTMB + 3,
    T_SUBBLK = T_TTBLK + 3,
    T_NORM6 = T_SUBBLK + 3,
    T_IMV, // interlaced frame P pictures
    T_ICBP = T_IMV + 4,
    T_2MVBP = T_ICBP + 8,
    T_4MVBP = T_2MVBP + 4,
    T_IMBMODE = T_4MVBP + 4,
    T_FMBMODE = T_IMBMODE + 8, // interlaced field P pictures
    T_FMV2 = T_FMBMODE + 16,
    T_COUNT = T_FMV2 + 8
};

#define FAST_BITS 9

typedef struct Tree {
    int16_t (*node)[2];
    uint16_t *fast; // by the next FAST_BITS bits: symbol << 4 | length, 0 if longer than that
} Tree;

static Tree trees[T_COUNT];

static void build_tree(Tree *t, const Vc1Code *codes, int n)
{
    int total = 1;
    for (int i = 0; i < n; i++)
        total += codes[i].len;
    t->node = rt_alloc((size_t)total * sizeof(t->node[0]));
    t->fast = rt_alloc(sizeof(uint16_t) << FAST_BITS);
    int next = 1;
    for (int sym = 0; sym < n; sym++) {
        int node = 0;
        for (int b = codes[sym].len - 1; b >= 0; b--) {
            int bit = (int)((codes[sym].code >> b) & 1);
            if (b == 0) {
                t->node[node][bit] = (int16_t)(-sym - 1);
            } else {
                if (!t->node[node][bit])
                    t->node[node][bit] = (int16_t)next++;
                node = t->node[node][bit];
            }
        }
        if (codes[sym].len <= FAST_BITS) {
            int free_bits = FAST_BITS - codes[sym].len;
            uint32_t first = codes[sym].code << free_bits;
            for (uint32_t k = 0; k < (1u << free_bits); k++)
                t->fast[first + k] = (uint16_t)(sym << 4 | codes[sym].len);
        }
    }
}

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (int i = 0; i < 4; i++)
        build_tree(&trees[T_DC + i], vc1_dc_codes[i], 120);
    for (int i = 0; i < 8; i++)
        build_tree(&trees[T_AC + i], vc1_ac_codes[i], vc1_ac_counts[i]);
    build_tree(&trees[T_CBP_INTRA], vc1_cbp_intra, 64);
    for (int i = 0; i < 4; i++) {
        build_tree(&trees[T_CBP_INTER + i], vc1_cbp_inter[i], 64);
        build_tree(&trees[T_MV + i], vc1_mv_codes[i], vc1_mv_counts[i]);
    }
    for (int i = 0; i < 3; i++) {
        build_tree(&trees[T_TTMB + i], vc1_ttmb[i], 16);
        build_tree(&trees[T_TTBLK + i], vc1_ttblk[i], 8);
        build_tree(&trees[T_SUBBLK + i], vc1_subblk[i], 15);
    }
    build_tree(&trees[T_NORM6], vc1_norm6, 64);
    for (int i = 0; i < 4; i++) {
        build_tree(&trees[T_IMV + i], vc1_imv[i], 72);
        build_tree(&trees[T_2MVBP + i], vc1_2mvbp[i], 4);
        build_tree(&trees[T_4MVBP + i], vc1_4mvbp[i], 16);
    }
    for (int i = 0; i < 8; i++) {
        build_tree(&trees[T_ICBP + i], vc1_icbp[i], 63);
        build_tree(&trees[T_IMBMODE + i], vc1_imbmode[i], i < 4 ? 9 : 15);
    }
    for (int i = 0; i < 16; i++)
        build_tree(&trees[T_FMBMODE + i], vc1_fmbmode[i], i < 8 ? 6 : 8);
#ifdef VC1_FMV2_N
    for (int i = 0; i < 8; i++)
        build_tree(&trees[T_FMV2 + i], vc1_fmv2[i], VC1_FMV2_N);
#endif
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

// The next symbol of a code, or -1 if the bits are no codeword.
static inline int vlc(Bits *b, int table)
{
    const Tree *t = &trees[table];
    uint32_t e = t->fast[bits_peek(b, FAST_BITS)];
    if (e) {
        bits_skip(b, e & 15);
        return (int)(e >> 4);
    }
    int node = 0;
    for (;;) {
        int v = t->node[node][bits_u1(b)];
        if (v < 0)
            return -v - 1;
        if (v == 0 || b->overrun)
            return -1;
        node = v;
    }
}

// ---------------------------------------------------------------------------
// The decoder's state

// A slice of a frame in Advanced profile: its macroblock rows start at this one, with nothing above them to predict from.
typedef struct Slice {
    int row;
    const uint8_t *data; // from its address on
    size_t size;
} Slice;

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3];
    int stride[2];
    int64_t pts;
    int type;
    bool damaged;
    int8_t map_y, map_uv; // range mapping to show it through: -1 none
    bool reduced; // stored at half the range: shown expanded, and converted where a frame of the other kind predicts from it
    bool shown_ready; // what's to be shown of it was put aside before it was converted
    uint8_t interlaced; // coded as an interlaced frame or a field pair: 1 the top field first, 2 the bottom
    // fields with intensity compensation (fp_ic*.py): the fields of the parities in icpar's bits as later fields read
    // them, compensated as often as P fields asked; shown as decoded (interlaced sequences only)
    uint8_t *icmem, *icplane[3];
    uint8_t icpar;
} Frame;

// What's kept of a block for those after it
typedef struct BlockInfo {
    int16_t dc;     // quantised DC, after prediction
    int16_t top[7]; // first row's AC, quantised
    int16_t left[7];
    int16_t mv[2];  // its motion vector, quarter pels (chroma blocks: the luma vector the chroma one came from)
    uint8_t coded;  // its bit of the coded pattern
    uint8_t intra;
    uint8_t q;      // its quantiser
    uint8_t qh;     // and its half step (qhalf)
    uint8_t pat;    // the 4x4 parts holding coefficients: 8 top left, 4 top right, 2 bottom left, 1 bottom right
    uint8_t edge;   // the same, as the block's outer edges go by it
    uint8_t split;  // the transform's inner edges: 1 horizontal, 2 vertical
    uint8_t one;    // of a macroblock with one vector
    uint8_t fmv;    // interlaced frames: its vector is a field's (blocks 0, 1 the top field's, 2, 3 the bottom's)
    uint8_t rsame;  // fields: its vector is from the reference field of the same parity (else the other)
} BlockInfo;

enum { MODE_1MV, MODE_MIXED, MODE_1MV_HPEL, MODE_HPEL_BILIN };

typedef struct Seq {
    int profile, frmrtq, bitrtq;
    bool loopfilter, multires, fastuvmc, extended_mv, vstransform, overlap, syncmarker, rangered, finterp, rtm, x8, fasttx, transtab;
    int dquant, max_b, quantizer;
    // Advanced profile
    bool advanced, have_seq, have_entry, broadcast, interlace, tfcntr, psf, postproc, panscan, refdist, extended_dmv;
    bool no_b; // the private data's first byte says there are no B frames: each frame is shown once decoded
    int hrd_buckets;
    int max_w, max_h;
    int coded_w, coded_h;  // Advanced: what the entry point says (later ones can't change it here)
    Vc1Info info;
    int map_y, map_uv; // range mapping: -1 none
} Seq;

enum { DQ_FOUR_EDGES, DQ_DOUBLE_EDGES, DQ_SINGLE_EDGE, DQ_ALL_MBS };

struct Vc1Decoder {
    Seq seq;
    int width, height, mbw, mbh;
    int cw, ch; // chroma planes' size in pixels
    BlockInfo *yb, *cb[2]; // per luma block (2 x mbw a row), per chroma block (mbw a row)
    uint8_t *plane_skip, *plane_type;
    Frame frames[3];
    Frame *cur, *ref;      // the frame being decoded, and the reference of P frames
    Frame *last, *prev;    // the latest anchor and the one before it
    Frame *held;           // an anchor waiting for its turn to be shown
    Frame *out;
    int64_t pts_queue[16]; // the timestamps of frames decoded and not yet shown
    int pts_count;
    int interlaced_logged; // interlaced pictures met (logged once)
    int16_t *smooth[3];    // intra blocks' samples before they're limited, for overlap smoothing
    Frame show;            // a frame of half range as shown
    bool reduced;          // the frame in hand is of half range
    Frame ic;              // the reference with intensity compensation applied
    bool ic_valid;         // the latest anchor had it: B frames also see the earlier anchor so
    int16_t (*col)[2];     // per macroblock: the latest anchor's vector
    // interlaced frames, per luma block: the latest anchor's vectors and their kind (0 by frame, 1 a field's, 2 intra);
    // a B picture's vectors each way; whether a block's are a field's (P pictures predict from ivec[0] too)
    int16_t (*icol)[2], (*ivec[2])[2];
    uint8_t *icolk, *ivecf;
    uint8_t *ivecu;        // B pictures: the ways a block's vectors really went (bit 0 forward, 1 backward)
    int idef[2][2];        // the macroblock in hand's direct vectors
    int ib_other;          // (which vector a block offers the way it didn't go: see icandidate)
    int kept;              // predicting a B macroblock's kept vector (see ipredict)
    int16_t (*mvf)[2], (*mvb)[2]; // per macroblock of a B frame: its vectors each way

    // the frame in hand
    int pq, pqindex;
    bool half, uniform;
    int ac_set_y, ac_set_c, dc_table;
    int esc_level_len, esc_run_len;
    int mode;
    bool skip_raw, type_raw;
    int mvtab, cbptab, tt_class;
    bool tt_frame;         // a transform type for the whole frame
    int tt_type;           // which: 0 8x8, 1 8x4, 2 4x8, 3 4x4
    int kx, ky, range_x, range_y;
    int rnd;
    int bfraction;         // of 256
    bool in_i;             // an I or BI frame
    bool overlap_on;       // smoothing across intra block edges
    // the quantiser per macroblock
    bool dquantfrm, dqbilevel;
    int dqprofile, dqedge, altpq;
    // Advanced profile
    uint8_t *plane_acpred, *plane_over;
    bool acpred_raw, over_raw;
    int fcm;               // the picture's coding: 0 progressive, 1 an interlaced frame, 2 a field
    int fptype;            // a field pair's types (FPTYPE)
    bool tff;              // the top field first
    int refdist;           // a field pair's distance to its reference
    int field;             // the field in hand: 0 first, 1 second
    int parity;            // its lines: 0 top, 1 bottom
    int full_h, full_mbh;  // the frame's height and macroblock rows (d->height and d->mbh are the field's in a field)
    int alloc_rows;        // the macroblock rows frames have room for
    bool mb_alt;           // the macroblock in hand is quantised by ALTPQUANT
    const uint8_t *field2; // the second field's data (behind 00 00 01 0C)
    size_t field2_size;
    // a P field: one reference (NUMREF 0) or two, which one (REFFIELD), its tables; the references (0 the field of the other
    // parity just before, 1 the anchor's of the same parity) and their parity
    bool numref, fmixed;
    int reffield, fmbmodetab;
    const Frame *fref[2];
    int fref_par[2];
    const Frame *cur_frame; // the field pair's frame
    // a B field: the backward references (as fref the forward ones), the way a block's vectors went and their references
    // each way (0 none, 1 the other parity's, 2 the same's), the anchor fields' vectors for direct macroblocks (by parity)
    const Frame *bref[2];
    int bref_par[2];
    int bdir;              // the direction being predicted (0 forward, 1 backward)
    bool bfield;           // decoding a B field
    int stab, sidx;        // the scaling tables of two references, and their index (see fscale)
    uint8_t *fbk[2];
    int16_t (*fcol[2])[2];
    uint8_t *fcolk[2];
    uint8_t *plane_fieldtx; // interlaced frames: a macroblock's luma transformed by fields
    bool fieldtx_raw;
    bool fourmv_switch;    // interlaced frame P: the macroblock modes of four vectors are in use
    int imbmodetab, imvtab, icbptab, bp2tab, bp4tab, dmvrange;
    int condover;
    uint8_t *rbsp;
    size_t rbsp_cap, rbsp_used;
    int slice_top;         // the macroblock row the slice starts at: nothing above it is available
    Slice *slices;
    int slice_count, slice_next;
};

static const uint8_t implicit_pq[32] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 29, 31 };

static int dc_step(int q)
{
    return q == 1 ? 2 : q == 2 ? 4 : q <= 4 ? 8 : q / 2 + 6;
}

// ---------------------------------------------------------------------------
// The inverse transform

// A w x h part of a block, 4 or 8 each way; coef[row * 8 + column], out the same.
static void idct_part(const int *coef, int w, int h, int *out)
{
    int a[64];
    for (int r = 0; r < h; r++) {
        const int *c = coef + r * 8;
        int *o = a + r * 8;
        if (w == 8) {
            if (!(c[0] | c[1] | c[2] | c[3] | c[4] | c[5] | c[6] | c[7])) {
                for (int x = 0; x < 8; x++)
                    o[x] = 0;
                continue;
            }
            int t0 = 12 * (c[0] + c[4]) + 4, t1 = 12 * (c[0] - c[4]) + 4;
            int t2 = 16 * c[2] + 6 * c[6], t3 = 6 * c[2] - 16 * c[6];
            int e0 = t0 + t2, e1 = t1 + t3, e2 = t1 - t3, e3 = t0 - t2;
            int o0 = 16 * c[1] + 15 * c[3] + 9 * c[5] + 4 * c[7];
            int o1 = 15 * c[1] - 4 * c[3] - 16 * c[5] - 9 * c[7];
            int o2 = 9 * c[1] - 16 * c[3] + 4 * c[5] + 15 * c[7];
            int o3 = 4 * c[1] - 9 * c[3] + 15 * c[5] - 16 * c[7];
            o[0] = (e0 + o0) >> 3;
            o[1] = (e1 + o1) >> 3;
            o[2] = (e2 + o2) >> 3;
            o[3] = (e3 + o3) >> 3;
            o[4] = (e3 - o3) >> 3;
            o[5] = (e2 - o2) >> 3;
            o[6] = (e1 - o1) >> 3;
            o[7] = (e0 - o0) >> 3;
        } else {
            int t0 = 17 * (c[0] + c[2]) + 4, t1 = 17 * (c[0] - c[2]) + 4;
            int t2 = 22 * c[1] + 10 * c[3], t3 = 10 * c[1] - 22 * c[3];
            o[0] = (t0 + t2) >> 3;
            o[1] = (t1 + t3) >> 3;
            o[2] = (t1 - t3) >> 3;
            o[3] = (t0 - t2) >> 3;
        }
    }
    if (h == 8) {
        for (int x = 0; x < w; x++) {
            int c0 = a[x], c1 = a[8 + x], c2 = a[16 + x], c3 = a[24 + x], c4 = a[32 + x], c5 = a[40 + x], c6 = a[48 + x], c7 = a[56 + x];
            int t0 = 12 * (c0 + c4) + 64, t1 = 12 * (c0 - c4) + 64;
            int t2 = 16 * c2 + 6 * c6, t3 = 6 * c2 - 16 * c6;
            int e0 = t0 + t2, e1 = t1 + t3, e2 = t1 - t3, e3 = t0 - t2;
            int o0 = 16 * c1 + 15 * c3 + 9 * c5 + 4 * c7;
            int o1 = 15 * c1 - 4 * c3 - 16 * c5 - 9 * c7;
            int o2 = 9 * c1 - 16 * c3 + 4 * c5 + 15 * c7;
            int o3 = 4 * c1 - 9 * c3 + 15 * c5 - 16 * c7;
            out[x] = (e0 + o0) >> 7;
            out[8 + x] = (e1 + o1) >> 7;
            out[16 + x] = (e2 + o2) >> 7;
            out[24 + x] = (e3 + o3) >> 7;
            out[32 + x] = (e3 - o3 + 1) >> 7;
            out[40 + x] = (e2 - o2 + 1) >> 7;
            out[48 + x] = (e1 - o1 + 1) >> 7;
            out[56 + x] = (e0 - o0 + 1) >> 7;
        }
    } else {
        for (int x = 0; x < w; x++) {
            int c0 = a[x], c1 = a[8 + x], c2 = a[16 + x], c3 = a[24 + x];
            int t0 = 17 * (c0 + c2) + 64, t1 = 17 * (c0 - c2) + 64;
            int t2 = 22 * c1 + 10 * c3, t3 = 10 * c1 - 22 * c3;
            out[x] = (t0 + t2) >> 7;
            out[8 + x] = (t1 + t3) >> 7;
            out[16 + x] = (t1 - t3) >> 7;
            out[24 + x] = (t0 - t2) >> 7;
        }
    }
}

static inline int iabs(int v)
{
    return v < 0 ? -v : v;
}

static inline uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void put_block(uint8_t *dst, int stride, const int *px)
{
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            dst[y * stride + x] = clip8(px[y * 8 + x]);
}

// ---------------------------------------------------------------------------
// Blocks

// The next AC coefficient: its run and level (signed). False if the bits are no codeword.
static bool read_ac(Vc1Decoder *d, Bits *b, int set, int *run, int *level, bool *last)
{
    const Vc1Code *codes = vc1_ac_codes[set];
    int s = vlc(b, T_AC + set);
    if (s < 0)
        return false;
    int lv, rn;
    bool neg;
    if (s == vc1_ac_counts[set] - 1) { // the escape, the table's last
        if (bits_u1(b)) { // a level beyond the code's: a code, then the level raised
            s = vlc(b, T_AC + set);
            if (s < 0 || s == vc1_ac_counts[set] - 1)
                return false;
            rn = codes[s].run;
            *last = codes[s].last;
            lv = codes[s].level + vc1_ac_delta_level[set][*last][rn];
            neg = bits_u1(b);
        } else if (bits_u1(b)) { // a run beyond the code's
            s = vlc(b, T_AC + set);
            if (s < 0 || s == vc1_ac_counts[set] - 1)
                return false;
            lv = codes[s].level;
            *last = codes[s].last;
            rn = codes[s].run + vc1_ac_delta_run[set][*last][lv] + 1;
            neg = bits_u1(b);
        } else { // all of it in fixed lengths; the first of a frame says how long
            *last = bits_u1(b);
            if (!d->esc_level_len) {
                if (d->pq < 8 || d->dquantfrm) {
                    d->esc_level_len = (int)bits_u(b, 3);
                    if (!d->esc_level_len)
                        d->esc_level_len = (int)bits_u(b, 2) + 8;
                } else {
                    int n = 0;
                    while (n < 6 && !bits_u1(b))
                        n++;
                    d->esc_level_len = n + 2;
                }
                d->esc_run_len = 3 + (int)bits_u(b, 2);
            }
            rn = (int)bits_u(b, d->esc_run_len);
            neg = bits_u1(b);
            lv = (int)bits_u(b, d->esc_level_len);
        }
    } else {
        rn = codes[s].run;
        lv = codes[s].level;
        *last = codes[s].last;
        neg = bits_u1(b);
    }
    *run = rn;
    *level = neg ? -lv : lv;
    return !b->overrun;
}

// The macroblock's quantiser, if the frame has them per macroblock.
static int read_mquant(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
    int q = d->pq;
    d->mb_alt = false;
    if (!d->dquantfrm)
        return q;
    int edges = 0;
    switch (d->dqprofile) {
    case DQ_ALL_MBS:
        if (d->dqbilevel) {
            d->mb_alt = bits_u1(b);
            q = d->mb_alt ? d->altpq : d->pq;
        } else {
            int diff = (int)bits_u(b, 3);
            q = diff != 7 ? d->pq + diff : (int)bits_u(b, 5);
        }
        break;
    case DQ_FOUR_EDGES:
        edges = 15;
        break;
    case DQ_SINGLE_EDGE:
        edges = 1 << d->dqedge;
        break;
    default:
        edges = (3 << d->dqedge) | (d->dqedge == 3 ? 1 : 0);
        break;
    }
    if (((edges & 1) && mbx == 0) || ((edges & 2) && mby == 0) || ((edges & 4) && mbx == d->mbw - 1) || ((edges & 8) && mby == d->mbh - 1)) {
        q = d->altpq;
        d->mb_alt = true;
    }
    return q < 1 ? 1 : q > 31 ? 31 : q;
}

// The half step a macroblock's quantiser q has: the picture's HALFQP when it's the picture's quantiser, PQUANT, not
// ALTPQUANT even of the same value (halfq.py in the notes: the random streams with ALTPQUANT as PQUANT, 40 of 40).
static inline int qhalf(const Vc1Decoder *d, int q)
{
    return q == d->pq && !d->mb_alt ? d->half : 0;
}

static inline int dq_scale(int v, int from, int to)
{
    return from == to ? v : (v * from * (int)((0x40000 + to / 2) / to) + 0x20000) >> 18;
}

// Fields' scans (ffuzz.py): I fields as progressive pictures; in P fields the interlaced frames' (inter blocks, and intra
// blocks whatever their AC prediction). (Bits for the probes: 1 I fields interlaced, 2 P intra interlaced, 4 P inter
// interlaced, 8 P intra as I, 16 P intra's AC prediction leaving the scan.)
int vc1_field_scan = 22;

// A block of an intra macroblock. i: 0-3 luma, 4 Cb, 5 Cr. In P frames only intra blocks count as neighbours and a block
// without any starts from 0, with 128 added to its pixels.
static bool intra_block(Vc1Decoder *d, Bits *b, int mbx, int mby, int i, bool coded, bool acpred, int q, bool in_i, uint8_t *dst, int stride)
{
    int plane = i < 4 ? 0 : i - 3;
    BlockInfo *base = plane ? d->cb[plane - 1] : d->yb;
    int bw = plane ? d->mbw : 2 * d->mbw;
    int bx = plane ? mbx : 2 * mbx + (i & 1), by = plane ? mby : 2 * mby + (i >> 1);
    BlockInfo *me = base + (size_t)by * bw + bx;

    // DC
    int table = T_DC + d->dc_table * 2 + (plane ? 1 : 0);
    int s = vlc(b, table);
    if (s < 0)
        return false;
    int diff = 0;
    if (s == 119) { // the escape
        diff = (int)bits_u(b, q == 1 ? 10 : q == 2 ? 9 : 8);
    } else if (s) {
        diff = s;
        if (q == 1)
            diff = (diff << 2) + (int)bits_u(b, 2) - 3;
        else if (q == 2)
            diff = (diff << 1) + (int)bits_u1(b) - 1;
    }
    if (diff && bits_u1(b))
        diff = -diff;

    int step = dc_step(q);
    int top_limit = plane ? d->slice_top : 2 * d->slice_top;
    bool has_a = bx > 0, has_c = by > top_limit;
    bool use_a = has_a, use_c = has_c;
    if (!in_i) {
        use_a = has_a && me[-1].intra;
        use_c = has_c && me[-bw].intra;
    }
    bool smooth = in_i && (d->overlap_on || d->seq.advanced); // starts from 0, with 128 added to its pixels
    int def = in_i && !smooth ? (1024 + step / 2) / step : 0;
    int ad = def, cd = def, bd = def;
    if (has_a && (in_i || use_a))
        ad = dq_scale(me[-1].dc, dc_step(me[-1].q), step);
    if (has_c && (in_i || use_c))
        cd = dq_scale(me[-bw].dc, dc_step(me[-bw].q), step);
    if (has_a && has_c)
        bd = in_i || me[-bw - 1].intra ? dq_scale(me[-bw - 1].dc, dc_step(me[-bw - 1].q), step) : 0;
    bool from_top;
    if ((in_i && !d->seq.advanced) || (use_a && use_c))
        from_top = iabs(ad - bd) < iabs(bd - cd);
    else
        from_top = use_c;
    int dc = (from_top ? cd : ad) + diff;
    me->dc = (int16_t)dc;

    // AC
    int coef[64] = { 0 };
    // (in interlaced pictures a block with no neighbour at all is scanned as if not predicted: iscan_edge.py)
    bool ilscan = d->fcm == 1 || (d->fcm == 2 && (in_i ? vc1_field_scan & 1 : vc1_field_scan & 2));
    bool as_i = d->fcm == 2 && !in_i && (vc1_field_scan & 8);
    bool scan_acp = acpred && !(d->fcm == 2 && !in_i && (vc1_field_scan & 16));
    const uint8_t *scan = !in_i && !ilscan && !as_i ? vc1_scan_8x8 : scan_acp && !(ilscan && !use_a && !use_c) ? vc1_scan_intra[from_top ? 2 : 1]
                        : ilscan ? vc1_scan_intra_interlaced : vc1_scan_intra[0];
    int set = plane ? d->ac_set_c : d->ac_set_y;
    if (coded) {
        int pos = 0;
        bool last = false;
        while (!last) {
            int run, level;
            if (!read_ac(d, b, set, &run, &level, &last))
                return false;
            pos += run + 1;
            if (pos > 63)
                return false;
            coef[scan[pos]] = level;
        }
    }
    int q1 = 2 * q + qhalf(d, q) - 1;
    if (acpred) { // the neighbour's first row or column, quantised
        if (from_top && use_c) {
            int q2 = 2 * me[-bw].q + me[-bw].qh - 1;
            for (int k = 0; k < 7; k++)
                coef[k + 1] += dq_scale(me[-bw].top[k], q2, q1);
        } else if (!from_top && use_a) {
            int q2 = 2 * me[-1].q + me[-1].qh - 1;
            for (int k = 0; k < 7; k++)
                coef[(k + 1) * 8] += dq_scale(me[-1].left[k], q2, q1);
        }
    }
    for (int k = 0; k < 7; k++) {
        me->top[k] = (int16_t)coef[k + 1];
        me->left[k] = (int16_t)coef[(k + 1) * 8];
    }
    me->intra = 1;
    me->q = (uint8_t)q;
    me->qh = (uint8_t)qhalf(d, q);
    me->pat = 15;
    me->edge = coded ? 15 : 0;
    me->split = 0;
    me->mv[0] = me->mv[1] = 0;

    // to values
    int scale = 2 * q + qhalf(d, q);
    for (int k = 1; k < 64; k++) {
        int c = coef[k];
        if (c) {
            c *= scale;
            if (!d->uniform)
                c += coef[k] > 0 ? q : -q;
            coef[k] = c;
        }
    }
    coef[0] = dc * step;
    int px[64];
    idct_part(coef, 8, 8, px);
    if (!in_i || smooth)
        for (int k = 0; k < 64; k++)
            px[k] += 128;
    if (d->overlap_on) { // (laid out as the picture is, a field block's lines among the other field's)
        int16_t *o = d->smooth[plane] + (dst - d->cur->plane[plane]);
        for (int y = 0; y < 8; y++, o += stride)
            for (int x = 0; x < 8; x++)
                o[x] = (int16_t)px[y * 8 + x];
    }
    put_block(dst, stride, px);
    return true;
}

// The prediction of a luma block's coded bit from those to its left (a), above left (b) and above (c).
static int predict_coded(const Vc1Decoder *d, int mbx, int mby, int i)
{
    int bw = 2 * d->mbw, bx = 2 * mbx + (i & 1), by = 2 * mby + (i >> 1);
    const BlockInfo *me = d->yb + (size_t)by * bw + bx;
    bool has_c = by > 2 * d->slice_top;
    int a = bx > 0 ? me[-1].coded : 0, c = has_c ? me[-bw].coded : 0, bb = bx > 0 && has_c ? me[-bw - 1].coded : 0;
    return bb == c ? a : c;
}

// Where luma block i of a macroblock goes, and its line stride: by fields, the upper two blocks are the top field's lines
// and the lower two the bottom field's.
static uint8_t *luma_block(uint8_t *mb, int sy, int i, bool field, int *stride)
{
    *stride = field ? 2 * sy : sy;
    return field ? mb + (size_t)(i >> 1) * sy + (size_t)(i & 1) * 8 : mb + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8;
}

static bool intra_mb(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
    int k = mby * d->mbw + mbx;
    bool field = false;
    if (d->fcm == 1) {
        field = d->fieldtx_raw ? bits_u1(b) : d->plane_fieldtx[k];
        d->plane_fieldtx[k] = field; // (for the loop filter)
    }
    int pattern = vlc(b, T_CBP_INTRA);
    if (pattern < 0)
        return false;
    bool acpred = !d->seq.advanced || d->acpred_raw ? bits_u1(b) : d->plane_acpred[k];
    if (d->condover == 3 && d->over_raw)
        d->plane_over[k] = (uint8_t)bits_u1(b);
    int q = read_mquant(d, b, mbx, mby);
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    uint8_t *y = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    for (int i = 0; i < 6; i++) {
        bool coded = (pattern >> (5 - i)) & 1;
        if (i < 4) {
            coded ^= predict_coded(d, mbx, mby, i);
            d->yb[(size_t)(2 * mby + (i >> 1)) * 2 * d->mbw + 2 * mbx + (i & 1)].coded = coded;
        }
        int st = sc;
        uint8_t *dst = i < 4 ? luma_block(y, sy, i, field, &st) : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
        if (!intra_block(d, b, mbx, mby, i, coded, acpred, q, true, dst, st))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The loop filter

// One line across an edge (between p[-across] and p[0]). True if the line says to filter.
static bool filter_line(uint8_t *p, int across, int pq)
{
    int a0 = (2 * (p[-2 * across] - p[1 * across]) - 5 * (p[-1 * across] - p[0]) + 4) >> 3;
    int a0abs = iabs(a0);
    if (a0abs >= pq)
        return false;
    int a1 = iabs((2 * (p[-4 * across] - p[-1 * across]) - 5 * (p[-3 * across] - p[-2 * across]) + 4) >> 3);
    int a2 = iabs((2 * (p[0] - p[3 * across]) - 5 * (p[1 * across] - p[2 * across]) + 4) >> 3);
    if (a1 >= a0abs && a2 >= a0abs)
        return false;
    int diff = p[-1 * across] - p[0];
    int clip = iabs(diff) >> 1;
    if (!clip)
        return false;
    int a3 = RT_MIN(a1, a2);
    int d = 5 * (a3 - a0abs);
    int dneg = d < 0;
    d = iabs(d) >> 3;
    if ((dneg ^ (a0 < 0)) != (diff < 0))
        return true;
    d = RT_MIN(d, clip);
    if (dneg ^ (a0 < 0))
        d = -d;
    p[-1 * across] = clip8(p[-1 * across] - d);
    p[0] = clip8(p[0] + d);
    return true;
}

// An edge of len lines: each group of 4 goes by its third line.
static void filter_edge(uint8_t *p, int across, int along, int len, int pq)
{
    for (int i = 0; i + 4 <= len; i += 4, p += 4 * along) {
        if (filter_line(p + 2 * along, across, pq)) {
            filter_line(p, across, pq);
            filter_line(p + along, across, pq);
            filter_line(p + 3 * along, across, pq);
        }
    }
}

// One plane's edges: first all horizontal ones, block edges then those inside blocks, then all vertical ones.
// An edge between blocks is filtered whole if one of them is intra or their vectors differ, else on the sides where
// either holds coefficients.
static bool lf_inner = false; // (every block edge, and the inner ones of split transforms too: B fields)

static void filter_plane(uint8_t *plane, int stride, const BlockInfo *info, int bw, int bh, int pq, bool luma, bool all, bool quirk, bool adv, const Slice *slices, int slice_count)
{
    int per_row = luma ? 2 : 1;
    for (int by = 1; by < bh; by++) {
        bool at_slice = false;
        if (by % per_row == 0)
            for (int k = 0; k < slice_count; k++)
                at_slice |= slices[k].row == by / per_row;
        if (at_slice)
            continue;
        for (int bx = 0; bx < bw; bx++) {
            const BlockInfo *a = info + (size_t)(by - 1) * bw + bx, *c = a + bw;
            uint8_t *p = plane + (size_t)by * 8 * stride + (size_t)bx * 8;
            if (all || a->intra || c->intra || a->mv[0] != c->mv[0] || a->mv[1] != c->mv[1] || a->rsame != c->rsame || (quirk && c->one)) {
                filter_edge(p, stride, 1, 8, pq);
            } else {
                if ((a->edge & 2) || (c->edge & 8))
                    filter_edge(p, stride, 1, 4, pq);
                if ((a->edge & 1) || (c->edge & 4))
                    filter_edge(p + 4, stride, 1, 4, pq);
            }
        }
    }
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            const BlockInfo *c = info + (size_t)by * bw + bx;
            if ((all && !lf_inner) || !(c->split & 1))
                continue;
            uint8_t *p = plane + ((size_t)by * 8 + 4) * stride + (size_t)bx * 8;
            if (c->pat & 10)
                filter_edge(p, stride, 1, 4, pq);
            if (c->pat & 5)
                filter_edge(p + 4, stride, 1, 4, pq);
        }
    for (int by = 0; by < bh; by++)
        for (int bx = 1; bx < bw; bx++) {
            const BlockInfo *c = info + (size_t)by * bw + bx, *a = c - 1;
            uint8_t *p = plane + (size_t)by * 8 * stride + (size_t)bx * 8;
            if (all || a->intra || c->intra || a->mv[0] != c->mv[0] || a->mv[1] != c->mv[1] || a->rsame != c->rsame || (quirk && c->one)) {
                filter_edge(p, 1, stride, 8, pq);
            } else {
                // (between a luma macroblock's lower two blocks, Windows goes by the upper right block instead of the left)
                int left = luma && !adv && (bx & 1) && (by & 1) ? c[-bw].edge : a->edge;
                if ((left & 4) || (c->edge & 8))
                    filter_edge(p, 1, stride, 4, pq);
                if ((left & 1) || (c->edge & 2))
                    filter_edge(p + 4 * stride, 1, stride, 4, pq);
            }
        }
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            const BlockInfo *c = info + (size_t)by * bw + bx;
            if ((all && !lf_inner) || !(c->split & 2))
                continue;
            uint8_t *p = plane + (size_t)by * 8 * stride + (size_t)bx * 8 + 4;
            if (c->pat & 12)
                filter_edge(p, 1, stride, 4, pq);
            if (c->pat & 3)
                filter_edge(p + 4 * stride, 1, stride, 4, pq);
        }
}

// An interlaced frame's plane (an I or BI picture: every edge), as fields (lf_ifr.py): horizontal edges within each field,
// at macroblock edges and, in macroblocks by frame, at their eighth line; then vertical edges every 8 columns, in groups
// of four lines of one field. n: a macroblock's size in the plane.
// P pictures (lf_ifp.py, lf_ifp5.py): the same block edges whatever the blocks hold (a macroblock of field vectors
// without coefficients counts as by fields), and the edges inside split transforms where the coefficients on either
// side ask, as progressive does for 8x4 and 4x8; a 4x4 transform's edges whole if it has any. The
// order is the picture's: horizontal edges top to bottom in each macroblock, then vertical ones left to right in each
// band of 8 lines and each field. A group inside a transform whose reach would leave the picture isn't filtered.
// info: the plane's blocks (NULL in I pictures, which have no split transforms).
typedef struct LfEdge {
    int16_t y, x;
} LfEdge;

static void filter_plane_interlaced(uint8_t *plane, int stride, int mbw, int mbh, int n, int pq, const uint8_t *fieldtx, const BlockInfo *info)
{
    bool luma = n == 16;
    int bw = luma ? 2 * mbw : mbw, h = mbh * n;
    for (int mby = 0; mby < mbh; mby++)
        for (int mbx = 0; mbx < mbw; mbx++) {
            LfEdge e[40];
            int ne = 0;
            bool ftx = luma && fieldtx[mby * mbw + mbx];
            int x0 = mbx * n;
            for (int par = 0; par < 2; par++)
                for (int x = x0; x < x0 + n; x += 4) {
                    if (mby)
                        e[ne++] = (LfEdge){ (int16_t)(mby * n + par), (int16_t)x };
                    if (luma && !ftx)
                        e[ne++] = (LfEdge){ (int16_t)(mby * n + 8 + par), (int16_t)x };
                }
            for (int b = 0; info && b < (luma ? 4 : 1); b++) {
                int col = luma ? b & 1 : 0, row = luma ? b >> 1 : 0;
                const BlockInfo *c = info + (size_t)(mby * (luma ? 2 : 1) + row) * bw + mbx * (luma ? 2 : 1) + col;
                if (!(c->split & 1))
                    continue;
                bool four = c->split == 3; // (4x4: the whole edge, both ways, lf_ifp5.py)
                for (int half = 0; half < 2; half++) {
                    if (!(four ? c->pat : c->pat & (half ? 5 : 10)))
                        continue;
                    int x = x0 + col * 8 + half * 4;
                    for (int par = 0; par < 2; par++) {
                        int y = ftx ? (par ? -1 : mby * 16 + row + 8) : mby * n + row * 8 + 4 + par;
                        if (y >= 0 && y - 8 >= 0 && y + 6 < h)
                            e[ne++] = (LfEdge){ (int16_t)y, (int16_t)x };
                    }
                }
            }
            for (int i = 1; i < ne; i++) // in order of line, then column
                for (int j = i; j > 0 && (e[j - 1].y > e[j].y || (e[j - 1].y == e[j].y && e[j - 1].x > e[j].x)); j--) {
                    LfEdge s = e[j];
                    e[j] = e[j - 1];
                    e[j - 1] = s;
                }
            for (int i = 0; i < ne; i++)
                filter_edge(plane + (size_t)e[i].y * stride + e[i].x, 2 * stride, 1, 4, pq);
        }
    for (int mby = 0; mby < mbh; mby++)
        for (int band = 0; band < n / 8; band++)
            for (int par = 0; par < 2; par++) {
                int y = mby * n + band * 8;
                for (int x = 4; x < mbw * n; x += 4) {
                    bool inner = x & 4;
                    if (inner) {
                        if (!info)
                            continue;
                        int mbx = x / n, col = luma ? (x % 16) / 8 : 0;
                        bool ftx = luma && fieldtx[mby * mbw + mbx];
                        int row = ftx ? par : band;
                        const BlockInfo *c = info + (size_t)(mby * (luma ? 2 : 1) + (luma ? row : 0)) * bw + mbx * (luma ? 2 : 1) + col;
                        if (!(c->split & 2))
                            continue;
                        if (ftx && c->split != 3 ? !(c->pat & (band ? 3 : 12)) : !c->pat)
                            continue;
                    }
                    filter_edge(plane + (size_t)(y + par) * stride + x, 1, 2 * stride, 4, pq);
                }
            }
}
// ---------------------------------------------------------------------------
// Overlap smoothing

// Across the edge between p[-across] and p[0]; n lines along. Rounding alternates from line to line. This happens before
// samples are limited to 8 bits.
static void smooth_edge(int16_t *p, int across, int along, int n)
{
    int rnd = 0;
    for (int i = 0; i < n; i++, p += along, rnd = !rnd) {
        int a = p[-2 * across], b = p[-across], c = p[0], e = p[across];
        int d1 = (a - e + 3 + rnd) >> 3, d2 = (a - e + b - c + 4 - rnd) >> 3;
        p[-2 * across] = (int16_t)(a - d1);
        p[-across] = (int16_t)(b - d2);
        p[0] = (int16_t)(c + d2);
        p[across] = (int16_t)(e + d1);
    }
}

// All edges between intra blocks that want it: those across lines first, then those along them, and the result into the
// picture. over: a flag per macroblock, or NULL for all. In interlaced frames only edges across lines (ov_ifr.py).
static void smooth_plane(int16_t *samples, uint8_t *plane, int stride, const BlockInfo *info, int bw, int bh, const uint8_t *over, int per_mb, const Slice *slices, int slice_count, bool interlaced)
{
    int mbw = bw / per_mb;
    for (int by = 0; by < bh; by++)
        for (int bx = 1; bx < bw; bx++) {
            const BlockInfo *c = info + (size_t)by * bw + bx, *a = c - 1;
            if (!a->intra || !c->intra)
                continue;
            if (over && (!over[(by / per_mb) * mbw + (bx - 1) / per_mb] || !over[(by / per_mb) * mbw + bx / per_mb]))
                continue;
            smooth_edge(samples + (size_t)by * 8 * stride + (size_t)bx * 8, 1, stride, 8);
        }
    for (int by = interlaced ? bh : 1; by < bh; by++) {
        bool at_slice = false;
        if (by % per_mb == 0)
            for (int k = 0; k < slice_count; k++)
                at_slice |= slices[k].row == by / per_mb;
        if (at_slice)
            continue;
        for (int bx = 0; bx < bw; bx++) {
            const BlockInfo *c = info + (size_t)by * bw + bx, *a = c - bw;
            if (!a->intra || !c->intra)
                continue;
            if (over && (!over[((by - 1) / per_mb) * mbw + bx / per_mb] || !over[(by / per_mb) * mbw + bx / per_mb]))
                continue;
            smooth_edge(samples + (size_t)by * 8 * stride + (size_t)bx * 8, stride, 1, 8);
        }
    }
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            if (!info[(size_t)by * bw + bx].intra)
                continue;
            const int16_t *o = samples + (size_t)by * 8 * stride + (size_t)bx * 8;
            uint8_t *d = plane + (size_t)by * 8 * stride + (size_t)bx * 8;
            for (int y = 0; y < 8; y++, o += stride, d += stride)
                for (int x = 0; x < 8; x++)
                    d[x] = clip8(o[x]);
        }
}

// ---------------------------------------------------------------------------
// Motion compensation

// The rectangle at (x, y) of a plane, read with coordinates held to the plane: a pointer into the plane if it's inside.
static const uint8_t *fetch(const uint8_t *plane, int stride, int pw, int ph, int x, int y, int w, int h, uint8_t *tmp, int *out_stride, bool by_fields)
{
    if (x >= 0 && y >= 0 && x + w <= pw && y + h <= ph) {
        *out_stride = stride;
        return plane + (size_t)y * stride + x;
    }
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (by_fields) // (an interlaced frame: lines beyond the picture repeat the nearest of their own field)
            yy = yy < 0 ? (yy & 1) : yy >= ph ? ph - 2 + ((yy ^ ph) & 1) : yy;
        else
            yy = yy < 0 ? 0 : yy >= ph ? ph - 1 : yy;
        const uint8_t *row = plane + (size_t)yy * stride;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            xx = xx < 0 ? 0 : xx >= pw ? pw - 1 : xx;
            tmp[j * 32 + i] = row[xx];
        }
    }
    *out_stride = 32;
    return tmp;
}

static const int8_t bicubic[4][4] = { { 0, 0, 0, 0 }, { -4, 53, 18, -3 }, { -1, 9, 9, -1 }, { -3, 18, 53, -4 } };

// A plane of a reference as motion compensation reads it: a frame's, or one field's (every other line).
typedef struct View {
    const uint8_t *p;
    int stride, w, h;
    bool by_fields; // lines beyond the picture: those of their field
} View;

static void mc_luma_at(const Vc1Decoder *d, View v, uint8_t *dst, int stride, int x, int y, int w, int h, int mx, int my);

// A luma block's prediction from the reference at (x, y) + vector (quarter pels).
static void mc_luma(const Vc1Decoder *d, const Frame *ref, uint8_t *dst, int stride, int x, int y, int w, int h, int mx, int my)
{
    // the reference ends at the macroblocks' edge, in Advanced profile at the picture's
    View v = { ref->plane[0], ref->stride[0], d->seq.advanced ? d->width : d->mbw * 16, d->seq.advanced ? d->height : d->mbh * 16, d->fcm == 1 };
    mc_luma_at(d, v, dst, stride, x, y, w, h, mx, my);
}

static void mc_luma_at(const Vc1Decoder *d, View v, uint8_t *dst, int stride, int x, int y, int w, int h, int mx, int my)
{
    int pw = v.w, ph = v.h;
    int sx = x + (mx >> 2), sy = y + (my >> 2);
    int fx = mx & 3, fy = my & 3;
    int rnd = d->rnd;
    // Main holds a position just outside the frame by where the macroblock would land, not the block; it keeps its fraction,
    // which at the top and left can reach back into the picture
    if (!d->seq.advanced) {
        sx = sx < (x & 15) - 16 ? (x & 15) - 16 : sx > pw ? pw : sx;
        sy = sy < (y & 15) - 16 ? (y & 15) - 16 : sy > ph ? ph : sy;
    }
    uint8_t tmp[32 * 32];
    int ss;
    if (d->mode == MODE_HPEL_BILIN) {
        const uint8_t *src = fetch(v.p, v.stride, pw, ph, sx, sy, w + 1, h + 1, tmp, &ss, v.by_fields);
        fx >>= 1;
        fy >>= 1;
        for (int j = 0; j < h; j++, src += ss, dst += stride) {
            if (fx && fy) {
                for (int i = 0; i < w; i++)
                    dst[i] = (uint8_t)((src[i] + src[i + 1] + src[i + ss] + src[i + ss + 1] + 2 - rnd) >> 2);
            } else if (fx) {
                for (int i = 0; i < w; i++)
                    dst[i] = (uint8_t)((src[i] + src[i + 1] + 1 - rnd) >> 1);
            } else if (fy) {
                for (int i = 0; i < w; i++)
                    dst[i] = (uint8_t)((src[i] + src[i + ss] + 1 - rnd) >> 1);
            } else {
                memcpy(dst, src, (size_t)w);
            }
        }
        return;
    }
    const uint8_t *src = fetch(v.p, v.stride, pw, ph, sx - 1, sy - 1, w + 3, h + 3, tmp, &ss, v.by_fields);
    src += ss + 1;
    if (!fx && !fy) {
        for (int j = 0; j < h; j++, src += ss, dst += stride)
            memcpy(dst, src, (size_t)w);
    } else if (!fx || !fy) {
        // one way: quarter positions in 64ths, the half position in 16ths; rounding goes opposite ways across and down
        int f = fx ? fx : fy, step = fx ? 1 : ss;
        const int8_t *c = bicubic[f];
        int r = (f == 2 ? 8 : 32) - (fx ? rnd : 1 - rnd), shift = f == 2 ? 4 : 6;
        for (int j = 0; j < h; j++, src += ss, dst += stride)
            for (int i = 0; i < w; i++)
                dst[i] = clip8((c[0] * src[i - step] + c[1] * src[i] + c[2] * src[i + step] + c[3] * src[i + 2 * step] + r) >> shift);
    } else {
        static const uint8_t shifts[4] = { 0, 5, 1, 5 };
        int shift = (shifts[fx] + shifts[fy]) >> 1;
        int r = (1 << (shift - 1)) + rnd - 1;
        int16_t mid[16 * 19 + 3];
        const int8_t *fv = bicubic[fy], *fh = bicubic[fx];
        int16_t *m = mid;
        for (int j = 0; j < h; j++, src += ss, m += 19) // the columns first, with one to the left and two to the right
            for (int i = -1; i < w + 2; i++)
                m[i + 1] = (int16_t)((fv[0] * src[i - ss] + fv[1] * src[i] + fv[2] * src[i + ss] + fv[3] * src[i + 2 * ss] + r) >> shift);
        m = mid;
        r = 64 - rnd;
        for (int j = 0; j < h; j++, m += 19, dst += stride)
            for (int i = 0; i < w; i++)
                dst[i] = clip8((fh[0] * m[i] + fh[1] * m[i + 1] + fh[2] * m[i + 2] + fh[3] * m[i + 3] + r) >> 7);
    }
}

// A chroma block's prediction: 8 x 8 at (x, y) of plane c, with a chroma vector in quarter pels.
static void mc_chroma_at(const Vc1Decoder *d, View v, uint8_t *dst, int stride, int x, int y, int w, int h, int mx, int my);

static void mc_chroma(const Vc1Decoder *d, const Frame *ref, int c, uint8_t *dst, int stride, int x, int y, int mx, int my)
{
    View v = { ref->plane[c], ref->stride[1], d->seq.advanced ? (d->width + 1) / 2 : d->mbw * 8, d->seq.advanced ? (d->height + 1) / 2 : d->mbh * 8, d->fcm == 1 };
    mc_chroma_at(d, v, dst, stride, x, y, 8, 8, mx, my);
}

// A w x h chroma block (up to 8 x 8) at (x, y) of a plane view.
static void mc_chroma_at(const Vc1Decoder *d, View v, uint8_t *dst, int stride, int x, int y, int w, int h, int mx, int my)
{
    int pw = v.w, ph = v.h;
    int sx = x + (mx >> 2), sy = y + (my >> 2);
    int fx = (mx & 3) * 2, fy = (my & 3) * 2;
    // (progressive: a block may lie at most 8 outside the picture; interlaced frames, their lines beyond repeating by fields,
    // aren't held: four vectors' 4 x 4 chroma blocks, ifuzz.py)
    if (!v.by_fields) {
        sx = sx < -8 ? -8 : sx > pw ? pw : sx;
        sy = sy < -8 ? -8 : sy > ph ? ph : sy;
    }
    uint8_t tmp[32 * 32];
    int ss;
    const uint8_t *src = fetch(v.p, v.stride, pw, ph, sx, sy, w + 1, h + 1, tmp, &ss, v.by_fields);
    int a = (8 - fx) * (8 - fy), b = fx * (8 - fy), e = (8 - fx) * fy, g = fx * fy;
    int r = 32 - 4 * d->rnd;
    for (int j = 0; j < h; j++, src += ss, dst += stride)
        for (int i = 0; i < w; i++)
            dst[i] = (uint8_t)((a * src[i] + b * src[i + 1] + e * src[i + ss] + g * src[i + ss + 1] + r) >> 6);
}

// The chroma vector of a luma vector, and that vector as predictions use it.
static inline int chroma_mv(int v)
{
    return (v + ((v & 3) == 3)) >> 1;
}

static inline int chroma_final(const Vc1Decoder *d, int v)
{
    if (d->seq.fastuvmc)
        v += v < 0 ? (v & 1) : -(v & 1);
    return v;
}

// ---------------------------------------------------------------------------
// Inter blocks

static int read_tri(Bits *b)
{
    return !bits_u1(b) ? 0 : 1 + (int)bits_u1(b);
}

// One part's coefficients: run and level to values, then to pixels added to the prediction at dst.
static bool inter_part(Vc1Decoder *d, Bits *b, const uint8_t *scan, int n, int w, int h, int q, uint8_t *dst, int stride)
{
    int coef[64] = { 0 };
    int pos = 0;
    bool last = false;
    int scale = 2 * q + qhalf(d, q);
    while (!last) {
        int run, level;
        if (!read_ac(d, b, d->ac_set_c, &run, &level, &last))
            return false;
        pos += run;
        if (pos >= n)
            return false;
        int c = level * scale;
        if (!d->uniform)
            c += level > 0 ? q : -q;
        coef[scan[pos]] = c;
        pos++;
    }
    int px[64];
    idct_part(coef, w, h, px);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            dst[y * stride + x] = clip8(dst[y * stride + x] + px[y * 8 + x]);
    return true;
}

// The transform types of a macroblock as they go from block to block.
typedef struct TtState {
    int mb_shape;    // the macroblock's code, for its first coded block
    bool mb_wide;    // that code holds for the macroblock's other blocks
    bool first;      // no block coded yet
} TtState;

// '0' both halves, '10' the second, '11' the first: as 2 first, 1 second.
static int read_halves(Bits *b)
{
    if (!bits_u1(b))
        return 3;
    return bits_u1(b) ? 2 : 1;
}

// A coded inter block: i: 0-3 luma, 4 Cb, 5 Cr; dst holds its prediction.
static bool inter_block(Vc1Decoder *d, Bits *b, BlockInfo *me, TtState *tt, int q, uint8_t *dst, int stride)
{
    int shape, parts = 0; // parts: of 8x4 and 4x8 2 first, 1 second; of 4x4 the sub-block pattern
    bool read_sub = false;
    if (d->tt_frame) {
        static const uint8_t whole[4] = { VC1_TT_8X8, VC1_TT_8X4, VC1_TT_4X8, VC1_TT_4X4 };
        shape = whole[d->tt_type];
        if (shape == VC1_TT_8X4 || shape == VC1_TT_4X8)
            read_sub = true;
    } else if (tt->first) {
        shape = tt->mb_shape;
    } else if (tt->mb_wide) {
        shape = tt->mb_shape;
        if (shape >= VC1_TT_8X4_TOP && shape <= VC1_TT_8X4)
            shape = VC1_TT_8X4;
        else if (shape >= VC1_TT_4X8_LEFT && shape <= VC1_TT_4X8)
            shape = VC1_TT_4X8;
        if (shape == VC1_TT_8X4 || shape == VC1_TT_4X8)
            read_sub = true;
    } else {
        int s = vlc(b, T_TTBLK + d->tt_class);
        if (s < 0)
            return false;
        shape = vc1_ttblk[d->tt_class][s].run;
        if (!d->seq.advanced && !d->seq.rtm && shape != VC1_TT_8X8 && shape != VC1_TT_4X4) {
            // without the flag, the choice of halves follows here too, and has the last word
            shape = shape <= VC1_TT_8X4 ? VC1_TT_8X4 : VC1_TT_4X8;
            read_sub = true;
        }
    }
    tt->first = false;
    if (read_sub) {
        parts = read_halves(b);
    } else {
        switch (shape) {
        case VC1_TT_8X4_TOP:
        case VC1_TT_4X8_LEFT:
            parts = 2;
            break;
        case VC1_TT_8X4_BOTTOM:
        case VC1_TT_4X8_RIGHT:
            parts = 1;
            break;
        case VC1_TT_8X4:
        case VC1_TT_4X8:
            parts = 3;
            break;
        default:
            break;
        }
    }
    if (shape == VC1_TT_4X4) {
        int s = vlc(b, T_SUBBLK + d->tt_class);
        if (s < 0)
            return false;
        parts = vc1_subblk[d->tt_class][s].run;
    }
    if (shape == VC1_TT_8X8) {
        me->pat = me->edge = 15;
        me->split = 0;
        // (interlaced pictures: the order of their intra blocks, iscan_p.py)
        return inter_part(d, b, (d->fcm == 1 || (d->fcm == 2 && (vc1_field_scan & 4))) ? vc1_scan_intra_interlaced : vc1_scan_8x8, 64, 8, 8, q, dst, stride);
    }
    if (shape >= VC1_TT_8X4_TOP && shape <= VC1_TT_8X4) {
        me->pat = me->edge = (uint8_t)(((parts & 2) ? 12 : 0) | ((parts & 1) ? 3 : 0));
        me->split = 1;
        const uint8_t *scan = (d->fcm == 1 || (d->fcm == 2 && (vc1_field_scan & 4))) ? vc1_scan_8x4_il : d->seq.advanced ? vc1_scan_8x4_adv : vc1_scan_8x4;
        if ((parts & 2) && !inter_part(d, b, scan, 32, 8, 4, q, dst, stride))
            return false;
        if ((parts & 1) && !inter_part(d, b, scan, 32, 8, 4, q, dst + 4 * stride, stride))
            return false;
        return true;
    }
    if (shape >= VC1_TT_4X8_LEFT && shape <= VC1_TT_4X8) {
        me->pat = me->edge = (uint8_t)(((parts & 2) ? 10 : 0) | ((parts & 1) ? 5 : 0));
        me->split = 2;
        const uint8_t *scan = (d->fcm == 1 || (d->fcm == 2 && (vc1_field_scan & 4))) ? vc1_scan_4x8_il : d->seq.advanced ? vc1_scan_4x8_adv : vc1_scan_4x8;
        if ((parts & 2) && !inter_part(d, b, scan, 32, 4, 8, q, dst, stride))
            return false;
        if ((parts & 1) && !inter_part(d, b, scan, 32, 4, 8, q, dst + 4, stride))
            return false;
        return true;
    }
    me->pat = (uint8_t)parts;
    me->edge = parts ? (d->seq.advanced ? (uint8_t)parts : 15) : 0;
    me->split = 3;
    for (int k = 0; k < 4; k++)
        if ((parts >> (3 - k)) & 1)
            if (!inter_part(d, b, (d->fcm == 1 || (d->fcm == 2 && (vc1_field_scan & 4))) ? vc1_scan_4x4_il : vc1_scan_4x4, 16, 4, 4, q, dst + (size_t)(k >> 1) * 4 * stride + (size_t)(k & 1) * 4, stride))
                return false;
    return true;
}

// ---------------------------------------------------------------------------
// Motion vectors

static inline int median3(int a, int b, int c)
{
    return a > b ? (b > c ? b : (a > c ? c : a)) : (a > c ? a : (b > c ? c : b));
}

static const uint8_t mv_offset[6] = { 0, 1, 3, 7, 15, 31 };
static const uint8_t mv_size[6] = { 0, 2, 3, 4, 5, 8 };

// A vector difference, in quarter pels. False if the bits are no codeword.
static bool read_mv(Vc1Decoder *d, Bits *b, int *dx, int *dy, bool *coef, bool *intra)
{
    int s = vlc(b, T_MV + d->mvtab);
    if (s < 0)
        return false;
    const Vc1Code *c = &vc1_mv_codes[d->mvtab][s];
    bool half = d->mode == MODE_1MV_HPEL || d->mode == MODE_HPEL_BILIN;
    *coef = c->last;
    *intra = c->run == 7;
    *dx = *dy = 0;
    if (c->run == 7)
        return true;
    if (c->run == 6) {
        *dx = (int)bits_u(b, d->kx - 1 + !half);
        *dy = (int)bits_u(b, d->ky - 1 + !half);
    } else {
        for (int k = 0; k < 2; k++) {
            int cl = k ? c->level : c->run;
            int size = mv_size[cl] - (half && cl == 5);
            int v = 0;
            if (size) {
                int e = (int)bits_u(b, size);
                v = mv_offset[cl] + (e >> 1);
                if (e & 1)
                    v = -v;
            }
            *(k ? dy : dx) = v;
        }
    }
    if (half) {
        *dx *= 2;
        *dy *= 2;
    }
    return true;
}

// The vector of luma block (bx, by), or of the whole macroblock (whole: its first block): prediction plus difference.
static void predict_mv(Vc1Decoder *d, Bits *b, int mbx, int mby, int n, bool whole, int dx, int dy, int *mx, int *my)
{
    int bw = 2 * d->mbw;
    int bx = 2 * mbx + (n & 1), by = 2 * mby + (n >> 1);
    const BlockInfo *me = d->yb + (size_t)by * bw + bx;
    bool has_a = by > 2 * d->slice_top, has_c = bx > 0;
    int off;
    if (whole)
        off = mbx == d->mbw - 1 ? -1 : 2;
    else if (n == 0)
        off = mbx > 0 ? -1 : d->seq.advanced || d->seq.rtm ? 1 : 2;
    else if (n == 1)
        off = mbx == d->mbw - 1 ? -1 : 1;
    else
        off = n == 2 ? 1 : -1;
    int ax = 0, ay = 0, bbx = 0, bby = 0, cx = 0, cy = 0;
    if (has_a) {
        const BlockInfo *a = me - bw;
        ax = a->mv[0];
        ay = a->mv[1];
        if (bx + off >= 0 && bx + off < bw) {
            bbx = a[off].mv[0];
            bby = a[off].mv[1];
        }
    }
    if (has_c) {
        cx = me[-1].mv[0];
        cy = me[-1].mv[1];
    }
    int px, py;
    if (!has_a) {
        px = cx;
        py = cy;
    } else if (d->mbw == 1) {
        px = ax;
        py = ay;
    } else {
        px = median3(ax, bbx, cx);
        py = median3(ay, bby, cy);
    }
    // held near the frame
    int lim = whole ? -60 : -28;
    int xmax = (d->mbw << 6) - 4, ymax = (d->mbh << 6) - 4;
    int qx = (mbx << 6) + (n & 1) * 32, qy = (mby << 6) + (n >> 1) * 32;
    if (qx + px < lim)
        px = lim - qx;
    if (qy + py < lim)
        py = lim - qy;
    if (qx + px > xmax)
        px = xmax - qx;
    if (qy + py > ymax)
        py = ymax - qy;
    // a prediction far from its neighbours names the one to use
    if (has_a && has_c) {
        int sum = iabs(px - ax) + iabs(py - ay);
        bool ask = sum > 32;
        if (!ask) {
            sum = iabs(px - cx) + iabs(py - cy);
            ask = sum > 32;
        }
        if (ask) {
            if (bits_u1(b)) {
                px = ax;
                py = ay;
            } else {
                px = cx;
                py = cy;
            }
        }
    }
    *mx = ((px + dx + d->range_x) & (2 * d->range_x - 1)) - d->range_x;
    *my = ((py + dy + d->range_y) & (2 * d->range_y - 1)) - d->range_y;
}

// ---------------------------------------------------------------------------
// P macroblocks

static inline void clear_inter(BlockInfo *i, int q)
{
    i->dc = 0;
    memset(i->top, 0, sizeof(i->top));
    memset(i->left, 0, sizeof(i->left));
    i->intra = 0;
    i->coded = 0;
    i->q = (uint8_t)q;
    i->pat = 0;
    i->edge = 0;
    i->split = 0;
    i->one = 0;
    i->fmv = 0;
    i->rsame = 0;
}

static void chroma_pred(Vc1Decoder *d, int mbx, int mby, int cmx, int cmy)
{
    Frame *f = d->cur;
    size_t off = (size_t)mby * 8 * f->stride[1] + (size_t)mbx * 8;
    cmx = chroma_final(d, cmx);
    cmy = chroma_final(d, cmy);
    mc_chroma(d, d->ref, 1, f->plane[1] + off, f->stride[1], mbx * 8, mby * 8, cmx, cmy);
    mc_chroma(d, d->ref, 2, f->plane[2] + off, f->stride[1], mbx * 8, mby * 8, cmx, cmy);
}

static bool read_ttmb(Vc1Decoder *d, Bits *b, TtState *tt)
{
    tt->first = true;
    if (d->tt_frame)
        return true;
    int s = vlc(b, T_TTMB + d->tt_class);
    if (s < 0)
        return false;
    tt->mb_shape = vc1_ttmb[d->tt_class][s].run;
    tt->mb_wide = vc1_ttmb[d->tt_class][s].last;
    return true;
}

static bool p_mb_1mv(Vc1Decoder *d, Bits *b, int mbx, int mby, bool skip)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + (size_t)mby * d->mbw + mbx, d->cb[1] + (size_t)mby * d->mbw + mbx };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    int dx = 0, dy = 0;
    bool coef = false, intra = false;
    if (!skip && !read_mv(d, b, &dx, &dy, &coef, &intra))
        return false;
    uint8_t *dy0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    int16_t *col = d->col[(size_t)mby * d->mbw + mbx];
    if (intra) {
        for (int i = 0; i < 6; i++)
            infos[i]->mv[0] = infos[i]->mv[1] = 0;
        col[0] = col[1] = 0;
        int cbp = 0;
        bool acpred;
        if (coef) {
            acpred = bits_u1(b);
            cbp = vlc(b, T_CBP_INTER + d->cbptab);
            if (cbp < 0)
                return false;
            q = read_mquant(d, b, mbx, mby);
        } else {
            q = read_mquant(d, b, mbx, mby);
            acpred = bits_u1(b);
        }
        for (int i = 0; i < 6; i++) {
            uint8_t *dst = i < 4 ? dy0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8
                                 : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
            if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, i < 4 ? sy : sc))
                return false;
        }
        return true;
    }
    int mx, my;
    predict_mv(d, b, mbx, mby, 0, true, dx, dy, &mx, &my);
    col[0] = (int16_t)mx;
    col[1] = (int16_t)my;
    for (int i = 0; i < 4; i++) {
        infos[i]->mv[0] = (int16_t)mx;
        infos[i]->mv[1] = (int16_t)my;
    }
    for (int i = 0; i < 6; i++)
        infos[i]->one = 1;
    int cmx = chroma_mv(mx), cmy = chroma_mv(my);
    infos[4]->mv[0] = infos[5]->mv[0] = (int16_t)chroma_final(d, cmx);
    infos[4]->mv[1] = infos[5]->mv[1] = (int16_t)chroma_final(d, cmy);
    mc_luma(d, d->ref, dy0, sy, mbx * 16, mby * 16, 16, 16, mx, my);
    chroma_pred(d, mbx, mby, cmx, cmy);
    if (!coef)
        return true;
    int cbp = vlc(b, T_CBP_INTER + d->cbptab);
    if (cbp < 0)
        return false;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        uint8_t *dst = i < 4 ? dy0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8
                             : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, i < 4 ? sy : sc))
            return false;
    }
    return true;
}

// The middle two of four, averaged.
static int median4(int a, int b, int c, int e)
{
    int lo = RT_MIN(RT_MIN(a, b), RT_MIN(c, e)), hi = RT_MAX(RT_MAX(a, b), RT_MAX(c, e));
    return (a + b + c + e - lo - hi) / 2;
}

// A macroblock of four vectors. The coded pattern comes first; a luma block marked in it has a vector difference
// (its "coefficients" flag then says if the block has any), one not marked has none.
static bool p_mb_4mv(Vc1Decoder *d, Bits *b, int mbx, int mby, bool skip)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + (size_t)mby * d->mbw + mbx, d->cb[1] + (size_t)mby * d->mbw + mbx };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    uint8_t *dy0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    int cbp = 0;
    if (!skip) {
        cbp = vlc(b, T_CBP_INTER + d->cbptab);
        if (cbp < 0)
            return false;
    }
    bool is_intra[6] = { false }, is_coded[6] = { false };
    int mvs[4][2];
    int intras = 0;
    for (int n = 0; n < 4; n++) {
        int dx = 0, dy = 0;
        bool coef = false, intra = false;
        if (((cbp >> (5 - n)) & 1) && !read_mv(d, b, &dx, &dy, &coef, &intra))
            return false;
        is_intra[n] = intra;
        is_coded[n] = coef;
        infos[n]->intra = intra;
        if (intra) {
            intras++;
            mvs[n][0] = mvs[n][1] = 0;
            infos[n]->mv[0] = infos[n]->mv[1] = 0;
            continue;
        }
        predict_mv(d, b, mbx, mby, n, false, dx, dy, &mvs[n][0], &mvs[n][1]);
        infos[n]->mv[0] = (int16_t)mvs[n][0];
        infos[n]->mv[1] = (int16_t)mvs[n][1];
        mc_luma(d, d->ref, dy0 + (size_t)(n >> 1) * 8 * sy + (size_t)(n & 1) * 8, sy, mbx * 16 + (n & 1) * 8, mby * 16 + (n >> 1) * 8, 8, 8, mvs[n][0], mvs[n][1]);
    }
    is_intra[4] = is_intra[5] = intras >= 3;
    is_coded[4] = (cbp >> 1) & 1;
    is_coded[5] = cbp & 1;
    infos[4]->intra = infos[5]->intra = is_intra[4];
    infos[4]->mv[0] = infos[4]->mv[1] = infos[5]->mv[0] = infos[5]->mv[1] = 0;
    int16_t *col = d->col[(size_t)mby * d->mbw + mbx];
    col[0] = col[1] = 0;
    if (intras < 3) {
        int t[2];
        for (int k = 0; k < 2; k++) {
            int v[4] = { 0, 0, 0, 0 }, m = 0;
            for (int n = 0; n < 4; n++)
                if (!is_intra[n])
                    v[m++] = mvs[n][k];
            t[k] = m == 4 ? median4(v[0], v[1], v[2], v[3]) : m == 3 ? median3(v[0], v[1], v[2]) : (v[0] + v[1]) / 2;
        }
        col[0] = (int16_t)t[0]; // the macroblock's one vector, for B frames
        col[1] = (int16_t)t[1];
        int cmx = chroma_mv(t[0]), cmy = chroma_mv(t[1]);
        infos[4]->mv[0] = infos[5]->mv[0] = (int16_t)chroma_final(d, cmx);
        infos[4]->mv[1] = infos[5]->mv[1] = (int16_t)chroma_final(d, cmy);
        chroma_pred(d, mbx, mby, cmx, cmy);
    }
    bool coded_inter = false;
    for (int i = 0; i < 6; i++)
        coded_inter |= !is_intra[i] && is_coded[i];
    if (!intras && !coded_inter)
        return true;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    // the AC prediction flag, if an intra block has an intra neighbour to predict from
    bool acpred = false;
    if (intras) {
        bool can = false;
        for (int i = 0; i < 6 && !can; i++) {
            if (!is_intra[i])
                continue;
            if (i < 4) {
                can = ((i >= 2 || mby > d->slice_top) && infos[i][-bw].intra) || (((i & 1) || mbx > 0) && infos[i][-1].intra);
            } else {
                can = (mby > d->slice_top && infos[i][-d->mbw].intra) || (mbx > 0 && infos[i][-1].intra);
            }
        }
        if (can)
            acpred = bits_u1(b);
    }
    TtState tt = { 0, false, true };
    if (coded_inter && !read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        uint8_t *dst = i < 4 ? dy0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8
                             : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
        if (is_intra[i]) {
            if (!intra_block(d, b, mbx, mby, i, is_coded[i], acpred, q, false, dst, i < 4 ? sy : sc))
                return false;
        } else if (is_coded[i]) {
            infos[i]->coded = 1;
            if (!inter_block(d, b, infos[i], &tt, q, dst, i < 4 ? sy : sc))
                return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Interlaced frame P pictures: their tables walked by tools/wmvprobe/ifp_*.py

static void intensity_ref(Vc1Decoder *d, int lumscale, int lumshift);
#ifdef VC1_PROBES
static void probe_mb(const Vc1Decoder *d, int mbx, int mby, bool skip, bool four);
extern int vc1_probe_frame, vc1_probe_at;
extern int16_t vc1_probe_data[];
#endif
static bool read_plane(const Vc1Decoder *d, Bits *b, uint8_t *plane, bool *raw);
static void read_vopdquant(Vc1Decoder *d, Bits *b);
static void set_ac_sets(Vc1Decoder *d, int ac_y, int ac_c);
static bool start_row(Vc1Decoder *d, Bits *b, int mby);

static const uint8_t imv_offset[9] = { 0, 1, 2, 4, 8, 16, 32, 64, 128 };

// A vector difference: a pair of classes, class c taking c extra bits (the magnitude's c - 1, then the sign) for
// offset[c] + magnitude; or the escape, the two in fixed lengths.
static bool read_imv(Vc1Decoder *d, Bits *b, int *dx, int *dy)
{
    int s = vlc(b, T_IMV + d->imvtab);
    if (s < 0)
        return false;
    const Vc1Code *c = &vc1_imv[d->imvtab][s];
    if (c->run == 9) {
        *dx = (int)bits_u(b, d->kx);
        *dy = (int)bits_u(b, d->ky);
        return !b->overrun;
    }
    for (int k = 0; k < 2; k++) {
        int cl = k ? c->level : c->run, v = 0;
        // DMVRANGE extends a direction: a class's magnitude a bit longer, from 2^c - 1
        bool ext = (d->dmvrange >> k) & 1;
        if (cl) {
            int e = (int)bits_u(b, cl + ext);
            v = (ext ? (1 << cl) - 1 : imv_offset[cl]) + (e >> 1);
            if (e & 1)
                v = -v;
        }
        *(k ? dy : dx) = v;
    }
    return !b->overrun;
}

// The vector a neighbouring luma block offers: for a vector by frame, a block's of a macroblock of field vectors is the
// two fields' (in that column) averaged; for a field's, a field neighbour's is its own field's. False if it has none.
static bool icandidate(const Vc1Decoder *d, int dir, int bx, int by, bool field, int parity, int *x, int *y)
{
    size_t k = (size_t)by * 2 * d->mbw + bx;
    if (d->yb[k].intra)
        return false;
    const int16_t (*v)[2] = d->ivec[dir];
    if ((d->ib_other == 1 || d->ib_other == 2) && !((d->ivecu[k] >> dir) & 1)) {
        *x = d->idef[dir][0];
        *y = d->idef[dir][1];
        return true;
    }
    if (!d->ivecf[k]) {
        *x = v[k][0];
        *y = v[k][1];
        return true;
    }
    size_t t = (size_t)(by & ~1) * 2 * d->mbw + bx, u = t + 2 * d->mbw;
    if (field) {
        size_t f = parity ? u : t;
        *x = v[f][0];
        *y = v[f][1];
    } else {
        *x = (v[t][0] + v[u][0] + 1) >> 1;
        *y = (v[t][1] + v[u][1] + 1) >> 1;
    }
    return true;
}

// The prediction of a vector of the macroblock at (mbx, mby) (ifp_pred.py, ifp_predfit.py): of its block n (0-3) when it
// has four (by frame; by fields, n's row the field), else of the whole macroblock (n -1) or of one of its fields. The
// candidates: the block above (A), one above to the right (B; for the macroblock's first column the next macroblock's,
// at the picture's right edge the one above to the left), the block to the left (C; for a field, in that field's row).
// Intra blocks offer none. A frame vector: the median of three, of two and 0, or the one. A field's: the candidates of the
// same field (vertical whole lines even) or of the other, whichever are more (the same on a tie); the median of three, of
// two C before A, or the one.
static void ipredict(Vc1Decoder *d, int dir, int mbx, int mby, int n, bool field, int parity, int dx, int dy, int *mx, int *my)
{
    // (a B macroblock's vector the way it doesn't go, kept for those after: a frame vector predicted by a field vector's
    // rule, ifb_keep.py; d->kept 1, and 2 with field candidates too)
    bool rule_field = field || d->kept, cand_field = field || d->kept == 2;
    int col = n >= 0 ? (n & 1) : 0;
    int bx = 2 * mbx + col, by = 2 * mby + (n >= 0 && !field ? (n >> 1) : 0);
    // B's column: in a macroblock's lower row the other block above; else the next macroblock's first, at the right edge
    // the one before's last
    int bxb = by & 1 ? bx + (col ? -1 : 1) : mbx < d->mbw - 1 ? 2 * mbx + 2 : 2 * mbx - 1;
    int cy_row = cand_field ? 2 * mby + parity : by;
    int v[3][2];
    bool ok[3] = { false, false, false };
    bool has_a = by > 2 * d->slice_top;
    if (has_a) {
        ok[0] = icandidate(d, dir, bx, by - 1, cand_field, parity, &v[0][0], &v[0][1]);
        if (bxb >= 0 && bxb < 2 * d->mbw)
            ok[1] = icandidate(d, dir, bxb, by - 1, cand_field, parity, &v[1][0], &v[1][1]);
    }
    if (bx > 0)
        ok[2] = icandidate(d, dir, bx - 1, cy_row, cand_field, parity, &v[2][0], &v[2][1]);
    if (rule_field) { // keep the larger group, same field or other
        int same = 0, other = 0;
        for (int k = 0; k < 3; k++)
            if (ok[k]) {
                if ((v[k][1] >> 2) & 1)
                    other++;
                else
                    same++;
            }
        bool keep_other = other > same;
        for (int k = 0; k < 3; k++)
            if (ok[k] && ((v[k][1] >> 2) & 1) != keep_other)
                ok[k] = false;
    }
    int count = ok[0] + ok[1] + ok[2];
    int px = 0, py = 0;
    if (count == 3) {
        px = median3(v[0][0], v[1][0], v[2][0]);
        py = median3(v[0][1], v[1][1], v[2][1]);
    } else if (count == 2 && !rule_field) {
        int z[3][2];
        for (int k = 0; k < 3; k++) {
            z[k][0] = ok[k] ? v[k][0] : 0;
            z[k][1] = ok[k] ? v[k][1] : 0;
        }
        px = median3(z[0][0], z[1][0], z[2][0]);
        py = median3(z[0][1], z[1][1], z[2][1]);
    } else if (count) {
        static const int order[3] = { 2, 0, 1 }; // C, A, B
        for (int k = 0; k < 3; k++)
            if (ok[order[k]]) {
                px = v[order[k]][0];
                py = v[order[k]][1];
                break;
            }
    }
    *mx = ((px + dx + d->range_x) & (2 * d->range_x - 1)) - d->range_x;
    *my = ((py + dy + d->range_y) & (2 * d->range_y - 1)) - d->range_y;
}
// A field's view of a plane: lines of one parity.
static View field_view(const uint8_t *plane, int stride, int w, int h, int parity)
{
    View v = { plane + (size_t)parity * stride, 2 * stride, w, (h + 1 - parity) / 2 };
    return v;
}

// A field vector's prediction of the lines of one field of a w-wide block at frame (x, y): its whole frame lines pick
// the reference's line, and so its field; its quarters are a field line's (ifp_fieldmv.py).
static void mc_field_luma(const Vc1Decoder *d, const Frame *ref, uint8_t *dst, int stride, int x, int y, int parity, int w, int h, int mx, int my)
{
    int line = y + parity + (my >> 2);
    View v = field_view(ref->plane[0], ref->stride[0], d->width, d->height, line & 1);
    mc_luma_at(d, v, dst + (size_t)parity * stride, 2 * stride, x, (y + parity) >> 1, w, h, mx, (line >> 1) * 4 - ((y + parity) >> 1) * 4 + (my & 3));
}

// The chroma of a field vector (ifp_chroma.py): the field the luma reads, and the luma's offset in quarters of a field
// line made a chroma one as a frame vector's is, half a line further down when the bottom field reads the top one.
// x, y: the chroma block's position; lmy: the luma vector's vertical part, ly the luma block's frame line.
static void mc_field_chroma(const Vc1Decoder *d, const Frame *ref, int c, uint8_t *dst, int stride, int x, int y, int parity, int w, int h, int cmx, int ly, int lmy)
{
    int line = ly + parity + (lmy >> 2), p = line & 1;
    int q = 4 * ((line >> 1) - ((ly + parity) >> 1)) + (lmy & 3);
    int cq = chroma_mv(q) + (parity && !p ? 2 : 0);
    View v = field_view(ref->plane[c], ref->stride[1], (d->width + 1) / 2, (d->height + 1) / 2, p);
    mc_chroma_at(d, v, dst + (size_t)parity * stride, 2 * stride, x, (y + parity) >> 1, w, h, cmx, cq);
}

// Interlaced frame P macroblock modes: what each kind has
static bool ikind_cbp(int k)
{
    return k == VC1_IMB_1MV_CBP_FRAME || k == VC1_IMB_1MV_CBP_FIELD || k == VC1_IMB_1MV0_CBP_FRAME || k == VC1_IMB_1MV0_CBP_FIELD ||
           k == VC1_IMB_2MV_CBP_FRAME || k == VC1_IMB_2MV_CBP_FIELD || k == VC1_IMB_4MV_CBP_FRAME || k == VC1_IMB_4MV_CBP_FIELD ||
           k == VC1_IMB_4MVF_CBP_FRAME || k == VC1_IMB_4MVF_CBP_FIELD;
}

static bool ikind_fieldtx(int k)
{
    return k == VC1_IMB_1MV_CBP_FIELD || k == VC1_IMB_1MV0_CBP_FIELD || k == VC1_IMB_2MV_CBP_FIELD || k == VC1_IMB_4MV_CBP_FIELD ||
           k == VC1_IMB_4MVF_CBP_FIELD;
}

static bool ip_mb(Vc1Decoder *d, Bits *b, int mbx, int mby, bool skip)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw, k = mby * d->mbw + mbx;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + k, d->cb[1] + k };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    for (int i = 0; i < 4; i++) {
        size_t kb = (size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1);
        d->ivec[0][kb][0] = d->ivec[0][kb][1] = 0;
        d->ivecf[kb] = 0;
    }
    uint8_t *y0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    uint8_t *c0[2] = { f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    int16_t *col = d->col[k];
    int kind = VC1_IMB_1MV;
    if (!skip) {
        kind = vlc(b, T_IMBMODE + (d->fourmv_switch ? 4 : 0) + d->imbmodetab);
        if (kind < 0)
            return false;
    }
    d->plane_fieldtx[k] = 0;
    if (kind == VC1_IMB_INTRA) {
        bool field = bits_u1(b);
        d->plane_fieldtx[k] = field;
        int cbp = 0;
        if (bits_u1(b)) {
            cbp = vlc(b, T_ICBP + d->icbptab);
            if (cbp < 0)
                return false;
            cbp++;
        }
        bool acpred = bits_u1(b);
        q = read_mquant(d, b, mbx, mby);
        col[0] = col[1] = 0;
        for (int i = 0; i < 6; i++) {
            int st = sc;
            uint8_t *dst = i < 4 ? luma_block(y0, sy, i, field, &st) : c0[i - 4];
            if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, st))
                return false;
        }
        return true;
    }
    int cbp = 0;
    if (ikind_cbp(kind)) {
        cbp = vlc(b, T_ICBP + d->icbptab);
        if (cbp < 0)
            return false;
        cbp++;
    }
    int nmv, pattern; // vectors, and which of them have differences (bit nmv - 1 the first)
    bool fieldmv;
    if (kind == VC1_IMB_2MV || kind == VC1_IMB_2MV_CBP_FRAME || kind == VC1_IMB_2MV_CBP_FIELD) {
        nmv = 2;
        fieldmv = true;
        pattern = vlc(b, T_2MVBP + d->bp2tab);
    } else if (kind >= VC1_IMB_4MV) {
        nmv = 4;
        fieldmv = kind >= VC1_IMB_4MVF;
        pattern = vlc(b, T_4MVBP + d->bp4tab);
    } else {
        nmv = 1;
        fieldmv = false;
        pattern = skip || kind == VC1_IMB_1MV0_CBP_FRAME || kind == VC1_IMB_1MV0_CBP_FIELD ? 0 : 1;
    }
    if (pattern < 0)
        return false;
    int mv[4][2];
    for (int m = 0; m < nmv; m++) {
        int dx = 0, dy = 0;
        if (((pattern >> (nmv - 1 - m)) & 1) && !read_imv(d, b, &dx, &dy))
            return false;
        if (nmv == 1)
            ipredict(d, 0, mbx, mby, -1, false, 0, dx, dy, &mv[m][0], &mv[m][1]);
        else if (nmv == 2)
            ipredict(d, 0, mbx, mby, -1, true, m, dx, dy, &mv[m][0], &mv[m][1]);
        else
            ipredict(d, 0, mbx, mby, m, fieldmv, m >> 1, dx, dy, &mv[m][0], &mv[m][1]);
        // the vector goes where the blocks after it look for it
        if (nmv == 1) {
            for (int i = 0; i < 4; i++) {
                infos[i]->mv[0] = (int16_t)mv[0][0];
                infos[i]->mv[1] = (int16_t)mv[0][1];
            }
        } else if (nmv == 2) {
            for (int i = 2 * m; i < 2 * m + 2; i++) {
                infos[i]->mv[0] = (int16_t)mv[m][0];
                infos[i]->mv[1] = (int16_t)mv[m][1];
                infos[i]->fmv = 1;
            }
        } else {
            infos[m]->mv[0] = (int16_t)mv[m][0];
            infos[m]->mv[1] = (int16_t)mv[m][1];
            infos[m]->fmv = fieldmv;
        }
        for (int i = 0; i < 4; i++) {
            size_t kb = (size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1);
            d->ivec[0][kb][0] = infos[i]->mv[0];
            d->ivec[0][kb][1] = infos[i]->mv[1];
            d->ivecf[kb] = infos[i]->fmv;
        }
    }
    // the prediction
    if (nmv == 1) {
        mc_luma(d, d->ref, y0, sy, mbx * 16, mby * 16, 16, 16, mv[0][0], mv[0][1]);
        int cmx = chroma_final(d, chroma_mv(mv[0][0])), cmy = chroma_final(d, chroma_mv(mv[0][1]));
        for (int c = 0; c < 2; c++)
            mc_chroma(d, d->ref, c + 1, c0[c], sc, mbx * 8, mby * 8, cmx, cmy);
        col[0] = (int16_t)mv[0][0];
        col[1] = (int16_t)mv[0][1];
    } else if (nmv == 2) {
        for (int p = 0; p < 2; p++) {
            mc_field_luma(d, d->ref, y0, sy, mbx * 16, mby * 16, p, 16, 8, mv[p][0], mv[p][1]);
            int cmx = chroma_final(d, chroma_mv(mv[p][0]));
            for (int c = 0; c < 2; c++)
                mc_field_chroma(d, d->ref, c + 1, c0[c], sc, mbx * 8, mby * 8, p, 8, 4, cmx, mby * 16, mv[p][1]);
        }
    } else if (!fieldmv) {
        for (int m = 0; m < 4; m++) {
            mc_luma(d, d->ref, y0 + (size_t)(m >> 1) * 8 * sy + (size_t)(m & 1) * 8, sy, mbx * 16 + (m & 1) * 8, mby * 16 + (m >> 1) * 8, 8, 8, mv[m][0], mv[m][1]);
            int cmx = chroma_final(d, chroma_mv(mv[m][0])), cmy = chroma_final(d, chroma_mv(mv[m][1]));
            View v[2];
            for (int c = 0; c < 2; c++) {
                View w = { d->ref->plane[c + 1], d->ref->stride[1], (d->width + 1) / 2, (d->height + 1) / 2, true };
                v[c] = w;
                mc_chroma_at(d, v[c], c0[c] + (size_t)(m >> 1) * 4 * sc + (size_t)(m & 1) * 4, sc, mbx * 8 + (m & 1) * 4, mby * 8 + (m >> 1) * 4, 4, 4, cmx, cmy);
            }
        }
    } else {
        for (int m = 0; m < 4; m++) {
            int p = m >> 1, h = m & 1;
            mc_field_luma(d, d->ref, y0 + h * 8, sy, mbx * 16 + h * 8, mby * 16, p, 8, 8, mv[m][0], mv[m][1]);
            int cmx = chroma_final(d, chroma_mv(mv[m][0]));
            for (int c = 0; c < 2; c++)
                mc_field_chroma(d, d->ref, c + 1, c0[c] + h * 4, sc, mbx * 8 + h * 4, mby * 8, p, 4, 4, cmx, mby * 16, mv[m][1]);
        }
    }
    for (int i = 0; i < 6; i++)
        infos[i]->one = nmv == 1;
    // (one of field vectors with no coefficients is by fields for the loop filter: no edge at its eighth line, lf_ifp.py)
    d->plane_fieldtx[k] = fieldmv;
    if (!cbp)
        return true;
    bool field = ikind_fieldtx(kind);
    d->plane_fieldtx[k] = field;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        int st = sc;
        uint8_t *dst = i < 4 ? luma_block(y0, sy, i, field, &st) : c0[i - 4];
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, st))
            return false;
    }
    return true;
}

static bool read_ip_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    // DMVRANGE: 0 none, 10 horizontal differences extended, 110 vertical, 111 both (bit 0 x, bit 1 y)
    d->dmvrange = 0;
    if (s->extended_dmv) {
        int n = 0;
        while (n < 3 && bits_u1(b))
            n++;
        d->dmvrange = n == 0 ? 0 : n == 1 ? 1 : n == 2 ? 2 : 3;
    }
    d->fourmv_switch = bits_u1(b);
    d->ic_valid = bits_u1(b);
    if (d->ic_valid) {
        int lumscale = (int)bits_u(b, 6), lumshift = (int)bits_u(b, 6);
        intensity_ref(d, lumscale, lumshift);
    }
    if (!read_plane(d, b, d->plane_skip, &d->skip_raw))
        return false;
    d->imbmodetab = (int)bits_u(b, 2);
    d->imvtab = (int)bits_u(b, 2);
    d->icbptab = (int)bits_u(b, 3);
    d->bp2tab = (int)bits_u(b, 2);
    d->bp4tab = d->fourmv_switch ? (int)bits_u(b, 2) : 0;
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

static bool decode_ip(Vc1Decoder *d, Bits *b)
{
    d->ib_other = 0;
    if (!read_ip_fields(d, b))
        return false;
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            bool skip = d->skip_raw ? bits_u1(b) : d->plane_skip[mby * d->mbw + mbx];
            if (!ip_mb(d, b, mbx, mby, skip))
                return false;
#ifdef VC1_PROBES
            probe_mb(d, mbx, mby, skip, false);
            if (vc1_probe_at == vc1_probe_frame && mby * d->mbw + mbx < 8192) {
                int16_t *o = vc1_probe_data + (size_t)(mby * d->mbw + mbx) * 32;
                o[30] = d->yb[(size_t)2 * mby * 2 * d->mbw + 2 * mbx].fmv;
                o[31] = d->plane_fieldtx[mby * d->mbw + mbx];
            }
#endif
        }
    }
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Interlaced frame B pictures (tools/wmvprobe/ifb*.py). A macroblock: its skip flag; skipped, its direct flag; else
// its mode (P's tables without four vectors), and if not intra its direct flag; not direct: BMVTYPE, for field vectors
// one way a switch (the bottom field the other way), the coded block pattern, the vectors' pattern (2MVBP; field
// vectors both ways 4MVBP, in the order forward top, backward top, forward bottom, backward bottom), the vectors.

static int scale_mv(const Vc1Decoder *d, int v, bool back);
int vc1_ib_kept = 2;

// The default vectors of a macroblock both ways (direct): the later anchor's there, scaled by the B picture's place.
static bool ib_direct(Vc1Decoder *d, int mbx, int mby, int mv[2][2][2])
{
    int bw = 2 * d->mbw;
    size_t k0 = (size_t)2 * mby * bw + 2 * mbx, k2 = k0 + bw;
    // (the anchor's first block's, a field's too, as a frame vector: ifb_direct.py)
    int c[2] = { 0, 0 };
    if (d->icolk[k0] != 2) {
        c[0] = d->icol[k0][0];
        c[1] = d->icol[k0][1];
    }
    for (int p = 0; p < 2; p++)
        for (int dir = 0; dir < 2; dir++)
            for (int j = 0; j < 2; j++)
                mv[dir][p][j] = scale_mv(d, c[j], dir == 1);
    (void)k2;
    return false;
}

static void ib_store(Vc1Decoder *d, int dir, int mbx, int mby, bool field, int mv[2][2][2]);

// A direct macroblock of field vectors' mode: each field's vectors from the anchor's that field (a frame vector there for
// both).
static bool ib_direct_fields(Vc1Decoder *d, int mbx, int mby, int mv[2][2][2])
{
    int bw = 2 * d->mbw;
    size_t k0 = (size_t)2 * mby * bw + 2 * mbx, k2 = k0 + bw;
    for (int p = 0; p < 2; p++) {
        const int16_t *c = d->icolk[k0] == 2 ? NULL : d->icol[p ? k2 : k0];
        for (int dir = 0; dir < 2; dir++)
            for (int j = 0; j < 2; j++)
                mv[dir][p][j] = c ? scale_mv(d, c[j], dir == 1) : 0;
    }
    ib_store(d, 0, mbx, mby, true, mv);
    ib_store(d, 1, mbx, mby, true, mv);
    return true;
}

// The prediction: frame (one vector each way) or fields (field p's ways[p]); ways 1 forward, 2 backward, 3 both.
static void ib_motion(Vc1Decoder *d, int mbx, int mby, bool field, const int ways[2], int mv[2][2][2])
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    uint8_t *dst[3] = { f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16, f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    uint8_t tmp[3][16 * 16];
    for (int p = 0; p < (field ? 2 : 1); p++) {
        int way = ways[p];
        for (int dir = 0; dir < 2; dir++) {
            if (!((way >> dir) & 1))
                continue;
            const Frame *ref = dir ? d->last : d->ic_valid ? &d->ic : d->prev;
            bool second = dir == 1 && way == 3;
            int mx = mv[dir][p][0], my = mv[dir][p][1];
            int cmx = chroma_final(d, chroma_mv(mx));
            uint8_t *ly = second ? tmp[0] : dst[0], *lu = second ? tmp[1] : dst[1], *lv = second ? tmp[2] : dst[2];
            int ls = second ? 16 : sy, cs = second ? 8 : sc;
            if (!field) {
                int cmy = chroma_final(d, chroma_mv(my));
                mc_luma(d, ref, ly, ls, mbx * 16, mby * 16, 16, 16, mx, my);
                mc_chroma(d, ref, 1, lu, cs, mbx * 8, mby * 8, cmx, cmy);
                mc_chroma(d, ref, 2, lv, cs, mbx * 8, mby * 8, cmx, cmy);
            } else {
                mc_field_luma(d, ref, ly, ls, mbx * 16, mby * 16, p, 16, 8, mx, my);
                mc_field_chroma(d, ref, 1, lu, cs, mbx * 8, mby * 8, p, 8, 4, cmx, mby * 16, my);
                mc_field_chroma(d, ref, 2, lv, cs, mbx * 8, mby * 8, p, 8, 4, cmx, mby * 16, my);
            }
        }
        if (way == 3)
            for (int c = 0; c < 3; c++) {
                int n = c ? 8 : 16, st = c ? sc : sy, ts = c ? 8 : 16;
                for (int y = field ? p : 0; y < n; y += field ? 2 : 1)
                    for (int x = 0; x < n; x++)
                        dst[c][y * st + x] = (uint8_t)((dst[c][y * st + x] + tmp[c][y * ts + x] + 1) >> 1);
            }
    }
}

// The vectors one way go where the blocks after look for them.
static void ib_store(Vc1Decoder *d, int dir, int mbx, int mby, bool field, int mv[2][2][2])
{
    int bw = 2 * d->mbw;
    for (int i = 0; i < 4; i++) {
        size_t kb = (size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1);
        const int *v = mv[dir][field ? i >> 1 : 0];
        d->ivec[dir][kb][0] = (int16_t)v[0];
        d->ivec[dir][kb][1] = (int16_t)v[1];
        d->ivecf[kb] = field;
    }
}

static bool ib_mb(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw, k = mby * d->mbw + mbx;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + k, d->cb[1] + k };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    uint8_t *y0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    uint8_t *c0[2] = { f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    int mv[2][2][2];
    bool field = ib_direct(d, mbx, mby, mv); // (the default both ways)
    ib_store(d, 0, mbx, mby, field, mv);
    ib_store(d, 1, mbx, mby, field, mv);
    for (int dir = 0; dir < 2; dir++)
        for (int j = 0; j < 2; j++)
            d->idef[dir][j] = mv[dir][0][j];
    for (int i = 0; i < 4; i++)
        d->ivecu[(size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1)] = (uint8_t)(d->ib_other == 2 ? 0 : 3);
    d->plane_fieldtx[k] = 0;
    bool skip = d->skip_raw ? bits_u1(b) : d->plane_skip[k];
    int kind = VC1_IMB_1MV;
    bool direct;
    if (skip) {
        direct = d->type_raw ? bits_u1(b) : d->plane_type[k];
    } else {
        kind = vlc(b, T_IMBMODE + d->imbmodetab);
        if (kind < 0)
            return false;
        if (kind == VC1_IMB_INTRA) {
            bool ftx = bits_u1(b);
            d->plane_fieldtx[k] = ftx;
            int cbp = 0;
            if (bits_u1(b)) {
                cbp = vlc(b, T_ICBP + d->icbptab);
                if (cbp < 0)
                    return false;
                cbp++;
            }
            bool acpred = bits_u1(b);
            q = read_mquant(d, b, mbx, mby);
            for (int dir = 0; dir < 2; dir++)
                for (int i = 0; i < 4; i++) {
                    size_t kb = (size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1);
                    d->ivec[dir][kb][0] = d->ivec[dir][kb][1] = 0;
                    d->ivecf[kb] = 0;
                }
            for (int i = 0; i < 6; i++) {
                int st = sc;
                uint8_t *dst = i < 4 ? luma_block(y0, sy, i, ftx, &st) : c0[i - 4];
                if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, st))
                    return false;
            }
            return true;
        }
        direct = d->type_raw ? bits_u1(b) : d->plane_type[k];
    }
    int ways[2] = { 3, 3 };
    int cbp = 0;
    bool fieldmv = field;
    if (!direct) {
        int t = read_tri(b);
        bool late = d->bfraction >= 128;
        int way = t == 2 ? 3 : (t == 0) == late ? 2 : 1;
        fieldmv = kind == VC1_IMB_2MV || kind == VC1_IMB_2MV_CBP_FRAME || kind == VC1_IMB_2MV_CBP_FIELD;
        ways[0] = ways[1] = way;
        if (fieldmv && way != 3 && !skip && bits_u1(b))
            ways[1] = 3 - way;
        if (!skip && ikind_cbp(kind)) {
            cbp = vlc(b, T_ICBP + d->icbptab);
            if (cbp < 0)
                return false;
            cbp++;
        }
        int nmv, pattern;
        if (skip) { // (each way it goes, predicted)
            nmv = way == 3 ? 2 : 1;
            pattern = 0;
        } else if (way == 3) {
            nmv = fieldmv ? 4 : 2;
            pattern = vlc(b, fieldmv ? T_4MVBP + d->bp4tab : T_2MVBP + d->bp2tab);
        } else if (fieldmv) {
            nmv = 2;
            pattern = vlc(b, T_2MVBP + d->bp2tab);
        } else {
            nmv = 1;
            pattern = kind == VC1_IMB_1MV0_CBP_FRAME || kind == VC1_IMB_1MV0_CBP_FIELD ? 0 : 1;
        }
        if (pattern < 0)
            return false;
        // each vector: which way, which field
        for (int m = 0; m < nmv; m++) {
            int dir, p;
            if (nmv == 4) {
                dir = m & 1;
                p = m >> 1;
            } else if (nmv == 2 && !fieldmv) {
                dir = m;
                p = 0;
            } else {
                p = nmv == 2 ? m : 0;
                dir = ways[p] == 2;
            }
            int dx = 0, dy = 0;
            if (((pattern >> (nmv - 1 - m)) & 1) && !read_imv(d, b, &dx, &dy))
                return false;
            ipredict(d, dir, mbx, mby, -1, fieldmv, p, dx, dy, &mv[dir][p][0], &mv[dir][p][1]);
            if (!fieldmv)
                mv[dir][1][0] = mv[dir][0][0], mv[dir][1][1] = mv[dir][0][1];
            ib_store(d, dir, mbx, mby, fieldmv, mv);
            if (m == 0) // (this way is really taken: the other way, until it's stored too, isn't)
                for (int i = 0; i < 4; i++)
                    d->ivecu[(size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1)] = 0;
            for (int i = 0; i < 4; i++)
                d->ivecu[(size_t)(2 * mby + (i >> 1)) * bw + 2 * mbx + (i & 1)] |= (uint8_t)(1 << dir);
        }
        if (!fieldmv) {
            ways[1] = ways[0];
        }
        // the way not taken: predicted too, and that kept for the blocks after (ifb_pred.py; ib_other 3)
        for (int dir = 0; dir < 2 && d->ib_other == 3; dir++) {
            bool any = false;
            for (int p = 0; p < (fieldmv ? 2 : 1); p++)
                if (!((ways[p] >> dir) & 1)) {
                    if (fieldmv && ((ways[1 - p] >> dir) & 1)) { // (switched: the other field's vector that way)
                        mv[dir][p][0] = mv[dir][1 - p][0];
                        mv[dir][p][1] = mv[dir][1 - p][1];
                    } else {
                        d->kept = fieldmv ? 0 : vc1_ib_kept;
                        ipredict(d, dir, mbx, mby, -1, fieldmv, p, 0, 0, &mv[dir][p][0], &mv[dir][p][1]);
                        d->kept = 0;
                    }
                    any = true;
                }
            if (!any)
                continue;
            if (!fieldmv)
                mv[dir][1][0] = mv[dir][0][0], mv[dir][1][1] = mv[dir][0][1];
            ib_store(d, dir, mbx, mby, fieldmv, mv);
        }
    } else if (!skip && ikind_cbp(kind)) {
        if (kind == VC1_IMB_2MV_CBP_FRAME || kind == VC1_IMB_2MV_CBP_FIELD)
            fieldmv = ib_direct_fields(d, mbx, mby, mv);
        cbp = vlc(b, T_ICBP + d->icbptab);
        if (cbp < 0)
            return false;
        cbp++;
    }
    if (direct && !skip && kind == VC1_IMB_2MV)
        fieldmv = ib_direct_fields(d, mbx, mby, mv);
    ib_motion(d, mbx, mby, fieldmv, ways, mv);
    d->plane_fieldtx[k] = fieldmv;
    if (!cbp)
        return true;
    bool ftx = ikind_fieldtx(kind);
    d->plane_fieldtx[k] = ftx;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        int st = sc;
        uint8_t *dst = i < 4 ? luma_block(y0, sy, i, ftx, &st) : c0[i - 4];
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, st))
            return false;
    }
    return true;
}

static bool read_ib_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->mode = MODE_1MV;
    d->dmvrange = 0;
    if (s->extended_dmv) {
        int n = 0;
        while (n < 3 && bits_u1(b))
            n++;
        d->dmvrange = n;
    }
    if (bits_u1(b)) { // intensity compensation: not seen used in B pictures (left as it is)
        bits_skip(b, 12);
        if (!d->interlaced_logged++)
            rt_log("vc1: intensity compensation in an interlaced B frame isn't followed");
    }
    if (!read_plane(d, b, d->plane_type, &d->type_raw) || !read_plane(d, b, d->plane_skip, &d->skip_raw))
        return false;
    d->imbmodetab = (int)bits_u(b, 2);
    d->imvtab = (int)bits_u(b, 2);
    d->icbptab = (int)bits_u(b, 3);
    d->bp2tab = (int)bits_u(b, 2);
    d->bp4tab = (int)bits_u(b, 2);
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

int vc1_ib_other = 3;

// ---------------------------------------------------------------------------
// Interlaced field P pictures (tools/wmvprobe/fp*.py): a field is a picture of its own. A macroblock: its mode (one
// vector or four, with a difference or not, coded or not; intra), then the vector differences, the coded block pattern
// after them; intra, the AC prediction bit first. The references: the field of the other parity just before (REFFIELD 0)
// or the anchor's of the same parity (1); with NUMREF 1 either, the vector codes naming which.

int vc1_bfield_hybrid = 0; // (B fields read no hybrid bit: ffuzz.py bbig, bbig4)
static int read_mode(Vc1Decoder *d, Bits *b, bool *intensity);
static void read_mvrange(Vc1Decoder *d, Bits *b);
static void intensity_field(const Vc1Decoder *d, Frame *f, int par, int lumscale, int lumshift);

// Reference field r (0 the other parity's, 1 the same's) of the way dir (0 forward, the P fields' only one; 1 backward)
// as motion compensation reads plane c: of an even number of lines, an odd field's coded line after its last kept
// (fp_oddedge.py, Windows' encoder's 322 x 242 field pairs).
static View dref_view(const Vc1Decoder *d, int dir, int r, int c)
{
    const Frame *f = dir ? d->bref[r] : d->fref[r];
    int par = dir ? d->bref_par[r] : d->fref_par[r];
    int s = f->stride[c ? 1 : 0];
    int h = (d->height + 1) & ~1;
    const uint8_t *p = (f->icpar >> par) & 1 ? f->icplane[c] : f->plane[c]; // (compensated: intensity_field)
    View v = { p + (size_t)par * s, 2 * s, c ? (d->width + 1) / 2 : d->width, c ? (h + 1) / 2 : h, false };
    return v;
}

static View fref_view(const Vc1Decoder *d, int r, int c)
{
    return dref_view(d, 0, r, c);
}

// A field's vector is in its own lines; the other parity's lies half a line off (fp_mode.py, fp_chroma.py): the bottom
// field reading the top one 2 quarters down, luma and chroma alike.
static inline int fref_offset(const Vc1Decoder *d, int r)
{
    return r ? 0 : d->parity ? 2 : -2;
}

// With two references a candidate of the other one is scaled to the one predicted (fp_scale.py for a second field,
// fp_scale1.py for a first): to the field of the other parity by a factor; to the same parity's, near 0 by another
// factor, beyond a zone by a third plus an offset away from 0, vertically held to -64..63. By the field (first, second)
// and REFDIST, from 3 on as 3.
static const int16_t fs_opp[2][4] = { { 128, 192, 213, 224 }, { 128, 64, 43, 32 } };
static const int16_t fs_same1[2][4] = { { 512, 341, 307, 293 }, { 512, 1024, 1536, 2048 } };
static const int16_t fs_same2[2][4] = { { 219, 236, 242, 245 }, { 219, 204, 200, 198 } };
static const uint8_t fs_zone[2][2][4] = { { { 32, 48, 53, 56 }, { 8, 12, 13, 14 } }, { { 32, 16, 11, 8 }, { 8, 4, 3, 2 } } };
static const uint8_t fs_offset[2][2][4] = { { { 37, 20, 14, 11 }, { 10, 5, 4, 3 } }, { { 37, 52, 56, 58 }, { 10, 13, 14, 15 } } };

// A B field's backward scaling in its first field (fb_scale.py, fb_scale2.py): the other parity's reference is the
// farther one, so the roles turn round (the factor towards the same parity, the zones towards the other).
static const int16_t fbs_same[4] = { 171, 205, 219, 228 };
static const int16_t fbs_opp1[4] = { 384, 320, 299, 288 };
static const int16_t fbs_opp2[4] = { 230, 239, 244, 246 };
static const uint8_t fbs_zone[2][4] = { { 43, 51, 55, 57 }, { 11, 13, 14, 14 } };
static const uint8_t fbs_offset[2][4] = { { 26, 17, 12, 10 }, { 7, 4, 3, 3 } };

static int fscale(const Vc1Decoder *d, int v, int axis, int to_same)
{
    // (the tables: P fields' first or second field by REFDIST; a B field's by its distance each way, d->stab, d->sidx)
    int r = d->sidx, f = d->stab;
    if (f == 2) {
        int half = d->mode == MODE_1MV_HPEL || d->mode == MODE_HPEL_BILIN;
        if (half)
            v /= 2;
        int s;
        if (to_same) {
            s = (v * fbs_same[r]) >> 8;
        } else {
            if (iabs(v) < fbs_zone[axis][r])
                s = (v * fbs_opp1[r]) >> 8;
            else
                s = ((v * fbs_opp2[r]) >> 8) + (v < 0 ? -fbs_offset[axis][r] : fbs_offset[axis][r]);
            if (axis)
                s = s < -64 ? -64 : s > 63 ? 63 : s;
        }
        return half ? 2 * s : s;
    }
    // (in the half-pel modes in half pels: fhs in the notes)
    int half = d->mode == MODE_1MV_HPEL || d->mode == MODE_HPEL_BILIN;
    if (half)
        v /= 2;
    int s;
    if (!to_same) {
        s = (v * fs_opp[f][r]) >> 8;
    } else {
        if (iabs(v) < fs_zone[f][axis][r])
            s = (v * fs_same1[f][r]) >> 8;
        else
            s = ((v * fs_same2[f][r]) >> 8) + (v < 0 ? -fs_offset[f][axis][r] : fs_offset[f][axis][r]);
        if (axis)
            s = s < -64 ? -64 : s > 63 ? 63 : s;
    }
    return half ? 2 * s : s;
}

static bool fcandidate(const Vc1Decoder *d, int bx, int by, int *x, int *y, int *r)
{
    size_t kb = (size_t)by * 2 * d->mbw + bx;
    if (d->bfield) { // (a B field: the way being predicted's)
        int k = d->fbk[d->bdir][kb];
        if (!k)
            return false;
        *x = d->ivec[d->bdir][kb][0];
        *y = d->ivec[d->bdir][kb][1];
        *r = k - 1;
        return true;
    }
    const BlockInfo *i = d->yb + kb;
    if (i->intra)
        return false;
    *x = i->mv[0];
    *y = i->mv[1];
    *r = i->rsame;
    return true;
}

// The prediction of a field P macroblock's vector (n -1) or of its block n (fp_pred.py): candidates above (A), above to
// the right (B; at the picture's right edge above to the left), to the left (C), of a macroblock of four vectors the block
// nearest; intra ones offer none; the median of
// three, of two and 0, or the one. Far from A or C, with both there, a bit names which to take instead (fp_hybrid.py).
static void fpredict(Vc1Decoder *d, Bits *b, int mbx, int mby, int n, int dx, int dy, int rs, int *mx, int *my, int *ref)
{
    int col = n >= 0 ? n & 1 : 0, row = n >= 0 ? n >> 1 : 0;
    int bx = 2 * mbx + col, by = 2 * mby + row, bw = 2 * d->mbw;
    int off;
    if (n < 0) // (at the right edge the above left macroblock's lower left block: fp_pred4.py)
        off = mbx == d->mbw - 1 ? -2 : 2;
    else if (n == 0)
        off = mbx > 0 ? -1 : 1;
    else if (n == 1)
        off = mbx == d->mbw - 1 ? -1 : 1;
    else
        off = n == 2 ? 1 : -1;
    int v[3][2] = { { 0, 0 }, { 0, 0 }, { 0, 0 } }, r[3] = { 0, 0, 0 };
    bool ok[3] = { false, false, false };
    if (by > 2 * d->slice_top) {
        ok[0] = fcandidate(d, bx, by - 1, &v[0][0], &v[0][1], &r[0]);
        if (bx + off >= 0 && bx + off < bw)
            ok[1] = fcandidate(d, bx + off, by - 1, &v[1][0], &v[1][1], &r[1]);
    }
    if (bx > 0)
        ok[2] = fcandidate(d, bx - 1, by, &v[2][0], &v[2][1], &r[2]);
    // two references (fp_pred2.py): the one more candidates have is predicted (the other parity's on a tie or with none),
    // the code naming it or the other; the candidates of the other one scaled to it
    int chosen = d->reffield;
    if (d->numref || d->bfield) {
        int same = 0, opp = 0;
        for (int k = 0; k < 3; k++)
            if (ok[k])
                *(r[k] ? &same : &opp) += 1;
        int dom = same > opp;
        chosen = rs ? !dom : dom;
        for (int k = 0; k < 3; k++)
            if (ok[k] && r[k] != chosen) {
                v[k][0] = fscale(d, v[k][0], 0, chosen);
                v[k][1] = fscale(d, v[k][1], 1, chosen);
            }
    }
    int count = ok[0] + ok[1] + ok[2];
    int px = 0, py = 0;
    if (count == 3) {
        px = median3(v[0][0], v[1][0], v[2][0]);
        py = median3(v[0][1], v[1][1], v[2][1]);
    } else if (count == 2) {
        px = median3(ok[0] ? v[0][0] : 0, ok[1] ? v[1][0] : 0, ok[2] ? v[2][0] : 0);
        py = median3(ok[0] ? v[0][1] : 0, ok[1] ? v[1][1] : 0, ok[2] ? v[2][1] : 0);
    } else if (count) {
        int k = ok[0] ? 0 : ok[1] ? 1 : 2;
        px = v[k][0];
        py = v[k][1];
    }
    // (b NULL: a B macroblock's prediction the way it doesn't go, read from no bits)
    if (ok[0] && ok[2] && b && (!d->bfield || vc1_bfield_hybrid == 1 || (vc1_bfield_hybrid == 2 && d->bdir == 0))) {
        bool ask = iabs(px - v[0][0]) + iabs(py - v[0][1]) > 32 || iabs(px - v[2][0]) + iabs(py - v[2][1]) > 32;
        if (ask) {
            int k = bits_u1(b) ? 0 : 2;
            px = v[k][0];
            py = v[k][1];
        }
    }
    *ref = chosen;
    *mx = ((px + dx + d->range_x) & (2 * d->range_x - 1)) - d->range_x;
    // vertically (fesc3-5 in the notes): with two references half the range; a bottom field reading the top one (reference
    // 0) wraps from one less than the range's lowest to its highest
    int h = d->numref || d->bfield ? d->range_y >> 1 : d->range_y, up = d->parity && chosen == 0;
    *my = ((py + dy + h - up) & (2 * h - 1)) - (h - up);
}

static bool read_fmv(Vc1Decoder *d, Bits *b, int *dx, int *dy, int *rs)
{
    *rs = 0;
    if (!d->numref && !d->bfield) {
        if (!read_imv(d, b, dx, dy))
            return false;
    } else { // (fp_mv2.py: y's class's low bit names the reference; the escape has it as y's low bit)
        int s = vlc(b, T_FMV2 + d->imvtab);
        if (s < 0)
            return false;
        const Vc1Code *c = &vc1_fmv2[d->imvtab][s];
        if (c->run == 9) {
            *dx = (int)bits_u(b, d->kx);
            int y = (int)bits_u(b, d->ky);
            *rs = y & 1;
            *dy = (y + *rs) >> 1;
        } else {
            *rs = c->level & 1;
            for (int k = 0; k < 2; k++) {
                int cl = k ? c->level >> 1 : c->run, v = 0;
                bool ext = (d->dmvrange >> k) & 1;
                if (cl) {
                    int e = (int)bits_u(b, cl + ext);
                    v = (ext ? (1 << cl) - 1 : imv_offset[cl]) + (e >> 1);
                    if (e & 1)
                        v = -v;
                }
                *(k ? dy : dx) = v;
            }
        }
        if (b->overrun)
            return false;
    }
    if (d->mode == MODE_1MV_HPEL || d->mode == MODE_HPEL_BILIN) { // (in half pels: fh1 in the notes)
        *dx *= 2;
        *dy *= 2;
    }
    return true;
}

static bool fp_mb(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw, k = mby * d->mbw + mbx;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + k, d->cb[1] + k };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    uint8_t *y0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    uint8_t *c0[2] = { f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    int kind = vlc(b, T_FMBMODE + d->fmixed * 8 + d->fmbmodetab);
    if (kind < 0)
        return false;
    if (kind == VC1_FMB_INTRA || kind == VC1_FMB_INTRA_CBP) {
        // the quantiser, the AC prediction bit, the pattern (ffuzz.py, every order tried)
        q = read_mquant(d, b, mbx, mby);
        bool acpred = bits_u1(b);
        int cbp = 0;
        if (kind == VC1_FMB_INTRA_CBP) {
            cbp = vlc(b, T_ICBP + d->icbptab);
            if (cbp < 0)
                return false;
            cbp++;
        }
        for (int i = 0; i < 6; i++) {
            infos[i]->mv[0] = infos[i]->mv[1] = 0;
            uint8_t *dst = i < 4 ? y0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8 : c0[i - 4];
            if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, i < 4 ? sy : sc))
                return false;
        }
        return true;
    }
    bool four = kind == VC1_FMB_4MV || kind == VC1_FMB_4MV_CBP;
    bool coded = kind == VC1_FMB_1MV0_CBP || kind == VC1_FMB_1MV_CBP || kind == VC1_FMB_4MV_CBP;
    int cmx, cmy, cref;
    if (!four) {
        int dx = 0, dy = 0, rs = 0, mx, my, r;
        if ((kind == VC1_FMB_1MV || kind == VC1_FMB_1MV_CBP) && !read_fmv(d, b, &dx, &dy, &rs))
            return false;
        fpredict(d, b, mbx, mby, -1, dx, dy, rs, &mx, &my, &r);
        if (!d->fref[r])
            return false;
        for (int i = 0; i < 6; i++) {
            infos[i]->one = 1;
            if (i < 4) {
                infos[i]->mv[0] = (int16_t)mx;
                infos[i]->mv[1] = (int16_t)my;
                infos[i]->rsame = (uint8_t)r;
            }
        }
        mc_luma_at(d, fref_view(d, r, 0), y0, sy, mbx * 16, mby * 16, 16, 16, mx, my + fref_offset(d, r));
        cmx = chroma_mv(mx);
        cmy = chroma_mv(my);
        cref = r;
    } else {
        int bp = vlc(b, T_4MVBP + d->bp4tab);
        if (bp < 0)
            return false;
        int mvs[4][2], refs[4];
        for (int n = 0; n < 4; n++) {
            int dx = 0, dy = 0, rs = 0;
            if (((bp >> (3 - n)) & 1) && !read_fmv(d, b, &dx, &dy, &rs))
                return false;
            fpredict(d, b, mbx, mby, n, dx, dy, rs, &mvs[n][0], &mvs[n][1], &refs[n]);
            if (!d->fref[refs[n]])
                return false;
            infos[n]->mv[0] = (int16_t)mvs[n][0];
            infos[n]->mv[1] = (int16_t)mvs[n][1];
            infos[n]->rsame = (uint8_t)refs[n];
            mc_luma_at(d, fref_view(d, refs[n], 0), y0 + (size_t)(n >> 1) * 8 * sy + (size_t)(n & 1) * 8, sy, mbx * 16 + (n & 1) * 8,
                       mby * 16 + (n >> 1) * 8, 8, 8, mvs[n][0], mvs[n][1] + fref_offset(d, refs[n]));
        }
        // the chroma's vector (fp_chroma4.py): from the reference more blocks read (the same parity's on a tie), of its
        // blocks' vectors the middle two of four averaged, the median of three, or the two averaged
        int same = refs[0] + refs[1] + refs[2] + refs[3];
        cref = same >= 4 - same;
        int t[2], v[4][2] = { { 0, 0 } }, m = 0;
        for (int n = 0; n < 4; n++)
            if (refs[n] == cref) {
                v[m][0] = mvs[n][0];
                v[m][1] = mvs[n][1];
                m++;
            }
        for (int c = 0; c < 2; c++)
            t[c] = m == 4 ? median4(v[0][c], v[1][c], v[2][c], v[3][c]) : m == 3 ? median3(v[0][c], v[1][c], v[2][c]) : (v[0][c] + v[1][c]) / 2;
        cmx = chroma_mv(t[0]);
        cmy = chroma_mv(t[1]);
    }
    cmx = chroma_final(d, cmx);
    cmy = chroma_final(d, cmy);
    infos[4]->mv[0] = infos[5]->mv[0] = (int16_t)cmx;
    infos[4]->mv[1] = infos[5]->mv[1] = (int16_t)cmy;
    infos[4]->rsame = infos[5]->rsame = (uint8_t)cref; // (blocks of other references count as of other vectors)
    for (int c = 0; c < 2; c++)
        mc_chroma_at(d, fref_view(d, cref, c + 1), c0[c], sc, mbx * 8, mby * 8, 8, 8, cmx, cmy + fref_offset(d, cref));
    if (!coded)
        return true;
    int cbp = vlc(b, T_ICBP + d->icbptab);
    if (cbp < 0)
        return false;
    cbp++;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        uint8_t *dst = i < 4 ? y0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8 : c0[i - 4];
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, i < 4 ? sy : sc))
            return false;
    }
    return true;
}

static bool read_fp_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->bfield = false;
    d->stab = d->field;
    d->sidx = d->refdist < 3 ? d->refdist : 3;
    d->numref = bits_u1(b);
    d->reffield = d->numref ? 0 : (int)bits_u1(b);
    read_mvrange(d, b);
    d->dmvrange = 0;
    if (s->extended_dmv) {
        int n = 0;
        while (n < 3 && bits_u1(b))
            n++;
        d->dmvrange = n;
    }
    bool intensity;
    d->mode = read_mode(d, b, &intensity);
    if (intensity) {
        // INTCOMPFIELD (fp_ic.py): 1 both reference fields (the top one by the first scale and shift, the bottom one by
        // the second), 00 the top one, 01 the bottom one; named by parity, whichever field this is
        int which = bits_u1(b) ? 3 : bits_u1(b) ? 2 : 1;
        for (int p = 0; p < 2; p++) {
            if (!((which >> p) & 1))
                continue;
            int lumscale = (int)bits_u(b, 6), lumshift = (int)bits_u(b, 6);
            int r = p == d->parity; // (the reference of that parity: 1 the same's, 0 the other's)
            if (!d->fref[r]) // (one not there: Windows finds the field broken)
                return false;
            intensity_field(d, (Frame *)d->fref[r], p, lumscale, lumshift);
        }
    }
    d->fmixed = d->mode == MODE_MIXED;
    d->fmbmodetab = (int)bits_u(b, 3);
    d->imvtab = (int)bits_u(b, d->numref ? 3 : 2);
    d->icbptab = (int)bits_u(b, 3);
    if (d->fmixed)
        d->bp4tab = (int)bits_u(b, 2);
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

static bool decode_fp(Vc1Decoder *d, Bits *b)
{
    if (!read_fp_fields(d, b))
        return false;
    if (!d->fref[0] && !d->fref[1])
        return false;
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            if (!fp_mb(d, b, mbx, mby))
                return false;
#ifdef VC1_PROBES
            if (vc1_probe_at == vc1_probe_frame && mby * d->mbw + mbx < 8192) { // (a P field's macroblock: its blocks)
                int16_t *o = vc1_probe_data + (size_t)(mby * d->mbw + mbx) * 32;
                size_t kb = (size_t)2 * mby * 2 * d->mbw + 2 * mbx, ks[4] = { kb, kb + 1, kb + 2 * d->mbw, kb + 2 * d->mbw + 1 };
                memset(o, 0, 32 * sizeof(int16_t));
                for (int n = 0; n < 4; n++) {
                    o[20 + 2 * n] = d->yb[ks[n]].mv[0];
                    o[21 + 2 * n] = d->yb[ks[n]].mv[1];
                    o[12 + n] = d->yb[ks[n]].rsame;
                    o[2 + n] = d->yb[ks[n]].intra;
                }
                o[0] = 1;
                o[29] = (int16_t)d->numref;
                o[30] = (int16_t)d->mode;
                o[31] = (int16_t)d->parity;
            }
#endif
        }
    }
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Interlaced field B pictures (tools/wmvprobe/fb*.py). The references: forward the earlier anchor's fields (for the
// second field, of the other parity this frame's first field), backward the later anchor's; the vector codes those of
// two references, a bit in them naming the predicted one or the other. A macroblock: its mode (P fields' tables), the
// forward bit (FORWARDMB), if not forward BMVTYPE (0 backward, 10 direct, 11 interpolated), for interpolated a bit for
// the backward vector's difference, the differences (forward, then backward), the pattern after them. Each way is
// predicted as a P field of two references is, from the vectors that way of the blocks around; a macroblock that doesn't
// go a way keeps its prediction that way for those after (fb_keep.py). Direct: the later anchor's vector there, of its
// field of the same parity, scaled by BFRACTION each way, from the references of the parity it read (fb_direct.py).

int vc1_fb_fwd2_tab = 1;
int vc1_bfield_dscale = 2; // (direct vectors in both half-pel modes scaled in half pels: ffuzz.py bhpel4)

// The scaling between the two references of the way dir (fb_scale.py): forward by FRFD = BFRACTION x REFDIST, backward
// by BRFD = REFDIST - FRFD - 1, both from 3 on as 3; forward in a first field and backward in a second as a P first
// field's, backward in a first field a table of its own.
static void fb_scales(Vc1Decoder *d, int dir)
{
    int frfd = (d->bfraction * d->refdist) >> 8, brfd = d->refdist - frfd - 1;
    int idx = dir ? (brfd < 0 ? 0 : brfd) : frfd;
    d->sidx = idx < 3 ? idx : 3;
    d->stab = dir ? (d->field ? 0 : 2) : (d->field ? vc1_fb_fwd2_tab : 0);
}

static void fb_predict(Vc1Decoder *d, Bits *b, int dir, int mbx, int mby, int n, int dx, int dy, int rs, int *mx, int *my, int *ref)
{
    d->bdir = dir;
    fb_scales(d, dir);
    fpredict(d, b, mbx, mby, n, dx, dy, rs, mx, my, ref);
}

// A direct macroblock's vectors each way: the later anchor's same parity field's macroblock there (store_fcol; intra or
// none: 0 from the references of the same parity).
static void fb_direct(Vc1Decoder *d, int mbx, int mby, int mv[2][2], int rf[2])
{
    size_t kb = (size_t)2 * mby * 2 * d->mbw + 2 * mbx;
    int k = d->fcolk[d->parity][kb];
    int c[2] = { 0, 0 }, r = 1;
    if (k) {
        c[0] = d->fcol[d->parity][kb][0];
        c[1] = d->fcol[d->parity][kb][1];
        r = k - 1;
    }
    for (int dir = 0; dir < 2; dir++) {
        for (int j = 0; j < 2; j++) {
            int n = d->bfraction - (dir ? 256 : 0);
            bool half = vc1_bfield_dscale == 2 ? d->mode == MODE_1MV_HPEL || d->mode == MODE_HPEL_BILIN : vc1_bfield_dscale == 0 && d->mode == MODE_HPEL_BILIN;
            mv[dir][j] = half ? 2 * ((c[j] * n + 255) >> 9) : (c[j] * n + 128) >> 8;
        }
        rf[dir] = r;
    }
}

static void fb_set(Vc1Decoder *d, int dir, size_t kb, int x, int y, int r)
{
    d->ivec[dir][kb][0] = (int16_t)x;
    d->ivec[dir][kb][1] = (int16_t)y;
    d->fbk[dir][kb] = (uint8_t)(r + 1);
}

// One way's prediction of a w x h luma block at (x, y) and, for a whole macroblock, its chroma. (The rounding is the
// pair's RNDCTRL both ways: 0 for B fields, or the other way's, or the anchor's, were each tried and worse.)
static void fb_mc(Vc1Decoder *d, int dir, uint8_t *dy, int sy, uint8_t *du, uint8_t *dv, int sc, int x, int y, int w, int h, int mx, int my, int r)
{
    mc_luma_at(d, dref_view(d, dir, r, 0), dy, sy, x, y, w, h, mx, my + fref_offset(d, r));
    if (!du)
        return;
    int cmx = chroma_final(d, chroma_mv(mx)), cmy = chroma_final(d, chroma_mv(my));
    mc_chroma_at(d, dref_view(d, dir, r, 1), du, sc, x / 2, y / 2, 8, 8, cmx, cmy + fref_offset(d, r));
    mc_chroma_at(d, dref_view(d, dir, r, 2), dv, sc, x / 2, y / 2, 8, 8, cmx, cmy + fref_offset(d, r));
}

#ifdef VC1_PROBES
static int fb_probe_way, fb_probe_kind;
#endif

static bool fb_mb(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
#ifdef VC1_PROBES
    fb_probe_way = 0;
    fb_probe_kind = -1;
#endif
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw, k = mby * d->mbw + mbx;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + k, d->cb[1] + k };
    size_t kb0 = (size_t)2 * mby * bw + 2 * mbx, kbs[4] = { kb0, kb0 + 1, kb0 + bw, kb0 + bw + 1 };
    int q = d->pq;
    for (int i = 0; i < 6; i++)
        clear_inter(infos[i], q);
    uint8_t *y0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    uint8_t *c0[2] = { f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    int kind = vlc(b, T_FMBMODE + d->fmixed * 8 + d->fmbmodetab);
    if (kind < 0)
        return false;
    if (kind == VC1_FMB_INTRA || kind == VC1_FMB_INTRA_CBP) {
        for (int i = 0; i < 4; i++)
            d->fbk[0][kbs[i]] = d->fbk[1][kbs[i]] = 0;
        q = read_mquant(d, b, mbx, mby);
        bool acpred = bits_u1(b);
        int cbp = 0;
        if (kind == VC1_FMB_INTRA_CBP) {
            cbp = vlc(b, T_ICBP + d->icbptab);
            if (cbp < 0)
                return false;
            cbp++;
        }
        for (int i = 0; i < 6; i++) {
            infos[i]->mv[0] = infos[i]->mv[1] = 0;
            uint8_t *dst = i < 4 ? y0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8 : c0[i - 4];
            if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, i < 4 ? sy : sc))
                return false;
        }
        return true;
    }
    bool four = kind == VC1_FMB_4MV || kind == VC1_FMB_4MV_CBP;
    bool coded = kind == VC1_FMB_1MV0_CBP || kind == VC1_FMB_1MV_CBP || kind == VC1_FMB_4MV_CBP;
    bool fwd = d->type_raw ? bits_u1(b) : d->plane_type[k];
    int way = 1; // 1 forward, 2 backward, 3 interpolated, 4 direct
    if (!fwd)
        way = four || !bits_u1(b) ? 2 : bits_u1(b) ? 3 : 4; // (four vectors not forward go backward, no BMVTYPE)
#ifdef VC1_PROBES
    fb_probe_way = way;
    fb_probe_kind = kind;
#endif
    uint8_t tmp[3][256];
    if (!four) {
        int mv[2][2], rf[2];
        if (way == 4) {
            fb_direct(d, mbx, mby, mv, rf);
        } else {
            bool has = kind == VC1_FMB_1MV || kind == VC1_FMB_1MV_CBP;
            bool second = way == 3 && bits_u1(b);
            int dd[2][2] = { { 0, 0 }, { 0, 0 } }, rs[2] = { 0, 0 };
            if ((way == 1 || way == 3) && has && !read_fmv(d, b, &dd[0][0], &dd[0][1], &rs[0]))
                return false;
            if (((way == 2 && has) || second) && !read_fmv(d, b, &dd[1][0], &dd[1][1], &rs[1]))
                return false;
            for (int dir = 0; dir < 2; dir++) {
                bool used = way == 3 || way == dir + 1;
                fb_predict(d, used ? b : NULL, dir, mbx, mby, -1, dd[dir][0], dd[dir][1], rs[dir], &mv[dir][0], &mv[dir][1], &rf[dir]);
            }
        }
        for (int dir = 0; dir < 2; dir++)
            for (int i = 0; i < 4; i++)
                fb_set(d, dir, kbs[i], mv[dir][0], mv[dir][1], rf[dir]);
        for (int i = 0; i < 4; i++) {
            infos[i]->mv[0] = (int16_t)mv[way == 2][0];
            infos[i]->mv[1] = (int16_t)mv[way == 2][1];
            infos[i]->rsame = (uint8_t)rf[way == 2];
        }
        for (int i = 0; i < 6; i++)
            infos[i]->one = 1;
        if (way <= 2) {
            fb_mc(d, way - 1, y0, sy, c0[0], c0[1], sc, mbx * 16, mby * 16, 16, 16, mv[way - 1][0], mv[way - 1][1], rf[way - 1]);
        } else {
            fb_mc(d, 0, y0, sy, c0[0], c0[1], sc, mbx * 16, mby * 16, 16, 16, mv[0][0], mv[0][1], rf[0]);
            fb_mc(d, 1, tmp[0], 16, tmp[1], tmp[2], 8, mbx * 16, mby * 16, 16, 16, mv[1][0], mv[1][1], rf[1]);
            for (int c = 0; c < 3; c++) {
                int n = c ? 8 : 16, st = c ? sc : sy;
                uint8_t *dst = c ? c0[c - 1] : y0;
                for (int y = 0; y < n; y++)
                    for (int x = 0; x < n; x++)
                        dst[y * st + x] = (uint8_t)((dst[y * st + x] + tmp[c][y * n + x] + 1) >> 1);
            }
        }
    } else {
        int dir = way - 1;
        int bp = vlc(b, T_4MVBP + d->bp4tab);
        if (bp < 0)
            return false;
        int mvs[4][2], refs[4];
        // the other way it keeps one vector, a whole macroblock's prediction (Windows' encoder's field pairs with B frames)
        int kx, ky, kr;
        fb_predict(d, NULL, 1 - dir, mbx, mby, -1, 0, 0, 0, &kx, &ky, &kr);
        for (int n = 0; n < 4; n++) {
            int dx = 0, dy = 0, rs = 0;
            if (((bp >> (3 - n)) & 1) && !read_fmv(d, b, &dx, &dy, &rs))
                return false;
            fb_predict(d, b, dir, mbx, mby, n, dx, dy, rs, &mvs[n][0], &mvs[n][1], &refs[n]);
            fb_set(d, dir, kbs[n], mvs[n][0], mvs[n][1], refs[n]);
            fb_set(d, 1 - dir, kbs[n], kx, ky, kr);
            infos[n]->mv[0] = (int16_t)mvs[n][0];
            infos[n]->mv[1] = (int16_t)mvs[n][1];
            infos[n]->rsame = (uint8_t)refs[n];
            fb_mc(d, dir, y0 + (size_t)(n >> 1) * 8 * sy + (size_t)(n & 1) * 8, sy, NULL, NULL, sc, mbx * 16 + (n & 1) * 8, mby * 16 + (n >> 1) * 8, 8, 8, mvs[n][0], mvs[n][1], refs[n]);
        }
        int same = refs[0] + refs[1] + refs[2] + refs[3];
        int cref = same >= 4 - same, t[2], v[4][2] = { { 0, 0 } }, m = 0;
        for (int n = 0; n < 4; n++)
            if (refs[n] == cref) {
                v[m][0] = mvs[n][0];
                v[m][1] = mvs[n][1];
                m++;
            }
        for (int c = 0; c < 2; c++)
            t[c] = m == 4 ? median4(v[0][c], v[1][c], v[2][c], v[3][c]) : m == 3 ? median3(v[0][c], v[1][c], v[2][c]) : (v[0][c] + v[1][c]) / 2;
        int cmx = chroma_final(d, chroma_mv(t[0])), cmy = chroma_final(d, chroma_mv(t[1]));
        for (int c = 0; c < 2; c++)
            mc_chroma_at(d, dref_view(d, dir, cref, c + 1), c0[c], sc, mbx * 8, mby * 8, 8, 8, cmx, cmy + fref_offset(d, cref));
        infos[4]->rsame = infos[5]->rsame = (uint8_t)cref;
    }
    if (!coded)
        return true;
    int cbp = vlc(b, T_ICBP + d->icbptab);
    if (cbp < 0)
        return false;
    cbp++;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        uint8_t *dst = i < 4 ? y0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8 : c0[i - 4];
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, i < 4 ? sy : sc))
            return false;
    }
    return true;
}

static bool read_fb_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->bfield = true;
    d->numref = false;
    d->reffield = 0;
    read_mvrange(d, b);
    d->dmvrange = 0;
    if (s->extended_dmv) {
        int n = 0;
        while (n < 3 && bits_u1(b))
            n++;
        d->dmvrange = n;
    }
    // MVMODE as P's without intensity compensation, its last code 000 (fb10 in the notes)
    static const uint8_t low[4] = { MODE_1MV, MODE_MIXED, MODE_1MV_HPEL, MODE_HPEL_BILIN };
    static const uint8_t high[4] = { MODE_HPEL_BILIN, MODE_1MV, MODE_1MV_HPEL, MODE_MIXED };
    int m = 0;
    while (m < 3 && !bits_u1(b))
        m++;
    d->mode = (d->pq <= 12 ? low : high)[m];
    d->fmixed = d->mode == MODE_MIXED;
    if (!read_plane(d, b, d->plane_type, &d->type_raw)) // the forward macroblocks
        return false;
    d->fmbmodetab = (int)bits_u(b, 3);
    d->imvtab = (int)bits_u(b, 3);
    d->icbptab = (int)bits_u(b, 3);
    if (d->fmixed)
        d->bp4tab = (int)bits_u(b, 2);
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

static bool decode_fb(Vc1Decoder *d, Bits *b)
{
    bool ok = read_fb_fields(d, b) && d->fref[0] && d->fref[1] && d->bref[0] && d->bref[1];
    for (int mby = 0; ok && mby < d->mbh; mby++) {
        if (!start_row(d, b, mby)) {
            ok = false;
            break;
        }
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            if (!fb_mb(d, b, mbx, mby)) {
                ok = false;
                break;
            }
#ifdef VC1_PROBES
            if (vc1_probe_at == vc1_probe_frame && mby * d->mbw + mbx < 8192) { // (a B field's macroblock: each way's first block)
                int16_t *o = vc1_probe_data + (size_t)(mby * d->mbw + mbx) * 32;
                size_t kb = (size_t)2 * mby * 2 * d->mbw + 2 * mbx;
                memset(o, 0, 32 * sizeof(int16_t));
                for (int dir = 0; dir < 2; dir++) {
                    o[20 + 3 * dir] = d->ivec[dir][kb][0];
                    o[21 + 3 * dir] = d->ivec[dir][kb][1];
                    o[22 + 3 * dir] = d->fbk[dir][kb];
                }
                o[2] = d->yb[kb].intra;
                o[8] = d->yb[kb].coded | d->yb[kb + 1].coded << 1 | d->yb[kb + 2 * d->mbw].coded << 2 | d->yb[kb + 2 * d->mbw + 1].coded << 3;
                o[9] = d->cb[0][mby * d->mbw + mbx].coded | d->cb[1][mby * d->mbw + mbx].coded << 1;
                o[10] = d->fcol[d->parity][kb][0];
                o[11] = d->fcol[d->parity][kb][1];
                o[12] = d->fcolk[d->parity][kb];
                o[13] = (int16_t)d->parity;
                o[14] = (int16_t)d->field;
                o[26] = (int16_t)fb_probe_way;
                o[27] = (int16_t)fb_probe_kind;
                o[28] = d->yb[kb].mv[0];
                o[29] = d->yb[kb].mv[1];
                o[30] = (int16_t)d->mode;
                o[31] = (int16_t)d->bfraction;
                // (blocks 1-3's vectors, the references' bits, the chroma's vector and reference)
                size_t k1 = kb + 1, k2 = kb + 2 * d->mbw, k3 = k2 + 1;
                o[3] = d->yb[k1].mv[0], o[4] = d->yb[k1].mv[1];
                o[5] = d->yb[k2].mv[0], o[6] = d->yb[k2].mv[1];
                o[7] = d->yb[k3].mv[0], o[15] = d->yb[k3].mv[1];
                o[0] = (int16_t)(d->yb[kb].rsame | d->yb[k1].rsame << 1 | d->yb[k2].rsame << 2 | d->yb[k3].rsame << 3);
                o[16] = d->cb[0][mby * d->mbw + mbx].mv[0];
                o[17] = d->cb[0][mby * d->mbw + mbx].mv[1];
                o[18] = d->cb[0][mby * d->mbw + mbx].rsame;
                o[19] = (int16_t)d->cb[0][mby * d->mbw + mbx].q;
            }
#endif
        }
    }
    d->bfield = false;
    return ok && !b->overrun;
}

static bool decode_ib(Vc1Decoder *d, Bits *b)
{
    d->ib_other = vc1_ib_other;
    if (!read_ib_fields(d, b))
        return false;
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++)
            if (!ib_mb(d, b, mbx, mby))
                return false;
    }
    return !b->overrun;
}

#ifdef VC1_PROBES
int vc1_probe_way, vc1_probe_lf_pq;
// What each macroblock of one chosen frame held: skip, four vectors, intra flags, vectors, parts coded, transform splits.
int vc1_probe_frame = -1, vc1_probe_at;
int16_t vc1_probe_data[8192 * 32];
int vc1_probe_rnd, vc1_probe_mode, vc1_probe_pq, vc1_probe_tt;

static void probe_mb(const Vc1Decoder *d, int mbx, int mby, bool skip, bool four)
{
    if (vc1_probe_at != vc1_probe_frame)
        return;
    int k = mby * d->mbw + mbx;
    if (k >= 8192)
        return;
    int16_t *o = vc1_probe_data + (size_t)k * 32;
    int bw = 2 * d->mbw;
    const BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    const BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + (size_t)k, d->cb[1] + (size_t)k };
    o[0] = skip;
    o[1] = four;
    for (int i = 0; i < 6; i++) {
        o[2 + i] = infos[i]->intra;
        o[8 + i] = infos[i]->pat;
        o[14 + i] = infos[i]->split;
    }
    for (int i = 0; i < 4; i++) {
        o[20 + 2 * i] = infos[i]->mv[0];
        o[21 + 2 * i] = infos[i]->mv[1];
    }
    o[28] = infos[4]->mv[0];
    o[29] = infos[4]->mv[1];
    o[30] = o[31] = 0;
    vc1_probe_rnd = d->rnd;
    vc1_probe_mode = d->mode;
    vc1_probe_pq = d->pq;
    vc1_probe_tt = d->tt_frame ? d->tt_type : -1;
}
#define PROBE_MB(d, x, y, sk, fr) probe_mb(d, x, y, sk, fr)
#else
#define PROBE_MB(d, x, y, sk, fr) ((void)0)
#endif

// ---------------------------------------------------------------------------
// B macroblocks

enum { BMV_FORWARD, BMV_BACKWARD, BMV_BOTH };

static inline int scale_mv(const Vc1Decoder *d, int v, bool back)
{
    int n = d->bfraction - (back ? 256 : 0);
    if (d->mode == MODE_HPEL_BILIN)
        return 2 * ((v * n + 255) >> 9);
    return (v * n + 128) >> 8;
}

// How far a B frame's predicted vector may reach outside the frame. Main counts in half the units Advanced does, so it stops
// well inside what a vector could otherwise reach.
static void pull_back(const Vc1Decoder *d, int mbx, int mby, int sh, int *x, int *y)
{
    int lim = 4 - (1 << sh);
    int qx = mbx << sh, qy = mby << sh;
    int xmax = (d->mbw << sh) - 4, ymax = (d->mbh << sh) - 4;
    if (qx + *x < lim)
        *x = lim - qx;
    if (qy + *y < lim)
        *y = lim - qy;
    if (qx + *x > xmax)
        *x = xmax - qx;
    if (qy + *y > ymax)
        *y = ymax - qy;
}

// The whole-pel part of a vector held to a range, its fraction kept.
static inline int limit_whole(int v, int low, int high)
{
    int whole = v >> 2;
    whole = whole < low ? low : whole > high ? high : whole;
    return whole * 4 + (v & 3);
}

// A macroblock's default vectors, both ways from the later anchor's. Main limits the anchor's vector before scaling it, in
// whole pels and again by half the macroblock's real position; Advanced the scaled ones as it does predictions.
static void default_mvs(Vc1Decoder *d, int k, int mbx, int mby, bool direct)
{
    int cx = d->col[k][0], cy = d->col[k][1];
    if (!d->seq.advanced) {
        cx = limit_whole(cx, -8 - mbx * 8, (d->mbw - mbx) * 8);
        cy = limit_whole(cy, -8 - mby * 8, (d->mbh - mby) * 8);
    }
    int fx = scale_mv(d, cx, false), fy = scale_mv(d, cy, false);
    int bx = scale_mv(d, cx, true), by = scale_mv(d, cy, true);
    if (d->seq.advanced || direct) { // (a direct macroblock in Main has both limits, this one in full units)
        pull_back(d, mbx, mby, 6, &fx, &fy);
        pull_back(d, mbx, mby, 6, &bx, &by);
    }
    d->mvf[k][0] = (int16_t)fx;
    d->mvf[k][1] = (int16_t)fy;
    d->mvb[k][0] = (int16_t)bx;
    d->mvb[k][1] = (int16_t)by;
}

// A B macroblock's vector one way from those of its neighbours that way.
static void predict_b(const Vc1Decoder *d, const int16_t (*mv)[2], int mbx, int mby, int dx, int dy, int16_t *out)
{
    int w = d->mbw;
    const int16_t *me = mv[mby * w + mbx];
    int cx = mbx > 0 ? me[-2] : 0, cy = mbx > 0 ? me[-1] : 0;
    int px, py;
    if (mby > d->slice_top) {
        const int16_t *a = mv[(mby - 1) * w + mbx];
        if (w == 1) {
            px = a[0];
            py = a[1];
        } else {
            const int16_t *c = mv[(mby - 1) * w + (mbx == w - 1 ? mbx - 1 : mbx + 1)];
            px = median3(a[0], c[0], cx);
            py = median3(a[1], c[1], cy);
        }
    } else {
        px = cx;
        py = cy;
    }
    pull_back(d, mbx, mby, d->seq.advanced ? 6 : 5, &px, &py);
    out[0] = (int16_t)(((px + dx + d->range_x) & (2 * d->range_x - 1)) - d->range_x);
    out[1] = (int16_t)(((py + dy + d->range_y) & (2 * d->range_y - 1)) - d->range_y);
}

// The prediction: from the earlier anchor, the later one, or the two averaged.
static void b_motion(Vc1Decoder *d, int mbx, int mby, int way)
{
    Frame *f = d->cur;
    int k = mby * d->mbw + mbx;
    int sy = f->stride[0], sc = f->stride[1];
    uint8_t *dst[3] = { f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16, f->plane[1] + (size_t)mby * 8 * sc + (size_t)mbx * 8, f->plane[2] + (size_t)mby * 8 * sc + (size_t)mbx * 8 };
    uint8_t tmp[3][16 * 16];
    for (int w = 0; w < 2; w++) {
        if ((w == 0 && way == BMV_BACKWARD) || (w == 1 && way == BMV_FORWARD))
            continue;
        const int16_t *mv = w ? d->mvb[k] : d->mvf[k];
        const Frame *ref = w ? d->last : d->ic_valid ? &d->ic : d->prev;
        bool second = w == 1 && way == BMV_BOTH;
        int cmx = chroma_final(d, chroma_mv(mv[0])), cmy = chroma_final(d, chroma_mv(mv[1]));
        mc_luma(d, ref, second ? tmp[0] : dst[0], second ? 16 : sy, mbx * 16, mby * 16, 16, 16, mv[0], mv[1]);
        mc_chroma(d, ref, 1, second ? tmp[1] : dst[1], second ? 16 : sc, mbx * 8, mby * 8, cmx, cmy);
        mc_chroma(d, ref, 2, second ? tmp[2] : dst[2], second ? 16 : sc, mbx * 8, mby * 8, cmx, cmy);
    }
    if (way == BMV_BOTH) {
        for (int c = 0; c < 3; c++) {
            int n = c ? 8 : 16, st = c ? sc : sy;
            for (int y = 0; y < n; y++)
                for (int x = 0; x < n; x++)
                    dst[c][y * st + x] = (uint8_t)((dst[c][y * st + x] + tmp[c][y * 16 + x] + 1) >> 1);
        }
    }
}

static bool b_mb(Vc1Decoder *d, Bits *b, int mbx, int mby)
{
    Frame *f = d->cur;
    int sy = f->stride[0], sc = f->stride[1];
    int bw = 2 * d->mbw;
    int k = mby * d->mbw + mbx;
    BlockInfo *yb = d->yb + (size_t)2 * mby * bw + 2 * mbx;
    BlockInfo *infos[6] = { yb, yb + 1, yb + bw, yb + bw + 1, d->cb[0] + (size_t)k, d->cb[1] + (size_t)k };
    int q = d->pq;
    for (int i = 0; i < 6; i++) {
        clear_inter(infos[i], q);
        infos[i]->mv[0] = infos[i]->mv[1] = 0;
    }
    bool direct = d->type_raw ? bits_u1(b) : d->plane_type[k];
    bool skip = d->skip_raw ? bits_u1(b) : d->plane_skip[k];
    int dmv[2][2] = { { 0, 0 }, { 0, 0 } }; // forward, backward
    bool coef = false, intra = false;
    int way = BMV_BOTH;
    if (!direct) {
        if (!skip) {
            if (!read_mv(d, b, &dmv[0][0], &dmv[0][1], &coef, &intra))
                return false;
            dmv[1][0] = dmv[0][0];
            dmv[1][1] = dmv[0][1];
        }
        if (skip || !intra) {
            int t = read_tri(b);
            bool late = d->bfraction >= 128;
            if (t == 0) {
                way = late ? BMV_BACKWARD : BMV_FORWARD;
            } else if (t == 1) {
                way = late ? BMV_FORWARD : BMV_BACKWARD;
            } else {
                way = BMV_BOTH;
                dmv[0][0] = dmv[0][1] = 0;
            }
        }
    }
    // by default both ways come from the later anchor's vector
    default_mvs(d, k, mbx, mby, direct);

    bool more_mv = !direct && !skip && !intra && coef && way == BMV_BOTH;
    if (more_mv) { // the second vector, its flag now the one that counts
        bool intra2 = false;
        if (!read_mv(d, b, &dmv[0][0], &dmv[0][1], &coef, &intra2))
            return false;
    }
    if (intra) {
        d->mvf[k][0] = d->mvf[k][1] = d->mvb[k][0] = d->mvb[k][1] = 0;
    } else if (!direct) {
        if (way != BMV_BACKWARD)
            predict_b(d, d->mvf, mbx, mby, dmv[0][0], dmv[0][1], d->mvf[k]);
        if (way != BMV_FORWARD)
            predict_b(d, d->mvb, mbx, mby, dmv[1][0], dmv[1][1], d->mvb[k]);
    }
    if (!intra)
        b_motion(d, mbx, mby, way);
#ifdef VC1_PROBES
    vc1_probe_way = intra ? 3 : way;
#endif
    if (skip || (!direct && !intra && !coef))
        return true;
    uint8_t *dy0 = f->plane[0] + (size_t)mby * 16 * sy + (size_t)mbx * 16;
    if (intra) {
        int cbp = 0;
        bool acpred;
        if (coef) {
            acpred = bits_u1(b);
            cbp = vlc(b, T_CBP_INTER + d->cbptab);
            if (cbp < 0)
                return false;
            q = read_mquant(d, b, mbx, mby);
        } else {
            q = read_mquant(d, b, mbx, mby);
            acpred = bits_u1(b);
        }
        for (int i = 0; i < 6; i++) {
            uint8_t *dst = i < 4 ? dy0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8
                                 : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
            if (!intra_block(d, b, mbx, mby, i, (cbp >> (5 - i)) & 1, acpred, q, false, dst, i < 4 ? sy : sc))
                return false;
        }
        return true;
    }
    int cbp = vlc(b, T_CBP_INTER + d->cbptab);
    if (cbp < 0)
        return false;
    q = read_mquant(d, b, mbx, mby);
    for (int i = 0; i < 6; i++)
        infos[i]->q = (uint8_t)q;
    TtState tt = { 0, false, true };
    if (!read_ttmb(d, b, &tt))
        return false;
    for (int i = 0; i < 6; i++) {
        if (!((cbp >> (5 - i)) & 1))
            continue;
        uint8_t *dst = i < 4 ? dy0 + (size_t)(i >> 1) * 8 * sy + (size_t)(i & 1) * 8
                             : f->plane[i - 3] + (size_t)mby * 8 * sc + (size_t)mbx * 8;
        infos[i]->coded = 1;
        if (!inter_block(d, b, infos[i], &tt, q, dst, i < 4 ? sy : sc))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Frames

static void set_ac_sets(Vc1Decoder *d, int ac_y, int ac_c)
{
    d->ac_set_y = ac_y == 0 ? (d->pqindex <= 8 ? VC1_AC_HR_INTRA : VC1_AC_LM_INTRA) : ac_y == 1 ? VC1_AC_HM_INTRA : VC1_AC_MR_INTRA;
    d->ac_set_c = ac_c == 0 ? (d->pqindex <= 8 ? VC1_AC_HR_INTER : VC1_AC_LM_INTER) : ac_c == 1 ? VC1_AC_HM_INTER : VC1_AC_MR_INTER;
}

// The frame's choice of quantisers per macroblock.
static void read_vopdquant(Vc1Decoder *d, Bits *b)
{
    d->dquantfrm = true;
    d->dqprofile = DQ_FOUR_EDGES;
    d->dqbilevel = false;
    if (d->seq.dquant != 2) {
        d->dquantfrm = bits_u1(b);
        if (!d->dquantfrm)
            return;
        d->dqprofile = (int)bits_u(b, 2);
        if (d->dqprofile == DQ_SINGLE_EDGE || d->dqprofile == DQ_DOUBLE_EDGES) {
            d->dqedge = (int)bits_u(b, 2);
        } else if (d->dqprofile == DQ_ALL_MBS) {
            d->dqbilevel = bits_u1(b);
            if (!d->dqbilevel) {
                d->half = false; // no half step in a frame with a quantiser for every macroblock
                return;
            }
        }
    }
    int diff = (int)bits_u(b, 3);
    d->altpq = diff == 7 ? (int)bits_u(b, 5) : d->pq + diff + 1;
}

static void read_i_fields(Vc1Decoder *d, Bits *b)
{
    int ac = read_tri(b), ac2 = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac2, ac);
    d->dquantfrm = false;
    if (d->seq.advanced && d->seq.dquant)
        read_vopdquant(d, b);
}

static bool start_row(Vc1Decoder *d, Bits *b, int mby);

static bool decode_i(Vc1Decoder *d, Bits *b)
{
    read_i_fields(d, b);
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++)
            if (!intra_mb(d, b, mbx, mby))
                return false;
    }
    return !b->overrun;
}

// A bit plane of a flag per macroblock. *raw: its flags come with the macroblocks instead.
static bool read_plane(const Vc1Decoder *d, Bits *b, uint8_t *plane, bool *raw)
{
    int w = d->mbw, h = d->mbh;
    bool invert = bits_u1(b);
    int imode; // 0 raw, 1 norm-2, 2 norm-6, 3 rows, 4 columns, 5 diff-2, 6 diff-6
    if (bits_u1(b))
        imode = bits_u1(b) ? 2 : 1;
    else if (bits_u1(b))
        imode = bits_u1(b) ? 4 : 3;
    else if (bits_u1(b))
        imode = 5;
    else
        imode = bits_u1(b) ? 6 : 0;
    *raw = imode == 0;
    if (imode == 0)
        return true;
    memset(plane, 0, (size_t)w * h);
    if (imode == 1 || imode == 5) {
        int k = 0, total = w * h;
        if (total & 1)
            plane[k++] = (uint8_t)bits_u1(b);
        for (; k < total; k += 2) {
            int a = 0, c = 0;
            if (bits_u1(b)) {
                if (bits_u1(b)) {
                    a = c = 1;
                } else if (bits_u1(b)) {
                    c = 1;
                } else {
                    a = 1;
                }
            }
            plane[k] = (uint8_t)a;
            plane[k + 1] = (uint8_t)c;
        }
    } else if (imode == 2 || imode == 6) {
        int left, top = 0;
        if (h % 3 == 0 && w % 3 != 0) { // tiles 2 wide, 3 high; a column left over
            left = w & 1;
            for (int y = 0; y < h; y += 3)
                for (int x = left; x < w; x += 2) {
                    int v = vlc(b, T_NORM6);
                    if (v < 0)
                        return false;
                    for (int k = 0; k < 6; k++)
                        plane[(y + k / 2) * w + x + (k & 1)] = (uint8_t)((v >> k) & 1);
                }
        } else { // tiles 3 wide, 2 high; columns and a row left over
            left = w % 3;
            top = h & 1;
            for (int y = top; y < h; y += 2)
                for (int x = left; x < w; x += 3) {
                    int v = vlc(b, T_NORM6);
                    if (v < 0)
                        return false;
                    for (int k = 0; k < 6; k++)
                        plane[(y + k / 3) * w + x + k % 3] = (uint8_t)((v >> k) & 1);
                }
        }
        for (int x = 0; x < left; x++)
            if (bits_u1(b))
                for (int y = 0; y < h; y++)
                    plane[y * w + x] = (uint8_t)bits_u1(b);
        if (top && bits_u1(b))
            for (int x = left; x < w; x++)
                plane[x] = (uint8_t)bits_u1(b);
    } else if (imode == 3) {
        for (int y = 0; y < h; y++)
            if (bits_u1(b))
                for (int x = 0; x < w; x++)
                    plane[y * w + x] = (uint8_t)bits_u1(b);
    } else {
        for (int x = 0; x < w; x++)
            if (bits_u1(b))
                for (int y = 0; y < h; y++)
                    plane[y * w + x] = (uint8_t)bits_u1(b);
    }
    if (imode >= 5) { // each flag against the ones before it
        plane[0] ^= (uint8_t)invert;
        for (int x = 1; x < w; x++)
            plane[x] ^= plane[x - 1];
        for (int y = 1; y < h; y++) {
            uint8_t *p = plane + (size_t)y * w;
            p[0] ^= p[-w];
            for (int x = 1; x < w; x++)
                p[x] ^= p[x - 1] != p[x - w] ? (uint8_t)invert : p[x - 1];
        }
    } else if (invert) {
        for (int k = 0; k < w * h; k++)
            plane[k] ^= 1;
    }
    return !b->overrun;
}

static int read_mode(Vc1Decoder *d, Bits *b, bool *intensity)
{
    static const uint8_t low[4] = { MODE_1MV, MODE_MIXED, MODE_1MV_HPEL, MODE_HPEL_BILIN };
    static const uint8_t high[4] = { MODE_HPEL_BILIN, MODE_1MV, MODE_1MV_HPEL, MODE_MIXED };
    const uint8_t *t = d->pq <= 12 ? low : high;
    *intensity = false;
    if (bits_u1(b))
        return t[0];
    if (bits_u1(b))
        return t[1];
    if (bits_u1(b))
        return t[2];
    if (bits_u1(b)) {
        *intensity = true;
        if (bits_u1(b))
            return t[0];
        if (bits_u1(b))
            return t[1];
        return bits_u1(b) ? t[2] : t[3];
    }
    return t[3];
}

// A P frame of the other kind of range than its reference converts the reference, for good: B frames after it find it so
// (and take what they find, whatever their own kind).
static void convert_range(Vc1Decoder *d, Frame *r)
{
    if (r->reduced == d->reduced)
        return;
    size_t ysize = (size_t)d->mbw * 16 * d->mbh * 16, csize = (size_t)d->mbw * 8 * d->mbh * 8;
    size_t sizes[3] = { ysize, csize, csize };
    if (r == d->held) { // (still to be shown as it was: Windows shows such a frame after converting it, a visible flaw)
        for (int c = 0; c < 3; c++)
            for (size_t k = 0; k < sizes[c]; k++)
                d->show.plane[c][k] = r->reduced ? clip8((r->plane[c][k] - 128) * 2 + 128) : r->plane[c][k];
        r->shown_ready = true;
    }
    for (int c = 0; c < 3; c++)
        for (size_t k = 0; k < sizes[c]; k++) {
            int v = r->plane[c][k] - 128;
            r->plane[c][k] = d->reduced ? (uint8_t)((v >> 1) + 128) : clip8(v * 2 + 128);
        }
    r->reduced = d->reduced;
}

// Intensity compensation's two tables (luma, chroma), made from a scale and a shift.
static void ic_tables(int lumscale, int lumshift, uint8_t ty[256], uint8_t tc[256])
{
    int scale, shift;
    if (!lumscale) {
        scale = -64;
        shift = (255 - lumshift * 2) * 64;
        if (lumshift > 31)
            shift += 128 * 64;
    } else {
        scale = lumscale + 32;
        shift = (lumshift > 31 ? lumshift - 64 : lumshift) * 64;
    }
    for (int i = 0; i < 256; i++) {
        ty[i] = clip8((scale * i + shift + 32) >> 6);
        tc[i] = clip8((scale * (i - 128) + 128 * 64 + 32) >> 6);
    }
}

// A reference field (frame f's of parity par) through the tables, for good: every field after reading it finds it so
// (fp_ic2.py, fp_ic3.py: this pair's second field, the B fields after it, the next anchor's fields), the frame shown as
// it was decoded.
static void intensity_field(const Vc1Decoder *d, Frame *f, int par, int lumscale, int lumshift)
{
    if (!f || !f->icmem)
        return;
    uint8_t ty[256], tc[256];
    ic_tables(lumscale, lumshift, ty, tc);
    int rows = d->alloc_rows * 16;
    for (int c = 0; c < 3; c++) {
        int s = f->stride[c ? 1 : 0], w = c ? d->mbw * 8 : d->mbw * 16, h = c ? rows / 2 : rows;
        const uint8_t *t = c ? tc : ty;
        for (int y = par; y < h; y += 2) {
            uint8_t *o = f->icplane[c] + (size_t)y * s;
            const uint8_t *src = (f->icpar >> par) & 1 ? o : f->plane[c] + (size_t)y * s;
            for (int x = 0; x < w; x++)
                o[x] = t[src[x]];
        }
    }
    f->icpar |= (uint8_t)(1 << par);
}

// The reference as this frame sees it: its samples through two tables made from a scale and a shift.
static void intensity_ref(Vc1Decoder *d, int lumscale, int lumshift)
{
    uint8_t ty[256], tc[256];
    ic_tables(lumscale, lumshift, ty, tc);
    const Frame *r = d->ref;
    Frame *o = &d->ic;
    size_t ysize = (size_t)d->mbw * 16 * d->mbh * 16, csize = (size_t)d->mbw * 8 * d->mbh * 8;
    for (size_t k = 0; k < ysize; k++)
        o->plane[0][k] = ty[r->plane[0][k]];
    for (size_t k = 0; k < csize; k++) {
        o->plane[1][k] = tc[r->plane[1][k]];
        o->plane[2][k] = tc[r->plane[2][k]];
    }
    d->ref = o;
}

static bool read_p_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    bool intensity;
    d->mode = read_mode(d, b, &intensity);
    d->ic_valid = intensity;
    if (intensity) {
        int lumscale = (int)bits_u(b, 6), lumshift = (int)bits_u(b, 6);
        intensity_ref(d, lumscale, lumshift);
    }
    if (d->mode == MODE_MIXED && !read_plane(d, b, d->plane_type, &d->type_raw))
        return false;
    if (!read_plane(d, b, d->plane_skip, &d->skip_raw))
        return false;
    d->mvtab = (int)bits_u(b, 2);
    d->cbptab = (int)bits_u(b, 2);
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

static bool decode_p(Vc1Decoder *d, Bits *b)
{
    if (!read_p_fields(d, b))
        return false;
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            int k = mby * d->mbw + mbx;
            bool four = false;
            if (d->mode == MODE_MIXED)
                four = d->type_raw ? bits_u1(b) : d->plane_type[k];
            bool skip = d->skip_raw ? bits_u1(b) : d->plane_skip[k];
            if (!(four ? p_mb_4mv(d, b, mbx, mby, skip) : p_mb_1mv(d, b, mbx, mby, skip)))
                return false;
            PROBE_MB(d, mbx, mby, skip, four);
        }
    }
    return !b->overrun;
}

static bool read_b_fields(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->mode = bits_u1(b) ? MODE_1MV : MODE_HPEL_BILIN;
    if (!read_plane(d, b, d->plane_type, &d->type_raw) || !read_plane(d, b, d->plane_skip, &d->skip_raw))
        return false;
    d->mvtab = (int)bits_u(b, 2);
    d->cbptab = (int)bits_u(b, 2);
    d->dquantfrm = false;
    if (s->dquant)
        read_vopdquant(d, b);
    d->tt_frame = true;
    d->tt_type = 0;
    if (s->vstransform) {
        d->tt_frame = bits_u1(b);
        if (d->tt_frame)
            d->tt_type = (int)bits_u(b, 2);
    }
    int ac = read_tri(b);
    d->dc_table = (int)bits_u1(b);
    set_ac_sets(d, ac, ac);
    d->tt_class = d->pq < 5 ? 0 : d->pq < 13 ? 1 : 2;
    return true;
}

static bool decode_b(Vc1Decoder *d, Bits *b)
{
    if (!read_b_fields(d, b))
        return false;
    for (int mby = 0; mby < d->mbh; mby++) {
        if (!start_row(d, b, mby))
            return false;
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            if (!b_mb(d, b, mbx, mby))
                return false;
#ifdef VC1_PROBES
            if (vc1_probe_at == vc1_probe_frame) {
                int k = mby * d->mbw + mbx;
                PROBE_MB(d, mbx, mby, d->skip_raw ? 0 : d->plane_skip[k], false);
                int16_t *o = vc1_probe_data + (size_t)k * 32;
                o[20] = d->mvf[k][0];
                o[21] = d->mvf[k][1];
                o[22] = d->mvb[k][0];
                o[23] = d->mvb[k][1];
                o[24] = d->col[k][0];
                o[25] = d->col[k][1];
                o[30] = (int16_t)vc1_probe_way;
                o[31] = d->type_raw ? 0 : d->plane_type[k];
            }
#endif
        }
    }
    return !b->overrun;
}

// The fraction of the way from the earlier anchor to the later one a B frame is at, of 256.
static int read_bfraction(Bits *b)
{
    static const uint8_t short_values[7] = { 128, 85, 170, 64, 192, 51, 102 };
    static const uint8_t long_values[14] = { 153, 204, 43, 215, 37, 73, 110, 146, 183, 219, 32, 96, 160, 224 };
    int v = (int)bits_u(b, 3);
    if (v < 7)
        return short_values[v];
    v = (int)bits_u(b, 4);
    return v < 14 ? long_values[v] : v == 15 ? -2 : -1;
}

static Frame *free_frame(Vc1Decoder *d)
{
    for (int i = 0; i < 3; i++) {
        Frame *f = &d->frames[i];
        if (f != d->last && f != d->prev) {
            f->icpar = 0;
            return f;
        }
    }
    d->frames[0].icpar = 0;
    return &d->frames[0];
}

static void read_pquant(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->pqindex = (int)bits_u(b, 5);
    d->half = d->pqindex <= 8 ? bits_u1(b) : 0;
    d->pq = implicit_pq[d->pqindex];
    d->uniform = d->pqindex <= 8;
    if (s->quantizer == 1) {
        d->uniform = bits_u1(b);
        d->pq = d->pqindex;
    } else if (s->quantizer) {
        d->uniform = s->quantizer == 3;
        d->pq = d->pqindex;
    }
    if (!d->pq) // (only in damaged data)
        d->pq = 1;
}

static void read_mvrange(Vc1Decoder *d, Bits *b)
{
    int mvrange = 0;
    if (d->seq.extended_mv) { // a unary code
        while (mvrange < 3 && bits_u1(b))
            mvrange++;
    }
    d->kx = mvrange + 9 + (mvrange >> 1);
    d->ky = mvrange + 8;
    d->range_x = 1 << (d->kx - 1);
    d->range_y = 1 << (d->ky - 1);
}

// Timestamps go with frames in order of time, not with the frame they came with: Windows' encoder stamps frames in the
// order it puts them out, B frames after the later anchor but with the higher times, while other muxers give each frame
// its own time. Handing out the smallest one waiting comes to the right thing either way.
static void pts_push(Vc1Decoder *d, int64_t pts)
{
    if (pts == VC1_NO_PTS)
        return;
    if (d->pts_count == (int)RT_COUNTOF(d->pts_queue)) {
        memmove(d->pts_queue, d->pts_queue + 1, sizeof(d->pts_queue) - sizeof(d->pts_queue[0]));
        d->pts_count--;
    }
    int k = d->pts_count++;
    for (; k > 0 && d->pts_queue[k - 1] > pts; k--)
        d->pts_queue[k] = d->pts_queue[k - 1];
    d->pts_queue[k] = pts;
}

static int64_t pts_pop(Vc1Decoder *d)
{
    if (!d->pts_count)
        return VC1_NO_PTS;
    int64_t pts = d->pts_queue[0];
    d->pts_count--;
    memmove(d->pts_queue, d->pts_queue + 1, (size_t)d->pts_count * sizeof(d->pts_queue[0]));
    return pts;
}

// An anchor frame is done: the one before it goes out unless there are no B frames to wait for.
static void anchor_done(Vc1Decoder *d, Frame *f)
{
    d->prev = d->last;
    d->last = f;
    if (d->seq.max_b) {
        d->out = d->held;
        d->held = f;
    } else {
        d->out = f;
    }
}

static bool decode_body(Vc1Decoder *d, Bits *b, int type);
static int read_picture_rest(Vc1Decoder *d, Bits *b, int type);

// The macroblocks, then what follows on from them, of the frame whose header has been read up to here.
static bool decode_picture(Vc1Decoder *d, Bits *b, int type)
{
    Frame *f = free_frame(d);
    d->cur = f;
    bool ok = decode_body(d, b, type);
    f->interlaced = (uint8_t)(d->fcm ? (d->tff ? 1 : 2) : 0);
    // An interlaced frame of an odd number of chroma lines: Windows keeps an even number in its references, the two
    // fields' alike, and so shows and predicts from the last one's place what its field repeats there, the line two
    // above (a B picture, not kept, shows its own last line)
    int ch = (d->height + 1) / 2;
    if (d->fcm == 1 && (ch & 1) && ch >= 3 && type < 2)
        for (int c = 1; c < 3; c++)
            memcpy(f->plane[c] + (size_t)(ch - 1) * f->stride[1], f->plane[c] + (size_t)(ch - 3) * f->stride[1], (size_t)d->mbw * 8);
    if (type >= 2) {
        d->out = f;
        return ok;
    }
    anchor_done(d, f);
    return ok;
}

// What an anchor field's macroblocks give the direct macroblocks of the B fields of its parity after it, in each
// macroblock's first block (fb_direct4.py): of four vectors, the reference more blocks read (the same parity's on a tie)
// and of its blocks' vectors the middle two of four averaged, the median of three or the two averaged, as P fields'
// chroma; intra or an I field none.
static void store_fcol(Vc1Decoder *d, int type)
{
    int bw = 2 * d->mbw;
    for (int mby = 0; mby < d->mbh; mby++)
        for (int mbx = 0; mbx < d->mbw; mbx++) {
            size_t kb = (size_t)2 * mby * bw + 2 * mbx, ks[4] = { kb, kb + 1, kb + bw, kb + bw + 1 };
            const BlockInfo *i = d->yb + kb;
            int16_t *c = d->fcol[d->parity][kb];
            if (type == 0 || i->intra) {
                d->fcolk[d->parity][kb] = 0;
                c[0] = c[1] = 0;
                continue;
            }
            int same = 0;
            for (int n = 0; n < 4; n++)
                same += d->yb[ks[n]].rsame;
            int r = same >= 4 - same, v[4][2] = { { 0, 0 } }, m = 0;
            for (int n = 0; n < 4; n++)
                if (d->yb[ks[n]].rsame == r) {
                    v[m][0] = d->yb[ks[n]].mv[0];
                    v[m][1] = d->yb[ks[n]].mv[1];
                    m++;
                }
            for (int k = 0; k < 2; k++)
                c[k] = (int16_t)(m == 4 ? median4(v[0][k], v[1][k], v[2][k], v[3][k]) : m == 3 ? median3(v[0][k], v[1][k], v[2][k]) : (v[0][k] + v[1][k]) / 2);
            d->fcolk[d->parity][kb] = (uint8_t)(r + 1);
        }
}

// A field pair (tools/wmvprobe/flab.py and the f*.py probes): each field a picture of its own, of every other line of
// the frame (the first field the top one if TFF), its header from the quantiser on; the second one's data behind
// 00 00 01 0C.
static bool decode_field_pair(Vc1Decoder *d, Bits *b)
{
    static const int8_t kinds[8][2] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 2, 2 }, { 2, 3 }, { 3, 2 }, { 3, 3 } };
    bool anchor = d->fptype < 4;
    Frame *f = free_frame(d);
    d->cur_frame = f;
    int H = d->full_h, MBH = d->full_mbh;
    bool ok = true;
    for (int k = 0; k < 2 && ok; k++) {
        Bits b2;
        Bits *fb = b;
        if (k == 1) {
            if (!d->field2) {
                ok = false;
                break;
            }
            bits_init(&b2, d->field2, d->field2_size);
            fb = &b2;
        }
        int type = kinds[d->fptype][k];
        d->field = k;
        d->parity = k ^ !d->tff;
        Frame view = *f;
        for (int c = 0; c < 3; c++)
            view.plane[c] += (size_t)d->parity * f->stride[c ? 1 : 0];
        view.stride[0] *= 2;
        view.stride[1] *= 2;
        d->height = (H + 1 - d->parity) / 2;
        d->mbh = (d->height + 15) / 16;
        d->cur = &view;
        // the references: the field of the other parity just before (this frame's first, or the anchor's second) and the
        // anchor's of the same parity
        // (B fields: forward the earlier anchor's (this frame's first field for the other parity of the second), backward
        // the later anchor's)
        const Frame *fwd = type == 2 ? d->prev : d->last;
        d->fref[0] = k ? f : fwd;
        d->fref_par[0] = !d->parity;
        d->fref[1] = fwd;
        d->fref_par[1] = d->parity;
        d->bref[0] = d->bref[1] = d->last;
        d->bref_par[0] = !d->parity;
        d->bref_par[1] = d->parity;
        if (type == 1 && !d->last && k == 0)
            ok = false;
        else
            ok = read_picture_rest(d, fb, type) >= 0 && decode_body(d, fb, type);
        if (type < 2) // an anchor's field: its vectors, for the direct macroblocks of B fields after it
            store_fcol(d, type);
    }
    d->height = H;
    d->mbh = MBH;
    d->field = 0;
    d->cur = f;
    f->type = anchor ? (d->fptype ? 1 : 0) : 2;
    f->damaged = !ok;
    f->interlaced = (uint8_t)(d->tff ? 1 : 2);
    f->reduced = false;
    f->shown_ready = false;
    f->map_y = (int8_t)d->seq.map_y;
    f->map_uv = (int8_t)d->seq.map_uv;
    if (!anchor) {
        d->out = f;
        return ok;
    }
    anchor_done(d, f);
    return ok;
}

// The macroblocks of a picture (a frame, or a field) and what follows on from them, into d->cur.
static bool decode_body(Vc1Decoder *d, Bits *b, int type)
{
    const Seq *s = &d->seq;
    d->esc_level_len = 0;
    d->slice_top = 0;
    d->mb_alt = false;
    Frame *f = d->cur;
    f->type = type;
    f->reduced = d->reduced;
    f->shown_ready = false;
    f->map_y = (int8_t)s->map_y;
    f->map_uv = (int8_t)s->map_uv;
    d->ref = d->last;
    if (type == 1 && d->last) // (a field pair's second field may read only its first)
        convert_range(d, d->last);
    d->in_i = type == 0 || type == 3;
    d->overlap_on = s->overlap && d->pq >= 9 && type != 2;
    if (s->advanced && d->in_i && s->overlap && d->condover)
        d->overlap_on = true;
    bool ok;
    if (type == 0) {
        d->ic_valid = false;
        memset(d->col, 0, (size_t)d->mbw * d->mbh * sizeof(d->col[0]));
        ok = decode_i(d, b);
    } else if (type == 3) {
        ok = decode_i(d, b);
    } else if (d->fcm == 2 && type == 1) {
        ok = decode_fp(d, b);
    } else if (d->fcm == 2) {
        ok = decode_fb(d, b);
    } else if (type == 1) {
        ok = d->fcm == 1 ? decode_ip(d, b) : decode_p(d, b);
    } else {
        ok = d->fcm == 1 ? decode_ib(d, b) : decode_b(d, b);
    }
    if (d->fcm == 1 && type < 2) { // what B pictures' direct macroblocks take from this anchor
        size_t nb = (size_t)d->mbw * d->mbh * 4;
        for (size_t kb = 0; kb < nb; kb++) {
            d->icol[kb][0] = type ? d->ivec[0][kb][0] : 0;
            d->icol[kb][1] = type ? d->ivec[0][kb][1] : 0;
            d->icolk[kb] = (uint8_t)(!type || d->yb[kb].intra ? 2 : d->ivecf[kb]);
        }
    }
    f->damaged = !ok;
#ifdef VC1_PROBES
    vc1_probe_at++;
#endif
    if (d->overlap_on) {
        const uint8_t *over = s->advanced && d->in_i && d->condover == 3 ? d->plane_over : NULL;
        bool il = d->fcm == 1;
        smooth_plane(d->smooth[0], f->plane[0], f->stride[0], d->yb, 2 * d->mbw, 2 * d->mbh, over, 2, d->slices, d->slice_count, il);
        smooth_plane(d->smooth[1], f->plane[1], f->stride[1], d->cb[0], d->mbw, d->mbh, over, 1, d->slices, d->slice_count, il);
        smooth_plane(d->smooth[2], f->plane[2], f->stride[1], d->cb[1], d->mbw, d->mbh, over, 1, d->slices, d->slice_count, il);
    }
    bool lf = s->loopfilter;
#ifdef VC1_PROBES
    lf = lf && !(vc1_probe_lf_pq == 99 && vc1_probe_at - 1 == vc1_probe_frame);
#endif
    if (lf && d->fcm == 1) {
        bool p = type == 1 || type == 2;
        filter_plane_interlaced(f->plane[0], f->stride[0], d->mbw, d->mbh, 16, d->pq, d->plane_fieldtx, p ? d->yb : NULL);
        filter_plane_interlaced(f->plane[1], f->stride[1], d->mbw, d->mbh, 8, d->pq, d->plane_fieldtx, p ? d->cb[0] : NULL);
        filter_plane_interlaced(f->plane[2], f->stride[1], d->mbw, d->mbh, 8, d->pq, d->plane_fieldtx, p ? d->cb[1] : NULL);
    } else if (lf) {
        // (Windows, in Main profile: if a P frame's first block is intra, edges into macroblocks of one vector are filtered
        // as if vectors differed)
        bool quirk = type == 1 && d->yb[0].intra && !s->advanced;
        // (B fields: every block edge, and inside split transforms as P pictures: ffuzz.py blooptt. A field's edges reaching
        // past its last line are filtered: leaving them was tried, worse)
        lf_inner = d->fcm == 2 && type == 2;
        filter_plane(f->plane[0], f->stride[0], d->yb, 2 * d->mbw, 2 * d->mbh, d->pq, true, type >= 2, quirk, s->advanced, d->slices, d->slice_count);
        filter_plane(f->plane[1], f->stride[1], d->cb[0], d->mbw, d->mbh, d->pq, false, type >= 2, quirk, s->advanced, d->slices, d->slice_count);
        filter_plane(f->plane[2], f->stride[1], d->cb[1], d->mbw, d->mbh, d->pq, false, type >= 2, quirk, s->advanced, d->slices, d->slice_count);
        lf_inner = false;
    }
    return ok;
}

// A frame that repeats the one before it: another anchor with the same picture.
static bool repeat_frame(Vc1Decoder *d)
{
    if (!d->last)
        return false;
    Frame *f = free_frame(d);
    size_t ysize = (size_t)d->mbw * 16 * d->mbh * 16, csize = (size_t)d->mbw * 8 * d->mbh * 8;
    memcpy(f->plane[0], d->last->plane[0], ysize);
    memcpy(f->plane[1], d->last->plane[1], csize);
    memcpy(f->plane[2], d->last->plane[2], csize);
    f->type = 1;
    f->damaged = false;
    f->reduced = d->last->reduced;
    f->interlaced = d->last->interlaced;
    anchor_done(d, f);
    return true;
}

// A frame of Simple or Main profile.
static bool decode_main(Vc1Decoder *d, const uint8_t *data, size_t size)
{
    if (size <= 1) // nothing changes: the frame before again
        return repeat_frame(d);
    Bits b;
    bits_init(&b, data, size);
    const Seq *s = &d->seq;
    if (s->finterp)
        bits_u1(&b);
    bits_skip(&b, 2); // frame count
    d->reduced = s->rangered && bits_u1(&b);
    int type; // 0 I, 1 P, 2 B, 3 BI
    if (bits_u1(&b))
        type = 1;
    else if (!s->max_b || bits_u1(&b))
        type = 0;
    else
        type = 2;
    if (type == 1 && !d->last)
        return false;
    if (type == 2) {
        if (!d->last || !d->prev) {
            pts_pop(d); // its time goes with it
            return false;
        }
        d->bfraction = read_bfraction(&b);
        if (d->bfraction == -2)
            type = 3;
        else if (d->bfraction < 0)
            return false;
    }
    if (type == 0 || type == 3)
        bits_skip(&b, 7); // buffer fullness
    read_pquant(d, &b);
    read_mvrange(d, &b);
    if (s->multires && type < 2)
        bits_skip(&b, 2);
    if (type == 0 || type == 3)
        d->rnd = 1;
    else if (type == 1)
        d->rnd ^= 1;
    d->condover = 0;
    d->seq.map_y = d->seq.map_uv = -1;
    return decode_picture(d, &b, type);
}

// The picture header of Advanced profile, up to what's particular to its type: the type (0 I, 1 P, 2 B, 3 BI, -1 repeats
// the frame before, -2 no use).
static int read_adv_header(Vc1Decoder *d, Bits *b)
{
    const Seq *s = &d->seq;
    d->fcm = 0;
    d->tff = true;
    if (s->interlace) {
        // the frame's coding mode (FCM): 0 progressive; 10 an interlaced frame, 11 a field pair (behind 00 00 01 0C
        // the second field): tools/wmvprobe/interlace_survey.md
        if (bits_u1(b))
            d->fcm = 1 + (int)bits_u1(b);
    }
    int type;
    if (d->fcm == 2) { // the two fields' types (flab.py)
        d->fptype = (int)bits_u(b, 3);
        type = 4;
    } else {
        int n = 0;
        while (n < 4 && bits_u1(b))
            n++;
        static const int8_t kinds[5] = { 1, 2, 0, 3, -1 }; // P, B, I, BI, skipped
        type = kinds[n];
    }
    if (s->tfcntr)
        bits_skip(b, 8);
    if (s->broadcast) { // the frame's repeats, or top field first and repeat first field
        if (s->interlace)
            d->tff = bits_u1(b);
        bits_skip(b, s->interlace ? 1 : 2);
    }
    if (s->panscan) {
        if (bits_u1(b)) // a window for showing part of the frame: 4 x 14 bits
            bits_skip(b, 56);
    }
    if (type < 0)
        return type;
    d->rnd = (int)bits_u1(b);
    if (s->interlace)
        bits_u1(b); // UVSAMP: no effect seen
    if (s->finterp && !d->fcm)
        bits_u1(b);
    if (type == 4) { // a field pair: the distance to the reference (anchors), the B fields' place (B pairs)
        if (s->refdist && d->fptype < 4) {
            int r = (int)bits_u(b, 2);
            if (r == 3)
                while (r < 16 && bits_u1(b))
                    r++;
            d->refdist = r;
        }
        if (d->fptype >= 4) {
            if (!d->last || !d->prev) {
                pts_pop(d);
                return -2;
            }
            d->bfraction = read_bfraction(b); // (BI/BI pairs have it too: ffuzz.py bibi)
            if (d->bfraction == -1)
                return -2;
        }
        return type;
    }
    if (type == 1 && !d->last)
        return -2;
    if (type == 2 && (!d->last || !d->prev)) {
        pts_pop(d); // its time goes with it
        return -2;
    }
    if (type == 2 && !d->fcm) {
        d->bfraction = read_bfraction(b);
        if (d->bfraction == -2)
            type = 3;
        else if (d->bfraction < 0)
            return -2;
    }
    return read_picture_rest(d, b, type);
}

// The picture header from the quantiser on (of a field, its own header).
static int read_picture_rest(Vc1Decoder *d, Bits *b, int type)
{
    const Seq *s = &d->seq;
    read_pquant(d, b);
    if (s->postproc)
        bits_skip(b, 2);
    if (type == 2 && d->fcm == 1) { // (in interlaced frames after the quantiser: interlace_survey.md)
        d->bfraction = read_bfraction(b);
        if (d->bfraction == -2)
            type = 3;
        else if (d->bfraction < 0)
            return -2;
    }
    d->condover = 0;
    if (type == 0 || type == 3) {
        if (d->fcm == 1 && !read_plane(d, b, d->plane_fieldtx, &d->fieldtx_raw))
            return -2;
        if (!read_plane(d, b, d->plane_acpred, &d->acpred_raw))
            return -2;
        if (s->overlap && d->pq <= 8) {
            int c = read_tri(b); // none, all, by the flags
            d->condover = c == 2 ? 3 : c;
            if (c == 2 && !read_plane(d, b, d->plane_over, &d->over_raw))
                return -2;
        }
    } else if (d->fcm != 2) { // (a field's own header has it later)
        read_mvrange(d, b);
    }
    return type;
}

// A new slice starts at this row, if one does: reading goes on in its data, its header if it has one first.
static bool start_row(Vc1Decoder *d, Bits *b, int mby)
{
    if (d->slice_next >= d->slice_count || d->slices[d->slice_next].row != mby)
        return true;
    const Slice *sl = &d->slices[d->slice_next++];
    bits_init(b, sl->data, sl->size);
    bits_skip(b, 9);
    if (bits_u1(b)) { // the picture's header again
        d->ref = d->last;
        int type = read_adv_header(d, b);
        if (type < 0)
            return false;
        if (type == 0 || type == 3)
            read_i_fields(d, b);
        else if (!(type == 1 ? read_p_fields(d, b) : read_b_fields(d, b)))
            return false;
    }
    d->slice_top = mby;
    d->esc_level_len = 0; // the escape's lengths are said again
    return true;
}

// A frame of Advanced profile.
static bool decode_adv_frame(Vc1Decoder *d, Bits *b)
{
    int type = read_adv_header(d, b);
    if (type == -1)
        return repeat_frame(d);
    if (type < 0)
        return false;
    if (type == 4)
        return decode_field_pair(d, b);
    return decode_picture(d, b, type);
}

static void parse_adv_seq(Vc1Decoder *d, const uint8_t *data, size_t size)
{
    Bits b;
    bits_init(&b, data, size);
    Seq *s = &d->seq;
    bits_skip(&b, 2 + 3 + 2); // profile, level, chroma format
    s->frmrtq = (int)bits_u(&b, 3);
    s->bitrtq = (int)bits_u(&b, 5);
    s->postproc = bits_u1(&b);
    s->max_w = ((int)bits_u(&b, 12) + 1) * 2;
    s->max_h = ((int)bits_u(&b, 12) + 1) * 2;
    s->broadcast = bits_u1(&b);
    s->interlace = bits_u1(&b);
    s->info.interlace = s->interlace;
    s->tfcntr = bits_u1(&b);
    s->finterp = bits_u1(&b);
    bits_u1(&b);
    s->psf = bits_u1(&b);
    if (bits_u1(&b)) { // what to show of it
        bits_skip(&b, 28);
        if (bits_u1(&b)) { // the shape of a pixel: an index, or the two numbers
            static const uint8_t par[14][2] = { { 1, 1 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 },
                                                { 20, 11 }, { 32, 11 }, { 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 } };
            int k = (int)bits_u(&b, 4);
            if (k == 15) {
                s->info.par_num = (int)bits_u(&b, 8) + 1;
                s->info.par_den = (int)bits_u(&b, 8) + 1;
            } else if (k > 0 && k < 14) {
                s->info.par_num = par[k][0];
                s->info.par_den = par[k][1];
            }
        }
        if (bits_u1(&b)) { // the frame rate: in 32nds, or as a choice of numerator and denominator
            if (bits_u1(&b)) {
                s->info.fps_num = (int)bits_u(&b, 16) + 1;
                s->info.fps_den = 32;
            } else {
                static const int nr[8] = { 0, 24000, 25000, 30000, 50000, 60000, 48000, 72000 };
                int n = (int)bits_u(&b, 8), e = (int)bits_u(&b, 4);
                if (n >= 1 && n <= 7 && e >= 1 && e <= 2) {
                    s->info.fps_num = nr[n];
                    s->info.fps_den = e == 1 ? 1000 : 1001;
                }
            }
        }
        if (bits_u1(&b)) { // primaries, transfer, matrix
            bits_skip(&b, 16);
            s->info.bt709 = bits_u(&b, 8) == 1;
        }
    }
    s->hrd_buckets = 0;
    if (bits_u1(&b)) { // leaky buckets: their number, then 16 + 16 bits each after two scales
        s->hrd_buckets = (int)bits_u(&b, 5);
        bits_skip(&b, 8);
        bits_skip(&b, (size_t)s->hrd_buckets * 32);
    }
    s->have_seq = !b.overrun;
    s->max_b = s->no_b ? 0 : 7;
}

static void parse_entry(Vc1Decoder *d, const uint8_t *data, size_t size)
{
    Bits b;
    bits_init(&b, data, size);
    Seq *s = &d->seq;
    bits_skip(&b, 2); // broken link, closed entry
    s->panscan = bits_u1(&b);
    s->refdist = bits_u1(&b);
    s->loopfilter = bits_u1(&b);
    s->fastuvmc = bits_u1(&b);
    s->extended_mv = bits_u1(&b);
    s->dquant = (int)bits_u(&b, 2);
    s->vstransform = bits_u1(&b);
    s->overlap = bits_u1(&b);
    s->quantizer = (int)bits_u(&b, 2);
    bits_skip(&b, (size_t)s->hrd_buckets * 8);
    s->coded_w = s->max_w;
    s->coded_h = s->max_h;
    if (bits_u1(&b)) { // the coded size, within the sequence's largest
        s->coded_w = ((int)bits_u(&b, 12) + 1) * 2;
        s->coded_h = ((int)bits_u(&b, 12) + 1) * 2;
    }
    s->extended_dmv = s->extended_mv ? bits_u1(&b) : false;
    s->map_y = bits_u1(&b) ? (int)bits_u(&b, 3) : -1;
    s->map_uv = bits_u1(&b) ? (int)bits_u(&b, 3) : -1;
    s->have_entry = !b.overrun;
}

// Bytes without the emulation prevention (00 00 03 is 00 00), added to the buffer for this access unit.
static const uint8_t *unescape(Vc1Decoder *d, const uint8_t *data, size_t size, size_t *out)
{
    uint8_t *to = d->rbsp + d->rbsp_used;
    *out = bits_unescape(data, size, to);
    d->rbsp_used += *out;
    return to;
}

static bool room_for_unit(Vc1Decoder *d, size_t size)
{
    d->rbsp_used = 0;
    if (size > d->rbsp_cap) {
        uint8_t *bigger = rt_realloc(d->rbsp, size);
        if (!bigger)
            return false;
        d->rbsp = bigger;
        d->rbsp_cap = size;
    }
    return true;
}

// The end of the unit of data at p: the next start code, or the end.
static size_t next_start(const uint8_t *p, size_t n, size_t from)
{
    for (size_t i = from; i + 3 <= n; i++)
        if (!p[i] && !p[i + 1] && p[i + 2] == 1)
            return i;
    return n;
}

// An access unit of Advanced profile: units behind start codes, or a frame's header and macroblocks directly.
static bool decode_advanced(Vc1Decoder *d, const uint8_t *data, size_t size)
{
    if (size == 0 || (size == 1 && data[0] >> 4 != 15)) { // too short to be anything but a repeated frame
        pts_pop(d);
        return false;
    }
    if (!room_for_unit(d, size))
        return false;
    d->slice_count = d->slice_next = 0;
    d->field2 = NULL;
    d->field2_size = 0;
    const uint8_t *frame = NULL;
    size_t frame_size = 0;
    size_t at = next_start(data, size, 0);
    if (at > 0 && !d->seq.interlace) { // no start code first: all a frame, whatever is in it
        frame = unescape(d, data, size, &frame_size);
        at = size;
    } else if (at > 0) { // (interlaced: up to the next, a field pair's second field)
        frame = unescape(d, data, at, &frame_size);
    }
    while (at + 4 <= size) {
        int kind = data[at + 3];
        size_t start = at + 4, end = next_start(data, size, start), n;
        at = end;
        const uint8_t *r = unescape(d, data + start, end - start, &n);
        if (kind == 0x0f) {
            parse_adv_seq(d, r, n);
        } else if (kind == 0x0e) {
            parse_entry(d, r, n);
        } else if (kind == 0x0d) {
            frame = r;
            frame_size = n;
        } else if (kind == 0x0c) {
            d->field2 = r;
            d->field2_size = n;
        } else if (kind == 0x0b && d->slice_count < d->mbh && n >= 2) {
            Slice *sl = &d->slices[d->slice_count++];
            sl->row = r[0] << 1 | r[1] >> 7;
            sl->data = r;
            sl->size = n;
        }
    }
    if (!frame) {
        pts_pop(d);
        return false;
    }
    Bits b;
    bits_init(&b, frame, frame_size);
    return decode_adv_frame(d, &b);
}

bool vc1_decode(Vc1Decoder *d, const uint8_t *data, size_t size, int64_t pts)
{
    d->out = NULL;
    pts_push(d, pts);
    bool ok = d->seq.advanced ? decode_advanced(d, data, size) : decode_main(d, data, size);
    if (!d->out && !d->held && !d->last) // nothing to show for it yet, nor anything to wait on
        pts_pop(d);
    return ok;
}

bool vc1_output(Vc1Decoder *d, Vc1Picture *out, bool flush)
{
    Frame *f = d->out;
    d->out = NULL;
    if (!f && flush) {
        f = d->held;
        d->held = NULL;
    }
    if (!f)
        return false;
    bool damaged = f->damaged;
    int type = f->type;
    out->interlaced = f->interlaced;
    if (f->shown_ready) {
        f->shown_ready = false;
        f = &d->show;
    } else if (f->reduced) {
        size_t ysize = (size_t)d->mbw * 16 * d->mbh * 16, csize = (size_t)d->mbw * 8 * d->mbh * 8;
        size_t sizes[3] = { ysize, csize, csize };
        for (int c = 0; c < 3; c++)
            for (size_t k = 0; k < sizes[c]; k++)
                d->show.plane[c][k] = clip8((f->plane[c][k] - 128) * 2 + 128);
        f = &d->show;
    } else if (f->map_y >= 0 || f->map_uv >= 0) {
        size_t ysize = (size_t)d->mbw * 16 * d->mbh * 16, csize = (size_t)d->mbw * 8 * d->mbh * 8;
        size_t sizes[3] = { ysize, csize, csize };
        for (int c = 0; c < 3; c++) {
            int m = c ? f->map_uv : f->map_y;
            if (m < 0) {
                memcpy(d->show.plane[c], f->plane[c], sizes[c]);
                continue;
            }
            for (size_t k = 0; k < sizes[c]; k++)
                d->show.plane[c][k] = clip8((((f->plane[c][k] - 128) * (m + 9) + 4) >> 3) + 128);
        }
        f = &d->show;
    }
    out->plane[0] = f->plane[0];
    out->plane[1] = f->plane[1];
    out->plane[2] = f->plane[2];
    out->stride[0] = f->stride[0];
    out->stride[1] = out->stride[2] = f->stride[1];
    out->width = d->width;
    out->height = d->height;
    out->type = type;
    out->pts = pts_pop(d);
    out->damaged = damaged;
    return true;
}

void vc1_reset(Vc1Decoder *d)
{
    d->out = d->held = d->last = d->prev = NULL;
    d->ic_valid = false;
    d->pts_count = 0;
}

static void parse_main_seq(Seq *s, const uint8_t *priv, size_t priv_size)
{
    Bits b;
    bits_init(&b, priv, priv_size);
    s->profile = (int)bits_u(&b, 4);
    s->frmrtq = (int)bits_u(&b, 3);
    s->bitrtq = (int)bits_u(&b, 5);
    s->loopfilter = bits_u1(&b);
    s->x8 = bits_u1(&b);
    s->multires = bits_u1(&b);
    s->fasttx = bits_u1(&b);
    s->fastuvmc = bits_u1(&b);
    s->extended_mv = bits_u1(&b);
    s->dquant = (int)bits_u(&b, 2);
    s->vstransform = bits_u1(&b);
    s->transtab = bits_u1(&b);
    s->overlap = bits_u1(&b);
    s->syncmarker = bits_u1(&b);
    s->rangered = bits_u1(&b);
    s->max_b = (int)bits_u(&b, 3);
    s->quantizer = (int)bits_u(&b, 2);
    s->finterp = bits_u1(&b);
    s->rtm = bits_u1(&b);
    s->map_y = s->map_uv = -1;
}

Vc1Decoder *vc1_create(uint32_t fourcc, int width, int height, const uint8_t *priv, size_t priv_size)
{
    if (priv_size < 4 || width <= 0 || height <= 0 || width > 8192 || height > 8192)
        return NULL;
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    Vc1Decoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    Seq *s = &d->seq;
    s->advanced = fourcc == VC1_FOURCC_WVC1;
    if (s->advanced) {
        // a byte perhaps, then the sequence header and entry point behind start codes
        if (!room_for_unit(d, priv_size)) {
            rt_free(d);
            return NULL;
        }
        s->map_y = s->map_uv = -1;
        size_t at = next_start(priv, priv_size, 0);
        // the byte before the start codes, from Windows' encoder: 0x25 or 0x05 with B frames, 0x27 or 0x07 without; with its
        // bit 1 set Windows shows frames as they're decoded (tools/wmvprobe/README.md)
        s->no_b = at > 0 && (priv[0] & 2);
        while (at + 4 <= priv_size) {
            int kind = priv[at + 3];
            size_t start = at + 4, end = next_start(priv, priv_size, start), n;
            at = end;
            const uint8_t *r = unescape(d, priv + start, end - start, &n);
            if (r && kind == 0x0f)
                parse_adv_seq(d, r, n);
            else if (r && kind == 0x0e)
                parse_entry(d, r, n);
        }
        if (!s->have_seq || !s->have_entry || s->coded_w > 8192 || s->coded_h > 8192) {
            rt_free(d->rbsp);
            rt_free(d);
            return NULL;
        }
    } else {
        parse_main_seq(s, priv, priv_size);
        if (s->multires || s->x8 || s->syncmarker || s->transtab || !s->fasttx) {
            // Frames coded smaller and scaled up, another intra coding, resynchronising, and a slower transform: not followed.
            rt_log("vc1: sequence header %02x%02x%02x%02x asks for what isn't decoded yet", priv[0], priv[1], priv[2], priv[3]);
            rt_free(d);
            return NULL;
        }
    }
    if (s->advanced) { // what the headers say counts, the container's size being only a matter of showing
        width = s->coded_w;
        height = s->coded_h;
    }
    s->info.width = width;
    s->info.height = height;
    d->width = width;
    d->height = height;
    d->mbw = (width + 15) / 16;
    d->mbh = (height + 15) / 16;
    d->full_h = height;
    d->full_mbh = d->mbh;
    d->cw = d->mbw * 8;
    d->ch = d->mbh * 8;
    // (in an interlaced sequence room for two fields of whole macroblock rows: each a picture of every other line)
    int rows = s->interlace ? 2 * (((height + 1) / 2 + 15) / 16) : d->mbh;
    if (rows < d->mbh)
        rows = d->mbh;
    d->alloc_rows = rows;
    d->yb = rt_alloc((size_t)d->mbw * d->mbh * 4 * sizeof(BlockInfo));
    d->cb[0] = rt_alloc((size_t)d->mbw * d->mbh * sizeof(BlockInfo));
    d->cb[1] = rt_alloc((size_t)d->mbw * d->mbh * sizeof(BlockInfo));
    d->plane_skip = rt_alloc((size_t)d->mbw * d->mbh);
    d->plane_type = rt_alloc((size_t)d->mbw * d->mbh);
    d->plane_acpred = rt_alloc((size_t)d->mbw * d->mbh);
    d->plane_over = rt_alloc((size_t)d->mbw * d->mbh);
    d->plane_fieldtx = rt_alloc((size_t)d->mbw * d->mbh);
    d->slices = rt_alloc((size_t)d->mbh * sizeof(Slice));
    d->col = rt_alloc((size_t)d->mbw * d->mbh * sizeof(d->col[0]));
    size_t nb = (size_t)d->mbw * d->mbh * 4;
    d->icol = rt_alloc(nb * sizeof(d->icol[0]));
    d->ivec[0] = rt_alloc(nb * sizeof(d->ivec[0][0]));
    d->ivec[1] = rt_alloc(nb * sizeof(d->ivec[1][0]));
    d->icolk = rt_alloc(nb);
    d->ivecf = rt_alloc(nb);
    d->ivecu = rt_alloc(nb);
    for (int k = 0; k < 2; k++) {
        d->fbk[k] = rt_alloc(nb);
        d->fcol[k] = rt_alloc(nb * sizeof(d->fcol[0][0]));
        d->fcolk[k] = rt_alloc(nb);
    }
    d->mvf = rt_alloc((size_t)d->mbw * d->mbh * sizeof(d->mvf[0]));
    d->mvb = rt_alloc((size_t)d->mbw * d->mbh * sizeof(d->mvb[0]));
    size_t ysize = (size_t)d->mbw * 16 * rows * 16, csize = (size_t)d->mbw * 8 * rows * 8;
    if (s->overlap) {
        d->smooth[0] = rt_alloc(ysize * sizeof(int16_t));
        d->smooth[1] = rt_alloc(csize * sizeof(int16_t));
        d->smooth[2] = rt_alloc(csize * sizeof(int16_t));
    }
    bool ok = (!s->overlap || (d->smooth[0] && d->smooth[1] && d->smooth[2])) && d->yb && d->cb[0] && d->cb[1] && d->plane_skip && d->plane_type && d->plane_acpred && d->plane_over && d->plane_fieldtx && d->icol && d->ivec[0] && d->ivec[1] && d->icolk && d->ivecf && d->ivecu && d->fbk[0] && d->fbk[1] && d->fcol[0] && d->fcol[1] && d->fcolk[0] && d->fcolk[1] && d->slices && d->col && d->mvf && d->mvb;
    int spare = s->rangered || s->advanced ? 5 : 4;
    for (int i = 0; i < spare && ok; i++) {
        Frame *f = i < 3 ? &d->frames[i] : i == 3 ? &d->ic : &d->show;
        f->mem = rt_alloc(ysize + 2 * csize);
        ok = f->mem != NULL;
        if (ok) {
            f->plane[0] = f->mem;
            f->plane[1] = f->mem + ysize;
            f->plane[2] = f->mem + ysize + csize;
            f->stride[0] = d->mbw * 16;
            f->stride[1] = d->mbw * 8;
        }
        if (ok && i < 3 && s->interlace) { // (field pairs' intensity compensation)
            f->icmem = rt_alloc(ysize + 2 * csize);
            ok = f->icmem != NULL;
            if (ok) {
                f->icplane[0] = f->icmem;
                f->icplane[1] = f->icmem + ysize;
                f->icplane[2] = f->icmem + ysize + csize;
            }
        }
    }
    if (!ok) {
        vc1_destroy(d);
        return NULL;
    }
    return d;
}

const Vc1Info *vc1_info(const Vc1Decoder *d)
{
    return &d->seq.info;
}

void vc1_destroy(Vc1Decoder *d)
{
    if (!d)
        return;
    rt_free(d->yb);
    rt_free(d->cb[0]);
    rt_free(d->cb[1]);
    rt_free(d->plane_skip);
    rt_free(d->plane_type);
    rt_free(d->plane_acpred);
    rt_free(d->plane_over);
    rt_free(d->plane_fieldtx);
    rt_free(d->slices);
    rt_free(d->col);
    rt_free(d->icol);
    rt_free(d->ivec[0]);
    rt_free(d->ivec[1]);
    rt_free(d->icolk);
    rt_free(d->ivecf);
    rt_free(d->ivecu);
    for (int k = 0; k < 2; k++) {
        rt_free(d->fbk[k]);
        rt_free(d->fcol[k]);
        rt_free(d->fcolk[k]);
    }
    rt_free(d->mvf);
    rt_free(d->mvb);
    rt_free(d->rbsp);
    for (int i = 0; i < 3; i++) {
        rt_free(d->smooth[i]);
        rt_free(d->frames[i].mem);
        rt_free(d->frames[i].icmem);
    }
    rt_free(d->ic.mem);
    rt_free(d->show.mem);
    rt_free(d);
}
