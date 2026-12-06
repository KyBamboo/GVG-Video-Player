// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ac3.c - AC-3 and E-AC-3 decoder. See ac3.h. Section numbers refer to ATSC
// A/52:2018; E.x to its Annex E (Enhanced AC-3).
#include "ac3.h"
#include "ac3_tables.h"
#include "eac3_tables.h"

#define CPL 5 // channel index of the coupling channel
#define LFE 6 // and of the low frequency effects channel
#define NCH 7
#define MAX_DEP 8 // dependent substreams of a program

// Exponent strategies (Table 7.4)
#define EXP_REUSE 0
#define EXP_D15 1
#define EXP_D25 2
#define EXP_D45 3

// Delta bit allocation states (Table 5.16)
#define DBA_REUSE 0
#define DBA_NEW 1
#define DBA_NONE 2

// Channel locations of E-AC-3's custom channel map (Table E2.5), numbered
// from the map's most significant bit. Pairs code two channels, left first.
enum {
    LOC_L, LOC_C, LOC_R, LOC_LS, LOC_RS, LOC_LCRC, LOC_LRSRRS, LOC_CS,
    LOC_TS, LOC_LSDRSD, LOC_LWRW, LOC_VHLVHR, LOC_VHC, LOC_LTSRTS, LOC_LFE2, LOC_LFE,
};
#define LOC_PAIRS (1u << LOC_LCRC | 1u << LOC_LRSRRS | 1u << LOC_LSDRSD | 1u << LOC_LWRW | 1u << LOC_VHLVHR | 1u << LOC_LTSRTS)

// One substream: the program's independent one or a dependent one.
typedef struct Stream {
    bool eac3;
    int fscod, hth_shift; // hth_shift: 1 at the halved sample rates (fscod2)
    int acmod, nfchans, blocks, strmtyp;
    bool lfeon;
    int loc[NCH], right[NCH]; // the coded channels' locations (LFE last)
    float level[2], compr[2];

    // Frame-level E-AC-3 data (E.2.2.3)
    bool ahte, blkswe, dithflage, bamode, frmfgaincode, dbaflde, skipflde;
    int snroffststr, frmcsnroffst, frmfsnroffst;
    int cplstre[6], cplinub[6];
    int expstr[6][NCH];
    int ahtinu[NCH]; // 0 no, 1 to read in this block, -1 read: from aht[]
    int spxatten[5]; // attenuation code, -1 for none
    bool firstspxcos[5], firstcplcos[5], firstcplleak;
    bool tpnp[5];               // transient pre-noise processing for this channel in this frame
    int tpnp_loc[5], tpnp_len[5]; // transient location (samples from the frame's start), length

    // Audio block state: what a block doesn't resend carries over (5.4.3)
    int blksw[5], dithflag[5];
    float dynrng[2];
    bool cplinu;
    int chincpl[5], phsflginu, cplbegf, cplendf, ncplsubnd;
    uint8_t cplbndstrc[18]; // by coupling sub-band: 1 joins the band below
    float cplco[5][18];     // by sub-band from cplbegf
    int phsflg[18];
    int rematflg[4];
    bool spxinu;
    int chinspx[5], spxstrtf, spxbegf, spx_begin, spx_end;
    uint8_t spxbndstrc[17];
    float spxco[5][17], nblend[5][17], sblend[5][17]; // per spectral extension band
    int strtmant[NCH], endmant[NCH];
    uint8_t exps[NCH][256 + 16];
    int sdcycod, fdcycod, sgaincod, dbpbcod, floorcod;
    int csnroffst, fsnroffst[NCH], fgaincod[NCH];
    int cplfleak, cplsleak;
    int deltbae[NCH], deltnseg[NCH], deltoffst[NCH][8], deltlen[NCH][8], deltba[NCH][8];
    uint8_t bap[NCH][256]; // hebap for channels using AHT

    float aht[NCH][256][6]; // AHT: per bin, the six blocks' mantissas after the inverse DCT
    float coef[NCH][256];
    float delay[6][256]; // overlap halves, per coded channel (fbw, then LFE)
} Stream;

struct Ac3Decoder {
    uint32_t out_mask;
    int out_channels;
    float drc_scale;  // how much of dynrng to apply
    float dialogue;   // where to put dialogue, dB below full scale (0: leave the level alone)
    bool heavy;       // use compr (heavy compression) when the frame has it
    uint32_t rng;
    bool warned_ecpl;
    Stream main;
    Stream *dep[MAX_DEP];

    // Output runs one access unit behind decoding, so that transient
    // pre-noise processing can still rework the samples before a transient
    // (E.3.7): `held` is the unit decoded before, `cur` the latest.
    float *held, *cur;
    int held_len;
    int64_t pos; // samples decoded since the start (or a reset): where cur begins
    struct {
        int slot, len;
        int64_t at; // the transient's position, in samples like pos
    } pend[16];
    int npend;
};

// ---------------------------------------------------------------------------
// Bits

typedef struct Bits {
    const uint8_t *p;
    size_t pos, end; // in bits
    bool over;
} Bits;

static uint32_t gb(Bits *b, int n)
{
    if (!n)
        return 0;
    if (b->pos + (size_t)n > b->end) {
        b->over = true;
        b->pos = b->end;
        return 0;
    }
    uint32_t v = 0;
    while (n > 0) {
        int off = (int)(b->pos & 7), take = RT_MIN(8 - off, n);
        v = v << take | (uint32_t)(b->p[b->pos >> 3] >> (8 - off - take) & ((1u << take) - 1));
        b->pos += (size_t)take;
        n -= take;
    }
    return v;
}

static void skip(Bits *b, size_t n)
{
    if (b->pos + n > b->end) {
        b->over = true;
        b->pos = b->end;
    } else {
        b->pos += n;
    }
}

// ---------------------------------------------------------------------------
// Headers and channel layouts

static const int sample_rates[3] = { 48000, 44100, 32000 };
static const int bitrates[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
static const int acmod_nfchans[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };

// The channels of each acmod in coding order (Table 5.8); 1+1 plays as
// left and right, a single surround is centre surround.
static const int acmod_locs[8][5] = {
    { LOC_L, LOC_R },
    { LOC_C },
    { LOC_L, LOC_R },
    { LOC_L, LOC_C, LOC_R },
    { LOC_L, LOC_R, LOC_CS },
    { LOC_L, LOC_C, LOC_R, LOC_CS },
    { LOC_L, LOC_R, LOC_LS, LOC_RS },
    { LOC_L, LOC_C, LOC_R, LOC_LS, LOC_RS },
};

// A location's speaker position. Surrounds are the back pair, unless the
// program also has rear surrounds (7.1): then they are the side pair.
static uint32_t speaker(int loc, int right, bool rear_pair)
{
    switch (loc) {
    case LOC_L: return 0x1;
    case LOC_C: return 0x4;
    case LOC_R: return 0x2;
    case LOC_LS: return rear_pair ? 0x200 : 0x10;
    case LOC_RS: return rear_pair ? 0x400 : 0x20;
    case LOC_LCRC:
    case LOC_LWRW: return right ? 0x80 : 0x40;
    case LOC_LRSRRS: return right ? 0x20 : 0x10;
    case LOC_CS: return 0x100;
    case LOC_TS: return 0x800;
    case LOC_LSDRSD: return right ? 0x400 : 0x200;
    case LOC_VHLVHR: return right ? 0x4000 : 0x1000;
    case LOC_VHC: return 0x2000;
    case LOC_LTSRTS: return right ? 0x20000 : 0x8000;
    default: return 0x8; // LFE, LFE2
    }
}

// The coded channels of a substream as locations: from the custom channel
// map if it has one that fits, else from acmod and lfeon. Returns the count.
static int stream_locs(int acmod, bool lfeon, uint32_t chanmap, int *loc, int *right)
{
    int nf = acmod_nfchans[acmod], n = 0;
    if (chanmap) {
        for (int bit = 0; bit < 16 && n < NCH; bit++) {
            if (!(chanmap & 0x8000u >> bit))
                continue;
            loc[n] = bit;
            right[n++] = 0;
            if (LOC_PAIRS & 1u << bit && n < NCH) {
                loc[n] = bit;
                right[n++] = 1;
            }
        }
        if (n == nf + lfeon)
            return n;
    }
    for (n = 0; n < nf; n++) {
        loc[n] = acmod_locs[acmod][n];
        right[n] = n > 0 && loc[n] == loc[n - 1];
        if (acmod == 0 && n == 1) // 1+1: Ch2 on the right
            loc[n] = LOC_R;
    }
    if (lfeon) {
        loc[n] = LOC_LFE;
        right[n++] = 0;
    }
    return n;
}

static uint16_t crc_table[256];

static void crc_init(void)
{
    if (crc_table[1])
        return;
    for (int i = 0; i < 256; i++) {
        uint16_t c = (uint16_t)(i << 8);
        for (int k = 0; k < 8; k++)
            c = (uint16_t)(c & 0x8000 ? c << 1 ^ 0x8005 : c << 1); // x^16 + x^15 + x^2 + 1
        crc_table[i] = c;
    }
}

// The CRC of a whole syncframe after its sync word is 0 when intact (7.10.1).
static bool crc_ok(const uint8_t *p, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 2; i < n; i++)
        c = (uint16_t)(c << 8 ^ crc_table[(c >> 8 ^ p[i]) & 0xff]);
    return c == 0;
}

