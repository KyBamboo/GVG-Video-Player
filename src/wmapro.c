// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmapro.c - the WMA Pro decoder. See wmapro.h. Everything here was measured
// from Windows' WMA decoder: crafted frames went in, its float output came
// back, and the coefficients were read out of it with a forward MDCT; the
// layout was then checked by parsing Windows' encoder output frame by frame
// (every frame must end where its length says). The probes are in
// tools/wmaprobe (wmapro_*.py).
//
// Packet: 4 bits of sequence number, 2 bits (10), then L = log2(block_align)
// + 4 bits saying how many bits at the packet's start finish the frame begun
// in the packet before; then frames. A frame: its length in bits (L bits,
// counting itself), the tile layout, a post-processing bit (with more
// channels than one; set, a bit and then a matrix of 4 signed bits v per
// pair of output and input channel, row by row: -v / 8, on the frame's
// output; after a frame that had one too, going from that one to this one
// linearly across the output), the
// dynamic range gain (8 bits, when the encode options' bit 0x80 is set;
// Windows doesn't apply it), a skip bit (then a start-skip bit and its 2F-bit
// count of samples, an end-skip bit and its count), the subframes, any zeros,
// a 1 and a bit saying whether another frame begins in the packet the frame
// began in.
//
// Tiles: a bit set when every channel has the same subframes; then, going
// from the channels with the least of the frame decoded, a bit per such
// channel saying whether it takes part (when the layout isn't shared and
// more than one could), and the subframe's length: a 0 for the whole frame,
// else a 1 and 2 bits of (log2(frame_len / length) - 1) (with up to 16
// subframes; with 2 or 8, log2 of the count's log2 plus 1 plain bits of
// log2(frame_len / length)); no length when only the shortest fits.
//
// A frame's length field says a whole packet at most: at exactly that, the
// frame goes on to where the next packet's count says.
//
// Subframe (the channels whose next subframe starts here with this length):
// an extended-header bit (set: 2 bits of fill-bit count, or 0 and 4 bits
// giving the width of count - 1; the fill bits carry WMA 10 Pro's low bit
// rate data, below), a 0 (a 1 marks a subframe mode not worked out, which Windows'
// encoder uses now and then for sharp transients: its frame decodes as
// silence), a 0, then the channel groups until every channel
// is in one: with more than two channels left, a bit per channel saying
// whether it joins the group (else the rest form it). A pair: 0 for mid/side,
// 10 for none. Three or more: 0 for none, 10 for the default matrix, 11 for
// a matrix of 6-bit rotations (one per pair of members) and a sign bit per
// member. A transformed group then has 1 (every band) or a bit per band.
// Then a transmit bit per channel; if any is set: a bit (1: each channel's
// count of vector-coded coefficients follows, in 4s, in log2(n / 4) + 1
// bits), the quantiser step (6 bits, signed, added to 90 * bits / 16; -32
// and 31 go on in 5-bit steps until one isn't 31), with more than one
// channel a 3-bit modifier width and a bit per channel (set: its step goes up
// by that many bits plus 1, or 1), the scale factors of every channel and the
// coefficients of the transmitting ones.
//
// Scale factors: in a channel's first subframe of the frame, a 2-bit step
// (+1, dB) and a delta per band from 45 / step in wmapro_sf; in later ones a
// bit (0: keep), then changes in wmapro_sfrl to the ones before, resampled
// to this block size (band b takes the old band holding its middle): bands
// skipped, a level and a sign bit (1: up), the escape giving 8 bits of
// level, 5 of skip and a sign, until the end word.
//
// Coefficients: a table bit (wmapro_coef0 or 1), then the vector-coded ones
// in 4s: a 4-vector word (0 escapes to two 2-vector words, whose escape is
// two 1-vector words, whose escape is 100 + a large value), then a sign bit
// per nonzero value (0: positive); without counts, until more than n / 256
// zeros in a row. Then run/level codes from where they stopped, each with a
// sign bit, until the end of block or the block's end; the escape gives a
// large value (8, 16, 24 or 31 bits after 0, 10, 110, 111) and a run (0:
// none, 10 and 2 bits: 1-4, 110 and log2(n) bits: 4 on).
//
// Reconstruction: each group's matrix (by band, as flagged) on the
// coefficient levels; a pair in a stereo stream is (1 -1, 1 1) with its
// unflagged bands times 181/128, elsewhere (1 -1, 1 1) * 181/256. Rotation
// matrices start as the signs on the diagonal and, for each member i from
// the second and each x before it, turn rows x and i by the angle n pi / 64
// of their rotation (rows x, i <- x sin - i cos, x cos + i sin; n >= 32 as
// sin(64 - n), -sin(n - 32)), every element then rounded to 1/256; the
// default matrices are measured ones (wmapro_tables.h). A channel of a group
// that doesn't transmit takes what the matrix gives it. The LFE
// channel (the one with the channel mask's bit 0x8) keeps only its lowest
// (440 n + 3 (rate / 2) - 1) / rate bins (at least 4). Then per band:
// level * 10^(e / 20) / (n / 2) / 2^(bits - 1), e = the channel's step -
// (its largest scale factor - the band's) * scale step. Then the
// inverse MDCT, sine windows whose slopes are as long as the shorter
// neighbour, overlap-add.
//
// Low bit rate (codec data bytes 16-17 0xc042; 0x20c6, 32 kHz at 32 kbit/s,
// is another scheme, below the 0xc042 notes). The core
// stops at some bin and each subframe's fill bits say how to fill the block above it,
// in the output channels, just before the inverse MDCT. Only channels with something in them
// take part: one that transmits, or is in a transformed group with one. 01; a
// first block with any fill bits then has 1, 4 bits picking the top bin
// (lbr_tops; a shorter block's is that >> log2(frame / block)) and 000, and a 0
// if both channels take part; the rest 0; 3 bits per channel (bands have a power
// code; may mix; have a sign bit); 0000, or 0110000 seen when any channel may
// mix; 1; then 01 and a bit (1: bands of equal width), the bands less 1 (6 bits
// for equal widths, 5 otherwise), 1; or 10 (the same widths), the same; or 00
// and the bands less 1 (seen with one channel). Then each channel's bands: its
// level (the first channel's first in wmalbr_first, the others in wmalbr_delta
// as changes from the band before, a later channel's first from the first
// channel's first); at -140 or below that's all of the band, which is silent.
// Then a bit (1: the band is noise), if it may mix and isn't noise a bit (1: it
// mixes), once in the stream of bands, at the first that isn't noise, 2 bits of
// source range; unless it mixes the power code if it has one (0: square root of
// the magnitudes, 10: as they are, 11: squared), the sign bit if it has one (1:
// turned over); the position; if it mixes then 6 bits of noise position and the
// mix, in wmalbr_delta.
//
// Levels are half steps of 45/64 dB, 140.5 of them above 1, held to 93.5, the
// rms of the band (level * 2 / n / 2^15 for
// a block of n). A band's bins are the core from its position, or the noise
// table from 4 * 6 bits; through the power code and scaled to the level over
// the band. A mixed band takes the core where the core isn't zero and the
// noise where it is, the noise's rms over those bins being level * r, r =
// 10^(mix * 45 / 64 / 20), and the others' being level * (n - z r) / (n - z)
// for z of them zero.
//
// A channel's core ends at its last nonzero coefficient, a transform's group's
// at the last of any of them. Units are 1, 1, 2, 2, 4, 4, 4, 4 then 8 (or all
// 1), and a band spans its share of the way from there to the top, in 16-bit
// fractions, the last ending there; at most 769 bins. It reads from a range of
// A = core end + 1 - width: 2 bits 0: all of it; 1: the last (A + 1) / 2, or
// 64; 2: the last 128; 3: the last 256 (or all of A if it is less). Over 64: 6
// bits of v at (2v + 1) * range / 128 + 1/2. Less: enough bits for range - 1,
// the bin itself. The noise is read in the same bits whatever the block.
//
// 0x20c6 (32 kHz, 32 kbit/s, stereo): the core is the first channel of a
// mid/side pair (both output channels the mono), to some bin; its blocks'
// extended headers carry, in the frame's first a settings flag (key frames,
// every tenth: an 87-bit block and a few more, the stereo set found where it
// parses), in each a stereo flag and set, in the last (or only) the high
// band. Stereo set: 6 bits (3; 2 or 1 then a 1 in frames with short blocks),
// modes (level: 0 change from the frame before, 10 across frequency, 11
// absolute; decorrelation: 0 frame before, 1 frequency; phase as level), 20
// bands of level (2 dB: changes 0, 1 0^k 1 s for k + 1 <= 7, then escapes;
// absolute 1, 0 1^k 0 s for k + 1 <= 5, 0 11111 and 4 bits for 6 on),
// decorrelation 0..10 (a unary step from the value it changes from, without
// an end mark at the largest; a sign bit where both ways are possible) and,
// below 10, phase in eighths of a turn (0, 100 +1, 1010 -1, 1011 +2, 1100 -2,
// 1101 +3, 1110 -3, 1111 4; at 10 it is 0); then 3 bits. High band: a full
// set (1, 0, mixing, power codes, sign bits, a 5-bit layout of 4 to 14 bands
// in units 1, 1, 2, 2, 4, 4, 4, 4 then 8 from the core's top to 31/32 of the
// block; an 8-bit level in dB, at 128 or below the band is off; changes in
// wmalbr32_level; per band a noise bit, a mixed bit, a power code, a sign bit,
// 6 bits of position, if mixed 6 bits of noise position and a ratio), or a 0
// when there is none; then a 4-bit field saying whether an envelope set
// follows: the high band over some of the frame's blocks, shaped block by
// block in the slot transform, whose blocks follow the core's subframes (256,
// or 128 for a subframe of 128; l32_env_parse: the blocks no frame-domain set
// covers, or those fields 8-15 give). A split frame's subframes before the
// last may carry sets of their own for themselves (l32_ext). The
// band's rms is 10^((level - 278.515) / 20)
// over a frame-long block (in the scaled coefficients here), from the core at
// ((2 pos + 1) A + 64) >> 7, A = top + 1 - width, or the noise from 4 pos.
// Stereo: the mono in the envelope sets' block grid (blocks of 256 and 128 with
// WMA Pro's windows; between blocks of 256 a 256-hop lapped transform, sine
// window of 512, slots starting 128 samples before each 256 of output), frame
// f's parameters on slots 8(f-1) to 8(f-1)+7, each from the frame before's
// linearly at (i + 1/2) / 8 (amplitude ratio 10^(v/10), coherence 1 - c/10,
// half phase p pi / 8 by the steps sent, going round for more than 4), a block
// taking its slot's; per band the mixing coefficients of l32_mix, each
// channel's coherent part through an all-pass (a step of delay, then links of
// 1, 2, 3 steps with a = 0.7, 0.6, -0.5 and phases from the band's centre; 2
// links in bands 17-18, 1 negated in band 19; a block a step, one of 128 its
// bin k on the 256 bins' 2k times sqrt 2 and on 2k + 1 midway to bin k + 1,
// sqrt 2 (D[2k] + D[2k + 1]) out), ducked per band to the input's energy (a
// block of 128: its own bins), added at h / g. The stereo runs 384 samples
// behind the mono.
//
// Output: a frame gives the samples that no later block reaches, up to half
// its longest last subframe before its end (in the frame-local coordinates
// here, where its subframes cover [F/2, 3F/2): up to 3F/2 - that / 2). The
// stream's output starts at half the frame plus half the longest first
// subframe, or at the first frame's start skip if that is later (Windows'
// encoder writes F); an end skip drops that many samples from the end of
// the frame's output.
#include "wmapro.h"
#include "wmapro_tables.h"
#include "wmapro_lbr_tables.h"
#include "mdct.h"

#define MAX_CH 8
#define MAX_SIZES 5     // frame_len down to frame_len / 16
#define MAX_SUB 32      // subframes in a channel's frame
#define MAX_BANDS 32
#define PAD 8           // zero bytes after bit buffers
#define LBR_MAX_BANDS 64
#define LBR_MAX_WIDTH 769 // the noise's 1021 values, read from up to 252

static const int critical_hz[] = { 100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000, 2320,
                                   2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500, 20675, 28575,
                                   41375, 63875 };

// A subframe's low bit rate extension, as read
typedef struct LbrBand {
    int level;                             // half steps of 45/64 dB
    bool silent, noise, mixed, negative;
    int power;                             // 0: square root, 1: as it is, 2: squared
    int src, tpos;                         // where it reads: the core, the noise
    int ratio;                             // mixed: the noise's level over the band's, half steps
} LbrBand;

typedef struct Vlc {
    int bits;
    int32_t *tab; // (index << 8) | length, or (subtable << 8) | 0x40 | its bits
} Vlc;

typedef struct Bits {
    const uint8_t *p;
    size_t bits, pos;
} Bits;

typedef struct Chan {
    int nsub, sub_len[MAX_SUB], cur, done; // this frame's subframes
    bool reuse;                            // scale factors sent earlier in the frame
    int sf[MAX_BANDS], sf_size, sf_step, max_sf;
    int saved[MAX_BANDS], saved_size;      // as sent, and the block size (index) they were sent for
    int quant;
    float *coef;                           // the current subframe's levels, then its scaled coefficients
    float *out;                            // 2 frames: this frame's output being built
    float *tail;                           // the last block's second half, unwindowed (frame-local at tail_pos)
    int tail_pos, tail_len;
    bool transmit;
} Chan;

typedef struct Group {
    int n, ch[MAX_CH];
    int kind;                              // 0 none, 1 pair, 2 matrix
    float m[MAX_CH * MAX_CH];
    bool band[MAX_BANDS];
} Group;

struct Lbr32;

struct WmaProDecoder {
    int rate, channels, bits, block_align;
    int frame_len, frame_bits, len_bits;   // L: the frame length field's width
    int nsizes, min_sub;
    bool max_len_bit;
    int sub_len_bits;
    bool drc;
    int lfe;                               // the LFE channel (the channel mask's bit 0x8), or -1
    int lfe_cut[MAX_SIZES];                // its bins kept, per block size
    int nbands[MAX_SIZES], band[MAX_SIZES][MAX_BANDS + 1];
    uint8_t sf_map[MAX_SIZES][MAX_SIZES][MAX_BANDS]; // new size, old size, band -> old band
    Vlc coef[2], sf, sfrl, vec4, vec2, vec1;
    const WmaProRl *coef_tab[2];
    Mdct mdct[MAX_SIZES];
    float *slope[MAX_SIZES];               // rising sine of each block size, n samples
    float *time;                           // a block's IMDCT, 2n
    Chan ch[MAX_CH];
    Group group[MAX_CH];
    int ngroups;
    // packets
    uint8_t *pkt;                          // the packet being read, padded
    size_t pkt_pos, pkt_prev;              // where in it; the bits that finish the frame begun before
    int pkt_state;                         // 0: done, 1: that frame to finish, 2: frames to read, 3: the last one
    uint8_t *frame;                        // the frame being put together
    size_t frame_have;                     // bits of it from the packet before
    bool have_partial;
    int last_seq;
    // output
    int64_t frames;                        // the next frame's index in the stream (its samples start at frames * F)
    int64_t ret_end;                       // where the samples returned last end, in the same count
    int emitted_from;                      // frame-local start of the next frame's output
    bool drop_next;                        // after a reset: the next frame's output has no overlap before it
    int skip_start;                        // samples still to skip
    bool at_start;                         // the next frame is the stream's first
    float pp_prev[MAX_CH * MAX_CH];        // the last frame's post-processing matrix
    bool pp_have;                          // and whether it had one
    // the low bit rate extension
    bool lbr;
    const int16_t *lbr_tops;               // where it ends in a frame-long block, by the 4-bit code sent
    int lbr_top;                           // that code's bin, or -1 before one was sent
    bool lbr_equal;                        // its bands are of equal width
    Vlc lbr_first, lbr_delta;
    LbrBand lbr_band[MAX_CH][LBR_MAX_BANDS];
    // 0x20c6: the 32 kHz scheme
    bool lbr32;
    struct Lbr32 *l32;
};

#ifdef WMAPRO_TEST
// Each subframe's channels: its levels as decoded, and its coefficients scaled (before the inverse MDCT).
void (*wmapro_test_levels)(int frame, int ch, int off, int n, const float *levels);
void (*wmapro_test_coefs)(int frame, int ch, int off, int n, const float *coefs);
#endif

// ---------------------------------------------------------------------------
// Low bit rate extension tables

// The extension's last bin in a frame-long block; a shorter block has that >> log2(frame / block).
static const int16_t lbr_tops_44100[16] = { 1236, 1288, 1340, 1393, 1445, 1497, 1550, 1602, 1655, 1707, 1759, 1812, 1864, 1917, 1969, 2021 };
static const int16_t lbr_tops_48000[16] = { 1221, 1274, 1328, 1381, 1434, 1488, 1541, 1594, 1648, 1701, 1754, 1808, 1861, 1914, 1968, 2021 };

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

static inline uint32_t get_long(Bits *b, int n) // n <= 32
{
    if (n <= 16)
        return get(b, n);
    uint32_t hi = get(b, n - 16); // first, in a statement of its own (C leaves an expression's order open)
    return hi << 16 | get(b, 16);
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

static bool vlc_rl(Vlc *v, const WmaProRl *t, int n)
{
    uint32_t c[300];
    uint8_t l[300];
    for (int i = 0; i < n; i++) {
        c[i] = t[i].code;
        l[i] = t[i].len;
    }
    return vlc_build(v, 10, n, c, l);
}

static bool vlc_val(Vlc *v, const WmaProVal *t, int n)
{
    uint32_t c[300];
    uint8_t l[300];
    for (int i = 0; i < n; i++) {
        c[i] = t[i].code;
        l[i] = t[i].len;
    }
    return vlc_build(v, 10, n, c, l);
}

// a large value: 8, 16, 24 or 31 bits after 0, 10, 110 or 111
static uint32_t large(Bits *b)
{
    int n = 8;
    if (get(b, 1)) {
        n += 8;
        if (get(b, 1)) {
            n += 8;
            if (get(b, 1))
                n += 7;
        }
    }
    return get_long(b, n);
}

// The codes and after them their escapes, which take 6 bits more
static bool lbr_vlc(Vlc *v, const WmaLbrCode *t, int n, int extra, const uint32_t *ecode, const uint8_t *elen)
{
    uint32_t c[256];
    uint8_t l[256];
    for (int i = 0; i < n; i++) {
        c[i] = t[i].code;
        l[i] = t[i].len;
    }
    for (int i = 0; i < extra; i++) {
        c[n + i] = ecode[i];
        l[n + i] = elen[i];
    }
    return vlc_build(v, 10, n + extra, c, l);
}

// A change of level
static bool lbr_change(Bits *b, const WmaProDecoder *d, int *out)
{
    int c = vlc_read(b, &d->lbr_delta), n = (int)RT_COUNTOF(wmalbr_delta);
    if (c < 0)
        return false;
    *out = c == n ? 107 + 2 * (int)get(b, 6) : c == n + 1 ? 2 * (int)get(b, 6) - 233 : wmalbr_delta[c].value;
    return true;
}

static int ilog2(unsigned v)
{
    int n = -1;
    while (v) {
        v >>= 1;
        n++;
    }
    return n;
}

// ---------------------------------------------------------------------------
// Frame structure

// Each channel's subframe lengths; false if the layout is damaged.
static bool tile(WmaProDecoder *d, Bits *b)
{
    int F = d->frame_len, C = d->channels, num[MAX_CH] = { 0 };
    for (int c = 0; c < C; c++)
        d->ch[c].nsub = 0;
    if (d->nsizes == 1) {
        for (int c = 0; c < C; c++) {
            d->ch[c].nsub = 1;
            d->ch[c].sub_len[0] = F;
        }
        return true;
    }
    bool fixed = get(b, 1);
    int minlen = 0, nfor = C;
    while (minlen < F) {
        bool contains[MAX_CH];
        for (int c = 0; c < C; c++)
            contains[c] = num[c] == minlen && (fixed || nfor == 1 || minlen == F - d->min_sub || get(b, 1));
        int n;
        if (minlen == F - d->min_sub) {
            n = d->min_sub;
        } else {
            int shift = d->max_len_bit ? (get(b, 1) ? 1 + (int)get(b, d->sub_len_bits - 1) : 0)
                                       : (int)get(b, d->sub_len_bits);
            if (shift >= d->nsizes)
                return false;
            n = F >> shift;
        }
        bool any = false;
        for (int c = 0; c < C; c++)
            if (contains[c]) {
                if (d->ch[c].nsub == MAX_SUB || num[c] + n > F)
                    return false;
                d->ch[c].sub_len[d->ch[c].nsub++] = n;
                num[c] += n;
                any = true;
            }
        if (!any || b->pos > b->bits)
            return false;
        minlen = F;
        for (int c = 0; c < C; c++)
            minlen = RT_MIN(minlen, num[c]);
        nfor = 0;
        for (int c = 0; c < C; c++)
            nfor += num[c] == minlen;
    }
    return true;
}

static void rotation(float *m, int n, const int *rot, const bool *sign)
{
    double M[MAX_CH][MAX_CH] = { { 0 } };
    for (int i = 0; i < n; i++)
        M[i][i] = sign[i] ? 1 : -1;
    int off = 0;
    for (int i = 1; i < n; i++) {
        for (int x = 0; x < i; x++) {
            double a = rot[off + x] * RT_PI / 64, s = rt_sin(a), c = rt_cos(a);
            for (int y = 0; y <= i; y++) {
                double v1 = M[x][y], v2 = M[i][y];
                M[x][y] = v1 * s - v2 * c;
                M[i][y] = v1 * c + v2 * s;
            }
        }
        off += i;
    }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) { // to 1/256, as Windows' matrices are
            double t = M[i][j] * 256 + 0.5;
            int k = (int)t;
            if (k > t)
                k--;
            m[i * n + j] = (float)k / 256;
        }
}

