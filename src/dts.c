// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dts.c - DTS Coherent Acoustics core decoder. See dts.h.
//
// The steps follow clause 5's syntax in its order: frame header, audio header;
// then per subframe the side information, VQ-coded high subbands, LFE and
// subsubframes, followed by joint intensity, sum/difference and the filter banks.
#include "dts.h"
#include "bits.h"
#include "dts_tables.h"

#define NUM_BANDS 32
#define MAX_PRIMARY 5
#define MAX_LOCAL 128   // subband samples in a frame

struct DtsDecoder {
    DtsHeader first;
    int16_t nodes[DTS_TREE_NODES + 1][2]; // a node's children: above 0 the next node, below 0 a leaf, 0 no such code
    int root[DTS_NUM_BOOKS];
    uint8_t *frame;   // the frame as 16-bit big-endian words
    double cos1[16][16], cos2[16][16], sc[16], dc[16];
    double hist[MAX_PRIMARY][NUM_BANDS][4];       // ADPCM history
    double fir_x[MAX_PRIMARY][512 + 32];          // the filter bank's state
    double fir_z[MAX_PRIMARY][64];
    double lfe_hist[8];
    double sub[MAX_PRIMARY][NUM_BANDS][MAX_LOCAL];
    double pcm[DTS_MAX_CHANNELS][DTS_MAX_SAMPLES];
};

// ---------------------------------------------------------------------------
// Headers

// Which of the four stored forms the frame at p has; false if none.
static bool form_of(const uint8_t *p, bool *word14, bool *little)
{
    uint32_t v = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    if (v == 0x7ffe8001)
        return *word14 = false, *little = false, true;
    if (v == 0xfe7f0180)
        return *word14 = false, *little = true, true;
    if (v == 0x1fffe800 && p[4] == 0x07 && (p[5] & 0xf0) == 0xf0)
        return *word14 = true, *little = false, true;
    if (v == 0xff1f00e8 && (p[4] & 0xf0) == 0xf0 && p[5] == 0x07)
        return *word14 = true, *little = true, true;
    return false;
}

// Packs stored bytes into a plain bit stream: `bytes` of output from p.
static size_t normalise(const uint8_t *p, size_t n, bool word14, bool little, uint8_t *out, size_t bytes)
{
    if (!word14) {
        size_t m = RT_MIN(n, bytes) & ~(size_t)1;
        if (!little) {
            memcpy(out, p, m);
        } else {
            for (size_t i = 0; i < m; i += 2) {
                out[i] = p[i + 1];
                out[i + 1] = p[i];
            }
        }
        return m;
    }
    size_t o = 0;
    uint32_t acc = 0;
    int have = 0;
    for (size_t i = 0; i + 1 < n && o < bytes; i += 2) {
        uint32_t w = little ? (uint32_t)p[i + 1] << 8 | p[i] : (uint32_t)p[i] << 8 | p[i + 1];
        acc = acc << 14 | (w & 0x3fff);
        have += 14;
        while (have >= 8 && o < bytes) {
            have -= 8;
            out[o++] = (uint8_t)(acc >> have);
        }
    }
    return o;
}

// Which primary channel feeds which output: by audio mode, the channels'
// speakers in stream order.
static const uint32_t mode_speakers[10][MAX_PRIMARY] = {
    { 0x4 },                            // A
    { 0x1, 0x2 },                       // A + B
    { 0x1, 0x2 },                       // L R
    { 0x1, 0x2 },                       // L+R, L-R
    { 0x1, 0x2 },                       // Lt Rt
    { 0x4, 0x1, 0x2 },                  // C L R
    { 0x1, 0x2, 0x100 },                // L R S
    { 0x4, 0x1, 0x2, 0x100 },           // C L R S
    { 0x1, 0x2, 0x200, 0x400 },         // L R SL SR
    { 0x4, 0x1, 0x2, 0x200, 0x400 },    // C L R SL SR
};
static const uint8_t mode_channels[10] = { 1, 2, 2, 2, 2, 3, 3, 4, 4, 5 };

