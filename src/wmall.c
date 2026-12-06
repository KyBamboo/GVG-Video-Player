// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmall.c - the WMA Lossless decoder. See wmall.h. Everything here was
// measured from Windows: its encoder's streams decode back to the PCM that
// went in, and crafted frames went into its decoder to see what came back.
// The probes are in tools/wmaprobe (wmall_*.py).
//
// Codec data: the sample size, the channel mask, then encode options at
// bytes 14-15: 0x38 the most subframes in a frame (1 << that), 0x06 the
// frame length's adjustment (as WMA Pro's), 0x80 a dynamic range byte in
// each frame, 0x100 an LPC bit in each subframe, 0x40 frame lengths (which
// Windows doesn't decode).
//
// Packet: 4 bits of sequence number, a bit set when a seekable frame begins
// in it (the first frame that begins in it), a 0, then L = log2(block_align)
// + 4 bits saying how many bits at the packet's start finish the frame
// begun in a packet before (all of them when that frame runs on). Then
// frames, each followed at once by the next while another begins in the
// packet the frame began in.
//
// Frame: the tile layout (with one subframe at most, none: else a bit set
// when every channel has the same subframes, then going from the channels
// with the least of the frame decoded, a bit per such channel saying
// whether it takes part (when the layout isn't shared and more than one
// could), and the subframe's length in log2(most - 1) + 1 bits as a count
// of the shortest; none when only the shortest fits), the dynamic range
// byte, a skip bit (then a start-skip bit and its log2(2F)-bit count, which
// Windows ignores, and an end-skip bit and its count of samples dropped
// from the frame's end), the subframes, and a bit saying whether another
// frame begins in the packet. Windows decodes only layouts that every
// channel shares.
//
// Subframe: a seekable bit; set, the filters are set up afresh: an
// arithmetic-coding bit (set: not decoded, by Windows either), bits for the
// fixed filter, mid/side and MCLMS; the fixed filter's order (4 bits, + 1),
// scaling (4) and coefficients (scaling bits each, + 1); MCLMS's order (4
// bits, + 1, times 2), scaling (4), and a bit: set, coefficient bits
// (ceil(log2(scaling + 1)) bits, + 2), every coefficient, then the
// cross-channel ones; a bit saying the LMS coefficients are sent; per
// channel the count of LMS filters (3 bits, + 1), their orders (7 bits, +
// 1, times 8), scalings (4 bits) and, sent, each one's count of
// coefficients (ceil(log2(order)) bits, + 1), their bits (ceil(log2(scaling
// + 1)) bits, + 2) and the coefficients (signed, shifted up to scaling + 2
// bits); the average's scale m (3 bits) and the quantiser step (8 bits, +
// 1). Windows takes at most 4 LMS filters a channel, orders up to 256,
// scalings up to 12, a fixed filter of order 4 and scaling 12, steps up to
// 128, LPC scalings up to 14 (a frame with more is lost). Then a raw
// bit; not raw, a bit per channel saying whether it's coded and the LPC
// bit (then its order, 5 bits + 1, scaling, 4, integer bits, 3 + 1, and per
// channel the coefficients, signed, of scaling + integer bits); a bit, set,
// with 5 bits of zero bits shifted out of every sample. Raw: each
// channel's samples in sample-size - shift bits. Coded: per channel a
// transient bit (then its position, log2(n) bits), in a seekable subframe
// the average (sample-size bits; the running sum starts at it times 64) and
// the first residue (sample-size bits, + 1 with mid/side); then each
// residue: ones ended by a 0 (32 or more: 5 bits giving a width - 1 and
// that many bits more), times 2^rb plus rb bits, rb = ceil(log2(the mean))
// when the mean (sum + 2^m) >> (m + 1) is above 1; the sum takes the
// residue less sum >> m; the residue is zigzagged (odd: negative).
//
// Reconstruction, in 32-bit arithmetic that wraps: each coded channel's
// LMS filters, the last first, each over the whole subframe: prediction
// (2^(scaling - 1), the shift count mod 32, plus the coefficients times the
// last outputs) >> scaling added to the residue; the coefficients move by
// the residue's sign times each output's update value (its sign times the
// speed, the one order / 16 back a quarter, order / 8 back a half); the
// speed is 16 while the channel's counter runs, else 8 (a seekable
// subframe clears every channel's counter, then sets a coded channel's to
// its length; a transient at its position sets it to at least half its
// subframe's length; it counts down a sample at a time where the filters
// run, and stands still in raw subframes and channels not coded),
// halving or doubling the update values in the window when it changes
// (without the 0x100 option, those at the buffer's start).
// 16-bit streams keep coefficients in 16 bits (wrapping) and outputs
// clipped to 16, the rest clipped to 24. Then MCLMS across the channels,
// mid/side (x0 -= x1 >> 1, x1 += x0), the fixed filter (x += sum c x[-1-j]
// >> scaling), the quantiser step, LPC (x -= (sum c x[-1-j]) >> scaling,
// on every channel; a seekable subframe starts with none, x[-1], then 2
// x[-1] - x[-2] until it has order samples; else the history is where LPC
// last stopped; Windows runs it over the frame's first n samples, n the
// subframe's length, whatever the subframe's place: a later subframe's LPC
// filters the samples before it again, unseen, and only its own up to
// sample n), the shift, and output clipped to the sample
// size. Raw subframes and channels not coded leave every filter's state.
#include "wmall.h"

