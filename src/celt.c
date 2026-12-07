// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// celt.c - the CELT decoder. See celt.h. Section numbers refer to RFC 6716;
// each routine names the reference decoder's function it follows.
#include "celt.h"
#include "celt_tables.h"

#define NB_EBANDS CELT_BANDS
#define OVERLAP CELT_OVERLAP
#define MAX_LM 3
#define BITRES 3
#define MAX_FINE_BITS 8
#define FINE_OFFSET 21
#define QTHETA_OFFSET 4
#define QTHETA_OFFSET_TWOPHASE 16
#define LOG_MAX_PSEUDO 6
#define COMBFILTER_MINPERIOD 15
#define SPREAD_NONE 0
#define SPREAD_NORMAL 2
#define SPREAD_AGGRESSIVE 3
#define PREEMPH 0.85000610f
#define VERY_SMALL 1e-30f
#define EPSILON 1e-15f
#define PI_F 3.141592653f // the reference's float pi, which its tables were made with

typedef struct Cpx {
    float r, i;
} Cpx;

typedef struct FftState {
    int nfft, shift;
    int16_t factors[16]; // radix, then the remaining length, for each stage
    int16_t bitrev[480];
} FftState;

static const uint8_t trim_icdf[11] = { 126, 124, 119, 109, 87, 41, 19, 9, 4, 2, 0 };
static const uint8_t spread_icdf[4] = { 25, 23, 2, 0 };
static const uint8_t tapset_icdf[3] = { 2, 1, 0 };
static const uint8_t small_energy_icdf[3] = { 2, 1, 0 };
static const uint8_t log2_frac_table[24] = { 0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28, 29,
                                             30, 31, 32, 32, 33, 34, 34, 35, 36, 36, 37, 37 };
static const signed char tf_select_table[4][8] = {
    { 0, -1, 0, -1, 0, -1, 0, -1 }, // 2.5 ms
    { 0, -1, 0, -2, 1, 0, 1, -1 },  // 5 ms
    { 0, -2, 0, -3, 2, 0, 1, -1 },  // 10 ms
    { 0, -2, 0, -3, 3, 0, 1, -1 },  // 20 ms
};
// Mean band energies, Q4 in the reference, as floats.
static const float e_means[25] = {
    6.437500f, 6.250000f, 5.750000f, 5.312500f, 5.062500f, 4.812500f, 4.500000f, 4.375000f, 4.875000f,
    4.687500f, 4.562500f, 4.437500f, 4.875000f, 4.625000f, 4.312500f, 4.500000f, 4.375000f, 4.625000f,
    4.750000f, 4.437500f, 3.750000f, 3.750000f, 3.750000f, 3.750000f, 3.750000f,
};
static const float pred_coef[4] = { 29440 / 32768.f, 26112 / 32768.f, 21248 / 32768.f, 16384 / 32768.f };
static const float beta_coef[4] = { 30147 / 32768.f, 22282 / 32768.f, 12124 / 32768.f, 6554 / 32768.f };
static const float beta_intra = 4915 / 32768.f;

// Tables computed at start-up the way the reference computed its own.
static float window[OVERLAP];
static Cpx twiddles[480];
static float mdct_trig[1800];
static FftState fft_state[4];

static void compute_bitrev(int fout, int16_t *f, int fstride, const int16_t *factors) // compute_bitrev_table
{
    int p = factors[0], m = factors[1];
    if (m == 1) {
        for (int j = 0; j < p; j++) {
            *f = (int16_t)(fout + j);
            f += fstride;
        }
    } else {
        for (int j = 0; j < p; j++) {
            compute_bitrev(fout, f, fstride * p, factors + 2);
            f += fstride;
            fout += m;
        }
    }
}

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (int i = 0; i < OVERLAP; i++) {
        double s = rt_sin(.5 * RT_PI * (i + .5) / OVERLAP);
        window[i] = (float)rt_sin(.5 * RT_PI * s * s);
    }
    for (int i = 0; i < 480; i++) {
        double phase = (-2 * RT_PI / 480) * i;
        twiddles[i].r = (float)rt_cos(phase);
        twiddles[i].i = (float)rt_sin(phase);
    }
    float *trig = mdct_trig;
    for (int shift = 0, n = 1920; shift <= MAX_LM; shift++, n >>= 1) {
        for (int i = 0; i < n / 2; i++)
            trig[i] = (float)rt_cos(2 * (double)PI_F * (i + .125) / n);
        trig += n / 2;
    }
    static const int16_t factors[4][10] = {
        { 5, 96, 3, 32, 4, 8, 2, 4, 4, 1 },
        { 5, 48, 3, 16, 4, 4, 4, 1 },
        { 5, 24, 3, 8, 2, 4, 4, 1 },
        { 5, 12, 3, 4, 4, 1 },
    };
    for (int k = 0; k < 4; k++) {
        FftState *s = &fft_state[k];
        s->nfft = 480 >> k;
        s->shift = k;
        memcpy(s->factors, factors[k], sizeof(factors[k]));
        compute_bitrev(0, s->bitrev, 1, s->factors);
    }
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

const float *celt_window(void)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    return window;
}

static inline int imin(int a, int b)
{
    return a < b ? a : b;
}

static inline int imax(int a, int b)
{
    return a > b ? a : b;
}

static inline float celt_exp2(float x)
{
    return (float)rt_exp2(x);
}

static uint32_t lcg_rand(uint32_t seed) // celt_lcg_rand
{
    return 1664525 * seed + 1013904223;
}

static unsigned isqrt32(uint32_t v)
{
    unsigned g = 0;
    int bshift = (rc_ilog(v) - 1) >> 1;
    unsigned b = 1u << bshift;
    do {
        uint32_t t = (((uint32_t)g << 1) + b) << bshift;
        if (t <= v) {
            g += b;
            v -= t;
        }
        b >>= 1;
        bshift--;
    } while (bshift >= 0);
    return g;
}

// ---------------------------------------------------------------------------
// FFT (kiss_fft.c), for the inverse MDCT

static void bfly2(Cpx *f, int n) // m is always 4 here
{
    const float tw = 0.7071067812f;
    for (int i = 0; i < n; i++, f += 8) {
        Cpx *f2 = f + 4, t = f2[0];
        f2[0].r = f[0].r - t.r;
        f2[0].i = f[0].i - t.i;
        f[0].r += t.r;
        f[0].i += t.i;
        t.r = (f2[1].r + f2[1].i) * tw;
        t.i = (f2[1].i - f2[1].r) * tw;
        f2[1].r = f[1].r - t.r;
        f2[1].i = f[1].i - t.i;
        f[1].r += t.r;
        f[1].i += t.i;
        t.r = f2[2].i;
        t.i = -f2[2].r;
        f2[2].r = f[2].r - t.r;
        f2[2].i = f[2].i - t.i;
        f[2].r += t.r;
        f[2].i += t.i;
        t.r = (f2[3].i - f2[3].r) * tw;
        t.i = -(f2[3].i + f2[3].r) * tw;
        f2[3].r = f[3].r - t.r;
        f2[3].i = f[3].i - t.i;
        f[3].r += t.r;
        f[3].i += t.i;
    }
}

static inline Cpx cmul(Cpx a, Cpx b)
{
    Cpx m = { a.r * b.r - a.i * b.i, a.r * b.i + a.i * b.r };
    return m;
}

static void bfly4(Cpx *fout, int fstride, int m, int n, int mm)
{
    if (m == 1) { // all twiddles are 1
        for (int i = 0; i < n; i++, fout += 4) {
            Cpx s0, s1;
            s0.r = fout[0].r - fout[2].r;
            s0.i = fout[0].i - fout[2].i;
            fout[0].r += fout[2].r;
            fout[0].i += fout[2].i;
            s1.r = fout[1].r + fout[3].r;
            s1.i = fout[1].i + fout[3].i;
            fout[2].r = fout[0].r - s1.r;
            fout[2].i = fout[0].i - s1.i;
            fout[0].r += s1.r;
            fout[0].i += s1.i;
            s1.r = fout[1].r - fout[3].r;
            s1.i = fout[1].i - fout[3].i;
            fout[1].r = s0.r + s1.i;
            fout[1].i = s0.i - s1.r;
            fout[3].r = s0.r - s1.i;
            fout[3].i = s0.i + s1.r;
        }
        return;
    }
    Cpx *beg = fout;
    for (int i = 0; i < n; i++) {
        fout = beg + i * mm;
        const Cpx *tw1 = twiddles, *tw2 = twiddles, *tw3 = twiddles;
        for (int j = 0; j < m; j++, fout++) {
            Cpx s0 = cmul(fout[m], *tw1), s1 = cmul(fout[2 * m], *tw2), s2 = cmul(fout[3 * m], *tw3), s3, s4, s5;
            s5.r = fout[0].r - s1.r;
            s5.i = fout[0].i - s1.i;
            fout[0].r += s1.r;
            fout[0].i += s1.i;
            s3.r = s0.r + s2.r;
            s3.i = s0.i + s2.i;
            s4.r = s0.r - s2.r;
            s4.i = s0.i - s2.i;
            fout[2 * m].r = fout[0].r - s3.r;
            fout[2 * m].i = fout[0].i - s3.i;
            tw1 += fstride;
            tw2 += fstride * 2;
            tw3 += fstride * 3;
            fout[0].r += s3.r;
            fout[0].i += s3.i;
            fout[m].r = s5.r + s4.i;
            fout[m].i = s5.i - s4.r;
            fout[3 * m].r = s5.r - s4.i;
            fout[3 * m].i = s5.i + s4.r;
        }
    }
}

