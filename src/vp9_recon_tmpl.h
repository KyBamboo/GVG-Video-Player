// SPDX-License-Identifier: BSD-3-Clause
// Ported from libvpx's VP9 decoder, under libvpx's licence: see NOTICE.

// vp9_recon_tmpl.h - the pixel code of vp9_recon.c, included once per bit
// depth with BD defined as 8, 10 or 12: samples are bytes at 8 bits, 16-bit
// words above. Its first inclusion also defines what all depths share.
//
// The transforms keep libvpx's intermediate precision: 16 bits at 8 bits
// (vpx_idct*_c), 32 bits with 64-bit products above (vpx_highbd_idct*_c,
// which also treat out-of-range input as zero).

#if BD == 8
#define pixel uint8_t
#define STEP int16_t // transform intermediates
#define SUM_T int    // iadst8 stage sums
#else
#define pixel uint16_t
#define STEP int32_t
#define SUM_T int64_t
#endif
#define PIXEL_MAX ((1 << BD) - 1)
#define BASE (128 << (BD - 8)) // mid grey
#define CAT_(a, b) a##_##b
#define CAT(a, b) CAT_(a, b)
#define FN(x) CAT(x, BD)

#if BD == 8
#define ROUND_POWER_OF_TWO(v, n) (((v) + (1 << ((n)-1))) >> (n))

// Transform constants: products are 64-bit, as libvpx's tran_high_t
#define cospi_1_64 ((int64_t)16364)
#define cospi_2_64 ((int64_t)16305)
#define cospi_3_64 ((int64_t)16207)
#define cospi_4_64 ((int64_t)16069)
#define cospi_5_64 ((int64_t)15893)
#define cospi_6_64 ((int64_t)15679)
#define cospi_7_64 ((int64_t)15426)
#define cospi_8_64 ((int64_t)15137)
#define cospi_9_64 ((int64_t)14811)
#define cospi_10_64 ((int64_t)14449)
#define cospi_11_64 ((int64_t)14053)
#define cospi_12_64 ((int64_t)13623)
#define cospi_13_64 ((int64_t)13160)
#define cospi_14_64 ((int64_t)12665)
#define cospi_15_64 ((int64_t)12140)
#define cospi_16_64 ((int64_t)11585)
#define cospi_17_64 ((int64_t)11003)
#define cospi_18_64 ((int64_t)10394)
#define cospi_19_64 ((int64_t)9760)
#define cospi_20_64 ((int64_t)9102)
#define cospi_21_64 ((int64_t)8423)
#define cospi_22_64 ((int64_t)7723)
#define cospi_23_64 ((int64_t)7005)
#define cospi_24_64 ((int64_t)6270)
#define cospi_25_64 ((int64_t)5520)
#define cospi_26_64 ((int64_t)4756)
#define cospi_27_64 ((int64_t)3981)
#define cospi_28_64 ((int64_t)3196)
#define cospi_29_64 ((int64_t)2404)
#define cospi_30_64 ((int64_t)1606)
#define cospi_31_64 ((int64_t)804)
#define sinpi_1_9 ((int64_t)5283)
#define sinpi_2_9 ((int64_t)9929)
#define sinpi_3_9 ((int64_t)13377)
#define sinpi_4_9 ((int64_t)15212)

static inline int32_t dct_round(int64_t v)
{
    return (int32_t)((v + (1 << 13)) >> 14);
}

typedef void (*Transform1D)(const int32_t *in, int32_t *out);
#endif

static inline pixel FN(clip_pixel)(int v)
{
    return (pixel)(v < 0 ? 0 : v > PIXEL_MAX ? PIXEL_MAX : v);
}

static inline void FN(fill_pixels)(pixel *p, int v, int n)
{
    for (int i = 0; i < n; i++)
        p[i] = (pixel)v;
}

// ---------------------------------------------------------------------------
// Inverse transforms (vpx_dsp/inv_txfm.c)

// At 8 bits the SSE2 transforms below take over
#if BD == 8 && defined(__SSE2__)
#define C_TX static __attribute__((unused))
#else
#define C_TX static
#endif

#if BD > 8
// Coefficients past what a valid stream can produce transform to zero
#define INVALID_INPUT(in, n)                                                                                       \
    do {                                                                                                           \
        for (int i_ = 0; i_ < (n); i_++)                                                                           \
            if ((in)[i_] >= (1 << 25) || (in)[i_] <= -(1 << 25)) {                                                 \
                memset(out, 0, sizeof(int32_t) * (n));                                                             \
                return;                                                                                            \
            }                                                                                                      \
    } while (0)
#else
#define INVALID_INPUT(in, n) ((void)0)
#endif

C_TX void FN(idct4)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 4);
    STEP step[4];
    int64_t temp1, temp2;
    temp1 = ((STEP)in[0] + (STEP)in[2]) * cospi_16_64;
    temp2 = ((STEP)in[0] - (STEP)in[2]) * cospi_16_64;
    step[0] = (STEP)dct_round(temp1);
    step[1] = (STEP)dct_round(temp2);
    temp1 = (STEP)in[1] * cospi_24_64 - (STEP)in[3] * cospi_8_64;
    temp2 = (STEP)in[1] * cospi_8_64 + (STEP)in[3] * cospi_24_64;
    step[2] = (STEP)dct_round(temp1);
    step[3] = (STEP)dct_round(temp2);
    out[0] = step[0] + step[3];
    out[1] = step[1] + step[2];
    out[2] = step[1] - step[2];
    out[3] = step[0] - step[3];
}

C_TX void FN(iadst4)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 4);
    int64_t x0 = in[0], x1 = in[1], x2 = in[2], x3 = in[3];
    if (!(x0 | x1 | x2 | x3)) {
        out[0] = out[1] = out[2] = out[3] = 0;
        return;
    }
    int64_t s0 = sinpi_1_9 * x0, s1 = sinpi_2_9 * x0, s2 = sinpi_3_9 * x1, s3 = sinpi_4_9 * x2;
    int64_t s4 = sinpi_1_9 * x2, s5 = sinpi_2_9 * x3, s6 = sinpi_4_9 * x3;
    int64_t s7 = (int32_t)(x0 - x2 + x3);
    s0 = s0 + s3 + s5;
    s1 = s1 - s4 - s6;
    s3 = s2;
    s2 = sinpi_3_9 * s7;
    out[0] = dct_round(s0 + s3);
    out[1] = dct_round(s1 + s3);
    out[2] = dct_round(s2);
    out[3] = dct_round(s0 + s1 - s3);
}

C_TX void FN(idct8)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 8);
    STEP step1[8], step2[8];
    int64_t temp1, temp2;
    step1[0] = (STEP)in[0];
    step1[2] = (STEP)in[4];
    step1[1] = (STEP)in[2];
    step1[3] = (STEP)in[6];
    temp1 = (STEP)in[1] * cospi_28_64 - (STEP)in[7] * cospi_4_64;
    temp2 = (STEP)in[1] * cospi_4_64 + (STEP)in[7] * cospi_28_64;
    step1[4] = (STEP)dct_round(temp1);
    step1[7] = (STEP)dct_round(temp2);
    temp1 = (STEP)in[5] * cospi_12_64 - (STEP)in[3] * cospi_20_64;
    temp2 = (STEP)in[5] * cospi_20_64 + (STEP)in[3] * cospi_12_64;
    step1[5] = (STEP)dct_round(temp1);
    step1[6] = (STEP)dct_round(temp2);

    temp1 = (step1[0] + step1[2]) * cospi_16_64;
    temp2 = (step1[0] - step1[2]) * cospi_16_64;
    step2[0] = (STEP)dct_round(temp1);
    step2[1] = (STEP)dct_round(temp2);
    temp1 = step1[1] * cospi_24_64 - step1[3] * cospi_8_64;
    temp2 = step1[1] * cospi_8_64 + step1[3] * cospi_24_64;
    step2[2] = (STEP)dct_round(temp1);
    step2[3] = (STEP)dct_round(temp2);
    step2[4] = (STEP)(step1[4] + step1[5]);
    step2[5] = (STEP)(step1[4] - step1[5]);
    step2[6] = (STEP)(-step1[6] + step1[7]);
    step2[7] = (STEP)(step1[6] + step1[7]);

    step1[0] = (STEP)(step2[0] + step2[3]);
    step1[1] = (STEP)(step2[1] + step2[2]);
    step1[2] = (STEP)(step2[1] - step2[2]);
    step1[3] = (STEP)(step2[0] - step2[3]);
    step1[4] = step2[4];
    temp1 = (step2[6] - step2[5]) * cospi_16_64;
    temp2 = (step2[5] + step2[6]) * cospi_16_64;
    step1[5] = (STEP)dct_round(temp1);
    step1[6] = (STEP)dct_round(temp2);
    step1[7] = step2[7];

    out[0] = step1[0] + step1[7];
    out[1] = step1[1] + step1[6];
    out[2] = step1[2] + step1[5];
    out[3] = step1[3] + step1[4];
    out[4] = step1[3] - step1[4];
    out[5] = step1[2] - step1[5];
    out[6] = step1[1] - step1[6];
    out[7] = step1[0] - step1[7];
}

C_TX void FN(iadst8)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 8);
    int64_t x0 = in[7], x1 = in[0], x2 = in[5], x3 = in[2], x4 = in[3], x5 = in[4], x6 = in[1], x7 = in[6];
    if (!(x0 | x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        for (int i = 0; i < 8; i++)
            out[i] = 0;
        return;
    }
    SUM_T s0 = (SUM_T)(cospi_2_64 * x0 + cospi_30_64 * x1);
    SUM_T s1 = (SUM_T)(cospi_30_64 * x0 - cospi_2_64 * x1);
    SUM_T s2 = (SUM_T)(cospi_10_64 * x2 + cospi_22_64 * x3);
    SUM_T s3 = (SUM_T)(cospi_22_64 * x2 - cospi_10_64 * x3);
    SUM_T s4 = (SUM_T)(cospi_18_64 * x4 + cospi_14_64 * x5);
    SUM_T s5 = (SUM_T)(cospi_14_64 * x4 - cospi_18_64 * x5);
    SUM_T s6 = (SUM_T)(cospi_26_64 * x6 + cospi_6_64 * x7);
    SUM_T s7 = (SUM_T)(cospi_6_64 * x6 - cospi_26_64 * x7);
    x0 = dct_round((int64_t)s0 + s4);
    x1 = dct_round((int64_t)s1 + s5);
    x2 = dct_round((int64_t)s2 + s6);
    x3 = dct_round((int64_t)s3 + s7);
    x4 = dct_round((int64_t)s0 - s4);
    x5 = dct_round((int64_t)s1 - s5);
    x6 = dct_round((int64_t)s2 - s6);
    x7 = dct_round((int64_t)s3 - s7);

    s0 = (SUM_T)x0;
    s1 = (SUM_T)x1;
    s2 = (SUM_T)x2;
    s3 = (SUM_T)x3;
    s4 = (SUM_T)(cospi_8_64 * x4 + cospi_24_64 * x5);
    s5 = (SUM_T)(cospi_24_64 * x4 - cospi_8_64 * x5);
    s6 = (SUM_T)(-cospi_24_64 * x6 + cospi_8_64 * x7);
    s7 = (SUM_T)(cospi_8_64 * x6 + cospi_24_64 * x7);
    x0 = s0 + s2;
    x1 = s1 + s3;
    x2 = s0 - s2;
    x3 = s1 - s3;
    x4 = dct_round((int64_t)s4 + s6);
    x5 = dct_round((int64_t)s5 + s7);
    x6 = dct_round((int64_t)s4 - s6);
    x7 = dct_round((int64_t)s5 - s7);

    s2 = (SUM_T)(cospi_16_64 * (x2 + x3));
    s3 = (SUM_T)(cospi_16_64 * (x2 - x3));
    s6 = (SUM_T)(cospi_16_64 * (x6 + x7));
    s7 = (SUM_T)(cospi_16_64 * (x6 - x7));
    x2 = dct_round(s2);
    x3 = dct_round(s3);
    x6 = dct_round(s6);
    x7 = dct_round(s7);

    out[0] = (int32_t)x0;
    out[1] = (int32_t)-x4;
    out[2] = (int32_t)x6;
    out[3] = (int32_t)-x2;
    out[4] = (int32_t)x3;
    out[5] = (int32_t)-x7;
    out[6] = (int32_t)x5;
    out[7] = (int32_t)-x1;
}