#define MAX_CH 8
#define MAX_LMS 4         // filters in a channel's cascade (Windows takes no more)
#define MAX_ORDER 256     // a filter's order (likewise)
#define MAX_SUB 128       // subframes in a frame
#define MAX_MC 32         // MCLMS order
#define PAD 8             // zero bytes after bit buffers

typedef struct Bits {
    const uint8_t *p;
    size_t bits, pos;
    size_t size;          // bytes readable (PAD included); past them reads give zeros
} Bits;

typedef struct BitBuf {
    uint8_t *p;
    size_t bits, cap;     // cap: bytes, PAD included
} BitBuf;

typedef struct Lms {
    int order, scaling, recent, speed;
    int32_t coefs[MAX_ORDER];
    int32_t prev[2 * MAX_ORDER], upd[2 * MAX_ORDER];
} Lms;

typedef struct Chan {
    int nlms;
    Lms lms[MAX_LMS];
    uint32_t ave_sum;
    int counter;          // samples left at the fast update speed
    int32_t ac_prev[16];  // the fixed filter's history, [0] the latest
    int32_t lpc_hist[32]; // LPC's, likewise
    int32_t lpc[32];      // this subframe's LPC coefficients
    int32_t *buf;         // the frame's samples, as LPC sees them (a later subframe's LPC rewrites earlier ones)
    int32_t *out;         // and as each subframe finished them
} Chan;

struct WmaLlDecoder {
    int rate, channels, bits, block_align;
    int frame_len, len_bits, max_sub, min_sub, sub_bits;
    bool drc, lpc_bit;
    bool small;           // 16 bits or fewer: 16-bit coefficients and history
    int32_t range;        // the history's clip
    // set by the last seekable subframe
    bool set;             // whether there was one
    bool ac, inter, mclms;
    int ac_order, ac_scaling, ac_coefs[16];
    int movave, quant;
    int mc_order, mc_scaling, mc_recent;
    int32_t mc_coefs[MAX_MC * MAX_CH * MAX_CH], mc_cur[MAX_CH * MAX_CH];
    int32_t mc_prev[2 * MAX_MC * MAX_CH], mc_upd[2 * MAX_MC * MAX_CH];
    int lpc_order, lpc_scaling;
    Chan ch[MAX_CH];
    // packets
    uint8_t *pkt;         // the packet being read, padded
    BitBuf acc;           // the frames begun in the last packet, and what of them later packets bring
    BitBuf ready;         // whole frames to decode
    size_t rpos;
    int last_seq;
    bool lost;            // waiting for a seekable frame
    bool ended;           // the stream's end came
    // output
    int64_t frames;       // the next frame's index in the stream
    int64_t ret_end;
};

// ---------------------------------------------------------------------------
// Bits: most significant first, over buffers with PAD zero bytes after them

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

static inline int32_t sget(Bits *b, int n) // n <= 32
{
    uint32_t v = get_long(b, n);
    return n && n < 32 && v >> (n - 1) ? (int32_t)(v - (1u << n)) : (int32_t)v;
}

