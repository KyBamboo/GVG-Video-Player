// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// theora.c - Theora video decoder, written from Xiph.Org's "Theora Specification" (version 3.2.1); section numbers
// below are its.
//
// Frames are kept bottom row first, as the specification numbers them, so every rule (the motion vectors' direction,
// the inverse DCT's column order, the loop filter's "bottom" edges) applies as written. Each plane has a border of
// PAD pixels repeating its edges, which the motion compensation reads instead of clamping each coordinate (7.9.1.2:
// the same thing). The block, super block and macro block orders of chapter 2 are worked out once per stream into
// tables; a frame is then decoded in the order of 7.11.
#include "theora.h"

#define PAD 32 // > the farthest a vector reaches past the edge (16 pixels) plus a block

enum {
    MODE_INTER_NOMV,
    MODE_INTRA,
    MODE_INTER_MV,
    MODE_INTER_MV_LAST,
    MODE_INTER_MV_LAST2,
    MODE_GOLDEN_NOMV,
    MODE_GOLDEN_MV,
    MODE_INTER_MV_FOUR,
};
static const uint8_t mode_ref[8] = { 1, 0, 1, 1, 1, 2, 2, 1 }; // Table 7.46: 0 none, 1 previous, 2 golden

// Table 7.19: the mode of each Huffman code mi, schemes 1 to 6
static const uint8_t mode_alphabet[6][8] = {
    { 3, 4, 2, 0, 1, 5, 6, 7 }, { 3, 4, 0, 2, 1, 5, 6, 7 }, { 3, 2, 4, 0, 1, 5, 6, 7 },
    { 3, 2, 0, 4, 1, 5, 6, 7 }, { 0, 3, 4, 2, 1, 5, 6, 7 }, { 0, 5, 3, 4, 2, 1, 6, 7 },
};

// Figure 2.8: the zig-zag index of each coefficient in natural order
static const uint8_t zigzag[64] = {
    0,  1,  5,  6,  14, 15, 27, 28, 2,  4,  7,  13, 16, 26, 29, 42, 3,  8,  12, 17, 25, 30,
    41, 43, 9,  11, 18, 24, 31, 40, 44, 53, 10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38,
    46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63,
};

// Figure 2.4: the Hilbert curve through a super block's 4 x 4 blocks (x, y from the lower left)
static const uint8_t sb_hx[16] = { 0, 1, 1, 0, 0, 0, 1, 1, 2, 2, 3, 3, 3, 2, 2, 3 };
static const uint8_t sb_hy[16] = { 0, 0, 1, 1, 2, 3, 3, 2, 2, 3, 3, 2, 1, 1, 0, 0 };
// Figure 2.6: the curve through a super block's 2 x 2 macro blocks
static const uint8_t mb_hx[4] = { 0, 0, 1, 1 };
static const uint8_t mb_hy[4] = { 0, 1, 1, 0 };

// Table 7.47: weights and divisor for each set of available DC predictors (bit 0 left, 1 lower left, 2 below, 3
// lower right)
static const int8_t dc_weights[16][4] = {
    { 0, 0, 0, 0 },     { 1, 0, 0, 0 },    { 0, 1, 0, 0 },     { 1, 0, 0, 0 },    { 0, 0, 1, 0 },    { 1, 0, 1, 0 },
    { 0, 0, 1, 0 },     { 29, -26, 29, 0 }, { 0, 0, 0, 1 },    { 75, 0, 0, 53 }, { 0, 1, 0, 1 },    { 75, 0, 0, 53 },
    { 0, 0, 1, 0 },     { 75, 0, 0, 53 },  { 0, 3, 10, 3 },    { 29, -26, 29, 0 },
};
static const uint8_t dc_div[16] = { 1, 1, 1, 1, 1, 2, 1, 32, 1, 128, 2, 128, 1, 128, 16, 32 };

// ---------------------------------------------------------------------------
// Bits (chapter 5: most significant bit first; reading past the end gives zeros and sets end-of-packet)

typedef struct Bits {
    const uint8_t *p, *start, *end;
    uint64_t cache; // the next bits at the top
    int count;      // bits in cache
    size_t zeros;   // zero bytes supplied past the end
} Bits;

static void b_init(Bits *b, const uint8_t *p, size_t n)
{
    b->p = b->start = p;
    b->end = p + n;
    b->cache = 0;
    b->count = 0;
    b->zeros = 0;
}

static inline void b_fill(Bits *b)
{
    if (b->end - b->p >= 8 && b->count <= 0) {
        uint64_t v = 0;
        for (int i = 0; i < 8; i++)
            v = v << 8 | b->p[i];
        b->p += 8;
        b->cache = v;
        b->count = 64;
        return;
    }
    while (b->count <= 56) {
        uint64_t v = 0;
        if (b->p < b->end)
            v = *b->p++;
        else
            b->zeros++;
        b->cache |= v << (56 - b->count);
        b->count += 8;
    }
}

static inline uint32_t b_read(Bits *b, int n) // n <= 32
{
    if (!n)
        return 0;
    if (b->count < n)
        b_fill(b);
    uint32_t v = (uint32_t)(b->cache >> (64 - n));
    b->cache <<= n;
    b->count -= n;
    return v;
}

static inline uint32_t b_bit(Bits *b)
{
    if (!b->count)
        b_fill(b);
    uint32_t v = (uint32_t)(b->cache >> 63);
    b->cache <<= 1;
    b->count--;
    return v;
}

static inline uint32_t b_peek8(Bits *b)
{
    if (b->count < 8)
        b_fill(b);
    return (uint32_t)(b->cache >> 56);
}

static inline void b_skip(Bits *b, int n) // n <= count
{
    b->cache <<= n;
    b->count -= n;
}

static bool b_eop(const Bits *b) // read past the end
{
    return b->zeros * 8 > (size_t)b->count;
}

static int ilog(int a)
{
    int n = 0;
    while (a > 0) {
        n++;
        a >>= 1;
    }
    return n;
}

// ---------------------------------------------------------------------------
// The decoder's state

// A DCT token Huffman table (6.4.4) as a binary tree, with a look-up on the next 8 bits in front of it
typedef struct HuffTable {
    int16_t child[64][2]; // >= 0: an inner node; < 0: a leaf, the token ~value
    int nodes, leaves;
    int16_t root; // the root's reference (a leaf when the only code is the empty one)
    uint16_t look[256]; // token | length << 8 for codes of 8 bits or fewer; 0x8000 | node after 8 bits for longer
} HuffTable;

typedef struct BlockInfo {
    uint16_t x, y; // the block's position in its plane, in blocks from the lower left
    uint8_t pli;
    int32_t mbi; // the macro block holding it (coded order)
} BlockInfo;

typedef struct MbInfo {
    int32_t luma[4];   // coded indices of its luma blocks in raster order: lower left, lower right, upper left, upper right
    int32_t chroma[8]; // its chroma blocks: Cb's then Cr's, each in raster order
    int nchroma;       // 2, 4 or 8
} MbInfo;

