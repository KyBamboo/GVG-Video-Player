// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wma.c - the WMA 1 and 2 decoder. See wma.h. Everything here was measured
// from Windows' WMA decoder: crafted superframes went in and the output, read
// back through a forward MDCT, showed what each part of the format does. The
// probes are in tools/wmaprobe; rules.py, scales.py, windows.py, noise.py
// and timing.py test what this file assumes. WMA 2 is described first, then
// where WMA 1 differs.
//
// Superframe: 4 bits of index, 4 bits of frame count, then a bit offset
// (offset_bits + 3 bits) to where the first frame that begins in it starts;
// the bits before that end the frame begun in the superframe before. The
// count includes that frame; in a stream's first superframe there is none.
// Without superframes (the codec data's flags, bit 1 clear) every
// block_align bytes are one frame.
//
// Frame: blocks until frame_len samples are covered. A block: its size codes
// (the superframe's first block: those of the block before it and its own;
// then each block: the next one's), mid/side (stereo), a coded flag per
// channel; then, if any channel is coded: the gain (7-bit steps of 1/20
// decade, 127 continuing), whether new exponents follow (always for a
// frame-long block), the exponents of the coded channels, and their
// coefficients.
//
// Exponents: one per band, as differences from 36 and then from the band
// before in AAC's scalefactor code; a band's scale is 10^(e/16), relative to
// the largest exponent of the block (bands above the coded coefficients
// count too). A short block may reuse its channel's last exponents from the
// same frame, read at its own size: bin i of n takes bin i * m / n of the m
// they were sent for. When exponents are sent, a channel left uncoded gets
// flat ones (every band at the largest).
// Bands: a formula from the critical bands for frame-long and half blocks,
// measured layouts for the shorter ones (wma_tables.h). Exponents may be
// LSP-coded instead (the codec data's flags, bit 0 clear): ten values x
// from wma_lsp_book give bin i of n, with w = cos(pi i / n),
//   ((1+w) prod_even (w - x)^2 + (1-w) prod_odd (w - x)^2)^(-1/4)
// relative to its largest over the block.
//
// Coefficients: run/level codes from one of three table pairs (by bits per
// sample; the second table of a pair serves the side channel of mid/side
// blocks), each followed by a sign bit (1: negative); the escape gives the
// level and the run in plain bits (the level in 9-13 bits by the gain, the
// run in frame_bits); the end-of-block code ends them, or the coefficient
// limit, 91% of the block. A coefficient is
//   level * 10^(gain/20) * 10^((e - max)/16) / (n/2) / 32768
// at full scale 1.0, mid/side gives L = M + S, R = M - S, and each block's
// IMDCT is windowed with sine slopes as long as the smaller of it and its
// neighbour, centred in the half (zeros before, ones after), and overlapped.
//
// Noise coding (at low bits per sample; which, by rate and bit rate, was
// measured too): from a fraction of the Nyquist frequency up to the
// coefficient limit, the exponent bands of each block size (cut at both
// ends) are its high bands, and any of them may be noise instead of
// coefficients. After the gain come a flag per high band for each coded
// channel, then each channel's levels of its flagged bands: the first in 7
// bits less 19 (dB), the rest as differences in a code of their own. The
// flagged bands' bins are left out of the coefficients' run positions and are
//   noise / s * 10^(level/20) * sqrt(P / Plast) * 10^((e - max)/16) / (n/2) / 32768
// where P is the band's mean square exponent scale and Plast that of the
// channel's last flagged band; the gain doesn't enter. Every other coded bin
// gets noise added to its level, and the bins above the limit are noise at
// the exponent of the last bin below it. Windows' noise is triangular over
// +-2.5 s, s = 0.02 (0.04 with LSP exponents); ours is too, but its sequence
// is our own.
//
// WMA 1 (format 0x160; its codec data: samples per block and the flags, 2
// bytes each) as Windows' encoders wrote it: no superframes and no block
// switching (streams with them are left to Media Foundation), so a packet is
// one frame-long block; frames of 512 samples up to 16 kHz, 1024 up to 32
// kHz, else 2048. The first exponent is 5 plain bits. The bands: every
// critical band edge to the nearest bin while within the block, then the rest
// of it, which is empty when an edge falls on the block's end (12 kHz at 24
// kHz) but still has an exponent that counts in the maximum. Coefficients
// start at bin 3 (bins 0-2 are noise under noise coding, else silent) and,
// with VLC exponents and no noise coding, stop three bins short of the limit;
// channel 1's start on a byte of the frame. A coefficient (and a noise band)
// divides by sqrt(n/2) instead of n/2. Noise coding and the high bands follow
// WMA 2's rules at exactly 44.1, 22.05, 16, 11.025 and 8 kHz; any other rate
// always has noise coding, from 0.75 of the Nyquist frequency at 0.8 bits
// per sample or more, 0.6 at 0.6 or more, else 0.5.
#include "wma.h"
#include "wma_tables.h"
#include "aac_sf.h"
#include "mdct.h"

