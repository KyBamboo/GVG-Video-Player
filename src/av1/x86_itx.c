// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// x86_itx.c - GVG Player: the AV1 inverse transforms (itx_tmpl.c's
// inv_txfm_add_c and itx_1d.c's 1-D transforms) in AVX2, at every bit depth.
// Same steps and arithmetic as the C, eight rows or columns at a time in
// 32-bit lanes: the row pass reads eight rows of the (column-major)
// coefficients at once, the rounded and clipped results are transposed 8x8
// into rows, and the column pass works down eight columns at once, adding to
// the picture. The 1-D transforms (x86_itx_1d.h) are itx_1d.c's expressions
// on vectors, so every lane gets the C's value, whatever the input. DC-only
// blocks compute their DC as the C does and add it eight or sixteen pixels at
// a time. The lossless Walsh-Hadamard transform stays with the C. All of it is
// intrinsics (the helpers below), so GCC and Microsoft's compiler both build it.
#include "config.h"

#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "attributes.h"
#include "cpu.h"
#include "intops.h"
#include "itx_1d.h"
#include "levels.h"
#include "scan.h"
#include "tables.h"

void av1_itx_dsp_init_x86_8bpc(void *itxfm_add);
void av1_itx_dsp_init_x86_16bpc(void *itxfm_add);

#pragma GCC push_options
#pragma GCC target("avx2")

// Eight int32 lanes. Vectors only ever pass between always-inline functions
// or through memory: 32-byte values in the Windows x64 calling convention go
// by hidden pointers.
typedef __m256i v8;
typedef void (*vitx_1d_fn)(v8 *c, ptrdiff_t stride, int min, int max);
#ifdef _MSC_VER
#define VINLINE static __forceinline
#else
#define VINLINE static inline __attribute__((always_inline))
#endif

VINLINE v8 vdup(const int x) {
    return _mm256_set1_epi32(x);
}

VINLINE v8 vclip(const v8 a, const v8 mn, const v8 mx) {
    return _mm256_min_epi32(_mm256_max_epi32(a, mn), mx);
}

// The C's int arithmetic, lane by lane (32-bit, wrapping; arithmetic shifts):
// what x86_itx_1d.h's statements are written with
VINLINE v8 vadd(const v8 a, const v8 b) {
    return _mm256_add_epi32(a, b);
}

VINLINE v8 vsub(const v8 a, const v8 b) {
    return _mm256_sub_epi32(a, b);
}

VINLINE v8 vneg(const v8 a) {
    return _mm256_sub_epi32(_mm256_setzero_si256(), a);
}

// a * k for a constant k (the identity transforms' 2 and 4 as shifts, as the
// compilers would; each case's shift count a constant, as the intrinsic wants)
VINLINE v8 vmul(const v8 a, const int k) {
    if (k == 2)
        return _mm256_slli_epi32(a, 1);
    if (k == 4)
        return _mm256_slli_epi32(a, 2);
    if (k == 8)
        return _mm256_slli_epi32(a, 3);
    return _mm256_mullo_epi32(a, _mm256_set1_epi32(k));
}

// a >> n, a << n for a constant n
#define vsra(a, n) _mm256_srai_epi32(a, n)
#define vsll(a, n) _mm256_slli_epi32(a, n)

// a >> n for an n known only when running
VINLINE v8 vsra_var(const v8 a, const int n) {
    return _mm256_sra_epi32(a, _mm_cvtsi32_si128(n));
}

#define CLIP_SETUP const v8 vmn = vdup(min), vmx = vdup(max)
#include "x86_itx_1d.h"

