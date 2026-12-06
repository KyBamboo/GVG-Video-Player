// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mp3.c - MPEG audio decoder, Layers I, II and III. See mp3.h. Clause
// numbers refer to ISO/IEC 11172-3 (MPEG-1); the LSF parts follow ISO/IEC
// 13818-3.
#include "mp3.h"
#include "bits.h"
#include "mp3_tables.h"
#include <emmintrin.h>

enum { MODE_STEREO, MODE_JOINT, MODE_DUAL, MODE_MONO };
enum { BLOCK_NORMAL, BLOCK_START, BLOCK_SHORT, BLOCK_STOP };

#define POW43_SIZE (15 + 8191 + 1) // big_values escape: 15 plus up to 13 linbits
#define RESERVOIR_KEEP 511         // main_data_begin reaches at most this far back
#define RESERVOIR_SIZE (RESERVOIR_KEEP + 4096)

// ---------------------------------------------------------------------------
// Frame header (2.4.1.3, 2.4.2.3)

static const uint16_t bitrates[2][3][15] = {
    { // MPEG-1, Layers I, II, III
        { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
    },
    { // MPEG-2 and 2.5
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
        { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
        { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
    },
};
static const uint16_t base_rates[3] = { 44100, 48000, 32000 };

bool mp3_parse_header(const uint8_t *p, Mp3Header *h)
{
    uint32_t v = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    int version = (int)(v >> 19) & 3, layer = 4 - (int)((v >> 17) & 3), br = (int)(v >> 12) & 15;
    int sr = (int)(v >> 10) & 3;
    if ((v >> 21) != 0x7ff || version == 1 || layer == 4 || br == 15 || sr == 3)
        return false;
    memset(h, 0, sizeof(*h));
    h->lsf = version != 3;
    h->mpeg25 = version == 0;
    h->layer = layer;
    h->crc = !((v >> 16) & 1);
    h->bitrate = bitrates[h->lsf][layer - 1][br] * 1000;
    h->sr_index = sr + (h->lsf ? 3 : 0) + (h->mpeg25 ? 3 : 0);
    h->sample_rate = base_rates[sr] >> (h->lsf + h->mpeg25);
    h->padding = (int)(v >> 9) & 1;
    h->mode = (int)(v >> 6) & 3;
    h->mode_ext = (int)(v >> 4) & 3;
    h->channels = h->mode == MODE_MONO ? 1 : 2;
    if (layer == 1) {
        h->samples = 384;
        h->frame_size = h->bitrate ? (12 * h->bitrate / h->sample_rate + h->padding) * 4 : 0;
    } else {
        h->samples = layer == 3 && h->lsf ? 576 : 1152;
        h->frame_size = h->bitrate ? h->samples / 8 * h->bitrate / h->sample_rate + h->padding : 0;
    }
    return true;
}

int mp3_side_info_size(const Mp3Header *h)
{
    if (h->lsf)
        return h->channels == 1 ? 9 : 17;
    return h->channels == 1 ? 17 : 32;
}

// ---------------------------------------------------------------------------
// Tables built once: Huffman trees, |q|^(4/3), filterbank constants

static int16_t trees[16][256][2]; // the 15 big_values codebooks, then count1 table A
static int8_t tree_of[32];        // big_values table -> tree, -1 if the table doesn't exist
static float pow43[POW43_SIZE];
static float synth_d[512];        // synthesis window D[i] (Table 3-B.3)
static float dct_scale[5][16];    // DCT-II of 32 >> level: 1 / (2 cos(pi (2n + 1) / (2N)))
static float imdct36_cos[36][18], imdct12_cos[12][6];
static float windows[4][36];      // by block type; [BLOCK_SHORT] is the 12-point window
static float is_left[7], is_right[7]; // MPEG-1 intensity stereo, by position
static float l12_scale[64];           // Layers I and II: scale factor i is 2^(1 - i/3); 63 is invalid
static float alias_cs[8], alias_ca[8];

// Binary tree for a prefix code: a child > 0 is a node, < 0 a symbol (-sym - 1).
static void build_tree(int16_t (*tree)[2], const uint16_t *codes, const uint8_t *bits, int n)
{
    int next = 1;
    for (int sym = 0; sym < n; sym++) {
        int node = 0;
        for (int b = bits[sym] - 1; b >= 0; b--) {
            int bit = (codes[sym] >> b) & 1;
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
    int next = 0;
    for (int t = 0; t < 32; t++) {
        tree_of[t] = -1;
        const HuffInfo *hi = &huff_info[t];
        if (!hi->code)
            continue;
        for (int u = 0; u < t; u++) // tables 16-23 and 24-31 share a codebook
            if (huff_info[u].code == hi->code)
                tree_of[t] = tree_of[u];
        if (tree_of[t] < 0) {
            tree_of[t] = (int8_t)next;
            build_tree(trees[next++], hi->code, hi->bits, hi->xsize * hi->xsize);
        }
    }
    uint16_t quad[16];
    for (int i = 0; i < 16; i++)
        quad[i] = quad_code_a[i];
    build_tree(trees[15], quad, quad_bits_a, 16);

    for (int i = 0; i < POW43_SIZE; i++)
        pow43[i] = (float)(i * rt_cbrt(i));

    // D[512 - i] mirrors D[i], negated except at multiples of 64.
    for (int i = 0; i <= 256; i++) {
        double v = synth_window[i] / 65536.0;
        synth_d[i] = (float)v;
        if (i > 0 && i < 256)
            synth_d[512 - i] = (float)(i % 64 ? -v : v);
    }
    for (int level = 0, n = 32; n > 1; level++, n /= 2)
        for (int i = 0; i < n / 2; i++)
            dct_scale[level][i] = (float)(0.5 / rt_cos(RT_PI * (2 * i + 1) / (2 * n)));

    // IMDCT (2.4.3.4.10.2): x_i = sum X_k cos(pi / 2n (2i + 1 + n / 2)(2k + 1))
    for (int i = 0; i < 36; i++)
        for (int k = 0; k < 18; k++)
            imdct36_cos[i][k] = (float)rt_cos(RT_PI / 72 * (2 * i + 1 + 18) * (2 * k + 1));
    for (int i = 0; i < 12; i++)
        for (int k = 0; k < 6; k++)
            imdct12_cos[i][k] = (float)rt_cos(RT_PI / 24 * (2 * i + 1 + 6) * (2 * k + 1));

    // Windows (2.4.3.4.10.3): normal, start, stop; short
    for (int i = 0; i < 36; i++) {
        double s = rt_sin(RT_PI / 36 * (i + 0.5));
        windows[BLOCK_NORMAL][i] = (float)s;
        windows[BLOCK_START][i] = (float)(i < 18 ? s : i < 24 ? 1 : i < 30 ? rt_sin(RT_PI / 12 * (i - 18 + 0.5)) : 0);
        windows[BLOCK_STOP][i] = (float)(i < 6 ? 0 : i < 12 ? rt_sin(RT_PI / 12 * (i - 6 + 0.5)) : i < 18 ? 1 : s);
    }
    for (int i = 0; i < 12; i++)
        windows[BLOCK_SHORT][i] = (float)rt_sin(RT_PI / 12 * (i + 0.5));

    // Intensity stereo ratio tan(pos pi / 12) as left/right factors (2.4.3.4.9.3)
    for (int i = 0; i < 7; i++) {
        double t = i == 6 ? 0 : rt_sin(i * RT_PI / 12) / rt_cos(i * RT_PI / 12);
        is_left[i] = i == 6 ? 1.0f : (float)(t / (1 + t));
        is_right[i] = i == 6 ? 0.0f : (float)(1 / (1 + t));
    }

    for (int i = 0; i < 63; i++)
        l12_scale[i] = (float)rt_exp2(1.0 - i / 3.0);

    // Alias reduction butterflies (Table 3-B.9)
    static const double ci[8] = { -0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037 };
    for (int i = 0; i < 8; i++) {
        double cs = 1 / rt_sqrt(1 + ci[i] * ci[i]);
        alias_cs[i] = (float)cs;
        alias_ca[i] = (float)(ci[i] * cs);
    }
    return TRUE;
}

static INIT_ONCE tables_once = INIT_ONCE_STATIC_INIT;

// 2^(n / 4)
static float pow2_quarter(int n)
{
    static const double frac[4] = { 1.0, 1.18920711500272106672, 1.41421356237309504880, 1.68179283050742908606 };
    return (float)rt_ldexp(frac[n & 3], n >> 2);
}

// ---------------------------------------------------------------------------
// Decoder state

typedef struct Granule {
    int part2_3_length, big_values, global_gain, scalefac_compress;
    int block_type;
    bool mixed; // the two lowest subbands use the normal window (and long scale factor bands if short)
    int table_select[3], subblock_gain[3];
    int region1_start, region2_start; // lines where the big_values regions change table
    int preflag, scalefac_scale, count1_table;
} Granule;

typedef struct SideInfo {
    int main_data_begin;
    bool damaged; // decodable, but some field was out of range
    uint8_t scfsi[2][4];
    Granule gr[2][2]; // [granule][channel]
} SideInfo;

typedef struct Channel {
    uint8_t sf_long[22], sf_short[13][3];   // scale factors; intensity positions in a right channel
    uint8_t max_long[22], max_short[13][3]; // LSF: each band's illegal intensity position
    float overlap[32][18];
    float v[2048]; // synthesis FIFO, stored twice so that 1024 values read without wrapping
    int v_pos;
    float sb[32][36]; // Layers I and II: subband samples of a frame
} Channel;

struct Mp3Decoder {
    Channel ch[2];
    uint8_t reservoir[RESERVOIR_SIZE];
    int reservoir_len;
    int32_t q[576]; // quantised values of the channel being read
    float xr[2][576];
    float hybrid[32][18]; // one channel's subband samples for a granule
};

// A scale factor band in bitstream order: long bands, then short bands
// with their three windows one after another.
typedef struct Band {
    int16_t start, len;
    int8_t sfb, window; // window -1 for long bands
} Band;

static int band_layout(const Mp3Header *h, const Granule *g, Band *out)
{
    const uint8_t *bl = band_long[h->sr_index], *bs = band_short[h->sr_index];
    int n = 0, k = 0, long_bands = 22, short_start = 13;
    if (g->block_type == BLOCK_SHORT) { // mixed: 36 lines of long bands first (72 at 8 kHz)
        long_bands = g->mixed ? (h->lsf ? 6 : 8) : 0;
        short_start = g->mixed ? 3 : 0;
    }
    for (int sfb = 0; sfb < long_bands; sfb++) {
        out[n++] = (Band){ (int16_t)k, bl[sfb], (int8_t)sfb, -1 };
        k += bl[sfb];
    }
    for (int sfb = short_start; sfb < 13; sfb++) {
        for (int w = 0; w < 3; w++) {
            out[n++] = (Band){ (int16_t)k, bs[sfb], (int8_t)sfb, (int8_t)w };
            k += bs[sfb];
        }
    }
    return n;
}

static int long_offset(int sr_index, int bands)
{
    int k = 0;
    for (int i = 0; i < bands; i++)
        k += band_long[sr_index][i];
    return k;
}

// ---------------------------------------------------------------------------
// Side information (2.4.1.7) and scale factors (2.4.2.7)

static bool read_side_info(Bits *b, const Mp3Header *h, SideInfo *si)
{
    int nch = h->channels, ngr = h->lsf ? 1 : 2;
    si->damaged = false;
    if (h->lsf) {
        si->main_data_begin = (int)bits_u(b, 8);
        bits_skip(b, nch == 1 ? 1 : 2); // private_bits
    } else {
        si->main_data_begin = (int)bits_u(b, 9);
        bits_skip(b, nch == 1 ? 5 : 3);
        for (int ch = 0; ch < nch; ch++)
            for (int k = 0; k < 4; k++)
                si->scfsi[ch][k] = (uint8_t)bits_u1(b);
    }
    for (int gr = 0; gr < ngr; gr++) {
        for (int ch = 0; ch < nch; ch++) {
            Granule *g = &si->gr[gr][ch];
            g->part2_3_length = (int)bits_u(b, 12);
            g->big_values = (int)bits_u(b, 9);
            g->global_gain = (int)bits_u(b, 8);
            g->scalefac_compress = (int)bits_u(b, h->lsf ? 9 : 4);
            if (g->big_values > 288) { // more than 576 lines: damaged, but decodable
                g->big_values = 288;
                si->damaged = true;
            }
            if (bits_u1(b)) { // window_switching_flag
                g->block_type = (int)bits_u(b, 2);
                g->mixed = bits_u1(b);
                if (g->block_type == BLOCK_NORMAL)
                    return false;
                g->table_select[0] = (int)bits_u(b, 5);
                g->table_select[1] = (int)bits_u(b, 5);
                g->table_select[2] = 0;
                for (int w = 0; w < 3; w++)
                    g->subblock_gain[w] = (int)bits_u(b, 3);
                // Implicit region boundaries: region 2 is empty.
                if (g->block_type == BLOCK_SHORT)
                    g->region1_start = h->sr_index == 8 ? 72 : 36;
                else
                    g->region1_start = long_offset(h->sr_index, 8);
                g->region2_start = 576;
            } else {
                g->block_type = BLOCK_NORMAL;
                g->mixed = false;
                for (int r = 0; r < 3; r++)
                    g->table_select[r] = (int)bits_u(b, 5);
                g->subblock_gain[0] = g->subblock_gain[1] = g->subblock_gain[2] = 0;
                int region0 = (int)bits_u(b, 4), region1 = (int)bits_u(b, 3);
                g->region1_start = long_offset(h->sr_index, region0 + 1);
                g->region2_start = long_offset(h->sr_index, RT_MIN(region0 + region1 + 2, 22));
            }
            g->preflag = h->lsf ? 0 : (int)bits_u1(b);
            g->scalefac_scale = (int)bits_u1(b);
            g->count1_table = (int)bits_u1(b);
        }
    }
    return !b->overrun;
}

static const uint8_t slen_table[2][16] = {
    { 0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4 },
    { 0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3 },
};

// MPEG-1: slen1 for the lower bands, slen2 for the upper; with scfsi a long
// block's second granule reuses groups of the first granule's scale factors.
static void read_scalefactors(Bits *b, const Granule *g, Channel *c, int gr, const uint8_t *scfsi)
{
    int slen1 = slen_table[0][g->scalefac_compress], slen2 = slen_table[1][g->scalefac_compress];
    if (g->block_type == BLOCK_SHORT) {
        int sfb = 0;
        if (g->mixed) {
            for (; sfb < 8; sfb++)
                c->sf_long[sfb] = (uint8_t)bits_u(b, slen1);
            sfb = 3;
        }
        for (; sfb < 12; sfb++)
            for (int w = 0; w < 3; w++)
                c->sf_short[sfb][w] = (uint8_t)bits_u(b, sfb < 6 ? slen1 : slen2);
        c->sf_short[12][0] = c->sf_short[12][1] = c->sf_short[12][2] = 0;
        return;
    }
    static const uint8_t group[5] = { 0, 6, 11, 16, 21 };
    for (int k = 0; k < 4; k++) {
        if (gr == 1 && scfsi[k])
            continue;
        for (int sfb = group[k]; sfb < group[k + 1]; sfb++)
            c->sf_long[sfb] = (uint8_t)bits_u(b, k < 2 ? slen1 : slen2);
    }
    c->sf_long[21] = 0;
}

// LSF (13818-3 2.4.3.2): scalefac_compress picks four slen partitions; the
// right channel of an intensity stereo pair uses its own tables and keeps
// the last bit as intensity_scale.
static void read_scalefactors_lsf(Bits *b, Granule *g, Channel *c, bool intensity_channel)
{
    int slen[4] = { 0 }, table, sfc = g->scalefac_compress;
    if (intensity_channel) {
        sfc >>= 1;
        if (sfc < 180) {
            slen[0] = sfc / 36, slen[1] = sfc % 36 / 6, slen[2] = sfc % 6, table = 3;
        } else if (sfc < 244) {
            sfc -= 180;
            slen[0] = sfc >> 4, slen[1] = (sfc >> 2) & 3, slen[2] = sfc & 3, table = 4;
        } else {
            sfc -= 244;
            slen[0] = sfc / 3, slen[1] = sfc % 3, table = 5;
        }
    } else if (sfc < 400) {
        slen[0] = (sfc >> 4) / 5, slen[1] = (sfc >> 4) % 5, slen[2] = (sfc >> 2) & 3, slen[3] = sfc & 3, table = 0;
    } else if (sfc < 500) {
        sfc -= 400;
        slen[0] = (sfc >> 2) / 5, slen[1] = (sfc >> 2) % 5, slen[2] = sfc & 3, table = 1;
    } else {
        sfc -= 500;
        slen[0] = sfc / 3, slen[1] = sfc % 3, table = 2;
        g->preflag = 1;
    }
    int kind = g->block_type == BLOCK_SHORT ? (g->mixed ? 2 : 1) : 0;
    uint8_t sf[40], max[40];
    int n = 0;
    for (int k = 0; k < 4; k++) {
        // The largest value a partition can carry is an illegal intensity
        // position: with no bits sent, that is 0.
        uint8_t illegal = (uint8_t)((1 << slen[k]) - 1);
        for (int i = 0; i < lsf_nsf[table][kind][k]; i++) {
            sf[n] = (uint8_t)bits_u(b, slen[k]);
            max[n++] = illegal;
        }
    }
    int i = 0, sfb = 0;
    if (kind != 1) { // long bands (all of them, or the mixed block's first six)
        for (; sfb < (kind == 0 ? 21 : 6); sfb++, i++) {
            c->sf_long[sfb] = sf[i];
            c->max_long[sfb] = max[i];
        }
        c->sf_long[21] = 0;
        c->max_long[21] = 0xff;
    }
    if (kind != 0) {
        for (sfb = kind == 2 ? 3 : 0; sfb < 12; sfb++) {
            for (int w = 0; w < 3; w++, i++) {
                c->sf_short[sfb][w] = sf[i];
                c->max_short[sfb][w] = max[i];
            }
        }
        for (int w = 0; w < 3; w++) {
            c->sf_short[12][w] = 0;
            c->max_short[12][w] = 0xff;
        }
    }
}

// ---------------------------------------------------------------------------
// Huffman spectral data (2.4.2.7 big_values and count1 regions)

static int huff(Bits *b, const int16_t (*tree)[2])
{
    int node = 0;
    for (int n = 0; n < 24; n++) {
        int v = tree[node][bits_u1(b)];
        if (v < 0)
            return -v - 1;
        if (v == 0 || b->overrun)
            return -1;
        node = v;
    }
    return -1;
}



// Quantised values into q[576]; *nonzero is the line past the last decoded
// one. Big values that would need bits past the granule's end are zero, and
// *damaged is set: the side information and the data disagree.
static bool read_huffman(Bits *b, const Granule *g, size_t end, int32_t *q, int *nonzero, bool *damaged)
{
    int big = g->big_values * 2, k = 0;
    int limit[3] = { RT_MIN(g->region1_start, big), RT_MIN(g->region2_start, big), big };
    for (int r = 0; r < 3; r++) {
        int t = g->table_select[r];
        if (k >= limit[r])
            continue;
        if (t == 0) {
            for (; k < limit[r]; k++)
                q[k] = 0;
            continue;
        }
        if (tree_of[t] < 0)
            return false;
        const int16_t (*tree)[2] = (const int16_t (*)[2])trees[tree_of[t]];
        int xsize = huff_info[t].xsize, linbits = huff_info[t].linbits;
        for (; k < limit[r]; k += 2) {
            if (b->pos >= end) {
                *damaged = true;
                for (; k < big; k++)
                    q[k] = 0;
                break;
            }
            int sym = huff(b, tree);
            if (sym < 0)
                return false;
            int x = sym / xsize, y = sym % xsize;
            if (linbits && x == 15)
                x += (int)bits_u(b, linbits);
            if (x && bits_u1(b))
                x = -x;
            if (linbits && y == 15)
                y += (int)bits_u(b, linbits);
            if (y && bits_u1(b))
                y = -y;
            q[k] = x;
            q[k + 1] = y;
        }
    }
    if (b->pos > end)
        *damaged = true;
    // count1: quadruples of -1..1 until the granule's bits run out. An
    // encoder may overshoot the end with the last one: that one is dropped.
    const int16_t (*quad)[2] = (const int16_t (*)[2])trees[15];
    while (k <= 572 && b->pos < end) {
        size_t at = b->pos;
        int sym = g->count1_table ? 15 - (int)bits_u(b, 4) : huff(b, quad);
        if (sym < 0)
            return false;
        int v[4] = { sym >> 3 & 1, sym >> 2 & 1, sym >> 1 & 1, sym & 1 };
        for (int j = 0; j < 4; j++)
            if (v[j] && bits_u1(b))
                v[j] = -1;
        if (b->pos > end) {
            b->pos = at;
            break;
        }
        for (int j = 0; j < 4; j++)
            q[k + j] = v[j];
        k += 4;
    }
    *nonzero = k;
    for (; k < 576; k++)
        q[k] = 0;
    return !b->overrun;
}

// ---------------------------------------------------------------------------
// Requantisation (2.4.3.4.7), stereo (2.4.3.4.9), reordering (2.4.3.4.8),
// alias reduction (2.4.3.4.10.1)

static void requantize(const Mp3Header *h, const Granule *g, const Channel *c, const int32_t *q, int nonzero,
                       float *xr)
{
    Band bands[22 + 39];
    int n = band_layout(h, g, bands), gain = g->global_gain - 210, shift = 1 + g->scalefac_scale;
    for (int i = 0; i < n; i++) {
        const Band *bd = &bands[i];
        float *x = xr + bd->start;
        if (bd->start >= nonzero) {
            for (int j = 0; j < bd->len; j++)
                x[j] = 0;
            continue;
        }
        int e;
        if (bd->window < 0)
            e = gain - ((c->sf_long[bd->sfb] + (g->preflag ? pretab[bd->sfb] : 0)) << shift);
        else
            e = gain - 8 * g->subblock_gain[bd->window] - (c->sf_short[bd->sfb][bd->window] << shift);
        float scale = pow2_quarter(e);
        const int32_t *v = q + bd->start;
        for (int j = 0; j < bd->len; j++) {
            int a = v[j] < 0 ? -v[j] : v[j];
            x[j] = v[j] < 0 ? -pow43[a] * scale : pow43[a] * scale;
        }
    }
}


// Left/right factors for an intensity-coded band of the right channel;
// false for an illegal position (the band is then M/S or plain stereo).
static bool intensity_factors(const Mp3Header *h, const Channel *c, const Band *bd, int intensity_scale, float *kl,
                              float *kr)
{
    int pos = bd->window < 0 ? c->sf_long[bd->sfb] : c->sf_short[bd->sfb][bd->window];
    if (!h->lsf) {
        if (pos >= 7)
            return false;
        *kl = is_left[pos];
        *kr = is_right[pos];
        return true;
    }
    int illegal = bd->window < 0 ? c->max_long[bd->sfb] : c->max_short[bd->sfb][bd->window];
    if (pos == illegal)
        return false;
    // Odd positions attenuate the left channel, even ones the right, by
    // io^((pos + 1) / 2) with io = 2^-1/4 or 2^-1/2 (intensity_scale).
    float f = pow2_quarter(-((pos + 1) >> 1) * (intensity_scale + 1));
    *kl = pos & 1 ? f : 1;
    *kr = pos & 1 ? 1 : f;
    return true;
}

// Joint stereo on a granule's two channels, still in bitstream order. The
// right channel's bands above its last nonzero value (per window for short
// blocks) are intensity coded: their scale factors are positions.
static void stereo(Mp3Decoder *d, const Mp3Header *h, const Granule *g)
{
    float *l = d->xr[0], *r = d->xr[1];
    bool ms = h->mode_ext & 2, is = h->mode_ext & 1;
    const float k = 0.70710678118654752f;
    Band bands[22 + 39];
    int n = band_layout(h, g, bands);
    bool in_is[22 + 39], found[4] = { false, false, false, false }; // windows 0-2, long bands
    for (int i = n - 1; i >= 0; i--) {
        const Band *bd = &bands[i];
        int w = bd->window < 0 ? 3 : bd->window;
        if (w == 3) // below the short part of a mixed block: any nonzero window ends it
            found[3] |= found[0] | found[1] | found[2];
        for (int j = 0; j < bd->len && !found[w]; j++)
            if (r[bd->start + j] != 0)
                found[w] = true;
        in_is[i] = is && !found[w];
    }
    for (int i = 0; i < n; i++) {
        const Band *bd = &bands[i];
        // The top band (21 long, 12 short) has no scale factor of its own. In
        // MPEG-1 it continues the band below if that one is intensity coded
        // too; LSF streams give it the default position 0 (both factors 1).
        int src = i;
        bool top = bd->window < 0 ? bd->sfb == 21 : bd->sfb == 12;
        if (top)
            src = bd->window < 0 ? i - 1 : i - 3;
        float kl = 1, kr = 1, *pl = l + bd->start, *pr = r + bd->start;
        bool intensity;
        if (top && h->lsf)
            intensity = in_is[i];
        else
            intensity = in_is[i] && src >= 0 && in_is[src]
                     && intensity_factors(h, &d->ch[1], &bands[src], g->scalefac_compress & 1, &kl, &kr);
        if (intensity) {
            for (int j = 0; j < bd->len; j++) {
                float x = pl[j];
                pl[j] = x * kl;
                pr[j] = x * kr;
            }
        } else if (ms) {
            for (int j = 0; j < bd->len; j++) {
                float m = pl[j], s = pr[j];
                pl[j] = (m + s) * k;
                pr[j] = (m - s) * k;
            }
        }
    }
}

// Short windows from (band, window, line) to (line, window) order, so that
// each subband's 18 values hold its three windows' six lines interleaved.
static void reorder(const Mp3Header *h, const Granule *g, float *xr)
{
    Band bands[22 + 39];
    int n = band_layout(h, g, bands);
    float tmp[576];
    memcpy(tmp, xr, sizeof(tmp));
    for (int i = 0; i < n; i++) {
        const Band *bd = &bands[i];
        if (bd->window < 0)
            continue;
        int base = bd->start - bd->window * bd->len; // window 0 of this band
        for (int j = 0; j < bd->len; j++)
            xr[base + 3 * j + bd->window] = tmp[bd->start + j];
    }
}

static void antialias(const Granule *g, float *xr)
{
    int limit = 32;
    if (g->block_type == BLOCK_SHORT)
        limit = g->mixed ? 2 : 0; // only between the two long subbands of a mixed block
    for (int sb = 1; sb < limit; sb++) {
        float *p = xr + sb * 18;
        for (int i = 0; i < 8; i++) {
            float bu = p[-1 - i], bd = p[i];
            p[-1 - i] = bu * alias_cs[i] - bd * alias_ca[i];
            p[i] = bd * alias_cs[i] + bu * alias_ca[i];
        }
    }
}

// ---------------------------------------------------------------------------
// Filterbank: IMDCT with overlap-add (2.4.3.4.10), then the polyphase
// synthesis subband filter (Annex A, Figure A.2)

static void hybrid(Mp3Decoder *d, Channel *c, const Granule *g, const float *xr)
{
    for (int sb = 0; sb < 32; sb++) {
        const float *in = xr + sb * 18;
        float *out = d->hybrid[sb], *prev = c->overlap[sb], z[36];
        int type = g->mixed && sb < 2 ? BLOCK_NORMAL : g->block_type;
        bool silent = true;
        for (int i = 0; i < 18 && silent; i++)
            silent = in[i] == 0;
        if (silent) {
            for (int i = 0; i < 36; i++)
                z[i] = 0;
        } else if (type != BLOCK_SHORT) {
            // x[17 - i] = -x[i] and x[35 - i] = x[18 + i]: 18 sums give all 36
            float x[36];
            for (int i = 0; i < 9; i++) {
                float s1 = 0, s2 = 0;
                for (int k = 0; k < 18; k++) {
                    s1 += in[k] * imdct36_cos[i][k];
                    s2 += in[k] * imdct36_cos[18 + i][k];
                }
                x[i] = s1;
                x[17 - i] = -s1;
                x[18 + i] = s2;
                x[35 - i] = s2;
            }
            for (int i = 0; i < 36; i++)
                z[i] = x[i] * windows[type][i];
        } else {
            for (int i = 0; i < 36; i++)
                z[i] = 0;
            for (int w = 0; w < 3; w++) {
                float x[12]; // likewise x[5 - i] = -x[i], x[11 - i] = x[6 + i]
                for (int i = 0; i < 3; i++) {
                    float s1 = 0, s2 = 0;
                    for (int k = 0; k < 6; k++) {
                        s1 += in[3 * k + w] * imdct12_cos[i][k];
                        s2 += in[3 * k + w] * imdct12_cos[6 + i][k];
                    }
                    x[i] = s1;
                    x[5 - i] = -s1;
                    x[6 + i] = s2;
                    x[11 - i] = s2;
                }
                for (int i = 0; i < 12; i++)
                    z[6 + 6 * w + i] += x[i] * windows[BLOCK_SHORT][i];
            }
        }
        for (int i = 0; i < 18; i++) {
            out[i] = z[i] + prev[i];
            prev[i] = z[18 + i];
        }
        if (sb & 1) // frequency inversion of the odd subbands
            for (int i = 1; i < 18; i += 2)
                out[i] = -out[i];
    }
}

// Unnormalised DCT-II, X[k] = sum x[n] cos(pi (2n + 1) k / 2N), by Lee's
// split: the even outputs are the DCT of x[n] + x[N-1-n], the odd ones sums
// of neighbours of the DCT of (x[n] - x[N-1-n]) / (2 cos(pi (2n + 1) / 2N)).
static void dct_ii(const float *x, float *out, int n, int level)
{
    if (n == 1) {
        out[0] = x[0];
        return;
    }
    int h = n / 2;
    float a[16], b[16], ea[16], eb[17];
    for (int i = 0; i < h; i++) {
        a[i] = x[i] + x[n - 1 - i];
        b[i] = (x[i] - x[n - 1 - i]) * dct_scale[level][i];
    }
    dct_ii(a, ea, h, level + 1);
    dct_ii(b, eb, h, level + 1);
    eb[h] = 0;
    for (int k = 0; k < h; k++) {
        out[2 * k] = ea[k];
        out[2 * k + 1] = eb[k] + eb[k + 1];
    }
}

// `slots` time slots of 32 subband samples -> 32 PCM samples each (Annex
// A.2); subband k's sample t is s[k * pitch + t]. The matrixing
// V[i] = sum S[k] cos((16 + i)(2k + 1) pi / 64) is the DCT-II of S read at
// 16 + i, which folds back onto X[0..31] with signs.
static void synthesize(Channel *c, const float *s, int pitch, int slots, float *out, int stride)
{
    for (int t = 0; t < slots; t++) {
        float in[32], x[32];
        for (int k = 0; k < 32; k++)
            in[k] = s[k * pitch + t];
        dct_ii(in, x, 32, 0);
        c->v_pos = (c->v_pos - 64) & 1023;
        float *v = c->v + c->v_pos;
        for (int i = 0; i < 16; i++)
            v[i] = x[16 + i];
        v[16] = 0;
        for (int i = 17; i < 48; i++)
            v[i] = -x[48 - i];
        for (int i = 48; i < 64; i++)
            v[i] = -x[i - 48];
        memcpy(v + 1024, v, 64 * sizeof(float));
        for (int j = 0; j < 32; j += 4) {
            __m128 sum = _mm_setzero_ps();
            for (int i = 0; i < 8; i++) {
                sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(synth_d + 64 * i + j), _mm_loadu_ps(v + 128 * i + j)));
                sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(synth_d + 64 * i + 32 + j),
                                                 _mm_loadu_ps(v + 128 * i + 96 + j)));
            }
            float r[4];
            _mm_storeu_ps(r, sum);
            for (int q = 0; q < 4; q++)
                out[(t * 32 + j + q) * stride] = r[q];
        }
    }
}

// ---------------------------------------------------------------------------

Mp3Decoder *mp3_create(void)
{
    InitOnceExecuteOnce(&tables_once, init_tables, NULL, NULL);
    return rt_alloc(sizeof(Mp3Decoder));
}

void mp3_destroy(Mp3Decoder *d)
{
    rt_free(d);
}

void mp3_reset(Mp3Decoder *d)
{
    d->reservoir_len = 0;
    for (int ch = 0; ch < 2; ch++) {
        memset(d->ch[ch].overlap, 0, sizeof(d->ch[ch].overlap));
        memset(d->ch[ch].v, 0, sizeof(d->ch[ch].v));
        d->ch[ch].v_pos = 0;
    }
}

void mp3_discontinuity(Mp3Decoder *d)
{
    d->reservoir_len = 0;
}

// ---------------------------------------------------------------------------
// Layers I and II (2.4.1.5-2.4.1.6, 2.4.3.2-2.4.3.3)

// Layer II's quantisation: the number of steps each allocation index means,
// in the lists of Table 3-B.2 (and of 13818-3 Table B.1 for the low sampling
// frequencies); 0 is no allocation. The list's length is 2^nbal.
static const uint16_t l2_steps[8][16] = {
    { 0, 3, 7, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383, 32767, 65535 }, // B.2a/b, subbands 0-2
    { 0, 3, 5, 7, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 65535 },        // B.2a/b, 3-10
    { 0, 3, 5, 7, 9, 15, 31, 65535 },                                                    // B.2a/b, 11-22
    { 0, 3, 5, 65535 },                                                                  // B.2a/b, 23 on
    { 0, 3, 5, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383, 32767 },    // B.2c/d, 0-1
    { 0, 3, 5, 9, 15, 31, 63, 127 },                                                     // B.2c/d, 2 on; LSF 4-10
    { 0, 3, 5, 7, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383 },        // LSF, 0-3
    { 0, 3, 5, 9 },                                                                      // LSF, 11 on
};
static const uint8_t l2_nbal[8] = { 4, 4, 3, 2, 4, 3, 4, 2 };

// Which list each subband uses, per allocation table: a, b, c, d, LSF.
static const uint8_t l2_sblimit[5] = { 27, 30, 8, 12, 30 };
static uint8_t l2_class(int table, int sb)
{
    switch (table) {
    case 0:
    case 1: return sb < 3 ? 0 : sb < 11 ? 1 : sb < 23 ? 2 : 3;
    case 2:
    case 3: return sb < 2 ? 4 : 5;
    default: return sb < 4 ? 6 : sb < 11 ? 5 : 7;
    }
}

// A requantised sample: code c of a quantiser with `steps` steps, as the
// fraction (2c + 1 - steps) / steps, times its scale factor (2.4.3.2.4,
// 2.4.3.3.4: the same as inverting the code's top bit and applying C and D).
static inline float l12_sample(uint32_t c, int steps, float scale)
{
    return (float)(int)(2 * c + 1 - (uint32_t)steps) / (float)steps * scale;
}

static Mp3Result decode_l12(Mp3Decoder *d, const Mp3Header *h, const uint8_t *frame, size_t size, float *out)
{
    int nch = h->channels, bound = h->mode == MODE_JOINT ? 4 * (h->mode_ext + 1) : 32;
    size_t at = 4 + (h->crc ? 2 : 0);
    Bits b;
    bits_init(&b, frame + at, size > at ? size - at : 0);
    for (int ch = 0; ch < nch; ch++)
        memset(d->ch[ch].sb, 0, sizeof(d->ch[ch].sb));
    Mp3Result result = MP3_OK;
    if (h->layer == 1) {
        uint8_t alloc[2][32] = { { 0 } }, scf[2][32] = { { 0 } };
        for (int sb = 0; sb < 32; sb++)
            for (int ch = 0; ch < nch; ch++) {
                if (sb >= bound && ch == 1) { // joint stereo: one allocation for both
                    alloc[1][sb] = alloc[0][sb];
                    continue;
                }
                alloc[ch][sb] = (uint8_t)bits_u(&b, 4);
                if (alloc[ch][sb] == 15)
                    result = MP3_DAMAGED;
            }
        for (int sb = 0; sb < 32; sb++)
            for (int ch = 0; ch < nch; ch++)
                if (alloc[ch][sb])
                    scf[ch][sb] = (uint8_t)bits_u(&b, 6);
        for (int t = 0; t < 12; t++)
            for (int sb = 0; sb < 32; sb++) {
                uint32_t code = 0;
                for (int ch = 0; ch < nch; ch++) {
                    int a = alloc[ch][sb];
                    if (!a || a == 15)
                        continue;
                    if (sb < bound || ch == 0)
                        code = bits_u(&b, a + 1);
                    d->ch[ch].sb[sb][t] = l12_sample(code, (1 << (a + 1)) - 1, l12_scale[scf[ch][sb]]);
                }
            }
    } else {
        int per_channel = h->bitrate / (nch == 2 ? 2 : 1);
        int table = h->lsf ? 4 : per_channel <= 48000 ? (h->sample_rate == 32000 ? 3 : 2)
                  : per_channel <= 80000 ? 0 : (h->sample_rate == 48000 ? 0 : 1);
        int sblimit = l2_sblimit[table], jsbound = RT_MIN(bound, sblimit);
        uint8_t alloc[2][32] = { { 0 } }, scfsi[2][32] = { { 0 } }, scf[2][32][3] = { { { 0 } } };
        for (int sb = 0; sb < sblimit; sb++) {
            int cls = l2_class(table, sb);
            for (int ch = 0; ch < nch; ch++) {
                if (sb >= jsbound && ch == 1) {
                    alloc[1][sb] = alloc[0][sb];
                    continue;
                }
                alloc[ch][sb] = (uint8_t)bits_u(&b, l2_nbal[cls]);
            }
        }
        for (int sb = 0; sb < sblimit; sb++)
            for (int ch = 0; ch < nch; ch++)
                if (alloc[ch][sb])
                    scfsi[ch][sb] = (uint8_t)bits_u(&b, 2);
        for (int sb = 0; sb < sblimit; sb++)
            for (int ch = 0; ch < nch; ch++) {
                if (!alloc[ch][sb])
                    continue;
                uint8_t *s = scf[ch][sb];
                switch (scfsi[ch][sb]) { // which of the three parts carry their own scale factor
                case 0:
                    s[0] = (uint8_t)bits_u(&b, 6);
                    s[1] = (uint8_t)bits_u(&b, 6);
                    s[2] = (uint8_t)bits_u(&b, 6);
                    break;
                case 1:
                    s[0] = s[1] = (uint8_t)bits_u(&b, 6);
                    s[2] = (uint8_t)bits_u(&b, 6);
                    break;
                case 2:
                    s[0] = s[1] = s[2] = (uint8_t)bits_u(&b, 6);
                    break;
                default:
                    s[0] = (uint8_t)bits_u(&b, 6);
                    s[1] = s[2] = (uint8_t)bits_u(&b, 6);
                    break;
                }
            }
        for (int gr = 0; gr < 12; gr++) // twelve granules of three samples
            for (int sb = 0; sb < sblimit; sb++) {
                int cls = l2_class(table, sb);
                uint32_t codes[3] = { 0, 0, 0 };
                for (int ch = 0; ch < nch; ch++) {
                    int a = alloc[ch][sb];
                    if (!a)
                        continue;
                    int steps = l2_steps[cls][a];
                    if (sb < jsbound || ch == 0) {
                        if (steps == 3 || steps == 5 || steps == 9) { // three samples in one codeword
                            uint32_t c = bits_u(&b, steps == 3 ? 5 : steps == 5 ? 7 : 10);
                            for (int j = 0; j < 3; j++) {
                                codes[j] = c % (uint32_t)steps;
                                c /= (uint32_t)steps;
                            }
                        } else {
                            int nb = 0;
                            while ((1 << nb) - 1 < steps)
                                nb++;
                            for (int j = 0; j < 3; j++)
                                codes[j] = bits_u(&b, nb);
                        }
                    }
                    float scale = l12_scale[scf[ch][sb][gr / 4]];
                    for (int j = 0; j < 3; j++)
                        d->ch[ch].sb[sb][3 * gr + j] = l12_sample(codes[j], steps, scale);
                }
            }
    }
    if (b.overrun)
        result = MP3_DAMAGED;
    for (int ch = 0; ch < nch; ch++)
        synthesize(&d->ch[ch], &d->ch[ch].sb[0][0], 36, h->samples / 32, out + ch, nch);
    return result;
}

Mp3Result mp3_decode(Mp3Decoder *d, const uint8_t *frame, size_t size, float *out)
{
    Mp3Header h;
    if (size < 4 || !mp3_parse_header(frame, &h) || !h.bitrate)
        return MP3_NOT_LAYER3;
    if (h.layer != 3)
        return decode_l12(d, &h, frame, size, out);
    int nch = h.channels, ngr = h.lsf ? 1 : 2;
    size_t side_pos = 4 + (h.crc ? 2 : 0), side_size = (size_t)mp3_side_info_size(&h);
    SideInfo si;
    Bits b;
    if (size < side_pos + side_size) {
        memset(out, 0, (size_t)h.samples * (size_t)nch * sizeof(float));
        return MP3_DAMAGED;
    }
    Mp3Result result = MP3_OK;
    bits_init(&b, frame + side_pos, side_size);
    bool ok = read_side_info(&b, &h, &si);
    if (!ok || si.damaged)
        result = MP3_DAMAGED;

    // Bit reservoir: this frame's main data starts main_data_begin bytes
    // back into the main data of earlier frames. It goes into the reservoir
    // even when this frame's side information is bad, as later frames may
    // reach back into it.
    const uint8_t *md = frame + side_pos + side_size;
    size_t md_len = RT_MIN(size - side_pos - side_size, (size_t)(RESERVOIR_SIZE - RESERVOIR_KEEP));
    if (d->reservoir_len > RESERVOIR_KEEP) {
        memmove(d->reservoir, d->reservoir + d->reservoir_len - RESERVOIR_KEEP, RESERVOIR_KEEP);
        d->reservoir_len = RESERVOIR_KEEP;
    }
    int start = d->reservoir_len - si.main_data_begin;
    memcpy(d->reservoir + d->reservoir_len, md, md_len);
    d->reservoir_len += (int)md_len;
    if (ok && start < 0) {
        ok = false;
        result = MP3_NO_RESERVOIR;
    }
    if (ok)
        bits_init(&b, d->reservoir + start, (size_t)(d->reservoir_len - start));
    if (!ok) {
        memset(out, 0, (size_t)h.samples * (size_t)nch * sizeof(float));
        for (int ch = 0; ch < 2; ch++)
            memset(d->ch[ch].overlap, 0, sizeof(d->ch[ch].overlap));
        return result;
    }

    bool intensity = h.mode == MODE_JOINT && (h.mode_ext & 1);
    for (int gr = 0; gr < ngr; gr++) {
        for (int ch = 0; ch < nch; ch++) {
            Granule *g = &si.gr[gr][ch];
            size_t end = RT_MIN(b.pos + (size_t)g->part2_3_length, b.size * 8);
            if (h.lsf)
                read_scalefactors_lsf(&b, g, &d->ch[ch], intensity && ch == 1);
            else
                read_scalefactors(&b, g, &d->ch[ch], gr, si.scfsi[ch]);
            int nonzero = 0;
            bool damaged = false;
            if (b.pos > end || !read_huffman(&b, g, end, d->q, &nonzero, &damaged)) {
                memset(d->q, 0, sizeof(d->q));
                nonzero = 0;
                damaged = true;
            }
            if (damaged)
                result = MP3_DAMAGED;
            b.pos = end; // skip stuffing bits
            b.overrun = false;
            requantize(&h, g, &d->ch[ch], d->q, nonzero, d->xr[ch]);
        }
        if (h.mode == MODE_JOINT && nch == 2)
            stereo(d, &h, &si.gr[gr][1]);
        for (int ch = 0; ch < nch; ch++) {
            const Granule *g = &si.gr[gr][ch];
            if (g->block_type == BLOCK_SHORT)
                reorder(&h, g, d->xr[ch]);
            antialias(g, d->xr[ch]);
            hybrid(d, &d->ch[ch], g, d->xr[ch]);
            synthesize(&d->ch[ch], &d->hybrid[0][0], 18, 18, out + (size_t)gr * 576 * (size_t)nch + ch, nch);
        }
    }
    return result;
}
