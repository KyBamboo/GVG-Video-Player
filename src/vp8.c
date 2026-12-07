// SPDX-License-Identifier: BSD-3-Clause
// Ported from RFC 6386's reference decoder (and libvpx where the two differ), under their licences: see NOTICE.
// vp8.c - VP8 video decoder (RFC 6386).
//
// A port of the RFC's reference decoder (section 20), following libvpx
// where the two differ: loop filter deltas that a frame doesn't update keep
// their values, a macroblock's skip flag is 0 when the frame doesn't code
// skip flags, and the segment's quantiser index is clamped before the
// per-plane deltas are added.
//
// Per frame: the frame header and the first partition's headers
// (segmentation, loop filter, quantisers, reference updates, probability
// updates), then for each macroblock its modes and motion vectors (from the
// first partition), its coefficient tokens (from one of up to eight token
// partitions, by row) and its prediction plus residue. The loop filter runs
// one macroblock row behind, so intra prediction sees unfiltered pixels, as
// the specification's filtering of the finished frame implies. Reference
// frames are extended past their edges, and motion compensation clamps
// coordinates beyond that: VP8 treats a picture as infinitely extended.
//
// Section numbers refer to RFC 6386.
#include "vp8.h"
#include "vp8_tables.h"
#ifdef __SSE2__
#include <emmintrin.h>
#endif

#define BORDER 32 // luma pixels around the reference planes (chroma: half)

enum { DC_PRED, V_PRED, H_PRED, TM_PRED, B_PRED, NEARESTMV, NEARMV, ZEROMV, NEWMV, SPLITMV };
enum { B_DC_PRED, B_TM_PRED, B_VE_PRED, B_HE_PRED, B_LD_PRED, B_RD_PRED, B_VR_PRED, B_VL_PRED, B_HD_PRED,
       B_HU_PRED, LEFT4X4, ABOVE4X4, ZERO4X4, NEW4X4 };
enum { CURRENT, LAST, GOLDEN, ALTREF };

typedef union Mv {
    struct {
        int16_t x, y; // in quarter pixels times two
    } d;
    uint32_t raw;
} Mv;

// ---------------------------------------------------------------------------
// Tables (11, 13, 16, 17, 18)

static const int8_t kf_ymode_tree[8] = { -B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED };
static const int8_t ymode_tree[8] = { -DC_PRED, 2, 4, 6, -V_PRED, -H_PRED, -TM_PRED, -B_PRED };
static const int8_t uvmode_tree[6] = { -DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED };
static const int8_t bmode_tree[18] = { -B_DC_PRED, 2, -B_TM_PRED, 4, -B_VE_PRED, 6, 8, 12, -B_HE_PRED,
                                       10, -B_RD_PRED, -B_VR_PRED, -B_LD_PRED, 14, -B_VL_PRED, 16, -B_HD_PRED,
                                       -B_HU_PRED };
static const int8_t small_mv_tree[14] = { 2, 8, 4, 6, -0, -1, -2, -3, 10, 12, -4, -5, -6, -7 };
static const int8_t mv_ref_tree[8] = { -ZEROMV, 2, -NEARESTMV, 4, -NEARMV, 6, -NEWMV, -SPLITMV };
static const int8_t submv_ref_tree[6] = { -LEFT4X4, 2, -ABOVE4X4, 4, -ZERO4X4, -NEW4X4 };
static const int8_t split_mv_tree[6] = { -3, 2, -2, 4, -0, -1 };

static const uint8_t kf_ymode_probs[4] = { 145, 156, 163, 128 };
static const uint8_t kf_uvmode_probs[3] = { 142, 114, 183 };
static const uint8_t default_ymode_probs[4] = { 112, 86, 140, 37 };
static const uint8_t default_uvmode_probs[3] = { 162, 101, 204 };
static const uint8_t default_bmode_probs[9] = { 120, 90, 79, 133, 87, 85, 80, 111, 151 };
static const uint8_t mode_contexts[6][4] = {
    { 7, 1, 1, 143 }, { 14, 18, 14, 107 }, { 135, 64, 57, 68 },
    { 60, 56, 128, 65 }, { 159, 134, 128, 34 }, { 234, 188, 128, 28 },
};
static const uint8_t split_mv_probs[3] = { 110, 111, 150 };
static const uint8_t submv_ref_probs[5][3] = {
    { 147, 136, 18 }, { 106, 145, 1 }, { 179, 121, 1 }, { 223, 1, 34 }, { 208, 1, 1 },
};
static const uint8_t mv_partitions[4][16] = {
    { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 },
    { 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1 },
    { 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3 },
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
};

static const uint8_t zigzag[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15 };
static const uint8_t coeff_bands[16] = { 0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7 };
// Extra bits of the larger token categories, most significant first (13.2)
static const uint8_t cat3_probs[] = { 173, 148, 140, 0 };
static const uint8_t cat4_probs[] = { 176, 155, 140, 135, 0 };
static const uint8_t cat5_probs[] = { 180, 157, 141, 134, 130, 0 };
static const uint8_t cat6_probs[] = { 254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0 };

static const int16_t sixtap_filters[8][6] = {
    { 0, 0, 128, 0, 0, 0 },    { 0, -6, 123, 12, -1, 0 }, { 2, -11, 108, 36, -8, 1 },
    { 0, -9, 93, 50, -6, 0 },  { 3, -16, 77, 77, -16, 3 }, { 0, -6, 50, 93, -9, 0 },
    { 1, -8, 36, 108, -11, 2 }, { 0, -1, 12, 123, -6, 0 },
};

// ---------------------------------------------------------------------------
// The boolean decoder (7)

typedef struct BoolDecoder {
    const uint8_t *p, *end;
    uint64_t value; // the next bits, the current window in the top byte
    int count;      // valid bits below the top byte
    uint32_t range;
} BoolDecoder;

static void bool_fill(BoolDecoder *b)
{
    for (int shift = 48 - b->count; shift >= 0; shift -= 8) {
        if (b->p >= b->end) {
            b->count += 0x40000000; // past the end the data reads as zeros
            return;
        }
        b->value |= (uint64_t)*b->p++ << shift;
        b->count += 8;
    }
}

static void bool_init(BoolDecoder *b, const uint8_t *p, size_t n)
{
    b->p = p;
    b->end = p + n;
    b->value = 0;
    b->count = -8;
    b->range = 255;
    bool_fill(b);
}

static inline int bool_get(BoolDecoder *b, int prob)
{
    uint32_t split = 1 + (((b->range - 1) * (uint32_t)prob) >> 8);
    if (b->count < 0)
        bool_fill(b);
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

static int bool_uint(BoolDecoder *b, int bits)
{
    int v = 0;
    while (bits--)
        v = v << 1 | bool_get(b, 128);
    return v;
}

// A flag, then (if set) a magnitude and a sign.
static int bool_maybe_int(BoolDecoder *b, int bits)
{
    if (!bool_get(b, 128))
        return 0;
    int v = bool_uint(b, bits);
    return bool_get(b, 128) ? -v : v;
}

static int bool_tree(BoolDecoder *b, const int8_t *t, const uint8_t *p)
{
    int i = 0;
    while ((i = t[i + bool_get(b, p[i >> 1])]) > 0) {
    }
    return -i;
}

// ---------------------------------------------------------------------------
// Decoder state

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3]; // the picture's top-left, inside the border
    int stride[3];
    int refs; // reference slots (last, golden, alt-ref) holding it
} Frame;

typedef struct MbInfo {
    uint8_t y_mode, uv_mode, ref, segment;
    uint8_t skip;  // coded without coefficients
    uint8_t coded; // some coefficient decoded (the loop filter's inner edges)
    Mv mv;
    union {
        Mv mvs[16];        // SPLITMV
        uint8_t modes[16]; // B_PRED
    } split;
} MbInfo;

typedef struct Entropy {
    uint8_t coeff[4][8][3][11];
    uint8_t mv[2][19];
    uint8_t ymode[4], uvmode[3];
} Entropy;

struct Vp8Decoder {
    int width, height, mb_cols, mb_rows;
    bool have_key;
    Frame frames[4];
    Frame *ref[4]; // indexed by CURRENT, LAST, GOLDEN, ALTREF
    MbInfo *mb_mem; // (mb_rows + 1) x (mb_cols + 1): a border row above and column to the left
    uint8_t (*above_ctx)[9]; // token contexts per macroblock column: 4 Y, 2 U, 2 V, Y2

    // Frame header (9)
    bool key;
    int version;
    struct {
        bool enabled, update_map, update_data, abs;
        uint8_t tree[3];
        int8_t quant[4], lf[4];
    } seg;
    struct {
        bool simple, delta_enabled;
        int level, sharpness;
        int8_t ref_delta[4], mode_delta[4];
    } lf;
    struct {
        int index, y1_dc, y2_dc, y2_ac, uv_dc, uv_ac;
    } q;
    bool refresh_gf, refresh_arf, refresh_last, refresh_entropy;
    int copy_gf, copy_arf;
    bool sign_bias[4];
    Entropy probs, saved;
    bool skip_enabled;
    int skip_prob, prob_intra, prob_last, prob_gf;
    int16_t dq[4][3][2]; // per segment: Y, UV, Y2 x DC, AC

    BoolDecoder parts[8];
    int part_count;
    int16_t coeffs[25 * 16];
    uint8_t eob[25];

    struct { // what the stream used, for vp8_describe
        uint32_t frames, keys, hidden, segmented, simple_lf, sharp, deltas, golden, altref, sign_bias, no_refresh;
        uint32_t modes[10], bmodes[10];
        int max_parts, max_version;
    } stats;
};

static MbInfo *mb_at(Vp8Decoder *d, int r, int c)
{
    return d->mb_mem + (size_t)(r + 1) * (size_t)(d->mb_cols + 1) + (size_t)(c + 1);
}

// ---------------------------------------------------------------------------
// Frame buffers

static void frames_free(Vp8Decoder *d)
{
    for (int i = 0; i < 4; i++) {
        rt_free(d->frames[i].mem);
        memset(&d->frames[i], 0, sizeof(d->frames[i]));
        d->ref[i] = NULL;
    }
    rt_free(d->mb_mem);
    rt_free(d->above_ctx);
    d->mb_mem = NULL;
    d->above_ctx = NULL;
}

