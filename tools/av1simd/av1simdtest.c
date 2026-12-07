// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// av1simdtest.c - build\av1simdtest.dll: the AV1 decoder's DSP functions both
// in C and in our SIMD (src\av1\x86_*.c), for tools\av1simd\check.py, which
// runs every SIMD function against its C one on random input, as dav1d's
// checkasm does, and times the two. Built by build.bat, loaded with ctypes.
//
// Groups: "itx" (every inverse transform size and type at 8, 10 and 12 bits),
// "cdef" (the three block filters and the direction search at 8, 10 and 12 bits),
// "mc" (put and prep, 8-tap, every filter pair, size and fraction; scaled,
// bilinear too, at random steps; warped motion; edge extension and
// super-resolution upscaling),
// "lf" (the deblocking filter, luma and chroma, both edge directions),
// "lr" (loop restoration: the 7- and 5-tap Wiener filter and the 5x5, 3x3 and
// mixed self-guided filters, every edge case), "ipred" (intra prediction:
// every predictor and angle, chroma from luma, palette), "comp" (compound
// prediction: average, weighted, masked, w_mask at each subsampling; and the
// inter-intra and OBMC blends), "fg" (film grain: the luma and chroma grain
// templates and their application to luma and each chroma subsampling).
#include "../../src/av1/config.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h> // (__rdtsc)
#else
#include <x86intrin.h>
#endif

#include "../../src/rt.h"
#include "../../src/av1/cdef.h"
#include "../../src/av1/cpu.h"
#include "../../src/av1/filmgrain.h"
#include "../../src/av1/intops.h"
#include "../../src/av1/ipred.h"
#include "../../src/av1/itx.h"
#include "../../src/av1/levels.h"
#include "../../src/av1/loopfilter.h"
#include "../../src/av1/looprestoration.h"
#include "../../src/av1/mc.h"
#include "../../src/av1/scan.h"
#include "../../src/av1/tables.h"

// cpu.c logs through this; nothing here to log to
void av1_log(Av1Context *c, const char *format, ...)
{
    (void)c, (void)format;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// --- report text ---
static char *rep;
static int rep_cap, rep_len;

static void say(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = rt_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0 && rep_len + n < rep_cap) {
        memcpy(rep + rep_len, line, (size_t)n);
        rep_len += n;
        rep[rep_len] = 0;
    }
}

// --- random numbers (xorshift64) ---
static uint64_t rng = 1;

static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

// a value in [lo, hi]
static int rrange(int lo, int hi)
{
    return lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
}

// --- the DSP contexts: [0] the C, [1] with our SIMD ---
static Av1InvTxfmDSPContext itx8[2], itx16[2];
static Av1CdefDSPContext cdef8[2], cdef16[2];
static Av1MCDSPContext mc8[2], mc16[2];
static Av1LoopFilterDSPContext lf8[2], lf16[2];
static Av1LoopRestorationDSPContext lr8[2], lr16[2];
static Av1IntraPredDSPContext ip8[2], ip16[2];
static Av1FilmGrainDSPContext fg8[2], fg16[2];
static int inited;
static unsigned simd_mask = ~0u; // the CPU flags [1] may use

static void init(void)
{
    if (inited)
        return;
    av1_init_cpu();
    for (int k = 0; k < 2; k++) {
        av1_set_cpu_flags_mask(k ? simd_mask : 0u);
        av1_itx_dsp_init_8bpc(&itx8[k], 8);
        av1_itx_dsp_init_16bpc(&itx16[k], 10);
        av1_cdef_dsp_init_8bpc(&cdef8[k]);
        av1_cdef_dsp_init_16bpc(&cdef16[k]);
        av1_mc_dsp_init_8bpc(&mc8[k]);
        av1_mc_dsp_init_16bpc(&mc16[k]);
        av1_loop_filter_dsp_init_8bpc(&lf8[k]);
        av1_loop_filter_dsp_init_16bpc(&lf16[k]);
        av1_loop_restoration_dsp_init_8bpc(&lr8[k], 8);
        av1_loop_restoration_dsp_init_16bpc(&lr16[k], 10);
        av1_intra_pred_dsp_init_8bpc(&ip8[k]);
        av1_intra_pred_dsp_init_16bpc(&ip16[k]);
        av1_film_grain_dsp_init_8bpc(&fg8[k]);
        av1_film_grain_dsp_init_16bpc(&fg16[k]);
    }
    av1_set_cpu_flags_mask(~0u);
    inited = 1;
}

// --- inverse transforms ---
typedef void (*itx8_fn)(uint8_t *dst, ptrdiff_t stride, int16_t *coeff, int eob);
typedef void (*itx16_fn)(uint16_t *dst, ptrdiff_t stride, int32_t *coeff, int eob, int bitdepth_max);

static const char *const tx_type_names[N_TX_TYPES] = {
    [DCT_DCT] = "DCT_DCT", [ADST_DCT] = "ADST_DCT", [DCT_ADST] = "DCT_ADST", [ADST_ADST] = "ADST_ADST",
    [FLIPADST_DCT] = "FLIPADST_DCT", [DCT_FLIPADST] = "DCT_FLIPADST", [FLIPADST_FLIPADST] = "FLIPADST_FLIPADST",
    [ADST_FLIPADST] = "ADST_FLIPADST", [FLIPADST_ADST] = "FLIPADST_ADST", [IDTX] = "IDTX", [V_DCT] = "V_DCT",
    [H_DCT] = "H_DCT", [V_ADST] = "V_ADST", [H_ADST] = "H_ADST", [V_FLIPADST] = "V_FLIPADST",
    [H_FLIPADST] = "H_FLIPADST",
};

#define PSTRIDE 96 // pixels per row of the test picture: the block, then a guard band
#define PROWS (64 + 2)
#define NCOEF (32 * 32 + 64) // coefficients, then a guard band

// A coefficient as the decoder can produce it at this bit depth: mostly small, some at the limits
static int rand_coef(int bd)
{
    const int max = bd == 8 ? 32767 : (1 << (bd + 7)) - 1;
    const int k = (int)(rnd() % 16);
    int v = k < 8 ? rrange(1, 64) : k < 13 ? rrange(1, 4096) : k < 15 ? rrange(1, max) : max - rrange(0, 15);
    return rnd() & 1 ? v : -v - (k == 15 && (rnd() & 1));
}

// One random case for a transform: eob and coefficients, and pixels
static int itx_case(int bd, int tx, int *coef, int n)
{
    const TxfmInfo *const t = &av1_txfm_dimensions[tx];
    const int sw = imin(4 * t->w, 32), sh = imin(4 * t->h, 32), ncoef = sw * sh;
    (void)sh;
    memset(coef, 0, sizeof(*coef) * (size_t)n);
    int eob = rnd() % 4 == 0 ? 0 : (int)(rnd() % (uint32_t)ncoef);
    if (rnd() % 8 == 0)
        eob = rnd() & 1 ? ncoef - 1 : (int)(rnd() % 4);
    if (rnd() & 1) { // in scan order up to eob, as decode_coefs leaves them
        const uint16_t *const scan = av1_scans[tx];
        for (int i = 0; i <= eob; i++)
            if (i == eob || rnd() % 3 == 0)
                coef[scan[i]] = rand_coef(bd);
    } else { // anywhere in the block, which both must treat alike
        const int k = 1 + (int)(rnd() % 12);
        for (int i = 0; i < k; i++)
            coef[i == 0 && (rnd() & 1) ? 0 : rnd() % (uint32_t)ncoef] = rand_coef(bd);
    }
    return eob;
}

static void rand_pixels(void *buf, int bps, int maxv)
{
    for (int i = 0; i < PSTRIDE * PROWS; i++) {
        int v = rnd() % 8 == 0 ? (rnd() & 1 ? maxv : 0) : rrange(0, maxv);
        if (bps == 1)
            ((uint8_t *)buf)[i] = (uint8_t)v;
        else
            ((uint16_t *)buf)[i] = (uint16_t)v;
    }
}