// r[0..7] transposed in place: r[k] lane j becomes r[j] lane k
VINLINE void transpose8(v8 *const r) {
    const __m256i t0 = _mm256_unpacklo_epi32(r[0], r[1]);
    const __m256i t1 = _mm256_unpackhi_epi32(r[0], r[1]);
    const __m256i t2 = _mm256_unpacklo_epi32(r[2], r[3]);
    const __m256i t3 = _mm256_unpackhi_epi32(r[2], r[3]);
    const __m256i t4 = _mm256_unpacklo_epi32(r[4], r[5]);
    const __m256i t5 = _mm256_unpackhi_epi32(r[4], r[5]);
    const __m256i t6 = _mm256_unpacklo_epi32(r[6], r[7]);
    const __m256i t7 = _mm256_unpackhi_epi32(r[6], r[7]);
    const __m256i u0 = _mm256_unpacklo_epi64(t0, t2), u1 = _mm256_unpackhi_epi64(t0, t2);
    const __m256i u2 = _mm256_unpacklo_epi64(t1, t3), u3 = _mm256_unpackhi_epi64(t1, t3);
    const __m256i u4 = _mm256_unpacklo_epi64(t4, t6), u5 = _mm256_unpackhi_epi64(t4, t6);
    const __m256i u6 = _mm256_unpacklo_epi64(t5, t7), u7 = _mm256_unpackhi_epi64(t5, t7);
    r[0] = _mm256_permute2x128_si256(u0, u4, 0x20);
    r[1] = _mm256_permute2x128_si256(u1, u5, 0x20);
    r[2] = _mm256_permute2x128_si256(u2, u6, 0x20);
    r[3] = _mm256_permute2x128_si256(u3, u7, 0x20);
    r[4] = _mm256_permute2x128_si256(u0, u4, 0x31);
    r[5] = _mm256_permute2x128_si256(u1, u5, 0x31);
    r[6] = _mm256_permute2x128_si256(u2, u6, 0x31);
    r[7] = _mm256_permute2x128_si256(u3, u7, 0x31);
}

// n (4 or 8) coefficients, 16 bits (hbd 0) or 32, as lanes (the rest 0)
VINLINE v8 load_coefs(const void *const p, const int n, const int hbd) {
    if (hbd)
        return n == 8 ? _mm256_loadu_si256((const __m256i *)p)
                      : _mm256_inserti128_si256(_mm256_setzero_si256(), _mm_loadu_si128((const __m128i *)p), 0);
    return _mm256_cvtepi16_epi32(n == 8 ? _mm_loadu_si128((const __m128i *)p) : _mm_loadl_epi64((const __m128i *)p));
}

// n (4 or 8) pixels of a row plus the lanes of v, clipped to [0, bitdepth_max]
VINLINE void add_pixels(void *const dst, const v8 v, const int n, const int hbd, const int bitdepth_max) {
    if (hbd) {
        uint16_t *const d = dst;
        const __m128i px = n == 8 ? _mm_loadu_si128((const __m128i *)d) : _mm_loadl_epi64((const __m128i *)d);
        const v8 s = vclip(vadd(_mm256_cvtepu16_epi32(px), v), vdup(0), vdup(bitdepth_max));
        const __m128i r = _mm_packus_epi32(_mm256_castsi256_si128(s), _mm256_extracti128_si256(s, 1));
        if (n == 8)
            _mm_storeu_si128((__m128i *)d, r);
        else
            _mm_storel_epi64((__m128i *)d, r);
    } else {
        uint8_t *const d = dst;
        int32_t x4;
        __m128i px;
        if (n == 8) {
            px = _mm_loadl_epi64((const __m128i *)d);
        } else {
            memcpy(&x4, d, 4);
            px = _mm_cvtsi32_si128(x4);
        }
        const __m256i s = _mm256_add_epi32(_mm256_cvtepu8_epi32(px), v);
        const __m128i w = _mm_packs_epi32(_mm256_castsi256_si128(s), _mm256_extracti128_si256(s, 1));
        const __m128i b = _mm_packus_epi16(w, w);
        if (n == 8) {
            _mm_storel_epi64((__m128i *)d, b);
        } else {
            x4 = _mm_cvtsi128_si32(b);
            memcpy(d, &x4, 4);
        }
    }
}