bool ac3_parse_header(const uint8_t *p, size_t n, Ac3Header *h)
{
    memset(h, 0, sizeof(*h));
    if (n < 8 || p[0] != 0x0b || p[1] != 0x77)
        return false;
    int bsid = p[5] >> 3;
    Bits b = { p, 16, n * 8, false };
    if (bsid <= 8) { // AC-3 (5.3.1, 5.3.2)
        int fscod = p[4] >> 6, frmsizecod = p[4] & 0x3f;
        if (fscod == 3 || frmsizecod > 37)
            return false;
        int kbps = bitrates[frmsizecod >> 1];
        int words = fscod == 0 ? kbps * 2 : fscod == 2 ? kbps * 3 : kbps * 1000 * 1536 / 44100 / 16 + (frmsizecod & 1);
        h->sample_rate = sample_rates[fscod];
        h->frame_size = words * 2;
        h->blocks = 6;
        h->bitrate = kbps;
        b.pos = 40 + 5 + 3; // syncinfo, bsid, bsmod
        h->acmod = (int)gb(&b, 3);
        if ((h->acmod & 1) && h->acmod != 1)
            b.pos += 2; // cmixlev
        if (h->acmod & 4)
            b.pos += 2; // surmixlev
        if (h->acmod == 2)
            b.pos += 2; // dsurmod
        h->lfe = gb(&b, 1);
    } else if (bsid >= 11 && bsid <= 16) { // E-AC-3 (E.2.2.2)
        h->eac3 = true;
        h->strmtyp = (int)gb(&b, 2);
        h->substreamid = (int)gb(&b, 3);
        h->frame_size = ((int)gb(&b, 11) + 1) * 2;
        int fscod = (int)gb(&b, 2), numblkscod = 3;
        if (fscod == 3) {
            int fscod2 = (int)gb(&b, 2);
            if (fscod2 == 3)
                return false;
            h->sample_rate = sample_rates[fscod2] / 2;
        } else {
            numblkscod = (int)gb(&b, 2);
            h->sample_rate = sample_rates[fscod];
        }
        h->blocks = numblkscod == 3 ? 6 : numblkscod + 1;
        h->acmod = (int)gb(&b, 3);
        h->lfe = gb(&b, 1);
        if (h->strmtyp == 3 || h->frame_size < 16)
            return false;
        h->bitrate = (int)((int64_t)h->frame_size * 8 * h->sample_rate / (h->blocks * 256) / 1000);
    } else {
        return false;
    }
    h->bsid = bsid;
    int loc[NCH], right[NCH];
    h->channels = stream_locs(h->acmod, h->lfe, 0, loc, right);
    for (int i = 0; i < h->channels; i++)
        h->mask |= speaker(loc[i], right[i], false);
    return true;
}

// A dependent substream's channel map (E.2.2.2), 0 if it has none.
static uint32_t dependent_chanmap(const uint8_t *p, size_t n, const Ac3Header *h)
{
    // syncword, strmtyp, substreamid, frmsiz, fscod, numblkscod (or fscod2), acmod, lfeon, bsid
    Bits b = { p, 16 + 2 + 3 + 11 + 2 + 2 + 3 + 1 + 5, n * 8, false };
    for (int i = 0; i < (h->acmod == 0 ? 2 : 1); i++) {
        gb(&b, 5); // dialnorm
        if (gb(&b, 1))
            gb(&b, 8); // compr
    }
    if (!gb(&b, 1)) // chanmape
        return 0;
    return gb(&b, 16);
}

size_t ac3_parse_unit(const uint8_t *p, size_t n, Ac3Header *h)
{
    if (!ac3_parse_header(p, n, h) || (size_t)h->frame_size > n || (h->eac3 && (h->strmtyp == 1 || h->substreamid)))
        return 0;
    int loc[16 + NCH], right[16 + NCH], count = stream_locs(h->acmod, h->lfe, 0, loc, right);
    size_t off = (size_t)h->frame_size;
    bool program0 = true;
    while (off + 8 <= n) {
        Ac3Header f;
        if (!ac3_parse_header(p + off, n - off, &f) || !f.eac3 || (f.strmtyp != 1 && !f.substreamid))
            break; // the next unit
        if (off + (size_t)f.frame_size > n)
            break;
        if (f.strmtyp != 1) {
            program0 = false; // another program: skipped, with its dependent substreams
        } else if (program0 && count + NCH <= 16 + NCH) {
            int dl[NCH], dr[NCH];
            int k = stream_locs(f.acmod, f.lfe, dependent_chanmap(p + off, n - off, &f), dl, dr);
            for (int i = 0; i < k && count < 16 + NCH; i++) {
                loc[count] = dl[i];
                right[count++] = dr[i];
            }
        }
        off += (size_t)f.frame_size;
    }
    if (off > (size_t)h->frame_size) { // E-AC-3 substreams follow (an AC-3 core's 7.1 extension, say)
        h->eac3 = true;
        h->bitrate = (int)((uint64_t)off * 8 * (uint64_t)h->sample_rate / (uint64_t)(h->blocks * 256) / 1000);
    }
    bool rear = false;
    for (int i = 0; i < count; i++)
        rear = rear || loc[i] == LOC_LRSRRS;
    h->mask = 0;
    for (int i = 0; i < count; i++)
        h->mask |= speaker(loc[i], right[i], rear);
    h->channels = 0;
    for (uint32_t m = h->mask; m; m &= m - 1)
        h->channels++;
    return off;
}

// ---------------------------------------------------------------------------
// Setup

static uint8_t masktab[256];
static float pow2neg[32]; // 2^-e
static float xcos1[128], xsin1[128], xcos2[64], xsin2[64];
static float fft_cos[64], fft_sin[64]; // e^(j 2 pi k / 128)
static float idct6_cos[6][6];           // the AHT inverse DCT (E.3.4.5)

static void tables_init(void)
{
    if (pow2neg[0] == 1.0f)
        return;
    crc_init();
    for (int b = 0; b < 50; b++)
        for (int k = 0; k < ac3_bndsz[b]; k++)
            masktab[ac3_bndtab[b] + k] = (uint8_t)b;
    for (int e = 0; e < 32; e++)
        pow2neg[e] = (float)rt_ldexp(1, -e);
    for (int k = 0; k < 128; k++) {
        double a = 2 * RT_PI * (8 * k + 1) / (8.0 * 512);
        xcos1[k] = (float)-rt_cos(a);
        xsin1[k] = (float)-rt_sin(a);
    }
    for (int k = 0; k < 64; k++) {
        double a = 2 * RT_PI * (8 * k + 1) / (4.0 * 512);
        xcos2[k] = (float)-rt_cos(a);
        xsin2[k] = (float)-rt_sin(a);
        fft_cos[k] = (float)rt_cos(2 * RT_PI * k / 128);
        fft_sin[k] = (float)rt_sin(2 * RT_PI * k / 128);
    }
    // C(m) = sqrt(2) sum_j R_j X(j) cos(j (2m + 1) pi / 12), R_0 = 1/sqrt(2), R_j = 1
    for (int m = 0; m < 6; m++)
        for (int j = 0; j < 6; j++)
            idct6_cos[m][j] = (float)((j ? rt_sqrt(2.0) : 1.0) * rt_cos(j * (2 * m + 1) * RT_PI / 12));
}

static void stream_init(Stream *s)
{
    memset(s, 0, sizeof(*s));
}

Ac3Decoder *ac3_create(uint32_t mask)
{
    tables_init();
    Ac3Decoder *d = rt_alloc(sizeof(*d));
    d->out_mask = mask;
    for (uint32_t m = mask; m; m &= m - 1)
        d->out_channels++;
    d->drc_scale = 1.0f;
    d->dialogue = 20.0f;
    d->heavy = true;
    d->rng = 0x12345678u;
    stream_init(&d->main);
    size_t unit = sizeof(float) * AC3_MAX_SAMPLES * (size_t)RT_MAX(d->out_channels, 1);
    d->held = rt_alloc(unit);
    d->cur = rt_alloc(unit);
    return d;
}

void ac3_destroy(Ac3Decoder *d)
{
    if (!d)
        return;
    for (int i = 0; i < MAX_DEP; i++)
        rt_free(d->dep[i]);
    rt_free(d->held);
    rt_free(d->cur);
    rt_free(d);
}

void ac3_reset(Ac3Decoder *d)
{
    memset(d->main.delay, 0, sizeof(d->main.delay));
    for (int i = 0; i < MAX_DEP; i++)
        if (d->dep[i])
            memset(d->dep[i]->delay, 0, sizeof(d->dep[i]->delay));
    d->held_len = 0;
    d->pos = 0;
    d->npend = 0;
}

void ac3_set_output(Ac3Decoder *d, float dialogue_db, bool heavy, float drc_scale)
{
    d->dialogue = dialogue_db;
    d->heavy = heavy;
    d->drc_scale = drc_scale;
}

static uint32_t rnd(Ac3Decoder *d)
{
    d->rng = d->rng * 1664525u + 1013904223u;
    return d->rng;
}

// Uniform dither in (-0.707, 0.707) (7.3.4).
static float dither(Ac3Decoder *d)
{
    return (float)(int32_t)rnd(d) * (0.707f / 2147483648.0f);
}

// Zero-mean, unit-variance noise for spectral extension (E.3.6.4.2.4).
static float noise(Ac3Decoder *d)
{
    return (float)(int32_t)rnd(d) * (1.7320508f / 2147483648.0f);
}

// ---------------------------------------------------------------------------
// Exponents (7.1)