static int check_itx(int iters)
{
    int failures = 0, tested = 0;
    long long calls = 0;
    static int coef[NCOEF];
    static int16_t c16[2][NCOEF];
    static int32_t c32[2][NCOEF];
    static uint8_t p8[2][PSTRIDE * PROWS];
    static uint16_t p16[2][PSTRIDE * PROWS];
    for (int bd = 8; bd <= 12; bd += 2) {
        const int maxv = (1 << bd) - 1, hbd = bd > 8;
        for (int tx = 0; tx < N_RECT_TX_SIZES; tx++) {
            const TxfmInfo *const t = &av1_txfm_dimensions[tx];
            const int w = 4 * t->w, h = 4 * t->h;
            for (int type = 0; type < N_TX_TYPES; type++) {
                const Av1InvTxfmDSPContext *const c = hbd ? itx16 : itx8;
                void *const fr = (void *)c[0].itxfm_add[tx][type], *const fo = (void *)c[1].itxfm_add[tx][type];
                if (!fr || fr == fo)
                    continue;
                tested++;
                int bad = 0;
                for (int it = 0; it < iters && !bad; it++) {
                    const int eob = itx_case(bd, tx, coef, NCOEF);
                    rand_pixels(hbd ? (void *)p16[0] : (void *)p8[0], hbd ? 2 : 1, maxv);
                    memcpy(p16[1], p16[0], sizeof(p16[0]));
                    memcpy(p8[1], p8[0], sizeof(p8[0]));
                    for (int k = 0; k < 2; k++) {
                        if (hbd) {
                            for (int i = 0; i < NCOEF; i++)
                                c32[k][i] = coef[i];
                            ((itx16_fn)(k ? fo : fr))(p16[k] + PSTRIDE + 8, PSTRIDE * 2, c32[k], eob, maxv);
                        } else {
                            for (int i = 0; i < NCOEF; i++)
                                c16[k][i] = (int16_t)coef[i];
                            ((itx8_fn)(k ? fo : fr))(p8[k] + PSTRIDE + 8, PSTRIDE, c16[k], eob);
                        }
                    }
                    calls++;
                    for (int i = 0; i < PSTRIDE * PROWS && !bad; i++) {
                        const int a = hbd ? p16[0][i] : p8[0][i], b = hbd ? p16[1][i] : p8[1][i];
                        if (a != b) {
                            say("FAIL itx %d-bit %dx%d %s eob %d: pixel (%d, %d) C %d, SIMD %d\n", bd, w, h,
                                tx_type_names[type], eob, i % PSTRIDE - 8, i / PSTRIDE - 1, a, b);
                            bad = 1;
                        }
                    }
                    for (int i = 0; i < NCOEF && !bad; i++) {
                        const int a = hbd ? c32[0][i] : c16[0][i], b = hbd ? c32[1][i] : c16[1][i];
                        if (a != b) {
                            say("FAIL itx %d-bit %dx%d %s eob %d: coefficient %d left as %d by C, %d by SIMD\n", bd,
                                w, h, tx_type_names[type], eob, i, a, b);
                            bad = 1;
                        }
                    }
                }
                failures += bad;
            }
        }
    }
    say("itx: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

// Cycles per call of the C and the SIMD for each size (DCT_DCT, eob > 0)
static void bench_itx(void)
{
    static int coef[64][NCOEF];
    static int eobs[64];
    static int16_t c16[NCOEF];
    static int32_t c32[NCOEF];
    static uint8_t p8[PSTRIDE * PROWS];
    static uint16_t p16[PSTRIDE * PROWS];
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1InvTxfmDSPContext *const c = hbd ? itx16 : itx8;
        rand_pixels(hbd ? (void *)p16 : (void *)p8, hbd ? 2 : 1, maxv);
        for (int tx = 0; tx < N_RECT_TX_SIZES; tx++) {
            const TxfmInfo *const t = &av1_txfm_dimensions[tx];
            for (int i = 0; i < 64; i++) {
                do
                    eobs[i] = itx_case(bd, tx, coef[i], NCOEF);
                while (!eobs[i]);
            }
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                void *const f = (void *)c[k].itxfm_add[tx][DCT_DCT];
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    for (int i = 0; i < 64; i++) {
                        const int n = imin(4 * t->w, 32) * imin(4 * t->h, 32);
                        if (hbd) {
                            for (int j = 0; j < n; j++)
                                c32[j] = coef[i][j];
                            ((itx16_fn)f)(p16 + PSTRIDE + 8, PSTRIDE * 2, c32, eobs[i], maxv);
                        } else {
                            for (int j = 0; j < n; j++)
                                c16[j] = (int16_t)coef[i][j];
                            ((itx8_fn)f)(p8 + PSTRIDE + 8, PSTRIDE, c16, eobs[i]);
                        }
                    }
                    const uint64_t d = __rdtsc() - t0;
                    best = d < best ? d : best;
                }
                cyc[k] = best / 64;
            }
            say("itx %2d-bit %2dx%-2d DCT_DCT: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, 4 * t->w, 4 * t->h,
                (unsigned long long)cyc[0], (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
    }
}

// --- CDEF ---
typedef void (*cdef8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t (*left)[2], const uint8_t *top,
                         const uint8_t *bottom, int pri, int sec, int dir, int damping, enum CdefEdgeFlags edges);
typedef void (*cdef16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t (*left)[2], const uint16_t *top,
                          const uint16_t *bottom, int pri, int sec, int dir, int damping, enum CdefEdgeFlags edges,
                          int bitdepth_max);
typedef int (*cdir8_fn)(const uint8_t *img, ptrdiff_t stride, unsigned *var);
typedef int (*cdir16_fn)(const uint16_t *img, ptrdiff_t stride, unsigned *var, int bitdepth_max);

#define CS 32 // pixels per row of the CDEF pictures: the block at column 8 of row 2

// n pixels: around one level with a little noise (what CDEF mostly sees), or anything
static void fill_px(void *p, int n, int hbd, int maxv)
{
    const int smooth = rnd() % 4 != 0, base = rrange(0, maxv), spread = 1 + (int)(rnd() % (uint32_t)(maxv / 8 + 1));
    for (int i = 0; i < n; i++) {
        const int v = smooth ? iclip(base + rrange(-spread, spread), 0, maxv) : rrange(0, maxv);
        if (hbd)
            ((uint16_t *)p)[i] = (uint16_t)v;
        else
            ((uint8_t *)p)[i] = (uint8_t)v;
    }
}

static int check_cdef(int iters)
{
    static const int secs[4] = { 0, 1, 2, 4 };
    static uint16_t pic[2][12 * CS], top[2 * CS], bottom[2 * CS], left[8][2];
    static uint8_t pic8[2][12 * CS], top8[2 * CS], bottom8[2 * CS], left8[8][2];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1, b8 = bd - 8;
        const Av1CdefDSPContext *const c = hbd ? cdef16 : cdef8;
        for (int fbi = 0; fbi < 3; fbi++) {
            const int w = fbi ? 4 : 8, h = fbi == 2 ? 4 : 8;
            void *const fr = (void *)c[0].fb[fbi], *const fo = (void *)c[1].fb[fbi];
            if (fr == fo)
                continue;
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                int pri = rnd() % 4 == 0 ? 0 : rrange(1, 15) << b8;
                const int sec = secs[rnd() % 4] << b8;
                if (!pri && !sec)
                    pri = rrange(1, 15) << b8;
                const int dir = (int)(rnd() % 8), damping = rrange(2, 6) + b8;
                const enum CdefEdgeFlags edges = (enum CdefEdgeFlags)(rnd() % 16);
                if (hbd) {
                    fill_px(pic[0], 12 * CS, 1, maxv);
                    fill_px(top, 2 * CS, 1, maxv);
                    fill_px(bottom, 2 * CS, 1, maxv);
                    fill_px(left, 16, 1, maxv);
                    memcpy(pic[1], pic[0], sizeof(pic[0]));
                    for (int k = 0; k < 2; k++)
                        ((cdef16_fn)(k ? fo : fr))(pic[k] + 2 * CS + 8, CS * 2, (const uint16_t(*)[2])left,
                                                   top + 8, bottom + 8, pri, sec, dir, damping, edges, maxv);
                } else {
                    fill_px(pic8[0], 12 * CS, 0, maxv);
                    fill_px(top8, 2 * CS, 0, maxv);
                    fill_px(bottom8, 2 * CS, 0, maxv);
                    fill_px(left8, 16, 0, maxv);
                    memcpy(pic8[1], pic8[0], sizeof(pic8[0]));
                    for (int k = 0; k < 2; k++)
                        ((cdef8_fn)(k ? fo : fr))(pic8[k] + 2 * CS + 8, CS, (const uint8_t(*)[2])left8, top8 + 8,
                                                  bottom8 + 8, pri, sec, dir, damping, edges);
                }
                calls++;
                for (int i = 0; i < 12 * CS && !bad; i++) {
                    const int a = hbd ? pic[0][i] : pic8[0][i], b = hbd ? pic[1][i] : pic8[1][i];
                    if (a != b) {
                        say("FAIL cdef %d-bit %dx%d pri %d sec %d dir %d damping %d edges %d: pixel (%d, %d) C %d, "
                            "SIMD %d\n", bd, w, h, pri, sec, dir, damping, edges, i % CS - 8, i / CS - 2, a, b);
                        bad = 1;
                    }
                }
            }
            failures += bad;
        }
        void *const dr = (void *)c[0].dir, *const dop = (void *)c[1].dir;
        if (dr != dop) {
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                unsigned var[2];
                int d[2];
                if (hbd) {
                    fill_px(pic[0], 8 * CS, 1, maxv);
                    for (int k = 0; k < 2; k++)
                        d[k] = ((cdir16_fn)(k ? dop : dr))(pic[0] + 8, CS * 2, &var[k], maxv);
                } else {
                    fill_px(pic8[0], 8 * CS, 0, maxv);
                    for (int k = 0; k < 2; k++)
                        d[k] = ((cdir8_fn)(k ? dop : dr))(pic8[0] + 8, CS, &var[k]);
                }
                calls++;
                if (d[0] != d[1] || var[0] != var[1]) {
                    say("FAIL cdef_dir %d-bit: C dir %d var %u, SIMD dir %d var %u\n", bd, d[0], var[0], d[1], var[1]);
                    bad = 1;
                }
            }
            failures += bad;
        }
    }
    say("cdef: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_cdef(void)
{
    static uint16_t pic[12 * CS], top[2 * CS], bottom[2 * CS], left[8][2];
    static uint8_t pic8[12 * CS], top8[2 * CS], bottom8[2 * CS], left8[8][2];
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1, b8 = bd - 8;
        const Av1CdefDSPContext *const c = hbd ? cdef16 : cdef8;
        fill_px(pic, 12 * CS, 1, maxv);
        fill_px(top, 2 * CS, 1, maxv);
        fill_px(bottom, 2 * CS, 1, maxv);
        fill_px(left, 16, 1, maxv);
        fill_px(pic8, 12 * CS, 0, maxv);
        fill_px(top8, 2 * CS, 0, maxv);
        fill_px(bottom8, 2 * CS, 0, maxv);
        fill_px(left8, 16, 0, maxv);
        for (int fbi = 0; fbi < 4; fbi++) {
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    unsigned var;
                    for (int i = 0; i < 256; i++) {
                        const int pri = (1 + i % 15) << b8, sec = (i & 3 ? 2 : 0) << b8;
                        if (fbi == 3) {
                            if (hbd)
                                ((cdir16_fn)(void *)c[k].dir)(pic + 8, CS * 2, &var, maxv);
                            else
                                ((cdir8_fn)(void *)c[k].dir)(pic8 + 8, CS, &var);
                        } else if (hbd) {
                            ((cdef16_fn)(void *)c[k].fb[fbi])(pic + 2 * CS + 8, CS * 2, (const uint16_t(*)[2])left, top + 8,
                                                      bottom + 8, pri, sec, i & 7, 5 + b8, (enum CdefEdgeFlags)15, maxv);
                        } else {
                            ((cdef8_fn)(void *)c[k].fb[fbi])(pic8 + 2 * CS + 8, CS, (const uint8_t(*)[2])left8, top8 + 8,
                                                     bottom8 + 8, pri, sec, i & 7, 5, (enum CdefEdgeFlags)15);
                        }
                    }
                    const uint64_t d = __rdtsc() - t0;
                    best = d < best ? d : best;
                }
                cyc[k] = best / 256;
            }
            static const char *const names[4] = { "filter 8x8", "filter 4x8", "filter 4x4", "find_dir" };
            say("cdef %2d-bit %-10s: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, names[fbi], (unsigned long long)cyc[0],
                (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
    }
}

// --- motion compensation: put and prep, 8-tap and scaled; warped ---
typedef void (*put8_fn)(uint8_t *dst, ptrdiff_t dst_stride, const uint8_t *src, ptrdiff_t src_stride, int w, int h,
                        int mx, int my);
typedef void (*put16_fn)(uint16_t *dst, ptrdiff_t dst_stride, const uint16_t *src, ptrdiff_t src_stride, int w,
                         int h, int mx, int my, int bitdepth_max);
typedef void (*prep8_fn)(int16_t *tmp, const uint8_t *src, ptrdiff_t src_stride, int w, int h, int mx, int my);
typedef void (*prep16_fn)(int16_t *tmp, const uint16_t *src, ptrdiff_t src_stride, int w, int h, int mx, int my,
                          int bitdepth_max);
typedef void (*warp8_fn)(uint8_t *dst, ptrdiff_t dst_stride, const uint8_t *src, ptrdiff_t src_stride,
                         const int16_t *abcd, int mx, int my);
typedef void (*warp16_fn)(uint16_t *dst, ptrdiff_t dst_stride, const uint16_t *src, ptrdiff_t src_stride,
                          const int16_t *abcd, int mx, int my, int bitdepth_max);
typedef void (*warp8t_fn)(int16_t *tmp, ptrdiff_t tmp_stride, const uint8_t *src, ptrdiff_t src_stride,
                          const int16_t *abcd, int mx, int my);
typedef void (*warp16t_fn)(int16_t *tmp, ptrdiff_t tmp_stride, const uint16_t *src, ptrdiff_t src_stride,
                           const int16_t *abcd, int mx, int my, int bitdepth_max);

#define MS 160               // pixels per row of the source and destination pictures
#define MROWS (128 + 8)      // rows: the block's and the filter's margins
#define MOFF (3 * MS + 8)    // where the block starts in them
#define NTMP (128 * 128 + 64) // prep's output, then a guard band

// The scaled ones' source: up to two rows and columns per output one, plus the filter's margins
#define SMS 288
#define SROWS (2 * 128 + 24)
#define SOFF (3 * SMS + 8)

typedef void (*put8s_fn)(uint8_t *dst, ptrdiff_t dst_stride, const uint8_t *src, ptrdiff_t src_stride, int w, int h,
                         int mx, int my, int dx, int dy);
typedef void (*put16s_fn)(uint16_t *dst, ptrdiff_t dst_stride, const uint16_t *src, ptrdiff_t src_stride, int w,
                          int h, int mx, int my, int dx, int dy, int bitdepth_max);
typedef void (*prep8s_fn)(int16_t *tmp, const uint8_t *src, ptrdiff_t src_stride, int w, int h, int mx, int my,
                          int dx, int dy);
typedef void (*prep16s_fn)(int16_t *tmp, const uint16_t *src, ptrdiff_t src_stride, int w, int h, int mx, int my,
                           int dx, int dy, int bitdepth_max);

// A source picture of n pixels, rows of stride: noise, flat areas, or 0 and maximum alternating (the 16-bit
// intermediates' extremes)
static void mc_fill(void *buf, int hbd, int maxv, int stride, int n)
{
    const int kind = (int)(rnd() % 4);
    for (int i = 0; i < n; i++) {
        int v;
        if (kind == 0)
            v = rrange(0, maxv);
        else if (kind == 1)
            v = ((i % stride + i / stride) & 1) ? maxv : 0;
        else if (kind == 2)
            v = rnd() & 1 ? maxv : 0;
        else
            v = iclip(maxv / 2 + rrange(-maxv / 8, maxv / 8), 0, maxv);
        if (hbd)
            ((uint16_t *)buf)[i] = (uint16_t)v;
        else
            ((uint8_t *)buf)[i] = (uint8_t)v;
    }
}

static void mc_source(void *buf, int hbd, int maxv)
{
    mc_fill(buf, hbd, maxv, MS, MS * MROWS);
}

// A scaled step in 1/1024 pixel: 2x up, unscaled, 2x down, or anything reference scaling allows (64-2048)
static int mc_step(void)
{
    switch (rnd() % 5) {
    case 0:
        return 512;
    case 1:
        return 1024;
    case 2:
        return 2048;
    case 3:
        return rrange(1024, 2048);
    default:
        return rrange(64, 2048);
    }
}

// Edge extension's and upscaling's pictures: rows of ES pixels (the widest block or row, then a guard band)
#define ES 640
#define EROWS 272

typedef void (*resize8_fn)(uint8_t *dst, ptrdiff_t dst_stride, const uint8_t *src, ptrdiff_t src_stride, int dst_w,
                           int h, int src_w, int dx, int mx);
typedef void (*resize16_fn)(uint16_t *dst, ptrdiff_t dst_stride, const uint16_t *src, ptrdiff_t src_stride,
                            int dst_w, int h, int src_w, int dx, int mx, int bitdepth_max);

// An upscaling as the decoder sets one up (decode.c: scale_fac, get_upscale_x0): a width up to 600 from
// 8/denominator of it (9-16; 1 in 8 cases 2-8, wider steps than the decoder's), sometimes with src_w rounded up
// to 4 as the decoder's is
static void resize_case(int *const dst_w, int *const h, int *const src_w, int *const dx, int *const mx)
{
    *dst_w = rnd() % 2 ? rrange(1, 64) : rrange(1, 600);
    *h = rnd() % 2 ? rrange(1, 8) : rrange(1, 72);
    const int d = rnd() % 8 ? rrange(9, 16) : rrange(2, 8);
    int in_w = (*dst_w * 8 + d / 2) / d;
    in_w = in_w < 1 ? 1 : in_w > 600 ? 600 : in_w;
    *dx = ((in_w << 14) + (*dst_w >> 1)) / *dst_w;
    const int err = *dst_w * *dx - (in_w << 14);
    *mx = ((-((*dst_w - in_w) << 13) + (*dst_w >> 1)) / *dst_w + 128 - (err / 2)) & 0x3fff;
    *src_w = rnd() % 2 ? in_w : (in_w + 3) & ~3;
}

static int check_mc(int iters)
{
    static const char *const names[N_2D_FILTERS] = { // in enum Filter2d's order
        "regular", "regular_smooth", "regular_sharp", "sharp_regular", "sharp_smooth", "sharp", "smooth_regular",
        "smooth", "smooth_sharp", "bilinear",
    };
    static uint16_t ssrc16[SMS * SROWS];
    static uint8_t ssrc8[SMS * SROWS];
    static uint16_t src16[MS * MROWS], dst16[2][MS * MROWS];
    static uint8_t src8[MS * MROWS], dst8[2][MS * MROWS];
    static int16_t tmp[2][NTMP];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        for (int f = 0; f < N_2D_FILTERS; f++) {
            for (int prep = 0; prep < 2; prep++) {
                void *const fr = prep ? (void *)c[0].mct[f] : (void *)c[0].mc[f];
                void *const fo = prep ? (void *)c[1].mct[f] : (void *)c[1].mc[f];
                if (fr == fo)
                    continue;
                tested++;
                int bad = 0;
                for (int it = 0; it < iters && !bad; it++) {
                    const int w = 2 << (rnd() % 7), h = 2 << (rnd() % 7);
                    const int mx = rnd() % 3 ? (int)(rnd() % 16) : 0, my = rnd() % 3 ? (int)(rnd() % 16) : 0;
                    mc_source(hbd ? (void *)src16 : (void *)src8, hbd, maxv);
                    mc_source(hbd ? (void *)dst16[0] : (void *)dst8[0], hbd, maxv);
                    memcpy(dst16[1], dst16[0], sizeof(dst16[0]));
                    memcpy(dst8[1], dst8[0], sizeof(dst8[0]));
                    for (int i = 0; i < NTMP; i++)
                        tmp[0][i] = tmp[1][i] = (int16_t)0x5a5a;
                    for (int k = 0; k < 2; k++) {
                        void *const fn = k ? fo : fr;
                        if (prep && hbd)
                            ((prep16_fn)fn)(tmp[k], src16 + MOFF, MS * 2, w, h, mx, my, maxv);
                        else if (prep)
                            ((prep8_fn)fn)(tmp[k], src8 + MOFF, MS, w, h, mx, my);
                        else if (hbd)
                            ((put16_fn)fn)(dst16[k] + MOFF, MS * 2, src16 + MOFF, MS * 2, w, h, mx, my, maxv);
                        else
                            ((put8_fn)fn)(dst8[k] + MOFF, MS, src8 + MOFF, MS, w, h, mx, my);
                    }
                    calls++;
                    for (int i = 0; i < (prep ? NTMP : MS * MROWS) && !bad; i++) {
                        const int a = prep ? tmp[0][i] : hbd ? dst16[0][i] : dst8[0][i];
                        const int b = prep ? tmp[1][i] : hbd ? dst16[1][i] : dst8[1][i];
                        if (a != b) {
                            const int x = prep ? i % w : (i - MOFF) % MS, y = prep ? i / w : (i - MOFF) / MS;
                            say("FAIL %s_8tap_%s %d-bit %dx%d mx %d my %d: (%d, %d) C %d, SIMD %d\n",
                                prep ? "prep" : "put", names[f], bd, w, h, mx, my, x, y, a, b);
                            bad = 1;
                        }
                    }
                }
                failures += bad;
            }
        }
    }
    // scaled: random steps and start fractions (1/1024 pixel), every size
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        for (int f = 0; f < N_2D_FILTERS; f++) {
            for (int prep = 0; prep < 2; prep++) {
                void *const fr = prep ? (void *)c[0].mct_scaled[f] : (void *)c[0].mc_scaled[f];
                void *const fo = prep ? (void *)c[1].mct_scaled[f] : (void *)c[1].mc_scaled[f];
                if (fr == fo)
                    continue;
                tested++;
                int bad = 0;
                for (int it = 0; it < iters && !bad; it++) {
                    const int w = 2 << (rnd() % 7), h = 2 << (rnd() % 7), dx = mc_step(), dy = mc_step();
                    const int mx = rnd() % 4 ? (int)(rnd() % 1024) : 0, my = rnd() % 4 ? (int)(rnd() % 1024) : 0;
                    mc_fill(hbd ? (void *)ssrc16 : (void *)ssrc8, hbd, maxv, SMS, SMS * SROWS);
                    mc_source(hbd ? (void *)dst16[0] : (void *)dst8[0], hbd, maxv);
                    memcpy(dst16[1], dst16[0], sizeof(dst16[0]));
                    memcpy(dst8[1], dst8[0], sizeof(dst8[0]));
                    for (int i = 0; i < NTMP; i++)
                        tmp[0][i] = tmp[1][i] = (int16_t)0x5a5a;
                    for (int k = 0; k < 2; k++) {
                        void *const fn = k ? fo : fr;
                        if (prep && hbd)
                            ((prep16s_fn)fn)(tmp[k], ssrc16 + SOFF, SMS * 2, w, h, mx, my, dx, dy, maxv);
                        else if (prep)
                            ((prep8s_fn)fn)(tmp[k], ssrc8 + SOFF, SMS, w, h, mx, my, dx, dy);
                        else if (hbd)
                            ((put16s_fn)fn)(dst16[k] + MOFF, MS * 2, ssrc16 + SOFF, SMS * 2, w, h, mx, my, dx, dy,
                                            maxv);
                        else
                            ((put8s_fn)fn)(dst8[k] + MOFF, MS, ssrc8 + SOFF, SMS, w, h, mx, my, dx, dy);
                    }
                    calls++;
                    for (int i = 0; i < (prep ? NTMP : MS * MROWS) && !bad; i++) {
                        const int a = prep ? tmp[0][i] : hbd ? dst16[0][i] : dst8[0][i];
                        const int b = prep ? tmp[1][i] : hbd ? dst16[1][i] : dst8[1][i];
                        if (a != b) {
                            const int x = prep ? i % w : (i - MOFF) % MS, y = prep ? i / w : (i - MOFF) / MS;
                            say("FAIL %s_%s%s_scaled %d-bit %dx%d mx %d my %d dx %d dy %d: (%d, %d) C %d, SIMD %d\n",
                                prep ? "prep" : "put", f == FILTER_2D_BILINEAR ? "" : "8tap_", names[f], bd, w, h,
                                mx, my, dx, dy, x, y, a, b);
                            bad = 1;
                        }
                    }
                }
                failures += bad;
            }
        }
    }
    // warped motion: random affine steps keeping the filter index within the table, as the decoder's do
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        for (int t = 0; t < 2; t++) {
            void *const fr = t ? (void *)c[0].warp8x8t : (void *)c[0].warp8x8;
            void *const fo = t ? (void *)c[1].warp8x8t : (void *)c[1].warp8x8;
            if (fr == fo)
                continue;
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                const int16_t abcd[4] = { (int16_t)rrange(-2048, 2048), (int16_t)rrange(-1024, 1024),
                                          (int16_t)rrange(-2048, 2048), (int16_t)rrange(-1024, 1024) };
                const int mx = rrange(-32768, 32767), my = rrange(-32768, 32767);
                mc_source(hbd ? (void *)src16 : (void *)src8, hbd, maxv);
                mc_source(hbd ? (void *)dst16[0] : (void *)dst8[0], hbd, maxv);
                memcpy(dst16[1], dst16[0], sizeof(dst16[0]));
                memcpy(dst8[1], dst8[0], sizeof(dst8[0]));
                for (int i = 0; i < NTMP; i++)
                    tmp[0][i] = tmp[1][i] = (int16_t)0x5a5a;
                for (int k = 0; k < 2; k++) {
                    void *const fn = k ? fo : fr;
                    if (t && hbd)
                        ((warp16t_fn)fn)(tmp[k], 16, src16 + MOFF, MS * 2, abcd, mx, my, maxv);
                    else if (t)
                        ((warp8t_fn)fn)(tmp[k], 16, src8 + MOFF, MS, abcd, mx, my);
                    else if (hbd)
                        ((warp16_fn)fn)(dst16[k] + MOFF, MS * 2, src16 + MOFF, MS * 2, abcd, mx, my, maxv);
                    else
                        ((warp8_fn)fn)(dst8[k] + MOFF, MS, src8 + MOFF, MS, abcd, mx, my);
                }
                calls++;
                for (int i = 0; i < (t ? 8 * 16 + 64 : MS * MROWS) && !bad; i++) {
                    const int a = t ? tmp[0][i] : hbd ? dst16[0][i] : dst8[0][i];
                    const int b = t ? tmp[1][i] : hbd ? dst16[1][i] : dst8[1][i];
                    if (a != b) {
                        say("FAIL warp_affine_8x8%s %d-bit abcd %d %d %d %d mx %d my %d: element %d C %d, SIMD %d\n",
                            t ? "t" : "", bd, abcd[0], abcd[1], abcd[2], abcd[3], mx, my, i, a, b);
                        bad = 1;
                    }
                }
            }
            failures += bad;
        }
    }
    // edge extension: blocks of every size inside, across and outside each edge of pictures of every size
    static uint16_t epic16[ES * EROWS], edst16[2][ES * EROWS];
    static uint8_t epic8[ES * EROWS], edst8[2][ES * EROWS];
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        void *const fr = (void *)c[0].emu_edge, *const fo = (void *)c[1].emu_edge;
        if (fr == fo)
            continue;
        tested++;
        int bad = 0;
        for (int it = 0; it < iters && !bad; it++) {
            const int bw = rnd() % 2 ? rrange(1, 32) : rrange(1, 320), bh = rnd() % 2 ? rrange(1, 32) : rrange(1, 263);
            const int iw = rnd() % 2 ? rrange(1, 16) : rrange(1, 200), ih = rnd() % 2 ? rrange(1, 16) : rrange(1, 200);
            const int x = rrange(-bw - 16, iw + 16), y = rrange(-bh - 16, ih + 16);
            mc_fill(hbd ? (void *)epic16 : (void *)epic8, hbd, maxv, ES, ES * ih);
            const int n = ES * (bh + 1); // the block's rows and one more
            for (int i = 0; i < n; i++)
                edst16[0][i] = edst16[1][i] = 0x5a5a, edst8[0][i] = edst8[1][i] = 0x5a;
            for (int k = 0; k < 2; k++) {
                void *const fn = k ? fo : fr;
                if (hbd)
                    ((void (*)(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, uint16_t *, ptrdiff_t,
                               const uint16_t *, ptrdiff_t))fn)(bw, bh, iw, ih, x, y, edst16[k], ES * 2, epic16,
                                                                ES * 2);
                else
                    ((void (*)(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, uint8_t *, ptrdiff_t,
                               const uint8_t *, ptrdiff_t))fn)(bw, bh, iw, ih, x, y, edst8[k], ES, epic8, ES);
            }
            calls++;
            for (int i = 0; i < n && !bad; i++) {
                const int a = hbd ? edst16[0][i] : edst8[0][i], b = hbd ? edst16[1][i] : edst8[1][i];
                if (a != b) {
                    say("FAIL emu_edge %d-bit %dx%d at (%d, %d) in %dx%d: (%d, %d) C %d, SIMD %d\n", bd, bw, bh, x,
                        y, iw, ih, i % ES, i / ES, a, b);
                    bad = 1;
                }
            }
        }
        failures += bad;
    }
    // super-resolution upscaling: every width, each scale the decoder allows (8/9 to 8/16) and some it doesn't
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        void *const fr = (void *)c[0].resize, *const fo = (void *)c[1].resize;
        if (fr == fo)
            continue;
        tested++;
        int bad = 0;
        for (int it = 0; it < iters && !bad; it++) {
            int dst_w, h, src_w, dx, mx;
            resize_case(&dst_w, &h, &src_w, &dx, &mx);
            mc_fill(hbd ? (void *)epic16 : (void *)epic8, hbd, maxv, ES, ES * h);
            const int n = ES * (h + 1);
            for (int i = 0; i < n; i++)
                edst16[0][i] = edst16[1][i] = 0x5a5a, edst8[0][i] = edst8[1][i] = 0x5a;
            for (int k = 0; k < 2; k++) {
                void *const fn = k ? fo : fr;
                if (hbd)
                    ((resize16_fn)fn)(edst16[k], ES * 2, epic16, ES * 2, dst_w, h, src_w, dx, mx, maxv);
                else
                    ((resize8_fn)fn)(edst8[k], ES, epic8, ES, dst_w, h, src_w, dx, mx);
            }
            calls++;
            for (int i = 0; i < n && !bad; i++) {
                const int a = hbd ? edst16[0][i] : edst8[0][i], b = hbd ? edst16[1][i] : edst8[1][i];
                if (a != b) {
                    say("FAIL resize %d-bit dst_w %d src_w %d, %d rows, dx %d mx %d: (%d, %d) C %d, SIMD %d\n", bd,
                        dst_w, src_w, h, dx, mx, i % ES, i / ES, a, b);
                    bad = 1;
                }
            }
        }
        failures += bad;
    }
    say("mc: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_mc(void)
{
    static uint16_t src16[MS * MROWS], dst16[MS * MROWS];
    static uint8_t src8[MS * MROWS], dst8[MS * MROWS];
    static int16_t tmp[NTMP];
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        rng = 777;
        mc_source(hbd ? (void *)src16 : (void *)src8, hbd, maxv);
        for (int prep = 0; prep < 2; prep++)
            for (int lw = 2; lw <= 6; lw += 2) {
                const int w = 1 << lw;
                uint64_t cyc[2];
                for (int k = 0; k < 2; k++) {
                    void *const fn = prep ? (void *)c[k].mct[FILTER_2D_8TAP_REGULAR] : (void *)c[k].mc[FILTER_2D_8TAP_REGULAR];
                    uint64_t best = ~0ull;
                    for (int rep = 0; rep < 5; rep++) {
                        const uint64_t t0 = __rdtsc();
                        for (int i = 0; i < 64; i++) {
                            const int mx = 1 + i % 15, my = 1 + (i * 7) % 15; // 2-D, the usual case
                            if (prep && hbd)
                                ((prep16_fn)fn)(tmp, src16 + MOFF, MS * 2, w, w, mx, my, maxv);
                            else if (prep)
                                ((prep8_fn)fn)(tmp, src8 + MOFF, MS, w, w, mx, my);
                            else if (hbd)
                                ((put16_fn)fn)(dst16 + MOFF, MS * 2, src16 + MOFF, MS * 2, w, w, mx, my, maxv);
                            else
                                ((put8_fn)fn)(dst8 + MOFF, MS, src8 + MOFF, MS, w, w, mx, my);
                        }
                        const uint64_t d = __rdtsc() - t0;
                        best = d < best ? d : best;
                    }
                    cyc[k] = best / 64;
                }
                say("mc %2d-bit %s_8tap_regular %2dx%-2d (2-D): C %6llu cycles, SIMD %6llu (%.1fx)\n", bd,
                    prep ? "prep" : "put ", w, w, (unsigned long long)cyc[0], (unsigned long long)cyc[1],
                    (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
            }
        // a whole-pixel motion vector: put is a copy (the C's a memcpy per row)
        for (int lw = 2; lw <= 6; lw++) {
            const int w = 1 << lw;
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                void *const fn = (void *)c[k].mc[FILTER_2D_8TAP_REGULAR];
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    for (int i = 0; i < 64; i++) {
                        if (hbd)
                            ((put16_fn)fn)(dst16 + MOFF, MS * 2, src16 + MOFF + (i & 7), MS * 2, w, w, 0, 0, maxv);
                        else
                            ((put8_fn)fn)(dst8 + MOFF, MS, src8 + MOFF + (i & 7), MS, w, w, 0, 0);
                    }
                    const uint64_t d = __rdtsc() - t0;
                    best = d < best ? d : best;
                }
                cyc[k] = best / 64;
            }
            say("mc %2d-bit put_8tap_regular %2dx%-2d (copy): C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, w, w,
                (unsigned long long)cyc[0], (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
        uint64_t cyc[2];
        const int16_t abcd[4] = { 300, -120, 90, 210 };
        for (int k = 0; k < 2; k++) {
            uint64_t best = ~0ull;
            for (int rep = 0; rep < 5; rep++) {
                const uint64_t t0 = __rdtsc();
                for (int i = 0; i < 64; i++) {
                    if (hbd)
                        ((warp16_fn)(void *)c[k].warp8x8)(dst16 + MOFF, MS * 2, src16 + MOFF, MS * 2, abcd, i * 97,
                                                          i * 31, maxv);
                    else
                        ((warp8_fn)(void *)c[k].warp8x8)(dst8 + MOFF, MS, src8 + MOFF, MS, abcd, i * 97, i * 31);
                }
                const uint64_t d = __rdtsc() - t0;
                best = d < best ? d : best;
            }
            cyc[k] = best / 64;
        }
        say("mc %2d-bit warp_affine_8x8: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, (unsigned long long)cyc[0],
            (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        // scaled, 2x up (step 512) and 2x down (2048)
        for (int prep = 0; prep < 2; prep++)
            for (int lw = 3; lw <= 5; lw += 2)
                for (int step = 512; step <= 2048; step *= 4) {
                    const int w = 1 << lw;
                    for (int k = 0; k < 2; k++) {
                        void *const fn = prep ? (void *)c[k].mct_scaled[FILTER_2D_8TAP_REGULAR]
                                              : (void *)c[k].mc_scaled[FILTER_2D_8TAP_REGULAR];
                        uint64_t best = ~0ull;
                        for (int rep = 0; rep < 5; rep++) {
                            const uint64_t t0 = __rdtsc();
                            for (int i = 0; i < 64; i++) {
                                const int mx = (i * 97) & 1023, my = (i * 389) & 1023;
                                if (prep && hbd)
                                    ((prep16s_fn)fn)(tmp, src16 + MOFF, MS * 2, w, w, mx, my, step, step, maxv);
                                else if (prep)
                                    ((prep8s_fn)fn)(tmp, src8 + MOFF, MS, w, w, mx, my, step, step);
                                else if (hbd)
                                    ((put16s_fn)fn)(dst16 + MOFF, MS * 2, src16 + MOFF, MS * 2, w, w, mx, my, step,
                                                    step, maxv);
                                else
                                    ((put8s_fn)fn)(dst8 + MOFF, MS, src8 + MOFF, MS, w, w, mx, my, step, step);
                            }
                            const uint64_t d = __rdtsc() - t0;
                            best = d < best ? d : best;
                        }
                        cyc[k] = best / 64;
                    }
                    say("mc %2d-bit %s_8tap_regular_scaled %2dx%-2d step %4d: C %6llu cycles, SIMD %6llu (%.1fx)\n",
                        bd, prep ? "prep" : "put ", w, w, step, (unsigned long long)cyc[0],
                        (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
                }
        // edge extension: a 64x64 block's source (71x71) and warp's (15x15) across the picture's corner
        static const int esz[2] = { 71, 15 };
        for (int s = 0; s < 2; s++) {
            const int e = esz[s];
            for (int k = 0; k < 2; k++) {
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    for (int i = 0; i < 64; i++) {
                        const int x = -(i % 8) - 1, y = 136 - e + (i % 5) + 1;
                        if (hbd)
                            ((void (*)(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, uint16_t *,
                                       ptrdiff_t, const uint16_t *, ptrdiff_t))(void *)c[k].emu_edge)(
                                e, e, MS, 136, x, y, dst16, MS * 2, src16, MS * 2);
                        else
                            ((void (*)(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, uint8_t *,
                                       ptrdiff_t, const uint8_t *, ptrdiff_t))(void *)c[k].emu_edge)(
                                e, e, MS, 136, x, y, dst8, MS, src8, MS);
                    }
                    const uint64_t d = __rdtsc() - t0;
                    best = d < best ? d : best;
                }
                cyc[k] = best / 64;
            }
            say("mc %2d-bit emu_edge %dx%d: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, e, e,
                (unsigned long long)cyc[0], (unsigned long long)cyc[1],
                (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
        // upscaling 64 rows to 512 wide from 256 (8/16) and from 341 (8/12)
        static uint16_t rsrc16[ES * 64], rdst16[ES * 64];
        static uint8_t rsrc8[ES * 64], rdst8[ES * 64];
        mc_fill(hbd ? (void *)rsrc16 : (void *)rsrc8, hbd, maxv, ES, ES * 64);
        for (int d = 16; d >= 12; d -= 4) {
            const int dst_w = 512, src_w = (dst_w * 8 + d / 2) / d;
            const int dx = ((src_w << 14) + (dst_w >> 1)) / dst_w, err = dst_w * dx - (src_w << 14);
            const int mx = ((-((dst_w - src_w) << 13) + (dst_w >> 1)) / dst_w + 128 - (err / 2)) & 0x3fff;
            for (int k = 0; k < 2; k++) {
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    for (int i = 0; i < 4; i++) {
                        if (hbd)
                            ((resize16_fn)(void *)c[k].resize)(rdst16, ES * 2, rsrc16, ES * 2, dst_w, 64, src_w, dx,
                                                               mx, maxv);
                        else
                            ((resize8_fn)(void *)c[k].resize)(rdst8, ES, rsrc8, ES, dst_w, 64, src_w, dx, mx);
                    }
                    const uint64_t t = __rdtsc() - t0;
                    best = t < best ? t : best;
                }
                cyc[k] = best / 4;
            }
            say("mc %2d-bit resize 512x64 from %d: C %7llu cycles, SIMD %6llu (%.1fx)\n", bd, src_w,
                (unsigned long long)cyc[0], (unsigned long long)cyc[1],
                (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
    }
}

// --- the deblocking filter: a superblock edge's worth of units ---
typedef void (*lf8_fn)(uint8_t *dst, ptrdiff_t stride, const uint32_t *mask, const uint8_t (*lvl)[4],
                       ptrdiff_t lvl_stride, const Av1FilterLUT *lut, int w);
typedef void (*lf16_fn)(uint16_t *dst, ptrdiff_t stride, const uint32_t *mask, const uint8_t (*lvl)[4],
                        ptrdiff_t lvl_stride, const Av1FilterLUT *lut, int w, int bitdepth_max);

#define LS 152   // pixels per row of the picture
#define LROWS 144
#define LOFF (8 * LS + 8) // the edge's first pixel
#define LB4 34   // units per row of the levels

static int check_lf(int iters)
{
    static uint16_t pic16[2][LS * LROWS];
    static uint8_t pic8[2][LS * LROWS];
    static uint16_t orig16[LS * LROWS];
    static uint8_t orig8[LS * LROWS];
    static uint8_t levels[34 * LB4][4];
    static Av1FilterLUT lut;
    int failures = 0, tested = 0;
    long long calls = 0, changed = 0, wide8 = 0, wide13 = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1LoopFilterDSPContext *const c = hbd ? lf16 : lf8;
        for (int plane = 0; plane < 2; plane++)
            for (int dir = 0; dir < 2; dir++) {
                void *const fr = (void *)c[0].loop_filter_sb[plane][dir], *const fo = (void *)c[1].loop_filter_sb[plane][dir];
                if (fr == fo)
                    continue;
                tested++;
                int bad = 0;
                for (int it = 0; it < iters && !bad; it++) {
                    // the LUT as av1_calc_eih makes it, for a random sharpness
                    const int sharp = (int)(rnd() % 8);
                    for (int level = 0; level < 64; level++) {
                        int limit = level;
                        if (sharp > 0) {
                            limit >>= (sharp + 3) >> 2;
                            limit = imin(limit, 9 - sharp);
                        }
                        limit = imax(limit, 1);
                        lut.i[level] = (uint8_t)limit;
                        lut.e[level] = (uint8_t)(2 * (level + 2) + limit);
                    }
                    // units: each with one width (or none), a level (0: the neighbour's)
                    uint32_t vmask[3] = { 0, 0, 0 };
                    const int nunits = 1 + (int)(rnd() % 32);
                    for (int u = 0; u < nunits; u++) {
                        const int kind = (int)(rnd() % 5);
                        if (kind == 4)
                            continue;
                        const int idx = plane ? kind % 2 : kind % 3;
                        vmask[idx] |= 1u << u;
                    }
                    for (int i = 0; i < 34 * LB4; i++)
                        levels[i][0] = (uint8_t)(rnd() % 5 == 0 ? 0 : rnd() % 64);
                    // pixels: smooth with a step across the edge, or noise
                    const int smooth = rnd() % 4 != 0, base = rrange(0, maxv), step = rrange(-maxv / 16, maxv / 16);
                    const int nk = (int)(rnd() % 4), fl = 1 << (bd - 8); // flat: within F = 2^(bd-8)
                    const int noise = nk == 0 ? 0 : nk == 1 ? fl / 2 : nk == 2 ? fl : 1 + (int)(rnd() % (uint32_t)(maxv / 64 + 2));
                    for (int i = 0; i < LS * LROWS; i++) {
                        const int x = i % LS - 8, y = i / LS - 8;
                        const int across = dir ? y : x; // the side of the edge
                        int v = smooth ? base + (across >= 0 ? step : 0) + rrange(-noise, noise) : rrange(0, maxv);
                        v = iclip(v, 0, maxv);
                        if (hbd)
                            pic16[0][i] = (uint16_t)v;
                        else
                            pic8[0][i] = (uint8_t)v;
                    }
                    memcpy(pic16[1], pic16[0], sizeof(pic16[0]));
                    memcpy(pic8[1], pic8[0], sizeof(pic8[0]));
                    memcpy(orig16, pic16[0], sizeof(orig16));
                    memcpy(orig8, pic8[0], sizeof(orig8));
                    const uint8_t (*const l)[4] = (const uint8_t (*)[4])levels[LB4 + 1];
                    for (int k = 0; k < 2; k++) {
                        if (hbd)
                            ((lf16_fn)(k ? fo : fr))(pic16[k] + LOFF, LS * 2, vmask, l, LB4, &lut, 128, maxv);
                        else
                            ((lf8_fn)(k ? fo : fr))(pic8[k] + LOFF, LS, vmask, l, LB4, &lut, 128);
                    }
                    calls++;
                    if (memcmp(hbd ? (void *)pic16[0] : (void *)pic8[0], hbd ? (void *)orig16 : (void *)orig8, hbd ? sizeof(orig16) : sizeof(orig8)))
                        changed++;
                    for (int i = 0, w8 = 0, w13 = 0; i < LS * LROWS; i++) { // the 8- and 13-tap filters' reach
                        const int across = dir ? i / LS - 8 : i % LS - 8;
                        if ((hbd ? pic16[0][i] != orig16[i] : pic8[0][i] != orig8[i]) && (across == -3 || across == 2) && !w8)
                            wide8++, w8 = 1;
                        if ((hbd ? pic16[0][i] != orig16[i] : pic8[0][i] != orig8[i]) && (across <= -4 || across >= 3) && !w13)
                            wide13++, w13 = 1;
                    }
                    for (int i = 0; i < LS * LROWS && !bad; i++) {
                        const int a = hbd ? pic16[0][i] : pic8[0][i], b = hbd ? pic16[1][i] : pic8[1][i];
                        if (a != b) {
                            say("FAIL loopfilter %d-bit %s %s edges: pixel (%d, %d) C %d, SIMD %d (masks %x %x %x)\n",
                                bd, plane ? "chroma" : "luma", dir ? "horizontal" : "vertical", i % LS - 8,
                                i / LS - 8, a, b, vmask[0], vmask[1], vmask[2]);
                            bad = 1;
                        }
                    }
                }
                failures += bad;
            }
    }
    say("loopfilter: %d functions at 8, 10 and 12 bits, %lld calls each way (%lld changing pixels, %lld 3 from the edge, %lld 4-6 from it), %d failed\n", tested, calls, changed, wide8, wide13, failures);
    return failures;
}

static void bench_lf(void)
{
    static uint16_t pic16[LS * LROWS];
    static uint8_t pic8[LS * LROWS];
    static uint8_t levels[34 * LB4][4];
    static Av1FilterLUT lut;
    for (int level = 0; level < 64; level++) {
        lut.i[level] = (uint8_t)imax(level, 1);
        lut.e[level] = (uint8_t)(2 * (level + 2) + imax(level, 1));
    }
    for (int i = 0; i < 34 * LB4; i++)
        levels[i][0] = (uint8_t)(8 + i % 24);
    const uint8_t (*const l)[4] = (const uint8_t (*)[4])levels[LB4 + 1];
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1LoopFilterDSPContext *const c = hbd ? lf16 : lf8;
        for (int plane = 0; plane < 2; plane++)
            for (int dir = 0; dir < 2; dir++) {
                const uint32_t vmask[3] = { 0x11111111u, plane ? 0xeeeeeeeeu : 0x66666666u, plane ? 0 : 0x88888888u };
                uint64_t cyc[2];
                for (int k = 0; k < 2; k++) {
                    void *const fn = (void *)c[k].loop_filter_sb[plane][dir];
                    uint64_t best = ~0ull;
                    for (int rep = 0; rep < 5; rep++) {
                        rng = 99;
                        for (int i = 0; i < LS * LROWS; i++) { // smooth, so the filters run
                            const int v = maxv / 2 + rrange(-maxv / 128 - 1, maxv / 128 + 1);
                            pic16[i] = (uint16_t)v;
                            pic8[i] = (uint8_t)v;
                        }
                        const uint64_t t0 = __rdtsc();
                        for (int i = 0; i < 8; i++) {
                            if (hbd)
                                ((lf16_fn)fn)(pic16 + LOFF, LS * 2, vmask, l, LB4, &lut, 128, maxv);
                            else
                                ((lf8_fn)fn)(pic8 + LOFF, LS, vmask, l, LB4, &lut, 128);
                        }
                        const uint64_t d = __rdtsc() - t0;
                        best = d < best ? d : best;
                    }
                    cyc[k] = best / 8;
                }
                say("loopfilter %2d-bit %-6s %-10s (32 units): C %6llu cycles, SIMD %6llu (%.1fx)\n", bd,
                    plane ? "chroma" : "luma", dir ? "horizontal" : "vertical", (unsigned long long)cyc[0],
                    (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
            }
    }
}

// --- loop restoration: the Wiener filter over a unit's stripe ---
typedef void (*lr8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t (*left)[4], const uint8_t *lpf, int w, int h,
                       const LooprestorationParams *params, enum LrEdgeFlags edges);
typedef void (*lr16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t (*left)[4], const uint16_t *lpf, int w,
                        int h, const LooprestorationParams *params, enum LrEdgeFlags edges, int bitdepth_max);

#define RS 408         // pixels per row: 8, the unit (up to 384), 16
#define RROWS (64 + 1) // the stripe and a guard row

// Wiener taps as lr_apply sets them: symmetric, in the spec's ranges, the centre making 128
static void wiener_taps(LooprestorationParams *const p, const int hbd, const int five)
{
    for (int k = 0; k < 2; k++) {
        int16_t *const f = p->filter[k];
        f[0] = f[6] = (int16_t)(five ? 0 : rrange(-5, 10));
        f[1] = f[5] = (int16_t)rrange(-23, 8);
        f[2] = f[4] = (int16_t)rrange(-17, 46);
        f[3] = (int16_t)(-(f[0] + f[1] + f[2]) * 2 + (k || hbd ? 128 : 0));
        f[7] = 0;
    }
}

static void lr_fill(void *const buf, const int n, const int hbd, const int maxv)
{
    const int smooth = rnd() % 3 != 0, base = rrange(0, maxv), spread = 1 + (int)(rnd() % (uint32_t)(maxv / 4 + 1));
    for (int i = 0; i < n; i++) {
        const int v = smooth ? iclip(base + rrange(-spread, spread), 0, maxv) : rnd() % 4 == 0 ? (int)(rnd() & 1) * maxv
                                                                                                 : rrange(0, maxv);
        if (hbd)
            ((uint16_t *)buf)[i] = (uint16_t)v;
        else
            ((uint8_t *)buf)[i] = (uint8_t)v;
    }
}

// Self-guided strengths and weights as the decoder reads them for sgr[type] (5x5, 3x3, both); now and then any
// strength, which reaches every clamp of z
static void sgr_params(LooprestorationParams *const p, const int type)
{
    static const int first[3] = { 14, 10, 0 }, count[3] = { 2, 4, 10 };
    const uint16_t *const s = av1_sgr_params[first[type] + rrange(0, count[type] - 1)];
    p->sgr.s0 = s[0];
    p->sgr.s1 = s[1];
    if (rnd() % 4 == 0) {
        p->sgr.s0 = p->sgr.s0 ? (uint32_t)rrange(1, 4095) : 0;
        p->sgr.s1 = p->sgr.s1 ? (uint32_t)rrange(1, 4095) : 0;
    }
    const int w0 = type == 1 ? 0 : rrange(-96, 31), w1 = type == 0 ? iclip(128 - w0, -32, 95) : rrange(-32, 95);
    p->sgr.w0 = (int16_t)w0;
    p->sgr.w1 = (int16_t)(128 - (w0 + w1));
}

static const char *const lr_names[5] = { "wiener7", "wiener5", "sgr5x5", "sgr3x3", "sgrmix" };

static int check_lr(int iters)
{
    static uint16_t pic16[2][RS * RROWS], lpf16[8 * RS], left16[64][4];
    static uint8_t pic8[2][RS * RROWS], lpf8[8 * RS], left8[64][4];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1LoopRestorationDSPContext *const c = hbd ? lr16 : lr8;
        for (int f = 0; f < 5; f++) {
            void *const fr = f < 2 ? (void *)c[0].wiener[f] : (void *)c[0].sgr[f - 2];
            void *const fo = f < 2 ? (void *)c[1].wiener[f] : (void *)c[1].sgr[f - 2];
            if (fr == fo)
                continue;
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                LooprestorationParams params;
                if (f < 2)
                    wiener_taps(&params, hbd, f);
                else
                    sgr_params(&params, f - 2);
                const int w = rnd() % 4 == 0 ? rrange(1, 16) : rrange(1, 384), h = rrange(1, 64);
                const enum LrEdgeFlags edges = (enum LrEdgeFlags)(rnd() % 16);
                const int use_left = 1; // the decoder always has one (lpf rows pass NULL themselves)
                if (hbd) {
                    lr_fill(pic16[0], RS * RROWS, 1, maxv);
                    lr_fill(lpf16, 8 * RS, 1, maxv);
                    lr_fill(left16, 64 * 4, 1, maxv);
                    memcpy(pic16[1], pic16[0], sizeof(pic16[0]));
                    for (int k = 0; k < 2; k++)
                        ((lr16_fn)(k ? fo : fr))(pic16[k] + 8, RS * 2, use_left ? (const uint16_t(*)[4])left16 : NULL,
                                                 lpf16 + 8, w, h, &params, edges, maxv);
                } else {
                    lr_fill(pic8[0], RS * RROWS, 0, maxv);
                    lr_fill(lpf8, 8 * RS, 0, maxv);
                    lr_fill(left8, 64 * 4, 0, maxv);
                    memcpy(pic8[1], pic8[0], sizeof(pic8[0]));
                    for (int k = 0; k < 2; k++)
                        ((lr8_fn)(k ? fo : fr))(pic8[k] + 8, RS, use_left ? (const uint8_t(*)[4])left8 : NULL,
                                                lpf8 + 8, w, h, &params, edges);
                }
                calls++;
                for (int i = 0; i < RS * RROWS && !bad; i++) {
                    const int a = hbd ? pic16[0][i] : pic8[0][i], b = hbd ? pic16[1][i] : pic8[1][i];
                    if (a != b) {
                        say("FAIL %s %d-bit %dx%d edges %d%s: pixel (%d, %d) C %d, SIMD %d\n", lr_names[f], bd, w,
                            h, edges, use_left ? "" : " (no left)", i % RS - 8, i / RS, a, b);
                        bad = 1;
                    }
                }
            }
            failures += bad;
        }
    }
    say("lr: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_lr(void)
{
    static uint16_t pic16[RS * RROWS], lpf16[8 * RS], left16[64][4];
    static uint8_t pic8[RS * RROWS], lpf8[8 * RS], left8[64][4];
    for (int bd = 8; bd <= 10; bd += 2)
        for (int f = 0; f < 5; f++) {
            if (f == 1)
                continue; // the 5-tap Wiener is the 7-tap one with a zero tap
            const int hbd = bd > 8, maxv = (1 << bd) - 1;
            const Av1LoopRestorationDSPContext *const c = hbd ? lr16 : lr8;
            rng = 4242;
            LooprestorationParams params;
            if (f < 2)
                wiener_taps(&params, hbd, 0);
            else
                sgr_params(&params, f - 2);
            lr_fill(lpf16, 8 * RS, 1, maxv);
            lr_fill(left16, 64 * 4, 1, maxv);
            lr_fill(lpf8, 8 * RS, 0, maxv);
            lr_fill(left8, 64 * 4, 0, maxv);
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                void *const fn = f < 2 ? (void *)c[k].wiener[0] : (void *)c[k].sgr[f - 2];
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    lr_fill(pic16, RS * RROWS, 1, maxv);
                    lr_fill(pic8, RS * RROWS, 0, maxv);
                    const uint64_t t0 = __rdtsc();
                    if (hbd)
                        ((lr16_fn)fn)(pic16 + 8, RS * 2, (const uint16_t(*)[4])left16, lpf16 + 8, 64, 64, &params,
                                      (enum LrEdgeFlags)15, maxv);
                    else
                        ((lr8_fn)fn)(pic8 + 8, RS, (const uint8_t(*)[4])left8, lpf8 + 8, 64, 64, &params,
                                     (enum LrEdgeFlags)15);
                    const uint64_t d = __rdtsc() - t0;
                    best = d < best ? d : best;
                }
                cyc[k] = best;
            }
            say("lr %2d-bit %-7s 64x64: C %7llu cycles, SIMD %7llu (%.1fx)\n", bd, f ? lr_names[f] : "wiener",
                (unsigned long long)cyc[0], (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
}

// --- intra prediction: every predictor, chroma from luma, palette ---
typedef void (*ip8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t *tl, int w, int h, int angle, int mw, int mh);
typedef void (*ip16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t *tl, int w, int h, int angle, int mw, int mh,
                        int bitdepth_max);
typedef void (*cflac8_fn)(int16_t *ac, const uint8_t *y, ptrdiff_t stride, int w_pad, int h_pad, int cw, int ch);
typedef void (*cflac16_fn)(int16_t *ac, const uint16_t *y, ptrdiff_t stride, int w_pad, int h_pad, int cw, int ch);
typedef void (*cfl8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t *tl, int w, int h, const int16_t *ac, int alpha);
typedef void (*cfl16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t *tl, int w, int h, const int16_t *ac,
                         int alpha, int bitdepth_max);
typedef void (*pal8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t *pal, const uint8_t *idx, int w, int h);
typedef void (*pal16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t *pal, const uint8_t *idx, int w, int h);

#define IPS 80          // pixels per row of the test picture: 8 of guard band, a block up to 64 wide, 8 more
#define IPROWS (64 + 2) // a guard row above and below
#define IP_FUNCS 22

static const char *const ip_names[IP_FUNCS] = {
    "dc",       "dc_128",   "dc_top",     "dc_left",    "h",          "v",   "paeth",   "smooth",
    "smooth_v", "smooth_h", "z1",         "z2",         "z3",         "filter", "cfl_ac_420", "cfl_ac_422",
    "cfl_ac_444", "cfl",    "cfl_128",    "cfl_top",    "cfl_left",   "pal",
};
static const int ip_modes[14] = { DC_PRED,     DC_128_PRED,   TOP_DC_PRED,   LEFT_DC_PRED, HOR_PRED,
                                  VERT_PRED,   PAETH_PRED,    SMOOTH_PRED,   SMOOTH_V_PRED, SMOOTH_H_PRED,
                                  Z1_PRED,     Z2_PRED,       Z3_PRED,       FILTER_PRED };
static const int cfl_modes[4] = { DC_PRED, DC_128_PRED, TOP_DC_PRED, LEFT_DC_PRED };

// The directional angles of zone 1 (zones 2 and 3 add 90 and 180)
static const int z_angles[27] = { 3,  6,  9,  14, 17, 20, 23, 26, 29, 32, 36, 39, 42, 45,
                                  48, 51, 54, 58, 61, 64, 67, 70, 73, 76, 81, 84, 87 };

static void *ip_fn(const Av1IntraPredDSPContext *const c, const int f)
{
    return f < 14 ? (void *)c->intra_pred[ip_modes[f]]
         : f < 17 ? (void *)c->cfl_ac[f - 14]
         : f < 21 ? (void *)c->cfl_pred[cfl_modes[f - 17]]
                  : (void *)c->pal_pred;
}

// A block size: each side 4 .. 1 << max_log2, neither more than 4 times the other
static void ip_size(int *const w, int *const h, const int max_log2)
{
    const int lw = rrange(2, max_log2);
    const int lh = rrange(imax(2, lw - 2), imin(max_log2, lw + 2));
    *w = 1 << lw, *h = 1 << lh;
}

// One call of function f of context c (k: which picture and AC buffer)
static void ip_call(const Av1IntraPredDSPContext *const c, const int f, const int hbd, const int maxv, void *const pic,
                    const void *const edge, const void *const luma, int16_t *const ac, const int16_t *const acin,
                    const void *const pal, const uint8_t *const idx, const int w, const int h, const int angle,
                    const int mw, const int mh, const int alpha, const int w_pad, const int h_pad)
{
    void *const fn = ip_fn(c, f);
    if (hbd) {
        uint16_t *const d = (uint16_t *)pic + IPS + 8;
        const uint16_t *const tl = (const uint16_t *)edge + 128;
        if (f < 14)
            ((ip16_fn)fn)(d, IPS * 2, tl, w, h, angle, mw, mh, maxv);
        else if (f < 17)
            ((cflac16_fn)fn)(ac, luma, 64 * 2, w_pad, h_pad, w, h);
        else if (f < 21)
            ((cfl16_fn)fn)(d, IPS * 2, tl, w, h, acin, alpha, maxv);
        else
            ((pal16_fn)fn)(d, IPS * 2, pal, idx, w, h);
    } else {
        uint8_t *const d = (uint8_t *)pic + IPS + 8;
        const uint8_t *const tl = (const uint8_t *)edge + 128;
        if (f < 14)
            ((ip8_fn)fn)(d, IPS, tl, w, h, angle, mw, mh);
        else if (f < 17)
            ((cflac8_fn)fn)(ac, luma, 64, w_pad, h_pad, w, h);
        else if (f < 21)
            ((cfl8_fn)fn)(d, IPS, tl, w, h, acin, alpha);
        else
            ((pal8_fn)fn)(d, IPS, pal, idx, w, h);
    }
}

static int check_ipred(int iters)
{
    static uint16_t pic16[2][IPS * IPROWS], edge16[257], luma16[64 * 64], pal16[8];
    static uint8_t pic8[2][IPS * IPROWS], edge8[257], luma8[64 * 64], pal8[8], idx[64 * 64 / 2];
    static int16_t ac[2][32 * 32 + 16], acin[32 * 32];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1IntraPredDSPContext *const c = hbd ? ip16 : ip8;
        for (int f = 0; f < IP_FUNCS; f++) {
            if (ip_fn(&c[0], f) == ip_fn(&c[1], f))
                continue;
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                int w, h;
                ip_size(&w, &h, f == 13 || (f >= 14 && f < 21) ? 5 : 6); // filter and chroma from luma: up to 32
                int angle = 0;
                if (f >= 10 && f <= 12)
                    angle = z_angles[rnd() % 27] + 90 * (f - 10);
                else if (f == 13)
                    angle = rrange(0, 4);
                angle |= (int)(rnd() & 1) << 9 | (int)(rnd() & 1) << 10; // smooth neighbours, edge filtering
                const int mw = rrange(1, 2 * w), mh = rrange(1, 2 * h), alpha = rrange(-16, 16);
                const int w_pad = rrange(0, w / 4 - 1), h_pad = rrange(0, h / 4 - 1);
                void *const edge = hbd ? (void *)edge16 : (void *)edge8, *const luma = hbd ? (void *)luma16 : (void *)luma8;
                void *const pal = hbd ? (void *)pal16 : (void *)pal8;
                lr_fill(edge, 257, hbd, maxv);
                lr_fill(luma, 64 * 64, hbd, maxv);
                lr_fill(pal, 8, hbd, maxv);
                for (int i = 0; i < 64 * 64 / 2; i++)
                    idx[i] = (uint8_t)((rnd() & 7) | (rnd() & 7) << 4);
                for (int i = 0; i < 32 * 32; i++)
                    acin[i] = (int16_t)(rnd() % 4 ? rrange(-8 * maxv, 8 * maxv) : (int)(rnd() & 0xffff) - 32768);
                lr_fill(hbd ? (void *)pic16[0] : (void *)pic8[0], IPS * IPROWS, hbd, maxv);
                memcpy(pic16[1], pic16[0], sizeof(pic16[0]));
                memcpy(pic8[1], pic8[0], sizeof(pic8[0]));
                for (int i = 0; i < 32 * 32 + 16; i++)
                    ac[0][i] = ac[1][i] = (int16_t)rnd();
                for (int k = 0; k < 2; k++)
                    ip_call(&c[k], f, hbd, maxv, hbd ? (void *)pic16[k] : (void *)pic8[k], edge, luma, ac[k], acin, pal,
                            idx, w, h, angle, mw, mh, alpha, w_pad, h_pad);
                calls++;
                for (int i = 0; i < IPS * IPROWS && !bad; i++) {
                    const int a = hbd ? pic16[0][i] : pic8[0][i], b = hbd ? pic16[1][i] : pic8[1][i];
                    if (a != b) {
                        say("FAIL %s %d-bit %dx%d angle %d (max %dx%d, alpha %d): pixel (%d, %d) C %d, SIMD %d\n",
                            ip_names[f], bd, w, h, angle, mw, mh, alpha, i % IPS - 8, i / IPS - 1, a, b);
                        bad = 1;
                    }
                }
                for (int i = 0; i < 32 * 32 + 16 && !bad; i++)
                    if (ac[0][i] != ac[1][i]) {
                        say("FAIL %s %d-bit %dx%d pad %d,%d: ac[%d] C %d, SIMD %d\n", ip_names[f], bd, w, h, w_pad,
                            h_pad, i, ac[0][i], ac[1][i]);
                        bad = 1;
                    }
            }
            failures += bad;
        }
    }
    say("ipred: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_ipred(void)
{
    static uint16_t pic16[IPS * IPROWS], edge16[257], luma16[64 * 64], pal16[8];
    static uint8_t pic8[IPS * IPROWS], edge8[257], luma8[64 * 64], pal8[8], idx[64 * 64 / 2];
    static int16_t ac[32 * 32 + 16], acin[32 * 32];
    static const int sizes[3] = { 4, 8, 32 };
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1IntraPredDSPContext *const c = hbd ? ip16 : ip8;
        rng = 4242;
        void *const edge = hbd ? (void *)edge16 : (void *)edge8, *const luma = hbd ? (void *)luma16 : (void *)luma8;
        void *const pal = hbd ? (void *)pal16 : (void *)pal8, *const pic = hbd ? (void *)pic16 : (void *)pic8;
        lr_fill(edge, 257, hbd, maxv);
        lr_fill(luma, 64 * 64, hbd, maxv);
        lr_fill(pal, 8, hbd, maxv);
        for (int i = 0; i < 64 * 64 / 2; i++)
            idx[i] = (uint8_t)((rnd() & 7) | (rnd() & 7) << 4);
        for (int i = 0; i < 32 * 32; i++)
            acin[i] = (int16_t)rrange(-8 * maxv, 8 * maxv);
        for (int f = 0; f < IP_FUNCS; f++)
            for (int s = 0; s < 3; s++) {
                const int w = sizes[s], h = sizes[s];
                // directional: 45 degrees into each zone with edge filtering, and at 4x4 a shallow angle that upsamples
                const int angle = f >= 10 && f <= 12 ? ((s ? 45 : 87) + 90 * (f - 10)) | 1 << 10 : 0;
                uint64_t cyc[2];
                for (int k = 0; k < 2; k++) {
                    uint64_t best = ~0ull;
                    for (int rep = 0; rep < 5; rep++) {
                        const uint64_t t0 = __rdtsc();
                        for (int r = 0; r < 16; r++)
                            ip_call(&c[k], f, hbd, maxv, pic, edge, luma, ac, acin, pal, idx, w, h, angle, w, h, 9, 0,
                                    0);
                        const uint64_t d = (__rdtsc() - t0) / 16;
                        best = d < best ? d : best;
                    }
                    cyc[k] = best;
                }
                say("ipred %2d-bit %-10s %2dx%-2d: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, ip_names[f], w, h,
                    (unsigned long long)cyc[0], (unsigned long long)cyc[1],
                    (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
            }
    }
}

// --- compound prediction and blending ---
typedef void (*avg8_fn)(uint8_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h);
typedef void (*avg16_fn)(uint16_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                         int bitdepth_max);
typedef void (*wavg8_fn)(uint8_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                         int weight);
typedef void (*wavg16_fn)(uint16_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                          int weight, int bitdepth_max);
typedef void (*mask8_fn)(uint8_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                         const uint8_t *mask);
typedef void (*mask16_fn)(uint16_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                          const uint8_t *mask, int bitdepth_max);
typedef void (*wmask8_fn)(uint8_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                          uint8_t *mask, int sign);
typedef void (*wmask16_fn)(uint16_t *dst, ptrdiff_t stride, const int16_t *t1, const int16_t *t2, int w, int h,
                           uint8_t *mask, int sign, int bitdepth_max);
typedef void (*blend8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t *tmp, int w, int h, const uint8_t *mask);
typedef void (*blend16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t *tmp, int w, int h, const uint8_t *mask);
typedef void (*blenddir8_fn)(uint8_t *dst, ptrdiff_t stride, const uint8_t *tmp, int w, int h);
typedef void (*blenddir16_fn)(uint16_t *dst, ptrdiff_t stride, const uint16_t *tmp, int w, int h);

#define CP_FUNCS 9
#define NCP (128 * 128 + 64) // a block's intermediates (or mask), then a guard band

static const char *const cp_names[CP_FUNCS] = {
    "avg", "w_avg", "mask", "w_mask_444", "w_mask_422", "w_mask_420", "blend", "blend_v", "blend_h",
};

static void *cp_fn(const Av1MCDSPContext *const c, const int f)
{
    void *const fns[CP_FUNCS] = { (void *)c->avg,       (void *)c->w_avg,     (void *)c->mask,
                                  (void *)c->w_mask[0], (void *)c->w_mask[1], (void *)c->w_mask[2],
                                  (void *)c->blend,     (void *)c->blend_v,   (void *)c->blend_h };
    return fns[f];
}

// A block size the decoder can ask for (dav1d's checkasm's): powers of 2 up to 4:1, 4..128 (blend: 4..32)
static void cp_size(const int f, int *const w, int *const h)
{
    if (f == 7 || f == 8) { // OBMC: 2..32 wide and 2..128 tall (blend_v), 2..128 and 2..32 (blend_h)
        const int a = 2 << (rnd() % 5), b = 2 << (rnd() % 7);
        *w = f == 7 ? a : b;
        *h = f == 7 ? b : a;
        return;
    }
    const int lmax = f == 6 ? 5 : 7; // blend: up to 32
    const int lw = 2 + (int)(rnd() % (unsigned)(lmax - 1));
    const int lo = imax(lw - 2, 2), hi = imin(lw + 2, lmax);
    *w = 1 << lw;
    *h = 1 << rrange(lo, hi);
}

// Intermediates for a w x h block: the C's prep of a random picture, any 16-bit values, the extremes, or pixels
// scaled as prep scales them, with a little noise
static void cp_tmp(int16_t *const t, const int w, const int h, const int hbd, const int maxv,
                   const Av1MCDSPContext *const c, void *const src)
{
    const int kind = (int)(rnd() % 4), ib = hbd ? 14 - (maxv == 1023 ? 10 : 12) : 4, bias = hbd ? 8192 : 0;
    static const int16_t ext[12] = { -32768, -32767, -16384, -8193, -8192, -1, 0, 1, 8191, 16383, 32766, 32767 };
    if (kind == 0) {
        const int f = (int)(rnd() % N_2D_FILTERS), mx = (int)(rnd() % 16), my = (int)(rnd() % 16);
        mc_source(src, hbd, maxv);
        if (hbd)
            ((prep16_fn)(void *)c[0].mct[f])(t, (uint16_t *)src + MOFF, MS * 2, w, h, mx, my, maxv);
        else
            ((prep8_fn)(void *)c[0].mct[f])(t, (uint8_t *)src + MOFF, MS, w, h, mx, my);
        return;
    }
    for (int i = 0; i < w * h; i++) {
        if (kind == 1)
            t[i] = (int16_t)rnd();
        else if (kind == 2)
            t[i] = ext[rnd() % 12];
        else
            t[i] = (int16_t)iclip((rrange(0, maxv) << ib) - bias + rrange(-64, 64), -32768, 32767);
    }
}

static void cp_call(const Av1MCDSPContext *const c, const int f, const int hbd, const int maxv, void *const dst,
                    const int16_t *const t1, const int16_t *const t2, const void *const bt, const int w, const int h,
                    const uint8_t *const min, uint8_t *const mout, const int weight, const int sign)
{
    void *const fn = cp_fn(c, f);
    const ptrdiff_t stride = hbd ? MS * 2 : MS;
    uint16_t *const d16 = (uint16_t *)dst + MOFF;
    uint8_t *const d8 = (uint8_t *)dst + MOFF;
    switch (f) {
    case 0:
        if (hbd)
            ((avg16_fn)fn)(d16, stride, t1, t2, w, h, maxv);
        else
            ((avg8_fn)fn)(d8, stride, t1, t2, w, h);
        break;
    case 1:
        if (hbd)
            ((wavg16_fn)fn)(d16, stride, t1, t2, w, h, weight, maxv);
        else
            ((wavg8_fn)fn)(d8, stride, t1, t2, w, h, weight);
        break;
    case 2:
        if (hbd)
            ((mask16_fn)fn)(d16, stride, t1, t2, w, h, min, maxv);
        else
            ((mask8_fn)fn)(d8, stride, t1, t2, w, h, min);
        break;
    case 3:
    case 4:
    case 5:
        if (hbd)
            ((wmask16_fn)fn)(d16, stride, t1, t2, w, h, mout, sign, maxv);
        else
            ((wmask8_fn)fn)(d8, stride, t1, t2, w, h, mout, sign);
        break;
    case 6:
        if (hbd)
            ((blend16_fn)fn)(d16, stride, bt, w, h, min);
        else
            ((blend8_fn)fn)(d8, stride, bt, w, h, min);
        break;
    default:
        if (hbd)
            ((blenddir16_fn)fn)(d16, stride, bt, w, h);
        else
            ((blenddir8_fn)fn)(d8, stride, bt, w, h);
        break;
    }
}

static int check_comp(int iters)
{
    static uint16_t dst16[2][MS * MROWS], src16[MS * MROWS], bt16[NCP];
    static uint8_t dst8[2][MS * MROWS], src8[MS * MROWS], bt8[NCP], min[NCP], mout[2][NCP];
    static int16_t t1[NCP], t2[NCP];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        void *const src = hbd ? (void *)src16 : (void *)src8, *const bt = hbd ? (void *)bt16 : (void *)bt8;
        for (int f = 0; f < CP_FUNCS; f++) {
            if (cp_fn(&c[0], f) == cp_fn(&c[1], f))
                continue;
            tested++;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                int w, h;
                cp_size(f, &w, &h);
                const int weight = rrange(0, 16), sign = (int)(rnd() & 1), mkind = (int)(rnd() % 4);
                if (f < 6) {
                    cp_tmp(t1, w, h, hbd, maxv, c, src);
                    cp_tmp(t2, w, h, hbd, maxv, c, src);
                }
                for (int i = 0; i < NCP; i++) {
                    min[i] = (uint8_t)(mkind == 0 ? rrange(0, 64) : mkind == 1 ? (int)(rnd() & 1) * 64 : mkind == 2 ? 0 : 64);
                    mout[0][i] = mout[1][i] = 0xa5;
                }
                lr_fill(bt, NCP, hbd, maxv);
                mc_source(hbd ? (void *)dst16[0] : (void *)dst8[0], hbd, maxv);
                memcpy(dst16[1], dst16[0], sizeof(dst16[0]));
                memcpy(dst8[1], dst8[0], sizeof(dst8[0]));
                for (int k = 0; k < 2; k++)
                    cp_call(&c[k], f, hbd, maxv, hbd ? (void *)dst16[k] : (void *)dst8[k], t1, t2, bt, w, h, min,
                            mout[k], weight, sign);
                calls++;
                for (int i = 0; i < MS * MROWS && !bad; i++) {
                    const int a = hbd ? dst16[0][i] : dst8[0][i], b = hbd ? dst16[1][i] : dst8[1][i];
                    if (a != b) {
                        say("FAIL %s %d-bit %dx%d weight %d sign %d: (%d, %d) C %d, SIMD %d\n", cp_names[f], bd, w, h,
                            weight, sign, (i - MOFF) % MS, (i - MOFF) / MS, a, b);
                        bad = 1;
                    }
                }
                for (int i = 0; i < NCP && !bad; i++)
                    if (mout[0][i] != mout[1][i]) {
                        say("FAIL %s %d-bit %dx%d sign %d: mask byte %d C %d, SIMD %d\n", cp_names[f], bd, w, h, sign,
                            i, mout[0][i], mout[1][i]);
                        bad = 1;
                    }
            }
            failures += bad;
        }
    }
    say("comp: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_comp(void)
{
    static uint16_t dst16[MS * MROWS], bt16[NCP];
    static uint8_t dst8[MS * MROWS], bt8[NCP], min[NCP], mout[NCP];
    static int16_t t1[NCP], t2[NCP];
    static const int sizes[3] = { 8, 16, 32 };
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1, ib = 4, bias = hbd ? 8192 : 0; // ib: 4 at 8 and 10 bits
        const Av1MCDSPContext *const c = hbd ? mc16 : mc8;
        void *const bt = hbd ? (void *)bt16 : (void *)bt8, *const dst = hbd ? (void *)dst16 : (void *)dst8;
        rng = 2468;
        for (int i = 0; i < NCP; i++) {
            t1[i] = (int16_t)((rrange(0, maxv) << ib) - bias);
            t2[i] = (int16_t)((rrange(0, maxv) << ib) - bias);
            min[i] = (uint8_t)rrange(0, 64);
        }
        lr_fill(bt, NCP, hbd, maxv);
        mc_source(dst, hbd, maxv);
        for (int f = 0; f < CP_FUNCS; f++)
            for (int s = 0; s < 3; s++) {
                const int w = sizes[s], h = sizes[s];
                uint64_t cyc[2];
                for (int k = 0; k < 2; k++) {
                    uint64_t best = ~0ull;
                    for (int rep = 0; rep < 5; rep++) {
                        const uint64_t t0 = __rdtsc();
                        for (int r = 0; r < 16; r++)
                            cp_call(&c[k], f, hbd, maxv, dst, t1, t2, bt, w, h, min, mout, 11, r & 1);
                        const uint64_t d = (__rdtsc() - t0) / 16;
                        best = d < best ? d : best;
                    }
                    cyc[k] = best;
                }
                say("comp %2d-bit %-10s %2dx%-2d: C %6llu cycles, SIMD %6llu (%.1fx)\n", bd, cp_names[f], w, h,
                    (unsigned long long)cyc[0], (unsigned long long)cyc[1],
                    (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
            }
    }
}

// --- film grain ---
typedef void (*ggy8_fn)(int8_t buf[][GRAIN_WIDTH], const Av1FilmGrainData *data);
typedef void (*ggy16_fn)(int16_t buf[][GRAIN_WIDTH], const Av1FilmGrainData *data, int bitdepth_max);
typedef void (*gguv8_fn)(int8_t buf[][GRAIN_WIDTH], const int8_t buf_y[][GRAIN_WIDTH], const Av1FilmGrainData *data,
                         intptr_t uv);
typedef void (*gguv16_fn)(int16_t buf[][GRAIN_WIDTH], const int16_t buf_y[][GRAIN_WIDTH],
                          const Av1FilmGrainData *data, intptr_t uv, int bitdepth_max);
typedef void (*fgy8_fn)(uint8_t *dst, const uint8_t *src, ptrdiff_t stride, const Av1FilmGrainData *data, size_t pw,
                        const uint8_t *scaling, const int8_t lut[][GRAIN_WIDTH], int bh, int row_num);
typedef void (*fgy16_fn)(uint16_t *dst, const uint16_t *src, ptrdiff_t stride, const Av1FilmGrainData *data,
                         size_t pw, const uint8_t *scaling, const int16_t lut[][GRAIN_WIDTH], int bh, int row_num,
                         int bitdepth_max);
typedef void (*fguv8_fn)(uint8_t *dst, const uint8_t *src, ptrdiff_t stride, const Av1FilmGrainData *data, size_t pw,
                         const uint8_t *scaling, const int8_t lut[][GRAIN_WIDTH], int bh, int row_num,
                         const uint8_t *luma, ptrdiff_t luma_stride, int uv_pl, int is_id);
typedef void (*fguv16_fn)(uint16_t *dst, const uint16_t *src, ptrdiff_t stride, const Av1FilmGrainData *data,
                          size_t pw, const uint8_t *scaling, const int16_t lut[][GRAIN_WIDTH], int bh, int row_num,
                          const uint16_t *luma, ptrdiff_t luma_stride, int uv_pl, int is_id, int bitdepth_max);

#define FG_FUNCS 8
#define NLUT ((GRAIN_HEIGHT + 1) * GRAIN_WIDTH) // a template, with the decoder's spare row
#define FGS 192                                 // chroma pixels per row (luma: twice)
#define FGROWS 32

static const char *const fg_names[FG_FUNCS] = { "grain_y",  "grain_uv_420", "grain_uv_422", "grain_uv_444",
                                                "fgy",      "fguv_420",     "fguv_422",     "fguv_444" };

static void *fg_fn(const Av1FilmGrainDSPContext *const c, const int f)
{
    if (f == 0)
        return (void *)c->generate_grain_y;
    if (f < 4)
        return (void *)c->generate_grain_uv[f - 1];
    return f == 4 ? (void *)c->fgy_32x32xn : (void *)c->fguv_32x32xn[f - 5];
}

// Film grain parameters as a frame header can have them; the taps either any or small
static void fg_data(Av1FilmGrainData *const d)
{
    memset(d, 0, sizeof(*d));
    const int big = (int)(rnd() & 1);
    d->seed = rnd() & 0xffff;
    d->num_y_points = rnd() % 4 == 0 ? 0 : rrange(1, 14);
    d->chroma_scaling_from_luma = rnd() % 3 == 0;
    d->num_uv_points[0] = rrange(0, 10);
    d->num_uv_points[1] = rrange(0, 10);
    d->scaling_shift = rrange(8, 11);
    d->ar_coeff_lag = rrange(0, 3);
    for (int i = 0; i < 24; i++)
        d->ar_coeffs_y[i] = (int8_t)(big ? rrange(-128, 127) : rrange(-24, 24));
    for (int i = 0; i < 25; i++) {
        d->ar_coeffs_uv[0][i] = (int8_t)(big ? rrange(-128, 127) : rrange(-24, 24));
        d->ar_coeffs_uv[1][i] = (int8_t)(big ? rrange(-128, 127) : rrange(-24, 24));
    }
    d->ar_coeff_shift = (uint64_t)rrange(6, 9);
    d->grain_scale_shift = rrange(0, 3);
    for (int i = 0; i < 2; i++) {
        d->uv_mult[i] = rrange(-128, 127);
        d->uv_luma_mult[i] = rrange(-128, 127);
        d->uv_offset[i] = rrange(-256, 255);
    }
    d->overlap_flag = (int)(rnd() & 1);
    d->clip_to_restricted_range = rnd() % 4 == 0;
}

// A template: the C's for these parameters, or (with any) any entries in the grain's range
static void fg_lut(void *const lut, const int any, const Av1FilmGrainDSPContext *const c,
                   const Av1FilmGrainData *const d, const int hbd, const int maxv)
{
    const int ctr = 128 << (hbd ? (maxv == 1023 ? 2 : 4) : 0);
    for (int i = 0; i < NLUT; i++) {
        const int v = rrange(-ctr, ctr - 1);
        if (hbd)
            ((int16_t *)lut)[i] = (int16_t)v;
        else
            ((int8_t *)lut)[i] = (int8_t)v;
    }
    if (any)
        return;
    if (hbd)
        ((ggy16_fn)fg_fn(c, 0))(lut, d, maxv);
    else
        ((ggy8_fn)fg_fn(c, 0))(lut, d);
}

static void fg_call(const Av1FilmGrainDSPContext *const c, const int f, const int hbd, const int maxv, void *const out,
                    const void *const lut_y, const Av1FilmGrainData *const d, void *const dst, const void *const src,
                    const ptrdiff_t stride, const int pw, const uint8_t *const scaling, const int bh,
                    const int row_num, const void *const luma, const ptrdiff_t lstride, const int uv, const int is_id)
{
    void *const fn = fg_fn(c, f);
    if (f == 0) {
        if (hbd)
            ((ggy16_fn)fn)(out, d, maxv);
        else
            ((ggy8_fn)fn)(out, d);
    } else if (f < 4) {
        if (hbd)
            ((gguv16_fn)fn)(out, lut_y, d, uv, maxv);
        else
            ((gguv8_fn)fn)(out, lut_y, d, uv);
    } else if (f == 4) {
        if (hbd)
            ((fgy16_fn)fn)(dst, src, stride, d, (size_t)pw, scaling, lut_y, bh, row_num, maxv);
        else
            ((fgy8_fn)fn)(dst, src, stride, d, (size_t)pw, scaling, lut_y, bh, row_num);
    } else {
        if (hbd)
            ((fguv16_fn)fn)(dst, src, stride, d, (size_t)pw, scaling, lut_y, bh, row_num, luma, lstride, uv, is_id,
                            maxv);
        else
            ((fguv8_fn)fn)(dst, src, stride, d, (size_t)pw, scaling, lut_y, bh, row_num, luma, lstride, uv, is_id);
    }
}

static int check_fg(int iters)
{
    static int16_t lut[NLUT], out[2][NLUT];
    static uint16_t src[FGS * FGROWS], dst[2][FGS * FGROWS], luma[2 * FGS * 2 * FGROWS];
    static uint8_t scaling[4096];
    int failures = 0, tested = 0;
    long long calls = 0;
    for (int bd = 8; bd <= 12; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1, ps = 1 << hbd;
        const Av1FilmGrainDSPContext *const c = hbd ? fg16 : fg8;
        for (int f = 0; f < FG_FUNCS; f++) {
            if (fg_fn(&c[0], f) == fg_fn(&c[1], f))
                continue;
            tested++;
            const int sx = f == 5 || f == 6 || f == 1 || f == 2, sy = f == 5 || f == 1;
            int bad = 0;
            for (int it = 0; it < iters && !bad; it++) {
                Av1FilmGrainData d;
                fg_data(&d);
                const int uv = (int)(rnd() & 1), is_id = (int)(rnd() & 1);
                // the picture: a row of blocks, the stride a whole number of blocks as the C asserts
                const int pw = f < 5 ? rrange(1, FGS) : rrange(1, FGS >> sx);
                const int bh = rrange(1, FG_BLOCK_SIZE >> (f > 4 ? sy : 0));
                const int spx = ((pw + 31) & ~31) + (rnd() % 4 == 0 && pw <= FGS - 64 ? 32 : 0);
                const ptrdiff_t stride = (ptrdiff_t)spx * ps, lstride = stride << sx;
                const int row_num = rnd() % 4 == 0 ? 0 : rrange(1, 400);
                fg_lut(lut, f > 0 && rnd() % 2, &c[0], &d, hbd, maxv);
                for (int i = 0; i < 4096; i++)
                    scaling[i] = (uint8_t)(rnd() % 3 == 0 ? rrange(0, 255) : rrange(0, 40));
                lr_fill(src, FGS * FGROWS, hbd, maxv);
                lr_fill(luma, 2 * FGS * 2 * FGROWS, hbd, maxv);
                if (hbd) { // past the row's width, a picture's padding may hold anything, beyond the bit depth too
                    for (int y = 0; y < FGROWS; y++)
                        for (int x = pw; x < spx; x++)
                            src[y * spx + x] = (uint16_t)rnd();
                    for (int y = 0; y < 2 * FGROWS; y++)
                        for (int x = pw << sx; x < spx << sx; x++)
                            luma[y * (spx << sx) + x] = (uint16_t)rnd();
                }
                lr_fill(dst[0], FGS * FGROWS, hbd, maxv);
                memcpy(dst[1], dst[0], sizeof(dst[0]));
                for (int i = 0; i < NLUT; i++)
                    out[0][i] = out[1][i] = 0x5a5a;
                for (int k = 0; k < 2; k++)
                    fg_call(&c[k], f, hbd, maxv, out[k], lut, &d, dst[k], src, stride, pw, scaling, bh, row_num, luma,
                            lstride, uv, is_id);
                calls++;
                for (int i = 0; i < NLUT && !bad; i++) {
                    const int a = hbd ? out[0][i] : ((const int8_t *)out[0])[i];
                    const int b = hbd ? out[1][i] : ((const int8_t *)out[1])[i];
                    if (a != b) {
                        say("FAIL %s %d-bit lag %d luma %d: entry (%d, %d) C %d, SIMD %d\n", fg_names[f], bd,
                            d.ar_coeff_lag, d.num_y_points > 0, i % GRAIN_WIDTH, i / GRAIN_WIDTH, a, b);
                        bad = 1;
                    }
                }
                for (int i = 0; i < FGS * FGROWS && !bad; i++) {
                    const int a = hbd ? dst[0][i] : ((const uint8_t *)dst[0])[i];
                    const int b = hbd ? dst[1][i] : ((const uint8_t *)dst[1])[i];
                    if (a != b) {
                        say("FAIL %s %d-bit %dx%d row %d overlap %d csfl %d: (%d, %d) C %d, SIMD %d\n", fg_names[f], bd,
                            pw, bh, row_num, d.overlap_flag, d.chroma_scaling_from_luma, i % spx, i / spx, a, b);
                        bad = 1;
                    }
                }
            }
            failures += bad;
        }
    }
    say("fg: %d functions at 8, 10 and 12 bits, %lld calls each way, %d failed\n", tested, calls, failures);
    return failures;
}

static void bench_fg(void)
{
    static int16_t lut[NLUT], out[NLUT];
    static uint16_t src[1920 * 32], dst[1920 * 32], luma[1920 * 32];
    static uint8_t scaling[4096];
    for (int bd = 8; bd <= 10; bd += 2) {
        const int hbd = bd > 8, maxv = (1 << bd) - 1;
        const Av1FilmGrainDSPContext *const c = hbd ? fg16 : fg8;
        rng = 1357;
        Av1FilmGrainData d;
        fg_data(&d);
        d.ar_coeff_lag = 3;
        d.num_y_points = 8;
        d.overlap_flag = 1;
        d.chroma_scaling_from_luma = 0;
        for (int i = 0; i < 24; i++)
            d.ar_coeffs_y[i] = (int8_t)rrange(-12, 12);
        for (int i = 0; i < 25; i++)
            d.ar_coeffs_uv[0][i] = (int8_t)rrange(-12, 12);
        fg_lut(lut, 0, &c[0], &d, hbd, maxv);
        for (int i = 0; i < 4096; i++)
            scaling[i] = (uint8_t)rrange(0, 60);
        lr_fill(src, 1920 * 32, hbd, maxv);
        lr_fill(luma, 1920 * 32, hbd, maxv);
        for (int f = 0; f < FG_FUNCS; f++) {
            const int sx = f == 5 || f == 6 || f == 1 || f == 2, sy = f == 5 || f == 1;
            // a 1920-wide row of blocks: luma, or chroma at its subsampling
            const int pw = f < 5 ? 1920 : 1920 >> sx, bh = f < 5 ? 32 : 32 >> sy;
            const ptrdiff_t stride = (ptrdiff_t)pw << hbd;
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 5; rep++) {
                    const uint64_t t0 = __rdtsc();
                    for (int r = 0; r < 4; r++)
                        fg_call(&c[k], f, hbd, maxv, out, lut, &d, dst, src, stride, pw, scaling, bh, 1 + r, luma,
                                stride << sx, 0, 0);
                    const uint64_t t = (__rdtsc() - t0) / 4;
                    best = t < best ? t : best;
                }
                cyc[k] = best;
            }
            say("fg %2d-bit %-12s: C %8llu cycles, SIMD %8llu (%.1fx)%s\n", bd, fg_names[f],
                (unsigned long long)cyc[0], (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1),
                f < 4 ? ", a template" : ", a row of blocks 1920 wide");
        }
        // the luma template at each lag (0: the random values alone)
        for (int lag = 0; lag <= 3; lag++) {
            Av1FilmGrainData dl = d;
            dl.ar_coeff_lag = lag;
            uint64_t cyc[2];
            for (int k = 0; k < 2; k++) {
                uint64_t best = ~0ull;
                for (int rep = 0; rep < 9; rep++) {
                    const uint64_t t0 = __rdtsc();
                    fg_call(&c[k], 0, hbd, maxv, out, lut, &dl, dst, src, 0, 0, scaling, 0, 0, luma, 0, 0, 0);
                    const uint64_t t = __rdtsc() - t0;
                    best = t < best ? t : best;
                }
                cyc[k] = best;
            }
            say("fg %2d-bit grain_y lag %d: C %8llu cycles, SIMD %8llu (%.1fx)\n", bd, lag, (unsigned long long)cyc[0],
                (unsigned long long)cyc[1], (double)cyc[0] / (double)(cyc[1] ? cyc[1] : 1));
        }
    }
}

// Limits the SIMD side to these CPU flags (AV1_X86_CPU_FLAG_*), to check the
// SSE4.1 versions of functions that also have AVX2 ones
__declspec(dllexport) void av1simd_set_mask(unsigned mask)
{
    simd_mask = mask;
    inited = 0;
}

// Runs one group's checks (iters random cases per function) into report; the
// number of functions that failed, or -1 for an unknown group.
__declspec(dllexport) int av1simd_check(const char *group, int iters, unsigned seed, char *report, int cap)
{
    init();
    rep = report, rep_cap = cap, rep_len = 0;
    report[0] = 0;
    rng = 0x9e3779b97f4a7c15ull ^ seed;
    if (same(group, "itx"))
        return check_itx(iters);
    if (same(group, "cdef"))
        return check_cdef(iters);
    if (same(group, "mc"))
        return check_mc(iters);
    if (same(group, "lf"))
        return check_lf(iters);
    if (same(group, "lr"))
        return check_lr(iters);
    if (same(group, "ipred"))
        return check_ipred(iters);
    if (same(group, "comp"))
        return check_comp(iters);
    if (same(group, "fg"))
        return check_fg(iters);
    return -1;
}

// Times one group's functions, C against SIMD, into report.
__declspec(dllexport) int av1simd_bench(const char *group, char *report, int cap)
{
    init();
    rep = report, rep_cap = cap, rep_len = 0;
    report[0] = 0;
    rng = 12345;
    if (same(group, "itx")) {
        bench_itx();
        return 0;
    }
    if (same(group, "cdef")) {
        bench_cdef();
        return 0;
    }
    if (same(group, "mc")) {
        bench_mc();
        return 0;
    }
    if (same(group, "lf")) {
        bench_lf();
        return 0;
    }
    if (same(group, "lr")) {
        bench_lr();
        return 0;
    }
    if (same(group, "ipred")) {
        bench_ipred();
        return 0;
    }
    if (same(group, "comp")) {
        bench_comp();
        return 0;
    }
    if (same(group, "fg")) {
        bench_fg();
        return 0;
    }
    return -1;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h, (void)reason, (void)reserved;
    return TRUE;
}