C_TX void FN(idct16)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 16);
    STEP step1[16], step2[16];
    int64_t temp1, temp2;
    static const uint8_t order[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    for (int i = 0; i < 16; i++)
        step1[i] = (STEP)in[order[i]];

    for (int i = 0; i < 8; i++)
        step2[i] = step1[i];
    temp1 = step1[8] * cospi_30_64 - step1[15] * cospi_2_64;
    temp2 = step1[8] * cospi_2_64 + step1[15] * cospi_30_64;
    step2[8] = (STEP)dct_round(temp1);
    step2[15] = (STEP)dct_round(temp2);
    temp1 = step1[9] * cospi_14_64 - step1[14] * cospi_18_64;
    temp2 = step1[9] * cospi_18_64 + step1[14] * cospi_14_64;
    step2[9] = (STEP)dct_round(temp1);
    step2[14] = (STEP)dct_round(temp2);
    temp1 = step1[10] * cospi_22_64 - step1[13] * cospi_10_64;
    temp2 = step1[10] * cospi_10_64 + step1[13] * cospi_22_64;
    step2[10] = (STEP)dct_round(temp1);
    step2[13] = (STEP)dct_round(temp2);
    temp1 = step1[11] * cospi_6_64 - step1[12] * cospi_26_64;
    temp2 = step1[11] * cospi_26_64 + step1[12] * cospi_6_64;
    step2[11] = (STEP)dct_round(temp1);
    step2[12] = (STEP)dct_round(temp2);

    step1[0] = step2[0];
    step1[1] = step2[1];
    step1[2] = step2[2];
    step1[3] = step2[3];
    temp1 = step2[4] * cospi_28_64 - step2[7] * cospi_4_64;
    temp2 = step2[4] * cospi_4_64 + step2[7] * cospi_28_64;
    step1[4] = (STEP)dct_round(temp1);
    step1[7] = (STEP)dct_round(temp2);
    temp1 = step2[5] * cospi_12_64 - step2[6] * cospi_20_64;
    temp2 = step2[5] * cospi_20_64 + step2[6] * cospi_12_64;
    step1[5] = (STEP)dct_round(temp1);
    step1[6] = (STEP)dct_round(temp2);
    step1[8] = (STEP)(step2[8] + step2[9]);
    step1[9] = (STEP)(step2[8] - step2[9]);
    step1[10] = (STEP)(-step2[10] + step2[11]);
    step1[11] = (STEP)(step2[10] + step2[11]);
    step1[12] = (STEP)(step2[12] + step2[13]);
    step1[13] = (STEP)(step2[12] - step2[13]);
    step1[14] = (STEP)(-step2[14] + step2[15]);
    step1[15] = (STEP)(step2[14] + step2[15]);

    temp1 = (step1[0] + step1[1]) * cospi_16_64;
    temp2 = (step1[0] - step1[1]) * cospi_16_64;
    step2[0] = (STEP)dct_round(temp1);
    step2[1] = (STEP)dct_round(temp2);
    temp1 = step1[2] * cospi_24_64 - step1[3] * cospi_8_64;
    temp2 = step1[2] * cospi_8_64 + step1[3] * cospi_24_64;
    step2[2] = (STEP)dct_round(temp1);
    step2[3] = (STEP)dct_round(temp2);
    step2[4] = (STEP)(step1[4] + step1[5]);
    step2[5] = (STEP)(step1[4] - step1[5]);
    step2[6] = (STEP)(-step1[6] + step1[7]);
    step2[7] = (STEP)(step1[6] + step1[7]);
    step2[8] = step1[8];
    step2[15] = step1[15];
    temp1 = -step1[9] * cospi_8_64 + step1[14] * cospi_24_64;
    temp2 = step1[9] * cospi_24_64 + step1[14] * cospi_8_64;
    step2[9] = (STEP)dct_round(temp1);
    step2[14] = (STEP)dct_round(temp2);
    temp1 = -step1[10] * cospi_24_64 - step1[13] * cospi_8_64;
    temp2 = -step1[10] * cospi_8_64 + step1[13] * cospi_24_64;
    step2[10] = (STEP)dct_round(temp1);
    step2[13] = (STEP)dct_round(temp2);
    step2[11] = step1[11];
    step2[12] = step1[12];

    step1[0] = (STEP)(step2[0] + step2[3]);
    step1[1] = (STEP)(step2[1] + step2[2]);
    step1[2] = (STEP)(step2[1] - step2[2]);
    step1[3] = (STEP)(step2[0] - step2[3]);
    step1[4] = step2[4];
    temp1 = (step2[6] - step2[5]) * cospi_16_64;
    temp2 = (step2[5] + step2[6]) * cospi_16_64;
    step1[5] = (STEP)dct_round(temp1);
    step1[6] = (STEP)dct_round(temp2);
    step1[7] = step2[7];
    step1[8] = (STEP)(step2[8] + step2[11]);
    step1[9] = (STEP)(step2[9] + step2[10]);
    step1[10] = (STEP)(step2[9] - step2[10]);
    step1[11] = (STEP)(step2[8] - step2[11]);
    step1[12] = (STEP)(-step2[12] + step2[15]);
    step1[13] = (STEP)(-step2[13] + step2[14]);
    step1[14] = (STEP)(step2[13] + step2[14]);
    step1[15] = (STEP)(step2[12] + step2[15]);

    step2[0] = (STEP)(step1[0] + step1[7]);
    step2[1] = (STEP)(step1[1] + step1[6]);
    step2[2] = (STEP)(step1[2] + step1[5]);
    step2[3] = (STEP)(step1[3] + step1[4]);
    step2[4] = (STEP)(step1[3] - step1[4]);
    step2[5] = (STEP)(step1[2] - step1[5]);
    step2[6] = (STEP)(step1[1] - step1[6]);
    step2[7] = (STEP)(step1[0] - step1[7]);
    step2[8] = step1[8];
    step2[9] = step1[9];
    temp1 = (-step1[10] + step1[13]) * cospi_16_64;
    temp2 = (step1[10] + step1[13]) * cospi_16_64;
    step2[10] = (STEP)dct_round(temp1);
    step2[13] = (STEP)dct_round(temp2);
    temp1 = (-step1[11] + step1[12]) * cospi_16_64;
    temp2 = (step1[11] + step1[12]) * cospi_16_64;
    step2[11] = (STEP)dct_round(temp1);
    step2[12] = (STEP)dct_round(temp2);
    step2[14] = step1[14];
    step2[15] = step1[15];

    for (int i = 0; i < 8; i++) {
        out[i] = step2[i] + step2[15 - i];
        out[15 - i] = step2[i] - step2[15 - i];
    }
}

C_TX void FN(iadst16)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 16);
    int64_t s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11, s12, s13, s14, s15;
    int64_t x0 = in[15], x1 = in[0], x2 = in[13], x3 = in[2], x4 = in[11], x5 = in[4], x6 = in[9], x7 = in[6];
    int64_t x8 = in[7], x9 = in[8], x10 = in[5], x11 = in[10], x12 = in[3], x13 = in[12], x14 = in[1], x15 = in[14];
    if (!(x0 | x1 | x2 | x3 | x4 | x5 | x6 | x7 | x8 | x9 | x10 | x11 | x12 | x13 | x14 | x15)) {
        for (int i = 0; i < 16; i++)
            out[i] = 0;
        return;
    }
    s0 = x0 * cospi_1_64 + x1 * cospi_31_64;
    s1 = x0 * cospi_31_64 - x1 * cospi_1_64;
    s2 = x2 * cospi_5_64 + x3 * cospi_27_64;
    s3 = x2 * cospi_27_64 - x3 * cospi_5_64;
    s4 = x4 * cospi_9_64 + x5 * cospi_23_64;
    s5 = x4 * cospi_23_64 - x5 * cospi_9_64;
    s6 = x6 * cospi_13_64 + x7 * cospi_19_64;
    s7 = x6 * cospi_19_64 - x7 * cospi_13_64;
    s8 = x8 * cospi_17_64 + x9 * cospi_15_64;
    s9 = x8 * cospi_15_64 - x9 * cospi_17_64;
    s10 = x10 * cospi_21_64 + x11 * cospi_11_64;
    s11 = x10 * cospi_11_64 - x11 * cospi_21_64;
    s12 = x12 * cospi_25_64 + x13 * cospi_7_64;
    s13 = x12 * cospi_7_64 - x13 * cospi_25_64;
    s14 = x14 * cospi_29_64 + x15 * cospi_3_64;
    s15 = x14 * cospi_3_64 - x15 * cospi_29_64;
    x0 = dct_round(s0 + s8);
    x1 = dct_round(s1 + s9);
    x2 = dct_round(s2 + s10);
    x3 = dct_round(s3 + s11);
    x4 = dct_round(s4 + s12);
    x5 = dct_round(s5 + s13);
    x6 = dct_round(s6 + s14);
    x7 = dct_round(s7 + s15);
    x8 = dct_round(s0 - s8);
    x9 = dct_round(s1 - s9);
    x10 = dct_round(s2 - s10);
    x11 = dct_round(s3 - s11);
    x12 = dct_round(s4 - s12);
    x13 = dct_round(s5 - s13);
    x14 = dct_round(s6 - s14);
    x15 = dct_round(s7 - s15);

    s0 = x0;
    s1 = x1;
    s2 = x2;
    s3 = x3;
    s4 = x4;
    s5 = x5;
    s6 = x6;
    s7 = x7;
    s8 = x8 * cospi_4_64 + x9 * cospi_28_64;
    s9 = x8 * cospi_28_64 - x9 * cospi_4_64;
    s10 = x10 * cospi_20_64 + x11 * cospi_12_64;
    s11 = x10 * cospi_12_64 - x11 * cospi_20_64;
    s12 = -x12 * cospi_28_64 + x13 * cospi_4_64;
    s13 = x12 * cospi_4_64 + x13 * cospi_28_64;
    s14 = -x14 * cospi_12_64 + x15 * cospi_20_64;
    s15 = x14 * cospi_20_64 + x15 * cospi_12_64;
    x0 = (int32_t)(s0 + s4);
    x1 = (int32_t)(s1 + s5);
    x2 = (int32_t)(s2 + s6);
    x3 = (int32_t)(s3 + s7);
    x4 = (int32_t)(s0 - s4);
    x5 = (int32_t)(s1 - s5);
    x6 = (int32_t)(s2 - s6);
    x7 = (int32_t)(s3 - s7);
    x8 = dct_round(s8 + s12);
    x9 = dct_round(s9 + s13);
    x10 = dct_round(s10 + s14);
    x11 = dct_round(s11 + s15);
    x12 = dct_round(s8 - s12);
    x13 = dct_round(s9 - s13);
    x14 = dct_round(s10 - s14);
    x15 = dct_round(s11 - s15);

    s0 = x0;
    s1 = x1;
    s2 = x2;
    s3 = x3;
    s4 = x4 * cospi_8_64 + x5 * cospi_24_64;
    s5 = x4 * cospi_24_64 - x5 * cospi_8_64;
    s6 = -x6 * cospi_24_64 + x7 * cospi_8_64;
    s7 = x6 * cospi_8_64 + x7 * cospi_24_64;
    s8 = x8;
    s9 = x9;
    s10 = x10;
    s11 = x11;
    s12 = x12 * cospi_8_64 + x13 * cospi_24_64;
    s13 = x12 * cospi_24_64 - x13 * cospi_8_64;
    s14 = -x14 * cospi_24_64 + x15 * cospi_8_64;
    s15 = x14 * cospi_8_64 + x15 * cospi_24_64;
    x0 = (int32_t)(s0 + s2);
    x1 = (int32_t)(s1 + s3);
    x2 = (int32_t)(s0 - s2);
    x3 = (int32_t)(s1 - s3);
    x4 = dct_round(s4 + s6);
    x5 = dct_round(s5 + s7);
    x6 = dct_round(s4 - s6);
    x7 = dct_round(s5 - s7);
    x8 = (int32_t)(s8 + s10);
    x9 = (int32_t)(s9 + s11);
    x10 = (int32_t)(s8 - s10);
    x11 = (int32_t)(s9 - s11);
    x12 = dct_round(s12 + s14);
    x13 = dct_round(s13 + s15);
    x14 = dct_round(s12 - s14);
    x15 = dct_round(s13 - s15);

    s2 = (-cospi_16_64) * (x2 + x3);
    s3 = cospi_16_64 * (x2 - x3);
    s6 = cospi_16_64 * (x6 + x7);
    s7 = cospi_16_64 * (-x6 + x7);
    s10 = cospi_16_64 * (x10 + x11);
    s11 = cospi_16_64 * (-x10 + x11);
    s14 = (-cospi_16_64) * (x14 + x15);
    s15 = cospi_16_64 * (x14 - x15);
    x2 = dct_round(s2);
    x3 = dct_round(s3);
    x6 = dct_round(s6);
    x7 = dct_round(s7);
    x10 = dct_round(s10);
    x11 = dct_round(s11);
    x14 = dct_round(s14);
    x15 = dct_round(s15);

    out[0] = (int32_t)x0;
    out[1] = (int32_t)-x8;
    out[2] = (int32_t)x12;
    out[3] = (int32_t)-x4;
    out[4] = (int32_t)x6;
    out[5] = (int32_t)x14;
    out[6] = (int32_t)x10;
    out[7] = (int32_t)x2;
    out[8] = (int32_t)x3;
    out[9] = (int32_t)x11;
    out[10] = (int32_t)x15;
    out[11] = (int32_t)x7;
    out[12] = (int32_t)x5;
    out[13] = (int32_t)-x13;
    out[14] = (int32_t)x9;
    out[15] = (int32_t)-x1;
}

#define BUTTERFLY(a, b, ca, cb, oa, ob)                                                                            \
    do {                                                                                                           \
        int64_t t1_ = (a) * (ca) - (b) * (cb), t2_ = (a) * (cb) + (b) * (ca);                                      \
        oa = (STEP)dct_round(t1_);                                                                              \
        ob = (STEP)dct_round(t2_);                                                                              \
    } while (0)