static bool frames_alloc(Vp8Decoder *d)
{
    int w = d->mb_cols * 16, h = d->mb_rows * 16;
    int ys = (w + 2 * BORDER + 31) & ~31, uvs = (w / 2 + BORDER + 31) & ~31;
    size_t yb = (size_t)ys * (size_t)(h + 2 * BORDER), uvb = (size_t)uvs * (size_t)(h / 2 + BORDER);
    for (int i = 0; i < 4; i++) {
        Frame *f = &d->frames[i];
        if (!(f->mem = rt_alloc(yb + 2 * uvb + 64)))
            return false;
        f->stride[0] = ys;
        f->stride[1] = f->stride[2] = uvs;
        f->plane[0] = f->mem + (size_t)ys * BORDER + BORDER;
        f->plane[1] = f->mem + yb + (size_t)uvs * (BORDER / 2) + BORDER / 2;
        f->plane[2] = f->plane[1] + uvb;
    }
    d->mb_mem = rt_alloc((size_t)(d->mb_rows + 1) * (size_t)(d->mb_cols + 1) * sizeof(MbInfo));
    d->above_ctx = rt_alloc((size_t)d->mb_cols * sizeof(*d->above_ctx));
    return d->mb_mem && d->above_ctx;
}

static void set_ref(Vp8Decoder *d, int slot, Frame *f)
{
    if (d->ref[slot])
        d->ref[slot]->refs--;
    d->ref[slot] = f;
    if (f)
        f->refs++;
}

// Replicate the picture's edges into the border, for motion vectors that
// point outside it.
static void extend_borders(Vp8Decoder *d, Frame *f)
{
    for (int p = 0; p < 3; p++) {
        int w = d->mb_cols * 16 >> !!p, h = d->mb_rows * 16 >> !!p, b = BORDER >> !!p, s = f->stride[p];
        uint8_t *row = f->plane[p];
        for (int y = 0; y < h; y++, row += s) {
            memset(row - b, row[0], (size_t)b);
            memset(row + w, row[w - 1], (size_t)b);
        }
        uint8_t *top = f->plane[p] - b, *bottom = f->plane[p] + (size_t)(h - 1) * s - b;
        for (int y = 1; y <= b; y++) {
            memcpy(top - (size_t)y * s, top, (size_t)(w + 2 * b));
            memcpy(bottom + (size_t)y * s, bottom, (size_t)(w + 2 * b));
        }
    }
}

// ---------------------------------------------------------------------------
// Frame header (9, 19.2)

static void read_segmentation(Vp8Decoder *d, BoolDecoder *b)
{
    if (d->key)
        memset(&d->seg, 0, sizeof(d->seg));
    d->seg.enabled = bool_get(b, 128);
    d->seg.update_map = d->seg.update_data = false;
    if (!d->seg.enabled)
        return;
    d->seg.update_map = bool_get(b, 128);
    d->seg.update_data = bool_get(b, 128);
    if (d->seg.update_data) {
        d->seg.abs = bool_get(b, 128);
        for (int i = 0; i < 4; i++)
            d->seg.quant[i] = (int8_t)bool_maybe_int(b, 7);
        for (int i = 0; i < 4; i++)
            d->seg.lf[i] = (int8_t)bool_maybe_int(b, 6);
    }
    if (d->seg.update_map)
        for (int i = 0; i < 3; i++)
            d->seg.tree[i] = bool_get(b, 128) ? (uint8_t)bool_uint(b, 8) : 255;
}

static void read_loop_filter(Vp8Decoder *d, BoolDecoder *b)
{
    if (d->key)
        memset(&d->lf, 0, sizeof(d->lf));
    d->lf.simple = bool_get(b, 128);
    d->lf.level = bool_uint(b, 6);
    d->lf.sharpness = bool_uint(b, 3);
    d->lf.delta_enabled = bool_get(b, 128);
    if (d->lf.delta_enabled && bool_get(b, 128)) { // deltas not sent keep their values
        for (int i = 0; i < 4; i++)
            if (bool_get(b, 128)) {
                int v = bool_uint(b, 6);
                d->lf.ref_delta[i] = (int8_t)(bool_get(b, 128) ? -v : v);
            }
        for (int i = 0; i < 4; i++)
            if (bool_get(b, 128)) {
                int v = bool_uint(b, 6);
                d->lf.mode_delta[i] = (int8_t)(bool_get(b, 128) ? -v : v);
            }
    }
}

static int clamp_q(int q)
{
    return q < 0 ? 0 : q > 127 ? 127 : q;
}

// Dequantisation factors per segment (9.6, 14.1).
static void setup_dequant(Vp8Decoder *d)
{
    for (int s = 0; s < 4; s++) {
        int q = d->q.index;
        if (d->seg.enabled)
            q = clamp_q(d->seg.abs ? d->seg.quant[s] : q + d->seg.quant[s]);
        int16_t(*f)[2] = d->dq[s];
        f[0][0] = vp8_dc_q[clamp_q(q + d->q.y1_dc)];
        f[0][1] = vp8_ac_q[q];
        f[1][0] = vp8_dc_q[clamp_q(q + d->q.uv_dc)];
        f[1][1] = vp8_ac_q[clamp_q(q + d->q.uv_ac)];
        f[2][0] = (int16_t)(vp8_dc_q[clamp_q(q + d->q.y2_dc)] * 2);
        f[2][1] = (int16_t)(vp8_ac_q[clamp_q(q + d->q.y2_ac)] * 155 / 100);
        if (f[2][1] < 8)
            f[2][1] = 8;
        if (f[1][0] > 132)
            f[1][0] = 132;
    }
}

static void read_probabilities(Vp8Decoder *d, BoolDecoder *b)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++)
            for (int k = 0; k < 3; k++)
                for (int l = 0; l < 11; l++)
                    if (bool_get(b, vp8_coeff_update_probs[i][j][k][l]))
                        d->probs.coeff[i][j][k][l] = (uint8_t)bool_uint(b, 8);
    d->skip_enabled = bool_get(b, 128);
    d->skip_prob = d->skip_enabled ? bool_uint(b, 8) : 0;
    if (d->key)
        return;
    d->prob_intra = bool_uint(b, 8);
    d->prob_last = bool_uint(b, 8);
    d->prob_gf = bool_uint(b, 8);
    if (bool_get(b, 128))
        for (int i = 0; i < 4; i++)
            d->probs.ymode[i] = (uint8_t)bool_uint(b, 8);
    if (bool_get(b, 128))
        for (int i = 0; i < 3; i++)
            d->probs.uvmode[i] = (uint8_t)bool_uint(b, 8);
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 19; j++)
            if (bool_get(b, vp8_mv_update_probs[i][j])) {
                int x = bool_uint(b, 7);
                d->probs.mv[i][j] = (uint8_t)(x ? x << 1 : 1);
            }
}

// ---------------------------------------------------------------------------
// Modes and motion vectors (16, 17)

static int above_block_mode(const MbInfo *mb, const MbInfo *above, int b)
{
    if (b >= 4)
        return mb->split.modes[b - 4];
    switch (above->y_mode) {
    case V_PRED: return B_VE_PRED;
    case H_PRED: return B_HE_PRED;
    case TM_PRED: return B_TM_PRED;
    case B_PRED: return above->split.modes[b + 12];
    default: return B_DC_PRED;
    }
}

static int left_block_mode(const MbInfo *mb, const MbInfo *left, int b)
{
    if (b & 3)
        return mb->split.modes[b - 1];
    switch (left->y_mode) {
    case V_PRED: return B_VE_PRED;
    case H_PRED: return B_HE_PRED;
    case TM_PRED: return B_TM_PRED;
    case B_PRED: return left->split.modes[b + 3];
    default: return B_DC_PRED;
    }
}

static int read_mv_component(BoolDecoder *b, const uint8_t *p)
{
    enum { IS_SHORT, SIGN, SHORT, BITS = SHORT + 7, LONG_WIDTH = 10 };
    int x = 0;
    if (bool_get(b, p[IS_SHORT])) { // long form
        for (int i = 0; i < 3; i++)
            x += bool_get(b, p[BITS + i]) << i;
        for (int i = LONG_WIDTH - 1; i > 3; i--)
            x += bool_get(b, p[BITS + i]) << i;
        if (!(x & 0xfff0) || bool_get(b, p[BITS + 3])) // bit 3 is implicit when no higher bit is set
            x += 8;
    } else {
        x = bool_tree(b, small_mv_tree, p + SHORT);
    }
    if (x && bool_get(b, p[SIGN]))
        x = -x;
    return x << 1;
}

static Mv read_mv(BoolDecoder *b, const uint8_t mvp[2][19])
{
    Mv mv;
    mv.d.y = (int16_t)read_mv_component(b, mvp[0]);
    mv.d.x = (int16_t)read_mv_component(b, mvp[1]);
    return mv;
}

typedef struct MvBounds {
    int left, right, top, bottom;
} MvBounds;

static Mv clamp_mv(Mv mv, const MvBounds *b)
{
    Mv r;
    r.d.x = (int16_t)(mv.d.x < b->left ? b->left : mv.d.x > b->right ? b->right : mv.d.x);
    r.d.y = (int16_t)(mv.d.y < b->top ? b->top : mv.d.y > b->bottom ? b->bottom : mv.d.y);
    return r;
}

static Mv left_block_mv(const MbInfo *mb, const MbInfo *left, int b)
{
    if (b & 3)
        return mb->split.mvs[b - 1];
    return left->y_mode == SPLITMV ? left->split.mvs[b + 3] : left->mv;
}

static Mv above_block_mv(const MbInfo *mb, const MbInfo *above, int b)
{
    if (b >= 4)
        return mb->split.mvs[b - 4];
    return above->y_mode == SPLITMV ? above->split.mvs[b + 12] : above->mv;
}

enum { CNT_INTRA, CNT_NEAREST, CNT_NEAR, CNT_SPLITMV };

// The neighbours' motion vectors and how often each occurs (16.3).
static void find_near_mvs(const Vp8Decoder *d, const MbInfo *mb, const MbInfo *left, const MbInfo *above,
                          Mv near_mvs[4], int cnt[4])
{
    const MbInfo *aboveleft = above - 1;
    Mv *mv = near_mvs;
    int *cntx = cnt;
    near_mvs[0].raw = near_mvs[1].raw = near_mvs[2].raw = near_mvs[3].raw = 0;
    cnt[0] = cnt[1] = cnt[2] = cnt[3] = 0;
    const MbInfo *nb[3] = { above, left, aboveleft };
    static const int weight[3] = { 2, 2, 1 };
    for (int k = 0; k < 3; k++) {
        const MbInfo *n = nb[k];
        if (n->ref == CURRENT)
            continue;
        if (n->mv.raw) {
            Mv this_mv = n->mv;
            if (d->sign_bias[n->ref] != d->sign_bias[mb->ref]) {
                this_mv.d.x = (int16_t)-this_mv.d.x;
                this_mv.d.y = (int16_t)-this_mv.d.y;
            }
            if (k == 0 || this_mv.raw != mv->raw) {
                (++mv)->raw = this_mv.raw;
                ++cntx;
            }
            *cntx += weight[k];
        } else {
            cnt[CNT_INTRA] += weight[k];
        }
    }
    // Three distinct vectors: can the above-left one merge with the nearest?
    if (cnt[CNT_SPLITMV] && mv->raw == near_mvs[CNT_NEAREST].raw)
        cnt[CNT_NEAREST] += 1;
    cnt[CNT_SPLITMV] = ((above->y_mode == SPLITMV) + (left->y_mode == SPLITMV)) * 2 + (aboveleft->y_mode == SPLITMV);
    if (cnt[CNT_NEAR] > cnt[CNT_NEAREST]) {
        int t = cnt[CNT_NEAREST];
        cnt[CNT_NEAREST] = cnt[CNT_NEAR];
        cnt[CNT_NEAR] = t;
        Mv m = near_mvs[CNT_NEAREST];
        near_mvs[CNT_NEAREST] = near_mvs[CNT_NEAR];
        near_mvs[CNT_NEAR] = m;
    }
    if (cnt[CNT_NEAREST] >= cnt[CNT_INTRA]) // near_mvs[0] becomes the "best" vector
        near_mvs[CNT_INTRA] = near_mvs[CNT_NEAREST];
}