typedef struct Frame {
    uint8_t *mem;
    uint8_t *plane[3]; // the bottom left pixel of each plane
} Frame;

struct TheoraDecoder {
    int headers; // header packets read
    TheoraInfo info;
    // the setup header
    uint8_t lflims[64];
    uint16_t qmat[2][3][64][64]; // [qti][pli][qi][ci], 6.4.3, worked out once
    HuffTable huff[80];
    // geometry (chapter 2)
    int pw[3], ph[3];   // planes' sizes in pixels
    int nbw[3], nbh[3]; // ... in blocks
    int stride[3];      // bytes from one row up to the next, borders included
    size_t plane_off[3], frame_size;
    int first_block[4]; // each plane's first coded index; [3]: NBS
    int nbs, nsbs, nmbs, nlbs;
    int32_t *sb_start;  // NSBS + 1: each super block's first coded index (a super block's blocks are consecutive)
    BlockInfo *blk;     // NBS
    int32_t *raster[3]; // each plane's blocks in raster order: their coded indices
    MbInfo *mb;         // NMBS
    // one frame's decoding
    uint8_t *coded;     // NBS: BCODED
    uint8_t *mbmode;    // NMBS
    int8_t (*mv)[2];    // NBS
    uint8_t *qii;       // NBS
    int16_t (*coeffs)[64]; // NBS, in zig-zag order
    uint8_t *ncoeffs, *tis;
    int32_t *list, *list2; // coded blocks (coded order), and those still taking tokens
    uint8_t *bits;      // run-length decoded flags (NBS)
    uint8_t *sbflags;   // NSBS
    // reference frames: golden, previous; the one being decoded is the third
    Frame frames[3];
    int golden, prev;
    bool have_ref;
};

// ---------------------------------------------------------------------------
// Headers (chapter 6)

static bool common_header(Bits *b, int type)
{
    if (b_read(b, 8) != (uint32_t)type)
        return false;
    static const char magic[6] = { 't', 'h', 'e', 'o', 'r', 'a' };
    for (int i = 0; i < 6; i++)
        if (b_read(b, 8) != (uint8_t)magic[i])
            return false;
    return true;
}

// 6.4.4: one subtree; false for a tree breaking the limits (depth 32, 32 entries)
static bool read_tree(Bits *b, HuffTable *t, int depth, int16_t *ref)
{
    if (depth > 32)
        return false;
    if (b_bit(b)) {
        if (t->leaves == 32)
            return false;
        t->leaves++;
        *ref = (int16_t)~(int)b_read(b, 5);
        return true;
    }
    if (t->nodes == 64)
        return false;
    int k = t->nodes++;
    *ref = (int16_t)k;
    return read_tree(b, t, depth + 1, &t->child[k][0]) && read_tree(b, t, depth + 1, &t->child[k][1]);
}

static void build_look(HuffTable *t)
{
    for (int v = 0; v < 256; v++) {
        int16_t ref = t->root;
        int len = 0;
        while (ref >= 0 && len < 8) {
            ref = t->child[ref][(v >> (7 - len)) & 1];
            len++;
        }
        t->look[v] = ref < 0 ? (uint16_t)(~ref | len << 8) : (uint16_t)(0x8000 | ref);
    }
}

static inline int read_token(Bits *b, const HuffTable *t)
{
    uint32_t e = t->look[b_peek8(b)];
    if (!(e & 0x8000)) {
        b_skip(b, (int)(e >> 8));
        return (int)(e & 31);
    }
    b_skip(b, 8);
    int16_t ref = (int16_t)(e & 0x7fff);
    while (ref >= 0)
        ref = t->child[ref][b_bit(b)];
    return ~ref;
}

// alt: quant range sizes read as Windows' Theora decoder reads them (see read_setup)
static bool read_quant(TheoraDecoder *d, Bits *b, bool alt, char *err, size_t errcap)
{
    // 6.4.2
    uint16_t acscale[64], dcscale[64];
    int nbits = (int)b_read(b, 4) + 1;
    for (int qi = 0; qi < 64; qi++)
        acscale[qi] = (uint16_t)b_read(b, nbits);
    nbits = (int)b_read(b, 4) + 1;
    for (int qi = 0; qi < 64; qi++)
        dcscale[qi] = (uint16_t)b_read(b, nbits);
    int nbms = (int)b_read(b, 9) + 1;
    if (nbms > 384) {
        rt_strcpy(err, errcap, "Theora setup header: too many base matrices");
        return false;
    }
    uint8_t(*bms)[64] = rt_alloc((size_t)nbms * 64);
    if (!bms)
        return false;
    for (int bmi = 0; bmi < nbms; bmi++)
        for (int ci = 0; ci < 64; ci++)
            bms[bmi][ci] = (uint8_t)b_read(b, 8);
    int nqrs[2][3];
    uint8_t qrsizes[2][3][63];
    uint16_t qrbmis[2][3][64];
    bool ok = true;
    for (int qti = 0; qti < 2 && ok; qti++)
        for (int pli = 0; pli < 3 && ok; pli++) {
            int newqr = qti > 0 || pli > 0 ? (int)b_bit(b) : 1;
            if (!newqr) {
                int rpqr = qti > 0 ? (int)b_bit(b) : 0;
                int qtj, plj;
                if (rpqr) {
                    qtj = qti - 1;
                    plj = pli;
                } else {
                    qtj = (3 * qti + pli - 1) / 3;
                    plj = (pli + 2) % 3;
                }
                nqrs[qti][pli] = nqrs[qtj][plj];
                memcpy(qrsizes[qti][pli], qrsizes[qtj][plj], sizeof(qrsizes[0][0]));
                memcpy(qrbmis[qti][pli], qrbmis[qtj][plj], sizeof(qrbmis[0][0]));
                continue;
            }
            int qri = 0, qi = 0;
            int bmbits = ilog(nbms - 1);
            qrbmis[qti][pli][0] = (uint16_t)b_read(b, bmbits);
            if (qrbmis[qti][pli][0] >= nbms)
                ok = false;
            while (ok) {
                qrsizes[qti][pli][qri] = (uint8_t)(b_read(b, ilog(alt ? 63 - qi : 62 - qi)) + 1);
                qi += qrsizes[qti][pli][qri];
                qri++;
                qrbmis[qti][pli][qri] = (uint16_t)b_read(b, bmbits);
                if (qrbmis[qti][pli][qri] >= nbms || qi > 63)
                    ok = false;
                else if (qi == 63)
                    break;
            }
            nqrs[qti][pli] = qri;
        }
    if (!ok) {
        rt_free(bms);
        rt_strcpy(err, errcap, "Theora setup header: bad quantization ranges");
        return false;
    }
    // 6.4.3, for every qti, pli and qi
    static const int qmin[2][2] = { { 16, 8 }, { 32, 16 } }; // Table 6.18: [qti][ci > 0]
    for (int qti = 0; qti < 2; qti++)
        for (int pli = 0; pli < 3; pli++)
            for (int qi = 0; qi < 64; qi++) {
                int qri = 0, qistart = 0;
                while (qri < nqrs[qti][pli] - 1 && qi > qistart + qrsizes[qti][pli][qri])
                    qistart += qrsizes[qti][pli][qri++];
                int size = qrsizes[qti][pli][qri], qiend = qistart + size;
                const uint8_t *bmi = bms[qrbmis[qti][pli][qri]], *bmj = bms[qrbmis[qti][pli][qri + 1]];
                for (int ci = 0; ci < 64; ci++) {
                    int bm = (2 * (qiend - qi) * bmi[ci] + 2 * (qi - qistart) * bmj[ci] + size) / (2 * size);
                    int qscale = ci ? acscale[qi] : dcscale[qi];
                    int q = qscale * bm / 100 * 4;
                    q = RT_MIN(q, 4096);
                    q = RT_MAX(q, qmin[qti][ci > 0]);
                    d->qmat[qti][pli][qi][ci] = (uint16_t)q;
                }
            }
    rt_free(bms);
    return true;
}