C_TX void FN(idct32)(const int32_t *in, int32_t *out)
{
    INVALID_INPUT(in, 32);
    STEP step1[32], step2[32];
    int64_t temp1, temp2;
    static const uint8_t order[16] = { 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30 };
    for (int i = 0; i < 16; i++)
        step1[i] = (STEP)in[order[i]];
    // stage 1: odd inputs
    BUTTERFLY((STEP)in[1], (STEP)in[31], cospi_31_64, cospi_1_64, step1[16], step1[31]);
    BUTTERFLY((STEP)in[17], (STEP)in[15], cospi_15_64, cospi_17_64, step1[17], step1[30]);
    BUTTERFLY((STEP)in[9], (STEP)in[23], cospi_23_64, cospi_9_64, step1[18], step1[29]);
    BUTTERFLY((STEP)in[25], (STEP)in[7], cospi_7_64, cospi_25_64, step1[19], step1[28]);
    BUTTERFLY((STEP)in[5], (STEP)in[27], cospi_27_64, cospi_5_64, step1[20], step1[27]);
    BUTTERFLY((STEP)in[21], (STEP)in[11], cospi_11_64, cospi_21_64, step1[21], step1[26]);
    BUTTERFLY((STEP)in[13], (STEP)in[19], cospi_19_64, cospi_13_64, step1[22], step1[25]);
    BUTTERFLY((STEP)in[29], (STEP)in[3], cospi_3_64, cospi_29_64, step1[23], step1[24]);

    // stage 2
    for (int i = 0; i < 8; i++)
        step2[i] = step1[i];
    BUTTERFLY(step1[8], step1[15], cospi_30_64, cospi_2_64, step2[8], step2[15]);
    BUTTERFLY(step1[9], step1[14], cospi_14_64, cospi_18_64, step2[9], step2[14]);
    BUTTERFLY(step1[10], step1[13], cospi_22_64, cospi_10_64, step2[10], step2[13]);
    BUTTERFLY(step1[11], step1[12], cospi_6_64, cospi_26_64, step2[11], step2[12]);
    step2[16] = (STEP)(step1[16] + step1[17]);
    step2[17] = (STEP)(step1[16] - step1[17]);
    step2[18] = (STEP)(-step1[18] + step1[19]);
    step2[19] = (STEP)(step1[18] + step1[19]);
    step2[20] = (STEP)(step1[20] + step1[21]);
    step2[21] = (STEP)(step1[20] - step1[21]);
    step2[22] = (STEP)(-step1[22] + step1[23]);
    step2[23] = (STEP)(step1[22] + step1[23]);
    step2[24] = (STEP)(step1[24] + step1[25]);
    step2[25] = (STEP)(step1[24] - step1[25]);
    step2[26] = (STEP)(-step1[26] + step1[27]);
    step2[27] = (STEP)(step1[26] + step1[27]);
    step2[28] = (STEP)(step1[28] + step1[29]);
    step2[29] = (STEP)(step1[28] - step1[29]);
    step2[30] = (STEP)(-step1[30] + step1[31]);
    step2[31] = (STEP)(step1[30] + step1[31]);

    // stage 3
    step1[0] = step2[0];
    step1[1] = step2[1];
    step1[2] = step2[2];
    step1[3] = step2[3];
    BUTTERFLY(step2[4], step2[7], cospi_28_64, cospi_4_64, step1[4], step1[7]);
    BUTTERFLY(step2[5], step2[6], cospi_12_64, cospi_20_64, step1[5], step1[6]);
    step1[8] = (STEP)(step2[8] + step2[9]);
    step1[9] = (STEP)(step2[8] - step2[9]);
    step1[10] = (STEP)(-step2[10] + step2[11]);
    step1[11] = (STEP)(step2[10] + step2[11]);
    step1[12] = (STEP)(step2[12] + step2[13]);
    step1[13] = (STEP)(step2[12] - step2[13]);
    step1[14] = (STEP)(-step2[14] + step2[15]);
    step1[15] = (STEP)(step2[14] + step2[15]);
    step1[16] = step2[16];
    step1[31] = step2[31];
    temp1 = -step2[17] * cospi_4_64 + step2[30] * cospi_28_64;
    temp2 = step2[17] * cospi_28_64 + step2[30] * cospi_4_64;
    step1[17] = (STEP)dct_round(temp1);
    step1[30] = (STEP)dct_round(temp2);
    temp1 = -step2[18] * cospi_28_64 - step2[29] * cospi_4_64;
    temp2 = -step2[18] * cospi_4_64 + step2[29] * cospi_28_64;
    step1[18] = (STEP)dct_round(temp1);
    step1[29] = (STEP)dct_round(temp2);
    step1[19] = step2[19];
    step1[20] = step2[20];
    temp1 = -step2[21] * cospi_20_64 + step2[26] * cospi_12_64;
    temp2 = step2[21] * cospi_12_64 + step2[26] * cospi_20_64;
    step1[21] = (STEP)dct_round(temp1);
    step1[26] = (STEP)dct_round(temp2);
    temp1 = -step2[22] * cospi_12_64 - step2[25] * cospi_20_64;
    temp2 = -step2[22] * cospi_20_64 + step2[25] * cospi_12_64;
    step1[22] = (STEP)dct_round(temp1);
    step1[25] = (STEP)dct_round(temp2);
    step1[23] = step2[23];
    step1[24] = step2[24];
    step1[27] = step2[27];
    step1[28] = step2[28];

    // stage 4
    temp1 = (step1[0] + step1[1]) * cospi_16_64;
    temp2 = (step1[0] - step1[1]) * cospi_16_64;
    step2[0] = (STEP)dct_round(temp1);
    step2[1] = (STEP)dct_round(temp2);
    BUTTERFLY(step1[2], step1[3], cospi_24_64, cospi_8_64, step2[2], step2[3]);
    step2[4] = (STEP)(step1[4] + step1[5]);
    step2[5] = (STEP)(step1[4] - step1[5]);
    step2[6] = (STEP)(-step1[6] + step1[7]);
    step2[7] = (STEP)(step1[6] + step1[7]);
    step2[8] = step1[8];
    step2[15] = step1[15];
    temp1 = -step1[9] * cospi_8_64 + step1[14] * cospi_24_64;
    temp2 = step1[9] * cospi_24_64 + step1[14] * cospi_8_64;
    step2[9] = (STEP)dct_round(temp1);
    step2[14] = (STEP)dct_round(temp2);
    temp1 = -step1[10] * cospi_24_64 - step1[13] * cospi_8_64;
    temp2 = -step1[10] * cospi_8_64 + step1[13] * cospi_24_64;
    step2[10] = (STEP)dct_round(temp1);
    step2[13] = (STEP)dct_round(temp2);
    step2[11] = step1[11];
    step2[12] = step1[12];
    step2[16] = (STEP)(step1[16] + step1[19]);
    step2[17] = (STEP)(step1[17] + step1[18]);
    step2[18] = (STEP)(step1[17] - step1[18]);
    step2[19] = (STEP)(step1[16] - step1[19]);
    step2[20] = (STEP)(-step1[20] + step1[23]);
    step2[21] = (STEP)(-step1[21] + step1[22]);
    step2[22] = (STEP)(step1[21] + step1[22]);
    step2[23] = (STEP)(step1[20] + step1[23]);
    step2[24] = (STEP)(step1[24] + step1[27]);
    step2[25] = (STEP)(step1[25] + step1[26]);
    step2[26] = (STEP)(step1[25] - step1[26]);
    step2[27] = (STEP)(step1[24] - step1[27]);
    step2[28] = (STEP)(-step1[28] + step1[31]);
    step2[29] = (STEP)(-step1[29] + step1[30]);
    step2[30] = (STEP)(step1[29] + step1[30]);
    step2[31] = (STEP)(step1[28] + step1[31]);

    // stage 5
    step1[0] = (STEP)(step2[0] + step2[3]);
    step1[1] = (STEP)(step2[1] + step2[2]);
    step1[2] = (STEP)(step2[1] - step2[2]);
    step1[3] = (STEP)(step2[0] - step2[3]);
    step1[4] = step2[4];
    temp1 = (step2[6] - step2[5]) * cospi_16_64;
    temp2 = (step2[5] + step2[6]) * cospi_16_64;
    step1[5] = (STEP)dct_round(temp1);
    step1[6] = (STEP)dct_round(temp2);
    step1[7] = step2[7];
    step1[8] = (STEP)(step2[8] + step2[11]);
    step1[9] = (STEP)(step2[9] + step2[10]);
    step1[10] = (STEP)(step2[9] - step2[10]);
    step1[11] = (STEP)(step2[8] - step2[11]);
    step1[12] = (STEP)(-step2[12] + step2[15]);
    step1[13] = (STEP)(-step2[13] + step2[14]);
    step1[14] = (STEP)(step2[13] + step2[14]);
    step1[15] = (STEP)(step2[12] + step2[15]);
    step1[16] = step2[16];
    step1[17] = step2[17];
    temp1 = -step2[18] * cospi_8_64 + step2[29] * cospi_24_64;
    temp2 = step2[18] * cospi_24_64 + step2[29] * cospi_8_64;
    step1[18] = (STEP)dct_round(temp1);
    step1[29] = (STEP)dct_round(temp2);
    temp1 = -step2[19] * cospi_8_64 + step2[28] * cospi_24_64;
    temp2 = step2[19] * cospi_24_64 + step2[28] * cospi_8_64;
    step1[19] = (STEP)dct_round(temp1);
    step1[28] = (STEP)dct_round(temp2);
    temp1 = -step2[20] * cospi_24_64 - step2[27] * cospi_8_64;
    temp2 = -step2[20] * cospi_8_64 + step2[27] * cospi_24_64;
    step1[20] = (STEP)dct_round(temp1);
    step1[27] = (STEP)dct_round(temp2);
    temp1 = -step2[21] * cospi_24_64 - step2[26] * cospi_8_64;
    temp2 = -step2[21] * cospi_8_64 + step2[26] * cospi_24_64;
    step1[21] = (STEP)dct_round(temp1);
    step1[26] = (STEP)dct_round(temp2);
    step1[22] = step2[22];
    step1[23] = step2[23];
    step1[24] = step2[24];
    step1[25] = step2[25];
    step1[30] = step2[30];
    step1[31] = step2[31];

    // stage 6
    step2[0] = (STEP)(step1[0] + step1[7]);
    step2[1] = (STEP)(step1[1] + step1[6]);
    step2[2] = (STEP)(step1[2] + step1[5]);
    step2[3] = (STEP)(step1[3] + step1[4]);
    step2[4] = (STEP)(step1[3] - step1[4]);
    step2[5] = (STEP)(step1[2] - step1[5]);
    step2[6] = (STEP)(step1[1] - step1[6]);
    step2[7] = (STEP)(step1[0] - step1[7]);
    step2[8] = step1[8];
    step2[9] = step1[9];
    temp1 = (-step1[10] + step1[13]) * cospi_16_64;
    temp2 = (step1[10] + step1[13]) * cospi_16_64;
    step2[10] = (STEP)dct_round(temp1);
    step2[13] = (STEP)dct_round(temp2);
    temp1 = (-step1[11] + step1[12]) * cospi_16_64;
    temp2 = (step1[11] + step1[12]) * cospi_16_64;
    step2[11] = (STEP)dct_round(temp1);
    step2[12] = (STEP)dct_round(temp2);
    step2[14] = step1[14];
    step2[15] = step1[15];
    step2[16] = (STEP)(step1[16] + step1[23]);
    step2[17] = (STEP)(step1[17] + step1[22]);
    step2[18] = (STEP)(step1[18] + step1[21]);
    step2[19] = (STEP)(step1[19] + step1[20]);
    step2[20] = (STEP)(step1[19] - step1[20]);
    step2[21] = (STEP)(step1[18] - step1[21]);
    step2[22] = (STEP)(step1[17] - step1[22]);
    step2[23] = (STEP)(step1[16] - step1[23]);
    step2[24] = (STEP)(-step1[24] + step1[31]);
    step2[25] = (STEP)(-step1[25] + step1[30]);
    step2[26] = (STEP)(-step1[26] + step1[29]);
    step2[27] = (STEP)(-step1[27] + step1[28]);
    step2[28] = (STEP)(step1[27] + step1[28]);
    step2[29] = (STEP)(step1[26] + step1[29]);
    step2[30] = (STEP)(step1[25] + step1[30]);
    step2[31] = (STEP)(step1[24] + step1[31]);

    // stage 7
    for (int i = 0; i < 8; i++) {
        step1[i] = (STEP)(step2[i] + step2[15 - i]);
        step1[15 - i] = (STEP)(step2[i] - step2[15 - i]);
    }
    step1[16] = step2[16];
    step1[17] = step2[17];
    step1[18] = step2[18];
    step1[19] = step2[19];
    for (int i = 0; i < 4; i++) {
        temp1 = (-step2[20 + i] + step2[27 - i]) * cospi_16_64;
        temp2 = (step2[20 + i] + step2[27 - i]) * cospi_16_64;
        step1[20 + i] = (STEP)dct_round(temp1);
        step1[27 - i] = (STEP)dct_round(temp2);
    }
    step1[28] = step2[28];
    step1[29] = step2[29];
    step1[30] = step2[30];
    step1[31] = step2[31];

    for (int i = 0; i < 16; i++) {
        out[i] = step1[i] + step1[31 - i];
        out[31 - i] = step1[i] - step1[31 - i];
    }
}


// Rows then columns, added to the prediction. Only the first `rows` rows of
// coefficients can be nonzero.
C_TX void FN(inverse_2d)(const int32_t *in, pixel *dst, int stride, int n, int rows, Transform1D row_tx,
                         Transform1D col_tx, int shift)
{
    int32_t out[32 * 32], tmp_in[32], tmp_out[32];
    for (int i = 0; i < rows; i++)
        row_tx(in + i * n, out + i * n);
    memset(out + rows * n, 0, sizeof(int32_t) * (size_t)((n - rows) * n));
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++)
            tmp_in[j] = out[j * n + i];
        col_tx(tmp_in, tmp_out);
        for (int j = 0; j < n; j++)
            dst[j * stride + i] = FN(clip_pixel)(dst[j * stride + i] + ROUND_POWER_OF_TWO(tmp_out[j], shift));
    }
}

static void FN(iwht4x4_add)(const int32_t *in, pixel *dst, int stride)
{
    int32_t out[16];
    const int32_t *ip = in;
    int32_t *op = out;
    for (int i = 0; i < 4; i++, ip += 4, op += 4) {
        int32_t a1 = ip[0] >> 2, c1 = ip[1] >> 2, d1 = ip[2] >> 2, b1 = ip[3] >> 2;
        a1 += c1;
        d1 -= b1;
        int32_t e1 = (a1 - d1) >> 1;
        b1 = e1 - b1;
        c1 = e1 - c1;
        a1 -= b1;
        d1 += c1;
        op[0] = a1;
        op[1] = b1;
        op[2] = c1;
        op[3] = d1;
    }
    ip = out;
    for (int i = 0; i < 4; i++, ip++, dst++) {
        int32_t a1 = ip[0], c1 = ip[4], d1 = ip[8], b1 = ip[12];
        a1 += c1;
        d1 -= b1;
        int32_t e1 = (a1 - d1) >> 1;
        b1 = e1 - b1;
        c1 = e1 - c1;
        a1 -= b1;
        d1 += c1;
        dst[0] = FN(clip_pixel)(dst[0] + a1);
        dst[stride] = FN(clip_pixel)(dst[stride] + b1);
        dst[stride * 2] = FN(clip_pixel)(dst[stride * 2] + c1);
        dst[stride * 3] = FN(clip_pixel)(dst[stride * 3] + d1);
    }
}

#if BD == 8 && defined(__SSE2__)
// The 8-bit transforms in SSE2 (as libvpx's inv_txfm_sse2.c): eight 1-D
// transforms side by side, one per 16-bit lane, products summed in 32 bits
// (pmaddwd) before rounding. Where the C above wraps a value to 16 bits these
// saturate, which only a stream outside the spec's ranges can tell apart.

typedef struct {
    __m128i lo, hi;
} ItxSum; // eight unrounded 32-bit sums

typedef void (*ItxSse2)(__m128i *x);

#define A16 _mm_add_epi16
#define S16 _mm_sub_epi16

// a * ca + b * cb, lane by lane
static inline ItxSum itx_mad(__m128i a, __m128i b, int ca, int cb)
{
    __m128i c = _mm_set1_epi32((int)((uint32_t)(uint16_t)ca | (uint32_t)(uint16_t)cb << 16));
    return (ItxSum){ _mm_madd_epi16(_mm_unpacklo_epi16(a, b), c), _mm_madd_epi16(_mm_unpackhi_epi16(a, b), c) };
}

static inline ItxSum itx_add(ItxSum x, ItxSum y)
{
    return (ItxSum){ _mm_add_epi32(x.lo, y.lo), _mm_add_epi32(x.hi, y.hi) };
}

static inline ItxSum itx_sub(ItxSum x, ItxSum y)
{
    return (ItxSum){ _mm_sub_epi32(x.lo, y.lo), _mm_sub_epi32(x.hi, y.hi) };
}

// dct_round, back to 16 bits
static inline __m128i itx_round(ItxSum x)
{
    __m128i r = _mm_set1_epi32(1 << 13);
    return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(x.lo, r), 14), _mm_srai_epi32(_mm_add_epi32(x.hi, r), 14));
}

// dct_round(a * ca + b * cb)
static inline __m128i itx_dot(__m128i a, __m128i b, int ca, int cb)
{
    return itx_round(itx_mad(a, b, ca, cb));
}

// The C's BUTTERFLY
#define ITX_BF(a, b, ca, cb, oa, ob) (oa = itx_dot(a, b, ca, -(cb)), ob = itx_dot(a, b, cb, ca))

static void itx_idct4(__m128i *x)
{
    __m128i s0 = itx_dot(x[0], x[2], cospi_16_64, cospi_16_64), s1 = itx_dot(x[0], x[2], cospi_16_64, -cospi_16_64);
    __m128i s2 = itx_dot(x[1], x[3], cospi_24_64, -cospi_8_64), s3 = itx_dot(x[1], x[3], cospi_8_64, cospi_24_64);
    x[0] = A16(s0, s3);
    x[1] = A16(s1, s2);
    x[2] = S16(s1, s2);
    x[3] = S16(s0, s3);
}

// The C's sums regrouped by input pair (sinpi_1_9 + sinpi_2_9 is sinpi_4_9)
static void itx_iadst4(__m128i *x)
{
    __m128i x0 = x[0], x1 = x[1], x2 = x[2], x3 = x[3];
    x[0] = itx_round(itx_add(itx_mad(x0, x2, sinpi_1_9, sinpi_4_9), itx_mad(x1, x3, sinpi_3_9, sinpi_2_9)));
    x[1] = itx_round(itx_add(itx_mad(x0, x2, sinpi_2_9, -sinpi_1_9), itx_mad(x1, x3, sinpi_3_9, -sinpi_4_9)));
    x[2] = itx_round(itx_add(itx_mad(x0, x2, sinpi_3_9, -sinpi_3_9), itx_mad(x3, _mm_setzero_si128(), sinpi_3_9, 0)));
    x[3] = itx_round(itx_add(itx_mad(x0, x2, sinpi_4_9, sinpi_2_9), itx_mad(x1, x3, -sinpi_3_9, -sinpi_1_9)));
}

static void itx_idct8(__m128i *x)
{
    __m128i s4, s5, s6, s7;
    ITX_BF(x[1], x[7], cospi_28_64, cospi_4_64, s4, s7);
    ITX_BF(x[5], x[3], cospi_12_64, cospi_20_64, s5, s6);
    __m128i t0 = itx_dot(x[0], x[4], cospi_16_64, cospi_16_64), t1 = itx_dot(x[0], x[4], cospi_16_64, -cospi_16_64);
    __m128i t2, t3;
    ITX_BF(x[2], x[6], cospi_24_64, cospi_8_64, t2, t3);
    __m128i t4 = A16(s4, s5), t5 = S16(s4, s5), t6 = S16(s7, s6), t7 = A16(s6, s7);
    __m128i u0 = A16(t0, t3), u1 = A16(t1, t2), u2 = S16(t1, t2), u3 = S16(t0, t3);
    __m128i u5 = itx_dot(t6, t5, cospi_16_64, -cospi_16_64), u6 = itx_dot(t5, t6, cospi_16_64, cospi_16_64);
    x[0] = A16(u0, t7);
    x[1] = A16(u1, u6);
    x[2] = A16(u2, u5);
    x[3] = A16(u3, t4);
    x[4] = S16(u3, t4);
    x[5] = S16(u2, u5);
    x[6] = S16(u1, u6);
    x[7] = S16(u0, t7);
}

