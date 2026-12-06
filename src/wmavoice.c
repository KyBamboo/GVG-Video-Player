// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmavoice.c - the WMA Voice decoder. See wmavoice.h. Everything here was
// measured from Windows: crafted packets went into its decoder to see what
// came back, and its encoder made real streams. The probes and the table
// generator are in tools/wmaprobe (wmavoice_*.py); the tables are in
// wmavoice_tab.h.
//
// Codec data (46 bytes): bytes 18-21 hold flags (little-endian): bits 0-1
// pick the postfilter's layout (01: units of 20, 40 or 80 samples by bits
// 21-23 with the LPC at each unit's end and the frame's pitch; else the
// frame's blocks), 0x1000 16 LSPs (else 10), 0x2000 the second set of
// residual-LSP interpolation coefficients, 0x4000 the second LSP mean, bits
// 25-27 a mode (5-7 shape the output differently); then from byte 22, 17
// 3-bit values: frame type n gets the next code in group v (3 codes a group).
//
// Packet: 4 bits of sequence number, a bit saying its superframes code
// their LSPs per superframe (residual mode), the count of superframes that
// begin in it (6 bits, repeated while 63, summed), then 3 + ceil(log2(
// block_align)) bits saying how many bits at the payload's start finish a
// superframe begun before. Superframes follow each other at once.
//
// Superframe (480 samples, 3 frames of 160): a 1 (speech), a bit with a
// 12-bit count of samples to output after it; in residual mode the LSPs
// (10: 8,6,5,5 bits for the third frame's, 5 bits interpolation, 7,6,6 bits
// of residual for the first two; 16: 8,6,7,6,7 + 5 + 7,7,7); the frames;
// a bit with 4 bits r and then 10 (r + 1) bits of statistics (r > 0).
//
// Frame: independent LSPs when not residual (10: 8,6,5,5 bits, 16:
// 8,6,7,6,7), the frame type (up to five 11 prefixes then 2 bits, codes 0
// to 17; codes 18-21 are twelve 1s then 2 bits), then by type: silence (an
// 8-bit gain; comfort noise from a 1000-entry sequence at an offset from
// the frame count), hardcoded (2 blocks: an 8-bit offset into the same
// sequence and a 6-bit gain), AW (2 blocks, see aw_block) or pitch-predicted
// pulses in 2, 4 or 8 blocks: a pitch per frame (asymmetric: interpolated
// across the frame) or per block (8 bits for the first, deltas after, in
// quarter, half or whole samples), and per block 5 tracks of a sign and a
// position (5 - log2(blocks) bits; track k's pulse is at k + 5 x position),
// a second position for the first 1, 2 or 5 tracks, and a 7-bit gain index
// (the pitch gain and the log fixed-codebook gain, predicted from the last
// six block gains).
//
// LSPs: stages of vectors added up (in residual mode the third frame's;
// the first two interpolate between the last superframe's and it by a
// coefficient per LSP and add a residual), held at least 0.0125 pi apart
// and within 0.0015 pi of 0 and pi, interpolated to each block's middle.
//
// Postfilter, for every frame but silence (which leaves its state alone):
// per unit, the excitation is smoothed toward its own history a pitch back
// (pulse and AW frames: the lag within 3 of the pitch that correlates best,
// by up to 0.6 against 1), resynthesized at the unit's LPC, shaped by a
// filter made from that LPC's spectrum, and scaled by a gain that follows
// the ratio of the synthesis' magnitude sum to the shaped one's with a
// 0.99 per-sample smoothing.
#ifdef WMAVOICE_PROBES
#define WV_TABLE // the measured tables can be changed by the probes
#endif
#include "wmavoice.h"
#include "wmavoice_tab.h"

#define PAD 8             // zero bytes after bit buffers
#define MAX_LSPS 16
#define FRAME 160
#define SUPER 480
#define HIST 640          // excitation history (the longest pitch, 409 at 22.05 kHz, + filter taps)
#define MAX_UNIT 80       // the longest postfilter unit

// Fixed-codebook gain prediction: weights of the last six block gains (newest first) and the offset of the log gain.
static const double gain_weights[6] = { 0.8169, -0.06545, 0.1726, 0.0185, -0.0359, 0.0458 };
#define GAIN_OFFSET 5.1562971095

#ifdef WMAVOICE_PROBES
// Probes (tools/wmaprobe/wmavoicetest.c): the synthesis before the postfilter instead of the output; per superframe
// its start and end bit and frame types; per postfilter unit whether it was smoothed, its pitch, its LPC, then
// (20 floats a unit) the gain control's ratio and its gain at the unit's end.
bool wmavoice_probe_raw;
int wmavoice_probe_sf[1 << 14], wmavoice_probe_sf_n;
float wmavoice_probe_units[1 << 16];
int wmavoice_probe_units_n;
#endif

typedef struct Bits {
    const uint8_t *p;
    size_t bits;          // bits readable
    size_t pos;
    size_t size;          // bytes readable (PAD included); past them reads give zeros
} Bits;

typedef struct BitBuf {
    uint8_t *p;
    size_t bits, cap;
} BitBuf;

enum { ACB_NONE, ACB_ASYM, ACB_HAMMING };
enum { FCB_SILENCE, FCB_HARD, FCB_AW, FCB_PULSES };

typedef struct FrameType {
    uint8_t blocks, acb, fcb, dbl;
} FrameType;

static const FrameType frame_types[17] = {
    { 1, ACB_NONE, FCB_SILENCE, 0 }, { 2, ACB_NONE, FCB_HARD, 0 },
    { 2, ACB_ASYM, FCB_AW, 0 }, { 2, ACB_ASYM, FCB_PULSES, 2 }, { 2, ACB_ASYM, FCB_PULSES, 5 },
    { 4, ACB_ASYM, FCB_PULSES, 0 }, { 4, ACB_ASYM, FCB_PULSES, 2 }, { 4, ACB_ASYM, FCB_PULSES, 5 },
    { 2, ACB_HAMMING, FCB_PULSES, 0 }, { 2, ACB_HAMMING, FCB_PULSES, 2 }, { 2, ACB_HAMMING, FCB_PULSES, 5 },
    { 4, ACB_HAMMING, FCB_PULSES, 0 }, { 4, ACB_HAMMING, FCB_PULSES, 2 }, { 4, ACB_HAMMING, FCB_PULSES, 5 },
    { 8, ACB_HAMMING, FCB_PULSES, 0 }, { 8, ACB_HAMMING, FCB_PULSES, 2 }, { 8, ACB_HAMMING, FCB_PULSES, 5 },
};

