// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ps.c - Parametric stereo, baseline (as the HE-AAC v2 profile has it, and
// Windows' decoder): processing in 20 bands (34-band parameters mapped to
// them), the phase parameters (IPD/OPD) skipped. See ps.h. Clause numbers
// refer to ISO/IEC 14496-3:2009 (8.6.4 unless noted).
#include "ps.h"
#include "ps_tables.h"

enum { IID_DF, IID_DT, IID_DF_FINE, IID_DT_FINE, ICC_DF, ICC_DT };

#define SLOTS 32
#define MAX_ENV 5     // four, and one more when the last ends before the frame does
#define BANDS 71      // hybrid bands: QMF band 0 in 6, bands 1 and 2 in 2, then QMF bands 3-63
#define PAR 20        // parameter bands
#define ALLPASS 30    // hybrid bands decorrelated by all-pass filters; then delays of 14 slots,
#define SHORT_DELAY 42 // from here of 1
#define DECAY_CUTOFF 10
#define MAX_DELAY 14
#define AP_LINKS 3
#define AP_DELAY 5

// Hybrid band -> parameter band (Table 8.48)
static const int8_t k_to_i[BANDS] = {
    1, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 14, 15, 15, 15, 16, 16, 16, 16, 17, 17, 17, 17, 17,
    18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
    19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
};

// Hybrid filter prototypes (8.6.4.3), taps 0-6 of 13 (symmetric)
static const float g_q2[7] = { 0.0f, 0.01899487526049f, 0.0f, -0.07293139167538f, 0.0f, 0.30596630545168f, 0.5f };
static const float g_q8[7] = { 0.00746082949812f, 0.02270420949825f, 0.04546865930473f, 0.07266113929591f,
                               0.09885108575264f, 0.11793710567217f, 0.125f };

// Centre frequencies of the hybrid bands of QMF bands 0-2 (in eighths of a
// QMF band), for the decorrelator's fractional delays; above, k - 6.5
static const int8_t f_center[10] = { -3, -1, 1, 3, 5, 7, 10, 14, 18, 22 };

// Dequantised parameters (8.6.4.6.2): IID in dB, ICC as a correlation
static const float iid_coarse[15] = { -25, -18, -14, -10, -7, -4, -2, 0, 2, 4, 7, 10, 14, 18, 25 };
static const float iid_fine[31] = { -50, -45, -40, -35, -30, -25, -22, -19, -16, -13, -10, -8, -6, -4, -2, 0,
                                    2, 4, 6, 8, 10, 13, 16, 19, 22, 25, 30, 35, 40, 45, 50 };
static const float icc_rho[8] = { 1, 0.937f, 0.84118f, 0.60092f, 0.36764f, 0, -0.589f, -1 };

struct Ps {
    // Header (kept until the next one)
    bool have_header, enable_iid, enable_icc, enable_ext;
    int iid_mode, icc_mode;
    int logged; // the header last logged, as header_key()
    // This frame
    int num_env, border[MAX_ENV + 1];
    int8_t iid[MAX_ENV][34], icc[MAX_ENV][34];
    bool fresh; // parameters came with this frame
    // The last frame's last envelope, for time deltas and to hold
    int8_t iid_last[34], icc_last[34];
    // Signal
    PsCplx hist[3][6];                            // the hybrid filters' last 6 slots of QMF bands 0-2
    PsCplx delay[BANDS][MAX_DELAY + SLOTS];       // decorrelator delay lines
    PsCplx ap[ALLPASS][AP_LINKS][AP_DELAY + SLOTS]; // all-pass links
    float peak_decay[PAR], power_smooth[PAR], peak_diff_smooth[PAR];
    float h_last[4][PAR]; // mixing of the last envelope, per parameter band
    PsCplx s[BANDS][SLOTS], d[BANDS][SLOTS]; // the frame's hybrid bands: mono, then left; decorrelated, then right
};

// ---------------------------------------------------------------------------
// Tables built once: code trees, the hybrid filter, decorrelator phases

static int16_t trees[6][2 * 61][2];
static float f_q8[8][7][2];
static float q_fract[ALLPASS][AP_LINKS][2], phi_fract[ALLPASS][2];
// QMF band 0 goes into the 8-band filter turned back by pi/4 a slot (and
// comes out turned forward): Windows' decoder splits it so, its parameter
// bands falling at the lowest half, the next quarter and the top quarter
// of the band (bands 1 and 2, split in halves by real filters, need no turn).
// Eight slots make a full turn, a frame has 32.
static float turn[8][2];

