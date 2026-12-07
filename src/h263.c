// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h263.c - H.263 and Sorenson H.263 video decoder. See h263.h.
//
// As ITU-T Rec. H.263 (01/2005) gives it; clause numbers below are the Recommendation's. A picture is decoded in two
// passes: the first reads every macroblock (5.3, 5.4): its type, quantizer, vectors (6.1.1, Annex D) and blocks,
// dequantized (6.2.1, Annex I, Annex T) and inverse transformed; the second predicts and reconstructs them
// (6.1.2, 6.3, Annexes F and G), once the vectors of the macroblocks to the right are known (overlapped motion
// compensation needs them), then filters the block edges (Annex J). The inverse DCT is the exact one, rounded
// (the Recommendation leaves its arithmetic to the decoder, within Annex A's accuracy).
//
// A decoded picture covers the macroblocks (its size rounded up to 16, 4.1); vectors reaching past it read the
// nearest edge sample (D.1), which the borders around each picture hold.
//
// Sorenson H.263 (SWF File Format Specification, version 19, "Sorenson H.263 Bitstream Format"): its own picture
// header (a 17-bit start code, version, temporal reference, size, type, a deblocking hint, quantizer, extra
// information), no GOB layer, then H.263's macroblock layer, with four vectors per macroblock (F.2, without the
// overlapped prediction) and vectors over the picture's edges (D.1); version 1's escape codes carry 7- or 11-bit
// levels. The deblocking flag is advisory only and isn't acted on.
#include "h263.h"
#include "bits.h"
#include "h263_tables.h"

bool h263_sorenson_long_vectors; // (tests: Sorenson read with D.2's longer vectors)

#define POOL 6         // pictures: the reference, the one being decoded, a PB-frame's B, those waiting to go out
#define LB 32          // border around a luma plane: vectors reach at most 17 samples past it before clamping
#define CB 16          // and a chroma plane
#define MAX_MBS 36864  // 4096 x 2304

enum { MB_SKIP, MB_INTER, MB_INTER4V, MB_INTRA };
enum { PIC_I, PIC_P, PIC_PB, PIC_DISPOSABLE };

typedef struct Mv {
    int16_t x, y; // half samples
} Mv;

typedef struct Mb {
    uint8_t type;       // MB_*
    uint8_t quant;      // its QUANT (luma)
    uint8_t intra_mode; // Annex I's prediction mode
    bool damaged;       // not read: concealed
    bool has_mvdb;      // PB-frames: MVDB given
    uint8_t bquant;     // PB-frames: BQUANT
    uint16_t res;       // which blocks have a residual: 0-5 the picture's, 6-11 a PB-frame's B blocks
    int seg;            // its video picture segment (a GOB with a header, or a slice)
    Mv mv[4];           // the luma blocks' vectors (in PB-frames also an intra macroblock's, for its B blocks)
    Mv mvdb;            // PB-frames: MVDB's first-column values
    int16_t aic[6][15]; // Annex I: the final coefficients' first row (u 0-7) and first column (v 1-7)
} Mb;

typedef struct Frame {
    uint8_t *mem;
    uint8_t *p[3];
} Frame;

typedef struct Pic {
    int type;    // PIC_*
    int tr;      // temporal reference (10 bits with a custom clock)
    int trb, dbquant;
    int quant;
    int w, h;    // picture size
    int par_num, par_den;
    bool plus, umv, umv_plus, umv_long, ap, four_mv, aic, df, ss, ss_rect, ss_aso, aiv, mq, rtype, cpm;
    int version; // Sorenson
} Pic;

typedef struct Opp { // the optional part of PLUSPTYPE, kept for pictures that don't repeat it (UFEP 000)
    bool valid, custom_pcf, umv, sac, ap, aic, df, ss, rps, isd, aiv, mq, uui_unlimited, ss_rect, ss_aso;
    int w, h, par_num, par_den, clock_num, clock_den;
} Opp;

typedef struct Out {
    int frame, type;
    int64_t pts;
    bool damaged;
} Out;

struct H263Decoder {
    H263Flavour flavour;
    H263Info info;
    char why[160];
    // code lookups: (row + 1) | length << 8, 0 where no code starts
    uint16_t lut_mcbpc_i[512], lut_mcbpc_p[8192], lut_cbpy[64], lut_mvd[8192], lut_tcoef[4096];
    uint8_t scan[3][64]; // zigzag (Figure 14), alternate-horizontal and alternate-vertical (Figure I.2): raster index
    double cosv[8][8];   // [x][u]: C(u) / 2 cos((2x + 1) u pi / 16)
    // the stream
    int w, h, mbw, mbh;  // decoded size (multiples of 16) and in macroblocks
    int ystride, cstride;
    Frame pool[POOL];
    int ref;             // the reference picture's frame, -1 if none
    int ref_tr;          // its temporal reference
    Opp opp;
    Mb *mbs;
    int16_t *res;        // 12 blocks of 64 residual samples per macroblock
    bool res_pb;         // res holds 12 blocks (else 6)
    Out out[4];
    int nout, next_out;
};

// ---------------------------------------------------------------------------
// Set up

static void lut_build(uint16_t *lut, int bits, const H263Code *codes, int n)
{
    for (int r = 0; r < n; r++) {
        int len = codes[r].len, shift = bits - len;
        uint32_t first = (uint32_t)codes[r].code << shift;
        for (uint32_t s = 0; s < (1u << shift); s++)
            lut[first | s] = (uint16_t)((r + 1) | len << 8);
    }
}

static const uint8_t fig14[64] = { // Figure 14: the zigzag position of each coefficient, raster order
    1,  2,  6,  7,  15, 16, 28, 29, 3,  5,  8,  14, 17, 27, 30, 43, 4,  9,  13, 18, 26, 31, 42, 44,
    10, 12, 19, 25, 32, 41, 45, 54, 11, 20, 24, 33, 40, 46, 53, 55, 21, 23, 34, 39, 47, 52, 56, 61,
    22, 35, 38, 48, 51, 57, 60, 62, 36, 37, 49, 50, 58, 59, 63, 64,
};
static const uint8_t figi2a[64] = { // Figure I.2 a): alternate-horizontal
    1,  2,  3,  4,  11, 12, 13, 14, 5,  6,  9,  10, 18, 17, 16, 15, 7,  8,  20, 19, 27, 28, 29, 30,
    21, 22, 25, 26, 31, 32, 33, 34, 23, 24, 35, 36, 43, 44, 45, 46, 37, 38, 41, 42, 47, 48, 49, 50,
    39, 40, 51, 52, 57, 58, 59, 60, 53, 54, 55, 56, 61, 62, 63, 64,
};
static const uint8_t figi2b[64] = { // Figure I.2 b): alternate-vertical
    1,  5,  7,  21, 23, 37, 39, 53, 2,  6,  8,  22, 24, 38, 40, 54, 3,  9,  20, 25, 35, 41, 51, 55,
    4,  10, 19, 26, 36, 42, 52, 56, 11, 18, 27, 31, 43, 47, 57, 61, 12, 17, 28, 32, 44, 48, 58, 62,
    13, 16, 29, 33, 45, 49, 59, 63, 14, 15, 30, 34, 46, 50, 60, 64,
};

H263Decoder *h263_create(H263Flavour flavour)
{
    H263Decoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->flavour = flavour;
    d->ref = -1;
    d->info.par_num = d->info.par_den = 1;
    d->info.clock_num = 30000;
    d->info.clock_den = 1001;
    lut_build(d->lut_mcbpc_i, 9, h263_mcbpc_i_codes, 9);
    lut_build(d->lut_mcbpc_p, 13, h263_mcbpc_p_codes, 25);
    lut_build(d->lut_cbpy, 6, h263_cbpy_codes, 16);
    lut_build(d->lut_mvd, 13, h263_mvd_codes, 64);
    lut_build(d->lut_tcoef, 12, h263_tcoef_codes, 103);
    for (int i = 0; i < 64; i++) {
        d->scan[0][fig14[i] - 1] = (uint8_t)i;
        d->scan[1][figi2a[i] - 1] = (uint8_t)i;
        d->scan[2][figi2b[i] - 1] = (uint8_t)i;
    }
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            d->cosv[x][u] = (u ? 1.0 : rt_sqrt(0.5)) / 2 * rt_cos((2 * x + 1) * u * RT_PI / 16);
    return d;
}

static void free_pictures(H263Decoder *d)
{
    for (int i = 0; i < POOL; i++) {
        rt_free(d->pool[i].mem);
        d->pool[i].mem = NULL;
    }
    rt_free(d->mbs);
    rt_free(d->res);
    d->mbs = NULL;
    d->res = NULL;
    d->w = d->h = 0;
    d->ref = -1;
    d->nout = d->next_out = 0;
}