bool dts_parse_header(const uint8_t *p, size_t n, DtsHeader *h)
{
    static const uint16_t rates_k[32] = { 32, 56, 64, 96, 112, 128, 192, 224, 256, 320, 384, 448, 512, 576, 640, 768, 960,
                                          1024, 1152, 1280, 1344, 1408, 1411, 1472, 1536, 0, 0, 0, 0, 0, 0, 0 };
    static const uint16_t rates[16] = { 0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 0, 0 };
    bool word14, little;
    uint8_t b[16];
    if (n < 18 || !form_of(p, &word14, &little))
        return false;
    if (normalise(p, n, word14, little, b, sizeof(b)) < sizeof(b))
        return false;
    Bits r;
    bits_init(&r, b, sizeof(b));
    bits_skip(&r, 32);
    bits_skip(&r, 1 + 5); // FTYPE, SHORT
    bits_skip(&r, 1);     // CPF
    int nblks = (int)bits_u(&r, 7), fsize = (int)bits_u(&r, 14), amode = (int)bits_u(&r, 6), sfreq = (int)bits_u(&r, 4),
        rate = (int)bits_u(&r, 5);
    bits_skip(&r, 1 + 1 + 1 + 1 + 1 + 3); // fixed, DYNF, TIMEF, AUXF, HDCD, EXT_AUDIO_ID
    bool ext = bits_u1(&r);
    bits_skip(&r, 1); // ASPF
    int lff = (int)bits_u(&r, 2);
    if (nblks < 5 || fsize < 95 || amode > 9 || !rates[sfreq] || lff == 3)
        return false;
    memset(h, 0, sizeof(*h));
    h->frame_size = word14 ? ((fsize + 1) * 16 / 14 + 1) & ~1 : fsize + 1;
    h->samples = (nblks + 1) * 32;
    h->rate = rates[sfreq];
    h->amode = amode;
    h->lfe = lff != 0;
    h->channels = mode_channels[amode] + (lff != 0);
    for (int c = 0; c < mode_channels[amode]; c++)
        h->mask |= mode_speakers[amode][c];
    if (lff)
        h->mask |= 0x8;
    h->bitrate = rates_k[rate];
    h->ext_audio = ext;
    h->word14 = word14;
    return true;
}

size_t dts_extension_size(const uint8_t *p, size_t n)
{
    if (n < 12 || p[0] != 0x64 || p[1] != 0x58 || p[2] != 0x20 || p[3] != 0x25)
        return 0;
    Bits r;
    bits_init(&r, p + 4, 8);
    bits_skip(&r, 8 + 2); // user bits, substream index
    bool wide = bits_u1(&r);
    bits_skip(&r, wide ? 12 : 8); // the header's size
    return (size_t)bits_u(&r, wide ? 20 : 16) + 1;
}

// ---------------------------------------------------------------------------
// Code books

static void build_books(DtsDecoder *d)
{
    int used = 1;
    for (int b = 0; b < DTS_NUM_BOOKS; b++) {
        const DtsBookDef *def = &dts_book_defs[b];
        int root = used++;
        d->root[b] = root;
        for (int i = 0; i < def->count; i++) {
            const DtsCode *c = &def->codes[i];
            int node = root;
            for (int k = c->length - 1; k >= 0; k--) {
                int bit = (c->code >> k) & 1;
                if (!k) {
                    d->nodes[node][bit] = (int16_t)(-1 - (c->level + DTS_LEVEL_BIAS));
                } else {
                    if (!d->nodes[node][bit])
                        d->nodes[node][bit] = (int16_t)used++;
                    node = d->nodes[node][bit];
                }
            }
        }
    }
}

// A code's level. *bad if the bits are no code.
static inline int read_code(const DtsDecoder *d, Bits *r, int book, bool *bad)
{
    int node = d->root[book];
    for (int depth = 0; depth < 24; depth++) {
        int next = d->nodes[node][bits_u1(r)];
        if (next < 0)
            return -1 - next - DTS_LEVEL_BIAS;
        if (!next)
            break;
        node = next;
    }
    *bad = true;
    return 0;
}

// ---------------------------------------------------------------------------
// Creation

DtsDecoder *dts_create(const DtsHeader *h)
{
    DtsDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->first = *h;
    if (!(d->frame = rt_alloc(16384 + 32))) {
        rt_free(d);
        return NULL;
    }
    build_books(d);
    const double pi = 3.14159265358979323846;
    for (int k = 0; k < 16; k++) {
        for (int i = 0; i < 16; i++) {
            d->cos1[k][i] = rt_cos((2 * i + 1) * (2 * k + 1) * pi / 64);
            d->cos2[k][i] = rt_cos(i * (2 * k + 1) * pi / 32);
        }
        d->sc[k] = 0.25 / (2 * rt_cos((2 * k + 1) * pi / 128));
        d->dc[k] = -0.25 / (2 * rt_sin((2 * k + 1) * pi / 128));
    }
    return d;
}