static void build_tree(int16_t (*tree)[2], const PsCode *c)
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
    for (int i = 0; i < 6; i++)
        build_tree(trees[i], &ps_codes[i]);
    // complex modulated filters g(n) exp(-i 2 pi (q + 0.5)(n - 6) / 8), taps 0-6
    for (int q = 0; q < 8; q++) {
        for (int n = 0; n < 7; n++) {
            double t = 2 * RT_PI * (q + 0.5) * (n - 6) / 8;
            f_q8[q][n][0] = (float)(g_q8[n] * rt_cos(t));
            f_q8[q][n][1] = (float)(g_q8[n] * -rt_sin(t));
        }
    }
    static const double link_q[AP_LINKS] = { 0.43, 0.75, 0.347 };
    for (int k = 0; k < ALLPASS; k++) {
        double fc = k < 10 ? f_center[k] / 8.0 : k - 6.5;
        for (int m = 0; m < AP_LINKS; m++) {
            q_fract[k][m][0] = (float)rt_cos(-RT_PI * link_q[m] * fc);
            q_fract[k][m][1] = (float)rt_sin(-RT_PI * link_q[m] * fc);
        }
        phi_fract[k][0] = (float)rt_cos(-RT_PI * 0.39 * fc);
        phi_fract[k][1] = (float)rt_sin(-RT_PI * 0.39 * fc);
        if (k < 6) { // QMF band 0's hybrid bands are turned (see turn): each delay as if they were not
            double t = -RT_PI * 2 / 4, re = phi_fract[k][0], im = phi_fract[k][1];
            phi_fract[k][0] = (float)(re * rt_cos(t) - im * rt_sin(t));
            phi_fract[k][1] = (float)(re * rt_sin(t) + im * rt_cos(t));
            for (int m = 0; m < AP_LINKS; m++) {
                t = -RT_PI * (3 + m) / 4;
                re = q_fract[k][m][0];
                im = q_fract[k][m][1];
                q_fract[k][m][0] = (float)(re * rt_cos(t) - im * rt_sin(t));
                q_fract[k][m][1] = (float)(re * rt_sin(t) + im * rt_cos(t));
            }
        }
    }
    for (int l = 0; l < 8; l++) {
        turn[l][0] = (float)rt_cos(RT_PI / 4 * l);
        turn[l][1] = (float)rt_sin(RT_PI / 4 * l);
    }
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

#ifdef SBR_PROBES
static int probe_lav[6] = { -1, -1, -1, -1, -1, -1 };
#define LAV(t) (probe_lav[t] >= 0 ? probe_lav[t] : ps_codes[t].lav)

// For tools/aacprobe: replaces code table t (code and length per symbol, length 0 for none).
void ps_probe_code(int t, const uint32_t *code, const uint8_t *bits)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    static const int size[6] = { 29, 29, 61, 61, 15, 15 }, lav[6] = { 14, 14, 30, 30, 7, 7 };
    if (t < 0 || t >= 6)
        return;
    PsCode c = { size[t], lav[t], code, bits };
    memset(trees[t], 0, sizeof(trees[t]));
    build_tree(trees[t], &c);
    probe_lav[t] = lav[t];
}
#else
#define LAV(t) (ps_codes[t].lav)
#endif

static int huff(Bits *b, int t)
{
    const int16_t (*tree)[2] = trees[t];
    int node = 0;
    for (int n = 0; n < 24; n++) {
        int v = tree[node][bits_u1(b)];
        if (v < 0)
            return -v - 1 - LAV(t);
        if (v == 0 || b->overrun)
            return INT32_MIN;
        node = v;
    }
    return INT32_MIN;
}

// ---------------------------------------------------------------------------
// Bitstream: ps_data() (8.3)

// One envelope's parameters, delta coded across bands (from 0) or from the
// envelope before, each kept within [lo, hi] (as Windows' decoder: the next
// band steps from the value kept).
static bool read_par(Bits *b, int8_t *cur, const int8_t *prev, int n, int t, bool dt, int lo, int hi)
{
    int v = 0;
    for (int k = 0; k < n; k++) {
        int d = huff(b, t);
        if (d == INT32_MIN)
            return false;
        v = (dt ? prev[k] : (k ? v : 0)) + d;
        v = v < lo ? lo : v > hi ? hi : v;
        cur[k] = (int8_t)v;
    }
    return true;
}