static void read_split_mv(Vp8Decoder *d, BoolDecoder *b, MbInfo *mb, const MbInfo *left, const MbInfo *above,
                          Mv best)
{
    int part = bool_tree(b, split_mv_tree, split_mv_probs);
    const uint8_t *map = mv_partitions[part];
    for (int j = 0, mask = 0; mask != 0xffff; j++) {
        int k = 0;
        while (map[k] != j)
            k++;
        Mv l = left_block_mv(mb, left, k), a = above_block_mv(mb, above, k), mv;
        int ctx = l.raw == a.raw ? (a.raw ? 3 : 4) : !a.raw ? 2 : !l.raw ? 1 : 0;
        switch (bool_tree(b, submv_ref_tree, submv_ref_probs[ctx])) {
        case LEFT4X4: mv = l; break;
        case ABOVE4X4: mv = a; break;
        case ZERO4X4: mv.raw = 0; break;
        default:
            mv = read_mv(b, d->probs.mv);
            mv.d.x = (int16_t)(mv.d.x + best.d.x);
            mv.d.y = (int16_t)(mv.d.y + best.d.y);
            break;
        }
        for (; k < 16; k++)
            if (map[k] == j) {
                mb->split.mvs[k] = mv;
                mask |= 1 << k;
            }
    }
}

static void read_modes(Vp8Decoder *d, BoolDecoder *b, MbInfo *mb, int r, int c)
{
    MbInfo *left = mb - 1, *above = mb - (d->mb_cols + 1);
    if (d->seg.update_map)
        mb->segment = (uint8_t)(bool_get(b, d->seg.tree[0]) ? 2 + bool_get(b, d->seg.tree[2])
                                                           : bool_get(b, d->seg.tree[1]));
    else if (d->key)
        mb->segment = 0;
    mb->skip = (uint8_t)(d->skip_enabled ? bool_get(b, d->skip_prob) : 0);

    if (d->key) {
        mb->y_mode = (uint8_t)bool_tree(b, kf_ymode_tree, kf_ymode_probs);
        if (mb->y_mode == B_PRED)
            for (int i = 0; i < 16; i++)
                mb->split.modes[i] = (uint8_t)bool_tree(
                    b, bmode_tree, vp8_kf_bmode_probs[above_block_mode(mb, above, i)][left_block_mode(mb, left, i)]);
        mb->uv_mode = (uint8_t)bool_tree(b, uvmode_tree, kf_uvmode_probs);
        mb->ref = CURRENT;
        mb->mv.raw = 0;
        return;
    }
    if (!bool_get(b, d->prob_intra)) {
        mb->y_mode = (uint8_t)bool_tree(b, ymode_tree, d->probs.ymode);
        if (mb->y_mode == B_PRED)
            for (int i = 0; i < 16; i++)
                mb->split.modes[i] = (uint8_t)bool_tree(b, bmode_tree, default_bmode_probs);
        mb->uv_mode = (uint8_t)bool_tree(b, uvmode_tree, d->probs.uvmode);
        mb->ref = CURRENT;
        mb->mv.raw = 0;
        return;
    }

    mb->ref = (uint8_t)(bool_get(b, d->prob_last) ? 2 + bool_get(b, d->prob_gf) : LAST);
    Mv near_mvs[4];
    int cnt[4];
    find_near_mvs(d, mb, left, above, near_mvs, cnt);
    uint8_t probs[4];
    for (int i = 0; i < 4; i++)
        probs[i] = mode_contexts[cnt[i]][i];
    mb->y_mode = mb->uv_mode = (uint8_t)bool_tree(b, mv_ref_tree, probs);
    // Vectors may point at most a macroblock past the picture's edges (eighth pixels).
    MvBounds bounds = { -((c + 1) << 7), (d->mb_cols - c) << 7, -((r + 1) << 7), (d->mb_rows - r) << 7 };
    switch (mb->y_mode) {
    case NEARESTMV:
        mb->mv = clamp_mv(near_mvs[CNT_NEAREST], &bounds);
        break;
    case NEARMV:
        mb->mv = clamp_mv(near_mvs[CNT_NEAR], &bounds);
        break;
    case ZEROMV:
        mb->mv.raw = 0;
        break;
    case NEWMV: {
        Mv best = clamp_mv(near_mvs[CNT_INTRA], &bounds), mv = read_mv(b, d->probs.mv);
        mb->mv.d.x = (int16_t)(mv.d.x + best.d.x);
        mb->mv.d.y = (int16_t)(mv.d.y + best.d.y);
    } break;
    default: // SPLITMV
        read_split_mv(d, b, mb, left, above, clamp_mv(near_mvs[CNT_INTRA], &bounds));
        mb->mv = mb->split.mvs[15];
        break;
    }
}

// ---------------------------------------------------------------------------
// Coefficient tokens (13)

// The tokens of a 4x4 block from position i, dequantised, into `out`
// (natural order). Returns the position after the last token, i itself
// for an empty block.
static int read_block(BoolDecoder *b, const uint8_t (*probs)[3][11], int i, int ctx, const int16_t *dq, int16_t *out)
{
    const uint8_t *p = probs[coeff_bands[i]][ctx];
    if (!bool_get(b, p[0]))
        return i; // end of block
    for (;;) {
        int v, next;
        if (!bool_get(b, p[1])) { // a zero: no end of block can follow it
            if (++i == 16)
                return 16;
            p = probs[coeff_bands[i]][0];
            continue;
        }
        if (!bool_get(b, p[2])) {
            v = 1;
            next = 1;
        } else {
            next = 2;
            if (!bool_get(b, p[3])) {
                if (!bool_get(b, p[4]))
                    v = 2;
                else
                    v = 3 + bool_get(b, p[5]);
            } else if (!bool_get(b, p[6])) {
                if (!bool_get(b, p[7])) {
                    v = 5 + bool_get(b, 159);
                } else {
                    v = 7 + 2 * bool_get(b, 165);
                    v += bool_get(b, 145);
                }
            } else {
                const uint8_t *cat;
                int base;
                if (!bool_get(b, p[8])) {
                    if (!bool_get(b, p[9]))
                        cat = cat3_probs, base = 11;
                    else
                        cat = cat4_probs, base = 19;
                } else if (!bool_get(b, p[10])) {
                    cat = cat5_probs, base = 35;
                } else {
                    cat = cat6_probs, base = 67;
                }
                v = 0;
                for (; *cat; cat++)
                    v = v << 1 | bool_get(b, *cat);
                v += base;
            }
        }
        if (bool_get(b, 128))
            v = -v;
        out[zigzag[i]] = (int16_t)(v * dq[i > 0]);
        if (++i == 16)
            return 16;
        p = probs[coeff_bands[i]][next];
        if (!bool_get(b, p[0]))
            return i;
    }
}

// All the blocks of a macroblock: Y2 (unless B_PRED or SPLITMV), 16 Y, 4 U,
// 4 V. Returns whether any had a token.
static bool read_tokens(Vp8Decoder *d, BoolDecoder *b, uint8_t *left, uint8_t *above, const MbInfo *mb)
{
    const int16_t(*dq)[2] = d->dq[d->seg.enabled ? mb->segment : 0];
    int16_t *coeffs = d->coeffs;
    bool any = false;
    int first = 0, ytype = 3;
    if (mb->y_mode != B_PRED && mb->y_mode != SPLITMV) {
        int n = read_block(b, d->probs.coeff[1], 0, left[8] + above[8], dq[2], coeffs + 24 * 16);
        d->eob[24] = (uint8_t)n;
        left[8] = above[8] = n > 0;
        any = n > 0;
        first = 1;
        ytype = 0;
    }
    for (int i = 0; i < 16; i++) {
        int n = read_block(b, d->probs.coeff[ytype], first, left[i >> 2] + above[i & 3], dq[0], coeffs + i * 16);
        d->eob[i] = (uint8_t)n;
        left[i >> 2] = above[i & 3] = n > first;
        any |= n > first;
    }
    for (int i = 16; i < 24; i++) {
        int k = i < 20 ? 4 : 6, j = (i - 16) & 3;
        int n = read_block(b, d->probs.coeff[2], 0, left[k + (j >> 1)] + above[k + (j & 1)], dq[1], coeffs + i * 16);
        d->eob[i] = (uint8_t)n;
        left[k + (j >> 1)] = above[k + (j & 1)] = n > 0;
        any |= n > 0;
    }
    return any;
}

// ---------------------------------------------------------------------------
// Inverse transforms (14.3, 14.4)

static void inverse_walsh(const int16_t *in, int16_t *out)
{
    int16_t t[16];
    for (int i = 0; i < 4; i++) {
        int a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i];
        int c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
        t[i] = (int16_t)(a1 + b1);
        t[4 + i] = (int16_t)(c1 + d1);
        t[8 + i] = (int16_t)(a1 - b1);
        t[12 + i] = (int16_t)(d1 - c1);
    }
    for (int i = 0; i < 4; i++) {
        const int16_t *p = t + 4 * i;
        int a1 = p[0] + p[3], b1 = p[1] + p[2], c1 = p[1] - p[2], d1 = p[0] - p[3];
        out[4 * i + 0] = (int16_t)((a1 + b1 + 3) >> 3);
        out[4 * i + 1] = (int16_t)((c1 + d1 + 3) >> 3);
        out[4 * i + 2] = (int16_t)((a1 - b1 + 3) >> 3);
        out[4 * i + 3] = (int16_t)((d1 - c1 + 3) >> 3);
    }
}

