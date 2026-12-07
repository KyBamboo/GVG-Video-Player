// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tiff.c - TIFF decoding. See tiff.h.
//
// The file (TIFF 6.0 section 2): "II" or "MM" (byte order), 42 (BigTIFF: 43, then 8 and 0), the first IFD's
// offset (BigTIFF: 64 bits). An IFD: a count, entries of a tag, a type, a count and the value (in place when it
// fits in 4 bytes, BigTIFF 8, else its offset), and the next IFD's offset. The image is cut into strips of
// RowsPerStrip rows, or tiles of TileWidth x TileLength (those over the edges padded), each compressed on its own;
// with PlanarConfiguration 2 each sample has its own set of them, one plane after another.
//
// Compressions: 1 none; 32773 PackBits (a count n: 0-127 copy n + 1 bytes, -1 to -127 repeat the next byte 1 - n
// times, -128 nothing); 5 LZW (section 13: codes from 9 bits, most significant bit first, 256 Clear, 257 End of
// Information, the width growing a code early, at 511, 1023 and 2047); 8 and 32946 Deflate (zlib, Adobe's technical
// note); 7 JPEG (technical note 2: each strip or tile a JPEG, its tables in JPEGTables); 6 old-style
// JPEG (TIFF 6.0 section 22: see ojpeg_build); 2, 3, 4 CCITT (ITU-T T.4's
// modified Huffman runs of white and black, line by line: 2 with each line on a byte, 3 with EOLs and, with
// T4Options' bit 0, lines coded relative to the one above (T.4's modified READ: pass, horizontal and vertical
// modes), 4 all coded so (T.6), the first against a white line). FillOrder 2: the bits of each byte reversed.
// Predictor 2: each sample the difference from the one to its left; 3 (Adobe's floating point note): each row's
// bytes differenced, the samples' bytes laid out most significant first, all the first bytes, then the second...
//
// Samples of n bits are unsigned (scaled to 8 or 16 bits as round(v * max_out / (2^n - 1))), signed (shifted by
// 2^(n-1) first: our choice) or floats (linear light: our choice, as such files are; encoded with sRGB's curve unless
// an ICC profile says otherwise). Photometric: 0 white is zero, 1 black is zero, 2 RGB, 3 a palette (ColorMap: all
// the reds, greens, blues, 16 bits each), 5 separated (InkSet 1: CMYK, ink as stored), 6 YCbCr (subsampled by
// YCbCrSubSampling: units of the luma samples of a block then Cb and Cr; to RGB with YCbCrCoefficients and
// ReferenceBlackWhite, the chroma repeated over its block), 8 CIELab (L unsigned, a and b signed) and 9 ICCLab (a
// and b offset by half the range), taken through D50 XYZ to sRGB. ExtraSamples 1 is premultiplied alpha (undone),
// 2 straight alpha, 0 ignored.
#include "tiff.h"
#include "inflate.h"
#include "jpeg.h"

#define MAX_PIXELS (1u << 27)

typedef struct Entry {
    uint16_t tag, type;
    uint64_t count;
    const uint8_t *val; // where its values are
} Entry;

typedef struct Tif {
    const uint8_t *d;
    size_t n;
    bool be, big;
    Entry e[160];
    int ne;
} Tif;

static uint64_t rdn(bool be, const uint8_t *p, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++)
        v |= (uint64_t)p[be ? i : bytes - 1 - i] << (8 * (bytes - 1 - i));
    return v;
}

static int type_size(int type)
{
    static const uint8_t sizes[19] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8, 8, 8 };
    return type > 0 && type < 19 ? sizes[type] : 0;
}

bool tiff_is(const uint8_t *data, size_t size)
{
    return size >= 8 && ((data[0] == 'I' && data[1] == 'I' && (data[2] == 42 || data[2] == 43) && !data[3])
                         || (data[0] == 'M' && data[1] == 'M' && !data[2] && (data[3] == 42 || data[3] == 43)));
}

void tiff_free(TiffImage *im)
{
    rt_free(im->pixels);
    rt_free(im->alpha);
    memset(im, 0, sizeof(*im));
}

static bool fail(char *err, size_t errcap, const char *why)
{
    rt_strcpy(err, errcap, why);
    return false;
}

// The IFD at off: its entries into t; the next IFD's offset (0 if none or broken)
static uint64_t read_ifd(Tif *t, uint64_t off, bool keep)
{
    int cs = t->big ? 8 : 2, es = t->big ? 20 : 12, vs = t->big ? 8 : 4;
    if (off < 8 || off > t->n || t->n - off < (uint64_t)cs)
        return 0;
    uint64_t count = rdn(t->be, t->d + off, cs);
    if (count > 4096 || (t->n - off - (uint64_t)cs) / (uint64_t)es < count)
        return 0;
    const uint8_t *p = t->d + off + cs;
    for (uint64_t i = 0; keep && i < count && t->ne < (int)RT_COUNTOF(t->e); i++, p += es) {
        Entry e;
        e.tag = (uint16_t)rdn(t->be, p, 2);
        e.type = (uint16_t)rdn(t->be, p + 2, 2);
        e.count = rdn(t->be, p + 4, t->big ? 8 : 4);
        int size = type_size(e.type);
        const uint8_t *v = p + (t->big ? 12 : 8);
        if (!size || e.count > ((uint64_t)1 << 40) / (uint64_t)size)
            continue;
        if (e.count * (uint64_t)size > (uint64_t)vs) {
            uint64_t at = rdn(t->be, v, vs);
            if (at > t->n || e.count * (uint64_t)size > t->n - at)
                continue; // (values past the end: as if the tag weren't there)
            v = t->d + at;
        }
        e.val = v;
        t->e[t->ne++] = e;
    }
    p = t->d + off + cs + count * (uint64_t)es;
    if ((size_t)(p - t->d) + (size_t)vs > t->n)
        return 0;
    return rdn(t->be, p, vs);
}

static const Entry *find(const Tif *t, int tag)
{
    for (int i = 0; i < t->ne; i++)
        if (t->e[i].tag == tag)
            return &t->e[i];
    return NULL;
}

static uint64_t get(const Tif *t, int tag, uint64_t i, uint64_t def)
{
    const Entry *e = find(t, tag);
    if (!e || i >= e->count)
        return def;
    int s = type_size(e->type);
    if (e->type == 5 || e->type == 10) { // rational: rounded down
        uint64_t num = rdn(t->be, e->val + 8 * i, 4), den = rdn(t->be, e->val + 8 * i + 4, 4);
        return den ? num / den : def;
    }
    if (e->type == 11 || e->type == 12)
        return def;
    return rdn(t->be, e->val + (size_t)s * i, s);
}