void dts_destroy(DtsDecoder *d)
{
    if (!d)
        return;
    rt_free(d->frame);
    rt_free(d);
}

void dts_reset(DtsDecoder *d)
{
    memset(d->hist, 0, sizeof(d->hist));
    memset(d->fir_x, 0, sizeof(d->fir_x));
    memset(d->fir_z, 0, sizeof(d->fir_z));
    memset(d->lfe_hist, 0, sizeof(d->lfe_hist));
}

// ---------------------------------------------------------------------------
// Filter banks (C.3.6, C.3.7)

// One sample of each subband to 32 samples of PCM.
static void qmf_slot(DtsDecoder *d, int ch, const double *fir, const double *x, double *out)
{
    double a[16], b[16];
    for (int k = 0; k < 16; k++) {
        double sa = 0, sb = x[0] * d->cos2[k][0];
        for (int i = 0; i < 16; i++)
            sa += (x[2 * i] + x[2 * i + 1]) * d->cos1[k][i];
        for (int i = 1; i < 16; i++)
            sb += (x[2 * i] + x[2 * i - 1]) * d->cos2[k][i];
        a[k] = sa;
        b[k] = sb;
    }
    double *X = d->fir_x[ch], *Z = d->fir_z[ch];
    memmove(X + 32, X, 512 * sizeof(double));
    for (int k = 0; k < 16; k++) {
        X[k] = d->sc[k] * (a[k] + b[k]);
        X[31 - k] = d->dc[k] * (a[k] - b[k]);
    }
    for (int i = 0, k = 31; i < 32; i++, k--) {
        double lo = 0, hi = 0;
        for (int j = 0; j < 512; j += 64) {
            lo += fir[i + j] * (X[i + j] - X[j + k]);
            hi += fir[32 + i + j] * (-X[i + j] - X[j + k]);
        }
        Z[i] += lo;
        Z[32 + i] += hi;
    }
    for (int i = 0; i < 32; i++) {
        out[i] = Z[i];
        Z[i] = Z[32 + i];
        Z[32 + i] = 0;
    }
}

// The LFE's decimated samples of a subframe (from d->lfe_hist on) to PCM.
static void lfe_interpolate(DtsDecoder *d, const double *in, int count, int lff, double *out)
{
    int factor = lff == 1 ? 128 : 64, taps = 512 / factor;
    const double *fir = lff == 1 ? dts_fir_lfe128 : dts_fir_lfe64;
    double buf[8 + 64];
    for (int i = 0; i < 8; i++)
        buf[i] = d->lfe_hist[i];
    for (int i = 0; i < count; i++)
        buf[8 + i] = in[i];
    for (int n = 0; n < count; n++)
        for (int k = 0; k < factor; k++) {
            double t = 0;
            for (int j = 0; j < taps; j++)
                t += buf[8 + n - j] * fir[k + j * factor];
            *out++ = t;
        }
    for (int i = 0; i < 8; i++)
        d->lfe_hist[i] = buf[count + i];
}

// ---------------------------------------------------------------------------
// One frame

typedef struct Audio {
    int nsubfs, npchs, lff, filts, amode;
    bool aspf, cpf, dynf, sumf, sums, lossless, hflag;
    int nsubs[MAX_PRIMARY], nvqsub[MAX_PRIMARY], joinx[MAX_PRIMARY], thuff[MAX_PRIMARY], shuff[MAX_PRIMARY], bhuff[MAX_PRIMARY];
    uint8_t sel[MAX_PRIMARY][10];
    double adj[MAX_PRIMARY][10];
} Audio;

// A scale factor's index: *sum runs on through the subframe where it's a difference.
static inline double read_scale(const DtsDecoder *d, Bits *r, int shuff, int *sum, bool *bad)
{
    if (shuff < 5)
        *sum += read_code(d, r, DTS_BOOK_SA129 + shuff, bad);
    else if (shuff == 5)
        *sum = (int)bits_u(r, 6);
    else
        *sum = (int)bits_u(r, 7);
    int top = shuff == 6 ? DTS_RMS7_VALID : DTS_RMS6_VALID;
    if (*sum < 0 || *sum >= top) {
        *bad = true;
        return 0;
    }
    return shuff == 6 ? dts_rms7[*sum] : dts_rms6[*sum];
}