static inline uint8_t clamp255(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Add the inverse DCT of `in` to the 4x4 block at dst.
static void idct_add(uint8_t *dst, int stride, const int16_t *in)
{
    enum { C1 = 20091, S1 = 35468 }; // cos(pi/8)*sqrt(2) - 1, sin(pi/8)*sqrt(2), in 1/65536
    int16_t t[16];
    for (int i = 0; i < 4; i++) {
        int a1 = in[i] + in[8 + i], b1 = in[i] - in[8 + i];
        int c1 = ((in[4 + i] * S1) >> 16) - (in[12 + i] + ((in[12 + i] * C1) >> 16));
        int d1 = (in[4 + i] + ((in[4 + i] * C1) >> 16)) + ((in[12 + i] * S1) >> 16);
        t[i] = (int16_t)(a1 + d1);
        t[12 + i] = (int16_t)(a1 - d1);
        t[4 + i] = (int16_t)(b1 + c1);
        t[8 + i] = (int16_t)(b1 - c1);
    }
    for (int i = 0; i < 4; i++, dst += stride) {
        const int16_t *p = t + 4 * i;
        int a1 = p[0] + p[2], b1 = p[0] - p[2];
        int c1 = ((p[1] * S1) >> 16) - (p[3] + ((p[3] * C1) >> 16));
        int d1 = (p[1] + ((p[1] * C1) >> 16)) + ((p[3] * S1) >> 16);
        dst[0] = clamp255(dst[0] + ((a1 + d1 + 4) >> 3));
        dst[3] = clamp255(dst[3] + ((a1 - d1 + 4) >> 3));
        dst[1] = clamp255(dst[1] + ((b1 + c1 + 4) >> 3));
        dst[2] = clamp255(dst[2] + ((b1 - c1 + 4) >> 3));
    }
}

// The same for a block with only a DC coefficient.
static void dc_add(uint8_t *dst, int stride, int dc)
{
    int v = (dc + 4) >> 3;
    for (int y = 0; y < 4; y++, dst += stride)
        for (int x = 0; x < 4; x++)
            dst[x] = clamp255(dst[x] + v);
}

// Add a block's residue (n is its end-of-block position), and clear the
// coefficients for the next macroblock.
static void add_residue(uint8_t *dst, int stride, int16_t *c, int n)
{
    if (n > 1) {
        idct_add(dst, stride, c);
        memset(c, 0, 16 * sizeof(*c));
    } else if (c[0]) {
        dc_add(dst, stride, c[0]);
        c[0] = 0;
    }
}

// ---------------------------------------------------------------------------
// Intra prediction (12)

// The pixels above (with the above-left one at [-1] and, for luma, four
// above-right ones) and left of an n x n block at macroblock (r, c). Outside
// the picture VP8 uses 127 above and 129 to the left.
static void intra_edges(const uint8_t *dst, int stride, int r, int c, int cols, int n, bool luma, uint8_t *above,
                        uint8_t *left)
{
    if (r == 0) {
        memset(above - 1, 127, (size_t)n + 1 + (luma ? 4 : 0));
    } else {
        memcpy(above, dst - stride, (size_t)n);
        above[-1] = c ? dst[-stride - 1] : 129;
        if (luma) {
            if (c < cols - 1)
                memcpy(above + n, dst - stride + n, 4);
            else // the last column repeats the row's last pixel
                memset(above + n, dst[-stride + n - 1], 4);
        }
    }
    if (c == 0)
        memset(left, 129, (size_t)n);
    else
        for (int i = 0; i < n; i++)
            left[i] = dst[i * stride - 1];
}

// DC, V, H and TM prediction of an n x n block (12.2).
static void predict_block(uint8_t *dst, int stride, int mode, int n, const uint8_t *above, const uint8_t *left,
                          bool have_above, bool have_left)
{
    switch (mode) {
    case DC_PRED: {
        int sum = 0, shift = n == 16 ? 3 : 2, v = 128;
        if (have_above)
            for (int i = 0; i < n; i++)
                sum += above[i];
        if (have_left)
            for (int i = 0; i < n; i++)
                sum += left[i];
        if (have_above && have_left)
            v = (sum + n) >> (shift + 2);
        else if (have_above || have_left)
            v = (sum + n / 2) >> (shift + 1);
        for (int y = 0; y < n; y++)
            memset(dst + y * stride, v, (size_t)n);
    } break;
    case V_PRED:
        for (int y = 0; y < n; y++)
            memcpy(dst + y * stride, above, (size_t)n);
        break;
    case H_PRED:
        for (int y = 0; y < n; y++)
            memset(dst + y * stride, left[y], (size_t)n);
        break;
    default: // TM_PRED
        for (int y = 0; y < n; y++)
            for (int x = 0; x < n; x++)
                dst[y * stride + x] = clamp255(left[y] + above[x] - above[-1]);
        break;
    }
}

// 4x4 subblock prediction (12.3): t[-1..7] above-left, above and above-right; l[0..3] left.
static void predict_subblock(uint8_t *o, int s, int mode, const uint8_t *t, const uint8_t *l)
{
    const int P = t[-1];
    uint8_t *r0 = o, *r1 = o + s, *r2 = o + 2 * s, *r3 = o + 3 * s;
#define AVG3(a, b, c) ((uint8_t)(((a) + 2 * (b) + (c) + 2) >> 2))
#define AVG2(a, b) ((uint8_t)(((a) + (b) + 1) >> 1))
    switch (mode) {
    case B_DC_PRED: {
        int v = (t[0] + t[1] + t[2] + t[3] + l[0] + l[1] + l[2] + l[3] + 4) >> 3;
        for (int y = 0; y < 4; y++)
            memset(o + y * s, v, 4);
    } break;
    case B_TM_PRED:
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++)
                o[y * s + x] = clamp255(l[y] + t[x] - P);
        break;
    case B_VE_PRED:
        for (int x = 0; x < 4; x++)
            r0[x] = r1[x] = r2[x] = r3[x] = AVG3(t[x - 1], t[x], t[x + 1]);
        break;
    case B_HE_PRED:
        memset(r0, AVG3(P, l[0], l[1]), 4);
        memset(r1, AVG3(l[0], l[1], l[2]), 4);
        memset(r2, AVG3(l[1], l[2], l[3]), 4);
        memset(r3, AVG3(l[2], l[3], l[3]), 4);
        break;
    case B_LD_PRED:
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                int k = x + y;
                o[y * s + x] = k < 6 ? AVG3(t[k], t[k + 1], t[k + 2]) : AVG3(t[6], t[7], t[7]);
            }
        break;
    case B_RD_PRED: {
        const uint8_t e[9] = { l[3], l[2], l[1], l[0], (uint8_t)P, t[0], t[1], t[2], t[3] };
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                int k = 4 - y + x;
                o[y * s + x] = AVG3(e[k - 1], e[k], e[k + 1]);
            }
    } break;
    case B_VR_PRED:
        r0[0] = AVG2(P, t[0]), r0[1] = AVG2(t[0], t[1]), r0[2] = AVG2(t[1], t[2]), r0[3] = AVG2(t[2], t[3]);
        r1[0] = AVG3(l[0], P, t[0]), r1[1] = AVG3(P, t[0], t[1]), r1[2] = AVG3(t[0], t[1], t[2]);
        r1[3] = AVG3(t[1], t[2], t[3]);
        r2[0] = AVG3(l[1], l[0], P), r2[1] = r0[0], r2[2] = r0[1], r2[3] = r0[2];
        r3[0] = AVG3(l[2], l[1], l[0]), r3[1] = r1[0], r3[2] = r1[1], r3[3] = r1[2];
        break;
    case B_VL_PRED:
        r0[0] = AVG2(t[0], t[1]), r0[1] = AVG2(t[1], t[2]), r0[2] = AVG2(t[2], t[3]), r0[3] = AVG2(t[3], t[4]);
        r1[0] = AVG3(t[0], t[1], t[2]), r1[1] = AVG3(t[1], t[2], t[3]), r1[2] = AVG3(t[2], t[3], t[4]);
        r1[3] = AVG3(t[3], t[4], t[5]);
        r2[0] = r0[1], r2[1] = r0[2], r2[2] = r0[3], r2[3] = AVG3(t[4], t[5], t[6]);
        r3[0] = r1[1], r3[1] = r1[2], r3[2] = r1[3], r3[3] = AVG3(t[5], t[6], t[7]);
        break;
    case B_HD_PRED:
        r0[0] = AVG2(l[0], P), r0[1] = AVG3(l[0], P, t[0]), r0[2] = AVG3(P, t[0], t[1]);
        r0[3] = AVG3(t[0], t[1], t[2]);
        r1[0] = AVG2(l[1], l[0]), r1[1] = AVG3(l[1], l[0], P), r1[2] = r0[0], r1[3] = r0[1];
        r2[0] = AVG2(l[2], l[1]), r2[1] = AVG3(l[2], l[1], l[0]), r2[2] = r1[0], r2[3] = r1[1];
        r3[0] = AVG2(l[3], l[2]), r3[1] = AVG3(l[3], l[2], l[1]), r3[2] = r2[0], r3[3] = r2[1];
        break;
    default: // B_HU_PRED
        r0[0] = AVG2(l[0], l[1]), r0[1] = AVG3(l[0], l[1], l[2]), r0[2] = AVG2(l[1], l[2]);
        r0[3] = AVG3(l[1], l[2], l[3]);
        r1[0] = r0[2], r1[1] = r0[3], r1[2] = AVG2(l[2], l[3]), r1[3] = AVG3(l[2], l[3], l[3]);
        r2[0] = r1[2], r2[1] = r1[3], r2[2] = r2[3] = l[3];
        memset(r3, l[3], 4);
        break;
    }
#undef AVG3
#undef AVG2
}

static void reconstruct_intra(Vp8Decoder *d, MbInfo *mb, uint8_t *y, uint8_t *u, uint8_t *v, int r, int c)
{
    Frame *f = d->ref[CURRENT];
    int ys = f->stride[0], uvs = f->stride[1];
    uint8_t above_buf[24], left[16], *above = above_buf + 1;
    intra_edges(y, ys, r, c, d->mb_cols, 16, true, above, left);
    int16_t *coeffs = d->coeffs;
    if (mb->y_mode == B_PRED) {
        for (int b = 0; b < 16; b++) {
            int bx = (b & 3) * 4, by = (b >> 2) * 4;
            uint8_t *o = y + by * ys + bx, t_buf[9], *t = t_buf + 1, l[4];
            if (by == 0) {
                memcpy(t_buf, above + bx - 1, 9);
            } else {
                t[-1] = bx ? o[-ys - 1] : left[by - 1];
                memcpy(t, o - ys, 4);
                if (bx < 12)
                    memcpy(t + 4, o - ys + 4, 4);
                else // the right column uses the macroblock's above-right pixels in every row
                    memcpy(t + 4, above + 16, 4);
            }
            for (int i = 0; i < 4; i++)
                l[i] = bx ? o[i * ys - 1] : left[by + i];
            predict_subblock(o, ys, mb->split.modes[b], t, l);
            if (!mb->skip)
                add_residue(o, ys, coeffs + b * 16, d->eob[b]);
        }
    } else {
        predict_block(y, ys, mb->y_mode, 16, above, left, r > 0, c > 0);
    }
    uint8_t uabove_buf[9], vabove_buf[9], uleft[8], vleft[8];
    intra_edges(u, uvs, r, c, d->mb_cols, 8, false, uabove_buf + 1, uleft);
    intra_edges(v, uvs, r, c, d->mb_cols, 8, false, vabove_buf + 1, vleft);
    predict_block(u, uvs, mb->uv_mode, 8, uabove_buf + 1, uleft, r > 0, c > 0);
    predict_block(v, uvs, mb->uv_mode, 8, vabove_buf + 1, vleft, r > 0, c > 0);
}