static double getf(const Tif *t, int tag, uint64_t i, double def)
{
    const Entry *e = find(t, tag);
    if (!e || i >= e->count)
        return def;
    if (e->type == 5 || e->type == 10) {
        uint64_t num = rdn(t->be, e->val + 8 * i, 4), den = rdn(t->be, e->val + 8 * i + 4, 4);
        if (e->type == 10)
            return den ? (double)(int32_t)num / (double)(int32_t)den : def;
        return den ? (double)num / (double)den : def;
    }
    if (e->type == 11) {
        uint32_t b = (uint32_t)rdn(t->be, e->val + 4 * i, 4);
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    if (e->type == 12) {
        uint64_t b = rdn(t->be, e->val + 8 * i, 8);
        double f;
        memcpy(&f, &b, 8);
        return f;
    }
    return (double)get(t, tag, i, (uint64_t)def);
}

// ---------------------------------------------------------------------------
// Decompression

static size_t packbits(const uint8_t *s, size_t n, uint8_t *out, size_t want)
{
    size_t i = 0, o = 0;
    while (i < n && o < want) {
        int c = (int8_t)s[i++];
        if (c >= 0) {
            size_t k = RT_MIN((size_t)c + 1, RT_MIN(n - i, want - o));
            memcpy(out + o, s + i, k);
            i += (size_t)c + 1, o += k;
        } else if (c != -128 && i < n) {
            size_t k = RT_MIN((size_t)(1 - c), want - o);
            memset(out + o, s[i++], k);
            o += k;
        }
    }
    return o;
}

// LZW; the old form some early writers used (codes least significant bit first, the width growing only when the
// table is full) is told by its first code, Clear, which then comes as 00 01
static size_t lzw(const uint8_t *s, size_t n, uint8_t *out, size_t want)
{
    bool compat = n >= 2 && s[0] == 0 && (s[1] & 1);
    uint16_t *prefix = rt_alloc(4096 * sizeof(uint16_t) * 2 + 4096 * 2);
    if (!prefix)
        return 0;
    uint16_t *length = prefix + 4096;
    uint8_t *suffix = (uint8_t *)(length + 4096), *first = suffix + 4096;
    for (int i = 0; i < 256; i++)
        prefix[i] = 0xffff, suffix[i] = first[i] = (uint8_t)i, length[i] = 1;
    size_t o = 0, bitpos = 0, bits = n * 8;
    int width = 9, next = 258, prev = -1;
    while (bitpos + (size_t)width <= bits && o < want) {
        uint32_t code = 0;
        for (int k = 0; k < width; k++, bitpos++)
            if (compat)
                code |= (uint32_t)(s[bitpos >> 3] >> (bitpos & 7) & 1) << k;
            else
                code = code << 1 | (s[bitpos >> 3] >> (7 - (bitpos & 7)) & 1);
        if (code == 257)
            break;
        if (code == 256) {
            width = 9, next = 258, prev = -1;
            continue;
        }
        int c = (int)code;
        if (c > next || (prev < 0 && c >= 256))
            break; // (broken)
        int len;
        if (c < next) {
            len = length[c];
            if (prev >= 0 && next < 4096) {
                prefix[next] = (uint16_t)prev, suffix[next] = first[c], first[next] = first[prev];
                length[next] = (uint16_t)(length[prev] + 1);
                next++;
            }
        } else { // the code being made: prev's string and its first byte
            if (prev < 0 || next >= 4096)
                break;
            prefix[next] = (uint16_t)prev, suffix[next] = first[prev], first[next] = first[prev];
            length[next] = (uint16_t)(length[prev] + 1);
            len = length[next];
            next++;
        }
        // its string, back to front
        size_t end = o + (size_t)len;
        int k = c;
        for (size_t p = end; p > o; k = prefix[k]) {
            p--;
            if (p < want)
                out[p] = suffix[k];
        }
        o = RT_MIN(end, want);
        prev = c;
        if (next >= (1 << width) - (compat ? 0 : 1) && width < 12)
            width++;
    }
    rt_free(prefix);
    return o;
}

// CCITT (T.4, T.6)

typedef struct Code {
    uint16_t bits; // the code, its first bit highest
    uint8_t len;
    int16_t run;
} Code;

static const Code white_codes[] = {
    { 0x35, 8, 0 }, { 0x7, 6, 1 }, { 0x7, 4, 2 }, { 0x8, 4, 3 }, { 0xb, 4, 4 }, { 0xc, 4, 5 }, { 0xe, 4, 6 },
    { 0xf, 4, 7 }, { 0x13, 5, 8 }, { 0x14, 5, 9 }, { 0x7, 5, 10 }, { 0x8, 5, 11 }, { 0x8, 6, 12 }, { 0x3, 6, 13 },
    { 0x34, 6, 14 }, { 0x35, 6, 15 }, { 0x2a, 6, 16 }, { 0x2b, 6, 17 }, { 0x27, 7, 18 }, { 0xc, 7, 19 },
    { 0x8, 7, 20 }, { 0x17, 7, 21 }, { 0x3, 7, 22 }, { 0x4, 7, 23 }, { 0x28, 7, 24 }, { 0x2b, 7, 25 },
    { 0x13, 7, 26 }, { 0x24, 7, 27 }, { 0x18, 7, 28 }, { 0x2, 8, 29 }, { 0x3, 8, 30 }, { 0x1a, 8, 31 },
    { 0x1b, 8, 32 }, { 0x12, 8, 33 }, { 0x13, 8, 34 }, { 0x14, 8, 35 }, { 0x15, 8, 36 }, { 0x16, 8, 37 },
    { 0x17, 8, 38 }, { 0x28, 8, 39 }, { 0x29, 8, 40 }, { 0x2a, 8, 41 }, { 0x2b, 8, 42 }, { 0x2c, 8, 43 },
    { 0x2d, 8, 44 }, { 0x4, 8, 45 }, { 0x5, 8, 46 }, { 0xa, 8, 47 }, { 0xb, 8, 48 }, { 0x52, 8, 49 },
    { 0x53, 8, 50 }, { 0x54, 8, 51 }, { 0x55, 8, 52 }, { 0x24, 8, 53 }, { 0x25, 8, 54 }, { 0x58, 8, 55 },
    { 0x59, 8, 56 }, { 0x5a, 8, 57 }, { 0x5b, 8, 58 }, { 0x4a, 8, 59 }, { 0x4b, 8, 60 }, { 0x32, 8, 61 },
    { 0x33, 8, 62 }, { 0x34, 8, 63 },
    // makeup
    { 0x1b, 5, 64 }, { 0x12, 5, 128 }, { 0x17, 6, 192 }, { 0x37, 7, 256 }, { 0x36, 8, 320 }, { 0x37, 8, 384 },
    { 0x64, 8, 448 }, { 0x65, 8, 512 }, { 0x68, 8, 576 }, { 0x67, 8, 640 }, { 0xcc, 9, 704 }, { 0xcd, 9, 768 },
    { 0xd2, 9, 832 }, { 0xd3, 9, 896 }, { 0xd4, 9, 960 }, { 0xd5, 9, 1024 }, { 0xd6, 9, 1088 },
    { 0xd7, 9, 1152 }, { 0xd8, 9, 1216 }, { 0xd9, 9, 1280 }, { 0xda, 9, 1344 }, { 0xdb, 9, 1408 },
    { 0x98, 9, 1472 }, { 0x99, 9, 1536 }, { 0x9a, 9, 1600 }, { 0x18, 6, 1664 }, { 0x9b, 9, 1728 },
};

static const Code black_codes[] = {
    { 0x37, 10, 0 }, { 0x2, 3, 1 }, { 0x3, 2, 2 }, { 0x2, 2, 3 }, { 0x3, 3, 4 }, { 0x3, 4, 5 }, { 0x2, 4, 6 },
    { 0x3, 5, 7 }, { 0x5, 6, 8 }, { 0x4, 6, 9 }, { 0x4, 7, 10 }, { 0x5, 7, 11 }, { 0x7, 7, 12 }, { 0x4, 8, 13 },
    { 0x7, 8, 14 }, { 0x18, 9, 15 }, { 0x17, 10, 16 }, { 0x18, 10, 17 }, { 0x8, 10, 18 }, { 0x67, 11, 19 },
    { 0x68, 11, 20 }, { 0x6c, 11, 21 }, { 0x37, 11, 22 }, { 0x28, 11, 23 }, { 0x17, 11, 24 }, { 0x18, 11, 25 },
    { 0xca, 12, 26 }, { 0xcb, 12, 27 }, { 0xcc, 12, 28 }, { 0xcd, 12, 29 }, { 0x68, 12, 30 }, { 0x69, 12, 31 },
    { 0x6a, 12, 32 }, { 0x6b, 12, 33 }, { 0xd2, 12, 34 }, { 0xd3, 12, 35 }, { 0xd4, 12, 36 }, { 0xd5, 12, 37 },
    { 0xd6, 12, 38 }, { 0xd7, 12, 39 }, { 0x6c, 12, 40 }, { 0x6d, 12, 41 }, { 0xda, 12, 42 }, { 0xdb, 12, 43 },
    { 0x54, 12, 44 }, { 0x55, 12, 45 }, { 0x56, 12, 46 }, { 0x57, 12, 47 }, { 0x64, 12, 48 }, { 0x65, 12, 49 },
    { 0x52, 12, 50 }, { 0x53, 12, 51 }, { 0x24, 12, 52 }, { 0x37, 12, 53 }, { 0x38, 12, 54 }, { 0x27, 12, 55 },
    { 0x28, 12, 56 }, { 0x58, 12, 57 }, { 0x59, 12, 58 }, { 0x2b, 12, 59 }, { 0x2c, 12, 60 }, { 0x5a, 12, 61 },
    { 0x66, 12, 62 }, { 0x67, 12, 63 },
    // makeup
    { 0xf, 10, 64 }, { 0xc8, 12, 128 }, { 0xc9, 12, 192 }, { 0x5b, 12, 256 }, { 0x33, 12, 320 },
    { 0x34, 12, 384 }, { 0x35, 12, 448 }, { 0x6c, 13, 512 }, { 0x6d, 13, 576 }, { 0x4a, 13, 640 },
    { 0x4b, 13, 704 }, { 0x4c, 13, 768 }, { 0x4d, 13, 832 }, { 0x72, 13, 896 }, { 0x73, 13, 960 },
    { 0x74, 13, 1024 }, { 0x75, 13, 1088 }, { 0x76, 13, 1152 }, { 0x77, 13, 1216 }, { 0x52, 13, 1280 },
    { 0x53, 13, 1344 }, { 0x54, 13, 1408 }, { 0x55, 13, 1472 }, { 0x5a, 13, 1536 }, { 0x5b, 13, 1600 },
    { 0x64, 13, 1664 }, { 0x65, 13, 1728 },
};

static const Code ext_codes[] = { // longer makeup codes, both colours
    { 0x8, 11, 1792 }, { 0xc, 11, 1856 }, { 0xd, 11, 1920 }, { 0x12, 12, 1984 }, { 0x13, 12, 2048 },
    { 0x14, 12, 2112 }, { 0x15, 12, 2176 }, { 0x16, 12, 2240 }, { 0x17, 12, 2304 }, { 0x1c, 12, 2368 },
    { 0x1d, 12, 2432 }, { 0x1e, 12, 2496 }, { 0x1f, 12, 2560 },
};

// Lookup by the next 13 bits: length << 12 | run + 1 (0: no code)
static uint32_t *fax_tables(void)
{
    static uint32_t *tab; // [2][8192]
    static volatile LONG ready;
    if (ready)
        return tab;
    uint32_t *t = rt_alloc(2 * 8192 * sizeof(uint32_t));
    if (!t)
        return NULL;
    for (int colour = 0; colour < 2; colour++) {
        const Code *c = colour ? black_codes : white_codes;
        size_t nc = colour ? RT_COUNTOF(black_codes) : RT_COUNTOF(white_codes);
        for (size_t pass = 0; pass < 2; pass++) {
            const Code *list = pass ? ext_codes : c;
            size_t count = pass ? RT_COUNTOF(ext_codes) : nc;
            for (size_t i = 0; i < count; i++) {
                uint32_t first = (uint32_t)list[i].bits << (13 - list[i].len), span = 1u << (13 - list[i].len);
                for (uint32_t k = 0; k < span; k++)
                    t[8192 * colour + first + k] = (uint32_t)list[i].len << 12 | (uint32_t)(list[i].run + 1);
            }
        }
    }
    if (InterlockedCompareExchange(&ready, 1, 0) == 0)
        tab = t;
    else
        rt_free(t);
    while (!tab)
        Sleep(0);
    return tab;
}

typedef struct FaxBits {
    const uint8_t *s;
    size_t n, pos; // in bits
} FaxBits;

static uint32_t peek(const FaxBits *b, int k)
{
    uint32_t v = 0;
    for (int i = 0; i < k; i++) {
        size_t p = b->pos + (size_t)i;
        v = v << 1 | (p < b->n ? (uint32_t)(b->s[p >> 3] >> (7 - (p & 7)) & 1) : 0);
    }
    return v;
}

// A run of a colour (makeup codes then a terminating one); -1 if no code fits
static int fax_run(FaxBits *b, const uint32_t *tab, int colour)
{
    int total = 0;
    for (;;) {
        if (b->pos >= b->n)
            return -1;
        uint32_t e = tab[8192 * colour + peek(b, 13)];
        if (!e)
            return -1;
        b->pos += e >> 12;
        int run = (int)(e & 0xfff) - 1;
        total += run;
        if (run < 64)
            return total;
    }
}

// Past an EOL (any zero fill bits, eleven or more zeros, a 1) if one comes next; whether it did
static bool fax_eol(FaxBits *b)
{
    size_t p = b->pos;
    int zeros = 0;
    while (p < b->n && !(b->s[p >> 3] >> (7 - (p & 7)) & 1))
        zeros++, p++;
    if (zeros >= 11 && p < b->n) {
        b->pos = p + 1;
        return true;
    }
    return false;
}

static void set_run(uint8_t *row, int a, int b, int colour)
{
    if (!colour)
        return;
    for (int x = a; x < b; x++)
        row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
}

// One line coded relative to the reference line (its changes ref[]: where the colour changes, the first to black,
// then w at least three times); false if broken. a0 starts on an imaginary white element before the line.
static bool fax_2d(FaxBits *b, const uint32_t *tab, int w, const int *ref, uint8_t *row)
{
    int a0 = -1, colour = 0, ri = 0;
    while (a0 < w) {
        // b1: the first change on the reference line right of a0 to the colour opposite a0's (changes at even
        // places go to black, odd ones to white); b2 the one after
        while (ref[ri] <= a0 && ref[ri] < w)
            ri++;
        int k = ri + ((ri & 1) != colour);
        int b1 = RT_MIN(ref[k], w), b2 = RT_MIN(ref[k + 1], w);
        uint32_t v = peek(b, 7);
        int a1;
        if (v >> 6 == 1) { // 1: V0
            b->pos += 1;
            a1 = b1;
        } else if (v >> 4 == 3) { // 011: VR1
            b->pos += 3;
            a1 = b1 + 1;
        } else if (v >> 4 == 2) { // 010: VL1
            b->pos += 3;
            a1 = b1 - 1;
        } else if (v >> 4 == 1) { // 001: horizontal
            b->pos += 3;
            int r1 = fax_run(b, tab, colour), r2 = r1 < 0 ? -1 : fax_run(b, tab, !colour);
            if (r2 < 0)
                return false;
            int s = a0 < 0 ? 0 : a0, e1 = RT_MIN(s + r1, w), e2 = RT_MIN(e1 + r2, w);
            set_run(row, s, e1, colour);
            set_run(row, e1, e2, !colour);
            a0 = e2;
            continue;
        } else if (v >> 3 == 1) { // 0001: pass
            b->pos += 4;
            set_run(row, a0 < 0 ? 0 : a0, b2, colour);
            a0 = b2;
            continue;
        } else if (v >> 1 == 3) { // 000011: VR2
            b->pos += 6;
            a1 = b1 + 2;
        } else if (v >> 1 == 2) { // 000010: VL2
            b->pos += 6;
            a1 = b1 - 2;
        } else if (v == 3) { // 0000011: VR3
            b->pos += 7;
            a1 = b1 + 3;
        } else if (v == 2) { // 0000010: VL3
            b->pos += 7;
            a1 = b1 - 3;
        } else {
            return false; // (extensions, uncompressed mode, an EOL too soon, or damage)
        }
        if (a1 < 0 || a1 > w || a1 < a0)
            return false;
        set_run(row, a0 < 0 ? 0 : a0, a1, colour);
        a0 = a1;
        colour = !colour;
    }
    return true;
}

// The ref list from a decoded row (its changes, then w three times)
static void changes(const uint8_t *row, int w, int *ref)
{
    int n = 0, colour = 0;
    for (int x = 0; x < w; x++) {
        int c = row[x >> 3] >> (7 - (x & 7)) & 1;
        if (c != colour)
            ref[n++] = x, colour = c;
    }
    ref[n] = ref[n + 1] = ref[n + 2] = w;
}

// mode 2 (modified Huffman), 3 (T.4, opts its T4Options), 4 (T.6); rows of 1 bit, 1 black
static size_t fax(int mode, uint32_t opts, const uint8_t *s, size_t n, uint8_t *out, int w, int rows)
{
    const uint32_t *tab = fax_tables();
    int *ref = rt_alloc(((size_t)w + 8) * sizeof(int));
    if (!tab || !ref) {
        rt_free(ref);
        return 0;
    }
    ref[0] = ref[1] = ref[2] = w; // (a white line before the first)
    size_t stride = ((size_t)w + 7) / 8;
    FaxBits b = { s, n * 8, 0 };
    int y = 0;
    for (; y < rows && b.pos < b.n; y++) {
        uint8_t *row = out + stride * (size_t)y;
        bool two_d = mode == 4;
        if (mode == 4 && peek(&b, 12) == 1) { // EOFB before the last line: the rest white (all zero bits)
            y = rows;
            break;
        }
        if (mode == 2) {
            b.pos = (b.pos + 7) & ~(size_t)7; // each line on a byte
        } else if (mode == 3) {
            fax_eol(&b);
            if (opts & 1)
                two_d = !(b.pos < b.n && (b.s[b.pos >> 3] >> (7 - (b.pos & 7)) & 1)), b.pos++;
        }
        bool ok;
        if (two_d) {
            ok = fax_2d(&b, tab, w, ref, row);
        } else {
            int x = 0, colour = 0;
            ok = true;
            while (x < w) {
                int r = fax_run(&b, tab, colour);
                if (r < 0) {
                    ok = false;
                    break;
                }
                set_run(row, x, RT_MIN(x + r, w), colour);
                x += r;
                colour = !colour;
            }
        }
        if (!ok)
            break;
        changes(row, w, ref);
    }
    rt_free(ref);
    return stride * (size_t)y;
}

// ---------------------------------------------------------------------------
// The picture

typedef struct Ctx {
    Tif *t;
    uint32_t w, h;
    int spp, bps, fmt, photo, comp, planar, predictor, fill, channels, alpha_at;
    bool assoc, tiled, lab, icc;
    uint32_t cw, ch;        // a strip's or tile's size
    const Entry *colormap;
    double luma[3];
    double refbw[6];
    int sub_h, sub_v;
    bool ycc_sub;           // planar YCbCr with its Cb and Cr planes subsampled
    size_t crb;             // their rows' bytes
    uint8_t *out8;
    uint16_t *out16;
    uint8_t *alpha;         // CMYK's alpha
    TiffImage *img;
} Ctx;

static double srgb_enc(double l)
{
    l = l < 0 ? 0 : l > 1 ? 1 : l;
    return l <= 0.0031308 ? 12.92 * l : 1.055 * rt_pow(l, 1.0 / 2.4) - 0.055;
}

static double half_to(uint16_t h)
{
    int e = h >> 10 & 31, m = h & 1023;
    double v = e == 0 ? rt_ldexp(m, -24) : e == 31 ? (m ? 0 : 65504.0) : rt_ldexp(m | 1024, e - 25);
    return h & 0x8000 ? -v : v;
}

// Sample k of pixel x of a row (chunky: of spp; planar: its plane's row), as stored (bits), and normalized
static uint64_t raw_sample(const Ctx *c, const uint8_t *row, uint32_t x, int k, bool be)
{
    int bps = c->bps;
    uint64_t index = c->planar == 2 ? x : (uint64_t)x * (uint64_t)c->spp + (uint64_t)k;
    if (bps % 8 == 0)
        return rdn(be, row + index * (uint64_t)(bps / 8), bps / 8);
    uint64_t bit = index * (uint64_t)bps, v = 0;
    for (int i = 0; i < bps; i++, bit++)
        v = v << 1 | (uint64_t)(row[bit >> 3] >> (7 - (bit & 7)) & 1);
    return v;
}

static double norm(const Ctx *c, uint64_t v)
{
    int bps = c->bps;
    if (c->fmt == 3) {
        if (bps == 16)
            return half_to((uint16_t)v);
        if (bps == 24) { // Adobe's: a sign, 7 exponent bits (bias 63), 16 of mantissa
            int e = (int)(v >> 16 & 127), m = (int)(v & 0xffff);
            double f = e == 0 ? rt_ldexp(m, -62 - 16) : e == 127 ? (m ? 0 : 1e30) : rt_ldexp(m | 0x10000, e - 63 - 16);
            return v >> 23 & 1 ? -f : f;
        }
        if (bps == 32) {
            uint32_t b = (uint32_t)v;
            float f;
            memcpy(&f, &b, 4);
            return f;
        }
        double f;
        memcpy(&f, &v, 8);
        return f;
    }
    uint64_t m = bps >= 64 ? ~(uint64_t)0 : ((uint64_t)1 << bps) - 1;
    if (c->fmt == 2)
        v = (v ^ ((uint64_t)1 << (bps - 1))) & m; // signed: shifted up by half the range
    return (double)v / (double)m;
}

static void put(Ctx *c, uint32_t x, uint32_t y, const double rgba[4])
{
    size_t i = 4 * ((size_t)y * c->w + x);
    for (int k = 0; k < 4; k++) {
        double v = rgba[k] < 0 ? 0 : rgba[k] > 1 ? 1 : rgba[k];
        if (c->out16)
            c->out16[i + (size_t)k] = (uint16_t)(v * 65535.0 + 0.5);
        else
            c->out8[i + (size_t)k] = (uint8_t)(v * 255.0 + 0.5);
    }
}

static void lab_to_srgb(double L, double a, double b, double out[3])
{
    double fy = (L + 16) / 116, f[3] = { fy + a / 500, fy, fy - b / 200 }, w[3] = { 0.9642, 1.0, 0.8249 }, xyz[3];
    for (int i = 0; i < 3; i++)
        xyz[i] = w[i] * (f[i] > 6.0 / 29 ? f[i] * f[i] * f[i] : 3 * (6.0 / 29) * (6.0 / 29) * (f[i] - 4.0 / 29));
    static const double m[3][3] = { { 3.1338561, -1.6168667, -0.4906146 },
                                    { -0.9787684, 1.9161415, 0.0334540 },
                                    { 0.0719453, -0.2289914, 1.4052427 } }; // D50 XYZ to linear sRGB (Bradford)
    for (int i = 0; i < 3; i++)
        out[i] = srgb_enc(m[i][0] * xyz[0] + m[i][1] * xyz[1] + m[i][2] * xyz[2]);
}

// Rows of a strip or tile (raw[k]: plane k's, or raw[0] chunky) at (x0, y0), cw x rows, rb bytes a row
static void put_rows(Ctx *c, uint8_t *const *raw, size_t rb, uint32_t x0, uint32_t y0, uint32_t rows, bool be)
{
    for (uint32_t r = 0; r < rows && y0 + r < c->h; r++)
        for (uint32_t xx = 0; xx < c->cw && x0 + xx < c->w; xx++) {
            double s[8], px[4] = { 0, 0, 0, 1 };
            uint64_t v[8];
            int n = RT_MIN(c->spp, 8);
            for (int k = 0; k < n; k++) {
                const uint8_t *row = (c->planar == 2 ? raw[k] : raw[0]) + rb * r;
                uint32_t sx = xx;
                if (c->ycc_sub && (k == 1 || k == 2)) // (subsampled chroma: its own rows, each a block's)
                    row = raw[k] + c->crb * (r / (uint32_t)c->sub_v), sx = xx / (uint32_t)c->sub_h;
                v[k] = raw_sample(c, row, sx, k, be);
                s[k] = norm(c, v[k]);
            }
            switch (c->photo) {
            case 0: px[0] = px[1] = px[2] = 1 - s[0]; break;
            case 1: px[0] = px[1] = px[2] = s[0]; break;
            case 3: {
                uint64_t m = (uint64_t)1 << c->bps, idx = v[0] < m ? v[0] : m - 1;
                for (int k = 0; k < 3; k++)
                    px[k] = (double)get(c->t, 320, (uint64_t)k * m + idx, 0) / 65535.0;
                break;
            }
            case 5: for (int k = 0; k < 4; k++) px[k] = s[k]; break; // (CMYK ink)
            case 8:
            case 9: {
                double L = s[0] * 100, a, b;
                if (c->channels == 1) { // L* alone
                    a = b = 0;
                } else if (c->photo == 8) { // signed
                    int64_t sa = (int64_t)v[1], sb = (int64_t)v[2], half = (int64_t)1 << (c->bps - 1);
                    if (sa >= half) sa -= 2 * half;
                    if (sb >= half) sb -= 2 * half;
                    a = (double)sa / (c->bps == 16 ? 256.0 : 1.0), b = (double)sb / (c->bps == 16 ? 256.0 : 1.0);
                } else {
                    a = (double)v[1] / (c->bps == 16 ? 256.0 : 1.0) - 128, b = (double)v[2] / (c->bps == 16 ? 256.0 : 1.0) - 128;
                }
                lab_to_srgb(L, a, b, px);
                break;
            }
            case 6: { // YCbCr without subsampling (planar, or not 8 bits)
                double yy = (s[0] * 255 - c->refbw[0]) * 255.0 / (c->refbw[1] - c->refbw[0]);
                double cb = (s[1] * 255 - c->refbw[2]) * 127.0 / (c->refbw[3] - c->refbw[2]);
                double cr = (s[2] * 255 - c->refbw[4]) * 127.0 / (c->refbw[5] - c->refbw[4]);
                double r = cr * (2 - 2 * c->luma[0]) + yy, b = cb * (2 - 2 * c->luma[2]) + yy;
                px[0] = r / 255, px[2] = b / 255, px[1] = (yy - c->luma[2] * b - c->luma[0] * r) / c->luma[1] / 255;
                break;
            }
            default: px[0] = s[0], px[1] = s[1], px[2] = s[2]; break;
            }
            if (c->fmt == 3 && !c->icc && c->photo != 5) // linear light floats to sRGB
                for (int k = 0; k < 3; k++)
                    px[k] = srgb_enc(px[k]);
            if (c->alpha_at >= 0 && c->alpha_at < n) {
                double a = s[c->alpha_at];
                a = a < 0 ? 0 : a > 1 ? 1 : a;
                if (c->photo == 5) { // (CMYK: ink in all four; alpha apart)
                    if (c->alpha)
                        c->alpha[(size_t)(y0 + r) * c->w + x0 + xx] = (uint8_t)(a * 255 + 0.5);
                } else {
                    if (c->assoc && a > 0)
                        for (int k = 0; k < 3; k++)
                            px[k] /= a;
                    px[3] = a;
                }
            }
            put(c, x0 + xx, y0 + r, px);
        }
}

// Uncompressed-style YCbCr: blocks of sub_h x sub_v luma samples, then Cb and Cr
static void put_ycbcr(Ctx *c, const uint8_t *raw, size_t len, uint32_t x0, uint32_t y0, uint32_t rows)
{
    int sh = c->sub_h, sv = c->sub_v;
    uint32_t across = (c->cw + (uint32_t)sh - 1) / (uint32_t)sh;
    size_t unit = (size_t)sh * sv + 2;
    double lr = c->luma[0], lg = c->luma[1], lb = c->luma[2];
    for (uint32_t by = 0; by * (uint32_t)sv < rows; by++)
        for (uint32_t bx = 0; bx < across; bx++) {
            size_t at = ((size_t)by * across + bx) * unit;
            if (at + unit > len)
                return;
            const uint8_t *u = raw + at;
            double cb = ((double)u[sh * sv] - c->refbw[2]) * 127.0 / (c->refbw[3] - c->refbw[2]);
            double cr = ((double)u[sh * sv + 1] - c->refbw[4]) * 127.0 / (c->refbw[5] - c->refbw[4]);
            for (int j = 0; j < sv; j++)
                for (int i = 0; i < sh; i++) {
                    uint32_t x = bx * (uint32_t)sh + (uint32_t)i, y = by * (uint32_t)sv + (uint32_t)j;
                    if (x >= c->cw || y >= rows || x0 + x >= c->w || y0 + y >= c->h)
                        continue;
                    double yy = ((double)u[j * sh + i] - c->refbw[0]) * 255.0 / (c->refbw[1] - c->refbw[0]);
                    double r = cr * (2 - 2 * lr) + yy, b = cb * (2 - 2 * lb) + yy, g = (yy - lb * b - lr * r) / lg;
                    double px[4] = { r / 255, g / 255, b / 255, 1 };
                    put(c, x0 + x, y0 + y, px);
                }
        }
}

// Old-style JPEG (TIFF 6.0 section 22, compression 6): a strip's or tile's entropy-coded data as a whole JPEG, its
// tables from JPEGQTables (64 bytes each, zigzag order), JPEGDCTables and JPEGACTables (16 counts, then the values),
// one per component, its restart interval from JPEGRestartInterval, its sampling from YCbCrSubSampling
static uint8_t *ojpeg_build(Ctx *c, const uint8_t *s, size_t n, uint32_t cw, uint32_t ch, size_t *len)
{
    Tif *t = c->t;
    int nc = c->spp >= 3 ? 3 : 1;
    if (!find(t, 519) || !find(t, 520) || !find(t, 521))
        return NULL;
    size_t cap = n + 4096, at = 0;
    uint8_t *b = rt_alloc(cap);
    if (!b)
        return NULL;
#define PUT2(v) (b[at++] = (uint8_t)((v) >> 8), b[at++] = (uint8_t)(v))
    b[at++] = 0xff, b[at++] = 0xd8;
    for (int i = 0; i < nc; i++) {
        uint64_t off = get(t, 519, (uint64_t)i, 0);
        if (!off || off > t->n || t->n - off < 64)
            goto broken;
        b[at++] = 0xff, b[at++] = 0xdb;
        PUT2(67);
        b[at++] = (uint8_t)i;
        memcpy(b + at, t->d + off, 64);
        at += 64;
    }
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < nc; i++) {
            uint64_t off = get(t, k ? 521 : 520, (uint64_t)i, 0);
            if (!off || off > t->n || t->n - off < 16)
                goto broken;
            const uint8_t *h = t->d + off;
            size_t count = 0;
            for (int j = 0; j < 16; j++)
                count += h[j];
            if (count > 256 || t->n - off < 16 + count || at + 21 + count > cap)
                goto broken;
            b[at++] = 0xff, b[at++] = 0xc4;
            PUT2(3 + 16 + count);
            b[at++] = (uint8_t)(k << 4 | i);
            memcpy(b + at, h, 16 + count);
            at += 16 + count;
        }
    uint64_t ri = get(t, 515, 0, 0);
    if (ri) {
        b[at++] = 0xff, b[at++] = 0xdd;
        PUT2(4);
        PUT2(ri);
    }
    b[at++] = 0xff, b[at++] = 0xc0;
    PUT2(8 + 3 * nc);
    b[at++] = 8;
    PUT2(ch);
    PUT2(cw);
    b[at++] = (uint8_t)nc;
    for (int i = 0; i < nc; i++) {
        b[at++] = (uint8_t)(i + 1);
        b[at++] = (uint8_t)(i || nc == 1 ? 0x11 : (c->sub_h << 4 | c->sub_v));
        b[at++] = (uint8_t)i;
    }
    b[at++] = 0xff, b[at++] = 0xda;
    PUT2(6 + 2 * nc);
    b[at++] = (uint8_t)nc;
    for (int i = 0; i < nc; i++)
        b[at++] = (uint8_t)(i + 1), b[at++] = (uint8_t)(i << 4 | i);
    b[at++] = 0, b[at++] = 63, b[at++] = 0;
    if (at + n + 2 > cap)
        goto broken;
    memcpy(b + at, s, n);
    at += n;
    b[at++] = 0xff, b[at++] = 0xd9;
#undef PUT2
    *len = at;
    return b;
broken:
    rt_free(b);
    return NULL;
}

