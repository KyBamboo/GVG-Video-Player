// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// inflate.c - DEFLATE decoding (RFC 1951) and its zlib wrapper (RFC 1950). See inflate.h.
//
// Blocks: stored (aligned, LEN and its complement, the bytes), fixed Huffman codes and dynamic ones (HLIT, HDIST,
// HCLEN and the code length code's lengths in its odd order, then the run-length coded lengths of both
// alphabets). Lengths 3-258 and distances 1-32768 take their extra bits from the tables below.
//
// Fast enough for pictures (PNG): bits come from a 64-bit buffer, least significant first, and codes of up to
// FAST_BITS bits are looked up in one table indexed by the next bits as they arrive (DEFLATE sends a code's first
// bit first, so the table is filled at the codes' bit-reversed values); longer ones are found by comparing the next
// 16 bits, reversed, with the last code of each length (canonical codes).
#include "inflate.h"

#define FAST_BITS 10

typedef struct Bits {
    const uint8_t *d;
    size_t n, pos; // bytes; pos may run past n, the missing bytes read as 0 (checked at the end)
    uint64_t buf;
    int nbits;
} Bits;

static inline void refill(Bits *b)
{
    while (b->nbits <= 56) {
        uint64_t v = b->pos < b->n ? b->d[b->pos] : 0;
        b->pos++;
        b->buf |= v << b->nbits;
        b->nbits += 8;
    }
}

// count (0-16) bits, least significant first
static inline unsigned getbits(Bits *b, int count)
{
    if (b->nbits < count)
        refill(b);
    unsigned v = (unsigned)(b->buf & ((1u << count) - 1));
    b->buf >>= count;
    b->nbits -= count;
    return v;
}

// Whether no more than the data's own bits were used
static bool within(const Bits *b)
{
    return b->pos <= b->n || (b->pos - b->n) * 8 <= (size_t)b->nbits;
}

typedef struct Huff {
    uint16_t fast[1 << FAST_BITS]; // length << 9 | symbol; 0: a longer code
    uint32_t maxcode[18];          // one past the last code of each length, as the top bits of 16
    uint16_t firstcode[17], firstsym[17];
    uint8_t size[320];
    uint16_t value[320];
} Huff;

static int reverse(int v, int bits)
{
    int r = 0;
    for (int i = 0; i < bits; i++, v >>= 1)
        r = r << 1 | (v & 1);
    return r;
}

// From each symbol's code length; false if the lengths over-subscribe the code (incomplete ones are allowed)
static bool huff_build(Huff *h, const uint8_t *len, int n)
{
    int sizes[17] = { 0 }, next[17];
    memset(h->fast, 0, sizeof(h->fast));
    for (int i = 0; i < n; i++)
        sizes[len[i]]++;
    sizes[0] = 0;
    int code = 0, k = 0;
    for (int l = 1; l < 16; l++) {
        next[l] = code;
        h->firstcode[l] = (uint16_t)code;
        h->firstsym[l] = (uint16_t)k;
        code += sizes[l];
        if (sizes[l] && code > (1 << l))
            return false;
        h->maxcode[l] = (uint32_t)code << (16 - l);
        code <<= 1;
        k += sizes[l];
    }
    h->maxcode[16] = h->maxcode[17] = 0x10000;
    for (int i = 0; i < n; i++) {
        int l = len[i];
        if (!l)
            continue;
        int c = next[l] - h->firstcode[l] + h->firstsym[l];
        h->size[c] = (uint8_t)l;
        h->value[c] = (uint16_t)i;
        if (l <= FAST_BITS)
            for (int j = reverse(next[l], l); j < (1 << FAST_BITS); j += 1 << l)
                h->fast[j] = (uint16_t)(l << 9 | i);
        next[l]++;
    }
    return true;
}

static inline int decode(Bits *b, const Huff *h)
{
    if (b->nbits < 16)
        refill(b);
    int f = h->fast[b->buf & ((1 << FAST_BITS) - 1)];
    if (f) {
        int l = f >> 9;
        b->buf >>= l;
        b->nbits -= l;
        return f & 511;
    }
    uint32_t k = (uint32_t)reverse((int)(b->buf & 0xffff), 16);
    int l = FAST_BITS + 1;
    while (l < 16 && k >= h->maxcode[l])
        l++;
    if (l >= 16)
        return -1;
    int c = (int)(k >> (16 - l)) - h->firstcode[l] + h->firstsym[l];
    if (c < 0 || c >= 320 || h->size[c] != l)
        return -1;
    b->buf >>= l;
    b->nbits -= l;
    return h->value[c];
}

static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83,
                                       99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11,
                                        12, 12, 13, 13 };

typedef struct Out {
    uint8_t **d;
    size_t *cap, len, max;
} Out;

// Room for count more bytes
static bool room(Out *o, size_t count)
{
    if (o->len + count <= *o->cap)
        return true;
    if (o->len + count > o->max)
        return false;
    size_t cap = RT_MAX(*o->cap * 2, (size_t)4096);
    cap = RT_MAX(cap, o->len + count);
    cap = RT_MIN(cap, o->max);
    uint8_t *bigger = rt_realloc(*o->d, cap);
    if (!bigger)
        return false;
    *o->d = bigger;
    *o->cap = cap;
    return true;
}