// Decodes ngrps grouped exponents after the absolute one into dst; false if
// they leave the range 0..24.
static bool decode_exps(Bits *b, int strategy, int ngrps, int absexp, uint8_t *dst, int room)
{
    int size = strategy == EXP_D15 ? 1 : strategy == EXP_D25 ? 2 : 4, prev = absexp;
    if (ngrps < 0 || ngrps * 3 * size > room)
        return false;
    for (int g = 0; g < ngrps; g++) {
        int gexp = (int)gb(b, 7);
        if (gexp > 124)
            return false;
        int m[3] = { gexp / 25, gexp % 25 / 5, gexp % 5 };
        for (int k = 0; k < 3; k++) {
            prev += m[k] - 2;
            if (prev < 0 || prev > 24)
                return false;
            for (int j = 0; j < size; j++)
                *dst++ = (uint8_t)prev;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Bit allocation (7.2, E.3.4.3)

static int logadd(int a, int c)
{
    int d = a - c, address = RT_MIN((d < 0 ? -d : d) >> 1, 255);
    return d >= 0 ? a + ac3_latab[address] : c + ac3_latab[address];
}

static int calc_lowcomp(int a, int b0, int b1, int bin)
{
    if (bin < 7) {
        if (b0 + 256 == b1)
            a = 384;
        else if (b0 > b1)
            a = RT_MAX(0, a - 64);
    } else if (bin < 20) {
        if (b0 + 256 == b1)
            a = 320;
        else if (b0 > b1)
            a = RT_MAX(0, a - 64);
    } else {
        a = RT_MAX(0, a - 128);
    }
    return a;
}

// Fills s->bap[ch] (hebap with AHT) for bins start..end of channel ch.
static void bit_alloc(Stream *s, int ch)
{
    int start = s->strtmant[ch], end = s->endmant[ch];
    uint8_t *bap = s->bap[ch];
    const uint8_t *exp = s->exps[ch];
    if (end <= start)
        return;
    int sdecay = ac3_slowdec[s->sdcycod], fdecay = ac3_fastdec[s->fdcycod];
    int sgain = ac3_slowgain[s->sgaincod], dbknee = ac3_dbpbtab[s->dbpbcod], floor = ac3_floortab[s->floorcod];
    int fgain = ac3_fastgain[s->fgaincod[ch]];
    int snroffset = ((s->csnroffst - 15) << 4) + s->fsnroffst[ch];
    snroffset <<= 2;
    int fastleak = 0, slowleak = 0, lowcomp = 0;
    if (ch == CPL) {
        fastleak = (s->cplfleak << 8) + 768;
        slowleak = (s->cplsleak << 8) + 768;
    }

    int psd[256], bndpsd[50], excite[50], mask[50];
    for (int bin = start; bin < end; bin++)
        psd[bin] = 3072 - (exp[bin] << 7);

    // PSD integration (7.2.2.3)
    int j = start, k = masktab[start], lastbin;
    do {
        lastbin = RT_MIN(ac3_bndtab[k] + ac3_bndsz[k], end);
        bndpsd[k] = psd[j++];
        for (; j < lastbin; j++)
            bndpsd[k] = logadd(bndpsd[k], psd[j]);
        k++;
    } while (end > lastbin);

    // Excitation (7.2.2.4)
    int bndstrt = masktab[start], bndend = masktab[end - 1] + 1, begin;
    if (bndstrt == 0) { // fbw and lfe channels
        lowcomp = calc_lowcomp(lowcomp, bndpsd[0], bndpsd[1], 0);
        excite[0] = bndpsd[0] - fgain - lowcomp;
        lowcomp = calc_lowcomp(lowcomp, bndpsd[1], bndpsd[2], 1);
        excite[1] = bndpsd[1] - fgain - lowcomp;
        begin = 7;
        for (int bin = 2; bin < 7; bin++) {
            if (bndend != 7 || bin != 6)
                lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], bin);
            fastleak = bndpsd[bin] - fgain;
            slowleak = bndpsd[bin] - sgain;
            excite[bin] = fastleak - lowcomp;
            if ((bndend != 7 || bin != 6) && bndpsd[bin] <= bndpsd[bin + 1]) {
                begin = bin + 1;
                break;
            }
        }
        for (int bin = begin; bin < RT_MIN(bndend, 22); bin++) {
            if (bndend != 7 || bin != 6)
                lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], bin);
            fastleak = RT_MAX(fastleak - fdecay, bndpsd[bin] - fgain);
            slowleak = RT_MAX(slowleak - sdecay, bndpsd[bin] - sgain);
            excite[bin] = RT_MAX(fastleak - lowcomp, slowleak);
        }
        begin = 22;
    } else { // coupling channel
        begin = bndstrt;
    }
    for (int bin = begin; bin < bndend; bin++) {
        fastleak = RT_MAX(fastleak - fdecay, bndpsd[bin] - fgain);
        slowleak = RT_MAX(slowleak - sdecay, bndpsd[bin] - sgain);
        excite[bin] = RT_MAX(fastleak, slowleak);
    }

    // Masking curve (7.2.2.5). At E-AC-3's halved sample rates a band holds
    // the frequencies of the band half its number at the full rate.
    for (int bin = bndstrt; bin < bndend; bin++) {
        if (bndpsd[bin] < dbknee)
            excite[bin] += (dbknee - bndpsd[bin]) >> 2;
        mask[bin] = RT_MAX(excite[bin], ac3_hth[s->fscod][bin >> s->hth_shift]);
    }

    // Delta bit allocation (7.2.2.6)
    if (ch != LFE && (s->deltbae[ch] == DBA_REUSE || s->deltbae[ch] == DBA_NEW)) {
        int band = 0;
        for (int seg = 0; seg < s->deltnseg[ch] + 1; seg++) {
            band += s->deltoffst[ch][seg];
            int delta = s->deltba[ch][seg] >= 4 ? (s->deltba[ch][seg] - 3) << 7 : (s->deltba[ch][seg] - 4) << 7;
            for (int n = 0; n < s->deltlen[ch][seg] && band < 50; n++)
                mask[band++] += delta;
        }
    }

    // Bit allocation pointers (7.2.2.7); high efficiency ones with AHT (E.3.4.3.1)
    const uint8_t *table = s->ahtinu[ch] ? eac3_hebaptab : ac3_baptab;
    int i = start;
    j = masktab[start];
    do {
        lastbin = RT_MIN(ac3_bndtab[j] + ac3_bndsz[j], end);
        int m = mask[j] - snroffset - floor;
        if (m < 0)
            m = 0;
        m = (m & 0x1fe0) + floor;
        for (; i < lastbin; i++) {
            int address = (psd[i] - m) >> 5;
            bap[i] = table[RT_CLAMP(address, 0, 63)];
        }
        j++;
    } while (end > lastbin);
}

// ---------------------------------------------------------------------------
// Mantissas (7.3)

typedef struct Groups {
    int v1[3], n1, v2[3], n2, v4[2], n4; // values left in the current groups
} Groups;

static const int qbits[16] = { 0, 0, 0, 3, 0, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };

// One mantissa, as a fraction in (-1, 1).
static float mantissa(Bits *b, Groups *g, int bap, bool *bad)
{
    int code;
    switch (bap) {
    case 1:
        if (!g->n1) {
            code = (int)gb(b, 5);
            if (code > 26)
                *bad = true;
            g->v1[0] = code / 9;
            g->v1[1] = code % 9 / 3;
            g->v1[2] = code % 3;
            g->n1 = 3;
        }
        return (float)(g->v1[3 - g->n1--] - 1) * (2.0f / 3.0f);
    case 2:
        if (!g->n2) {
            code = (int)gb(b, 7);
            if (code > 124)
                *bad = true;
            g->v2[0] = code / 25;
            g->v2[1] = code % 25 / 5;
            g->v2[2] = code % 5;
            g->n2 = 3;
        }
        return (float)(g->v2[3 - g->n2--] - 2) * (2.0f / 5.0f);
    case 3:
        code = (int)gb(b, 3);
        if (code > 6)
            *bad = true;
        return (float)(code - 3) * (2.0f / 7.0f);
    case 4:
        if (!g->n4) {
            code = (int)gb(b, 7);
            if (code > 120)
                *bad = true;
            g->v4[0] = code / 11;
            g->v4[1] = code % 11;
            g->n4 = 2;
        }
        return (float)(g->v4[2 - g->n4--] - 5) * (2.0f / 11.0f);
    case 5:
        code = (int)gb(b, 4);
        if (code > 14)
            *bad = true;
        return (float)(code - 7) * (2.0f / 15.0f);
    default: { // 6..15: two's complement fractions
        int q = qbits[bap];
        int32_t v = (int32_t)(gb(b, q) << (32 - q)) >> (32 - q);
        return (float)v * pow2neg[q - 1];
    }
    }
}

// Mantissa bits for each hebap (Table E3.2): VQ index bits, then GAQ widths.
static const int hebap_bits[20] = { 0, 2, 3, 4, 5, 7, 8, 9, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };

static int32_t sbits(Bits *b, int n)
{
    return (int32_t)(gb(b, n) << (32 - n)) >> (32 - n);
}