// A JPEG strip or tile (cw x ch at x0, y0): with JPEGTables before it; old-style JPEG's made whole
static bool put_jpeg(Ctx *c, const uint8_t *s, size_t n, uint32_t x0, uint32_t y0, uint32_t cw, uint32_t ch, bool whole)
{
    const Entry *tables = find(c->t, 347);
    uint8_t *buf = NULL;
    const uint8_t *src = s;
    size_t len = n;
    if (c->comp == 6 && !whole) {
        if (!(buf = ojpeg_build(c, s, n, cw, ch, &len)))
            return false;
        src = buf;
    } else if (c->comp == 7 && tables && tables->count >= 4 && n >= 2) { // its SOI ... (no EOI), then the strip without its SOI
        size_t tl = (size_t)tables->count;
        if (tables->val[tl - 2] == 0xff && tables->val[tl - 1] == 0xd9)
            tl -= 2;
        size_t skip = s[0] == 0xff && s[1] == 0xd8 ? 2 : 0;
        buf = rt_alloc(tl + n - skip);
        if (!buf)
            return false;
        memcpy(buf, tables->val, tl);
        memcpy(buf + tl, s + skip, n - skip);
        src = buf, len = tl + n - skip;
    }
    char why[96];
    bool ok;
    bool ycc = c->photo == 6 && c->comp == 6; // (old-style JPEG's YCbCr: as the file's tags say, not JFIF's)
    if (c->photo == 2 || ycc) { // RGB as it is (no YCbCr conversion)
        JpegPlanes p;
        ok = jpeg_decode_planes(src, len, &p, why, sizeof(why)) && p.components >= (ycc || c->photo == 2 ? 3 : 1);
        for (uint32_t y = 0; ok && y < p.height && y < ch; y++)
            for (uint32_t x = 0; x < p.width && x < cw; x++) {
                if (x0 + x >= c->w || y0 + y >= c->h)
                    continue;
                double px[4] = { 0, 0, 0, 1 }, v[3];
                for (int k = 0; k < 3; k++) {
                    uint32_t sx = x * (uint32_t)p.h[k] / (uint32_t)p.hmax, sy = y * (uint32_t)p.v[k] / (uint32_t)p.vmax;
                    v[k] = p.plane[k][(size_t)RT_MIN(sy, p.ph[k] - 1) * p.stride[k] + RT_MIN(sx, p.pw[k] - 1)];
                }
                if (ycc) {
                    double yy = (v[0] - c->refbw[0]) * 255.0 / (c->refbw[1] - c->refbw[0]);
                    double cb = (v[1] - c->refbw[2]) * 127.0 / (c->refbw[3] - c->refbw[2]);
                    double cr = (v[2] - c->refbw[4]) * 127.0 / (c->refbw[5] - c->refbw[4]);
                    double r = cr * (2 - 2 * c->luma[0]) + yy, b = cb * (2 - 2 * c->luma[2]) + yy;
                    px[0] = r / 255, px[2] = b / 255, px[1] = (yy - c->luma[2] * b - c->luma[0] * r) / c->luma[1] / 255;
                } else {
                    px[0] = v[0] / 255, px[1] = v[1] / 255, px[2] = v[2] / 255;
                }
                put(c, x0 + x, y0 + y, px);
            }
        if (ok)
            jpeg_free_planes(&p);
    } else {
        JpegImage j;
        ok = jpeg_decode(src, len, &j, why, sizeof(why));
        for (uint32_t y = 0; ok && y < j.height && y < ch; y++)
            for (uint32_t x = 0; x < j.width && x < cw; x++) {
                if (x0 + x >= c->w || y0 + y >= c->h)
                    continue;
                const uint8_t *p = j.pixels + 4 * ((size_t)y * j.width + x);
                double px[4] = { p[0] / 255.0, p[1] / 255.0, p[2] / 255.0, p[3] / 255.0 }; // (CMYK: its ink)
                put(c, x0 + x, y0 + y, px);
            }
        if (ok) {
            c->img->damaged |= j.damaged;
            jpeg_free(&j);
        }
    }
    rt_free(buf);
    return ok;
}

