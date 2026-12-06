// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/msac.h (BSD 2-Clause, notice below).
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

#ifndef AV1_SRC_MSAC_H
#define AV1_SRC_MSAC_H

#include <stdint.h>


#include "intops.h"

typedef size_t ec_win;

typedef struct MsacContext {
    const uint8_t *buf_pos;
    const uint8_t *buf_end;
    ec_win dif;
    unsigned rng;
    int cnt;
    int allow_update_cdf;

#if ARCH_X86_64 && HAVE_ASM
    unsigned (*symbol_adapt16)(struct MsacContext *s, uint16_t *cdf, size_t n_symbols);
#endif
} MsacContext;

#if HAVE_ASM
#if ARCH_AARCH64 || ARCH_ARM
#include "arm/msac.h"
#elif ARCH_LOONGARCH64
#include "loongarch/msac.h"
#elif ARCH_X86
#include "x86/msac.h"
#endif
#endif

void av1_msac_init(MsacContext *s, const uint8_t *data, size_t sz,
                     int disable_cdf_update_flag);
unsigned av1_msac_decode_symbol_adapt_c(MsacContext *s, uint16_t *cdf,
                                          size_t n_symbols);
unsigned av1_msac_decode_bool_adapt_c(MsacContext *s, uint16_t *cdf);
unsigned av1_msac_decode_bool_equi_c(MsacContext *s);
unsigned av1_msac_decode_bool_c(MsacContext *s, unsigned f);
unsigned av1_msac_decode_hi_tok_c(MsacContext *s, uint16_t *cdf);
int av1_msac_decode_subexp(MsacContext *s, int ref, int n, unsigned k);

#if defined(__SSE2__) // GVG Player: msac.c's SSE2 symbol decoding
unsigned av1_msac_decode_symbol_adapt4_sse2(MsacContext *s, uint16_t *cdf, size_t n_symbols);
unsigned av1_msac_decode_symbol_adapt8_sse2(MsacContext *s, uint16_t *cdf, size_t n_symbols);
unsigned av1_msac_decode_symbol_adapt16_sse2(MsacContext *s, uint16_t *cdf, size_t n_symbols);
#define av1_msac_decode_symbol_adapt8  av1_msac_decode_symbol_adapt8_sse2
#define av1_msac_decode_symbol_adapt16 av1_msac_decode_symbol_adapt16_sse2
#endif

/* GVG Player: the hottest decoding steps inline, as msac.c's C, so that each
 * call site gets its constant n_symbols and no call. Symbols of up to four
 * values are found without a loop: the candidate values v_i only fall, so
 * the symbol is the number of them above c. */
#define MSAC_WIN (sizeof(ec_win) << 3)
void av1_msac_refill(MsacContext *s);

static inline void msac_norm(MsacContext *const s, const ec_win dif, const unsigned rng) {
    const int d = 15 ^ (31 ^ clz(rng));
    const int cnt = s->cnt;
    s->dif = dif << d;
    s->rng = rng << d;
    s->cnt = cnt - d;
    if ((unsigned)cnt < (unsigned)d)
        av1_msac_refill(s);
}

static inline unsigned msac_decode_bool_equi(MsacContext *const s) {
    const unsigned r = s->rng;
    ec_win dif = s->dif;
    unsigned v = ((r >> 8) << 7) + 4;
    const ec_win vw = (ec_win)v << (MSAC_WIN - 16);
    const unsigned ret = dif >= vw;
    dif -= ret * vw;
    v += ret * (r - 2 * v);
    msac_norm(s, dif, v);
    return !ret;
}

static inline unsigned msac_decode_bool(MsacContext *const s, const unsigned f) {
    const unsigned r = s->rng;
    ec_win dif = s->dif;
    unsigned v = ((r >> 8) * (f >> 6) >> 1) + 4;
    const ec_win vw = (ec_win)v << (MSAC_WIN - 16);
    const unsigned ret = dif >= vw;
    dif -= ret * vw;
    v += ret * (r - 2 * v);
    msac_norm(s, dif, v);
    return !ret;
}