// A channel's AHT mantissas for all six blocks (E.3.4): the gain-adaptive
// quantization mode and gains, then per bin a VQ index or six GAQ
// mantissas; inverse-DCT'd into s->aht[ch].
static bool read_aht(Stream *s, Bits *b, int ch, int start, int end)
{
    int gaqmod = (int)gb(b, 2), endbap = gaqmod < 2 ? 12 : 17, active = 0;
    for (int bin = start; bin < end; bin++)
        if (s->bap[ch][bin] > 7 && s->bap[ch][bin] < endbap)
            active++;
    // Gains, as log2: one bit each (modes 1, 2) or three to five bits (mode 3).
    uint8_t gains[256];
    int ngains = 0;
    if (gaqmod == 1 || gaqmod == 2) {
        for (int i = 0; i < active; i++)
            gains[ngains++] = gb(b, 1) ? (uint8_t)gaqmod : 0;
    } else if (gaqmod == 3) {
        for (int i = 0; i < active; i += 3) {
            int g = (int)gb(b, 5);
            if (g > 26)
                return false;
            uint8_t m[3] = { (uint8_t)(g / 9), (uint8_t)(g % 9 / 3), (uint8_t)(g % 3) };
            for (int k = 0; k < 3 && ngains < active; k++)
                gains[ngains++] = m[k];
        }
    }
    int next = 0;
    for (int bin = start; bin < end; bin++) {
        int hebap = s->bap[ch][bin], bits = hebap_bits[hebap];
        float x[6] = { 0 };
        if (!hebap) {
            // zero: dither is added per block, like AC-3's bap 0
        } else if (hebap < 8) { // vector quantization
            int idx = (int)gb(b, bits);
            for (int k = 0; k < 6; k++)
                x[k] = (float)eac3_vq[hebap][idx][k] * (1.0f / 32768.0f);
        } else { // gain adaptive quantization
            int lg = hebap < endbap && next < ngains ? gains[next++] : 0, gbits = bits - lg;
            for (int k = 0; k < 6; k++) {
                int32_t v = sbits(b, gbits);
                if (lg && v == -(1 << (gbits - 1))) { // the tag of a large mantissa
                    int mbits = bits - (2 - lg);
                    float y = (float)sbits(b, mbits) * pow2neg[mbits - 1];
                    float a = (float)eac3_gaq_remap_a[hebap - 8][lg - 1] * (1.0f / 32768.0f);
                    float c = y >= 0 ? pow2neg[lg] : (float)eac3_gaq_remap_b[hebap - 8][lg - 1] * (1.0f / 32768.0f);
                    x[k] = y + a * y + c;
                } else {
                    float y = (float)v * pow2neg[bits - 1];
                    x[k] = lg ? y : y + (float)eac3_gaq_remap_1[hebap - 8] * (1.0f / 32768.0f) * y;
                }
            }
        }
        for (int m = 0; m < 6; m++) {
            float acc = 0;
            for (int j = 0; j < 6; j++)
                acc += idct6_cos[m][j] * x[j];
            s->aht[ch][bin][m] = acc;
        }
    }
    return !b->over;
}

// ---------------------------------------------------------------------------
// Inverse transform (7.9.4)

// In-place complex IFFT of n = 64 or 128 points: z[k] = sum Z[j] e^(+j 2 pi jk / n).
static void ifft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1, step = 128 / len;
        for (int i = 0; i < n; i += len)
            for (int k = 0; k < half; k++) {
                float wr = fft_cos[k * step], wi = fft_sin[k * step];
                int a = i + k, c = a + half;
                float xr = re[c] * wr - im[c] * wi, xi = re[c] * wi + im[c] * wr;
                re[c] = re[a] - xr;
                im[c] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
    }
}

static void imdct_long(const float *X, float *x)
{
    float zr[128], zi[128];
    for (int k = 0; k < 128; k++) {
        float a = X[255 - 2 * k], c = X[2 * k];
        zr[k] = a * xcos1[k] - c * xsin1[k];
        zi[k] = c * xcos1[k] + a * xsin1[k];
    }
    ifft(zr, zi, 128);
    float yr[128], yi[128];
    for (int n = 0; n < 128; n++) {
        yr[n] = zr[n] * xcos1[n] - zi[n] * xsin1[n];
        yi[n] = zi[n] * xcos1[n] + zr[n] * xsin1[n];
    }
    const float *w = ac3_window;
    for (int n = 0; n < 64; n++) {
        x[2 * n] = -yi[64 + n] * w[2 * n];
        x[2 * n + 1] = yr[64 - n - 1] * w[2 * n + 1];
        x[128 + 2 * n] = -yr[n] * w[128 + 2 * n];
        x[128 + 2 * n + 1] = yi[128 - n - 1] * w[128 + 2 * n + 1];
        x[256 + 2 * n] = -yr[64 + n] * w[256 - 2 * n - 1];
        x[256 + 2 * n + 1] = yi[64 - n - 1] * w[256 - 2 * n - 2];
        x[384 + 2 * n] = yi[n] * w[128 - 2 * n - 1];
        x[384 + 2 * n + 1] = -yr[128 - n - 1] * w[128 - 2 * n - 2];
    }
}

static void imdct_short(const float *X, float *x)
{
    float z1r[64], z1i[64], z2r[64], z2i[64];
    for (int k = 0; k < 64; k++) {
        float a1 = X[2 * (127 - 2 * k)], c1 = X[2 * (2 * k)];         // X1[N/4-2k-1], X1[2k]
        float a2 = X[2 * (127 - 2 * k) + 1], c2 = X[2 * (2 * k) + 1]; // X2[...]
        z1r[k] = a1 * xcos2[k] - c1 * xsin2[k];
        z1i[k] = c1 * xcos2[k] + a1 * xsin2[k];
        z2r[k] = a2 * xcos2[k] - c2 * xsin2[k];
        z2i[k] = c2 * xcos2[k] + a2 * xsin2[k];
    }
    ifft(z1r, z1i, 64);
    ifft(z2r, z2i, 64);
    float y1r[64], y1i[64], y2r[64], y2i[64];
    for (int n = 0; n < 64; n++) {
        y1r[n] = z1r[n] * xcos2[n] - z1i[n] * xsin2[n];
        y1i[n] = z1i[n] * xcos2[n] + z1r[n] * xsin2[n];
        y2r[n] = z2r[n] * xcos2[n] - z2i[n] * xsin2[n];
        y2i[n] = z2i[n] * xcos2[n] + z2r[n] * xsin2[n];
    }
    const float *w = ac3_window;
    for (int n = 0; n < 64; n++) {
        x[2 * n] = -y1i[n] * w[2 * n];
        x[2 * n + 1] = y1r[64 - n - 1] * w[2 * n + 1];
        x[128 + 2 * n] = -y1r[n] * w[128 + 2 * n];
        x[128 + 2 * n + 1] = y1i[64 - n - 1] * w[128 + 2 * n + 1];
        x[256 + 2 * n] = -y2r[n] * w[256 - 2 * n - 1];
        x[256 + 2 * n + 1] = y2i[64 - n - 1] * w[256 - 2 * n - 2];
        x[384 + 2 * n] = y2i[n] * w[128 - 2 * n - 1];
        x[384 + 2 * n + 1] = -y2r[64 - n - 1] * w[128 - 2 * n - 2];
    }
}

// ---------------------------------------------------------------------------
// Spectral extension (E.3.6)

// The spectral extension bands of the current structure: their count and
// sizes in bins.
static int spx_bands(const Stream *s, int *size)
{
    int n = 1;
    size[0] = 12;
    for (int sb = s->spx_begin + 1; sb < s->spx_end; sb++) {
        if (s->spxbndstrc[sb])
            size[n - 1] += 12;
        else
            size[n++] = 12;
    }
    return n;
}

static void spectral_extension(Ac3Decoder *d, Stream *s, int ch)
{
    int size[17], nb = spx_bands(s, size);
    float *tc = s->coef[ch];
    int copystart = 25 + 12 * s->spxstrtf, copyend = 25 + 12 * s->spx_begin;
    int copy = copystart, insert = copyend;
    bool wrap[17];
    // Translation (E.3.6.4.1)
    for (int bnd = 0; bnd < nb; bnd++) {
        wrap[bnd] = copy + size[bnd] > copyend;
        if (wrap[bnd])
            copy = copystart;
        for (int i = 0; i < size[bnd]; i++) {
            if (copy == copyend)
                copy = copystart;
            tc[insert++] = tc[copy++];
        }
    }
    // Banded RMS (E.3.6.4.2.2)
    float rms[17];
    int bin = copyend;
    for (int bnd = 0; bnd < nb; bnd++) {
        float acc = 0;
        for (int i = 0; i < size[bnd]; i++, bin++)
            acc += tc[bin] * tc[bin];
        rms[bnd] = (float)rt_sqrt(acc / (float)size[bnd]);
    }
    // Notch filter at the border and at every wrap point (E.3.6.4.2.3)
    if (s->spxatten[ch] >= 0) {
        const float *a = eac3_spxattentab[s->spxatten[ch]];
        int at = copyend - 2;
        for (int bnd = 0; bnd < nb; bnd++) {
            if (bnd == 0 || wrap[bnd]) {
                for (int i = 0; i < 5; i++)
                    if (at + i >= 0 && at + i < 256)
                        tc[at + i] *= a[i < 3 ? i : 4 - i];
            }
            at += size[bnd];
        }
    }
    // Noise blending and scaling (E.3.6.4.2.4, E.3.6.4.3)
    bin = copyend;
    for (int bnd = 0; bnd < nb; bnd++) {
        float nscale = rms[bnd] * s->nblend[ch][bnd], sscale = s->sblend[ch][bnd], co = s->spxco[ch][bnd] * 32.0f;
        for (int i = 0; i < size[bnd]; i++, bin++)
            tc[bin] = (tc[bin] * sscale + noise(d) * nscale) * co;
    }
}

// ---------------------------------------------------------------------------
// Bit stream information and audio frame

// dynrng: a 3-bit signed shift and a 5-bit fraction, X.Y (7.7.1.2). Partial
// compression scales the code read as a signed fraction.
static float dynrng_gain(int v, float scale)
{
    if (scale != 1.0f) {
        float f = (float)(int8_t)v * scale;
        v = (int)(f < 0 ? f - 0.5f : f + 0.5f) & 0xff;
    }
    int x = (int8_t)v >> 5, y = v & 31;
    return (float)rt_ldexp((32 + y) / 64.0, x + 1);
}

