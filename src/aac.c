// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// aac.c - AAC-LC decoder. See aac.h. Clause numbers refer to ISO/IEC
// 14496-3:2009 (subpart 4 unless noted).
#include "aac.h"
#include "bits.h"
#include "aac_tables.h"
#include "aac_sf.h"
#include "sbr.h"

enum { ONLY_LONG, LONG_START, EIGHT_SHORT, LONG_STOP };
enum { ZERO_HCB = 0, ESC_HCB = 11, NOISE_HCB = 13, INTENSITY_HCB2 = 14, INTENSITY_HCB = 15 };
enum { ID_SCE, ID_CPE, ID_CCE, ID_LFE, ID_DSE, ID_PCE, ID_FIL, ID_END };
enum { EXT_SBR_DATA = 13, EXT_SBR_DATA_CRC = 14 };

static const int sample_rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };

// ---------------------------------------------------------------------------
// Tables built once: Huffman trees, |q|^(4/3), windows, FFT twiddles

#define POW43_SIZE (8192 + 16) // escape values up to 8191, plus pulse amplitudes

static int16_t sf_tree[2 * 121][2];
static int16_t cb_tree[11][2 * 289][2];
static float pow43[POW43_SIZE];
static float sine_long[1024], sine_short[128], kbd_long[1024], kbd_short[128]; // rising halves
static float fft512_cos[256], fft512_sin[256], fft64_cos[32], fft64_sin[32];
static uint16_t fft512_rev[512], fft64_rev[64];
static float pre1024_cos[512], pre1024_sin[512], post1024_cos[512], post1024_sin[512];
static float pre128_cos[64], pre128_sin[64], post128_cos[64], post128_sin[64];

// Binary tree for a prefix code: a child > 0 is a node, < 0 a symbol (-sym - 1).
static void build_tree(int16_t (*tree)[2], const void *codes, int code_size, const uint8_t *bits, int n)
{
    int next = 1;
    for (int sym = 0; sym < n; sym++) {
        uint32_t code = code_size == 4 ? ((const uint32_t *)codes)[sym] : ((const uint16_t *)codes)[sym];
        int node = 0;
        for (int b = bits[sym] - 1; b >= 0; b--) {
            int bit = (code >> b) & 1;
            if (b == 0) {
                tree[node][bit] = (int16_t)(-sym - 1);
            } else {
                if (!tree[node][bit])
                    tree[node][bit] = (int16_t)next++;
                node = tree[node][bit];
            }
        }
    }
}

// Modified Bessel function I0 by its power series, for the KBD window.
static double bessel_i0(double x)
{
    double sum = 1, term = 1, q = x * x / 4;
    for (int k = 1; k < 60; k++) {
        term *= q / ((double)k * k);
        sum += term;
    }
    return sum;
}

// Rising half of a Kaiser-Bessel-derived window of length n (4.6.11.3.2).
static void kbd_window(float *w, int n, double alpha)
{
    double kaiser[1025], sum = 0;
    for (int i = 0; i <= n / 2; i++) {
        double t = (i - n / 4.0) / (n / 4.0);
        kaiser[i] = bessel_i0(RT_PI * alpha * rt_sqrt(1 - t * t));
    }
    for (int i = 0; i <= n / 2; i++)
        sum += kaiser[i];
    double acc = 0;
    for (int i = 0; i < n / 2; i++) {
        acc += kaiser[i];
        w[i] = (float)rt_sqrt(acc / sum);
    }
}

static void fft_tables(int n, float *c, float *s, uint16_t *rev)
{
    int bits = 0;
    while ((1 << bits) < n)
        bits++;
    for (int i = 0; i < n / 2; i++) {
        c[i] = (float)rt_cos(2 * RT_PI * i / n);
        s[i] = (float)rt_sin(2 * RT_PI * i / n);
    }
    for (int i = 0; i < n; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
            r |= ((i >> b) & 1) << (bits - 1 - b);
        rev[i] = (uint16_t)r;
    }
}

// Twiddles of the DCT-IV of size m computed with an m/2-point FFT.
static void dct4_tables(int m, float *pc, float *ps, float *qc, float *qs)
{
    for (int k = 0; k < m / 2; k++) {
        double a = -RT_PI * (4 * k + 1) / (4.0 * m), b = -RT_PI * k / m;
        pc[k] = (float)rt_cos(a);
        ps[k] = (float)rt_sin(a);
        qc[k] = (float)rt_cos(b);
        qs[k] = (float)rt_sin(b);
    }
}

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    build_tree(sf_tree, sf_code, 4, sf_bits, 121);
    static const void *const codes[11] = { codes1, codes2, codes3, codes4, codes5, codes6,
                                           codes7, codes8, codes9, codes10, codes11 };
    static const uint8_t *const bits[11] = { bits1, bits2, bits3, bits4, bits5, bits6, bits7, bits8, bits9, bits10, bits11 };
    static const int sizes[11] = { 81, 81, 81, 81, 81, 81, 64, 64, 169, 169, 289 };
    for (int i = 0; i < 11; i++)
        build_tree(cb_tree[i], codes[i], 2, bits[i], sizes[i]);
    for (int i = 0; i < POW43_SIZE; i++)
        pow43[i] = (float)(i * rt_cbrt(i));
    for (int i = 0; i < 1024; i++)
        sine_long[i] = (float)rt_sin(RT_PI / 2048 * (i + 0.5));
    for (int i = 0; i < 128; i++)
        sine_short[i] = (float)rt_sin(RT_PI / 256 * (i + 0.5));
    kbd_window(kbd_long, 2048, 4);
    kbd_window(kbd_short, 256, 6);
    fft_tables(512, fft512_cos, fft512_sin, fft512_rev);
    fft_tables(64, fft64_cos, fft64_sin, fft64_rev);
    dct4_tables(1024, pre1024_cos, pre1024_sin, post1024_cos, post1024_sin);
    dct4_tables(128, pre128_cos, pre128_sin, post128_cos, post128_sin);
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