// ---------------------------------------------------------------------------
// Inter prediction (18)

typedef struct McSource {
    const uint8_t *plane;
    int stride, width, height, border;
} McSource;

#ifndef __SSE2__
static void sixtap_h(uint8_t *dst, int ds, const uint8_t *src, int ss, int w, int h, const int16_t *f)
{
    for (int y = 0; y < h; y++, dst += ds, src += ss)
        for (int x = 0; x < w; x++) {
            const uint8_t *p = src + x;
            int v = p[-2] * f[0] + p[-1] * f[1] + p[0] * f[2] + p[1] * f[3] + p[2] * f[4] + p[3] * f[5] + 64;
            dst[x] = clamp255(v >> 7);
        }
}

static void sixtap_v(uint8_t *dst, int ds, const uint8_t *src, int ss, int w, int h, const int16_t *f)
{
    for (int y = 0; y < h; y++, dst += ds, src += ss)
        for (int x = 0; x < w; x++) {
            const uint8_t *p = src + x;
            int v = p[-2 * ss] * f[0] + p[-ss] * f[1] + p[0] * f[2] + p[ss] * f[3] + p[2 * ss] * f[4] +
                    p[3 * ss] * f[5] + 64;
            dst[x] = clamp255(v >> 7);
        }
}
#endif

#ifdef __SSE2__
// Six-tap filtering of 16, 8 or 4 pixels a row: the taps apply to the
// pixels at -2..3 times `step` (1 across, the stride down). The negative
// taps are added first, so 16-bit saturation can only happen to sums that
// clamp to 255 anyway. 8 and 4 pixel rows read a few bytes past what they use.
static void sixtap_sse2(uint8_t *dst, int ds, const uint8_t *src, int ss, int step, int w, int h, const int16_t *f)
{
    const __m128i zero = _mm_setzero_si128(), r64 = _mm_set1_epi16(64);
    const __m128i t0 = _mm_set1_epi16(f[0]), t1 = _mm_set1_epi16(f[1]), t2 = _mm_set1_epi16(f[2]);
    const __m128i t3 = _mm_set1_epi16(f[3]), t4 = _mm_set1_epi16(f[4]), t5 = _mm_set1_epi16(f[5]);
    for (int y = 0; y < h; y++, dst += ds, src += ss) {
        __m128i s[6], res[2];
        for (int k = 0; k < 6; k++)
            s[k] = w == 16 ? _mm_loadu_si128((const __m128i *)(src + (k - 2) * step))
                           : _mm_loadl_epi64((const __m128i *)(src + (k - 2) * step));
        for (int half = 0; half < (w == 16 ? 2 : 1); half++) {
            __m128i v[6];
            for (int k = 0; k < 6; k++)
                v[k] = half ? _mm_unpackhi_epi8(s[k], zero) : _mm_unpacklo_epi8(s[k], zero);
            __m128i sum = _mm_add_epi16(_mm_mullo_epi16(v[1], t1), _mm_mullo_epi16(v[4], t4));
            sum = _mm_adds_epi16(sum, _mm_mullo_epi16(v[0], t0));
            sum = _mm_adds_epi16(sum, _mm_mullo_epi16(v[5], t5));
            sum = _mm_adds_epi16(sum, _mm_mullo_epi16(v[2], t2));
            sum = _mm_adds_epi16(sum, _mm_mullo_epi16(v[3], t3));
            res[half] = _mm_srai_epi16(_mm_adds_epi16(sum, r64), 7);
        }
        __m128i out = _mm_packus_epi16(res[0], w == 16 ? res[1] : zero);
        if (w == 16)
            _mm_storeu_si128((__m128i *)dst, out);
        else if (w == 8)
            _mm_storel_epi64((__m128i *)dst, out);
        else
            *(uint32_t *)dst = (uint32_t)_mm_cvtsi128_si32(out);
    }
}
#endif

static void bilinear_h(uint8_t *dst, int ds, const uint8_t *src, int ss, int w, int h, int fx)
{
    int f0 = 128 - 16 * fx, f1 = 16 * fx;
    for (int y = 0; y < h; y++, dst += ds, src += ss)
        for (int x = 0; x < w; x++)
            dst[x] = (uint8_t)((src[x] * f0 + src[x + 1] * f1 + 64) >> 7);
}

static void bilinear_v(uint8_t *dst, int ds, const uint8_t *src, int ss, int w, int h, int fy)
{
    int f0 = 128 - 16 * fy, f1 = 16 * fy;
    for (int y = 0; y < h; y++, dst += ds, src += ss)
        for (int x = 0; x < w; x++)
            dst[x] = (uint8_t)((src[x] * f0 + src[x + ss] * f1 + 64) >> 7);
}

// Predict a w x h block at (x, y) of the plane from the reference, moved by
// mv (eighth pixels of this plane).
static void mc_block(const Vp8Decoder *d, uint8_t *dst, int ds, const McSource *ref, int x, int y, int w, int h, Mv mv)
{
    int fx = mv.d.x & 7, fy = mv.d.y & 7;
    x += mv.d.x >> 3;
    y += mv.d.y >> 3;
    const uint8_t *src = ref->plane + (ptrdiff_t)y * ref->stride + x;
    int ss = ref->stride;
    uint8_t emul[21 * 21];
    if (x - 2 < -ref->border || y - 2 < -ref->border || x + w + 3 > ref->width + ref->border
        || y + h + 3 > ref->height + ref->border) {
        // Far outside the picture: replicate its edges into a scratch block.
        for (int j = 0; j < h + 5; j++) {
            int sy = y - 2 + j;
            sy = sy < 0 ? 0 : sy >= ref->height ? ref->height - 1 : sy;
            for (int i = 0; i < w + 5; i++) {
                int sx = x - 2 + i;
                sx = sx < 0 ? 0 : sx >= ref->width ? ref->width - 1 : sx;
                emul[j * 21 + i] = ref->plane[(ptrdiff_t)sy * ref->stride + sx];
            }
        }
        src = emul + 2 * 21 + 2;
        ss = 21;
    }
    if (!(fx | fy)) {
        for (int j = 0; j < h; j++)
            memcpy(dst + j * ds, src + j * ss, (size_t)w);
        return;
    }
    uint8_t tmp[21 * 16 + 16]; // filters read a little past the rows they use
    if (d->version == 0) { // six-tap
#ifdef __SSE2__
        if (!fy) {
            sixtap_sse2(dst, ds, src, ss, 1, w, h, sixtap_filters[fx]);
        } else if (!fx) {
            sixtap_sse2(dst, ds, src, ss, ss, w, h, sixtap_filters[fy]);
        } else {
            sixtap_sse2(tmp, 16, src - 2 * ss, ss, 1, w, h + 5, sixtap_filters[fx]);
            sixtap_sse2(dst, ds, tmp + 2 * 16, 16, 16, w, h, sixtap_filters[fy]);
        }
#else
        if (!fy) {
            sixtap_h(dst, ds, src, ss, w, h, sixtap_filters[fx]);
        } else if (!fx) {
            sixtap_v(dst, ds, src, ss, w, h, sixtap_filters[fy]);
        } else {
            sixtap_h(tmp, 16, src - 2 * ss, ss, w, h + 5, sixtap_filters[fx]);
            sixtap_v(dst, ds, tmp + 2 * 16, 16, w, h, sixtap_filters[fy]);
        }
#endif
    } else { // bilinear
        if (!fy) {
            bilinear_h(dst, ds, src, ss, w, h, fx);
        } else if (!fx) {
            bilinear_v(dst, ds, src, ss, w, h, fy);
        } else {
            bilinear_h(tmp, 16, src, ss, w, h + 1, fx);
            bilinear_v(dst, ds, tmp, 16, w, h, fy);
        }
    }
}

// The chroma vector of a whole-macroblock vector: half of it, rounded away from zero.
static Mv chroma_mv(Mv mv, bool full_pixel)
{
    Mv m;
    m.d.x = (int16_t)((mv.d.x + 1 + (mv.d.x >> 31) * 2) / 2);
    m.d.y = (int16_t)((mv.d.y + 1 + (mv.d.y >> 31) * 2) / 2);
    if (full_pixel) {
        m.d.x = (int16_t)(m.d.x & ~7);
        m.d.y = (int16_t)(m.d.y & ~7);
    }
    return m;
}

// A chroma 4x4 block's vector: the average of its four luma subblocks' vectors.
static Mv chroma_split_mv(const MbInfo *mb, int b, bool full_pixel)
{
    int x = mb->split.mvs[b].d.x + mb->split.mvs[b + 1].d.x + mb->split.mvs[b + 4].d.x + mb->split.mvs[b + 5].d.x;
    int y = mb->split.mvs[b].d.y + mb->split.mvs[b + 1].d.y + mb->split.mvs[b + 4].d.y + mb->split.mvs[b + 5].d.y;
    Mv m;
    m.d.x = (int16_t)((x < 0 ? x - 4 : x + 4) / 8);
    m.d.y = (int16_t)((y < 0 ? y - 4 : y + 4) / 8);
    if (full_pixel) {
        m.d.x = (int16_t)(m.d.x & ~7);
        m.d.y = (int16_t)(m.d.y & ~7);
    }
    return m;
}