struct WmaVoiceDecoder {
    int rate, block_align, lsps, spill_bits;
    bool def_mode, q_mode;
    int shape;            // shaping curve and tilt: 0 for modes 0-4, 1-3 for modes 5-7
    int pf_unit;          // postfilter units: 0 the frame's blocks (LPC at their middle), else this many samples
    int8_t vbm[24];       // code -> frame type, -1 unused
    int min_pitch, max_pitch, pitch_bits;
    int conv[4], dhr, dbits, brange, bbits;
    // packets
    uint8_t *pkt;
    BitBuf acc;           // the superframes begun in the last packet, and what later packets bring of them
    BitBuf ready;         // whole superframes to decode
    size_t rpos;
    int ready_count, acc_count;
    bool acc_residual, ready_residual;
    int last_seq;
    bool lost, ended;
    // decoder state
    double prev_lsf[MAX_LSPS];     // the last frame's LSFs
    float exc[HIST + FRAME];       // excitation history then the frame being made
    float syn_mem[MAX_LSPS];       // synthesis filter memory, [0] the latest
    int last_pitch, last_acb;
    float gain_pred[6];
    int frame_cntr;
    // postfilter
    float pf_exc[HIST + FRAME];    // the excitation of the postfiltered frames, then this frame's
    float pf_syn_mem[MAX_LSPS];    // the resynthesis memory
    float pf_cache[128];           // the shaping filter's output beyond the last unit
    float agc;
};

// ---------------------------------------------------------------------------
// Bits: most significant first

static inline uint32_t peek(const Bits *b, int n) // n <= 25
{
    size_t i = b->pos >> 3;
    uint32_t v = 0;
    if (i + 4 <= b->size) {
        const uint8_t *q = b->p + i;
        v = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
    } else {
        for (int k = 0; k < 4; k++)
            v = v << 8 | (i + (size_t)k < b->size ? b->p[i + (size_t)k] : 0);
    }
    return n ? (v << (b->pos & 7)) >> (32 - n) : 0;
}

static inline uint32_t get(Bits *b, int n)
{
    uint32_t v = peek(b, n);
    b->pos += (size_t)n;
    return v;
}

static inline uint32_t get_long(Bits *b, int n) // n <= 32
{
    if (n <= 16)
        return get(b, n);
    uint32_t hi = get(b, n - 16); // first, in a statement of its own (C leaves an expression's order open)
    return hi << 16 | get(b, 16);
}

static int ceil_log2(uint32_t v) // ceil(log2(v)), 0 for 0 and 1
{
    return v > 1 ? 32 - __builtin_clz(v - 1) : 0;
}

static bool bb_reserve(BitBuf *bb, size_t bits)
{
    size_t need = (bits + 7) / 8 + PAD;
    if (need <= bb->cap)
        return true;
    size_t cap = RT_MAX(need, 2 * bb->cap);
    uint8_t *p = rt_realloc(bb->p, cap);
    if (!p)
        return false;
    memset(p + bb->cap, 0, cap - bb->cap);
    bb->p = p;
    bb->cap = cap;
    return true;
}

// Appends bits [at, at + n) of src (which has a byte to spare after them).
static bool bb_append(BitBuf *bb, const uint8_t *src, size_t at, size_t n)
{
    size_t to = bb->bits, end = to + n;
    if (!bb_reserve(bb, end))
        return false;
    uint8_t *dst = bb->p;
    dst[to >> 3] &= (uint8_t)(0xff00 >> (to & 7));
    memset(dst + (to >> 3) + 1, 0, bb->cap - (to >> 3) - 1);
    for (size_t i = 0; i < n; i += 8) {
        size_t a = at + i, t = to + i;
        uint32_t v = ((uint32_t)src[a >> 3] << 8 | src[(a >> 3) + 1]) >> (8 - (a & 7)) & 0xff;
        if (n - i < 8)
            v &= (0xff00u >> (n - i)) & 0xff;
        dst[t >> 3] |= (uint8_t)(v >> (t & 7));
        if (t & 7)
            dst[(t >> 3) + 1] |= (uint8_t)(v << (8 - (t & 7)));
    }
    bb->bits = end;
    return true;
}

// ---------------------------------------------------------------------------
// Math

static double dabs(double x)
{
    return x < 0 ? -x : x;
}

static double dexp(double x)
{
    return rt_exp2(x * 1.4426950408889634);
}

static double dlog(double x) // natural log, x > 0
{
    int e = 0;
    while (x > 2) {
        x *= 0.5;
        e++;
    }
    while (x < 1) {
        x *= 2;
        e--;
    }
    // ln(x) for x in [1, 2): atanh series in y = (x - 1) / (x + 1)
    double y = (x - 1) / (x + 1), y2 = y * y, t = y, sum = 0;
    for (int k = 1; k < 40; k += 2) {
        sum += t / k;
        t *= y2;
    }
    return 2 * sum + e * 0.6931471805599453;
}

// One sample of in[] delayed by frac / prec more: taps in[i] * c[prec i + frac] and in[-i - 1] * c[prec (i + 1) -
// frac], i < len.
static float interpolate(const float *in, const float *c, int prec, int frac, int len)
{
    double v = 0;
    for (int i = 0; i < len; i++) {
        v += in[i] * c[prec * i + frac];
        v += in[-i - 1] * c[prec * (i + 1) - frac];
    }
    return (float)v;
}

// ---------------------------------------------------------------------------
// LSPs

static void stabilize(double *w, int p)
{
    w[0] = RT_MAX(w[0], 0.0015 * RT_PI);
    for (int n = 1; n < p; n++)
        w[n] = RT_MAX(w[n], w[n - 1] + 0.0125 * RT_PI);
    w[p - 1] = RT_MIN(w[p - 1], 0.9985 * RT_PI);
    for (int n = 1; n < p; n++) { // out of order: sort
        if (w[n] < w[n - 1]) {
            for (int m = 1; m < p; m++) {
                double t = w[m];
                int l = m - 1;
                for (; l >= 0 && w[l] > t; l--)
                    w[l + 1] = w[l];
                w[l + 1] = t;
            }
            break;
        }
    }
}