static void bfly3(Cpx *fout, int fstride, int m, int n, int mm)
{
    Cpx epi3 = twiddles[fstride * m], *beg = fout;
    for (int i = 0; i < n; i++) {
        fout = beg + i * mm;
        const Cpx *tw1 = twiddles, *tw2 = twiddles;
        for (int k = m; k; k--, fout++) {
            Cpx s1 = cmul(fout[m], *tw1), s2 = cmul(fout[2 * m], *tw2), s3, s0;
            s3.r = s1.r + s2.r;
            s3.i = s1.i + s2.i;
            s0.r = s1.r - s2.r;
            s0.i = s1.i - s2.i;
            tw1 += fstride;
            tw2 += fstride * 2;
            fout[m].r = fout[0].r - s3.r * .5f;
            fout[m].i = fout[0].i - s3.i * .5f;
            s0.r *= epi3.i;
            s0.i *= epi3.i;
            fout[0].r += s3.r;
            fout[0].i += s3.i;
            fout[2 * m].r = fout[m].r + s0.i;
            fout[2 * m].i = fout[m].i - s0.r;
            fout[m].r = fout[m].r - s0.i;
            fout[m].i = fout[m].i + s0.r;
        }
    }
}

static void bfly5(Cpx *fout, int fstride, int m, int n, int mm)
{
    Cpx ya = twiddles[fstride * m], yb = twiddles[fstride * 2 * m], *beg = fout;
    for (int i = 0; i < n; i++) {
        fout = beg + i * mm;
        Cpx *f0 = fout, *f1 = f0 + m, *f2 = f0 + 2 * m, *f3 = f0 + 3 * m, *f4 = f0 + 4 * m;
        for (int u = 0; u < m; u++, f0++, f1++, f2++, f3++, f4++) {
            Cpx s0 = *f0, s1 = cmul(*f1, twiddles[u * fstride]), s2 = cmul(*f2, twiddles[2 * u * fstride]);
            Cpx s3 = cmul(*f3, twiddles[3 * u * fstride]), s4 = cmul(*f4, twiddles[4 * u * fstride]);
            Cpx s7 = { s1.r + s4.r, s1.i + s4.i }, s10 = { s1.r - s4.r, s1.i - s4.i };
            Cpx s8 = { s2.r + s3.r, s2.i + s3.i }, s9 = { s2.r - s3.r, s2.i - s3.i };
            f0->r = f0->r + (s7.r + s8.r);
            f0->i = f0->i + (s7.i + s8.i);
            Cpx s5 = { s0.r + (s7.r * ya.r + s8.r * yb.r), s0.i + (s7.i * ya.r + s8.i * yb.r) };
            Cpx s6 = { s10.i * ya.i + s9.i * yb.i, -(s10.r * ya.i + s9.r * yb.i) };
            f1->r = s5.r - s6.r;
            f1->i = s5.i - s6.i;
            f4->r = s5.r + s6.r;
            f4->i = s5.i + s6.i;
            Cpx s11 = { s0.r + (s7.r * yb.r + s8.r * ya.r), s0.i + (s7.i * yb.r + s8.i * ya.r) };
            Cpx s12 = { s9.i * ya.i - s10.i * yb.i, s10.r * yb.i - s9.r * ya.i };
            f2->r = s11.r + s12.r;
            f2->i = s11.i + s12.i;
            f3->r = s11.r - s12.r;
            f3->i = s11.i - s12.i;
        }
    }
}

static void fft_impl(const FftState *st, Cpx *fout) // opus_fft_impl
{
    int fstride[8], L = 0, m;
    fstride[0] = 1;
    do {
        int p = st->factors[2 * L];
        m = st->factors[2 * L + 1];
        fstride[L + 1] = fstride[L] * p;
        L++;
    } while (m != 1);
    m = st->factors[2 * L - 1];
    for (int i = L - 1; i >= 0; i--) {
        int m2 = i ? st->factors[2 * i - 1] : 1;
        switch (st->factors[2 * i]) {
        case 2:
            bfly2(fout, fstride[i]);
            break;
        case 4:
            bfly4(fout, fstride[i] << st->shift, m, fstride[i], m2);
            break;
        case 3:
            bfly3(fout, fstride[i] << st->shift, m, fstride[i], m2);
            break;
        case 5:
            bfly5(fout, fstride[i] << st->shift, m, fstride[i], m2);
            break;
        }
        m = m2;
    }
}

// Inverse MDCT of one (short or long) block, windowed and mirrored into
// the overlap with the previous one (clt_mdct_backward).
static void mdct_backward(const float *in, float *out, int shift, int stride)
{
    int n = 1920;
    const float *trig = mdct_trig;
    for (int i = 0; i < shift; i++) {
        n >>= 1;
        trig += n;
    }
    int n2 = n >> 1, n4 = n >> 2;
    const float *xp1 = in, *xp2 = in + stride * (n2 - 1);
    float *yp = out + (OVERLAP >> 1);
    const int16_t *bitrev = fft_state[shift].bitrev;
    for (int i = 0; i < n4; i++) { // pre-rotate, stored in bit-reversed order
        int rev = bitrev[i];
        float yr = *xp2 * trig[i] + *xp1 * trig[n4 + i];
        float yi = *xp1 * trig[i] - *xp2 * trig[n4 + i];
        yp[2 * rev + 1] = yr; // real and imaginary swapped: an FFT stands in for an IFFT
        yp[2 * rev] = yi;
        xp1 += 2 * stride;
        xp2 -= 2 * stride;
    }
    fft_impl(&fft_state[shift], (Cpx *)(out + (OVERLAP >> 1)));

    // Post-rotate and de-shuffle from both ends at once
    float *yp0 = out + (OVERLAP >> 1), *yp1 = out + (OVERLAP >> 1) + n2 - 2;
    for (int i = 0; i < (n4 + 1) >> 1; i++) {
        float re = yp0[1], im = yp0[0], t0 = trig[i], t1 = trig[n4 + i];
        float yr = re * t0 + im * t1, yi = re * t1 - im * t0;
        re = yp1[1];
        im = yp1[0];
        yp0[0] = yr;
        yp1[1] = yi;
        t0 = trig[n4 - i - 1];
        t1 = trig[n2 - i - 1];
        yr = re * t0 + im * t1;
        yi = re * t1 - im * t0;
        yp1[0] = yr;
        yp0[1] = yi;
        yp0 += 2;
        yp1 -= 2;
    }

    // Mirror on both sides for time-domain aliasing cancellation
    float *xm = out + OVERLAP - 1, *ym = out;
    const float *wp1 = window, *wp2 = window + OVERLAP - 1;
    for (int i = 0; i < OVERLAP / 2; i++, wp1++, wp2--) {
        float x1 = *xm, x2 = *ym;
        *ym++ = *wp2 * x2 - *wp1 * x1;
        *xm-- = *wp1 * x2 + *wp2 * x1;
    }
}

// ---------------------------------------------------------------------------
// Energy (4.3.2)

static int laplace_decode(RangeDecoder *rc, unsigned fs, int decay) // ec_laplace_decode
{
    int val = 0;
    unsigned fl = 0, fm = rc_decode_bin(rc, 15);
    if (fm >= fs) {
        val++;
        fl = fs;
        fs = ((32768 - 2 * 16 - fs) * (uint32_t)(16384 - decay) >> 15) + 1;
        while (fs > 1 && fm >= fl + 2 * fs) {
            fs *= 2;
            fl += fs;
            fs = ((fs - 2) * (uint32_t)decay >> 15) + 1;
            val++;
        }
        if (fs <= 1) {
            int di = (int)((fm - fl) >> 1);
            val += di;
            fl += 2 * (unsigned)di;
        }
        if (fm < fl + fs)
            val = -val;
        else
            fl += fs;
    }
    rc_update(rc, fl, RT_MIN(fl + fs, 32768u), 32768);
    return val;
}

static void unquant_coarse_energy(float *old, int start, int end, bool intra, RangeDecoder *rc, int c_count, int lm)
{
    const uint8_t *prob = e_prob_model[lm][intra];
    float prev[2] = { 0, 0 }, coef = intra ? 0 : pred_coef[lm], beta = intra ? beta_intra : beta_coef[lm];
    int32_t budget = (int32_t)rc->storage * 8;
    for (int i = start; i < end; i++) {
        for (int c = 0; c < c_count; c++) {
            int qi;
            int32_t tell = rc_tell(rc);
            if (budget - tell >= 15) {
                int pi = 2 * imin(i, 20);
                qi = laplace_decode(rc, (unsigned)prob[pi] << 7, prob[pi + 1] << 6);
            } else if (budget - tell >= 2) {
                qi = rc_icdf(rc, small_energy_icdf, 2);
                qi = (qi >> 1) ^ -(qi & 1);
            } else if (budget - tell >= 1) {
                qi = -rc_bit_logp(rc, 1);
            } else {
                qi = -1;
            }
            float q = (float)qi, *e = &old[i + c * NB_EBANDS];
            *e = RT_MAX(-9.f, *e);
            *e = coef * *e + prev[c] + q;
            prev[c] = prev[c] + q - beta * q;
        }
    }
}

static void unquant_fine_energy(float *old, int start, int end, const int *fine_quant, RangeDecoder *rc, int c_count)
{
    for (int i = start; i < end; i++) {
        if (fine_quant[i] <= 0)
            continue;
        for (int c = 0; c < c_count; c++) {
            int q2 = (int)rc_bits(rc, (unsigned)fine_quant[i]);
            old[i + c * NB_EBANDS] += (q2 + .5f) * (1 << (14 - fine_quant[i])) * (1.f / 16384) - .5f;
        }
    }
}