void h263_destroy(H263Decoder *d)
{
    if (!d)
        return;
    free_pictures(d);
    rt_free(d);
}

const H263Info *h263_info(const H263Decoder *d)
{
    return &d->info;
}

const char *h263_unsupported(const H263Decoder *d)
{
    return d->why[0] ? d->why : NULL;
}

void h263_reset(H263Decoder *d)
{
    d->ref = -1;
    d->nout = d->next_out = 0;
}

static bool fail(H263Decoder *d, const char *why)
{
    rt_strcpy(d->why, sizeof(d->why), why);
    return false;
}

// Pictures of w x h (decoded size, multiples of 16); pb: room for PB-frames' B blocks
static bool alloc_pictures(H263Decoder *d, int w, int h, bool pb)
{
    if (d->w == w && d->h == h) {
        if (d->res_pb || !pb)
            return true;
        int16_t *res = rt_alloc(sizeof(int16_t) * 64 * 12 * (size_t)(d->mbw * d->mbh));
        if (!res)
            return fail(d, "out of memory");
        rt_free(d->res);
        d->res = res;
        d->res_pb = true;
        return true;
    }
    free_pictures(d);
    int mbs = (w / 16) * (h / 16);
    if (mbs > MAX_MBS)
        return fail(d, "an H.263 picture larger than we decode");
    d->ystride = w + 2 * LB;
    d->cstride = w / 2 + 2 * CB;
    size_t ysize = (size_t)d->ystride * (size_t)(h + 2 * LB), csize = (size_t)d->cstride * (size_t)(h / 2 + 2 * CB);
    for (int i = 0; i < POOL; i++) {
        Frame *f = &d->pool[i];
        f->mem = rt_alloc(ysize + 2 * csize);
        if (!f->mem) {
            free_pictures(d);
            return fail(d, "out of memory");
        }
        f->p[0] = f->mem + (size_t)LB * d->ystride + LB;
        f->p[1] = f->mem + ysize + (size_t)CB * d->cstride + CB;
        f->p[2] = f->p[1] + csize;
    }
    d->mbs = rt_alloc(sizeof(Mb) * (size_t)mbs);
    d->res = rt_alloc(sizeof(int16_t) * 64 * (pb ? 12 : 6) * (size_t)mbs);
    if (!d->mbs || !d->res) {
        free_pictures(d);
        return fail(d, "out of memory");
    }
    d->res_pb = pb;
    d->w = w;
    d->h = h;
    d->mbw = w / 16;
    d->mbh = h / 16;
    return true;
}

// ---------------------------------------------------------------------------
// Picture headers

static const int std_w[6] = { 0, 128, 176, 352, 704, 1408 }, std_h[6] = { 0, 96, 144, 288, 576, 1152 };

static void skip_pei(Bits *b)
{
    while (bits_u1(b) && !b->overrun) // PEI, PSUPP (Annexes L and W: nothing we act on)
        bits_skip(b, 8);
}

// 5.1: the picture layer up to the first GOB's (or slice's) data
static bool header_h263(H263Decoder *d, Bits *b, Pic *p)
{
    if (bits_u(b, 22) != 0x20)
        return fail(d, "no H.263 picture start code");
    p->tr = (int)bits_u(b, 8);
    if (bits_u1(b) != 1 || bits_u1(b) != 0)
        return fail(d, "a damaged H.263 picture header");
    bits_skip(b, 3); // split screen, document camera, freeze picture release
    int fmt = (int)bits_u(b, 3);
    if (fmt == 0 || fmt == 6)
        return fail(d, "an H.263 picture of a reserved source format");
    p->par_num = 12;
    p->par_den = 11;
    if (fmt != 7) {
        p->type = bits_u1(b) ? PIC_P : PIC_I;
        p->umv = bits_u1(b);
        bool sac = bits_u1(b);
        p->ap = bits_u1(b);
        bool pb = bits_u1(b);
        if (sac)
            return fail(d, "H.263 with syntax-based arithmetic coding (Annex E)");
        if (pb) {
            if (p->type != PIC_P)
                return fail(d, "a damaged H.263 picture header");
            p->type = PIC_PB;
        }
        p->umv_long = p->umv;
        p->w = std_w[fmt];
        p->h = std_h[fmt];
        p->quant = (int)bits_u(b, 5);
        p->cpm = bits_u1(b);
        if (p->cpm)
            bits_skip(b, 2);
        if (pb) {
            p->trb = (int)bits_u(b, 3);
            p->dbquant = (int)bits_u(b, 2);
        }
        d->opp.valid = false; // 5.1.4.5 3): modes PTYPE can't set are off until a picture sets them again
        d->info.clock_num = 30000;
        d->info.clock_den = 1001;
    } else {
        Opp *o = &d->opp;
        int ufep = (int)bits_u(b, 3), sf = 0;
        if (ufep == 1) {
            sf = (int)bits_u(b, 3);
            o->custom_pcf = bits_u1(b);
            o->umv = bits_u1(b);
            o->sac = bits_u1(b);
            o->ap = bits_u1(b);
            o->aic = bits_u1(b);
            o->df = bits_u1(b);
            o->ss = bits_u1(b);
            o->rps = bits_u1(b);
            o->isd = bits_u1(b);
            o->aiv = bits_u1(b);
            o->mq = bits_u1(b);
            if (bits_u1(b) != 1 || bits_u(b, 3) != 0 || sf == 0 || sf == 7)
                return fail(d, "a damaged H.263 picture header (PLUSPTYPE)");
            o->valid = true;
        } else if (ufep != 0 || !o->valid) {
            return fail(d, "an H.263 picture whose PLUSPTYPE refers to one we haven't seen");
        }
        int pt = (int)bits_u(b, 3);
        bool rpr = bits_u1(b), rru = bits_u1(b);
        p->rtype = bits_u1(b);
        if (bits_u(b, 2) != 0 || bits_u1(b) != 1)
            return fail(d, "a damaged H.263 picture header (PLUSPTYPE)");
        p->cpm = bits_u1(b);
        if (p->cpm)
            bits_skip(b, 2);
        if (ufep == 1) {
            if (sf == 6) { // 5.1.5, 5.1.6
                int par = (int)bits_u(b, 4), pwi = (int)bits_u(b, 9);
                if (bits_u1(b) != 1)
                    return fail(d, "a damaged H.263 picture header (CPFMT)");
                int phi = (int)bits_u(b, 9);
                o->w = (pwi + 1) * 4;
                o->h = phi * 4;
                static const uint8_t pars[6][2] = { { 1, 1 }, { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 } };
                if (par == 15) {
                    o->par_num = (int)bits_u(b, 8);
                    o->par_den = (int)bits_u(b, 8);
                } else if (par >= 1 && par <= 5) {
                    o->par_num = pars[par][0];
                    o->par_den = pars[par][1];
                } else {
                    o->par_num = o->par_den = 1;
                }
                if (!o->h || !o->par_num || !o->par_den)
                    return fail(d, "a damaged H.263 picture header (CPFMT)");
            } else {
                o->w = std_w[sf];
                o->h = std_h[sf];
                o->par_num = 12;
                o->par_den = 11;
            }
            o->clock_num = 30000;
            o->clock_den = 1001;
            if (o->custom_pcf) { // 5.1.7: 1 800 000 / (divisor * conversion) Hz
                int conv = bits_u1(b) ? 1001 : 1000, div = (int)bits_u(b, 7);
                if (!div)
                    return fail(d, "a damaged H.263 picture header (CPCFC)");
                o->clock_num = 1800000;
                o->clock_den = div * conv;
            }
        }
        if (o->custom_pcf)
            p->tr |= (int)bits_u(b, 2) << 8; // ETR
        if (ufep == 1 && o->umv) { // UUI
            if (bits_u1(b))
                o->uui_unlimited = false;
            else if (bits_u1(b))
                o->uui_unlimited = true;
            else
                return fail(d, "a damaged H.263 picture header (UUI)");
        }
        if (ufep == 1 && o->ss) {
            o->ss_rect = bits_u1(b);
            o->ss_aso = bits_u1(b);
        }
        if (pt >= 3 && pt <= 5)
            return fail(d, "H.263 with scalability (Annex O: B, EI or EP pictures)");
        if (pt > 5)
            return fail(d, "an H.263 picture of a reserved type");
        if (o->sac)
            return fail(d, "H.263 with syntax-based arithmetic coding (Annex E)");
        if (o->rps)
            return fail(d, "H.263 with reference picture selection (Annex N or U)");
        if (o->isd)
            return fail(d, "H.263 with independent segment decoding (Annex R)");
        if (rpr)
            return fail(d, "H.263 with reference picture resampling (Annex P)");
        if (rru)
            return fail(d, "H.263 with reduced-resolution update (Annex Q)");
        if (pt == 2)
            return fail(d, "H.263 with improved PB-frames (Annex M)");
        p->type = pt == 0 ? PIC_I : PIC_P;
        p->quant = (int)bits_u(b, 5);
        p->plus = true;
        p->w = o->w;
        p->h = o->h;
        p->par_num = o->par_num;
        p->par_den = o->par_den;
        p->umv = o->umv;
        p->umv_plus = o->umv;
        p->ap = o->ap;
        p->aic = o->aic;
        p->df = o->df;
        p->ss = o->ss;
        p->ss_rect = o->ss_rect;
        p->ss_aso = o->ss_aso;
        p->aiv = o->aiv;
        p->mq = o->mq;
        d->info.clock_num = o->clock_num;
        d->info.clock_den = o->clock_den;
        if (p->type == PIC_I)
            p->rtype = false;
    }
    if (p->cpm)
        return fail(d, "H.263 with continuous presence multipoint (Annex C)");
    skip_pei(b);
    p->four_mv = p->ap || p->df;
    if (!p->quant || b->overrun)
        return fail(d, "a damaged H.263 picture header");
    return true;
}