static int bands_of_mode(int mode)
{
    static const int n[6] = { 10, 20, 34, 10, 20, 34 };
    return n[mode];
}

int ps_parse(Ps *p, Bits *b, int bits)
{
    size_t start = b->pos;
    if (bits_u1(b)) { // enable_ps_header
        p->enable_iid = bits_u1(b);
        if (p->enable_iid)
            p->iid_mode = (int)bits_u(b, 3);
        p->enable_icc = bits_u1(b);
        if (p->enable_icc)
            p->icc_mode = (int)bits_u(b, 3);
        p->enable_ext = bits_u1(b);
        p->have_header = !((p->enable_iid && p->iid_mode > 5) || (p->enable_icc && p->icc_mode > 5));
        int key = 1 + (p->enable_iid ? 1 + p->iid_mode : 0) * 9 + (p->enable_icc ? 1 + p->icc_mode : 0) * 81 +
                  p->enable_ext * 729;
        if (key != p->logged) {
            static const char *const bands[3] = { "10 bands", "20 bands", "34 bands" };
            bool fine = p->enable_iid && p->iid_mode > 2 && p->iid_mode <= 5;
            p->logged = key;
            rt_log("ps: IID %s%s, ICC %s%s", !p->enable_iid ? "off" : p->iid_mode > 5 ? "invalid" : bands[p->iid_mode % 3],
                   fine ? " (fine)" : "", !p->enable_icc ? "off" : p->icc_mode > 5 ? "invalid" : bands[p->icc_mode % 3],
                   p->enable_ext ? ", phase data (skipped)" : "");
        }
    }
    static const int8_t num_env_of[2][4] = { { 0, 1, 2, 4 }, { 1, 2, 3, 4 } };
    int frame_class = (int)bits_u1(b);
    int n = num_env_of[frame_class][bits_u(b, 2)];
    if (!p->have_header)
        return -1;
    p->border[0] = -1;
    for (int e = 1; e <= n; e++) {
        p->border[e] = frame_class ? (int)bits_u(b, 5) : e * SLOTS / n - 1;
        if (p->border[e] <= p->border[e - 1])
            return -1;
    }
    if (p->enable_iid) {
        bool fine = p->iid_mode > 2;
        for (int e = 0; e < n; e++) {
            bool dt = bits_u1(b);
            int t = fine ? (dt ? IID_DT_FINE : IID_DF_FINE) : (dt ? IID_DT : IID_DF), lim = fine ? 15 : 7;
            if (!read_par(b, p->iid[e], e ? p->iid[e - 1] : p->iid_last, bands_of_mode(p->iid_mode), t, dt, -lim, lim))
                return -1;
        }
    }
    if (p->enable_icc) {
        for (int e = 0; e < n; e++) {
            bool dt = bits_u1(b);
            if (!read_par(b, p->icc[e], e ? p->icc[e - 1] : p->icc_last, bands_of_mode(p->icc_mode),
                          dt ? ICC_DT : ICC_DF, dt, 0, 7))
                return -1;
        }
    }
    if (p->enable_ext) { // the phase parameters, which baseline decoding skips
        int count = (int)bits_u(b, 4);
        if (count == 15)
            count += (int)bits_u(b, 8);
        bits_skip(b, (size_t)count * 8);
    }
    if (b->overrun || (int)(b->pos - start) > bits)
        return -1;
    // A frame without envelopes holds the last parameters; one whose last
    // envelope ends early gets one more, the same, up to the frame's end.
    if (n == 0 || p->border[n] < SLOTS - 1) {
        memcpy(p->iid[n], n ? p->iid[n - 1] : p->iid_last, sizeof(p->iid[0]));
        memcpy(p->icc[n], n ? p->icc[n - 1] : p->icc_last, sizeof(p->icc[0]));
        n++;
        p->border[n] = SLOTS - 1;
    }
    if (!p->enable_iid)
        memset(p->iid, 0, sizeof(p->iid));
    if (!p->enable_icc)
        memset(p->icc, 0, sizeof(p->icc));
    p->num_env = n;
    p->fresh = true;
    memcpy(p->iid_last, p->iid[n - 1], sizeof(p->iid_last));
    memcpy(p->icc_last, p->icc[n - 1], sizeof(p->icc_last));
    return (int)(b->pos - start);
}

// ---------------------------------------------------------------------------
// Processing (8.6.4.3-8.6.4.7)