static bool setup_geometry(TheoraDecoder *d)
{
    const TheoraInfo *in = &d->info;
    int fmbw = in->fmbw, fmbh = in->fmbh;
    d->pw[0] = 16 * fmbw;
    d->ph[0] = 16 * fmbh;
    d->pw[1] = d->pw[2] = in->pf == 3 ? 16 * fmbw : 8 * fmbw; // Table 7.89
    d->ph[1] = d->ph[2] = in->pf == 0 ? 8 * fmbh : 16 * fmbh;
    d->nmbs = fmbw * fmbh;
    d->nlbs = 4 * d->nmbs;
    size_t off = 0;
    d->nbs = d->nsbs = 0;
    for (int p = 0; p < 3; p++) {
        d->nbw[p] = d->pw[p] / 8;
        d->nbh[p] = d->ph[p] / 8;
        d->stride[p] = (d->pw[p] + 2 * PAD + 31) & ~31;
        d->plane_off[p] = off + (size_t)PAD * (size_t)d->stride[p] + PAD;
        off += (size_t)d->stride[p] * (size_t)(d->ph[p] + 2 * PAD);
        d->first_block[p] = d->nbs;
        d->nbs += d->nbw[p] * d->nbh[p];
        d->nsbs += ((d->nbw[p] + 3) / 4) * ((d->nbh[p] + 3) / 4);
    }
    d->first_block[3] = d->nbs;
    d->frame_size = off;

    int nbs = d->nbs, nsbs = d->nsbs, nmbs = d->nmbs;
    d->sb_start = rt_alloc((size_t)(nsbs + 1) * sizeof(*d->sb_start));
    d->blk = rt_alloc((size_t)nbs * sizeof(*d->blk));
    for (int p = 0; p < 3; p++)
        d->raster[p] = rt_alloc((size_t)d->nbw[p] * (size_t)d->nbh[p] * sizeof(int32_t));
    d->mb = rt_alloc((size_t)nmbs * sizeof(*d->mb));
    d->coded = rt_alloc((size_t)nbs);
    d->mbmode = rt_alloc((size_t)nmbs);
    d->mv = rt_alloc((size_t)nbs * sizeof(*d->mv));
    d->qii = rt_alloc((size_t)nbs);
    d->coeffs = rt_alloc((size_t)nbs * sizeof(*d->coeffs));
    d->ncoeffs = rt_alloc((size_t)nbs);
    d->tis = rt_alloc((size_t)nbs);
    d->list = rt_alloc((size_t)nbs * sizeof(int32_t));
    d->list2 = rt_alloc((size_t)nbs * sizeof(int32_t));
    d->bits = rt_alloc((size_t)nbs + 1);
    d->sbflags = rt_alloc((size_t)nsbs + 1);
    if (!d->sb_start || !d->blk || !d->raster[0] || !d->raster[1] || !d->raster[2] || !d->mb || !d->coded ||
        !d->mbmode || !d->mv || !d->qii || !d->coeffs || !d->ncoeffs || !d->tis || !d->list || !d->list2 || !d->bits ||
        !d->sbflags)
        return false;
    for (int i = 0; i < 3; i++) {
        d->frames[i].mem = rt_alloc(d->frame_size);
        if (!d->frames[i].mem)
            return false;
        for (int p = 0; p < 3; p++)
            d->frames[i].plane[p] = d->frames[i].mem + d->plane_off[p];
    }

    // macro blocks in coded order (2.4), and where each sits
    int32_t *mb_at = rt_alloc((size_t)nmbs * sizeof(int32_t)); // raster position -> coded index
    if (!mb_at)
        return false;
    int mbi = 0;
    for (int sby = 0; sby < (fmbh + 1) / 2; sby++)
        for (int sbx = 0; sbx < (fmbw + 1) / 2; sbx++)
            for (int j = 0; j < 4; j++) {
                int x = 2 * sbx + mb_hx[j], y = 2 * sby + mb_hy[j];
                if (x < fmbw && y < fmbh)
                    mb_at[y * fmbw + x] = mbi++;
            }
    // blocks in coded order (2.3)
    int bi = 0, sbi = 0;
    for (int p = 0; p < 3; p++)
        for (int sby = 0; sby < (d->nbh[p] + 3) / 4; sby++)
            for (int sbx = 0; sbx < (d->nbw[p] + 3) / 4; sbx++) {
                d->sb_start[sbi++] = bi;
                for (int j = 0; j < 16; j++) {
                    int x = 4 * sbx + sb_hx[j], y = 4 * sby + sb_hy[j];
                    if (x >= d->nbw[p] || y >= d->nbh[p])
                        continue;
                    BlockInfo *k = &d->blk[bi];
                    k->x = (uint16_t)x;
                    k->y = (uint16_t)y;
                    k->pli = (uint8_t)p;
                    int mx, my; // the macro block over it
                    if (p == 0 || in->pf == 3) {
                        mx = x / 2;
                        my = y / 2;
                    } else if (in->pf == 2) {
                        mx = x;
                        my = y / 2;
                    } else {
                        mx = x;
                        my = y;
                    }
                    k->mbi = mb_at[my * fmbw + mx];
                    d->raster[p][y * d->nbw[p] + x] = bi;
                    bi++;
                }
            }
    d->sb_start[sbi] = bi;
    // each macro block's blocks
    for (int my = 0; my < fmbh; my++)
        for (int mx = 0; mx < fmbw; mx++) {
            MbInfo *m = &d->mb[mb_at[my * fmbw + mx]];
            for (int j = 0; j < 4; j++)
                m->luma[j] = d->raster[0][(2 * my + j / 2) * d->nbw[0] + 2 * mx + j % 2];
            int n = 0;
            for (int p = 1; p < 3; p++) {
                if (in->pf == 0) {
                    m->chroma[n++] = d->raster[p][my * d->nbw[p] + mx];
                } else if (in->pf == 2) {
                    m->chroma[n++] = d->raster[p][(2 * my) * d->nbw[p] + mx];
                    m->chroma[n++] = d->raster[p][(2 * my + 1) * d->nbw[p] + mx];
                } else {
                    for (int j = 0; j < 4; j++)
                        m->chroma[n++] = d->raster[p][(2 * my + j / 2) * d->nbw[p] + 2 * mx + j % 2];
                }
            }
            m->nchroma = n;
        }
    rt_free(mb_at);
    return true;
}

