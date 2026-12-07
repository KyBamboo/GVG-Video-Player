// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// prores.c - Apple ProRes decoding, from SMPTE RDD 36:2022 (section numbers below are its). A frame is a frame
// header (5.1.1) and one picture, or two (a field each); a picture is a header, a table of its slices' sizes and the
// slices (5.2), each 1, 2, 4 or 8 macroblocks of one macroblock row (4, 6.2). A slice holds its Y, Cb and Cr
// coefficients, each component's as one array scanned frequency by frequency across the slice's blocks (7.2.1): the
// DC coefficients first, differences coded with adaptive Golomb codes (7.1.1.3), then runs of zeros and levels
// (7.1.1.4); then its alpha, if any, as runs of values in raster order (7.1.2). Coefficients are scaled back (7.3),
// turned into samples by the inverse DCT in doubles (7.4) and moved up to the output's depth (7.5).
#include "prores.h"
#include <emmintrin.h> // SSE2 intrinsics (no library)

#define PADDING 64 // zero bytes after a frame, so the bit reader can look ahead
#define MAX_THREADS 16
#ifdef PRORES_TEST
int32_t *prores_test_coef;
uint8_t *prores_test_qindex;
#endif

static inline uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// ---------------------------------------------------------------------------
// Bits: the first bit the most significant (5)

typedef struct Br {
    const uint8_t *buf;
    size_t pos, end; // bit positions; reading past end means the data ran out
} Br;

static inline uint64_t br_window(const Br *b) // at least 57 bits from pos, in the top bits
{
    uint64_t v;
    memcpy(&v, b->buf + (b->pos >> 3), 8);
    return __builtin_bswap64(v) << (b->pos & 7);
}

