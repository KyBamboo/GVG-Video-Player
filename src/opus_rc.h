// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// opus_rc.h - the Opus range decoder (RFC 6716 4.1), shared by SILK and CELT.
//
// Symbols come from the front of the frame, raw bits (ec_dec_bits) from the
// back. Reading past either end yields zeros; the arithmetic follows the
// reference decoder exactly, as the bitstream depends on it.
#pragma once
#include "rt.h"

typedef struct RangeDecoder {
    const uint8_t *buf;
    uint32_t storage, offs, end_offs;
    uint32_t end_window;
    int nend_bits;
    int nbits_total;
    uint32_t rng, val, ext;
    int rem;
    bool error;
} RangeDecoder;

#define RC_SYM_BITS 8
#define RC_CODE_BITS 32
#define RC_CODE_TOP (1u << 31)
#define RC_CODE_BOT (RC_CODE_TOP >> RC_SYM_BITS)
#define RC_CODE_EXTRA 7 // (RC_CODE_BITS - 2) % RC_SYM_BITS + 1
#define RC_UINT_BITS 8
#define RC_WINDOW_SIZE 32

static inline int rc_ilog(uint32_t v) // bits needed for v, 0 for 0
{
    return v ? 32 - __builtin_clz(v) : 0;
}

static inline int rc_read_byte(RangeDecoder *d)
{
    return d->offs < d->storage ? d->buf[d->offs++] : 0;
}

static inline int rc_read_byte_from_end(RangeDecoder *d)
{
    return d->end_offs < d->storage ? d->buf[d->storage - ++d->end_offs] : 0;
}

static inline void rc_normalize(RangeDecoder *d)
{
    while (d->rng <= RC_CODE_BOT) {
        d->nbits_total += RC_SYM_BITS;
        d->rng <<= RC_SYM_BITS;
        int sym = d->rem;
        d->rem = rc_read_byte(d);
        sym = (sym << RC_SYM_BITS | d->rem) >> (RC_SYM_BITS - RC_CODE_EXTRA);
        d->val = ((d->val << RC_SYM_BITS) + (255 & ~(uint32_t)sym)) & (RC_CODE_TOP - 1);
    }
}

static inline void rc_init(RangeDecoder *d, const uint8_t *buf, uint32_t size)
{
    d->buf = buf;
    d->storage = size;
    d->end_offs = 0;
    d->end_window = 0;
    d->nend_bits = 0;
    d->nbits_total = RC_CODE_BITS + 1 - ((RC_CODE_BITS - RC_CODE_EXTRA) / RC_SYM_BITS) * RC_SYM_BITS;
    d->offs = 0;
    d->rng = 1u << RC_CODE_EXTRA;
    d->rem = rc_read_byte(d);
    d->val = d->rng - 1 - (uint32_t)(d->rem >> (RC_SYM_BITS - RC_CODE_EXTRA));
    d->error = false;
    rc_normalize(d);
}

// The frequency of the next symbol in [0, ft); follow with rc_update().
static inline unsigned rc_decode(RangeDecoder *d, unsigned ft)
{
    d->ext = d->rng / ft;
    unsigned s = d->val / d->ext;
    return ft - RT_MIN(s + 1, ft);
}

static inline unsigned rc_decode_bin(RangeDecoder *d, unsigned bits)
{
    d->ext = d->rng >> bits;
    unsigned s = d->val / d->ext;
    return (1u << bits) - RT_MIN(s + 1u, 1u << bits);
}

static inline void rc_update(RangeDecoder *d, unsigned fl, unsigned fh, unsigned ft)
{
    uint32_t s = d->ext * (ft - fh);
    d->val -= s;
    d->rng = fl > 0 ? d->ext * (fh - fl) : d->rng - s;
    rc_normalize(d);
}

// A bit that is 1 with probability 1 / 2^logp.
static inline int rc_bit_logp(RangeDecoder *d, unsigned logp)
{
    uint32_t r = d->rng, v = d->val, s = r >> logp;
    int ret = v < s;
    if (!ret)
        d->val = v - s;
    d->rng = ret ? s : r - s;
    rc_normalize(d);
    return ret;
}

// A symbol from an "inverse" cumulative table (decreasing, ending at 0),
// whose total is 1 << ftb.
static inline int rc_icdf(RangeDecoder *d, const uint8_t *icdf, unsigned ftb)
{
    uint32_t s = d->rng, v = d->val, r = s >> ftb, t;
    int ret = -1;
    do {
        t = s;
        s = r * icdf[++ret];
    } while (v < s);
    d->val = v - s;
    d->rng = t - s;
    rc_normalize(d);
    return ret;
}

// Raw bits from the end of the frame.
static inline uint32_t rc_bits(RangeDecoder *d, unsigned bits)
{
    uint32_t window = d->end_window;
    int available = d->nend_bits;
    if ((unsigned)available < bits) {
        do {
            window |= (uint32_t)rc_read_byte_from_end(d) << available;
            available += RC_SYM_BITS;
        } while (available <= RC_WINDOW_SIZE - RC_SYM_BITS);
    }
    uint32_t ret = window & (((uint32_t)1 << bits) - 1u);
    window >>= bits;
    available -= (int)bits;
    d->end_window = window;
    d->nend_bits = available;
    d->nbits_total += (int)bits;
    return ret;
}

// A uniformly distributed integer in [0, ft).
static inline uint32_t rc_uint(RangeDecoder *d, uint32_t ft)
{
    ft--;
    int ftb = rc_ilog(ft);
    if (ftb > RC_UINT_BITS) {
        ftb -= RC_UINT_BITS;
        unsigned f = (unsigned)(ft >> ftb) + 1;
        unsigned s = rc_decode(d, f);
        rc_update(d, s, s + 1, f);
        uint32_t t = (uint32_t)s << ftb | rc_bits(d, (unsigned)ftb);
        if (t <= ft)
            return t;
        d->error = true;
        return ft;
    }
    ft++;
    unsigned s = rc_decode(d, (unsigned)ft);
    rc_update(d, s, s + 1, (unsigned)ft);
    return s;
}

// Bits used so far, rounded up.
static inline int rc_tell(const RangeDecoder *d)
{
    return d->nbits_total - rc_ilog(d->rng);
}

// Bits used so far in 1/8 bit units (RFC 6716 4.1.6).
static inline uint32_t rc_tell_frac(const RangeDecoder *d)
{
    static const unsigned correction[8] = { 35733, 38967, 42495, 46340, 50535, 55109, 60097, 65535 };
    uint32_t nbits = (uint32_t)d->nbits_total << 3;
    int l = rc_ilog(d->rng);
    uint32_t r = d->rng >> (l - 16);
    unsigned b = (r >> 12) - 8;
    b += r > correction[b];
    l = (l << 3) + (int)b;
    return nbits - (uint32_t)l;
}
