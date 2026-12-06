// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// silk_fix.h - the fixed-point arithmetic of the SILK decoder (RFC 6716
// 4.2). The reference decoder defines SILK's output bit for bit, so these
// follow its operations exactly: 32x16 and 32x32 products keeping the top
// bits, rounding shifts, saturation.
#pragma once
#include "rt.h"

static inline int32_t smulwb(int32_t a, int32_t b) // (a * (int16)b) >> 16
{
    return (int32_t)((a * (int64_t)(int16_t)b) >> 16);
}

static inline int32_t smlawb(int32_t acc, int32_t a, int32_t b)
{
    return (int32_t)(acc + ((a * (int64_t)(int16_t)b) >> 16));
}

static inline int32_t smulwt(int32_t a, int32_t b) // (a * (b >> 16)) >> 16
{
    return (int32_t)((a * (int64_t)(b >> 16)) >> 16);
}

static inline int32_t smlawt(int32_t acc, int32_t a, int32_t b)
{
    return (int32_t)(acc + ((a * ((int64_t)b >> 16)) >> 16));
}

static inline int32_t smulbb(int32_t a, int32_t b)
{
    return (int32_t)(int16_t)a * (int32_t)(int16_t)b;
}

static inline int32_t smlabb(int32_t acc, int32_t a, int32_t b)
{
    return acc + (int32_t)(int16_t)a * (int32_t)(int16_t)b;
}

static inline int32_t smulww(int32_t a, int32_t b) // (a * b) >> 16
{
    return (int32_t)(((int64_t)a * b) >> 16);
}

static inline int32_t smlaww(int32_t acc, int32_t a, int32_t b)
{
    return (int32_t)(acc + (((int64_t)a * b) >> 16));
}

static inline int32_t smmul(int32_t a, int32_t b) // (a * b) >> 32
{
    return (int32_t)(((int64_t)a * b) >> 32);
}

static inline int32_t add32_ovflw(int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)a + (uint32_t)b);
}

static inline int32_t sub32_ovflw(int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)a - (uint32_t)b);
}

static inline int32_t mla_ovflw(int32_t acc, int32_t a, int32_t b)
{
    return (int32_t)((uint32_t)acc + (uint32_t)a * (uint32_t)b);
}

static inline int32_t lshift32(int32_t a, int shift)
{
    return (int32_t)((uint32_t)a << shift);
}

static inline int32_t rshift_round(int32_t a, int shift)
{
    return shift == 1 ? (a >> 1) + (a & 1) : ((a >> (shift - 1)) + 1) >> 1;
}

static inline int64_t rshift_round64(int64_t a, int shift)
{
    return shift == 1 ? (a >> 1) + (a & 1) : ((a >> (shift - 1)) + 1) >> 1;
}

static inline int32_t limit32(int32_t a, int32_t lo, int32_t hi) // either order, as silk_LIMIT
{
    if (lo > hi)
        return a > lo ? lo : a < hi ? hi : a;
    return a > hi ? hi : a < lo ? lo : a;
}

static inline int32_t sat16(int32_t a)
{
    return a > 32767 ? 32767 : a < -32768 ? -32768 : a;
}

static inline int32_t add_sat32(int32_t a, int32_t b)
{
    int64_t s = (int64_t)a + b;
    return s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s;
}

static inline int32_t sub_sat32(int32_t a, int32_t b)
{
    int64_t s = (int64_t)a - b;
    return s > INT32_MAX ? INT32_MAX : s < INT32_MIN ? INT32_MIN : (int32_t)s;
}

static inline int32_t lshift_sat32(int32_t a, int shift)
{
    return lshift32(limit32(a, INT32_MIN >> shift, INT32_MAX >> shift), shift);
}

static inline int32_t silk_abs(int32_t a)
{
    return a > 0 ? a : -a;
}

static inline int32_t clz32(int32_t a)
{
    return a ? __builtin_clz((uint32_t)a) : 32;
}

static inline int32_t clz16(int16_t a)
{
    return 32 - (32 - __builtin_clz((uint32_t)((int32_t)a << 16) | 0x8000u));
}

static inline int32_t ror32(int32_t a, int rot)
{
    uint32_t x = (uint32_t)a;
    if (rot == 0)
        return a;
    if (rot < 0)
        return (int32_t)((x << -rot) | (x >> (32 + rot)));
    return (int32_t)((x << (32 - rot)) | (x >> rot));
}

#define SILK_RAND(seed) mla_ovflw(907633515, (seed), 196314165)

static inline void clz_frac(int32_t in, int32_t *lz, int32_t *frac_q7)
{
    int32_t z = clz32(in);
    *lz = z;
    *frac_q7 = ror32(in, 24 - z) & 0x7f;
}

static inline int32_t sqrt_approx(int32_t x)
{
    if (x <= 0)
        return 0;
    int32_t lz, frac;
    clz_frac(x, &lz, &frac);
    int32_t y = lz & 1 ? 32768 : 46214; // 46214 = sqrt(2) * 32768
    y >>= lz >> 1;
    return smlawb(y, y, smulbb(213, frac));
}

// a / b in Q(qres), to about 16 bits of precision.
static inline int32_t div32_varq(int32_t a, int32_t b, int qres)
{
    int a_headrm = clz32(silk_abs(a)) - 1, b_headrm = clz32(silk_abs(b)) - 1;
    int32_t a_nrm = lshift32(a, a_headrm), b_nrm = lshift32(b, b_headrm);
    int32_t b_inv = (INT32_MAX >> 2) / (b_nrm >> 16);
    int32_t result = smulwb(a_nrm, b_inv);
    a_nrm = sub32_ovflw(a_nrm, lshift32(smmul(b_nrm, result), 3));
    result = smlawb(result, a_nrm, b_inv);
    int lshift = 29 + a_headrm - b_headrm - qres;
    if (lshift < 0)
        return lshift_sat32(result, -lshift);
    return lshift < 32 ? result >> lshift : 0;
}

// 1 / b in Q(qres).
static inline int32_t inverse32_varq(int32_t b, int qres)
{
    int b_headrm = clz32(silk_abs(b)) - 1;
    int32_t b_nrm = lshift32(b, b_headrm);
    int32_t b_inv = (INT32_MAX >> 2) / (b_nrm >> 16);
    int32_t result = lshift32(b_inv, 16);
    int32_t err_q32 = lshift32((1 << 29) - smulwb(b_nrm, b_inv), 3);
    result = smlaww(result, err_q32, b_inv);
    int lshift = 61 - b_headrm - qres;
    if (lshift <= 0)
        return lshift_sat32(result, -lshift);
    return lshift < 32 ? result >> lshift : 0;
}

// 2^(in / 128), approximately.
static inline int32_t log2lin(int32_t in_log_q7)
{
    if (in_log_q7 < 0)
        return 0;
    if (in_log_q7 >= 3967)
        return INT32_MAX;
    int32_t out = 1 << (in_log_q7 >> 7), frac = in_log_q7 & 0x7f;
    int32_t corr = smlawb(frac, smulbb(frac, 128 - frac), -174);
    if (in_log_q7 < 2048)
        return out + ((out * corr) >> 7);
    return out + (out >> 7) * corr;
}