// dialnorm and compr of program i (Ch1, or Ch2 in 1+1 mode).
static void level_info(Ac3Decoder *d, Stream *s, Bits *b, int i)
{
    int dialnorm = (int)gb(b, 5); // dialogue is this many dB below full scale (0 means 31)
    if (!dialnorm)
        dialnorm = 31;
    s->level[i] = d->dialogue > 0 ? (float)rt_exp2((dialnorm - d->dialogue) / 6.0205999) : 1.0f;
    s->compr[i] = 0;
    if (gb(b, 1)) { // compr: a 4-bit shift and a 4-bit fraction (7.7.2.2)
        int v = (int)gb(b, 8);
        s->compr[i] = (float)rt_ldexp((16 + (v & 15)) / 32.0, ((int8_t)v >> 4) + 1);
    }
}

static void ac3_bsi(Ac3Decoder *d, Stream *s, Bits *b)
{
    b->pos = 32;
    s->fscod = (int)gb(b, 2);
    s->hth_shift = 0;
    gb(b, 6);                  // frmsizecod
    gb(b, 5);                  // bsid
    gb(b, 3);                  // bsmod
    s->acmod = (int)gb(b, 3);
    if ((s->acmod & 1) && s->acmod != 1)
        gb(b, 2); // cmixlev
    if (s->acmod & 4)
        gb(b, 2); // surmixlev
    if (s->acmod == 2)
        gb(b, 2); // dsurmod
    s->lfeon = gb(b, 1);
    for (int i = 0; i < (s->acmod == 0 ? 2 : 1); i++) {
        level_info(d, s, b, i);
        if (gb(b, 1))
            gb(b, 8); // langcod
        if (gb(b, 1))
            gb(b, 7); // mixlevel, roomtyp
    }
    if (s->acmod != 0) {
        s->level[1] = s->level[0];
        s->compr[1] = s->compr[0];
    }
    gb(b, 2); // copyrightb, origbs
    for (int i = 0; i < 2; i++)
        if (gb(b, 1))
            gb(b, 14); // timecod1/2 (or Annex D's xbsi1/2, the same size)
    if (gb(b, 1)) // addbsie
        skip(b, (gb(b, 6) + 1) * 8);
    s->eac3 = false;
    s->blocks = 6;
    s->strmtyp = 0;
}

// E.2.2.2. Returns the custom channel map (0 if none).
static uint32_t eac3_bsi(Ac3Decoder *d, Stream *s, Bits *b)
{
    b->pos = 16;
    s->strmtyp = (int)gb(b, 2);
    gb(b, 3);  // substreamid
    gb(b, 11); // frmsiz
    s->fscod = (int)gb(b, 2);
    int numblkscod = 3;
    s->hth_shift = 0;
    if (s->fscod == 3) {
        s->fscod = (int)gb(b, 2); // fscod2: half of that rate
        s->hth_shift = 1;
    } else {
        numblkscod = (int)gb(b, 2);
    }
    s->blocks = numblkscod == 3 ? 6 : numblkscod + 1;
    s->acmod = (int)gb(b, 3);
    s->lfeon = gb(b, 1);
    gb(b, 5); // bsid
    level_info(d, s, b, 0);
    if (s->acmod == 0)
        level_info(d, s, b, 1);
    else {
        s->level[1] = s->level[0];
        s->compr[1] = s->compr[0];
    }
    uint32_t chanmap = 0;
    if (s->strmtyp == 1 && gb(b, 1))
        chanmap = gb(b, 16);
    if (gb(b, 1)) { // mixmdate
        if (s->acmod > 2)
            gb(b, 2); // dmixmod
        if ((s->acmod & 1) && s->acmod > 2)
            gb(b, 6); // ltrtcmixlev, lorocmixlev
        if (s->acmod & 4)
            gb(b, 6); // ltrtsurmixlev, lorosurmixlev
        if (s->lfeon && gb(b, 1))
            gb(b, 5); // lfemixlevcod
        if (s->strmtyp == 0) {
            if (gb(b, 1))
                gb(b, 6); // pgmscl
            if (s->acmod == 0 && gb(b, 1))
                gb(b, 6); // pgmscl2
            if (gb(b, 1))
                gb(b, 6); // extpgmscl
            int mixdef = (int)gb(b, 2);
            if (mixdef == 1)
                gb(b, 5);
            else if (mixdef == 2)
                gb(b, 12);
            else if (mixdef == 3)
                skip(b, (gb(b, 5) + 2) * 8); // mixdeflen: the mix data's length in bytes, less 2
            if (s->acmod < 2) {
                if (gb(b, 1))
                    gb(b, 14); // panmean, paninfo
                if (s->acmod == 0 && gb(b, 1))
                    gb(b, 14);
            }
            if (gb(b, 1)) { // frmmixcfginfoe
                if (s->blocks == 1)
                    gb(b, 5);
                else
                    for (int blk = 0; blk < s->blocks; blk++)
                        if (gb(b, 1))
                            gb(b, 5);
            }
        }
    }
    if (gb(b, 1)) { // infomdate
        gb(b, 5); // bsmod, copyrightb, origbs
        if (s->acmod == 2)
            gb(b, 4); // dsurmod, dheadphonmod
        if (s->acmod >= 6)
            gb(b, 2); // dsurexmod
        if (gb(b, 1))
            gb(b, 8); // mixlevel, roomtyp, adconvtyp
        if (s->acmod == 0 && gb(b, 1))
            gb(b, 8);
        if (!s->hth_shift)
            gb(b, 1); // sourcefscod
    }
    if (s->strmtyp == 0 && numblkscod != 3)
        gb(b, 1); // convsync
    if (s->strmtyp == 2 && (numblkscod == 3 || gb(b, 1)))
        gb(b, 6); // blkid: frmsizecod
    if (gb(b, 1)) // addbsie
        skip(b, (gb(b, 6) + 1) * 8);
    s->eac3 = true;
    return chanmap;
}

static int ceil_log2(int v)
{
    int n = 0;
    while ((1 << n) < v)
        n++;
    return n;
}

// E.2.2.3
static bool eac3_audfrm(Stream *s, Bits *b, int frame_size)
{
    int nb = s->blocks, nf = s->nfchans;
    bool expstre = true, transproce, spxattene;
    s->ahte = false;
    if (nb == 6) {
        expstre = gb(b, 1);
        s->ahte = gb(b, 1);
    }
    s->snroffststr = (int)gb(b, 2);
    transproce = gb(b, 1);
    s->blkswe = gb(b, 1);
    s->dithflage = gb(b, 1);
    s->bamode = gb(b, 1);
    s->frmfgaincode = gb(b, 1);
    s->dbaflde = gb(b, 1);
    s->skipflde = gb(b, 1);
    spxattene = gb(b, 1);

    // Coupling use per block
    memset(s->cplstre, 0, sizeof(s->cplstre));
    memset(s->cplinub, 0, sizeof(s->cplinub));
    s->cplstre[0] = 1;
    if (s->acmod > 1) {
        s->cplinub[0] = (int)gb(b, 1);
        for (int blk = 1; blk < nb; blk++) {
            s->cplstre[blk] = (int)gb(b, 1);
            s->cplinub[blk] = s->cplstre[blk] ? (int)gb(b, 1) : s->cplinub[blk - 1];
        }
    }
    int ncplblks = 0;
    for (int blk = 0; blk < nb; blk++)
        ncplblks += s->cplinub[blk];

    // Exponent strategies: per block, or a frame code (Table E2.10)
    memset(s->expstr, 0, sizeof(s->expstr));
    if (expstre) {
        for (int blk = 0; blk < nb; blk++) {
            if (s->cplinub[blk])
                s->expstr[blk][CPL] = (int)gb(b, 2);
            for (int ch = 0; ch < nf; ch++)
                s->expstr[blk][ch] = (int)gb(b, 2);
        }
    } else {
        int frmcpl = s->acmod > 1 && ncplblks > 0 ? (int)gb(b, 5) : 0, frmch[5];
        for (int ch = 0; ch < nf; ch++)
            frmch[ch] = (int)gb(b, 5);
        for (int blk = 0; blk < 6; blk++) {
            if (s->cplinub[blk])
                s->expstr[blk][CPL] = eac3_frm_expstr[frmcpl][blk];
            for (int ch = 0; ch < nf; ch++)
                s->expstr[blk][ch] = eac3_frm_expstr[frmch[ch]][blk];
        }
    }
    if (s->lfeon)
        for (int blk = 0; blk < nb; blk++)
            s->expstr[blk][LFE] = (int)gb(b, 1);

    // Converter exponent strategies (for E-AC-3 to AC-3 conversion)
    if (s->strmtyp == 0 && (nb == 6 || gb(b, 1)))
        for (int ch = 0; ch < nf; ch++)
            gb(b, 5);

    // Adaptive hybrid transform use: only where exponents come once per frame
    memset(s->ahtinu, 0, sizeof(s->ahtinu));
    if (s->ahte) {
        int ncplregs = 0;
        for (int blk = 0; blk < 6; blk++)
            if (s->cplstre[blk] || s->expstr[blk][CPL] != EXP_REUSE)
                ncplregs++;
        if (ncplblks == 6 && ncplregs == 1)
            s->ahtinu[CPL] = (int)gb(b, 1);
        for (int ch = 0; ch < nf + 1; ch++) {
            int c = ch < nf ? ch : LFE, regs = 0;
            if (c == LFE && !s->lfeon)
                break;
            for (int blk = 0; blk < 6; blk++)
                if (s->expstr[blk][c] != EXP_REUSE)
                    regs++;
            if (regs == 1)
                s->ahtinu[c] = (int)gb(b, 1);
        }
    }

    if (s->snroffststr == 0) {
        s->frmcsnroffst = (int)gb(b, 6);
        s->frmfsnroffst = (int)gb(b, 4);
    }
    for (int ch = 0; ch < 5; ch++)
        s->tpnp[ch] = false;
    if (transproce) { // transient pre-noise processing (E.3.7): applied once the transient is decoded
        for (int ch = 0; ch < nf; ch++) {
            if (!gb(b, 1)) // chintransproc
                continue;
            s->tpnp[ch] = true;
            s->tpnp_loc[ch] = (int)gb(b, 10) * 4; // transprocloc: in 4-sample steps
            s->tpnp_len[ch] = (int)gb(b, 8);      // transproclen
        }
    }
    for (int ch = 0; ch < 5; ch++)
        s->spxatten[ch] = -1;
    if (spxattene)
        for (int ch = 0; ch < nf; ch++)
            if (gb(b, 1))
                s->spxatten[ch] = (int)gb(b, 5);
    if (nb > 1 && gb(b, 1)) // blkstrtinfo
        skip(b, (size_t)(nb - 1) * (size_t)(4 + ceil_log2(frame_size / 2)));
    for (int ch = 0; ch < 5; ch++)
        s->firstspxcos[ch] = s->firstcplcos[ch] = true;
    s->firstcplleak = true;
    return !b->over;
}