static void reconstruct_inter(Vp8Decoder *d, MbInfo *mb, uint8_t *y, uint8_t *u, uint8_t *v, int r, int c)
{
    const Frame *ref = d->ref[mb->ref], *cur = d->ref[CURRENT];
    int w = d->mb_cols * 16, h = d->mb_rows * 16, px = c * 16, py = r * 16;
    McSource src[3] = {
        { ref->plane[0], ref->stride[0], w, h, BORDER },
        { ref->plane[1], ref->stride[1], w / 2, h / 2, BORDER / 2 },
        { ref->plane[2], ref->stride[2], w / 2, h / 2, BORDER / 2 },
    };
    int ys = cur->stride[0], uvs = cur->stride[1];
    bool full_pixel = d->version == 3;
    if (mb->y_mode != SPLITMV) {
        mc_block(d, y, ys, &src[0], px, py, 16, 16, mb->mv);
        Mv cm = chroma_mv(mb->mv, full_pixel);
        mc_block(d, u, uvs, &src[1], px / 2, py / 2, 8, 8, cm);
        mc_block(d, v, uvs, &src[2], px / 2, py / 2, 8, 8, cm);
        return;
    }
    for (int b = 0; b < 16; b++) {
        int bx = (b & 3) * 4, by = (b >> 2) * 4;
        mc_block(d, y + by * ys + bx, ys, &src[0], px + bx, py + by, 4, 4, mb->split.mvs[b]);
    }
    static const int first[4] = { 0, 2, 8, 10 };
    for (int b = 0; b < 4; b++) {
        int bx = (b & 1) * 4, by = (b >> 1) * 4;
        Mv cm = chroma_split_mv(mb, first[b], full_pixel);
        mc_block(d, u + by * uvs + bx, uvs, &src[1], px / 2 + bx, py / 2 + by, 4, 4, cm);
        mc_block(d, v + by * uvs + bx, uvs, &src[2], px / 2 + bx, py / 2 + by, 4, 4, cm);
    }
}

// The residue of a macroblock that isn't B_PRED (whose subblocks add their
// own as they're predicted).
static void add_mb_residue(Vp8Decoder *d, const MbInfo *mb, uint8_t *y, uint8_t *u, uint8_t *v)
{
    const Frame *f = d->ref[CURRENT];
    int ys = f->stride[0], uvs = f->stride[1];
    int16_t *coeffs = d->coeffs;
    if (mb->y_mode != SPLITMV) { // the Y2 block carries the luma DCs
        int16_t dc[16];
        if (d->eob[24] > 1) {
            inverse_walsh(coeffs + 24 * 16, dc);
        } else {
            int16_t v0 = (int16_t)((coeffs[24 * 16] + 3) >> 3);
            for (int i = 0; i < 16; i++)
                dc[i] = v0;
        }
        memset(coeffs + 24 * 16, 0, 16 * sizeof(*coeffs));
        for (int i = 0; i < 16; i++)
            coeffs[i * 16] = dc[i];
    }
    for (int b = 0; b < 16; b++)
        add_residue(y + (b >> 2) * 4 * ys + (b & 3) * 4, ys, coeffs + b * 16, d->eob[b]);
    for (int b = 0; b < 4; b++) {
        int off = (b >> 1) * 4 * uvs + (b & 1) * 4;
        add_residue(u + off, uvs, coeffs + (16 + b) * 16, d->eob[16 + b]);
        add_residue(v + off, uvs, coeffs + (20 + b) * 16, d->eob[20 + b]);
    }
}

// ---------------------------------------------------------------------------
// Loop filter (15)

static inline int abs_i(int x)
{
    return x < 0 ? -x : x;
}

static inline int sat8(int x)
{
    return x < -128 ? -128 : x > 127 ? 127 : x;
}

// The common adjustment of p0/q0 (and p1/q1 unless the outer taps were used) (15.2, 15.3).
static inline void filter_common(uint8_t *px, int step, bool outer)
{
    int p1 = px[-2 * step], p0 = px[-step], q0 = px[0], q1 = px[step];
    int a = 3 * (q0 - p0);
    if (outer)
        a += sat8(p1 - q1);
    a = sat8(a);
    int f1 = (a + 4 > 127 ? 127 : a + 4) >> 3, f2 = (a + 3 > 127 ? 127 : a + 3) >> 3;
    px[-step] = clamp255(p0 + f2);
    px[0] = clamp255(q0 - f1);
    if (!outer) {
        a = (f1 + 1) >> 1;
        px[-2 * step] = clamp255(p1 + a);
        px[step] = clamp255(q1 - a);
    }
}

static inline bool simple_threshold(const uint8_t *px, int step, int limit)
{
    return abs_i(px[-step] - px[0]) * 2 + (abs_i(px[-2 * step] - px[step]) >> 1) <= limit;
}

static void filter_simple_edge(uint8_t *px, int step, int along, int limit)
{
    for (int k = 0; k < 16; k++, px += along)
        if (simple_threshold(px, step, limit))
            filter_common(px, step, true);
}

#ifdef __SSE2__
// The normal filter on 16 positions along an edge at once: v holds the
// pixels across it (p3, p2, p1, p0 | q0, q1, q2, q3), 16 lanes each, and
// receives the filtered ones. `limit` is twice the edge limit plus the
// interior limit. The arithmetic is the scalar filter's, in 16-bit lanes.
static void filter_lanes(__m128i *v, int limit, int interior, int hev_threshold, bool mb_edge)
{
    const __m128i zero = _mm_setzero_si128();
    __m128i p3 = v[0], p2 = v[1], p1 = v[2], p0 = v[3], q0 = v[4], q1 = v[5], q2 = v[6], q3 = v[7];
#define ABSD(a, b) _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a))
    __m128i inner = _mm_max_epu8(ABSD(p1, p0), ABSD(q1, q0));
    __m128i m = _mm_max_epu8(_mm_max_epu8(ABSD(p3, p2), ABSD(p2, p1)), _mm_max_epu8(ABSD(q3, q2), ABSD(q2, q1)));
    m = _mm_max_epu8(m, inner);
    __m128i edge = ABSD(p0, q0), half = _mm_srli_epi16(_mm_and_si128(ABSD(p1, q1), _mm_set1_epi8((char)0xfe)), 1);
    edge = _mm_adds_epu8(_mm_adds_epu8(edge, edge), half); // saturating at 255 is above any limit
#undef ABSD
    __m128i on = _mm_and_si128(_mm_cmpeq_epi8(_mm_subs_epu8(m, _mm_set1_epi8((char)interior)), zero),
                               _mm_cmpeq_epi8(_mm_subs_epu8(edge, _mm_set1_epi8((char)limit)), zero));
    if (!_mm_movemask_epi8(on))
        return;
    __m128i hev = _mm_xor_si128(_mm_cmpeq_epi8(_mm_subs_epu8(inner, _mm_set1_epi8((char)hev_threshold)), zero),
                                _mm_set1_epi8(-1));
    const __m128i c127 = _mm_set1_epi16(127), cm128 = _mm_set1_epi16(-128);
    __m128i out[6][2]; // p2 p1 p0 q0 q1 q2, low and high lanes
    for (int h = 0; h < 2; h++) {
#define WIDEN(x) (h ? _mm_unpackhi_epi8(x, zero) : _mm_unpacklo_epi8(x, zero))
#define SAT8(x) _mm_max_epi16(_mm_min_epi16(x, c127), cm128)
        __m128i P2 = WIDEN(p2), P1 = WIDEN(p1), P0 = WIDEN(p0), Q0 = WIDEN(q0), Q1 = WIDEN(q1), Q2 = WIDEN(q2);
        __m128i H = h ? _mm_unpackhi_epi8(hev, hev) : _mm_unpacklo_epi8(hev, hev); // all ones where variance is high
        __m128i pq = SAT8(_mm_sub_epi16(P1, Q1)), d = _mm_sub_epi16(Q0, P0);
        __m128i d3 = _mm_add_epi16(_mm_add_epi16(d, d), d);
        // The common adjustment, with the outer taps where the variance is high
        __m128i a = SAT8(_mm_add_epi16(d3, _mm_and_si128(pq, H)));
        __m128i f1 = _mm_srai_epi16(_mm_min_epi16(_mm_add_epi16(a, _mm_set1_epi16(4)), c127), 3);
        __m128i f2 = _mm_srai_epi16(_mm_min_epi16(_mm_add_epi16(a, _mm_set1_epi16(3)), c127), 3);
        __m128i np0 = _mm_add_epi16(P0, f2), nq0 = _mm_sub_epi16(Q0, f1), np1 = P1, nq1 = Q1, np2 = P2, nq2 = Q2;
        if (!mb_edge) { // a subblock edge moves p1 and q1 too where the variance is low
            __m128i a2 = _mm_andnot_si128(H, _mm_srai_epi16(_mm_add_epi16(f1, _mm_set1_epi16(1)), 1));
            np1 = _mm_add_epi16(P1, a2);
            nq1 = _mm_sub_epi16(Q1, a2);
        } else { // a macroblock edge gets the wider filter where the variance is low
            __m128i w = SAT8(_mm_add_epi16(pq, d3)), c63 = _mm_set1_epi16(63);
            __m128i a27 = _mm_srai_epi16(_mm_add_epi16(_mm_mullo_epi16(w, _mm_set1_epi16(27)), c63), 7);
            __m128i a18 = _mm_srai_epi16(_mm_add_epi16(_mm_mullo_epi16(w, _mm_set1_epi16(18)), c63), 7);
            __m128i a9 = _mm_srai_epi16(_mm_add_epi16(_mm_mullo_epi16(w, _mm_set1_epi16(9)), c63), 7);
            np0 = _mm_or_si128(_mm_and_si128(H, np0), _mm_andnot_si128(H, _mm_add_epi16(P0, a27)));
            nq0 = _mm_or_si128(_mm_and_si128(H, nq0), _mm_andnot_si128(H, _mm_sub_epi16(Q0, a27)));
            np1 = _mm_add_epi16(P1, _mm_andnot_si128(H, a18));
            nq1 = _mm_sub_epi16(Q1, _mm_andnot_si128(H, a18));
            np2 = _mm_add_epi16(P2, _mm_andnot_si128(H, a9));
            nq2 = _mm_sub_epi16(Q2, _mm_andnot_si128(H, a9));
        }
#undef WIDEN
#undef SAT8
        out[0][h] = np2, out[1][h] = np1, out[2][h] = np0, out[3][h] = nq0, out[4][h] = nq1, out[5][h] = nq2;
    }
    for (int k = 0; k < 6; k++) { // back to bytes (clamped to 0..255), where the filter applies
        __m128i n = _mm_packus_epi16(out[k][0], out[k][1]);
        v[k + 1] = _mm_or_si128(_mm_and_si128(on, n), _mm_andnot_si128(on, v[k + 1]));
    }
}

// A horizontal edge: 16 luma pixels from px, the edge just above its row.
static void edge_h16(uint8_t *px, int s, int limit, int interior, int hev, bool mb_edge)
{
    __m128i v[8];
    for (int k = 0; k < 8; k++)
        v[k] = _mm_loadu_si128((const __m128i *)(px + (k - 4) * s));
    filter_lanes(v, limit, interior, hev, mb_edge);
    for (int k = 1; k < 7; k++)
        _mm_storeu_si128((__m128i *)(px + (k - 4) * s), v[k]);
}