// 10, 20 or 34 parameters to the 20 bands processed (8.6.4.6.1, baseline).
static void map_par(int8_t *out, const int8_t *in, int n)
{
    if (n == 10) {
        for (int b = 0; b < 10; b++)
            out[2 * b] = out[2 * b + 1] = in[b];
    } else if (n == 34) {
        out[0] = (int8_t)((2 * in[0] + in[1]) / 3);
        out[1] = (int8_t)((in[1] + 2 * in[2]) / 3);
        out[2] = (int8_t)((2 * in[3] + in[4]) / 3);
        out[3] = (int8_t)((in[4] + 2 * in[5]) / 3);
        out[4] = (int8_t)((in[6] + in[7]) / 2);
        out[5] = (int8_t)((in[8] + in[9]) / 2);
        out[6] = in[10];
        out[7] = in[11];
        out[8] = (int8_t)((in[12] + in[13]) / 2);
        out[9] = (int8_t)((in[14] + in[15]) / 2);
        out[10] = in[16];
        out[11] = in[17];
        out[12] = in[18];
        out[13] = in[19];
        out[14] = (int8_t)((in[20] + in[21]) / 2);
        out[15] = (int8_t)((in[22] + in[23]) / 2);
        out[16] = (int8_t)((in[24] + in[25]) / 2);
        out[17] = (int8_t)((in[26] + in[27]) / 2);
        out[18] = (int8_t)((in[28] + in[29] + in[30] + in[31]) / 4);
        out[19] = (int8_t)((in[32] + in[33]) / 2);
    } else {
        memcpy(out, in, PAR);
    }
}

// The mixing matrix of one parameter band (8.6.4.6.2, procedure A): h11 h12 h21 h22.
static void mixing(float h[4], int iid, bool fine, int icc)
{
    double db = fine ? iid_fine[iid + 15] : iid_coarse[iid + 7];
    double c = rt_exp2(db / 20 * 3.32192809488736234787); // 10^(dB / 20)
    double c1 = rt_sqrt(2) / rt_sqrt(1 + c * c), c2 = c * c1;
    double rho = icc_rho[icc];
    double a = rho >= 1 ? 0 : rho <= -1 ? RT_PI : RT_PI / 2 - rt_atan(rho / rt_sqrt(1 - rho * rho)); // acos
    double alpha = 0.5 * a, beta = alpha * (c1 - c2) / rt_sqrt(2);
    h[0] = (float)(c2 * rt_cos(beta + alpha));
    h[1] = (float)(c1 * rt_cos(beta - alpha));
    h[2] = (float)(c2 * rt_sin(beta + alpha));
    h[3] = (float)(c1 * rt_sin(beta - alpha));
}

// Hybrid analysis of QMF band 0: in has 6 slots before the frame, then 38;
// 8 complex bands (13 taps, centred), combined into 6.
static void hybrid8(const PsCplx *in, PsCplx (*out)[SLOTS])
{
    static const int8_t into[8] = { 2, 3, 4, 5, 5, 4, 0, 1 }; // filter q -> hybrid band
    for (int l = 0; l < SLOTS; l++)
        for (int q = 0; q < 6; q++)
            out[q][l][0] = out[q][l][1] = 0;
    for (int l = 0; l < SLOTS; l++) {
        const PsCplx *x = in + l;
        for (int q = 0; q < 8; q++) {
            const float (*f)[2] = f_q8[q];
            float re = f[6][0] * x[6][0], im = f[6][0] * x[6][1];
            for (int j = 0; j < 6; j++) {
                float sr = x[j][0] + x[12 - j][0], si = x[j][1] + x[12 - j][1];
                float dr = x[j][0] - x[12 - j][0], di = x[j][1] - x[12 - j][1];
                re += f[j][0] * sr - f[j][1] * di;
                im += f[j][0] * si + f[j][1] * dr;
            }
            out[into[q]][l][0] += re;
            out[into[q]][l][1] += im;
        }
    }
}

// Two real bands (low, high) of QMF band 1 or 2; `odd`: the band's spectrum
// is mirrored, so the low half comes second.
static void hybrid2(const PsCplx *in, PsCplx (*out)[SLOTS], bool odd)
{
    for (int l = 0; l < SLOTS; l++) {
        const PsCplx *x = in + l;
        float re = g_q2[6] * x[6][0], im = g_q2[6] * x[6][1], ro = 0, io = 0;
        for (int j = 1; j < 6; j += 2) {
            ro += g_q2[j] * (x[j][0] + x[12 - j][0]);
            io += g_q2[j] * (x[j][1] + x[12 - j][1]);
        }
        out[odd][l][0] = re + ro;
        out[odd][l][1] = im + io;
        out[!odd][l][0] = re - ro;
        out[!odd][l][1] = im - io;
    }
}