static void itx_iadst8(__m128i *x)
{
    __m128i x0 = x[7], x1 = x[0], x2 = x[5], x3 = x[2], x4 = x[3], x5 = x[4], x6 = x[1], x7 = x[6];
    ItxSum s0 = itx_mad(x0, x1, cospi_2_64, cospi_30_64), s1 = itx_mad(x0, x1, cospi_30_64, -cospi_2_64);
    ItxSum s2 = itx_mad(x2, x3, cospi_10_64, cospi_22_64), s3 = itx_mad(x2, x3, cospi_22_64, -cospi_10_64);
    ItxSum s4 = itx_mad(x4, x5, cospi_18_64, cospi_14_64), s5 = itx_mad(x4, x5, cospi_14_64, -cospi_18_64);
    ItxSum s6 = itx_mad(x6, x7, cospi_26_64, cospi_6_64), s7 = itx_mad(x6, x7, cospi_6_64, -cospi_26_64);
    x0 = itx_round(itx_add(s0, s4));
    x1 = itx_round(itx_add(s1, s5));
    x2 = itx_round(itx_add(s2, s6));
    x3 = itx_round(itx_add(s3, s7));
    x4 = itx_round(itx_sub(s0, s4));
    x5 = itx_round(itx_sub(s1, s5));
    x6 = itx_round(itx_sub(s2, s6));
    x7 = itx_round(itx_sub(s3, s7));

    s4 = itx_mad(x4, x5, cospi_8_64, cospi_24_64);
    s5 = itx_mad(x4, x5, cospi_24_64, -cospi_8_64);
    s6 = itx_mad(x6, x7, -cospi_24_64, cospi_8_64);
    s7 = itx_mad(x6, x7, cospi_8_64, cospi_24_64);
    __m128i y0 = A16(x0, x2), y1 = A16(x1, x3), y2 = S16(x0, x2), y3 = S16(x1, x3);
    x4 = itx_round(itx_add(s4, s6));
    x5 = itx_round(itx_add(s5, s7));
    x6 = itx_round(itx_sub(s4, s6));
    x7 = itx_round(itx_sub(s5, s7));

    __m128i zero = _mm_setzero_si128();
    x[0] = y0;
    x[1] = S16(zero, x4);
    x[2] = itx_dot(x6, x7, cospi_16_64, cospi_16_64);
    x[3] = S16(zero, itx_dot(y2, y3, cospi_16_64, cospi_16_64));
    x[4] = itx_dot(y2, y3, cospi_16_64, -cospi_16_64);
    x[5] = S16(zero, itx_dot(x6, x7, cospi_16_64, -cospi_16_64));
    x[6] = x5;
    x[7] = S16(zero, y1);
}

static void itx_idct16(__m128i *x)
{
    __m128i step1[16], step2[16];
    static const uint8_t order[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    for (int i = 0; i < 16; i++)
        step1[i] = x[order[i]];

    for (int i = 0; i < 8; i++)
        step2[i] = step1[i];
    ITX_BF(step1[8], step1[15], cospi_30_64, cospi_2_64, step2[8], step2[15]);
    ITX_BF(step1[9], step1[14], cospi_14_64, cospi_18_64, step2[9], step2[14]);
    ITX_BF(step1[10], step1[13], cospi_22_64, cospi_10_64, step2[10], step2[13]);
    ITX_BF(step1[11], step1[12], cospi_6_64, cospi_26_64, step2[11], step2[12]);

    for (int i = 0; i < 4; i++)
        step1[i] = step2[i];
    ITX_BF(step2[4], step2[7], cospi_28_64, cospi_4_64, step1[4], step1[7]);
    ITX_BF(step2[5], step2[6], cospi_12_64, cospi_20_64, step1[5], step1[6]);
    for (int i = 8; i < 16; i += 4) {
        step1[i] = A16(step2[i], step2[i + 1]);
        step1[i + 1] = S16(step2[i], step2[i + 1]);
        step1[i + 2] = S16(step2[i + 3], step2[i + 2]);
        step1[i + 3] = A16(step2[i + 2], step2[i + 3]);
    }

    step2[0] = itx_dot(step1[0], step1[1], cospi_16_64, cospi_16_64);
    step2[1] = itx_dot(step1[0], step1[1], cospi_16_64, -cospi_16_64);
    ITX_BF(step1[2], step1[3], cospi_24_64, cospi_8_64, step2[2], step2[3]);
    step2[4] = A16(step1[4], step1[5]);
    step2[5] = S16(step1[4], step1[5]);
    step2[6] = S16(step1[7], step1[6]);
    step2[7] = A16(step1[6], step1[7]);
    step2[8] = step1[8];
    step2[15] = step1[15];
    step2[9] = itx_dot(step1[9], step1[14], -cospi_8_64, cospi_24_64);
    step2[14] = itx_dot(step1[9], step1[14], cospi_24_64, cospi_8_64);
    step2[10] = itx_dot(step1[10], step1[13], -cospi_24_64, -cospi_8_64);
    step2[13] = itx_dot(step1[10], step1[13], -cospi_8_64, cospi_24_64);
    step2[11] = step1[11];
    step2[12] = step1[12];

    step1[0] = A16(step2[0], step2[3]);
    step1[1] = A16(step2[1], step2[2]);
    step1[2] = S16(step2[1], step2[2]);
    step1[3] = S16(step2[0], step2[3]);
    step1[4] = step2[4];
    step1[5] = itx_dot(step2[6], step2[5], cospi_16_64, -cospi_16_64);
    step1[6] = itx_dot(step2[5], step2[6], cospi_16_64, cospi_16_64);
    step1[7] = step2[7];
    step1[8] = A16(step2[8], step2[11]);
    step1[9] = A16(step2[9], step2[10]);
    step1[10] = S16(step2[9], step2[10]);
    step1[11] = S16(step2[8], step2[11]);
    step1[12] = S16(step2[15], step2[12]);
    step1[13] = S16(step2[14], step2[13]);
    step1[14] = A16(step2[13], step2[14]);
    step1[15] = A16(step2[12], step2[15]);

    for (int i = 0; i < 4; i++) {
        step2[i] = A16(step1[i], step1[7 - i]);
        step2[7 - i] = S16(step1[i], step1[7 - i]);
    }
    step2[8] = step1[8];
    step2[9] = step1[9];
    step2[10] = itx_dot(step1[10], step1[13], -cospi_16_64, cospi_16_64);
    step2[13] = itx_dot(step1[10], step1[13], cospi_16_64, cospi_16_64);
    step2[11] = itx_dot(step1[11], step1[12], -cospi_16_64, cospi_16_64);
    step2[12] = itx_dot(step1[11], step1[12], cospi_16_64, cospi_16_64);
    step2[14] = step1[14];
    step2[15] = step1[15];

    for (int i = 0; i < 8; i++) {
        x[i] = A16(step2[i], step2[15 - i]);
        x[15 - i] = S16(step2[i], step2[15 - i]);
    }
}

static void itx_iadst16(__m128i *x)
{
    __m128i x0 = x[15], x1 = x[0], x2 = x[13], x3 = x[2], x4 = x[11], x5 = x[4], x6 = x[9], x7 = x[6];
    __m128i x8 = x[7], x9 = x[8], x10 = x[5], x11 = x[10], x12 = x[3], x13 = x[12], x14 = x[1], x15 = x[14];
    ItxSum s0 = itx_mad(x0, x1, cospi_1_64, cospi_31_64), s1 = itx_mad(x0, x1, cospi_31_64, -cospi_1_64);
    ItxSum s2 = itx_mad(x2, x3, cospi_5_64, cospi_27_64), s3 = itx_mad(x2, x3, cospi_27_64, -cospi_5_64);
    ItxSum s4 = itx_mad(x4, x5, cospi_9_64, cospi_23_64), s5 = itx_mad(x4, x5, cospi_23_64, -cospi_9_64);
    ItxSum s6 = itx_mad(x6, x7, cospi_13_64, cospi_19_64), s7 = itx_mad(x6, x7, cospi_19_64, -cospi_13_64);
    ItxSum s8 = itx_mad(x8, x9, cospi_17_64, cospi_15_64), s9 = itx_mad(x8, x9, cospi_15_64, -cospi_17_64);
    ItxSum s10 = itx_mad(x10, x11, cospi_21_64, cospi_11_64), s11 = itx_mad(x10, x11, cospi_11_64, -cospi_21_64);
    ItxSum s12 = itx_mad(x12, x13, cospi_25_64, cospi_7_64), s13 = itx_mad(x12, x13, cospi_7_64, -cospi_25_64);
    ItxSum s14 = itx_mad(x14, x15, cospi_29_64, cospi_3_64), s15 = itx_mad(x14, x15, cospi_3_64, -cospi_29_64);
    x0 = itx_round(itx_add(s0, s8));
    x1 = itx_round(itx_add(s1, s9));
    x2 = itx_round(itx_add(s2, s10));
    x3 = itx_round(itx_add(s3, s11));
    x4 = itx_round(itx_add(s4, s12));
    x5 = itx_round(itx_add(s5, s13));
    x6 = itx_round(itx_add(s6, s14));
    x7 = itx_round(itx_add(s7, s15));
    x8 = itx_round(itx_sub(s0, s8));
    x9 = itx_round(itx_sub(s1, s9));
    x10 = itx_round(itx_sub(s2, s10));
    x11 = itx_round(itx_sub(s3, s11));
    x12 = itx_round(itx_sub(s4, s12));
    x13 = itx_round(itx_sub(s5, s13));
    x14 = itx_round(itx_sub(s6, s14));
    x15 = itx_round(itx_sub(s7, s15));

    s8 = itx_mad(x8, x9, cospi_4_64, cospi_28_64);
    s9 = itx_mad(x8, x9, cospi_28_64, -cospi_4_64);
    s10 = itx_mad(x10, x11, cospi_20_64, cospi_12_64);
    s11 = itx_mad(x10, x11, cospi_12_64, -cospi_20_64);
    s12 = itx_mad(x12, x13, -cospi_28_64, cospi_4_64);
    s13 = itx_mad(x12, x13, cospi_4_64, cospi_28_64);
    s14 = itx_mad(x14, x15, -cospi_12_64, cospi_20_64);
    s15 = itx_mad(x14, x15, cospi_20_64, cospi_12_64);
    __m128i y0 = A16(x0, x4), y1 = A16(x1, x5), y2 = A16(x2, x6), y3 = A16(x3, x7);
    __m128i y4 = S16(x0, x4), y5 = S16(x1, x5), y6 = S16(x2, x6), y7 = S16(x3, x7);
    x8 = itx_round(itx_add(s8, s12));
    x9 = itx_round(itx_add(s9, s13));
    x10 = itx_round(itx_add(s10, s14));
    x11 = itx_round(itx_add(s11, s15));
    x12 = itx_round(itx_sub(s8, s12));
    x13 = itx_round(itx_sub(s9, s13));
    x14 = itx_round(itx_sub(s10, s14));
    x15 = itx_round(itx_sub(s11, s15));

    s4 = itx_mad(y4, y5, cospi_8_64, cospi_24_64);
    s5 = itx_mad(y4, y5, cospi_24_64, -cospi_8_64);
    s6 = itx_mad(y6, y7, -cospi_24_64, cospi_8_64);
    s7 = itx_mad(y6, y7, cospi_8_64, cospi_24_64);
    s12 = itx_mad(x12, x13, cospi_8_64, cospi_24_64);
    s13 = itx_mad(x12, x13, cospi_24_64, -cospi_8_64);
    s14 = itx_mad(x14, x15, -cospi_24_64, cospi_8_64);
    s15 = itx_mad(x14, x15, cospi_8_64, cospi_24_64);
    x0 = A16(y0, y2);
    x1 = A16(y1, y3);
    x2 = S16(y0, y2);
    x3 = S16(y1, y3);
    x4 = itx_round(itx_add(s4, s6));
    x5 = itx_round(itx_add(s5, s7));
    x6 = itx_round(itx_sub(s4, s6));
    x7 = itx_round(itx_sub(s5, s7));
    __m128i z8 = A16(x8, x10), z9 = A16(x9, x11), z10 = S16(x8, x10), z11 = S16(x9, x11);
    x12 = itx_round(itx_add(s12, s14));
    x13 = itx_round(itx_add(s13, s15));
    x14 = itx_round(itx_sub(s12, s14));
    x15 = itx_round(itx_sub(s13, s15));

    __m128i zero = _mm_setzero_si128();
    x[0] = x0;
    x[1] = S16(zero, z8);
    x[2] = x12;
    x[3] = S16(zero, x4);
    x[4] = itx_dot(x6, x7, cospi_16_64, cospi_16_64);
    x[5] = itx_dot(x14, x15, -cospi_16_64, -cospi_16_64);
    x[6] = itx_dot(z10, z11, cospi_16_64, cospi_16_64);
    x[7] = itx_dot(x2, x3, -cospi_16_64, -cospi_16_64);
    x[8] = itx_dot(x2, x3, cospi_16_64, -cospi_16_64);
    x[9] = itx_dot(z10, z11, -cospi_16_64, cospi_16_64);
    x[10] = itx_dot(x14, x15, cospi_16_64, -cospi_16_64);
    x[11] = itx_dot(x6, x7, -cospi_16_64, cospi_16_64);
    x[12] = x5;
    x[13] = S16(zero, x13);
    x[14] = z9;
    x[15] = S16(zero, x1);
}

static void itx_idct32(__m128i *x)
{
    __m128i step1[32], step2[32];
    static const uint8_t order[16] = { 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30 };
    for (int i = 0; i < 16; i++)
        step1[i] = x[order[i]];
    // stage 1: odd inputs
    ITX_BF(x[1], x[31], cospi_31_64, cospi_1_64, step1[16], step1[31]);
    ITX_BF(x[17], x[15], cospi_15_64, cospi_17_64, step1[17], step1[30]);
    ITX_BF(x[9], x[23], cospi_23_64, cospi_9_64, step1[18], step1[29]);
    ITX_BF(x[25], x[7], cospi_7_64, cospi_25_64, step1[19], step1[28]);
    ITX_BF(x[5], x[27], cospi_27_64, cospi_5_64, step1[20], step1[27]);
    ITX_BF(x[21], x[11], cospi_11_64, cospi_21_64, step1[21], step1[26]);
    ITX_BF(x[13], x[19], cospi_19_64, cospi_13_64, step1[22], step1[25]);
    ITX_BF(x[29], x[3], cospi_3_64, cospi_29_64, step1[23], step1[24]);

    // stage 2
    for (int i = 0; i < 8; i++)
        step2[i] = step1[i];
    ITX_BF(step1[8], step1[15], cospi_30_64, cospi_2_64, step2[8], step2[15]);
    ITX_BF(step1[9], step1[14], cospi_14_64, cospi_18_64, step2[9], step2[14]);
    ITX_BF(step1[10], step1[13], cospi_22_64, cospi_10_64, step2[10], step2[13]);
    ITX_BF(step1[11], step1[12], cospi_6_64, cospi_26_64, step2[11], step2[12]);
    for (int i = 16; i < 32; i += 4) {
        step2[i] = A16(step1[i], step1[i + 1]);
        step2[i + 1] = S16(step1[i], step1[i + 1]);
        step2[i + 2] = S16(step1[i + 3], step1[i + 2]);
        step2[i + 3] = A16(step1[i + 2], step1[i + 3]);
    }

    // stage 3
    for (int i = 0; i < 4; i++)
        step1[i] = step2[i];
    ITX_BF(step2[4], step2[7], cospi_28_64, cospi_4_64, step1[4], step1[7]);
    ITX_BF(step2[5], step2[6], cospi_12_64, cospi_20_64, step1[5], step1[6]);
    for (int i = 8; i < 16; i += 4) {
        step1[i] = A16(step2[i], step2[i + 1]);
        step1[i + 1] = S16(step2[i], step2[i + 1]);
        step1[i + 2] = S16(step2[i + 3], step2[i + 2]);
        step1[i + 3] = A16(step2[i + 2], step2[i + 3]);
    }
    step1[16] = step2[16];
    step1[31] = step2[31];
    step1[17] = itx_dot(step2[17], step2[30], -cospi_4_64, cospi_28_64);
    step1[30] = itx_dot(step2[17], step2[30], cospi_28_64, cospi_4_64);
    step1[18] = itx_dot(step2[18], step2[29], -cospi_28_64, -cospi_4_64);
    step1[29] = itx_dot(step2[18], step2[29], -cospi_4_64, cospi_28_64);
    step1[19] = step2[19];
    step1[20] = step2[20];
    step1[21] = itx_dot(step2[21], step2[26], -cospi_20_64, cospi_12_64);
    step1[26] = itx_dot(step2[21], step2[26], cospi_12_64, cospi_20_64);
    step1[22] = itx_dot(step2[22], step2[25], -cospi_12_64, -cospi_20_64);
    step1[25] = itx_dot(step2[22], step2[25], -cospi_20_64, cospi_12_64);
    step1[23] = step2[23];
    step1[24] = step2[24];
    step1[27] = step2[27];
    step1[28] = step2[28];

    // stage 4
    step2[0] = itx_dot(step1[0], step1[1], cospi_16_64, cospi_16_64);
    step2[1] = itx_dot(step1[0], step1[1], cospi_16_64, -cospi_16_64);
    ITX_BF(step1[2], step1[3], cospi_24_64, cospi_8_64, step2[2], step2[3]);
    step2[4] = A16(step1[4], step1[5]);
    step2[5] = S16(step1[4], step1[5]);
    step2[6] = S16(step1[7], step1[6]);
    step2[7] = A16(step1[6], step1[7]);
    step2[8] = step1[8];
    step2[15] = step1[15];
    step2[9] = itx_dot(step1[9], step1[14], -cospi_8_64, cospi_24_64);
    step2[14] = itx_dot(step1[9], step1[14], cospi_24_64, cospi_8_64);
    step2[10] = itx_dot(step1[10], step1[13], -cospi_24_64, -cospi_8_64);
    step2[13] = itx_dot(step1[10], step1[13], -cospi_8_64, cospi_24_64);
    step2[11] = step1[11];
    step2[12] = step1[12];
    for (int i = 16; i < 32; i += 8) {
        step2[i] = A16(step1[i], step1[i + 3]);
        step2[i + 1] = A16(step1[i + 1], step1[i + 2]);
        step2[i + 2] = S16(step1[i + 1], step1[i + 2]);
        step2[i + 3] = S16(step1[i], step1[i + 3]);
        step2[i + 4] = S16(step1[i + 7], step1[i + 4]);
        step2[i + 5] = S16(step1[i + 6], step1[i + 5]);
        step2[i + 6] = A16(step1[i + 5], step1[i + 6]);
        step2[i + 7] = A16(step1[i + 4], step1[i + 7]);
    }

    // stage 5
    step1[0] = A16(step2[0], step2[3]);
    step1[1] = A16(step2[1], step2[2]);
    step1[2] = S16(step2[1], step2[2]);
    step1[3] = S16(step2[0], step2[3]);
    step1[4] = step2[4];
    step1[5] = itx_dot(step2[6], step2[5], cospi_16_64, -cospi_16_64);
    step1[6] = itx_dot(step2[5], step2[6], cospi_16_64, cospi_16_64);
    step1[7] = step2[7];
    step1[8] = A16(step2[8], step2[11]);
    step1[9] = A16(step2[9], step2[10]);
    step1[10] = S16(step2[9], step2[10]);
    step1[11] = S16(step2[8], step2[11]);
    step1[12] = S16(step2[15], step2[12]);
    step1[13] = S16(step2[14], step2[13]);
    step1[14] = A16(step2[13], step2[14]);
    step1[15] = A16(step2[12], step2[15]);
    step1[16] = step2[16];
    step1[17] = step2[17];
    step1[18] = itx_dot(step2[18], step2[29], -cospi_8_64, cospi_24_64);
    step1[29] = itx_dot(step2[18], step2[29], cospi_24_64, cospi_8_64);
    step1[19] = itx_dot(step2[19], step2[28], -cospi_8_64, cospi_24_64);
    step1[28] = itx_dot(step2[19], step2[28], cospi_24_64, cospi_8_64);
    step1[20] = itx_dot(step2[20], step2[27], -cospi_24_64, -cospi_8_64);
    step1[27] = itx_dot(step2[20], step2[27], -cospi_8_64, cospi_24_64);
    step1[21] = itx_dot(step2[21], step2[26], -cospi_24_64, -cospi_8_64);
    step1[26] = itx_dot(step2[21], step2[26], -cospi_8_64, cospi_24_64);
    for (int i = 22; i < 26; i++)
        step1[i] = step2[i];
    step1[30] = step2[30];
    step1[31] = step2[31];

    // stage 6
    for (int i = 0; i < 4; i++) {
        step2[i] = A16(step1[i], step1[7 - i]);
        step2[7 - i] = S16(step1[i], step1[7 - i]);
    }
    step2[8] = step1[8];
    step2[9] = step1[9];
    step2[10] = itx_dot(step1[10], step1[13], -cospi_16_64, cospi_16_64);
    step2[13] = itx_dot(step1[10], step1[13], cospi_16_64, cospi_16_64);
    step2[11] = itx_dot(step1[11], step1[12], -cospi_16_64, cospi_16_64);
    step2[12] = itx_dot(step1[11], step1[12], cospi_16_64, cospi_16_64);
    step2[14] = step1[14];
    step2[15] = step1[15];
    for (int i = 0; i < 4; i++) {
        step2[16 + i] = A16(step1[16 + i], step1[23 - i]);
        step2[23 - i] = S16(step1[16 + i], step1[23 - i]);
        step2[24 + i] = S16(step1[31 - i], step1[24 + i]);
        step2[31 - i] = A16(step1[24 + i], step1[31 - i]);
    }

    // stage 7
    for (int i = 0; i < 8; i++) {
        step1[i] = A16(step2[i], step2[15 - i]);
        step1[15 - i] = S16(step2[i], step2[15 - i]);
    }
    for (int i = 16; i < 20; i++)
        step1[i] = step2[i];
    for (int i = 0; i < 4; i++) {
        step1[20 + i] = itx_dot(step2[20 + i], step2[27 - i], -cospi_16_64, cospi_16_64);
        step1[27 - i] = itx_dot(step2[20 + i], step2[27 - i], cospi_16_64, cospi_16_64);
    }
    for (int i = 28; i < 32; i++)
        step1[i] = step2[i];

    for (int i = 0; i < 16; i++) {
        x[i] = A16(step1[i], step1[31 - i]);
        x[31 - i] = S16(step1[i], step1[31 - i]);
    }
}

#undef ITX_BF
#undef A16
#undef S16

// Rows of eight 16-bit values to columns
static inline void itx_transpose8(const __m128i *in, __m128i *out)
{
    __m128i a0 = _mm_unpacklo_epi16(in[0], in[1]), a1 = _mm_unpacklo_epi16(in[2], in[3]);
    __m128i a2 = _mm_unpacklo_epi16(in[4], in[5]), a3 = _mm_unpacklo_epi16(in[6], in[7]);
    __m128i a4 = _mm_unpackhi_epi16(in[0], in[1]), a5 = _mm_unpackhi_epi16(in[2], in[3]);
    __m128i a6 = _mm_unpackhi_epi16(in[4], in[5]), a7 = _mm_unpackhi_epi16(in[6], in[7]);
    __m128i b0 = _mm_unpacklo_epi32(a0, a1), b1 = _mm_unpacklo_epi32(a2, a3);
    __m128i b2 = _mm_unpackhi_epi32(a0, a1), b3 = _mm_unpackhi_epi32(a2, a3);
    __m128i b4 = _mm_unpacklo_epi32(a4, a5), b5 = _mm_unpacklo_epi32(a6, a7);
    __m128i b6 = _mm_unpackhi_epi32(a4, a5), b7 = _mm_unpackhi_epi32(a6, a7);
    out[0] = _mm_unpacklo_epi64(b0, b1);
    out[1] = _mm_unpackhi_epi64(b0, b1);
    out[2] = _mm_unpacklo_epi64(b2, b3);
    out[3] = _mm_unpackhi_epi64(b2, b3);
    out[4] = _mm_unpacklo_epi64(b4, b5);
    out[5] = _mm_unpackhi_epi64(b4, b5);
    out[6] = _mm_unpacklo_epi64(b6, b7);
    out[7] = _mm_unpackhi_epi64(b6, b7);
}

// The same for four values in the low lanes
static inline void itx_transpose4(const __m128i *in, __m128i *out)
{
    __m128i a0 = _mm_unpacklo_epi16(in[0], in[1]), a1 = _mm_unpacklo_epi16(in[2], in[3]);
    __m128i b0 = _mm_unpacklo_epi32(a0, a1), b1 = _mm_unpackhi_epi32(a0, a1);
    out[0] = b0;
    out[1] = _mm_unpackhi_epi64(b0, b0);
    out[2] = b1;
    out[3] = _mm_unpackhi_epi64(b1, b1);
}

// Eight residuals rounded and added to eight (or four) pixels
static inline void itx_add8(uint8_t *dst, __m128i v, __m128i rnd, __m128i shift, int w)
{
    __m128i zero = _mm_setzero_si128();
    v = _mm_sra_epi16(_mm_adds_epi16(v, rnd), shift);
    if (w == 4) {
        int32_t p;
        memcpy(&p, dst, 4);
        p = _mm_cvtsi128_si32(_mm_packus_epi16(_mm_add_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(p), zero), v), zero));
        memcpy(dst, &p, 4);
    } else {
        __m128i p = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)dst), zero);
        _mm_storel_epi64((__m128i *)dst, _mm_packus_epi16(_mm_add_epi16(p, v), zero));
    }
}

