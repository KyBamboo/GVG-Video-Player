// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// sbr.c - Spectral Band Replication. See sbr.h. Clause numbers refer to
// ISO/IEC 14496-3:2009 subpart 4 (4.6.18) unless noted.
#include "sbr.h"
#include "sbr_tables.h"
#include "ps.h"

enum { FIXFIX, FIXVAR, VARFIX, VARVAR };
enum { T_ENV15, F_ENV15, T_BAL15, F_BAL15, T_ENV30, F_ENV30, T_BAL30, F_BAL30, T_NOISE30, T_NOISEBAL30 };

#define SLOTS 32  // QMF slots per frame: numTimeSlots (16) x RATE (2)
#define HFGEN 8   // t_HFGen: slots of the last frame the HF generator reaches back to
#define HFADJ 2   // t_HFAdj
#define MAX_ENV 5
#define MAX_SLOTS (2 * (16 + 3)) // the last envelope may end 3 time slots into the next frame

typedef struct Header {
    int amp_res, start, stop, xover, freq_scale, alter, noise_bands;
    int lim_bands, lim_gains, interpol, smoothing;
} Header;

// The frequency band tables a header gives (4.6.18.3.2), as QMF subbands.
typedef struct Freq {
    int k0, k2, kx, m;
    int n_master, n[2], n_q, n_lim; // n[0] low resolution bands, n[1] high
    uint8_t master[65], table[2][65], noise[6], lim[64];
    int num_patches;
    uint8_t patch_len[6], patch_start[6];
} Freq;

typedef float Cplx[2];

typedef struct Channel {
    // This frame's data (4.4.2.8)
    int cls, num_env, num_noise, ptr, l_a, amp_res;
    int t_env[MAX_ENV + 1], t_q[3], res[MAX_ENV];
    uint8_t df_env[MAX_ENV], df_noise[2], invf[5];
    int env[MAX_ENV][64], noise[2][5]; // quantised values (balance ones doubled)
    bool harmonic_flag;
    uint8_t harmonic[64];
    float e_orig[MAX_ENV][64], q_orig[2][5];
    // From the last frame
    int env_last[64], res_last, noise_last[5];
    uint8_t invf_last[5];
    float bw[5];
    int t_end_last;       // its t_E(L_E), in its own time slots
    bool transient_end;   // its l_A was L_E: this frame's envelope 0 is a transient one
    uint8_t sine_last[64]; // the last frame's sinusoid flags, by m
    float g_last[64], q_last[64]; // the last envelope's gains (unsmoothed)
    int index_noise, index_sine;
    bool after_reset; // no last envelope or noise floor to code against yet (or a broken one: see sbr_parse)
    bool negative;    // this frame's envelope went below 0
    // The last good frame's last envelope and noise floor, held over a frame that can't be read
    float hold_e[64], hold_q[5];
    int hold_res;
    uint8_t hold_invf[5];
    // Signal
    float ana[320];        // analysis input, oldest first
    Cplx xlow[40][32];     // X_Low: slots 0-7 are the last frame's 24-31
    Cplx xh[MAX_SLOTS][64]; // X_High by SBR slot
    Cplx y[MAX_SLOTS][64];  // Y by SBR slot; slots 32 and on carry into the next frame
    Cplx y_tail[MAX_SLOTS - SLOTS][64];
    float v[1280];          // synthesis buffer, newest first (downsampled: 640)
} Channel;

struct SbrElement {
    int fs, nch;
    bool downsampled; // bands 0-31 out, at the core rate
    bool have_header, tables_ok, reset, active, coupling, saw_ps;
    bool can_hold; // the last frame was good (or held)
    Ps *ps;              // parametric stereo, for a single channel element of HE-AAC v2
    Cplx x[SLOTS + 6][64]; // the QMF signal of a frame (and 6 slots more of its low band, for PS)
    Cplx l[SLOTS][64], r[SLOTS][64];
    Header h;
    Freq f;
    int kx_last, m_last; // of the last frame, for the slots its last envelope reaches into this one
    Channel ch[2];
};

// ---------------------------------------------------------------------------
// Tables built once: code trees, QMF modulation

static int16_t trees[10][2 * 121][2];
// The QMF banks' modulation through FFTs (sizes 64 and 128):
//   analysis   W(k) = 2 sum u(n) exp(i pi (k + 0.5)(2n - 0.5) / 64)
//                   = 2 exp(-i pi (k + 0.5) / 128) sum [u(n) exp(i pi n / 64)] exp(i 2 pi k n / 64)
//   synthesis  v(n) = 1/64 Re sum X(k) exp(i pi (k + 0.5)(2n - 255) / 128)
//                   = 1/64 Re exp(i pi (n - 127.5) / 128) sum [X(k) exp(-i 2 pi k 127.5 / 128)] exp(i 2 pi k n / 128)
//   downsampled synthesis, of bands 0-31 (4.6.18.8), with the window c(2n): with the analysis above, the
//   modulation that gives back its input (as ISO's reference decoder's output has it; with 2n - 127 in
//   place of 2n - 127.5 the output comes a quarter sample early)
//              v(n) = 1/64 Re sum X(k) exp(i pi (k + 0.5)(2n - 127.5) / 64)
//                   = 1/64 Re exp(i pi (n - 63.75) / 64) sum [X(k) exp(-i 2 pi k 63.75 / 64)] exp(i 2 pi k n / 64)
static Cplx ana_pre[64], ana_post[32], syn_pre[64], syn_post[128], syn32_pre[32], syn32_post[64];
static Cplx tw64[32], tw128[64];
static uint8_t rev64[64], rev128[128];