// ---------------------------------------------------------------------------
// Audio block

static const uint8_t def_cplbndstrc[18] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 1, 1, 1, 1 };
static const uint8_t def_spxbndstrc[17] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1 };

static int cplstrt(const Stream *s)
{
    return 37 + 12 * s->cplbegf;
}

// Reads one audio block (5.3.3, E.2.2.4) and leaves its coefficients in s->coef.
static bool audio_block(Ac3Decoder *d, Stream *s, Bits *b, int blk)
{
    int nf = s->nfchans;
    bool e = s->eac3;
    for (int ch = 0; ch < nf; ch++)
        s->blksw[ch] = !e || s->blkswe ? (int)gb(b, 1) : 0;
    for (int ch = 0; ch < nf; ch++)
        s->dithflag[ch] = !e || s->dithflage ? (int)gb(b, 1) : 1;
    for (int i = 0; i < (s->acmod == 0 ? 2 : 1); i++) {
        if (gb(b, 1))
            s->dynrng[i] = dynrng_gain((int)gb(b, 8), d->drc_scale);
        else if (blk == 0)
            s->dynrng[i] = 1.0f;
    }
    if (s->acmod != 0)
        s->dynrng[1] = s->dynrng[0];

    // Spectral extension strategy and coordinates (E-AC-3)
    if (e && (blk == 0 || gb(b, 1))) {
        s->spxinu = gb(b, 1);
        if (s->spxinu) {
            for (int ch = 0; ch < nf; ch++)
                s->chinspx[ch] = s->acmod == 1 ? 1 : (int)gb(b, 1);
            s->spxstrtf = (int)gb(b, 2);
            s->spxbegf = (int)gb(b, 3);
            int spxendf = (int)gb(b, 3);
            s->spx_begin = s->spxbegf < 6 ? s->spxbegf + 2 : s->spxbegf * 2 - 3;
            s->spx_end = spxendf < 3 ? spxendf + 5 : spxendf * 2 + 3;
            if (blk == 0)
                memcpy(s->spxbndstrc, def_spxbndstrc, sizeof(s->spxbndstrc));
            if (gb(b, 1))
                for (int sb = s->spx_begin + 1; sb < s->spx_end; sb++)
                    s->spxbndstrc[sb] = (uint8_t)gb(b, 1);
            if (s->spx_begin >= s->spx_end || s->spx_end > 17 || s->spxstrtf > s->spx_begin)
                return false;
        } else {
            for (int ch = 0; ch < nf; ch++) {
                s->chinspx[ch] = 0;
                s->firstspxcos[ch] = true;
            }
        }
    }
    if (e && s->spxinu) {
        int size[17], nbnd = spx_bands(s, size);
        for (int ch = 0; ch < nf; ch++) {
            if (!s->chinspx[ch]) {
                s->firstspxcos[ch] = true;
                continue;
            }
            bool coe = s->firstspxcos[ch] || gb(b, 1);
            s->firstspxcos[ch] = false;
            if (!coe)
                continue;
            float noffset = (float)gb(b, 5) / 32.0f; // spxblnd
            int mstr = (int)gb(b, 2) * 3;
            int mant0 = 25 + 12 * s->spx_begin, endbin = 25 + 12 * s->spx_end;
            for (int bnd = 0; bnd < nbnd; bnd++) {
                int ex = (int)gb(b, 4), m = (int)gb(b, 2);
                s->spxco[ch][bnd] = (ex == 15 ? (float)m / 4.0f : (float)(m + 4) / 8.0f) * pow2neg[ex + mstr];
                float nratio = ((float)mant0 + 0.5f * (float)size[bnd]) / (float)endbin - noffset;
                nratio = RT_CLAMP(nratio, 0.0f, 1.0f);
                s->nblend[ch][bnd] = (float)rt_sqrt(nratio);
                s->sblend[ch][bnd] = (float)rt_sqrt(1.0f - nratio);
                mant0 += size[bnd];
            }
        }
    }

    // Coupling strategy
    if (e ? s->cplstre[blk] != 0 : gb(b, 1) != 0) {
        s->cplinu = e ? s->cplinub[blk] : (int)gb(b, 1);
        if (s->cplinu) {
            if (e && gb(b, 1)) { // ecplinu: enhanced coupling
                if (!d->warned_ecpl)
                    rt_log("ac3: enhanced coupling is not supported; muting those frames");
                d->warned_ecpl = true;
                return false;
            }
            for (int ch = 0; ch < nf; ch++)
                s->chincpl[ch] = e && s->acmod == 2 ? 1 : (int)gb(b, 1);
            s->phsflginu = s->acmod == 2 ? (int)gb(b, 1) : 0;
            s->cplbegf = (int)gb(b, 4);
            if (e && s->spxinu)
                s->cplendf = s->spxbegf < 6 ? s->spxbegf - 2 : s->spxbegf * 2 - 7;
            else
                s->cplendf = (int)gb(b, 4);
            s->ncplsubnd = 3 + s->cplendf - s->cplbegf;
            if (s->ncplsubnd < 1 || s->cplbegf + s->ncplsubnd > 18)
                return false;
            if (e && blk == 0)
                memcpy(s->cplbndstrc, def_cplbndstrc, sizeof(s->cplbndstrc));
            if (!e || gb(b, 1))
                for (int sb = s->cplbegf + 1; sb < s->cplbegf + s->ncplsubnd; sb++)
                    s->cplbndstrc[sb] = (uint8_t)gb(b, 1);
        } else {
            for (int ch = 0; ch < nf; ch++) {
                s->chincpl[ch] = 0;
                s->firstcplcos[ch] = true;
            }
            s->firstcplleak = true;
            s->phsflginu = 0;
        }
    } else if (!e && blk == 0) {
        return false;
    }

    // Coupling coordinates and phase flags
    if (s->cplinu) {
        bool any = false;
        for (int ch = 0; ch < nf; ch++) {
            if (!s->chincpl[ch]) {
                s->firstcplcos[ch] = true;
                continue;
            }
            bool coe = (e && s->firstcplcos[ch]) || gb(b, 1);
            s->firstcplcos[ch] = false;
            if (!coe)
                continue;
            any = true;
            int mstr = (int)gb(b, 2) * 3;
            float co = 0;
            for (int sb = 0; sb < s->ncplsubnd; sb++) {
                if (sb == 0 || !s->cplbndstrc[s->cplbegf + sb]) { // a new band's coordinate
                    int ex = (int)gb(b, 4), m = (int)gb(b, 4);
                    co = (ex == 15 ? (float)m / 16.0f : (float)(m + 16) / 32.0f) * pow2neg[ex + mstr];
                }
                s->cplco[ch][sb] = co;
            }
        }
        if (s->acmod == 2 && s->phsflginu && any) {
            int flag = 0;
            for (int sb = 0; sb < s->ncplsubnd; sb++) {
                if (sb == 0 || !s->cplbndstrc[s->cplbegf + sb])
                    flag = (int)gb(b, 1);
                s->phsflg[sb] = flag;
            }
        } else if (!s->phsflginu) {
            memset(s->phsflg, 0, sizeof(s->phsflg));
        }
    }

    // Rematrixing
    if (s->acmod == 2) {
        if ((e && blk == 0) || gb(b, 1)) { // rematstr
            int n = s->cplinu ? (s->cplbegf == 0 ? 2 : s->cplbegf < 3 ? 3 : 4)
                  : e && s->spxinu ? (s->spxbegf < 2 ? 3 : 4)
                                   : 4;
            for (int r = 0; r < 4; r++)
                s->rematflg[r] = r < n ? (int)gb(b, 1) : 0;
        } else if (!e && blk == 0) {
            return false;
        }
    }

    // Exponent strategies and bandwidths
    int expstr[NCH] = { 0 };
    if (e) {
        for (int ch = 0; ch < NCH; ch++)
            expstr[ch] = s->expstr[blk][ch];
        if (!s->cplinu)
            expstr[CPL] = EXP_REUSE;
    } else {
        if (s->cplinu)
            expstr[CPL] = (int)gb(b, 2);
        for (int ch = 0; ch < nf; ch++)
            expstr[ch] = (int)gb(b, 2);
        if (s->lfeon)
            expstr[LFE] = (int)gb(b, 1);
    }
    for (int ch = 0; ch < nf; ch++) {
        if (expstr[ch] == EXP_REUSE)
            continue;
        if (s->cplinu && s->chincpl[ch]) {
            s->endmant[ch] = cplstrt(s);
        } else if (e && s->spxinu && s->chinspx[ch]) {
            s->endmant[ch] = 25 + 12 * s->spx_begin;
        } else {
            int bw = (int)gb(b, 6);
            if (bw > 60)
                return false;
            s->endmant[ch] = (bw + 12) * 3 + 37;
        }
    }
    if (blk == 0) { // nothing to reuse yet
        for (int ch = 0; ch < nf; ch++)
            if (expstr[ch] == EXP_REUSE)
                return false;
        if ((s->cplinu && expstr[CPL] == EXP_REUSE) || (s->lfeon && expstr[LFE] == EXP_REUSE))
            return false;
    }

    // Exponents
    if (s->cplinu && expstr[CPL] != EXP_REUSE) {
        s->strtmant[CPL] = cplstrt(s);
        s->endmant[CPL] = 37 + 12 * (s->cplendf + 3);
        int ngrps = (s->endmant[CPL] - s->strtmant[CPL]) / (expstr[CPL] == EXP_D15 ? 3 : expstr[CPL] == EXP_D25 ? 6 : 12);
        int absexp = (int)gb(b, 4) << 1;
        if (!decode_exps(b, expstr[CPL], ngrps, absexp, s->exps[CPL] + s->strtmant[CPL], 256 + 16 - s->strtmant[CPL]))
            return false;
    }
    for (int ch = 0; ch < nf; ch++) {
        if (expstr[ch] == EXP_REUSE)
            continue;
        int en = s->endmant[ch];
        int ngrps = expstr[ch] == EXP_D15 ? (en - 1) / 3 : expstr[ch] == EXP_D25 ? (en - 1 + 3) / 6 : (en - 1 + 9) / 12;
        s->exps[ch][0] = (uint8_t)gb(b, 4);
        if (!decode_exps(b, expstr[ch], ngrps, s->exps[ch][0], s->exps[ch] + 1, 256 + 15))
            return false;
        gb(b, 2); // gainrng
    }
    if (s->lfeon && expstr[LFE] != EXP_REUSE) {
        s->exps[LFE][0] = (uint8_t)gb(b, 4);
        if (!decode_exps(b, EXP_D15, 2, s->exps[LFE][0], s->exps[LFE] + 1, 256 + 15))
            return false;
    }

    // Bit allocation parameters
    if (!e || s->bamode) {
        if (gb(b, 1)) { // baie
            s->sdcycod = (int)gb(b, 2);
            s->fdcycod = (int)gb(b, 2);
            s->sgaincod = (int)gb(b, 2);
            s->dbpbcod = (int)gb(b, 2);
            s->floorcod = (int)gb(b, 3);
        } else if (!e && blk == 0) {
            return false;
        }
    } else {
        s->sdcycod = 2;
        s->fdcycod = 1;
        s->sgaincod = 1;
        s->dbpbcod = 2;
        s->floorcod = 7;
    }
    if (!e) {
        if (gb(b, 1)) { // snroffste
            s->csnroffst = (int)gb(b, 6);
            if (s->cplinu) {
                s->fsnroffst[CPL] = (int)gb(b, 4);
                s->fgaincod[CPL] = (int)gb(b, 3);
            }
            for (int ch = 0; ch < nf; ch++) {
                s->fsnroffst[ch] = (int)gb(b, 4);
                s->fgaincod[ch] = (int)gb(b, 3);
            }
            if (s->lfeon) {
                s->fsnroffst[LFE] = (int)gb(b, 4);
                s->fgaincod[LFE] = (int)gb(b, 3);
            }
        } else if (blk == 0) {
            return false;
        }
    } else {
        if (s->snroffststr == 0) {
            s->csnroffst = s->frmcsnroffst;
            for (int ch = 0; ch < NCH; ch++)
                s->fsnroffst[ch] = s->frmfsnroffst;
        } else if (blk == 0 || gb(b, 1)) { // snroffste
            s->csnroffst = (int)gb(b, 6);
            if (s->snroffststr == 1) {
                int f = (int)gb(b, 4);
                for (int ch = 0; ch < NCH; ch++)
                    s->fsnroffst[ch] = f;
            } else {
                if (s->cplinu)
                    s->fsnroffst[CPL] = (int)gb(b, 4);
                for (int ch = 0; ch < nf; ch++)
                    s->fsnroffst[ch] = (int)gb(b, 4);
                if (s->lfeon)
                    s->fsnroffst[LFE] = (int)gb(b, 4);
            }
        }
        if (s->frmfgaincode && gb(b, 1)) { // fgaincode
            if (s->cplinu)
                s->fgaincod[CPL] = (int)gb(b, 3);
            for (int ch = 0; ch < nf; ch++)
                s->fgaincod[ch] = (int)gb(b, 3);
            if (s->lfeon)
                s->fgaincod[LFE] = (int)gb(b, 3);
        } else {
            for (int ch = 0; ch < NCH; ch++)
                s->fgaincod[ch] = 4;
        }
        if (s->strmtyp == 0 && gb(b, 1)) // convsnroffste
            gb(b, 10);
    }
    if (s->cplinu) {
        bool leake = e && s->firstcplleak ? true : gb(b, 1);
        s->firstcplleak = false;
        if (leake) {
            s->cplfleak = (int)gb(b, 3);
            s->cplsleak = (int)gb(b, 3);
        }
    }

    // Delta bit allocation
    if (!e || s->dbaflde) {
        if (gb(b, 1)) { // deltbaie
            if (s->cplinu)
                s->deltbae[CPL] = (int)gb(b, 2);
            for (int ch = 0; ch < nf; ch++)
                s->deltbae[ch] = (int)gb(b, 2);
            for (int ch = 0; ch <= CPL; ch++) {
                if ((ch >= nf && ch != CPL) || (ch == CPL && !s->cplinu))
                    continue;
                if (s->deltbae[ch] == 3)
                    return false; // reserved
                if (s->deltbae[ch] != DBA_NEW)
                    continue;
                s->deltnseg[ch] = (int)gb(b, 3);
                for (int seg = 0; seg <= s->deltnseg[ch]; seg++) {
                    s->deltoffst[ch][seg] = (int)gb(b, 5);
                    s->deltlen[ch][seg] = (int)gb(b, 4);
                    s->deltba[ch][seg] = (int)gb(b, 3);
                }
            }
        } else if (blk == 0) {
            for (int ch = 0; ch < NCH; ch++)
                s->deltbae[ch] = DBA_NONE;
        }
    } else {
        for (int ch = 0; ch < NCH; ch++)
            s->deltbae[ch] = DBA_NONE;
    }
    if ((!e || s->skipflde) && gb(b, 1)) // skiple
        skip(b, gb(b, 9) * 8);
    if (b->over)
        return false;

    // Bit allocation: every channel, every block (cheap, and always current).
    // All SNR offsets zero means no mantissa bits at all (7.2.2.1.1).
    bool used[NCH], zero = s->csnroffst == 0;
    for (int ch = 0; ch < NCH; ch++) {
        used[ch] = ch < nf || (ch == CPL && s->cplinu) || (ch == LFE && s->lfeon);
        if (used[ch] && s->fsnroffst[ch])
            zero = false;
    }
    for (int ch = 0; ch < NCH; ch++) {
        if (!used[ch])
            continue;
        if (ch < nf)
            s->strtmant[ch] = 0;
        if (ch == LFE) {
            s->strtmant[LFE] = 0;
            s->endmant[LFE] = 7;
        }
        if (zero)
            memset(s->bap[ch], 0, sizeof(s->bap[ch]));
        else if (s->ahtinu[ch] >= 0) // AHT channels allocate once, in the block that reads them
            bit_alloc(s, ch);
    }

    // Mantissas: fbw channels in order, the coupling channel after the first
    // coupled one, then the LFE; groups run across channels. AHT channels
    // read all six blocks at once.
    Groups g = { 0 };
    bool bad = false, got_cpl = false;
    float cplmant[256];
    for (int ch = 0; ch < nf + 1; ch++) {
        int c = ch < nf ? ch : LFE, end = s->endmant[c];
        if (c == LFE && !s->lfeon)
            break;
        float *coef = s->coef[c];
        memset(coef, 0, sizeof(s->coef[c]));
        bool dith = c != LFE && s->dithflag[ch];
        if (s->ahtinu[c]) {
            if (s->ahtinu[c] == 1) {
                if (!read_aht(s, b, c, 0, end))
                    return false;
                s->ahtinu[c] = -1;
            }
            for (int bin = 0; bin < end; bin++) {
                float m = s->bap[c][bin] ? s->aht[c][bin][blk] : dith ? dither(d) : 0.0f;
                coef[bin] = m * pow2neg[s->exps[c][bin]];
            }
        } else {
            for (int bin = 0; bin < end; bin++) {
                int bap = s->bap[c][bin];
                float m = bap ? mantissa(b, &g, bap, &bad) : dith ? dither(d) : 0.0f;
                coef[bin] = m * pow2neg[s->exps[c][bin]];
            }
        }
        if (ch < nf && s->cplinu && s->chincpl[ch] && !got_cpl) {
            int c0 = s->strtmant[CPL], c1 = s->endmant[CPL];
            if (s->ahtinu[CPL]) {
                if (s->ahtinu[CPL] == 1) {
                    if (!read_aht(s, b, CPL, c0, c1))
                        return false;
                    s->ahtinu[CPL] = -1;
                }
                for (int bin = c0; bin < c1; bin++)
                    cplmant[bin] = s->aht[CPL][bin][blk];
            } else {
                for (int bin = c0; bin < c1; bin++) {
                    int bap = s->bap[CPL][bin];
                    cplmant[bin] = bap ? mantissa(b, &g, bap, &bad) : 0.0f;
                }
            }
            got_cpl = true;
        }
    }
    if (b->over || bad)
        return false;

    // Decoupling (7.4); zero-bit coupling mantissas become each channel's own
    // dither, after decoupling, so the channels' dither is uncorrelated.
    if (s->cplinu) {
        for (int ch = 0; ch < nf; ch++) {
            if (!s->chincpl[ch])
                continue;
            float *c = s->coef[ch];
            for (int sb = 0; sb < s->ncplsubnd; sb++) {
                float co = s->cplco[ch][sb] * 8.0f;
                if (s->acmod == 2 && ch == 1 && s->phsflg[sb])
                    co = -co;
                int bin0 = 37 + 12 * (s->cplbegf + sb);
                for (int bin = bin0; bin < bin0 + 12; bin++) {
                    float m = s->bap[CPL][bin] ? cplmant[bin] : s->dithflag[ch] ? dither(d) : 0.0f;
                    c[bin] = m * pow2neg[s->exps[CPL][bin]] * co;
                }
            }
        }
    }

    // Rematrixing (7.5)
    if (s->acmod == 2) {
        static const int edges[5] = { 13, 25, 37, 61, 253 };
        int limit = s->cplinu ? cplstrt(s) : RT_MIN(s->endmant[0], s->endmant[1]);
        for (int r = 0; r < 4; r++) {
            if (!s->rematflg[r])
                continue;
            int end = RT_MIN(edges[r + 1], limit);
            for (int bin = edges[r]; bin < end; bin++) {
                float l = s->coef[0][bin], rr = s->coef[1][bin];
                s->coef[0][bin] = l + rr;
                s->coef[1][bin] = l - rr;
            }
        }
    }

    // Spectral extension (E.3.6)
    if (e && s->spxinu)
        for (int ch = 0; ch < nf; ch++)
            if (s->chinspx[ch])
                spectral_extension(d, s, ch);
    return true;
}

