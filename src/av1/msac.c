// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/msac.c (BSD 2-Clause, notice below).
/*
 * Copyright © 2018, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"

#include <limits.h>
#include <string.h>

#include "intops.h"

#include "msac.h"

#define EC_PROB_SHIFT 6
#define EC_MIN_PROB 4  // must be <= (1<<EC_PROB_SHIFT)/16

#define EC_WIN_SIZE (sizeof(ec_win) << 3)

static inline void ctx_refill(MsacContext *const s) {
    const uint8_t *buf_pos = s->buf_pos;
    const uint8_t *buf_end = s->buf_end;
    int c = EC_WIN_SIZE - s->cnt - 24;
    ec_win dif = s->dif;
    if (EC_WIN_SIZE == 64 && buf_end - buf_pos >= 8) {
        // GVG Player: the bytes due at once, as dav1d's x86 msac.asm does.
        // The next byte's top bits come along at the bottom; the next
        // refill ORs in the same bits there, so nothing changes.
        uint64_t x;
        memcpy(&x, buf_pos, 8);
        x = ~__builtin_bswap64(x);
        const int n = (c >> 3) + 1;
        s->dif = dif | (ec_win)(x >> (56 - c));
        s->cnt = EC_WIN_SIZE - (c - 8 * n) - 24;
        s->buf_pos = buf_pos + n;
        return;
    }
    do {
        if (buf_pos >= buf_end) {
            // set remaining bits to 1;
            dif |= ~(~(ec_win)0xff << c);
            break;
        }
        dif |= (ec_win)(*buf_pos++ ^ 0xff) << c;
        c -= 8;
    } while (c >= 0);
    s->dif = dif;
    s->cnt = EC_WIN_SIZE - c - 24;
    s->buf_pos = buf_pos;
}

void av1_msac_refill(MsacContext *const s) {
    ctx_refill(s);
}

int av1_msac_decode_subexp(MsacContext *const s, const int ref,
                             const int n, unsigned k)
{
    assert(n >> k == 8);

    unsigned a = 0;
    if (av1_msac_decode_bool_equi(s)) {
        if (av1_msac_decode_bool_equi(s))
            k += av1_msac_decode_bool_equi(s) + 1;
        a = 1 << k;
    }
    const unsigned v = av1_msac_decode_bools(s, k) + a;
    return ref * 2 <= n ? inv_recenter(ref, v) :
                          n - 1 - inv_recenter(n - 1 - ref, v);
}

#if !(HAVE_ASM && TRIM_DSP_FUNCTIONS && ( \
  ARCH_AARCH64 || \
  (ARCH_ARM && (defined(__ARM_NEON) || defined(__APPLE__) || defined(_WIN32))) \
))
/* Takes updated dif and range values, renormalizes them so that
 * 32768 <= rng < 65536 (reading more bytes from the stream into dif if
 * necessary), and stores them back in the decoder context.
 * dif: The new value of dif.
 * rng: The new value of the range. */
static inline void ctx_norm(MsacContext *const s, const ec_win dif,
                            const unsigned rng)
{
    const int d = 15 ^ (31 ^ clz(rng));
    const int cnt = s->cnt;
    assert(rng <= 65535U);
    s->dif = dif << d;
    s->rng = rng << d;
    s->cnt = cnt - d;
    // unsigned compare avoids redundant refills at eob
    if ((unsigned)cnt < (unsigned)d)
        ctx_refill(s);
}

unsigned av1_msac_decode_bool_equi_c(MsacContext *const s) {
    const unsigned r = s->rng;
    ec_win dif = s->dif;
    assert((dif >> (EC_WIN_SIZE - 16)) < r);
    // When the probability is 1/2, f = 16384 >> EC_PROB_SHIFT = 256 and we can
    // replace the multiply with a simple shift.
    unsigned v = ((r >> 8) << 7) + EC_MIN_PROB;
    const ec_win vw = (ec_win)v << (EC_WIN_SIZE - 16);
    const unsigned ret = dif >= vw;
    dif -= ret * vw;
    v += ret * (r - 2 * v);
    ctx_norm(s, dif, v);
    return !ret;
}

/* Decode a single binary value.
 * f: The probability that the bit is one
 * Return: The value decoded (0 or 1). */