static bool transforms(WmaProDecoder *d, Bits *b, const int *idx, int nidx, int nb)
{
    d->ngroups = 0;
    if (d->channels == 1)
        return true;
    if (get(b, 1))
        return false; // reserved
    bool left[MAX_CH] = { false };
    int nleft = nidx;
    for (int i = 0; i < nidx; i++)
        left[idx[i]] = true;
    while (nleft) {
        Group *g = &d->group[d->ngroups++];
        g->n = 0;
        g->kind = 0;
        for (int i = 0; i < nidx; i++) {
            int c = idx[i];
            if (left[c] && (nleft <= 2 || get(b, 1)))
                g->ch[g->n++] = c;
        }
        if (!g->n)
            return false;
        for (int i = 0; i < g->n; i++)
            left[g->ch[i]] = false;
        nleft -= g->n;
        if (g->n == 2) {
            if (get(b, 1)) {
                if (get(b, 1))
                    return false;
            } else {
                float s = d->channels == 2 ? 1.0f : 181.0f / 256;
                g->kind = 1;
                g->m[0] = s, g->m[1] = -s, g->m[2] = s, g->m[3] = s;
            }
        } else if (g->n > 2 && get(b, 1)) {
            g->kind = 2;
            if (get(b, 1)) {
                int rot[MAX_CH * (MAX_CH - 1) / 2];
                bool sign[MAX_CH];
                for (int i = 0; i < g->n * (g->n - 1) / 2; i++)
                    rot[i] = (int)get(b, 6);
                for (int i = 0; i < g->n; i++)
                    sign[i] = get(b, 1);
                rotation(g->m, g->n, rot, sign);
            } else {
                static const int16_t *const tabs[9] = { NULL, NULL, NULL, wmapro_default3, wmapro_default4,
                                                       wmapro_default5, wmapro_default6, wmapro_default7,
                                                       wmapro_default8 };
                for (int i = 0; i < g->n * g->n; i++)
                    g->m[i] = tabs[g->n][i] / 256.0f;
            }
        }
        if (g->kind) {
            if (get(b, 1)) {
                for (int i = 0; i < nb; i++)
                    g->band[i] = true;
            } else {
                for (int i = 0; i < nb; i++)
                    g->band[i] = get(b, 1);
            }
        }
        if (b->pos > b->bits)
            return false;
    }
    return true;
}

static bool scale_factors(WmaProDecoder *d, Bits *b, Chan *ch, int k)
{
    int nb = d->nbands[k];
    if (ch->reuse) { // carried over, resampled to this size
        for (int i = 0; i < nb; i++)
            ch->sf[i] = ch->saved[d->sf_map[k][ch->saved_size][i]];
        ch->sf_size = k;
    }
    if (!ch->cur || get(b, 1)) {
        if (!ch->reuse) {
            ch->sf_step = (int)get(b, 2) + 1;
            int v = 45 / ch->sf_step;
            for (int i = 0; i < nb; i++) {
                int s = vlc_read(b, &d->sf);
                if (s < 0)
                    return false;
                v += wmapro_sf[s].value;
                ch->sf[i] = v;
            }
        } else {
            for (int i = 0; i < nb; i++) {
                int s = vlc_read(b, &d->sfrl);
                if (s < 0)
                    return false;
                const WmaProRl *w = &wmapro_sfrl[s];
                int skip, level;
                bool up;
                if (!w->level && w->run == 1) {
                    break;
                } else if (!w->level) { // escape: 8 bits of level, 5 of skip, a sign
                    uint32_t code = get(b, 14);
                    level = (int)(code >> 6);
                    skip = (int)((code & 63) >> 1);
                    up = code & 1;
                } else {
                    skip = w->run;
                    level = w->level;
                    up = get(b, 1);
                }
                i += skip;
                if (i >= nb)
                    return false;
                ch->sf[i] += up ? level : -level;
            }
        }
        for (int i = 0; i < nb; i++)
            ch->saved[i] = ch->sf[i];
        ch->saved_size = k;
        ch->sf_size = k;
        ch->reuse = true;
    }
    ch->max_sf = ch->sf[0];
    for (int i = 1; i < nb; i++)
        ch->max_sf = RT_MAX(ch->max_sf, ch->sf[i]);
    return b->pos <= b->bits;
}

static bool coefficients(WmaProDecoder *d, Bits *b, Chan *ch, int n, int nvec, bool counts)
{
    float *c = ch->coef;
    memset(c, 0, (size_t)n * sizeof(float));
    int table = (int)get(b, 1);
    const WmaProRl *rl = d->coef_tab[table];
    int cur = 0, zeros = 0;
    bool run_level = false;
    while ((counts || !run_level) && cur + 3 < nvec) {
        int v[4], s = vlc_read(b, &d->vec4);
        if (s < 0)
            return false;
        if (wmapro_vec4[s].value == 0xffff) {
            for (int i = 0; i < 4; i += 2) {
                int t = vlc_read(b, &d->vec2);
                if (t < 0)
                    return false;
                if (wmapro_vec2[t].value == 0xffff) {
                    for (int j = 0; j < 2; j++) {
                        int u = vlc_read(b, &d->vec1);
                        if (u < 0)
                            return false;
                        v[i + j] = wmapro_vec1[u].value == 0xffff ? 100 + (int)large(b) : wmapro_vec1[u].value;
                    }
                } else {
                    v[i] = wmapro_vec2[t].value >> 4;
                    v[i + 1] = wmapro_vec2[t].value & 15;
                }
            }
        } else {
            int p = wmapro_vec4[s].value;
            v[0] = p >> 12, v[1] = p >> 8 & 15, v[2] = p >> 4 & 15, v[3] = p & 15;
        }
        for (int i = 0; i < 4; i++) {
            if (v[i]) {
                c[cur] = get(b, 1) ? -(float)v[i] : (float)v[i];
                zeros = 0;
            } else if (++zeros > n >> 8) {
                run_level = true;
            }
            cur++;
        }
        if (b->pos > b->bits)
            return false;
    }
    int esc_bits = ilog2((unsigned)(n - 1)) + 1;
    for (int pos = cur; pos < n;) {
        int s = vlc_read(b, &d->coef[table]);
        if (s < 0)
            return false;
        const WmaProRl *w = &rl[s];
        float level;
        bool neg;
        if (w->level) {
            pos += w->run;
            level = w->level;
            neg = get(b, 1);
        } else if (w->run == 1) { // end of block
            break;
        } else { // escape
            level = (float)large(b);
            if (get(b, 1)) {
                if (get(b, 1)) {
                    if (get(b, 1))
                        return false;
                    pos += (int)get(b, esc_bits) + 4;
                } else {
                    pos += (int)get(b, 2) + 1;
                }
            }
            neg = get(b, 1);
        }
        if (pos >= n || b->pos > b->bits)
            return false;
        c[pos++] = neg ? -level : level;
    }
    return b->pos <= b->bits;
}

// The window between the channel's previous block (its tail) and this one,
// then this block's second half as the new tail.
static void overlap(WmaProDecoder *d, Chan *ch, int k, int start)
{
    int n = d->frame_len >> k, F2 = 2 * d->frame_len;
    const float *x = d->time;
    int P = start + n / 2, na = ch->tail_len, s = RT_MIN(n, na), ks = ilog2((unsigned)(d->frame_len / s));
    const float *w = d->slope[ks];
    float *o = ch->out;
    // the previous block alone up to the slope
    for (int t = P - na / 2; t < P - s / 2; t++)
        if (t >= 0 && t < F2)
            o[t] = ch->tail[t - ch->tail_pos];
    for (int i = 0; i < s; i++) { // the slope: the previous falling, this one rising
        int t = P - s / 2 + i;
        if (t >= 0 && t < F2)
            o[t] = ch->tail[t - ch->tail_pos] * w[s - 1 - i] + x[t - start] * w[i];
    }
    for (int t = P + s / 2; t < P + n / 2; t++) // this one alone after it
        o[t] = x[t - start];
    memcpy(ch->tail, x + n, (size_t)n * sizeof(float));
    ch->tail_pos = start + n;
    ch->tail_len = n;
}

// Bits a band's position in the core takes: enough for the range it reads from, 6 at most
static int lbr_src_bits(int range)
{
    int n = 0;
    while (n < 6 && (1 << n) < range)
        n++;
    return n;
}

// Reads a subframe's extended header, now the core's tops are known. False if it isn't what this understands.
static bool lbr_read(WmaProDecoder *d, Bits *b, int nidx, int k, const bool *active, const int *start, int *nbands, int (*edge)[LBR_MAX_BANDS + 1])
{
    int nactive = 0;
    for (int i = 0; i < nidx; i++)
        nactive += active[i];
    if (!nactive || get(b, 2) != 1)
        return false;
    if (get(b, 1)) {
        d->lbr_top = d->lbr_tops[get(b, 4)];
        if (get(b, 3) || (nactive > 1 && get(b, 1)))
            return false;
    }
    if (d->lbr_top < 0)
        return false;
    bool has_power[MAX_CH], has_mix[MAX_CH], has_sign[MAX_CH];
    for (int i = 0; i < nidx; i++)
        if (active[i]) {
            has_power[i] = get(b, 1);
            has_mix[i] = get(b, 1);
            has_sign[i] = get(b, 1);
        }
    if (get(b, 1))
        return false;
    if (get(b, 1)) { // with mixed bands around
        if (get(b, 5) != 0x10)
            return false;
    } else if (get(b, 2)) {
        return false;
    }
    if (!get(b, 1)) // no bands
        return false;
    int kind = (int)get(b, 2), bands;
    if (kind == 3)
        return false;
    if (kind == 1)
        d->lbr_equal = get(b, 1);
    bands = (int)get(b, d->lbr_equal && kind ? 6 : 5) + 1;
    if (kind && !get(b, 1))
        return false;
    if (bands > LBR_MAX_BANDS)
        return false;
    *nbands = bands;
    int units = 0, unit[LBR_MAX_BANDS];
    for (int i = 0; i < bands; i++) {
        unit[i] = d->lbr_equal ? 1 : i < 2 ? 1 : i < 4 ? 2 : i < 8 ? 4 : 8;
        units += unit[i];
    }
    int top = d->lbr_top >> k;
    // each channel's bands, from the top of its core; none wider than the noise can fill from any position
    for (int i = 0; i < nidx; i++) {
        int span = RT_MAX(top - start[i], 0), step = (int)((int64_t)span * 65536 / units), u = 0, at = 0;
        edge[i][0] = start[i];
        for (int j = 0; j < bands; j++) {
            u += unit[j];
            int to = j == bands - 1 ? span : (int)((int64_t)u * step >> 16);
            edge[i][j + 1] = edge[i][j] + RT_MIN(to - at, LBR_MAX_WIDTH);
            at = to;
        }
    }
    int window = -1, first = 0;
    bool seen = false;
    for (int i = 0; i < nidx; i++) {
        if (!active[i])
            continue;
        int level = 0;
        for (int j = 0; j < bands; j++) {
            LbrBand *e = &d->lbr_band[i][j];
            if (!seen) {
                seen = true;
                int c = vlc_read(b, &d->lbr_first);
                if (c < 0)
                    return false;
                first = c == (int)RT_COUNTOF(wmalbr_first) ? 30 + (int)get(b, 6) : wmalbr_first[c].value;
                level = first;
            } else {
                int change;
                if (!lbr_change(b, d, &change))
                    return false;
                level = (j ? level : first) + change;
            }
            if (b->pos > b->bits)
                return false;
            e->level = level;
            e->silent = level <= -140; // nothing more of the band
            if (e->silent)
                continue;
            e->noise = get(b, 1);
            e->mixed = has_mix[i] && !e->noise && get(b, 1);
            if (!e->noise && window < 0)
                window = (int)get(b, 2);
            e->power = 1;
            if (!e->mixed && has_power[i]) {
                if (get(b, 1))
                    e->power = get(b, 1) ? 2 : 1;
                else
                    e->power = 0;
            }
            e->negative = has_sign[i] && get(b, 1);
            int width = edge[i][j + 1] - edge[i][j], all = start[i] + 1 - width;
            int range = window <= 0 ? all : RT_MIN(window == 1 ? RT_MAX((all + 1) / 2, 64) : window == 2 ? 128 : 256, all);
            if (e->noise) {
                e->src = 0;
                e->tpos = 4 * (int)get(b, 6);
                continue;
            }
            int sb = range > 1 ? lbr_src_bits(range) : 0;
            int v = (int)get(b, sb);
            e->src = all - range + (range > 64 ? (int)(((int64_t)(2 * v + 1) * range + 64) >> 7) : RT_MIN(v, RT_MAX(range - 1, 0)));
            if (e->mixed) {
                e->tpos = 4 * (int)get(b, 6);
                if (!lbr_change(b, d, &e->ratio))
                    return false;
            }
        }
    }
    return b->pos <= b->bits;
}

// A level as a band's rms, before the block's scale: half steps of 45/64 dB, 140.5 of them above 1, up to a limit
static inline float lbr_level(int level, double norm)
{
    double dB = 0.703125 * RT_CLAMP(level + 140.5, 0.0, 234.0);
    return (float)(rt_exp2(dB * 0.16609640474436813) * norm);
}

// Fills the bins above the core of a channel of a subframe from the bands read
static void lbr_fill(float *coef, const LbrBand *band, int nbands, const int *edge, double norm)
{
    int noise_n = (int)RT_COUNTOF(wmalbr_noise);
    for (int j = 0; j < nbands; j++) {
        const LbrBand *e = &band[j];
        int a = edge[j], n = edge[j + 1] - a;
        if (n <= 0)
            continue;
        float L = lbr_level(e->level, norm), *x = coef + a;
        if (e->silent) {
            for (int i = 0; i < n; i++)
                x[i] = 0;
            continue;
        }
        double sum = 0;
        if (e->noise || !e->mixed) {
            const float *s = e->noise ? wmalbr_noise + RT_MIN(e->tpos, noise_n - 1) : coef + RT_CLAMP(e->src, 0, edge[0] - 1);
            int have = e->noise ? noise_n - e->tpos : edge[0] - e->src;
            have = RT_CLAMP(have, 0, n);
            for (int i = 0; i < have; i++) {
                float v = s[i], m = v < 0 ? -v : v;
                m = e->power == 0 ? (float)rt_sqrt(m) : e->power == 2 ? m * m : m;
                x[i] = v < 0 ? -m : m;
                sum += (double)x[i] * x[i];
            }
            for (int i = have; i < n; i++)
                x[i] = 0;
            float g = sum > 0 ? (float)(L / rt_sqrt(sum / n)) : 0;
            if (e->negative)
                g = -g;
            for (int i = 0; i < n; i++)
                x[i] *= g;
            continue;
        }
        // Both: the core's bins, and the noise where those are zero
        const float *s = coef + RT_CLAMP(e->src, 0, edge[0] - 1), *t = wmalbr_noise + RT_MIN(e->tpos, noise_n - 1);
        int have = RT_CLAMP(edge[0] - e->src, 0, n), tn = RT_CLAMP(noise_n - e->tpos, 0, n), zeros = 0;
        double es = 0, et = 0;
        for (int i = 0; i < n; i++) {
            float v = i < have ? s[i] : 0;
            if (v == 0) {
                float w = i < tn ? t[i] : 0;
                zeros++;
                et += (double)w * w;
            } else {
                es += (double)v * v;
            }
        }
        int nz = n - zeros;
        double r = rt_exp2(0.703125 * e->ratio * 0.16609640474436813);
        double al = nz && es > 0 ? (n - zeros * r) / nz * L / rt_sqrt(es / nz) : 0;
        double be = zeros && et > 0 ? r * L / rt_sqrt(et / zeros) : 0;
        if (e->negative)
            al = -al;
        for (int i = 0; i < n; i++) {
            float v = i < have ? s[i] : 0;
            x[i] = v != 0 ? (float)(al * v) : (float)(be * (i < tn ? t[i] : 0));
        }
    }
}

// ---------------------------------------------------------------------------
// 0x20c6: 32 kHz low bit rate. A mono core (the first channel of a mid/side pair), a high band filled from it, and
// stereo made from the mono in a 256-hop complex lapped transform.

#define L32_BANDS 20   // stereo bands
#define L32_HB 14      // high band bands at most
#define L32_N 256      // slot bins
#define L32_SQRT2 1.41421356237309505
#define L32_FIFO 8192  // samples of mono / stereo kept

static const int16_t l32_edges[L32_BANDS + 1] = { 0, 8, 16, 24, 32, 48, 64, 80, 96, 128, 160, 192, 224, 256, 288, 352,
                                                  448, 576, 736, 1120, 2048 };
// the high band layouts: bands by 5-bit code (0: not one worked out)
static const uint8_t l32_layout_bands[32] = { 0, 4, 0, 5, 0, 6, 0, 7, 0, 0, 8, 0, 0, 9, 0, 0,
                                              10, 0, 0, 11, 0, 0, 12, 0, 0, 13, 0, 0, 14, 0, 0, 0 };

typedef struct L32Rec {
    bool noise, mixed, negative;
    int power, pos, tpos, ratio;
} L32Rec;

typedef struct L32Hb {
    bool valid, off;     // a full set was read; its level says the band is off
    int n;               // bands
    int level[L32_HB];   // dB: band rms 10^((level - 278.515) / 20) over a frame-long block
    L32Rec rec[L32_HB];
} L32Hb;

typedef struct L32Prm {
    float r[L32_BANDS], rho[L32_BANDS], th[L32_BANDS]; // amplitude ratio, coherence, half phase
    bool none;                                         // no stereo set yet: the defaults, not a frame's values
} L32Prm;

// Envelope sets: the high band shaped block by block in the slot transform. Its blocks follow the core's subframes: a
// subframe of 256 or more is cut into blocks of 256, one of 128 is a block of its own; a block's window slopes over
// the smaller of it and its neighbour (as WMA Pro's). 6 bands from the first bin (128 at the start) to 31/32.
#define L32_EB 6
#define L32_ABS (-1)  // a partial block's band without a point
#define L32_EBLK 24   // blocks an envelope set shapes, at most

// A frame's high band, for the next frame's envelope set: not worked out, an envelope set alone, a full set (a whole
// frame's, or a split frame's that has a set of its first subframe too), a split frame's full set, a split frame's set
// of its first subframe (and no full set)
enum { L32_K_OTHER, L32_K_ENV, L32_K_FULL, L32_K_SPLITFULL, L32_K_FIRST };

typedef struct L32Env {
    int64_t frame;                 // the frame it came with
    int start;                     // the high band's first bin (of 256)
    int nblk;                      // the blocks it shapes:
    int64_t t[L32_EBLK];           // their first output sample
    int16_t n[L32_EBLK];           // their size
    float grid[L32_EBLK][L32_EB];  // level, 3 dB units
    int16_t off[L32_EBLK][L32_EB]; // a noise band's place in the table past 4 pos
    uint8_t noise[L32_EB], power[L32_EB], neg[L32_EB], pos[L32_EB];
    uint8_t nb;                    // its bands (6 but in field 5's sets)
    int8_t flag;                   // (field 5's flag; -1 otherwise)
} L32Env;

typedef struct L32Held { // a subframe held back until its frame's high band is known
    int n, k, off, nidx;
    bool any;
    int idx[MAX_CH], start[MAX_CH];
    bool active[MAX_CH];
} L32Held;

