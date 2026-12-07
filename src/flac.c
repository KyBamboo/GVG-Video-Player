// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// flac.c - FLAC decoder. See flac.h. Section numbers refer to RFC 9639.
#include "flac.h"

// ---------------------------------------------------------------------------
// CRCs: CRC-8 (polynomial 0x07) over a frame header, CRC-16 (0x8005) over
// the whole frame, both MSB first from 0 (9.1.8, 9.3)

static uint8_t crc8_table[256];
static uint16_t crc16_table[8][256]; // [k]: a byte's effect k more bytes later (slicing by 8)

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (int i = 0; i < 256; i++) {
        uint8_t c8 = (uint8_t)i;
        uint16_t c16 = (uint16_t)(i << 8);
        for (int k = 0; k < 8; k++) {
            c8 = (uint8_t)(c8 & 0x80 ? (c8 << 1) ^ 0x07 : c8 << 1);
            c16 = (uint16_t)(c16 & 0x8000 ? (c16 << 1) ^ 0x8005 : c16 << 1);
        }
        crc8_table[i] = c8;
        crc16_table[0][i] = c16;
    }
    for (int k = 1; k < 8; k++)
        for (int i = 0; i < 256; i++) {
            uint16_t v = crc16_table[k - 1][i];
            crc16_table[k][i] = (uint16_t)(v << 8) ^ crc16_table[0][v >> 8];
        }
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

static uint8_t crc8(const uint8_t *p, size_t n)
{
    uint8_t c = 0;
    while (n--)
        c = crc8_table[c ^ *p++];
    return c;
}

// The CRC is linear, so 8 bytes at a time: each byte's (and the running
// value's) effect looked up independently and combined.
static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0;
    const uint16_t (*t)[256] = (const uint16_t (*)[256])crc16_table;
    for (; n >= 8; n -= 8, p += 8)
        c = t[7][(c >> 8) ^ p[0]] ^ t[6][(c & 0xff) ^ p[1]] ^ t[5][p[2]] ^ t[4][p[3]] ^ t[3][p[4]] ^ t[2][p[5]]
          ^ t[1][p[6]] ^ t[0][p[7]];
    while (n--)
        c = (uint16_t)(c << 8) ^ t[0][(c >> 8) ^ *p++];
    return c;
}

// ---------------------------------------------------------------------------
// Headers

bool flac_parse_streaminfo(const uint8_t *p, size_t size, FlacInfo *o)
{
    if (size < 34)
        return false;
    o->min_block = p[0] << 8 | p[1];
    o->max_block = p[2] << 8 | p[3];
    o->min_frame = p[4] << 16 | p[5] << 8 | p[6];
    o->max_frame = p[7] << 16 | p[8] << 8 | p[9];
    o->sample_rate = p[10] << 12 | p[11] << 4 | p[12] >> 4;
    o->channels = ((p[12] >> 1) & 7) + 1;
    o->bits = ((p[12] & 1) << 4 | p[13] >> 4) + 1;
    o->total_samples = (uint64_t)(p[13] & 15) << 32 | (uint64_t)p[14] << 24 | (uint32_t)p[15] << 16 | p[16] << 8 | p[17];
    return o->sample_rate > 0 && o->bits >= 4 && o->max_block > 0;
}