TheoraDecoder *theora_create(void)
{
    return rt_alloc(sizeof(TheoraDecoder));
}

void theora_destroy(TheoraDecoder *d)
{
    if (!d)
        return;
    rt_free(d->sb_start);
    rt_free(d->blk);
    for (int p = 0; p < 3; p++)
        rt_free(d->raster[p]);
    rt_free(d->mb);
    rt_free(d->coded);
    rt_free(d->mbmode);
    rt_free(d->mv);
    rt_free(d->qii);
    rt_free(d->coeffs);
    rt_free(d->ncoeffs);
    rt_free(d->tis);
    rt_free(d->list);
    rt_free(d->list2);
    rt_free(d->bits);
    rt_free(d->sbflags);
    for (int i = 0; i < 3; i++)
        rt_free(d->frames[i].mem);
    rt_free(d);
}

const TheoraInfo *theora_info(const TheoraDecoder *d)
{
    return &d->info;
}

// 6.4.5. Theora's specification reads each quant range's size (6.4.2 step 7(a)ivD) in ilog(62 - qi) bits, which
// is just enough for the largest size left; Windows' Theora decoder (the Web Media Extensions') reads ilog(63 - qi),
// a bit more where 63 - qi is a power of 2. alt reads it so; *left receives the bits after the last Huffman tree.
static bool read_setup(TheoraDecoder *d, const uint8_t *p, size_t n, bool alt, char *err, size_t errcap, size_t *left)
{
    Bits b;
    b_init(&b, p, n);
    if (!common_header(&b, 0x82)) {
        rt_strcpy(err, errcap, "the Theora setup header is missing");
        return false;
    }
    int nbits = (int)b_read(&b, 3); // 6.4.1 (its steps are missing from the specification; its variables table
    for (int qi = 0; qi < 64; qi++) // gives a 3-bit NBITS, then the 64 values)
        d->lflims[qi] = (uint8_t)b_read(&b, nbits);
    if (!read_quant(d, &b, alt, err, errcap))
        return false;
    memset(d->huff, 0, sizeof(d->huff));
    for (int hti = 0; hti < 80; hti++) {
        HuffTable *t = &d->huff[hti];
        if (!read_tree(&b, t, 0, &t->root)) {
            rt_strcpy(err, errcap, "Theora setup header: a bad Huffman table");
            return false;
        }
        build_look(t);
    }
    if (b_eop(&b)) {
        rt_strcpy(err, errcap, "the Theora setup header is cut short");
        return false;
    }
    *left = 8 * n - (8 * ((size_t)(b.p - b.start) + b.zeros) - (size_t)b.count);
    return true;
}

int theora_header(TheoraDecoder *d, const uint8_t *p, size_t n, char *err, size_t errcap)
{
    Bits b;
    b_init(&b, p, n);
    if (d->headers == 0) { // 6.2
        if (!common_header(&b, 0x80)) {
            rt_strcpy(err, errcap, "not a Theora identification header");
            return -1;
        }
        TheoraInfo *in = &d->info;
        int vmaj = (int)b_read(&b, 8), vmin = (int)b_read(&b, 8);
        in->vrev = (int)b_read(&b, 8);
        if (vmaj != 3 || vmin != 2) {
            rt_snprintf(err, errcap, "Theora version %d.%d (we decode 3.2)", vmaj, vmin);
            return -1;
        }
        in->fmbw = (int)b_read(&b, 16);
        in->fmbh = (int)b_read(&b, 16);
        in->picw = b_read(&b, 24);
        in->pich = b_read(&b, 24);
        in->picx = b_read(&b, 8);
        in->picy = b_read(&b, 8);
        in->frn = b_read(&b, 32);
        in->frd = b_read(&b, 32);
        in->parn = b_read(&b, 24);
        in->pard = b_read(&b, 24);
        in->cs = (int)b_read(&b, 8);
        b_read(&b, 24); // NOMBR
        b_read(&b, 6);  // QUAL
        in->kfgshift = (int)b_read(&b, 5);
        in->pf = (int)b_read(&b, 2);
        int reserved = (int)b_read(&b, 3);
        if (b_eop(&b) || !in->fmbw || !in->fmbh || in->picw + in->picx > (uint32_t)in->fmbw * 16 ||
            in->pich + in->picy > (uint32_t)in->fmbh * 16 || !in->frn || !in->frd || in->pf == 1 || reserved) {
            rt_strcpy(err, errcap, "a Theora identification header we can't use");
            return -1;
        }
        if ((int64_t)in->fmbw * in->fmbh > 512 * 512) { // (8192 x 8192 pixels)
            rt_strcpy(err, errcap, "Theora frames too large");
            return -1;
        }
        d->headers = 1;
        return 0;
    }
    if (d->headers == 1) { // 6.3: nothing in it is needed
        if (!common_header(&b, 0x81)) {
            rt_strcpy(err, errcap, "the Theora comment header is missing");
            return -1;
        }
        d->headers = 2;
        return 0;
    }
    if (d->headers == 2) {
        if (n && p[0] > 0x82 && p[0] & 0x80)
            return 0; // (reserved header types are ignored)
        size_t left;
        bool ok = read_setup(d, p, n, false, err, errcap, &left);
        if (!ok || left >= 8) {
            char alt_err[96];
            size_t alt_left;
            if (read_setup(d, p, n, true, alt_err, sizeof(alt_err), &alt_left) && alt_left < 8) {
                rt_log("theora: the setup header's quantization ranges read as Windows' decoder reads them");
                ok = true;
            } else if (ok) {
                read_setup(d, p, n, false, err, errcap, &left); // (the specification's reading after all)
            }
        }
        if (!ok)
            return -1;
        if (!setup_geometry(d)) {
            rt_strcpy(err, errcap, "out of memory for Theora");
            return -1;
        }
        d->headers = 3;
        return 1;
    }
    return 1;
}

bool theora_is_intra(const uint8_t *p, size_t n)
{
    return n && !(p[0] & 0x80) && !(p[0] & 0x40);
}

void theora_reset(TheoraDecoder *d)
{
    d->have_ref = false;
}

// ---------------------------------------------------------------------------
// Frame decode (chapter 7)

// 7.2.1
static void long_runs(Bits *b, uint8_t *out, size_t nbits)
{
    size_t len = 0;
    if (!nbits)
        return;
    uint32_t bit = b_bit(b);
    for (;;) {
        int rstart, rbits;
        if (!b_bit(b))
            rstart = 1, rbits = 0;
        else if (!b_bit(b))
            rstart = 2, rbits = 1;
        else if (!b_bit(b))
            rstart = 4, rbits = 1;
        else if (!b_bit(b))
            rstart = 6, rbits = 2;
        else if (!b_bit(b))
            rstart = 10, rbits = 3;
        else if (!b_bit(b))
            rstart = 18, rbits = 4;
        else
            rstart = 34, rbits = 12;
        size_t rlen = (size_t)rstart + b_read(b, rbits), n = RT_MIN(rlen, nbits - len); // (too long: damage)
        memset(out + len, (int)bit, n);
        len += n;
        if (len == nbits)
            return;
        bit = rlen == 4129 ? b_bit(b) : bit ^ 1;
    }
}