typedef struct Lbr32 {
    int lv[L32_BANDS], dc[L32_BANDS], ph[L32_BANDS]; // stereo values as last sent
    bool have_vals;
    bool frame_stereo;                               // this frame sent them
    L32Prm prm[4];                                   // by frame & 3
    int64_t prm_frame[4];
    L32Hb hb;                                        // the last full set: frames without one use it
    Vlc level, ratio;
    L32Env env[4];                                   // envelope sets, by frame & 3
    int kind_prev, kind_this;                        // the frame before's high band, this frame's (L32_K_)
    bool first_set;                                  // one of this frame's subframes before the last has a set of its own
    bool ext_seen;                                   // one of this frame's subframes so far had an extended header
    int field;                                       // the last stereo set's 6-bit field
    Vlc env_start, env_cell, env_part;
    int env_bin;                                     // the envelope sets' first bin (fields 2, 3 move it, for good)
    int env_nb;                                      // their bands (field 5 sets it, for good)
    int hdr_n, hdr_top;                              // the subframe whose header is being read: size, core top
    bool settings_only;                              // it held a key frame's settings and nothing more
    int64_t lay_frame[8];                            // the frames' subframes, by frame & 7
    uint8_t lay_cnt[8];
    int16_t lay_n[8][MAX_SUB];
    float *mono2;                                    // the mono with the envelopes' blocks (from mono_t0)
    int64_t blk_t;                                   // the next block the envelope pass goes through: its start,
    int blk_n, blk_prev;                             // its size, the one before's
    Mdct mdct128;                                    // 256 samples from 128 coefficients (the short blocks)
    L32Held held[MAX_SUB];                           // the frame's subframes so far, their coefficients in hold
    int nheld;
    float *hold;                                     // by channel, 2048 each, at the subframe's place
    bool f_have, f_env, f_form;                      // the frame's last header: a full set (f_hb), an envelope set
    L32Hb f_hb;                                      // (read; f_form: one is there, read or not)
    L32Hb sub_hb[MAX_SUB];                           // the frame's subframes' own sets (where sub_has)
    bool sub_has[MAX_SUB];
    int64_t cov_a[2][MAX_SUB + 1], cov_b[2][MAX_SUB + 1]; // output the frame-domain sets cover: this frame, the one before
    int ncov[2];
    // the slot transform
    Mdct mdct;                                       // 512 samples from 256 coefficients
    float win[2 * L32_N], scratch[2 * L32_N];
    uint8_t band[L32_N];
    uint8_t links[L32_N];                            // all-pass links: 3 below band 17, 2 in 17-18, 1 in 19 (negated)
    float qre[3][L32_N], qim[3][L32_N];              // each link's phase per bin
    // streams: mono in, stereo out, by output sample index (0 at the stream's first)
    float *mono, *acc[2];
    int64_t mono_t0, mono_end;                       // mono held from mono_t0 to mono_end
    int64_t acc_t0;                                  // stereo being summed from acc_t0 (L32_FIFO of it)
    int64_t out_t;                                   // the next stereo sample to give
    int64_t sb_t;                                    // the next block the stereo pass goes through: its start,
    int sb_n, sb_prev;                               // its size, the one before's
    int64_t sstep;                                   // the all-pass's steps (a block each)
    bool started;
    int64_t last_frame;                              // the last frame decoded
    float prev_re[2][L32_N], prev_im[2][L32_N];      // each channel's all-pass input one step back
    float st_re[2][3][3][L32_N], st_im[2][3][3][L32_N]; // its links' states, the last three steps
} Lbr32;

// Bits of the extended header: zeros past its end
static uint32_t xget(Bits *b, int n)
{
    if (b->pos + (size_t)n <= b->bits)
        return get(b, n);
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        v = v << 1 | (b->pos < b->bits ? (uint32_t)peek(b, 1) : 0);
        b->pos++;
    }
    return v;
}

static double l32_atan2(double y, double x)
{
    if (x > 0)
        return rt_atan(y / x);
    if (x < 0)
        return rt_atan(y / x) + (y >= 0 ? RT_PI : -RT_PI);
    return y > 0 ? RT_PI / 2 : y < 0 ? -RT_PI / 2 : 0;
}

static int l32_level_diff(Bits *b) // 2 dB steps across frequency or time
{
    if (!xget(b, 1))
        return 0;
    int k = 0, m;
    while (k < 7 && !xget(b, 1))
        k++;
    if (k < 7) {
        m = k + 1;
    } else {
        int j = 0;
        while (j < 5 && xget(b, 1))
            j++;
        m = j < 5 ? 8 + j : 13 + (int)xget(b, 6);
    }
    return xget(b, 1) ? m : -m;
}

// 2 dB steps: 1 for 0, else 0, k 1s and a 0 (k < 5) for k + 1, or 0, five 1s and then 1 for 6, 00 7, 0100 8, 011 9,
// 01010 10, 010110 11, 010111 and 5 bits v for 12 + v; a sign (1 up). (The codes past five 1s measured on hand-made
// key frames, 2026-11-12.)
static bool l32_level_abs(Bits *b, int *v)
{
    if (xget(b, 1)) {
        *v = 0;
        return true;
    }
    int k = 0;
    while (k < 5 && xget(b, 1))
        k++;
    int m = k + 1;
    if (k == 5)
        m = xget(b, 1) ? 6 : !xget(b, 1) ? 7 : xget(b, 1) ? 9 : !xget(b, 1) ? 8 : !xget(b, 1) ? 10 : !xget(b, 1) ? 11
                                                                                                : 12 + (int)xget(b, 5);
    *v = xget(b, 1) ? m : -m;
    return true;
}

// Decorrelation 0..10: a unary step from cur (no end mark at the largest possible), a sign where both ways are
// possible (1: down)
static bool l32_decor(Bits *b, int cur, int *v)
{
    int most = RT_MAX(cur, 10 - cur), m = 0;
    while (m < most && xget(b, 1))
        m++;
    int x = cur;
    if (m) {
        if (m <= cur && cur + m <= 10)
            x = xget(b, 1) ? cur - m : cur + m;
        else
            x = m > cur ? cur + m : cur - m;
    }
    if (x < 0 || x > 10)
        return false;
    *v = x;
    return true;
}

static int l32_phase(Bits *b) // 0, 100 +1, 1010 -1, 1011 +2, 1100 -2, 1101 +3, 1110 -3, 1111 4
{
    if (!xget(b, 1))
        return 0;
    if (!xget(b, 1))
        return !xget(b, 1) ? 1 : xget(b, 1) ? 2 : -1;
    if (!xget(b, 1))
        return xget(b, 1) ? 3 : -2;
    return xget(b, 1) ? 4 : -3;
}

static int l32_wrap8(int v)
{
    return ((v + 3) % 8 + 8) % 8 - 3;
}

// The stereo set after its marker: the 6-bit field (with the bits after the set, the frame's subframes of 128: 3 none,
// 2 two, 1 and a 1 four, 1 and a 0 six), the modes, 20 bands, 3 bits. Into lv/dc/ph (from prev for the
// time-differential modes). n128: the frame's subframes of 128 (field 1 and a 0 only with six or more).
static bool l32_stereo(Bits *b, Lbr32 *l, int *lv, int *dc, int *ph, int *tail, int n128)
{
    int field = (int)xget(b, 6);
    if (field < 1 || field > 3)
        return false;
    if (field == 1 && !xget(b, 1)) {
        if (n128 < 6)
            return false;
        field = 0;
    }
    l->field = field;
    int m1 = !xget(b, 1) ? 0 : !xget(b, 1) ? 1 : 2; // 0 time, 1 frequency, 2 absolute
    int m2 = (int)xget(b, 1);                        // 0 time, 1 frequency
    int m3 = !xget(b, 1) ? 0 : !xget(b, 1) ? 1 : 2;
    if (!l->have_vals && (!m1 || !m2 || !m3))
        return false;
    for (int j = 0; j < L32_BANDS; j++) {
        if (m1 == 2) {
            if (!l32_level_abs(b, &lv[j]))
                return false;
        } else {
            lv[j] = (m1 ? (j ? lv[j - 1] : 0) : l->lv[j]) + l32_level_diff(b);
        }
        if (!l32_decor(b, m2 ? (j ? dc[j - 1] : 0) : l->dc[j], &dc[j]))
            return false;
        if (dc[j] == 10) { // no coherence: no phase, and it counts as 0
            ph[j] = 0;
            continue;
        }
        int p = l32_phase(b);
        ph[j] = m3 == 2 ? p : l32_wrap8((m3 ? (j ? ph[j - 1] : 0) : l->ph[j]) + p);
        if (b->pos > b->bits + 64)
            return false;
    }
    *tail = (int)xget(b, 3);
    return b->pos <= b->bits;
}

// A full high band set: 10-bit header (1, 0, may mix, power codes, sign bits, layout), level, changes, records. A
// split frame's first subframe carries one without the 1, 0 (body): its own set for that subframe.
#ifdef L32_PROBE
__declspec(dllexport) int wmapro_l32_probe_edgeq; // (1: the full set's edges exact, as before 2026-11-13)
__declspec(dllexport) int wmapro_l32_probe_hbold; // (1: its positions in 6 bits and by the rule at any range, as before;
                                                  // 2, 3: one of the two; 4: a 128's range in its own bins)
#endif
// A full set's band edges in a block of n with the core to top: a step per unit in 16-bit fixed point, truncated,
// the last band to 31/32 (an edge whose share of the span is whole falls a bin short when the step isn't: Windows;
// any 11 bits or more give the same; music 2026-11-13, 9-band sets' fifth band a bin off). False: no high band.
static bool l32_hb_edges(int n, int top, int nb, int *edge)
{
    int hbtop = n - n / 32, total = 0, cum = 0;
    if (top <= 0 || top >= hbtop || nb < 1 || nb > L32_HB)
        return false;
    for (int j = 0; j < nb; j++)
        total += j < 2 ? 1 : j < 4 ? 2 : j < 8 ? 4 : 8;
    int64_t step = ((int64_t)(hbtop - top) << 16) / total;
    edge[0] = top;
    for (int j = 0; j < nb; j++) {
        cum += j < 2 ? 1 : j < 4 ? 2 : j < 8 ? 4 : 8;
        edge[j + 1] = j == nb - 1 ? hbtop : top + (int)((cum * step) >> 16);
#ifdef L32_PROBE
        if (wmapro_l32_probe_edgeq)
            edge[j + 1] = top + (int)((int64_t)cum * (hbtop - top) / total);
#endif
    }
    return true;
}

// A full set's copy positions: in the bins of the block (a 256's for a 128, halved after), the range from bin 0 to the
// core's top less the band's width, + 1; over a range above 64 by the rule ((2 pos + 1) range + 64) >> 7, else the bin
// itself (at most range - 1), read in just enough bits for the range in the subframe the set is read in (as 44.1/48
// kHz's; music 2026-11-13: wide top bands of 1024 subframes, ranges of 53-62; a 128's by the rule, its range in a
// 256's bins above 64). The range of band j of nb in a block of n with the core to top, *m its scale.
static int l32_hb_range(int n, int top, int nb, int j, int *m)
{
    int e[L32_HB + 1];
    *m = n < 256 ? 256 / n : 1;
    if (!l32_hb_edges(n * *m, top * *m, nb, e))
        return 64;
#ifdef L32_PROBE
    if (wmapro_l32_probe_hbold == 4) // (trying: a 128's own bins)
        return *m = 1, l32_hb_edges(n, top, nb, e) ? top + 1 - (e[j + 1] - e[j]) : 64;
#endif
    return top * *m + 1 - (e[j + 1] - e[j]);
}

static int l32_hb_src(int pos, int range)
{
#ifdef L32_PROBE
    if (wmapro_l32_probe_hbold == 1 || wmapro_l32_probe_hbold == 2)
        return range > 0 ? (int)(((int64_t)(2 * pos + 1) * range + 64) >> 7) : 0;
#endif
    return range > 64 ? (int)(((int64_t)(2 * pos + 1) * range + 64) >> 7) : RT_MIN(pos, RT_MAX(range - 1, 0));
}

static bool l32_hb(Bits *b, const Lbr32 *l, L32Hb *h, bool body)
{
    int head = body ? 0x200 | (int)xget(b, 8) : (int)xget(b, 10);
    if ((head >> 8) != 2)
        return false;
    bool mix = head >> 7 & 1, pw = head >> 6 & 1, sg = head >> 5 & 1;
    int n = l32_layout_bands[head & 31];
    if (!n)
        return false;
    h->n = n;
    h->level[0] = (int)xget(b, 8);
    h->off = h->level[0] <= 128; // the band off: nothing more
    h->valid = true;
    if (h->off)
        return true;
    int nl = (int)RT_COUNTOF(wmalbr32_level);
    for (int j = 1; j < n; j++) {
        int c = vlc_read(b, &l->level);
        if (c < 0)
            return false;
        int ch;
        if (c == nl) { // 5-bit parts while a part is 31, then a sign
            int m = 0, s5;
            do {
                s5 = (int)xget(b, 5);
                m += s5;
            } while (s5 == 31 && b->pos <= b->bits && m < 1024);
            ch = xget(b, 1) ? -(33 + m) : 65 + m;
        } else {
            ch = wmalbr32_level[c].value;
        }
        h->level[j] = RT_CLAMP(h->level[j - 1] + ch, -1024, 1024);
    }
    for (int j = 0; j < n; j++) {
        L32Rec *r = &h->rec[j];
        r->noise = xget(b, 1);
        r->mixed = mix && !r->noise && xget(b, 1);
        r->power = 1;
        if (pw && !r->mixed)
            r->power = !xget(b, 1) ? 0 : xget(b, 1) ? 2 : 1;
        r->negative = sg && xget(b, 1);
        // (a copy's position in just enough bits for its range in the subframe the set is read in)
        int m, range = l->hdr_top > 0 ? l32_hb_range(l->hdr_n, l->hdr_top, n, j, &m) : 64;
#ifdef L32_PROBE
        if (wmapro_l32_probe_hbold == 1 || wmapro_l32_probe_hbold == 3) // (2: bits as now, the old rule; 3: the reverse)
            range = 64;
#endif
        r->pos = (int)xget(b, r->noise ? 6 : range > 1 ? lbr_src_bits(range) : 0);
        r->tpos = 4 * r->pos;
        r->ratio = 0;
        if (r->mixed) {
            r->tpos = 4 * (int)xget(b, 6);
            int c = vlc_read(b, &l->ratio);
            if (c < 0)
                return false;
            r->ratio = wmalbr32_ratio[c].value;
        }
    }
    return b->pos <= b->bits;
}

// ---------------------------------------------------------------------------
// 0x20c6 envelope sets (measured on Windows' decoder by bit flips and hand-made streams; the scratchpad notes of
// 2026-11-11). After the full set (or a 0 when there is none; in a split frame whose stereo field is 1 or 2, one bit
// before) a 4-bit field: 1, 2 or 3 an envelope set (2 and 3 with 3 bits moving the high band's first bin, from 128 at
// a key frame, for this and later sets: 1 +, 3 -, 5 +2x, 7 -2x of 2 (field 2) or 8 (field 3)), then the level X (5
// bits, 31 and 3 more), a code for each block after the first (0 every band has a point, 11 some, 10 and a level: a
// segment of its own starts there), the start values (5 a segment, bands 1-5 over the one below), the full blocks'
// cells (one run over them, block by block), the partial blocks' points (one run over them), the signs, a 0 and per
// band a record. The blocks a set shapes: those whose centres fall in its frame's local -128 (slot -1's centre) to
// 1920 (slot 7's) and that no frame-domain set of the frame or the frame before covers (a whole frame's full set its
// block, a split frame's its last subframe, a subframe's own set that subframe; the last full set that frames with
// neither set nor envelope keep covers nothing). (When that doesn't read to the header's end: the reading, among some,
// that does.) Fields 8-15 give the blocks themselves (l32_ext).

typedef struct L32Over { // a region's last code running past the region's end
    bool on, part, open; // open: a run without a last value (its values beyond all ones)
    int ov, S, last;     // values beyond: ov + 1 (ones or bands without a point, then the last value), S their bits
} L32Over;

// Start values and cells: runs of ones then a last value, n of them into v. esc: the code that escapes (the start
// values': then the run past the table's longest for the last value, in 4-bit parts summed while a part is 15, and u
// in 3-bit parts summed while a part is 7; the last value 0 if u is 0, else u + 1). A code with no last value (the
// cells' 16 ones): the run goes on in the next code.
static bool l32_runs(Bits *b, const Vlc *vlc, const WmaLbrRun *t, int esc, int n, int *v, L32Over *o)
{
    static const uint8_t base[11] = { 13, 0, 10, 8, 7, 5, 4, 4, 4, 4, 3 };
    o->on = o->open = false;
    for (int m = 0; m < n;) {
        int c = vlc_read(b, vlc);
        if (c < 0)
            return false;
        int run, last;
        if (c == esc) {
            int x = 0, u = 0, p;
            do {
                p = (int)xget(b, 4);
                x += p;
            } while (p == 15 && x < 1024);
            do {
                p = (int)xget(b, 3);
                u += p;
            } while (p == 7 && u < 1024);
            last = u ? u + 1 : 0;
            run = (last <= 10 ? base[last] : 0) + x;
        } else {
            run = t[c].run, last = t[c].last;
        }
        int room = n - m;
        bool open = c != esc && last == WMALBR32_RUN_ON;
        if (run < room || (open && run == room)) {
            for (int i = 0; i < run; i++)
                v[m++] = 1;
            if (!open)
                v[m++] = last;
            continue;
        }
        for (int i = 0; i < room; i++)
            v[m++] = 1;
        o->on = true, o->part = false, o->open = open, o->S = 0;
        o->ov = run - room - open, o->last = open ? 1 : last;
    }
    return true;
}

// The partial blocks' points over n bands: runs of bands without one, then the point's size. 24 without is coded as
// 23 and a band marked absent, then the point.
static bool l32_points(Bits *b, const Vlc *vlc, int n, int *pt, L32Over *o)
{
    const WmaLbrRun *t = wmalbr32_env_partial;
    o->on = o->open = false;
    for (int q = 0; q < n; q++)
        pt[q] = L32_ABS;
    for (int pos = 0; pos < n;) {
        int c = vlc_read(b, vlc);
        if (c < 0)
            return false;
        int run[2] = { t[c].run, 0 }, val[2] = { t[c].last, 0 }, k = 1;
        if (run[0] == 24)
            run[0] = 23, val[0] = L32_ABS, val[1] = t[c].last, k = 2;
        for (int i = 0; i < k && pos < n; i++) {
            pos += run[i];
            if (pos >= n) {
                o->on = true, o->part = true, o->ov = pos - n, o->last = val[i];
                o->S = val[i] == L32_ABS ? 0 : val[i];
                return true;
            }
            if (val[i] != L32_ABS)
                pt[pos] = val[i];
            pos++;
        }
    }
    return true;
}

// The signs of the nv nonzero values. A region whose last code ran past its end gives the first signs (its values
// beyond, as bits: the ones', then the last value's low bit; a partial region's last value's bits), one region after
// another, and shortens the rest: bits up to nv + (last values not 0; a run without one: none) - (1 if the partial
// points' region ran over); signs from there on are +.
static void l32_signs(Bits *b, int nv, const L32Over *o, int no, bool *neg)
{
    bool pre[512];
    int np = 0, end = nv;
    for (int r = 0; r < no; r++) {
        if (!o[r].on)
            continue;
        for (int k = 0; k <= o[r].ov && np < (int)RT_COUNTOF(pre); k++)
            pre[np++] = o[r].part ? (o[r].S >> (o[r].ov - k)) & 1 : k < o[r].ov || (o[r].last & 1);
        end += o[r].last != 0 && !o[r].open;
        end -= o[r].part;
    }
    for (int k = 0; k < nv; k++)
        neg[k] = k < np && pre[k];
    for (int k = np; k < end; k++) {
        bool v = xget(b, 1);
        if (k < nv)
            neg[k] = v;
    }
}

static int64_t l32_fdiv(int64_t a, int64_t b) // floor
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// Frame f's subframes as blocks of the slot grid (first output samples, sizes), from 2048 (f - 1) + 1024; a frame not
// seen: blocks of 256
static int l32_frame_blocks(const Lbr32 *l, int64_t f, int64_t *t, int16_t *n, int cap)
{
    int64_t p = 2048 * (f - 1) + 1024;
    int k = 0, slot = (int)(f & 7);
    bool seen = l->lay_frame[slot] == f;
    int cnt = seen ? l->lay_cnt[slot] : 1;
    for (int i = 0; i < cnt; i++) {
        int z = seen ? l->lay_n[slot][i] : 2048, m = RT_MIN(z, 256);
        for (int j = 0; j < z / m && k < cap; j++)
            t[k] = p + (int64_t)j * m, n[k++] = (int16_t)m;
        p += z;
    }
    return k;
}

// The points of frame f's envelope set: its blocks with centres in local [lo, hi), but for those in [0, 1024) when
// skip, or those whose centres the frame's or the frame before's frame-domain sets cover when skip is 2; and of those
// only the ones whose bit is set in sel (by their order from the first). Their first samples, sizes and starts (local:
// the levels' times).
#ifdef L32_PROBE
__declspec(dllexport) int wmapro_l32_probe_envidx;
#endif
static int l32_env_points(const Lbr32 *l, int64_t f, int lo, int hi, int skip, uint32_t sel, int64_t *t, int16_t *n,
                          float *tc)
{
    int64_t bt[48];
    int16_t bn[48];
    int nb = l32_frame_blocks(l, f - 1, bt, bn, 24);
    nb += l32_frame_blocks(l, f, bt + nb, bn + nb, 24);
    int np = 0, idx = 0;
    int64_t base = 2048 * (f - 1);
    for (int i = 0; i < nb && np < L32_EBLK + 1; i++) {
        int64_t c2 = 2 * (bt[i] - base) + bn[i]; // twice the centre
        bool cov = skip == 1 && c2 >= 0 && c2 < 2048;
        for (int k = 0; skip == 2 && k < 2; k++)
            for (int j = 0; j < l->ncov[k]; j++)
                cov |= 2 * bt[i] + bn[i] >= 2 * l->cov_a[k][j] && 2 * bt[i] + bn[i] < 2 * l->cov_b[k][j];
        if (c2 >= 2 * lo && c2 < 2 * hi && !cov && (idx >= 32 || (sel >> idx & 1))) {
            // (levels between points go by the blocks' places in the grid, counted, not by time: music 2026-11-13,
            // a 256 after two 128s halfway between its neighbours' points)
            t[np] = bt[i], n[np] = bn[i], tc[np] = (float)i;
#ifdef L32_PROBE
            if (wmapro_l32_probe_envidx == -1) // (as before: by the blocks' starts)
                tc[np] = (float)(bt[i] - base);
#endif
            np++;
        }
        idx += c2 >= 2 * lo && c2 < 2 * hi;
    }
    return np;
}