static void reverse_bits(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        b = (uint8_t)((b & 0xf0) >> 4 | (b & 0x0f) << 4);
        b = (uint8_t)((b & 0xcc) >> 2 | (b & 0x33) << 2);
        p[i] = (uint8_t)((b & 0xaa) >> 1 | (b & 0x55) << 1);
    }
}

// Predictor 2 on a row (in the file's byte order), samples of bps bits, stride samples apart
static void undo_diff(uint8_t *row, size_t samples, int bps, int stride, bool be)
{
    int b = bps / 8;
    for (size_t i = (size_t)stride; i < samples; i++) {
        uint64_t cur = rdn(be, row + i * (size_t)b, b), left = rdn(be, row + (i - (size_t)stride) * (size_t)b, b);
        uint64_t v = cur + left;
        for (int k = 0; k < b; k++) // write back in the same order
            row[i * (size_t)b + (size_t)(be ? k : b - 1 - k)] = (uint8_t)(v >> (8 * (b - 1 - k)));
    }
}

// Predictor 3 on a row: the bytes differenced, then put back together (most significant first: big-endian)
static void undo_float(uint8_t *row, size_t samples, int bps, int stride, uint8_t *tmp)
{
    int b = bps / 8;
    size_t n = samples * (size_t)b;
    for (size_t i = (size_t)stride; i < n; i++)
        row[i] = (uint8_t)(row[i] + row[i - (size_t)stride]);
    for (size_t s = 0; s < samples; s++)
        for (int k = 0; k < b; k++)
            tmp[s * (size_t)b + (size_t)k] = row[(size_t)k * samples + s];
    memcpy(row, tmp, n);
}