// dc added to a w x h block (the DC-only case)
VINLINE void add_dc(void *const dst, const ptrdiff_t stride, const int w, const int h, const int dc,
                    const int hbd, const int bitdepth_max) {
    if (hbd) {
        const v8 v = vdup(dc);
        for (int y = 0; y < h; y++) {
            uint16_t *const d = (uint16_t *)((char *)dst + y * stride);
            for (int x = 0; x < w; x += 8)
                add_pixels(d + x, v, w < 8 ? 4 : 8, 1, bitdepth_max);
        }
        return;
    }
    // |dc| <= 1025 here, so pixel + dc fits 16 bits and packus is the clip to [0, 255]
    const __m128i v = _mm_set1_epi16((short)dc);
    for (int y = 0; y < h; y++) {
        uint8_t *const d = (uint8_t *)dst + y * stride;
        if (w >= 16) {
            for (int x = 0; x < w; x += 16) {
                const __m128i p = _mm_loadu_si128((const __m128i *)(d + x)), z = _mm_setzero_si128();
                const __m128i lo = _mm_add_epi16(_mm_unpacklo_epi8(p, z), v);
                const __m128i hi = _mm_add_epi16(_mm_unpackhi_epi8(p, z), v);
                _mm_storeu_si128((__m128i *)(d + x), _mm_packus_epi16(lo, hi));
            }
        } else {
            add_pixels(d, vdup(dc), w, 0, 255);
        }
    }
}