// An envelope set from its level X on (after the field and the shift bits), over np points at local times tc (the
// first nv of them a start of no block of its own). Levels: band j of a segment starts at its X + d1 + .. + dj; each
// point is the one before plus its delta, across segments; straight lines (in time) between a band's points, held
// after the last (times: the blocks' starts). e gets the levels and records of the points from nv on.
#ifdef L32_PROBE
__declspec(dllexport) int wmapro_l32_probe_inplace, wmapro_l32_probe_posold, wmapro_l32_probe_noclamp;
#endif
// An envelope band's copy positions: in the bins of the set's first block (a 128's or a 256's, sh 1 or 0), the range
// from the bin 0 to the first bin less the band's width, + 1 (as the full set's and 44.1/48 kHz's); positions over
// a range above 64 by the rule ((2 pos + 1) range + 63) >> 7, else the bin itself, read in just enough bits for the
// range (music 2026-11-13: sets starting with a 128 at first bins of 94-100, their top two bands' 27 in 5 bits)
static int l32_env_range(int start, int sh, int nb, int j)
{
    static const uint8_t cum[7] = { 0, 1, 2, 4, 6, 10, 14 };
    int s = start >> sh, span = (248 >> sh) - s, cn = nb < L32_EB ? cum[nb] : 14;
    return s + 1 - (cum[j + 1] * span / cn - cum[j] * span / cn);
}

static int l32_env_q(int pos, int range)
{
    if (range > 64)
        return ((2 * pos + 1) * range + 63) >> 7; // (halves down)
#ifdef L32_PROBE
    if (wmapro_l32_probe_noclamp)
        return pos;
#endif
    return RT_MIN(pos, RT_MAX(range - 1, 0));
}

static bool l32_env_parse(Bits *b, const Lbr32 *l, int np, const float *tc, int nv, L32Env *e, int nb, int start,
                          int n0)
{
    int ncode = np - 1, nseg = 1, nfull = 0, npart = 0, segb[L32_EBLK + 1], segx[L32_EBLK + 1];
    uint8_t code[L32_EBLK + 1];
    int X = (int)xget(b, 5);
    if (X == 31)
        X += (int)xget(b, 3);
    segb[0] = 0, segx[0] = X;
    for (int i = 0; i < ncode; i++) {
        if (!xget(b, 1)) {
            code[i] = 0, nfull++;
        } else if (xget(b, 1)) {
            code[i] = 1, npart++;
        } else {
            int x = (int)xget(b, 5);
            if (x == 31)
                x += (int)xget(b, 3);
            code[i] = 2, segb[nseg] = i + 1, segx[nseg++] = x;
        }
    }
    int d[5 * (L32_EBLK + 1)], cell[6 * L32_EBLK], pt[6 * L32_EBLK];
    L32Over o[3];
    // (values band-major per block: nb - 1 start deltas per segment, nb cells per full block, nb points per partial one;
    // read into the 6-band layout with the bands past nb empty)
    int dn[5 * (L32_EBLK + 1)], celln[6 * L32_EBLK], ptn[6 * L32_EBLK];
    if (!l32_runs(b, &l->env_start, wmalbr32_env_start, (int)RT_COUNTOF(wmalbr32_env_start), (nb - 1) * nseg, dn, &o[0]) ||
        !l32_runs(b, &l->env_cell, wmalbr32_env_cell, -1, nb * nfull, celln, &o[1]) ||
        !l32_points(b, &l->env_part, nb * npart, ptn, &o[2]))
        return false;
    for (int sg = 0; sg < nseg; sg++)
        for (int j = 0; j < 5; j++)
            d[5 * sg + j] = j < nb - 1 ? dn[(nb - 1) * sg + j] : 0;
    for (int k = 0; k < nfull; k++)
        for (int j = 0; j < 6; j++)
            cell[6 * k + j] = j < nb ? celln[nb * k + j] : 0;
    for (int q = 0; q < npart; q++)
        for (int j = 0; j < 6; j++)
            pt[6 * q + j] = j < nb ? ptn[nb * q + j] : L32_ABS;
    bool has[6 * L32_EBLK];
    for (int q = 0; q < 6 * npart; q++)
        has[q] = pt[q] != L32_ABS;
    int *val[17 * L32_EBLK + 8], nval = 0;
    for (int sg = 0; sg < nseg; sg++)
        for (int j = 0; j < nb - 1; j++)
            if (d[5 * sg + j])
                val[nval++] = &d[5 * sg + j];
    for (int k = 0; k < nfull; k++)
        for (int j = 0; j < nb; j++)
            if (cell[6 * k + j])
                val[nval++] = &cell[6 * k + j];
    for (int q = 0; q < npart; q++)
        for (int j = 0; j < nb; j++)
            if (has[6 * q + j] && pt[6 * q + j])
                val[nval++] = &pt[6 * q + j];
    bool neg[17 * L32_EBLK + 8];
    l32_signs(b, nval, o, 3, neg);
    for (int k = 0; k < nval; k++)
        if (neg[k])
            *val[k] = -*val[k];
    if (xget(b, 1)) // a second set of records (for one block): not worked out
        return false;
    for (int j = 0; j < L32_EB; j++) {
        e->noise[j] = 0, e->power[j] = 1, e->neg[j] = 0, e->pos[j] = 0;
        if (j >= nb)
            continue;
        e->noise[j] = (uint8_t)xget(b, 1);
        if (!e->noise[j])
            e->power[j] = !xget(b, 1) ? 0 : xget(b, 1) ? 2 : 1;
        e->neg[j] = (uint8_t)xget(b, 1);
        int range = l32_env_range(start, n0 != L32_N, nb, j);
#ifdef L32_PROBE
        if (wmapro_l32_probe_posold)
            range = 64;
#endif
        e->pos[j] = (uint8_t)xget(b, e->noise[j] ? 6 : range > 1 ? lbr_src_bits(range) : 0);
    }
    if (b->pos > b->bits)
        return false;
    e->nb = (uint8_t)nb;
    for (int j = 0; j < L32_EB; j++) {
        float pl[L32_EBLK + 1], pm[L32_EBLK + 1];
        int nn = 0;
        for (int sg = 0, kf = 0, kp = 0; sg < nseg; sg++) {
            float cur = (float)segx[sg];
            for (int i = 0; i < j; i++)
                cur += (float)d[5 * sg + i];
            pm[nn] = tc[segb[sg]], pl[nn++] = cur;
            int end = sg + 1 < nseg ? segb[sg + 1] : np;
            for (int bi = segb[sg] + 1; bi < end; bi++) {
                if (!code[bi - 1]) {
                    cur += (float)cell[6 * kf++ + j];
                    pm[nn] = tc[bi], pl[nn++] = cur;
                } else {
                    if (has[6 * kp + j]) {
                        cur += (float)pt[6 * kp + j];
                        pm[nn] = tc[bi], pl[nn++] = cur;
                    }
                    kp++;
                }
            }
        }
        for (int bi = nv; bi < np; bi++) {
            float tt = tc[bi], g;
            int a = 0;
            while (a + 1 < nn && pm[a + 1] <= tt)
                a++;
            g = pl[a];
            if (pm[a] != tt && a + 1 < nn && pm[a + 1] > pm[a])
                g = pl[a] + (pl[a + 1] - pl[a]) * (tt - pm[a]) / (pm[a + 1] - pm[a]);
            e->grid[bi - nv][j] = g;
        }
    }
    return true;
}

// A block an envelope set shapes (its k-th, size N): each band's bins replaced by the core copied from below (by its
// position, through its power) or the noise (from 4 pos, on by the band's widths in the blocks before), at the band's
// level: rms 10^(3 level / 20) / 32768 in the transform's scale, negated by the sign bit. A block of 128 has the
// bands at half the bins (the first at half the first bin, to 124) and copies from half the position of 256's; a
// set whose first block is a 128 copies from pos itself (in 128's bins; 2 pos in 256's).
#ifdef L32_PROBE
__declspec(dllexport) extern int wmapro_l32_probe_f5lay;
__declspec(dllexport) int wmapro_l32_probe_f5cum[7][7]; // (for nb bands: edges in units, [nb][nb] the total)
#endif
#ifdef L32_PROBE
__declspec(dllexport) int *wmapro_l32_probe_vbuf, wmapro_l32_probe_vn, wmapro_l32_probe_vcap; // (envelope fills: 6 + 6 x 10)

#endif
static void l32_env_fill(float *xc, int N, const L32Env *e, int k)
{
#ifdef L32_PROBE
    int *pv = wmapro_l32_probe_vbuf && wmapro_l32_probe_vn < wmapro_l32_probe_vcap ? wmapro_l32_probe_vbuf + 66 * wmapro_l32_probe_vn++ : 0;
    if (pv) {
        for (int i = 0; i < 66; i++)
            pv[i] = -9999;
        pv[0] = (int)e->frame, pv[1] = k, pv[2] = N, pv[3] = e->start, pv[4] = e->nb, pv[5] = (int)e->t[k];
    }
#endif
    static const uint8_t cum[7] = { 0, 1, 2, 4, 6, 10, 14 };
    float src[L32_N], x[128];
    memcpy(src, xc, (size_t)N * sizeof(float));
    int sh = N == L32_N ? 0 : 1, start = e->start, s2 = start >> sh, span2 = (248 >> sh) - s2;
    // (fewer bands, field 5's: the first nb of the units spread over the whole span)
    int nn = (int)RT_COUNTOF(wmalbr_noise), nb = e->nb ? e->nb : L32_EB, cn = cum[nb];
    const uint8_t *cu = cum;
#ifdef L32_PROBE
    static uint8_t cx[7];
    if (nb < L32_EB && wmapro_l32_probe_f5lay == 9) // (trying: the six bands' edges, those past nb empty)
        cn = 14;
    if (nb < L32_EB && wmapro_l32_probe_f5cum[nb][nb]) { // (trying: other unit patterns, its own edges)
        for (int i = 0; i <= nb; i++)
            cx[i] = (uint8_t)wmapro_l32_probe_f5cum[nb][i];
        for (int i = nb + 1; i < 7; i++)
            cx[i] = cx[nb];
        cu = cx, cn = cx[nb];
    }
#endif
    int skip = 0;
#ifdef L32_PROBE
    if (nb < L32_EB && wmapro_l32_probe_f5lay == 2) // (trying: the set's bands the top nb of the six)
        skip = L32_EB - nb, cn = 14;
#endif
    for (int jj = 0; jj < L32_EB; jj++) {
        int j = jj - skip; // the set's band in layout band jj
        int a = s2 + cu[jj] * span2 / cn, z = s2 + cu[jj + 1] * span2 / cn, w = z - a;
#ifdef L32_PROBE
        int span = 248 - start, w256 = cu[jj + 1] * span / cn - cu[jj] * span / cn, qdbg = -1;
#endif
        if (j < 0 || j >= nb) { // (a band the set doesn't have: nothing)
            for (int i = a; i < z && i < N; i++)
                xc[i] = 0;
            continue;
        }
        if (w <= 0 || w > 128)
            continue;
        if (e->noise[j]) {
            int o = 4 * e->pos[j] + e->off[k][j];
            for (int i = 0; i < w; i++)
                x[i] = o + i < nn ? wmalbr_noise[o + i] : 0;
        } else { // (a set whose first block is a 128: pos in a 128's bins, twice that in a 256's)
            // (the position in the bins of the set's first block, l32_env_range; doubled in a 256, halved down in a 128)
            int sh0 = e->n[0] != L32_N, q = l32_env_q(e->pos[j], l32_env_range(start, sh0, nb, j));
            q = sh0 == sh ? q : sh0 ? q << 1 : q >> 1;
#ifdef L32_PROBE
            if (wmapro_l32_probe_posold) // (as before 2026-11-13: the range at least 64, a 128 first block's pos itself)
                q = e->n[0] != L32_N ? e->pos[j] << (1 - sh) : (((2 * e->pos[j] + 1) * RT_MAX(start + 1 - w256, 64) + 63) >> 7) >> sh;
            qdbg = q;
#endif
            for (int i = 0; i < w; i++) {
                int ii = i;
                float v = q + ii >= 0 && q + ii < N ? src[q + ii] : 0, m = v < 0 ? -v : v;
#ifdef L32_PROBE
                if (wmapro_l32_probe_inplace == 1) // (trying: the copy from the bins as filled so far)
                    v = q + ii >= 0 && q + ii < N ? xc[q + ii] : 0, m = v < 0 ? -v : v;
                if (wmapro_l32_probe_inplace == 2) // (trying: nothing from the bins at the first bin and above)
                    v = q + ii >= 0 && q + ii < s2 ? src[q + ii] : 0, m = v < 0 ? -v : v;
#endif
                m = e->power[j] == 0 ? (float)rt_sqrt(m) : e->power[j] == 2 ? m * m : m;
                x[i] = v < 0 ? -m : m;
            }
        }
        double sum = 0;
        for (int i = 0; i < w; i++)
            sum += (double)x[i] * x[i];
#ifdef L32_PROBE
        if (pv) {
            int *q = pv + 6 + 10 * j;
            q[0] = a, q[1] = w, q[2] = e->noise[j], q[3] = e->pos[j], q[4] = e->noise[j] ? 4 * e->pos[j] + e->off[k][j] : qdbg;
            q[5] = e->power[j], q[6] = e->neg[j], q[7] = (int)(e->grid[k][j] * 100), q[8] = w256, q[9] = e->off[k][j];
        }
#endif
        double g = sum > 0 ? rt_exp2(3 * e->grid[k][j] / 20 * 3.321928094887362) / 32768 / rt_sqrt(sum / w) : 0;
        if (e->neg[j])
            g = -g;
        for (int i = 0; i < w; i++)
            xc[a + i] = (float)(g * x[i]);
    }
    for (int i = 248 >> sh; i < N; i++) // nothing above the high band
        xc[i] = 0;
}

// Whether what's left of b is zeros
static bool l32_rest_zero(Bits t)
{
    while (t.pos < t.bits)
        if (xget(&t, 1))
            return false;
    return true;
}

// A subframe's extended header. The frame's first carries a settings flag (key frames: a settings block, 87 bits and
// up); every one a stereo flag (then the stereo set); the last, or the only one, the high band: a full set if it starts
// with 1 (else a 0), then the 4-bit envelope field (0: none; 1-3 an envelope set, read where the frame before says
// which slots it shapes; others not worked out: their frames keep the last full set).
// What frame f's frame-domain sets cover (output samples): its subframes with sets of their own, and its full set's
// (a whole frame's block, or a split frame's last subframe, at off, n; full) -> cov[0]
static void l32_cover(Lbr32 *l, int64_t f, bool full, int off, int n)
{
    int64_t base = 2048 * (f - 1) + 1024;
    int m = 0;
    for (int s = 0; s < l->nheld && m < MAX_SUB; s++)
        if (l->sub_has[s])
            l->cov_a[0][m] = base + l->held[s].off, l->cov_b[0][m++] = base + l->held[s].off + l->held[s].n;
    if (full)
        l->cov_a[0][m] = base + off, l->cov_b[0][m++] = base + off + n;
    l->ncov[0] = m;
}

// A key frame's settings block (from bit at): from its bit 75 the envelope sets' first bin, 128 + 2 v: 10 and then 10
// for v 0, 00 -8, 01 and 2 bits -6 -4 -2 (11: and 2 bits more, -7 -5 -3 -1), 11 and 2 bits 2 4 6 (11: and 2 bits
// more, 1 3 5 7); 01 and then 10 -10, 01 -12, 1110 -11 (the rest of that branch not worked out: 128). len: the
// settings block's length, the code and 8 bits after it
static int l32_key_bin(const Bits *b, size_t at, int *len)
{
    Bits t = *b;
    t.pos = at + 75;
    int a = (int)xget(&t, 2), v = 0;
    if (a == 2) {
        int g = (int)xget(&t, 2);
        if (g == 0)
            v = -8;
        else if (g == 1 || g == 3) {
            int h = (int)xget(&t, 2);
            if (h < 3)
                v = g == 1 ? -6 + 2 * h : 2 + 2 * h;
            else
                v = (g == 1 ? -7 : 1) + 2 * (int)xget(&t, 2);
        }
    } else if (a == 1) { // (g 3, then u: -15 + 2u, the odd ones as in a 2's g 1 and 3; -11 and -9 seen, music 2026-11-13)
        int g = (int)xget(&t, 2);
        v = g == 2 ? -10 : g == 1 ? -12 : g == 3 ? -15 + 2 * (int)xget(&t, 2) : 0;
    }
    *len = (int)(t.pos - at) + 8;
    return 128 + 2 * v;
}

#ifdef L32_PROBE // per header: frame, first, last, whole, stereo, full set, its parse, raw field, field, shift, outcome
                 // (1 settings only, 2 stereo refused, 3 not the last, 4 nothing after, 5 full set refused, 6 field not
                 // worked out, 7 even shift, 8 envelope read, 9 no reading ended on the last bit), the candidate,
                 // blocks, the header's bits, the position at the end
__declspec(dllexport) int wmapro_l32_probe_en, wmapro_l32_probe_ecap;
__declspec(dllexport) int *wmapro_l32_probe_ebuf;
static int l32_dbg[28], l32_probe_any = -1, l32_probe_top = -1;
__declspec(dllexport) int wmapro_l32_probe_evshift[8]; // (even shift codes' values to try; 0: not worked out)
__declspec(dllexport) int wmapro_l32_probe_evextra;    // (bits read after an even code, trying)
__declspec(dllexport) int wmapro_l32_probe_evbands;    // (bands an even code's set has, trying)
__declspec(dllexport) int wmapro_l32_probe_envrange, wmapro_l32_probe_envframe; // (blocks a << 8 | b to try, in that frame)
__declspec(dllexport) int wmapro_l32_probe_f5lay, wmapro_l32_probe_f5unit, wmapro_l32_probe_f5even[8]; // (field 5)
__declspec(dllexport) int wmapro_l32_probe_f5add, wmapro_l32_probe_f5on, wmapro_l32_probe_f5mul = 1, wmapro_l32_probe_f5local;
__declspec(dllexport) int wmapro_l32_probe_nbkeep; // (trying: key frames keep the band count)
__declspec(dllexport) int wmapro_l32_probe_binframe, wmapro_l32_probe_binval, wmapro_l32_probe_lastsub;
__declspec(dllexport) int wmapro_l32_probe_binmin, wmapro_l32_probe_f3unit, wmapro_l32_probe_bigv; // (trying: the first bin's floor, field 3's unit)
#define L32_DBG(i, v) (l32_dbg[i] = (int)(v))
#else
#define L32_DBG(i, v) ((void)0)
#endif

static void l32_ext_(WmaProDecoder *d, Bits *b, bool first, bool last, int off, int n_sub, bool core, L32Hb *hb,
                     bool *have_hb, bool *have_env);
static void l32_ext(WmaProDecoder *d, Bits *b, bool first, bool last, int off, int n_sub, bool core, L32Hb *hb,
                    bool *have_hb, bool *have_env)
{
#ifdef L32_PROBE
    for (int i = 0; i < 28; i++)
        l32_dbg[i] = -1;
    l32_dbg[16] = d->l32->kind_prev, l32_dbg[17] = d->l32->hb.valid, l32_dbg[18] = d->l32->hb.off,
    l32_dbg[19] = d->l32->hb.valid ? d->l32->hb.level[0] : -1, l32_dbg[20] = d->l32->first_set;
    l32_dbg[21] = l32_probe_any, l32_dbg[22] = l32_probe_top;
    l32_dbg[0] = (int)d->frames, l32_dbg[1] = first, l32_dbg[2] = last, l32_dbg[3] = n_sub == d->frame_len;
    l32_dbg[13] = (int)(b->bits - b->pos);
#endif
    l32_ext_(d, b, first, last, off, n_sub, core, hb, have_hb, have_env);
#ifdef L32_PROBE
    l32_dbg[14] = (int)(b->pos - (b->bits - (size_t)l32_dbg[13]));
    if (wmapro_l32_probe_ebuf && wmapro_l32_probe_en < wmapro_l32_probe_ecap)
        memcpy(wmapro_l32_probe_ebuf + 28 * wmapro_l32_probe_en++, l32_dbg, sizeof(l32_dbg));
#endif
}