// 7.2.2
static void short_runs(Bits *b, uint8_t *out, size_t nbits)
{
    size_t len = 0;
    if (!nbits)
        return;
    uint32_t bit = b_bit(b);
    for (;;) {
        int rstart, rbits;
        if (!b_bit(b))
            rstart = 1, rbits = 1;
        else if (!b_bit(b))
            rstart = 3, rbits = 1;
        else if (!b_bit(b))
            rstart = 5, rbits = 1;
        else if (!b_bit(b))
            rstart = 7, rbits = 2;
        else if (!b_bit(b))
            rstart = 11, rbits = 2;
        else
            rstart = 15, rbits = 4;
        size_t rlen = (size_t)rstart + b_read(b, rbits), n = RT_MIN(rlen, nbits - len);
        memset(out + len, (int)bit, n);
        len += n;
        if (len == nbits)
            return;
        bit ^= 1;
    }
}

// 7.3
static void coded_flags(TheoraDecoder *d, Bits *b, int ftype)
{
    if (!ftype) {
        memset(d->coded, 1, (size_t)d->nbs);
        return;
    }
    int nsbs = d->nsbs;
    uint8_t *sbp = d->sbflags;
    long_runs(b, sbp, (size_t)nsbs);
    size_t nfull = 0, npart_blocks = 0;
    for (int sbi = 0; sbi < nsbs; sbi++)
        if (!sbp[sbi])
            nfull++;
        else
            npart_blocks += (size_t)(d->sb_start[sbi + 1] - d->sb_start[sbi]);
    long_runs(b, d->bits, nfull); // SBFCODED of the super blocks not partially coded, in order
    size_t k = 0;
    for (int sbi = 0; sbi < nsbs; sbi++) // now 0 not coded, 1 fully coded, 2 partially coded
        sbp[sbi] = sbp[sbi] ? 2 : d->bits[k++];
    short_runs(b, d->bits, npart_blocks);
    k = 0;
    for (int sbi = 0; sbi < nsbs; sbi++) {
        int first = d->sb_start[sbi], last = d->sb_start[sbi + 1];
        if (sbp[sbi] == 2)
            for (int bi = first; bi < last; bi++)
                d->coded[bi] = d->bits[k++];
        else
            memset(d->coded + first, sbp[sbi], (size_t)(last - first));
    }
}

// 7.4
static void mb_modes(TheoraDecoder *d, Bits *b, int ftype)
{
    if (!ftype) {
        memset(d->mbmode, MODE_INTRA, (size_t)d->nmbs);
        return;
    }
    int scheme = (int)b_read(b, 3);
    uint8_t alphabet[8] = { 0 }; // (a damaged alphabet may leave codes unassigned)
    if (scheme == 0) {
        for (int mode = 0; mode < 8; mode++)
            alphabet[b_read(b, 3)] = (uint8_t)mode;
    } else if (scheme != 7) {
        memcpy(alphabet, mode_alphabet[scheme - 1], 8);
    }
    for (int mbi = 0; mbi < d->nmbs; mbi++) {
        const MbInfo *m = &d->mb[mbi];
        if (!d->coded[m->luma[0]] && !d->coded[m->luma[1]] && !d->coded[m->luma[2]] && !d->coded[m->luma[3]]) {
            d->mbmode[mbi] = MODE_INTER_NOMV;
            continue;
        }
        if (scheme == 7) {
            d->mbmode[mbi] = (uint8_t)b_read(b, 3);
        } else {
            int mi = 0;
            while (mi < 7 && b_bit(b))
                mi++;
            d->mbmode[mbi] = alphabet[mi];
        }
    }
}

// 7.5.1: one component
static int mv_component(Bits *b, int mvmode)
{
    if (mvmode) {
        int v = (int)b_read(b, 5);
        return b_bit(b) ? -v : v;
    }
    int v;
    switch (b_read(b, 3)) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return -1;
    case 3:
        return b_bit(b) ? -2 : 2;
    case 4:
        return b_bit(b) ? -3 : 3;
    case 5:
        v = 4 + (int)b_read(b, 2);
        break;
    case 6:
        v = 8 + (int)b_read(b, 3);
        break;
    default:
        v = 16 + (int)b_read(b, 4);
        break;
    }
    return b_bit(b) ? -v : v;
}

static int round_div(int a, int n) // round(a / n), ties away from 0 (the notation's round)
{
    return a >= 0 ? (2 * a + n) / (2 * n) : -((-2 * a + n) / (2 * n));
}

// 7.5.2
static void motion_vectors(TheoraDecoder *d, Bits *b)
{
    int last1[2] = { 0, 0 }, last2[2] = { 0, 0 };
    int mvmode = (int)b_bit(b);
    int pf = d->info.pf;
    for (int mbi = 0; mbi < d->nmbs; mbi++) {
        const MbInfo *m = &d->mb[mbi];
        int mode = d->mbmode[mbi], mv[2] = { 0, 0 };
        if (mode == MODE_INTER_MV_FOUR) {
            int v[4][2];
            for (int j = 0; j < 4; j++) {
                int bi = m->luma[j];
                if (d->coded[bi]) {
                    mv[0] = mv_component(b, mvmode);
                    mv[1] = mv_component(b, mvmode);
                    v[j][0] = mv[0];
                    v[j][1] = mv[1];
                } else {
                    v[j][0] = v[j][1] = 0;
                }
                d->mv[bi][0] = (int8_t)v[j][0];
                d->mv[bi][1] = (int8_t)v[j][1];
            }
            if (pf == 0) {
                for (int c = 0; c < 2; c++) {
                    int8_t (*o)[2] = &d->mv[m->chroma[c]];
                    for (int k = 0; k < 2; k++)
                        (*o)[k] = (int8_t)round_div(v[0][k] + v[1][k] + v[2][k] + v[3][k], 4);
                }
            } else if (pf == 2) {
                for (int c = 0; c < 4; c++) { // Cb bottom, Cb top, Cr bottom, Cr top
                    int lo = c & 1 ? 2 : 0;
                    for (int k = 0; k < 2; k++)
                        d->mv[m->chroma[c]][k] = (int8_t)round_div(v[lo][k] + v[lo + 1][k], 2);
                }
            } else {
                for (int c = 0; c < 8; c++)
                    for (int k = 0; k < 2; k++)
                        d->mv[m->chroma[c]][k] = (int8_t)v[c & 3][k];
            }
            last2[0] = last1[0], last2[1] = last1[1];
            last1[0] = mv[0], last1[1] = mv[1];
            continue;
        }
        if (mode == MODE_GOLDEN_MV) {
            mv[0] = mv_component(b, mvmode);
            mv[1] = mv_component(b, mvmode);
        } else if (mode == MODE_INTER_MV_LAST2) {
            mv[0] = last2[0], mv[1] = last2[1];
            last2[0] = last1[0], last2[1] = last1[1];
            last1[0] = mv[0], last1[1] = mv[1];
        } else if (mode == MODE_INTER_MV_LAST) {
            mv[0] = last1[0], mv[1] = last1[1];
        } else if (mode == MODE_INTER_MV) {
            mv[0] = mv_component(b, mvmode);
            mv[1] = mv_component(b, mvmode);
            last2[0] = last1[0], last2[1] = last1[1];
            last1[0] = mv[0], last1[1] = mv[1];
        }
        for (int j = 0; j < 4; j++) {
            d->mv[m->luma[j]][0] = (int8_t)mv[0];
            d->mv[m->luma[j]][1] = (int8_t)mv[1];
        }
        for (int c = 0; c < m->nchroma; c++) {
            d->mv[m->chroma[c]][0] = (int8_t)mv[0];
            d->mv[m->chroma[c]][1] = (int8_t)mv[1];
        }
    }
}