// Whether the IFD at off is a page of its own: not a reduced-resolution version of another image nor a transparency
// mask (NewSubfileType's bits 0 and 2, the old SubfileType's 2)
static bool is_page(const Tif *t, uint64_t off)
{
    int cs = t->big ? 8 : 2, es = t->big ? 20 : 12;
    if (off < 8 || off > t->n || t->n - off < (uint64_t)cs)
        return true;
    uint64_t count = rdn(t->be, t->d + off, cs);
    if (count > 4096 || (t->n - off - (uint64_t)cs) / (uint64_t)es < count)
        return true;
    const uint8_t *p = t->d + off + cs;
    uint64_t sub = 0, old = 0;
    for (uint64_t i = 0; i < count; i++, p += es) {
        int tag = (int)rdn(t->be, p, 2), type = (int)rdn(t->be, p + 2, 2);
        const uint8_t *v = p + (t->big ? 12 : 8);
        uint64_t val = type == 3 ? rdn(t->be, v, 2) : type == 4 ? rdn(t->be, v, 4) : 0;
        if (tag == 254)
            sub = val;
        else if (tag == 255)
            old = val;
    }
    return !(sub & 5) && old != 2;
}

// The main chain of IFDs (stopping at a loop, or at 100000): their offsets (rt_alloc'd), how many
static uint64_t *ifd_chain(Tif *t, uint64_t first, int *count)
{
    int n = 0, cap = 64;
    uint64_t *offs = rt_alloc((size_t)cap * sizeof(*offs));
    for (uint64_t at = first; offs && at && n < 100000;) {
        bool loop = false; // (back to one of the first 64 or the last 64)
        for (int i = 0; i < n && i < 64 && !loop; i++)
            loop = offs[i] == at;
        for (int i = RT_MAX(64, n - 64); i < n && !loop; i++)
            loop = offs[i] == at;
        if (loop)
            break;
        if (n == cap) {
            uint64_t *more = rt_alloc((size_t)cap * 2 * sizeof(*offs));
            if (!more)
                break;
            memcpy(more, offs, (size_t)n * sizeof(*offs));
            rt_free(offs);
            offs = more, cap *= 2;
        }
        offs[n++] = at;
        at = read_ifd(t, at, false);
    }
    *count = n;
    return offs;
}