static void itx_4x4_sse2(const int32_t *in, uint8_t *dst, int stride, ItxSse2 row_tx, ItxSse2 col_tx)
{
    __m128i r[4], x[4];
    for (int i = 0; i < 4; i++)
        r[i] = _mm_packs_epi32(_mm_loadu_si128((const __m128i *)(in + 4 * i)), _mm_setzero_si128());
    itx_transpose4(r, x);
    row_tx(x);
    itx_transpose4(x, r);
    col_tx(r);
    for (int i = 0; i < 4; i++)
        itx_add8(dst + i * stride, r[i], _mm_set1_epi16(8), _mm_cvtsi32_si128(4), 4);
}

// Rows then columns, eight at a time, through transposes. Only the first
// `rows` rows of coefficients can be nonzero.
static void itx_2d_sse2(const int32_t *in, uint8_t *dst, int stride, int n, int rows, ItxSse2 row_tx,
                        ItxSse2 col_tx, int shift)
{
    __m128i buf[4][32], x[32];
    for (int r0 = 0; r0 < rows; r0 += 8) {
        for (int c = 0; c < n; c += 8) {
            __m128i t[8];
            for (int i = 0; i < 8; i++) {
                const int32_t *p = in + (r0 + i) * n + c;
                t[i] = _mm_packs_epi32(_mm_loadu_si128((const __m128i *)p), _mm_loadu_si128((const __m128i *)(p + 4)));
            }
            itx_transpose8(t, x + c);
        }
        row_tx(x);
        for (int c = 0; c < n; c += 8)
            itx_transpose8(x + c, &buf[c / 8][r0]);
    }
    int done = (rows + 7) & ~7;
    __m128i rnd = _mm_set1_epi16((int16_t)(1 << (shift - 1))), sh = _mm_cvtsi32_si128(shift);
    for (int g = 0; g < n / 8; g++) {
        __m128i *col = buf[g];
        for (int r = done; r < n; r++)
            col[r] = _mm_setzero_si128();
        col_tx(col);
        for (int r = 0; r < n; r++)
            itx_add8(dst + r * stride + 8 * g, col[r], rnd, sh, 8);
    }
}

// A constant added to an n x n block, saturating as clip_pixel
static void sse2_add_dc(uint8_t *dst, int stride, int n, int a1)
{
    int m = vp9_abs(a1);
    __m128i v = _mm_set1_epi8((char)(m > 255 ? 255 : m));
    for (int y = 0; y < n; y++, dst += stride) {
        if (n == 4) {
            int32_t p;
            memcpy(&p, dst, 4);
            __m128i d = _mm_cvtsi32_si128(p);
            p = _mm_cvtsi128_si32(a1 >= 0 ? _mm_adds_epu8(d, v) : _mm_subs_epu8(d, v));
            memcpy(dst, &p, 4);
        } else if (n == 8) {
            __m128i d = _mm_loadl_epi64((const __m128i *)dst);
            _mm_storel_epi64((__m128i *)dst, a1 >= 0 ? _mm_adds_epu8(d, v) : _mm_subs_epu8(d, v));
        } else {
            for (int x = 0; x < n; x += 16) {
                __m128i d = _mm_loadu_si128((const __m128i *)(dst + x));
                _mm_storeu_si128((__m128i *)(dst + x), a1 >= 0 ? _mm_adds_epu8(d, v) : _mm_subs_epu8(d, v));
            }
        }
    }
}
#endif

// libvpx's vp9_idct*_add / vp9_iht*_add: the coefficients in t->dqcoeff,
// added to the prediction at dst.
static void FN(inverse_transform)(Vp9Tile *t, int tx_type, int tx_size, uint8_t *dst8, int stride8, int eob)
{
    pixel *dst = (pixel *)dst8;
    int stride = stride8 / (int)sizeof(pixel);
    const int32_t *in = t->dqcoeff;
    if (t->d->lossless) {
        FN(iwht4x4_add)(in, dst, stride);
        return;
    }
    int n = 4 << tx_size, shift = tx_size == TX_4X4 ? 4 : tx_size == TX_8X8 ? 5 : 6, rows = n;
    bool col_adst = false, row_adst = false;
    if (tx_type == DCT_DCT || tx_size == TX_32X32) {
        if (eob == 1) { // DC only
            int32_t out = dct_round((STEP)in[0] * cospi_16_64);
            out = dct_round(out * cospi_16_64);
            int a1 = ROUND_POWER_OF_TWO(out, shift);
#if BD == 8 && defined(__SSE2__)
            sse2_add_dc(dst, stride, n, a1);
#else
            for (int y = 0; y < n; y++, dst += stride)
                for (int x = 0; x < n; x++)
                    dst[x] = FN(clip_pixel)(dst[x] + a1);
#endif
            return;
        }
        // The first coefficients in scan order lie in the top rows
        if (tx_size == TX_8X8 && eob <= 12)
            rows = 4;
        else if (tx_size == TX_16X16)
            rows = eob <= 10 ? 4 : eob <= 38 ? 8 : 16;
        else if (tx_size == TX_32X32)
            rows = eob <= 34 ? 8 : eob <= 135 ? 16 : 32;
    } else {
        // ADST_DCT is ADST down the columns, DCT_ADST along the rows
        col_adst = tx_type == ADST_DCT || tx_type == ADST_ADST;
        row_adst = tx_type == DCT_ADST || tx_type == ADST_ADST;
    }
#if BD == 8 && defined(__SSE2__)
    static const ItxSse2 dct[4] = { itx_idct4, itx_idct8, itx_idct16, itx_idct32 };
    static const ItxSse2 adst[3] = { itx_iadst4, itx_iadst8, itx_iadst16 };
    ItxSse2 row_tx = row_adst ? adst[tx_size] : dct[tx_size], col_tx = col_adst ? adst[tx_size] : dct[tx_size];
    if (n == 4)
        itx_4x4_sse2(in, dst, stride, row_tx, col_tx);
    else
        itx_2d_sse2(in, dst, stride, n, rows, row_tx, col_tx, shift);
#else
    static const Transform1D dct[4] = { FN(idct4), FN(idct8), FN(idct16), FN(idct32) };
    static const Transform1D adst[3] = { FN(iadst4), FN(iadst8), FN(iadst16) };
    FN(inverse_2d)(in, dst, stride, n, rows, row_adst ? adst[tx_size] : dct[tx_size],
                   col_adst ? adst[tx_size] : dct[tx_size], shift);
#endif
}