static bool codes(Bits *b, Out *o, const Huff *lit, const Huff *dist)
{
    for (;;) {
        int s = decode(b, lit);
        if (s < 0)
            return false;
        if (s < 256) {
            if (!room(o, 1))
                return false;
            (*o->d)[o->len++] = (uint8_t)s;
            continue;
        }
        if (s == 256)
            return within(b);
        s -= 257;
        if (s >= 29)
            return false;
        size_t length = len_base[s] + getbits(b, len_extra[s]);
        int ds = decode(b, dist);
        if (ds < 0 || ds >= 30)
            return false;
        size_t back = dist_base[ds] + getbits(b, dist_extra[ds]);
        if (back > o->len || !room(o, length) || !within(b))
            return false;
        uint8_t *p = *o->d + o->len, *q = p - back;
        if (back >= length) {
            memcpy(p, q, length);
        } else {
            for (size_t i = 0; i < length; i++)
                p[i] = q[i];
        }
        o->len += length;
    }
}

static bool fixed_block(Bits *b, Out *o)
{
    static Huff lit, dist;
    static volatile bool made;
    if (!made) { // (the same tables each time: a race only writes the same values)
        uint8_t len[288];
        for (int i = 0; i < 288; i++)
            len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        huff_build(&lit, len, 288);
        for (int i = 0; i < 30; i++)
            len[i] = 5;
        huff_build(&dist, len, 30);
        made = true;
    }
    return codes(b, o, &lit, &dist);
}

static bool dynamic_block(Bits *b, Out *o)
{
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    int nlen = (int)getbits(b, 5) + 257, ndist = (int)getbits(b, 5) + 1, ncode = (int)getbits(b, 4) + 4;
    if (nlen > 286 || ndist > 30)
        return false;
    uint8_t len[320] = { 0 };
    for (int i = 0; i < ncode; i++)
        len[order[i]] = (uint8_t)getbits(b, 3);
    Huff h[3];
    Huff *lens = &h[0], *lit = &h[1], *dist = &h[2];
    bool ok = huff_build(lens, len, 19);
    memset(len, 0, sizeof(len));
    for (int i = 0; ok && i < nlen + ndist;) {
        int s = decode(b, lens);
        if (s < 0) {
            ok = false;
        } else if (s < 16) {
            len[i++] = (uint8_t)s;
        } else {
            int rep, v = 0;
            if (s == 16) {
                if (!i) {
                    ok = false;
                    break;
                }
                v = len[i - 1];
                rep = (int)getbits(b, 2) + 3;
            } else if (s == 17) {
                rep = (int)getbits(b, 3) + 3;
            } else {
                rep = (int)getbits(b, 7) + 11;
            }
            if (i + rep > nlen + ndist) {
                ok = false;
                break;
            }
            while (rep--)
                len[i++] = (uint8_t)v;
        }
    }
    ok = ok && within(b) && len[256] && huff_build(lit, len, nlen) && huff_build(dist, len + nlen, ndist);
    return ok && codes(b, o, lit, dist);
}

bool inflate_data(const uint8_t *in, size_t n, bool zlib, uint8_t **out, size_t *cap, size_t *len, size_t max)
{
    *len = 0;
    if (zlib) {
        if (n < 2 || (in[0] & 15) != 8 || ((in[0] << 8 | in[1]) % 31) || (in[1] & 0x20))
            return false; // not DEFLATE, a bad check, or a preset dictionary
        in += 2, n -= 2;
    }
    Bits b = { in, n, 0, 0, 0 };
    Out o = { out, cap, 0, max };
    for (;;) {
        int last = (int)getbits(&b, 1), type = (int)getbits(&b, 2);
        bool ok;
        if (type == 0) { // stored: to a byte boundary, then LEN, NLEN and the bytes
            getbits(&b, b.nbits & 7);
            size_t l = getbits(&b, 16), nl = getbits(&b, 16);
            // the whole bytes still in the buffer given back: the block's bytes come straight from the input
            size_t at = b.pos - (size_t)(b.nbits / 8);
            b.buf = 0;
            b.nbits = 0;
            size_t have = at <= n ? RT_MIN(l, n - at) : 0; // (cut short: as much as there is)
            ok = (l ^ 0xffff) == nl && at <= n && room(&o, have);
            if (ok) {
                memcpy(*o.d + o.len, in + at, have);
                o.len += have;
                b.pos = at + have;
                ok = have == l;
            }
        } else if (type == 1) {
            ok = fixed_block(&b, &o);
        } else if (type == 2) {
            ok = dynamic_block(&b, &o);
        } else {
            ok = false;
        }
        *len = o.len; // (on failure, what came before it: a damaged picture can show that much)
        if (!ok || !within(&b))
            return false;
        if (last)
            break;
    }
    return true;
}