static void l32_ext_(WmaProDecoder *d, Bits *b, bool first, bool last, int off, int n_sub, bool core, L32Hb *hb,
                     bool *have_hb, bool *have_env)
{
    bool whole = n_sub == d->frame_len;
    Lbr32 *l = d->l32;
    int lv[L32_BANDS], dc[L32_BANDS], ph[L32_BANDS], tail;
    *have_hb = *have_env = false;
    size_t at = b->pos;
    bool stereo = false;
    int n128 = 0;
    for (int i = 0; i < d->ch[0].nsub; i++)
        n128 += d->ch[0].sub_len[i] == 128;
    if (first && xget(b, 1)) { // settings: find where the stereo set starts
        int slen;
        l->env_bin = l32_key_bin(b, at, &slen); // (a key frame: the envelope sets' first bin starts again)
#ifdef L32_PROBE
        if (!wmapro_l32_probe_nbkeep)
#endif
            l->env_nb = L32_EB;
        bool found = false;
        if (last) { // (a 0 after the settings: no stereo set, the high band next)
            Bits t = *b;
            t.pos = at + (size_t)slen;
            if (t.pos < t.bits && !xget(&t, 1))
                *b = t, found = true;
        }
        for (int s = 87; s <= 95 && !found; s++) {
            Bits t = *b;
            t.pos = at + (size_t)s;
            if (t.pos >= t.bits || !xget(&t, 1))
                continue;
            if (l32_stereo(&t, l, lv, dc, ph, &tail, n128) && !tail) {
                *b = t;
                found = stereo = true;
            }
        }
        // (no stereo set: a split frame's first subframe may carry its own high band set after the settings and a 0)
        for (int s = 87; s <= 91 && !found && !last; s += 2) {
            Bits t = *b;
            t.pos = at + (size_t)s;
            L32Hb h = { 0 };
            if (t.pos < t.bits && !xget(&t, 1) && l32_hb(&t, l, &h, true) && t.pos == t.bits && l->nheld < MAX_SUB)
                l->sub_hb[l->nheld] = h, l->sub_has[l->nheld] = l->first_set = found = true;
        }
        if (!found || l->first_set) {
            // (settings alone: the next header still starts with its flag, music 2026-11-13: split key frames whose
            // 512 subframe then carries a set of its own after a 0)
            l->settings_only = !found;
            L32_DBG(10, 1);
            return;
        }
    } else if ((last || first || !l->ext_seen) && xget(b, 1)) { // (a middle one after another: no flags, the set)
        if (!l32_stereo(b, l, lv, dc, ph, &tail, n128)) {
            L32_DBG(10, 2);
            return;
        }
        stereo = true;
    }
    L32_DBG(4, stereo);
    if (stereo) {
        memcpy(l->lv, lv, sizeof(lv));
        memcpy(l->dc, dc, sizeof(dc));
        memcpy(l->ph, ph, sizeof(ph));
        l->have_vals = true;
        l->frame_stereo = true;
    }
    if (!last) { // a split frame's subframe before its last: a set of its own for it (one that ends on the header's end)
        L32Hb h = { 0 };
        if (b->pos < b->bits && l32_hb(b, l, &h, true) && b->pos == b->bits && l->nheld < MAX_SUB)
            l->sub_hb[l->nheld] = h, l->sub_has[l->nheld] = l->first_set = true;
        L32_DBG(10, 3);
        return;
    }
    int64_t f = (int64_t)d->frames;
    l32_cover(l, f, false, off, n_sub);
    if (b->pos >= b->bits) {
        L32_DBG(10, 4);
        return;
    }
    if (!whole && stereo && l->field < 3) // a split frame of short blocks: a bit more, two with six 128s (0s so far)
        xget(b, l->field ? 1 : 2);
    // (a subframe without a core can't copy from it: no full set, and no bit to say so; the envelope field follows)
    bool full = core && peek(b, 1);
    L32_DBG(5, full);
    if (full) { // (after sets of the frame's own subframes: a 1, then the set without its 0)
        L32Hb h = { 0 };
        if (l->first_set)
            xget(b, 1);
        bool ok = l32_hb(b, l, &h, l->first_set);
        L32_DBG(6, ok);
        if (!ok) {
            L32_DBG(10, 5);
            return;
        }
        *hb = h;
        *have_hb = true;
        l32_cover(l, f, !h.off, off, n_sub); // (an off band: the envelope field follows all the same)
    } else if (core) {
        xget(b, 1);
    }
    // fields 8-15 give the blocks themselves (by their order from slot -1's, the 0th, to slot 6's), then the field
    // proper (3 bits): 10 and it, all of them; 1100, 3 bits v, those after the v-th; 1101 and v, those up to it; 1110
    // and a bit for each block after the 0th (first: the 1st), those whose bit is set; 1111, the same and the 0th
    int fe = (int)xget(b, 4);
    L32_DBG(7, fe);
    int nbands = l->env_nb, f5shift = 0, f5flag = -1;
    (void)f5flag;
    bool given = fe >= 8;
    l->f_form = fe != 0;
    uint32_t sel = 0xffffffffu;
    if (fe >= 8 && fe < 12) {
        fe = (fe & 3) << 1 | (int)xget(b, 1);
    } else if (fe >= 12 && fe < 14) {
        int v = (int)xget(b, 3);
        sel = fe == 12 ? ~((2u << v) - 1) : (2u << v) - 1;
        fe = (int)xget(b, 3);
    } else if (fe >= 14) {
        int64_t t0[L32_EBLK + 1];
        int16_t n0[L32_EBLK + 1];
        float c0[L32_EBLK + 1];
        int nb = l32_env_points(l, f, -128, 1920, false, 0xffffffffu, t0, n0, c0);
        sel = fe == 15;
        for (int i = 1; i < nb && i < 32; i++)
            if (xget(b, 1))
                sel |= 1u << i;
        fe = (int)xget(b, 3);
    }
    if (fe == 5) { // a set of fewer bands: 6 bits v (4 + v bands), a flag (not worked out: no effect seen), then a
                   // field 1-3 as usual (2, 3: shift bits); the bands are the usual units, so many, over the whole span
        int v = (int)xget(b, 6);
        int flag = (int)xget(b, 1);
        int inner = (int)xget(b, 2);
#ifdef L32_PROBE
        l32_dbg[15] = v * 64 + flag * 16 + 4 + v, l32_dbg[25] = inner;
#endif
#ifdef L32_PROBE
        if (v > 2 && inner && wmapro_l32_probe_bigv) { // (trying: v > 2 sets with so many bands)
            nbands = l->env_nb = wmapro_l32_probe_bigv;
            f5flag = flag;
            fe = inner;
            goto f5done;
        }
#endif
        if (v > 2 || !inner) { // (not worked out: no set; but a shift field still moves the first bin for later sets)
            if (inner >= 2) {
                static const int8_t odd[8] = { 0, 1, 0, -1, 0, 2, 0, -2 };
                int sc = (int)xget(b, 3);
                if (sc & 1)
                    l->env_bin = RT_CLAMP(l->env_bin + odd[sc] * (inner == 2 ? 2 : 8), 8, 240);
            }
            return;
        }
        nbands = l->env_nb = 4 + v;
        f5flag = flag;
        fe = inner;
#ifdef L32_PROBE
    f5done:;
#endif
    }
    L32_DBG(8, fe);
    if (fe < 1 || fe > 3) { // (others: not worked out)
        L32_DBG(10, fe ? 6 : 0);
        return;
    }
    if (!full)
        l->kind_this = L32_K_ENV;
    int shift = 0;
    if (fe >= 2) { // 3 bits moving the first bin from where the last envelope set had it
        static const int8_t shifts_[8] = { 0, 1, 99, -1, 99, 2, 99, -2 }; // (0 seen in key frames' field 2 only)
#ifdef L32_PROBE
        int8_t shifts[8];
        for (int i = 0; i < 8; i++)
            shifts[i] = (i & 1) || !wmapro_l32_probe_evshift[i] ? shifts_[i]
                        : wmapro_l32_probe_evshift[i] == 100 ? 0 : (int8_t)wmapro_l32_probe_evshift[i];
#else
        const int8_t *shifts = shifts_;
#endif
        int sc = (int)xget(b, 3);
        L32_DBG(9, sc);
        L32_DBG(15, l->env_bin);
#ifdef L32_PROBE
        if (!(sc & 1) && sc && wmapro_l32_probe_evextra) { // (trying: an even code followed by more bits, or shorter)
            if (wmapro_l32_probe_evextra > 0)
                l32_dbg[15] = (int)xget(b, wmapro_l32_probe_evextra);
            else
                b->pos -= (size_t)-wmapro_l32_probe_evextra;
            shifts[sc] = 0;
        }
#endif
        if ((shift = shifts[sc]) == 99) { // an even value: not worked out
            L32_DBG(10, 7);
            return;
        }
        shift *= fe == 2 ? 2 : 8;
    }
    int bin_lo = 8;
#ifdef L32_PROBE
    if (wmapro_l32_probe_binmin)
        bin_lo = wmapro_l32_probe_binmin;
    if (fe == 3 && wmapro_l32_probe_f3unit)
        shift = shift / 8 * wmapro_l32_probe_f3unit;
#endif
    int set_bin = RT_CLAMP(l->env_bin + shift + f5shift, bin_lo, 240);
#ifdef L32_PROBE
    if (wmapro_l32_probe_binframe && wmapro_l32_probe_binframe == (int)d->frames) // (trying: this frame's set's first bin)
        set_bin = wmapro_l32_probe_binval;
#endif
#ifdef L32_PROBE
    if (f5flag >= 0 && wmapro_l32_probe_f5mul != 1)  // (trying: field 5's shifts other sizes)
        set_bin = RT_CLAMP(l->env_bin + shift * wmapro_l32_probe_f5mul / 2 + wmapro_l32_probe_f5add, 8, 240);
    if (!(f5flag >= 0 && wmapro_l32_probe_f5local)) // (trying: field 5's shift for its own set only)
        l->env_bin = set_bin;
#else
    l->env_bin = set_bin;
#endif
    L32_DBG(24, set_bin);
    // the blocks it shapes: those of slots -1 to 6 that no frame-domain set of this frame or the one before covers (or
    // those given); failing that (forms not worked out), the reading that ends on the last bit
    int hi = 1920, lo = -128, virt = given ? 0 : 2;
    bool primary = true;
    static const int16_t other[7][2] = { { 128, 0 }, { -128, 0 }, { 1152, 0 }, { -128, 1 }, { 384, 0 }, { 640, 0 }, { 896, 0 } };
    L32Env e;
    int64_t t[L32_EBLK + 1];
    int16_t n[L32_EBLK + 1];
    float tc[L32_EBLK + 1];
    for (int c = primary || given ? -1 : 0; c < (given ? 0 : 7); c++) {
        int lo_c = c < 0 ? lo : other[c][0], v_c = c < 0 ? virt : other[c][1];
        int hi_c = c < 0 ? hi : (full && whole) || (!full && l->first_set) ? 1024 : 1920;
        int np = l32_env_points(l, f, lo_c, hi_c, v_c, sel, t, n, tc);
#ifdef L32_PROBE
        if (wmapro_l32_probe_envrange && (!wmapro_l32_probe_envframe || wmapro_l32_probe_envframe == (int)f)) {
            // (trying: blocks a..b-1 of all those with centres in [-1024, 2048))
            int a = wmapro_l32_probe_envrange >> 8, bb = wmapro_l32_probe_envrange & 255;
            np = l32_env_points(l, f, -1024, 2048, 0, 0xffffffffu, t, n, tc);
            if (bb > np || a >= bb)
                break;
            for (int i = a; i < bb; i++)
                t[i - a] = t[i], n[i - a] = n[i], tc[i - a] = tc[i];
            np = bb - a;
            c = 7;
        }
#endif
        if (np < 1 || np > L32_EBLK)
            continue;
        Bits tb = *b;
#ifdef L32_PROBE
        if (wmapro_l32_probe_evbands)
            nbands = wmapro_l32_probe_evbands;
#endif
        if (!l32_env_parse(&tb, l, np, tc, 0, &e, nbands, set_bin, n[0]) || !(tb.pos == tb.bits || (c < 0 && l32_rest_zero(tb))))
            continue;
        // the blocks shaped, and where each noise band reads the table: past the band's widths in the blocks before
        static const uint8_t cum[7] = { 0, 1, 2, 4, 6, 10, 14 };
        e.frame = f, e.start = set_bin, e.nblk = np, e.flag = (int8_t)f5flag;
        int cn = nbands < L32_EB ? cum[nbands] : 14; // (fewer bands: the same units spread over the whole span)
        for (int k = 0; k < e.nblk; k++) {
            e.t[k] = t[k], e.n[k] = n[k];
            for (int j = 0; j < L32_EB; j++) {
                int sh = k && e.n[k - 1] != L32_N, s2 = e.start >> sh, span2 = (248 >> sh) - s2;
                e.off[k][j] = (int16_t)(k ? e.off[k - 1][j] + cum[j + 1] * span2 / cn - cum[j] * span2 / cn : 0);
            }
        }
        l->env[f & 3] = e;
        *have_env = true;
        L32_DBG(10, 8), L32_DBG(11, c), L32_DBG(12, np);
        return;
    }
    l->env[f & 3].frame = INT64_MIN;
    L32_DBG(10, 9);
}

// Fills a block's bins above the core (from top) with the high band: bands of 1, 1, 2, 2, 4, 4, 4, 4, 8... units from
// the core's top to 31/32 of the block; each the core from its position or the noise, through its power code, at its
// level. A shorter block (a split frame's last, with its frame's full set) takes them F / n up.
#ifdef L32_PROBE
__declspec(dllexport) int *wmapro_l32_probe_hbuf, wmapro_l32_probe_hn, wmapro_l32_probe_hcap; // (fills: 4 + 14 x 10 ints)
static int64_t l32_probe_frame;
__declspec(dllexport) float *wmapro_l32_probe_cbuf; // (whole blocks' coefficients after the fill: frame, ch, 2048)
__declspec(dllexport) int wmapro_l32_probe_cn, wmapro_l32_probe_ccap;
#endif
static void l32_fill(float *coef, int n, int top, const L32Hb *h, int F)
{
#ifdef L32_PROBE
    int *pr = wmapro_l32_probe_hbuf && wmapro_l32_probe_hn < wmapro_l32_probe_hcap ? wmapro_l32_probe_hbuf + 144 * wmapro_l32_probe_hn++ : 0;
    if (pr) {
        for (int i = 0; i < 144; i++)
            pr[i] = -9999;
        pr[0] = (int)l32_probe_frame, pr[1] = n, pr[2] = top, pr[3] = h->valid ? h->off ? -1 : h->n : -2;
    }
#endif
    if (!h->valid || h->off || top <= 0)
        return;
    int noise_n = (int)RT_COUNTOF(wmalbr_noise), edge[L32_HB + 1];
    if (!l32_hb_edges(n, top, h->n, edge))
        return;
    double scale = (double)F / n;
    for (int j = 0; j < h->n; j++) {
        int a = edge[j], e = edge[j + 1], w = e - a;
        float *x = coef + a;
        const L32Rec *r = &h->rec[j];
        if (w <= 0)
            continue;
        // (a damaged header's level held to a band at full scale)
        double L = rt_exp2((RT_MIN(h->level[j], 290) - 278.515) / 20 * 3.321928094887362) * scale;
        int m, range = l32_hb_range(n, top, h->n, j, &m), src = RT_CLAMP(l32_hb_src(r->pos, range) / m, 0, top - 1);
#ifdef L32_PROBE
        if (pr) {
            int *q = pr + 4 + 10 * j;
            q[0] = a, q[1] = e, q[2] = src, q[3] = h->level[j], q[4] = r->noise, q[5] = r->mixed, q[6] = r->power;
            q[7] = r->negative, q[8] = r->pos, q[9] = r->mixed ? r->ratio * 1000 + r->tpos : r->tpos;
        }
#endif
        double sum = 0;
        if (!r->mixed) {
            const float *s = r->noise ? wmalbr_noise + RT_MIN(r->tpos, noise_n - 1) : coef + src;
            int have = r->noise ? noise_n - RT_MIN(r->tpos, noise_n - 1) : top - src;
            have = RT_CLAMP(have, 0, w);
            for (int i = 0; i < have; i++) {
                float v = s[i], m = v < 0 ? -v : v;
                m = r->power == 0 ? (float)rt_sqrt(m) : r->power == 2 ? m * m : m;
                x[i] = v < 0 ? -m : m;
                sum += (double)x[i] * x[i];
            }
            for (int i = have; i < w; i++)
                x[i] = 0;
            float g = sum > 0 ? (float)(L / rt_sqrt(sum / w)) : 0;
            if (r->negative)
                g = -g;
            for (int i = 0; i < w; i++)
                x[i] *= g;
        } else { // the core where it isn't zero, the noise where it is
            const float *s = coef + src, *t = wmalbr_noise + RT_MIN(r->tpos, noise_n - 1);
            int have = RT_CLAMP(top - src, 0, w), tn = RT_CLAMP(noise_n - RT_MIN(r->tpos, noise_n - 1), 0, w), zeros = 0;
            double es = 0, et = 0;
            for (int i = 0; i < w; i++) {
                float v = i < have ? s[i] : 0;
                if (v == 0) {
                    float u = i < tn ? t[i] : 0;
                    zeros++;
                    et += (double)u * u;
                } else {
                    es += (double)v * v;
                }
            }
            int nz = w - zeros;
            double rr = rt_exp2(r->ratio / 20.0 * 3.321928094887362);
            double al = nz && es > 0 ? (w - zeros * rr) / nz * L / rt_sqrt(es / nz) : 0;
            double be = zeros && et > 0 ? rr * L / rt_sqrt(et / zeros) : 0;
            if (r->negative)
                al = -al;
            float tmp[1024];
            for (int i = 0; i < w && i < 1024; i++) {
                float v = i < have ? s[i] : 0;
                tmp[i] = v != 0 ? (float)(al * v) : (float)(be * (i < tn ? t[i] : 0));
            }
            for (int i = 0; i < w && i < 1024; i++)
                x[i] = tmp[i];
        }
    }
}

// The mixing coefficients (gL, hL, gR, hR) of a band: L = gL X + hL D, R = gR X + hR D, from the amplitude ratio r,
// coherence rho and half phase th
#ifdef L32_PROBE
__declspec(dllexport) int wmapro_l32_probe_kcap;
#endif
static void l32_mix(float r, float rho, float th, float *re, float *im)
{
    double R = (double)r * r, t = (R - 1) / (2 * (R + 1)), q = 1 - 4 * t * t;
    double S = 2 / (1 + rho * rt_sqrt(q > 0 ? q : 0)), u = S * t, bb = S - 1 - u * u;
    double b = rt_sqrt(bb > 0 ? bb : 0), PL = S + 2 * u, PR = S - 2 * u, pp = PL * PR;
    double sq = rho * rt_sqrt(pp > 0 ? pp : 0);
    double py = sq * rt_sin(2 * th), px = PL + sq * rt_cos(2 * th); // at a half turn with full coherence 0/0: 0
    // (0/0 only where px is 0 too: at a half turn with the left channel the quieter, px < 0 and the angle is a half
    // turn, as Windows has it; a test of px < 1e-6 alone turned both channels over there, music 2026-11-13)
    double phL = px < 1e-6 && px > -1e-6 && py < 1e-6 && py > -1e-6 ? 0 : -l32_atan2(py, px), phR = phL + 2 * th;
    double cl = rt_cos(phL), sl = rt_sin(phL), cr = rt_cos(phR), sr = rt_sin(phR);
    double ar = (1 + u) * cl + (1 - u) * cr, ai = (1 + u) * sl + (1 - u) * sr;
    double dr = cl - cr, di = sl - sr, den = ar * ar + ai * ai + b * b * (dr * dr + di * di);
    // (the cap: the geometric mean of the two channels' magnitudes, k ((1+u)^2 + b^2)^(1/4) ((1-u)^2 + b^2)^(1/4), at
    // most 5; it matters at a half turn near full coherence, where k would grow as 1 / u: measured in the scratchpad's
    // lab 2026-11-14, Windows' k 5.0332 at level 1, 5 at level 0, and through coherence changes)
    double gm = ((1 + u) * (1 + u) + b * b) * ((1 - u) * (1 - u) + b * b);
    double km = gm > 1e-24 ? 5 / rt_sqrt(rt_sqrt(gm)) : 5;
#ifdef L32_PROBE
    if (wmapro_l32_probe_kcap == 1) // (as before 2026-11-14: k at most 5)
        km = 5;
#endif
    double k = den > 0 ? rt_sqrt(4 / den) : km;
    if (k > km)
        k = km;
    re[0] = (float)(k * cl * (1 + u)), im[0] = (float)(k * sl * (1 + u));
    re[1] = (float)(k * cl * b), im[1] = (float)(k * sl * b);
    re[2] = (float)(k * cr * (1 - u)), im[2] = (float)(k * sr * (1 - u));
    re[3] = (float)(-k * cr * b), im[3] = (float)(-k * sr * b);
}

// MDCT of 2n windowed samples (n 256 or 128): fold to n, DCT-IV through the inverse MDCT
static void l32_fwdn(Lbr32 *l, int n, const float *x, float *out)
{
    float u[L32_N] = { 0 };
    Mdct *m = n == L32_N ? &l->mdct : &l->mdct128;
    for (int j = 0; j < n / 2; j++)
        u[j] = -x[3 * n / 2 - 1 - j] - x[3 * n / 2 + j];
    for (int j = n / 2; j < n; j++)
        u[j] = x[j - n / 2] - x[3 * n / 2 - 1 - j];
    mdct_inverse(m, u, l->scratch);
    for (int i = 0; i < n / 2; i++)
        out[i] = -l->scratch[3 * n / 2 - 1 - i];
    for (int i = n / 2; i < n; i++)
        out[i] = l->scratch[i - n / 2];
}

