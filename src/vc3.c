// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc3.c - VC-3 (DNxHD, DNxHR) decoding, from SMPTE ST 2019-1:2026 (clause numbers below are its). A coding unit is a
// header (9.3), rows of compressed macroblocks each starting at a 4-byte boundary that the header's scanline indices
// point at (9.3.13), and an end-of-frame signature. A macroblock is a 12-bit header holding its quantization scale
// (9.4.1.2) and its 8x8 blocks' codes: a DC difference from the block before of the same component (10.3.5), AC
// amplitudes with zero runs (10.3.6, Annex A), and an end of block. Coefficients are scaled back (10.3.8), limited to
// the quantization range's (10.3.9.1), turned into samples by the inverse DCT in doubles, as the reference decoder
// does (RP 2019-2 6.3.2), and moved up by half the range (10.3.10). 4:4:4 macroblocks may hold Y, Cb, Cr to be made
// R, G, B (ACF, 9.4.1.2); 1270's alpha may be coded losslessly, as raw samples or differences in runs (10.4).
#include "vc3.h"
#include "vc3_tables.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

#define PADDING 64 // zero bytes after a coding unit, so the bit reader can look ahead
#ifdef VC3_TEST
int16_t *vc3_test_dct;
uint8_t *vc3_test_acf; // each macroblock's ACF (1 converted, 2 left as Y, Cb, Cr: vc3_test_noacf)
int vc3_test_noacf;
#endif

// ---------------------------------------------------------------------------
// Bits: big-endian, the first bit the most significant (9.4.1.2, figure 30)

typedef struct Br {
    const uint8_t *buf;
    size_t pos, end; // bit positions; reading past end means the row's bits ran out
} Br;

static inline uint32_t br_peek(const Br *b, int n) // n <= 32
{
    uint64_t v;
    memcpy(&v, b->buf + (b->pos >> 3), 8);
    v = __builtin_bswap64(v) << (b->pos & 7);
    return (uint32_t)(v >> (64 - n));
}

static inline uint32_t br_get(Br *b, int n)
{
    if (!n)
        return 0;
    uint32_t v = br_peek(b, n);
    b->pos += (size_t)n;
    return v;
}

// ---------------------------------------------------------------------------
// Variable-length codes: a table indexed by the first `bits` bits whose entries are a value (value << 8 | length;
// length 0: no such code) or, for longer codes, a second-level table (offset << 8 | 0x40 | its bits).

typedef struct Vlc {
    int32_t *tab;
    int bits;
} Vlc;

#define VLC_BAD (-1)

static bool vlc_build(Vlc *v, const Vc3Code *codes, int n, int bits)
{
    int sub_bits[1024] = { 0 }, offset[1024];
    for (int i = 0; i < n; i++)
        if (codes[i].len > bits) {
            int prefix = codes[i].code >> (codes[i].len - bits);
            sub_bits[prefix] = RT_MAX(sub_bits[prefix], codes[i].len - bits);
        }
    int total = 1 << bits;
    for (int p = 0; p < (1 << bits); p++) {
        offset[p] = total;
        if (sub_bits[p])
            total += 1 << sub_bits[p];
    }
    v->tab = rt_alloc((size_t)total * sizeof(int32_t));
    if (!v->tab)
        return false;
    memset(v->tab, 0, (size_t)total * sizeof(int32_t));
    v->bits = bits;
    for (int p = 0; p < (1 << bits); p++)
        if (sub_bits[p])
            v->tab[p] = offset[p] << 8 | 0x40 | sub_bits[p];
    for (int i = 0; i < n; i++) {
        uint32_t c = codes[i].code;
        int len = codes[i].len;
        if (len <= bits) {
            int32_t e = (int32_t)codes[i].value << 8 | len;
            for (uint32_t k = 0; k < (1u << (bits - len)); k++)
                v->tab[(c << (bits - len)) | k] = e;
        } else {
            int prefix = (int)(c >> (len - bits)), sb = sub_bits[prefix], rest = len - bits;
            uint32_t low = c & ((1u << rest) - 1);
            int32_t e = (int32_t)codes[i].value << 8 | rest;
            for (uint32_t k = 0; k < (1u << (sb - rest)); k++)
                v->tab[offset[prefix] + ((low << (sb - rest)) | k)] = e;
        }
    }
    return true;
}

static inline int vlc_read(Br *b, const Vlc *v)
{
    int32_t e = v->tab[br_peek(b, v->bits)];
    if (e & 0x40) {
        b->pos += (size_t)v->bits;
        e = v->tab[(e >> 8) + (int32_t)br_peek(b, e & 31)];
    }
    if (!(e & 31))
        return VLC_BAD;
    b->pos += (size_t)(e & 31);
    return e >> 8;
}