static const int rate_codes[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
static const int bits_codes[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

int flac_frame_header(const uint8_t *p, size_t avail, const FlacInfo *info, FlacFrame *f)
{
    // sync 0b11111111111110, a reserved 0 bit, the blocking strategy (9.1)
    if (avail < 6 || p[0] != 0xff || (p[1] & 0xfe) != 0xf8)
        return 0;
    int bs_code = p[2] >> 4, sr_code = p[2] & 15, ch_code = p[3] >> 4, bits_code = (p[3] >> 1) & 7;
    if (bs_code == 0 || sr_code == 15 || ch_code > 10 || bits_code == 3 || (p[3] & 1))
        return 0;
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    f->variable = p[1] & 1;

    // Frame number (fixed block size) or sample number, coded like UTF-8 (9.1.5)
    size_t n = 4;
    int extra;
    uint64_t v = p[n++];
    if (v < 0x80)
        extra = 0;
    else if ((v & 0xe0) == 0xc0)
        v &= 0x1f, extra = 1;
    else if ((v & 0xf0) == 0xe0)
        v &= 0x0f, extra = 2;
    else if ((v & 0xf8) == 0xf0)
        v &= 0x07, extra = 3;
    else if ((v & 0xfc) == 0xf8)
        v &= 0x03, extra = 4;
    else if ((v & 0xfe) == 0xfc)
        v &= 0x01, extra = 5;
    else if (v == 0xfe)
        v = 0, extra = 6;
    else
        return 0;
    if (n + (size_t)extra + 5 > avail)
        return 0;
    for (int i = 0; i < extra; i++) {
        if ((p[n] & 0xc0) != 0x80)
            return 0;
        v = v << 6 | (p[n++] & 0x3f);
    }

    // Block size and sample rate, possibly spelled out after the number (9.1.1, 9.1.2)
    if (bs_code == 1)
        f->block_size = 192;
    else if (bs_code <= 5)
        f->block_size = 576 << (bs_code - 2);
    else if (bs_code == 6)
        f->block_size = p[n++] + 1;
    else if (bs_code == 7)
        f->block_size = (p[n] << 8 | p[n + 1]) + 1, n += 2;
    else
        f->block_size = 256 << (bs_code - 8);
    if (sr_code == 0)
        f->sample_rate = info->sample_rate;
    else if (sr_code < 12)
        f->sample_rate = rate_codes[sr_code];
    else if (sr_code == 12)
        f->sample_rate = p[n++] * 1000;
    else if (sr_code == 13)
        f->sample_rate = p[n] << 8 | p[n + 1], n += 2;
    else
        f->sample_rate = (p[n] << 8 | p[n + 1]) * 10, n += 2;
    f->bits = bits_code ? bits_codes[bits_code] : info->bits;
    f->assignment = ch_code;
    f->channels = ch_code < 8 ? ch_code + 1 : 2;
    if (crc8(p, n) != p[n])
        return 0;

    // A fixed block size stream numbers its frames; all but the last hold
    // the same number of samples.
    int nominal = info->min_block == info->max_block ? info->max_block : f->block_size;
    f->first_sample = f->variable ? v : v * (uint64_t)nominal;
    return (int)n + 1;
}

// ---------------------------------------------------------------------------
// Bit reader: up to 63 bits cached, MSB first. Reading past the end yields
// zeros; overran() tells whether the reads went past the data.

typedef struct Br {
    const uint8_t *data;
    size_t size, pos; // bytes; pos may pass size while zeros are cached
    uint64_t cache;
    int n; // valid bits in cache
} Br;

static inline void br_refill(Br *b)
{
    if (b->n > 55)
        return;
    if (b->pos + 8 <= b->size) { // whole bytes of one big-endian load, keeping the bits past them zero
        uint64_t w;
        memcpy(&w, b->data + b->pos, 8);
        w = __builtin_bswap64(w);
        int bytes = (63 - b->n) >> 3, fill = b->n + 8 * bytes;
        b->cache |= (w >> b->n) & ~(~0ull >> fill);
        b->pos += (size_t)bytes;
        b->n = fill;
        return;
    }
    while (b->n <= 55) {
        b->cache |= (uint64_t)(b->pos < b->size ? b->data[b->pos] : 0) << (56 - b->n);
        b->pos++;
        b->n += 8;
    }
}

static inline bool br_overran(const Br *b)
{
    return b->pos * 8 - (size_t)b->n > b->size * 8;
}

static inline uint32_t br_u(Br *b, int bits) // bits <= 32
{
    if (!bits)
        return 0;
    br_refill(b);
    uint32_t v = (uint32_t)(b->cache >> (64 - bits));
    b->cache <<= bits;
    b->n -= bits;
    return v;
}

static inline int32_t br_s(Br *b, int bits) // bits 1..32
{
    uint32_t v = br_u(b, bits);
    return bits == 32 ? (int32_t)v : (int32_t)(v << (32 - bits)) >> (32 - bits);
}

// Zeros before the next 1 (which is consumed too).
static inline uint32_t br_unary(Br *b)
{
    uint32_t q = 0;
    for (;;) {
        br_refill(b);
        if (b->cache) {
            int z = __builtin_clzll(b->cache); // cached bits past n are zero, so z < n
            b->cache <<= z + 1;
            b->n -= z + 1;
            return q + (uint32_t)z;
        }
        q += (uint32_t)b->n;
        b->n = 0;
        if (br_overran(b))
            return q;
    }
}

// ---------------------------------------------------------------------------
// Subframes (9.2)

struct FlacDecoder {
    FlacInfo info;
    int32_t *buf[FLAC_MAX_CHANNELS];
};

// Partitioned Rice residual (9.2.7) into res[0 .. block - order).
static bool read_residual(Br *b, int block, int order, int32_t *res)
{
    int method = (int)br_u(b, 2);
    if (method > 1)
        return false;
    int param_bits = method ? 5 : 4, escape = method ? 31 : 15;
    int order_bits = (int)br_u(b, 4), parts = 1 << order_bits, per_part = block >> order_bits;
    if ((block & (parts - 1)) || per_part < order)
        return false;
    int i = 0;
    for (int part = 0; part < parts; part++) {
        int count = part ? per_part : per_part - order, k = (int)br_u(b, param_bits);
        if (k == escape) { // raw signed values of a given width
            int width = (int)br_u(b, 5);
            for (int j = 0; j < count; j++)
                res[i++] = width ? br_s(b, width) : 0;
            continue;
        }
        for (int j = 0; j < count; j++) {
            // Usually the unary part and the k low bits are both in the cache.
            br_refill(b);
            uint64_t u, c = b->cache;
            int z = c ? __builtin_clzll(c) : 64;
            if (z + 1 + k <= b->n) {
                u = (uint64_t)z << k | (k ? (c << (z + 1)) >> (64 - k) : 0);
                b->cache = c << (z + 1 + k);
                b->n -= z + 1 + k;
            } else {
                u = (uint64_t)br_unary(b) << k; // (two reads: two statements, as C leaves the order of
                u |= br_u(b, k);                //  an expression's operands open)
                if (u > 0xffffffffu)
                    return false;
            }
            res[i++] = (int32_t)((uint32_t)u >> 1) ^ -(int32_t)(u & 1);
        }
        if (br_overran(b))
            return false;
    }
    return true;
}

static int ilog2(int v)
{
    int r = 0;
    while (v >>= 1)
        r++;
    return r;
}

// Linear prediction out[i] += (sum coef[j] out[i - 1 - j]) >> shift, with
// the order a compile-time constant for 1-12 so the loop is unrolled and
// the coefficients stay in registers.
#define LPC_LOOP(T, N)                                                                                               \
    for (int i = (N); i < block; i++) {                                                                                \
        T sum = 0;                                                                                                     \
        for (int j = 0; j < (N); j++)                                                                                  \
            sum += (T)coef[j] * out[i - 1 - j];                                                                        \
        out[i] = (int32_t)(out[i] + (sum >> shift));                                                                   \
    }

#define LPC_ORDERS(T)                                                                                                \
    switch (order) {                                                                                                   \
    case 1: LPC_LOOP(T, 1) break;                                                                                      \
    case 2: LPC_LOOP(T, 2) break;                                                                                      \
    case 3: LPC_LOOP(T, 3) break;                                                                                      \
    case 4: LPC_LOOP(T, 4) break;                                                                                      \
    case 5: LPC_LOOP(T, 5) break;                                                                                      \
    case 6: LPC_LOOP(T, 6) break;                                                                                      \
    case 7: LPC_LOOP(T, 7) break;                                                                                      \
    case 8: LPC_LOOP(T, 8) break;                                                                                      \
    case 9: LPC_LOOP(T, 9) break;                                                                                      \
    case 10: LPC_LOOP(T, 10) break;                                                                                    \
    case 11: LPC_LOOP(T, 11) break;                                                                                    \
    case 12: LPC_LOOP(T, 12) break;                                                                                    \
    default: LPC_LOOP(T, order) break;                                                                                 \
    }

// The sums fit in 32 bits (the caller checked the widths).
static void lpc32(int32_t *out, int block, const int32_t *coef, int order, int shift)
{
    LPC_ORDERS(int32_t)
}

static void lpc64(int32_t *out, int block, const int32_t *coef, int order, int shift)
{
    LPC_ORDERS(int64_t)
}

static bool read_subframe(Br *b, int bits, int block, int32_t *out)
{
    if (br_u(b, 1)) // zero padding bit
        return false;
    int type = (int)br_u(b, 6), wasted = 0;
    if (br_u(b, 1)) { // wasted bits per sample: unary coded, less one
        wasted = (int)br_unary(b) + 1;
        if (wasted >= bits)
            return false;
        bits -= wasted;
    }
    if (bits > 32)
        return false;

    if (type == 0) { // CONSTANT
        int32_t v = br_s(b, bits);
        for (int i = 0; i < block; i++)
            out[i] = v;
    } else if (type == 1) { // VERBATIM
        for (int i = 0; i < block; i++)
            out[i] = br_s(b, bits);
    } else if (type >= 8 && type <= 12) { // FIXED predictor of order 0-4
        int order = type - 8;
        if (order > block)
            return false;
        for (int i = 0; i < order; i++)
            out[i] = br_s(b, bits);
        if (!read_residual(b, block, order, out + order))
            return false;
        // s[i] = r[i] + binomial weights of the previous samples (in 64 bits for wide samples)
        switch (order) {
        case 1:
            for (int i = 1; i < block; i++)
                out[i] = (int32_t)((int64_t)out[i] + out[i - 1]);
            break;
        case 2:
            for (int i = 2; i < block; i++)
                out[i] = (int32_t)(out[i] + 2 * (int64_t)out[i - 1] - out[i - 2]);
            break;
        case 3:
            for (int i = 3; i < block; i++)
                out[i] = (int32_t)(out[i] + 3 * ((int64_t)out[i - 1] - out[i - 2]) + out[i - 3]);
            break;
        case 4:
            for (int i = 4; i < block; i++)
                out[i] = (int32_t)(out[i] + 4 * ((int64_t)out[i - 1] + out[i - 3]) - 6 * (int64_t)out[i - 2] - out[i - 4]);
            break;
        }
    } else if (type >= 32) { // LPC of order 1-32
        int order = type - 31;
        if (order > block)
            return false;
        for (int i = 0; i < order; i++)
            out[i] = br_s(b, bits);
        int precision = (int)br_u(b, 4) + 1, shift = br_s(b, 5);
        if (precision == 16 || shift < 0)
            return false;
        int32_t coef[32];
        for (int i = 0; i < order; i++)
            coef[i] = br_s(b, precision);
        if (!read_residual(b, block, order, out + order))
            return false;
        if (bits + precision + ilog2(order) <= 32)
            lpc32(out, block, coef, order, shift);
        else
            lpc64(out, block, coef, order, shift);
    } else {
        return false; // reserved subframe type
    }
    if (wasted)
        for (int i = 0; i < block; i++)
            out[i] = (int32_t)((uint32_t)out[i] << wasted);
    return !br_overran(b);
}

// ---------------------------------------------------------------------------

FlacDecoder *flac_create(const FlacInfo *info)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    FlacDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->info = *info;
    for (int c = 0; c < FLAC_MAX_CHANNELS; c++) {
        if (!(d->buf[c] = rt_alloc(FLAC_MAX_BLOCK * sizeof(int32_t)))) {
            flac_destroy(d);
            return NULL;
        }
    }
    return d;
}

void flac_destroy(FlacDecoder *d)
{
    if (!d)
        return;
    for (int c = 0; c < FLAC_MAX_CHANNELS; c++)
        rt_free(d->buf[c]);
    rt_free(d);
}

FlacResult flac_decode_frame(FlacDecoder *d, const uint8_t *data, size_t avail, FlacFrame *f, size_t *size,
                             int32_t *out)
{
    *size = 0;
    int hlen = flac_frame_header(data, avail, &d->info, f);
    if (!hlen)
        return avail < 16 ? FLAC_NEED_DATA : FLAC_BAD_FRAME;
    if (f->block_size > FLAC_MAX_BLOCK || f->channels != d->info.channels || f->bits > 32)
        return FLAC_BAD_FRAME;

    Br b = { data + hlen, avail - (size_t)hlen, 0, 0, 0 };
    for (int c = 0; c < f->channels; c++) {
        // the side channel of a stereo pair carries one more bit (4.2)
        bool side = (f->assignment == 8 && c == 1) || (f->assignment == 9 && c == 0) || (f->assignment == 10 && c == 1);
        if (!read_subframe(&b, f->bits + side, f->block_size, d->buf[c]))
            return br_overran(&b) ? FLAC_NEED_DATA : FLAC_BAD_FRAME;
    }
    // byte alignment, then the CRC-16 of everything before it
    size_t used = (b.pos * 8 - (size_t)b.n + 7) / 8, total = (size_t)hlen + used + 2;
    if (total > avail)
        return FLAC_NEED_DATA;
    *size = total;
    if (crc16(data, total - 2) != (data[total - 2] << 8 | data[total - 1]))
        return FLAC_BAD_FRAME;

    int n = f->block_size, ch = f->channels;
    int32_t *b0 = d->buf[0], *b1 = d->buf[1];
    switch (f->assignment) { // stereo decorrelation (4.2)
    case 8: // left, side: right = left - side
        for (int i = 0; i < n; i++)
            b1[i] = (int32_t)((int64_t)b0[i] - b1[i]);
        break;
    case 9: // side, right: left = side + right
        for (int i = 0; i < n; i++)
            b0[i] = (int32_t)((int64_t)b0[i] + b1[i]);
        break;
    case 10: // mid, side: the side's lowest bit restores the mid's
        for (int i = 0; i < n; i++) {
            int64_t mid = (int64_t)b0[i] * 2 | (b1[i] & 1), side = b1[i];
            b0[i] = (int32_t)((mid + side) >> 1);
            b1[i] = (int32_t)((mid - side) >> 1);
        }
        break;
    }
    for (int c = 0; c < ch; c++) {
        const int32_t *src = d->buf[c];
        for (int i = 0; i < n; i++)
            out[i * ch + c] = src[i];
    }
    return FLAC_OK;
}