// A block's window of the slot grid: sine slopes over the smaller neighbour as WMA Pro's (from t - n / 2, 2n values)
static void l32_block_window(int n, int pn, int nn, float *w)
{
    int ol = RT_MIN(n, pn), orr = RT_MIN(n, nn);
    for (int i = 0; i < 2 * n; i++) {
        double tt = i - n / 2 + 0.5;
        w[i] = (float)(tt < -ol / 2.0 || tt > n + orr / 2.0 ? 0
                       : tt < ol / 2.0                      ? rt_sin(RT_PI / 2 * (tt + ol / 2.0) / ol)
                       : tt > n - orr / 2.0                 ? rt_cos(RT_PI / 2 * (tt - (n - orr / 2.0)) / orr)
                                                            : 1);
    }
}

static const L32Prm *l32_prm(const Lbr32 *l, int64_t f)
{
    const L32Prm *p = l->prm_frame[f & 3] == f ? &l->prm[f & 3] : NULL;
    return p;
}

#ifdef L32_PROBE // (the scratchpad's probe DLL only: 1 both channels the mono as the slots see it, 2 the left channel's
                 // coherent part and its decorrelated part; each slot's mixing coefficients recorded when buf is set:
                 // slot, then per band gL hL gR hR as re, im)
__declspec(dllexport) int wmapro_l32_probe, wmapro_l32_probe_n, wmapro_l32_probe_cap, wmapro_l32_probe_interp, wmapro_l32_probe_band128, wmapro_l32_probe_first;
__declspec(dllexport) float *wmapro_l32_probe_buf;
#endif

// The frame whose stereo parameters the grid's block at t takes (*fs) and its weight against the frame before's. In
// block counts, not time: the i-th block of a grid of c sits at i + 1/2, each grid is cut at c / 2, and frame f's
// values are reached over the span from frame f-1's cut to its own, the weight a block's place in that span (whole
// frames: their 8 slots as before; around 128s spans of 9 or 10 blocks; an odd grid's middle block, on the cut, takes
// its own frame's values). Found 2026-11-13 with the scratchpad's lab (level steps at frames with 128s, side / mid
// the level factor at each block) and music (odd grids: tracks to 72-90 dB from 40-60).
static float l32_group(const Lbr32 *l, int64_t t, int64_t *fs)
{
    int64_t bt[24], g = l32_fdiv(t - 1024, 2048) + 1; // the frame whose grid holds the block
    int16_t bn[24];
    int cg = l32_frame_blocks(l, g, bt, bn, 24), j = -1;
    for (int q = 0; q < cg; q++)
        if (bt[q] == t)
            j = q;
    bool slots = j < 0; // (not a block of the grid: by its slot)
#ifdef L32_PROBE
    slots |= wmapro_l32_probe_interp == -1; // (as before 2026-11-13: by the 256 slot the block starts in)
#endif
    if (slots) {
        int64_t sl = l32_fdiv(t, L32_N);
        *fs = l32_fdiv(sl, 8) + 1;
        return ((int)(sl - 8 * (*fs - 1)) + 0.5f) / 8;
    }
    float pos = j + 0.5f, half = cg / 2.0f;
    bool early = pos <= half;
    float other = l32_frame_blocks(l, early ? g - 1 : g + 1, bt, bn, 24) / 2.0f; // the other grid's half
    *fs = early ? g : g + 1;
    return early ? (other + pos) / (other + half) : (pos - half) / (half + other);
}

// One block of the slot grid (from output sample t, size n; the blocks around it pn, nn): the mono's coefficients
// with the block's window, each channel's mix (l32_group's parameters), its all-pass step and synthesis into the
// stereo being summed. A block of 128: each bin k's band is that of the 256 bin 2k + 1 (coherent gain, mix, ducking);
// its coherent bins go into the 256 bins' all-pass spread (bin k on the even bin 2k times sqrt 2, the odd bin 2k + 1
// midway, (C[k] + C[k + 1]) / sqrt 2), and its decorrelated bin k comes out of the pair, sqrt 2 (D[2k] + D[2k + 1]),
// ducked against its own bins. (Windows matches this to 60-130 dB through 128s in the scratchpad's lab with stereo
// values differing by band and frame, 2026-11-13; bands 1 and 3 are bins 0 and 1 then.)
static void l32_sblock(Lbr32 *l, int64_t t, int n, int pn, int nn)
{
    float w[2 * L32_N], xw[2 * L32_N] = { 0 }, xc[L32_N], xs[L32_N], tmp[L32_N] = { 0 };
    l32_block_window(n, pn, nn, w);
    int64_t t0 = t - n / 2;
    for (int i = 0; i < 2 * n; i++) {
        int64_t u = t0 + i;
        float v = u >= l->mono_t0 && u < l->mono_end ? l->mono2[u - l->mono_t0] : 0;
        xw[i] = v * w[i];
    }
    l32_fwdn(l, n, xw, xc);
    for (int i = 1; i < 2 * n; i += 2)
        xw[i] = -xw[i];
    l32_fwdn(l, n, xw, tmp);
    for (int k = 0; k < n; k++)
        xs[k] = tmp[n - 1 - k];
    // the parameters, interpolated from the frame before over the blocks of the frame's group (l32_group)
    int64_t fs;
    float wt = l32_group(l, t, &fs);
    const L32Prm *pb = l32_prm(l, fs), *pa = l32_prm(l, fs - 1);
    // (before a stream's first stereo set there's nothing to come from: its values at once, not a ramp from the
    // defaults; music 2026-11-14, a track opening with frames without a core)
    if (!pa || pa->none)
        pa = pb;
#ifdef L32_PROBE
    if (wmapro_l32_probe_first == -1) // (as before: from the defaults)
        pa = l32_prm(l, fs - 1) ? l32_prm(l, fs - 1) : pb;
#endif
    float cre[L32_BANDS][4], cim[L32_BANDS][4];
    for (int j = 0; j < L32_BANDS; j++) {
        float r = pa->r[j] + (pb->r[j] - pa->r[j]) * wt, rho = pa->rho[j] + (pb->rho[j] - pa->rho[j]) * wt;
        float dth = pb->th[j] - pa->th[j]; // the phase steps (of pi / 8) as sent, but going round for more than 4
        if (dth > (float)(RT_PI / 2) + 1e-4f)
            dth -= (float)RT_PI;
        else if (dth < -(float)(RT_PI / 2) - 1e-4f)
            dth += (float)RT_PI;
        float th = pa->th[j] + dth * wt;
        l32_mix(r, rho, th, cre[j], cim[j]);
    }
#ifdef L32_PROBE
    if (wmapro_l32_probe_buf && wmapro_l32_probe_n < wmapro_l32_probe_cap) {
        float *pr = wmapro_l32_probe_buf + (size_t)wmapro_l32_probe_n++ * (1 + L32_BANDS * 8);
        pr[0] = (float)l32_fdiv(t, L32_N);
        for (int j = 0; j < L32_BANDS; j++)
            for (int q = 0; q < 4; q++)
                pr[1 + 8 * j + 2 * q] = cre[j][q], pr[2 + 8 * j + 2 * q] = cim[j][q];
    }
#endif
    static const float a_link[3] = { 0.7f, 0.6f, -0.5f };
    int ring = (int)(l->sstep % 3);
    l->sstep++;
    bool sh = n != L32_N;
    int bo = sh; // (a 128's bin k: the band of the 256 bin 2k + 1)
#ifdef L32_PROBE
    bool old128 = wmapro_l32_probe_band128 == -1; // (as before 2026-11-13: the even bin's band, the spectrum spread)
    if (old128)
        bo = 0;
#endif
    for (int c = 0; c < 2; c++) {
        float cr[L32_N], ci[L32_N], dr[L32_N], di[L32_N];
        int gi = 2 * c, hi = 2 * c + 1;
        // the coherent bins, the all-pass input's spectrum on 256 bins: a 128's own, spread
        float pr_[L32_N / 2 + 1] = { 0 }, pi_[L32_N / 2 + 1] = { 0 };
        for (int k = 0; k < n && sh; k++) {
            int j = l->band[2 * k + bo];
            pr_[k] = cre[j][gi] * xc[k] - cim[j][gi] * xs[k], pi_[k] = cre[j][gi] * xs[k] + cim[j][gi] * xc[k];
        }
        for (int k = 0; k < L32_N; k++) {
            if (!sh) {
                int j = l->band[k];
                cr[k] = cre[j][gi] * xc[k] - cim[j][gi] * xs[k], ci[k] = cre[j][gi] * xs[k] + cim[j][gi] * xc[k];
            } else if (k & 1) {
                cr[k] = (pr_[k >> 1] + pr_[(k >> 1) + 1]) * (float)(1 / L32_SQRT2);
                ci[k] = (pi_[k >> 1] + pi_[(k >> 1) + 1]) * (float)(1 / L32_SQRT2);
            } else {
                cr[k] = (float)L32_SQRT2 * pr_[k >> 1], ci[k] = (float)L32_SQRT2 * pi_[k >> 1];
            }
#ifdef L32_PROBE
            if (sh && old128) { // (each 256 bin's gain on the spread spectrum)
                int j = l->band[k], h = k >> 1;
                float xr = k & 1 ? (xc[h] + (h + 1 < n ? xc[h + 1] : 0)) * (float)(1 / L32_SQRT2) : (float)L32_SQRT2 * xc[h];
                float xi = k & 1 ? (xs[h] + (h + 1 < n ? xs[h + 1] : 0)) * (float)(1 / L32_SQRT2) : (float)L32_SQRT2 * xs[h];
                cr[k] = cre[j][gi] * xr - cim[j][gi] * xi, ci[k] = cre[j][gi] * xi + cim[j][gi] * xr;
            }
#endif
            // the all-pass: one step of delay, then the links
            float yr = l->prev_re[c][k], yi = l->prev_im[c][k];
            l->prev_re[c][k] = cr[k], l->prev_im[c][k] = ci[k];
            for (int m = 0; m < l->links[k]; m++) {
                int old = ((ring - (m + 1)) % 3 + 3) % 3;
                float sr = l->st_re[c][m][old][k], si = l->st_im[c][m][old][k];
                float qr = l->qre[m][k], qi = l->qim[m][k];
                float orr = qr * sr - qi * si - a_link[m] * yr, oi = qr * si + qi * sr - a_link[m] * yi;
                l->st_re[c][m][ring][k] = yr + a_link[m] * orr;
                l->st_im[c][m][ring][k] = yi + a_link[m] * oi;
                yr = orr, yi = oi;
            }
            if (l->band[k] == L32_BANDS - 1) // the top band's single link comes out turned over
                yr = -yr, yi = -yi;
            dr[k] = yr, di[k] = yi;
        }
        if (sh) { // a block of 128: its own coherent bins and the pairs out
            for (int k = 0; k < n; k++) {
                float pr = (float)L32_SQRT2 * (dr[2 * k] + dr[2 * k + 1]), pi = (float)L32_SQRT2 * (di[2 * k] + di[2 * k + 1]);
                cr[k] = pr_[k], ci[k] = pi_[k];
                dr[k] = pr, di[k] = pi;
            }
        }
        // ducking per band, then out = coherent + (h / g) decorrelated
        int nb = sh ? n : L32_N, bs = sh ? 2 : 1; // bin k's band: of the 256 bin k * bs (+ bo)
        for (int j = 0, k0 = 0; j < L32_BANDS && k0 < nb; j++) {
            int k1 = k0;
            while (k1 < nb && l->band[k1 * bs + (sh ? bo : 0)] == j)
                k1++;
            if (k1 == k0)
                continue;
            double pin = 0, pout = 0;
            for (int k = k0; k < k1; k++) {
                pin += (double)cr[k] * cr[k] + (double)ci[k] * ci[k];
                pout += (double)dr[k] * dr[k] + (double)di[k] * di[k];
            }
            float g = pout > pin ? (float)rt_sqrt(pin / pout) : 1;
            float gr = cre[j][gi], gim = cim[j][gi], hr = cre[j][hi], him = cim[j][hi];
            float g2 = gr * gr + gim * gim, fr = 0, fi = 0;
            if (g2 > 1e-18f) { // h / g
                fr = (hr * gr + him * gim) / g2;
                fi = (him * gr - hr * gim) / g2;
            }
            fr *= g, fi *= g;
            for (int k = k0; k < k1; k++) {
                float yr = cr[k] + fr * dr[k] - fi * di[k], yi = ci[k] + fr * di[k] + fi * dr[k];
#ifdef L32_PROBE
                static float probe_r[L32_N], probe_i[L32_N];
                if (wmapro_l32_probe == 2 && c == 0) {
                    probe_r[k] = yr - cr[k], probe_i[k] = yi - ci[k];
                    continue;
                }
                if (wmapro_l32_probe == 2)
                    yr = probe_r[k], yi = probe_i[k];
                if (wmapro_l32_probe == 1)
                    yr = xc[k], yi = xs[k];
#endif
                cr[k] = yr, ci[k] = yi;
            }
            k0 = k1;
        }
        // synthesis: window (C Re + S Im) / n into the sum
        Mdct *mt = n == L32_N ? &l->mdct : &l->mdct128;
        float *o = l->acc[c] + (t0 - l->acc_t0);
        mdct_inverse(mt, cr, l->scratch);
        for (int i = 0; i < 2 * n; i++)
            xw[i] = l->scratch[i];
        for (int k = 0; k < n; k++)
            tmp[k] = ci[n - 1 - k];
        mdct_inverse(mt, tmp, l->scratch);
        for (int i = 0; i < 2 * n; i++) {
            float v = xw[i] + ((i & 1) ? -l->scratch[i] : l->scratch[i]);
            o[i] += v * w[i] * (1.0f / n);
        }
    }
}

// The block of the slot grid holding output sample t: its start and size; false while its frame isn't decoded
static bool l32_blk_find(const Lbr32 *l, int64_t t, int64_t *bt, int *bn)
{
    int64_t f = l32_fdiv(t - 1024, 2048) + 1, ts[24];
    if (f > l->last_frame)
        return false;
    int16_t ns[24];
    int nb = l32_frame_blocks(l, f, ts, ns, 24);
    for (int i = 0; i < nb; i++)
        if (t >= ts[i] && t < ts[i] + ns[i]) {
            *bt = ts[i], *bn = ns[i];
            return true;
        }
    return false;
}

// One block of the slot grid (from output sample t, size n; the blocks around it pn and nn) through the transform and
// back into mono2, its high band replaced where an envelope set shapes it
static void l32_env_block(Lbr32 *l, int64_t t, int n, int pn, int nn)
{
    float w[2 * L32_N], xw[2 * L32_N], xc[L32_N], u[L32_N] = { 0 };
    int ol = RT_MIN(n, pn), orr = RT_MIN(n, nn);
    for (int i = 0; i < 2 * n; i++) {
        double tt = i - n / 2 + 0.5; // from t
        double v = tt < -ol / 2.0 || tt > n + orr / 2.0 ? 0
                   : tt < ol / 2.0                      ? rt_sin(RT_PI / 2 * (tt + ol / 2.0) / ol)
                   : tt > n - orr / 2.0                 ? rt_cos(RT_PI / 2 * (tt - (n - orr / 2.0)) / orr)
                                                        : 1;
        w[i] = (float)v;
        int64_t s = t - n / 2 + i;
        xw[i] = (s >= l->mono_t0 && s < l->mono_end ? l->mono[s - l->mono_t0] : 0) * w[i];
    }
    Mdct *m = n == L32_N ? &l->mdct : &l->mdct128;
    for (int j = 0; j < n / 2; j++) // fold, DCT-IV (through the inverse MDCT)
        u[j] = -xw[3 * n / 2 - 1 - j] - xw[3 * n / 2 + j];
    for (int j = n / 2; j < n; j++)
        u[j] = xw[j - n / 2] - xw[3 * n / 2 - 1 - j];
    mdct_inverse(m, u, l->scratch);
    for (int i = 0; i < n / 2; i++)
        xc[i] = -l->scratch[3 * n / 2 - 1 - i];
    for (int i = n / 2; i < n; i++)
        xc[i] = l->scratch[i - n / 2];
    for (int i = 0; i < 4; i++) {
        const L32Env *e = &l->env[i];
        for (int k = 0; e->frame != INT64_MIN && k < e->nblk; k++)
            if (e->t[k] == t && e->n[k] == n) {
                l32_env_fill(xc, n, e, k);
                i = 4;
                break;
            }
    }
    mdct_inverse(m, xc, l->scratch);
    for (int i = 0; i < 2 * n; i++) {
        int64_t s = t - n / 2 + i;
        if (s >= l->mono_t0 && s - l->mono_t0 < L32_FIFO)
            l->mono2[s - l->mono_t0] += l->scratch[i] * w[i] * (2.0f / n);
    }
}

// The frame's mono output (n samples ending at output sample end): through the slots as far as the frames decoded and
// the mono allow; the stereo finished goes to out (interleaved), at most cap. Returns how many.
static int l32_stereo_out(WmaProDecoder *d, const float *mono, int n, int64_t end, float *out, int cap)
{
    Lbr32 *l = d->l32;
    int64_t start = end - n;
    if (!l->started || start != l->mono_end) { // the stream's start, or after a reset
        l->started = true;
        l->mono_t0 = l->mono_end = start;
        int64_t s0 = start <= 0 ? 0 : (start + L32_N / 2) / L32_N; // (a slot's first sample starts a block)
        l->sb_t = s0 * L32_N, l->sb_prev = L32_N;
        l->out_t = RT_MAX(start, l->sb_t - L32_N / 2);
        l->acc_t0 = l->sb_t - L32_N / 2;
        int64_t bt;
        int bn;
        l->blk_t = l->sb_t - L32_N, l->blk_n = l->blk_prev = L32_N;
        if (l32_blk_find(l, l->blk_t, &bt, &bn))
            l->blk_t = bt, l->blk_n = bn;
        memset(l->acc[0], 0, L32_FIFO * sizeof(float));
        memset(l->acc[1], 0, L32_FIFO * sizeof(float));
        memset(l->mono2, 0, L32_FIFO * sizeof(float));
    }
    // keep the mono from the next stereo block's window (or the next envelope block's) on
    int64_t keep = RT_MIN(l->sb_t - L32_N / 2, l->blk_t - L32_N / 2);
    if (keep > l->mono_t0) {
        int64_t drop = RT_MIN(keep, l->mono_end) - l->mono_t0;
        memmove(l->mono, l->mono + drop, (size_t)(l->mono_end - l->mono_t0 - drop) * sizeof(float));
        memmove(l->mono2, l->mono2 + drop, (size_t)(L32_FIFO - drop) * sizeof(float));
        memset(l->mono2 + L32_FIFO - drop, 0, (size_t)drop * sizeof(float));
        l->mono_t0 += drop;
    }
    if (l->mono_end - l->mono_t0 + n > L32_FIFO) // can't happen with frames of 2048
        return 0;
    memcpy(l->mono + (l->mono_end - l->mono_t0), mono, (size_t)n * sizeof(float));
    l->mono_end = end;
    // the envelope pass: blocks whose mono is all here, whose next block is known and whose envelope sets are read
    // (mono2 is final up to the next one's window)
    for (;;) {
        int64_t nt;
        int nn;
        if (!l32_blk_find(l, l->blk_t + l->blk_n, &nt, &nn) ||
            l32_fdiv(l->blk_t + l->blk_n / 2 + 128, 2048) + 1 > l->last_frame ||
            l->blk_t + l->blk_n + RT_MIN(l->blk_n, nn) / 2 > l->mono_end)
            break;
        l32_env_block(l, l->blk_t, l->blk_n, l->blk_prev, nn);
        l->blk_prev = l->blk_n, l->blk_t = nt, l->blk_n = nn;
    }
    // the stereo pass: blocks whose frame is decoded, whose next block is known and whose mono2 is all here
    for (;;) {
        int64_t bt, nt, fs = l32_fdiv(l32_fdiv(l->sb_t, L32_N), 8) + 1;
        int bn, nn;
        if (fs <= l->last_frame) // (the frame whose parameters it takes may be the next one: its group's)
            l32_group(l, l->sb_t, &fs);
        if (fs > l->last_frame || !l32_prm(l, fs) || !l32_blk_find(l, l->sb_t, &bt, &bn) || bt != l->sb_t ||
            !l32_blk_find(l, l->sb_t + bn, &nt, &nn) || l->sb_t + 3 * bn / 2 > l->blk_t - L32_N / 2 ||
            l->sb_t + 3 * bn / 2 - l->acc_t0 > L32_FIFO)
            break;
        l32_sblock(l, l->sb_t, bn, l->sb_prev, nn);
        l->sb_prev = bn, l->sb_t = nt;
    }
    // what's finished: before the next stereo block's window
    int64_t done = l->sb_t - L32_N / 2;
    int count = (int)RT_CLAMP(done - l->out_t, 0, cap);
    for (int i = 0; i < count; i++) {
        int64_t t = l->out_t + i - l->acc_t0;
        out[2 * i] = l->acc[0][t];
        out[2 * i + 1] = l->acc[1][t];
    }
    l->out_t += count;
    // move the sum along, as far as no block to come writes
    int64_t used = RT_MIN(l->out_t, done) - l->acc_t0;
    if (used > 0) {
        for (int c = 0; c < 2; c++) {
            memmove(l->acc[c], l->acc[c] + used, (size_t)(L32_FIFO - used) * sizeof(float));
            memset(l->acc[c] + L32_FIFO - used, 0, (size_t)used * sizeof(float));
        }
        l->acc_t0 += used;
    }
    return count;
}