static void lsp_independent(const WmaVoiceDecoder *d, Bits *b, double *w)
{
    if (d->lsps == 10) {
        int v0 = (int)get(b, 8), v1 = (int)get(b, 6), v2 = (int)get(b, 5), v3 = (int)get(b, 5);
        for (int n = 0; n < 10; n++)
            w[n] = wv_lsp10i_0[v0][n] + wv_lsp10i_1[v1][n] + wv_lsp10i_2[v2][n] + wv_lsp10i_3[v3][n]
                   + (d->def_mode ? wv_lsp10_def[n] : 0);
    } else {
        int v0 = (int)get(b, 8), v1 = (int)get(b, 6), v2 = (int)get(b, 7), v3 = (int)get(b, 6), v4 = (int)get(b, 7);
        for (int n = 0; n < 16; n++)
            w[n] = wv_lsp16i_0[v0][n] + wv_lsp16i_1[v1][n] + wv_lsp16i_2[v2][n] + wv_lsp16i_3[v3][n]
                   + wv_lsp16i_4[v4][n] + (d->def_mode ? wv_lsp16_def[n] : 0);
    }
    stabilize(w, d->lsps);
}

// Residual mode: the superframe's three LSF sets.
static void lsp_residual(const WmaVoiceDecoder *d, Bits *b, double w[3][MAX_LSPS])
{
    int p = d->lsps, q = d->q_mode;
    lsp_independent(d, b, w[2]);
    int j = (int)get(b, 5);
    for (int f = 0; f < 2; f++)
        for (int n = 0; n < p; n++) {
            double i = w[2][n], old = d->prev_lsf[n];
            w[f][n] = i + (p == 10 ? wv_lsp10r_ipol[q][j][f][n] : wv_lsp16r_ipol[q][j][f][n]) * (old - i);
        }
    if (p == 10) {
        int r0 = (int)get(b, 7), r1 = (int)get(b, 6), r2 = (int)get(b, 6);
        for (int f = 0; f < 2; f++)
            for (int n = 0; n < 10; n++)
                w[f][n] += wv_lsp10r_0[r0][10 * f + n] + wv_lsp10r_1[r1][10 * f + n] + wv_lsp10r_2[r2][10 * f + n];
    } else {
        int r0 = (int)get(b, 7), r1 = (int)get(b, 7), r2 = (int)get(b, 7);
        for (int f = 0; f < 2; f++)
            for (int n = 0; n < 16; n++)
                w[f][n] += wv_lsp16r_0[r0][16 * f + n] + wv_lsp16r_1[r1][16 * f + n] + wv_lsp16r_2[r2][16 * f + n];
    }
    stabilize(w[0], p);
    stabilize(w[1], p);
}

// LSFs to the coefficients a[0..p-1] of A(z) = 1 + sum a[k-1] z^-k.
static void lsf_to_lpc(const double *w, int p, float *a)
{
    double pp[MAX_LSPS + 3] = { 1 }, qq[MAX_LSPS + 3] = { 1 };
    int np = 1;
    for (int k = 0; k < p / 2; k++) {
        double cp = -2 * rt_cos(w[2 * k]), cq = -2 * rt_cos(w[2 * k + 1]);
        double tp[MAX_LSPS + 3] = { 0 }, tq[MAX_LSPS + 3] = { 0 };
        for (int i = 0; i < np; i++) {
            tp[i] += pp[i];
            tp[i + 1] += cp * pp[i];
            tp[i + 2] += pp[i];
            tq[i] += qq[i];
            tq[i + 1] += cq * qq[i];
            tq[i + 2] += qq[i];
        }
        np += 2;
        memcpy(pp, tp, sizeof(pp));
        memcpy(qq, tq, sizeof(qq));
    }
    // A = (P (1 + z^-1) + Q (1 - z^-1)) / 2
    for (int i = 1; i <= p; i++)
        a[i - 1] = (float)((pp[i] + pp[i - 1] + qq[i] - qq[i - 1]) / 2);
}

// The LPC fac of the way from the last frame's LSFs to this one's.
static void interp_lpc(const double *prev, const double *cur, int p, double fac, float *a)
{
    double w[MAX_LSPS];
    for (int n = 0; n < p; n++)
        w[n] = prev[n] + fac * (cur[n] - prev[n]);
    lsf_to_lpc(w, p, a);
}

// ---------------------------------------------------------------------------
// Excitation

// Comfort-noise offset for block `block` of `size` samples.
static int noise_offset(int frame_cntr, int block, int size)
{
    uint32_t x = ((uint32_t)block * 1877 + (uint32_t)frame_cntr) % 0xffff;
    uint32_t y = (x % 9) * 5 + 6;
    uint32_t z = (uint32_t)(((uint64_t)x * 49995u) / y) & 0xffff;
    return (int)(z % (uint32_t)(1000 - size));
}

static void pulses(Bits *b, const FrameType *ft, int size, float *v)
{
    int ob = 5 - __builtin_ctz(ft->blocks);
    memset(v, 0, (size_t)size * sizeof(float));
    for (int k = 0; k < 5; k++) {
        float sign = get(b, 1) ? 1.0f : -1.0f;
        int p1 = (int)get(b, ob);
        v[k + 5 * p1] += sign;
        if (k < ft->dbl) {
            int p2 = (int)get(b, ob);
            v[k + 5 * p2] += p1 >= p2 ? sign : -sign;
        }
    }
}

// AW frames: a pulse train at the pitch from a coded start, pulses spread around each train pulse, and one more
// pulse (repeated at the pitch) at the n-th free position.
typedef struct Aw {
    bool ext;
    int range;            // positions each train pulse spreads over (16 or 24)
    int n[2], first[2];   // train pulses in each block, the first's spread start (relative to the block)
    int next;             // block 1's single-pulse start, from block 0's
} Aw;

// Where the train starts, by the 6(+2)-bit code (every entry checked against Windows).
static const int16_t aw_start[94] = {
    -11, -9, -7, -5, -3, -1, 1, 3, 5, 7, 9, 11, 13, 15, 18, 17, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 35, 37, 39, 41, 43, 45, 47, 49, 51, 53, 55, 57, 59, 61, 63, 65, 67, 69, 71, 73, 75, 77, 79, 81, 83, 85,
    87, 89, 91, 93, 95, 97, 99, 101, 103, 105, 107, 109, 111, 113, 115, 117, 119, 121, 123, 125, 127, 129, 131, 133,
    135, 137, 139, 141, 143, 145, 147, 149, 151, 153, 155, 157, 159,
};