// The SWF specification's H263VIDEOPACKET, up to its first macroblock
static bool header_sorenson(H263Decoder *d, Bits *b, Pic *p)
{
    if (bits_u(b, 17) != 1)
        return fail(d, "no Sorenson H.263 picture start code");
    p->version = (int)bits_u(b, 5);
    if (p->version > 1)
        return fail(d, "a Sorenson H.263 version other than 0 or 1");
    p->tr = (int)bits_u(b, 8);
    static const int sw[8] = { 0, 0, 352, 176, 128, 320, 160, 0 }, sh[8] = { 0, 0, 288, 144, 96, 240, 120, 0 };
    int size = (int)bits_u(b, 3);
    if (size == 0) {
        p->w = (int)bits_u(b, 8);
        p->h = (int)bits_u(b, 8);
    } else if (size == 1) {
        p->w = (int)bits_u(b, 16);
        p->h = (int)bits_u(b, 16);
    } else if (size == 7) {
        return fail(d, "a Sorenson H.263 picture of a reserved size");
    } else {
        p->w = sw[size];
        p->h = sh[size];
    }
    int t = (int)bits_u(b, 2);
    if (t == 3)
        return fail(d, "a Sorenson H.263 picture of a reserved type");
    p->type = t == 0 ? PIC_I : t == 1 ? PIC_P : PIC_DISPOSABLE;
    bits_skip(b, 1); // DeblockingFlag: advisory
    p->quant = (int)bits_u(b, 5);
    skip_pei(b);
    p->par_num = p->par_den = 1;
    p->umv = true;       // over the picture's edges (D.1)
    p->umv_long = h263_sorenson_long_vectors;
    p->four_mv = true;
    if (!p->quant || !p->w || !p->h || b->overrun)
        return fail(d, "a damaged Sorenson H.263 picture header");
    d->info.version = p->version;
    return true;
}

// ---------------------------------------------------------------------------
// Macroblock layer

static int vlc(Bits *b, const uint16_t *lut, int bits)
{
    uint16_t e = lut[bits_peek(b, bits)];
    if (!e)
        return -1;
    bits_skip(b, e >> 8);
    return (e & 0xff) - 1;
}

// One component of a vector from its predictor (6.1.1, D.2): Table 14 (or D.3 with PLUSPTYPE's UMV)
static bool mv_component(H263Decoder *d, Bits *b, const Pic *p, int pred, int *out, int *diff)
{
    if (p->umv_plus) { // Table D.3: '1' zero; else '0', then (bit, continue) pairs, the last (sign, '0')
        if (bits_u1(b)) {
            *diff = 0;
        } else {
            int v = 1, n = 0;
            for (;;) {
                int x = (int)bits_u1(b);
                if (!bits_u1(b)) {
                    *diff = x ? -v : v;
                    break;
                }
                v = v << 1 | x;
                if (++n > 12 || b->overrun)
                    return false;
            }
        }
        *out = pred + *diff;
        return true;
    }
    int r = vlc(b, d->lut_mvd, 13);
    if (r < 0)
        return false;
    int d1 = r - 32, mv = pred + d1;
    *diff = d1;
    if (!p->umv_long) { // [-16, 15.5]: the one of the pair inside it
        if (mv < -32)
            mv += 64;
        else if (mv > 31)
            mv -= 64;
    } else if (pred > 32) { // D.2: a predictor outside [-15.5, 16] keeps its sign
        if (mv > 63)
            mv -= 64;
    } else if (pred < -31) {
        if (mv < -63)
            mv += 64;
    }
    *out = mv;
    return true;
}

// The value that MVDB's first-column difference d1 gives with predictor pred (G.4, D.2)
static int mv_wrap(const Pic *p, int pred, int d1)
{
    int mv = pred + d1;
    if (!p->umv_long) {
        if (mv < -32)
            mv += 64;
        else if (mv > 31)
            mv -= 64;
    } else if (pred > 32) {
        if (mv > 63)
            mv -= 64;
    } else if (pred < -31) {
        if (mv < -63)
            mv += 64;
    }
    return mv;
}

static inline int median3(int a, int b, int c)
{
    int lo = RT_MIN(a, b), hi = RT_MAX(a, b);
    return c < lo ? lo : c > hi ? hi : c;
}

// A candidate predictor (6.1.1 rule 1): a neighbouring block's vector, zero for intra and not coded macroblocks
static Mv cand_mv(const Pic *p, const Mb *m, int blk)
{
    Mv z = { 0, 0 };
    if (m->damaged || m->type == MB_SKIP || (m->type == MB_INTRA && p->type != PIC_PB))
        return z;
    return m->mv[blk];
}

// The predictor for block blk (0-3) of the macroblock at (x, y): 6.1.1 and Figure F.1
static Mv predict(const H263Decoder *d, const Pic *p, int x, int y, int blk)
{
    static const int8_t nb[4][3][3] = { // (dx, dy, block) of MV1, MV2, MV3
        { { -1, 0, 1 }, { 0, -1, 2 }, { 1, -1, 2 } },
        { { 0, 0, 0 }, { 0, -1, 3 }, { 1, -1, 2 } },
        { { -1, 0, 3 }, { 0, 0, 0 }, { 0, 0, 1 } },
        { { 0, 0, 2 }, { 0, 0, 0 }, { 0, 0, 1 } },
    };
    const Mb *cur = &d->mbs[y * d->mbw + x];
    Mv c[3];
    bool out[3], right = false;
    for (int k = 0; k < 3; k++) {
        int nx = x + nb[blk][k][0], ny = y + nb[blk][k][1];
        c[k] = (Mv){ 0, 0 };
        out[k] = nx < 0 || ny < 0 || nx >= d->mbw;
        if (k == 2 && nx >= d->mbw)
            right = true;
        if (out[k])
            continue;
        const Mb *m = &d->mbs[ny * d->mbw + nx];
        if (m != cur && m->seg != cur->seg) { // another GOB with a header, or another slice
            out[k] = true;
            continue;
        }
        c[k] = cand_mv(p, m, nb[blk][k][2]); // rule 1
    }
    if (out[0]) // rule 2: MV1 outside on the left
        c[0] = (Mv){ 0, 0 };
    if (out[1]) // rule 3: MV2 and MV3 outside at the top take MV1
        c[1] = c[0];
    if (out[2])
        c[2] = right ? (Mv){ 0, 0 } : c[0]; // rule 4 (last): MV3 outside on the right is zero
    return (Mv){ (int16_t)median3(c[0].x, c[1].x, c[2].x), (int16_t)median3(c[0].y, c[1].y, c[2].y) };
}

typedef struct Event {
    int16_t row;    // Table 16 row, -1 an escape
    uint8_t last, run;
    int16_t level;  // signed: escapes' levels, and table rows' sign as +-1
} Event;