// The frame's stereo parameters (or the last frame's, when it sent none) for the slots
#ifdef L32_PROBE // (each frame's stereo values: frame, sent, then lv, dc, ph of the 20 bands)
__declspec(dllexport) int wmapro_l32_probe_fn, wmapro_l32_probe_fcap;
__declspec(dllexport) int *wmapro_l32_probe_fbuf;
#endif

static void l32_frame_done(WmaProDecoder *d)
{
    Lbr32 *l = d->l32;
    int64_t f = d->frames;
    L32Prm *p = &l->prm[f & 3];
#ifdef L32_PROBE
    if (wmapro_l32_probe_fbuf && wmapro_l32_probe_fn < wmapro_l32_probe_fcap) {
        int *q = wmapro_l32_probe_fbuf + (size_t)wmapro_l32_probe_fn++ * (2 + 3 * L32_BANDS);
        q[0] = (int)f, q[1] = l->frame_stereo;
        for (int j = 0; j < L32_BANDS; j++)
            q[2 + j] = l->lv[j], q[2 + L32_BANDS + j] = l->dc[j], q[2 + 2 * L32_BANDS + j] = l->ph[j];
    }
#endif
    if (l->have_vals && (l->frame_stereo || !l32_prm(l, f - 1))) {
        for (int j = 0; j < L32_BANDS; j++) {
            p->r[j] = (float)rt_exp2(l->lv[j] / 10.0 * 3.321928094887362);
            p->rho[j] = 1 - l->dc[j] / 10.0f;
            p->th[j] = (float)(RT_PI / 8 * l->ph[j]);
        }
    } else if (l32_prm(l, f - 1)) {
        *p = *l32_prm(l, f - 1);
    } else {
        for (int j = 0; j < L32_BANDS; j++)
            p->r[j] = 1, p->rho[j] = 1, p->th[j] = 0;
    }
    p->none = !l->have_vals;
    l->prm_frame[f & 3] = f;
    l->last_frame = f;
    l->frame_stereo = false;
    l->kind_prev = l->kind_this;
    l->kind_this = L32_K_OTHER;
    l->first_set = false;
    for (int j = 0; j < l->ncov[0]; j++)
        l->cov_a[1][j] = l->cov_a[0][j], l->cov_b[1][j] = l->cov_b[0][j];
    l->ncov[1] = l->ncov[0];
    l->ncov[0] = 0;
}

// The frame's subframes (the first channel's, which carries the core), for the slot grid's blocks
static void l32_layout(WmaProDecoder *d)
{
    Lbr32 *l = d->l32;
    int64_t f = (int64_t)d->frames;
    int s = (int)(f & 7);
    const Chan *ch = &d->ch[0];
    bool ok = d->frame_len == 2048 && ch->nsub > 0;
    for (int i = 0; ok && i < ch->nsub; i++)
        ok = ch->sub_len[i] >= 128;
    l->lay_frame[s] = ok ? f : INT64_MIN;
    l->lay_cnt[s] = (uint8_t)(ok ? ch->nsub : 0);
    for (int i = 0; ok && i < ch->nsub; i++)
        l->lay_n[s][i] = (int16_t)ch->sub_len[i];
}

static void l32_reset(Lbr32 *l)
{
    l->have_vals = false;
    l->frame_stereo = false;
    for (int i = 0; i < 4; i++)
        l->prm_frame[i] = l->env[i].frame = INT64_MIN;
    l->kind_prev = l->kind_this = L32_K_OTHER;
    l->first_set = false;
    l->nheld = 0;
    l->f_have = l->f_env = l->f_form = false;
    l->ncov[0] = l->ncov[1] = 0;
    l->field = 3;
    l->env_bin = 128;
    l->env_nb = L32_EB;
    for (int i = 0; i < 8; i++)
        l->lay_frame[i] = INT64_MIN;
    memset(&l->hb, 0, sizeof(l->hb));
    l->started = false;
    l->last_frame = INT64_MIN;
    memset(l->prev_re, 0, sizeof(l->prev_re));
    memset(l->prev_im, 0, sizeof(l->prev_im));
    memset(l->st_re, 0, sizeof(l->st_re));
    memset(l->st_im, 0, sizeof(l->st_im));
}

static void l32_free(Lbr32 *l)
{
    if (!l)
        return;
    mdct_free(&l->mdct);
    mdct_free(&l->mdct128);
    rt_free(l->level.tab);
    rt_free(l->ratio.tab);
    rt_free(l->env_start.tab);
    rt_free(l->env_cell.tab);
    rt_free(l->env_part.tab);
    rt_free(l->mono);
    rt_free(l->mono2);
    rt_free(l->hold);
    rt_free(l->acc[0]);
    rt_free(l->acc[1]);
    rt_free(l);
}

#ifdef L32_PROBE
__declspec(dllexport) int wmapro_l32_probe_qk;
#endif
static Lbr32 *l32_create(void)
{
    Lbr32 *l = rt_alloc(sizeof(*l));
    if (!l)
        return NULL;
    memset(l, 0, sizeof(*l));
    uint32_t c[128];
    uint8_t n[128];
    int nl = (int)RT_COUNTOF(wmalbr32_level), nr = (int)RT_COUNTOF(wmalbr32_ratio);
    for (int i = 0; i < nl; i++)
        c[i] = wmalbr32_level[i].code, n[i] = wmalbr32_level[i].len;
    c[nl] = WMALBR32_LEVEL_ESCAPE, n[nl] = WMALBR32_LEVEL_ESCAPE_LEN;
    bool ok = vlc_build(&l->level, 10, nl + 1, c, n);
    for (int i = 0; i < nr; i++)
        c[i] = wmalbr32_ratio[i].code, n[i] = wmalbr32_ratio[i].len;
    ok = ok && vlc_build(&l->ratio, 10, nr, c, n) && mdct_init(&l->mdct, 2 * L32_N) && mdct_init(&l->mdct128, L32_N);
    const WmaLbrRun *runs[3] = { wmalbr32_env_start, wmalbr32_env_cell, wmalbr32_env_partial };
    int nruns[3] = { (int)RT_COUNTOF(wmalbr32_env_start), (int)RT_COUNTOF(wmalbr32_env_cell),
                     (int)RT_COUNTOF(wmalbr32_env_partial) };
    Vlc *rv[3] = { &l->env_start, &l->env_cell, &l->env_part };
    for (int t = 0; ok && t < 3; t++) {
        for (int i = 0; i < nruns[t]; i++)
            c[i] = runs[t][i].code, n[i] = runs[t][i].len;
        int m = nruns[t];
        if (t == 0) // the start values' escape
            c[m] = WMALBR32_ENV_START_ESCAPE, n[m++] = WMALBR32_ENV_START_ESCAPE_LEN;
        ok = vlc_build(rv[t], 10, m, c, n);
    }
    ok = ok && (l->mono = rt_alloc(L32_FIFO * sizeof(float))) && (l->acc[0] = rt_alloc(L32_FIFO * sizeof(float)))
         && (l->acc[1] = rt_alloc(L32_FIFO * sizeof(float))) && (l->mono2 = rt_alloc(L32_FIFO * sizeof(float)))
         && (l->hold = rt_alloc(MAX_CH * 2048 * sizeof(float)));
    if (!ok) {
        l32_free(l);
        return NULL;
    }
    for (int i = 0; i < 2 * L32_N; i++)
        l->win[i] = (float)rt_sin(RT_PI * (i + 0.5) / (2 * L32_N));
    // each bin's stereo band, and its links' phases from the band's centre (bands 0-3: the centre less 4), kappa
    // 1.2 pi / 2048 a bin exactly (the fitted 0.1055 degrees left the decorrelated part 57-109 dB off Windows; exact,
    // 122-126 dB in the scratchpad's lab, 2026-11-14)
    double kappa = 1.2 * RT_PI / 2048;
#ifdef L32_PROBE
    if (wmapro_l32_probe_qk == -1) // (as before 2026-11-14)
        kappa = 0.1055 * RT_PI / 180;
#endif
    for (int k = 0; k < L32_N; k++) {
        int f = 8 * k + 4, j = 0;
        while (j < L32_BANDS - 1 && f >= l32_edges[j + 1])
            j++;
        l->band[k] = (uint8_t)j;
        l->links[k] = j < 17 ? 3 : j < 19 ? 2 : 1;
        double fc = (l32_edges[j] + l32_edges[j + 1]) / 2.0 - (j < 4 ? 4 : 0), kf = kappa * fc;

        double q[3] = { RT_PI + kf, RT_PI + kf * 4 / 3, -kf };
        for (int m = 0; m < 3; m++) {
            l->qre[m][k] = (float)rt_cos(q[m]);
            l->qim[m][k] = (float)-rt_sin(q[m]);
        }
    }
    l32_reset(l);
    return l;
}

// A 0x20c6 frame's subframes held back: the high band (the frame's own full set, in a split frame only in its last
// subframe; a subframe's own set in it; none for an envelope set alone, whose blocks carry it; else the last full
// set, though none in a split frame with sets of its subframes), then each one's IMDCT and overlap, in order
static void l32_flush(WmaProDecoder *d)
{
    Lbr32 *l = d->l32;
    int F = d->frame_len;
    const L32Hb *use = l->f_have ? &l->f_hb : &l->hb;
    bool fill = !(l->f_env && !l->f_have);
    if (l->nheld) // (the last full set filling a frame without one covers nothing)
        l32_cover(l, (int64_t)d->frames, l->f_have && !l->f_hb.off, l->held[l->nheld - 1].off, l->held[l->nheld - 1].n);
    for (int s = 0; s < l->nheld; s++) {
        const L32Held *h = &l->held[s];
        for (int i = 0; i < h->nidx; i++) {
            Chan *ch = &d->ch[h->idx[i]];
            memcpy(ch->coef, l->hold + (size_t)h->idx[i] * 2048 + h->off, (size_t)h->n * sizeof(float));
            bool own = l->sub_has[s] && s < l->nheld - 1; // a subframe's own set
            // the full set: a whole frame's, a split frame's last subframe; with neither set nor envelope, the last
            // full set, but not in a split frame with sets of its subframes (music 2026-11-13: [1024, 1024] frames
            // with a first subframe's set, their last subframe empty above the core; filled it was 10-20 dB off)
            bool other = fill && (l->f_have ? h->n == F || s == l->nheld - 1 : !l->first_set);
#ifdef L32_PROBE
            if (wmapro_l32_probe_lastsub == -1) // (as before: the last subframe of those the last full set)
                other = fill && (l->f_have || l->first_set ? h->n == F || s == l->nheld - 1 : true);
#endif
#ifdef L32_PROBE
            l32_probe_frame = (int64_t)d->frames * 64 + s * 4 + i;
#endif
            if (h->idx[i] != d->lfe && h->active[i] && h->any && (own || other))
                l32_fill(ch->coef, h->n, h->start[i], own ? &l->sub_hb[s] : use, F);
#ifdef WMAPRO_TEST
            if (wmapro_test_coefs)
                wmapro_test_coefs((int)d->frames, h->idx[i], h->off, h->n, ch->coef);
#endif
#ifdef L32_PROBE
            if (wmapro_l32_probe_cbuf && wmapro_l32_probe_cn < wmapro_l32_probe_ccap && h->n == F) {
                float *q = wmapro_l32_probe_cbuf + (size_t)2050 * wmapro_l32_probe_cn++;
                q[0] = (float)d->frames, q[1] = (float)(h->idx[i] * 64 + s);
                memcpy(q + 2, ch->coef, (size_t)F * sizeof(float));
            }
#endif
            mdct_inverse(&d->mdct[h->k], ch->coef, d->time);
            overlap(d, ch, h->k, F / 2 + h->off - h->n / 2);
        }
    }
    l->nheld = 0;
    if (l->f_have)
        l->hb = l->f_hb;
    l->f_have = l->f_env = l->f_form = false;
}

static bool subframe(WmaProDecoder *d, Bits *b)
{
    int F = d->frame_len, C = d->channels, off = F, n = 0, idx[MAX_CH], nidx = 0;
    for (int c = 0; c < C; c++)
        if (d->ch[c].done < off) {
            off = d->ch[c].done;
            n = d->ch[c].sub_len[d->ch[c].cur];
        }
    for (int c = 0; c < C; c++)
        if (d->ch[c].done == off && d->ch[c].cur < d->ch[c].nsub && d->ch[c].sub_len[d->ch[c].cur] == n)
            idx[nidx++] = c;
    if (!nidx)
        return false;
    int k = ilog2((unsigned)(F / n)), nb = d->nbands[k];
    size_t ext_at = 0, ext_len = 0;
    if (get(b, 1)) { // extended header: fill bits
        int fill = (int)get(b, 2);
        if (!fill) {
            int w = (int)get(b, 4);
            fill = (int)get_long(b, w) + 1;
        }
        ext_at = b->pos;
        ext_len = (size_t)fill;
        b->pos += (size_t)fill;
    }
    if (get(b, 1) || !transforms(d, b, idx, nidx, nb))
        return false;
    bool any = false;
    for (int i = 0; i < nidx; i++)
        any |= d->ch[idx[i]].transmit = get(b, 1);
    int nvec[MAX_CH];
    bool counts = false;
    if (any) {
        counts = get(b, 1);
        int nbits = ilog2((unsigned)((n + 3) / 4)) + 1;
        for (int i = 0; i < nidx; i++)
            nvec[i] = counts ? (int)get(b, nbits) << 2 : n;
        int q = 90 * d->bits >> 4, step = (int)get(b, 6);
        step = step >= 32 ? step - 64 : step;
        q += step;
        if (step == -32 || step == 31) {
            int extra = 0, s5;
            do {
                s5 = (int)get(b, 5);
                extra += s5;
            } while (s5 == 31 && b->pos <= b->bits);
            q += step == 31 ? extra : -extra;
        }
        for (int i = 0; i < nidx; i++)
            d->ch[idx[i]].quant = q;
        if (nidx > 1) {
            int w = (int)get(b, 3);
            for (int i = 0; i < nidx; i++)
                if (get(b, 1))
                    d->ch[idx[i]].quant += w ? (int)get(b, w) + 1 : 1;
        }
        for (int i = 0; i < nidx; i++)
            if (!scale_factors(d, b, &d->ch[idx[i]], k))
                return false;
        for (int i = 0; i < nidx; i++) {
            Chan *ch = &d->ch[idx[i]];
            if (ch->transmit && !coefficients(d, b, ch, n, RT_MIN(nvec[i], n), counts))
                return false;
        }
    }
    if (b->pos > b->bits)
        return false;
    // the groups' matrices on the levels
    for (int i = 0; i < nidx; i++)
        if (!d->ch[idx[i]].transmit)
            memset(d->ch[idx[i]].coef, 0, (size_t)n * sizeof(float));
#ifdef WMAPRO_TEST
    if (wmapro_test_levels)
        for (int i = 0; i < nidx; i++)
            wmapro_test_levels((int)d->frames, idx[i], off, n, d->ch[idx[i]].coef);
#endif
    // the extension starts above a channel's core: its last coefficient, or if it has a transform the last of any in its
    // group. A channel with nothing, not even from its group, has no part in the extension.
    int start[MAX_CH];
    bool active[MAX_CH];
    if ((d->lbr && ext_len) || d->lbr32) {
        int top[MAX_CH];
        bool on[MAX_CH] = { false };
        for (int i = 0; i < nidx; i++) {
            const float *co = d->ch[idx[i]].coef;
            int t = n;
            while (t > 0 && co[t - 1] == 0)
                t--;
            top[idx[i]] = t;
            on[idx[i]] = d->ch[idx[i]].transmit;
        }
        for (int g = 0; g < d->ngroups; g++) {
            Group *gr = &d->group[g];
            if (!gr->kind)
                continue;
            int m = 0;
            bool any_on = false;
            for (int r = 0; r < gr->n; r++) {
                m = RT_MAX(m, top[gr->ch[r]]);
                any_on |= d->ch[gr->ch[r]].transmit;
            }
            for (int r = 0; r < gr->n; r++) {
                top[gr->ch[r]] = m;
                on[gr->ch[r]] |= any_on;
            }
        }
        for (int i = 0; i < nidx; i++) {
            start[i] = top[idx[i]];
            active[i] = on[idx[i]];
        }
    }
    for (int g = 0; g < d->ngroups; g++) {
        Group *gr = &d->group[g];
        if (!gr->kind)
            continue;
        int m = gr->n;
        for (int j = 0; j < nb; j++) {
            int a = d->band[k][j], z = RT_MIN(d->band[k][j + 1], n);
            if (gr->band[j]) {
                for (int t = a; t < z; t++) {
                    float in[MAX_CH];
                    for (int r = 0; r < m; r++)
                        in[r] = d->ch[gr->ch[r]].coef[t];
                    for (int r = 0; r < m; r++) {
                        float sum = 0;
                        for (int q = 0; q < m; q++)
                            sum += gr->m[r * m + q] * in[q];
                        d->ch[gr->ch[r]].coef[t] = sum;
                    }
                }
            } else if (C == 2) {
                for (int r = 0; r < m; r++)
                    for (int t = a; t < z; t++)
                        d->ch[gr->ch[r]].coef[t] *= 181.0f / 128;
            }
        }
    }
    // per channel: scale, IMDCT, window
    double norm = 1.0 / (n / 2) / (double)(1u << (d->bits - 1));
    for (int i = 0; i < nidx; i++) {
        Chan *ch = &d->ch[idx[i]];
        if (idx[i] == d->lfe) // the LFE keeps only its lowest bins
            memset(ch->coef + d->lfe_cut[k], 0, (size_t)(n - d->lfe_cut[k]) * sizeof(float));
        if (any) { // every channel of the subframe, transmitting or not: its group may have filled it
            for (int j = 0; j < nb; j++) {
                int a = d->band[k][j], z = RT_MIN(d->band[k][j + 1], n);
                int e = ch->quant - (ch->max_sf - ch->sf[j]) * ch->sf_step;
                float q = (float)(rt_exp2(e * 0.16609640474436813) * norm); // 10^(e/20)
                for (int t = a; t < z; t++)
                    ch->coef[t] *= q;
            }
        }
    }
    if (d->lbr32) { // 0x20c6: the frame's headers; the high band above the core, in every channel (they're the mono)
        Lbr32 *l = d->l32;
        bool first = d->ch[idx[0]].cur == 0, last = d->ch[idx[0]].done + n == F, have = false, env = false;
        L32Hb hb;
        if (first) {
            l->nheld = 0;
            memset(l->sub_has, 0, sizeof(l->sub_has));
        }
        if (first)
            l->ext_seen = false;
        if (ext_len) {
            Bits e = { b->p, ext_at + ext_len, ext_at };
#ifdef L32_PROBE
            l32_probe_any = any, l32_probe_top = start[0];
#endif
            l->hdr_n = n, l->hdr_top = any ? start[0] : 0, l->settings_only = false;
            l32_ext(d, &e, first, last, off, n, any, &hb, &have, &env);
            l->ext_seen = !l->settings_only;
        }
        if (last) {
            l->f_have = have, l->f_env = env;
            if (have)
                l->f_hb = hb;
            if (have)
                l->kind_this = n == F || l->first_set ? L32_K_FULL : L32_K_SPLITFULL;
            else if (l->first_set)
                l->kind_this = L32_K_FIRST;
        }
        // held back until the frame's last header says its high band (l32_flush)
        if (l->nheld < MAX_SUB) {
            L32Held *h = &l->held[l->nheld++];
            h->n = n, h->k = k, h->off = off, h->nidx = nidx, h->any = any;
            for (int i = 0; i < nidx; i++) {
                Chan *ch = &d->ch[idx[i]];
                h->idx[i] = idx[i], h->start[i] = start[i], h->active[i] = active[i];
                memcpy(l->hold + (size_t)idx[i] * 2048 + off, ch->coef, (size_t)n * sizeof(float));
                ch->done += n;
                ch->cur++;
            }
            return true;
        }
    }
    if (d->lbr && ext_len) { // the extension, in the output channels
        Bits e = { b->p, ext_at + ext_len, ext_at };
        int bands = 0, edge[MAX_CH][LBR_MAX_BANDS + 1];
        if (lbr_read(d, &e, nidx, k, active, start, &bands, edge))
            for (int i = 0; i < nidx; i++) {
                Chan *ch = &d->ch[idx[i]];
                if (idx[i] != d->lfe && active[i]) {
                    if (!any)
                        memset(ch->coef, 0, (size_t)n * sizeof(float));
                    lbr_fill(ch->coef, d->lbr_band[i], bands, edge[i], norm);
                }
            }
    }
    for (int i = 0; i < nidx; i++) {
        Chan *ch = &d->ch[idx[i]];
#ifdef WMAPRO_TEST
        if (wmapro_test_coefs)
            wmapro_test_coefs((int)d->frames, idx[i], off, n, ch->coef);
#endif
        mdct_inverse(&d->mdct[k], ch->coef, d->time);
        overlap(d, ch, k, F / 2 + off - n / 2);
        ch->done += n;
        ch->cur++;
    }
    return true;
}