// ---------------------------------------------------------------------------
// Intra predictors (vpx_dsp/intrapred.c)

#if BD == 8
#define AVG3(a, b, c) (((a) + 2 * (b) + (c) + 2) >> 2)
#define AVG2(a, b) (((a) + (b) + 1) >> 1)
#define DST(x, y) dst[(x) + (y)*stride]
#endif

typedef void (*FN(IntraPred))(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left);

static void FN(d207_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)above;
    int r, c;
    for (r = 0; r < bs - 1; ++r)
        dst[r * stride] = (pixel)AVG2(left[r], left[r + 1]);
    dst[(bs - 1) * stride] = left[bs - 1];
    dst++;
    for (r = 0; r < bs - 2; ++r)
        dst[r * stride] = (pixel)AVG3(left[r], left[r + 1], left[r + 2]);
    dst[(bs - 2) * stride] = (pixel)AVG3(left[bs - 2], left[bs - 1], left[bs - 1]);
    dst[(bs - 1) * stride] = left[bs - 1];
    dst++;
    for (c = 0; c < bs - 2; ++c)
        dst[(bs - 1) * stride + c] = left[bs - 1];
    for (r = bs - 2; r >= 0; --r)
        for (c = 0; c < bs - 2; ++c)
            dst[r * stride + c] = dst[(r + 1) * stride + c - 2];
}

static void FN(d63_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    for (int c = 0; c < bs; ++c) {
        dst[c] = (pixel)AVG2(above[c], above[c + 1]);
        dst[stride + c] = (pixel)AVG3(above[c], above[c + 1], above[c + 2]);
    }
    for (int r = 2, size = bs - 2; r < bs; r += 2, --size) {
        for (int c = 0; c < bs; c++) {
            dst[r * stride + c] = c < size ? dst[(r >> 1) + c] : above[bs - 1];
            dst[(r + 1) * stride + c] = c < size ? dst[stride + (r >> 1) + c] : above[bs - 1];
        }
    }
}

static void FN(d45_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    const pixel above_right = above[bs - 1];
    const pixel *row0 = dst;
    for (int x = 0; x < bs - 1; ++x)
        dst[x] = (pixel)AVG3(above[x], above[x + 1], above[x + 2]);
    dst[bs - 1] = above_right;
    dst += stride;
    for (int x = 1, size = bs - 2; x < bs; ++x, --size) {
        for (int c = 0; c < bs; c++)
            dst[c] = c < size ? row0[x + c] : above_right;
        dst += stride;
    }
}

static void FN(d117_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    int r, c;
    for (c = 0; c < bs; c++)
        dst[c] = (pixel)AVG2(above[c - 1], above[c]);
    dst += stride;
    dst[0] = (pixel)AVG3(left[0], above[-1], above[0]);
    for (c = 1; c < bs; c++)
        dst[c] = (pixel)AVG3(above[c - 2], above[c - 1], above[c]);
    dst += stride;
    dst[0] = (pixel)AVG3(above[-1], left[0], left[1]);
    for (r = 3; r < bs; ++r)
        dst[(r - 2) * stride] = (pixel)AVG3(left[r - 3], left[r - 2], left[r - 1]);
    for (r = 2; r < bs; ++r) {
        for (c = 1; c < bs; c++)
            dst[c] = dst[-2 * stride + c - 1];
        dst += stride;
    }
}

static void FN(d135_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    pixel border[32 + 32 - 1]; // outer border from bottom-left to top-right
    int i;
    if (bs > 32)
        __builtin_unreachable(); // what the compiler can't see
    for (i = 0; i < bs - 2; ++i)
        border[i] = (pixel)AVG3(left[bs - 3 - i], left[bs - 2 - i], left[bs - 1 - i]);
    border[bs - 2] = (pixel)AVG3(above[-1], left[0], left[1]);
    border[bs - 1] = (pixel)AVG3(left[0], above[-1], above[0]);
    border[bs - 0] = (pixel)AVG3(above[-1], above[0], above[1]);
    for (i = 0; i < bs - 2; ++i)
        border[bs + 1 + i] = (pixel)AVG3(above[i], above[i + 1], above[i + 2]);
    for (i = 0; i < bs; ++i)
        memcpy(dst + i * stride, border + bs - 1 - i, (size_t)bs * sizeof(pixel));
}

static void FN(d153_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    int r, c;
    dst[0] = (pixel)AVG2(above[-1], left[0]);
    for (r = 1; r < bs; r++)
        dst[r * stride] = (pixel)AVG2(left[r - 1], left[r]);
    dst++;
    dst[0] = (pixel)AVG3(left[0], above[-1], above[0]);
    dst[stride] = (pixel)AVG3(above[-1], left[0], left[1]);
    for (r = 2; r < bs; r++)
        dst[r * stride] = (pixel)AVG3(left[r - 2], left[r - 1], left[r]);
    dst++;
    for (c = 0; c < bs - 2; c++)
        dst[c] = (pixel)AVG3(above[c - 1], above[c], above[c + 1]);
    dst += stride;
    for (r = 1; r < bs; ++r) {
        for (c = 0; c < bs - 2; c++)
            dst[c] = dst[-stride + c - 2];
        dst += stride;
    }
}

static void FN(v_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    for (int r = 0; r < bs; r++, dst += stride)
        memcpy(dst, above, (size_t)bs * sizeof(pixel));
}

static void FN(h_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)above;
    for (int r = 0; r < bs; r++, dst += stride)
        FN(fill_pixels)(dst, left[r], bs);
}

static void FN(tm_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    int ytop_left = above[-1];
    for (int r = 0; r < bs; r++, dst += stride)
        for (int c = 0; c < bs; c++)
            dst[c] = FN(clip_pixel)(left[r] + above[c] - ytop_left);
}

static void FN(fill)(pixel *dst, ptrdiff_t stride, int bs, int v)
{
    for (int r = 0; r < bs; r++, dst += stride)
        FN(fill_pixels)(dst, v, bs);
}

static void FN(dc_128_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)above;
    (void)left;
    FN(fill)(dst, stride, bs, BASE);
}

static void FN(dc_left_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)above;
    int sum = 0;
    for (int i = 0; i < bs; i++)
        sum += left[i];
    FN(fill)(dst, stride, bs, (sum + (bs >> 1)) / bs);
}

static void FN(dc_top_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    int sum = 0;
    for (int i = 0; i < bs; i++)
        sum += above[i];
    FN(fill)(dst, stride, bs, (sum + (bs >> 1)) / bs);
}

static void FN(dc_predictor)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    int sum = 0, count = 2 * bs;
    for (int i = 0; i < bs; i++)
        sum += above[i] + left[i];
    FN(fill)(dst, stride, bs, (sum + (count >> 1)) / count);
}

// The 4x4 versions of the diagonal modes differ from the general ones
static void FN(d207_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)above;
    (void)bs;
    const int I = left[0], J = left[1], K = left[2], L = left[3];
    DST(0, 0) = (pixel)AVG2(I, J);
    DST(2, 0) = DST(0, 1) = (pixel)AVG2(J, K);
    DST(2, 1) = DST(0, 2) = (pixel)AVG2(K, L);
    DST(1, 0) = (pixel)AVG3(I, J, K);
    DST(3, 0) = DST(1, 1) = (pixel)AVG3(J, K, L);
    DST(3, 1) = DST(1, 2) = (pixel)AVG3(K, L, L);
    DST(3, 2) = DST(2, 2) = DST(0, 3) = DST(1, 3) = DST(2, 3) = DST(3, 3) = (pixel)L;
}

static void FN(d63_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    (void)bs;
    const int A = above[0], B = above[1], C = above[2], D = above[3], E = above[4], F = above[5], G = above[6];
    DST(0, 0) = (pixel)AVG2(A, B);
    DST(1, 0) = DST(0, 2) = (pixel)AVG2(B, C);
    DST(2, 0) = DST(1, 2) = (pixel)AVG2(C, D);
    DST(3, 0) = DST(2, 2) = (pixel)AVG2(D, E);
    DST(3, 2) = (pixel)AVG2(E, F);
    DST(0, 1) = (pixel)AVG3(A, B, C);
    DST(1, 1) = DST(0, 3) = (pixel)AVG3(B, C, D);
    DST(2, 1) = DST(1, 3) = (pixel)AVG3(C, D, E);
    DST(3, 1) = DST(2, 3) = (pixel)AVG3(D, E, F);
    DST(3, 3) = (pixel)AVG3(E, F, G);
}

static void FN(d45_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)left;
    (void)bs;
    const int A = above[0], B = above[1], C = above[2], D = above[3], E = above[4], F = above[5], G = above[6],
              H = above[7];
    DST(0, 0) = (pixel)AVG3(A, B, C);
    DST(1, 0) = DST(0, 1) = (pixel)AVG3(B, C, D);
    DST(2, 0) = DST(1, 1) = DST(0, 2) = (pixel)AVG3(C, D, E);
    DST(3, 0) = DST(2, 1) = DST(1, 2) = DST(0, 3) = (pixel)AVG3(D, E, F);
    DST(3, 1) = DST(2, 2) = DST(1, 3) = (pixel)AVG3(E, F, G);
    DST(3, 2) = DST(2, 3) = (pixel)AVG3(F, G, H);
    DST(3, 3) = (pixel)H;
}

static void FN(d117_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)bs;
    const int I = left[0], J = left[1], K = left[2], X = above[-1], A = above[0], B = above[1], C = above[2],
              D = above[3];
    DST(0, 0) = DST(1, 2) = (pixel)AVG2(X, A);
    DST(1, 0) = DST(2, 2) = (pixel)AVG2(A, B);
    DST(2, 0) = DST(3, 2) = (pixel)AVG2(B, C);
    DST(3, 0) = (pixel)AVG2(C, D);
    DST(0, 3) = (pixel)AVG3(K, J, I);
    DST(0, 2) = (pixel)AVG3(J, I, X);
    DST(0, 1) = DST(1, 3) = (pixel)AVG3(I, X, A);
    DST(1, 1) = DST(2, 3) = (pixel)AVG3(X, A, B);
    DST(2, 1) = DST(3, 3) = (pixel)AVG3(A, B, C);
    DST(3, 1) = (pixel)AVG3(B, C, D);
}

static void FN(d135_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)bs;
    const int I = left[0], J = left[1], K = left[2], L = left[3], X = above[-1], A = above[0], B = above[1],
              C = above[2], D = above[3];
    DST(0, 3) = (pixel)AVG3(J, K, L);
    DST(1, 3) = DST(0, 2) = (pixel)AVG3(I, J, K);
    DST(2, 3) = DST(1, 2) = DST(0, 1) = (pixel)AVG3(X, I, J);
    DST(3, 3) = DST(2, 2) = DST(1, 1) = DST(0, 0) = (pixel)AVG3(A, X, I);
    DST(3, 2) = DST(2, 1) = DST(1, 0) = (pixel)AVG3(B, A, X);
    DST(3, 1) = DST(2, 0) = (pixel)AVG3(C, B, A);
    DST(3, 0) = (pixel)AVG3(D, C, B);
}

static void FN(d153_4x4)(pixel *dst, ptrdiff_t stride, int bs, const pixel *above, const pixel *left)
{
    (void)bs;
    const int I = left[0], J = left[1], K = left[2], L = left[3], X = above[-1], A = above[0], B = above[1],
              C = above[2];
    DST(0, 0) = DST(2, 1) = (pixel)AVG2(I, X);
    DST(0, 1) = DST(2, 2) = (pixel)AVG2(J, I);
    DST(0, 2) = DST(2, 3) = (pixel)AVG2(K, J);
    DST(0, 3) = (pixel)AVG2(L, K);
    DST(3, 0) = (pixel)AVG3(A, B, C);
    DST(2, 0) = (pixel)AVG3(X, A, B);
    DST(1, 0) = DST(3, 1) = (pixel)AVG3(I, X, A);
    DST(1, 1) = DST(3, 2) = (pixel)AVG3(J, I, X);
    DST(1, 2) = DST(3, 3) = (pixel)AVG3(K, J, I);
    DST(1, 3) = (pixel)AVG3(L, K, J);
}

#if BD == 8
enum { NEED_LEFT = 2, NEED_ABOVE = 4, NEED_ABOVERIGHT = 8 };

static const uint8_t extend_modes[10] = {
    NEED_ABOVE | NEED_LEFT, NEED_ABOVE, NEED_LEFT, NEED_ABOVERIGHT, NEED_LEFT | NEED_ABOVE,
    NEED_LEFT | NEED_ABOVE, NEED_LEFT | NEED_ABOVE, NEED_LEFT, NEED_ABOVERIGHT, NEED_LEFT | NEED_ABOVE,
};
#endif