// The 8 quantization indexes of a subband in a subsubframe.
static void read_audio(const DtsDecoder *d, Bits *r, int abits, int sel, int *out, bool *bad)
{
    static const uint8_t block_bits[8] = { 0, 7, 10, 12, 13, 15, 17, 19 };
    static const uint8_t block_levels[8] = { 0, 3, 5, 7, 9, 13, 17, 25 };
    static const uint8_t last_sel[11] = { 0, 1, 3, 3, 3, 3, 7, 7, 7, 7, 7 };
    if (abits > 10 || sel == last_sel[abits]) {
        if (abits <= 7) { // two block codes of four samples
            int levels = block_levels[abits], offset = (levels - 1) / 2;
            for (int b = 0; b < 2; b++) {
                uint32_t code = bits_u(r, block_bits[abits]);
                for (int m = 0; m < 4; m++) {
                    out[4 * b + m] = (int)(code % (uint32_t)levels) - offset;
                    code /= (uint32_t)levels;
                }
                if (code)
                    *bad = true;
            }
            return;
        }
        int size = abits - 3, shift = 32 - size;
        for (int m = 0; m < 8; m++)
            out[m] = (int32_t)(bits_u(r, size) << shift) >> shift;
        return;
    }
    int book = dts_audio_book[abits] + sel;
    for (int m = 0; m < 8; m++)
        out[m] = read_code(d, r, book, bad);
}

// Clause 5.4.3.
static void read_audio_header(Bits *r, Audio *a)
{
    a->nsubfs = (int)bits_u(r, 4) + 1;
    a->npchs = (int)bits_u(r, 3) + 1;
    int n = a->npchs > MAX_PRIMARY ? MAX_PRIMARY : a->npchs;
    if (a->npchs > MAX_PRIMARY) {
        r->overrun = true; // only with channels this core doesn't describe
        return;
    }
    for (int c = 0; c < n; c++) {
        a->nsubs[c] = (int)bits_u(r, 5) + 2;
        if (a->nsubs[c] > NUM_BANDS)
            r->overrun = true;
    }
    for (int c = 0; c < n; c++)
        a->nvqsub[c] = (int)bits_u(r, 5) + 1;
    for (int c = 0; c < n; c++)
        a->joinx[c] = (int)bits_u(r, 3);
    for (int c = 0; c < n; c++)
        a->thuff[c] = (int)bits_u(r, 2);
    for (int c = 0; c < n; c++)
        a->shuff[c] = (int)bits_u(r, 3);
    for (int c = 0; c < n; c++)
        a->bhuff[c] = (int)bits_u(r, 3);
    for (int c = 0; c < n; c++)
        a->sel[c][0] = (uint8_t)bits_u(r, 1);
    for (int s = 1; s < 5; s++)
        for (int c = 0; c < n; c++)
            a->sel[c][s] = (uint8_t)bits_u(r, 2);
    for (int s = 5; s < 10; s++)
        for (int c = 0; c < n; c++)
            a->sel[c][s] = (uint8_t)bits_u(r, 3);
    static const double adj[4] = { 1.0, 1.125, 1.25, 1.4375 };
    for (int s = 0; s < 10; s++) {
        int top = s == 0 ? 1 : s < 5 ? 3 : 7;
        for (int c = 0; c < n; c++) {
            a->adj[c][s] = 1;
            if (a->sel[c][s] < top)
                a->adj[c][s] = adj[bits_u(r, 2)];
        }
    }
    if (a->cpf)
        bits_skip(r, 16);
}