// A block's TCOEF events up to the one with LAST (5.4.2; Sorenson version 1's escapes; T.4's extended escape)
static int read_events(H263Decoder *d, Bits *b, const Pic *p, Event *ev)
{
    for (int n = 0; n < 64; n++) {
        int r = vlc(b, d->lut_tcoef, 12);
        if (r < 0 || b->overrun)
            return -1;
        Event *e = &ev[n];
        if (r == 102) {
            e->row = -1;
            if (d->flavour == H263_SORENSON && p->version == 1) {
                bool wide = bits_u1(b);
                e->last = (uint8_t)bits_u1(b);
                e->run = (uint8_t)bits_u(b, 6);
                int nb = wide ? 11 : 7, v = (int)bits_u(b, nb);
                v -= (v >> (nb - 1)) << nb;
                if (!v) // (-64 and -1024 the specification calls forbidden, but Sorenson's encoder writes -64)
                    return -1;
                e->level = (int16_t)v;
            } else {
                e->last = (uint8_t)bits_u1(b);
                e->run = (uint8_t)bits_u(b, 6);
                int v = (int)bits_u(b, 8);
                if (v == 0)
                    return -1;
                if (v == 128) {
                    if (!p->mq)
                        return -1;
                    int x = (int)bits_u(b, 11); // b5..b1 b11..b6
                    v = (x & 0x3f) << 5 | x >> 6;
                    v -= (v >> 10) << 11;
                    if (v >= -127 && v <= 127)
                        return -1;
                } else {
                    v -= (v >> 7) << 8;
                }
                e->level = (int16_t)v;
            }
        } else {
            e->row = (int16_t)r;
            e->last = h263_tcoef_inter[r][0];
            e->level = bits_u1(b) ? -1 : 1;
        }
        if (b->overrun)
            return -1;
        if (e->last)
            return n + 1;
    }
    return -1;
}

// Events to levels by scan position from start; tab the table rows mean (h263_tcoef_inter or _intra). False if they
// address more than 64 coefficients.
static bool place(const Event *ev, int n, int start, const uint8_t (*tab)[3], int16_t *lev)
{
    int pos = start;
    for (int i = 0; i < n; i++) {
        int run, level;
        if (ev[i].row < 0) {
            run = ev[i].run;
            level = ev[i].level;
        } else {
            run = tab[ev[i].row][1];
            level = tab[ev[i].row][2] * ev[i].level;
        }
        pos += run;
        if (pos >= 64)
            return false;
        lev[pos++] = (int16_t)level;
    }
    return true;
}

static const uint8_t quant_c[32] = { // Table T.2
    0, 1, 2, 3, 4, 5, 6, 6, 7, 8, 9, 9, 10, 10, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15,
};

// Inverse DCT (6.2.4): coef in raster order to 64 samples
static void idct(const H263Decoder *d, const int32_t *coef, int16_t *out)
{
    bool dc_only = true;
    for (int i = 1; i < 64 && dc_only; i++)
        dc_only = !coef[i];
    if (dc_only) {
        int v = (coef[0] + 4) >> 3; // floor(F / 8 + 1/2): exact for the DC alone
        for (int i = 0; i < 64; i++)
            out[i] = (int16_t)v;
        return;
    }
    double tmp[8][8]; // rows transformed: [v][x]
    for (int v = 0; v < 8; v++) {
        const int32_t *r = coef + 8 * v;
        bool zero = true;
        for (int u = 0; u < 8 && zero; u++)
            zero = !r[u];
        for (int x = 0; x < 8; x++) {
            double s = 0;
            if (!zero)
                for (int u = 0; u < 8; u++)
                    s += d->cosv[x][u] * r[u];
            tmp[v][x] = s;
        }
    }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++) {
            double s = 0;
            for (int v = 0; v < 8; v++)
                s += d->cosv[y][v] * tmp[v][x];
            out[y * 8 + x] = (int16_t)((int)(s + 0.5 + 1e-9 + 4096.0) - 4096);
        }
}

typedef struct Seg { // where the macroblock being read is
    int quant;
    int seg;
} Seg;

// The intra block blk of macroblock m at (x, y) with Annex I: levels by scan position to final coefficients
static void aic_block(H263Decoder *d, const Pic *p, Mb *m, int x, int y, int blk, const int16_t *lev, int q,
                      int32_t *coef)
{
    for (int i = 0; i < 64; i++)
        coef[d->scan[m->intra_mode][i]] = 2 * q * lev[i];
    // blocks A (above) and B (left): the macroblock and block holding each, if intra in the same segment
    const Mb *ma = NULL, *mb = NULL;
    int ba = 0, bb = 0;
    if (blk < 4) {
        if (blk >= 2) {
            ma = m;
            ba = blk - 2;
        } else if (y > 0) {
            ma = &d->mbs[(y - 1) * d->mbw + x];
            ba = blk + 2;
        }
        if (blk & 1) {
            mb = m;
            bb = blk - 1;
        } else if (x > 0) {
            mb = &d->mbs[y * d->mbw + x - 1];
            bb = blk + 1;
        }
    } else {
        if (y > 0)
            ma = &d->mbs[(y - 1) * d->mbw + x];
        if (x > 0)
            mb = &d->mbs[y * d->mbw + x - 1];
        ba = bb = blk;
    }
    if (ma && ma != m && (ma->type != MB_INTRA || ma->damaged || ma->seg != m->seg))
        ma = NULL;
    if (mb && mb != m && (mb->type != MB_INTRA || mb->damaged || mb->seg != m->seg))
        mb = NULL;
    int dc = coef[0];
    if (m->intra_mode == 0) {
        dc += ma && mb ? (ma->aic[ba][0] + mb->aic[bb][0]) / 2 : ma ? ma->aic[ba][0] : mb ? mb->aic[bb][0] : 1024;
    } else if (m->intra_mode == 1) {
        if (ma) {
            dc += ma->aic[ba][0];
            for (int u = 1; u < 8; u++)
                coef[u] += ma->aic[ba][u];
        } else {
            dc += 1024;
        }
    } else {
        if (mb) {
            dc += mb->aic[bb][0];
            for (int v = 1; v < 8; v++)
                coef[v * 8] += mb->aic[bb][7 + v];
        } else {
            dc += 1024;
        }
    }
    for (int i = 1; i < 64; i++)
        coef[i] = RT_CLAMP(coef[i], -2048, 2047);
    if (!(dc & 1))
        dc++;
    coef[0] = RT_CLAMP(dc, 0, 2047);
    for (int u = 0; u < 8; u++)
        m->aic[blk][u] = (int16_t)coef[u];
    for (int v = 1; v < 8; v++)
        m->aic[blk][7 + v] = (int16_t)coef[v * 8];
}

// 5.4 and 6.2: block blk (0-5, or 6-11 a PB-frame's B blocks) of macroblock m, its residual (or intra samples) into res
static bool read_block(H263Decoder *d, Bits *b, const Pic *p, Mb *m, int x, int y, int blk, bool coded, int quant,
                       int16_t *res)
{
    bool intra = m->type == MB_INTRA && blk < 6, chroma = (blk % 6) >= 4;
    int q = p->mq && chroma ? quant_c[quant] : quant;
    int16_t lev[64] = { 0 };
    int32_t coef[64] = { 0 };
    Event ev[64];
    int dc = 0;
    if (intra && !p->aic) { // INTRADC (Table 15)
        int v = (int)bits_u(b, 8);
        if (v == 0 || v == 128)
            return false;
        dc = v == 255 ? 1024 : v * 8;
    }
    if (coded) {
        int n = read_events(d, b, p, ev);
        if (n < 0)
            return false;
        int start = intra && !p->aic ? 1 : 0;
        if (intra && p->aic) {
            if (!place(ev, n, 0, h263_tcoef_intra, lev))
                return false;
        } else if (!place(ev, n, start, h263_tcoef_inter, lev)) {
            memset(lev, 0, sizeof(lev)); // Annex S: inter codes that overrun the block are read as intra ones
            if (intra || !p->aiv || !place(ev, n, start, h263_tcoef_intra, lev))
                return false;
        }
    }
    if (intra && p->aic) {
        aic_block(d, p, m, x, y, blk, lev, q, coef);
    } else {
        for (int i = 0; i < 64; i++) {
            int l = lev[i];
            if (!l)
                continue;
            int a = l < 0 ? -l : l, r = q * (2 * a + 1) - !(q & 1);
            coef[d->scan[0][i]] = RT_CLAMP(l < 0 ? -r : r, -2048, 2047);
        }
        if (intra)
            coef[0] = dc;
    }
    if (intra || coded) {
        idct(d, coef, res);
        m->res |= (uint16_t)(1u << blk);
    }
    return true;
}