bool tiff_decode(const uint8_t *data, size_t size, TiffImage *out, char *err, size_t errcap)
{
    return tiff_decode_page(data, size, 0, out, err, errcap);
}

// Where page `page` is: its IFD's offset (0 if none), index in the chain (*ifd), the pages there are (*pages)
static uint64_t locate(Tif *t, int page, int *ifd, int *pages)
{
    uint64_t first = t->big ? (t->n >= 16 ? rdn(t->be, t->d + 8, 8) : 0) : rdn(t->be, t->d + 4, 4), off = 0;
    int ifds = 0, n = 0;
    uint64_t *offs = ifd_chain(t, first, &ifds);
    for (int i = 0; i < ifds; i++)
        n += is_page(t, offs[i]);
    bool all = !n; // (none is a page of its own: each is)
    if (all)
        n = ifds;
    *ifd = -1;
    for (int i = 0, k = 0; i < ifds && page >= 0; i++)
        if ((all || is_page(t, offs[i])) && k++ == page) {
            *ifd = i, off = offs[i];
            break;
        }
    rt_free(offs);
    *pages = n;
    return off;
}

int tiff_page_ifd(const uint8_t *data, size_t size, int page)
{
    Tif *t = tiff_is(data, size) ? rt_alloc(sizeof(*t)) : NULL;
    if (!t)
        return -1;
    t->d = data, t->n = size, t->be = data[0] == 'M', t->big = data[t->be ? 3 : 2] == 43;
    int ifd, pages;
    locate(t, page, &ifd, &pages);
    rt_free(t);
    return ifd;
}