// inv_txfm_add_c: hbd 0 for 8-bit pictures (16-bit coefficients), 1 above
VINLINE void inv_txfm_add(void *dst, const ptrdiff_t stride, void *const coeff, const int eob, const int tx, const int shift,
             const enum TxfmType txtp, const int hbd, const int bitdepth_max)
{
    const TxfmInfo *const t_dim = &av1_txfm_dimensions[tx];
    const int w = 4 * t_dim->w, h = 4 * t_dim->h;
    const int has_dconly = txtp == DCT_DCT;
    const int is_rect2 = w * 2 == h || h * 2 == w;
    const int rnd = (1 << shift) >> 1;
    const size_t csz = hbd ? 4 : 2;

    if (eob < has_dconly) {
        int dc = hbd ? ((int32_t *)coeff)[0] : ((int16_t *)coeff)[0];
        if (hbd)
            ((int32_t *)coeff)[0] = 0;
        else
            ((int16_t *)coeff)[0] = 0;
        if (is_rect2)
            dc = (dc * 181 + 128) >> 8;
        dc = (dc * 181 + 128) >> 8;
        dc = (dc + rnd) >> shift;
        dc = (dc * 181 + 128 + 2048) >> 12;
        add_dc(dst, stride, w, h, dc, hbd, bitdepth_max);
        return;
    }

    const uint8_t *const txtps = av1_tx1d_types[txtp];
    const vitx_1d_fn first_1d_fn = vtx1d_fns[t_dim->lw][txtps[0]];
    const vitx_1d_fn second_1d_fn = vtx1d_fns[t_dim->lh][txtps[1]];
    const int sh = imin(h, 32), sw = imin(w, 32);
    int row_clip_min, col_clip_min;
    if (hbd) {
        row_clip_min = (int)((unsigned)~bitdepth_max << 7);
        col_clip_min = (int)((unsigned)~bitdepth_max << 5);
    } else {
        row_clip_min = INT16_MIN;
        col_clip_min = INT16_MIN;
    }
    const int row_clip_max = ~row_clip_min;
    const int col_clip_max = ~col_clip_min;

    int last_nonzero_col; // in first 1d itx
    if (txtps[1] == IDENTITY && txtps[0] != IDENTITY) {
        last_nonzero_col = imin(sh - 1, eob);
    } else if (txtps[0] == IDENTITY && txtps[1] != IDENTITY) {
        last_nonzero_col = eob >> (t_dim->lw + 2);
    } else {
        last_nonzero_col = av1_last_nonzero_col_from_eob[tx][eob];
    }

    ALIGN(int32_t tmp[64 * 64], 32); // the rows after the first pass, w apart
    ALIGN(v8 c[64], 32);
    const v8 lane = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const v8 cmin = vdup(col_clip_min), cmax = vdup(col_clip_max), vrnd = vdup(rnd);
    const int nr = sh < 8 ? 4 : 8; // rows in a group
    int y0 = 0;
    for (; y0 <= last_nonzero_col; y0 += 8) {
        // lanes: rows y0.. (coefficient x of row y is at y + x * sh)
        for (int x = 0; x < sw; x++) {
            c[x] = load_coefs((const char *)coeff + (size_t)(y0 + x * sh) * csz, nr, hbd);
            if (is_rect2)
                c[x] = vsra(vadd(vmul(c[x], 181), vdup(128)), 8);
        }
        for (int x = sw; x < 8; x++)
            c[x] = vdup(0);
        first_1d_fn(c, 1, row_clip_min, row_clip_max);
        // rows past the last nonzero one are zero, as the C leaves them; then
        // the rounding and clip between the passes
        const v8 past = _mm256_cmpgt_epi32(lane, vdup(last_nonzero_col - y0));
        for (int x = 0; x < w; x++)
            c[x] = vclip(vsra_var(vadd(_mm256_andnot_si256(past, c[x]), vrnd), shift), cmin, cmax);
        for (int x0 = 0; x0 < w; x0 += 8) {
            transpose8(&c[x0]);
            for (int r = 0; r < nr; r++) {
                if (w >= 8)
                    _mm256_store_si256((__m256i *)&tmp[(y0 + r) * w + x0], c[x0 + r]);
                else
                    _mm_store_si128((__m128i *)&tmp[(y0 + r) * w], _mm256_castsi256_si128(c[r]));
            }
        }
    }
    if (y0 < sh)
        memset(&tmp[y0 * w], 0, sizeof(*tmp) * (size_t)(sh - y0) * (size_t)w);
    memset(coeff, 0, csz * (size_t)sw * (size_t)sh);

    const int nc = w < 8 ? 4 : 8; // columns in a group
    for (int x0 = 0; x0 < w; x0 += 8) {
        for (int y = 0; y < sh; y++)
            c[y] = nc == 8 ? _mm256_load_si256((const __m256i *)&tmp[y * w + x0])
                           : _mm256_inserti128_si256(_mm256_setzero_si256(),
                                                     _mm_load_si128((const __m128i *)&tmp[y * w]), 0);
        second_1d_fn(c, 1, col_clip_min, col_clip_max);
        for (int y = 0; y < h; y++)
            add_pixels((char *)dst + y * stride + (size_t)x0 * (hbd ? 2 : 1), vsra(vadd(c[y], vdup(8)), 4), nc, hbd,
                       bitdepth_max);
    }
}

static NOINLINE void inv_txfm_add_8bpc(uint8_t *const dst, const ptrdiff_t stride, int16_t *const coeff,
                                       const int eob, const int tx, const int shift, const enum TxfmType txtp)
{
    inv_txfm_add(dst, stride, coeff, eob, tx, shift, txtp, 0, 255);
}

static NOINLINE void inv_txfm_add_16bpc(uint16_t *const dst, const ptrdiff_t stride, int32_t *const coeff,
                                        const int eob, const int tx, const int shift, const enum TxfmType txtp,
                                        const int bitdepth_max)
{
    inv_txfm_add(dst, stride, coeff, eob, tx, shift, txtp, 1, bitdepth_max);
}