void ps_apply(Ps *p, const PsCplx (*x)[64], PsCplx (*l)[64], PsCplx (*r)[64])
{
    PsCplx (*s)[SLOTS] = p->s, (*d)[SLOTS] = p->d;

    // Hybrid analysis
    PsCplx in[3][6 + 38];
    for (int k = 0; k < 3; k++) {
        memcpy(in[k], p->hist[k], sizeof(p->hist[k]));
        for (int i = 0; i < 38; i++) {
            float re = x[i][k][0], im = x[i][k][1];
            if (k == 0) { // turned back
                const float *t = turn[i & 7];
                float a = re * t[0] + im * t[1];
                im = im * t[0] - re * t[1];
                re = a;
            }
            in[k][6 + i][0] = re;
            in[k][6 + i][1] = im;
        }
        memcpy(p->hist[k], in[k] + SLOTS, sizeof(p->hist[k]));
    }
    hybrid8(in[0], s);
    hybrid2(in[1], s + 6, true);
    hybrid2(in[2], s + 8, false);
    for (int k = 3; k < 64; k++)
        for (int i = 0; i < SLOTS; i++) {
            s[7 + k][i][0] = x[i][k][0];
            s[7 + k][i][1] = x[i][k][1];
        }

    // Decorrelation with transient ducking (8.6.4.5)
    float power[PAR][SLOTS], gain[PAR][SLOTS];
    memset(power, 0, sizeof(power));
    for (int k = 0; k < BANDS; k++)
        for (int i = 0; i < SLOTS; i++)
            power[k_to_i[k]][i] += s[k][i][0] * s[k][i][0] + s[k][i][1] * s[k][i][1];
    for (int b = 0; b < PAR; b++) {
        for (int i = 0; i < SLOTS; i++) {
            float decayed = 0.76592833836465f * p->peak_decay[b];
            p->peak_decay[b] = decayed > power[b][i] ? decayed : power[b][i];
            p->power_smooth[b] += 0.25f * (power[b][i] - p->power_smooth[b]);
            p->peak_diff_smooth[b] += 0.25f * (p->peak_decay[b] - power[b][i] - p->peak_diff_smooth[b]);
            float den = 1.5f * p->peak_diff_smooth[b];
            gain[b][i] = den > p->power_smooth[b] ? p->power_smooth[b] / den : 1.0f;
        }
    }
    static const float a_link[AP_LINKS] = { 0.65143905753106f, 0.56471812200776f, 0.48954165955695f };
    for (int k = 0; k < BANDS; k++) {
        PsCplx *dl = p->delay[k];
        memmove(dl, dl + SLOTS, MAX_DELAY * sizeof(PsCplx));
        memcpy(dl + MAX_DELAY, s[k], SLOTS * sizeof(PsCplx));
        const float *g = gain[k_to_i[k]];
        if (k < ALLPASS) {
            float slope = 1 - 0.05f * (float)(k - DECAY_CUTOFF);
            slope = slope < 0 ? 0 : slope > 1 ? 1 : slope;
            float ag[AP_LINKS];
            for (int m = 0; m < AP_LINKS; m++) {
                ag[m] = a_link[m] * slope;
                memmove(p->ap[k][m], p->ap[k][m] + SLOTS, AP_DELAY * sizeof(PsCplx));
            }
            const float *phi = phi_fract[k];
            for (int i = 0; i < SLOTS; i++) {
                const float *u = dl[MAX_DELAY - 2 + i]; // two slots of delay
                float re = u[0] * phi[0] - u[1] * phi[1], im = u[0] * phi[1] + u[1] * phi[0];
                for (int m = 0; m < AP_LINKS; m++) {
                    const float *z = p->ap[k][m][AP_DELAY + i - 3 - m]; // link delays 3, 4, 5
                    const float *q = q_fract[k][m];
                    float in_re = re, in_im = im;
                    re = z[0] * q[0] - z[1] * q[1] - ag[m] * in_re;
                    im = z[0] * q[1] + z[1] * q[0] - ag[m] * in_im;
                    p->ap[k][m][AP_DELAY + i][0] = in_re + ag[m] * re;
                    p->ap[k][m][AP_DELAY + i][1] = in_im + ag[m] * im;
                }
                d[k][i][0] = g[i] * re;
                d[k][i][1] = g[i] * im;
            }
        } else {
            int delay = k < SHORT_DELAY ? 14 : 1;
            for (int i = 0; i < SLOTS; i++) {
                d[k][i][0] = g[i] * dl[MAX_DELAY - delay + i][0];
                d[k][i][1] = g[i] * dl[MAX_DELAY - delay + i][1];
            }
        }
    }

    // Mixing, interpolated over each envelope from the one before (8.6.4.6);
    // a frame without parameters keeps the last mixing (at first: left and
    // right the mono signal)
    int nenv = p->have_header && p->fresh ? p->num_env : 0;
    p->fresh = false;
    float h[MAX_ENV + 1][4][PAR];
    memcpy(h[0], p->h_last, sizeof(p->h_last));
    bool fine = p->iid_mode > 2;
    for (int e = 0; e < nenv; e++) {
        int8_t iid[PAR], icc[PAR];
        map_par(iid, p->iid[e], bands_of_mode(p->iid_mode));
        map_par(icc, p->icc[e], bands_of_mode(p->icc_mode));
        for (int b = 0; b < PAR; b++) {
            float m[4];
            mixing(m, p->enable_iid ? iid[b] : 0, fine, p->enable_icc ? icc[b] : 0);
            for (int j = 0; j < 4; j++)
                h[e + 1][j][b] = m[j];
        }
    }
    for (int e = 0; e < (nenv ? nenv : 1); e++) {
        int a = nenv ? p->border[e] : -1, z = nenv ? p->border[e + 1] : SLOTS - 1;
        float w = 1.0f / (float)(z - a);
        for (int k = 0; k < BANDS; k++) {
            int b = k_to_i[k];
            float hv[4], step[4];
            for (int j = 0; j < 4; j++) {
                hv[j] = h[e][j][b];
                step[j] = nenv ? (h[e + 1][j][b] - hv[j]) * w : 0;
            }
            for (int i = a + 1; i <= z; i++) {
                for (int j = 0; j < 4; j++)
                    hv[j] += step[j];
                float sr = s[k][i][0], si = s[k][i][1], dr = d[k][i][0], di = d[k][i][1];
                s[k][i][0] = hv[0] * sr + hv[2] * dr; // left
                s[k][i][1] = hv[0] * si + hv[2] * di;
                d[k][i][0] = hv[1] * sr + hv[3] * dr; // right
                d[k][i][1] = hv[1] * si + hv[3] * di;
            }
        }
    }
    if (nenv)
        memcpy(p->h_last, h[nenv], sizeof(p->h_last));

    // Hybrid synthesis: the split QMF bands summed back (band 0 turned forward again)
    for (int c = 0; c < 2; c++) {
        PsCplx (*src)[SLOTS] = c ? d : s;
        PsCplx (*dst)[64] = c ? r : l;
        for (int i = 0; i < SLOTS; i++) {
            float re = 0, im = 0;
            for (int j = 0; j < 6; j++) {
                re += src[j][i][0];
                im += src[j][i][1];
            }
            const float *t = turn[i & 7];
            dst[i][0][0] = re * t[0] - im * t[1];
            dst[i][0][1] = re * t[1] + im * t[0];
            dst[i][1][0] = src[6][i][0] + src[7][i][0];
            dst[i][1][1] = src[6][i][1] + src[7][i][1];
            dst[i][2][0] = src[8][i][0] + src[9][i][0];
            dst[i][2][1] = src[8][i][1] + src[9][i][1];
            for (int k = 3; k < 64; k++) {
                dst[i][k][0] = src[7 + k][i][0];
                dst[i][k][1] = src[7 + k][i][1];
            }
        }
    }
}

Ps *ps_create(void)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    Ps *p = rt_alloc(sizeof(*p));
    if (p) {
        memset(p, 0, sizeof(*p));
        ps_reset(p);
    }
    return p;
}

void ps_destroy(Ps *p)
{
    rt_free(p);
}

// Back to the start: no parameters, the mixing an identity.
void ps_reset(Ps *p)
{
    int logged = p->logged; // (not again after each seek)
    memset(p, 0, sizeof(*p));
    p->logged = logged;
    for (int b = 0; b < PAR; b++) {
        float m[4];
        mixing(m, 0, false, 0);
        for (int j = 0; j < 4; j++)
            p->h_last[j][b] = m[j];
    }
}