// libvpx's build_intra_predictors: gather the edges, then predict.
static void FN(predict_intra)(Vp9Tile *t, int plane, int tx_size, int mode, int col, int row, uint8_t *dst8,
                              int stride8)
{
    const Vp9Decoder *d = t->d;
    const Vp9Frame *f = &d->frames[d->cur];
    pixel *dst = (pixel *)dst8;
    const pixel *ref = dst;
    ptrdiff_t stride = stride8 / (ptrdiff_t)sizeof(pixel);
    int bw = 1 << t->plane[plane].n4_wl, txw = 1 << tx_size;
    bool up_available = row || t->above_mi, left_available = col || t->left_mi;
    bool right_available = col + txw < bw;
    int x = col * 4, y = row * 4, bs = 4 << tx_size;
    int ss_x = t->plane[plane].ss_x, ss_y = t->plane[plane].ss_y;
    int frame_width = plane ? f->uv_aligned_width : f->aligned_width;
    int frame_height = plane ? f->uv_aligned_height : f->aligned_height;
    int x0 = (-t->mb_to_left_edge >> (3 + ss_x)) + x, y0 = (-t->mb_to_top_edge >> (3 + ss_y)) + y;
    pixel left_col[32];
    pixel above_data[64 + 16];
    pixel *above_row = above_data + 16;
    const pixel *const_above_row = above_row;
    int i;

    if (extend_modes[mode] & NEED_LEFT) {
        if (left_available) {
            if (t->mb_to_bottom_edge < 0 && y0 + bs > frame_height) {
                int extend_bottom = frame_height - y0;
                for (i = 0; i < extend_bottom; ++i)
                    left_col[i] = ref[i * stride - 1];
                for (; i < bs; ++i)
                    left_col[i] = ref[(extend_bottom - 1) * stride - 1];
            } else {
                for (i = 0; i < bs; ++i)
                    left_col[i] = ref[i * stride - 1];
            }
        } else {
            FN(fill_pixels)(left_col, BASE + 1, bs);
        }
    }

    if (extend_modes[mode] & NEED_ABOVE) {
        if (up_available) {
            const pixel *above_ref = ref - stride;
            if (t->mb_to_right_edge < 0) {
                if (x0 + bs <= frame_width) {
                    memcpy(above_row, above_ref, (size_t)(bs) * sizeof(pixel));
                } else if (x0 <= frame_width) {
                    int r = frame_width - x0;
                    memcpy(above_row, above_ref, (size_t)(r) * sizeof(pixel));
                    FN(fill_pixels)(above_row + r, above_row[r - 1], (x0 + bs - frame_width));
                }
            } else {
                if (bs == 4 && right_available && left_available)
                    const_above_row = above_ref;
                else
                    memcpy(above_row, above_ref, (size_t)(bs) * sizeof(pixel));
            }
            above_row[-1] = left_available ? above_ref[-1] : BASE + 1;
        } else {
            FN(fill_pixels)(above_row, BASE - 1, bs);
            above_row[-1] = BASE - 1;
        }
    }

    if (extend_modes[mode] & NEED_ABOVERIGHT) {
        if (up_available) {
            const pixel *above_ref = ref - stride;
            if (t->mb_to_right_edge < 0) {
                if (x0 + 2 * bs <= frame_width) {
                    if (right_available && bs == 4) {
                        memcpy(above_row, above_ref, (size_t)((2 * bs)) * sizeof(pixel));
                    } else {
                        memcpy(above_row, above_ref, (size_t)(bs) * sizeof(pixel));
                        FN(fill_pixels)(above_row + bs, above_row[bs - 1], bs);
                    }
                } else if (x0 + bs <= frame_width) {
                    int r = frame_width - x0;
                    if (right_available && bs == 4) {
                        memcpy(above_row, above_ref, (size_t)(r) * sizeof(pixel));
                        FN(fill_pixels)(above_row + r, above_row[r - 1], (x0 + 2 * bs - frame_width));
                    } else {
                        memcpy(above_row, above_ref, (size_t)(bs) * sizeof(pixel));
                        FN(fill_pixels)(above_row + bs, above_row[bs - 1], bs);
                    }
                } else if (x0 <= frame_width) {
                    int r = frame_width - x0;
                    memcpy(above_row, above_ref, (size_t)(r) * sizeof(pixel));
                    FN(fill_pixels)(above_row + r, above_row[r - 1], (x0 + 2 * bs - frame_width));
                }
            } else {
                if (bs == 4 && right_available && left_available) {
                    const_above_row = above_ref;
                } else {
                    memcpy(above_row, above_ref, (size_t)(bs) * sizeof(pixel));
                    if (bs == 4 && right_available)
                        memcpy(above_row + bs, above_ref + bs, (size_t)(bs) * sizeof(pixel));
                    else
                        FN(fill_pixels)(above_row + bs, above_row[bs - 1], bs);
                }
            }
            above_row[-1] = left_available ? above_ref[-1] : BASE + 1;
        } else {
            FN(fill_pixels)(above_row, BASE - 1, bs * 2);
            above_row[-1] = BASE - 1;
        }
    }

    if (mode == DC_PRED) {
        static const FN(IntraPred) dc[2][2] = { { FN(dc_128_predictor), FN(dc_top_predictor) },
                                            { FN(dc_left_predictor), FN(dc_predictor) } };
        dc[left_available][up_available](dst, stride, bs, const_above_row, left_col);
        return;
    }
    static const FN(IntraPred) pred[10] = { NULL, FN(v_predictor), FN(h_predictor), FN(d45_predictor), FN(d135_predictor),
                                        FN(d117_predictor), FN(d153_predictor), FN(d207_predictor), FN(d63_predictor),
                                        FN(tm_predictor) };
    static const FN(IntraPred) pred4[10] = { NULL, FN(v_predictor), FN(h_predictor), FN(d45_4x4), FN(d135_4x4), FN(d117_4x4), FN(d153_4x4),
                                         FN(d207_4x4), FN(d63_4x4), FN(tm_predictor) };
    (bs == 4 ? pred4 : pred)[mode](dst, stride, bs, const_above_row, left_col);
}

// ---------------------------------------------------------------------------
// Convolution (vpx_dsp/vpx_convolve.c): eight-tap filters at 1/16 pixel
// positions, stepping x_step_q4 / y_step_q4 sixteenths per output pixel (16
// unless the reference is scaled).

#if BD == 8
typedef const int16_t Kernel[16][8];
#endif

static void FN(convolve_horiz)(const pixel *src, ptrdiff_t src_stride, pixel *dst, ptrdiff_t dst_stride, Kernel *k,
                           int x0_q4, int x_step_q4, int w, int h, bool avg)
{
    src -= 3;
    for (int y = 0; y < h; ++y, src += src_stride, dst += dst_stride) {
        int x_q4 = x0_q4;
        for (int x = 0; x < w; ++x, x_q4 += x_step_q4) {
            const pixel *s = &src[x_q4 >> 4];
            const int16_t *f = (*k)[x_q4 & 15];
            int sum = 0;
            for (int i = 0; i < 8; ++i)
                sum += s[i] * f[i];
            pixel v = FN(clip_pixel)(ROUND_POWER_OF_TWO(sum, 7));
            dst[x] = avg ? (pixel)ROUND_POWER_OF_TWO(dst[x] + v, 1) : v;
        }
    }
}

static void FN(convolve_vert)(const pixel *src, ptrdiff_t src_stride, pixel *dst, ptrdiff_t dst_stride, Kernel *k,
                          int y0_q4, int y_step_q4, int w, int h, bool avg)
{
    src -= src_stride * 3;
    for (int x = 0; x < w; ++x, ++src, ++dst) {
        int y_q4 = y0_q4;
        for (int y = 0; y < h; ++y, y_q4 += y_step_q4) {
            const pixel *s = &src[(y_q4 >> 4) * src_stride];
            const int16_t *f = (*k)[y_q4 & 15];
            int sum = 0;
            for (int i = 0; i < 8; ++i)
                sum += s[i * src_stride] * f[i];
            pixel v = FN(clip_pixel)(ROUND_POWER_OF_TWO(sum, 7));
            dst[y * dst_stride] = avg ? (pixel)ROUND_POWER_OF_TWO(dst[y * dst_stride] + v, 1) : v;
        }
    }
}

// libvpx's sf->predict[subpel_x != 0][subpel_y != 0][avg]: filter along a
// direction with a fraction or a scale, both through an intermediate.
#if BD == 8 && defined(__SSE2__)
// Unscaled 8-bit filtering, 8 samples at a time: one filter for the whole
// block, the eight taps applied in pairs (pmaddwd) with exact 32-bit sums.

static inline __m128i sse2_taps8(const __m128i *w, const __m128i *f)
{
    __m128i lo = _mm_set1_epi32(64), hi = lo;
    for (int j = 0; j < 4; j++) {
        lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(w[2 * j], w[2 * j + 1]), f[j]));
        hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(w[2 * j], w[2 * j + 1]), f[j]));
    }
    return _mm_packs_epi32(_mm_srai_epi32(lo, 7), _mm_srai_epi32(hi, 7));
}

static inline void sse2_load_filter(const int16_t *k, __m128i f[4])
{
    for (int j = 0; j < 4; j++)
        f[j] = _mm_set1_epi32((int)((uint32_t)(uint16_t)k[2 * j] | (uint32_t)(uint16_t)k[2 * j + 1] << 16));
}

// Store 8 (or 4) results, averaged with what's there for a second reference
static inline void sse2_store(uint8_t *dst, __m128i v16, int w, bool avg)
{
    __m128i v = _mm_packus_epi16(v16, v16);
    if (w >= 8) {
        if (avg)
            v = _mm_avg_epu8(v, _mm_loadl_epi64((const __m128i *)dst));
        _mm_storel_epi64((__m128i *)dst, v);
    } else {
        if (avg) {
            int32_t old;
            memcpy(&old, dst, 4);
            v = _mm_avg_epu8(v, _mm_cvtsi32_si128(old));
        }
        int32_t out = _mm_cvtsi128_si32(v);
        memcpy(dst, &out, 4);
    }
}

static void sse2_convolve_horiz(const uint8_t *src, ptrdiff_t src_stride, uint8_t *dst, ptrdiff_t dst_stride,
                                const int16_t *k, int w, int h, bool avg)
{
    __m128i f[4], zero = _mm_setzero_si128();
    sse2_load_filter(k, f);
    src -= 3;
    for (int y = 0; y < h; y++, src += src_stride, dst += dst_stride) {
        for (int x = 0; x < w; x += 8) {
            __m128i v = _mm_loadu_si128((const __m128i *)(src + x)), t[8];
            t[0] = _mm_unpacklo_epi8(v, zero);
            t[1] = _mm_unpacklo_epi8(_mm_srli_si128(v, 1), zero);
            t[2] = _mm_unpacklo_epi8(_mm_srli_si128(v, 2), zero);
            t[3] = _mm_unpacklo_epi8(_mm_srli_si128(v, 3), zero);
            t[4] = _mm_unpacklo_epi8(_mm_srli_si128(v, 4), zero);
            t[5] = _mm_unpacklo_epi8(_mm_srli_si128(v, 5), zero);
            t[6] = _mm_unpacklo_epi8(_mm_srli_si128(v, 6), zero);
            t[7] = _mm_unpacklo_epi8(_mm_srli_si128(v, 7), zero);
            sse2_store(dst + x, sse2_taps8(t, f), w - x, avg);
        }
    }
}

static void sse2_convolve_vert(const uint8_t *src, ptrdiff_t src_stride, uint8_t *dst, ptrdiff_t dst_stride,
                               const int16_t *k, int w, int h, bool avg)
{
    __m128i f[4], zero = _mm_setzero_si128();
    sse2_load_filter(k, f);
    src -= 3 * src_stride;
    for (int x = 0; x < w; x += 8) {
        __m128i r[8];
        for (int i = 0; i < 7; i++)
            r[i] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(src + i * src_stride + x)), zero);
        for (int y = 0; y < h; y++) {
            r[7] = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(src + (y + 7) * src_stride + x)), zero);
            sse2_store(dst + y * dst_stride + x, sse2_taps8(r, f), w - x, avg);
            for (int i = 0; i < 7; i++)
                r[i] = r[i + 1];
        }
    }
}
#endif

#if BD == 8 && defined(__SSE2__)
// The same with SSSE3 (libvpx's convolve8_8_ssse3): byte pairs times tap
// pairs (pmaddubsw). Taps fit in signed bytes at every fractional position,
// and summing the outer and inner pairs apart before one saturating add keeps
// every intermediate in range, so results equal the C filter's.
#define SSSE3 __attribute__((target("ssse3")))

SSSE3 static inline __m128i ssse3_taps8(const __m128i *s, const __m128i *f)
{
    __m128i sum1 = _mm_add_epi16(_mm_maddubs_epi16(s[0], f[0]), _mm_maddubs_epi16(s[2], f[2]));
    __m128i sum2 = _mm_add_epi16(_mm_maddubs_epi16(s[1], f[1]), _mm_maddubs_epi16(s[3], f[3]));
    sum1 = _mm_adds_epi16(_mm_add_epi16(sum1, _mm_set1_epi16(64)), sum2);
    return _mm_srai_epi16(sum1, 7);
}

SSSE3 static inline void ssse3_load_filter(const int16_t *k, __m128i f[4])
{
    __m128i v = _mm_loadu_si128((const __m128i *)k);
    f[0] = _mm_shuffle_epi8(v, _mm_set1_epi16(0x0200));
    f[1] = _mm_shuffle_epi8(v, _mm_set1_epi16(0x0604));
    f[2] = _mm_shuffle_epi8(v, _mm_set1_epi16(0x0a08));
    f[3] = _mm_shuffle_epi8(v, _mm_set1_epi16(0x0e0c));
}

// Eight horizontal results from src[-3..11], as 16-bit values
SSSE3 static inline __m128i ssse3_h8(const uint8_t *src, const __m128i *f)
{
    __m128i v = _mm_loadu_si128((const __m128i *)src), s[4];
    s[0] = _mm_shuffle_epi8(v, _mm_setr_epi8(0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8));
    s[1] = _mm_shuffle_epi8(v, _mm_setr_epi8(2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10));
    s[2] = _mm_shuffle_epi8(v, _mm_setr_epi8(4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12));
    s[3] = _mm_shuffle_epi8(v, _mm_setr_epi8(6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14));
    return ssse3_taps8(s, f);
}

// A vertical result from the window of interleaved row pairs: rows (y, y+1)
// in p0, (y+2, y+3) in p2 and so on
SSSE3 static inline __m128i ssse3_v8(__m128i p0, __m128i p2, __m128i p4, __m128i p6, const __m128i *f)
{
    __m128i s[4] = { p0, p2, p4, p6 };
    return ssse3_taps8(s, f);
}

SSSE3 static void ssse3_convolve_horiz(const uint8_t *src, ptrdiff_t src_stride, uint8_t *dst, ptrdiff_t dst_stride,
                                      const int16_t *k, int w, int h, bool avg)
{
    __m128i f[4];
    ssse3_load_filter(k, f);
    src -= 3;
    for (int y = 0; y < h; y++, src += src_stride, dst += dst_stride)
        for (int x = 0; x < w; x += 8)
            sse2_store(dst + x, ssse3_h8(src + x, f), w - x, avg);
}

// Eight columns at a time; the window holds the six interleaved row pairs
// still needed, so each output row loads and pairs one new row.
SSSE3 static void ssse3_convolve_vert(const uint8_t *src, ptrdiff_t src_stride, uint8_t *dst, ptrdiff_t dst_stride,
                                     const int16_t *k, int w, int h, bool avg)
{
    __m128i f[4];
    ssse3_load_filter(k, f);
    src -= 3 * src_stride;
    for (int x = 0; x < w; x += 8) {
        const uint8_t *s = src + x;
        __m128i r0 = _mm_loadl_epi64((const __m128i *)s), r1 = _mm_loadl_epi64((const __m128i *)(s + src_stride));
        __m128i r2 = _mm_loadl_epi64((const __m128i *)(s + 2 * src_stride));
        __m128i r3 = _mm_loadl_epi64((const __m128i *)(s + 3 * src_stride));
        __m128i r4 = _mm_loadl_epi64((const __m128i *)(s + 4 * src_stride));
        __m128i r5 = _mm_loadl_epi64((const __m128i *)(s + 5 * src_stride));
        __m128i last = _mm_loadl_epi64((const __m128i *)(s + 6 * src_stride));
        __m128i p0 = _mm_unpacklo_epi8(r0, r1), p1 = _mm_unpacklo_epi8(r1, r2), p2 = _mm_unpacklo_epi8(r2, r3);
        __m128i p3 = _mm_unpacklo_epi8(r3, r4), p4 = _mm_unpacklo_epi8(r4, r5), p5 = _mm_unpacklo_epi8(r5, last);
        s += 7 * src_stride;
        uint8_t *d = dst + x;
        for (int y = 0; y < h; y++, s += src_stride, d += dst_stride) {
            __m128i next = _mm_loadl_epi64((const __m128i *)s), p6 = _mm_unpacklo_epi8(last, next);
            sse2_store(d, ssse3_v8(p0, p2, p4, p6, f), w - x, avg);
            p0 = p1, p1 = p2, p2 = p3, p3 = p4, p4 = p5, p5 = p6, last = next;
        }
    }
}