// 7.6
static void block_qis(TheoraDecoder *d, Bits *b, int nqis, int ncoded)
{
    for (int i = 0; i < ncoded; i++) // (only coded blocks' are used)
        d->qii[d->list[i]] = 0;
    for (int qii = 0; qii < nqis - 1; qii++) {
        size_t nbits = 0;
        for (int i = 0; i < ncoded; i++)
            nbits += d->qii[d->list[i]] == qii;
        long_runs(b, d->bits, nbits);
        size_t k = 0;
        for (int i = 0; i < ncoded; i++) {
            int bi = d->list[i];
            if (d->qii[bi] == qii)
                d->qii[bi] = (uint8_t)(d->qii[bi] + d->bits[k++]);
        }
    }
}

// 7.7.3, with 7.7.1 and 7.7.2. Every coefficient of a coded block is zeroed first, so only the values tokens give
// are written.
static void dct_coefficients(TheoraDecoder *d, Bits *b, int ncoded)
{
    int32_t *active = d->list2, nactive = ncoded;
    for (int i = 0; i < ncoded; i++) {
        int bi = d->list[i];
        active[i] = bi;
        d->tis[bi] = 0;
        d->ncoeffs[bi] = 0;
        memset(d->coeffs[bi], 0, sizeof(d->coeffs[0]));
    }
    size_t eobs = 0;
    int htil = 0, htic = 0;
    int nlbs = d->nlbs;
    for (int ti = 0; ti < 64; ti++) {
        if (ti <= 1) {
            htil = (int)b_read(b, 4);
            htic = (int)b_read(b, 4);
        }
        int hg = ti == 0 ? 0 : ti <= 5 ? 1 : ti <= 14 ? 2 : ti <= 27 ? 3 : 4; // Table 7.42
        const HuffTable *hl = &d->huff[16 * hg + htil], *hc = &d->huff[16 * hg + htic];
        int32_t kept = 0;
        for (int32_t i = 0; i < nactive; i++) {
            int bi = active[i];
            if (d->tis[bi] != ti) {
                active[kept++] = bi;
                continue;
            }
            d->ncoeffs[bi] = (uint8_t)ti;
            if (eobs) {
                d->tis[bi] = 64;
                eobs--;
                continue;
            }
            int token = read_token(b, bi < nlbs ? hl : hc);
            int16_t *c = d->coeffs[bi];
            int tis = ti;
            if (token < 7) { // 7.7.1
                static const uint8_t eob_base[7] = { 1, 2, 3, 4, 8, 16, 0 }, eob_bits[7] = { 0, 0, 0, 2, 3, 4, 12 };
                eobs = eob_base[token] + b_read(b, eob_bits[token]);
                if (token == 6 && !eobs) { // all the coded blocks still taking tokens, this one among them
                    eobs = (size_t)(nactive - i); // (those after it in this pass, and those waiting for later ones)
                    for (int32_t j = 0; j < kept; j++)
                        eobs += d->tis[active[j]] < 64;
                }
                d->tis[bi] = 64;
                eobs--;
                continue;
            }
            // 7.7.2
            int zeros = 0, value = 0;
            switch (token) {
            case 7:
                zeros = (int)b_read(b, 3) + 1;
                break;
            case 8:
                zeros = (int)b_read(b, 6) + 1;
                break;
            case 9:
                value = 1;
                break;
            case 10:
                value = -1;
                break;
            case 11:
                value = 2;
                break;
            case 12:
                value = -2;
                break;
            case 13:
            case 14:
            case 15:
            case 16:
                value = token - 10;
                if (b_bit(b))
                    value = -value;
                break;
            case 17:
            case 18:
            case 19:
            case 20:
            case 21:
            case 22: {
                static const uint8_t base[6] = { 7, 9, 13, 21, 37, 69 }, mbits[6] = { 1, 2, 3, 4, 5, 9 };
                int sign = (int)b_bit(b);
                value = base[token - 17] + (int)b_read(b, mbits[token - 17]);
                if (sign)
                    value = -value;
                break;
            }
            case 23:
            case 24:
            case 25:
            case 26:
            case 27:
                zeros = token - 22;
                value = b_bit(b) ? -1 : 1;
                break;
            case 28:
            case 29: {
                int sign = (int)b_bit(b);
                zeros = token == 28 ? (int)b_read(b, 2) + 6 : (int)b_read(b, 3) + 10;
                value = sign ? -1 : 1;
                break;
            }
            case 30: {
                int sign = (int)b_bit(b);
                zeros = 1;
                value = 2 + (int)b_bit(b);
                if (sign)
                    value = -value;
                break;
            }
            default: { // 31
                int sign = (int)b_bit(b);
                value = 2 + (int)b_bit(b);
                zeros = 2 + (int)b_bit(b);
                if (sign)
                    value = -value;
                break;
            }
            }
            tis += zeros;
            if (value) {
                if (tis < 64)
                    c[tis] = (int16_t)value;
                tis++;
                d->ncoeffs[bi] = (uint8_t)RT_MIN(tis, 64);
            }
            d->tis[bi] = (uint8_t)RT_MIN(tis, 64); // (past 64: a damaged stream)
            if (d->tis[bi] < 64)
                active[kept++] = bi;
        }
        nactive = kept;
    }
}