static void aw_coords(Aw *aw, Bits *b, const int *pitch)
{
    int code = (int)get(b, 6);
    aw->ext = code >= 54;
    if (aw->ext)
        code += (code - 54) * 3 + (int)get(b, 2);
    int start = aw_start[RT_MIN(code, 93)];
    aw->range = RT_MIN(pitch[0], pitch[1]) > 32 ? 24 : 16;
    int off = start;
    while (off < 0)
        off += pitch[0];
    aw->n[0] = RT_MAX((pitch[0] - 1 + FRAME / 2 - off) / pitch[0], 0);
    aw->first[0] = off - aw->range / 2;
    off += aw->n[0] * pitch[0];
    aw->n[1] = (pitch[1] - 1 + FRAME - off) / pitch[1];
    aw->first[1] = off - (FRAME + aw->range) / 2;
    if (start < FRAME / 2) {
        while (aw->first[1] - pitch[1] + aw->range > 0)
            aw->first[1] -= pitch[1];
        if (start < 0)
            while (aw->first[0] - pitch[0] + aw->range > 0)
                aw->first[0] -= pitch[0];
    }
    aw->next = 0;
}

static void add_pulse(float *v, int x, float y, int lag, bool repeat)
{
    for (; x < FRAME / 2; x += lag) {
        if (x >= 0)
            v[x] += y;
        if (!repeat)
            break;
    }
}

// One AW block: the spreads' field (10 bits in block 0 of an extended code, else 12), the single pulse's index (5
// bits in block 0 and 3 in block 1 after a train in block 0, else 4) and sign, then (read by the caller) the gain.
static void aw_block(Aw *aw, Bits *b, int blk, int lag, float *v)
{
    int size = FRAME / 2;
    memset(v, 0, (size_t)size * sizeof(float));
    int val = (int)get(b, 12 - 2 * (aw->ext && blk == 0));
    // the single pulse: the index-th free position from a start around the train (around block 0's single pulse
    // repeated, in block 1 after a train in block 0); the train's spreads aren't free but in that case
    bool free_pos[FRAME / 2];
    for (int i = 0; i < size; i++)
        free_pos[i] = true;
    int off = aw->first[blk];
    if (aw->n[blk] > 0)
        while (off + aw->range < 1)
            off += lag;
    int range = aw->n[0] > 0 ? (blk == 0 ? 32 : 8) : 16;
    if (blk == 1 && aw->n[0] > 0 && aw->n[blk] > 0)
        off = aw->next;
    int start = aw->n[blk] > 0 ? off - range / 2 : 0;
    if (aw->n[blk] > 0 && (blk == 0 || aw->n[0] == 0))
        for (int x = off; x < size; x += lag)
            for (int i = x; i < x + aw->range && i < size; i++)
                if (i >= 0)
                    free_pos[i] = false;
    int aidx = (int)get(b, aw->n[0] > 0 ? 5 - 2 * blk : 4);
    int found = -1, cnt = 0;
    for (int pos = start; cnt <= aidx; pos++) {
        int x = pos;
        while (x < 0)
            x += lag;
        if (x >= size) { // past the block: the first free position from its start
            x = -1;
            for (int i = 0; i < size && x < 0; i++)
                if (free_pos[i])
                    x = i;
            if (x < 0) { // none left: position 0
                found = 0;
                cnt = aidx + 1;
                break;
            }
        }
        if (free_pos[x]) {
            free_pos[x] = false;
            cnt++;
            found = x;
        }
    }
    float sgn = get(b, 1) ? -1.0f : 1.0f;
    if (cnt > aidx) {
        add_pulse(v, found, sgn, lag, true);
        int r = (size - found) % lag;
        aw->next = r ? lag - r : 0;
    }
    // the train's spread pulses: per train pulse 3 (range 24) or 4 offsets with signs
    if (aw->n[blk] > 0) {
        int np = aw->range == 24 ? 3 : 4, vm = aw->range == 24 ? 8 : 4, im = aw->range == 24 ? 7 : 3;
        int sh = aw->range == 24 ? 4 : 3;
        for (int k = np - 1; k >= 0; k--, val >>= sh) {
            int x = (val & im) * np + k + aw->first[blk];
            while (x < 0)
                x += lag;
            add_pulse(v, x, val & vm ? -1.0f : 1.0f, lag, true);
        }
    } else { // no train in the block: two pulses, delta apart
        int num = (val & 0x1ff) >> 1, delta, idx;
        if (num < 79) {
            delta = 1;
            idx = num + 1;
        } else if (num < 2 * 78) {
            delta = 3;
            idx = num + 1 - 77;
        } else if (num < 3 * 77) {
            delta = 5;
            idx = num + 1 - 2 * 76;
        } else {
            delta = 7;
            idx = num + 1 - 3 * 75;
        }
        float y = val & 0x200 ? -1.0f : 1.0f;
        add_pulse(v, idx - delta, y, lag, false);
        add_pulse(v, idx, val & 1 ? -y : y, lag, false);
    }
}

// Block pitch (Hamming frames) in quarter samples.
static int conv_pitch(const WmaVoiceDecoder *d, int bp)
{
    const int *c = d->conv;
    int t1 = (c[1] - c[0]) << 2, t2 = (c[2] - c[1]) << 1, t3 = c[3] - c[2] + 1;
    if (bp < t1)
        return (c[0] << 2) + bp;
    bp -= t1;
    if (bp < t2)
        return (c[1] << 2) + (bp << 1);
    bp -= t2;
    if (bp < t3)
        return (c[2] + bp) << 2;
    return c[3] << 2;
}

// ---------------------------------------------------------------------------
// Synthesis and postfilter

static void synthesize(float *mem, const float *a, int p, const float *e, float *out, int n)
{
    for (int k = 0; k < n; k++) {
        double v = e[k];
        for (int i = 0; i < p; i++)
            v -= a[i] * mem[i];
        for (int i = p - 1; i > 0; i--)
            mem[i] = mem[i - 1];
        mem[0] = (float)v;
        out[k] = (float)v;
    }
}