// Ones up to the 0 that ends them (the 0 read too).
static inline uint32_t ones(Bits *b)
{
    uint32_t q = 0;
    while (b->pos <= b->bits) {
        uint32_t v = peek(b, 24) << 8;
        if (v != 0xffffff00u) {
            int k = __builtin_clz(~v);
            b->pos += (size_t)k + 1;
            return q + (uint32_t)k;
        }
        q += 24;
        b->pos += 24;
    }
    return q;
}

static int ilog2(uint32_t v)
{
    return v ? 31 - __builtin_clz(v) : 0;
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
// Filters

// Without the encode options' 0x100 (older streams) the update values rescaled are the first order of the buffer,
// not those at its current place.
static void set_speed(Lms *f, int speed, bool v3)
{
    if (f->speed == speed)
        return;
    int32_t *u = f->upd + (v3 ? f->recent : 0);
    for (int j = 0; j < f->order; j++)
        u[j] = speed > f->speed ? u[j] * 2 : u[j] / 2;
    f->speed = speed;
}

// One LMS filter over a subframe's residues; the update speed changes at[k] to sp[k].
static void lms_run(const WmaLlDecoder *d, Lms *f, int32_t *r, int n, const int *at, const int *sp, int nchg)
{
    int o = f->order, sc = f->scaling, k = 0;
    uint32_t round = 1u << ((sc - 1) & 31); // 2^(scaling - 1), the shift count mod 32 (so 2^31 at scaling 0)
    int32_t lo = -d->range, hi = d->range - 1;
    for (int i = 0; i < n; i++) {
        if (k < nchg && at[k] == i)
            set_speed(f, sp[k++], d->lpc_bit);
        int32_t resid = r[i];
        int32_t s = (resid > 0) - (resid < 0);
        int32_t *c = f->coefs;
        const int32_t *pv = f->prev + f->recent, *up = f->upd + f->recent;
        uint32_t acc = round;
        if (d->small) {
            for (int j = 0; j < o; j++) {
                acc += (uint32_t)(c[j] * pv[j]);
                c[j] = (int16_t)(c[j] + s * up[j]);
            }
        } else {
            for (int j = 0; j < o; j++) {
                acc += (uint32_t)c[j] * (uint32_t)pv[j];
                c[j] = (int32_t)((uint32_t)c[j] + (uint32_t)(s * up[j]));
            }
        }
        int32_t in = (int32_t)((uint32_t)resid + (uint32_t)((int32_t)acc >> sc));
        if (f->recent) {
            f->recent--;
        } else {
            memcpy(f->prev + o, f->prev, (size_t)o * sizeof(int32_t));
            memcpy(f->upd + o, f->upd, (size_t)o * sizeof(int32_t));
            f->recent = o - 1;
        }
        int rc = f->recent;
        f->prev[rc] = RT_CLAMP(in, lo, hi);
        f->upd[rc] = ((in > 0) - (in < 0)) * f->speed;
        f->upd[rc + (o >> 4)] >>= 2;
        f->upd[rc + (o >> 3)] >>= 1;
        r[i] = in;
    }
}

// A coded channel's LMS cascade, at the speeds its transient counter gives.
static void cascade(const WmaLlDecoder *d, Chan *ch, int32_t *r, int n, bool seekable, bool tr, int pos)
{
    int cnt = seekable ? n : ch->counter;
    int at[4], sp[4], nchg = 0;
    for (int i = 0; i < n; i++) {
        if (tr && i == pos)
            cnt = RT_MAX(cnt, n / 2);
        int s = cnt > 0 ? 16 : 8;
        if ((!nchg || sp[nchg - 1] != s) && nchg < 4) {
            at[nchg] = i;
            sp[nchg++] = s;
        }
        if (cnt > 0)
            cnt--;
    }
    ch->counter = cnt;
    for (int k = ch->nlms - 1; k >= 0; k--)
        lms_run(d, &ch->lms[k], r, n, at, sp, nchg);
}

static void mclms_reset(WmaLlDecoder *d)
{
    memset(d->mc_prev, 0, sizeof(d->mc_prev));
    memset(d->mc_upd, 0, sizeof(d->mc_upd));
    d->mc_recent = d->mc_order * d->channels;
}

static void mclms_run(WmaLlDecoder *d, int32_t **r, int n, const bool *coded)
{
    int C = d->channels, o = d->mc_order, w = o * C, sc = d->mc_scaling;
    int32_t lo = -d->range, hi = d->range - 1;
    for (int i = 0; i < n; i++) {
        int32_t resid[MAX_CH];
        for (int c = 0; c < C; c++) {
            resid[c] = r[c][i];
            if (!coded[c])
                continue;
            uint32_t p = 0;
            const int32_t *pv = d->mc_prev + d->mc_recent, *co = d->mc_coefs + w * c;
            for (int k = 0; k < w; k++)
                p += (uint32_t)pv[k] * (uint32_t)co[k];
            for (int k = 0; k < c; k++)
                p += (uint32_t)r[k][i] * (uint32_t)d->mc_cur[k + C * c];
            p += (1u << sc) >> 1;
            r[c][i] = (int32_t)((uint32_t)r[c][i] + (uint32_t)((int32_t)p >> sc));
        }
        for (int c = 0; c < C; c++) {
            if (!resid[c] || !coded[c])
                continue;
            int32_t s = resid[c] > 0 ? 1 : -1;
            int32_t *co = d->mc_coefs + w * c;
            const int32_t *up = d->mc_upd + d->mc_recent;
            for (int k = 0; k < w; k++)
                co[k] = (int32_t)((uint32_t)co[k] + (uint32_t)(s * up[k]));
            for (int j = 0; j < c; j++)
                d->mc_cur[c * C + j] += s * ((r[j][i] > 0) - (r[j][i] < 0));
        }
        for (int c = C - 1; c >= 0; c--) {
            d->mc_recent--;
            d->mc_prev[d->mc_recent] = RT_CLAMP(r[c][i], lo, hi);
            d->mc_upd[d->mc_recent] = (r[c][i] > 0) - (r[c][i] < 0);
        }
        if (!d->mc_recent) {
            memcpy(d->mc_prev + w, d->mc_prev, (size_t)w * sizeof(int32_t));
            memcpy(d->mc_upd + w, d->mc_upd, (size_t)w * sizeof(int32_t));
            d->mc_recent = w;
        }
    }
}

static void fixed_filter(WmaLlDecoder *d, Chan *ch, int32_t *r, int n)
{
    int o = d->ac_order, sc = d->ac_scaling;
    for (int i = 0; i < n; i++) {
        uint32_t p = 0;
        for (int j = 0; j < o; j++) {
            int k = i - j - 1;
            p += (uint32_t)d->ac_coefs[j] * (uint32_t)(k >= 0 ? r[k] : ch->ac_prev[-k - 1]);
        }
        r[i] = (int32_t)((uint32_t)r[i] + (uint32_t)((int32_t)p >> sc));
    }
    int32_t old[16];
    memcpy(old, ch->ac_prev, sizeof(old));
    for (int j = 0; j < o; j++)
        ch->ac_prev[j] = n - 1 - j >= 0 ? r[n - 1 - j] : old[j - n];
}

static void lpc_filter(WmaLlDecoder *d, Chan *ch, int32_t *r, int n, bool seekable)
{
    int o = d->lpc_order, sc = d->lpc_scaling;
    int32_t *h = ch->lpc_hist;
    for (int i = 0; i < n; i++) {
        uint32_t p;
        if (seekable && i < o) { // fixed predictors until there's history
            p = i == 0 ? 0 : i == 1 ? (uint32_t)h[0] : 2 * (uint32_t)h[0] - (uint32_t)h[1];
        } else {
            uint32_t acc = 0;
            for (int j = 0; j < o; j++)
                acc += (uint32_t)ch->lpc[j] * (uint32_t)h[j];
            p = 0u - (uint32_t)((int32_t)acc >> sc);
        }
        r[i] = (int32_t)((uint32_t)r[i] + p);
        memmove(h + 1, h, 31 * sizeof(int32_t));
        h[0] = r[i];
    }
}

// ---------------------------------------------------------------------------
// Subframes and frames

static void residues(WmaLlDecoder *d, Bits *b, Chan *ch, int32_t *r, int n, bool seekable, bool *tr, int *pos)
{
    *tr = get(b, 1);
    *pos = *tr ? (int)get(b, ilog2((uint32_t)n)) : 0;
    int m = d->movave, i = 0;
    uint32_t sum = ch->ave_sum;
    if (seekable) {
        sum = get_long(b, d->bits) << 6;
        r[0] = sget(b, d->bits + (d->inter ? 1 : 0));
        i = 1;
    }
    for (; i < n && b->pos <= b->bits; i++) {
        uint32_t q = ones(b);
        if (q >= 32)
            q += get_long(b, (int)get(b, 5) + 1);
        uint32_t mean = (sum + (1u << m)) >> (m + 1), v = q;
        if (mean > 1) {
            int rb = ceil_log2(mean);
            v = (rb < 32 ? q << rb : 0) + get_long(b, rb);
        }
        sum = v + sum - (sum >> m);
        r[i] = (int32_t)((v >> 1) ^ (0u - (v & 1)));
    }
    for (; i < n; i++)
        r[i] = 0;
    ch->ave_sum = sum;
}

// The settings a seekable subframe sends; the filters start afresh.
static bool settings(WmaLlDecoder *d, Bits *b)
{
    int C = d->channels;
    if (get(b, 1))
        return false; // arithmetic coding
    d->ac = get(b, 1);
    d->inter = get(b, 1);
    d->mclms = get(b, 1);
    if (d->ac) {
        d->ac_order = (int)get(b, 4) + 1;
        d->ac_scaling = (int)get(b, 4);
        for (int j = 0; j < d->ac_order; j++)
            d->ac_coefs[j] = (int)get(b, d->ac_scaling) + 1;
        if (d->ac_order > 4 || d->ac_scaling > 12)
            return false; // more than Windows takes
    }
    if (d->mclms) {
        d->mc_order = ((int)get(b, 4) + 1) * 2;
        d->mc_scaling = (int)get(b, 4);
        memset(d->mc_coefs, 0, sizeof(d->mc_coefs));
        memset(d->mc_cur, 0, sizeof(d->mc_cur));
        if (get(b, 1)) {
            int nb = (int)get(b, ceil_log2((uint32_t)d->mc_scaling + 1)) + 2, sh = d->mc_scaling + 2 - nb;
            for (int i = 0; i < d->mc_order * C * C; i++) {
                int32_t v = sget(b, nb);
                d->mc_coefs[i] = sh >= 0 ? (int32_t)((uint32_t)v << sh) : v >> -sh;
            }
            for (int i = 0; i < C; i++)
                for (int c = 0; c < i; c++) {
                    int32_t v = sget(b, nb);
                    d->mc_cur[i * C + c] = sh >= 0 ? (int32_t)((uint32_t)v << sh) : v >> -sh;
                }
        }
        mclms_reset(d);
    }
    bool send = get(b, 1);
    for (int c = 0; c < C; c++) {
        Chan *ch = &d->ch[c];
        ch->nlms = (int)get(b, 3) + 1;
        if (ch->nlms > MAX_LMS)
            return false;
        for (int k = 0; k < ch->nlms; k++)
            ch->lms[k].order = ((int)get(b, 7) + 1) * 8;
        for (int k = 0; k < ch->nlms; k++)
            ch->lms[k].scaling = (int)get(b, 4);
        for (int k = 0; k < ch->nlms; k++) {
            Lms *f = &ch->lms[k];
            if (f->order > MAX_ORDER || f->scaling > 12)
                return false;
            memset(f->coefs, 0, sizeof(f->coefs));
            memset(f->prev, 0, sizeof(f->prev));
            memset(f->upd, 0, sizeof(f->upd));
            f->recent = f->order;
            f->speed = 0;
        }
        if (send) {
            for (int k = 0; k < ch->nlms; k++) {
                Lms *f = &ch->lms[k];
                int count = (int)get(b, ceil_log2((uint32_t)f->order)) + 1;
                int nb = (int)get(b, ceil_log2((uint32_t)f->scaling + 1)) + 2, sh = f->scaling + 2 - nb;
                for (int j = 0; j < count; j++) {
                    int32_t v = sget(b, nb);
                    if (j < f->order)
                        f->coefs[j] = sh >= 0 ? (int32_t)((uint32_t)v << sh) : v >> -sh;
                }
            }
        }
        ch->ave_sum = 0;
        memset(ch->ac_prev, 0, sizeof(ch->ac_prev));
        memset(ch->lpc_hist, 0, sizeof(ch->lpc_hist));
    }
    d->movave = (int)get(b, 3);
    d->quant = (int)get(b, 8) + 1;
    if (d->quant > 128)
        return false; // likewise
    d->set = true;
    return true;
}

static bool subframe(WmaLlDecoder *d, Bits *b, int off, int n)
{
    int C = d->channels;
    bool seekable = get(b, 1);
    if (seekable && !settings(d, b))
        return false;
    if (seekable)
        for (int c = 0; c < C; c++)
            d->ch[c].counter = 0; // cleared: a coded channel's filters set it to n
    int32_t *r[MAX_CH];
    for (int c = 0; c < C; c++)
        r[c] = d->ch[c].buf + off;
    bool raw = get(b, 1), coded[MAX_CH], lpc = false;
    if (!raw && !d->set)
        return false; // filters never set up
    for (int c = 0; c < C; c++)
        coded[c] = true;
    if (!raw) {
        for (int c = 0; c < C; c++)
            coded[c] = get(b, 1);
        if (d->lpc_bit && (lpc = get(b, 1))) {
            d->lpc_order = (int)get(b, 5) + 1;
            d->lpc_scaling = (int)get(b, 4);
            if (d->lpc_scaling > 14)
                return false; // likewise
            int cb = d->lpc_scaling + (int)get(b, 3) + 1;
            for (int c = 0; c < C; c++)
                for (int j = 0; j < d->lpc_order; j++)
                    d->ch[c].lpc[j] = sget(b, cb);
        }
    }
    int shift = get(b, 1) ? (int)get(b, 5) : 0;
    if (raw) {
        int w = d->bits - shift;
        if (w <= 0)
            return false;
        for (int c = 0; c < C; c++) {
            for (int i = 0; i < n; i++)
                r[c][i] = sget(b, w);
        }
    } else {
        for (int c = 0; c < C; c++) {
            if (!coded[c]) {
                memset(r[c], 0, (size_t)n * sizeof(int32_t));
                continue;
            }
            bool tr;
            int pos;
            residues(d, b, &d->ch[c], r[c], n, seekable, &tr, &pos);
            cascade(d, &d->ch[c], r[c], n, seekable, tr, pos);
        }
        if (d->mclms)
            mclms_run(d, r, n, coded);
        if (d->inter && C == 2 && (coded[0] || coded[1]))
            for (int i = 0; i < n; i++) {
                r[0][i] = (int32_t)((uint32_t)r[0][i] - (uint32_t)(r[1][i] >> 1));
                r[1][i] = (int32_t)((uint32_t)r[1][i] + (uint32_t)r[0][i]);
            }
        if (d->ac)
            for (int c = 0; c < C; c++)
                fixed_filter(d, &d->ch[c], r[c], n);
        if (d->quant != 1)
            for (int c = 0; c < C; c++)
                for (int i = 0; i < n; i++)
                    r[c][i] = (int32_t)((uint32_t)r[c][i] * (uint32_t)d->quant);
        if (lpc) // Windows runs it over the frame's samples [0, n) (in place), not the subframe's [off, off + n)
            for (int c = 0; c < C; c++)
                lpc_filter(d, &d->ch[c], d->ch[c].buf, n, seekable);
    }
    for (int c = 0; c < C; c++) {
        if (shift)
            for (int i = 0; i < n; i++)
                r[c][i] = (int32_t)((uint32_t)r[c][i] << shift);
        memcpy(d->ch[c].out + off, r[c], (size_t)n * sizeof(int32_t));
    }
    return b->pos <= b->bits;
}

// The frame's subframe lengths, which every channel must share (Windows
// decodes nothing else): false if they don't, or don't fit.
static bool tiles(const WmaLlDecoder *d, Bits *b, int *len, int *nsub)
{
    int C = d->channels, F = d->frame_len;
    *nsub = 0;
    if (d->max_sub == 1) {
        len[0] = F;
        *nsub = 1;
        return true;
    }
    bool fixed = get(b, 1);
    int at = 0;
    while (at < F) {
        if (!fixed && C > 1 && at != F - d->min_sub)
            for (int c = 0; c < C; c++)
                if (!get(b, 1))
                    return false; // a channel without this subframe
        int ln = at == F - d->min_sub ? d->min_sub : d->min_sub * ((int)get(b, d->sub_bits) + 1);
        if (ln > F - at || *nsub >= MAX_SUB || b->pos > b->bits)
            return false;
        len[(*nsub)++] = ln;
        at += ln;
    }
    return true;
}

// A frame into out: its samples per channel, or -1 if it doesn't decode.
static int frame(WmaLlDecoder *d, Bits *b, float *out, bool *more)
{
    int C = d->channels, F = d->frame_len;
    int len[MAX_SUB], nsub;
    if (!tiles(d, b, len, &nsub))
        return -1;
    if (d->drc)
        get(b, 8);
    int end = 0, nb = ilog2(2 * (uint32_t)F);
    if (get(b, 1)) {
        if (get(b, 1))
            get(b, nb); // a start skip: Windows doesn't drop it
        if (get(b, 1))
            end = (int)get(b, nb);
    }
    for (int k = 0, off = 0; k < nsub; off += len[k++])
        if (!subframe(d, b, off, len[k]))
            return -1;
    *more = get(b, 1);
    if (b->pos > b->bits)
        return -1;
    int n = RT_MAX(F - end, 0);
    int32_t hi = (int32_t)((1u << (d->bits - 1)) - 1), lo = -hi - 1;
    float scale = 1.0f / (float)(1u << (d->bits - 1));
    for (int c = 0; c < C; c++) {
        const int32_t *s = d->ch[c].out;
        for (int i = 0; i < n; i++)
            out[(size_t)i * C + c] = (float)RT_CLAMP(s[i], lo, hi) * scale;
    }
    return n;
}

// Whether the frame at bit `at` of the packet can be decoded without what came before: it starts with a seekable
// subframe, or one in raw PCM.
static bool starts_seekable(const WmaLlDecoder *d, size_t at)
{
    Bits b = { d->pkt, (size_t)d->block_align * 8, at, (size_t)d->block_align + PAD };
    int len[MAX_SUB], nsub;
    if (!tiles(d, &b, len, &nsub))
        return false;
    if (d->drc)
        get(&b, 8);
    int nb = ilog2(2 * (uint32_t)d->frame_len);
    if (get(&b, 1)) {
        if (get(&b, 1))
            get(&b, nb);
        if (get(&b, 1))
            get(&b, nb);
    }
    bool seekable = get(&b, 1), raw = !seekable && get(&b, 1);
    return (seekable || raw) && b.pos <= b.bits;
}

// ---------------------------------------------------------------------------
// Packets

static void lose(WmaLlDecoder *d)
{
    d->acc.bits = 0;
    d->ready.bits = 0;
    d->rpos = 0;
    d->lost = true;
    d->set = false;
}

static void promote(WmaLlDecoder *d)
{
    BitBuf t = d->ready;
    d->ready = d->acc;
    d->acc = t;
    d->acc.bits = 0;
    d->rpos = 0;
}

void wmall_packet(WmaLlDecoder *d, const uint8_t *data, size_t size, int64_t first)
{
    if (!data) { // the stream's end: what began in the last packet is whole
        if (d->acc.bits)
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
    size_t nbits = (size_t)d->block_align * 8, hdr = 6 + (size_t)d->len_bits;
    Bits b = { d->pkt, nbits, 0, (size_t)d->block_align + PAD };
    int seq = (int)get(&b, 4);
    get(&b, 2);
    size_t count = get_long(&b, d->len_bits), payload = nbits - hdr;
    if (d->last_seq >= 0 && seq != ((d->last_seq + 1) & 15))
        lose(d); // a packet missing: its frames are lost, and the state they leave
    d->last_seq = seq;
    if (d->acc.bits) { // finish what began before
        if (!bb_append(&d->acc, d->pkt, hdr, RT_MIN(count, payload))) {
            lose(d);
            return;
        }
        if (count >= payload)
            return; // nothing begins here
        promote(d);
    }
    if (count >= payload)
        return;
    if (d->lost) {
        if (!starts_seekable(d, hdr + count))
            return; // still waiting
        d->lost = false;
        if (first >= 0) {
            d->frames = first;
            d->ret_end = first * d->frame_len;
        }
    }
    d->acc.bits = 0;
    if (!bb_append(&d->acc, d->pkt, hdr + count, payload - count))
        lose(d);
}

int wmall_frame(WmaLlDecoder *d, float *out, bool *damaged)
{
    *damaged = false;
    if (!d->ready.bits || d->rpos >= d->ready.bits) {
        d->ready.bits = 0;
        return -1;
    }
    Bits b = { d->ready.p, d->ready.bits, d->rpos, d->ready.cap };
    bool more = false;
    int n = frame(d, &b, out, &more);
    if (n < 0 && d->ended) { // at the end, what's left that doesn't decode is padding
        lose(d);
        return -1;
    }
    if (n < 0) { // a frame of silence, and nothing more until a seekable frame
        *damaged = true;
        n = d->frame_len;
        memset(out, 0, (size_t)n * (size_t)d->channels * sizeof(float));
        lose(d);
    } else {
        d->rpos = b.pos;
        if (!more)
            d->ready.bits = 0; // the rest of the packet is padding
    }
    d->ret_end = d->frames * d->frame_len + n;
    d->frames++;
    return n;
}

void wmall_reset(WmaLlDecoder *d, int64_t frame)
{
    lose(d);
    d->last_seq = -1;
    d->frames = frame;
    d->ret_end = frame * d->frame_len;
}

int wmall_frame_len(const WmaLlDecoder *d)
{
    return d->frame_len;
}

int wmall_bits(const WmaLlDecoder *d)
{
    return d->bits;
}

int64_t wmall_position(const WmaLlDecoder *d)
{
    return d->ret_end;
}

bool wmall_seekable_packet(const uint8_t *data, size_t size)
{
    return size && data[0] & 8;
}

void wmall_destroy(WmaLlDecoder *d)
{
    if (!d)
        return;
    for (int c = 0; c < MAX_CH; c++) {
        rt_free(d->ch[c].buf);
        rt_free(d->ch[c].out);
    }
    rt_free(d->acc.p);
    rt_free(d->ready.p);
    rt_free(d->pkt);
    rt_free(d);
}

WmaLlDecoder *wmall_create(const WmaLlFormat *f, char *err, size_t errcap)
{
    if (f->channels < 1 || f->channels > MAX_CH || f->rate < 1000 || f->rate > 384000 || f->block_align <= 0
        || f->block_align > (1 << 20) || f->extra_size < 18) {
        rt_snprintf(err, errcap, "WMA Lossless with %d channels at %d Hz, block %d, %d bytes of codec data",
                    f->channels, f->rate, f->block_align, f->extra_size);
        return NULL;
    }
    const uint8_t *e = f->extra;
    int bits = e[0] | e[1] << 8, flags = e[14] | e[15] << 8;
    if (bits < 16 || bits > 24) {
        rt_snprintf(err, errcap, "WMA Lossless with %d-bit samples", bits);
        return NULL;
    }
    if (flags & 0x40) {
        rt_snprintf(err, errcap, "WMA Lossless with frame lengths (encode options 0x%04x)", flags);
        return NULL;
    }
    WmaLlDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->rate = f->rate;
    d->channels = f->channels;
    d->bits = bits;
    d->block_align = f->block_align;
    int r = f->rate;
    int fb = r <= 16000 ? 9 : r <= 22050 ? 10 : r <= 48000 ? 11 : r <= 96000 ? 12 : 13;
    fb += (flags & 6) == 2 ? 1 : (flags & 6) == 4 ? -1 : (flags & 6) == 6 ? -2 : 0;
    d->frame_len = 1 << fb;
    d->len_bits = ilog2((uint32_t)f->block_align) + 4;
    d->max_sub = 1 << ((flags & 0x38) >> 3);
    d->min_sub = RT_MAX(d->frame_len / d->max_sub, 1);
    d->sub_bits = d->max_sub > 1 ? ilog2((uint32_t)d->max_sub - 1) + 1 : 0;
    d->drc = flags & 0x80;
    d->lpc_bit = flags & 0x100;
    d->small = bits <= 16;
    d->range = d->small ? 1 << 15 : 1 << 23;
    d->pkt = rt_alloc((size_t)f->block_align + PAD);
    bool ok = d->pkt != NULL;
    for (int c = 0; c < f->channels; c++)
        ok = ok && (d->ch[c].buf = rt_alloc((size_t)d->frame_len * sizeof(int32_t)))
             && (d->ch[c].out = rt_alloc((size_t)d->frame_len * sizeof(int32_t)));
    if (!ok) {
        wmall_destroy(d);
        return NULL;
    }
    wmall_reset(d, 0);
    return d;
}