// Decodes a frame (its bits after the length field: `len` in all, the field
// included); writes its output to out (interleaved) and returns the samples
// per channel, or -1 if it is damaged.
static int frame(WmaProDecoder *d, const uint8_t *p, size_t len, float *out)
{
    int F = d->frame_len, C = d->channels;
    Bits bb = { p, len, (size_t)d->len_bits }, *b = &bb;
    int skip0 = 0, skip1 = 0;
    bool ok = tile(d, b);
    if (ok && d->lbr32)
        l32_layout(d);
    // the post-processing matrix: on this frame's output, 4 signed bits an entry (row by row), -v / 8
    float pp[MAX_CH * MAX_CH];
    bool post = false;
    if (ok && C > 1 && get(b, 1) && get(b, 1)) {
        post = true;
        for (int i = 0; i < C * C; i++) {
            int v = (int)get(b, 4);
            pp[i] = (float)-(v >= 8 ? v - 16 : v) / 8;
        }
    }
    if (ok && d->drc)
        get(b, 8);
    if (ok && get(b, 1)) {
        int w = ilog2((unsigned)(2 * F));
        if (get(b, 1))
            skip0 = (int)get(b, w);
        if (get(b, 1))
            skip1 = (int)get(b, w);
    }
    for (int c = 0; ok && c < C; c++) {
        d->ch[c].cur = d->ch[c].done = 0;
        d->ch[c].reuse = false;
    }
    while (ok) {
        bool all = true;
        for (int c = 0; c < C; c++)
            all &= d->ch[c].done >= F;
        if (all)
            break;
        ok = subframe(d, b);
    }
    if (d->lbr32) {
        if (ok)
            l32_flush(d);
        d->l32->nheld = 0;
    }
    while (ok && b->pos + 1 < len && !get(b, 1)) // padding zeros, then a 1, then the last bit
        ;
    ok = ok && b->pos + 1 == len && (d->frame[(len - 2) >> 3] >> (7 - ((len - 2) & 7)) & 1);
    int longest = 0;
    for (int c = 0; ok && c < C; c++)
        longest = RT_MAX(longest, d->ch[c].sub_len[d->ch[c].nsub - 1]);
    int from = d->emitted_from, to = ok ? F + F / 2 - longest / 2 : F;
    if (!ok) { // silence for the frame, and no overlap into the next
        for (int c = 0; c < C; c++) {
            memset(d->ch[c].out, 0, 2 * (size_t)F * sizeof(float));
            memset(d->ch[c].tail, 0, (size_t)F * sizeof(float));
            d->ch[c].tail_pos = F; // a frame-long block before the next frame (0 once shifted)
            d->ch[c].tail_len = F;
        }
    }
    if (d->lbr32)
        l32_frame_done(d);
    int count = to - from;
    if (count < 0)
        count = 0;
    int first = from, total = count;
    if (d->drop_next) {
        total = 0;
        d->drop_next = false;
    }
    // the skips: from the start of this frame's output, from its end. The stream's output starts no earlier than
    // where its first blocks' rising slopes end (the frame's start plus half the longest first subframe).
    int want = RT_MAX(skip0, d->skip_start);
    if (d->at_start && ok) {
        int first_len = 0;
        for (int c = 0; c < C; c++)
            first_len = RT_MAX(first_len, d->ch[c].sub_len[0]);
        want = RT_MAX(want, F / 2 + first_len / 2 - from);
    }
    d->at_start = false;
    int s0 = RT_MIN(want, total);
    d->skip_start = want - s0;
    int s1 = RT_MIN(skip1, total - s0);
    int emit = total - s0 - s1;
    for (int c = 0; c < C; c++)
        for (int i = 0; i < emit; i++)
            out[(size_t)i * C + c] = d->ch[c].out[first + s0 + i];
    // post-processing: this frame's matrix, or after a frame that had one, from that one to this across the frame's
    // output (before the skips trim it)
    for (int i = 0; post && i < emit; i++) {
        float in[MAX_CH], *o = out + (size_t)i * C, w = d->pp_have ? (float)(s0 + i) / (float)count : 1;
        for (int c = 0; c < C; c++)
            in[c] = o[c];
        for (int r = 0; r < C; r++) {
            float sum = 0;
            for (int c = 0; c < C; c++) {
                float m = d->pp_have ? d->pp_prev[r * C + c] + (pp[r * C + c] - d->pp_prev[r * C + c]) * w : pp[r * C + c];
                sum += m * in[c];
            }
            o[r] = sum;
        }
    }
    d->pp_have = ok && post;
    if (d->pp_have)
        memcpy(d->pp_prev, pp, (size_t)(C * C) * sizeof(float));
    d->ret_end = d->frames * F + first + s0 + emit;
    if (d->lbr32) { // the mono (either channel) through the stereo synthesis, which runs some slots behind
        emit = l32_stereo_out(d, d->ch[0].out + first + s0, emit, d->ret_end - F, out, F + F / 2);
        d->ret_end = F + d->l32->out_t;
    }
    // to the next frame's coordinates
    for (int c = 0; c < C; c++) {
        memmove(d->ch[c].out, d->ch[c].out + F, (size_t)F * sizeof(float));
        memset(d->ch[c].out + F, 0, (size_t)F * sizeof(float));
        d->ch[c].tail_pos -= F;
    }
    d->emitted_from = to - F;
    d->frames++;
    return ok ? emit : -emit - 1;
}

// ---------------------------------------------------------------------------
// Packets

// Copies a frame of `n` bits starting at bit `at` of the packet to the frame buffer, from its bit `to`.
static void take_bits(WmaProDecoder *d, size_t at, size_t n, size_t to)
{
    const uint8_t *pk = d->pkt;
    if (!(to & 7) && n >= 8) { // whole bytes at a time
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            size_t a = at + i;
            uint32_t v = (uint32_t)pk[a >> 3] << 8 | pk[(a >> 3) + 1];
            d->frame[(to + i) >> 3] = (uint8_t)(v >> (8 - (a & 7)));
        }
        at += i, to += i, n -= i;
    }
    for (size_t i = 0; i < n; i++) {
        size_t a = at + i, t = to + i;
        uint8_t bit = (uint8_t)(pk[a >> 3] >> (7 - (a & 7)) & 1);
        if (!(t & 7))
            d->frame[t >> 3] = 0;
        d->frame[t >> 3] |= (uint8_t)(bit << (7 - (t & 7)));
    }
    memset(d->frame + (to + n + 7) / 8, 0, PAD);
    if ((to + n) & 7)
        d->frame[(to + n) >> 3] &= (uint8_t)(0xff00 >> ((to + n) & 7));
}

void wmapro_packet(WmaProDecoder *d, const uint8_t *data, size_t size)
{
    d->pkt_state = 0;
    if (size < (size_t)d->block_align)
        return;
    memcpy(d->pkt, data, (size_t)d->block_align);
    memset(d->pkt + d->block_align, 0, PAD);
    Bits b = { d->pkt, (size_t)d->block_align * 8, 0 };
    int seq = (int)get(&b, 4);
    get(&b, 2);
    d->pkt_prev = get(&b, d->len_bits);
    d->pkt_pos = b.pos;
    if (d->last_seq >= 0 && seq != ((d->last_seq + 1) & 15))
        d->have_partial = false; // a packet missing: the frame begun before is lost
    d->last_seq = seq;
    d->pkt_state = d->have_partial ? 1 : 2;
    if (!d->have_partial)
        d->pkt_pos += d->pkt_prev;
}

int wmapro_frame(WmaProDecoder *d, float *out, bool *damaged)
{
    *damaged = false;
    int L = d->len_bits, C = d->channels;
    size_t nbits = (size_t)d->block_align * 8;
    while (d->pkt_state) {
        size_t flen;
        if (d->pkt_state == 1) { // finish the frame begun in the packet before
            d->pkt_state = 2;
            d->have_partial = false;
            // (Windows' encoder ends a stream with a count past the packet's end: as much as there is)
            size_t prev = RT_MIN(d->pkt_prev, nbits - d->pkt_pos);
            size_t room = ((size_t)1 << L) - d->frame_have;
            take_bits(d, d->pkt_pos, RT_MIN(prev, room), d->frame_have);
            d->pkt_pos += prev;
            if (d->pkt_pos >= nbits)
                d->pkt_state = 3; // nothing begins in this packet
            size_t have = d->frame_have + RT_MIN(prev, room);
            Bits fb = { d->frame, have, 0 };
            flen = have >= (size_t)L ? get(&fb, L) : 0;
            // the frame's own length decides (the count can say more: past the packet's end at the stream's end,
            // and in frames of the subframe mode not worked out). But a length of a whole packet means the frame
            // is that or longer: Windows' encoder writes no more there, and the count goes on to the frame's end.
            if (flen == nbits && have > flen) {
                flen = have;
                if (d->pkt_state == 3 && prev < room) { // and it goes on into the next packet
                    d->frame_have = have;
                    d->have_partial = true;
                    d->pkt_state = 0;
                    return -1;
                }
            }
            if (flen < (size_t)L || flen > have) {
                *damaged = true; // too short: a packet lost or damaged
                if (d->pkt_state == 3)
                    d->pkt_state = 0;
                continue;
            }
        } else { // a frame that begins here
            size_t left = nbits - d->pkt_pos;
            if (!left) {
                d->pkt_state = 0;
                return -1;
            }
            flen = 0;
            if (left >= (size_t)L) {
                Bits pb = { d->pkt, nbits, d->pkt_pos };
                flen = peek(&pb, L);
                if (!flen) { // padding
                    d->pkt_state = 0;
                    return -1;
                }
            }
            if (left < (size_t)L || flen > left) { // continues in the next packet
                take_bits(d, d->pkt_pos, left, 0);
                d->frame_have = left;
                d->have_partial = true;
                d->pkt_state = 0;
                return -1;
            }
            take_bits(d, d->pkt_pos, flen, 0);
            d->pkt_pos += flen;
            if (!(d->frame[(flen - 1) >> 3] >> (7 - ((flen - 1) & 7)) & 1))
                d->pkt_state = 3; // the last frame that begins in this packet
        }
        int n = frame(d, d->frame, flen, out);
        if (n < 0) {
            *damaged = true;
            n = -n - 1;
            memset(out, 0, (size_t)n * (size_t)C * sizeof(float));
        }
        if (d->pkt_state == 3)
            d->pkt_state = 0;
        return n;
    }
    return -1;
}

void wmapro_reset(WmaProDecoder *d, int64_t frame)
{
    d->pp_have = false;
    d->at_start = false;
    d->frames = frame;
    d->ret_end = frame * d->frame_len;
    d->have_partial = false;
    d->pkt_state = 0;
    d->last_seq = -1;
    d->drop_next = true;
    d->skip_start = 0;
    for (int c = 0; c < d->channels; c++) {
        memset(d->ch[c].out, 0, 2 * (size_t)d->frame_len * sizeof(float));
        memset(d->ch[c].tail, 0, (size_t)d->frame_len * sizeof(float));
        d->ch[c].tail_pos = 0; // a silent frame-long block before the first frame
        d->ch[c].tail_len = d->frame_len;
    }
    d->emitted_from = 0;
    if (d->l32)
        l32_reset(d->l32);
}

int wmapro_frame_len(const WmaProDecoder *d)
{
    return d->frame_len;
}

int wmapro_max_samples(const WmaProDecoder *d)
{
    return d->frame_len + d->frame_len / 2;
}

int wmapro_preroll_frames(const WmaProDecoder *d)
{
    // the 32 kHz scheme's stereo is sent as changes from frame to frame between key frames (every tenth)
    return d->lbr32 ? 12 : 2;
}

int64_t wmapro_position(const WmaProDecoder *d)
{
    return d->ret_end;
}

int wmapro_frames_begun(const WmaProDecoder *d, const uint8_t *data, size_t size)
{
    if (size < (size_t)d->block_align)
        return 0;
    int L = d->len_bits, n = 0;
    size_t nbits = (size_t)d->block_align * 8;
    Bits b = { data, nbits, 4 + 2 };
    size_t prev = 0;
    for (int i = 0; i < L; i++) { // bit by bit: the packet isn't padded
        size_t at = b.pos++;
        prev = prev << 1 | (data[at >> 3] >> (7 - (at & 7)) & 1);
    }
    size_t pos = b.pos + prev;
    while (pos + (size_t)L <= nbits) {
        size_t len = 0;
        for (int i = 0; i < L; i++)
            len = len << 1 | (data[(pos + i) >> 3] >> (7 - ((pos + i) & 7)) & 1);
        if (!len)
            break;
        n++;
        if (pos + len > nbits || !(data[(pos + len - 1) >> 3] >> (7 - ((pos + len - 1) & 7)) & 1))
            break;
        pos += len;
    }
    return n;
}

void wmapro_destroy(WmaProDecoder *d)
{
    if (!d)
        return;
    rt_free(d->coef[0].tab);
    rt_free(d->coef[1].tab);
    rt_free(d->sf.tab);
    rt_free(d->sfrl.tab);
    rt_free(d->vec4.tab);
    rt_free(d->vec2.tab);
    rt_free(d->vec1.tab);
    rt_free(d->lbr_first.tab);
    rt_free(d->lbr_delta.tab);
    l32_free(d->l32);
    for (int k = 0; k < MAX_SIZES; k++) {
        mdct_free(&d->mdct[k]);
        rt_free(d->slope[k]);
    }
    for (int c = 0; c < MAX_CH; c++) {
        rt_free(d->ch[c].coef);
        rt_free(d->ch[c].out);
        rt_free(d->ch[c].tail);
    }
    rt_free(d->time);
    rt_free(d->frame);
    rt_free(d->pkt);
    rt_free(d);
}

WmaProDecoder *wmapro_create(const WmaProFormat *f, char *err, size_t errcap)
{
    if (f->channels < 1 || f->channels > MAX_CH || f->rate < 8000 || f->rate > 192000 || f->block_align <= 0
        || f->block_align > (1 << 20) || f->extra_size < 18) {
        rt_snprintf(err, errcap, "WMA Pro with %d channels at %d Hz, block %d, %d bytes of codec data", f->channels,
                    f->rate, f->block_align, f->extra_size);
        return NULL;
    }
    const uint8_t *e = f->extra;
    int bits = e[0] | e[1] << 8, flags = e[14] | e[15] << 8, adv = e[16] | e[17] << 8;
    bool lbr = adv == 0xc042 && f->channels == 2 && bits == 16 && (f->rate == 44100 || f->rate == 48000);
    bool lbr32 = adv == 0x20c6 && f->channels == 2 && bits == 16 && f->rate == 32000;
    if (adv && !lbr && !lbr32) {
        rt_snprintf(err, errcap, "WMA 10 Pro low bit rate mode (0x%04x, %d Hz)", adv, f->rate);
        return NULL;
    }
    if (bits != 16 && bits != 24) {
        rt_snprintf(err, errcap, "WMA Pro with %d-bit samples", bits);
        return NULL;
    }
    WmaProDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    d->rate = f->rate;
    d->channels = f->channels;
    d->bits = bits;
    d->block_align = f->block_align;
    d->lbr = lbr;
    d->lbr32 = lbr32;
    d->l32 = NULL;
    d->lbr_top = -1;
    d->lbr_tops = f->rate == 44100 ? lbr_tops_44100 : lbr_tops_48000;
    int r = f->rate;
    int fb = r <= 16000 ? 9 : r <= 22050 ? 10 : r <= 48000 ? 11 : r <= 96000 ? 12 : 13;
    fb += (flags & 6) == 2 ? 1 : (flags & 6) == 4 ? -1 : (flags & 6) == 6 ? -2 : 0;
    d->frame_bits = fb;
    d->frame_len = 1 << fb;
    d->len_bits = ilog2((unsigned)f->block_align) + 4;
    d->drc = flags & 0x80;
    int lmax = (flags & 0x38) >> 3;
    if (!(flags & 0x40) || lmax >= MAX_SIZES) {
        rt_snprintf(err, errcap, "WMA Pro with encode options 0x%04x", flags);
        rt_free(d);
        return NULL;
    }
    d->nsizes = lmax + 1;
    d->min_sub = d->frame_len >> lmax;
    d->max_len_bit = lmax == 2 || lmax == 4;
    d->sub_len_bits = lmax ? ilog2((unsigned)lmax) + 1 : 0;
    // bands: critical frequencies to bins, + 2, down to a multiple of 4
    for (int k = 0; k < d->nsizes; k++) {
        int n = d->frame_len >> k, nb = 0;
        d->band[k][0] = 0;
        for (size_t i = 0; i < RT_COUNTOF(critical_hz) && nb < MAX_BANDS; i++) {
            int o = (int)(((int64_t)n * 2 * critical_hz[i] / r + 2) & ~3);
            if (o > d->band[k][nb])
                d->band[k][++nb] = o;
            if (o >= n)
                break;
        }
        d->band[k][nb] = n;
        d->nbands[k] = nb;
    }
    for (int k = 0; k < d->nsizes; k++)
        for (int x = 0; x < d->nsizes; x++)
            for (int i = 0; i < d->nbands[k]; i++) {
                int mid = ((d->band[k][i] + d->band[k][i + 1] - 1) << k) >> 1, v = 0;
                while (v + 1 < d->nbands[x] && (d->band[x][v + 1] << x) < mid)
                    v++;
                d->sf_map[k][x][i] = (uint8_t)v;
            }
    // the LFE: where the channel mask has 0x8, counted among its lowest four bits; its cutoff near 440 Hz
    int mask = (int)(e[2] | e[3] << 8 | e[4] << 16 | (uint32_t)e[5] << 24);
    d->lfe = -1;
    if (mask & 8) {
        d->lfe = 0;
        for (int m = 1; m < 8; m <<= 1)
            d->lfe += (mask & m) != 0;
    }
    for (int k = 0; k < d->nsizes; k++) {
        int n = d->frame_len >> k, cut = (int)((440LL * n + 3LL * (r >> 1) - 1) / r);
        d->lfe_cut[k] = RT_CLAMP(cut, 4, n);
    }
    static const uint32_t first_escape[] = { WMALBR_FIRST_ESCAPE }, delta_escape[] = { WMALBR_DELTA_UP, WMALBR_DELTA_DOWN };
    static const uint8_t first_escape_len[] = { WMALBR_FIRST_ESCAPE_LEN }, delta_escape_len[] = { WMALBR_DELTA_UP_LEN, WMALBR_DELTA_DOWN_LEN };
    d->coef_tab[0] = wmapro_coef0;
    d->coef_tab[1] = wmapro_coef1;
    bool ok = vlc_rl(&d->coef[0], wmapro_coef0, (int)RT_COUNTOF(wmapro_coef0)) &&
              vlc_rl(&d->coef[1], wmapro_coef1, (int)RT_COUNTOF(wmapro_coef1)) &&
              vlc_val(&d->sf, wmapro_sf, (int)RT_COUNTOF(wmapro_sf)) &&
              vlc_rl(&d->sfrl, wmapro_sfrl, (int)RT_COUNTOF(wmapro_sfrl)) &&
              vlc_val(&d->vec4, wmapro_vec4, (int)RT_COUNTOF(wmapro_vec4)) &&
              vlc_val(&d->vec2, wmapro_vec2, (int)RT_COUNTOF(wmapro_vec2)) &&
              vlc_val(&d->vec1, wmapro_vec1, (int)RT_COUNTOF(wmapro_vec1));
    ok = ok && (!lbr32 || (d->l32 = l32_create()));
    ok = ok && (!lbr || (lbr_vlc(&d->lbr_first, wmalbr_first, (int)RT_COUNTOF(wmalbr_first), 1, first_escape, first_escape_len) &&
                         lbr_vlc(&d->lbr_delta, wmalbr_delta, (int)RT_COUNTOF(wmalbr_delta), 2, delta_escape, delta_escape_len)));
    for (int k = 0; ok && k < d->nsizes; k++) {
        int n = d->frame_len >> k;
        ok = mdct_init(&d->mdct[k], 2 * n) && (d->slope[k] = rt_alloc((size_t)n * sizeof(float)));
        for (int i = 0; ok && i < n; i++)
            d->slope[k][i] = (float)rt_sin(RT_PI * (i + 0.5) / (2 * n));
    }
    int F = d->frame_len;
    ok = ok && (d->time = rt_alloc(2 * (size_t)F * sizeof(float)));
    for (int c = 0; ok && c < d->channels; c++)
        ok = (d->ch[c].coef = rt_alloc((size_t)F * sizeof(float))) && (d->ch[c].out = rt_alloc(2 * (size_t)F * sizeof(float)))
             && (d->ch[c].tail = rt_alloc((size_t)F * sizeof(float)));
    // a frame being put together (up to the length field's range) and a padded copy of the packet
    ok = ok && (d->frame = rt_alloc(((size_t)1 << d->len_bits) / 8 + 2 * PAD))
         && (d->pkt = rt_alloc((size_t)f->block_align + 2 * PAD));
    if (!ok) {
        rt_snprintf(err, errcap, "out of memory");
        wmapro_destroy(d);
        return NULL;
    }
    wmapro_reset(d, 0);
    d->drop_next = false; // the stream's start: its output starts after the first blocks' slopes instead
    d->at_start = true;
    return d;
}