static void unquant_energy_finalise(float *old, int start, int end, const int *fine_quant, const int *fine_priority,
                                    int bits_left, RangeDecoder *rc, int c_count)
{
    for (int prio = 0; prio < 2; prio++) {
        for (int i = start; i < end && bits_left >= c_count; i++) {
            if (fine_quant[i] >= MAX_FINE_BITS || fine_priority[i] != prio)
                continue;
            for (int c = 0; c < c_count; c++) {
                int q2 = (int)rc_bits(rc, 1);
                old[i + c * NB_EBANDS] += (q2 - .5f) * (1 << (14 - fine_quant[i] - 1)) * (1.f / 16384);
                bits_left--;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Bit allocation (4.3.3, rate.c)

static int get_pulses(int i)
{
    return i < 8 ? i : (8 + (i & 7)) << ((i >> 3) - 1);
}

static const uint8_t *pulse_cache(int band, int lm)
{
    return cache_bits50 + cache_index50[(lm + 1) * NB_EBANDS + band];
}

static int bits2pulses(int band, int lm, int bits)
{
    const uint8_t *cache = pulse_cache(band, lm);
    int lo = 0, hi = cache[0];
    bits--;
    for (int i = 0; i < LOG_MAX_PSEUDO; i++) {
        int mid = (lo + hi + 1) >> 1;
        if ((int)cache[mid] >= bits)
            hi = mid;
        else
            lo = mid;
    }
    return bits - (lo == 0 ? -1 : (int)cache[lo]) <= (int)cache[hi] - bits ? lo : hi;
}

static int pulses2bits(int band, int lm, int pulses)
{
    return pulses == 0 ? 0 : pulse_cache(band, lm)[pulses] + 1;
}

static void init_caps(int *cap, int lm, int c_count)
{
    for (int i = 0; i < NB_EBANDS; i++) {
        int n = (eband5ms[i + 1] - eband5ms[i]) << lm;
        cap[i] = (cache_caps50[NB_EBANDS * (2 * lm + c_count - 1) + i] + 64) * c_count * n >> 2;
    }
}

static int32_t udiv(int32_t n, int32_t d)
{
    return (int32_t)((uint32_t)n / (uint32_t)d);
}

static int interp_bits2pulses(int start, int end, int skip_start, const int *bits1, const int *bits2,
                              const int *thresh, const int *cap, int32_t total, int32_t *balance_out, int skip_rsv,
                              int *intensity, int intensity_rsv, int *dual_stereo, int dual_stereo_rsv, int *bits,
                              int *ebits, int *fine_priority, int c_count, int lm, RangeDecoder *rc)
{
    const int16_t *eb = eband5ms;
    int alloc_floor = c_count << BITRES, stereo = c_count > 1, log_m = lm << BITRES;
    int lo = 0, hi = 1 << 6, coded_bands, j;
    int32_t psum;
    for (int i = 0; i < 6; i++) {
        int mid = (lo + hi) >> 1, done = 0;
        psum = 0;
        for (j = end; j-- > start;) {
            int tmp = bits1[j] + (mid * (int32_t)bits2[j] >> 6);
            if (tmp >= thresh[j] || done) {
                done = 1;
                psum += imin(tmp, cap[j]);
            } else if (tmp >= alloc_floor) {
                psum += alloc_floor;
            }
        }
        if (psum > total)
            hi = mid;
        else
            lo = mid;
    }
    psum = 0;
    int done = 0;
    for (j = end; j-- > start;) {
        int tmp = bits1[j] + ((int32_t)lo * bits2[j] >> 6);
        if (tmp < thresh[j] && !done)
            tmp = tmp >= alloc_floor ? alloc_floor : 0;
        else
            done = 1;
        tmp = imin(tmp, cap[j]);
        bits[j] = tmp;
        psum += tmp;
    }

    // Skip bands from the end while the bitstream says so
    for (coded_bands = end;; coded_bands--) {
        j = coded_bands - 1;
        if (j <= skip_start) {
            total += skip_rsv;
            break;
        }
        int32_t left = total - psum, percoeff = udiv(left, eb[coded_bands] - eb[start]);
        left -= (eb[coded_bands] - eb[start]) * percoeff;
        int rem = imax(left - (eb[j] - eb[start]), 0), band_width = eb[coded_bands] - eb[j];
        int band_bits = (int)(bits[j] + percoeff * band_width + rem);
        if (band_bits >= imax(thresh[j], alloc_floor + (1 << BITRES))) {
            if (rc_bit_logp(rc, 1))
                break;
            psum += 1 << BITRES;
            band_bits -= 1 << BITRES;
        }
        psum -= bits[j] + intensity_rsv;
        if (intensity_rsv > 0)
            intensity_rsv = log2_frac_table[j - start];
        psum += intensity_rsv;
        if (band_bits >= alloc_floor) {
            psum += alloc_floor;
            bits[j] = alloc_floor;
        } else {
            bits[j] = 0;
        }
    }

    if (intensity_rsv > 0)
        *intensity = start + (int)rc_uint(rc, (uint32_t)(coded_bands + 1 - start));
    else
        *intensity = 0;
    if (*intensity <= start) {
        total += dual_stereo_rsv;
        dual_stereo_rsv = 0;
    }
    *dual_stereo = dual_stereo_rsv > 0 ? rc_bit_logp(rc, 1) : 0;

    // The remaining bits, evenly
    int32_t left = total - psum, percoeff = udiv(left, eb[coded_bands] - eb[start]);
    left -= (eb[coded_bands] - eb[start]) * percoeff;
    for (j = start; j < coded_bands; j++)
        bits[j] += (int)percoeff * (eb[j + 1] - eb[j]);
    for (j = start; j < coded_bands; j++) {
        int tmp = (int)RT_MIN(left, eb[j + 1] - eb[j]);
        bits[j] += tmp;
        left -= tmp;
    }

    // Split each band's bits between fine energy and the shape
    int32_t balance = 0;
    for (j = start; j < coded_bands; j++) {
        int n0 = eb[j + 1] - eb[j], n = n0 << lm, excess;
        int32_t bit = (int32_t)bits[j] + balance;
        if (n > 1) {
            excess = RT_MAX(bit - cap[j], 0);
            bits[j] = bit - excess;
            int den = c_count * n + ((c_count == 2 && n > 2 && !*dual_stereo && j < *intensity) ? 1 : 0);
            int nclogn = den * (logN400[j] + log_m);
            int offset = (nclogn >> 1) - den * FINE_OFFSET;
            if (n == 2)
                offset += den << BITRES >> 2;
            if (bits[j] + offset < den * 2 << BITRES)
                offset += nclogn >> 2;
            else if (bits[j] + offset < den * 3 << BITRES)
                offset += nclogn >> 3;
            ebits[j] = imax(0, bits[j] + offset + (den << (BITRES - 1)));
            ebits[j] = udiv(ebits[j], den) >> BITRES;
            if (c_count * ebits[j] > (bits[j] >> BITRES))
                ebits[j] = bits[j] >> stereo >> BITRES;
            ebits[j] = imin(ebits[j], MAX_FINE_BITS);
            fine_priority[j] = ebits[j] * (den << BITRES) >= bits[j] + offset;
            bits[j] -= c_count * ebits[j] << BITRES;
        } else {
            excess = RT_MAX(0, bit - (c_count << BITRES));
            bits[j] = bit - excess;
            ebits[j] = 0;
            fine_priority[j] = 1;
        }
        if (excess > 0) {
            int extra_fine = imin(excess >> (stereo + BITRES), MAX_FINE_BITS - ebits[j]);
            ebits[j] += extra_fine;
            int extra_bits = extra_fine * c_count << BITRES;
            fine_priority[j] = extra_bits >= excess - balance;
            excess -= extra_bits;
        }
        balance = excess;
    }
    *balance_out = balance;
    for (; j < end; j++) { // skipped bands: all fine energy
        ebits[j] = bits[j] >> stereo >> BITRES;
        bits[j] = 0;
        fine_priority[j] = ebits[j] < 1;
    }
    return coded_bands;
}

static int compute_allocation(int start, int end, const int *offsets, const int *cap, int alloc_trim, int *intensity,
                              int *dual_stereo, int32_t total, int32_t *balance, int *pulses, int *ebits,
                              int *fine_priority, int c_count, int lm, RangeDecoder *rc) // clt_compute_allocation
{
    const int16_t *eb = eband5ms;
    int bits1[NB_EBANDS], bits2[NB_EBANDS], thresh[NB_EBANDS], trim_offset[NB_EBANDS];
    total = RT_MAX(total, 0);
    int skip_start = start, skip_rsv = total >= 1 << BITRES ? 1 << BITRES : 0;
    total -= skip_rsv;
    int intensity_rsv = 0, dual_stereo_rsv = 0;
    if (c_count == 2) {
        intensity_rsv = log2_frac_table[end - start];
        if (intensity_rsv > total) {
            intensity_rsv = 0;
        } else {
            total -= intensity_rsv;
            dual_stereo_rsv = total >= 1 << BITRES ? 1 << BITRES : 0;
            total -= dual_stereo_rsv;
        }
    }
    for (int j = start; j < end; j++) {
        thresh[j] = imax(c_count << BITRES, (3 * (eb[j + 1] - eb[j]) << lm << BITRES) >> 4);
        trim_offset[j] = c_count * (eb[j + 1] - eb[j]) * (alloc_trim - 5 - lm) * (end - j - 1) * (1 << (lm + BITRES)) >> 6;
        if ((eb[j + 1] - eb[j]) << lm == 1)
            trim_offset[j] -= c_count << BITRES;
    }
    int lo = 1, hi = 11 - 1;
    do {
        int done = 0, psum = 0, mid = (lo + hi) >> 1;
        for (int j = end; j-- > start;) {
            int n = eb[j + 1] - eb[j], bitsj = c_count * n * band_allocation[mid][j] << lm >> 2;
            if (bitsj > 0)
                bitsj = imax(0, bitsj + trim_offset[j]);
            bitsj += offsets[j];
            if (bitsj >= thresh[j] || done) {
                done = 1;
                psum += imin(bitsj, cap[j]);
            } else if (bitsj >= c_count << BITRES) {
                psum += c_count << BITRES;
            }
        }
        if (psum > total)
            hi = mid - 1;
        else
            lo = mid + 1;
    } while (lo <= hi);
    hi = lo--;
    for (int j = start; j < end; j++) {
        int n = eb[j + 1] - eb[j];
        int b1 = c_count * n * band_allocation[lo][j] << lm >> 2;
        int b2 = hi >= 11 ? cap[j] : c_count * n * band_allocation[hi][j] << lm >> 2;
        if (b1 > 0)
            b1 = imax(0, b1 + trim_offset[j]);
        if (b2 > 0)
            b2 = imax(0, b2 + trim_offset[j]);
        if (lo > 0)
            b1 += offsets[j];
        b2 += offsets[j];
        if (offsets[j] > 0)
            skip_start = j;
        bits1[j] = b1;
        bits2[j] = imax(0, b2 - b1);
    }
    return interp_bits2pulses(start, end, skip_start, bits1, bits2, thresh, cap, total, balance, skip_rsv, intensity,
                              intensity_rsv, dual_stereo, dual_stereo_rsv, pulses, ebits, fine_priority, c_count, lm,
                              rc);
}

// ---------------------------------------------------------------------------
// Shapes: pulse vectors (4.3.4, vq.c, cwrs.c)

// u[0..k+1] of row n of U(n, k), the number of pulse combinations (ncwrs_urow).
static uint32_t ncwrs_urow(unsigned n, unsigned k, uint32_t *u)
{
    unsigned len = k + 2;
    u[0] = 0;
    u[1] = 1;
    for (unsigned j = 2; j < len; j++)
        u[j] = (j << 1) - 1;
    for (unsigned j = 2; j < n; j++) { // unext
        uint32_t u0 = 1;
        unsigned m = 1;
        do {
            uint32_t u1 = u[1 + m] + u[m] + u0;
            u[m] = u0;
            u0 = u1;
        } while (++m < k + 1);
        u[m] = u0;
    }
    return u[k] + u[k + 1];
}

static void uprev(uint32_t *u, unsigned n, uint32_t u0)
{
    unsigned j = 1;
    do {
        uint32_t u1 = u[j] - u[j - 1] - u0;
        u[j - 1] = u0;
        u0 = u1;
    } while (++j < n);
    u[j - 1] = u0;
}

// The i'th combination of k pulses in n positions, with signs (cwrsi); returns the sum of squares.
static float decode_pulses(int *y, int n, int k, RangeDecoder *rc)
{
    uint32_t u[132];
    uint32_t i = rc_uint(rc, ncwrs_urow((unsigned)n, (unsigned)k, u));
    float yy = 0;
    for (int j = 0; j < n; j++) {
        uint32_t p = u[k + 1];
        int s = -(i >= p);
        i -= p & (uint32_t)s;
        int yj = k;
        p = u[k];
        while (p > i)
            p = u[--k];
        i -= p;
        yj -= k;
        int16_t val = (int16_t)((yj + s) ^ s);
        y[j] = val;
        yy += (float)val * val;
        uprev(u, (unsigned)k + 2, 0);
    }
    return yy;
}

static void exp_rotation1(float *x, int len, int stride, float c, float s)
{
    float ms = -s;
    float *p = x;
    for (int i = 0; i < len - stride; i++, p++) {
        float x1 = p[0], x2 = p[stride];
        p[stride] = c * x2 + s * x1;
        p[0] = c * x1 + ms * x2;
    }
    p = &x[len - 2 * stride - 1];
    for (int i = len - 2 * stride - 1; i >= 0; i--, p--) {
        float x1 = p[0], x2 = p[stride];
        p[stride] = c * x2 + s * x1;
        p[0] = c * x1 + ms * x2;
    }
}

// Spreading: undo the encoder's rotation of the pulses (exp_rotation, dir -1).
static void exp_rotation(float *x, int len, int stride, int k, int spread)
{
    static const int spread_factor[3] = { 15, 10, 5 };
    if (2 * k >= len || spread == SPREAD_NONE)
        return;
    int factor = spread_factor[spread - 1], stride2 = 0;
    float gain = (1.0f * len) / (float)(len + factor * k), theta = .5f * (gain * gain);
    float c = (float)rt_cos((double)((.5f * PI_F) * theta)), s = (float)rt_cos((double)((.5f * PI_F) * (1.0f - theta)));
    if (len >= 8 * stride) {
        stride2 = 1;
        while ((stride2 * stride2 + stride2) * stride + (stride >> 2) < len)
            stride2++;
    }
    len = udiv(len, stride);
    for (int i = 0; i < stride; i++) {
        if (stride2)
            exp_rotation1(x + i * len, len, stride2, s, c);
        exp_rotation1(x + i * len, len, 1, c, s);
    }
}

static unsigned alg_unquant(float *x, int n, int k, int spread, int b, RangeDecoder *rc, float gain)
{
    int iy[176];
    float ryy = decode_pulses(iy, n, k, rc);
    float g = (1.f / (float)rt_sqrt(ryy)) * gain; // normalise_residual
    for (int i = 0; i < n; i++)
        x[i] = g * (float)iy[i];
    exp_rotation(x, n, b, k, spread);
    if (b <= 1) // extract_collapse_mask
        return 1;
    int n0 = udiv(n, b);
    unsigned mask = 0;
    for (int i = 0; i < b; i++) {
        unsigned t = 0;
        for (int j = 0; j < n0; j++)
            t |= (unsigned)iy[i * n0 + j];
        mask |= (unsigned)(t != 0) << i;
    }
    return mask;
}

static void renormalise_vector(float *x, int n, float gain)
{
    float e = 0;
    for (int i = 0; i < n; i++)
        e += x[i] * x[i];
    float g = (1.f / (float)rt_sqrt(EPSILON + e)) * gain;
    for (int i = 0; i < n; i++)
        x[i] = g * x[i];
}

// ---------------------------------------------------------------------------
// Bands (bands.c)

static int16_t bitexact_cos(int16_t x)
{
    int32_t tmp = (4096 + (int32_t)x * x) >> 13;
    int16_t x2 = (int16_t)tmp;
#define FRAC_MUL16(a, b) ((16384 + ((int32_t)(int16_t)(a) * (int16_t)(b))) >> 15)
    x2 = (int16_t)((32767 - x2) + FRAC_MUL16(x2, (-7651 + FRAC_MUL16(x2, (8277 + FRAC_MUL16(-626, x2))))));
    return (int16_t)(1 + x2);
}

static int bitexact_log2tan(int isin, int icos)
{
    int lc = rc_ilog((uint32_t)icos), ls = rc_ilog((uint32_t)isin);
    icos <<= 15 - lc;
    isin <<= 15 - ls;
    return (ls - lc) * (1 << 11) + FRAC_MUL16(isin, FRAC_MUL16(isin, -2597) + 7932)
         - FRAC_MUL16(icos, FRAC_MUL16(icos, -2597) + 7932);
}

static const int ordery_table[] = {
    1, 0, 3, 0, 2, 1, 7, 0, 4, 3, 6, 1, 5, 2, 15, 0, 8, 7, 12, 3, 11, 4, 14, 1, 9, 6, 13, 2, 10, 5,
};

static void deinterleave_hadamard(float *x, int n0, int stride, bool hadamard)
{
    float tmp[176];
    int n = n0 * stride;
    const int *ordery = ordery_table + stride - 2;
    for (int i = 0; i < stride; i++)
        for (int j = 0; j < n0; j++)
            tmp[(hadamard ? ordery[i] : i) * n0 + j] = x[j * stride + i];
    memcpy(x, tmp, (size_t)n * sizeof(float));
}

static void interleave_hadamard(float *x, int n0, int stride, bool hadamard)
{
    float tmp[176];
    int n = n0 * stride;
    const int *ordery = ordery_table + stride - 2;
    for (int i = 0; i < stride; i++)
        for (int j = 0; j < n0; j++)
            tmp[j * stride + i] = x[(hadamard ? ordery[i] : i) * n0 + j];
    memcpy(x, tmp, (size_t)n * sizeof(float));
}

static void haar1(float *x, int n0, int stride)
{
    n0 >>= 1;
    for (int i = 0; i < stride; i++) {
        for (int j = 0; j < n0; j++) {
            float t1 = .70710678f * x[stride * 2 * j + i], t2 = .70710678f * x[stride * (2 * j + 1) + i];
            x[stride * 2 * j + i] = t1 + t2;
            x[stride * (2 * j + 1) + i] = t1 - t2;
        }
    }
}

static int compute_qn(int n, int b, int offset, int pulse_cap, bool stereo)
{
    static const int16_t exp2_table8[8] = { 16384, 17866, 19483, 21247, 23170, 25267, 27554, 30048 };
    int n2 = 2 * n - 1;
    if (stereo && n == 2)
        n2--;
    int qb = (b + n2 * offset) / n2;
    qb = imin(b - pulse_cap - (4 << BITRES), qb);
    qb = imin(8 << BITRES, qb);
    if (qb < (1 << BITRES >> 1))
        return 1;
    int qn = exp2_table8[qb & 0x7] >> (14 - (qb >> BITRES));
    return (qn + 1) >> 1 << 1;
}

typedef struct BandCtx {
    RangeDecoder *rc;
    int i, intensity, spread, tf_change;
    int32_t remaining_bits;
    uint32_t seed;
    bool disable_inv, avoid_split_noise;
} BandCtx;

typedef struct SplitCtx {
    int inv, imid, iside, delta, itheta, qalloc;
} SplitCtx;

// The split of a band (or of left and right) into two, as an angle (4.3.4.3).
static void compute_theta(BandCtx *ctx, SplitCtx *s, int n, int *b, int bb, int b0, int lm, bool stereo, int *fill)
{
    RangeDecoder *rc = ctx->rc;
    int i = ctx->i, itheta = 0, inv = 0;
    int pulse_cap = logN400[i] + lm * (1 << BITRES);
    int offset = (pulse_cap >> 1) - (stereo && n == 2 ? QTHETA_OFFSET_TWOPHASE : QTHETA_OFFSET);
    int qn = compute_qn(n, *b, offset, pulse_cap, stereo);
    if (stereo && i >= ctx->intensity)
        qn = 1;
    int32_t tell = (int32_t)rc_tell_frac(rc);
    if (qn != 1) {
        if (stereo && n > 2) { // a step: probability 3 up to 8192, then 1
            int p0 = 3, x0 = qn / 2, ft = p0 * (x0 + 1) + x0;
            int fs = (int)rc_decode(rc, (unsigned)ft), x;
            x = fs < (x0 + 1) * p0 ? fs / p0 : x0 + 1 + (fs - (x0 + 1) * p0);
            rc_update(rc, (unsigned)(x <= x0 ? p0 * x : (x - 1 - x0) + (x0 + 1) * p0),
                      (unsigned)(x <= x0 ? p0 * (x + 1) : (x - x0) + (x0 + 1) * p0), (unsigned)ft);
            itheta = x;
        } else if (b0 > 1 || stereo) { // uniform
            itheta = (int)rc_uint(rc, (uint32_t)qn + 1);
        } else { // triangular
            int ft = ((qn >> 1) + 1) * ((qn >> 1) + 1), fs, fl;
            int fm = (int)rc_decode(rc, (unsigned)ft);
            if (fm < ((qn >> 1) * ((qn >> 1) + 1) >> 1)) {
                itheta = (int)(isqrt32(8 * (uint32_t)fm + 1) - 1) >> 1;
                fs = itheta + 1;
                fl = itheta * (itheta + 1) >> 1;
            } else {
                itheta = (2 * (qn + 1) - (int)isqrt32(8 * (uint32_t)(ft - fm - 1) + 1)) >> 1;
                fs = qn + 1 - itheta;
                fl = ft - ((qn + 1 - itheta) * (qn + 2 - itheta) >> 1);
            }
            rc_update(rc, (unsigned)fl, (unsigned)(fl + fs), (unsigned)ft);
        }
        itheta = udiv(itheta * 16384, qn);
    } else if (stereo) {
        if (*b > 2 << BITRES && ctx->remaining_bits > 2 << BITRES)
            inv = rc_bit_logp(rc, 2);
        if (ctx->disable_inv)
            inv = 0;
        itheta = 0;
    }
    int qalloc = (int)((int32_t)rc_tell_frac(rc) - tell);
    *b -= qalloc;
    int imid, iside, delta;
    if (itheta == 0) {
        imid = 32767;
        iside = 0;
        *fill &= (1 << bb) - 1;
        delta = -16384;
    } else if (itheta == 16384) {
        imid = 0;
        iside = 32767;
        *fill &= ((1 << bb) - 1) << bb;
        delta = 16384;
    } else {
        imid = bitexact_cos((int16_t)itheta);
        iside = bitexact_cos((int16_t)(16384 - itheta));
        delta = FRAC_MUL16((n - 1) << 7, bitexact_log2tan(iside, imid));
    }
    s->inv = inv;
    s->imid = imid;
    s->iside = iside;
    s->delta = delta;
    s->itheta = itheta;
    s->qalloc = qalloc;
}

static unsigned quant_band_n1(BandCtx *ctx, float *x, float *y, float *lowband_out)
{
    float *v = x;
    for (int c = 0; c < 1 + (y != NULL); c++) {
        int sign = 0;
        if (ctx->remaining_bits >= 1 << BITRES) {
            sign = (int)rc_bits(ctx->rc, 1);
            ctx->remaining_bits -= 1 << BITRES;
        }
        v[0] = sign ? -1.f : 1.f;
        v = y;
    }
    if (lowband_out)
        lowband_out[0] = x[0];
    return 1;
}

// A mono partition: split in two halves recursively while there are bits
// to spare, else decode its pulses (or fold) (quant_partition).
static unsigned quant_partition(BandCtx *ctx, float *x, int n, int b, int bb, float *lowband, int lm, float gain,
                                int fill)
{
    int i = ctx->i, b0 = bb;
    unsigned cm = 0;
    const uint8_t *cache = pulse_cache(i, lm);
    if (lm != -1 && b > cache[cache[0]] + 12 && n > 2) {
        SplitCtx s;
        float *y, *next_lowband2 = NULL;
        n >>= 1;
        y = x + n;
        lm -= 1;
        if (bb == 1)
            fill = (fill & 1) | (fill << 1);
        bb = (bb + 1) >> 1;
        compute_theta(ctx, &s, n, &b, bb, b0, lm, false, &fill);
        float mid = (1.f / 32768) * s.imid, side = (1.f / 32768) * s.iside;
        int delta = s.delta;
        if (b0 > 1 && (s.itheta & 0x3fff)) { // give more bits to the quieter short blocks
            if (s.itheta > 8192)
                delta -= delta >> (4 - lm);
            else
                delta = imin(0, delta + (n << BITRES >> (5 - lm)));
        }
        int mbits = imax(0, imin(b, (b - delta) / 2)), sbits = b - mbits;
        ctx->remaining_bits -= s.qalloc;
        if (lowband)
            next_lowband2 = lowband + n;
        int32_t rebalance = ctx->remaining_bits;
        if (mbits >= sbits) {
            cm = quant_partition(ctx, x, n, mbits, bb, lowband, lm, gain * mid, fill);
            rebalance = mbits - (rebalance - ctx->remaining_bits);
            if (rebalance > 3 << BITRES && s.itheta != 0)
                sbits += rebalance - (3 << BITRES);
            cm |= quant_partition(ctx, y, n, sbits, bb, next_lowband2, lm, gain * side, fill >> bb) << (b0 >> 1);
        } else {
            cm = quant_partition(ctx, y, n, sbits, bb, next_lowband2, lm, gain * side, fill >> bb) << (b0 >> 1);
            rebalance = sbits - (rebalance - ctx->remaining_bits);
            if (rebalance > 3 << BITRES && s.itheta != 16384)
                mbits += rebalance - (3 << BITRES);
            cm |= quant_partition(ctx, x, n, mbits, bb, lowband, lm, gain * mid, fill);
        }
        return cm;
    }

    int q = bits2pulses(i, lm, b), curr_bits = pulses2bits(i, lm, q);
    ctx->remaining_bits -= curr_bits;
    while (ctx->remaining_bits < 0 && q > 0) { // never bust the budget
        ctx->remaining_bits += curr_bits;
        q--;
        curr_bits = pulses2bits(i, lm, q);
        ctx->remaining_bits -= curr_bits;
    }
    if (q != 0)
        return alg_unquant(x, n, get_pulses(q), ctx->spread, bb, ctx->rc, gain);

    // No pulses: fold the lower bands in (or noise), or silence
    unsigned cm_mask = (unsigned)(1ul << bb) - 1;
    fill &= (int)cm_mask;
    if (!fill) {
        memset(x, 0, (size_t)n * sizeof(float));
        return 0;
    }
    if (!lowband) {
        for (int j = 0; j < n; j++) {
            ctx->seed = lcg_rand(ctx->seed);
            x[j] = (float)((int32_t)ctx->seed >> 20);
        }
        cm = cm_mask;
    } else {
        for (int j = 0; j < n; j++) {
            ctx->seed = lcg_rand(ctx->seed);
            float tmp = ctx->seed & 0x8000 ? 1.0f / 256 : -1.0f / 256; // about 48 dB below the folding
            x[j] = lowband[j] + tmp;
        }
        cm = (unsigned)fill;
    }
    renormalise_vector(x, n, gain);
    return cm;
}

static unsigned quant_band(BandCtx *ctx, float *x, int n, int b, int bb, float *lowband, int lm, float *lowband_out,
                           float gain, float *lowband_scratch, int fill)
{
    int n0 = n, n_b = n, b0 = bb, time_divide = 0, recombine = 0, tf_change = ctx->tf_change;
    bool long_blocks = b0 == 1;
    unsigned cm;
    n_b = udiv(n_b, bb);
    if (n == 1)
        return quant_band_n1(ctx, x, NULL, lowband_out);
    if (tf_change > 0)
        recombine = tf_change;
    if (lowband_scratch && lowband && (recombine || ((n_b & 1) == 0 && tf_change < 0) || b0 > 1)) {
        memcpy(lowband_scratch, lowband, (size_t)n * sizeof(float));
        lowband = lowband_scratch;
    }
    // Recombine bands for more frequency resolution
    for (int k = 0; k < recombine; k++) {
        static const uint8_t bit_interleave_table[16] = { 0, 1, 1, 1, 2, 3, 3, 3, 2, 3, 3, 3, 2, 3, 3, 3 };
        if (lowband)
            haar1(lowband, n >> k, 1 << k);
        fill = bit_interleave_table[fill & 0xf] | bit_interleave_table[fill >> 4] << 2;
    }
    bb >>= recombine;
    n_b <<= recombine;
    // Or divide for more time resolution
    while ((n_b & 1) == 0 && tf_change < 0) {
        if (lowband)
            haar1(lowband, n_b, bb);
        fill |= fill << bb;
        bb <<= 1;
        n_b >>= 1;
        time_divide++;
        tf_change++;
    }
    b0 = bb;
    int n_b0 = n_b;
    if (b0 > 1 && lowband)
        deinterleave_hadamard(lowband, n_b >> recombine, b0 << recombine, long_blocks);

    cm = quant_partition(ctx, x, n, b, bb, lowband, lm, gain, fill);

    // Undo the reorganisation and the time-frequency changes
    if (b0 > 1)
        interleave_hadamard(x, n_b >> recombine, b0 << recombine, long_blocks);
    n_b = n_b0;
    bb = b0;
    for (int k = 0; k < time_divide; k++) {
        bb >>= 1;
        n_b <<= 1;
        cm |= cm >> bb;
        haar1(x, n_b, bb);
    }
    for (int k = 0; k < recombine; k++) {
        static const uint8_t bit_deinterleave_table[16] = { 0x00, 0x03, 0x0c, 0x0f, 0x30, 0x33, 0x3c, 0x3f,
                                                            0xc0, 0xc3, 0xcc, 0xcf, 0xf0, 0xf3, 0xfc, 0xff };
        cm = bit_deinterleave_table[cm];
        haar1(x, n0 >> k, 1 << k);
    }
    bb <<= recombine;
    if (lowband_out) { // scaled for later folding
        float s = (float)rt_sqrt((float)n0);
        for (int j = 0; j < n0; j++)
            lowband_out[j] = s * x[j];
    }
    return cm & ((1u << bb) - 1);
}

// Mid and side back to left and right, each at unit energy (stereo_merge).
static void stereo_merge(float *x, float *y, float mid, int n)
{
    float xp = 0, side = 0;
    for (int j = 0; j < n; j++) {
        xp += y[j] * x[j];
        side += y[j] * y[j];
    }
    xp = mid * xp;
    float el = mid * mid + side - 2 * xp, er = mid * mid + side + 2 * xp;
    if (er < 6e-4f || el < 6e-4f) {
        memcpy(y, x, (size_t)n * sizeof(float));
        return;
    }
    float lgain = 1.f / (float)rt_sqrt(el), rgain = 1.f / (float)rt_sqrt(er);
    for (int j = 0; j < n; j++) {
        float l = mid * x[j], r = y[j];
        x[j] = lgain * (l - r);
        y[j] = rgain * (l + r);
    }
}

static unsigned quant_band_stereo(BandCtx *ctx, float *x, float *y, int n, int b, int bb, float *lowband, int lm,
                                  float *lowband_out, float *lowband_scratch, int fill)
{
    SplitCtx s;
    unsigned cm;
    if (n == 1)
        return quant_band_n1(ctx, x, y, lowband_out);
    int orig_fill = fill;
    compute_theta(ctx, &s, n, &b, bb, bb, lm, true, &fill);
    float mid = (1.f / 32768) * s.imid, side = (1.f / 32768) * s.iside;
    if (n == 2) { // the side is orthogonal to the mid: one sign bit
        int mbits = b, sbits = 0, sign = 0;
        if (s.itheta != 0 && s.itheta != 16384)
            sbits = 1 << BITRES;
        mbits -= sbits;
        int c = s.itheta > 8192;
        ctx->remaining_bits -= s.qalloc + sbits;
        float *x2 = c ? y : x, *y2 = c ? x : y;
        if (sbits)
            sign = (int)rc_bits(ctx->rc, 1);
        sign = 1 - 2 * sign;
        cm = quant_band(ctx, x2, n, mbits, bb, lowband, lm, lowband_out, 1.0f, lowband_scratch, orig_fill);
        y2[0] = -sign * x2[1];
        y2[1] = sign * x2[0];
        x[0] = mid * x[0];
        x[1] = mid * x[1];
        y[0] = side * y[0];
        y[1] = side * y[1];
        float tmp = x[0];
        x[0] = tmp - y[0];
        y[0] = tmp + y[0];
        tmp = x[1];
        x[1] = tmp - y[1];
        y[1] = tmp + y[1];
    } else {
        int mbits = imax(0, imin(b, (b - s.delta) / 2)), sbits = b - mbits;
        ctx->remaining_bits -= s.qalloc;
        int32_t rebalance = ctx->remaining_bits;
        if (mbits >= sbits) {
            cm = quant_band(ctx, x, n, mbits, bb, lowband, lm, lowband_out, 1.0f, lowband_scratch, fill);
            rebalance = mbits - (rebalance - ctx->remaining_bits);
            if (rebalance > 3 << BITRES && s.itheta != 0)
                sbits += rebalance - (3 << BITRES);
            cm |= quant_band(ctx, y, n, sbits, bb, NULL, lm, NULL, side, NULL, fill >> bb);
        } else {
            cm = quant_band(ctx, y, n, sbits, bb, NULL, lm, NULL, side, NULL, fill >> bb);
            rebalance = sbits - (rebalance - ctx->remaining_bits);
            if (rebalance > 3 << BITRES && s.itheta != 16384)
                mbits += rebalance - (3 << BITRES);
            cm |= quant_band(ctx, x, n, mbits, bb, lowband, lm, lowband_out, 1.0f, lowband_scratch, fill);
        }
    }
    if (n != 2)
        stereo_merge(x, y, mid, n);
    if (s.inv)
        for (int j = 0; j < n; j++)
            y[j] = -y[j];
    return cm;
}

static void special_hybrid_folding(float *norm, float *norm2, int start, int m, bool dual_stereo)
{
    int n1 = m * (eband5ms[start + 1] - eband5ms[start]), n2 = m * (eband5ms[start + 2] - eband5ms[start + 1]);
    if (n2 > n1) {
        memmove(&norm[n1], &norm[2 * n1 - n2], (size_t)(n2 - n1) * sizeof(float));
        if (dual_stereo)
            memmove(&norm2[n1], &norm2[2 * n1 - n2], (size_t)(n2 - n1) * sizeof(float));
    }
}

static void quant_all_bands(int start, int end, float *x_, float *y_, uint8_t *collapse_masks, const int *pulses,
                            bool short_blocks, int spread, int dual_stereo, int intensity, const int *tf_res,
                            int32_t total_bits, int32_t balance, RangeDecoder *rc, int lm, int coded_bands,
                            uint32_t *seed, bool disable_inv)
{
    const int16_t *eb = eband5ms;
    int m = 1 << lm, bb = short_blocks ? m : 1, c_count = y_ ? 2 : 1;
    int norm_offset = m * eb[start], lowband_offset = 0, update_lowband = 1;
    float norm_buf[2 * 8 * 78];
    float *norm = norm_buf, *norm2 = norm + m * eb[NB_EBANDS - 1] - norm_offset;
    float *lowband_scratch = x_ + m * eb[NB_EBANDS - 1];
    BandCtx ctx;
    ctx.rc = rc;
    ctx.intensity = intensity;
    ctx.seed = *seed;
    ctx.spread = spread;
    ctx.disable_inv = disable_inv;
    ctx.avoid_split_noise = bb > 1;
    for (int i = start; i < end; i++) {
        int b, n = m * eb[i + 1] - m * eb[i], effective_lowband = -1;
        bool last = i == end - 1;
        float *x = x_ + m * eb[i], *y = y_ ? y_ + m * eb[i] : NULL;
        unsigned x_cm, y_cm;
        ctx.i = i;
        int32_t tell = (int32_t)rc_tell_frac(rc);
        if (i != start)
            balance -= tell;
        int32_t remaining_bits = total_bits - tell - 1;
        ctx.remaining_bits = remaining_bits;
        if (i <= coded_bands - 1) {
            int32_t curr_balance = balance / imin(3, coded_bands - i);
            b = imax(0, (int)RT_MIN(16383, RT_MIN(remaining_bits + 1, pulses[i] + curr_balance)));
        } else {
            b = 0;
        }
        if ((m * eb[i] - n >= m * eb[start] || i == start + 1) && (update_lowband || lowband_offset == 0))
            lowband_offset = i;
        if (i == start + 1)
            special_hybrid_folding(norm, norm2, start, m, dual_stereo);
        ctx.tf_change = tf_res[i];
        if (i >= NB_EBANDS) {
            x = norm;
            if (y_)
                y = norm;
            lowband_scratch = NULL;
        }
        if (last)
            lowband_scratch = NULL;

        // Collapse masks of the bands we fold from
        if (lowband_offset != 0 && (spread != SPREAD_AGGRESSIVE || bb > 1 || ctx.tf_change < 0)) {
            effective_lowband = imax(0, m * eb[lowband_offset] - norm_offset - n);
            int fold_start = lowband_offset, fold_end = lowband_offset - 1;
            while (m * eb[--fold_start] > effective_lowband + norm_offset)
                ;
            while (++fold_end < i && m * eb[fold_end] < effective_lowband + norm_offset + n)
                ;
            x_cm = y_cm = 0;
            int fold_i = fold_start;
            do {
                x_cm |= collapse_masks[fold_i * c_count + 0];
                y_cm |= collapse_masks[fold_i * c_count + c_count - 1];
            } while (++fold_i < fold_end);
        } else {
            x_cm = y_cm = (1u << bb) - 1;
        }

        if (dual_stereo && i == intensity) { // dual stereo ends where intensity stereo starts
            dual_stereo = 0;
            for (int j = 0; j < m * eb[i] - norm_offset; j++)
                norm[j] = .5f * (norm[j] + norm2[j]);
        }
        float *out1 = last ? NULL : norm + m * eb[i] - norm_offset;
        if (dual_stereo) {
            x_cm = quant_band(&ctx, x, n, b / 2, bb, effective_lowband != -1 ? norm + effective_lowband : NULL, lm,
                              out1, 1.0f, lowband_scratch, (int)x_cm);
            y_cm = quant_band(&ctx, y, n, b / 2, bb, effective_lowband != -1 ? norm2 + effective_lowband : NULL, lm,
                              last ? NULL : norm2 + m * eb[i] - norm_offset, 1.0f, lowband_scratch, (int)y_cm);
        } else {
            if (y)
                x_cm = quant_band_stereo(&ctx, x, y, n, b, bb, effective_lowband != -1 ? norm + effective_lowband : NULL,
                                         lm, out1, lowband_scratch, (int)(x_cm | y_cm));
            else
                x_cm = quant_band(&ctx, x, n, b, bb, effective_lowband != -1 ? norm + effective_lowband : NULL, lm,
                                  out1, 1.0f, lowband_scratch, (int)(x_cm | y_cm));
            y_cm = x_cm;
        }
        collapse_masks[i * c_count + 0] = (uint8_t)x_cm;
        collapse_masks[i * c_count + c_count - 1] = (uint8_t)y_cm;
        balance += pulses[i] + tell;
        update_lowband = b > (n << BITRES);
        ctx.avoid_split_noise = false;
    }
    *seed = ctx.seed;
}

// Short blocks that got no pulses at all: fill them with noise at about
// the energy the band had before (4.3.5, anti_collapse).
static void anti_collapse(float *x_, const uint8_t *collapse_masks, int lm, int c_count, int size, int start, int end,
                          const float *log_e, const float *prev1_log_e, const float *prev2_log_e, const int *pulses,
                          uint32_t seed)
{
    for (int i = start; i < end; i++) {
        int n0 = eband5ms[i + 1] - eband5ms[i];
        int depth = udiv(1 + pulses[i], n0) >> lm;
        float thresh = .5f * celt_exp2(-.125f * depth), sqrt_1 = 1.f / (float)rt_sqrt((float)(n0 << lm));
        for (int c = 0; c < c_count; c++) {
            float prev1 = prev1_log_e[c * NB_EBANDS + i], prev2 = prev2_log_e[c * NB_EBANDS + i];
            if (c_count == 1) {
                prev1 = RT_MAX(prev1, prev1_log_e[NB_EBANDS + i]);
                prev2 = RT_MAX(prev2, prev2_log_e[NB_EBANDS + i]);
            }
            float ediff = RT_MAX(0.f, log_e[c * NB_EBANDS + i] - RT_MIN(prev1, prev2));
            float r = 2.f * celt_exp2(-ediff);
            if (lm == 3)
                r *= 1.41421356f;
            r = RT_MIN(thresh, r);
            r = r * sqrt_1;
            float *x = x_ + c * size + (eband5ms[i] << lm);
            bool renormalize = false;
            for (int k = 0; k < 1 << lm; k++) {
                if (!(collapse_masks[i * c_count + c] & 1 << k)) {
                    for (int j = 0; j < n0; j++) {
                        seed = lcg_rand(seed);
                        x[(j << lm) + k] = seed & 0x8000 ? r : -r;
                    }
                    renormalize = true;
                }
            }
            if (renormalize)
                renormalise_vector(x, n0 << lm, 1.0f);
        }
    }
}

// ---------------------------------------------------------------------------
// Synthesis

static void denormalise_bands(const float *x, float *freq, const float *band_log_e, int start, int end, int m,
                              bool silence)
{
    int n = m * 120, bound = m * eband5ms[end];
    if (silence) {
        bound = 0;
        start = end = 0;
    }
    float *f = freq;
    const float *xp = x + m * eband5ms[start];
    for (int i = 0; i < m * eband5ms[start]; i++)
        *f++ = 0;
    for (int i = start; i < end; i++) {
        int j = m * eband5ms[i], band_end = m * eband5ms[i + 1];
        float g = celt_exp2(RT_MIN(32.f, band_log_e[i] + e_means[i]));
        do
            *f++ = *xp++ * g;
        while (++j < band_end);
    }
    memset(&freq[bound], 0, (size_t)(n - bound) * sizeof(float));
}

static void synthesis(float *x, float **out_syn, const float *old_band_e, int start, int eff_end, int c_count, int cc,
                      bool transient, int lm, bool silence) // celt_synthesis
{
    float freq[960];
    int m = 1 << lm, n = 120 << lm, bb, nb, shift;
    if (transient) {
        bb = m;
        nb = 120;
        shift = MAX_LM;
    } else {
        bb = 1;
        nb = 120 << lm;
        shift = MAX_LM - lm;
    }
    if (cc == 2 && c_count == 1) { // a mono stream to two channels
        denormalise_bands(x, freq, old_band_e, start, eff_end, m, silence);
        float *freq2 = out_syn[1] + OVERLAP / 2; // the output buffer holds a copy: the IMDCT destroys its input
        memcpy(freq2, freq, (size_t)n * sizeof(float));
        for (int b = 0; b < bb; b++)
            mdct_backward(&freq2[b], out_syn[0] + nb * b, shift, bb);
        for (int b = 0; b < bb; b++)
            mdct_backward(&freq[b], out_syn[1] + nb * b, shift, bb);
    } else if (cc == 1 && c_count == 2) { // a stereo stream downmixed
        float *freq2 = out_syn[0] + OVERLAP / 2;
        denormalise_bands(x, freq, old_band_e, start, eff_end, m, silence);
        denormalise_bands(x + n, freq2, old_band_e + NB_EBANDS, start, eff_end, m, silence);
        for (int i = 0; i < n; i++)
            freq[i] = .5f * freq[i] + .5f * freq2[i];
        for (int b = 0; b < bb; b++)
            mdct_backward(&freq[b], out_syn[0] + nb * b, shift, bb);
    } else {
        for (int c = 0; c < cc; c++) {
            denormalise_bands(x + c * n, freq, old_band_e + c * NB_EBANDS, start, eff_end, m, silence);
            for (int b = 0; b < bb; b++)
                mdct_backward(&freq[b], out_syn[c] + nb * b, shift, bb);
        }
    }
}

// The pitch post-filter (4.3.7.1), cross-fading from the previous period and gains.
static void comb_filter(float *y, float *x, int t0, int t1, int n, float g0, float g1, int tapset0, int tapset1,
                        int overlap)
{
    static const float gains[3][3] = { { 0.3066406250f, 0.2170410156f, 0.1296386719f },
                                       { 0.4638671875f, 0.2680664062f, 0.f },
                                       { 0.7998046875f, 0.1000976562f, 0.f } };
    if (g0 == 0 && g1 == 0) {
        if (x != y)
            memmove(y, x, (size_t)n * sizeof(float));
        return;
    }
    t0 = imax(t0, COMBFILTER_MINPERIOD);
    t1 = imax(t1, COMBFILTER_MINPERIOD);
    float g00 = g0 * gains[tapset0][0], g01 = g0 * gains[tapset0][1], g02 = g0 * gains[tapset0][2];
    float g10 = g1 * gains[tapset1][0], g11 = g1 * gains[tapset1][1], g12 = g1 * gains[tapset1][2];
    float x1 = x[-t1 + 1], x2 = x[-t1], x3 = x[-t1 - 1], x4 = x[-t1 - 2], x0;
    if (g0 == g1 && t0 == t1 && tapset0 == tapset1)
        overlap = 0;
    int i;
    for (i = 0; i < overlap; i++) {
        x0 = x[i - t1 + 2];
        float f = window[i] * window[i];
        y[i] = x[i] + ((1.0f - f) * g00) * x[i - t0] + ((1.0f - f) * g01) * (x[i - t0 + 1] + x[i - t0 - 1])
             + ((1.0f - f) * g02) * (x[i - t0 + 2] + x[i - t0 - 2]) + (f * g10) * x2 + (f * g11) * (x1 + x3)
             + (f * g12) * (x0 + x4);
        x4 = x3;
        x3 = x2;
        x2 = x1;
        x1 = x0;
    }
    if (g1 == 0) {
        if (x != y)
            memmove(y + overlap, x + overlap, (size_t)(n - overlap) * sizeof(float));
        return;
    }
    // The rest with the constant filter (comb_filter_const)
    y += i;
    x += i;
    n -= i;
    x4 = x[-t1 - 2];
    x3 = x[-t1 - 1];
    x2 = x[-t1];
    x1 = x[-t1 + 1];
    for (int j = 0; j < n; j++) {
        x0 = x[j - t1 + 2];
        y[j] = x[j] + g10 * x2 + g11 * (x1 + x3) + g12 * (x0 + x4);
        x4 = x3;
        x3 = x2;
        x2 = x1;
        x1 = x0;
    }
}

static void deemphasis(float **in, float *pcm, int n, int cc, float *mem)
{
    for (int c = 0; c < cc; c++) {
        const float *x = in[c];
        float m = mem[c];
        for (int j = 0; j < n; j++) {
            float tmp = x[j] + VERY_SMALL + m;
            m = PREEMPH * tmp;
            pcm[j * cc + c] = tmp * (1 / 32768.f);
        }
        mem[c] = m;
    }
}

// ---------------------------------------------------------------------------
// Frames

void celt_reset(CeltDecoder *d)
{
    d->rng = 0;
    d->loss_count = 0;
    d->postfilter_period = d->postfilter_period_old = 0;
    d->postfilter_tapset = d->postfilter_tapset_old = 0;
    d->postfilter_gain = d->postfilter_gain_old = 0;
    d->preemph_mem[0] = d->preemph_mem[1] = 0;
    memset(d->decode_mem, 0, sizeof(d->decode_mem));
    memset(d->old_band_e, 0, sizeof(d->old_band_e));
    memset(d->background_log_e, 0, sizeof(d->background_log_e));
    for (int i = 0; i < 2 * NB_EBANDS; i++)
        d->old_log_e[i] = d->old_log_e2[i] = -28.f;
    d->skip_plc = true;
}

void celt_init(CeltDecoder *d, int channels)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    memset(d, 0, sizeof(*d));
    d->channels = d->stream_channels = channels;
    d->start = 0;
    d->end = NB_EBANDS;
    d->disable_inv = channels == 1;
    celt_reset(d);
}

// A lost frame: noise shaped by the last band energies, decaying toward the
// background (the reference's noise-based concealment; its pitch-based one
// for isolated losses is not implemented).
static void decode_lost(CeltDecoder *d, int n, int lm)
{
    int c_count = d->channels, start = d->start, end = d->end;
    int eff_end = imax(start, imin(end, NB_EBANDS));
    float *out_syn[2], x[2 * 960];
    for (int c = 0; c < c_count; c++)
        out_syn[c] = d->decode_mem[c] + CELT_BUFFER - n;
    float decay = d->loss_count == 0 ? 1.5f : .5f;
    for (int c = 0; c < c_count; c++)
        for (int i = start; i < end; i++)
            d->old_band_e[c * NB_EBANDS + i] =
                RT_MAX(d->background_log_e[c * NB_EBANDS + i], d->old_band_e[c * NB_EBANDS + i] - decay);
    uint32_t seed = d->rng;
    for (int c = 0; c < c_count; c++) {
        for (int i = start; i < eff_end; i++) {
            int boffs = n * c + (eband5ms[i] << lm), blen = (eband5ms[i + 1] - eband5ms[i]) << lm;
            for (int j = 0; j < blen; j++) {
                seed = lcg_rand(seed);
                x[boffs + j] = (float)((int32_t)seed >> 20);
            }
            renormalise_vector(x + boffs, blen, 1.0f);
        }
    }
    d->rng = seed;
    for (int c = 0; c < c_count; c++)
        memmove(d->decode_mem[c], d->decode_mem[c] + n, (size_t)(CELT_BUFFER - n + (OVERLAP >> 1)) * sizeof(float));
    synthesis(x, out_syn, d->old_band_e, start, eff_end, c_count, c_count, false, lm, false);
    d->loss_count++;
}

static void tf_decode(int start, int end, bool transient, int *tf_res, int lm, RangeDecoder *rc)
{
    uint32_t budget = rc->storage * 8, tell = (uint32_t)rc_tell(rc);
    int logp = transient ? 2 : 4, curr = 0, tf_changed = 0;
    int tf_select_rsv = lm > 0 && tell + (uint32_t)logp + 1 <= budget;
    budget -= (uint32_t)tf_select_rsv;
    for (int i = start; i < end; i++) {
        if (tell + (uint32_t)logp <= budget) {
            curr ^= rc_bit_logp(rc, (unsigned)logp);
            tell = (uint32_t)rc_tell(rc);
            tf_changed |= curr;
        }
        tf_res[i] = curr;
        logp = transient ? 4 : 5;
    }
    int tf_select = 0, t = 4 * transient;
    if (tf_select_rsv && tf_select_table[lm][t + tf_changed] != tf_select_table[lm][t + 2 + tf_changed])
        tf_select = rc_bit_logp(rc, 1);
    for (int i = start; i < end; i++)
        tf_res[i] = tf_select_table[lm][t + 2 * tf_select + tf_res[i]];
}

int celt_decode(CeltDecoder *d, const uint8_t *data, int len, float *pcm, int frame_size, RangeDecoder *rc)
{
    int cc = d->channels, c_count = d->stream_channels, start = d->start, end = d->end, lm;
    for (lm = 0; lm <= MAX_LM; lm++)
        if (120 << lm == frame_size)
            break;
    if (lm > MAX_LM || len < 0 || len > 1275)
        return -1;
    int m = 1 << lm, n = m * 120;
    float *decode_mem[2], *out_syn[2];
    for (int c = 0; c < cc; c++) {
        decode_mem[c] = d->decode_mem[c];
        out_syn[c] = decode_mem[c] + CELT_BUFFER - n;
    }
    int eff_end = imin(end, NB_EBANDS);
    if (!data || len <= 1) {
        decode_lost(d, n, lm);
        deemphasis(out_syn, pcm, n, cc, d->preemph_mem);
        return frame_size;
    }
    d->skip_plc = d->loss_count != 0;
    RangeDecoder local;
    if (!rc) {
        rc_init(&local, data, (uint32_t)len);
        rc = &local;
    }
    float *old_band_e = d->old_band_e;
    if (c_count == 1)
        for (int i = 0; i < NB_EBANDS; i++)
            old_band_e[i] = RT_MAX(old_band_e[i], old_band_e[NB_EBANDS + i]);

    // Silence, post-filter, transient and intra flags (4.3, table 56)
    int32_t total_bits = len * 8, tell = rc_tell(rc);
    bool silence = tell >= total_bits ? true : tell == 1 ? rc_bit_logp(rc, 15) : false;
    if (silence) { // as if all the remaining bits were read
        tell = len * 8;
        rc->nbits_total += tell - rc_tell(rc);
    }
    float postfilter_gain = 0;
    int postfilter_pitch = 0, postfilter_tapset = 0;
    if (start == 0 && tell + 16 <= total_bits) {
        if (rc_bit_logp(rc, 1)) {
            int octave = (int)rc_uint(rc, 6);
            postfilter_pitch = (16 << octave) + (int)rc_bits(rc, 4 + (unsigned)octave) - 1;
            int qg = (int)rc_bits(rc, 3);
            if (rc_tell(rc) + 2 <= total_bits)
                postfilter_tapset = rc_icdf(rc, tapset_icdf, 2);
            postfilter_gain = .09375f * (qg + 1);
        }
        tell = rc_tell(rc);
    }
    bool transient = false;
    if (lm > 0 && tell + 3 <= total_bits) {
        transient = rc_bit_logp(rc, 3);
        tell = rc_tell(rc);
    }
    bool intra = tell + 3 <= total_bits ? rc_bit_logp(rc, 3) : false;

    // Energies, time-frequency resolution, spreading, dynamic allocation, trim
    unquant_coarse_energy(old_band_e, start, end, intra, rc, c_count, lm);
    int tf_res[NB_EBANDS], cap[NB_EBANDS], offsets[NB_EBANDS], fine_quant[NB_EBANDS], pulses[NB_EBANDS];
    int fine_priority[NB_EBANDS];
    memset(tf_res, 0, sizeof(tf_res));
    tf_decode(start, end, transient, tf_res, lm, rc);
    tell = rc_tell(rc);
    int spread = SPREAD_NORMAL;
    if (tell + 4 <= total_bits)
        spread = rc_icdf(rc, spread_icdf, 5);
    init_caps(cap, lm, c_count);
    int dynalloc_logp = 6;
    total_bits <<= BITRES;
    tell = (int32_t)rc_tell_frac(rc);
    memset(offsets, 0, sizeof(offsets));
    for (int i = start; i < end; i++) {
        int width = c_count * (eband5ms[i + 1] - eband5ms[i]) << lm;
        int quanta = imin(width << BITRES, imax(6 << BITRES, width)), loop_logp = dynalloc_logp, boost = 0;
        while (tell + (loop_logp << BITRES) < total_bits && boost < cap[i]) {
            int flag = rc_bit_logp(rc, (unsigned)loop_logp);
            tell = (int32_t)rc_tell_frac(rc);
            if (!flag)
                break;
            boost += quanta;
            total_bits -= quanta;
            loop_logp = 1;
        }
        offsets[i] = boost;
        if (boost > 0)
            dynalloc_logp = imax(2, dynalloc_logp - 1);
    }
    int alloc_trim = tell + (6 << BITRES) <= total_bits ? rc_icdf(rc, trim_icdf, 7) : 5;
    int32_t bits = (((int32_t)len * 8) << BITRES) - (int32_t)rc_tell_frac(rc) - 1;
    int anti_collapse_rsv = transient && lm >= 2 && bits >= ((lm + 2) << BITRES) ? (1 << BITRES) : 0;
    bits -= anti_collapse_rsv;
    int intensity = 0, dual_stereo = 0;
    int32_t balance;
    memset(pulses, 0, sizeof(pulses));
    memset(fine_quant, 0, sizeof(fine_quant));
    memset(fine_priority, 0, sizeof(fine_priority));
    int coded_bands = compute_allocation(start, end, offsets, cap, alloc_trim, &intensity, &dual_stereo, bits, &balance,
                                         pulses, fine_quant, fine_priority, c_count, lm, rc);
    unquant_fine_energy(old_band_e, start, end, fine_quant, rc, c_count);

    for (int c = 0; c < cc; c++)
        memmove(decode_mem[c], decode_mem[c] + n, (size_t)(CELT_BUFFER - n + OVERLAP / 2) * sizeof(float));

    // Band shapes (4.3.4)
    uint8_t collapse_masks[2 * NB_EBANDS];
    float x[2 * 960];
    quant_all_bands(start, end, x, c_count == 2 ? x + n : NULL, collapse_masks, pulses, transient, spread, dual_stereo,
                    intensity, tf_res, len * (8 << BITRES) - anti_collapse_rsv, balance, rc, lm, coded_bands, &d->rng,
                    d->disable_inv);
    bool anti_collapse_on = anti_collapse_rsv > 0 ? rc_bits(rc, 1) : false;
    unquant_energy_finalise(old_band_e, start, end, fine_quant, fine_priority, len * 8 - rc_tell(rc), rc, c_count);
    if (anti_collapse_on)
        anti_collapse(x, collapse_masks, lm, c_count, n, start, end, old_band_e, d->old_log_e, d->old_log_e2, pulses,
                      d->rng);
    if (silence)
        for (int i = 0; i < c_count * NB_EBANDS; i++)
            old_band_e[i] = -28.f;

    // Synthesis and post-filter
    synthesis(x, out_syn, old_band_e, start, eff_end, c_count, cc, transient, lm, silence);
    for (int c = 0; c < cc; c++) {
        d->postfilter_period = imax(d->postfilter_period, COMBFILTER_MINPERIOD);
        d->postfilter_period_old = imax(d->postfilter_period_old, COMBFILTER_MINPERIOD);
        comb_filter(out_syn[c], out_syn[c], d->postfilter_period_old, d->postfilter_period, 120,
                    d->postfilter_gain_old, d->postfilter_gain, d->postfilter_tapset_old, d->postfilter_tapset, OVERLAP);
        if (lm != 0)
            comb_filter(out_syn[c] + 120, out_syn[c] + 120, d->postfilter_period, postfilter_pitch, n - 120,
                        d->postfilter_gain, postfilter_gain, d->postfilter_tapset, postfilter_tapset, OVERLAP);
    }
    d->postfilter_period_old = d->postfilter_period;
    d->postfilter_gain_old = d->postfilter_gain;
    d->postfilter_tapset_old = d->postfilter_tapset;
    d->postfilter_period = postfilter_pitch;
    d->postfilter_gain = postfilter_gain;
    d->postfilter_tapset = postfilter_tapset;
    if (lm != 0) {
        d->postfilter_period_old = d->postfilter_period;
        d->postfilter_gain_old = d->postfilter_gain;
        d->postfilter_tapset_old = d->postfilter_tapset;
    }

    // Energy history for the next frames
    if (c_count == 1)
        memcpy(&old_band_e[NB_EBANDS], old_band_e, NB_EBANDS * sizeof(float));
    if (!transient) {
        float max_background_increase = d->loss_count < 10 ? m * 0.001f : 1.f;
        memcpy(d->old_log_e2, d->old_log_e, sizeof(d->old_log_e));
        memcpy(d->old_log_e, old_band_e, sizeof(d->old_log_e));
        for (int i = 0; i < 2 * NB_EBANDS; i++)
            d->background_log_e[i] = RT_MIN(d->background_log_e[i] + max_background_increase, old_band_e[i]);
    } else {
        for (int i = 0; i < 2 * NB_EBANDS; i++)
            d->old_log_e[i] = RT_MIN(d->old_log_e[i], old_band_e[i]);
    }
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < start; i++) {
            old_band_e[c * NB_EBANDS + i] = 0;
            d->old_log_e[c * NB_EBANDS + i] = d->old_log_e2[c * NB_EBANDS + i] = -28.f;
        }
        for (int i = end; i < NB_EBANDS; i++) {
            old_band_e[c * NB_EBANDS + i] = 0;
            d->old_log_e[c * NB_EBANDS + i] = d->old_log_e2[c * NB_EBANDS + i] = -28.f;
        }
    }
    d->rng = rc->rng;
    deemphasis(out_syn, pcm, n, cc, d->preemph_mem);
    d->loss_count = 0;
    return frame_size;
}