static inline uint32_t br_get(Br *b, int n) // n <= 32
{
    if (!n)
        return 0;
    uint32_t v = (uint32_t)(br_window(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

// endOfData() (5): true if 31 bits or fewer are left and they're all 0
static inline bool end_of_data(const Br *b)
{
    if (b->pos >= b->end)
        return true;
    size_t left = b->end - b->pos;
    return left <= 31 && !(br_window(b) >> (64 - left));
}

// ---------------------------------------------------------------------------
// Golomb-Rice / exponential-Golomb combination codes (7.1.1.1): a code is (lastRiceQ, kRice, kExp); the exponential-
// Golomb code of order k is (0, k, k + 1). -1 if there's no code here.

typedef struct Code {
    uint8_t last, rice, exp;
} Code;

static inline int read_code(Br *b, Code c)
{
    uint64_t w = br_window(b);
    if (!(w >> 32))
        return -1; // 32 zero bits: no code
    int q = __builtin_clz((uint32_t)(w >> 32)); // the code level
    if (q <= c.last) {
        b->pos += (size_t)q + 1;
        return (q << c.rice) | (int)br_get(b, c.rice);
    }
    // lastRiceQ + 1 zeros, then an order-kExp exponential-Golomb codeword: q' more zeros, then the (q' + kExp + 1)-bit
    // binary representation of the symbol plus 2^kExp
    int qe = q - c.last - 1, len = qe + c.exp + 1;
    b->pos += (size_t)c.last + 1 + (size_t)qe;
    if (len > 24) // (no valid symbol needs more: coefficients are 12-bit, 7.4)
        return -1;
    return (int)(br_get(b, len) - (1u << c.exp)) + ((c.last + 1) << c.rice);
}

// S(n) back to n (7.1.1.2)
static inline int unsign(int s)
{
    return s & 1 ? -((s + 1) >> 1) : s >> 1;
}

static const Code first_dc = { 0, 5, 6 };                                  // 7.1.1.3: EXP_GOLOMB_CODE(5)
static const Code dc_codes[4] = { { 0, 0, 1 }, { 0, 1, 2 }, { 1, 2, 3 }, { 0, 3, 4 } }; // table 9, by |previousDCDiff|
static const Code run_codes[16] = { // table 10, by previousRun
    { 2, 0, 1 }, { 2, 0, 1 }, { 1, 0, 1 }, { 1, 0, 1 }, { 0, 0, 1 }, { 1, 1, 2 }, { 1, 1, 2 }, { 1, 1, 2 },
    { 1, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 2, 3 },
};
static const Code level_codes[9] = { // table 11, by previousLevelSymbol
    { 2, 0, 2 }, { 1, 0, 1 }, { 2, 0, 1 }, { 0, 0, 1 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 1, 2 }, { 0, 2, 3 },
};

// A component's scanned coefficient array (5.3.2, 7.1.1) of nblocks * 64: false if its codes make no sense or run
// past its data
static bool scanned_coefficients(Br *b, int nblocks, int32_t *coef)
{
    int total = nblocks * 64;
    memset(coef, 0, (size_t)total * sizeof(int32_t));
    if (b->pos == b->end)
        return true; // no data at all (FFmpeg's encoder, for flat chroma): every coefficient 0
    int s = read_code(b, first_dc);
    if (s < 0)
        return false;
    int dc = unsign(s), prev_diff = 3;
    coef[0] = dc;
    for (int n = 1; n < nblocks; n++) {
        int a = prev_diff < 0 ? -prev_diff : prev_diff;
        if ((s = read_code(b, dc_codes[a > 3 ? 3 : a])) < 0)
            return false;
        int v = unsign(s), diff = prev_diff >= 0 ? v : -v;
        dc = RT_CLAMP(dc + diff, -(1 << 20), 1 << 20);
        coef[n] = dc;
        prev_diff = diff;
    }
    if (b->pos > b->end)
        return false;
    int n = nblocks, prev_run = 4, prev_level = 1;
    while (!end_of_data(b)) {
        int run = read_code(b, run_codes[prev_run > 15 ? 15 : prev_run]);
        if (run < 0 || (n += run) >= total)
            return false;
        prev_run = run;
        int level = read_code(b, level_codes[prev_level > 8 ? 8 : prev_level]);
        if (level < 0)
            return false;
        prev_level = level;
        coef[n++] = br_get(b, 1) ? -(level + 1) : level + 1;
        if (b->pos > b->end)
            return false;
    }
    return b->pos <= b->end;
}

// A slice's alpha values (5.3.3, 7.1.2), raster order: false if its codes run past its data or past the slice
static bool scanned_alpha(Br *b, int type, uint16_t *values, int count)
{
    int mask = type == 1 ? 0xff : 0xffff, small = type == 1 ? 3 : 6, big = type == 1 ? 8 : 16;
    int prev = -1, n = 0;
    do {
        int alpha;
        if (br_get(b, 1)) { // escaped: the difference modulo 2^8 or 2^16
            alpha = (prev + (int)br_get(b, big)) & mask;
        } else {            // tables 13 and 14: |difference| - 1, then its sign
            int m = (int)br_get(b, small) + 1;
            alpha = (prev + (br_get(b, 1) ? -m : m)) & mask; // (the mask changes nothing in a valid stream)
        }
        prev = alpha;
        int run; // table 12
        if (br_get(b, 1))
            run = 1;
        else if (!(run = (int)br_get(b, 4)))
            run = (int)br_get(b, 11) + 1;
        else
            run++;
        if (run > count - n || b->pos > b->end)
            return false;
        for (int m = 0; m < run; m++)
            values[n++] = (uint16_t)alpha;
    } while (n < count);
    return true;
}

// ---------------------------------------------------------------------------
// Inverse scanning (7.2.2): figure 4 (progressive) and figure 5 (interlaced), scan[v][u] as raster [v * 8 + u]

static const uint8_t scan_frame[64] = {
    0,  1,  4,  5,  16, 17, 21, 22, 2,  3,  6,  7,  18, 20, 23, 28, 8,  9,  12, 13, 19, 24,
    27, 29, 10, 11, 14, 15, 25, 26, 30, 31, 32, 33, 37, 38, 45, 46, 53, 54, 34, 36, 39, 44,
    47, 52, 55, 60, 35, 40, 43, 48, 51, 56, 59, 61, 41, 42, 49, 50, 57, 58, 62, 63,
};
static const uint8_t scan_field[64] = {
    0,  2,  8,  10, 32, 34, 35, 41, 1,  3,  9,  11, 33, 36, 40, 42, 4,  6,  12, 14, 37, 39,
    43, 49, 5,  7,  13, 15, 38, 44, 48, 50, 16, 18, 19, 25, 45, 47, 51, 57, 17, 20, 24, 26,
    46, 52, 56, 58, 21, 23, 27, 30, 53, 55, 59, 62, 22, 28, 29, 31, 54, 60, 61, 63,
};

struct ProresDecoder {
    double idct[8][8]; // C(k)/2 cos((2n + 1) k pi / 16), [k][n]
    double idct8[8][8]; // the same over 8 (7.3's division, folded into the first pass: exact, a power of two)
    uint8_t *buf;       // the frame, then PADDING zero bytes
    size_t buf_size;
    size_t *slices;     // a picture's slices: where each starts (slices_cap of them), then where each ends
    int slices_cap;
    int *sizes;         // slice_size_in_mb (mb_width at most)
    int sizes_cap;

    // Rows of slices are decoded on `threads` threads: this one and workers started with the first frame
    int threads, workers;
    bool started, quit;
    HANDLE thread[MAX_THREADS];
    SRWLOCK lock;
    CONDITION_VARIABLE work, done; // a picture to decode (gen counts them); the workers finished it
    unsigned gen;
    int active;                    // workers still on the picture
    struct Job *job;
};

ProresDecoder *prores_create(int threads)
{
    ProresDecoder *d = rt_alloc(sizeof(*d));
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
    for (int k = 0; k < 8; k++)
        for (int n = 0; n < 8; n++) {
            d->idct[k][n] = (k ? 0.5 : 0.5 / rt_sqrt(2.0)) * rt_cos((2 * n + 1) * k * RT_PI / 16);
            d->idct8[k][n] = d->idct[k][n] * 0.125;
        }
    return d;
}

void prores_destroy(ProresDecoder *d)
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
    rt_free(d->slices);
    rt_free(d->sizes);
    rt_free(d->buf);
    rt_free(d);
}

// ---------------------------------------------------------------------------
// The frame header (5.1.1, 6.1.1)

bool prores_frame_info(const uint8_t *p, size_t size, ProresInfo *in)
{
    memset(in, 0, sizeof(*in));
    size_t at = size >= 8 && !memcmp(p + 4, "icpf", 4) ? 8 : 0;
    if (size < at + 20)
        return false;
    const uint8_t *h = p + at;
    uint32_t hsize = be16(h);
    bool luma = h[19] & 2, chroma = h[19] & 1;
    in->version = h[3];
    in->encoder = be32(h + 4);
    in->width = (int)be16(h + 8);
    in->height = (int)be16(h + 10);
    in->chroma = h[12] >> 6;
    in->interlace = h[12] >> 2 & 3;
    in->aspect = h[13] >> 4;
    in->rate = h[13] & 15;
    in->primaries = h[14];
    in->transfer = h[15];
    in->matrix = h[16];
    in->alpha = h[17] & 15;
    if (hsize < 20 + 64u * (luma + chroma) || at + hsize + 8 > size || in->version > 1 || in->chroma < 2 ||
        in->interlace == 3 || in->alpha > 2 || !in->width || !in->height)
        return false;
    in->mb_width = (in->width + 15) / 16;
    if (in->interlace) { // 6.2: the top field has the extra line of an odd height
        int top = (in->height + 1) / 2, bottom = in->height / 2;
        in->mb_rows[0] = ((in->interlace == 1 ? top : bottom) + 15) / 16;
        in->mb_rows[1] = ((in->interlace == 1 ? bottom : top) + 15) / 16;
        in->lines = 32 * RT_MAX(in->mb_rows[0], in->mb_rows[1]);
    } else {
        in->mb_rows[0] = (in->height + 15) / 16;
        in->lines = 16 * in->mb_rows[0];
    }
    in->start = at;
    return true;
}

// ---------------------------------------------------------------------------
// Slices

// What a picture's slices need
typedef struct Pic {
    const ProresInfo *in;
    const ProresPlanes *out;
    const uint8_t *weights[2]; // luma, chroma (7.3)
    const uint8_t *scan;
    int rows;                  // macroblock rows
    int vsize;                 // picture_vertical_size
    int field;                 // -1 progressive, else 0 top, 1 bottom: lines 2y + field
    const int *sizes;          // slice_size_in_mb across a row (6.2)
    int nslices;               // number_of_slices_per_mb_row
    double scale;              // 2^depth / 512 (7.5.1)
    int half, max;             // 2^(depth - 1), 2^depth - 1
    int pic;                   // 0 first, 1 second
} Pic;

// The inverse DCT (7.4) of a block of QF * W * qScale in raster order, into reconstructed values (7.3's division by 8
// included): rows then columns, two outputs at a time, rows of zeros skipped
static void idct(const ProresDecoder *d, const int32_t *blk, double *px)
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
                acc[j] = _mm_add_pd(acc[j], _mm_mul_pd(_mm_loadu_pd(&d->idct8[k][2 * j]), c));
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

// Where line y of a picture is in the planes
static inline ptrdiff_t line_of(const Pic *p, int y)
{
    return p->field < 0 ? y : 2 * (ptrdiff_t)y + p->field;
}

// A block's reconstructed values to samples (7.5.1: round(2^b (v + 256) / 512), clamped) at x, line y of the
// picture in plane c
static void put_block(const Pic *p, const double *px, int c, int x, int y)
{
    uint16_t *base = p->out->plane[c] + x;
    ptrdiff_t stride = p->out->stride[c];
    for (int r = 0; r < 8; r++) {
        uint16_t *o = base + line_of(p, y + r) * stride;
        for (int i = 0; i < 8; i++) {
            double v = px[8 * r + i] * p->scale + p->half + 0.5; // round(2^b (v + 256) / 512), clamped (7.5.1)
            o[i] = (uint16_t)(v <= 0.0 ? 0 : v >= p->max ? p->max : (int)v);
        }
    }
}

// A slice that couldn't be decoded: mid grey, alpha opaque
static void grey_slice(const Pic *p, int row, int mbx, int mbs)
{
    for (int c = 0; c < 4; c++) {
        if (!p->out->plane[c] || (c == 3 && !p->in->alpha))
            continue;
        int sub = (c == 1 || c == 2) && p->in->chroma == 2;
        int x0 = mbx * (sub ? 8 : 16), w = mbs * (sub ? 8 : 16);
        uint16_t v = (uint16_t)(c == 3 ? p->max : p->half);
        for (int l = 0; l < 16; l++) {
            uint16_t *o = p->out->plane[c] + line_of(p, row * 16 + l) * p->out->stride[c] + x0;
            for (int i = 0; i < w; i++)
                o[i] = v;
        }
    }
}

// Luma blocks in a macroblock (figure 6), 4:2:2 chroma (figure 7) and 4:4:4 chroma (figure 8): x, y
static const uint8_t luma_pos[4][2] = { { 0, 0 }, { 8, 0 }, { 0, 8 }, { 8, 8 } };
static const uint8_t c422_pos[2][2] = { { 0, 0 }, { 0, 8 } };
static const uint8_t c444_pos[4][2] = { { 0, 0 }, { 0, 8 }, { 8, 0 }, { 8, 8 } };

// One slice (5.3): false if its sizes or codes make no sense. coef: room for 8 macroblocks' blocks of a component.
static bool decode_slice(const ProresDecoder *d, const Pic *p, const uint8_t *s, size_t size, int row, int mbx,
                         int mbs, int32_t *coef, uint16_t *alpha)
{
    const ProresInfo *in = p->in;
    if (size < 6)
        return false;
    size_t hs = s[0] >> 3, q = s[1];
    if (hs < (in->alpha ? 8u : 6u) || hs > size || q < 1 || q > 224)
        return false;
    int qscale = q <= 128 ? (int)q : 128 + 4 * ((int)q - 128); // table 15
    size_t ysize = be16(s + 2), cbsize = be16(s + 4), crsize;
    if (in->alpha)
        crsize = be16(s + 6);
    else if (size >= hs + ysize + cbsize)
        crsize = size - hs - ysize - cbsize;
    else
        return false;
    if (hs + ysize + cbsize + crsize > size)
        return false;
#ifdef PRORES_TEST
    if (prores_test_qindex) {
        size_t before = p->pic ? (size_t)in->mb_rows[0] * (size_t)p->nslices : 0;
        int j = 0;
        for (int m = 0; m < mbx; m += p->sizes[j++]) {
        }
        prores_test_qindex[before + (size_t)row * (size_t)p->nslices + (size_t)j] = (uint8_t)q;
    }
#endif
    int nc = in->chroma == 3 ? 4 : 2;
    size_t at = hs;
    for (int c = 0; c < 3; c++) {
        size_t len = c == 0 ? ysize : c == 1 ? cbsize : crsize;
        int nb = c ? nc : 4, nblocks = nb * mbs;
        Br b = { d->buf, (size_t)(s - d->buf + at) * 8, (size_t)(s - d->buf + at + len) * 8 };
        at += len;
        if (!scanned_coefficients(&b, nblocks, coef))
            return false;
        const uint8_t *w = p->weights[c ? 1 : 0];
        for (int k = 0; k < nblocks; k++) { // block k = nb * m + b (7.2.1)
            int32_t blk[64];
            for (int z = 0; z < 64; z++) { // QF[v][u] = QFS[scan[v][u]]; F = QF * W * qScale (/ 8 in the transform),
                // kept to 2^30 (far past any picture's: only damage reaches it)
                int64_t f = (int64_t)coef[nblocks * p->scan[z] + k] * w[z] * qscale;
                blk[z] = (int32_t)RT_CLAMP(f, -(1 << 30), 1 << 30);
            }
#ifdef PRORES_TEST
            if (prores_test_coef) {
                size_t mb = (p->pic ? (size_t)in->mb_rows[0] * in->mb_width : 0) + (size_t)row * in->mb_width +
                            (size_t)mbx + (size_t)(k / nb);
                int32_t *t = prores_test_coef + (mb * (size_t)(4 + 2 * nc) + (c ? 4 + (c - 1) * nc : 0) + k % nb) * 64;
                for (int z = 0; z < 64; z++)
                    t[z] = coef[nblocks * p->scan[z] + k];
            }
#endif
            if (!p->out->plane[c])
                continue;
            double px[64];
            idct(d, blk, px);
            int m = k / nb, bi = k % nb;
            const uint8_t *pos = c == 0 ? luma_pos[bi] : nc == 4 ? c444_pos[bi] : c422_pos[bi];
            int mbw = c && nc == 2 ? 8 : 16;
            put_block(p, px, c, (mbx + m) * mbw + pos[0], row * 16 + pos[1]);
        }
    }
    if (!in->alpha)
        return true;
    int lines = row < p->rows - 1 ? 16 : p->vsize - 16 * (p->rows - 1), width = 16 * mbs; // 5.3
    Br b = { d->buf, (size_t)(s - d->buf + at) * 8, (size_t)(s - d->buf + size) * 8 };
    if (!scanned_alpha(&b, in->alpha, alpha, width * lines))
        return false;
    if (!p->out->plane[3])
        return true;
    uint32_t from = in->alpha == 1 ? 255 : 65535, to = (uint32_t)p->max; // 7.5.2
    for (int l = 0; l < lines; l++) {
        uint16_t *o = p->out->plane[3] + line_of(p, row * 16 + l) * p->out->stride[3] + mbx * 16;
        const uint16_t *a = alpha + l * width;
        if (from == to)
            memcpy(o, a, (size_t)width * sizeof(uint16_t));
        else
            for (int i = 0; i < width; i++)
                o[i] = (uint16_t)(((uint64_t)a[i] * to * 2 + from) / (2 * from));
    }
    return true;
}

// A picture being decoded: its slices' bytes in d->buf, and the next row a thread may take
typedef struct Job {
    ProresDecoder *d;
    const Pic *p;
    LONG next, bad;
} Job;

// One row of slices
static void decode_row(Job *j, int row)
{
    const Pic *p = j->p;
    int32_t coef[8 * 4 * 64];
    uint16_t alpha[16 * 16 * 8];
    int mbx = 0;
    for (int k = 0; k < p->nslices; k++) {
        size_t i = (size_t)row * p->nslices + k, st = j->d->slices[i], en = j->d->slices[i + j->d->slices_cap];
        int mbs = p->sizes[k];
        if (!(st < en && decode_slice(j->d, p, j->d->buf + st, en - st, row, mbx, mbs, coef, alpha))) {
            grey_slice(p, row, mbx, mbs);
            InterlockedIncrement(&j->bad);
        }
        mbx += mbs;
    }
}

// Rows for this thread to decode until there are none left
static void take_rows(Job *j)
{
    for (;;) {
        LONG row = InterlockedIncrement(&j->next) - 1;
        if (row >= j->p->rows)
            return;
        decode_row(j, (int)row);
    }
}

static DWORD WINAPI worker_main(void *arg)
{
    ProresDecoder *d = arg;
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

// The rows of a picture shared between this thread and the workers (started the first time)
static void run_parallel(ProresDecoder *d, Job *j)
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


// ---------------------------------------------------------------------------
// Pictures (5.2)

// A picture's macroblock rows all grey
static void grey_picture(const Pic *p)
{
    for (int row = 0; row < p->rows; row++)
        grey_slice(p, row, 0, p->in->mb_width);
}

// One picture at `at` in d->buf (the frame's data ending at `end`): returns how many of its slices couldn't be
// decoded (all of them if its header or slice table can't be read), and where the next picture starts (*next)
static int decode_picture(ProresDecoder *d, Pic *p, size_t at, size_t end, size_t *next)
{
    const ProresInfo *in = p->in;
    const uint8_t *h = d->buf + at;
    bool head = at + 8 <= end;
    uint32_t hs = head ? (uint32_t)(h[0] >> 3) : 0, psize = head ? be32(h + 1) : 0;
    int size = 1 << (head ? h[7] >> 4 & 3 : 3); // log2_desired_slice_size_in_mb
    // slice_size_in_mb (6.2): the desired size while it fits, then the next smaller ones
    if (d->sizes_cap < in->mb_width) {
        rt_free(d->sizes);
        d->sizes_cap = 0;
        if (!(d->sizes = rt_alloc((size_t)in->mb_width * sizeof(int))))
            return -1;
        d->sizes_cap = in->mb_width;
    }
    p->nslices = 0;
    for (int left = in->mb_width; left > 0; size >>= 1)
        while (left >= size) {
            d->sizes[p->nslices++] = size;
            left -= size;
        }
    p->sizes = d->sizes;
    int total = p->rows * p->nslices;
    *next = head && psize <= end - at ? at + psize : end;
    size_t table = at + hs, first = table + 2 * (size_t)total;
    if (!head || hs < 8 || first > end) {
        grey_picture(p);
        return total;
    }
    if (d->slices_cap < total) {
        rt_free(d->slices);
        d->slices_cap = 0;
        if (!(d->slices = rt_alloc((size_t)total * 2 * sizeof(size_t))))
            return -1;
        d->slices_cap = total;
    }
    size_t pos = first, stop = *next; // slices end where the picture does (picture_size), or the data does
    for (int i = 0; i < total; i++) {
        size_t len = be16(d->buf + table + 2 * (size_t)i);
        d->slices[i] = pos;
        d->slices[d->slices_cap + i] = pos + len <= stop ? pos + len : pos; // (past the end: can't be decoded)
        pos += len;
    }
    Job j = { d, p, 0, 0 };
    if (d->threads > 1 && p->rows > 1)
        run_parallel(d, &j);
    else
        take_rows(&j);
    return (int)j.bad;
}

static const uint8_t flat_weights[64] = { 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
                                          4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
                                          4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };

int prores_decode(ProresDecoder *d, const ProresInfo *in, const uint8_t *data, size_t size, const ProresPlanes *out)
{
    if (!d || !in->mb_width || out->depth < 8 || out->depth > 16 || size < in->start + 20)
        return -1;
    if (d->buf_size < size + PADDING) {
        rt_free(d->buf);
        d->buf_size = 0;
        if (!(d->buf = rt_alloc(size + PADDING)))
            return -1;
        d->buf_size = size + PADDING;
    }
    memcpy(d->buf, data, size);
    memset(d->buf + size, 0, PADDING);
    const uint8_t *h = d->buf + in->start;
    size_t hsize = be16(h);
    bool luma = h[19] & 2, chroma = h[19] & 1; // 7.3: the default luma weights are all 4; chroma's, luma's
    if (hsize < 20 + 64u * (luma + chroma) || in->start + hsize > size)
        return -1;
    Pic p;
    memset(&p, 0, sizeof(p));
    p.in = in;
    p.out = out;
    p.weights[0] = luma ? h + 20 : flat_weights;
    p.weights[1] = chroma ? h + 20 + (luma ? 64 : 0) : p.weights[0];
    p.scan = in->interlace ? scan_field : scan_frame;
    p.scale = (double)(1 << out->depth) / 512.0;
    p.half = 1 << (out->depth - 1);
    p.max = (1 << out->depth) - 1;
    size_t at = in->start + hsize;
    int bad = 0;
    for (int k = 0; k < (in->interlace ? 2 : 1); k++) {
        p.pic = k;
        p.rows = in->mb_rows[k];
        if (!in->interlace) {
            p.field = -1;
            p.vsize = in->height;
        } else { // 6.2: picture_vertical_size; interlace_mode 1: the first picture is the top field
            p.field = in->interlace == 1 ? k : 1 - k;
            p.vsize = p.field == 0 ? (in->height + 1) / 2 : in->height / 2;
        }
        size_t next;
        int b = decode_picture(d, &p, at, size, &next);
        if (b < 0)
            return -1;
        bad += b;
        at = next;
    }
    return bad;
}