static inline unsigned msac_decode_bool_adapt(MsacContext *const s, uint16_t *const cdf) {
    const unsigned bit = msac_decode_bool(s, *cdf);
    if (s->allow_update_cdf) {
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

static inline unsigned msac_decode_symbol_adapt4(MsacContext *const s, uint16_t *const cdf, const size_t n) {
    const unsigned c = s->dif >> (MSAC_WIN - 16), r = s->rng >> 8;
    const unsigned v0 = (r * (cdf[0] >> 6) >> 1) + 4 * (unsigned)n;
    const unsigned v1 = n > 1 ? (r * (cdf[1] >> 6) >> 1) + 4 * ((unsigned)n - 1) : 0;
    const unsigned v2 = n > 2 ? (r * (cdf[2] >> 6) >> 1) + 4 * ((unsigned)n - 2) : 0;
    const unsigned val = (c < v0) + (c < v1) + (c < v2);
    const unsigned u = val == 0 ? s->rng : val == 1 ? v0 : val == 2 ? v1 : v2; // v_{val - 1}
    const unsigned v = val == 0 ? v0 : val == 1 ? v1 : val == 2 ? v2 : 0; // v_n is 0
    if (s->allow_update_cdf) {
        const unsigned count = cdf[n];
        const int rate = 4 + (count >> 4) + (n > 2);
        for (unsigned i = 0; i < n; i++)
            cdf[i] = i < val ? cdf[i] + ((32768 - cdf[i]) >> rate) : cdf[i] - (cdf[i] >> rate);
        cdf[n] = count + (count < 32);
    }
    msac_norm(s, s->dif - ((ec_win)v << (MSAC_WIN - 16)), u - v);
    return val;
}

static inline unsigned msac_decode_hi_tok(MsacContext *const s, uint16_t *const cdf) {
    unsigned tok_br = msac_decode_symbol_adapt4(s, cdf, 3);
    unsigned tok = 3 + tok_br;
    if (tok_br == 3) {
        tok_br = msac_decode_symbol_adapt4(s, cdf, 3);
        tok = 6 + tok_br;
        if (tok_br == 3) {
            tok_br = msac_decode_symbol_adapt4(s, cdf, 3);
            tok = 9 + tok_br;
            if (tok_br == 3)
                tok = 12 + msac_decode_symbol_adapt4(s, cdf, 3);
        }
    }
    return tok;
}

#define av1_msac_decode_symbol_adapt4  msac_decode_symbol_adapt4
#define av1_msac_decode_bool_adapt     msac_decode_bool_adapt
#define av1_msac_decode_bool_equi      msac_decode_bool_equi
#define av1_msac_decode_bool           msac_decode_bool
#define av1_msac_decode_hi_tok         msac_decode_hi_tok

/* Supported n_symbols ranges: adapt4: 1-3, adapt8: 1-7, adapt16: 3-15 */
#ifndef av1_msac_decode_symbol_adapt4
#define av1_msac_decode_symbol_adapt4  av1_msac_decode_symbol_adapt_c
#endif
#ifndef av1_msac_decode_symbol_adapt8
#define av1_msac_decode_symbol_adapt8  av1_msac_decode_symbol_adapt_c
#endif
#ifndef av1_msac_decode_symbol_adapt16
#define av1_msac_decode_symbol_adapt16 av1_msac_decode_symbol_adapt_c
#endif
#ifndef av1_msac_decode_bool_adapt
#define av1_msac_decode_bool_adapt     av1_msac_decode_bool_adapt_c
#endif
#ifndef av1_msac_decode_bool_equi
#define av1_msac_decode_bool_equi      av1_msac_decode_bool_equi_c
#endif
#ifndef av1_msac_decode_bool
#define av1_msac_decode_bool           av1_msac_decode_bool_c
#endif
#ifndef av1_msac_decode_hi_tok
#define av1_msac_decode_hi_tok         av1_msac_decode_hi_tok_c
#endif

static inline unsigned av1_msac_decode_bools(MsacContext *const s, unsigned n) {
    unsigned v = 0;
    while (n--)
        v = (v << 1) | av1_msac_decode_bool_equi(s);
    return v;
}

static inline int av1_msac_decode_uniform(MsacContext *const s, const unsigned n) {
    assert(n > 0);
    const int l = ulog2(n) + 1;
    assert(l > 1);
    const unsigned m = (1 << l) - n;
    const unsigned v = av1_msac_decode_bools(s, l - 1);
    return v < m ? v : (v << 1) - m + av1_msac_decode_bool_equi(s);
}

#endif /* AV1_SRC_MSAC_H */