static int dquant(Bits *b, const Pic *p, int q)
{
    if (!p->mq) {
        static const int8_t dq[4] = { -1, -2, 1, 2 }; // Table 13
        int v = q + dq[bits_u(b, 2)];
        return RT_CLAMP(v, 1, 31);
    }
    if (bits_u1(b)) { // Table T.1
        bool up = bits_u1(b);
        int ch;
        if (q == 1)
            ch = up ? 1 : 2;
        else if (q <= 10)
            ch = up ? 1 : -1;
        else if (q <= 20)
            ch = up ? 2 : -2;
        else if (q <= 28)
            ch = up ? 3 : -3;
        else
            ch = !up ? -3 : q == 29 ? 2 : q == 30 ? 1 : -5;
        return RT_CLAMP(q + ch, 1, 31);
    }
    int v = (int)bits_u(b, 5);
    return v ? v : q;
}

// 5.3: the macroblock at (x, y). False if it is damaged.
static bool read_mb(H263Decoder *d, Bits *b, const Pic *p, Seg *s, int x, int y)
{
    Mb *m = &d->mbs[y * d->mbw + x];
    int16_t *res = d->res + (size_t)(y * d->mbw + x) * 64 * (d->res_pb ? 12 : 6);
    memset(m, 0, sizeof(*m));
    m->seg = s->seg;
    m->quant = (uint8_t)s->quant;
    m->damaged = true; // until read
    int type, cbpc;
    for (;;) {
        if (p->type != PIC_I) {
            if (bits_u1(b)) { // COD: not coded
                m->type = MB_SKIP;
                m->damaged = b->overrun;
                return !b->overrun;
            }
            int r = vlc(b, d->lut_mcbpc_p, 13);
            if (r < 0)
                return false;
            type = h263_mcbpc_p_type[r];
            cbpc = h263_mcbpc_p_cbpc[r];
        } else {
            int r = vlc(b, d->lut_mcbpc_i, 9);
            if (r < 0)
                return false;
            type = h263_mcbpc_i_type[r];
            cbpc = h263_mcbpc_i_cbpc[r];
        }
        if (type >= 0)
            break;
        if (b->overrun) // stuffing
            return false;
    }
    if ((type == 2 || type == 5) && !p->four_mv)
        return false;
    bool intra = type == 3 || type == 4;
    m->type = intra ? MB_INTRA : (type == 2 || type == 5) ? MB_INTER4V : MB_INTER;
    if (intra && p->aic)
        m->intra_mode = (uint8_t)(!bits_u1(b) ? 0 : bits_u1(b) ? 2 : 1);
    int modb = 0, cbpb = 0;
    if (p->type == PIC_PB) { // Table 11
        modb = !bits_u1(b) ? 0 : bits_u1(b) ? 2 : 1;
        if (modb == 2)
            cbpb = (int)bits_u(b, 6);
    }
    int r = vlc(b, d->lut_cbpy, 6);
    if (r < 0)
        return false;
    int cbpy = intra || (p->aiv && cbpc == 3) ? r : 15 - r;
    if (type == 1 || type == 4 || type == 5)
        s->quant = dquant(b, p, s->quant);
    m->quant = (uint8_t)s->quant;
    if (!intra || p->type == PIC_PB) {
        int nv = m->type == MB_INTER4V ? 4 : 1;
        m->damaged = false; // its earlier vectors serve as candidates for its later ones
        for (int k = 0; k < nv; k++) {
            Mv pr = predict(d, p, x, y, k);
            int vx, vy, dx, dy;
            if (!mv_component(d, b, p, pr.x, &vx, &dx) || !mv_component(d, b, p, pr.y, &vy, &dy))
                return false;
            if (p->umv_plus && dx == 1 && dy == 1 && !bits_u1(b)) // D.3: '1' after the pair (0.5, 0.5)
                return false;
            m->mv[k] = (Mv){ (int16_t)vx, (int16_t)vy };
            if (nv == 1)
                m->mv[1] = m->mv[2] = m->mv[3] = m->mv[0];
        }
        m->damaged = true;
    }
    if (modb) {
        int dx, dy, vx, vy;
        if (!mv_component(d, b, p, 0, &vx, &dx) || !mv_component(d, b, p, 0, &vy, &dy))
            return false;
        m->mvdb = (Mv){ (int16_t)dx, (int16_t)dy };
        m->has_mvdb = true;
    }
    for (int k = 0; k < 6; k++) {
        bool coded = k < 4 ? (cbpy >> (3 - k)) & 1 : (cbpc >> (5 - k)) & 1;
        if (!read_block(d, b, p, m, x, y, k, coded, s->quant, res + 64 * k))
            return false;
    }
    if (p->type == PIC_PB) {
        static const uint8_t dbq[4] = { 5, 6, 7, 8 }; // Table 6
        int bq = RT_MIN(dbq[p->dbquant] * s->quant / 4, 31);
        m->bquant = (uint8_t)bq;
        uint8_t keep = m->type;
        m->type = MB_INTER; // B blocks are inter blocks
        for (int k = 0; k < 6; k++)
            if (!read_block(d, b, p, m, x, y, 6 + k, (cbpb >> (5 - k)) & 1, bq, res + 64 * (6 + k)))
                return false;
        m->type = keep;
    }
    m->damaged = b->overrun;
    return !b->overrun;
}

// Whether a start code (stuffing, then 16 zeros and a one) or the end of the data comes next: 16 zero bits can't
// begin a macroblock
static bool at_start_code(const Bits *b)
{
    size_t left = bits_left(b);
    if (left < 8 && (left == 0 || bits_peek(b, (int)left) == 0))
        return true;
    return bits_peek(b, 16) == 0;
}