unsigned av1_msac_decode_bool_c(MsacContext *const s, const unsigned f) {
    const unsigned r = s->rng;
    ec_win dif = s->dif;
    assert((dif >> (EC_WIN_SIZE - 16)) < r);
    unsigned v = ((r >> 8) * (f >> EC_PROB_SHIFT) >> (7 - EC_PROB_SHIFT)) + EC_MIN_PROB;
    const ec_win vw = (ec_win)v << (EC_WIN_SIZE - 16);
    const unsigned ret = dif >= vw;
    dif -= ret * vw;
    v += ret * (r - 2 * v);
    ctx_norm(s, dif, v);
    return !ret;
}

/* Decodes a symbol given an inverse cumulative distribution function (CDF)
 * table in Q15. */
unsigned av1_msac_decode_symbol_adapt_c(MsacContext *const s,
                                          uint16_t *const cdf,
                                          const size_t n_symbols)
{
    const unsigned c = s->dif >> (EC_WIN_SIZE - 16), r = s->rng >> 8;
    unsigned u, v = s->rng, val = -1;

    assert(n_symbols <= 15);
    assert(cdf[n_symbols] <= 32);

    do {
        val++;
        u = v;
        v = r * (cdf[val] >> EC_PROB_SHIFT);
        v >>= 7 - EC_PROB_SHIFT;
        v += EC_MIN_PROB * ((unsigned)n_symbols - val);
    } while (c < v);

    assert(u <= s->rng);

    ctx_norm(s, s->dif - ((ec_win)v << (EC_WIN_SIZE - 16)), u - v);

    if (s->allow_update_cdf) {
        const unsigned count = cdf[n_symbols];
        const unsigned rate = 4 + (count >> 4) + (n_symbols > 2);
        unsigned i;
        for (i = 0; i < val; i++)
            cdf[i] += (32768 - cdf[i]) >> rate;
        for (; i < n_symbols; i++)
            cdf[i] -= cdf[i] >> rate;
        cdf[n_symbols] = count + (count < 32);
    }

    return val;
}

unsigned av1_msac_decode_bool_adapt_c(MsacContext *const s,
                                        uint16_t *const cdf)
{
    const unsigned bit = av1_msac_decode_bool(s, *cdf);

    if (s->allow_update_cdf) {
        // update_cdf() specialized for boolean CDFs
        const unsigned count = cdf[1];
        const int rate = 4 + (count >> 4);
        if (bit)
            cdf[0] += (32768 - cdf[0]) >> rate;
        else
            cdf[0] -= cdf[0] >> rate;
        cdf[1] = count + (count < 32);
    }

    return bit;
}

unsigned av1_msac_decode_hi_tok_c(MsacContext *const s, uint16_t *const cdf) {
    unsigned tok_br = av1_msac_decode_symbol_adapt4(s, cdf, 3);
    unsigned tok = 3 + tok_br;
    if (tok_br == 3) {
        tok_br = av1_msac_decode_symbol_adapt4(s, cdf, 3);
        tok = 6 + tok_br;
        if (tok_br == 3) {
            tok_br = av1_msac_decode_symbol_adapt4(s, cdf, 3);
            tok = 9 + tok_br;
            if (tok_br == 3)
                tok = 12 + av1_msac_decode_symbol_adapt4(s, cdf, 3);
        }
    }
    return tok;
}
#endif

#if defined(__SSE2__)
/* GVG Player: symbol decoding in SSE2, as dav1d's x86 msac.asm. All the
 * candidate values v = (r * (cdf[i] >> 6) >> 1) + 4 * (n - i) at once
 * (pmulhuw of (cdf >> 6) << 7 and r << 8), the symbol from the first lane
 * where c >= v, and the adaptation of every lane in one go. Valid CDFs
 * never hold 32768, the one value where (cdf >> 6) << 7 doesn't fit. */
#include <emmintrin.h>

static const uint16_t min_prob[32] = {
    60, 56, 52, 48, 44, 40, 36, 32, 28, 24, 20, 16, 12, 8, 4, 0,
};

static inline __m128i symbol_values(const __m128i cdf, const __m128i r, const size_t n, const int lane0) {
    const __m128i v = _mm_mulhi_epu16(_mm_slli_epi16(_mm_srli_epi16(cdf, 6), 7), r);
    return _mm_add_epi16(v, _mm_loadu_si128((const __m128i *)&min_prob[15 - n + lane0]));
}

// The lanes with i >= val adapt toward 0, the others toward 32768
static inline __m128i symbol_adapt(const __m128i cdf, const __m128i ge, const __m128i rate) {
    const __m128i t = _mm_sub_epi16(_mm_avg_epu16(_mm_set1_epi16(-1), ge), cdf); // i >= val ? -1 - cdf : 32768 - cdf
    return _mm_add_epi16(_mm_sub_epi16(cdf, ge), _mm_sra_epi16(t, rate));
}