// 7.8
static void undo_dc_prediction(TheoraDecoder *d)
{
    for (int p = 0; p < 3; p++) {
        int lastdc[3] = { 0, 0, 0 };
        int nbw = d->nbw[p], nbh = d->nbh[p];
        const int32_t *ras = d->raster[p];
        for (int y = 0; y < nbh; y++)
            for (int x = 0; x < nbw; x++) {
                int bi = ras[y * nbw + x];
                if (!d->coded[bi])
                    continue;
                int rfi = mode_ref[d->mbmode[d->blk[bi].mbi]];
                int pbi[4] = { 0, 0, 0, 0 }, avail = 0;
                // left, lower left, below, lower right
                static const int8_t dx[4] = { -1, -1, 0, 1 }, dy[4] = { 0, -1, -1, -1 };
                for (int k = 0; k < 4; k++) {
                    int nx = x + dx[k], ny = y + dy[k];
                    if (nx < 0 || ny < 0 || nx >= nbw)
                        continue;
                    int bj = ras[ny * nbw + nx];
                    if (d->coded[bj] && mode_ref[d->mbmode[d->blk[bj].mbi]] == rfi) {
                        avail |= 1 << k;
                        pbi[k] = bj;
                    }
                }
                int pred;
                if (!avail) {
                    pred = lastdc[rfi];
                } else {
                    pred = 0;
                    for (int k = 0; k < 4; k++)
                        if (avail & 1 << k)
                            pred += dc_weights[avail][k] * d->coeffs[pbi[k]][0];
                    pred /= dc_div[avail]; // (C's division truncates towards 0, as // does)
                    if ((avail & 7) == 7) {
                        int dl = d->coeffs[pbi[2]][0], l = d->coeffs[pbi[0]][0], ll = d->coeffs[pbi[1]][0];
                        if (abs(pred - dl) > 128)
                            pred = dl;
                        else if (abs(pred - l) > 128)
                            pred = l;
                        else if (abs(pred - ll) > 128)
                            pred = ll;
                    }
                }
                int16_t dc = (int16_t)(d->coeffs[bi][0] + pred);
                d->coeffs[bi][0] = dc;
                lastdc[rfi] = dc;
            }
    }
}

// 7.9.3.1
static inline void idct1(const int16_t *y, int ys, int16_t *x, int xs)
{
    enum { C1 = 64277, C2 = 60547, C3 = 54491, C4 = 46341, C5 = 36410, C6 = 25080, C7 = 12785 };
    enum { S7 = C1, S6 = C2, S5 = C3, S3 = C5, S2 = C6, S1 = C7 };
    int32_t t[8], r;
    t[0] = (int16_t)(y[0] + y[4 * ys]);
    t[0] = C4 * t[0] >> 16;
    t[1] = (int16_t)(y[0] - y[4 * ys]);
    t[1] = C4 * t[1] >> 16;
    t[2] = (C6 * y[2 * ys] >> 16) - (S6 * y[6 * ys] >> 16);
    t[3] = (S6 * y[2 * ys] >> 16) + (C6 * y[6 * ys] >> 16);
    t[4] = (C7 * y[1 * ys] >> 16) - (S7 * y[7 * ys] >> 16);
    t[5] = (C3 * y[5 * ys] >> 16) - (S3 * y[3 * ys] >> 16);
    t[6] = (S3 * y[5 * ys] >> 16) + (C3 * y[3 * ys] >> 16);
    t[7] = (S7 * y[1 * ys] >> 16) + (C7 * y[7 * ys] >> 16);
    r = t[4] + t[5];
    t[5] = (int16_t)(t[4] - t[5]);
    t[5] = C4 * t[5] >> 16;
    t[4] = r;
    r = t[7] + t[6];
    t[6] = (int16_t)(t[7] - t[6]);
    t[6] = C4 * t[6] >> 16;
    t[7] = r;
    r = t[0] + t[3];
    t[3] = t[0] - t[3];
    t[0] = r;
    r = t[1] + t[2];
    t[2] = t[1] - t[2];
    t[1] = r;
    r = t[6] + t[5];
    t[5] = t[6] - t[5];
    t[6] = r;
    x[0] = (int16_t)(t[0] + t[7]);
    x[1 * xs] = (int16_t)(t[1] + t[6]);
    x[2 * xs] = (int16_t)(t[2] + t[5]);
    x[3 * xs] = (int16_t)(t[3] + t[4]);
    x[4 * xs] = (int16_t)(t[3] - t[4]);
    x[5 * xs] = (int16_t)(t[2] - t[5]);
    x[6 * xs] = (int16_t)(t[1] - t[6]);
    x[7 * xs] = (int16_t)(t[0] - t[7]);
}

// 7.9.3.2: res[row][column], the bottom row first
static void idct2(const int16_t dqc[64], int16_t res[64])
{
    int16_t tmp[64];
    for (int ri = 0; ri < 8; ri++)
        idct1(dqc + 8 * ri, 1, tmp + 8 * ri, 1);
    for (int ci = 0; ci < 8; ci++) {
        int16_t x[8];
        idct1(tmp + ci, 8, x, 1);
        for (int ri = 0; ri < 8; ri++)
            res[8 * ri + ci] = (int16_t)((x[ri] + 8) >> 4);
    }
}