// Moves the reader past the next start code (16 or more zeros and a one). False at the end.
static bool next_start_code(Bits *b)
{
    int zeros = 0;
    while (bits_left(b)) {
        if (zeros >= 8 && (b->pos & 7) == 0 && bits_left(b) >= 8 && bits_peek(b, 8) == 0) {
            bits_skip(b, 8);
            zeros += 8;
            continue;
        }
        if (bits_u1(b)) {
            if (zeros >= 16)
                return true;
            zeros = 0;
        } else {
            zeros++;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Prediction and reconstruction

static inline uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// An n x n block at (x, y) of a plane (pw x ph decoded, borders around it) displaced by (vx, vy) half samples (6.1.2)
static void mc(uint8_t *dst, int ds, const uint8_t *src, int ss, int pw, int ph, int x, int y, int vx, int vy, int n,
               int rnd)
{
    int ix = x + (vx >> 1), iy = y + (vy >> 1), fx = vx & 1, fy = vy & 1;
    ix = RT_CLAMP(ix, -(n + 1), pw); // past these every sample read is the edge's, as it is from here
    iy = RT_CLAMP(iy, -(n + 1), ph);
    const uint8_t *s = src + (ptrdiff_t)iy * ss + ix;
    for (int j = 0; j < n; j++, s += ss, dst += ds) {
        if (!fx && !fy)
            memcpy(dst, s, (size_t)n);
        else if (fx && !fy)
            for (int i = 0; i < n; i++)
                dst[i] = (uint8_t)((s[i] + s[i + 1] + 1 - rnd) >> 1);
        else if (!fx)
            for (int i = 0; i < n; i++)
                dst[i] = (uint8_t)((s[i] + s[i + ss] + 1 - rnd) >> 1);
        else
            for (int i = 0; i < n; i++)
                dst[i] = (uint8_t)((s[i] + s[i + 1] + s[i + ss] + s[i + ss + 1] + 2 - rnd) >> 2);
    }
}

static inline int chroma_one(int m) // Table 18
{
    return (m >> 1) | (m & 1);
}

static inline int chroma_sum(int s) // Table F.1: a sum of four luma vectors
{
    static const uint8_t r[16] = { 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2 };
    int a = s < 0 ? -s : s, v = 2 * (a >> 4) + r[a & 15];
    return s < 0 ? -v : v;
}

static Mv chroma_mv(const Mb *m)
{
    if (m->type == MB_INTER4V)
        return (Mv){ (int16_t)chroma_sum(m->mv[0].x + m->mv[1].x + m->mv[2].x + m->mv[3].x),
                     (int16_t)chroma_sum(m->mv[0].y + m->mv[1].y + m->mv[2].y + m->mv[3].y) };
    return (Mv){ (int16_t)chroma_one(m->mv[0].x), (int16_t)chroma_one(m->mv[0].y) };
}

// F.3: the remote vector of a neighbouring macroblock's block, for block-level overlapped prediction
static Mv remote_mv(const H263Decoder *d, const Pic *p, const Mb *cur, int nx, int ny, int blk, Mv own)
{
    if (nx < 0 || ny < 0 || nx >= d->mbw || ny >= d->mbh)
        return own;
    const Mb *m = &d->mbs[ny * d->mbw + nx];
    if (p->ss && m->seg != cur->seg)
        return own;
    if (m->damaged || m->type == MB_SKIP)
        return (Mv){ 0, 0 };
    if (m->type == MB_INTRA && p->type != PIC_PB)
        return own;
    return m->mv[blk];
}

// F.3: the overlapped prediction of luma block blk of the macroblock at (x, y)
static void obmc_block(const H263Decoder *d, const Pic *p, const Frame *ref, int x, int y, int blk, uint8_t *dst,
                       int ds)
{
    static const uint8_t h0[64] = { 4, 5, 5, 5, 5, 5, 5, 4, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5,
                                    5, 5, 6, 6, 6, 6, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5, 5, 5, 6, 6, 6, 6, 5, 5,
                                    5, 5, 5, 5, 5, 5, 5, 5, 4, 5, 5, 5, 5, 5, 5, 4 };
    static const uint8_t h1[64] = { 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                    1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2 };
    static const uint8_t h2[64] = { 2, 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2,
                                    2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2,
                                    2, 2, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 2 };
    const Mb *m = &d->mbs[y * d->mbw + x];
    Mv own = m->type == MB_SKIP || m->damaged ? (Mv){ 0, 0 } : m->mv[blk];
    int bx = blk & 1, by = blk >> 1;
    // above, below, left, right
    Mv v[4];
    v[0] = by ? (m->type == MB_SKIP || m->damaged ? (Mv){ 0, 0 } : m->mv[blk - 2])
              : remote_mv(d, p, m, x, y - 1, blk + 2, own);
    v[1] = by ? own : (m->type == MB_SKIP || m->damaged ? (Mv){ 0, 0 } : m->mv[blk + 2]);
    v[2] = bx ? (m->type == MB_SKIP || m->damaged ? (Mv){ 0, 0 } : m->mv[blk - 1])
              : remote_mv(d, p, m, x - 1, y, blk + 1, own);
    v[3] = bx ? remote_mv(d, p, m, x + 1, y, blk - 1, own)
              : (m->type == MB_SKIP || m->damaged ? (Mv){ 0, 0 } : m->mv[blk + 1]);
    int px = x * 16 + bx * 8, py = y * 16 + by * 8, rnd = p->rtype;
    uint8_t q[64], r[4][64];
    mc(q, 8, ref->p[0], d->ystride, d->w, d->h, px, py, own.x, own.y, 8, rnd);
    for (int k = 0; k < 4; k++)
        mc(r[k], 8, ref->p[0], d->ystride, d->w, d->h, px, py, v[k].x, v[k].y, 8, rnd);
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++) {
            int t = j * 8 + i;
            int rv = r[j < 4 ? 0 : 1][t], sv = r[i < 4 ? 2 : 3][t];
            dst[j * ds + i] = (uint8_t)((q[t] * h0[t] + rv * h1[t] + sv * h2[t] + 4) >> 3);
        }
}

static void add_block(uint8_t *dst, int ds, const int16_t *res, bool intra)
{
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++)
            dst[j * ds + i] = clip8((intra ? 0 : dst[j * ds + i]) + res[j * 8 + i]);
}

// The macroblock at (x, y) of picture p into cur
static void recon_mb(H263Decoder *d, const Pic *p, Frame *cur, const Frame *ref, int x, int y)
{
    Mb *m = &d->mbs[y * d->mbw + x];
    const int16_t *res = d->res + (size_t)(y * d->mbw + x) * 64 * (d->res_pb ? 12 : 6);
    uint8_t *dy = cur->p[0] + (ptrdiff_t)y * 16 * d->ystride + x * 16;
    uint8_t *du = cur->p[1] + (ptrdiff_t)y * 8 * d->cstride + x * 8, *dv = cur->p[2] + (du - cur->p[1]);
    if (m->damaged) { // concealed: the reference's macroblock, or grey
        for (int j = 0; j < 16; j++) {
            if (ref)
                memcpy(dy + j * d->ystride, ref->p[0] + (dy - cur->p[0]) + j * d->ystride, 16);
            else
                memset(dy + j * d->ystride, 128, 16);
        }
        for (int j = 0; j < 8; j++) {
            if (ref) {
                memcpy(du + j * d->cstride, ref->p[1] + (du - cur->p[1]) + j * d->cstride, 8);
                memcpy(dv + j * d->cstride, ref->p[2] + (dv - cur->p[2]) + j * d->cstride, 8);
            } else {
                memset(du + j * d->cstride, 128, 8);
                memset(dv + j * d->cstride, 128, 8);
            }
        }
        return;
    }
    if (m->type == MB_INTRA) {
        for (int k = 0; k < 4; k++)
            add_block(dy + (k >> 1) * 8 * d->ystride + (k & 1) * 8, d->ystride, res + 64 * k, true);
        add_block(du, d->cstride, res + 64 * 4, true);
        add_block(dv, d->cstride, res + 64 * 5, true);
        return;
    }
    int rnd = p->rtype;
    if (p->ap) {
        for (int k = 0; k < 4; k++)
            obmc_block(d, p, ref, x, y, k, dy + (k >> 1) * 8 * d->ystride + (k & 1) * 8, d->ystride);
    } else if (m->type == MB_INTER4V) {
        for (int k = 0; k < 4; k++)
            mc(dy + (k >> 1) * 8 * d->ystride + (k & 1) * 8, d->ystride, ref->p[0], d->ystride, d->w, d->h,
               x * 16 + (k & 1) * 8, y * 16 + (k >> 1) * 8, m->mv[k].x, m->mv[k].y, 8, rnd);
    } else {
        Mv v = m->type == MB_SKIP ? (Mv){ 0, 0 } : m->mv[0];
        mc(dy, d->ystride, ref->p[0], d->ystride, d->w, d->h, x * 16, y * 16, v.x, v.y, 16, rnd);
    }
    Mv c = m->type == MB_SKIP ? (Mv){ 0, 0 } : chroma_mv(m);
    mc(du, d->cstride, ref->p[1], d->cstride, d->w / 2, d->h / 2, x * 8, y * 8, c.x, c.y, 8, rnd);
    mc(dv, d->cstride, ref->p[2], d->cstride, d->w / 2, d->h / 2, x * 8, y * 8, c.x, c.y, 8, rnd);
    for (int k = 0; k < 4; k++)
        if (m->res & (1u << k))
            add_block(dy + (k >> 1) * 8 * d->ystride + (k & 1) * 8, d->ystride, res + 64 * k, false);
    if (m->res & 16)
        add_block(du, d->cstride, res + 64 * 4, false);
    if (m->res & 32)
        add_block(dv, d->cstride, res + 64 * 5, false);
}

// G.4, G.5: the B macroblock of a PB-frame at (x, y), from ref forward and the P macroblock just made (in cur)
static void recon_b(H263Decoder *d, const Pic *p, const Frame *cur, Frame *bf, const Frame *ref, int x, int y, int trd)
{
    Mb *m = &d->mbs[y * d->mbw + x];
    const int16_t *res = d->res + (size_t)(y * d->mbw + x) * 64 * 12;
    int trb = p->trb;
    Mv f[4], bk[4];
    for (int k = 0; k < 4; k++) {
        Mv v = m->damaged || m->type == MB_SKIP ? (Mv){ 0, 0 } : m->mv[k];
        if (m->has_mvdb && !m->damaged) {
            f[k].x = (int16_t)mv_wrap(p, trb * v.x / trd, m->mvdb.x);
            f[k].y = (int16_t)mv_wrap(p, trb * v.y / trd, m->mvdb.y);
            bk[k].x = (int16_t)(f[k].x - v.x);
            bk[k].y = (int16_t)(f[k].y - v.y);
        } else {
            f[k].x = (int16_t)(trb * v.x / trd);
            f[k].y = (int16_t)(trb * v.y / trd);
            bk[k].x = (int16_t)((trb - trd) * v.x / trd);
            bk[k].y = (int16_t)((trb - trd) * v.y / trd);
        }
    }
    uint8_t fw[64], bw[64];
    for (int k = 0; k < 4; k++) {
        int nh = k & 1, nv = k >> 1, mh = bk[k].x, mvv = bk[k].y;
        int px = x * 16 + nh * 8, py = y * 16 + nv * 8;
        mc(fw, 8, ref->p[0], d->ystride, d->w, d->h, px, py, f[k].x, f[k].y, 8, 0);
        mc(bw, 8, cur->p[0], d->ystride, d->w, d->h, px, py, mh, mvv, 8, 0);
        int i0 = nh * 8 + RT_MAX(0, (-mh + 1) / 2 - nh * 8), i1 = nh * 8 + RT_MIN(7, 15 - (mh + 1) / 2 - nh * 8);
        int j0 = nv * 8 + RT_MAX(0, (-mvv + 1) / 2 - nv * 8), j1 = nv * 8 + RT_MIN(7, 15 - (mvv + 1) / 2 - nv * 8);
        uint8_t *dst = bf->p[0] + (ptrdiff_t)py * d->ystride + px;
        for (int j = 0; j < 8; j++)
            for (int i = 0; i < 8; i++) {
                int mi = nh * 8 + i, mj = nv * 8 + j, t = j * 8 + i;
                bool bi = mi >= i0 && mi <= i1 && mj >= j0 && mj <= j1;
                dst[j * d->ystride + i] = bi ? (uint8_t)((fw[t] + bw[t]) >> 1) : fw[t];
            }
        if (m->res & (1u << (6 + k)) && !m->damaged)
            add_block(dst, d->ystride, res + 64 * (6 + k), false);
    }
    int fcx = chroma_sum(f[0].x + f[1].x + f[2].x + f[3].x), fcy = chroma_sum(f[0].y + f[1].y + f[2].y + f[3].y);
    int bcx = chroma_sum(bk[0].x + bk[1].x + bk[2].x + bk[3].x), bcy = chroma_sum(bk[0].y + bk[1].y + bk[2].y + bk[3].y);
    int i0 = RT_MAX(0, (-bcx + 1) / 2), i1 = RT_MIN(7, 7 - (bcx + 1) / 2);
    int j0 = RT_MAX(0, (-bcy + 1) / 2), j1 = RT_MIN(7, 7 - (bcy + 1) / 2);
    for (int c = 1; c <= 2; c++) {
        mc(fw, 8, ref->p[c], d->cstride, d->w / 2, d->h / 2, x * 8, y * 8, fcx, fcy, 8, 0);
        mc(bw, 8, cur->p[c], d->cstride, d->w / 2, d->h / 2, x * 8, y * 8, bcx, bcy, 8, 0);
        uint8_t *dst = bf->p[c] + (ptrdiff_t)y * 8 * d->cstride + x * 8;
        for (int j = 0; j < 8; j++)
            for (int i = 0; i < 8; i++) {
                int t = j * 8 + i;
                bool bi = i >= i0 && i <= i1 && j >= j0 && j <= j1;
                dst[j * d->cstride + i] = bi ? (uint8_t)((fw[t] + bw[t]) >> 1) : fw[t];
            }
        if (m->res & (1u << (6 + 3 + c)) && !m->damaged)
            add_block(dst, d->cstride, res + 64 * (6 + 3 + c), false);
    }
}

// Annex J: one edge's four samples, p at C, step across the edge
static void df_edge(uint8_t *p, ptrdiff_t step, int strength)
{
    int A = p[-2 * step], B = p[-step], C = p[0], D = p[step];
    int dd = (A - 4 * B + 4 * C - D) / 8, ad = dd < 0 ? -dd : dd;
    int mag = RT_MAX(0, ad - RT_MAX(0, 2 * (ad - strength)));
    int d1 = dd < 0 ? -mag : mag, lim = d1 / 2;
    lim = lim < 0 ? -lim : lim;
    int d2 = RT_CLAMP((A - D) / 4, -lim, lim);
    p[-step] = clip8(B + d1);
    p[0] = clip8(C - d1);
    p[-2 * step] = (uint8_t)(A - d2);
    p[step] = (uint8_t)(D + d2);
}

static void deblock(H263Decoder *d, const Pic *p, Frame *f)
{
    static const uint8_t strength[32] = { 0, 1, 1, 2, 2, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 7, 7,
                                          8, 8, 8, 9, 9, 9, 10, 10, 10, 11, 11, 11, 12, 12, 12 }; // Table J.2
    for (int c = 0; c < 3; c++) {
        int sh = c ? 3 : 4, pw = c ? d->w / 2 : d->w, ph = c ? d->h / 2 : d->h, st = c ? d->cstride : d->ystride;
        uint8_t *base = f->p[c];
        for (int pass = 0; pass < 2; pass++) { // horizontal edges, then vertical ones
            for (int e = 8; e < (pass ? pw : ph); e += 8)
                for (int t = 0; t < (pass ? ph : pw); t++) {
                    int x2 = pass ? e : t, y2 = pass ? t : e, x1 = pass ? e - 1 : t, y1 = pass ? t : e - 1;
                    const Mb *m1 = &d->mbs[(y1 >> sh) * d->mbw + (x1 >> sh)], *m2 = &d->mbs[(y2 >> sh) * d->mbw + (x2 >> sh)];
                    bool c1 = !m1->damaged && m1->type != MB_SKIP, c2 = !m2->damaged && m2->type != MB_SKIP;
                    if (!c1 && !c2)
                        continue;
                    int q = c2 ? m2->quant : m1->quant;
                    if (c && p->mq)
                        q = quant_c[q];
                    df_edge(base + (ptrdiff_t)y2 * st + x2, pass ? 1 : st, strength[q]);
                }
        }
    }
}

static void extend(H263Decoder *d, Frame *f)
{
    for (int c = 0; c < 3; c++) {
        int w = c ? d->w / 2 : d->w, h = c ? d->h / 2 : d->h, b = c ? CB : LB, st = c ? d->cstride : d->ystride;
        uint8_t *p = f->p[c];
        for (int y = 0; y < h; y++) {
            uint8_t *r = p + (ptrdiff_t)y * st;
            memset(r - b, r[0], (size_t)b);
            memset(r + w, r[w - 1], (size_t)b);
        }
        for (int y = 1; y <= b; y++) {
            memcpy(p - (ptrdiff_t)y * st - b, p - b, (size_t)(w + 2 * b));
            memcpy(p + (ptrdiff_t)(h - 1 + y) * st - b, p + (ptrdiff_t)(h - 1) * st - b, (size_t)(w + 2 * b));
        }
    }
}

// ---------------------------------------------------------------------------
// Pictures

static int mba_bits(int mbs) // Table K.2
{
    static const int mx[6] = { 47, 98, 395, 1583, 6335, 9215 }, nb[6] = { 6, 7, 9, 11, 13, 14 };
    for (int i = 0; i < 6; i++)
        if (mbs - 1 <= mx[i])
            return nb[i];
    return 14;
}

static int swi_bits(int w) // Table K.3
{
    return w <= 176 ? 4 : w <= 352 ? 5 : w <= 704 ? 6 : 7;
}

// The macroblocks of a picture in GOBs (5.2), or Sorenson's (one segment)
static int read_gobs(H263Decoder *d, Bits *b, const Pic *p)
{
    int k = d->flavour == H263_SORENSON ? d->mbh : p->h <= 400 ? 1 : p->h <= 800 ? 2 : 4;
    int gobs = (d->mbh + k - 1) / k, read = 0;
    Seg s = { p->quant, 0 };
    int g = 0, at = 0; // GOB, and the macroblock in it to read
    while (g < gobs) {
        if (at == 0 && g > 0 && d->flavour != H263_SORENSON && at_start_code(b) && bits_left(b) >= 22) {
            Bits t = *b;
            if (next_start_code(&t)) {
                int gn = (int)bits_u(&t, 5);
                if (gn == 0 || gn >= 30)
                    break; // a new picture, or the end of the sequence
                if (gn >= g && gn < gobs) {
                    *b = t;
                    g = gn;
                    bits_skip(b, 2); // GFID
                    s.quant = (int)bits_u(b, 5);
                    s.seg = g;
                    if (!s.quant)
                        s.quant = 1;
                }
            }
        }
        int first = g * k * d->mbw, n = RT_MIN(k, d->mbh - g * k) * d->mbw;
        bool ok = true;
        for (; at < n; at++) {
            int i = first + at;
            if (!read_mb(d, b, p, &s, i % d->mbw, i / d->mbw)) {
                ok = false;
                break;
            }
            read++;
        }
        if (ok) {
            g++;
            at = 0;
            continue;
        }
        // damaged: what is left of the GOB is concealed; on at the next GOB start code
        for (; at < n; at++)
            d->mbs[first + at].damaged = true;
        if (d->flavour == H263_SORENSON || !next_start_code(b))
            break;
        int gn = (int)bits_u(b, 5);
        if (gn == 0 || gn >= 30 || gn <= g || gn >= gobs)
            break;
        for (int i = (g + 1) * k * d->mbw; i < gn * k * d->mbw; i++)
            d->mbs[i].damaged = true;
        g = gn;
        at = 0;
        bits_skip(b, 2);
        s.quant = (int)bits_u(b, 5);
        if (!s.quant)
            s.quant = 1;
        s.seg = g;
    }
    return read;
}

// The macroblocks of a picture in slices (Annex K)
static int read_slices(H263Decoder *d, Bits *b, const Pic *p)
{
    int total = d->mbw * d->mbh, mbits = mba_bits(total), sbits = swi_bits(p->w), read = 0, seg = 0;
    bool first = true;
    for (;;) {
        Seg s = { p->quant, ++seg };
        int mba, width = d->mbw;
        if (first) {
            if (bits_u1(b) != 1) // SEPB1
                break;
            mba = (int)bits_u(b, mbits);
            if (p->ss_rect) {
                if (bits_u1(b) != 1) // SEPB2
                    break;
                width = (int)bits_u(b, sbits) + 1;
            }
            if (bits_u1(b) != 1) // SEPB3
                break;
        } else {
            if (bits_u1(b) != 1)
                break;
            mba = (int)bits_u(b, mbits);
            if (mbits > 11 && bits_u1(b) != 1)
                break;
            s.quant = (int)bits_u(b, 5);
            if (p->ss_rect)
                width = (int)bits_u(b, sbits) + 1;
            if (bits_u1(b) != 1)
                break;
            bits_skip(b, 2); // GFID
            if (!s.quant)
                break;
        }
        first = false;
        if (mba >= total || b->overrun)
            break;
        int x = mba % d->mbw, y = mba / d->mbw, x0 = p->ss_rect ? x : 0; // rows of a slice start at x0
        if (x0 + width > d->mbw)
            width = d->mbw - x0;
        bool ok = true;
        while (y < d->mbh) {
            if (!read_mb(d, b, p, &s, x, y)) {
                d->mbs[y * d->mbw + x].damaged = true;
                ok = false;
                break;
            }
            read++;
            if (++x >= x0 + width) {
                x = x0;
                y++;
            }
            if (at_start_code(b))
                break;
        }
        (void)ok;
        if (!next_start_code(b))
            break;
        Bits t = *b;
        int gn = (int)bits_peek(&t, 5);
        if (gn == 0 || gn == 31) { // a picture start code, or EOS: the picture is over
            b->pos -= 17;
            break;
        }
    }
    return read;
}

static Out *queue_picture(H263Decoder *d, int frame, int type, int64_t pts, bool damaged)
{
    if (d->nout >= 4)
        return NULL;
    Out *o = &d->out[d->nout++];
    o->frame = frame;
    o->type = type;
    o->pts = pts;
    o->damaged = damaged;
    return o;
}

static int free_frame(H263Decoder *d, int not)
{
    for (int i = 0; i < POOL; i++) {
        bool used = i == d->ref || i == not;
        for (int k = 0; k < d->nout; k++)
            used |= d->out[k].frame == i;
        if (!used)
            return i;
    }
    return -1;
}

// One picture from the reader's position. False if it couldn't be decoded.
static bool decode_picture(H263Decoder *d, Bits *b, int64_t pts)
{
    Pic p = { 0 };
    d->why[0] = 0;
    if (!(d->flavour == H263_SORENSON ? header_sorenson(d, b, &p) : header_h263(d, b, &p)))
        return false;
    int w = (p.w + 15) & ~15, h = (p.h + 15) & ~15;
    if (p.type != PIC_I && (d->ref < 0 || w != d->w || h != d->h))
        return false; // nothing to predict from (or a size change only Annex P allows): wait for an I picture
    if (!alloc_pictures(d, w, h, p.type == PIC_PB))
        return false;
    d->info.width = p.w;
    d->info.height = p.h;
    d->info.par_num = p.par_num;
    d->info.par_den = p.par_den;
    d->info.modes |= (p.umv ? H263_MODE_UMV : 0) | (p.ap ? H263_MODE_AP : 0) | (p.type == PIC_PB ? H263_MODE_PB : 0) |
                     (p.aic ? H263_MODE_AIC : 0) | (p.df ? H263_MODE_DF : 0) | (p.ss ? H263_MODE_SS : 0) |
                     (p.aiv ? H263_MODE_AIV : 0) | (p.mq ? H263_MODE_MQ : 0) | (p.plus ? H263_MODE_PLUS : 0);
    int cur = free_frame(d, -1);
    if (cur < 0)
        return fail(d, "no free H.263 picture");
    int mbs = d->mbw * d->mbh;
    for (int i = 0; i < mbs; i++) {
        d->mbs[i].damaged = true; // until read
        d->mbs[i].type = MB_SKIP;
        d->mbs[i].seg = -1;
    }
    int read = p.ss ? read_slices(d, b, &p) : read_gobs(d, b, &p);
    if (read == 0)
        return fail(d, "a damaged H.263 picture");
    Frame *cf = &d->pool[cur];
    const Frame *rf = d->ref >= 0 ? &d->pool[d->ref] : NULL;
    int bfi = -1, trd = 1;
    if (p.type == PIC_PB) {
        bfi = free_frame(d, cur);
        trd = (p.tr - d->ref_tr) & (p.plus && d->opp.custom_pcf ? 1023 : 255);
        if (trd == 0)
            trd = 1;
    }
    for (int y = 0; y < d->mbh; y++)
        for (int x = 0; x < d->mbw; x++) {
            recon_mb(d, &p, cf, rf, x, y);
            if (bfi >= 0)
                recon_b(d, &p, cf, &d->pool[bfi], rf, x, y, trd);
        }
    if (p.df)
        deblock(d, &p, cf);
    bool damaged = read < mbs;
    for (int i = 0; i < mbs && !damaged; i++)
        damaged = d->mbs[i].damaged;
    if (bfi >= 0) {
        int64_t tick = (int64_t)HNS_PER_SEC * d->info.clock_den / d->info.clock_num;
        queue_picture(d, bfi, 2, pts == H263_NO_PTS ? pts : pts - (trd - p.trb) * tick, damaged);
    }
    queue_picture(d, cur, p.type == PIC_DISPOSABLE ? 3 : p.type == PIC_I ? 0 : 1, pts, damaged);
    if (p.type != PIC_DISPOSABLE) {
        extend(d, cf);
        d->ref = cur;
        d->ref_tr = p.tr;
    }
    return true;
}

bool h263_decode(H263Decoder *d, const uint8_t *data, size_t size, int64_t pts)
{
    d->nout = d->next_out = 0;
    Bits b;
    bits_init(&b, data, size);
    bool any = false;
    // the pictures in the packet: each at a picture start code
    while (bits_left(&b) >= 32) {
        size_t at = b.pos;
        while (bits_left(&b) >= 32 && bits_peek(&b, 17) != 1)
            bits_skip(&b, 8); // leading stuffing
        if (bits_left(&b) < 32)
            break;
        if (d->flavour == H263_PLAIN && bits_peek(&b, 22) != 0x20) {
            bits_skip(&b, 8);
            continue;
        }
        if (decode_picture(d, &b, any ? H263_NO_PTS : pts))
            any = true;
        if (d->flavour == H263_SORENSON)
            break; // one picture per packet
        // on to the next picture start code, byte aligned
        b.pos = (b.pos + 7) & ~(size_t)7;
        if (b.pos <= at)
            b.pos = at + 8;
        while (bits_left(&b) >= 32 && bits_peek(&b, 22) != 0x20)
            bits_skip(&b, 8);
    }
    return any;
}

bool h263_output(H263Decoder *d, H263Picture *out)
{
    if (d->next_out >= d->nout)
        return false;
    const Out *o = &d->out[d->next_out++];
    const Frame *f = &d->pool[o->frame];
    memset(out, 0, sizeof(*out));
    out->plane[0] = f->p[0];
    out->plane[1] = f->p[1];
    out->plane[2] = f->p[2];
    out->stride[0] = d->ystride;
    out->stride[1] = out->stride[2] = d->cstride;
    out->width = d->info.width;
    out->height = d->info.height;
    out->type = o->type;
    out->pts = o->pts;
    out->damaged = o->damaged;
    return true;
}

bool h263_probe(H263Flavour flavour, const uint8_t *data, size_t size)
{
    H263Decoder *d = h263_create(flavour);
    if (!d)
        return false;
    Bits b;
    bits_init(&b, data, size);
    Pic p = { 0 };
    bool ok = flavour == H263_SORENSON ? header_sorenson(d, &b, &p) : header_h263(d, &b, &p);
    h263_destroy(d);
    return ok;
}