// ---------------------------------------------------------------------------
// Compression IDs (Annex C): the code tables (Annex E's sets), the weights (Annex D), the inverse quantization's p
// (10.3.8), the HD profile's coding unit size and raster (table C.1: samples per line and active lines of a
// coding unit, a field's for 1241 to 1244; 0 for the HR profile, whose units say their own), and the HR profile's
// reference frame size C0 (table C.2, for 8160 macroblocks)

typedef struct Cid {
    uint16_t cid;
    uint8_t set, weights, p;
    uint8_t bits; // QRID's depth where the header doesn't say (HD profile)
    uint32_t unit;
    uint16_t spl, alpf;
    uint32_t c0;
} Cid;

static const Cid cids[] = {
    { 1235, 0, 0, 8, 10, 917504, 1920, 1080, 0 },  { 1237, 1, 1, 32, 8, 606208, 1920, 1080, 0 },
    { 1238, 2, 2, 32, 8, 917504, 1920, 1080, 0 },  { 1241, 0, 3, 8, 10, 458752, 1920, 540, 0 },
    { 1242, 1, 4, 32, 8, 303104, 1920, 540, 0 },   { 1243, 2, 5, 32, 8, 458752, 1920, 540, 0 },
    { 1244, 1, 6, 32, 8, 303104, 1440, 540, 0 },   { 1250, 3, 7, 8, 10, 458752, 1280, 720, 0 },
    { 1251, 4, 8, 32, 8, 458752, 1280, 720, 0 },   { 1252, 5, 9, 32, 8, 303104, 1280, 720, 0 },
    { 1253, 1, 1, 32, 8, 188416, 1920, 1080, 0 },  { 1256, 0, 10, 32, 10, 1835008, 1920, 1080, 0 },
    { 1258, 5, 9, 32, 8, 212992, 960, 720, 0 },    { 1259, 1, 1, 32, 8, 417792, 1440, 1080, 0 },
    { 1260, 1, 6, 32, 8, 417792, 1440, 1080, 0 },  { 1270, 0, 10, 32, 10, 0, 0, 0, 1835008 },
    { 1271, 0, 0, 32, 10, 0, 0, 0, 917504 },       { 1272, 2, 2, 32, 8, 0, 0, 0, 917504 },
    { 1273, 1, 1, 32, 8, 0, 0, 0, 606208 },        { 1274, 1, 1, 32, 8, 0, 0, 0, 188416 },
    { 1300, 2, 10, 32, 8, 0, 0, 0, 917504 },       { 1301, 1, 10, 32, 8, 0, 0, 0, 606208 },
};

static const Cid *find_cid(uint32_t cid)
{
    for (size_t i = 0; i < sizeof(cids) / sizeof(cids[0]); i++)
        if (cids[i].cid == cid)
            return &cids[i];
    return NULL;
}

// 1256, 1270, 1300, 1301: 4:4:4 (or RGB), one weight table for all three components, and ACF in macroblock headers
static bool cid444(uint32_t cid)
{
    return cid == 1256 || cid == 1270 || cid == 1300 || cid == 1301;
}

static inline uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline uint32_t be16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

#define HEADER_MIN 0x280

// A coding unit's header: its size and version (9.3.2) make sense for a compression ID we know
static bool unit_ok(const uint8_t *p, size_t size)
{
    if (size < HEADER_MIN)
        return false;
    uint32_t hs = be32(p);
    return hs >= HEADER_MIN && hs < size && p[4] >= 1 && p[4] <= 5 && find_cid(be32(p + 0x28));
}

size_t vc3_unit_size(const uint8_t *p, size_t size, size_t *last_row)
{
    if (!p || !unit_ok(p, size))
        return 0;
    uint32_t hs = be32(p), cus = p[4] >= 5 ? be32(p + 8) : 0, ns = be16(p + 0x16c), last = 0;
    for (uint32_t i = 0; i < ns && 0x170 + 4 * (size_t)i + 4 <= hs; i++) // (each row's place after the header)
        last = RT_MAX(last, be32(p + 0x170 + 4 * (size_t)i));
    if (last_row)
        *last_row = (size_t)hs + last;
    if (cus > hs)
        return cus;
    const Cid *c = find_cid(be32(p + 0x28));
    bool alpha = p[7] & 1, rle = alpha && c->cid == 1270 && (p[7] & 2);
    if (c->unit) // HD: the table's, half as much again with alpha (9.2.1)
        return alpha ? c->unit / 2 * 3 : c->unit;
    if ((p[5] & 0x10) || rle)
        return 0; // VBR: the unit's own size, not said before header version 5
    // HR: Formula (9.1) as figure 19 works it out, to a multiple of 4096 (8192 at least)
    uint64_t nw = (be16(p + 0x1a) + 15) / 16, nh = (be16(p + 0x18) + 15) / 16;
    uint64_t s = (uint64_t)c->c0 * nw * nh * (alpha ? 3 : 2) / (2 * 8160), rem = s % 4096;
    s = rem >= 2048 ? s + 4096 - rem : s - rem;
    return s < 8192 ? 8192 : (size_t)s;
}