static inline uint8_t clamp255(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// 7.9.4 for one coded block
static void reconstruct_block(TheoraDecoder *d, int bi, const Frame *cur, int qi0, const uint8_t *qis)
{
    const BlockInfo *k = &d->blk[bi];
    int p = k->pli, stride = d->stride[p];
    int mode = d->mbmode[k->mbi], qti = mode == MODE_INTRA ? 0 : 1, rfi = mode_ref[mode];
    uint8_t *dst = cur->plane[p] + (size_t)(8 * k->y) * (size_t)stride + 8 * k->x;
    uint8_t pred[64];
    if (!rfi) {
        memset(pred, 128, 64);
    } else {
        const uint8_t *ref = d->frames[rfi == 2 ? d->golden : d->prev].plane[p] + (dst - cur->plane[p]);
        // whole-pixel parts of the vector, truncated towards and away from 0: halves of a pixel, or quarters along a
        // subsampled chroma axis
        int sx = p && d->info.pf != 3 ? 2 : 1, sy = p && d->info.pf == 0 ? 2 : 1;
        int vx = d->mv[bi][0], vy = d->mv[bi][1];
        int ax = abs(vx), ay = abs(vy);
        int mx1 = ax >> sx, mx2 = (ax + (1 << sx) - 1) >> sx, my1 = ay >> sy, my2 = (ay + (1 << sy) - 1) >> sy;
        if (vx < 0)
            mx1 = -mx1, mx2 = -mx2;
        if (vy < 0)
            my1 = -my1, my2 = -my2;
        const uint8_t *r1 = ref + (ptrdiff_t)my1 * stride + mx1;
        if (mx1 == mx2 && my1 == my2) {
            for (int by = 0; by < 8; by++)
                memcpy(pred + 8 * by, r1 + (ptrdiff_t)by * stride, 8);
        } else {
            const uint8_t *r2 = ref + (ptrdiff_t)my2 * stride + mx2;
            for (int by = 0; by < 8; by++)
                for (int bx = 0; bx < 8; bx++)
                    pred[8 * by + bx] = (uint8_t)((r1[by * stride + bx] + r2[by * stride + bx]) >> 1);
        }
    }
    const int16_t *c = d->coeffs[bi];
    if (d->ncoeffs[bi] < 2) {
        int dc = (int16_t)((c[0] * d->qmat[qti][p][qi0][0] + 15) >> 5);
        for (int by = 0; by < 8; by++) {
            uint8_t *o = dst + (ptrdiff_t)by * stride;
            for (int bx = 0; bx < 8; bx++)
                o[bx] = clamp255(pred[8 * by + bx] + dc);
        }
        return;
    }
    // 7.9.2
    int16_t dqc[64], res[64];
    const uint16_t *qdc = d->qmat[qti][p][qi0], *qac = d->qmat[qti][p][qis[d->qii[bi]]];
    dqc[0] = (int16_t)(c[0] * qdc[0]);
    for (int ci = 1; ci < 64; ci++)
        dqc[ci] = (int16_t)(c[zigzag[ci]] * qac[ci]);
    idct2(dqc, res);
    for (int by = 0; by < 8; by++) {
        uint8_t *o = dst + (ptrdiff_t)by * stride;
        for (int bx = 0; bx < 8; bx++)
            o[bx] = clamp255(pred[8 * by + bx] + res[8 * by + bx]);
    }
}

// 7.10: lflim(R, L) for R from -127 to 128 (all a 4-tap response of 8-bit pixels can be)
static void loop_filter(TheoraDecoder *d, const Frame *cur, int l)
{
    int lim[256];
    for (int r = -127; r <= 128; r++) {
        int v;
        if (r <= -2 * l)
            v = 0;
        else if (r <= -l)
            v = -r - 2 * l;
        else if (r < l)
            v = r;
        else if (r < 2 * l)
            v = -r + 2 * l;
        else
            v = 0;
        lim[r + 127] = v;
    }
    for (int p = 0; p < 3; p++) {
        int stride = d->stride[p], nbw = d->nbw[p], nbh = d->nbh[p];
        const int32_t *ras = d->raster[p];
        uint8_t *plane = cur->plane[p];
        for (int y = 0; y < nbh; y++)
            for (int x = 0; x < nbw; x++) {
                if (!d->coded[ras[y * nbw + x]])
                    continue;
                uint8_t *blk = plane + (ptrdiff_t)(8 * y) * stride + 8 * x;
                for (int edge = 0; edge < 4; edge++) {
                    uint8_t *f; // the first of the four pixels across the edge
                    int step, along; // across the edge, along it
                    if (edge == 0) { // left (7.10.1)
                        if (x == 0)
                            continue;
                        f = blk - 2, step = 1, along = stride;
                    } else if (edge == 1) { // bottom (7.10.2)
                        if (y == 0)
                            continue;
                        f = blk - 2 * stride, step = stride, along = 1;
                    } else if (edge == 2) { // right, where the block there isn't coded
                        if (x + 1 >= nbw || d->coded[ras[y * nbw + x + 1]])
                            continue;
                        f = blk + 6, step = 1, along = stride;
                    } else { // top, likewise
                        if (y + 1 >= nbh || d->coded[ras[(y + 1) * nbw + x]])
                            continue;
                        f = blk + 6 * stride, step = stride, along = 1;
                    }
                    for (int i = 0; i < 8; i++, f += along) {
                        int r = (f[0] - 3 * f[step] + 3 * f[2 * step] - f[3 * step] + 4) >> 3;
                        int v = lim[r + 127];
                        f[step] = clamp255(f[step] + v);
                        f[2 * step] = clamp255(f[2 * step] - v);
                    }
                }
            }
    }
}

// The borders: each plane's edge pixels repeated PAD pixels out
static void extend_borders(TheoraDecoder *d, const Frame *f)
{
    for (int p = 0; p < 3; p++) {
        int stride = d->stride[p], w = d->pw[p], h = d->ph[p];
        uint8_t *plane = f->plane[p];
        for (int y = 0; y < h; y++) {
            uint8_t *row = plane + (ptrdiff_t)y * stride;
            memset(row - PAD, row[0], PAD);
            memset(row + w, row[w - 1], PAD);
        }
        for (int i = 1; i <= PAD; i++) {
            memcpy(plane - (ptrdiff_t)i * stride - PAD, plane - PAD, (size_t)(w + 2 * PAD));
            memcpy(plane + (ptrdiff_t)(h - 1 + i) * stride - PAD, plane + (ptrdiff_t)(h - 1) * stride - PAD,
                   (size_t)(w + 2 * PAD));
        }
    }
}

static void image_of(const TheoraDecoder *d, const Frame *f, TheoraImage *out)
{
    for (int p = 0; p < 3; p++) {
        out->plane[p] = f->plane[p];
        out->stride[p] = d->stride[p];
        out->width[p] = d->pw[p];
        out->height[p] = d->ph[p];
    }
}

bool theora_decode(TheoraDecoder *d, const uint8_t *p, size_t n, TheoraImage *out)
{
    if (d->headers < 3)
        return false;
    if (!n) { // 7.11: an inter frame with no coded blocks, which is the previous frame again
        if (!d->have_ref)
            return false;
        image_of(d, &d->frames[d->prev], out);
        return true;
    }
    Bits b;
    b_init(&b, p, n);
    // 7.1
    if (b_bit(&b))
        return false; // (a header)
    int ftype = (int)b_bit(&b);
    uint8_t qis[3];
    int nqis = 1;
    qis[0] = (uint8_t)b_read(&b, 6);
    if (b_bit(&b)) {
        qis[nqis++] = (uint8_t)b_read(&b, 6);
        if (b_bit(&b))
            qis[nqis++] = (uint8_t)b_read(&b, 6);
    }
    if (!ftype && b_read(&b, 3))
        return false; // (reserved bits: a frame this specification doesn't decode)
    if (ftype && !d->have_ref)
        return false;

    coded_flags(d, &b, ftype);
    mb_modes(d, &b, ftype);
    if (ftype)
        motion_vectors(d, &b);
    int ncoded = 0;
    for (int bi = 0; bi < d->nbs; bi++)
        if (d->coded[bi])
            d->list[ncoded++] = bi;
    block_qis(d, &b, nqis, ncoded);
    dct_coefficients(d, &b, ncoded);
    undo_dc_prediction(d);

    // the frame being made: neither reference
    int ci = 0;
    while (d->have_ref && (ci == d->golden || ci == d->prev))
        ci++;
    Frame *cur = &d->frames[ci];
    if (ftype) { // uncoded blocks are the previous frame's (7.9.4 (e))
        const Frame *prev = &d->frames[d->prev];
        for (int pl = 0; pl < 3; pl++) {
            int stride = d->stride[pl];
            for (int bi = d->first_block[pl]; bi < d->first_block[pl + 1]; bi++) {
                if (d->coded[bi])
                    continue;
                size_t off = (size_t)(8 * d->blk[bi].y) * (size_t)stride + 8 * d->blk[bi].x;
                for (int by = 0; by < 8; by++)
                    memcpy(cur->plane[pl] + off + (size_t)by * (size_t)stride,
                           prev->plane[pl] + off + (size_t)by * (size_t)stride, 8);
            }
        }
    }
    for (int i = 0; i < ncoded; i++)
        reconstruct_block(d, d->list[i], cur, qis[0], qis);
    int l = d->lflims[qis[0]];
    if (l)
        loop_filter(d, cur, l);
    extend_borders(d, cur);
    if (!ftype)
        d->golden = ci;
    d->prev = ci;
    d->have_ref = true;
    image_of(d, cur, out);
    return true;
}
