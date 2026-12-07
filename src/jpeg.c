// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// jpeg.c - JPEG decoding. See jpeg.h.
//
// Markers (T.81 B.1): SOI, then segments, each 0xFF, a code and (but for SOI, EOI and RSTn) a 16-bit length that
// counts itself: DQT (quantization tables, 8- or 16-bit, in zigzag order), DHT (Huffman tables: how many codes of
// each length 1-16, then the symbols in code order), DRI (the restart interval, in MCUs), SOFn (the frame: precision,
// size, and each component's ID, sampling factors H and V and quantization table), SOS (a scan: its components with
// their DC and AC tables, the spectral band Ss-Se, and the successive approximation bits Ah, Al), then the scan's
// entropy-coded data, where a 0xFF byte is followed by a 0x00 that isn't data, and RSTn markers come every so many
// MCUs (the bits start afresh on a byte, the DC predictions go back to 0). APP1 "Exif" holds a TIFF directory whose
// Orientation tag (0x0112) says how to turn the picture; APP14 "Adobe" says whether three components are YCbCr, four
// CMYK or YCCK (and that they're stored inverted); APP2 "ICC_PROFILE" carries an ICC profile in numbered pieces.
//
// The picture is cut into MCUs: in a scan of several components, each MCU holds H x V blocks of 8x8 of each
// component (Hmax x Vmax of the largest); a scan of one component goes block by block over that component's own
// extent. Sequential scans code each block whole: the DC coefficient as the difference from the block before (a
// size category, then that many bits), the 63 AC ones in zigzag order as (zero run, size) symbols with the value's
// bits after, 0x00 ending the block and 0xF0 standing for 16 zeros. Progressive ones (Annex G) send the DC
// coefficients first, shifted right by Al, then the bits below, one a scan; and bands of AC coefficients, the first
// time as in sequential coding but with runs of empty blocks (EOBn: 2^n blocks and n more bits) and the values
// shifted by Al, later one bit a scan: for each coefficient already non-zero a correction bit, and for one that
// becomes non-zero its sign.
//
// Coefficients are kept for the whole picture, dequantized at the end and turned into samples by the inverse DCT
// computed as the formula has it (in floating point, rounded once at the end), not a fast fixed-point
// approximation. Chroma is upsampled by interpolating between the nearest samples (or repeated, jpeg_smooth_upsampling
// false), and YCbCr converted to RGB as JFIF (T.871) gives it.
#include "jpeg.h"

#define MAX_PIXELS (1u << 27)

bool jpeg_smooth_upsampling = true;

static const uint8_t zigzag[64 + 16] = { // natural index of the k'th coefficient in zigzag order (then guards)
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,
    6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31,
    39, 46, 53, 60, 61, 54, 47, 55, 62, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63,
};