// One subframe from the stream into d->sub; returns its samples per subband,
// -1 if the data is damaged or more than `room`. Its LFE goes to `lfe_pcm`.
static int read_subframe(DtsDecoder *d, Bits *r, const Audio *a, int room, double *lfe_pcm, bool *bad)
{
    int nssc = (int)bits_u(r, 2) + 1, count = nssc * 8;
    bits_skip(r, 3); // PSC: only termination frames' partial subsubframes, which the frame's size bounds
    if (count > room)
        return -1;
    uint8_t pmode[MAX_PRIMARY][NUM_BANDS] = { 0 }, abits[MAX_PRIMARY][NUM_BANDS] = { 0 }, tmode[MAX_PRIMARY][NUM_BANDS] = { 0 };
    uint16_t pvq[MAX_PRIMARY][NUM_BANDS] = { 0 };
    double scales[MAX_PRIMARY][NUM_BANDS][2] = { 0 }, join[MAX_PRIMARY][NUM_BANDS] = { 0 };
    int n = a->npchs;
    for (int c = 0; c < n; c++)
        for (int b = 0; b < a->nsubs[c]; b++)
            pmode[c][b] = (uint8_t)bits_u1(r);
    for (int c = 0; c < n; c++)
        for (int b = 0; b < a->nsubs[c]; b++)
            if (pmode[c][b])
                pvq[c][b] = (uint16_t)bits_u(r, 12);
    for (int c = 0; c < n; c++) {
        int q = a->bhuff[c];
        for (int b = 0; b < a->nvqsub[c] && b < NUM_BANDS; b++) {
            int v = q == 5 ? (int)bits_u(r, 4) : q == 6 ? (int)bits_u(r, 5) : q < 5 ? read_code(d, r, DTS_BOOK_A12 + q, bad) : -1;
            if (v < 0 || v > 26)
                *bad = true;
            else
                abits[c][b] = (uint8_t)v;
        }
    }
    if (nssc > 1)
        for (int c = 0; c < n; c++)
            for (int b = 0; b < a->nvqsub[c] && b < NUM_BANDS; b++)
                if (abits[c][b])
                    tmode[c][b] = (uint8_t)read_code(d, r, DTS_BOOK_A4 + a->thuff[c], bad);
    for (int c = 0; c < n; c++) {
        int sum = 0, q = a->shuff[c];
        if (q == 7)
            *bad = true;
        for (int b = 0; b < a->nvqsub[c] && b < NUM_BANDS; b++)
            if (abits[c][b]) {
                scales[c][b][0] = read_scale(d, r, q, &sum, bad);
                if (tmode[c][b])
                    scales[c][b][1] = read_scale(d, r, q, &sum, bad);
            }
        for (int b = a->nvqsub[c]; b < a->nsubs[c]; b++)
            scales[c][b][0] = read_scale(d, r, q, &sum, bad);
    }
    int join_q[MAX_PRIMARY] = { 0 };
    for (int c = 0; c < n; c++)
        if (a->joinx[c])
            join_q[c] = (int)bits_u(r, 3);
    for (int c = 0; c < n; c++)
        if (a->joinx[c]) {
            int src = a->joinx[c] - 1;
            if (src >= n || join_q[c] == 7) {
                *bad = true;
                continue;
            }
            for (int b = a->nsubs[c]; b < a->nsubs[src]; b++) {
                // the books give a difference around the middle; the linear codes hold the index
                int v = join_q[c] < 5 ? read_code(d, r, DTS_BOOK_SA129 + join_q[c], bad) + 64
                                      : (int)bits_u(r, join_q[c] == 5 ? 6 : 7);
                if (v < 0 || v > 128)
                    *bad = true;
                else
                    join[c][b] = dts_joint[v];
            }
        }
    if (a->dynf)
        bits_skip(r, 8); // RANGE: compression at the listener's choice, not applied
    if (a->cpf)
        bits_skip(r, 16);
    if (*bad || r->overrun)
        return -1;

    // High-frequency VQ
    for (int c = 0; c < n; c++)
        for (int b = a->nvqsub[c]; b < a->nsubs[c]; b++) {
            const int8_t *v = dts_hf_vq[bits_u(r, 10)];
            double sc = scales[c][b][0] / 16;
            for (int m = 0; m < count; m++)
                d->sub[c][b][m] = v[m] * sc;
        }
    // LFE
    if (a->lff) {
        int m = 2 * a->lff * nssc;
        double lfe[64];
        for (int i = 0; i < m; i++)
            lfe[i] = (int8_t)bits_u(r, 8);
        uint32_t index = bits_u(r, 8);
        if (index >= DTS_RMS7_VALID) {
            *bad = true;
            return -1;
        }
        double sc = dts_rms7[index] * 0.035;
        for (int i = 0; i < m; i++)
            lfe[i] *= sc;
        lfe_interpolate(d, lfe, m, a->lff, lfe_pcm);
    }
    // Subsubframes
    for (int s = 0; s < nssc; s++) {
        for (int c = 0; c < n; c++)
            for (int b = 0; b < a->nvqsub[c] && b < NUM_BANDS; b++) {
                double *x = d->sub[c][b] + 8 * s;
                int q = abits[c][b];
                if (!q) {
                    for (int m = 0; m < 8; m++)
                        x[m] = 0;
                } else {
                    int in[8];
                    int sel = q <= 10 ? a->sel[c][q - 1] : 0;
                    read_audio(d, r, q, sel, in, bad);
                    double step = (a->lossless ? dts_step_lossless[q] : dts_step_lossy[q]) / 4194304.0;
                    int t = tmode[c][b] ? tmode[c][b] : nssc;
                    double sc = step * scales[c][b][s < t ? 0 : 1];
                    if (q <= 10)
                        sc *= a->adj[c][q - 1];
                    for (int m = 0; m < 8; m++)
                        x[m] = in[m] * sc;
                }
                if (pmode[c][b]) { // Inverse ADPCM, from the samples before
                    const int16_t *pc = dts_adpcm_vq[pvq[c][b]];
                    double *h = d->hist[c][b];
                    for (int m = 0; m < 8; m++) {
                        double p = 0;
                        for (int i = 0; i < 4; i++)
                            p += pc[i] * (m - 1 - i >= 0 ? x[m - 1 - i] : h[3 + (m - i)]);
                        x[m] += p / 8192;
                    }
                }
                double *h = d->hist[c][b];
                for (int i = 0; i < 4; i++)
                    h[i] = x[4 + i];
            }
        if (s == nssc - 1 || a->aspf) {
            if (bits_u(r, 16) != 0xffff)
                *bad = true;
        }
    }
    if (*bad || r->overrun)
        return -1;
    // What the VQ-coded subbands leave as history for later subframes
    for (int c = 0; c < n; c++)
        for (int b = a->nvqsub[c]; b < NUM_BANDS; b++)
            for (int i = 0; i < 4; i++)
                d->hist[c][b][i] = b < a->nsubs[c] ? d->sub[c][b][count - 4 + i] : 0;
    // Subbands no one has written are silent (sum/difference may pair them with a neighbour's)
    for (int c = 0; c < n; c++)
        for (int b = RT_MAX(a->nsubs[c], a->nvqsub[c]); b < NUM_BANDS; b++)
            for (int m = 0; m < count; m++)
                d->sub[c][b][m] = 0;
    // Joint intensity (C.3.4): subbands above the channel's own, copied and scaled
    for (int c = 0; c < n; c++)
        if (a->joinx[c]) {
            int src = a->joinx[c] - 1;
            for (int b = a->nsubs[c]; b < a->nsubs[src]; b++)
                for (int m = 0; m < count; m++)
                    d->sub[c][b][m] = join[c][b] * d->sub[src][b][m];
        }
    return count;
}