// The same for 8 U and 8 V pixels side by side.
static void edge_h8x2(uint8_t *u, uint8_t *v_, int s, int limit, int interior, int hev, bool mb_edge)
{
    __m128i v[8];
    for (int k = 0; k < 8; k++)
        v[k] = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(u + (k - 4) * s)),
                                  _mm_loadl_epi64((const __m128i *)(v_ + (k - 4) * s)));
    filter_lanes(v, limit, interior, hev, mb_edge);
    for (int k = 1; k < 7; k++) {
        _mm_storel_epi64((__m128i *)(u + (k - 4) * s), v[k]);
        _mm_storel_epi64((__m128i *)(v_ + (k - 4) * s), _mm_srli_si128(v[k], 8));
    }
}

// A vertical edge along 16 rows, each pointer at the pixel right of it:
// transpose the 8 columns around the edge into lanes and back.
static void edge_v16(uint8_t *const rows[16], int limit, int interior, int hev, bool mb_edge)
{
    __m128i a[8], b[8], c[8], v[8];
    for (int i = 0; i < 8; i++)
        a[i] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(rows[2 * i] - 4)),
                                 _mm_loadl_epi64((const __m128i *)(rows[2 * i + 1] - 4)));
    for (int i = 0; i < 4; i++) {
        b[2 * i] = _mm_unpacklo_epi16(a[2 * i], a[2 * i + 1]);     // columns 0-3 of 4 rows
        b[2 * i + 1] = _mm_unpackhi_epi16(a[2 * i], a[2 * i + 1]); // columns 4-7
    }
    for (int i = 0; i < 2; i++) {
        c[4 * i + 0] = _mm_unpacklo_epi32(b[4 * i], b[4 * i + 2]); // columns 0, 1 of 8 rows
        c[4 * i + 1] = _mm_unpackhi_epi32(b[4 * i], b[4 * i + 2]); // 2, 3
        c[4 * i + 2] = _mm_unpacklo_epi32(b[4 * i + 1], b[4 * i + 3]); // 4, 5
        c[4 * i + 3] = _mm_unpackhi_epi32(b[4 * i + 1], b[4 * i + 3]); // 6, 7
    }
    for (int i = 0; i < 4; i++) {
        v[2 * i] = _mm_unpacklo_epi64(c[i], c[4 + i]);
        v[2 * i + 1] = _mm_unpackhi_epi64(c[i], c[4 + i]);
    }
    filter_lanes(v, limit, interior, hev, mb_edge);
    for (int h = 0; h < 2; h++) { // rows 0-7 from the low halves, 8-15 from the high ones
        for (int i = 0; i < 4; i++)
            a[i] = h ? _mm_unpackhi_epi8(v[2 * i], v[2 * i + 1]) : _mm_unpacklo_epi8(v[2 * i], v[2 * i + 1]);
        b[0] = _mm_unpacklo_epi16(a[0], a[1]), b[1] = _mm_unpackhi_epi16(a[0], a[1]);
        b[2] = _mm_unpacklo_epi16(a[2], a[3]), b[3] = _mm_unpackhi_epi16(a[2], a[3]);
        c[0] = _mm_unpacklo_epi32(b[0], b[2]), c[1] = _mm_unpackhi_epi32(b[0], b[2]);
        c[2] = _mm_unpacklo_epi32(b[1], b[3]), c[3] = _mm_unpackhi_epi32(b[1], b[3]);
        for (int i = 0; i < 4; i++) {
            _mm_storel_epi64((__m128i *)(rows[8 * h + 2 * i] - 4), c[i]);
            _mm_storel_epi64((__m128i *)(rows[8 * h + 2 * i + 1] - 4), _mm_srli_si128(c[i], 8));
        }
    }
}
#else
static inline bool normal_threshold(const uint8_t *px, int step, int e, int i)
{
    int p3 = px[-4 * step], p2 = px[-3 * step], p1 = px[-2 * step], p0 = px[-step];
    int q0 = px[0], q1 = px[step], q2 = px[2 * step], q3 = px[3 * step];
    return abs_i(p0 - q0) * 2 + (abs_i(p1 - q1) >> 1) <= 2 * e + i && abs_i(p3 - p2) <= i && abs_i(p2 - p1) <= i
        && abs_i(p1 - p0) <= i && abs_i(q3 - q2) <= i && abs_i(q2 - q1) <= i && abs_i(q1 - q0) <= i;
}

static inline bool high_edge_variance(const uint8_t *px, int step, int t)
{
    return abs_i(px[-2 * step] - px[-step]) > t || abs_i(px[step] - px[0]) > t;
}

// A macroblock edge: n pixels along it, `step` across it, `along` between them.
static void filter_mb_edge(uint8_t *px, int step, int along, int n, int e, int i, int hev)
{
    for (int k = 0; k < n; k++, px += along) {
        if (!normal_threshold(px, step, e, i))
            continue;
        if (high_edge_variance(px, step, hev)) {
            filter_common(px, step, true);
            continue;
        }
        int p2 = px[-3 * step], p1 = px[-2 * step], p0 = px[-step];
        int q0 = px[0], q1 = px[step], q2 = px[2 * step];
        int w = sat8(sat8(p1 - q1) + 3 * (q0 - p0));
        int a = (27 * w + 63) >> 7;
        px[-step] = clamp255(p0 + a);
        px[0] = clamp255(q0 - a);
        a = (18 * w + 63) >> 7;
        px[-2 * step] = clamp255(p1 + a);
        px[step] = clamp255(q1 - a);
        a = (9 * w + 63) >> 7;
        px[-3 * step] = clamp255(p2 + a);
        px[2 * step] = clamp255(q2 - a);
    }
}

static void filter_subblock_edge(uint8_t *px, int step, int along, int n, int e, int i, int hev)
{
    for (int k = 0; k < n; k++, px += along)
        if (normal_threshold(px, step, e, i))
            filter_common(px, step, high_edge_variance(px, step, hev));
}
#endif

// A macroblock's filter level after segment and mode/reference adjustments (9.3, 9.6, 15.1).
static int filter_level(const Vp8Decoder *d, const MbInfo *mb)
{
    int level = d->lf.level;
    if (d->seg.enabled) {
        level = d->seg.abs ? d->seg.lf[mb->segment] : level + d->seg.lf[mb->segment];
        level = level < 0 ? 0 : level > 63 ? 63 : level;
    }
    if (d->lf.delta_enabled) {
        level += d->lf.ref_delta[mb->ref];
        if (mb->ref == CURRENT) {
            if (mb->y_mode == B_PRED)
                level += d->lf.mode_delta[0];
        } else if (mb->y_mode == ZEROMV) {
            level += d->lf.mode_delta[1];
        } else if (mb->y_mode == SPLITMV) {
            level += d->lf.mode_delta[3];
        } else {
            level += d->lf.mode_delta[2];
        }
    }
    return level < 0 ? 0 : level > 63 ? 63 : level;
}

static void filter_row(Vp8Decoder *d, int r)
{
    Frame *f = d->ref[CURRENT];
    int ys = f->stride[0], uvs = f->stride[1];
    for (int c = 0; c < d->mb_cols; c++) {
        const MbInfo *mb = mb_at(d, r, c);
        int level = filter_level(d, mb);
        if (!level)
            continue;
        int interior = level;
        if (d->lf.sharpness) {
            interior >>= d->lf.sharpness > 4 ? 2 : 1;
            if (interior > 9 - d->lf.sharpness)
                interior = 9 - d->lf.sharpness;
        }
        if (interior < 1)
            interior = 1;
        int hev = (level >= 15) + (level >= 40) + (level >= 20 && !d->key);
        bool inner = mb->coded || mb->y_mode == SPLITMV || mb->y_mode == B_PRED;
        uint8_t *y = f->plane[0] + (size_t)r * 16 * ys + c * 16;
        uint8_t *u = f->plane[1] + (size_t)r * 8 * uvs + c * 8, *v = f->plane[2] + (size_t)r * 8 * uvs + c * 8;
        if (d->lf.simple) {
            int mb_limit = (level + 2) * 2 + interior, b_limit = level * 2 + interior;
            if (c)
                filter_simple_edge(y, 1, ys, mb_limit);
            if (inner)
                for (int x = 4; x < 16; x += 4)
                    filter_simple_edge(y + x, 1, ys, b_limit);
            if (r)
                filter_simple_edge(y, ys, 1, mb_limit);
            if (inner)
                for (int k = 4; k < 16; k += 4)
                    filter_simple_edge(y + k * ys, ys, 1, b_limit);
            continue;
        }
#ifdef __SSE2__
        int mb_limit = (level + 2) * 2 + interior, b_limit = level * 2 + interior;
        uint8_t *rows[16], *uv_rows[16];
        for (int i = 0; i < 16; i++) {
            rows[i] = y + i * ys;
            uv_rows[i] = i < 8 ? u + i * uvs : v + (i - 8) * uvs;
        }
        if (c) {
            edge_v16(rows, mb_limit, interior, hev, true);
            edge_v16(uv_rows, mb_limit, interior, hev, true);
        }
        if (inner) {
            uint8_t *at[16];
            for (int x = 4; x < 16; x += 4) {
                for (int i = 0; i < 16; i++)
                    at[i] = rows[i] + x;
                edge_v16(at, b_limit, interior, hev, false);
            }
            for (int i = 0; i < 16; i++)
                at[i] = uv_rows[i] + 4;
            edge_v16(at, b_limit, interior, hev, false);
        }
        if (r) {
            edge_h16(y, ys, mb_limit, interior, hev, true);
            edge_h8x2(u, v, uvs, mb_limit, interior, hev, true);
        }
        if (inner) {
            for (int k = 4; k < 16; k += 4)
                edge_h16(y + k * ys, ys, b_limit, interior, hev, false);
            edge_h8x2(u + 4 * uvs, v + 4 * uvs, uvs, b_limit, interior, hev, false);
        }
#else
        if (c) {
            filter_mb_edge(y, 1, ys, 16, level + 2, interior, hev);
            filter_mb_edge(u, 1, uvs, 8, level + 2, interior, hev);
            filter_mb_edge(v, 1, uvs, 8, level + 2, interior, hev);
        }
        if (inner) {
            for (int x = 4; x < 16; x += 4)
                filter_subblock_edge(y + x, 1, ys, 16, level, interior, hev);
            filter_subblock_edge(u + 4, 1, uvs, 8, level, interior, hev);
            filter_subblock_edge(v + 4, 1, uvs, 8, level, interior, hev);
        }
        if (r) {
            filter_mb_edge(y, ys, 1, 16, level + 2, interior, hev);
            filter_mb_edge(u, uvs, 1, 8, level + 2, interior, hev);
            filter_mb_edge(v, uvs, 1, 8, level + 2, interior, hev);
        }
        if (inner) {
            for (int k = 4; k < 16; k += 4)
                filter_subblock_edge(y + k * ys, ys, 1, 16, level, interior, hev);
            filter_subblock_edge(u + 4 * uvs, uvs, 1, 8, level, interior, hev);
            filter_subblock_edge(v + 4 * uvs, uvs, 1, 8, level, interior, hev);
        }
#endif
    }
}