bool vc3_frame_info(const uint8_t *data, size_t size, Vc3Info *in)
{
    memset(in, 0, sizeof(*in));
    if (!data || !unit_ok(data, size))
        return false;
    const uint8_t *h = data;
    const Cid *c = find_cid(be32(h + 0x28));
    int ffc = h[5] & 3;
    uint32_t alpf = be16(h + 0x18), spl = be16(h + 0x1a);
    if (c->spl) { // the HD profile's raster is its compression ID's (9.3.5), whatever a writer put here
        spl = c->spl;
        alpf = c->alpf;
    }
    if (!alpf || alpf > 16384 || !spl || spl > 16384 || !ffc)
        return false;
    in->cid = c->cid;
    in->hvn = h[4];
    int qrid = h[0x21] >> 5;
    in->bits = qrid == 1 ? 8 : qrid == 2 ? 10 : qrid == 3 ? 12 : c->bits;
    in->alpha = h[7] & 1;
    in->rle_alpha = in->alpha && c->cid == 1270 && (h[7] & 2);
    in->interlaced = (h[0x22] >> 2 & 1) || c->cid == 1241 || c->cid == 1242 || c->cid == 1243 || c->cid == 1244 ||
                     c->cid == 1260;
    int ssc = h[0x2c] >> 5 & 3;
    in->chroma = cid444(c->cid) ? 3 : ssc == 1 && in->hvn >= 3 ? 1 : 2;
    in->rgb = cid444(c->cid) && (in->hvn < 2 || (h[0x2c] & 1));
    in->clv = in->hvn >= 3 ? h[0x2c] >> 1 & 3 : 0;
    if ((ffc == 2 || ffc == 3) && c->cid != 1260) {
        // a field pair: the other field's coding unit where the header says, or at the HD profile's size, or half
        // way. The first is the top field's, whatever it says: one writer labels a frame's top field FFC 3 and its
        // bottom field FFC 2 (and the lines interleave far more smoothly that way round)
        size_t at[3] = { be32(h + 8), vc3_unit_size(data, size, NULL), size / 2 };
        for (int i = 0; i < 3 && !in->second; i++)
            if (at[i] > HEADER_MIN && at[i] < size && unit_ok(data + at[i], size - at[i]) &&
                (data[at[i] + 5] & 3) == (ffc == 2 ? 3 : 2) && be32(data + at[i] + 0x28) == c->cid)
                in->second = at[i];
        in->fields = ffc == 2 || in->second; // (a second field on its own: a picture of its lines alone)
    }
    in->width = (int)spl;
    in->height = (int)alpf * (in->fields ? 2 : 1);
    in->mb_width = (int)(spl + 15) / 16;
    in->mb_rows = (int)(alpf + 15) / 16;
    uint32_t parc = (uint32_t)(h[0x1c] >> 2 & 3) << 8 | h[0x1f], parn = (uint32_t)(h[0x1c] & 3) << 8 | h[0x20];
    if (parc && parn && parc < 2 * parn && 2 * parc > parn) { // in range (9.3.5: 0.5 to 2)
        in->par_num = parc;
        in->par_den = parn;
    } else if ((spl == 1440 && alpf >= 540) || (spl == 960 && alpf == 720)) { // the HD profile's thin rasters
        in->par_num = 4;
        in->par_den = 3;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The decoder

#define MAX_THREADS 16

struct Vc3Decoder {
    Vlc amp[6], run[6], dc[6];
    double idct[8][8]; // C(k)/2 cos((2n + 1) k pi / 16), [k][n]
    uint8_t *buf;      // a coding unit, then PADDING zero bytes
    size_t buf_size;
    size_t *rows;      // each row's first byte, then each row's end
    int rows_cap;

    // Rows are decoded on `threads` threads: this one and workers started with the first frame
    int threads, workers;
    bool started, quit;
    HANDLE thread[MAX_THREADS];
    SRWLOCK lock;
    CONDITION_VARIABLE work, done; // a unit to decode (gen counts them); the workers finished it
    unsigned gen;
    int active;                    // workers still on the unit
    struct Job *job;
};

Vc3Decoder *vc3_create(int threads)
{
    Vc3Decoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    memset(d, 0, sizeof(*d));
    if (threads <= 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        threads = (int)si.dwNumberOfProcessors;
    }
    d->threads = RT_CLAMP(threads, 1, MAX_THREADS);
    InitializeSRWLock(&d->lock);
    InitializeConditionVariable(&d->work);
    InitializeConditionVariable(&d->done);
    bool ok = true;
    for (int s = 0; s < 6 && ok; s++)
        ok = vlc_build(&d->amp[s], vc3_amp[s], 257, 10) && vlc_build(&d->run[s], vc3_run[s], 62, 10) &&
             vlc_build(&d->dc[s], vc3_dc[s], vc3_dc_count[s], 8);
    if (!ok) {
        vc3_destroy(d);
        return NULL;
    }
    for (int k = 0; k < 8; k++)
        for (int n = 0; n < 8; n++)
            d->idct[k][n] = (k ? 0.5 : 0.5 / rt_sqrt(2.0)) * rt_cos((2 * n + 1) * k * RT_PI / 16);
    return d;
}

void vc3_destroy(Vc3Decoder *d)
{
    if (!d)
        return;
    if (d->workers) {
        AcquireSRWLockExclusive(&d->lock);
        d->quit = true;
        ReleaseSRWLockExclusive(&d->lock);
        WakeAllConditionVariable(&d->work);
        WaitForMultipleObjects((DWORD)d->workers, d->thread, TRUE, INFINITE);
        for (int i = 0; i < d->workers; i++)
            CloseHandle(d->thread[i]);
    }
    rt_free(d->rows);
    for (int s = 0; s < 6; s++) {
        rt_free(d->amp[s].tab);
        rt_free(d->run[s].tab);
        rt_free(d->dc[s].tab);
    }
    rt_free(d->buf);
    rt_free(d);
}

// zigzag (10.3.7, figure 50): bitstream index r to raster position v * 8 + u
static const uint8_t zigzag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

// What a unit's macroblocks need
typedef struct Unit {
    const Vlc *amp, *run, *dc;
    const uint8_t *weights[2]; // luma (and alpha), chroma
    int p, pbits, lo, hi;      // 10.3.8's p, the index value's bits (Annex A), the coefficient range (table 12)
    bool acf, mff;             // macroblock headers hold ACF (1256, 1270, 1300, 1301) or MFF (1260)
    int blocks;                // a macroblock's video blocks: 6, 8 or 12
    const uint8_t *comp, *bx, *by; // each block's component (0 Y or R, 1 Cb or G, 2 Cr or B, 3 alpha) and place
    double scale;              // to the output's depth from the quantization range's
    double grid;               // to 12 bits from it
    int half, max;             // the output's mid level and largest sample
} Unit;

static const uint8_t comp422[8] = { 0, 0, 1, 2, 0, 0, 1, 2 }, bx422[8] = { 0, 8, 0, 0, 0, 8, 0, 0 },
                     by422[8] = { 0, 0, 0, 0, 8, 8, 8, 8 };
static const uint8_t comp420[6] = { 0, 0, 1, 2, 0, 0 }, bx420[6] = { 0, 8, 0, 0, 0, 8 }, by420[6] = { 0, 0, 0, 0, 8, 8 };
static const uint8_t comp444[12] = { 0, 0, 1, 1, 2, 2, 0, 0, 1, 1, 2, 2 },
                     bx444[12] = { 0, 8, 0, 8, 0, 8, 0, 8, 0, 8, 0, 8 }, by444[12] = { 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8 };
static const uint8_t bxa[4] = { 0, 8, 0, 8 }, bya[4] = { 0, 0, 8, 8 };

// One block's coefficients (10.3.5 to 10.3.8): false if its codes make no sense
static bool block(const Unit *u, Br *b, int *pred, const uint32_t *s, int32_t out[64])
{
    memset(out, 0, 64 * sizeof(int32_t));
    int eta = vlc_read(b, u->dc);
    if (eta < 0)
        return false;
    int eps = 0;
    if (eta) {
        int rho = (int)br_get(b, eta);
        eps = rho >= 1 << (eta - 1) ? rho : rho + 1 - (1 << eta);
    }
    *pred += eps;
    out[0] = *pred;
    for (int r = 1;; r++) {
        int v = vlc_read(b, u->amp);
        if (v < 0)
            return false;
        if (v & 0x200)
            return true; // end of block
        if (r > 63)
            return false; // 63 coefficients and no end of block
        uint32_t a = (uint32_t)v & 0x7f;
        bool neg = br_get(b, 1);
        if (v & 0x100)
            a += br_get(b, u->pbits) * 64;
        if (v & 0x80) {
            int run = vlc_read(b, u->run);
            if (run < 0 || (r += run) > 63)
                return false;
        }
        int z = zigzag[r];
        uint32_t ws = s[z], p = (uint32_t)u->p;
        uint32_t x = ws == p ? a : (a * ws + ws / 2 + p / 2) / p;
        int32_t c = neg ? -(int32_t)x : (int32_t)x;
        out[z] = RT_CLAMP(c, u->lo, u->hi);
    }
}

// The inverse DCT (10.3.9.2) of a block in raster order into samples about 0, as doubles: rows then columns, two
// outputs at a time; rows of zeros skipped.
static void idct(const Vc3Decoder *d, const int32_t *blk, double *px)
{
    __m128d tmp[8][4];
    bool used[8];
    for (int v = 0; v < 8; v++) {
        __m128d acc[4] = { _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd() };
        used[v] = false;
        for (int k = 0; k < 8; k++) {
            int x = blk[8 * v + k];
            if (!x)
                continue;
            __m128d c = _mm_set1_pd((double)x);
            for (int j = 0; j < 4; j++)
                acc[j] = _mm_add_pd(acc[j], _mm_mul_pd(_mm_loadu_pd(&d->idct[k][2 * j]), c));
            used[v] = true;
        }
        for (int j = 0; j < 4; j++)
            tmp[v][j] = acc[j];
    }
    for (int y = 0; y < 8; y++) {
        __m128d acc[4] = { _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd() };
        for (int k = 0; k < 8; k++) {
            if (!used[k])
                continue;
            __m128d c = _mm_set1_pd(d->idct[k][y]);
            for (int j = 0; j < 4; j++)
                acc[j] = _mm_add_pd(acc[j], _mm_mul_pd(c, tmp[k][j]));
        }
        for (int j = 0; j < 4; j++)
            _mm_storeu_pd(px + 8 * y + 2 * j, acc[j]);
    }
}

// Samples about 0 at the quantization range's depth to the output's: scaled, rounded, moved up, clipped
static inline uint16_t sample(const Unit *u, double x)
{
    int s = (int)(x * u->scale + 0.5 + 1048576.0) - 1048576 + u->half;
    return (uint16_t)RT_CLAMP(s, 0, u->max);
}

// A sample about 0 as a 12-bit one about 0 (g: 12-bit steps to the quantization range's unit), rounded and clipped
static inline double grid12(double x, double g)
{
    int s = (int)(x * g + 0.5 + 1048576.0) - 1048576;
    return (double)RT_CLAMP(s, -2048, 2047);
}

// A block's samples to its place in a plane: 8 lines, `step` lines apart
static void put(const Unit *u, const double *px, uint16_t *dst, ptrdiff_t stride, int step)
{
    for (int y = 0; y < 8; y++, dst += stride * step)
        for (int x = 0; x < 8; x++)
            dst[x] = sample(u, px[8 * y + x]);
}

// Where line `line` of macroblock row `row` is in a plane (fields: every other line, from the field's)
static inline ptrdiff_t line_of(const Vc3Info *in, int field, int row, int line)
{
    int y = row * 16 + line;
    return in->fields ? 2 * y + field : y;
}

// A video macroblock (10.2.1); false if its codes make no sense
static bool macroblock(const Vc3Decoder *d, const Unit *u, const Vc3Info *in, Br *b, int *pred, int field, int row,
                       int mbx, const Vc3Planes *out, int16_t *diag)
{
    uint32_t h = br_get(b, 12);
    int qsf = u->mff ? (int)(h >> 1 & 1023) : (int)(h >> 1);
    bool acf = u->acf && (h & 1), mff = u->mff && (h >> 11);
    uint32_t s[2][64];
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < 64; i++)
            s[c][i] = (uint32_t)u->weights[c][i] * (uint32_t)qsf;
    int32_t coef[64];
    double px[12][64];
    for (int k = 0; k < u->blocks; k++) {
        int c = u->comp[k];
        if (!block(u, b, &pred[c], s[c != 0], coef))
            return false;
#ifdef VC3_TEST
        if (diag)
            for (int i = 0; i < 64; i++)
                diag[64 * k + i] = (int16_t)coef[i];
#else
        (void)diag;
#endif
        idct(d, coef, px[k]);
    }
#ifdef VC3_TEST
    if (vc3_test_acf)
        vc3_test_acf[(size_t)(field * in->mb_rows + row) * in->mb_width + mbx] = acf ? 1 + (vc3_test_noacf != 0) : 0;
    if (vc3_test_noacf)
        acf = false;
#endif
    if (acf) { // Y, Cb, Cr to R, G, B (formula 9.2): blocks 0 1 6 7 Y, 2 3 8 9 Cb, 4 5 10 11 Cr
        // As the reference decoder does: Y, Cb and Cr are first rounded to 12-bit samples and clipped (without that,
        // its R, G and B differ from ours by up to 57 at 12 bits; with it, by rounding)
        double g = u->grid, ig = 1.0 / g;
        for (int k = 0; k < 12; k += 6)
            for (int j = 0; j < 2; j++) {
                double *y = px[k + j], *cb = px[k + j + 2], *cr = px[k + j + 4];
                for (int i = 0; i < 64; i++) {
                    double Y = grid12(y[i], g) * ig, B = grid12(cb[i], g) * ig, R = grid12(cr[i], g) * ig;
                    y[i] = Y + 1.5748 * R;
                    cb[i] = Y - 0.187324 * B - 0.468124 * R;
                    cr[i] = Y + 1.8556 * B;
                }
            }
    }
    for (int k = 0; k < u->blocks; k++) {
        int c = u->comp[k], cx = in->chroma == 3 || !c ? 16 * mbx : 8 * mbx;
        int lines = in->chroma == 1 && c ? 8 : 16, first = u->by[k], step = 1;
        if (mff) { // field macroblock: the upper blocks the top field's lines, the lower the bottom's (figure 14)
            first = first ? 1 : 0;
            step = 2;
        }
        ptrdiff_t y = lines == 8 ? (ptrdiff_t)row * 8 + first : line_of(in, field, row, first);
        int fstep = lines == 8 ? step : in->fields ? 2 * step : step;
        put(u, px[k], out->plane[c] + y * out->stride[c] + cx + u->bx[k], out->stride[c], fstep);
    }
    return true;
}

// An alpha macroblock coded as 4 DCT blocks (10.2.2), with the luma weights
static bool alpha_dct(const Vc3Decoder *d, const Unit *u, const Vc3Info *in, Br *b, int *pred, int field, int row,
                      int mbx, const Vc3Planes *out, int16_t *diag)
{
    uint32_t h = br_get(b, 12);
    int qsf = u->mff ? (int)(h >> 1 & 1023) : (int)(h >> 1);
    uint32_t s[64];
    for (int i = 0; i < 64; i++)
        s[i] = (uint32_t)u->weights[0][i] * (uint32_t)qsf;
    int32_t coef[64];
    double px[64];
    for (int k = 0; k < 4; k++) {
        if (!block(u, b, pred, s, coef))
            return false;
#ifdef VC3_TEST
        if (diag)
            for (int i = 0; i < 64; i++)
                diag[64 * k + i] = (int16_t)coef[i];
#else
        (void)diag;
#endif
        if (!out->plane[3])
            continue;
        idct(d, coef, px);
        ptrdiff_t y = line_of(in, field, row, bya[k]);
        put(u, px, out->plane[3] + y * out->stride[3] + 16 * mbx + bxa[k], out->stride[3], in->fields ? 2 : 1);
    }
    return true;
}

// A losslessly coded alpha macroblock (9.4.1.3, 10.4): 16x16 samples of 10 or 12 bits (QRID 2, 3), raw or as
// differences from a prediction in runs, in rows alternately left to right and right to left (figure 16)
static bool alpha_rle(const Vc3Info *in, Br *b, int field, int row, int mbx, const Vc3Planes *out)
{
    int dcomp = in->bits >= 12 ? 12 : 10, mask = (1 << dcomp) - 1, rice = dcomp / 2 - 2;
    uint16_t a[256];
    if (!(br_get(b, 4) & 1)) {
        for (int i = 0; i < 256; i++)
            a[i] = (uint16_t)br_get(b, dcomp);
    } else {
        int a1 = mask >> 1, a2 = a1;
        for (int count = 0; count < 256;) {
            bool pred2 = br_get(b, 1);
            int n = 0;
            while (!br_get(b, 1)) // Elias gamma (figure 38): n zeros, a one, n bits
                if (++n > 8)
                    return false;
            int nrl = (1 << n) + (int)br_get(b, n);
            uint32_t dcw;
            if (br_get(b, 1)) { // Golomb-Rice (figure 39): q ones, a zero, r bits
                uint32_t q = 0;
                while (br_get(b, 1))
                    if (++q > (uint32_t)(mask >> rice) + 1)
                        return false;
                dcw = q << rice | br_get(b, rice);
            } else {
                dcw = br_get(b, dcomp);
            }
            int dd = dcw & 1 ? mask - (int)(dcw >> 1) : (int)(dcw >> 1);
            if (count + nrl > 256)
                return false;
            for (int k = 0; k < nrl; k++, count++) {
                int v = (pred2 ? 2 * a1 - a2 + dd : a1 + dd) & mask;
                a[count] = (uint16_t)v;
                a2 = a1;
                a1 = v;
            }
        }
    }
    if (!out->plane[3])
        return true;
    int shift = out->depth - dcomp;
    for (int i = 0; i < 256; i++) {
        int r = i >> 4, x = r & 1 ? 15 - (i & 15) : i & 15;
        uint32_t v = a[i];
        v = shift >= 0 ? v << shift : (v + (1u << (-shift - 1))) >> -shift;
        out->plane[3][line_of(in, field, row, r) * out->stride[3] + 16 * mbx + x] =
            (uint16_t)RT_MIN(v, (1u << out->depth) - 1);
    }
    return true;
}

// A macroblock row that couldn't be decoded: mid grey (alpha: opaque)
static void grey_row(const Vc3Info *in, int field, int row, const Vc3Planes *out)
{
    for (int c = 0; c < 4; c++) {
        if (!out->plane[c])
            continue;
        int w = in->chroma == 3 || c == 0 || c == 3 ? 16 * in->mb_width : 8 * in->mb_width;
        int lines = in->chroma == 1 && (c == 1 || c == 2) ? 8 : 16;
        uint16_t v = (uint16_t)(c == 3 ? (1 << out->depth) - 1 : 1 << (out->depth - 1));
        for (int l = 0; l < lines; l++) {
            ptrdiff_t y = lines == 8 ? (ptrdiff_t)row * 8 + l : line_of(in, field, row, l);
            uint16_t *p = out->plane[c] + y * out->stride[c];
            for (int x = 0; x < w; x++)
                p[x] = v;
        }
    }
}

// A coding unit being decoded: its rows' bytes in d->buf (start, end), and the next row a thread may take
typedef struct Job {
    Vc3Decoder *d;
    const Vc3Info *in;
    const Unit *u;
    const Vc3Planes *out;
    int field;
    const size_t *start, *end;
    LONG next, bad;
} Job;

// One macroblock row: its video macroblocks, then its alpha ones; false if its bits ran out or made no sense. *pos:
// the bit position it ended at.
static bool decode_row(const Job *j, int row, size_t *pos)
{
    const Vc3Info *in = j->in;
    const Unit *u = j->u;
    size_t start = j->start[row], end = j->end[row];
    Br b = { j->d->buf, start * 8, end * 8 };
    bool ok = start < end;
    int pred[4] = { 0 }; // each component's DC prediction, from 0 at the start of each row
    for (int x = 0; x < in->mb_width && ok; x++) {
        int16_t *diag = NULL;
#ifdef VC3_TEST
        int per = u->blocks + (in->alpha && !in->rle_alpha ? 4 : 0);
        if (vc3_test_dct)
            diag = vc3_test_dct + ((size_t)(j->field * in->mb_rows + row) * in->mb_width * per + x * u->blocks) * 64;
#endif
        ok = macroblock(j->d, u, in, &b, pred, j->field, row, x, j->out, diag) && b.pos <= b.end;
    }
    for (int x = 0; x < in->mb_width && ok && in->alpha; x++) {
        int16_t *diag = NULL;
#ifdef VC3_TEST
        if (vc3_test_dct && !in->rle_alpha)
            diag = vc3_test_dct + ((size_t)(j->field * in->mb_rows + row) * in->mb_width * (u->blocks + 4) +
                                   (size_t)in->mb_width * u->blocks + x * 4) * 64;
#endif
        ok = (in->rle_alpha ? alpha_rle(in, &b, j->field, row, x, j->out)
                            : alpha_dct(j->d, u, in, &b, &pred[3], j->field, row, x, j->out, diag)) &&
             b.pos <= b.end;
    }
    *pos = b.pos;
    return ok;
}

// Rows for this thread to decode until there are none left
static void take_rows(Job *j)
{
    for (;;) {
        LONG row = InterlockedIncrement(&j->next) - 1;
        if (row >= j->in->mb_rows)
            return;
        size_t pos;
        if (!decode_row(j, (int)row, &pos)) {
            grey_row(j->in, j->field, (int)row, j->out);
            InterlockedIncrement(&j->bad);
        }
    }
}

static DWORD WINAPI worker_main(void *arg)
{
    Vc3Decoder *d = arg;
    unsigned seen = 0;
    AcquireSRWLockExclusive(&d->lock);
    for (;;) {
        while (!d->quit && d->gen == seen)
            SleepConditionVariableSRW(&d->work, &d->lock, INFINITE, 0);
        if (d->quit)
            break;
        seen = d->gen;
        Job *j = d->job;
        ReleaseSRWLockExclusive(&d->lock);
        take_rows(j);
        AcquireSRWLockExclusive(&d->lock);
        if (--d->active == 0)
            WakeAllConditionVariable(&d->done);
    }
    ReleaseSRWLockExclusive(&d->lock);
    return 0;
}

// The rows of a unit shared between this thread and the workers (started the first time)
static void run_parallel(Vc3Decoder *d, Job *j)
{
    if (!d->started) {
        d->started = true;
        for (int i = 0; i < d->threads - 1; i++) {
            if (!(d->thread[d->workers] = CreateThread(NULL, 0, worker_main, d, 0, NULL)))
                break;
            d->workers++;
        }
    }
    AcquireSRWLockExclusive(&d->lock);
    d->job = j;
    d->gen++;
    d->active = d->workers;
    ReleaseSRWLockExclusive(&d->lock);
    WakeAllConditionVariable(&d->work);
    take_rows(j);
    AcquireSRWLockExclusive(&d->lock);
    while (d->active)
        SleepConditionVariableSRW(&d->done, &d->lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&d->lock);
}

// One coding unit (a frame's, or a field's): returns the rows that couldn't be decoded
static int decode_unit(Vc3Decoder *d, const Vc3Info *in, const uint8_t *data, size_t size, int field,
                       const Vc3Planes *out)
{
    if (!unit_ok(data, size) || be32(data + 0x28) != in->cid)
        return in->mb_rows;
    if (d->buf_size < size + PADDING) {
        rt_free(d->buf);
        d->buf_size = 0;
        if (!(d->buf = rt_alloc(size + PADDING)))
            return in->mb_rows;
        d->buf_size = size + PADDING;
    }
    memcpy(d->buf, data, size);
    memset(d->buf + size, 0, PADDING);
    const Cid *c = find_cid(in->cid);
    Unit u;
    u.amp = &d->amp[c->set];
    u.run = &d->run[c->set];
    u.dc = &d->dc[c->set];
    u.weights[0] = vc3_weights[c->weights][0];
    u.weights[1] = vc3_weights[c->weights][1];
    u.p = c->p;
    u.pbits = in->bits == 8 ? 4 : 6;
    u.lo = in->bits == 8 ? -1024 : -4096;
    u.hi = -u.lo - 1;
    u.acf = cid444(in->cid);
    u.mff = in->cid == 1260 && (data[6] & 0x20);
    u.blocks = in->chroma == 3 ? 12 : in->chroma == 2 ? 8 : 6;
    u.comp = in->chroma == 3 ? comp444 : in->chroma == 2 ? comp422 : comp420;
    u.bx = in->chroma == 3 ? bx444 : in->chroma == 2 ? bx422 : bx420;
    u.by = in->chroma == 3 ? by444 : in->chroma == 2 ? by422 : by420;
    int base = in->bits == 8 ? 8 : 10; // the depth the coefficient range is for (table 12)
    u.scale = (double)(1 << out->depth) / (double)(1 << base);
    u.grid = (double)(1 << 12) / (double)(1 << base);
    u.half = 1 << (out->depth - 1);
    u.max = (1 << out->depth) - 1;

    uint32_t hs = be32(data), ns = be16(data + 0x16c);
    uint32_t nidx = RT_MIN(ns ? ns : (uint32_t)in->mb_rows, (hs - 0x170) / 4);
    size_t payload_end = size >= hs + 4 ? size - 4 : size; // the end-of-frame signature
    // Each row's bytes, where the scanline indices say: then rows are decoded in parallel. A row without an index
    // starts at the 4-byte boundary after the one before it ends (9.4.1.4), known only once that's decoded.
    if (d->rows_cap < in->mb_rows) {
        rt_free(d->rows);
        d->rows_cap = 0;
        if (!(d->rows = rt_alloc((size_t)in->mb_rows * 2 * sizeof(size_t))))
            return in->mb_rows;
        d->rows_cap = in->mb_rows;
    }
    Job j = { d, in, &u, out, field, d->rows, d->rows + in->mb_rows, 0, 0 };
    bool indexed = nidx >= (uint32_t)in->mb_rows;
    for (int row = 0; row < in->mb_rows; row++) {
        size_t *st = &d->rows[row], *en = &d->rows[in->mb_rows + row];
        *st = 0;
        *en = payload_end;
        if ((uint32_t)row < nidx && (row == 0 || be32(data + 0x170 + 4 * row)))
            *st = hs + (size_t)be32(data + 0x170 + 4 * row);
        else
            indexed = false;
        if ((uint32_t)row + 1 < nidx) {
            uint32_t next = be32(data + 0x170 + 4 * (row + 1));
            if (next && hs + (size_t)next > *st)
                *en = RT_MIN(hs + (size_t)next, payload_end);
        }
    }
    if (indexed && d->threads > 1 && in->mb_rows > 1) {
        run_parallel(d, &j);
        return (int)j.bad;
    }
    size_t at = hs; // sequentially
    int bad = 0;
    for (int row = 0; row < in->mb_rows; row++) {
        if (!d->rows[row])
            d->rows[row] = at;
        size_t pos = 0;
        if (!decode_row(&j, row, &pos)) {
            grey_row(in, field, row, out);
            bad++;
        }
        at = (pos + 31) / 32 * 4;
    }
    return bad;
}

int vc3_decode(Vc3Decoder *d, const Vc3Info *in, const uint8_t *data, size_t size, const Vc3Planes *out)
{
    if (!d || !in->cid || out->depth < 8 || out->depth > 16)
        return -1;
    if (!in->fields)
        return decode_unit(d, in, data, size, 0, out);
    int bad = decode_unit(d, in, data, in->second ? in->second : size, 0, out);
    if (in->second)
        return bad + decode_unit(d, in, data + in->second, size - in->second, 1, out);
    for (int row = 0; row < in->mb_rows; row++) // no second field: the first's lines twice
        for (int c = 0; c < 4; c++) {
            if (!out->plane[c])
                continue;
            int w = in->chroma == 3 || c == 0 || c == 3 ? 16 * in->mb_width : 8 * in->mb_width;
            for (int l = 0; l < 16; l++) {
                ptrdiff_t y = line_of(in, 0, row, l);
                memcpy(out->plane[c] + (y + 1) * out->stride[c], out->plane[c] + y * out->stride[c],
                       (size_t)w * sizeof(uint16_t));
            }
        }
    return bad + in->mb_rows;
}