#define MAX_BITS 12  // frame_len 4096 at most
#define MAX_SIZES 5
#define MAX_HIGH 16  // high bands of a block size (7 at most measured)
#define PAD 16       // zero bytes after every buffer the bit reader reads

static const int critical_hz[25] = { 100,  200,  300,  400,  510,  630,  770,  920,  1080,  1270,  1480,  1720, 2000,
                                     2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500, 24500 };

typedef struct Vlc {
    int bits;
    int32_t *tab; // (value << 8) | length, or (subtable << 8) | 0x40 | its bits
} Vlc;

typedef struct Bits {
    const uint8_t *p;
    size_t bits, pos;
} Bits;

struct WmaDecoder {
    int version;                  // 1 or 2
    int rate, channels, bitrate, block_align;
    int frame_bits, frame_len, nb_sizes, size_bits, offset_bits;
    bool reservoir, variable, lsp;
    Vlc sf, coef[2], hgain;
    const WmaCode *codes[2];
    uint16_t bands[MAX_SIZES][32];
    int nbands[MAX_SIZES], ncoef[MAX_SIZES];
    int coef_start, coef_end[MAX_SIZES]; // the bins coefficients are coded for (WMA 1 leaves out the lowest)
    double norm[MAX_SIZES];       // a coefficient's scale: 1/(n/2), or WMA 1's 1/sqrt(n/2)
    bool noise;                   // noise coding
    int nhigh[MAX_SIZES];         // its high bands: where they start and their sizes
    uint16_t high_pos[MAX_SIZES][MAX_HIGH], high_size[MAX_SIZES][MAX_HIGH];
    uint32_t seed;                // of the noise
    float noise_scale;            // s above: 0.02, or 0.04 with LSP exponents
    float *lev;                   // a channel's coefficient levels, in run positions
    float ratio[256];             // 10^(-i/16)
    float *slope[MAX_SIZES];      // rising sine of each block size
    float *lsp_cos[MAX_SIZES];    // cos(pi i / n) of each block size, for LSP exponents
    Mdct mdct[MAX_SIZES];
    float *over[2];               // frame_len * 2 per channel: output being built
    float *exps[2];               // per bin, relative to the block's largest
    int exps_n[2];                // block size the exponents were sent for, 0: none yet
    float *coef_buf[2], *time;    // a block's coefficients; its IMDCT
    // block state
    int prev_k, cur_k, next_k, pos;
    bool reset_sizes;
    bool frame_empty; // every block of the frame coded every channel, with nothing in it
    // the frame that continues into the next superframe
    uint8_t *carry;
    size_t carry_len;
    int carry_skip;
    uint8_t *buf;
    // output
    int drop;         // frames of output still to drop
    bool first_frame; // the next frame is the stream's first
    int start_drop;   // frames dropped at the stream's start
};

// ---------------------------------------------------------------------------
// Bits: most significant first, over buffers with PAD zero bytes after them

static inline uint32_t peek(const Bits *b, int n) // n <= 25
{
    const uint8_t *q = b->p + (b->pos >> 3);
    uint32_t v = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
    return n ? (v << (b->pos & 7)) >> (32 - n) : 0;
}

static inline uint32_t get(Bits *b, int n)
{
    uint32_t v = peek(b, n);
    b->pos += (size_t)n;
    return v;
}

static bool vlc_build(Vlc *v, int bits, int n, const uint32_t *codes, const uint8_t *lens)
{
    int sub_bits[1 << 11] = { 0 };
    for (int i = 0; i < n; i++)
        if (lens[i] > bits) {
            int prefix = (int)(codes[i] >> (lens[i] - bits));
            sub_bits[prefix] = RT_MAX(sub_bits[prefix], lens[i] - bits);
        }
    int total = 1 << bits;
    for (int p = 0; p < (1 << bits); p++)
        total += sub_bits[p] ? 1 << sub_bits[p] : 0;
    v->bits = bits;
    v->tab = rt_alloc((size_t)total * sizeof(int32_t));
    if (!v->tab)
        return false;
    int next = 1 << bits;
    for (int p = 0; p < (1 << bits); p++)
        if (sub_bits[p]) {
            v->tab[p] = next << 8 | 0x40 | sub_bits[p];
            next += 1 << sub_bits[p];
        }
    for (int i = 0; i < n; i++) {
        int l = lens[i];
        if (l <= bits) {
            int first = (int)(codes[i] << (bits - l)), count = 1 << (bits - l);
            for (int j = 0; j < count; j++)
                v->tab[first + j] = i << 8 | l;
        } else {
            int prefix = (int)(codes[i] >> (l - bits)), sb = v->tab[prefix] & 31, base = v->tab[prefix] >> 8;
            int rest = l - bits, first = (int)(codes[i] & ((1u << rest) - 1)) << (sb - rest), count = 1 << (sb - rest);
            for (int j = 0; j < count; j++)
                v->tab[base + first + j] = i << 8 | rest;
        }
    }
    return true;
}