// ---------------------------------------------------------------------------
// Syncframes and access units

static int out_slot(const Ac3Decoder *d, uint32_t spk)
{
    if (!(d->out_mask & spk))
        return -1;
    int s = 0;
    for (uint32_t m = d->out_mask & (spk - 1); m; m &= m - 1)
        s++;
    return s;
}

// Decodes one syncframe of substream s into its channels' places in out.
static bool decode_frame(Ac3Decoder *d, Stream *s, const uint8_t *p, size_t size, float *out)
{
    if (!crc_ok(p, size))
        return false;
    Bits b = { p, 0, size * 8, false };
    uint32_t chanmap = 0;
    if ((p[5] >> 3) <= 8) {
        ac3_bsi(d, s, &b);
        memset(s->tpnp, 0, sizeof(s->tpnp));
    } else {
        chanmap = eac3_bsi(d, s, &b);
    }
    s->nfchans = acmod_nfchans[s->acmod];
    int n = stream_locs(s->acmod, s->lfeon, chanmap, s->loc, s->right);
    if (s->eac3 && !eac3_audfrm(s, &b, (int)size))
        return false;
    if (b.over)
        return false;
    bool rear = (d->out_mask & 0x630) == 0x630;
    int slot[NCH];
    for (int i = 0; i < n; i++)
        slot[i] = out_slot(d, speaker(s->loc[i], s->right[i], rear));
    int oc = d->out_channels, nf = s->nfchans;
    // Transients to rework once they are decoded. Their location counts from
    // the frame's first fully reconstructed sample, which comes a block (256
    // samples) into its output, after the overlap with the frame before -
    // where Windows' decoder puts them too, to the sample.
    for (int ch = 0; ch < nf; ch++) {
        if (s->tpnp[ch] && slot[ch] >= 0 && d->npend < (int)ARRAY_COUNT(d->pend)) {
            d->pend[d->npend].slot = slot[ch];
            d->pend[d->npend].len = s->tpnp_len[ch];
            d->pend[d->npend++].at = d->pos + 256 + s->tpnp_loc[ch];
        }
    }
    for (int blk = 0; blk < s->blocks; blk++) {
        if (!audio_block(d, s, &b, blk)) {
            memset(s->delay, 0, sizeof(s->delay));
            return false;
        }
        for (int ch = 0; ch < n; ch++) {
            int src = ch < nf ? ch : LFE, prog = s->acmod == 0 && ch == 1 ? 1 : 0;
            float gain = s->level[prog] * (d->heavy && s->compr[prog] > 0 ? s->compr[prog] : s->dynrng[prog]);
            float *X = s->coef[src], x[512];
            if (gain != 1.0f)
                for (int k = 0; k < 256; k++)
                    X[k] *= gain;
            if (ch < nf && s->blksw[ch])
                imdct_short(X, x);
            else
                imdct_long(X, x);
            float *dl = s->delay[ch];
            if (slot[ch] >= 0) {
                float *o = out + (size_t)blk * 256 * (size_t)oc + slot[ch];
                for (int k = 0; k < 256; k++)
                    o[(size_t)k * (size_t)oc] = 2.0f * (x[k] + dl[k]);
            }
            memcpy(dl, x + 256, sizeof(float) * 256);
        }
    }
    return true;
}