// As itx_tmpl.c's inv_txfm_fn: the same names, types and shifts
#define inv_txfm_fn(type1, type2, type, pfx, w, h, shift)                                                       \
static void inv_txfm_add_##type1##_##type2##_##w##x##h##_8bpc_avx2(uint8_t *dst, const ptrdiff_t stride,       \
                                                                 int16_t *const coeff, const int eob)         \
{                                                                                                               \
    inv_txfm_add_8bpc(dst, stride, coeff, eob, pfx##TX_##w##X##h, shift, type);                                \
}                                                                                                               \
static void inv_txfm_add_##type1##_##type2##_##w##x##h##_16bpc_avx2(uint16_t *dst, const ptrdiff_t stride,     \
                                                                  int32_t *const coeff, const int eob,        \
                                                                  const int bitdepth_max)                     \
{                                                                                                               \
    inv_txfm_add_16bpc(dst, stride, coeff, eob, pfx##TX_##w##X##h, shift, type, bitdepth_max);                 \
}

#define inv_txfm_fn64(pfx, w, h, shift) \
inv_txfm_fn(dct, dct, DCT_DCT, pfx, w, h, shift)

#define inv_txfm_fn32(pfx, w, h, shift) \
inv_txfm_fn64(pfx, w, h, shift) \
inv_txfm_fn(identity, identity, IDTX, pfx, w, h, shift)

#define inv_txfm_fn16(pfx, w, h, shift) \
inv_txfm_fn32(pfx, w, h, shift) \
inv_txfm_fn(adst,     dct,      ADST_DCT,          pfx,  w, h, shift) \
inv_txfm_fn(dct,      adst,     DCT_ADST,          pfx, w, h, shift) \
inv_txfm_fn(adst,     adst,     ADST_ADST,         pfx, w, h, shift) \
inv_txfm_fn(dct,      flipadst, DCT_FLIPADST,      pfx, w, h, shift) \
inv_txfm_fn(flipadst, dct,      FLIPADST_DCT,      pfx, w, h, shift) \
inv_txfm_fn(adst,     flipadst, ADST_FLIPADST,     pfx, w, h, shift) \
inv_txfm_fn(flipadst, adst,     FLIPADST_ADST,     pfx, w, h, shift) \
inv_txfm_fn(flipadst, flipadst, FLIPADST_FLIPADST, pfx, w, h, shift) \
inv_txfm_fn(identity, dct,      H_DCT,             pfx, w, h, shift) \
inv_txfm_fn(dct,      identity, V_DCT,             pfx, w, h, shift) \

#define inv_txfm_fn84(pfx, w, h, shift) \
inv_txfm_fn16(pfx, w, h, shift) \
inv_txfm_fn(identity, flipadst, H_FLIPADST, pfx, w, h, shift) \
inv_txfm_fn(flipadst, identity, V_FLIPADST, pfx, w, h, shift) \
inv_txfm_fn(identity, adst,     H_ADST,     pfx, w, h, shift) \
inv_txfm_fn(adst,     identity, V_ADST,     pfx, w, h, shift) \

inv_txfm_fn84( ,  4,  4, 0)
inv_txfm_fn84(R,  4,  8, 0)
inv_txfm_fn84(R,  4, 16, 1)
inv_txfm_fn84(R,  8,  4, 0)
inv_txfm_fn84( ,  8,  8, 1)
inv_txfm_fn84(R,  8, 16, 1)
inv_txfm_fn32(R,  8, 32, 2)
inv_txfm_fn84(R, 16,  4, 1)
inv_txfm_fn84(R, 16,  8, 1)
inv_txfm_fn16( , 16, 16, 2)
inv_txfm_fn32(R, 16, 32, 1)
inv_txfm_fn64(R, 16, 64, 2)
inv_txfm_fn32(R, 32,  8, 2)
inv_txfm_fn32(R, 32, 16, 1)
inv_txfm_fn32( , 32, 32, 2)
inv_txfm_fn64(R, 32, 64, 1)
inv_txfm_fn64(R, 64, 16, 2)
inv_txfm_fn64(R, 64, 32, 1)
inv_txfm_fn64( , 64, 64, 2)

#pragma GCC pop_options

// The C's assignments (itx_tmpl.c's assign_itx_all_fn*), our functions in their places
typedef void (*any_fn)(void);
#define assign_itx_all_fn64(w, h, pfx, bd) \
    t[pfx##TX_##w##X##h][DCT_DCT  ] = (any_fn)inv_txfm_add_dct_dct_##w##x##h##_##bd##_avx2

#define assign_itx_all_fn32(w, h, pfx, bd) \
    assign_itx_all_fn64(w, h, pfx, bd); \
    t[pfx##TX_##w##X##h][IDTX] = (any_fn)inv_txfm_add_identity_identity_##w##x##h##_##bd##_avx2

#define assign_itx_all_fn16(w, h, pfx, bd) \
    assign_itx_all_fn32(w, h, pfx, bd); \
    t[pfx##TX_##w##X##h][DCT_ADST ] = (any_fn)inv_txfm_add_adst_dct_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][ADST_DCT ] = (any_fn)inv_txfm_add_dct_adst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][ADST_ADST] = (any_fn)inv_txfm_add_adst_adst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][ADST_FLIPADST] = (any_fn)inv_txfm_add_flipadst_adst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][FLIPADST_ADST] = (any_fn)inv_txfm_add_adst_flipadst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][DCT_FLIPADST] = (any_fn)inv_txfm_add_flipadst_dct_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][FLIPADST_DCT] = (any_fn)inv_txfm_add_dct_flipadst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][FLIPADST_FLIPADST] = (any_fn)inv_txfm_add_flipadst_flipadst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][H_DCT] = (any_fn)inv_txfm_add_dct_identity_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][V_DCT] = (any_fn)inv_txfm_add_identity_dct_##w##x##h##_##bd##_avx2

#define assign_itx_all_fn84(w, h, pfx, bd) \
    assign_itx_all_fn16(w, h, pfx, bd); \
    t[pfx##TX_##w##X##h][H_FLIPADST] = (any_fn)inv_txfm_add_flipadst_identity_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][V_FLIPADST] = (any_fn)inv_txfm_add_identity_flipadst_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][H_ADST] = (any_fn)inv_txfm_add_adst_identity_##w##x##h##_##bd##_avx2; \
    t[pfx##TX_##w##X##h][V_ADST] = (any_fn)inv_txfm_add_identity_adst_##w##x##h##_##bd##_avx2

#define assign_all(bd) \
    assign_itx_all_fn84( 4,  4,  , bd); \
    assign_itx_all_fn84( 4,  8, R, bd); \
    assign_itx_all_fn84( 4, 16, R, bd); \
    assign_itx_all_fn84( 8,  4, R, bd); \
    assign_itx_all_fn84( 8,  8,  , bd); \
    assign_itx_all_fn84( 8, 16, R, bd); \
    assign_itx_all_fn32( 8, 32, R, bd); \
    assign_itx_all_fn84(16,  4, R, bd); \
    assign_itx_all_fn84(16,  8, R, bd); \
    assign_itx_all_fn16(16, 16,  , bd); \
    assign_itx_all_fn32(16, 32, R, bd); \
    assign_itx_all_fn64(16, 64, R, bd); \
    assign_itx_all_fn32(32,  8, R, bd); \
    assign_itx_all_fn32(32, 16, R, bd); \
    assign_itx_all_fn32(32, 32,  , bd); \
    assign_itx_all_fn64(32, 64, R, bd); \
    assign_itx_all_fn64(64, 16, R, bd); \
    assign_itx_all_fn64(64, 32, R, bd); \
    assign_itx_all_fn64(64, 64,  , bd)

COLD void av1_itx_dsp_init_x86_8bpc(void *const itxfm_add) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_AVX2))
        return;
    any_fn (*const t)[N_TX_TYPES_PLUS_LL] = itxfm_add;
    assign_all(8bpc);
}

COLD void av1_itx_dsp_init_x86_16bpc(void *const itxfm_add) {
    if (!(av1_get_cpu_flags() & AV1_X86_CPU_FLAG_AVX2))
        return;
    any_fn (*const t)[N_TX_TYPES_PLUS_LL] = itxfm_add;
    assign_all(16bpc);
}