static inline int vlc_read(Bits *b, const Vlc *v)
{
    int32_t e = v->tab[peek(b, v->bits)];
    if (e & 0x40) {
        b->pos += (size_t)v->bits;
        e = v->tab[(e >> 8) + (int32_t)peek(b, e & 31)];
    }
    if (!(e & 31))
        return -1;
    b->pos += (size_t)(e & 31);
    return e >> 8;
}

// ---------------------------------------------------------------------------
// Blocks

#ifdef WMA_TEST
// Each block's sizes, flags and coefficients (before mid/side), for checks.
void (*wma_test_block)(int k, int prev_k, int next_k, int ms, const bool *coded, const float *c0, const float *c1, int n);
#endif

static int gain_bits(int gain) // the escape's level width
{
    return gain < 15 ? 13 : gain < 32 ? 12 : gain < 40 ? 11 : gain < 45 ? 10 : 9;
}

static bool exponents(WmaDecoder *d, Bits *b, int ch, int k)
{
    int n = d->frame_len >> k, vals[32], e = 36, top = -1000;
    for (int j = 0; j < d->nbands[k]; j++) {
        if (j == 0 && d->version == 1) { // WMA 1: the first in 5 plain bits
            e = (int)get(b, 5);
            vals[0] = top = e;
            continue;
        }
        int s = vlc_read(b, &d->sf);
        if (s < 0)
            return false;
        e += s - 60;
        if (e < -60 || e > 195)
            return false;
        vals[j] = e;
        top = RT_MAX(top, e);
    }
    float *x = d->exps[ch];
    int pos = 0;
    for (int j = 0; j < d->nbands[k]; j++) {
        float r = d->ratio[top - vals[j]];
        for (int m = 0; m < d->bands[k][j] && pos < n; m++)
            x[pos++] = r;
    }
    while (pos < n)
        x[pos++] = 0;
    d->exps_n[ch] = n;
    return true;
}

// Triangular over -2.5 s..2.5 s: the sum of the two halves of a xorshift draw.
static inline float noise(WmaDecoder *d)
{
    uint32_t x = d->seed;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    d->seed = x;
    return (float)((int)(x & 0xffff) + (int)(x >> 16) - 65535) * (2.5f / 65536) * d->noise_scale;
}

static bool lsp_exponents(WmaDecoder *d, Bits *b, int ch, int k)
{
    int n = d->frame_len >> k;
    double x[10], top = 0;
    for (int i = 0; i < 10; i++)
        x[i] = wma_lsp_book[i][get(b, wma_lsp_bits[i])];
    float *e = d->exps[ch];
    const float *cw = d->lsp_cos[k];
    for (int i = 0; i < n; i++) {
        double w = cw[i], p = 1, q = 1;
        for (int j = 0; j < 10; j += 2) {
            p *= w - x[j];
            q *= w - x[j + 1];
        }
        double v = (1 + w) * p * p + (1 - w) * q * q;
        v = 1 / rt_sqrt(rt_sqrt(v > 1e-30 ? v : 1e-30));
        e[i] = (float)v;
        top = RT_MAX(top, v);
    }
    float scale = (float)(1 / top);
    for (int i = 0; i < n; i++)
        e[i] *= scale;
    d->exps_n[ch] = n;
    return true;
}