int dts_decode(DtsDecoder *d, const uint8_t *p, size_t n, size_t *used, float *out, bool *damaged)
{
    DtsHeader h;
    *used = 0;
    *damaged = false;
    if (!dts_parse_header(p, n, &h) || (size_t)h.frame_size > n)
        return 0;
    *used = (size_t)h.frame_size;
    if (h.rate != d->first.rate || h.amode != d->first.amode || h.lfe != d->first.lfe) {
        *damaged = true; // not what the output was opened for
        memset(out, 0, (size_t)h.samples * (size_t)d->first.channels * sizeof(float));
        return h.samples;
    }
    bool word14 = false, little = false;
    form_of(p, &word14, &little);
    size_t size = normalise(p, (size_t)h.frame_size, word14, little, d->frame, 16384);
    Bits r;
    bits_init(&r, d->frame, size);
    Audio a;
    memset(&a, 0, sizeof(a));
    bits_skip(&r, 32 + 1 + 5);
    a.cpf = bits_u1(&r);
    bits_skip(&r, 7 + 14 + 6 + 4);
    a.lossless = bits_u(&r, 5) == 31;
    bits_skip(&r, 1);
    a.dynf = bits_u1(&r);
    bits_skip(&r, 1 + 1 + 1 + 3 + 1); // TIMEF, AUXF, HDCD, EXT_AUDIO_ID, EXT_AUDIO
    a.aspf = bits_u1(&r);
    a.lff = (int)bits_u(&r, 2);
    a.hflag = bits_u1(&r);
    if (a.cpf)
        bits_skip(&r, 16);
    a.filts = (int)bits_u1(&r);
    bits_skip(&r, 4 + 2 + 3); // VERNUM, CHIST, PCMR
    a.sumf = bits_u1(&r);
    a.sums = bits_u1(&r);
    bits_skip(&r, 4); // DIALNORM: a level for the listener's system to apply, not applied
    a.amode = h.amode;
    read_audio_header(&r, &a);

    int primary = mode_channels[h.amode];
    bool bad = r.overrun || a.npchs < primary;
    if (!a.hflag)
        memset(d->hist, 0, sizeof(d->hist));
    const double *fir = a.filts ? dts_fir_perfect : dts_fir_lossy;
    int done = 0;
    int lfe_at = 0;
    for (int s = 0; s < a.nsubfs && !bad; s++) {
        int count = read_subframe(d, &r, &a, h.samples / 32 - done, d->pcm[MAX_PRIMARY] + lfe_at, &bad);
        if (count <= 0) {
            bad = true;
            break;
        }
        // Sum/difference (C.3.5): on all the channel pair's active subbands
        int front = h.amode == 5 || h.amode == 7 || h.amode == 9 ? 1 : 0, sur = h.amode == 8 ? 2 : 3;
        if (a.sumf || h.amode == 3) {
            for (int b = 0; b < NUM_BANDS; b++)
                for (int m = 0; m < count; m++) {
                    double l = d->sub[front][b][m], rr = d->sub[front + 1][b][m];
                    d->sub[front][b][m] = l + rr;
                    d->sub[front + 1][b][m] = l - rr;
                }
        }
        if (a.sums && (h.amode == 8 || h.amode == 9)) {
            for (int b = 0; b < NUM_BANDS; b++)
                for (int m = 0; m < count; m++) {
                    double l = d->sub[sur][b][m], rr = d->sub[sur + 1][b][m];
                    d->sub[sur][b][m] = l + rr;
                    d->sub[sur + 1][b][m] = l - rr;
                }
        }
        int active[MAX_PRIMARY];
        for (int c = 0; c < primary; c++) {
            active[c] = a.nsubs[c];
            if (a.joinx[c] && a.joinx[c] <= a.npchs && a.nsubs[a.joinx[c] - 1] > active[c])
                active[c] = a.nsubs[a.joinx[c] - 1];
        }
        // A pair's difference reaches as high as either of the two does
        if (a.sumf || h.amode == 3)
            active[front] = active[front + 1] = RT_MAX(active[front], active[front + 1]);
        if (a.sums && (h.amode == 8 || h.amode == 9))
            active[sur] = active[sur + 1] = RT_MAX(active[sur], active[sur + 1]);
        for (int c = 0; c < primary; c++) {
            for (int m = 0; m < count; m++) {
                double x[NUM_BANDS];
                for (int b = 0; b < NUM_BANDS; b++)
                    x[b] = b < active[c] ? d->sub[c][b][m] : 0;
                qmf_slot(d, c, fir, x, d->pcm[c] + (done + m) * 32);
            }
        }
        done += count;
        lfe_at += count * 32;
    }
    if (done * 32 != h.samples)
        bad = true;
    int channels = d->first.channels;
    if (bad) {
        *damaged = true;
        dts_reset(d);
        memset(out, 0, (size_t)h.samples * (size_t)channels * sizeof(float));
        return h.samples;
    }

    // WAVE order: by speaker
    int order[DTS_MAX_CHANNELS], used_channels = 0;
    for (uint32_t bit = 1; bit; bit <<= 1) {
        if (!(d->first.mask & bit))
            continue;
        if (bit == 0x8) {
            order[used_channels++] = MAX_PRIMARY;
        } else {
            for (int c = 0; c < primary; c++)
                if (mode_speakers[h.amode][c] == bit)
                    order[used_channels++] = c;
        }
    }
    const double gain = DTS_OUTPUT_GAIN;
    for (int c = 0; c < channels; c++) {
        const double *src = d->pcm[order[c]];
        double g = order[c] == MAX_PRIMARY ? DTS_LFE_GAIN : gain;
        float *o = out + c;
        for (int i = 0; i < h.samples; i++, o += channels)
            *o = (float)(src[i] * g);
    }
    return h.samples;
}