// ---------------------------------------------------------------------------
// Frames

bool vp8_key_frame_size(const uint8_t *data, size_t size, int *width, int *height)
{
    if (size < 10 || (data[0] & 1) || data[3] != 0x9d || data[4] != 0x01 || data[5] != 0x2a)
        return false;
    *width = (data[6] | data[7] << 8) & 0x3fff;
    *height = (data[8] | data[9] << 8) & 0x3fff;
    return *width && *height;
}

static void decode_macroblocks(Vp8Decoder *d, BoolDecoder *b)
{
    Frame *f = d->ref[CURRENT];
    int ys = f->stride[0], uvs = f->stride[1];
    memset(d->above_ctx, 0, (size_t)d->mb_cols * sizeof(*d->above_ctx));
    for (int r = 0; r < d->mb_rows; r++) {
        BoolDecoder *tb = &d->parts[r & (d->part_count - 1)];
        uint8_t left[9] = { 0 };
        for (int c = 0; c < d->mb_cols; c++) {
            MbInfo *mb = mb_at(d, r, c);
            read_modes(d, b, mb, r, c);
            d->stats.modes[mb->y_mode]++;
            if (mb->ref == GOLDEN)
                d->stats.golden++;
            else if (mb->ref == ALTREF)
                d->stats.altref++;
            if (mb->y_mode == B_PRED)
                for (int i = 0; i < 16; i++)
                    d->stats.bmodes[mb->split.modes[i]]++;
            bool has_y2 = mb->y_mode != B_PRED && mb->y_mode != SPLITMV;
            uint8_t *above = d->above_ctx[c];
            if (!mb->skip) {
                mb->coded = read_tokens(d, tb, left, above, mb);
            } else { // no coefficients: the contexts read as empty
                memset(left, 0, 8);
                memset(above, 0, 8);
                if (has_y2)
                    left[8] = above[8] = 0;
                mb->coded = 0;
            }
            uint8_t *y = f->plane[0] + (size_t)r * 16 * ys + c * 16;
            uint8_t *u = f->plane[1] + (size_t)r * 8 * uvs + c * 8, *v = f->plane[2] + (size_t)r * 8 * uvs + c * 8;
            if (mb->ref == CURRENT)
                reconstruct_intra(d, mb, y, u, v, r, c);
            else
                reconstruct_inter(d, mb, y, u, v, r, c);
            if (!mb->skip) {
                if (mb->y_mode != B_PRED)
                    add_mb_residue(d, mb, y, u, v);
                else
                    for (int i = 0; i < 4; i++) {
                        int off = (i >> 1) * 4 * uvs + (i & 1) * 4;
                        add_residue(u + off, uvs, d->coeffs + (16 + i) * 16, d->eob[16 + i]);
                        add_residue(v + off, uvs, d->coeffs + (20 + i) * 16, d->eob[20 + i]);
                    }
            }
        }
        if (d->lf.level && r)
            filter_row(d, r - 1);
    }
    if (d->lf.level)
        filter_row(d, d->mb_rows - 1);
}

Vp8Result vp8_decode(Vp8Decoder *d, const uint8_t *data, size_t size, Vp8Image *out)
{
    if (size < 3)
        return VP8_BAD;
    uint32_t raw = (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16;
    bool key = !(raw & 1), shown = (raw >> 4) & 1;
    int version = (raw >> 1) & 7;
    uint32_t part0 = raw >> 5;
    if (version > 3)
        return VP8_BAD;
    if (!key && !d->have_key)
        return VP8_SKIPPED;
    size_t pos = 3;
    if (key) {
        int w, h;
        if (!vp8_key_frame_size(data, size, &w, &h))
            return VP8_BAD;
        pos = 10;
        if (w != d->width || h != d->height || !d->mb_mem) {
            frames_free(d);
            d->width = w;
            d->height = h;
            d->mb_cols = (w + 15) / 16;
            d->mb_rows = (h + 15) / 16;
            if (!frames_alloc(d)) {
                frames_free(d);
                d->width = d->height = 0;
                return VP8_BAD;
            }
        }
    }
    if (part0 > size - pos)
        return VP8_BAD;
    d->key = key;
    d->version = version;

    BoolDecoder b;
    bool_init(&b, data + pos, part0);
    if (key) {
        bool_get(&b, 128); // colour space: always YUV
        bool_get(&b, 128); // clamping type: we always clamp
    }
    read_segmentation(d, &b);
    read_loop_filter(d, &b);

    // Token partitions: their sizes (3 bytes each but the last), then their data
    d->part_count = 1 << bool_uint(&b, 2);
    size_t at = pos + part0, sizes = 3 * (size_t)(d->part_count - 1);
    if (sizes > size - at)
        return VP8_BAD;
    size_t data_at = at + sizes;
    for (int i = 0; i < d->part_count; i++) {
        size_t n = size - data_at;
        if (i < d->part_count - 1) {
            const uint8_t *s = data + at + 3 * (size_t)i;
            size_t len = (size_t)s[0] | (size_t)s[1] << 8 | (size_t)s[2] << 16;
            if (len > n)
                return VP8_BAD;
            n = len;
        }
        bool_init(&d->parts[i], data + data_at, n);
        data_at += n;
    }

    d->q.index = bool_uint(&b, 7);
    d->q.y1_dc = bool_maybe_int(&b, 4);
    d->q.y2_dc = bool_maybe_int(&b, 4);
    d->q.y2_ac = bool_maybe_int(&b, 4);
    d->q.uv_dc = bool_maybe_int(&b, 4);
    d->q.uv_ac = bool_maybe_int(&b, 4);

    d->copy_gf = d->copy_arf = 0;
    if (key) {
        d->refresh_gf = d->refresh_arf = d->refresh_last = true;
        d->sign_bias[GOLDEN] = d->sign_bias[ALTREF] = false;
    } else {
        d->refresh_gf = bool_get(&b, 128);
        d->refresh_arf = bool_get(&b, 128);
        if (!d->refresh_gf)
            d->copy_gf = bool_uint(&b, 2);
        if (!d->refresh_arf)
            d->copy_arf = bool_uint(&b, 2);
        d->sign_bias[GOLDEN] = bool_get(&b, 128);
        d->sign_bias[ALTREF] = bool_get(&b, 128);
    }
    d->refresh_entropy = bool_get(&b, 128);
    if (!key)
        d->refresh_last = bool_get(&b, 128);

    if (key) { // key frames start from the default probabilities
        memcpy(d->probs.coeff, vp8_default_coeff_probs, sizeof(d->probs.coeff));
        memcpy(d->probs.mv, vp8_default_mv_probs, sizeof(d->probs.mv));
        memcpy(d->probs.ymode, default_ymode_probs, sizeof(d->probs.ymode));
        memcpy(d->probs.uvmode, default_uvmode_probs, sizeof(d->probs.uvmode));
    }
    if (!d->refresh_entropy) // this frame's updates are for it alone
        d->saved = d->probs;
    read_probabilities(d, &b);
    setup_dequant(d);

    d->stats.frames++;
    d->stats.keys += key;
    d->stats.hidden += !shown;
    d->stats.segmented += d->seg.enabled;
    d->stats.simple_lf += d->lf.simple;
    d->stats.sharp += d->lf.sharpness > 0;
    d->stats.deltas += d->lf.delta_enabled;
    d->stats.sign_bias += d->sign_bias[GOLDEN] || d->sign_bias[ALTREF];
    d->stats.no_refresh += !d->refresh_entropy;
    d->stats.max_parts = RT_MAX(d->stats.max_parts, d->part_count);
    d->stats.max_version = RT_MAX(d->stats.max_version, version);

    // Decode into a buffer no reference holds.
    Frame *cur = NULL;
    for (int i = 0; i < 4 && !cur; i++)
        if (!d->frames[i].refs)
            cur = &d->frames[i];
    d->ref[CURRENT] = cur;
    decode_macroblocks(d, &b);
    extend_borders(d, cur);

    if (!d->refresh_entropy)
        d->probs = d->saved;
    if (d->copy_arf == 1)
        set_ref(d, ALTREF, d->ref[LAST]);
    else if (d->copy_arf == 2)
        set_ref(d, ALTREF, d->ref[GOLDEN]);
    if (d->copy_gf == 1)
        set_ref(d, GOLDEN, d->ref[LAST]);
    else if (d->copy_gf == 2)
        set_ref(d, GOLDEN, d->ref[ALTREF]);
    if (d->refresh_gf)
        set_ref(d, GOLDEN, cur);
    if (d->refresh_arf)
        set_ref(d, ALTREF, cur);
    if (d->refresh_last)
        set_ref(d, LAST, cur);
    if (key)
        d->have_key = true;

    if (!shown)
        return VP8_HIDDEN;
    for (int p = 0; p < 3; p++) {
        out->plane[p] = cur->plane[p];
        out->stride[p] = cur->stride[p];
    }
    out->width = d->width;
    out->height = d->height;
    out->coded_width = d->mb_cols * 16;
    out->coded_height = d->mb_rows * 16;
    return VP8_SHOWN;
}

void vp8_describe(const Vp8Decoder *d, char *buf, size_t cap)
{
    const uint32_t *m = d->stats.modes, *b = d->stats.bmodes;
    uint32_t bmodes = 0;
    for (int i = 0; i < 10; i++)
        bmodes += b[i] > 0;
    rt_snprintf(buf, cap,
                "%u frames (%u key, %u hidden), version %d, up to %d partitions; frames with segments %u, "
                "simple filter %u, sharpness %u, filter deltas %u, sign bias %u, unsaved probabilities %u; "
                "macroblocks DC %u V %u H %u TM %u B %u (%u of 10 subblock modes), nearest %u near %u zero %u "
                "new %u split %u, golden %u alt-ref %u",
                d->stats.frames, d->stats.keys, d->stats.hidden, d->stats.max_version, d->stats.max_parts,
                d->stats.segmented, d->stats.simple_lf, d->stats.sharp, d->stats.deltas, d->stats.sign_bias,
                d->stats.no_refresh, m[DC_PRED], m[V_PRED], m[H_PRED], m[TM_PRED], m[B_PRED], bmodes, m[NEARESTMV],
                m[NEARMV], m[ZEROMV], m[NEWMV], m[SPLITMV], d->stats.golden, d->stats.altref);
}

Vp8Decoder *vp8_create(void)
{
    return rt_alloc(sizeof(Vp8Decoder));
}

void vp8_destroy(Vp8Decoder *d)
{
    if (!d)
        return;
    frames_free(d);
    rt_free(d);
}

void vp8_reset(Vp8Decoder *d)
{
    for (int i = LAST; i <= ALTREF; i++)
        set_ref(d, i, NULL);
    d->have_key = false;
}