// One channel's coefficients; false if the data is damaged. *any: one was not
// zero. With noise coding, `hf` flags the high bands that are noise and `hv`
// holds their levels.
static bool coefficients(WmaDecoder *d, Bits *b, int ch, int t, int k, int gain, const bool *hf, const int *hv,
                         bool *any)
{
    int n = d->frame_len >> k, nc = d->ncoef[k], en = d->exps_n[ch], lb = gain_bits(gain);
    int cs = d->coef_start, ce = d->coef_end[k];
    int nh = d->noise ? d->nhigh[k] : 0, nq = ce - cs; // run positions: the coded bins but the noise bands'
    for (int j = 0; j < nh; j++)
        if (hf[j])
            nq -= d->high_size[k][j];
    float *lev = d->lev, *q = d->coef_buf[ch];
    const float *e = d->exps[ch]; // bin i takes e[i * en / n]; both are powers of two
    int up = 0, down = 0;
    for (int m = en; m > n; m >>= 1)
        up++;
    for (int m = n; m > en; m >>= 1)
        down++;
    const WmaCode *codes = d->codes[t];
    memset(lev, 0, (size_t)nq * sizeof(float));
    for (int i = 0; i < nq; i++) {
        if (b->pos > b->bits)
            return false;
        int s = vlc_read(b, &d->coef[t]);
        if (s < 0)
            return false;
        int level;
        if (codes[s].level) {
            i += codes[s].run;
            level = codes[s].level;
        } else if (codes[s].run == 1) { // end of block
            break;
        } else { // escape
            level = (int)get(b, lb);
            i += (int)get(b, d->frame_bits);
        }
        if (i >= nq)
            return false;
        lev[i] = get(b, 1) ? -(float)level : (float)level;
        *any |= level != 0;
    }
    // the noise bands' scales
    float mult[MAX_HIGH];
    double power[MAX_HIGH];
    int last = -1;
    for (int j = 0; j < nh; j++)
        if (hf[j]) {
            double sum = 0;
            for (int i = d->high_pos[k][j]; i < d->high_pos[k][j] + d->high_size[k][j]; i++) {
                double v = e[(i << up) >> down];
                sum += v * v;
            }
            power[j] = sum / d->high_size[k][j];
            last = j;
        }
    for (int j = 0; j < nh; j++)
        if (hf[j])
            mult[j] = (float)(rt_sqrt(power[j] / power[last]) * rt_exp2(hv[j] * 0.16609640474436813) / d->noise_scale *
                              d->norm[k] / 32768);
    // the bins: coefficients (with a little noise under noise coding) up to each noise band, the band, and so on
    // to the limit; above it nothing, or noise. Below the first coded bin: nothing, or noise.
    float scale = (float)(rt_exp2(gain * 0.16609640474436813) * d->norm[k] / 32768); // 10^(gain/20)
    int i = 0, at = 0;
    for (; i < cs; i++)
        q[i] = d->noise ? noise(d) * e[(i << up) >> down] * scale : 0;
    for (int j = 0; j <= nh; j++) {
        int end = j < nh ? d->high_pos[k][j] : ce;
        if (d->noise)
            for (; i < end; i++)
                q[i] = (lev[at++] + noise(d)) * e[(i << up) >> down] * scale;
        else
            for (; i < end; i++)
                q[i] = lev[at++] * e[(i << up) >> down] * scale;
        if (j < nh && hf[j])
            for (end = i + d->high_size[k][j]; i < end; i++)
                q[i] = noise(d) * e[(i << up) >> down] * mult[j];
    }
    if (d->noise) {
        float top = e[((nc - 1) << up) >> down] * scale;
        for (; i < n; i++)
            q[i] = noise(d) * top;
    } else {
        memset(q + i, 0, (size_t)(n - i) * sizeof(float));
    }
    return true;
}

static void add_window(WmaDecoder *d, int ch, int k)
{
    int n = d->frame_len >> k, at = d->frame_len / 2 + d->pos - n / 2;
    int lp = RT_MAX(k, d->prev_k), rp = RT_MAX(k, d->next_k); // slopes as short as the shorter neighbour
    int ls = d->frame_len >> lp, rs = d->frame_len >> rp, lz = (n - ls) / 2, rz = (n - rs) / 2;
    const float *t = d->time, *sl = d->slope[lp], *sr = d->slope[rp];
    float *o = d->over[ch] + at;
    for (int i = 0; i < ls; i++)
        o[lz + i] += t[lz + i] * sl[i];
    for (int i = lz + ls; i < n; i++)
        o[i] += t[i];
    for (int i = n; i < 2 * n - rz - rs; i++)
        o[i] += t[i];
    for (int i = 0; i < rs; i++)
        o[2 * n - rz - 1 - i] += t[2 * n - rz - 1 - i] * sr[i];
}