// Both directions in one pass, eight columns at a time: each output row
// filters one new source row horizontally (rounded to 8 bits, as in the
// two-pass filter) and pairs it into the vertical window.
SSSE3 static void ssse3_convolve_2d(const uint8_t *src, ptrdiff_t src_stride, uint8_t *dst, ptrdiff_t dst_stride,
                                   const int16_t *kx, const int16_t *ky, int w, int h, bool avg)
{
    __m128i fx[4], fy[4];
    ssse3_load_filter(kx, fx);
    ssse3_load_filter(ky, fy);
    src -= 3 * src_stride + 3;
    for (int x = 0; x < w; x += 8) {
        const uint8_t *s = src + x;
#define H8(i) _mm_packus_epi16(ssse3_h8(s + (i) * src_stride, fx), _mm_setzero_si128())
        __m128i r0 = H8(0), r1 = H8(1), r2 = H8(2), r3 = H8(3), r4 = H8(4), r5 = H8(5), last = H8(6);
#undef H8
        __m128i p0 = _mm_unpacklo_epi8(r0, r1), p1 = _mm_unpacklo_epi8(r1, r2), p2 = _mm_unpacklo_epi8(r2, r3);
        __m128i p3 = _mm_unpacklo_epi8(r3, r4), p4 = _mm_unpacklo_epi8(r4, r5), p5 = _mm_unpacklo_epi8(r5, last);
        s += 7 * src_stride;
        uint8_t *d = dst + x;
        for (int y = 0; y < h; y++, s += src_stride, d += dst_stride) {
            __m128i next = _mm_packus_epi16(ssse3_h8(s, fx), _mm_setzero_si128());
            __m128i p6 = _mm_unpacklo_epi8(last, next);
            sse2_store(d, ssse3_v8(p0, p2, p4, p6, fy), w - x, avg);
            p0 = p1, p1 = p2, p2 = p3, p3 = p4, p4 = p5, p5 = p6, last = next;
        }
    }
}
#endif

static void FN(predict)(const pixel *src, ptrdiff_t src_stride, pixel *dst, ptrdiff_t dst_stride, int subpel_x,
                    int subpel_y, const Vp9ScaleFactors *sf, int w, int h, bool avg, Kernel *k, int xs, int ys)
{
    bool horiz = subpel_x || sf->x_step_q4 != 16, vert = subpel_y || sf->y_step_q4 != 16;
#if BD == 8 && defined(__SSE2__)
    if (xs == 16 && ys == 16 && (horiz || vert) && vp9_ssse3) {
        if (horiz && vert) {
            ssse3_convolve_2d(src, src_stride, dst, dst_stride, (*k)[subpel_x], (*k)[subpel_y], w, h, avg);
        } else if (horiz) {
            ssse3_convolve_horiz(src, src_stride, dst, dst_stride, (*k)[subpel_x], w, h, avg);
        } else {
            ssse3_convolve_vert(src, src_stride, dst, dst_stride, (*k)[subpel_y], w, h, avg);
        }
        return;
    }
    if (xs == 16 && ys == 16 && (horiz || vert)) {
        if (horiz && vert) {
            uint8_t temp[64 * 71];
            sse2_convolve_horiz(src - src_stride * 3, src_stride, temp, 64, (*k)[subpel_x], w, h + 7, false);
            sse2_convolve_vert(temp + 64 * 3, 64, dst, dst_stride, (*k)[subpel_y], w, h, avg);
        } else if (horiz) {
            sse2_convolve_horiz(src, src_stride, dst, dst_stride, (*k)[subpel_x], w, h, avg);
        } else {
            sse2_convolve_vert(src, src_stride, dst, dst_stride, (*k)[subpel_y], w, h, avg);
        }
        return;
    }
#endif
    if (horiz && vert) {
        pixel temp[64 * 135];
        int intermediate_height = (((h - 1) * ys + subpel_y) >> 4) + 8;
        FN(convolve_horiz)(src - src_stride * 3, src_stride, temp, 64, k, subpel_x, xs, w, intermediate_height, false);
        FN(convolve_vert)(temp + 64 * 3, 64, dst, dst_stride, k, subpel_y, ys, w, h, avg);
    } else if (horiz) {
        FN(convolve_horiz)(src, src_stride, dst, dst_stride, k, subpel_x, xs, w, h, avg);
    } else if (vert) {
        FN(convolve_vert)(src, src_stride, dst, dst_stride, k, subpel_y, ys, w, h, avg);
    } else if (avg) {
        for (int y = 0; y < h; ++y, src += src_stride, dst += dst_stride)
            for (int x = 0; x < w; ++x)
                dst[x] = (pixel)ROUND_POWER_OF_TWO(dst[x] + src[x], 1);
    } else {
        for (int y = 0; y < h; ++y, src += src_stride, dst += dst_stride)
            memcpy(dst, src, (size_t)w * sizeof(pixel));
    }
}

// ---------------------------------------------------------------------------
// Inter prediction (vp9_decodeframe.c, vp9_reconinter.c, vp9_scale.c)

#if BD == 8
static inline int scaled_x(int val, const Vp9ScaleFactors *sf)
{
    return (int)((int64_t)val * sf->x_scale_fp >> 14);
}

static inline int scaled_y(int val, const Vp9ScaleFactors *sf)
{
    return (int)((int64_t)val * sf->y_scale_fp >> 14);
}

static inline int round_mv_comp_q4(int value)
{
    return (value < 0 ? value - 2 : value + 2) / 4;
}

static inline int round_mv_comp_q2(int value)
{
    return (value < 0 ? value - 1 : value + 1) / 2;
}

// A 4x4 block's vector in a subsampled plane: the average of the luma blocks it covers.
static Vp9Mv average_split_mvs(int ss_x, int ss_y, const Vp9ModeInfo *mi, int ref, int block)
{
    Vp9Mv res = { .raw = 0 };
    switch ((ss_x > 0) << 1 | (ss_y > 0)) {
    case 0:
        res = mi->bmi[block].mv[ref];
        break;
    case 1:
        res.row = (int16_t)round_mv_comp_q2(mi->bmi[block].mv[ref].row + mi->bmi[block + 2].mv[ref].row);
        res.col = (int16_t)round_mv_comp_q2(mi->bmi[block].mv[ref].col + mi->bmi[block + 2].mv[ref].col);
        break;
    case 2:
        res.row = (int16_t)round_mv_comp_q2(mi->bmi[block].mv[ref].row + mi->bmi[block + 1].mv[ref].row);
        res.col = (int16_t)round_mv_comp_q2(mi->bmi[block].mv[ref].col + mi->bmi[block + 1].mv[ref].col);
        break;
    default:
        res.row = (int16_t)round_mv_comp_q4(mi->bmi[0].mv[ref].row + mi->bmi[1].mv[ref].row +
                                            mi->bmi[2].mv[ref].row + mi->bmi[3].mv[ref].row);
        res.col = (int16_t)round_mv_comp_q4(mi->bmi[0].mv[ref].col + mi->bmi[1].mv[ref].col +
                                            mi->bmi[2].mv[ref].col + mi->bmi[3].mv[ref].col);
    }
    return res;
}

#endif

// Copy a reference block, replicating the picture's edge pixels where the
// block lies outside it.
static void FN(build_mc_border)(const pixel *frame, ptrdiff_t stride, pixel *dst, int dst_stride, int x, int y, int b_w,
                            int b_h, int w, int h)
{
    for (int r = 0; r < b_h; r++, dst += dst_stride) {
        const pixel *row = frame + (ptrdiff_t)RT_CLAMP(y + r, 0, h - 1) * stride;
        int left = x < 0 ? -x : 0, right = x + b_w > w ? x + b_w - w : 0;
        if (left > b_w)
            left = b_w;
        if (right > b_w)
            right = b_w;
        int copy = b_w - left - right;
        for (int i = 0; i < left; i++)
            dst[i] = row[0];
        if (copy > 0)
            memcpy(dst + left, row + x + left, (size_t)copy * sizeof(pixel));
        for (int i = 0; i < right; i++)
            dst[left + copy + i] = row[w - 1];
    }
}

static void FN(build_inter_predictor)(Vp9Tile *t, int plane, int bw, int bh, int x, int y, int w, int h, int mi_x,
                                  int mi_y, Kernel *kernel, const Vp9ScaleFactors *sf, const Vp9Frame *ref_buf,
                                  const Vp9Mv *mv, bool is_scaled, int ref)
{
    int ss_x = t->plane[plane].ss_x, ss_y = t->plane[plane].ss_y;
    ptrdiff_t dst_stride = t->plane[plane].stride / (ptrdiff_t)sizeof(pixel);
    pixel *dst = (pixel *)t->plane[plane].dst + (ptrdiff_t)y * dst_stride + x;
    int frame_width = plane ? ref_buf->uv_width : ref_buf->width;
    int frame_height = plane ? ref_buf->uv_height : ref_buf->height;
    const pixel *ref_frame = (const pixel *)ref_buf->plane[plane];
    ptrdiff_t buf_stride = ref_buf->stride[plane] / (ptrdiff_t)sizeof(pixel);
    int x0, y0, x0_16, y0_16, xs, ys, mv_row, mv_col;

    if (is_scaled) {
        // clamp_mv_to_umv_border_sb: vectors far outside only need to reach 16 pixels out
        int spel_left = (4 + bw) << 4, spel_right = spel_left - 16;
        int spel_top = (4 + bh) << 4, spel_bottom = spel_top - 16;
        int row = mv->row * (1 << (1 - ss_y)), col = mv->col * (1 << (1 - ss_x));
        col = RT_CLAMP(col, t->mb_to_left_edge * (1 << (1 - ss_x)) - spel_left,
                       t->mb_to_right_edge * (1 << (1 - ss_x)) + spel_right);
        row = RT_CLAMP(row, t->mb_to_top_edge * (1 << (1 - ss_y)) - spel_top,
                       t->mb_to_bottom_edge * (1 << (1 - ss_y)) + spel_bottom);
        int x_start = -t->mb_to_left_edge >> (3 + ss_x), y_start = -t->mb_to_top_edge >> (3 + ss_y);
        x0_16 = scaled_x((x_start + x) << 4, sf);
        y0_16 = scaled_y((y_start + y) << 4, sf);
        x0 = scaled_x(x_start + x, sf);
        y0 = scaled_y(y_start + y, sf);
        // vp9_scale_mv, with libvpx's luma position for the sub-pixel offset of every plane
        int x_off_q4 = scaled_x((mi_x + x) << 4, sf) & 15, y_off_q4 = scaled_y((mi_y + y) << 4, sf) & 15;
        mv_row = scaled_y((int16_t)row, sf) + y_off_q4;
        mv_col = scaled_x((int16_t)col, sf) + x_off_q4;
        xs = sf->x_step_q4;
        ys = sf->y_step_q4;
    } else {
        x0 = (-t->mb_to_left_edge >> (3 + ss_x)) + x;
        y0 = (-t->mb_to_top_edge >> (3 + ss_y)) + y;
        x0_16 = x0 << 4;
        y0_16 = y0 << 4;
        mv_row = mv->row * (1 << (1 - ss_y));
        mv_col = mv->col * (1 << (1 - ss_x));
        xs = ys = 16;
    }
    int subpel_x = mv_col & 15, subpel_y = mv_row & 15;
    x0 += mv_col >> 4;
    y0 += mv_row >> 4;
    x0_16 += mv_col;
    y0_16 += mv_row;
    const pixel *buf_ptr = ref_frame + (ptrdiff_t)y0 * buf_stride + x0;

    if (is_scaled || mv_col || mv_row || (frame_width & 7) || (frame_height & 7)) {
        int y1 = ((y0_16 + (h - 1) * ys) >> 4) + 1, x1 = ((x0_16 + (w - 1) * xs) >> 4) + 1;
        int x_pad = 0, y_pad = 0;
        if (subpel_x || sf->x_step_q4 != 16) {
            x0 -= 3;
            x1 += 4;
            x_pad = 1;
        }
        if (subpel_y || sf->y_step_q4 != 16) {
            y0 -= 3;
            y1 += 4;
            y_pad = 1;
        }
        if (x0 < 0 || x0 > frame_width - 1 || x1 < 0 || x1 > frame_width - 1 || y0 < 0 || y0 > frame_height - 1 ||
            y1 < 0 || y1 > frame_height - 1) {
            int b_w = x1 - x0 + 1, b_h = y1 - y0 + 1;
            pixel *mc_buf = (pixel *)t->mc_buf;
            {
                PROF_BEGIN();
                FN(build_mc_border)(ref_frame, buf_stride, mc_buf, b_w, x0, y0, b_w, b_h, frame_width, frame_height);
                PROF_END(PROF_BORDER);
            }
            PROF_BEGIN();
            FN(predict)(mc_buf + y_pad * 3 * b_w + x_pad * 3, b_w, dst, dst_stride, subpel_x, subpel_y, sf, w, h, ref,
                    kernel, xs, ys);
            PROF_END(PROF_MC);
            return;
        }
    }
    PROF_BEGIN();
    FN(predict)(buf_ptr, buf_stride, dst, dst_stride, subpel_x, subpel_y, sf, w, h, ref, kernel, xs, ys);
    PROF_END(PROF_MC);
}

// dec_build_inter_predictors_sb: the block's prediction from one or two
// references, in every plane.
static void FN(predict_inter)(Vp9Tile *t, int mi_row, int mi_col)
{
    Vp9Decoder *d = t->d;
    const Vp9ModeInfo *mi = t->mi[0];
    int mi_x = mi_col * 8, mi_y = mi_row * 8;
    Kernel *kernel = &vp9_filters[mi->interp_filter];
    bool is_compound = mi->ref_frame[1] > INTRA_FRAME;
    for (int ref = 0; ref < 1 + is_compound; ref++) {
        int frame = mi->ref_frame[ref];
        const Vp9ScaleFactors *sf = &d->refs[frame - LAST_FRAME].sf;
        const Vp9Frame *ref_buf = d->refs[frame - LAST_FRAME].buf;
        if (sf->x_scale_fp < 0 || !ref_buf) {
            t->corrupted = true;
            return;
        }
        bool is_scaled = sf->scaled;
        for (int plane = 0; plane < 3; plane++) {
            int n4w_x4 = 4 * t->plane[plane].n4_w, n4h_x4 = 4 * t->plane[plane].n4_h;
            if (mi->sb_type < BLOCK_8X8) {
                int i = 0;
                for (int y = 0; y < t->plane[plane].n4_h; ++y) {
                    for (int x = 0; x < t->plane[plane].n4_w; ++x) {
                        Vp9Mv mv = average_split_mvs(t->plane[plane].ss_x, t->plane[plane].ss_y, mi, ref, i++);
                        FN(build_inter_predictor)(t, plane, n4w_x4, n4h_x4, 4 * x, 4 * y, 4, 4, mi_x, mi_y, kernel, sf,
                                              ref_buf, &mv, is_scaled, ref);
                    }
                }
            } else {
                FN(build_inter_predictor)(t, plane, n4w_x4, n4h_x4, 0, 0, n4w_x4, n4h_x4, mi_x, mi_y, kernel, sf, ref_buf,
                                      &mi->mv[ref], is_scaled, ref);
            }
        }
    }
}

#undef pixel
#undef STEP
#undef SUM_T
#undef PIXEL_MAX
#undef BASE
#undef FN
#undef INVALID_INPUT
#undef C_TX