// T.81 Annex K.3's tables: Motion JPEG frames leave them out (and some writers of stills too)
static const uint8_t k3_dc_luma_bits[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t k3_dc_chroma_bits[16] = { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 };
static const uint8_t k3_dc_vals[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static const uint8_t k3_ac_luma_bits[16] = { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d };
static const uint8_t k3_ac_luma_vals[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
    0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09,
    0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65,
    0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9,
    0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
    0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};
static const uint8_t k3_ac_chroma_bits[16] = { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77 };
static const uint8_t k3_ac_chroma_vals[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32,
    0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16,
    0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86,
    0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8,
    0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

#define FAST 9

typedef struct Huff {
    bool defined;
    uint16_t fast[1 << FAST]; // length << 8 | symbol, 0: a longer code (or none)
    int32_t maxcode[18];      // the last code of each length, -1 for none (F.2.2.3's MAXCODE)
    int32_t mincode[17];
    int32_t valptr[17];
    uint8_t vals[256];
} Huff;

typedef struct Comp {
    int id, h, v, tq;
    int bw, bh;            // blocks of the component's own extent
    int bstride, brows;    // blocks stored: the MCUs' (interleaved scans cover these)
    int16_t *coef;         // brows x bstride blocks of 64, natural order
    int dc_pred;
    int td, ta;            // the scan's tables
    bool in_frame_scans;   // some scan coded it
} Comp;

typedef struct Bits {
    const uint8_t *d;
    size_t n, pos;
    uint64_t buf; // bits left-aligned
    int cnt;
    bool marker;  // reached a marker (or the end): zeros from here
    int virt;     // zero bits put in after it
} Bits;

// Whether decoding has used bits past the scan's data
static bool ran_out(const Bits *b)
{
    return b->virt > b->cnt;
}

typedef struct Jpeg {
    const uint8_t *d;
    size_t n;
    uint16_t qt[4][64]; // natural order
    bool qt_defined[4];
    Huff dc[4], ac[4];
    int restart;
    int width, height, ncomp, hmax, vmax, mcux, mcuy;
    bool progressive, frame;
    Comp comp[4];
    int eobrun;
    int orientation;
    int adobe_transform; // -1: no APP14
    bool jfif;
    bool damaged;
    const uint8_t *icc_part[256]; // APP2 ICC_PROFILE's pieces, by their sequence numbers (from 1)
    uint32_t icc_len[256];
    int icc_count;
    char err[96];
} Jpeg;

static uint32_t be16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

bool jpeg_is(const uint8_t *data, size_t size)
{
    return size >= 3 && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff;
}

// ---------------------------------------------------------------------------
// Huffman tables (Annex C, F.2.2.3)

static bool huff_build(Huff *h, const uint8_t bits[16], const uint8_t *vals, int nvals)
{
    memset(h, 0, sizeof(*h));
    int count = 0;
    for (int l = 0; l < 16; l++)
        count += bits[l];
    if (count > 256 || count > nvals)
        return false;
    memcpy(h->vals, vals, (size_t)count);
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        int n = bits[l - 1];
        h->valptr[l] = k;
        h->mincode[l] = code;
        for (int i = 0; i < n; i++, k++, code++) {
            if (l <= FAST) {
                int first = code << (FAST - l), last = first + (1 << (FAST - l));
                for (int j = first; j < last && j < (1 << FAST); j++)
                    h->fast[j] = (uint16_t)(l << 8 | h->vals[k]);
            }
        }
        h->maxcode[l] = n ? code - 1 : -1;
        if (code > (1 << l))
            return false; // more codes than the length holds
        code <<= 1;
    }
    h->maxcode[17] = 0x7fffffff;
    h->defined = true;
    return true;
}

static void fill(Bits *b)
{
    while (b->cnt <= 56) {
        unsigned byte = 0;
        if (b->pos >= b->n)
            b->marker = true;
        if (b->marker)
            b->virt += 8;
        else {
            byte = b->d[b->pos];
            if (byte == 0xff) {
                unsigned next = b->pos + 1 < b->n ? b->d[b->pos + 1] : 0xd9;
                if (next == 0x00) {
                    b->pos += 2;
                } else if (next == 0xff) { // fill bytes before a marker
                    b->pos++;
                    continue;
                } else {
                    b->marker = true; // (not consumed: the scan's end or a restart)
                    b->virt += 8;
                    byte = 0;
                }
            } else {
                b->pos++;
            }
        }
        b->buf |= (uint64_t)byte << (56 - b->cnt);
        b->cnt += 8;
    }
}

static inline unsigned getbits(Bits *b, int n)
{
    if (!n)
        return 0;
    if (b->cnt < n)
        fill(b);
    unsigned v = (unsigned)(b->buf >> (64 - n));
    b->buf <<= n;
    b->cnt -= n;
    return v;
}

static inline int extend(unsigned v, int s)
{
    return s && v < (1u << (s - 1)) ? (int)v - (1 << s) + 1 : (int)v;
}

static inline int decode(Bits *b, const Huff *h)
{
    if (b->cnt < 16)
        fill(b);
    int f = h->fast[b->buf >> (64 - FAST)];
    if (f) {
        b->buf <<= f >> 8;
        b->cnt -= f >> 8;
        return f & 255;
    }
    int32_t code = (int32_t)(b->buf >> (64 - 16));
    for (int l = FAST + 1; l <= 16; l++) {
        int32_t c = code >> (16 - l);
        if (h->maxcode[l] >= 0 && c <= h->maxcode[l] && c >= h->mincode[l]) {
            b->buf <<= l;
            b->cnt -= l;
            return h->vals[h->valptr[l] + c - h->mincode[l]];
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Blocks

static bool block_sequential(Jpeg *j, Bits *b, Comp *c, int16_t *blk)
{
    int t = decode(b, &j->dc[c->td]);
    if (t < 0 || t > 16)
        return false;
    c->dc_pred += extend(getbits(b, t), t);
    blk[0] = (int16_t)c->dc_pred;
    const Huff *ac = &j->ac[c->ta];
    for (int k = 1; k < 64;) {
        int rs = decode(b, ac);
        if (rs < 0)
            return false;
        int r = rs >> 4, s = rs & 15;
        if (s) {
            k += r;
            if (k > 63)
                return false;
            blk[zigzag[k]] = (int16_t)extend(getbits(b, s), s);
            k++;
        } else {
            if (r != 15)
                break;
            k += 16;
        }
    }
    return true;
}

static bool block_dc_first(Jpeg *j, Bits *b, Comp *c, int16_t *blk, int al)
{
    int t = decode(b, &j->dc[c->td]);
    if (t < 0 || t > 16)
        return false;
    c->dc_pred += extend(getbits(b, t), t);
    blk[0] = (int16_t)(c->dc_pred * (1 << al));
    return true;
}

static void block_dc_refine(Bits *b, int16_t *blk, int al)
{
    if (getbits(b, 1))
        blk[0] = (int16_t)(blk[0] | (1 << al));
}

static bool block_ac_first(Jpeg *j, Bits *b, const Comp *c, int16_t *blk, int ss, int se, int al)
{
    if (j->eobrun > 0) {
        j->eobrun--;
        return true;
    }
    const Huff *ac = &j->ac[c->ta];
    for (int k = ss; k <= se;) {
        int rs = decode(b, ac);
        if (rs < 0)
            return false;
        int r = rs >> 4, s = rs & 15;
        if (s) {
            k += r;
            if (k > se)
                return false;
            blk[zigzag[k]] = (int16_t)(extend(getbits(b, s), s) * (1 << al));
            k++;
        } else if (r < 15) { // EOBr: this block and (2^r - 1 + r bits) more end here
            j->eobrun = (1 << r) - 1 + (int)getbits(b, r);
            break;
        } else {
            k += 16;
        }
    }
    return true;
}

// G.1.2.3: one more bit of the band's coefficients
static bool block_ac_refine(Jpeg *j, Bits *b, const Comp *c, int16_t *blk, int ss, int se, int al)
{
    int p1 = 1 << al, m1 = -1 * (1 << al);
    int k = ss;
    if (j->eobrun <= 0) {
        const Huff *ac = &j->ac[c->ta];
        for (; k <= se; k++) {
            int rs = decode(b, ac);
            if (rs < 0)
                return false;
            int r = rs >> 4, s = rs & 15, val = 0;
            if (s) {
                if (s != 1)
                    return false;
                val = getbits(b, 1) ? p1 : m1;
            } else if (r != 15) { // EOBr: the rest of this band, and of the blocks after, get corrections only
                j->eobrun = (1 << r) + (int)getbits(b, r);
                break;
            }
            // past r coefficients that are still zero (correcting the non-zero ones on the way) to the new one
            for (; k <= se; k++) {
                int16_t *coef = &blk[zigzag[k]];
                if (*coef) {
                    if (getbits(b, 1) && !(*coef & p1))
                        *coef = (int16_t)(*coef + (*coef >= 0 ? p1 : m1));
                } else if (--r < 0) {
                    break;
                }
            }
            if (val && k <= se)
                blk[zigzag[k]] = (int16_t)val;
        }
    }
    if (j->eobrun > 0) {
        for (; k <= se; k++) {
            int16_t *coef = &blk[zigzag[k]];
            if (*coef && getbits(b, 1) && !(*coef & p1))
                *coef = (int16_t)(*coef + (*coef >= 0 ? p1 : m1));
        }
        j->eobrun--;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Scans

// After a restart interval: the RSTn marker at the bits' position (or, when damaged, the next one)
static bool restart(Bits *b)
{
    b->buf = 0;
    b->cnt = 0;
    b->marker = false;
    b->virt = 0;
    size_t p = b->pos;
    while (p + 1 < b->n && !(b->d[p] == 0xff && b->d[p + 1] >= 0xd0 && b->d[p + 1] <= 0xd7)) {
        if (b->d[p] == 0xff && b->d[p + 1] != 0 && b->d[p + 1] != 0xff)
            return false; // another marker: the scan ended early
        p++;
    }
    if (p + 1 >= b->n)
        return false;
    b->pos = p + 2;
    return true;
}

static int16_t *block_at(Comp *c, int bx, int by)
{
    return c->coef + ((size_t)by * c->bstride + bx) * 64;
}

static bool decode_scan(Jpeg *j, size_t *pos, Comp **sc, int ns, int ss, int se, int ah, int al)
{
    Bits b = { j->d, j->n, *pos, 0, 0, false, 0 };
    for (int i = 0; i < ns; i++)
        sc[i]->dc_pred = 0;
    j->eobrun = 0;
    bool single = ns == 1;
    int units_w = single ? sc[0]->bw : j->mcux, units_h = single ? sc[0]->bh : j->mcuy;
    long total = (long)units_w * units_h, done = 0;
    bool ok = true;
    for (long u = 0; u < total && ok; u++) {
        if (j->restart && u && u % j->restart == 0) {
            if (ran_out(&b) || !restart(&b)) {
                ok = false;
                break;
            }
            for (int i = 0; i < ns; i++)
                sc[i]->dc_pred = 0;
            j->eobrun = 0;
        }
        int ux = (int)(u % units_w), uy = (int)(u / units_w);
        for (int i = 0; i < ns && ok; i++) {
            Comp *c = sc[i];
            int bh = single ? 1 : c->v, bw = single ? 1 : c->h;
            for (int y = 0; y < bh && ok; y++)
                for (int x = 0; x < bw && ok; x++) {
                    int16_t *blk = single ? block_at(c, ux, uy) : block_at(c, ux * c->h + x, uy * c->v + y);
                    if (!j->progressive)
                        ok = block_sequential(j, &b, c, blk);
                    else if (ss == 0 && ah)
                        block_dc_refine(&b, blk, al);
                    else if (ss == 0)
                        ok = block_dc_first(j, &b, c, blk, al);
                    else
                        ok = ah ? block_ac_refine(j, &b, c, blk, ss, se, al) : block_ac_first(j, &b, c, blk, ss, se, al);
                }
        }
        if (ran_out(&b)) // the data ended before the scan did: this MCU's last blocks are made up
            ok = false;
        if (ok)
            done++;
    }
    if (!ok || done < total)
        j->damaged = true;
    // on to the marker after the scan's data
    size_t p = b.pos;
    while (p + 1 < j->n && !(j->d[p] == 0xff && j->d[p + 1] != 0 && j->d[p + 1] != 0xff &&
                             !(j->d[p + 1] >= 0xd0 && j->d[p + 1] <= 0xd7)))
        p++;
    *pos = p;
    return true;
}

// ---------------------------------------------------------------------------
// Segments

static bool fail(Jpeg *j, const char *why)
{
    rt_strcpy(j->err, sizeof(j->err), why);
    return false;
}

static void exif_orientation(Jpeg *j, const uint8_t *p, size_t n)
{
    if (n < 6 + 8 || memcmp(p, "Exif\0\0", 6))
        return;
    p += 6, n -= 6;
    bool le = p[0] == 'I' && p[1] == 'I';
    if (!le && !(p[0] == 'M' && p[1] == 'M'))
        return;
#define U16(q) (le ? (uint32_t)(q)[0] | (uint32_t)(q)[1] << 8 : be16(q))
#define U32(q) (le ? U16(q) | U16((q) + 2) << 16 : U16(q) << 16 | U16((q) + 2))
    uint32_t ifd = U32(p + 4);
    if (ifd + 2 > n)
        return;
    uint32_t count = U16(p + ifd);
    for (uint32_t i = 0; i < count && ifd + 2 + 12 * (i + 1) <= n; i++) {
        const uint8_t *e = p + ifd + 2 + 12 * i;
        if (U16(e) == 0x0112 && U16(e + 2) == 3) {
            uint32_t o = U16(e + 8);
            if (o >= 1 && o <= 8)
                j->orientation = (int)o;
        }
    }
#undef U16
#undef U32
}

static bool frame_header(Jpeg *j, const uint8_t *p, uint32_t len, int sof)
{
    if (j->frame)
        return fail(j, "a second frame");
    if (len < 6 || p[0] != 8)
        return fail(j, p[0] == 12 ? "12-bit samples" : "a broken frame header");
    j->height = (int)be16(p + 1);
    j->width = (int)be16(p + 3);
    j->ncomp = p[5];
    j->progressive = sof == 2;
    if (!j->height)
        return fail(j, "the height given later (DNL)");
    if (!j->width || (j->ncomp != 1 && j->ncomp != 3 && j->ncomp != 4))
        return fail(j, "a broken frame header");
    if ((uint64_t)j->width * j->height > MAX_PIXELS)
        return fail(j, "too big a picture");
    if (len < 6 + 3u * (uint32_t)j->ncomp)
        return fail(j, "a broken frame header");
    j->hmax = j->vmax = 1;
    for (int i = 0; i < j->ncomp; i++) {
        Comp *c = &j->comp[i];
        c->id = p[6 + 3 * i];
        c->h = p[7 + 3 * i] >> 4;
        c->v = p[7 + 3 * i] & 15;
        c->tq = p[8 + 3 * i] & 3;
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4)
            return fail(j, "bad sampling factors");
        j->hmax = RT_MAX(j->hmax, c->h);
        j->vmax = RT_MAX(j->vmax, c->v);
    }
    j->mcux = (j->width + 8 * j->hmax - 1) / (8 * j->hmax);
    j->mcuy = (j->height + 8 * j->vmax - 1) / (8 * j->vmax);
    for (int i = 0; i < j->ncomp; i++) {
        Comp *c = &j->comp[i];
        int cw = (j->width * c->h + j->hmax - 1) / j->hmax, ch = (j->height * c->v + j->vmax - 1) / j->vmax;
        c->bw = (cw + 7) / 8;
        c->bh = (ch + 7) / 8;
        c->bstride = j->mcux * c->h;
        c->brows = j->mcuy * c->v;
        c->coef = rt_alloc((size_t)c->bstride * c->brows * 64 * sizeof(int16_t));
        if (!c->coef)
            return fail(j, "out of memory");
    }
    j->frame = true;
    return true;
}

// The whole file into coefficients
static bool parse(Jpeg *j, const uint8_t *d, size_t n)
{
    j->d = d;
    j->n = n;
    j->orientation = 1;
    j->adobe_transform = -1;
    if (!jpeg_is(d, n))
        return fail(j, "not a JPEG");
    // Annex K's tables until the file defines its own
    huff_build(&j->dc[0], k3_dc_luma_bits, k3_dc_vals, 12);
    huff_build(&j->dc[1], k3_dc_chroma_bits, k3_dc_vals, 12);
    huff_build(&j->ac[0], k3_ac_luma_bits, k3_ac_luma_vals, 162);
    huff_build(&j->ac[1], k3_ac_chroma_bits, k3_ac_chroma_vals, 162);
    size_t pos = 2;
    bool scanned = false;
    while (pos + 4 <= n) {
        if (d[pos] != 0xff) { // junk between segments: on to the next marker
            pos++;
            continue;
        }
        int m = d[pos + 1];
        if (m == 0xff) {
            pos++;
            continue;
        }
        pos += 2;
        if (m == 0xd9) // EOI
            break;
        if (m == 0x01 || (m >= 0xd0 && m <= 0xd7)) // TEM, a stray RSTn
            continue;
        uint32_t len = be16(d + pos);
        if (len < 2 || pos + len > n) {
            j->damaged = true;
            break;
        }
        const uint8_t *p = d + pos + 2;
        uint32_t plen = len - 2;
        pos += len;
        switch (m) {
        case 0xc0:
        case 0xc1:
        case 0xc2:
            if (!frame_header(j, p, plen, m - 0xc0))
                return false;
            break;
        case 0xc3:
        case 0xc5:
        case 0xc6:
        case 0xc7:
        case 0xc9:
        case 0xca:
        case 0xcb:
        case 0xcd:
        case 0xce:
        case 0xcf:
            return fail(j, m >= 0xc9 ? "arithmetic coding" : m == 0xc3 ? "lossless coding" : "hierarchical coding");
        case 0xc4: // DHT
            for (uint32_t i = 0; i + 17 <= plen;) {
                int tc = p[i] >> 4, th = p[i] & 15, count = 0;
                for (int l = 0; l < 16; l++)
                    count += p[i + 1 + l];
                if (tc > 1 || th > 3 || i + 17 + (uint32_t)count > plen ||
                    !huff_build(tc ? &j->ac[th] : &j->dc[th], p + i + 1, p + i + 17, count))
                    return fail(j, "a broken Huffman table");
                i += 17 + (uint32_t)count;
            }
            break;
        case 0xdb: // DQT
            for (uint32_t i = 0; i < plen;) {
                int pq = p[i] >> 4, tq = p[i] & 15;
                uint32_t size = pq ? 128 : 64;
                if (tq > 3 || pq > 1 || i + 1 + size > plen)
                    return fail(j, "a broken quantization table");
                for (int k = 0; k < 64; k++)
                    j->qt[tq][zigzag[k]] = (uint16_t)(pq ? be16(p + i + 1 + 2 * k) : p[i + 1 + k]);
                j->qt_defined[tq] = true;
                i += 1 + size;
            }
            break;
        case 0xdd: // DRI
            if (plen >= 2)
                j->restart = (int)be16(p);
            break;
        case 0xda: { // SOS
            if (!j->frame)
                return fail(j, "a scan before the frame");
            int ns = plen ? p[0] : 0;
            if (ns < 1 || ns > 4 || plen < 4 + 2u * (uint32_t)ns)
                return fail(j, "a broken scan header");
            Comp *sc[4];
            for (int i = 0; i < ns; i++) {
                sc[i] = NULL;
                for (int k = 0; k < j->ncomp; k++)
                    if (j->comp[k].id == p[1 + 2 * i])
                        sc[i] = &j->comp[k];
                if (!sc[i])
                    return fail(j, "a scan of a component the frame hasn't");
                sc[i]->td = p[2 + 2 * i] >> 4 & 3;
                sc[i]->ta = p[2 + 2 * i] & 3;
                sc[i]->in_frame_scans = true;
            }
            int ss = p[1 + 2 * ns], se = p[2 + 2 * ns], ah = p[3 + 2 * ns] >> 4, al = p[3 + 2 * ns] & 15;
            if (!j->progressive) {
                ss = 0, se = 63, ah = al = 0;
            } else if (ss > se || se > 63 || (ss == 0 && se != 0) || (ss > 0 && ns != 1) || al > 13 || ah > 13) {
                return fail(j, "a broken progressive scan");
            }
            for (int i = 0; i < ns; i++)
                if ((ss == 0 && !j->dc[sc[i]->td].defined) || (se > 0 && !j->ac[sc[i]->ta].defined))
                    return fail(j, "a scan without its Huffman table");
            decode_scan(j, &pos, sc, ns, ss, se, ah, al);
            scanned = true;
            break;
        }
        case 0xe1: // APP1
            exif_orientation(j, p, plen);
            break;
        case 0xe0:
            if (plen >= 5 && !memcmp(p, "JFIF\0", 5))
                j->jfif = true;
            break;
        case 0xee: // APP14
            if (plen >= 12 && !memcmp(p, "Adobe", 5))
                j->adobe_transform = p[11];
            break;
        case 0xe2: // APP2: an ICC profile, in pieces (ICC.1 Annex B.4)
            if (plen >= 14 && !memcmp(p, "ICC_PROFILE\0", 12) && p[12] >= 1 && p[12] <= p[13]) {
                j->icc_part[p[12]] = p + 14;
                j->icc_len[p[12]] = plen - 14;
                j->icc_count = p[13];
            }
            break;
        default: break;
        }
    }
    if (!j->frame)
        return fail(j, "no frame");
    if (!scanned)
        return fail(j, "no picture data");
    return true;
}

static void release(Jpeg *j)
{
    for (int i = 0; i < 4; i++)
        rt_free(j->comp[i].coef);
}

// ---------------------------------------------------------------------------
// Samples

static float idct_c[8][8]; // C(u)/2 cos((2x + 1) u pi / 16), [u][x]
static volatile bool idct_ready;

static void idct_init(void)
{
    if (idct_ready)
        return;
    for (int u = 0; u < 8; u++)
        for (int x = 0; x < 8; x++)
            idct_c[u][x] = (float)((u ? 0.5 : 0.5 / rt_sqrt(2.0)) * rt_cos((2 * x + 1) * u * RT_PI / 16));
    idct_ready = true; // (the same values each time: a race only writes them twice)
}

// A dequantized block into 8x8 samples (level shift 128, rounded, clamped)
static void idct_block(const int16_t *blk, const uint16_t *q, uint8_t *out, size_t stride)
{
    float f[64], t[64];
    bool ac = false;
    for (int i = 1; i < 64; i++)
        ac |= blk[i] != 0;
    if (!ac) { // a flat block
        float v = (float)(blk[0] * q[0]) / 8.0f + 128.0f;
        int s = (int)(v + 0.5f - (v < -0.5f ? 1.0f : 0.0f));
        s = RT_CLAMP(s, 0, 255);
        for (int y = 0; y < 8; y++)
            memset(out + (size_t)y * stride, s, 8);
        return;
    }
    for (int i = 0; i < 64; i++)
        f[i] = (float)(blk[i] * q[i]);
    for (int v = 0; v < 8; v++) { // rows: t[v][x] = sum_u f[v][u] c[u][x]
        const float *r = f + 8 * v;
        bool any = false;
        for (int u = 0; u < 8; u++)
            any |= r[u] != 0;
        for (int x = 0; x < 8; x++) {
            float s = 0;
            if (any)
                for (int u = 0; u < 8; u++)
                    s += r[u] * idct_c[u][x];
            t[8 * v + x] = s;
        }
    }
    for (int y = 0; y < 8; y++) // columns: out[y][x] = sum_v t[v][x] c[v][y]
        for (int x = 0; x < 8; x++) {
            float s = 128.0f;
            for (int v = 0; v < 8; v++)
                s += t[8 * v + x] * idct_c[v][y];
            int r = s >= 0 ? (int)(s + 0.5f) : 0;
            out[(size_t)y * stride + x] = (uint8_t)RT_MIN(r, 255);
        }
}

static bool to_planes(Jpeg *j, JpegPlanes *out)
{
    idct_init();
    memset(out, 0, sizeof(*out));
    size_t total = 0;
    for (int i = 0; i < j->ncomp; i++)
        total += (size_t)j->comp[i].bstride * 8 * (size_t)j->comp[i].brows * 8;
    uint8_t *mem = rt_alloc(total);
    if (!mem)
        return false;
    out->mem = mem;
    out->width = (uint32_t)j->width;
    out->height = (uint32_t)j->height;
    out->components = j->ncomp;
    out->hmax = j->hmax;
    out->vmax = j->vmax;
    out->damaged = j->damaged;
    out->rgb = j->ncomp == 3 && (j->adobe_transform == 0 ||
                                 (j->adobe_transform < 0 && !j->jfif && j->comp[0].id == 'R' &&
                                  j->comp[1].id == 'G' && j->comp[2].id == 'B'));
    out->adobe_transform = j->adobe_transform;
    for (int i = 0; i < j->ncomp; i++) {
        Comp *c = &j->comp[i];
        size_t stride = (size_t)c->bstride * 8;
        out->plane[i] = mem;
        out->stride[i] = (uint32_t)stride;
        out->pw[i] = (uint32_t)((j->width * c->h + j->hmax - 1) / j->hmax);
        out->ph[i] = (uint32_t)((j->height * c->v + j->vmax - 1) / j->vmax);
        out->h[i] = c->h;
        out->v[i] = c->v;
        const uint16_t *q = j->qt[c->tq];
        for (int by = 0; by < c->bh; by++)
            for (int bx = 0; bx < c->bw; bx++)
                idct_block(block_at(c, bx, by), q, mem + (size_t)by * 8 * stride + (size_t)bx * 8, stride);
        mem += stride * (size_t)c->brows * 8;
    }
    return true;
}

void jpeg_free_planes(JpegPlanes *p)
{
    rt_free(p->mem);
    memset(p, 0, sizeof(*p));
}

bool jpeg_decode_planes(const uint8_t *data, size_t size, JpegPlanes *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    Jpeg *j = rt_alloc(sizeof(*j));
    if (!j) {
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    bool ok = parse(j, data, size) && to_planes(j, out);
    if (!ok)
        rt_strcpy(err, errcap, j->err[0] ? j->err : "out of memory");
    release(j);
    rt_free(j);
    return ok;
}

// Component i's sample for full-resolution pixel (x, y): repeated, or interpolated between the nearest ones with
// the samples sited in the middle of the pixels they cover (JFIF)
static void upsample_row(const JpegPlanes *p, int i, uint32_t y, uint8_t *row)
{
    int sx = p->hmax / p->h[i], sy = p->vmax / p->v[i];
    bool exact = p->hmax % p->h[i] == 0 && p->vmax % p->v[i] == 0;
    const uint8_t *pl = p->plane[i];
    size_t st = p->stride[i];
    uint32_t w = p->width, cw = p->pw[i], ch = p->ph[i];
    // interpolated where each ratio is 1 or 2, but not when halved across to 2 samples or fewer (as Windows' decoder
    // does, measured: it repeats samples at ratios of 3 and 4, and in pictures up to 4 pixels wide)
    if (!exact || !jpeg_smooth_upsampling || (sx == 1 && sy == 1) || sx > 2 || sy > 2 || (sx == 2 && cw <= 2)) {
        const uint8_t *r = pl + (size_t)RT_MIN((uint64_t)y * (uint32_t)p->v[i] / (uint32_t)p->vmax, (uint64_t)ch - 1) * st;
        for (uint32_t x = 0; x < w; x++)
            row[x] = r[RT_MIN((uint64_t)x * (uint32_t)p->h[i] / (uint32_t)p->hmax, (uint64_t)cw - 1)];
        return;
    }
    // position of the pixel in chroma samples: (y + 0.5) / sy - 0.5, the two nearest rows and the weight of the
    // second, in units of 1 / (2 sy) (sy 2: 1/4 and 3/4)
    int num = 2 * (int)y + 1 - sy; // (y + 0.5 - sy / 2) * 2, over 2 sy
    int y0 = num >= 0 ? num / (2 * sy) : -1, wy = num - y0 * 2 * sy; // weight of y0 + 1 out of 2 sy
    int ya = RT_CLAMP(y0, 0, (int)ch - 1), yb = RT_CLAMP(y0 + 1, 0, (int)ch - 1);
    const uint8_t *ra = pl + (size_t)ya * st, *rb = pl + (size_t)yb * st;
    int dy = 2 * sy, dx = 2 * sx;
    for (uint32_t x = 0; x < w; x++) {
        int nx = 2 * (int)x + 1 - sx;
        int x0 = nx >= 0 ? nx / dx : -1, wx = nx - x0 * dx;
        int xa = RT_CLAMP(x0, 0, (int)cw - 1), xb = RT_CLAMP(x0 + 1, 0, (int)cw - 1);
        int top = ra[xa] * (dx - wx) + ra[xb] * wx, bottom = rb[xa] * (dx - wx) + rb[xb] * wx;
        int v = top * (dy - wy) + bottom * wy, den = dx * dy;
        row[x] = (uint8_t)((v + den / 2) / den);
    }
}

static bool to_rgba(const JpegPlanes *p, JpegImage *out)
{
    out->width = p->width;
    out->height = p->height;
    out->components = p->components;
    out->pixels = rt_alloc((size_t)p->width * p->height * 4);
    uint8_t *rows = rt_alloc((size_t)p->width * 4);
    if (!out->pixels || !rows) {
        rt_free(rows);
        return false;
    }
    // four components: CMYK, or YCCK (Adobe's transform 2: C, M and Y as YCbCr); Adobe's files keep them inverted
    // (255 no ink), which after YCCK's own complement leaves C, M and Y as they come out and K inverted
    bool four = p->components == 4, ycck = four && p->adobe_transform == 2, adobe = p->adobe_transform >= 0;
    out->cmyk = four;
    for (uint32_t y = 0; y < p->height; y++) {
        uint8_t *o = out->pixels + (size_t)y * p->width * 4;
        for (int i = 0; i < p->components; i++)
            upsample_row(p, i, y, rows + (size_t)i * p->width);
        const uint8_t *c0 = rows, *c1 = rows + p->width, *c2 = rows + 2 * (size_t)p->width, *c3 = rows + 3 * (size_t)p->width;
        for (uint32_t x = 0; x < p->width; x++, o += 4) {
            if (p->components == 1) {
                o[0] = o[1] = o[2] = c0[x];
            } else if (p->rgb || (four && !ycck)) {
                o[0] = c0[x], o[1] = c1[x], o[2] = c2[x];
            } else { // T.871: YCbCr to RGB
                float yy = c0[x], cb = (float)c1[x] - 128.0f, cr = (float)c2[x] - 128.0f;
                float r = yy + 1.402f * cr, g = yy - 0.344136f * cb - 0.714136f * cr, b = yy + 1.772f * cb;
                int ri = (int)(r + 0.5f), gi = (int)(g + 0.5f), bi = (int)(b + 0.5f);
                o[0] = (uint8_t)RT_CLAMP(r < 0 ? 0 : ri, 0, 255);
                o[1] = (uint8_t)RT_CLAMP(g < 0 ? 0 : gi, 0, 255);
                o[2] = (uint8_t)RT_CLAMP(b < 0 ? 0 : bi, 0, 255);
            }
            if (four) { // ink, 0 none
                if (!ycck && adobe)
                    o[0] = (uint8_t)(255 - o[0]), o[1] = (uint8_t)(255 - o[1]), o[2] = (uint8_t)(255 - o[2]);
                else if (ycck && !adobe)
                    o[0] = (uint8_t)(255 - o[0]), o[1] = (uint8_t)(255 - o[1]), o[2] = (uint8_t)(255 - o[2]);
                o[3] = adobe ? (uint8_t)(255 - c3[x]) : c3[x];
            } else {
                o[3] = 255;
            }
        }
    }
    rt_free(rows);
    return true;
}

bool jpeg_decode(const uint8_t *data, size_t size, JpegImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    Jpeg *j = rt_alloc(sizeof(*j));
    if (!j) {
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    JpegPlanes p;
    bool ok = parse(j, data, size) && to_planes(j, &p);
    if (ok) {
        out->orientation = j->orientation;
        out->progressive = j->progressive;
        out->damaged = j->damaged;
        for (int i = 0; i < 3 && i < j->ncomp; i++)
            out->h[i] = j->comp[i].h, out->v[i] = j->comp[i].v;
        // the ICC profile, its pieces in order (all of them, or none)
        size_t icc = 0;
        for (int i = 1; i <= j->icc_count; i++)
            icc = j->icc_part[i] && icc != (size_t)-1 ? icc + j->icc_len[i] : (size_t)-1;
        if (j->icc_count && icc != (size_t)-1 && icc && (out->icc = rt_alloc(icc))) {
            for (int i = 1; i <= j->icc_count; i++) {
                memcpy(out->icc + out->icc_size, j->icc_part[i], j->icc_len[i]);
                out->icc_size += j->icc_len[i];
            }
        }
        release(j); // (the coefficients aren't needed past here)
        ok = to_rgba(&p, out);
        jpeg_free_planes(&p);
        if (!ok) {
            jpeg_free(out);
            rt_strcpy(err, errcap, "out of memory");
        }
    } else {
        rt_strcpy(err, errcap, j->err[0] ? j->err : "out of memory");
        release(j);
    }
    rt_free(j);
    return ok;
}

void jpeg_free(JpegImage *im)
{
    rt_free(im->pixels);
    rt_free(im->icc);
    memset(im, 0, sizeof(*im));
}

bool jpeg_coefficients(const uint8_t *data, size_t size, uint8_t **out, size_t *len, char *err, size_t errcap)
{
    *out = NULL;
    *len = 0;
    Jpeg *j = rt_alloc(sizeof(*j));
    if (!j)
        return false;
    bool ok = parse(j, data, size);
    if (ok) {
        size_t n = 6;
        for (int i = 0; i < j->ncomp; i++)
            n += 4 + (size_t)j->comp[i].bw * j->comp[i].bh * 128;
        uint8_t *o = rt_alloc(n);
        if (o) {
            memcpy(o, "JCOF", 4);
            o[4] = (uint8_t)j->ncomp, o[5] = 0;
            size_t at = 6;
            for (int i = 0; i < j->ncomp; i++) {
                Comp *c = &j->comp[i];
                o[at] = (uint8_t)c->bw, o[at + 1] = (uint8_t)(c->bw >> 8);
                o[at + 2] = (uint8_t)c->bh, o[at + 3] = (uint8_t)(c->bh >> 8);
                at += 4;
                for (int by = 0; by < c->bh; by++)
                    for (int bx = 0; bx < c->bw; bx++) {
                        const int16_t *blk = block_at(c, bx, by);
                        for (int k = 0; k < 64; k++, at += 2)
                            o[at] = (uint8_t)blk[k], o[at + 1] = (uint8_t)((uint16_t)blk[k] >> 8);
                    }
            }
            *out = o;
            *len = n;
        } else {
            ok = false;
        }
    }
    if (!ok)
        rt_strcpy(err, errcap, j->err[0] ? j->err : "out of memory");
    release(j);
    rt_free(j);
    return ok;
}