static bool block(WmaDecoder *d, Bits *b)
{
    if (d->variable) {
        if (d->reset_sizes) {
            d->prev_k = (int)get(b, d->size_bits);
            d->cur_k = (int)get(b, d->size_bits);
            d->reset_sizes = false;
        } else {
            d->prev_k = d->cur_k;
            d->cur_k = d->next_k;
        }
        d->next_k = (int)get(b, d->size_bits);
        if (d->prev_k >= d->nb_sizes || d->cur_k >= d->nb_sizes || d->next_k >= d->nb_sizes)
            return false;
    }
    int k = d->cur_k, n = d->frame_len >> k, ch2 = d->channels == 2;
    if (d->pos + n > d->frame_len)
        return false;
    bool ms = ch2 && get(b, 1), coded[2] = { false, false }, any = false;
    for (int c = 0; c < d->channels; c++)
        coded[c] = get(b, 1);
    if (!coded[0] || (ch2 && !coded[1]))
        d->frame_empty = false;
    if (coded[0] || coded[1]) {
        int gain = 1;
        for (;;) {
            int a = (int)get(b, 7);
            gain += a;
            if (a != 127)
                break;
            if (b->pos > b->bits)
                return false;
        }
        bool hf[2][MAX_HIGH] = { { false } };
        int hv[2][MAX_HIGH] = { { 0 } }, nh = d->noise ? d->nhigh[k] : 0;
        if (nh) { // noise coding: the coded channels' noise band flags, then their levels
            for (int c = 0; c < d->channels; c++)
                if (coded[c])
                    for (int j = 0; j < nh; j++)
                        hf[c][j] = get(b, 1);
            for (int c = 0; c < d->channels; c++) {
                int v = 0;
                bool first = true;
                for (int j = 0; j < nh && coded[c]; j++) {
                    if (!hf[c][j])
                        continue;
                    if (first) {
                        v = (int)get(b, 7) - 19;
                        first = false;
                    } else {
                        int s = vlc_read(b, &d->hgain);
                        if (s < 0)
                            return false;
                        v += s - 18;
                    }
                    hv[c][j] = v;
                }
            }
        }
        if (n == d->frame_len || get(b, 1)) {
            for (int c = 0; c < d->channels; c++) {
                if (coded[c]) {
                    if (!(d->lsp ? lsp_exponents(d, b, c, k) : exponents(d, b, c, k)))
                        return false;
                } else { // a channel left out when exponents are sent has flat ones after
                    for (int i = 0; i < n; i++)
                        d->exps[c][i] = 1;
                    d->exps_n[c] = n;
                }
            }
        }
        for (int c = 0; c < d->channels; c++) {
            if (!coded[c])
                continue;
            if (d->version == 1 && c == 1)
                b->pos = (b->pos + 7) & ~(size_t)7; // WMA 1: channel 1's coefficients start on a byte boundary
            if (!d->exps_n[c] || !coefficients(d, b, c, c == 1 && ms, k, gain, hf[c], hv[c], &any))
                return false;
        }
        if (any)
            d->frame_empty = false;
    }
#ifdef WMA_TEST
    if (wma_test_block)
        wma_test_block(k, d->prev_k, d->next_k, ms, coded, d->coef_buf[0], d->coef_buf[1], n);
#endif
    if (ms && (coded[0] || coded[1])) {
        float *l = d->coef_buf[0], *r = d->coef_buf[1];
        if (!coded[0])
            memset(l, 0, (size_t)n * sizeof(float));
        if (!coded[1])
            memset(r, 0, (size_t)n * sizeof(float));
        for (int i = 0; i < n; i++) {
            float m = l[i], s = r[i];
            l[i] = m + s;
            r[i] = m - s;
        }
        coded[0] = coded[1] = true;
    }
    for (int c = 0; c < d->channels; c++)
        if (coded[c]) {
            mdct_inverse(&d->mdct[k], d->coef_buf[c], d->time);
            add_window(d, c, k);
        }
    d->pos += n;
    return b->pos <= b->bits;
}

// One frame: frame_len samples per channel into out (interleaved) unless dropped.
static bool frame(WmaDecoder *d, Bits *b, float *out, int *produced)
{
    int F = d->frame_len, ch = d->channels;
    d->pos = 0;
    d->frame_empty = true;
    for (int c = 0; c < ch; c++)
        d->exps_n[c] = 0; // exponents are reused within a frame only
    bool ok = true;
    while (ok && d->pos < F)
        ok = block(d, b);
    if (d->first_frame && ok && d->frame_empty) {
        d->drop++; // the encoder's priming frame
        d->start_drop++;
    }
    d->first_frame = false;
    if (d->drop > 0) {
        d->drop--;
    } else {
        float *o = out + (size_t)*produced * (size_t)ch;
        for (int c = 0; c < ch; c++)
            for (int i = 0; i < F; i++)
                o[(size_t)i * (size_t)ch + (size_t)c] = ok ? d->over[c][i] : 0;
        *produced += F;
    }
    for (int c = 0; c < ch; c++) {
        memmove(d->over[c], d->over[c] + F, (size_t)F * sizeof(float));
        memset(d->over[c] + F, 0, (size_t)F * sizeof(float));
    }
    return ok;
}

static void lose_state(WmaDecoder *d)
{
    d->carry_len = 0;
    d->reset_sizes = true;
    d->prev_k = d->cur_k = d->next_k = 0;
    for (int c = 0; c < d->channels; c++) {
        memset(d->over[c], 0, 2 * (size_t)d->frame_len * sizeof(float));
        d->exps_n[c] = 0;
    }
}