// ---------------------------------------------------------------------------
// Filterbank (4.6.11): IMDCT through a DCT-IV, windowing and overlap-add

// In-place forward complex FFT, radix 2.
static void fft(int n, const float *c, const float *s, const uint16_t *rev, float *re, float *im)
{
    for (int i = 0; i < n; i++) {
        int j = rev[i];
        if (j > i) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int size = 2; size <= n; size *= 2) {
        int half = size / 2, step = n / size;
        for (int start = 0; start < n; start += size) {
            for (int k = 0; k < half; k++) {
                float wr = c[k * step], wi = -s[k * step]; // exp(-2 pi i k / size)
                int a = start + k, b = a + half;
                float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

// IMDCT of m coefficients into 2m samples, scaled by 2/N as in 4.6.11.3.1:
// a DCT-IV of size m (pre-twiddle, m/2-point FFT, post-twiddle), unfolded.
static void imdct(const float *spec, float *out, int m)
{
    const bool is_long = m == 1024;
    const float *pc = is_long ? pre1024_cos : pre128_cos, *ps = is_long ? pre1024_sin : pre128_sin;
    const float *qc = is_long ? post1024_cos : post128_cos, *qs = is_long ? post1024_sin : post128_sin;
    float re[512], im[512], u[1024];
    int h = m / 2;
    for (int k = 0; k < h; k++) {
        float a = spec[2 * k], b = spec[m - 1 - 2 * k];
        re[k] = a * pc[k] - b * ps[k];
        im[k] = a * ps[k] + b * pc[k];
    }
    if (is_long)
        fft(512, fft512_cos, fft512_sin, fft512_rev, re, im);
    else
        fft(64, fft64_cos, fft64_sin, fft64_rev, re, im);
    float scale = 1.0f / (float)m;
    for (int k = 0; k < h; k++) {
        float r = re[k] * qc[k] - im[k] * qs[k], i = re[k] * qs[k] + im[k] * qc[k];
        u[2 * k] = r * scale;
        u[m - 1 - 2 * k] = -i * scale;
    }
    int q = m / 2; // unfold: x[n] = u[n + m/2], -u[3m/2 - 1 - n], -u[n - 3m/2]
    for (int n = 0; n < q; n++)
        out[n] = u[n + q];
    for (int n = q; n < 3 * q; n++)
        out[n] = -u[3 * q - 1 - n];
    for (int n = 3 * q; n < 2 * m; n++)
        out[n] = -u[n - 3 * q];
}

// ---------------------------------------------------------------------------
// Decoder state

typedef struct Ics {
    int window_sequence, window_shape, max_sfb;
    int num_windows, num_groups, group_len[8];
    int num_swb;
    const uint16_t *swb_offset;
} Ics;

typedef struct Tns {
    int n_filt[8];
    int length[8][4], order[8][4], direction[8][4];
    float lpc[8][4][32]; // a[1..order]
} Tns;

typedef struct Channel {
    Ics ics;
    uint8_t cb[8][64]; // section codebook per group and band
    int sf[8][64];     // scale factor, intensity position or noise energy
    float spec[1024];  // window-major: window w at w * 128
    bool tns_present;
    Tns tns;
    int prev_shape;
    float overlap[1024];
} Channel;

struct AacDecoder {
    AacConfig cfg;
    Channel ch[8];
    int nch, out_channels; // channels decoded and put out (with parametric stereo two for one)
    uint8_t out_index[8]; // decoded channel -> interleaved output position
    bool saw_sbr;
    // SBR: one per element of the channel configuration, its first channel
    int num_elem;
    SbrElement *sbr[8];
    uint8_t elem_first[8], elem_channels[8];
    float time[8][AAC_FRAME]; // core output at 16-bit scale, for SBR
    uint32_t noise_state;
    int16_t q[1024];
    float z[2048], x[2048];
    uint8_t ms_used[8][64];
    int ms_mask_present;
};

static int huff(Bits *b, const int16_t (*tree)[2])
{
    int node = 0;
    for (int n = 0; n < 32; n++) {
        int v = tree[node][bits_u1(b)];
        if (v < 0)
            return -v - 1;
        if (v == 0 || b->overrun)
            return -1;
        node = v;
    }
    return -1;
}

// 2^(n / 4)
static float pow2_quarter(int n)
{
    static const double frac[4] = { 1.0, 1.18920711500272106672, 1.41421356237309504880, 1.68179283050742908606 };
    return (float)rt_ldexp(frac[n & 3], n >> 2);
}

// ---------------------------------------------------------------------------
// Bitstream (4.4.2)

static bool read_ics_info(Bits *b, Ics *ics, int sr_index)
{
    bits_u1(b); // ics_reserved_bit
    ics->window_sequence = (int)bits_u(b, 2);
    ics->window_shape = (int)bits_u1(b);
    if (ics->window_sequence == EIGHT_SHORT) {
        ics->max_sfb = (int)bits_u(b, 4);
        uint32_t grouping = bits_u(b, 7);
        ics->num_windows = 8;
        ics->num_groups = 1;
        ics->group_len[0] = 1;
        for (int i = 0; i < 7; i++) {
            if ((grouping >> (6 - i)) & 1)
                ics->group_len[ics->num_groups - 1]++;
            else
                ics->group_len[ics->num_groups++] = 1;
        }
        ics->num_swb = num_swb_128[sr_index];
        ics->swb_offset = swb_offset_128[sr_index];
    } else {
        ics->max_sfb = (int)bits_u(b, 6);
        if (bits_u1(b)) // predictor_data_present: Main/LTP profiles only
            return false;
        ics->num_windows = 1;
        ics->num_groups = 1;
        ics->group_len[0] = 1;
        ics->num_swb = num_swb_1024[sr_index];
        ics->swb_offset = swb_offset_1024[sr_index];
    }
    return ics->max_sfb <= ics->num_swb && !b->overrun;
}

static bool read_section_data(Bits *b, Channel *c)
{
    const Ics *ics = &c->ics;
    int bits = ics->window_sequence == EIGHT_SHORT ? 3 : 5, esc = (1 << bits) - 1;
    for (int g = 0; g < ics->num_groups; g++) {
        int k = 0;
        while (k < ics->max_sfb) {
            int cb = (int)bits_u(b, 4), len = 0, incr;
            if (cb == 12)
                return false;
            do {
                incr = (int)bits_u(b, bits);
                len += incr;
            } while (incr == esc && !b->overrun);
            if (k + len > ics->max_sfb || b->overrun)
                return false;
            while (len--)
                c->cb[g][k++] = (uint8_t)cb;
        }
        for (; k < 64; k++)
            c->cb[g][k] = ZERO_HCB;
    }
    return true;
}

static bool read_scale_factors(Bits *b, Channel *c, int global_gain)
{
    int gain = global_gain, is_pos = 0, noise = global_gain - 90;
    bool first_noise = true;
    for (int g = 0; g < c->ics.num_groups; g++) {
        for (int sfb = 0; sfb < c->ics.max_sfb; sfb++) {
            int cb = c->cb[g][sfb], v;
            switch (cb) {
            case ZERO_HCB:
                c->sf[g][sfb] = 0;
                break;
            case INTENSITY_HCB:
            case INTENSITY_HCB2:
                if ((v = huff(b, sf_tree)) < 0)
                    return false;
                is_pos += v - 60;
                c->sf[g][sfb] = is_pos;
                break;
            case NOISE_HCB:
                if (first_noise) {
                    noise += (int)bits_u(b, 9) - 256;
                    first_noise = false;
                } else {
                    if ((v = huff(b, sf_tree)) < 0)
                        return false;
                    noise += v - 60;
                }
                c->sf[g][sfb] = noise;
                break;
            default:
                if ((v = huff(b, sf_tree)) < 0)
                    return false;
                gain += v - 60;
                if (gain < 0 || gain > 255)
                    return false;
                c->sf[g][sfb] = gain;
            }
        }
    }
    return !b->overrun;
}

// tns_data() (4.4.2.7) with the coefficients turned into LPC form (4.6.9.3).
static bool read_tns(Bits *b, Channel *c)
{
    Tns *t = &c->tns;
    bool is_short = c->ics.window_sequence == EIGHT_SHORT;
    for (int w = 0; w < c->ics.num_windows; w++) {
        t->n_filt[w] = (int)bits_u(b, is_short ? 1 : 2);
        int coef_res = t->n_filt[w] ? (int)bits_u1(b) : 0;
        for (int f = 0; f < t->n_filt[w]; f++) {
            t->length[w][f] = (int)bits_u(b, is_short ? 4 : 6);
            int order = (int)bits_u(b, is_short ? 3 : 5);
            t->order[w][f] = order;
            if (!order)
                continue;
            t->direction[w][f] = (int)bits_u1(b);
            int compress = (int)bits_u1(b), res_bits = coef_res + 3, bits = res_bits - compress;
            double iqfac = ((1 << (res_bits - 1)) - 0.5) / (RT_PI / 2);
            double iqfac_m = ((1 << (res_bits - 1)) + 0.5) / (RT_PI / 2);
            double tmp[32], a[33] = { 1 }, nb[33];
            for (int i = 0; i < order; i++) {
                int v = (int)bits_u(b, bits);
                if (v >= 1 << (bits - 1))
                    v -= 1 << bits;
                tmp[i] = rt_sin(v / (v >= 0 ? iqfac : iqfac_m));
            }
            a[0] = 1;
            for (int m = 1; m <= order; m++) {
                for (int i = 1; i < m; i++)
                    nb[i] = a[i] + tmp[m - 1] * a[m - i];
                for (int i = 1; i < m; i++)
                    a[i] = nb[i];
                a[m] = tmp[m - 1];
            }
            for (int i = 1; i <= order; i++)
                t->lpc[w][f][i] = (float)a[i];
        }
    }
    return !b->overrun;
}

// One spectral codeword (4.6.3.3): up to four quantised values.
static bool read_values(Bits *b, int cb, int *v)
{
    int sym = huff(b, (const int16_t (*)[2])cb_tree[cb - 1]);
    if (sym < 0)
        return false;
    bool is_unsigned = true;
    int n = 2;
    switch (cb) {
    case 1:
    case 2:
        v[0] = sym / 27 - 1;
        v[1] = sym / 9 % 3 - 1;
        v[2] = sym / 3 % 3 - 1;
        v[3] = sym % 3 - 1;
        return true;
    case 3:
    case 4:
        v[0] = sym / 27;
        v[1] = sym / 9 % 3;
        v[2] = sym / 3 % 3;
        v[3] = sym % 3;
        n = 4;
        break;
    case 5:
    case 6:
        v[0] = sym / 9 - 4;
        v[1] = sym % 9 - 4;
        is_unsigned = false;
        break;
    case 7:
    case 8:
        v[0] = sym / 8;
        v[1] = sym % 8;
        break;
    case 9:
    case 10:
        v[0] = sym / 13;
        v[1] = sym % 13;
        break;
    default:
        v[0] = sym / 17;
        v[1] = sym % 17;
    }
    if (!is_unsigned)
        return true;
    for (int i = 0; i < n; i++)
        if (v[i] && bits_u1(b))
            v[i] = -v[i];
    if (cb == ESC_HCB) {
        for (int i = 0; i < 2; i++) {
            if (v[i] != 16 && v[i] != -16)
                continue;
            int prefix = 0;
            while (bits_u1(b)) {
                if (++prefix > 8)
                    return false;
            }
            int e = (1 << (prefix + 4)) + (int)bits_u(b, prefix + 4);
            v[i] = v[i] < 0 ? -e : e;
        }
    }
    return !b->overrun;
}

// individual_channel_stream() (4.4.2.7) up to dequantised spectra; noise
// substitution included, intensity bands left for the stereo stage.
static bool read_ics(AacDecoder *d, Bits *b, Channel *c, bool common_window, const Channel *pair)
{
    int global_gain = (int)bits_u(b, 8);
    if (!common_window && !read_ics_info(b, &c->ics, d->cfg.sr_index))
        return false;
    const Ics *ics = &c->ics;
    if (!read_section_data(b, c) || !read_scale_factors(b, c, global_gain))
        return false;

    int pulse_count = 0, pulse_start = 0, pulse_offset[4], pulse_amp[4];
    if (bits_u1(b)) { // pulse_data_present
        if (ics->window_sequence == EIGHT_SHORT)
            return false;
        pulse_count = (int)bits_u(b, 2) + 1;
        pulse_start = (int)bits_u(b, 6);
        if (pulse_start >= ics->num_swb)
            return false;
        for (int i = 0; i < pulse_count; i++) {
            pulse_offset[i] = (int)bits_u(b, 5);
            pulse_amp[i] = (int)bits_u(b, 4);
        }
    }
    c->tns_present = bits_u1(b);
    if (c->tns_present && !read_tns(b, c))
        return false;
    if (bits_u1(b)) // gain_control_data_present: SSR profile only
        return false;

    // spectral_data(): per group, band, window of the group, codeword
    int16_t *q = d->q;
    memset(q, 0, sizeof(d->q));
    int w0 = 0;
    for (int g = 0; g < ics->num_groups; w0 += ics->group_len[g], g++) {
        for (int sfb = 0; sfb < ics->max_sfb; sfb++) {
            int cb = c->cb[g][sfb];
            if (cb == ZERO_HCB || cb >= NOISE_HCB)
                continue;
            int start = ics->swb_offset[sfb], end = ics->swb_offset[sfb + 1], dim = cb < 5 ? 4 : 2;
            for (int w = w0; w < w0 + ics->group_len[g]; w++) {
                for (int k = start; k < end; k += dim) {
                    int v[4];
                    if (!read_values(b, cb, v))
                        return false;
                    for (int j = 0; j < dim; j++)
                        q[w * 128 + k + j] = (int16_t)v[j];
                }
            }
        }
    }
    if (pulse_count) { // pulse_data (4.6.4)
        int k = ics->swb_offset[pulse_start];
        for (int i = 0; i < pulse_count; i++) {
            k += pulse_offset[i];
            if (k >= 1024)
                return false;
            q[k] = (int16_t)(q[k] > 0 ? q[k] + pulse_amp[i] : q[k] - pulse_amp[i]);
        }
    }

    // Dequantisation and scaling (4.6.1, 4.6.2), noise substitution (4.6.12)
    memset(c->spec, 0, sizeof(c->spec));
    w0 = 0;
    for (int g = 0; g < ics->num_groups; w0 += ics->group_len[g], g++) {
        for (int sfb = 0; sfb < ics->max_sfb; sfb++) {
            int cb = c->cb[g][sfb], start = ics->swb_offset[sfb], end = ics->swb_offset[sfb + 1];
            if (cb == ZERO_HCB || cb == INTENSITY_HCB || cb == INTENSITY_HCB2)
                continue;
            for (int w = w0; w < w0 + ics->group_len[g]; w++) {
                float *s = &c->spec[w * 128];
                if (cb == NOISE_HCB) {
                    float gain = pow2_quarter(RT_CLAMP(c->sf[g][sfb], -400, 400));
                    // With M/S on the band and noise in both channels, the right
                    // channel reuses the left channel's noise (correlated).
                    if (pair && d->ms_mask_present && d->ms_used[g][sfb] && pair->cb[g][sfb] == NOISE_HCB) {
                        float left_gain = pow2_quarter(RT_CLAMP(pair->sf[g][sfb], -400, 400));
                        for (int k = start; k < end; k++)
                            s[k] = pair->spec[w * 128 + k] * (gain / left_gain);
                        continue;
                    }
                    float energy = 0;
                    for (int k = start; k < end; k++) {
                        d->noise_state = d->noise_state * 1664525u + 1013904223u;
                        s[k] = (float)(int32_t)d->noise_state;
                        energy += s[k] * s[k];
                    }
                    float scale = energy > 0 ? gain / (float)rt_sqrt(energy) : 0;
                    for (int k = start; k < end; k++)
                        s[k] *= scale;
                    continue;
                }
                float gain = pow2_quarter(c->sf[g][sfb] - 100);
                for (int k = start; k < end; k++) {
                    int v = q[w * 128 + k], a = v < 0 ? -v : v;
                    if (a >= POW43_SIZE)
                        return false;
                    s[k] = (v < 0 ? -pow43[a] : pow43[a]) * gain;
                }
            }
        }
    }
    return !b->overrun;
}

// M/S and intensity stereo (4.6.8) for a channel pair with a common window.
static void apply_stereo(AacDecoder *d, Channel *l, Channel *r)
{
    const Ics *ics = &r->ics;
    int w0 = 0;
    for (int g = 0; g < ics->num_groups; w0 += ics->group_len[g], g++) {
        for (int sfb = 0; sfb < ics->max_sfb; sfb++) {
            int start = ics->swb_offset[sfb], end = ics->swb_offset[sfb + 1], cb = r->cb[g][sfb];
            bool ms = d->ms_mask_present == 2 || (d->ms_mask_present == 1 && d->ms_used[g][sfb]);
            for (int w = w0; w < w0 + ics->group_len[g]; w++) {
                float *sl = &l->spec[w * 128], *sr = &r->spec[w * 128];
                if (cb == INTENSITY_HCB || cb == INTENSITY_HCB2) {
                    float scale = pow2_quarter(-r->sf[g][sfb]);
                    if ((cb == INTENSITY_HCB) == (d->ms_mask_present == 1 && d->ms_used[g][sfb]))
                        scale = -scale; // out of phase
                    for (int k = start; k < end; k++)
                        sr[k] = sl[k] * scale;
                } else if (ms && cb < NOISE_HCB && l->cb[g][sfb] < NOISE_HCB) {
                    for (int k = start; k < end; k++) {
                        float m = sl[k], s = sr[k];
                        sl[k] = m + s;
                        sr[k] = m - s;
                    }
                }
            }
        }
    }
}

// Temporal noise shaping (4.6.9.3): all-pole filters over spectral regions.
static void apply_tns(AacDecoder *d, Channel *c)
{
    const Ics *ics = &c->ics;
    const Tns *t = &c->tns;
    bool is_short = ics->window_sequence == EIGHT_SHORT;
    int max_bands = is_short ? tns_max_bands_128[d->cfg.sr_index] : tns_max_bands_1024[d->cfg.sr_index];
    int max_order = is_short ? 7 : 12;
    int limit = RT_MIN(max_bands, ics->max_sfb);
    for (int w = 0; w < ics->num_windows; w++) {
        int bottom = ics->num_swb;
        for (int f = 0; f < t->n_filt[w]; f++) {
            int top = bottom;
            bottom = RT_MAX(top - t->length[w][f], 0);
            int order = RT_MIN(t->order[w][f], max_order);
            if (!order)
                continue;
            int start = ics->swb_offset[RT_MIN(bottom, limit)], end = ics->swb_offset[RT_MIN(top, limit)];
            int size = end - start;
            if (size <= 0)
                continue;
            float *s = &c->spec[w * 128];
            int inc = 1, pos = start;
            if (t->direction[w][f]) {
                inc = -1;
                pos = end - 1;
            }
            const float *a = t->lpc[w][f];
            float state[32] = { 0 };
            for (int i = 0; i < size; i++, pos += inc) {
                float y = s[pos];
                for (int j = 0; j < order; j++)
                    y -= a[j + 1] * state[j];
                for (int j = order - 1; j > 0; j--)
                    state[j] = state[j - 1];
                state[0] = y;
                s[pos] = y;
            }
        }
    }
}

// Window, overlap-add (4.6.11.3) and write 1024 samples of one channel,
// times scale.
static void filterbank(AacDecoder *d, Channel *c, float *out, int stride, float scale)
{
    const Ics *ics = &c->ics;
    int seq = ics->window_sequence;
    const float *long_prev = c->prev_shape ? kbd_long : sine_long, *long_cur = ics->window_shape ? kbd_long : sine_long;
    const float *short_prev = c->prev_shape ? kbd_short : sine_short, *short_cur = ics->window_shape ? kbd_short : sine_short;
    float *z = d->z, *x = d->x;
    if (seq == EIGHT_SHORT) {
        memset(z, 0, sizeof(d->z));
        for (int w = 0; w < 8; w++) {
            imdct(&c->spec[w * 128], x, 128);
            const float *rise = w == 0 ? short_prev : short_cur;
            float *dst = z + 448 + 128 * w;
            for (int n = 0; n < 128; n++) {
                dst[n] += x[n] * rise[n];
                dst[128 + n] += x[128 + n] * short_cur[127 - n];
            }
        }
    } else {
        imdct(c->spec, z, 1024);
        if (seq == LONG_STOP) {
            for (int n = 0; n < 448; n++)
                z[n] = 0;
            for (int n = 0; n < 128; n++)
                z[448 + n] *= short_prev[n];
        } else {
            for (int n = 0; n < 1024; n++)
                z[n] *= long_prev[n];
        }
        if (seq == LONG_START) {
            for (int n = 0; n < 128; n++)
                z[1472 + n] *= short_cur[127 - n];
            for (int n = 1600; n < 2048; n++)
                z[n] = 0;
        } else {
            for (int n = 0; n < 1024; n++)
                z[1024 + n] *= long_cur[1023 - n];
        }
    }
    for (int n = 0; n < 1024; n++) {
        out[n * stride] = (z[n] + c->overlap[n]) * scale;
        c->overlap[n] = z[1024 + n];
    }
    c->prev_shape = ics->window_shape;
}

// ---------------------------------------------------------------------------
// Elements

static void skip_bytes(Bits *b, size_t n)
{
    bits_skip(b, n * 8);
}

// fill_element(): SBR data for the element before it (elem), else skipped.
static void read_fill(AacDecoder *d, Bits *b, int elem)
{
    int count = (int)bits_u(b, 4);
    if (count == 15)
        count += (int)bits_u(b, 8) - 1;
    if (count > 0) {
        int type = (int)bits_u(b, 4); // extension_type of extension_payload()
        if (type == EXT_SBR_DATA || type == EXT_SBR_DATA_CRC) {
            d->saw_sbr = true;
            if (elem >= 0 && elem < d->num_elem && d->sbr[elem]) {
                sbr_parse(d->sbr[elem], b, (size_t)count * 8 - 4, type == EXT_SBR_DATA_CRC);
                return;
            }
        }
        bits_skip(b, (size_t)count * 8 - 4);
    }
}

// program_config_element() (4.4.1.1): the channel configuration whose
// elements come in the same order as its front, side and back elements and
// LFEs, or 0 if none does (or it can't be read).
static int read_pce(Bits *b)
{
    bits_skip(b, 4 + 2 + 4); // element_instance_tag, object_type, sampling_frequency_index
    int front = (int)bits_u(b, 4), side = (int)bits_u(b, 4), back = (int)bits_u(b, 4);
    int lfe = (int)bits_u(b, 2), assoc = (int)bits_u(b, 3), cc = (int)bits_u(b, 4);
    if (bits_u1(b))
        bits_skip(b, 4); // mono mixdown
    if (bits_u1(b))
        bits_skip(b, 4); // stereo mixdown
    if (bits_u1(b))
        bits_skip(b, 3); // matrix mixdown
    char lay[64];
    int n = 0;
    for (int i = 0; i < front + side + back; i++) {
        lay[n++] = bits_u1(b) ? '2' : '1'; // is_cpe
        bits_skip(b, 4);
    }
    for (int i = 0; i < lfe; i++, n++)
        lay[n] = 'L';
    lay[n] = 0;
    bits_skip(b, (size_t)lfe * 4 + (size_t)assoc * 4 + (size_t)cc * 5);
    b->pos = (b->pos + 7) & ~(size_t)7; // byte_alignment relative to the block (or config) start
    int comment = (int)bits_u(b, 8);
    skip_bytes(b, (size_t)comment);
    static const char *const configs[8] = { "", "1", "2", "12", "121", "122", "122L", "1222L" };
    for (int c = 1; c < 8 && !b->overrun && !cc; c++) {
        const char *s = configs[c];
        int i = 0;
        while (s[i] && s[i] == lay[i])
            i++;
        if (!s[i] && !lay[i])
            return c;
    }
    return 0;
}

bool aac_decode(AacDecoder *d, const uint8_t *data, size_t size, float *out)
{
    Bits b;
    bits_init(&b, data, size);
    int next = 0, stride = d->out_channels, elem = 0, last = -1; // elements so far; the last SCE or CPE
    bool ok = true, decoded[8] = { false };
    for (;;) {
        int id = (int)bits_u(&b, 3);
        if (b.overrun) {
            ok = false;
            break;
        }
        if (id == ID_END)
            break;
        if (id == ID_SCE || id == ID_LFE) {
            bits_skip(&b, 4); // element_instance_tag
            if (next >= d->nch || !read_ics(d, &b, &d->ch[next], false, NULL)) {
                ok = false;
                break;
            }
            decoded[next++] = true;
            last = id == ID_SCE ? elem : -1;
            elem++;
        } else if (id == ID_CPE) {
            bits_skip(&b, 4);
            if (next + 1 >= d->nch) {
                ok = false;
                break;
            }
            Channel *l = &d->ch[next], *r = &d->ch[next + 1];
            bool common = bits_u1(&b);
            d->ms_mask_present = 0;
            if (common) {
                if (!read_ics_info(&b, &l->ics, d->cfg.sr_index)) {
                    ok = false;
                    break;
                }
                r->ics = l->ics;
                d->ms_mask_present = (int)bits_u(&b, 2);
                if (d->ms_mask_present == 3) {
                    ok = false;
                    break;
                }
                if (d->ms_mask_present == 1) {
                    for (int g = 0; g < l->ics.num_groups; g++)
                        for (int sfb = 0; sfb < l->ics.max_sfb; sfb++)
                            d->ms_used[g][sfb] = (uint8_t)bits_u1(&b);
                } else if (d->ms_mask_present == 2) { // M/S on every band
                    memset(d->ms_used, 1, sizeof(d->ms_used));
                }
            }
            if (!read_ics(d, &b, l, common, NULL) || !read_ics(d, &b, r, common, common ? l : NULL)) {
                ok = false;
                break;
            }
            if (common)
                apply_stereo(d, l, r);
            decoded[next] = decoded[next + 1] = true;
            next += 2;
            last = elem++;
        } else if (id == ID_DSE) {
            bits_skip(&b, 4);
            bool align = bits_u1(&b);
            int count = (int)bits_u(&b, 8);
            if (count == 255)
                count += (int)bits_u(&b, 8);
            if (align)
                b.pos = (b.pos + 7) & ~(size_t)7;
            skip_bytes(&b, (size_t)count);
        } else if (id == ID_PCE) { // (the layout stays the configuration's)
            read_pce(&b);
            if (b.overrun) {
                ok = false;
                break;
            }
        } else if (id == ID_FIL) {
            read_fill(d, &b, last);
            last = -1;
        } else { // coupling channel elements are not supported
            ok = false;
            break;
        }
    }
    // Full scale is 32768; louder samples are kept (not clipped), as the
    // volume control and the audio engine's mix come before the final clip.
    const float scale = 1.0f / 32768;
    for (int i = 0; i < d->nch; i++) {
        Channel *c = &d->ch[i];
        float *dst = d->num_elem ? d->time[i] : out + d->out_index[i];
        int step = d->num_elem ? 1 : stride;
        if (!ok || !decoded[i]) { // silence, and nothing carried into the next frame
            for (int n = 0; n < AAC_FRAME; n++)
                dst[n * step] = 0;
            if (!d->num_elem && d->out_channels > d->nch)
                for (int n = 0; n < AAC_FRAME; n++)
                    out[n * stride + 1] = 0;
            memset(c->overlap, 0, sizeof(c->overlap));
            continue;
        }
        if (c->tns_present)
            apply_tns(d, c);
        filterbank(d, c, dst, step, d->num_elem ? 1.0f : scale);
    }
    for (int e = 0; e < d->num_elem; e++) {
        int first = d->elem_first[e], second = first + d->elem_channels[e] - 1;
        const float *core[2] = { d->time[first], d->time[second] };
        float *dst[2] = { out + d->out_index[first], out + (d->out_channels > d->nch ? 1 : d->out_index[second]) };
        sbr_apply(d->sbr[e], core, dst, stride, scale);
    }
    return ok && next == d->nch;
}

// ---------------------------------------------------------------------------
// Configuration

static int read_object_type(Bits *b)
{
    int t = (int)bits_u(b, 5);
    return t == 31 ? 32 + (int)bits_u(b, 6) : t;
}

static int read_sr_index(Bits *b)
{
    int i = (int)bits_u(b, 4);
    if (i == 15) {
        bits_skip(b, 24); // explicit rate: not in our tables
        return -1;
    }
    return i;
}

bool aac_parse_config(const uint8_t *data, size_t size, AacConfig *out)
{
    memset(out, 0, sizeof(*out));
    Bits b;
    bits_init(&b, data, size);
    out->object_type = read_object_type(&b);
    out->sr_index = read_sr_index(&b);
    out->channel_config = (int)bits_u(&b, 4);
    if (out->object_type == 5 || out->object_type == 29) { // explicit hierarchical HE-AAC
        out->sbr = true;
        out->ps = out->object_type == 29;
        out->downsampled = read_sr_index(&b) == out->sr_index;
        out->object_type = read_object_type(&b);
    }
    if (out->object_type == 2 || out->object_type == 1 || out->object_type == 4) { // GASpecificConfig
        out->frame_960 = bits_u1(&b);
        if (bits_u1(&b))
            bits_skip(&b, 14); // coreCoderDelay
        bits_u1(&b);           // extensionFlag
        if (!out->channel_config) // the layout in a program_config_element instead
            out->channel_config = read_pce(&b);
        if (!out->sbr && bits_left(&b) >= 16 && bits_u(&b, 11) == 0x2b7) { // backward-compatible SBR signalling
            if (read_object_type(&b) == 5 && bits_u1(&b)) {
                out->sbr = true;
                out->downsampled = read_sr_index(&b) == out->sr_index;
                if (bits_left(&b) >= 12 && bits_u(&b, 11) == 0x548) // and parametric stereo's
                    out->ps = bits_u1(&b);
            }
        }
    }
    if (out->sr_index < 0 || out->sr_index > 12)
        return false;
    out->sample_rate = sample_rates[out->sr_index];
    static const uint8_t channels[8] = { 0, 1, 2, 3, 4, 5, 6, 8 };
    out->channels = out->channel_config <= 7 ? channels[out->channel_config] : 0;
    return !b.overrun || out->channels;
}

AacDecoder *aac_create(const AacConfig *cfg)
{
    if (cfg->object_type != 2 || cfg->frame_960 || cfg->channel_config < 1 || cfg->channel_config > 7
        || cfg->sr_index < 0 || cfg->sr_index > 12)
        return NULL;
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    AacDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->cfg = *cfg;
    d->nch = cfg->channels;
    d->out_channels = cfg->sbr && cfg->ps && cfg->channels == 1 ? 2 : cfg->channels;
    // Elements come as C, L R, (Ls Rs | Cs), (Lb Rb), LFE; WAVE order is
    // FL FR FC LFE BL BR SL SR.
    static const uint8_t maps[8][8] = {
        { 0 }, { 0 }, { 0, 1 }, { 2, 0, 1 }, { 2, 0, 1, 3 }, { 2, 0, 1, 3, 4 }, { 2, 0, 1, 4, 5, 3 },
        { 2, 0, 1, 6, 7, 4, 5, 3 },
    };
    memcpy(d->out_index, maps[cfg->channel_config], sizeof(d->out_index));
    d->noise_state = 0x1f2e3d4c;
    if (cfg->sbr) {
        // the elements of each configuration: 1 a single channel, 2 a pair (an LFE is upsampled like one)
        static const char *const layouts[8] = { "", "1", "2", "12", "121", "122", "1221", "12221" };
        const char *lay = layouts[cfg->channel_config];
        int first = 0;
        for (int e = 0; lay[e]; e++) {
            int n = lay[e] - '0';
            d->elem_first[e] = (uint8_t)first;
            d->elem_channels[e] = (uint8_t)n;
            if (!(d->sbr[e] = sbr_create(cfg->sample_rate * 2, n, d->out_channels > d->nch, cfg->downsampled))) {
                aac_destroy(d);
                return NULL;
            }
            first += n;
            d->num_elem = e + 1;
        }
    }
    return d;
}

int aac_frame_length(const AacDecoder *d)
{
    return d->num_elem && !d->cfg.downsampled ? SBR_FRAME : AAC_FRAME;
}

int aac_output_rate(const AacDecoder *d)
{
    return d->cfg.sample_rate * (d->num_elem && !d->cfg.downsampled ? 2 : 1);
}

int aac_output_channels(const AacDecoder *d)
{
    return d->out_channels;
}

void aac_destroy(AacDecoder *d)
{
    if (!d)
        return;
    for (int e = 0; e < 8; e++)
        if (d->sbr[e])
            sbr_destroy(d->sbr[e]);
    rt_free(d);
}

void aac_reset(AacDecoder *d)
{
    for (int i = 0; i < 8; i++) {
        memset(d->ch[i].overlap, 0, sizeof(d->ch[i].overlap));
        d->ch[i].prev_shape = 0;
    }
    for (int e = 0; e < d->num_elem; e++)
        sbr_reset(d->sbr[e]);
}

bool aac_saw_sbr(const AacDecoder *d)
{
    return d->saw_sbr;
}

bool aac_saw_ps(const AacDecoder *d)
{
    for (int e = 0; e < d->num_elem; e++)
        if (sbr_saw_ps(d->sbr[e]))
            return true;
    return false;
}