bool tiff_decode_page(const uint8_t *data, size_t size, int page, TiffImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!tiff_is(data, size))
        return fail(err, errcap, "not a TIFF");
    Tif *t = rt_alloc(sizeof(*t));
    if (!t)
        return fail(err, errcap, "out of memory");
    t->d = data, t->n = size, t->be = data[0] == 'M', t->big = data[t->be ? 3 : 2] == 43;
    int ifd, pages;
    uint64_t off = locate(t, page, &ifd, &pages);
    if (!off) // (no such page: the first)
        off = locate(t, page = 0, &ifd, &pages);
    if (off)
        read_ifd(t, off, true);
    out->pages = RT_MAX(pages, 1);
    out->page = page;
    out->ifd = RT_MAX(ifd, 0);
    if (!t->ne) {
        rt_free(t);
        return fail(err, errcap, "no image directory");
    }
    Ctx c = { .t = t, .img = out };
    c.w = (uint32_t)get(t, 256, 0, 0), c.h = (uint32_t)get(t, 257, 0, 0);
    c.spp = (int)get(t, 277, 0, 1), c.bps = (int)get(t, 258, 0, 1), c.fmt = (int)get(t, 339, 0, 1);
    c.comp = (int)get(t, 259, 0, 1), c.planar = (int)get(t, 284, 0, 1), c.predictor = (int)get(t, 317, 0, 1);
    c.fill = (int)get(t, 266, 0, 1);
    c.photo = (int)get(t, 262, 0, c.spp >= 3 ? 2 : 1);
    out->orientation = (int)get(t, 274, 0, 1);
    if (out->orientation < 1 || out->orientation > 8)
        out->orientation = 1;
    const Entry *icc = find(t, 34675);
    if (icc && icc->count >= 132)
        out->icc = icc->val, out->icc_size = (size_t)icc->count;
    c.icc = out->icc != NULL;
    out->bits = c.bps, out->samples = c.spp, out->photometric = c.photo, out->compression = c.comp;
    const char *why = NULL;
    for (int k = 1; k < c.spp && !why; k++)
        if ((int)get(t, 258, (uint64_t)k, (uint64_t)c.bps) != c.bps)
            why = "samples of different sizes";
    c.channels = c.photo <= 1 || c.photo == 3 || (c.photo >= 8 && c.spp == 1) ? 1 : c.photo == 5 ? 4 : 3; // (Lab: L* alone)
    if (!c.w || !c.h || (uint64_t)c.w * c.h > MAX_PIXELS)
        why = !c.w || !c.h ? "no width or height" : "too big a picture";
    else if (c.spp < c.channels || c.spp > 32 || c.bps < 1 || c.bps > 64
             || (c.fmt == 3 && c.bps != 16 && c.bps != 24 && c.bps != 32 && c.bps != 64))
        why = "samples it can't take";
    else if (c.photo > 9 || c.photo == 4 || c.photo == 7 || (c.photo == 5 && get(t, 332, 0, 1) != 1))
        why = "a photometric interpretation it can't take";
    else if (c.photo == 3 && (!find(t, 320) || find(t, 320)->count < 3u << c.bps || c.bps > 16))
        why = "a palette picture without its palette";
    else if (c.comp != 1 && c.comp != 2 && c.comp != 3 && c.comp != 4 && c.comp != 5 && c.comp != 6 && c.comp != 7
             && c.comp != 8 && c.comp != 32946 && c.comp != 32773)
        why = "a compression it can't take";
    else if ((c.comp == 2 || c.comp == 3 || c.comp == 4) && (c.bps != 1 || c.spp != 1))
        why = "fax compression of more than one bit";
    else if ((c.comp == 3 && (get(t, 292, 0, 0) & 2)) || (c.comp == 4 && (get(t, 293, 0, 0) & 2)))
        why = "fax data in uncompressed mode";
    if (why) {
        rt_free(t);
        return fail(err, errcap, why);
    }
    // alpha: the first extra sample that is
    c.alpha_at = -1;
    const Entry *extra = find(t, 338);
    for (uint64_t k = 0; extra && k < extra->count && c.channels + (int)k < c.spp && c.alpha_at < 0; k++) {
        uint64_t kind = get(t, 338, k, 0);
        if (kind == 1 || kind == 2)
            c.alpha_at = c.channels + (int)k, c.assoc = kind == 1;
    }
    // YCbCr's conversion
    c.sub_h = (int)get(t, 530, 0, 2), c.sub_v = (int)get(t, 530, 1, 2);
    if (c.sub_h != 1 && c.sub_h != 2 && c.sub_h != 4)
        c.sub_h = 2;
    if (c.sub_v != 1 && c.sub_v != 2 && c.sub_v != 4)
        c.sub_v = 2;
    c.luma[0] = getf(t, 529, 0, 0.299), c.luma[1] = getf(t, 529, 1, 0.587), c.luma[2] = getf(t, 529, 2, 0.114);
    double defs[6] = { 0, 255, 128, 255, 128, 255 };
    for (int i = 0; i < 6; i++)
        c.refbw[i] = getf(t, 532, (uint64_t)i, defs[i]);
    for (int i = 0; i < 6; i += 2)
        if (c.refbw[i + 1] == c.refbw[i])
            c.refbw[i + 1] = c.refbw[i] + 1;
    // the output
    bool sixteen = (c.bps > 8 && c.photo != 3 && c.photo != 5 && c.photo != 6 && c.comp != 7 && c.comp != 6) || c.photo >= 8
                || (c.photo == 3 && c.bps == 16) || c.fmt == 3;
    out->width = c.w, out->height = c.h, out->depth = sixteen ? 16 : 8;
    out->cmyk = c.photo == 5;
    out->srgb = c.photo >= 8 || (c.fmt == 3 && !c.icc);
    size_t npx = (size_t)c.w * c.h;
    out->pixels = rt_alloc(npx * 4 * (sixteen ? 2 : 1));
    if (!out->pixels) {
        rt_free(t);
        return fail(err, errcap, "out of memory");
    }
    if (sixteen)
        c.out16 = out->pixels;
    else
        c.out8 = out->pixels;
    // strips or tiles (tiles whose places some early writers put in the strip tags too)
    c.tiled = find(t, 322) && find(t, 323) && (find(t, 324) || find(t, 273));
    out->tiled = c.tiled;
    uint32_t rps = (uint32_t)RT_MIN(get(t, 278, 0, c.h), (uint64_t)c.h);
    if (!rps)
        rps = c.h;
    c.cw = c.tiled ? (uint32_t)get(t, 322, 0, 0) : c.w;
    c.ch = c.tiled ? (uint32_t)get(t, 323, 0, 0) : rps;
    if (!c.cw || !c.ch || (uint64_t)c.cw * c.ch > MAX_PIXELS) {
        tiff_free(out);
        rt_free(t);
        return fail(err, errcap, "broken tile or strip sizes");
    }
    int off_tag = c.tiled && find(t, 324) ? 324 : 273, cnt_tag = c.tiled && find(t, 325) ? 325 : 279;
    uint32_t across = (c.w + c.cw - 1) / c.cw, down = (c.h + c.ch - 1) / c.ch;
    int planes = c.planar == 2 ? c.spp : 1;
    uint64_t per_plane = (uint64_t)across * down;
    const Entry *offs = find(t, off_tag);
    if (!offs || offs->count < per_plane * (uint64_t)planes) {
        tiff_free(out);
        rt_free(t);
        return fail(err, errcap, "strips or tiles missing");
    }
    int ss = c.planar == 2 ? 1 : c.spp; // samples a pixel in a strip's rows
    size_t rb = ((size_t)c.cw * (size_t)ss * (size_t)c.bps + 7) / 8;
    bool ycbcr_units = c.photo == 6 && c.comp != 7 && c.planar != 2 && c.bps == 8;
    size_t unit_row = ((size_t)(c.cw + (uint32_t)c.sub_h - 1) / (uint32_t)c.sub_h) * ((size_t)c.sub_h * c.sub_v + 2);
    size_t want = ycbcr_units ? unit_row * ((size_t)(c.ch + (uint32_t)c.sub_v - 1) / (uint32_t)c.sub_v) : rb * c.ch;
    // planar YCbCr: Cb and Cr planes subsampled, each strip's rows / sub_v of them
    c.ycc_sub = c.photo == 6 && c.planar == 2 && (c.sub_h > 1 || c.sub_v > 1);
    c.crb = (((size_t)c.cw + (size_t)c.sub_h - 1) / (size_t)c.sub_h * (size_t)c.bps + 7) / 8;
    if (c.photo == 5 && c.alpha_at >= 0) // CMYK's alpha: a plane of its own
        out->alpha = c.alpha = rt_alloc(npx ? npx : 1);
    uint8_t *raw[32] = { 0 };
    uint8_t *tmp = rt_alloc(rb + 16);
    bool ok = tmp != NULL;
    uint64_t with_data = 0;
    // old-style JPEG with the whole picture as one JPEG (JPEGInterchangeFormat), else its strips or tiles made whole
    bool whole = false;
    if (c.comp == 6 && get(t, 513, 0, 0) && get(t, 514, 0, 0)) {
        uint64_t off = get(t, 513, 0, 0), len = get(t, 514, 0, 0);
        if (off < size && len <= size - off && put_jpeg(&c, data + off, (size_t)len, 0, 0, c.w, c.h, true))
            whole = true, with_data++;
    }
    for (uint64_t chunk = 0; ok && !whole && chunk < per_plane; chunk++) {
        uint32_t x0 = (uint32_t)(chunk % across) * c.cw, y0 = (uint32_t)(chunk / across) * c.ch;
        uint32_t rows = c.tiled ? c.ch : RT_MIN(c.ch, c.h - y0), done = rows; // (done: the rows that decoded whole)
        bool any = false;
        for (int p = 0; p < planes && ok; p++) {
            bool chroma = c.ycc_sub && (p == 1 || p == 2);
            size_t prb = chroma ? c.crb : rb;
            uint32_t prows = chroma ? (rows + (uint32_t)c.sub_v - 1) / (uint32_t)c.sub_v : rows;
            size_t pwant = chroma ? c.crb * ((c.ch + (size_t)c.sub_v - 1) / (size_t)c.sub_v) : want;
            uint64_t idx = (uint64_t)p * per_plane + chunk;
            uint64_t off = get(t, off_tag, idx, 0);
            uint64_t len = find(t, cnt_tag) ? get(t, cnt_tag, idx, 0) : (c.comp == 1 ? pwant : 0);
            rt_free(raw[p]);
            raw[p] = NULL;
            if (!off || off >= size) {
                out->damaged = true;
                done = 0;
                continue;
            }
            if (len > size - off) {
                len = size - off;
                out->damaged = true;
            }
            const uint8_t *s = data + off;
            uint8_t *rev = NULL;
            if (c.fill == 2 && c.comp != 7 && c.comp != 6) { // the bits of each byte the other way round
                if (!(rev = rt_alloc(len ? (size_t)len : 1))) {
                    ok = false;
                    break;
                }
                memcpy(rev, s, (size_t)len);
                reverse_bits(rev, (size_t)len);
                s = rev;
            }
            if (c.comp == 7 || c.comp == 6) {
                if (!put_jpeg(&c, s, (size_t)len, x0, y0, c.cw, c.ch, false))
                    out->damaged = true;
                else
                    with_data++;
                rt_free(rev);
                continue;
            }
            raw[p] = rt_alloc(pwant ? pwant : 1);
            if (!raw[p]) {
                rt_free(rev);
                ok = false;
                break;
            }
            size_t got = 0;
            switch (c.comp) {
            case 1: got = RT_MIN((size_t)len, pwant); memcpy(raw[p], s, got); break;
            case 32773: got = packbits(s, (size_t)len, raw[p], pwant); break;
            case 5: got = lzw(s, (size_t)len, raw[p], pwant); break;
            case 8:
            case 32946: {
                size_t cap = pwant;
                inflate_data(s, (size_t)len, true, &raw[p], &cap, &got, pwant);
                break;
            }
            default: got = fax(c.comp, (uint32_t)get(t, 292, 0, 0), s, (size_t)len, raw[p], (int)c.cw, (int)rows); break;
            }
            rt_free(rev);
            // the rows that are all there (of the strip's or tile's, for this plane)
            size_t row_bytes = ycbcr_units ? unit_row : prb;
            uint32_t whole = (uint32_t)RT_MIN(got / RT_MAX(row_bytes, (size_t)1), (size_t)UINT32_MAX);
            if (ycbcr_units)
                whole *= (uint32_t)c.sub_v;
            else if (chroma)
                whole = whole * (uint32_t)c.sub_v;
            if (whole < (chroma ? prows * (uint32_t)c.sub_v : rows)) {
                out->damaged = true;
                done = RT_MIN(done, whole);
            }
            any = got > 0;
        }
        if (!ok || !any || c.comp == 7 || c.comp == 6)
            continue;
        with_data++;
        if (ycbcr_units) {
            put_ycbcr(&c, raw[0], want, x0, y0, done);
            continue;
        }
        // predictors, row by row
        bool be = t->be;
        if ((c.predictor == 2 && c.bps % 8 == 0 && c.bps <= 64) || (c.predictor == 3 && c.fmt == 3)) {
            for (int p = 0; p < planes; p++)
                for (uint32_t r = 0; raw[p] && r < c.ch; r++) {
                    uint8_t *row = raw[p] + rb * r;
                    size_t samples = (size_t)c.cw * (size_t)ss;
                    if (c.predictor == 2)
                        undo_diff(row, samples, c.bps, ss, be);
                    else
                        undo_float(row, samples, c.bps, ss, tmp);
                }
            if (c.predictor == 3)
                be = true;
        }
        if (planes > 1 && c.planar == 2) { // a plane that's missing: zeros
            for (int p = 0; p < planes; p++)
                if (!raw[p] && !(raw[p] = rt_alloc(want ? want : 1)))
                    ok = false;
        }
        if (ok)
            put_rows(&c, raw, rb, x0, y0, done, be);
    }
    for (int p = 0; p < 32; p++)
        rt_free(raw[p]);
    rt_free(tmp);
    rt_free(t);
    if (!ok || !with_data) {
        tiff_free(out);
        return fail(err, errcap, ok ? "no image data that can be read" : "out of memory");
    }
    return true;
}