int wma_decode(WmaDecoder *d, const uint8_t *data, size_t size, float *out, bool *damaged)
{
    *damaged = false;
    if (size < (size_t)d->block_align)
        return -1;
    size = (size_t)d->block_align;
    memcpy(d->buf, data, size);
    memset(d->buf + size, 0, PAD);
    Bits b = { d->buf, size * 8, 0 };
    int produced = 0;
    if (!d->reservoir) { // a superframe is one frame (block sizes carry on from the one before)
        if (!frame(d, &b, out, &produced)) {
            *damaged = true;
            lose_state(d);
        }
        return produced;
    }
    get(&b, 4); // superframe index
    int count = (int)get(&b, 4), head = 8 + d->offset_bits + 3;
    size_t off = get(&b, d->offset_bits + 3);
    int frames = count - (d->carry_len ? 0 : 1);
    bool ok = (size_t)head + off <= size * 8;
    if (ok && d->carry_len) {
        // the frame begun in the last superframe: its bits there and the first `off` here
        size_t whole = off / 8, at = d->carry_len;
        int shift = head & 7;
        const uint8_t *src = d->buf + head / 8;
        for (size_t i = 0; i < whole + 1; i++)
            d->carry[at + i] = (uint8_t)(src[i] << shift | (shift ? src[i + 1] >> (8 - shift) : 0));
        size_t bits = at * 8 + off;
        memset(d->carry + (bits + 7) / 8, 0, PAD);
        if (off % 8) // only the first `off` bits of the last byte belong to the frame
            d->carry[bits / 8] &= (uint8_t)(0xff << (8 - off % 8));
        Bits c = { d->carry, bits, (size_t)d->carry_skip };
        ok = frame(d, &c, out, &produced);
        frames--;
    }
    int done = 0;
    if (ok) {
        d->reset_sizes = true;
        b.pos = (size_t)head + off;
        while (ok && done < frames) {
            ok = frame(d, &b, out, &produced); // (a damaged one comes out as silence)
            done++;
        }
    }
    if (!ok || b.pos > b.bits) {
        // damaged: silence for the frames left, and the next superframe starts afresh
        *damaged = true;
        lose_state(d);
        int F = d->frame_len, left = frames - done;
        for (; left > 0 && produced + F <= wma_max_samples(d); left--) {
            memset(out + (size_t)produced * (size_t)d->channels, 0, (size_t)F * (size_t)d->channels * sizeof(float));
            produced += F;
        }
        return produced;
    }
    // the rest begins the frame that ends in the next superframe
    d->carry_skip = (int)(b.pos & 7);
    d->carry_len = size - b.pos / 8;
    memcpy(d->carry, d->buf + b.pos / 8, d->carry_len);
    return produced;
}

// ---------------------------------------------------------------------------
// Set-up

bool wma_superframes(const WmaDecoder *d)
{
    return d->reservoir;
}

int wma_frame_len(const WmaDecoder *d)
{
    return d->frame_len;
}

int wma_start_drop(const WmaDecoder *d)
{
    return d->start_drop;
}

int wma_max_samples(const WmaDecoder *d)
{
    return 16 * d->frame_len;
}

void wma_reset(WmaDecoder *d)
{
    lose_state(d);
    d->drop = 1;
    d->first_frame = false;
}

void wma_destroy(WmaDecoder *d)
{
    if (!d)
        return;
    rt_free(d->sf.tab);
    rt_free(d->coef[0].tab);
    rt_free(d->coef[1].tab);
    rt_free(d->hgain.tab);
    rt_free(d->lev);
    for (int k = 0; k < MAX_SIZES; k++) {
        rt_free(d->slope[k]);
        rt_free(d->lsp_cos[k]);
        mdct_free(&d->mdct[k]);
    }
    for (int c = 0; c < 2; c++) {
        rt_free(d->over[c]);
        rt_free(d->exps[c]);
        rt_free(d->coef_buf[c]);
    }
    rt_free(d->time);
    rt_free(d->carry);
    rt_free(d->buf);
    rt_free(d);
}

static bool code_table(Vlc *v, const WmaCode *codes, int n)
{
    uint32_t c[1400];
    uint8_t l[1400];
    if (n > 1400)
        return false;
    for (int i = 0; i < n; i++) {
        c[i] = codes[i].code;
        l[i] = codes[i].len;
    }
    return vlc_build(v, 11, n, c, l);
}