// The decoded symbol's interval [v, u), from the CDF before it adapts
static inline unsigned symbol_bounds(const MsacContext *const s, const uint16_t *const cdf, const size_t n,
                                     const unsigned val, unsigned *const v)
{
    const unsigned r = s->rng >> 8;
    *v = (r * (cdf[val] >> EC_PROB_SHIFT) >> (7 - EC_PROB_SHIFT)) + EC_MIN_PROB * ((unsigned)n - val);
    return val ? (r * (cdf[val - 1] >> EC_PROB_SHIFT) >> (7 - EC_PROB_SHIFT)) +
                 EC_MIN_PROB * ((unsigned)n - val + 1) : s->rng;
}

static inline __m128i symbol_rate(uint16_t *const cdf, const size_t n, unsigned *const count) {
    const unsigned old = cdf[n];
    *count = old + (old < 32);
    return _mm_cvtsi32_si128(4 + (old >> 4) + (n > 2));
}

// width: the CDF's lanes (its array size), 4, 8 or 16
static inline __attribute__((always_inline)) unsigned
symbol_adapt_sse2(MsacContext *const s, uint16_t *const cdf, const size_t n_symbols, const int width)
{
    const __m128i r = _mm_set1_epi16((short)(s->rng & 0xff00));
    const __m128i c = _mm_set1_epi16((short)(s->dif >> (EC_WIN_SIZE - 16)));
    const __m128i zero = _mm_setzero_si128();
    const __m128i x0 = width == 4 ? _mm_loadl_epi64((const __m128i *)cdf) : _mm_loadu_si128((const __m128i *)cdf);
    const __m128i ge0 = _mm_cmpeq_epi16(_mm_subs_epu16(symbol_values(x0, r, n_symbols, 0), c), zero);
    unsigned mask = (unsigned)_mm_movemask_epi8(ge0);
    __m128i x1 = zero, ge1 = zero;
    if (width == 16) {
        x1 = _mm_loadu_si128((const __m128i *)(cdf + 8));
        ge1 = _mm_cmpeq_epi16(_mm_subs_epu16(symbol_values(x1, r, n_symbols, 8), c), zero);
        mask |= (unsigned)_mm_movemask_epi8(ge1) << 16;
    }
    const unsigned val = __builtin_ctz(mask) >> 1;
    unsigned v;
    const unsigned u = symbol_bounds(s, cdf, n_symbols, val, &v);
    if (s->allow_update_cdf) {
        unsigned count;
        const __m128i rate = symbol_rate(cdf, n_symbols, &count);
        const __m128i y0 = symbol_adapt(x0, ge0, rate);
        if (width == 4)
            _mm_storel_epi64((__m128i *)cdf, y0);
        else
            _mm_storeu_si128((__m128i *)cdf, y0);
        if (width == 16)
            _mm_storeu_si128((__m128i *)(cdf + 8), symbol_adapt(x1, ge1, rate));
        cdf[n_symbols] = count;
    }
    ctx_norm(s, s->dif - ((ec_win)v << (EC_WIN_SIZE - 16)), u - v);
    return val;
}

unsigned av1_msac_decode_symbol_adapt4_sse2(MsacContext *const s, uint16_t *const cdf, const size_t n_symbols) {
    return symbol_adapt_sse2(s, cdf, n_symbols, 4);
}

unsigned av1_msac_decode_symbol_adapt8_sse2(MsacContext *const s, uint16_t *const cdf, const size_t n_symbols) {
    return symbol_adapt_sse2(s, cdf, n_symbols, 8);
}

unsigned av1_msac_decode_symbol_adapt16_sse2(MsacContext *const s, uint16_t *const cdf, const size_t n_symbols) {
    return symbol_adapt_sse2(s, cdf, n_symbols, 16);
}

#endif

void av1_msac_init(MsacContext *const s, const uint8_t *const data,
                     const size_t sz, const int disable_cdf_update_flag)
{
    s->buf_pos = data;
    s->buf_end = data + sz;
    s->dif = 0;
    s->rng = 0x8000;
    s->cnt = -15;
    s->allow_update_cdf = !disable_cdf_update_flag;
    ctx_refill(s);

#if ARCH_X86_64 && HAVE_ASM
    s->symbol_adapt16 = av1_msac_decode_symbol_adapt_c;

    msac_init_x86(s);
#endif
}