// Transient pre-noise processing (E.3.7): the audio before a transient,
// pre-noise included, is overwritten with a time-shifted copy of the audio
// before it, cross-faded in over TC1 = 256 and out over TC2 = 128 samples.
// The samples it touches must lie in held + cur, which they do for frames of
// six blocks; otherwise the transient is left as decoded.
static void apply_tpnp(Ac3Decoder *d, int slot, int64_t at, int len, int cur_len)
{
    enum { TC1 = 256, TC2 = 128 };
    int64_t first = d->pos - d->held_len; // the oldest sample still here
    int pnlen = (int)(at % 256) + 256;     // from the start of the block before the transient's
    int total = pnlen + len + TC1;
    int64_t synth_from = at - (2 * TC1 + 2 * pnlen), fix_from = at - total;
    if (synth_from < first || at > d->pos + cur_len)
        return;
    int oc = d->out_channels;
    float synth[2 * TC1 + 512];
    for (int i = 0; i < 2 * TC1 + pnlen; i++) {
        int64_t t = synth_from + i;
        synth[i] = t < d->pos ? d->held[(size_t)(t - first) * (size_t)oc + slot] : d->cur[(size_t)(t - d->pos) * (size_t)oc + slot];
    }
    for (int i = 0; i < total; i++) {
        int64_t t = fix_from + i;
        float *o = t < d->pos ? &d->held[(size_t)(t - first) * (size_t)oc + slot] : &d->cur[(size_t)(t - d->pos) * (size_t)oc + slot];
        float w; // the synthesis buffer's share: Hann cross-fades in and out
        if (i < TC1)
            w = 0.5f - 0.5f * (float)rt_cos(RT_PI * (i + 0.5) / TC1);
        else if (i >= total - TC2)
            w = 0.5f + 0.5f * (float)rt_cos(RT_PI * (i - (total - TC2) + 0.5) / TC2);
        else
            w = 1.0f;
        *o = *o * (1.0f - w) + synth[i] * w;
    }
}

int ac3_decode(Ac3Decoder *d, const uint8_t *p, size_t n, size_t *used, float *out, bool *damaged)
{
    Ac3Header h;
    *damaged = false;
    size_t size = ac3_parse_unit(p, n, &h);
    *used = size;
    if (!size) { // not the start of a unit: let the caller skip a lone frame
        Ac3Header f;
        if (ac3_parse_header(p, n, &f) && (size_t)f.frame_size <= n && f.eac3)
            *used = (size_t)f.frame_size;
        return 0;
    }
    int samples = h.blocks * 256, oc = d->out_channels;
    memset(d->cur, 0, sizeof(float) * (size_t)samples * (size_t)oc);
    bool ok = decode_frame(d, &d->main, p, (size_t)h.frame_size, d->cur);
    size_t off = (size_t)h.frame_size;
    bool program0 = true;
    while (ok && off < size) {
        Ac3Header f;
        ac3_parse_header(p + off, size - off, &f);
        if (f.strmtyp != 1) {
            program0 = false;
        } else if (program0 && f.substreamid < MAX_DEP && f.blocks == h.blocks) {
            Stream **dep = &d->dep[f.substreamid];
            if (!*dep) {
                *dep = rt_alloc(sizeof(Stream));
                stream_init(*dep);
            }
            decode_frame(d, *dep, p + off, (size_t)f.frame_size, d->cur); // a damaged one leaves the core's channels
        }
        off += (size_t)f.frame_size;
    }
    if (!ok) { // a silent unit in its place
        memset(d->cur, 0, sizeof(float) * (size_t)samples * (size_t)oc);
        *damaged = true;
    }
    // Transients decoded by now
    for (int i = 0; i < d->npend;) {
        if (d->pend[i].at <= d->pos + samples) {
            apply_tpnp(d, d->pend[i].slot, d->pend[i].at, d->pend[i].len, samples);
            d->pend[i] = d->pend[--d->npend];
        } else {
            i++;
        }
    }
    // Out goes the unit before; this one waits.
    int ready = d->held_len;
    memcpy(out, d->held, sizeof(float) * (size_t)ready * (size_t)oc);
    float *t = d->held;
    d->held = d->cur;
    d->cur = t;
    d->held_len = samples;
    d->pos += samples;
    return ready;
}

int ac3_flush(Ac3Decoder *d, float *out)
{
    int ready = d->held_len;
    memcpy(out, d->held, sizeof(float) * (size_t)ready * (size_t)d->out_channels);
    d->held_len = 0;
    d->npend = 0;
    return ready;
}