WmaDecoder *wma_create(const WmaFormat *f, char *err, size_t errcap)
{
    int version = f->tag == 0x160 ? 1 : f->tag == 0x161 ? 2 : 0;
    if (!version) {
        rt_snprintf(err, errcap, "WMA format 0x%x is not WMA 1 or 2", f->tag);
        return NULL;
    }
    if (f->channels < 1 || f->channels > 2 || f->rate < 4000 || f->rate > (version == 1 ? 48000 : 96000)
        || f->bitrate <= 0 || f->block_align <= 0 || f->block_align > 65536 || f->extra_size < (version == 1 ? 4 : 6)) {
        rt_snprintf(err, errcap, "WMA %d with %d channels at %d Hz, block %d", version, f->channels, f->rate,
                    f->block_align);
        return NULL;
    }
    // the encoding options: WMA 1 has them after 2 bytes of samples per block, WMA 2 after 4
    int flags = version == 1 ? f->extra[2] | f->extra[3] << 8 : f->extra[4] | f->extra[5] << 8;
    if (version == 1 && (flags & 6)) {
        // superframes and block switching in WMA 1 don't decode the way they do in WMA 2, and no WMA 1 file seen
        // uses them
        rt_snprintf(err, errcap, "WMA 1 with %s", flags & 2 ? "superframes" : "block switching");
        return NULL;
    }
    // bits per sample, against which noise coding and the code tables are chosen
    double bps = (double)f->bitrate / ((double)f->channels * f->rate), bps1 = f->channels == 2 ? bps * 1.6 : bps;
    int r = f->rate, rclass;
    if (version == 1) // the rates themselves; others take the last rule
        rclass = r == 44100 || r == 22050 || r == 16000 || r == 11025 || r == 8000 ? r : 0;
    else
        rclass = r >= 44100 ? 44100 : r >= 22050 ? 22050 : r >= 16000 ? 16000 : r >= 11025 ? 11025 : 8000;
    bool noise = rclass == 44100 ? bps1 < 0.61 : rclass == 22050 ? bps1 < 1.16 : rclass == 8000 ? bps <= 0.75 : true;
    // and where its high bands start, as a fraction of the Nyquist frequency
    double high = rclass == 44100 ? 0.4
                  : rclass == 22050 ? (bps1 >= 0.72 ? 0.7 : 0.6)
                  : rclass == 16000 ? (bps > 0.5 ? 0.5 : 0.3)
                  : rclass == 11025 ? 0.7
                  : rclass == 8000 ? (bps <= 0.625 ? 0.5 : 0.65)
                                    : (bps >= 0.8 ? 0.75 : bps >= 0.6 ? 0.6 : 0.5);
    double high_hz = r * 0.5 * high;
    WmaDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->version = version;
    d->noise = noise;
    d->seed = 1;
    d->noise_scale = flags & 1 ? 0.02f : 0.04f;
    d->rate = r;
    d->channels = f->channels;
    d->bitrate = f->bitrate;
    d->block_align = f->block_align;
    if (version == 1)
        d->frame_bits = r <= 16000 ? 9 : r <= 32000 ? 10 : 11;
    else
        d->frame_bits = r <= 16000 ? 9 : r <= 22050 ? 10 : r <= 48000 ? 11 : 12;
    d->frame_len = 1 << d->frame_bits;
    d->lsp = !(flags & 1);
    d->reservoir = flags & 2;
    d->variable = flags & 4;
    if (d->variable) {
        int nb = ((flags >> 3) & 3) + 1;
        if (f->bitrate / f->channels >= 32000)
            nb += 2;
        d->nb_sizes = RT_MIN(nb, d->frame_bits - 7) + 1;
    } else {
        d->nb_sizes = 1;
    }
    d->size_bits = 0;
    while ((1 << d->size_bits) < d->nb_sizes)
        d->size_bits++;
    int bytes = (int)(bps * d->frame_len / 8.0 + 0.5);
    d->offset_bits = 2;
    while (bytes > 1) {
        bytes >>= 1;
        d->offset_bits++;
    }
    int t = r < 32000 || bps1 >= 1.16 ? 0 : bps1 >= 0.72 ? 1 : 2;
    static const WmaCode *const sets[3][2] = { { wma_code_a0, wma_code_a1 }, { wma_code_b0, wma_code_b1 },
                                               { wma_code_c0, wma_code_c1 } };
    static const int sizes[3][2] = { { RT_COUNTOF(wma_code_a0), RT_COUNTOF(wma_code_a1) },
                                     { RT_COUNTOF(wma_code_b0), RT_COUNTOF(wma_code_b1) },
                                     { RT_COUNTOF(wma_code_c0), RT_COUNTOF(wma_code_c1) } };
    uint32_t sfc[121];
    uint8_t sfl[121];
    for (int i = 0; i < 121; i++) {
        sfc[i] = sf_code[i];
        sfl[i] = sf_bits[i];
    }
    bool ok = vlc_build(&d->sf, 11, 121, sfc, sfl);
    if (ok && noise) {
        uint32_t hc[37];
        uint8_t hl[37];
        for (int i = 0; i < 37; i++) {
            hc[i] = wma_hgain[i].code;
            hl[i] = wma_hgain[i].len;
        }
        ok = vlc_build(&d->hgain, 8, 37, hc, hl);
    }
    for (int i = 0; i < 2 && ok; i++) {
        d->codes[i] = sets[t][i];
        ok = code_table(&d->coef[i], sets[t][i], sizes[t][i]);
    }
    for (int i = 0; i < 256; i++)
        d->ratio[i] = (float)rt_exp2(-i * 0.20762050593046014); // 10^(-i/16)
    // exponent bands and coefficient limits of each block size
    int sclass = r >= 44100 ? 44100 : r >= 32000 ? 32000 : r >= 22050 ? 22050 : 0;
    d->coef_start = version == 1 ? 3 : 0;
    for (int k = 0; k < d->nb_sizes && ok; k++) {
        int n = d->frame_len >> k, nb = 0;
        d->ncoef[k] = (d->frame_len - d->frame_len * 9 / 100) >> k;
        // WMA 1 codes three bins fewer at the top with VLC exponents, unless noise coding fills the top
        d->coef_end[k] = d->ncoef[k] - (version == 1 && !noise && !d->lsp ? 3 : 0);
        d->norm[k] = version == 1 ? 1 / rt_sqrt(n / 2) : 1.0 / (n / 2);
        const WmaBands *tab = NULL;
        for (size_t i = 0; version == 2 && i < RT_COUNTOF(wma_short_bands); i++)
            if (wma_short_bands[i].rate == sclass && wma_short_bands[i].block == n)
                tab = &wma_short_bands[i];
        if (version == 1) { // edges at the critical bands, to the nearest bin, while within the block, then the rest
            int lpos = 0;   // of it: none when an edge falls on its end (12 kHz at 24 kHz), but it has an exponent
            for (int i = 0; i < 25 && nb < 31; i++) {
                int pos = (int)(((int64_t)n * 2 * critical_hz[i] + r / 2) / r);
                if (pos > n)
                    break;
                d->bands[k][nb++] = (uint16_t)(pos - lpos);
                lpos = pos;
            }
            d->bands[k][nb++] = (uint16_t)(n - lpos);
        } else if (tab) {
            int sum = 0;
            for (; tab->sizes[nb]; nb++) {
                d->bands[k][nb] = tab->sizes[nb];
                sum += tab->sizes[nb];
            }
            d->bands[k][nb++] = (uint16_t)(n - sum);
            while (nb < tab->count)
                d->bands[k][nb++] = 0;
        } else { // edges at the critical bands, rounded to multiples of 4
            int lpos = 0;
            for (int i = 0; i < 25 && nb < 32; i++) {
                int pos = (int)(((int64_t)n * 2 * critical_hz[i] + (r << 1)) / (4 * (int64_t)r)) << 2;
                pos = RT_MIN(pos, n);
                if (pos > lpos)
                    d->bands[k][nb++] = (uint16_t)(pos - lpos);
                if (pos >= n)
                    break;
                lpos = pos;
            }
        }
        d->nbands[k] = nb;
        if (noise) { // the high bands: the exponent bands' parts between their start and the limit
            int start = (int)(n * 2 * high_hz / r + 0.5), pos = 0, nh = 0;
            for (int j = 0; j < nb; j++) {
                int a = RT_MAX(pos, start), z = RT_MIN(pos + d->bands[k][j], d->ncoef[k]);
                if (z > a && nh < MAX_HIGH) {
                    d->high_pos[k][nh] = (uint16_t)a;
                    d->high_size[k][nh++] = (uint16_t)(z - a);
                }
                pos += d->bands[k][j];
            }
            d->nhigh[k] = nh;
        }
        ok = mdct_init(&d->mdct[k], 2 * n) && (d->slope[k] = rt_alloc((size_t)n * sizeof(float)));
        for (int i = 0; ok && i < n; i++)
            d->slope[k][i] = (float)rt_sin(RT_PI * (i + 0.5) / (2 * n));
        if (ok && d->lsp) {
            ok = (d->lsp_cos[k] = rt_alloc((size_t)n * sizeof(float))) != NULL;
            for (int i = 0; ok && i < n; i++)
                d->lsp_cos[k][i] = (float)rt_cos(RT_PI * i / n);
        }
    }
    for (int c = 0; c < d->channels && ok; c++) {
        d->over[c] = rt_alloc(2 * (size_t)d->frame_len * sizeof(float));
        d->exps[c] = rt_alloc((size_t)d->frame_len * sizeof(float));
        d->coef_buf[c] = rt_alloc((size_t)d->frame_len * sizeof(float));
        ok = d->over[c] && d->exps[c] && d->coef_buf[c];
    }
    if (ok && d->channels == 1) // a mid/side flag never comes, but the side buffer is touched
        ok = (d->coef_buf[1] = rt_alloc((size_t)d->frame_len * sizeof(float))) != NULL;
    d->lev = ok ? rt_alloc((size_t)d->frame_len * sizeof(float)) : NULL;
    ok = ok && d->lev;
    d->time = ok ? rt_alloc(2 * (size_t)d->frame_len * sizeof(float)) : NULL;
    d->buf = ok ? rt_alloc((size_t)d->block_align + PAD) : NULL;
    d->carry = ok ? rt_alloc(2 * (size_t)d->block_align + 2 * PAD) : NULL;
    if (!ok || !d->time || !d->buf || !d->carry) {
        rt_strcpy(err, errcap, "out of memory");
        wma_destroy(d);
        return NULL;
    }
    lose_state(d);
    d->drop = d->start_drop = 1;
    d->first_frame = true;
    return d;
}