// Smoothing of the excitation toward its history at the lag within 3 of the pitch that correlates best: false when
// none does.
static bool smooth(const WmaVoiceDecoder *d, int pitch, const float *in, float *out, int n)
{
    int lo = RT_MAX(d->min_pitch, pitch - 3), hi = RT_MIN(d->max_pitch, pitch + 3);
    double best = 0;
    int lag = 0;
    for (int l = lo; l <= hi; l++) {
        double dot = 0;
        for (int k = 0; k < n; k++)
            dot += (double)in[k] * in[k - l];
        if (dot > best) {
            best = dot;
            lag = l;
        }
    }
    if (best <= 0)
        return false;
    double en = 0;
    for (int k = 0; k < n; k++)
        en += (double)in[k - lag] * in[k - lag];
    if (en <= 0)
        return false;
    double g = best <= en ? en / (en + 0.6 * best) : 1 / 1.6;
    for (int k = 0; k < n; k++)
        out[k] = (float)(in[k - lag] + g * (in[k] - in[k - lag]));
    return true;
}

// In-place complex FFT of WIENER_N points (inverse: conjugate twiddles, no scaling).
#define WIENER_N 128

static void fft(double *re, double *im, bool inverse)
{
    int n = WIENER_N;
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = (inverse ? 2 : -2) * RT_PI / len;
        double wr = rt_cos(ang), wi = rt_sin(ang);
        for (int i = 0; i < n; i += len) {
            double cr = 1, ci = 0;
            for (int k = 0; k < len / 2; k++) {
                int u = i + k, v = i + k + len / 2;
                double tr = re[v] * cr - im[v] * ci, ti = re[v] * ci + im[v] * cr;
                re[v] = re[u] - tr;
                im[v] = im[u] - ti;
                re[u] += tr;
                im[u] += ti;
                double nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

// The shaping filter for LPC a, `taps` taps of unit energy, minimum phase: its log magnitude is a curve of the
// normalized log-spectral depth of A(z), times the spectrum's log range and k; by mode, that is scaled, a fixed curve
// over frequency is added, and tilts set by the range and the LPC's lag-1 correlation.
static void shaping(const WmaVoiceDecoder *d, const float *a, int p, double k, float *h, int taps)
{
    const float *eq = wv_shape_eq[d->shape], *tilt = wv_shape_tilt[d->shape];
    double scale = wv_shape_scale[d->shape];
    double c11 = 1, c01 = a[0];
    for (int i = 0; i < p; i++) {
        c11 += (double)a[i] * a[i];
        if (i + 1 < p)
            c01 += (double)a[i] * a[i + 1];
    }
    double r1 = c01 / c11;
    double re[WIENER_N] = { 0 }, im[WIENER_N] = { 0 };
    re[0] = 1;
    for (int i = 0; i < p; i++)
        re[i + 1] = a[i];
    fft(re, im, false);
    double lp[WIENER_N / 2 + 1], mx = -1e30, mn = 1e30;
    for (int n = 0; n <= WIENER_N / 2; n++) {
        double pw = re[n] * re[n] + im[n] * im[n];
        lp[n] = dlog(pw > 1e-30 ? pw : 1e-30) * 0.4342944819032518;
        mx = RT_MAX(mx, lp[n]);
        mn = RT_MIN(mn, lp[n]);
    }
    double range = mx - mn, t[3];
    for (int j = 0; j < 3; j++)
        t[j] = tilt[3 * j] + tilt[3 * j + 1] * range + tilt[3 * j + 2] * r1;
    for (int n = 0; n <= WIENER_N / 2; n++) {
        double depth = range > 0 ? (mx - lp[n]) / range : 0;
        double x = depth * 32 - 0.5;
        int i = (int)x;
        if (x < 0) {
            i = 0;
            x = 0;
        }
        if (i >= 31) {
            i = 30;
            x = 31;
        }
        double c = wv_shape_curve[i] + (x - i) * (wv_shape_curve[i + 1] - wv_shape_curve[i]), v = eq[n];
        for (int j = 0; j < 3; j++)
            v += t[j] * rt_cos((j + 1) * RT_PI * n / (WIENER_N / 2));
        re[n] = (scale * k * range * c + v) * 2.302585092994046; // ln |F|
        im[n] = 0;
        if (n && n < WIENER_N / 2) {
            re[WIENER_N - n] = re[n];
            im[WIENER_N - n] = 0;
        }
    }
    fft(re, im, true); // real cepstrum (times N)
    for (int n = 0; n < WIENER_N; n++) {
        double c = re[n] / WIENER_N;
        re[n] = n == 0 || n == WIENER_N / 2 ? c : n < WIENER_N / 2 ? 2 * c : 0;
        im[n] = 0;
    }
    fft(re, im, false); // the minimum-phase log spectrum
    for (int n = 0; n < WIENER_N; n++) {
        double mag = dexp(re[n]);
        double ph = im[n];
        re[n] = mag * rt_cos(ph);
        im[n] = mag * rt_sin(ph);
    }
    fft(re, im, true);
    double en = 0;
    for (int n = 0; n < taps; n++)
        en += re[n] * re[n];
    double g = en > 0 ? 1 / rt_sqrt(en) : 1;
    for (int n = 0; n < taps; n++)
        h[n] = (float)(re[n] * g);
}

// One postfilter unit of n samples: syn the synthesis, exc the excitation (its history before it), out the result.
static void postfilter(WmaVoiceDecoder *d, const float *a, int p, const float *syn, const float *exc, float *out,
                       int n, bool smoothed, int pitch)
{
#ifdef WMAVOICE_PROBES
    float *u = wmavoice_probe_units_n + 20 <= (1 << 16) ? wmavoice_probe_units + wmavoice_probe_units_n : NULL;
    if (u) {
        u[0] = smoothed;
        u[1] = (float)pitch;
        for (int i = 0; i < 16; i++)
            u[2 + i] = i < p ? a[i] : 0;
        wmavoice_probe_units_n += 20;
    }
#endif
    float tmp[MAX_UNIT];
    const float *src = exc;
    if (smoothed && smooth(d, pitch, exc, tmp, n))
        src = tmp;
    float pf[MAX_UNIT];
    synthesize(d->pf_syn_mem, a, p, src, pf, n);
    // shaping, overlap-added: this unit's filtered samples, plus what the last units' filters left over
    int taps = RT_MIN(127 - n, n - 1);
    float h[128];
    shaping(d, a, p, smoothed ? 5 / 14.7 : 5 / 13.0, h, taps);
    float conv[MAX_UNIT + 128];
    for (int k = 0; k < n + taps - 1; k++) {
        double v = 0;
        for (int j = 0; j < taps; j++)
            if (k - j >= 0 && k - j < n)
                v += h[j] * pf[k - j];
        conv[k] = (float)v;
    }
    // the gain control's ratio: of the magnitude sums of the synthesis and the shaped signal as 16-bit samples
    // (1 when the shaped one rounds to silence)
    double se = 0, pe = 0;
    float sh[MAX_UNIT];
    for (int k = 0; k < n; k++) {
        sh[k] = conv[k] + d->pf_cache[k];
        se += dabs((int)(syn[k] + (syn[k] < 0 ? -0.5f : 0.5f)));
        pe += dabs((int)(sh[k] + (sh[k] < 0 ? -0.5f : 0.5f)));
    }
    for (int k = 0; k < 128; k++)
        d->pf_cache[k] = (k + n < 128 ? d->pf_cache[k + n] : 0) + (k < taps - 1 ? conv[n + k] : 0);
    // the gain control
    double r = pe > 0 ? se / pe : 1, m = d->agc;
    for (int k = 0; k < n; k++) {
        m = 0.99 * m + 0.01 * r;
        out[k] = (float)(sh[k] * m);
    }
    d->agc = (float)m;
#ifdef WMAVOICE_PROBES
    if (u) {
        u[18] = (float)r;
        u[19] = (float)m;
    }
#endif
}

// ---------------------------------------------------------------------------
// Frames

static int frame_type(const WmaVoiceDecoder *d, Bits *b)
{
    for (int n = 0; n < 6; n++) {
        int v = (int)get(b, 2);
        if (v != 3)
            return d->vbm[3 * n + v];
    }
    return d->vbm[18 + get(b, 2)]; // twelve 1s and 2 bits: codes 18-21
}

static bool decode_frame(WmaVoiceDecoder *d, Bits *b, const double *lsf_res, int *type, float *out)
{
    int p = d->lsps;
    double lsf[MAX_LSPS];
    if (lsf_res)
        memcpy(lsf, lsf_res, (size_t)p * sizeof(double));
    else
        lsp_independent(d, b, lsf);
    int t = frame_type(d, b);
    *type = t;
    if (t < 0)
        return false;
    const FrameType *ft = &frame_types[t];
    int nb = ft->blocks, bs = FRAME / nb;
    int pitch[8] = { 0 }, cur = 0, diff_sh16 = 0;
    if (ft->acb == ACB_ASYM) {
        cur = d->min_pitch + (int)get(b, d->pitch_bits);
        cur = RT_MIN(cur, d->max_pitch - 1);
        int dp = cur > d->last_pitch ? cur - d->last_pitch : d->last_pitch - cur;
        if (d->last_acb == ACB_NONE || 20 * dp > cur + d->last_pitch)
            d->last_pitch = cur;
        int lb = __builtin_ctz((unsigned)nb) + 1;
        for (int n = 0; n < nb; n++) {
            int fac = 2 * n + 1;
            pitch[n] = (fac * cur + (2 * nb - fac) * d->last_pitch + nb) >> lb;
        }
        int num = (cur - d->last_pitch) * 65536; // the pitch's change per sample, rounded down (16 fraction bits)
        diff_sh16 = num >= 0 ? num / FRAME : -((-num + FRAME - 1) / FRAME);
    }
    Aw aw = { 0 };
    if (ft->fcb == FCB_AW)
        aw_coords(&aw, b, pitch);
    float *e = d->exc + HIST;
    int last_bp = 0;
    float sgain = 0;
    if (ft->fcb == FCB_SILENCE)
        sgain = wv_gain_silence[get(b, 8)];
    for (int blk = 0; blk < nb; blk++) {
        float *ex = e + blk * bs;
        if (ft->fcb == FCB_SILENCE || ft->fcb == FCB_HARD) {
            int o;
            float g;
            if (ft->fcb == FCB_SILENCE) {
                o = noise_offset(d->frame_cntr, blk, bs);
                g = sgain;
            } else {
                o = (int)get(b, 8);
                g = wv_gain_hard[get(b, 6)];
            }
            for (int k = 0; k < bs; k++)
                ex[k] = g * wv_seq[o + k];
            memset(d->gain_pred, 0, sizeof(d->gain_pred));
            continue;
        }
        int pq = 0;
        if (ft->acb == ACB_HAMMING) {
            // the pitch from the delta to the last block's (clamped for the next delta, not for this one)
            int bp = blk == 0 ? (int)get(b, d->bbits) : last_bp - d->dhr + (int)get(b, d->dbits);
            last_bp = RT_CLAMP(bp, d->dhr, d->brange - d->dhr);
            pq = conv_pitch(d, bp);
            pitch[blk] = pq >> 2;
        }
        float fcb[FRAME / 2];
        if (ft->fcb == FCB_AW)
            aw_block(&aw, b, blk, RT_MAX(pitch[blk], 1), fcb);
        else
            pulses(b, ft, bs, fcb);
        int gi = (int)get(b, 7);
        double pred = 0;
        for (int i = 0; i < 6; i++)
            pred += gain_weights[i] * d->gain_pred[i];
        double cb = wv_fcb_cb[gi];
        double gc = dexp(pred + GAIN_OFFSET + cb);
        double pe = RT_CLAMP(cb, -2.9957322736, 1.6094379124); // ln 0.05, ln 5
        int gw = 8 / nb;
        memmove(d->gain_pred + gw, d->gain_pred, (size_t)(6 - gw) * sizeof(float));
        for (int i = 0; i < gw; i++)
            d->gain_pred[i] = (float)pe;
        double gp = wv_acb_gain[gi];
        // adaptive codebook, sample by sample (the pitch can be shorter than the block)
        if (ft->acb == ACB_HAMMING) {
            int T = pq >> 2, fr = pq & 3;
            for (int k = 0; k < bs; k++)
                ex[k] = fr ? interpolate(ex + k - T, wv_ipol2, 4, fr, 8) : ex[k - T];
        } else {
            for (int k = 0; k < bs; k++) {
                int64_t psh = ((int64_t)d->last_pitch << 16) + (int64_t)diff_sh16 * (blk * bs + k);
                int T = (int)(psh >> 16);
                int fr = (int)(((psh & 0xffff) * 8 + 0x7fff) >> 16); // to the nearest eighth, halves down
                if (fr == 8) {
                    T++;
                    fr = 0;
                }
                ex[k] = interpolate(ex + k - T, wv_ipol1, 8, fr, 9);
            }
        }
        for (int k = 0; k < bs; k++)
            ex[k] = (float)(gp * ex[k] + gc * fcb[k]);
    }
    // synthesis, block by block at the block's interpolated LPC
    float syn[FRAME], a[MAX_LSPS];

    for (int blk = 0; blk < nb; blk++) {
        interp_lpc(d->prev_lsf, lsf, p, (blk + 0.5) / nb, a);
        synthesize(d->syn_mem, a, p, e + blk * bs, syn + blk * bs, bs);
    }
    // postfilter (not for silence, which leaves its state as it was)
    bool raw = ft->fcb == FCB_SILENCE;
#ifdef WMAVOICE_PROBES
    raw |= wmavoice_probe_raw;
#endif
    float *pe = d->pf_exc + HIST;
    if (raw) {
        for (int k = 0; k < FRAME; k++)
            out[k] = syn[k];

    } else {
        memcpy(pe, e, FRAME * sizeof(float));
        int un = d->pf_unit ? d->pf_unit : bs, count = FRAME / un;
        for (int u = 0; u < count; u++) {
            interp_lpc(d->prev_lsf, lsf, p, (u + (d->pf_unit ? 1.0 : 0.5)) / count, a);
            // the smoothing's pitch: the block's, or (with units of their own) the frame's
            int pk = d->pf_unit ? pitch[ft->acb == ACB_HAMMING ? 0 : nb - 1] : pitch[u];
            postfilter(d, a, p, syn + u * un, pe + u * un, out + u * un, un, ft->fcb >= FCB_AW, pk);
        }
    }
    // histories
    memmove(d->exc, d->exc + FRAME, HIST * sizeof(float));
    if (ft->fcb != FCB_SILENCE)
        memmove(d->pf_exc, d->pf_exc + FRAME, HIST * sizeof(float));
    memcpy(d->prev_lsf, lsf, (size_t)p * sizeof(double));
    d->last_acb = ft->acb;
    d->last_pitch = ft->acb == ACB_ASYM ? cur : ft->acb == ACB_HAMMING ? pitch[nb - 1] : 0;
    d->frame_cntr = (d->frame_cntr + 1) % 0xffff;
    return true;
}

static int superframe(WmaVoiceDecoder *d, Bits *b, bool residual, float *out)
{
    int types[3] = { -1, -1, -1 };
#ifdef WMAVOICE_PROBES
    int *tr = wmavoice_probe_sf_n + 5 <= (1 << 14) ? wmavoice_probe_sf + wmavoice_probe_sf_n : NULL;
    if (tr) {
        wmavoice_probe_sf_n += 5;
        tr[0] = (int)b->pos;
        for (int k = 1; k < 5; k++)
            tr[k] = -1;
    }
#define SF_TRACE()                                                                                                  \
    do {                                                                                                            \
        if (tr) {                                                                                                   \
            tr[1] = (int)b->pos;                                                                                    \
            for (int k = 0; k < 3; k++)                                                                             \
                tr[2 + k] = types[k];                                                                               \
        }                                                                                                           \
    } while (0)
#else
#define SF_TRACE() (void)types
#endif
    if (!get(b, 1))
        return -1;
    int n = SUPER;
    if (get(b, 1)) {
        n = (int)get(b, 12);
        if (n > SUPER)
            return -1;
    }
    double w[3][MAX_LSPS];
    if (residual)
        lsp_residual(d, b, w);
    float y[SUPER];
    for (int f = 0; f < 3; f++) {
        bool ok = decode_frame(d, b, residual ? w[f] : NULL, &types[f], y + FRAME * f);
        if (!ok) {
            SF_TRACE();
            return -1;
        }
    }
    if (get(b, 1)) {
        int r = (int)get(b, 4);
        if (r > 0)
            b->pos += (size_t)(10 * (r + 1));
    }
    SF_TRACE();
#undef SF_TRACE
    if (b->pos > b->bits)
        return -1;
    for (int k = 0; k < n; k++)
        out[k] = RT_CLAMP(y[k], -32768.0f, 32767.0f) * (1.0f / 32768);
    return n;
}

// ---------------------------------------------------------------------------
// Packets

static void reset_state(WmaVoiceDecoder *d)
{
    for (int n = 0; n < d->lsps; n++)
        d->prev_lsf[n] = RT_PI * (n + 1) / (d->lsps + 1);
    memset(d->exc, 0, sizeof(d->exc));
    memset(d->syn_mem, 0, sizeof(d->syn_mem));
    memset(d->gain_pred, 0, sizeof(d->gain_pred));
    memset(d->pf_exc, 0, sizeof(d->pf_exc));
    memset(d->pf_syn_mem, 0, sizeof(d->pf_syn_mem));
    memset(d->pf_cache, 0, sizeof(d->pf_cache));
    d->last_pitch = 0;
    d->last_acb = ACB_NONE;
    d->frame_cntr = 0;
    d->agc = 0;
}

static void lose(WmaVoiceDecoder *d)
{
    d->acc.bits = 0;
    d->acc_count = 0;
    d->lost = true;
}

static void promote(WmaVoiceDecoder *d)
{
    BitBuf t = d->ready;
    d->ready = d->acc;
    d->ready_count = d->acc_count;
    d->ready_residual = d->acc_residual;
    d->rpos = 0;
    d->acc = t;
    d->acc.bits = 0;
    d->acc_count = 0;
}

void wmavoice_packet(WmaVoiceDecoder *d, const uint8_t *data, size_t size)
{
    if (!data) { // the stream's end: what began in the last packet is whole
        if (d->acc_count)
            promote(d);
        d->ended = true;
        return;
    }
    d->ended = false;
    if (size < (size_t)d->block_align) {
        lose(d);
        return;
    }
    memcpy(d->pkt, data, (size_t)d->block_align);
    memset(d->pkt + d->block_align, 0, PAD);
    size_t nbits = (size_t)d->block_align * 8;
    Bits b = { d->pkt, nbits, 0, (size_t)d->block_align + PAD };
    int seq = (int)get(&b, 4);
    bool residual = get(&b, 1);
    int count = 0;
    for (int k = 0; k < 64; k++) {
        int v = (int)get(&b, 6);
        count += v;
        if (v != 63)
            break;
    }
    size_t spill = get_long(&b, d->spill_bits), hdr = b.pos;
    if (hdr >= nbits)
        return;
    size_t payload = nbits - hdr;
    if (d->last_seq >= 0 && seq != ((d->last_seq + 1) & 15))
        lose(d); // a packet missing: the superframe it carried part of is lost
    d->last_seq = seq;
    if (d->acc_count) { // finish what began before
        if (!bb_append(&d->acc, d->pkt, hdr, RT_MIN(spill, payload))) {
            lose(d);
            return;
        }
        if (spill >= payload)
            return; // it runs on: nothing begins here
        promote(d);
    }
    if (!count || spill >= payload)
        return;
    d->lost = false;
    d->acc.bits = 0;
    d->acc_count = count;
    d->acc_residual = residual;
    if (!bb_append(&d->acc, d->pkt, hdr + spill, payload - spill))
        lose(d);
}

int wmavoice_frame(WmaVoiceDecoder *d, float *out, bool *damaged)
{
    *damaged = false;
    if (!d->ready_count)
        return -1;
    Bits b = { d->ready.p, d->ready.bits, d->rpos, d->ready.cap };
    int n = superframe(d, &b, d->ready_residual, out);
    d->ready_count--;
    if (n < 0) {
        d->ready_count = 0;
        if (d->ended)
            return -1; // what doesn't decode at the end is padding
        *damaged = true;
        memset(out, 0, SUPER * sizeof(float));
        return SUPER;
    }
    d->rpos = b.pos;
    return n;
}

int wmavoice_superframes_begun(const uint8_t *packet, size_t size)
{
    Bits b = { packet, size * 8, 5, size };
    int count = 0;
    for (int k = 0; k < 64 && b.pos + 6 <= b.bits; k++) {
        int v = (int)get(&b, 6);
        count += v;
        if (v != 63)
            break;
    }
    return count;
}

void wmavoice_reset(WmaVoiceDecoder *d)
{
    lose(d);
    d->ready_count = 0;
    d->last_seq = -1;
    reset_state(d);
}

void wmavoice_destroy(WmaVoiceDecoder *d)
{
    if (!d)
        return;
    rt_free(d->acc.p);
    rt_free(d->ready.p);
    rt_free(d->pkt);
    rt_free(d);
}

WmaVoiceDecoder *wmavoice_create(const WmaVoiceFormat *f, char *err, size_t errcap)
{
    if (f->rate < 4000 || f->rate > 48000 || f->block_align <= 0 || f->block_align > (1 << 16) || f->extra_size < 46) {
        rt_snprintf(err, errcap, "WMA Voice at %d Hz, block %d, %d bytes of codec data", f->rate, f->block_align,
                    f->extra_size);
        return NULL;
    }
    const uint8_t *e = f->extra;
    uint32_t flags = (uint32_t)e[18] | (uint32_t)e[19] << 8 | (uint32_t)e[20] << 16 | (uint32_t)e[21] << 24;
    WmaVoiceDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->rate = f->rate;
    d->block_align = f->block_align;
    d->lsps = flags & 0x1000 ? 16 : 10;
    d->def_mode = flags & 0x4000;
    d->q_mode = flags & 0x2000;
    int mode = (int)(flags >> 25) & 7;
    d->shape = mode <= 4 ? 0 : mode - 4;
    if ((flags & 3) == 1) {
        int v = (int)(flags >> 21) & 7;
        d->pf_unit = v & 1 ? 20 : v & 2 ? 40 : v & 4 ? 80 : 40;
    }
    d->spill_bits = 3 + ceil_log2((uint32_t)f->block_align);
    memset(d->vbm, -1, sizeof(d->vbm));
    int cnt[8] = { 0 };
    Bits b = { e + 22, (size_t)(f->extra_size - 22) * 8, 0, (size_t)(f->extra_size - 22) };
    for (int n = 0; n < 17; n++) {
        int g = (int)get(&b, 3);
        if (cnt[g] >= 3) {
            rt_snprintf(err, errcap, "WMA Voice with a bad frame-type table");
            rt_free(d);
            return NULL;
        }
        d->vbm[3 * g + cnt[g]++] = (int8_t)n;
    }
    int r = f->rate;
    d->min_pitch = (((r << 8) / 400) + 50) >> 8;
    d->max_pitch = (int)((((int64_t)r << 8) * 37 / 2000 + 50) >> 8);
    int pr = d->max_pitch - d->min_pitch;
    d->pitch_bits = ceil_log2((uint32_t)pr);
    d->conv[0] = d->min_pitch;
    d->conv[1] = (pr * 25) >> 6;
    d->conv[2] = (pr * 44) >> 6;
    d->conv[3] = d->max_pitch - 1;
    d->dhr = (pr >> 3) & ~0xf;
    d->dbits = 1 + ceil_log2((uint32_t)d->dhr);
    d->brange = d->conv[2] + d->conv[3] + 1 + 2 * (d->conv[1] - 2 * d->min_pitch);
    d->bbits = ceil_log2((uint32_t)d->brange);
    d->pkt = rt_alloc((size_t)f->block_align + PAD);
    if (!d->pkt) {
        wmavoice_destroy(d);
        return NULL;
    }
    wmavoice_reset(d);
    return d;
}

#ifdef WMAVOICE_PROBES
// A measured table by number, for the probes to change: its values and how many.
float *wmavoice_probe_table(int which, int *count);
float *wmavoice_probe_table(int which, int *count)
{
    struct {
        float *p;
        int n;
    } t[] = {
        { wv_seq, 1000 }, { wv_gain_silence, 256 }, { wv_gain_hard, 64 }, { wv_fcb_cb, 128 }, { wv_acb_gain, 128 },
        { wv_ipol2, 33 }, { wv_ipol1, 73 }, { wv_shape_curve, 32 }, { wv_shape_scale, 4 },
        { &wv_shape_eq[0][0], 4 * 65 }, { &wv_shape_tilt[0][0], 4 * 9 },
    };
    if (which < 0 || which >= (int)(sizeof(t) / sizeof(t[0])))
        return NULL;
    *count = t[which].n;
    return t[which].p;
}
#endif