static void build_tree(int16_t (*tree)[2], const SbrCode *c)
{
    int next = 1;
    for (int sym = 0; sym < c->size; sym++) {
        int node = 0;
        for (int b = c->bits[sym] - 1; b >= 0; b--) {
            int bit = (int)((c->code[sym] >> b) & 1);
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

static BOOL CALLBACK init_tables(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (int i = 0; i < 10; i++)
        build_tree(trees[i], &sbr_codes[i]);
    for (int n = 0; n < 64; n++) {
        ana_pre[n][0] = (float)rt_cos(RT_PI * n / 64);
        ana_pre[n][1] = (float)rt_sin(RT_PI * n / 64);
        syn_pre[n][0] = (float)rt_cos(-2 * RT_PI * n * 127.5 / 128);
        syn_pre[n][1] = (float)rt_sin(-2 * RT_PI * n * 127.5 / 128);
        syn32_post[n][0] = (float)(rt_cos(RT_PI * (n - 63.75) / 64) / 64);
        syn32_post[n][1] = (float)(rt_sin(RT_PI * (n - 63.75) / 64) / 64);
        if (n < 32) {
            syn32_pre[n][0] = (float)rt_cos(-2 * RT_PI * n * 63.75 / 64);
            syn32_pre[n][1] = (float)rt_sin(-2 * RT_PI * n * 63.75 / 64);
        }
    }
    for (int k = 0; k < 32; k++) {
        ana_post[k][0] = (float)(2 * rt_cos(-RT_PI * (k + 0.5) / 128));
        ana_post[k][1] = (float)(2 * rt_sin(-RT_PI * (k + 0.5) / 128));
    }
    for (int n = 0; n < 128; n++) {
        syn_post[n][0] = (float)(rt_cos(RT_PI * (n - 127.5) / 128) / 64);
        syn_post[n][1] = (float)(rt_sin(RT_PI * (n - 127.5) / 128) / 64);
    }
    for (int k = 0; k < 64; k++) {
        tw128[k][0] = (float)rt_cos(2 * RT_PI * k / 128);
        tw128[k][1] = (float)rt_sin(2 * RT_PI * k / 128);
        if (k < 32) {
            tw64[k][0] = (float)rt_cos(2 * RT_PI * k / 64);
            tw64[k][1] = (float)rt_sin(2 * RT_PI * k / 64);
        }
    }
    for (int i = 0; i < 128; i++) {
        int r = 0;
        for (int b = 0; b < 7; b++)
            r |= ((i >> b) & 1) << (6 - b);
        rev128[i] = (uint8_t)r;
        if (i < 64)
            rev64[i] = (uint8_t)(r >> 1);
    }
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

#ifdef SBR_PROBES // knobs for tools/aacprobe
// Replaces code table t: code and length per symbol (value + its largest
// absolute value), length 0 for none.
void sbr_probe_code(int t, const uint32_t *code, const uint8_t *bits)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    SbrCode c = { 2 * sbr_codes[t].lav + 1, sbr_codes[t].lav, code, bits };
    memset(trees[t], 0, sizeof(trees[t]));
    build_tree(trees[t], &c);
}

double sbr_probe_one = 1, sbr_probe_cap = 1e5, sbr_probe_eps = 4e-12;
#define ONE sbr_probe_one
#define CAP sbr_probe_cap
#define EPS sbr_probe_eps
#else
// ONE: the 1 of the standard's 1 + E_curr, as ISO's reference decoder has it
// (Windows' decoder has 4 there, which shows over a nearly silent core)
#define ONE 1.0
#define CAP 1e5
#define EPS 4e-12
#endif

// A value of code table t (its symbol minus the largest absolute value), or
// INT32_MIN if the bits are no codeword.
static int huff(Bits *b, int t)
{
    const int16_t (*tree)[2] = trees[t];
    int node = 0;
    for (int n = 0; n < 24; n++) {
        int v = tree[node][bits_u1(b)];
        if (v < 0)
            return -v - 1 - sbr_codes[t].lav;
        if (v == 0 || b->overrun)
            return INT32_MIN;
        node = v;
    }
    return INT32_MIN;
}

// ---------------------------------------------------------------------------
// Frequency band tables (4.6.18.3.2)

static int nint(double x)
{
    double f = (double)(int64_t)x;
    if (f > x)
        f -= 1;
    return (int)(f + (x - f >= 0.5));
}

static void sort(uint8_t *v, int n)
{
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j - 1] > v[j]; j--) {
            uint8_t t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
}

// The band widths of a logarithmic split of [a, b) into n bands, sorted.
static void log_widths(uint8_t *dk, int a, int b, int n)
{
    for (int k = 0; k < n; k++)
        dk[k] = (uint8_t)(nint(a * rt_pow((double)b / a, (double)(k + 1) / n)) - nint(a * rt_pow((double)b / a, (double)k / n)));
    sort(dk, n);
}

static bool in_list(const uint8_t *v, int n, int x)
{
    for (int i = 0; i < n; i++)
        if (v[i] == x)
            return true;
    return false;
}

static bool make_tables(const Header *h, int fs, Freq *f)
{
    memset(f, 0, sizeof(*f));
    int t = fs < 32000 ? 3000 : fs < 64000 ? 4000 : 5000;
    int start_min = (t * 128 + fs / 2) / fs, stop_min = (t * 256 + fs / 2) / fs;
    int row = fs == 16000 ? 0 : fs == 22050 ? 1 : fs == 24000 ? 2 : fs == 32000 ? 3 : fs <= 64000 ? 4 : 5;
    int k0 = start_min + sbr_start_offset[row][h->start], k2;
    if (h->stop < 14) {
        uint8_t dk[13];
        log_widths(dk, stop_min, 64, 13);
        k2 = stop_min;
        for (int i = 0; i < h->stop; i++)
            k2 += dk[i];
    } else {
        k2 = (h->stop == 14 ? 2 : 3) * k0;
    }
    if (k2 > 64)
        k2 = 64;
    if (k0 < 1 || k2 <= k0 || k2 - k0 > (fs <= 32000 ? 48 : fs == 44100 ? 35 : 32)) // (the standard's limits)
        return false;
    f->k0 = k0;
    f->k2 = k2;

    // Master table (4.6.18.3.2.1)
    int nm;
    if (h->freq_scale == 0) {
        int dk = h->alter + 1;
        nm = dk == 1 ? 2 * ((k2 - k0) / 2) : 2 * nint((k2 - k0) / 4.0);
        if (nm < 1 || nm > 64)
            return false;
        int vdk[64], diff = k2 - (k0 + nm * dk);
        for (int k = 0; k < nm; k++)
            vdk[k] = dk;
        int k = diff < 0 ? 0 : nm - 1, incr = diff < 0 ? 1 : -1;
        while (diff && k >= 0 && k < nm) { // (|diff| is at most 2: never past the bands)
            vdk[k] -= incr;
            k += incr;
            diff += incr;
        }
        f->master[0] = (uint8_t)k0;
        for (k = 0; k < nm; k++) {
            if (vdk[k] <= 0)
                return false;
            f->master[k + 1] = (uint8_t)(f->master[k] + vdk[k]);
        }
    } else {
        static const int bands_of[3] = { 12, 10, 8 };
        int bands = bands_of[h->freq_scale - 1];
        double warp = h->alter ? 1.3 : 1.0;
        bool two = (double)k2 / k0 > 2.2449;
        int k1 = two ? 2 * k0 : k2;
        int n0 = 2 * nint(bands * rt_log2((double)k1 / k0) / 2);
        if (n0 < 1 || n0 > 63)
            return false;
        uint8_t dk0[64], dk1[64];
        log_widths(dk0, k0, k1, n0);
        f->master[0] = (uint8_t)k0;
        for (int k = 0; k < n0; k++) {
            if (!dk0[k])
                return false;
            f->master[k + 1] = (uint8_t)(f->master[k] + dk0[k]);
        }
        nm = n0;
        if (two) {
            int n1 = 2 * nint(bands * rt_log2((double)k2 / k1) / (2 * warp));
            if (n1 < 1 || n0 + n1 > 64)
                return false;
            log_widths(dk1, k1, k2, n1);
            if (dk1[0] < dk0[n0 - 1]) {
                int change = RT_MIN(dk0[n0 - 1] - dk1[0], (dk1[n1 - 1] - dk1[0]) / 2);
                dk1[0] = (uint8_t)(dk1[0] + change);
                dk1[n1 - 1] = (uint8_t)(dk1[n1 - 1] - change);
                sort(dk1, n1);
            }
            for (int k = 0; k < n1; k++) {
                if (!dk1[k])
                    return false;
                f->master[n0 + k + 1] = (uint8_t)(f->master[n0 + k] + dk1[k]);
            }
            nm += n1;
        }
    }
    f->n_master = nm;
    if (h->xover >= nm)
        return false;

    // Derived tables (4.6.18.3.2.2)
    int nh = nm - h->xover, nl = nh - nh / 2;
    for (int k = 0; k <= nh; k++)
        f->table[1][k] = f->master[k + h->xover];
    f->table[0][0] = f->table[1][0];
    for (int k = 1; k <= nl; k++)
        f->table[0][k] = f->table[1][2 * k - (nh & 1)];
    f->n[0] = nl;
    f->n[1] = nh;
    f->kx = f->table[1][0];
    f->m = f->table[1][nh] - f->kx;
    if (f->kx > 32 || f->kx + f->m > 64 || f->m < 1)
        return false;
    int nq = h->noise_bands ? nint(h->noise_bands * rt_log2((double)k2 / f->kx)) : 0;
    if (nq < 1)
        nq = 1;
    if (nq > 5)
        return false;
    f->n_q = nq;
    f->noise[0] = f->table[0][0];
    for (int k = 1, i = 0; k <= nq; k++) {
        i += (nl - i) / (nq + 1 - k);
        f->noise[k] = f->table[0][i];
    }

    // Patches (4.6.18.6.3)
    int msb = k0, usb = f->kx, sb = 0, goal = (2048000 + fs / 2) / fs, k;
    if (goal < f->kx + f->m) {
        for (k = 0; f->master[k] < goal; k++)
            ;
    } else {
        k = nm;
    }
    int np = 0;
    do {
        int j, odd;
        for (;;) {
            j = k + 1;
            do {
                j--;
                sb = f->master[j];
                odd = (sb - 2 + k0) & 1;
            } while (sb > k0 - 1 + msb - odd);
            // As in Windows' decoder: while goalSb still bounds the patches, one
            // that would leave 1 to 3 bands above it is taken again without it
            int left = f->kx + f->m - sb;
            if (k == nm || left == 0 || left > 3)
                break;
            k = nm;
        }
        int len = RT_MAX(sb - usb, 0);
        if (np >= 6)
            return false;
        f->patch_len[np] = (uint8_t)len;
        f->patch_start[np] = (uint8_t)(k0 - odd - len);
        if (len > 0) {
            usb = sb;
            msb = sb;
            np++;
        } else {
            msb = f->kx;
        }
        if (f->master[k] - sb < 3)
            k = nm;
    } while (sb != f->kx + f->m);
    if (np > 1 && f->patch_len[np - 1] < 3)
        np--;
    if (np < 1 || np > 5)
        return false;
    f->num_patches = np;

    // Limiter bands (4.6.18.3.2.3)
    if (h->lim_bands == 0) {
        f->lim[0] = f->table[0][0];
        f->lim[1] = f->table[0][nl];
        f->n_lim = 1;
    } else {
        static const double lim_bands[3] = { 1.2, 2.0, 3.0 };
        // the patch borders stay; the last is the top, as in Windows' decoder,
        // also where a last patch too short to keep left bands below it
        uint8_t borders[8], lim[64];
        borders[0] = (uint8_t)f->kx;
        for (int i = 1; i < np; i++)
            borders[i] = (uint8_t)(borders[i - 1] + f->patch_len[i - 1]);
        borders[np] = (uint8_t)(f->kx + f->m);
        int n = 0;
        for (int i = 0; i <= nl; i++)
            lim[n++] = f->table[0][i];
        for (int i = 1; i < np; i++)
            lim[n++] = borders[i];
        sort(lim, n);
        int last = n - 1; // limTable(0..last)
        for (int i = 1; i <= last;) {
            double oct = rt_log2((double)lim[i] / lim[i - 1]);
            if (oct * lim_bands[h->lim_bands - 1] >= 0.49) {
                i++;
                continue;
            }
            int drop;
            if (lim[i] == lim[i - 1] || !in_list(borders, np + 1, lim[i]))
                drop = i;
            else if (!in_list(borders, np + 1, lim[i - 1]))
                drop = i - 1;
            else {
                i++;
                continue;
            }
            for (int j = drop; j < last; j++)
                lim[j] = lim[j + 1];
            last--;
        }
        memcpy(f->lim, lim, (size_t)last + 1);
        f->n_lim = last;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Bitstream (4.4.2.8)

static void read_header(Bits *b, Header *h)
{
    h->amp_res = (int)bits_u1(b);
    h->start = (int)bits_u(b, 4);
    h->stop = (int)bits_u(b, 4);
    h->xover = (int)bits_u(b, 3);
    bits_skip(b, 2); // bs_reserved
    bool extra1 = bits_u1(b), extra2 = bits_u1(b);
    h->freq_scale = 2;
    h->alter = 1;
    h->noise_bands = 2;
    if (extra1) {
        h->freq_scale = (int)bits_u(b, 2);
        h->alter = (int)bits_u1(b);
        h->noise_bands = (int)bits_u(b, 2);
    }
    h->lim_bands = 2;
    h->lim_gains = 2;
    h->interpol = 1;
    h->smoothing = 1;
    if (extra2) {
        h->lim_bands = (int)bits_u(b, 2);
        h->lim_gains = (int)bits_u(b, 2);
        h->interpol = (int)bits_u1(b);
        h->smoothing = (int)bits_u1(b);
    }
}

static int ceil_log2(int v)
{
    int n = 0;
    while ((1 << n) < v)
        n++;
    return n;
}

// sbr_grid() and the time borders it gives (4.6.18.3.3).
static bool read_grid(Bits *b, Channel *c, int amp_res)
{
    int cls = (int)bits_u(b, 2), n, var0 = 0, var1 = 0, nrel0 = 0, nrel1 = 0, rel0[4] = { 0 }, rel1[4] = { 0 };
    c->cls = cls;
    c->amp_res = amp_res;
    c->ptr = 0;
    switch (cls) {
    case FIXFIX:
        n = 1 << bits_u(b, 2);
        if (n > 4)
            return false;
        c->res[0] = (int)bits_u1(b);
        for (int l = 1; l < n; l++)
            c->res[l] = c->res[0];
        if (n == 1)
            c->amp_res = 0;
        break;
    case FIXVAR:
        var1 = (int)bits_u(b, 2);
        nrel1 = (int)bits_u(b, 2);
        for (int i = 0; i < nrel1; i++)
            rel1[i] = 2 * (int)bits_u(b, 2) + 2;
        n = nrel1 + 1;
        c->ptr = (int)bits_u(b, ceil_log2(n + 1));
        for (int l = n - 1; l >= 0; l--)
            c->res[l] = (int)bits_u1(b);
        break;
    case VARFIX:
        var0 = (int)bits_u(b, 2);
        nrel0 = (int)bits_u(b, 2);
        for (int i = 0; i < nrel0; i++)
            rel0[i] = 2 * (int)bits_u(b, 2) + 2;
        n = nrel0 + 1;
        c->ptr = (int)bits_u(b, ceil_log2(n + 1));
        for (int l = 0; l < n; l++)
            c->res[l] = (int)bits_u1(b);
        break;
    default:
        var0 = (int)bits_u(b, 2);
        var1 = (int)bits_u(b, 2);
        nrel0 = (int)bits_u(b, 2);
        nrel1 = (int)bits_u(b, 2);
        for (int i = 0; i < nrel0; i++)
            rel0[i] = 2 * (int)bits_u(b, 2) + 2;
        for (int i = 0; i < nrel1; i++)
            rel1[i] = 2 * (int)bits_u(b, 2) + 2;
        n = nrel0 + nrel1 + 1;
        if (n > MAX_ENV)
            return false;
        c->ptr = (int)bits_u(b, ceil_log2(n + 1));
        for (int l = 0; l < n; l++)
            c->res[l] = (int)bits_u1(b);
    }
    if (c->ptr > n) // (Windows' decoder takes no pointer beyond the last envelope)
        return false;
    c->num_env = n;
    c->num_noise = n > 1 ? 2 : 1;
    int lead = cls == VARFIX || cls == VARVAR ? var0 : 0, trail = 16 + (cls & 1 ? var1 : 0);
    c->t_env[0] = lead;
    c->t_env[n] = trail;
    if (cls == FIXFIX) {
        for (int l = 1; l < n; l++)
            c->t_env[l] = l * 16 / n;
    } else {
        for (int l = 1; l <= nrel0; l++)
            c->t_env[l] = c->t_env[l - 1] + rel0[l - 1];
        for (int l = n - 1; l > nrel0; l--)
            c->t_env[l] = c->t_env[l + 1] - rel1[n - 1 - l];
    }
    for (int l = 0; l < n; l++)
        if (c->t_env[l] >= c->t_env[l + 1])
            return false;
    // middle border of the noise floors, transient envelope
    int mid;
    if (cls == FIXFIX)
        mid = n / 2;
    else if (cls == VARFIX)
        mid = c->ptr == 0 ? 1 : c->ptr == 1 ? n - 1 : c->ptr - 1;
    else
        mid = c->ptr > 1 ? n + 1 - c->ptr : n - 1;
    c->t_q[0] = c->t_env[0];
    c->t_q[1] = c->num_noise > 1 ? c->t_env[mid] : c->t_env[n];
    c->t_q[2] = c->t_env[n];
    if (cls == FIXVAR || cls == VARVAR)
        c->l_a = c->ptr ? n + 1 - c->ptr : -1;
    else if (cls == VARFIX)
        c->l_a = c->ptr > 1 ? c->ptr - 1 : -1;
    else
        c->l_a = -1;
    return true;
}

static void copy_grid(Channel *d, const Channel *s)
{
    d->cls = s->cls;
    d->num_env = s->num_env;
    d->num_noise = s->num_noise;
    d->ptr = s->ptr;
    d->l_a = s->l_a;
    d->amp_res = s->amp_res;
    memcpy(d->t_env, s->t_env, sizeof(d->t_env));
    memcpy(d->t_q, s->t_q, sizeof(d->t_q));
    memcpy(d->res, s->res, sizeof(d->res));
}

static void read_dtdf(Bits *b, Channel *c)
{
    for (int l = 0; l < RT_MIN(c->num_env, MAX_ENV); l++)
        c->df_env[l] = (uint8_t)bits_u1(b);
    for (int l = 0; l < RT_MIN(c->num_noise, 2); l++)
        c->df_noise[l] = (uint8_t)bits_u1(b);
}

// sbr_envelope(): the values of each envelope, delta coded across frequency
// or from the envelope before (4.6.18.3.4); balance values are doubled.
static bool read_envelope(const SbrElement *e, Bits *b, Channel *c, bool balance)
{
    const Freq *f = &e->f;
    int t, fr, bits, delta = balance ? 2 : 1;
    if (balance) {
        t = c->amp_res ? T_BAL30 : T_BAL15;
        fr = c->amp_res ? F_BAL30 : F_BAL15;
        bits = c->amp_res ? 5 : 6;
    } else {
        t = c->amp_res ? T_ENV30 : T_ENV15;
        fr = c->amp_res ? F_ENV30 : F_ENV15;
        bits = c->amp_res ? 6 : 7;
    }
    const int *prev = c->env_last;
    int prev_res = c->res_last;
    for (int l = 0; l < c->num_env; l++) {
        int r = c->res[l], n = f->n[r];
        int *cur = c->env[l];
        if (!c->df_env[l]) {
            cur[0] = delta * (int)bits_u(b, bits);
            for (int k = 1; k < n; k++) {
                int v = huff(b, fr);
                if (v == INT32_MIN)
                    return false;
                cur[k] = cur[k - 1] + delta * v;
            }
        } else {
            for (int k = 0; k < n; k++) {
                int v = huff(b, t), g = k;
                if (v == INT32_MIN)
                    return false;
                if (r != prev_res) { // the band of the other resolution holding this band's start
                    int start = f->table[r][k];
                    const uint8_t *o = f->table[prev_res];
                    for (g = 0; g + 1 < f->n[prev_res] && o[g + 1] <= start; g++)
                        ;
                }
                cur[k] = prev[g] + delta * v;
            }
        }
        // (Windows' decoder drops SBR for a level above 70 1.5 dB steps; one
        // below 0 it takes as a broken chain of time deltas: see sbr_parse)
        for (int k = 0; k < n; k++) {
            if (cur[k] < 0 && !balance) {
                c->negative = true;
                return false;
            }
            if (cur[k] < 0 || cur[k] > (balance ? 127 : c->amp_res ? 35 : 70))
                return false;
        }
        prev = cur;
        prev_res = r;
    }
    return true;
}

static bool read_noise(const SbrElement *e, Bits *b, Channel *c, bool balance)
{
    int nq = e->f.n_q, delta = balance ? 2 : 1;
    int t = balance ? T_NOISEBAL30 : T_NOISE30, fr = balance ? F_BAL30 : F_ENV30;
    const int *prev = c->noise_last;
    for (int l = 0; l < c->num_noise; l++) {
        int *cur = c->noise[l];
        if (!c->df_noise[l]) {
            cur[0] = delta * (int)bits_u(b, 5);
            for (int k = 1; k < nq; k++) {
                int v = huff(b, fr);
                if (v == INT32_MIN)
                    return false;
                cur[k] = cur[k - 1] + delta * v;
            }
        } else {
            for (int k = 0; k < nq; k++) {
                int v = huff(b, t);
                if (v == INT32_MIN)
                    return false;
                cur[k] = prev[k] + delta * v;
            }
        }
        // Windows' decoder (and ISO's) keep a noise floor within 0..35, the
        // next frame's time deltas stepping from the value kept (frequency
        // deltas sum before it)
        for (int k = 0; k < nq; k++) {
            if (balance && (cur[k] < 0 || cur[k] > 62))
                return false;
            if (!balance)
                cur[k] = RT_CLAMP(cur[k], 0, 35);
        }
        prev = cur;
    }
    return true;
}

static void read_harmonics(const SbrElement *e, Bits *b, Channel *c)
{
    c->harmonic_flag = bits_u1(b);
    if (c->harmonic_flag)
        for (int k = 0; k < e->f.n[1]; k++)
            c->harmonic[k] = (uint8_t)bits_u1(b);
}

// bs_extended_data: parametric stereo (for a single channel element with
// it); anything else is skipped.
static void read_extended(SbrElement *e, Bits *b)
{
    if (!bits_u1(b))
        return;
    int count = (int)bits_u(b, 4);
    if (count == 15)
        count += (int)bits_u(b, 8);
    size_t end = b->pos + (size_t)count * 8;
    bool done = false;
    while (end - b->pos > 7 && !b->overrun) {
        int id = (int)bits_u(b, 2); // bs_extension_id
        if (id != 2 || done)        // EXTENSION_ID_PS, once a frame
            break;
        e->saw_ps = true;
        if (!e->ps)
            break;
        int used = ps_parse(e->ps, b, (int)(end - b->pos));
        if (used < 0)
            break;
        done = true;
    }
    b->pos = end;
}

// Envelope and noise values to energies (4.6.18.3.5).
static void dequantise(SbrElement *e)
{
    Channel *c0 = &e->ch[0], *c1 = &e->ch[1];
    int nq = e->f.n_q;
    if (e->coupling) {
        double a = c0->amp_res ? 1 : 2;
        int pan = c0->amp_res ? 12 : 24;
        for (int l = 0; l < c0->num_env; l++) {
            for (int k = 0; k < e->f.n[c0->res[l]]; k++) {
                double r = rt_exp2((pan - c1->env[l][k]) / a), left = 64 * rt_exp2(c0->env[l][k] / a + 1) / (1 + r);
                c0->e_orig[l][k] = (float)left;
                c1->e_orig[l][k] = (float)(left * r);
            }
        }
        for (int l = 0; l < c0->num_noise; l++) {
            for (int k = 0; k < nq; k++) {
                double r = rt_exp2(12 - c1->noise[l][k]), left = rt_exp2(6 - c0->noise[l][k] + 1) / (1 + r);
                c0->q_orig[l][k] = (float)left;
                c1->q_orig[l][k] = (float)(left * r);
            }
        }
        return;
    }
    for (int i = 0; i < e->nch; i++) {
        Channel *c = &e->ch[i];
        double a = c->amp_res ? 1 : 2;
        for (int l = 0; l < c->num_env; l++)
            for (int k = 0; k < e->f.n[c->res[l]]; k++)
                c->e_orig[l][k] = (float)(64 * rt_exp2(c->env[l][k] / a));
        for (int l = 0; l < c->num_noise; l++)
            for (int k = 0; k < nq; k++)
                c->q_orig[l][k] = (float)rt_exp2(6 - c->noise[l][k]);
    }
}

// The last envelope and noise floor of a frame, for the next one's time
// deltas, and to hold over a frame that can't be read.
static void keep_last(Channel *c)
{
    memcpy(c->env_last, c->env[c->num_env - 1], sizeof(c->env_last));
    c->res_last = c->res[c->num_env - 1];
    memcpy(c->noise_last, c->noise[c->num_noise - 1], sizeof(c->noise_last));
    memcpy(c->hold_e, c->e_orig[c->num_env - 1], sizeof(c->hold_e));
    memcpy(c->hold_q, c->q_orig[c->num_noise - 1], sizeof(c->hold_q));
    c->hold_res = c->res_last;
    memcpy(c->hold_invf, c->invf, sizeof(c->hold_invf));
}

// A frame that can't be read (as Windows' decoder does): one envelope from
// where the last one ended to the frame's end, at the last good envelope 3 dB
// down for each such frame in a row, the noise floor as it was, no sinusoids.
// Windows' held envelope stops fading at about level 1 (1.5 dB steps), and
// one below it is raised to it (a fit, to 40-70 dB: its exact form is open).
static void hold(Channel *c)
{
    for (int k = 0; k < 64; k++)
        c->hold_e[k] = RT_MAX(c->hold_e[k] * 0.5f, 90.51f);
    c->cls = FIXFIX;
    c->num_env = c->num_noise = 1;
    c->t_env[0] = c->t_q[0] = RT_CLAMP(c->t_end_last - 16, 0, 15);
    c->t_env[1] = c->t_q[1] = c->t_q[2] = 16;
    c->res[0] = c->hold_res;
    c->l_a = -1;
    memcpy(c->e_orig[0], c->hold_e, sizeof(c->hold_e));
    memcpy(c->q_orig[0], c->hold_q, sizeof(c->hold_q));
    c->harmonic_flag = false;
    memcpy(c->invf, c->hold_invf, sizeof(c->invf));
}

static bool read_sce(SbrElement *e, Bits *b)
{
    Channel *c = &e->ch[0];
    if (bits_u1(b)) // bs_data_extra
        bits_skip(b, 4);
    if (!read_grid(b, c, e->h.amp_res))
        return false;
    read_dtdf(b, c);
    for (int k = 0; k < RT_MIN(e->f.n_q, 5); k++)
        c->invf[k] = (uint8_t)bits_u(b, 2);
    if (!read_envelope(e, b, c, false) || !read_noise(e, b, c, false))
        return false;
    read_harmonics(e, b, c);
    read_extended(e, b);
    return !b->overrun;
}

static bool read_cpe(SbrElement *e, Bits *b)
{
    Channel *c0 = &e->ch[0], *c1 = &e->ch[1];
    if (bits_u1(b))
        bits_skip(b, 8);
    e->coupling = bits_u1(b);
    if (e->coupling) {
        if (!read_grid(b, c0, e->h.amp_res))
            return false;
        copy_grid(c1, c0);
        read_dtdf(b, c0);
        read_dtdf(b, c1);
        for (int k = 0; k < RT_MIN(e->f.n_q, 5); k++)
            c1->invf[k] = c0->invf[k] = (uint8_t)bits_u(b, 2);
        if (!read_envelope(e, b, c0, false) || !read_noise(e, b, c0, false) || !read_envelope(e, b, c1, true)
            || !read_noise(e, b, c1, true))
            return false;
    } else {
        if (!read_grid(b, c0, e->h.amp_res) || !read_grid(b, c1, e->h.amp_res))
            return false;
        read_dtdf(b, c0);
        read_dtdf(b, c1);
        for (int k = 0; k < RT_MIN(e->f.n_q, 5); k++)
            c0->invf[k] = (uint8_t)bits_u(b, 2);
        for (int k = 0; k < RT_MIN(e->f.n_q, 5); k++)
            c1->invf[k] = (uint8_t)bits_u(b, 2);
        if (!read_envelope(e, b, c0, false) || !read_envelope(e, b, c1, false) || !read_noise(e, b, c0, false)
            || !read_noise(e, b, c1, false))
            return false;
    }
    read_harmonics(e, b, c0);
    read_harmonics(e, b, c1);
    read_extended(e, b);
    return !b->overrun;
}

static bool same_tables(const Header *a, const Header *b)
{
    return a->start == b->start && a->stop == b->stop && a->freq_scale == b->freq_scale && a->alter == b->alter
        && a->xover == b->xover && a->noise_bands == b->noise_bands;
}

bool sbr_parse(SbrElement *e, Bits *b, size_t bits, bool crc)
{
    size_t end = b->pos + bits;
    e->active = false;
    if (crc)
        bits_skip(b, 10); // bs_sbr_crc_bits: not checked
    if (bits_u1(b)) {     // bs_header_flag
        Header h;
        read_header(b, &h);
        if (!e->have_header || !same_tables(&h, &e->h) || !e->tables_ok) {
            e->tables_ok = make_tables(&h, e->fs, &e->f);
            e->reset = true;
        }
        e->h = h;
        e->have_header = true;
    }
    e->ch[0].negative = e->ch[1].negative = false;
    bool ok = e->have_header && e->tables_ok && (e->nch == 1 ? read_sce(e, b) : read_cpe(e, b));
    if (b->pos > end || b->overrun)
        ok = false;
    b->pos = end;
    b->overrun = end > b->size * 8;
    // An envelope below 0 breaks the chain of time deltas, as in Windows'
    // decoder: that frame and those after it are held until both channels'
    // first envelope and noise floor are coded in frequency again (as after a
    // reset, where without a good frame before them there's no SBR)
    bool broken = e->ch[0].negative || e->ch[1].negative;
    if (ok) {
        dequantise(e);
        bool lost = false;
        for (int i = 0; i < e->nch; i++) {
            Channel *c = &e->ch[i];
            c->after_reset = c->after_reset && (c->df_env[0] || c->df_noise[0]);
            lost |= c->after_reset;
        }
        ok = !lost;
        if (!lost || !e->can_hold)
            for (int i = 0; i < e->nch; i++)
                keep_last(&e->ch[i]);
    }
    if (!ok && e->can_hold && e->have_header && e->tables_ok && !e->reset) {
        for (int i = 0; i < e->nch; i++) {
            e->ch[i].after_reset |= broken;
            hold(&e->ch[i]);
        }
        e->active = true;
        return false;
    }
    e->active = e->can_hold = ok;
    return ok;
}

// ---------------------------------------------------------------------------
// QMF banks (4.6.18.4)

// In-place sum x(n) exp(i 2 pi k n / N) of N = 64 or 128 complex values, radix 2.
static void fft_inv(Cplx *x, int n)
{
    const uint8_t *rev = n == 64 ? rev64 : rev128;
    const Cplx *tw = n == 64 ? tw64 : tw128;
    for (int i = 0; i < n; i++) {
        int j = rev[i];
        if (j > i) {
            float t0 = x[i][0], t1 = x[i][1];
            x[i][0] = x[j][0];
            x[i][1] = x[j][1];
            x[j][0] = t0;
            x[j][1] = t1;
        }
    }
    for (int size = 2; size <= n; size *= 2) {
        int half = size / 2, step = n / size;
        for (int s = 0; s < n; s += size) {
            for (int k = 0; k < half; k++) {
                float wr = tw[k * step][0], wi = tw[k * step][1];
                float *a = x[s + k], *b = x[s + k + half];
                float tr = b[0] * wr - b[1] * wi, ti = b[0] * wi + b[1] * wr;
                b[0] = a[0] - tr;
                b[1] = a[1] - ti;
                a[0] += tr;
                a[1] += ti;
            }
        }
    }
}

// 32 new slots of X_Low (from slot 8 on) from 1024 core samples.
static void analysis(Channel *c, const float *in)
{
    float z[320], u[64];
    Cplx a[64];
    for (int l = 0; l < SLOTS; l++) {
        memmove(c->ana, c->ana + 32, (320 - 32) * sizeof(float));
        memcpy(c->ana + 288, in + 32 * l, 32 * sizeof(float));
        for (int n = 0; n < 320; n++) // x(n) is the n-th newest sample
            z[n] = c->ana[319 - n] * sbr_window[2 * n];
        for (int n = 0; n < 64; n++)
            u[n] = z[n] + z[n + 64] + z[n + 128] + z[n + 192] + z[n + 256];
        for (int n = 0; n < 64; n++) {
            a[n][0] = u[n] * ana_pre[n][0];
            a[n][1] = u[n] * ana_pre[n][1];
        }
        fft_inv(a, 64);
        for (int k = 0; k < 32; k++) {
            c->xlow[HFGEN + l][k][0] = a[k][0] * ana_post[k][0] - a[k][1] * ana_post[k][1];
            c->xlow[HFGEN + l][k][1] = a[k][0] * ana_post[k][1] + a[k][1] * ana_post[k][0];
        }
    }
}

// 64 output samples from one slot of 64 subbands.
static void synthesis(Channel *c, const Cplx *x, float *out, int stride, float scale)
{
    memmove(c->v + 128, c->v, (1280 - 128) * sizeof(float));
    Cplx z[128];
    for (int k = 0; k < 64; k++) {
        z[k][0] = x[k][0] * syn_pre[k][0] - x[k][1] * syn_pre[k][1];
        z[k][1] = x[k][0] * syn_pre[k][1] + x[k][1] * syn_pre[k][0];
    }
    memset(z + 64, 0, 64 * sizeof(Cplx));
    fft_inv(z, 128);
    for (int n = 0; n < 128; n++)
        c->v[n] = z[n][0] * syn_post[n][0] - z[n][1] * syn_post[n][1];
    for (int n = 0; n < 64; n++) {
        float s = 0;
        for (int i = 0; i < 5; i++)
            s += c->v[256 * i + n] * sbr_window[128 * i + n] + c->v[256 * i + 192 + n] * sbr_window[128 * i + 64 + n];
        out[n * stride] = s * scale;
    }
}

// 32 output samples from bands 0-31 of one slot (downsampled SBR).
static void synthesis32(Channel *c, const Cplx *x, float *out, int stride, float scale)
{
    memmove(c->v + 64, c->v, (640 - 64) * sizeof(float));
    Cplx z[64];
    for (int k = 0; k < 32; k++) {
        z[k][0] = x[k][0] * syn32_pre[k][0] - x[k][1] * syn32_pre[k][1];
        z[k][1] = x[k][0] * syn32_pre[k][1] + x[k][1] * syn32_pre[k][0];
    }
    memset(z + 32, 0, 32 * sizeof(Cplx));
    fft_inv(z, 64);
    for (int n = 0; n < 64; n++)
        c->v[n] = z[n][0] * syn32_post[n][0] - z[n][1] * syn32_post[n][1];
    for (int n = 0; n < 32; n++) {
        float s = 0;
        for (int i = 0; i < 5; i++)
            s += c->v[128 * i + n] * sbr_window[128 * i + 2 * n] + c->v[128 * i + 96 + n] * sbr_window[128 * i + 64 + 2 * n];
        out[n * stride] = s * scale;
    }
}

// ---------------------------------------------------------------------------
// HF generation (4.6.18.6)

// Chirp factors per noise band from the inverse filtering modes.
static void chirp(const SbrElement *e, Channel *c)
{
    static const float bw_of[4] = { 0.0f, 0.75f, 0.9f, 0.98f };
    for (int i = 0; i < e->f.n_q; i++) {
        float bw = c->invf[i] + c->invf_last[i] == 1 ? 0.6f : bw_of[c->invf[i]];
        bw = bw < c->bw[i] ? 0.75f * bw + 0.25f * c->bw[i] : 0.90625f * bw + 0.09375f * c->bw[i];
        c->bw[i] = bw < 0.015625f ? 0 : bw > 0.99609375f ? 0.99609375f : bw;
        c->invf_last[i] = c->invf[i];
    }
}

// Second order linear prediction of low subband p by the covariance method.
static void predict(const Channel *c, int p, double a0[2], double a1[2])
{
    double phi[3][3][2] = { { { 0 } } }; // phi[i][j] = sum x(n - i) x*(n - j), x(n) = X_Low(p, n + 2)
    for (int i = 0; i < 3; i++) {
        for (int j = i == 0 ? 1 : i; j < 3; j++) {
            double re = 0, im = 0;
            for (int n = 0; n < SLOTS + 6; n++) {
                const float *u = c->xlow[n + 2 - i][p], *w = c->xlow[n + 2 - j][p];
                re += (double)u[0] * w[0] + (double)u[1] * w[1];
                im += (double)u[1] * w[0] - (double)u[0] * w[1];
            }
            phi[i][j][0] = re;
            phi[i][j][1] = im;
        }
    }
    double d = phi[2][2][0] * phi[1][1][0] - (phi[1][2][0] * phi[1][2][0] + phi[1][2][1] * phi[1][2][1]) / (1 + 1e-6);
    a1[0] = a1[1] = a0[0] = a0[1] = 0;
    if (d != 0) { // (phi01 phi12 - phi02 phi11) / d
        a1[0] = (phi[0][1][0] * phi[1][2][0] - phi[0][1][1] * phi[1][2][1] - phi[0][2][0] * phi[1][1][0]) / d;
        a1[1] = (phi[0][1][0] * phi[1][2][1] + phi[0][1][1] * phi[1][2][0] - phi[0][2][1] * phi[1][1][0]) / d;
    }
    if (phi[1][1][0] != 0) { // -(phi01 + a1 phi12*) / phi11
        a0[0] = -(phi[0][1][0] + a1[0] * phi[1][2][0] + a1[1] * phi[1][2][1]) / phi[1][1][0];
        a0[1] = -(phi[0][1][1] + a1[1] * phi[1][2][0] - a1[0] * phi[1][2][1]) / phi[1][1][0];
    }
    if (a0[0] * a0[0] + a0[1] * a0[1] >= 16 || a1[0] * a1[0] + a1[1] * a1[1] >= 16)
        a1[0] = a1[1] = a0[0] = a0[1] = 0;
}

static void hf_generate(const SbrElement *e, Channel *c)
{
    const Freq *f = &e->f;
    int i0 = 2 * c->t_env[0], i1 = 2 * c->t_env[c->num_env];
    for (int i = i0; i < i1; i++)
        memset(c->xh[i], 0, sizeof(c->xh[i]));
    int k = f->kx;
    for (int j = 0; j < f->num_patches; j++) {
        for (int x = 0; x < f->patch_len[j]; x++, k++) {
            int p = f->patch_start[j] + x, g = 0;
            while (g + 1 < f->n_q && f->noise[g + 1] <= k)
                g++;
            double a0[2], a1[2], bw = c->bw[g];
            predict(c, p, a0, a1);
            float b0r = (float)(bw * a0[0]), b0i = (float)(bw * a0[1]);
            float b1r = (float)(bw * bw * a1[0]), b1i = (float)(bw * bw * a1[1]);
            for (int i = i0; i < i1; i++) {
                const float *x0 = c->xlow[i + 2][p], *xm1 = c->xlow[i + 1][p], *xm2 = c->xlow[i][p];
                c->xh[i][k][0] = x0[0] + b0r * xm1[0] - b0i * xm1[1] + b1r * xm2[0] - b1i * xm2[1];
                c->xh[i][k][1] = x0[1] + b0r * xm1[1] + b0i * xm1[0] + b1r * xm2[1] + b1i * xm2[0];
            }
        }
    }
}

// ---------------------------------------------------------------------------
// HF adjustment (4.6.18.7)

static void hf_adjust(SbrElement *e, Channel *c)
{
    static const float lim_gain[4] = { 0.70795f, 1.0f, 1.41254f, 1e10f };
    static const float smooth[5] = { 0.33333333333333f, 0.30150283239582f, 0.21816949906249f, 0.11516383427084f,
                                     0.03183050093751f };
    const Freq *f = &e->f;
    const double eps = EPS;
    int kx = f->kx, M = f->m, L = c->num_env;
    int ea0 = c->transient_end ? 0 : -1, ea1 = c->l_a;
    float e_orig[MAX_ENV][64], q_map[MAX_ENV][64], e_curr[MAX_ENV][64];
    float gain[MAX_ENV][64], qm[MAX_ENV][64], sm[MAX_ENV][64];
    uint8_t s_index[MAX_ENV][64], s_map[MAX_ENV][64];
    if (L < 1 || L > MAX_ENV)
        return;
    if (e->reset) { // (new tables: the noise and sinusoid sequences start again, as in ISO's and Windows' decoders)
        memset(c->sine_last, 0, sizeof(c->sine_last));
        c->index_noise = c->index_sine = 0;
    }

    // Mapping to subbands (4.6.18.7.2) and the energies there now (4.6.18.7.3)
    for (int l = 0; l < L; l++) {
        int r = c->res[l];
        const uint8_t *t = f->table[r];
        for (int i = 0; i < f->n[r]; i++)
            for (int k = t[i]; k < t[i + 1]; k++)
                e_orig[l][k - kx] = c->e_orig[l][i];
        int nf = c->num_noise > 1 && c->t_env[l] >= c->t_q[1];
        for (int i = 0; i < f->n_q; i++)
            for (int k = f->noise[i]; k < f->noise[i + 1]; k++)
                q_map[l][k - kx] = c->q_orig[nf][i];
        memset(s_index[l], 0, sizeof(s_index[l]));
        if (c->harmonic_flag) {
            for (int i = 0; i < f->n[1]; i++) {
                int mid = ((f->table[1][i] + f->table[1][i + 1]) >> 1) - kx;
                s_index[l][mid] = (uint8_t)(c->harmonic[i] && (l >= ea1 || c->sine_last[mid]));
            }
        }
        for (int i = 0; i < f->n[r]; i++) {
            uint8_t any = 0;
            for (int k = t[i]; k < t[i + 1]; k++)
                any |= s_index[l][k - kx];
            for (int k = t[i]; k < t[i + 1]; k++)
                s_map[l][k - kx] = any;
        }
        int i0 = 2 * c->t_env[l], i1 = 2 * c->t_env[l + 1];
        if (e->h.interpol) {
            for (int m = 0; m < M; m++) {
                double s = 0;
                for (int i = i0; i < i1; i++)
                    s += (double)c->xh[i][m + kx][0] * c->xh[i][m + kx][0] + (double)c->xh[i][m + kx][1] * c->xh[i][m + kx][1];
                e_curr[l][m] = (float)(s / (i1 - i0));
            }
        } else {
            for (int i = 0; i < f->n[r]; i++) {
                double s = 0;
                for (int k = t[i]; k < t[i + 1]; k++)
                    for (int j = i0; j < i1; j++)
                        s += (double)c->xh[j][k][0] * c->xh[j][k][0] + (double)c->xh[j][k][1] * c->xh[j][k][1];
                s /= (double)(i1 - i0) * (t[i + 1] - t[i]);
                for (int k = t[i]; k < t[i + 1]; k++)
                    e_curr[l][k - kx] = (float)s;
            }
        }
    }
    // A sinusoid flagged in the last frame goes on from this frame's start, as in Windows' decoder, even where that
    // frame's transient kept it from starting there (the spec goes by the last envelope's S_IndexMapped).
    memset(c->sine_last, 0, sizeof(c->sine_last));
    if (c->harmonic_flag)
        for (int i = 0; i < f->n[1]; i++)
            c->sine_last[((f->table[1][i] + f->table[1][i + 1]) >> 1) - kx] = c->harmonic[i];

    // Gains (4.6.18.7.4), then limited per limiter band and boosted back
    for (int l = 0; l < L; l++) {
        bool noisy = l != ea0 && l != ea1;
        for (int m = 0; m < M; m++) {
            double eo = e_orig[l][m], q = q_map[l][m], ec = e_curr[l][m], tmp = eo / (1 + q);
            qm[l][m] = (float)rt_sqrt(tmp * q);
            sm[l][m] = (float)rt_sqrt(tmp * s_index[l][m]);
            gain[l][m] = (float)(s_map[l][m] ? rt_sqrt(eo * q / ((ONE + ec) * (1 + q)))
                                             : rt_sqrt(eo / ((ONE + ec) * (1 + (noisy ? q : 0)))));
        }
        for (int j = 0; j < f->n_lim; j++) {
            int lo = f->lim[j] - kx, hi = f->lim[j + 1] - kx;
            double so = 0, sc = 0;
            for (int m = lo; m < hi; m++) {
                so += e_orig[l][m];
                sc += e_curr[l][m];
            }
            double gmax = lim_gain[e->h.lim_gains] * rt_sqrt((eps + so) / (eps + sc));
            if (gmax > CAP)
                gmax = CAP;
            double out = 0;
            for (int m = lo; m < hi; m++) {
                if (gain[l][m] > gmax) {
                    qm[l][m] = (float)(qm[l][m] * gmax / gain[l][m]);
                    gain[l][m] = (float)gmax;
                }
                out += (double)e_curr[l][m] * gain[l][m] * gain[l][m] + (double)sm[l][m] * sm[l][m]
                     + (noisy && !sm[l][m] ? (double)qm[l][m] * qm[l][m] : 0);
            }
            double boost = rt_sqrt((eps + so) / (eps + out));
            if (boost > 1.584893192)
                boost = 1.584893192;
            for (int m = lo; m < hi; m++) {
                gain[l][m] = (float)(gain[l][m] * boost);
                qm[l][m] = (float)(qm[l][m] * boost);
                sm[l][m] = (float)(sm[l][m] * boost);
            }
        }
    }

    // Assembly (4.6.18.7.5): smoothed gains, noise floor, sinusoids. The smoothing filter's taps before an
    // envelope's first slot take the last envelope's gains, as in Windows' decoder (the spec's filter over the
    // last 4 slots differs only after an envelope shorter than 4 slots).
    bool smoothing = !e->h.smoothing;
    if (e->reset) {
        memcpy(c->g_last, gain[0], sizeof(c->g_last));
        memcpy(c->q_last, qm[0], sizeof(c->q_last));
    }
    for (int l = 0; l < L; l++) {
        bool noisy = l != ea0 && l != ea1;
        for (int i = 2 * c->t_env[l]; i < 2 * c->t_env[l + 1]; i++) {
            float gf[64], qf[64];
            int into = i - 2 * c->t_env[l];
            if (smoothing && noisy && into < 4) {
                for (int m = 0; m < M; m++) {
                    float g = 0, q = 0;
                    for (int j = 0; j <= 4; j++) {
                        g += (j <= into ? gain[l][m] : c->g_last[m]) * smooth[j];
                        q += (j <= into ? qm[l][m] : c->q_last[m]) * smooth[j];
                    }
                    gf[m] = g;
                    qf[m] = q;
                }
            } else {
                memcpy(gf, gain[l], sizeof(gf));
                memcpy(qf, qm[l], sizeof(qf));
            }
            static const float phi_re[4] = { 1, 0, -1, 0 }, phi_im[4] = { 0, 1, 0, -1 };
            float pr = phi_re[c->index_sine], pi = phi_im[c->index_sine];
            for (int m = 0; m < M; m++) {
                const float *x = c->xh[i][m + kx];
                float *y = c->y[i][m + kx];
                y[0] = gf[m] * x[0];
                y[1] = gf[m] * x[1];
                if (sm[l][m]) {
                    y[0] += sm[l][m] * pr;
                    y[1] += sm[l][m] * ((m + kx) & 1 ? -pi : pi);
                } else if (noisy) {
                    int n = (c->index_noise + m + 1) & 511;
                    y[0] += qf[m] * sbr_noise[n][0];
                    y[1] += qf[m] * sbr_noise[n][1];
                }
            }
            c->index_noise = (c->index_noise + M) & 511;
            c->index_sine = (c->index_sine + 1) & 3;
        }
        memcpy(c->g_last, gain[l], sizeof(c->g_last));
        memcpy(c->q_last, qm[l], sizeof(c->q_last));
    }
}

// ---------------------------------------------------------------------------
// Frames

void sbr_apply(SbrElement *e, const float *const *core, float *const *out, int stride, float scale)
{
    const Freq *f = &e->f;
    bool active = e->active && e->tables_ok;
    int kx = e->tables_ok ? f->kx : 32, M = active ? f->m : 0;
    for (int i = 0; i < e->nch; i++) {
        Channel *c = &e->ch[i];
        analysis(c, core[i]);
        // Nothing above kx, as from the reference decoders' analysis (which
        // only those bands need): the next frame's first slots, from this
        // frame's core, show it where kx moves up
        for (int l = HFGEN; l < HFGEN + SLOTS; l++)
            memset(c->xlow[l][kx], 0, (size_t)(32 - kx) * sizeof(Cplx));
        int i_temp = RT_MAX(2 * c->t_end_last - SLOTS, 0);
        for (int l = 0; l < MAX_SLOTS; l++)
            memset(c->y[l], 0, sizeof(c->y[l]));
        if (active) {
            chirp(e, c);
            hf_generate(e, c);
            hf_adjust(e, c);
            c->transient_end = c->l_a == c->num_env;
        } else {
            c->transient_end = false;
        }
        // X (4.6.18.8): the low band, then the adjusted high band (the last
        // frame's where its last envelope reaches into this one)
        memset(e->x, 0, sizeof(e->x));
        for (int l = 0; l < SLOTS + 6; l++) {
            bool tail = l < i_temp;
            int lo = tail ? e->kx_last : kx, hi = tail ? e->kx_last + e->m_last : kx + M;
            for (int k = 0; k < lo; k++) {
                e->x[l][k][0] = c->xlow[l + HFADJ][k][0];
                e->x[l][k][1] = c->xlow[l + HFADJ][k][1];
            }
            for (int k = lo; k < hi && l < SLOTS; k++) {
                const float *y = tail ? c->y_tail[l][k] : c->y[l][k];
                e->x[l][k][0] = y[0];
                e->x[l][k][1] = y[1];
            }
        }
        void (*synth)(Channel *, const Cplx *, float *, int, float) = e->downsampled ? synthesis32 : synthesis;
        int step = (e->downsampled ? 32 : 64) * stride;
        if (e->ps) { // two channels from one: left through this channel's synthesis, right through the other's
            ps_apply(e->ps, (const PsCplx (*)[64])e->x, e->l, e->r);
            for (int l = 0; l < SLOTS; l++) {
                synth(c, (const Cplx *)e->l[l], out[0] + l * step, stride, scale);
                synth(&e->ch[1], (const Cplx *)e->r[l], out[1] + l * step, stride, scale);
            }
        } else {
            for (int l = 0; l < SLOTS; l++)
                synth(c, (const Cplx *)e->x[l], out[i] + l * step, stride, scale);
        }
        memcpy(c->xlow, c->xlow[SLOTS], sizeof(c->xlow[0]) * HFGEN);
        memcpy(c->y_tail, c->y[SLOTS], sizeof(c->y_tail));
        c->t_end_last = active ? c->t_env[c->num_env] : 16;
    }
    e->kx_last = kx;
    e->m_last = M;
    e->active = false;
    e->reset = false;
}

SbrElement *sbr_create(int rate, int channels, bool ps, bool downsampled)
{
    if (channels < 1 || channels > 2 || rate < 16000 || rate > 96000)
        return NULL;
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    SbrElement *e = rt_alloc(sizeof(*e));
    if (!e)
        return NULL;
    memset(e, 0, sizeof(*e));
    e->fs = rate;
    e->nch = channels;
    e->downsampled = downsampled;
    if (ps && channels == 1 && !(e->ps = ps_create())) {
        rt_free(e);
        return NULL;
    }
    sbr_reset(e);
    e->reset = false;
    return e;
}

void sbr_destroy(SbrElement *e)
{
    if (e && e->ps)
        ps_destroy(e->ps);
    rt_free(e);
}

// The header and its tables are kept (a stream sends them only now and
// then); everything else starts afresh.
void sbr_reset(SbrElement *e)
{
    memset(e->ch, 0, sizeof(e->ch));
    e->kx_last = e->tables_ok ? e->f.kx : 32;
    e->m_last = 0;
    e->active = e->coupling = e->can_hold = false;
    e->reset = true;
    for (int i = 0; i < 2; i++) {
        e->ch[i].t_end_last = 16;
        e->ch[i].after_reset = true;
    }
    if (e->ps)
        ps_reset(e->ps);
}

bool sbr_saw_ps(const SbrElement *e)
{
    return e->saw_ps;
}
