// SPDX-License-Identifier: BSD-2-Clause
// x86_itx_1d.h - GVG Player: the AV1 decoder's 1-D inverse transforms (from
// dav1d 1.5.4 src/itx_1d.c, BSD 2-Clause, notice below) on eight rows or
// columns at once, for x86_itx.c. Made from itx_1d.c with each int sample and
// temporary an 8-lane vector of int32 and its arithmetic written with
// x86_itx.c's helpers on intrinsics (vadd, vsub, vneg, vmul, vsra; the C of
// each statement above it); every expression, rounding and clip is the C's, so
// each lane gets exactly what itx_1d.c computes. CLIP_SETUP (x86_itx.c) makes
// the clip bounds into vectors. Written by tools/av1simd/gen_itx_1d.py: edit
// that, not this.
/*
 * Copyright © 2018-2019, VideoLAN and dav1d authors
 * Copyright © 2018-2019, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#define CLIP(a) vclip(a, vmn, vmx)

static void
vinv_dct4_1d_internal(v8 *const c, const ptrdiff_t stride,
                       const int min, const int max, const int tx64)
{
    CLIP_SETUP;
    assert(stride > 0);
    const v8 in0 = c[0 * stride], in1 = c[1 * stride];

    v8 t0, t1, t2, t3;
    if (tx64) {
        // t0 = t1 = (in0 * 181 + 128) >> 8;
        t0 = t1 = vsra(vadd(vmul(in0, 181), vdup(128)), 8);
        // t2 = (in1 * 1567 + 2048) >> 12;
        t2 = vsra(vadd(vmul(in1, 1567), vdup(2048)), 12);
        // t3 = (in1 * 3784 + 2048) >> 12;
        t3 = vsra(vadd(vmul(in1, 3784), vdup(2048)), 12);
    } else {
        const v8 in2 = c[2 * stride], in3 = c[3 * stride];

        // t0 = ((in0 + in2) * 181 + 128) >> 8;
        t0 = vsra(vadd(vmul(vadd(in0, in2), 181), vdup(128)), 8);
        // t1 = ((in0 - in2) * 181 + 128) >> 8;
        t1 = vsra(vadd(vmul(vsub(in0, in2), 181), vdup(128)), 8);
        // t2 = ((in1 * 1567 - in3 * (3784 - 4096) + 2048) >> 12) - in3;
        t2 = vsub(vsra(vadd(vsub(vmul(in1, 1567), vmul(in3, (3784 - 4096))), vdup(2048)), 12), in3);
        // t3 = ((in1 * (3784 - 4096) + in3 * 1567 + 2048) >> 12) + in1;
        t3 = vadd(vsra(vadd(vadd(vmul(in1, (3784 - 4096)), vmul(in3, 1567)), vdup(2048)), 12), in1);
    }

    // c[0 * stride] = CLIP(t0 + t3);
    c[0 * stride] = CLIP(vadd(t0, t3));
    // c[1 * stride] = CLIP(t1 + t2);
    c[1 * stride] = CLIP(vadd(t1, t2));
    // c[2 * stride] = CLIP(t1 - t2);
    c[2 * stride] = CLIP(vsub(t1, t2));
    // c[3 * stride] = CLIP(t0 - t3);
    c[3 * stride] = CLIP(vsub(t0, t3));
}

static void vinv_dct4_1d(v8 *const c, const ptrdiff_t stride,
                          const int min, const int max)
{
    vinv_dct4_1d_internal(c, stride, min, max, 0);
}

static void
vinv_dct8_1d_internal(v8 *const c, const ptrdiff_t stride,
                       const int min, const int max, const int tx64)
{
    CLIP_SETUP;
    assert(stride > 0);
    vinv_dct4_1d_internal(c, stride << 1, min, max, tx64);

    const v8 in1 = c[1 * stride], in3 = c[3 * stride];

    v8 t4a, t5a, t6a, t7a;
    if (tx64) {
        // t4a = (in1 * 799 + 2048) >> 12;
        t4a = vsra(vadd(vmul(in1, 799), vdup(2048)), 12);
        // t5a = (in3 * -2276 + 2048) >> 12;
        t5a = vsra(vadd(vmul(in3, -2276), vdup(2048)), 12);
        // t6a = (in3 * 3406 + 2048) >> 12;
        t6a = vsra(vadd(vmul(in3, 3406), vdup(2048)), 12);
        // t7a = (in1 * 4017 + 2048) >> 12;
        t7a = vsra(vadd(vmul(in1, 4017), vdup(2048)), 12);
    } else {
        const v8 in5 = c[5 * stride], in7 = c[7 * stride];

        // t4a = ((in1 * 799 - in7 * (4017 - 4096) + 2048) >> 12) - in7;
        t4a = vsub(vsra(vadd(vsub(vmul(in1, 799), vmul(in7, (4017 - 4096))), vdup(2048)), 12), in7);
        // t5a = (in5 * 1703 - in3 * 1138 + 1024) >> 11;
        t5a = vsra(vadd(vsub(vmul(in5, 1703), vmul(in3, 1138)), vdup(1024)), 11);
        // t6a = (in5 * 1138 + in3 * 1703 + 1024) >> 11;
        t6a = vsra(vadd(vadd(vmul(in5, 1138), vmul(in3, 1703)), vdup(1024)), 11);
        // t7a = ((in1 * (4017 - 4096) + in7 * 799 + 2048) >> 12) + in1;
        t7a = vadd(vsra(vadd(vadd(vmul(in1, (4017 - 4096)), vmul(in7, 799)), vdup(2048)), 12), in1);
    }

    // const v8 t4 = CLIP(t4a + t5a);
    const v8 t4 = CLIP(vadd(t4a, t5a));
              // t5a = CLIP(t4a - t5a);
              t5a = CLIP(vsub(t4a, t5a));
    // const v8 t7 = CLIP(t7a + t6a);
    const v8 t7 = CLIP(vadd(t7a, t6a));
              // t6a = CLIP(t7a - t6a);
              t6a = CLIP(vsub(t7a, t6a));

    // const v8 t5 = ((t6a - t5a) * 181 + 128) >> 8;
    const v8 t5 = vsra(vadd(vmul(vsub(t6a, t5a), 181), vdup(128)), 8);
    // const v8 t6 = ((t6a + t5a) * 181 + 128) >> 8;
    const v8 t6 = vsra(vadd(vmul(vadd(t6a, t5a), 181), vdup(128)), 8);

    const v8 t0 = c[0 * stride];
    const v8 t1 = c[2 * stride];
    const v8 t2 = c[4 * stride];
    const v8 t3 = c[6 * stride];

    // c[0 * stride] = CLIP(t0 + t7);
    c[0 * stride] = CLIP(vadd(t0, t7));
    // c[1 * stride] = CLIP(t1 + t6);
    c[1 * stride] = CLIP(vadd(t1, t6));
    // c[2 * stride] = CLIP(t2 + t5);
    c[2 * stride] = CLIP(vadd(t2, t5));
    // c[3 * stride] = CLIP(t3 + t4);
    c[3 * stride] = CLIP(vadd(t3, t4));
    // c[4 * stride] = CLIP(t3 - t4);
    c[4 * stride] = CLIP(vsub(t3, t4));
    // c[5 * stride] = CLIP(t2 - t5);
    c[5 * stride] = CLIP(vsub(t2, t5));
    // c[6 * stride] = CLIP(t1 - t6);
    c[6 * stride] = CLIP(vsub(t1, t6));
    // c[7 * stride] = CLIP(t0 - t7);
    c[7 * stride] = CLIP(vsub(t0, t7));
}

static void vinv_dct8_1d(v8 *const c, const ptrdiff_t stride,
                          const int min, const int max)
{
    vinv_dct8_1d_internal(c, stride, min, max, 0);
}

static void
vinv_dct16_1d_internal(v8 *const c, const ptrdiff_t stride,
                        const int min, const int max, int tx64)
{
    CLIP_SETUP;
    assert(stride > 0);
    vinv_dct8_1d_internal(c, stride << 1, min, max, tx64);

    const v8 in1 = c[1 * stride], in3 = c[3 * stride];
    const v8 in5 = c[5 * stride], in7 = c[7 * stride];

    v8 t8a, t9a, t10a, t11a, t12a, t13a, t14a, t15a;
    if (tx64) {
        // t8a = (in1 * 401 + 2048) >> 12;
        t8a = vsra(vadd(vmul(in1, 401), vdup(2048)), 12);
        // t9a = (in7 * -2598 + 2048) >> 12;
        t9a = vsra(vadd(vmul(in7, -2598), vdup(2048)), 12);
        // t10a = (in5 * 1931 + 2048) >> 12;
        t10a = vsra(vadd(vmul(in5, 1931), vdup(2048)), 12);
        // t11a = (in3 * -1189 + 2048) >> 12;
        t11a = vsra(vadd(vmul(in3, -1189), vdup(2048)), 12);
        // t12a = (in3 * 3920 + 2048) >> 12;
        t12a = vsra(vadd(vmul(in3, 3920), vdup(2048)), 12);
        // t13a = (in5 * 3612 + 2048) >> 12;
        t13a = vsra(vadd(vmul(in5, 3612), vdup(2048)), 12);
        // t14a = (in7 * 3166 + 2048) >> 12;
        t14a = vsra(vadd(vmul(in7, 3166), vdup(2048)), 12);
        // t15a = (in1 * 4076 + 2048) >> 12;
        t15a = vsra(vadd(vmul(in1, 4076), vdup(2048)), 12);
    } else {
        // const v8 in9 = c[ 9 * stride], in11 = c[11 * stride];
        const v8 in9 = c[9 * stride], in11 = c[11 * stride];
        const v8 in13 = c[13 * stride], in15 = c[15 * stride];

        // t8a = ((in1 * 401 - in15 * (4076 - 4096) + 2048) >> 12) - in15;
        t8a = vsub(vsra(vadd(vsub(vmul(in1, 401), vmul(in15, (4076 - 4096))), vdup(2048)), 12), in15);
        // t9a = (in9 * 1583 - in7 * 1299 + 1024) >> 11;
        t9a = vsra(vadd(vsub(vmul(in9, 1583), vmul(in7, 1299)), vdup(1024)), 11);
        // t10a = ((in5 * 1931 - in11 * (3612 - 4096) + 2048) >> 12) - in11;
        t10a = vsub(vsra(vadd(vsub(vmul(in5, 1931), vmul(in11, (3612 - 4096))), vdup(2048)), 12), in11);
        // t11a = ((in13 * (3920 - 4096) - in3 * 1189 + 2048) >> 12) + in13;
        t11a = vadd(vsra(vadd(vsub(vmul(in13, (3920 - 4096)), vmul(in3, 1189)), vdup(2048)), 12), in13);
        // t12a = ((in13 * 1189 + in3 * (3920 - 4096) + 2048) >> 12) + in3;
        t12a = vadd(vsra(vadd(vadd(vmul(in13, 1189), vmul(in3, (3920 - 4096))), vdup(2048)), 12), in3);
        // t13a = ((in5 * (3612 - 4096) + in11 * 1931 + 2048) >> 12) + in5;
        t13a = vadd(vsra(vadd(vadd(vmul(in5, (3612 - 4096)), vmul(in11, 1931)), vdup(2048)), 12), in5);
        // t14a = (in9 * 1299 + in7 * 1583 + 1024) >> 11;
        t14a = vsra(vadd(vadd(vmul(in9, 1299), vmul(in7, 1583)), vdup(1024)), 11);
        // t15a = ((in1 * (4076 - 4096) + in15 * 401 + 2048) >> 12) + in1;
        t15a = vadd(vsra(vadd(vadd(vmul(in1, (4076 - 4096)), vmul(in15, 401)), vdup(2048)), 12), in1);
    }

    // v8 t8 = CLIP(t8a + t9a);
    v8 t8 = CLIP(vadd(t8a, t9a));
    // v8 t9 = CLIP(t8a - t9a);
    v8 t9 = CLIP(vsub(t8a, t9a));
    // v8 t10 = CLIP(t11a - t10a);
    v8 t10 = CLIP(vsub(t11a, t10a));
    // v8 t11 = CLIP(t11a + t10a);
    v8 t11 = CLIP(vadd(t11a, t10a));
    // v8 t12 = CLIP(t12a + t13a);
    v8 t12 = CLIP(vadd(t12a, t13a));
    // v8 t13 = CLIP(t12a - t13a);
    v8 t13 = CLIP(vsub(t12a, t13a));
    // v8 t14 = CLIP(t15a - t14a);
    v8 t14 = CLIP(vsub(t15a, t14a));
    // v8 t15 = CLIP(t15a + t14a);
    v8 t15 = CLIP(vadd(t15a, t14a));

    // t9a = (( t14 * 1567 - t9 * (3784 - 4096) + 2048) >> 12) - t9;
    t9a = vsub(vsra(vadd(vsub(vmul(t14, 1567), vmul(t9, (3784 - 4096))), vdup(2048)), 12), t9);
    // t14a = (( t14 * (3784 - 4096) + t9 * 1567 + 2048) >> 12) + t14;
    t14a = vadd(vsra(vadd(vadd(vmul(t14, (3784 - 4096)), vmul(t9, 1567)), vdup(2048)), 12), t14);
    // t10a = ((-(t13 * (3784 - 4096) + t10 * 1567) + 2048) >> 12) - t13;
    t10a = vsub(vsra(vadd(vneg(vadd(vmul(t13, (3784 - 4096)), vmul(t10, 1567))), vdup(2048)), 12), t13);
    // t13a = (( t13 * 1567 - t10 * (3784 - 4096) + 2048) >> 12) - t10;
    t13a = vsub(vsra(vadd(vsub(vmul(t13, 1567), vmul(t10, (3784 - 4096))), vdup(2048)), 12), t10);

    // t8a = CLIP(t8 + t11);
    t8a = CLIP(vadd(t8, t11));
    // t9 = CLIP(t9a + t10a);
    t9 = CLIP(vadd(t9a, t10a));
    // t10 = CLIP(t9a - t10a);
    t10 = CLIP(vsub(t9a, t10a));
    // t11a = CLIP(t8 - t11);
    t11a = CLIP(vsub(t8, t11));
    // t12a = CLIP(t15 - t12);
    t12a = CLIP(vsub(t15, t12));
    // t13 = CLIP(t14a - t13a);
    t13 = CLIP(vsub(t14a, t13a));
    // t14 = CLIP(t14a + t13a);
    t14 = CLIP(vadd(t14a, t13a));
    // t15a = CLIP(t15 + t12);
    t15a = CLIP(vadd(t15, t12));

    // t10a = ((t13 - t10) * 181 + 128) >> 8;
    t10a = vsra(vadd(vmul(vsub(t13, t10), 181), vdup(128)), 8);
    // t13a = ((t13 + t10) * 181 + 128) >> 8;
    t13a = vsra(vadd(vmul(vadd(t13, t10), 181), vdup(128)), 8);
    // t11 = ((t12a - t11a) * 181 + 128) >> 8;
    t11 = vsra(vadd(vmul(vsub(t12a, t11a), 181), vdup(128)), 8);
    // t12 = ((t12a + t11a) * 181 + 128) >> 8;
    t12 = vsra(vadd(vmul(vadd(t12a, t11a), 181), vdup(128)), 8);

    // const v8 t0 = c[ 0 * stride];
    const v8 t0 = c[0 * stride];
    // const v8 t1 = c[ 2 * stride];
    const v8 t1 = c[2 * stride];
    // const v8 t2 = c[ 4 * stride];
    const v8 t2 = c[4 * stride];
    // const v8 t3 = c[ 6 * stride];
    const v8 t3 = c[6 * stride];
    // const v8 t4 = c[ 8 * stride];
    const v8 t4 = c[8 * stride];
    const v8 t5 = c[10 * stride];
    const v8 t6 = c[12 * stride];
    const v8 t7 = c[14 * stride];

    // c[ 0 * stride] = CLIP(t0 + t15a);
    c[0 * stride] = CLIP(vadd(t0, t15a));
    // c[ 1 * stride] = CLIP(t1 + t14);
    c[1 * stride] = CLIP(vadd(t1, t14));
    // c[ 2 * stride] = CLIP(t2 + t13a);
    c[2 * stride] = CLIP(vadd(t2, t13a));
    // c[ 3 * stride] = CLIP(t3 + t12);
    c[3 * stride] = CLIP(vadd(t3, t12));
    // c[ 4 * stride] = CLIP(t4 + t11);
    c[4 * stride] = CLIP(vadd(t4, t11));
    // c[ 5 * stride] = CLIP(t5 + t10a);
    c[5 * stride] = CLIP(vadd(t5, t10a));
    // c[ 6 * stride] = CLIP(t6 + t9);
    c[6 * stride] = CLIP(vadd(t6, t9));
    // c[ 7 * stride] = CLIP(t7 + t8a);
    c[7 * stride] = CLIP(vadd(t7, t8a));
    // c[ 8 * stride] = CLIP(t7 - t8a);
    c[8 * stride] = CLIP(vsub(t7, t8a));
    // c[ 9 * stride] = CLIP(t6 - t9);
    c[9 * stride] = CLIP(vsub(t6, t9));
    // c[10 * stride] = CLIP(t5 - t10a);
    c[10 * stride] = CLIP(vsub(t5, t10a));
    // c[11 * stride] = CLIP(t4 - t11);
    c[11 * stride] = CLIP(vsub(t4, t11));
    // c[12 * stride] = CLIP(t3 - t12);
    c[12 * stride] = CLIP(vsub(t3, t12));
    // c[13 * stride] = CLIP(t2 - t13a);
    c[13 * stride] = CLIP(vsub(t2, t13a));
    // c[14 * stride] = CLIP(t1 - t14);
    c[14 * stride] = CLIP(vsub(t1, t14));
    // c[15 * stride] = CLIP(t0 - t15a);
    c[15 * stride] = CLIP(vsub(t0, t15a));
}

static void vinv_dct16_1d(v8 *const c, const ptrdiff_t stride,
                           const int min, const int max)
{
    vinv_dct16_1d_internal(c, stride, min, max, 0);
}

static void
vinv_dct32_1d_internal(v8 *const c, const ptrdiff_t stride,
                        const int min, const int max, const int tx64)
{
    CLIP_SETUP;
    assert(stride > 0);
    vinv_dct16_1d_internal(c, stride << 1, min, max, tx64);

    // const v8 in1 = c[ 1 * stride], in3 = c[ 3 * stride];
    const v8 in1 = c[1 * stride], in3 = c[3 * stride];
    // const v8 in5 = c[ 5 * stride], in7 = c[ 7 * stride];
    const v8 in5 = c[5 * stride], in7 = c[7 * stride];
    // const v8 in9 = c[ 9 * stride], in11 = c[11 * stride];
    const v8 in9 = c[9 * stride], in11 = c[11 * stride];
    const v8 in13 = c[13 * stride], in15 = c[15 * stride];

    v8 t16a, t17a, t18a, t19a, t20a, t21a, t22a, t23a;
    v8 t24a, t25a, t26a, t27a, t28a, t29a, t30a, t31a;
    if (tx64) {
        // t16a = (in1 * 201 + 2048) >> 12;
        t16a = vsra(vadd(vmul(in1, 201), vdup(2048)), 12);
        // t17a = (in15 * -2751 + 2048) >> 12;
        t17a = vsra(vadd(vmul(in15, -2751), vdup(2048)), 12);
        // t18a = (in9 * 1751 + 2048) >> 12;
        t18a = vsra(vadd(vmul(in9, 1751), vdup(2048)), 12);
        // t19a = (in7 * -1380 + 2048) >> 12;
        t19a = vsra(vadd(vmul(in7, -1380), vdup(2048)), 12);
        // t20a = (in5 * 995 + 2048) >> 12;
        t20a = vsra(vadd(vmul(in5, 995), vdup(2048)), 12);
        // t21a = (in11 * -2106 + 2048) >> 12;
        t21a = vsra(vadd(vmul(in11, -2106), vdup(2048)), 12);
        // t22a = (in13 * 2440 + 2048) >> 12;
        t22a = vsra(vadd(vmul(in13, 2440), vdup(2048)), 12);
        // t23a = (in3 * -601 + 2048) >> 12;
        t23a = vsra(vadd(vmul(in3, -601), vdup(2048)), 12);
        // t24a = (in3 * 4052 + 2048) >> 12;
        t24a = vsra(vadd(vmul(in3, 4052), vdup(2048)), 12);
        // t25a = (in13 * 3290 + 2048) >> 12;
        t25a = vsra(vadd(vmul(in13, 3290), vdup(2048)), 12);
        // t26a = (in11 * 3513 + 2048) >> 12;
        t26a = vsra(vadd(vmul(in11, 3513), vdup(2048)), 12);
        // t27a = (in5 * 3973 + 2048) >> 12;
        t27a = vsra(vadd(vmul(in5, 3973), vdup(2048)), 12);
        // t28a = (in7 * 3857 + 2048) >> 12;
        t28a = vsra(vadd(vmul(in7, 3857), vdup(2048)), 12);
        // t29a = (in9 * 3703 + 2048) >> 12;
        t29a = vsra(vadd(vmul(in9, 3703), vdup(2048)), 12);
        // t30a = (in15 * 3035 + 2048) >> 12;
        t30a = vsra(vadd(vmul(in15, 3035), vdup(2048)), 12);
        // t31a = (in1 * 4091 + 2048) >> 12;
        t31a = vsra(vadd(vmul(in1, 4091), vdup(2048)), 12);
    } else {
        const v8 in17 = c[17 * stride], in19 = c[19 * stride];
        const v8 in21 = c[21 * stride], in23 = c[23 * stride];
        const v8 in25 = c[25 * stride], in27 = c[27 * stride];
        const v8 in29 = c[29 * stride], in31 = c[31 * stride];

        // t16a = ((in1 * 201 - in31 * (4091 - 4096) + 2048) >> 12) - in31;
        t16a = vsub(vsra(vadd(vsub(vmul(in1, 201), vmul(in31, (4091 - 4096))), vdup(2048)), 12), in31);
        // t17a = ((in17 * (3035 - 4096) - in15 * 2751 + 2048) >> 12) + in17;
        t17a = vadd(vsra(vadd(vsub(vmul(in17, (3035 - 4096)), vmul(in15, 2751)), vdup(2048)), 12), in17);
        // t18a = ((in9 * 1751 - in23 * (3703 - 4096) + 2048) >> 12) - in23;
        t18a = vsub(vsra(vadd(vsub(vmul(in9, 1751), vmul(in23, (3703 - 4096))), vdup(2048)), 12), in23);
        // t19a = ((in25 * (3857 - 4096) - in7 * 1380 + 2048) >> 12) + in25;
        t19a = vadd(vsra(vadd(vsub(vmul(in25, (3857 - 4096)), vmul(in7, 1380)), vdup(2048)), 12), in25);
        // t20a = ((in5 * 995 - in27 * (3973 - 4096) + 2048) >> 12) - in27;
        t20a = vsub(vsra(vadd(vsub(vmul(in5, 995), vmul(in27, (3973 - 4096))), vdup(2048)), 12), in27);
        // t21a = ((in21 * (3513 - 4096) - in11 * 2106 + 2048) >> 12) + in21;
        t21a = vadd(vsra(vadd(vsub(vmul(in21, (3513 - 4096)), vmul(in11, 2106)), vdup(2048)), 12), in21);
        // t22a = (in13 * 1220 - in19 * 1645 + 1024) >> 11;
        t22a = vsra(vadd(vsub(vmul(in13, 1220), vmul(in19, 1645)), vdup(1024)), 11);
        // t23a = ((in29 * (4052 - 4096) - in3 * 601 + 2048) >> 12) + in29;
        t23a = vadd(vsra(vadd(vsub(vmul(in29, (4052 - 4096)), vmul(in3, 601)), vdup(2048)), 12), in29);
        // t24a = ((in29 * 601 + in3 * (4052 - 4096) + 2048) >> 12) + in3;
        t24a = vadd(vsra(vadd(vadd(vmul(in29, 601), vmul(in3, (4052 - 4096))), vdup(2048)), 12), in3);
        // t25a = (in13 * 1645 + in19 * 1220 + 1024) >> 11;
        t25a = vsra(vadd(vadd(vmul(in13, 1645), vmul(in19, 1220)), vdup(1024)), 11);
        // t26a = ((in21 * 2106 + in11 * (3513 - 4096) + 2048) >> 12) + in11;
        t26a = vadd(vsra(vadd(vadd(vmul(in21, 2106), vmul(in11, (3513 - 4096))), vdup(2048)), 12), in11);
        // t27a = ((in5 * (3973 - 4096) + in27 * 995 + 2048) >> 12) + in5;
        t27a = vadd(vsra(vadd(vadd(vmul(in5, (3973 - 4096)), vmul(in27, 995)), vdup(2048)), 12), in5);
        // t28a = ((in25 * 1380 + in7 * (3857 - 4096) + 2048) >> 12) + in7;
        t28a = vadd(vsra(vadd(vadd(vmul(in25, 1380), vmul(in7, (3857 - 4096))), vdup(2048)), 12), in7);
        // t29a = ((in9 * (3703 - 4096) + in23 * 1751 + 2048) >> 12) + in9;
        t29a = vadd(vsra(vadd(vadd(vmul(in9, (3703 - 4096)), vmul(in23, 1751)), vdup(2048)), 12), in9);
        // t30a = ((in17 * 2751 + in15 * (3035 - 4096) + 2048) >> 12) + in15;
        t30a = vadd(vsra(vadd(vadd(vmul(in17, 2751), vmul(in15, (3035 - 4096))), vdup(2048)), 12), in15);
        // t31a = ((in1 * (4091 - 4096) + in31 * 201 + 2048) >> 12) + in1;
        t31a = vadd(vsra(vadd(vadd(vmul(in1, (4091 - 4096)), vmul(in31, 201)), vdup(2048)), 12), in1);
    }

    // v8 t16 = CLIP(t16a + t17a);
    v8 t16 = CLIP(vadd(t16a, t17a));
    // v8 t17 = CLIP(t16a - t17a);
    v8 t17 = CLIP(vsub(t16a, t17a));
    // v8 t18 = CLIP(t19a - t18a);
    v8 t18 = CLIP(vsub(t19a, t18a));
    // v8 t19 = CLIP(t19a + t18a);
    v8 t19 = CLIP(vadd(t19a, t18a));
    // v8 t20 = CLIP(t20a + t21a);
    v8 t20 = CLIP(vadd(t20a, t21a));
    // v8 t21 = CLIP(t20a - t21a);
    v8 t21 = CLIP(vsub(t20a, t21a));
    // v8 t22 = CLIP(t23a - t22a);
    v8 t22 = CLIP(vsub(t23a, t22a));
    // v8 t23 = CLIP(t23a + t22a);
    v8 t23 = CLIP(vadd(t23a, t22a));
    // v8 t24 = CLIP(t24a + t25a);
    v8 t24 = CLIP(vadd(t24a, t25a));
    // v8 t25 = CLIP(t24a - t25a);
    v8 t25 = CLIP(vsub(t24a, t25a));
    // v8 t26 = CLIP(t27a - t26a);
    v8 t26 = CLIP(vsub(t27a, t26a));
    // v8 t27 = CLIP(t27a + t26a);
    v8 t27 = CLIP(vadd(t27a, t26a));
    // v8 t28 = CLIP(t28a + t29a);
    v8 t28 = CLIP(vadd(t28a, t29a));
    // v8 t29 = CLIP(t28a - t29a);
    v8 t29 = CLIP(vsub(t28a, t29a));
    // v8 t30 = CLIP(t31a - t30a);
    v8 t30 = CLIP(vsub(t31a, t30a));
    // v8 t31 = CLIP(t31a + t30a);
    v8 t31 = CLIP(vadd(t31a, t30a));

    // t17a = (( t30 * 799 - t17 * (4017 - 4096) + 2048) >> 12) - t17;
    t17a = vsub(vsra(vadd(vsub(vmul(t30, 799), vmul(t17, (4017 - 4096))), vdup(2048)), 12), t17);
    // t30a = (( t30 * (4017 - 4096) + t17 * 799 + 2048) >> 12) + t30;
    t30a = vadd(vsra(vadd(vadd(vmul(t30, (4017 - 4096)), vmul(t17, 799)), vdup(2048)), 12), t30);
    // t18a = ((-(t29 * (4017 - 4096) + t18 * 799) + 2048) >> 12) - t29;
    t18a = vsub(vsra(vadd(vneg(vadd(vmul(t29, (4017 - 4096)), vmul(t18, 799))), vdup(2048)), 12), t29);
    // t29a = (( t29 * 799 - t18 * (4017 - 4096) + 2048) >> 12) - t18;
    t29a = vsub(vsra(vadd(vsub(vmul(t29, 799), vmul(t18, (4017 - 4096))), vdup(2048)), 12), t18);
    // t21a = ( t26 * 1703 - t21 * 1138 + 1024) >> 11;
    t21a = vsra(vadd(vsub(vmul(t26, 1703), vmul(t21, 1138)), vdup(1024)), 11);
    // t26a = ( t26 * 1138 + t21 * 1703 + 1024) >> 11;
    t26a = vsra(vadd(vadd(vmul(t26, 1138), vmul(t21, 1703)), vdup(1024)), 11);
    // t22a = (-(t25 * 1138 + t22 * 1703 ) + 1024) >> 11;
    t22a = vsra(vadd(vneg(vadd(vmul(t25, 1138), vmul(t22, 1703))), vdup(1024)), 11);
    // t25a = ( t25 * 1703 - t22 * 1138 + 1024) >> 11;
    t25a = vsra(vadd(vsub(vmul(t25, 1703), vmul(t22, 1138)), vdup(1024)), 11);

    // t16a = CLIP(t16 + t19);
    t16a = CLIP(vadd(t16, t19));
    // t17 = CLIP(t17a + t18a);
    t17 = CLIP(vadd(t17a, t18a));
    // t18 = CLIP(t17a - t18a);
    t18 = CLIP(vsub(t17a, t18a));
    // t19a = CLIP(t16 - t19);
    t19a = CLIP(vsub(t16, t19));
    // t20a = CLIP(t23 - t20);
    t20a = CLIP(vsub(t23, t20));
    // t21 = CLIP(t22a - t21a);
    t21 = CLIP(vsub(t22a, t21a));
    // t22 = CLIP(t22a + t21a);
    t22 = CLIP(vadd(t22a, t21a));
    // t23a = CLIP(t23 + t20);
    t23a = CLIP(vadd(t23, t20));
    // t24a = CLIP(t24 + t27);
    t24a = CLIP(vadd(t24, t27));
    // t25 = CLIP(t25a + t26a);
    t25 = CLIP(vadd(t25a, t26a));
    // t26 = CLIP(t25a - t26a);
    t26 = CLIP(vsub(t25a, t26a));
    // t27a = CLIP(t24 - t27);
    t27a = CLIP(vsub(t24, t27));
    // t28a = CLIP(t31 - t28);
    t28a = CLIP(vsub(t31, t28));
    // t29 = CLIP(t30a - t29a);
    t29 = CLIP(vsub(t30a, t29a));
    // t30 = CLIP(t30a + t29a);
    t30 = CLIP(vadd(t30a, t29a));
    // t31a = CLIP(t31 + t28);
    t31a = CLIP(vadd(t31, t28));

    // t18a = (( t29 * 1567 - t18 * (3784 - 4096) + 2048) >> 12) - t18;
    t18a = vsub(vsra(vadd(vsub(vmul(t29, 1567), vmul(t18, (3784 - 4096))), vdup(2048)), 12), t18);
    // t29a = (( t29 * (3784 - 4096) + t18 * 1567 + 2048) >> 12) + t29;
    t29a = vadd(vsra(vadd(vadd(vmul(t29, (3784 - 4096)), vmul(t18, 1567)), vdup(2048)), 12), t29);
    // t19 = (( t28a * 1567 - t19a * (3784 - 4096) + 2048) >> 12) - t19a;
    t19 = vsub(vsra(vadd(vsub(vmul(t28a, 1567), vmul(t19a, (3784 - 4096))), vdup(2048)), 12), t19a);
    // t28 = (( t28a * (3784 - 4096) + t19a * 1567 + 2048) >> 12) + t28a;
    t28 = vadd(vsra(vadd(vadd(vmul(t28a, (3784 - 4096)), vmul(t19a, 1567)), vdup(2048)), 12), t28a);
    // t20 = ((-(t27a * (3784 - 4096) + t20a * 1567) + 2048) >> 12) - t27a;
    t20 = vsub(vsra(vadd(vneg(vadd(vmul(t27a, (3784 - 4096)), vmul(t20a, 1567))), vdup(2048)), 12), t27a);
    // t27 = (( t27a * 1567 - t20a * (3784 - 4096) + 2048) >> 12) - t20a;
    t27 = vsub(vsra(vadd(vsub(vmul(t27a, 1567), vmul(t20a, (3784 - 4096))), vdup(2048)), 12), t20a);
    // t21a = ((-(t26 * (3784 - 4096) + t21 * 1567) + 2048) >> 12) - t26;
    t21a = vsub(vsra(vadd(vneg(vadd(vmul(t26, (3784 - 4096)), vmul(t21, 1567))), vdup(2048)), 12), t26);
    // t26a = (( t26 * 1567 - t21 * (3784 - 4096) + 2048) >> 12) - t21;
    t26a = vsub(vsra(vadd(vsub(vmul(t26, 1567), vmul(t21, (3784 - 4096))), vdup(2048)), 12), t21);

    // t16 = CLIP(t16a + t23a);
    t16 = CLIP(vadd(t16a, t23a));
    // t17a = CLIP(t17 + t22);
    t17a = CLIP(vadd(t17, t22));
    // t18 = CLIP(t18a + t21a);
    t18 = CLIP(vadd(t18a, t21a));
    // t19a = CLIP(t19 + t20);
    t19a = CLIP(vadd(t19, t20));
    // t20a = CLIP(t19 - t20);
    t20a = CLIP(vsub(t19, t20));
    // t21 = CLIP(t18a - t21a);
    t21 = CLIP(vsub(t18a, t21a));
    // t22a = CLIP(t17 - t22);
    t22a = CLIP(vsub(t17, t22));
    // t23 = CLIP(t16a - t23a);
    t23 = CLIP(vsub(t16a, t23a));
    // t24 = CLIP(t31a - t24a);
    t24 = CLIP(vsub(t31a, t24a));
    // t25a = CLIP(t30 - t25);
    t25a = CLIP(vsub(t30, t25));
    // t26 = CLIP(t29a - t26a);
    t26 = CLIP(vsub(t29a, t26a));
    // t27a = CLIP(t28 - t27);
    t27a = CLIP(vsub(t28, t27));
    // t28a = CLIP(t28 + t27);
    t28a = CLIP(vadd(t28, t27));
    // t29 = CLIP(t29a + t26a);
    t29 = CLIP(vadd(t29a, t26a));
    // t30a = CLIP(t30 + t25);
    t30a = CLIP(vadd(t30, t25));
    // t31 = CLIP(t31a + t24a);
    t31 = CLIP(vadd(t31a, t24a));

    // t20 = ((t27a - t20a) * 181 + 128) >> 8;
    t20 = vsra(vadd(vmul(vsub(t27a, t20a), 181), vdup(128)), 8);
    // t27 = ((t27a + t20a) * 181 + 128) >> 8;
    t27 = vsra(vadd(vmul(vadd(t27a, t20a), 181), vdup(128)), 8);
    // t21a = ((t26 - t21 ) * 181 + 128) >> 8;
    t21a = vsra(vadd(vmul(vsub(t26, t21), 181), vdup(128)), 8);
    // t26a = ((t26 + t21 ) * 181 + 128) >> 8;
    t26a = vsra(vadd(vmul(vadd(t26, t21), 181), vdup(128)), 8);
    // t22 = ((t25a - t22a) * 181 + 128) >> 8;
    t22 = vsra(vadd(vmul(vsub(t25a, t22a), 181), vdup(128)), 8);
    // t25 = ((t25a + t22a) * 181 + 128) >> 8;
    t25 = vsra(vadd(vmul(vadd(t25a, t22a), 181), vdup(128)), 8);
    // t23a = ((t24 - t23 ) * 181 + 128) >> 8;
    t23a = vsra(vadd(vmul(vsub(t24, t23), 181), vdup(128)), 8);
    // t24a = ((t24 + t23 ) * 181 + 128) >> 8;
    t24a = vsra(vadd(vmul(vadd(t24, t23), 181), vdup(128)), 8);

    // const v8 t0 = c[ 0 * stride];
    const v8 t0 = c[0 * stride];
    // const v8 t1 = c[ 2 * stride];
    const v8 t1 = c[2 * stride];
    // const v8 t2 = c[ 4 * stride];
    const v8 t2 = c[4 * stride];
    // const v8 t3 = c[ 6 * stride];
    const v8 t3 = c[6 * stride];
    // const v8 t4 = c[ 8 * stride];
    const v8 t4 = c[8 * stride];
    const v8 t5  = c[10 * stride];
    const v8 t6  = c[12 * stride];
    const v8 t7  = c[14 * stride];
    const v8 t8  = c[16 * stride];
    const v8 t9  = c[18 * stride];
    const v8 t10 = c[20 * stride];
    const v8 t11 = c[22 * stride];
    const v8 t12 = c[24 * stride];
    const v8 t13 = c[26 * stride];
    const v8 t14 = c[28 * stride];
    const v8 t15 = c[30 * stride];

    // c[ 0 * stride] = CLIP(t0 + t31);
    c[0 * stride] = CLIP(vadd(t0, t31));
    // c[ 1 * stride] = CLIP(t1 + t30a);
    c[1 * stride] = CLIP(vadd(t1, t30a));
    // c[ 2 * stride] = CLIP(t2 + t29);
    c[2 * stride] = CLIP(vadd(t2, t29));
    // c[ 3 * stride] = CLIP(t3 + t28a);
    c[3 * stride] = CLIP(vadd(t3, t28a));
    // c[ 4 * stride] = CLIP(t4 + t27);
    c[4 * stride] = CLIP(vadd(t4, t27));
    // c[ 5 * stride] = CLIP(t5 + t26a);
    c[5 * stride] = CLIP(vadd(t5, t26a));
    // c[ 6 * stride] = CLIP(t6 + t25);
    c[6 * stride] = CLIP(vadd(t6, t25));
    // c[ 7 * stride] = CLIP(t7 + t24a);
    c[7 * stride] = CLIP(vadd(t7, t24a));
    // c[ 8 * stride] = CLIP(t8 + t23a);
    c[8 * stride] = CLIP(vadd(t8, t23a));
    // c[ 9 * stride] = CLIP(t9 + t22);
    c[9 * stride] = CLIP(vadd(t9, t22));
    // c[10 * stride] = CLIP(t10 + t21a);
    c[10 * stride] = CLIP(vadd(t10, t21a));
    // c[11 * stride] = CLIP(t11 + t20);
    c[11 * stride] = CLIP(vadd(t11, t20));
    // c[12 * stride] = CLIP(t12 + t19a);
    c[12 * stride] = CLIP(vadd(t12, t19a));
    // c[13 * stride] = CLIP(t13 + t18);
    c[13 * stride] = CLIP(vadd(t13, t18));
    // c[14 * stride] = CLIP(t14 + t17a);
    c[14 * stride] = CLIP(vadd(t14, t17a));
    // c[15 * stride] = CLIP(t15 + t16);
    c[15 * stride] = CLIP(vadd(t15, t16));
    // c[16 * stride] = CLIP(t15 - t16);
    c[16 * stride] = CLIP(vsub(t15, t16));
    // c[17 * stride] = CLIP(t14 - t17a);
    c[17 * stride] = CLIP(vsub(t14, t17a));
    // c[18 * stride] = CLIP(t13 - t18);
    c[18 * stride] = CLIP(vsub(t13, t18));
    // c[19 * stride] = CLIP(t12 - t19a);
    c[19 * stride] = CLIP(vsub(t12, t19a));
    // c[20 * stride] = CLIP(t11 - t20);
    c[20 * stride] = CLIP(vsub(t11, t20));
    // c[21 * stride] = CLIP(t10 - t21a);
    c[21 * stride] = CLIP(vsub(t10, t21a));
    // c[22 * stride] = CLIP(t9 - t22);
    c[22 * stride] = CLIP(vsub(t9, t22));
    // c[23 * stride] = CLIP(t8 - t23a);
    c[23 * stride] = CLIP(vsub(t8, t23a));
    // c[24 * stride] = CLIP(t7 - t24a);
    c[24 * stride] = CLIP(vsub(t7, t24a));
    // c[25 * stride] = CLIP(t6 - t25);
    c[25 * stride] = CLIP(vsub(t6, t25));
    // c[26 * stride] = CLIP(t5 - t26a);
    c[26 * stride] = CLIP(vsub(t5, t26a));
    // c[27 * stride] = CLIP(t4 - t27);
    c[27 * stride] = CLIP(vsub(t4, t27));
    // c[28 * stride] = CLIP(t3 - t28a);
    c[28 * stride] = CLIP(vsub(t3, t28a));
    // c[29 * stride] = CLIP(t2 - t29);
    c[29 * stride] = CLIP(vsub(t2, t29));
    // c[30 * stride] = CLIP(t1 - t30a);
    c[30 * stride] = CLIP(vsub(t1, t30a));
    // c[31 * stride] = CLIP(t0 - t31);
    c[31 * stride] = CLIP(vsub(t0, t31));
}

static void vinv_dct32_1d(v8 *const c, const ptrdiff_t stride,
                           const int min, const int max)
{
    vinv_dct32_1d_internal(c, stride, min, max, 0);
}

static void vinv_dct64_1d(v8 *const c, const ptrdiff_t stride,
                           const int min, const int max)
{
    CLIP_SETUP;
    assert(stride > 0);
    vinv_dct32_1d_internal(c, stride << 1, min, max, 1);

    // const v8 in1 = c[ 1 * stride], in3 = c[ 3 * stride];
    const v8 in1 = c[1 * stride], in3 = c[3 * stride];
    // const v8 in5 = c[ 5 * stride], in7 = c[ 7 * stride];
    const v8 in5 = c[5 * stride], in7 = c[7 * stride];
    // const v8 in9 = c[ 9 * stride], in11 = c[11 * stride];
    const v8 in9 = c[9 * stride], in11 = c[11 * stride];
    const v8 in13 = c[13 * stride], in15 = c[15 * stride];
    const v8 in17 = c[17 * stride], in19 = c[19 * stride];
    const v8 in21 = c[21 * stride], in23 = c[23 * stride];
    const v8 in25 = c[25 * stride], in27 = c[27 * stride];
    const v8 in29 = c[29 * stride], in31 = c[31 * stride];

    // v8 t32a = (in1 * 101 + 2048) >> 12;
    v8 t32a = vsra(vadd(vmul(in1, 101), vdup(2048)), 12);
    // v8 t33a = (in31 * -2824 + 2048) >> 12;
    v8 t33a = vsra(vadd(vmul(in31, -2824), vdup(2048)), 12);
    // v8 t34a = (in17 * 1660 + 2048) >> 12;
    v8 t34a = vsra(vadd(vmul(in17, 1660), vdup(2048)), 12);
    // v8 t35a = (in15 * -1474 + 2048) >> 12;
    v8 t35a = vsra(vadd(vmul(in15, -1474), vdup(2048)), 12);
    // v8 t36a = (in9 * 897 + 2048) >> 12;
    v8 t36a = vsra(vadd(vmul(in9, 897), vdup(2048)), 12);
    // v8 t37a = (in23 * -2191 + 2048) >> 12;
    v8 t37a = vsra(vadd(vmul(in23, -2191), vdup(2048)), 12);
    // v8 t38a = (in25 * 2359 + 2048) >> 12;
    v8 t38a = vsra(vadd(vmul(in25, 2359), vdup(2048)), 12);
    // v8 t39a = (in7 * -700 + 2048) >> 12;
    v8 t39a = vsra(vadd(vmul(in7, -700), vdup(2048)), 12);
    // v8 t40a = (in5 * 501 + 2048) >> 12;
    v8 t40a = vsra(vadd(vmul(in5, 501), vdup(2048)), 12);
    // v8 t41a = (in27 * -2520 + 2048) >> 12;
    v8 t41a = vsra(vadd(vmul(in27, -2520), vdup(2048)), 12);
    // v8 t42a = (in21 * 2019 + 2048) >> 12;
    v8 t42a = vsra(vadd(vmul(in21, 2019), vdup(2048)), 12);
    // v8 t43a = (in11 * -1092 + 2048) >> 12;
    v8 t43a = vsra(vadd(vmul(in11, -1092), vdup(2048)), 12);
    // v8 t44a = (in13 * 1285 + 2048) >> 12;
    v8 t44a = vsra(vadd(vmul(in13, 1285), vdup(2048)), 12);
    // v8 t45a = (in19 * -1842 + 2048) >> 12;
    v8 t45a = vsra(vadd(vmul(in19, -1842), vdup(2048)), 12);
    // v8 t46a = (in29 * 2675 + 2048) >> 12;
    v8 t46a = vsra(vadd(vmul(in29, 2675), vdup(2048)), 12);
    // v8 t47a = (in3 * -301 + 2048) >> 12;
    v8 t47a = vsra(vadd(vmul(in3, -301), vdup(2048)), 12);
    // v8 t48a = (in3 * 4085 + 2048) >> 12;
    v8 t48a = vsra(vadd(vmul(in3, 4085), vdup(2048)), 12);
    // v8 t49a = (in29 * 3102 + 2048) >> 12;
    v8 t49a = vsra(vadd(vmul(in29, 3102), vdup(2048)), 12);
    // v8 t50a = (in19 * 3659 + 2048) >> 12;
    v8 t50a = vsra(vadd(vmul(in19, 3659), vdup(2048)), 12);
    // v8 t51a = (in13 * 3889 + 2048) >> 12;
    v8 t51a = vsra(vadd(vmul(in13, 3889), vdup(2048)), 12);
    // v8 t52a = (in11 * 3948 + 2048) >> 12;
    v8 t52a = vsra(vadd(vmul(in11, 3948), vdup(2048)), 12);
    // v8 t53a = (in21 * 3564 + 2048) >> 12;
    v8 t53a = vsra(vadd(vmul(in21, 3564), vdup(2048)), 12);
    // v8 t54a = (in27 * 3229 + 2048) >> 12;
    v8 t54a = vsra(vadd(vmul(in27, 3229), vdup(2048)), 12);
    // v8 t55a = (in5 * 4065 + 2048) >> 12;
    v8 t55a = vsra(vadd(vmul(in5, 4065), vdup(2048)), 12);
    // v8 t56a = (in7 * 4036 + 2048) >> 12;
    v8 t56a = vsra(vadd(vmul(in7, 4036), vdup(2048)), 12);
    // v8 t57a = (in25 * 3349 + 2048) >> 12;
    v8 t57a = vsra(vadd(vmul(in25, 3349), vdup(2048)), 12);
    // v8 t58a = (in23 * 3461 + 2048) >> 12;
    v8 t58a = vsra(vadd(vmul(in23, 3461), vdup(2048)), 12);
    // v8 t59a = (in9 * 3996 + 2048) >> 12;
    v8 t59a = vsra(vadd(vmul(in9, 3996), vdup(2048)), 12);
    // v8 t60a = (in15 * 3822 + 2048) >> 12;
    v8 t60a = vsra(vadd(vmul(in15, 3822), vdup(2048)), 12);
    // v8 t61a = (in17 * 3745 + 2048) >> 12;
    v8 t61a = vsra(vadd(vmul(in17, 3745), vdup(2048)), 12);
    // v8 t62a = (in31 * 2967 + 2048) >> 12;
    v8 t62a = vsra(vadd(vmul(in31, 2967), vdup(2048)), 12);
    // v8 t63a = (in1 * 4095 + 2048) >> 12;
    v8 t63a = vsra(vadd(vmul(in1, 4095), vdup(2048)), 12);

    // v8 t32 = CLIP(t32a + t33a);
    v8 t32 = CLIP(vadd(t32a, t33a));
    // v8 t33 = CLIP(t32a - t33a);
    v8 t33 = CLIP(vsub(t32a, t33a));
    // v8 t34 = CLIP(t35a - t34a);
    v8 t34 = CLIP(vsub(t35a, t34a));
    // v8 t35 = CLIP(t35a + t34a);
    v8 t35 = CLIP(vadd(t35a, t34a));
    // v8 t36 = CLIP(t36a + t37a);
    v8 t36 = CLIP(vadd(t36a, t37a));
    // v8 t37 = CLIP(t36a - t37a);
    v8 t37 = CLIP(vsub(t36a, t37a));
    // v8 t38 = CLIP(t39a - t38a);
    v8 t38 = CLIP(vsub(t39a, t38a));
    // v8 t39 = CLIP(t39a + t38a);
    v8 t39 = CLIP(vadd(t39a, t38a));
    // v8 t40 = CLIP(t40a + t41a);
    v8 t40 = CLIP(vadd(t40a, t41a));
    // v8 t41 = CLIP(t40a - t41a);
    v8 t41 = CLIP(vsub(t40a, t41a));
    // v8 t42 = CLIP(t43a - t42a);
    v8 t42 = CLIP(vsub(t43a, t42a));
    // v8 t43 = CLIP(t43a + t42a);
    v8 t43 = CLIP(vadd(t43a, t42a));
    // v8 t44 = CLIP(t44a + t45a);
    v8 t44 = CLIP(vadd(t44a, t45a));
    // v8 t45 = CLIP(t44a - t45a);
    v8 t45 = CLIP(vsub(t44a, t45a));
    // v8 t46 = CLIP(t47a - t46a);
    v8 t46 = CLIP(vsub(t47a, t46a));
    // v8 t47 = CLIP(t47a + t46a);
    v8 t47 = CLIP(vadd(t47a, t46a));
    // v8 t48 = CLIP(t48a + t49a);
    v8 t48 = CLIP(vadd(t48a, t49a));
    // v8 t49 = CLIP(t48a - t49a);
    v8 t49 = CLIP(vsub(t48a, t49a));
    // v8 t50 = CLIP(t51a - t50a);
    v8 t50 = CLIP(vsub(t51a, t50a));
    // v8 t51 = CLIP(t51a + t50a);
    v8 t51 = CLIP(vadd(t51a, t50a));
    // v8 t52 = CLIP(t52a + t53a);
    v8 t52 = CLIP(vadd(t52a, t53a));
    // v8 t53 = CLIP(t52a - t53a);
    v8 t53 = CLIP(vsub(t52a, t53a));
    // v8 t54 = CLIP(t55a - t54a);
    v8 t54 = CLIP(vsub(t55a, t54a));
    // v8 t55 = CLIP(t55a + t54a);
    v8 t55 = CLIP(vadd(t55a, t54a));
    // v8 t56 = CLIP(t56a + t57a);
    v8 t56 = CLIP(vadd(t56a, t57a));
    // v8 t57 = CLIP(t56a - t57a);
    v8 t57 = CLIP(vsub(t56a, t57a));
    // v8 t58 = CLIP(t59a - t58a);
    v8 t58 = CLIP(vsub(t59a, t58a));
    // v8 t59 = CLIP(t59a + t58a);
    v8 t59 = CLIP(vadd(t59a, t58a));
    // v8 t60 = CLIP(t60a + t61a);
    v8 t60 = CLIP(vadd(t60a, t61a));
    // v8 t61 = CLIP(t60a - t61a);
    v8 t61 = CLIP(vsub(t60a, t61a));
    // v8 t62 = CLIP(t63a - t62a);
    v8 t62 = CLIP(vsub(t63a, t62a));
    // v8 t63 = CLIP(t63a + t62a);
    v8 t63 = CLIP(vadd(t63a, t62a));

    // t33a = ((t33 * (4096 - 4076) + t62 * 401 + 2048) >> 12) - t33;
    t33a = vsub(vsra(vadd(vadd(vmul(t33, (4096 - 4076)), vmul(t62, 401)), vdup(2048)), 12), t33);
    // t34a = ((t34 * -401 + t61 * (4096 - 4076) + 2048) >> 12) - t61;
    t34a = vsub(vsra(vadd(vadd(vmul(t34, -401), vmul(t61, (4096 - 4076))), vdup(2048)), 12), t61);
    // t37a = (t37 * -1299 + t58 * 1583 + 1024) >> 11;
    t37a = vsra(vadd(vadd(vmul(t37, -1299), vmul(t58, 1583)), vdup(1024)), 11);
    // t38a = (t38 * -1583 + t57 * -1299 + 1024) >> 11;
    t38a = vsra(vadd(vadd(vmul(t38, -1583), vmul(t57, -1299)), vdup(1024)), 11);
    // t41a = ((t41 * (4096 - 3612) + t54 * 1931 + 2048) >> 12) - t41;
    t41a = vsub(vsra(vadd(vadd(vmul(t41, (4096 - 3612)), vmul(t54, 1931)), vdup(2048)), 12), t41);
    // t42a = ((t42 * -1931 + t53 * (4096 - 3612) + 2048) >> 12) - t53;
    t42a = vsub(vsra(vadd(vadd(vmul(t42, -1931), vmul(t53, (4096 - 3612))), vdup(2048)), 12), t53);
    // t45a = ((t45 * -1189 + t50 * (3920 - 4096) + 2048) >> 12) + t50;
    t45a = vadd(vsra(vadd(vadd(vmul(t45, -1189), vmul(t50, (3920 - 4096))), vdup(2048)), 12), t50);
    // t46a = ((t46 * (4096 - 3920) + t49 * -1189 + 2048) >> 12) - t46;
    t46a = vsub(vsra(vadd(vadd(vmul(t46, (4096 - 3920)), vmul(t49, -1189)), vdup(2048)), 12), t46);
    // t49a = ((t46 * -1189 + t49 * (3920 - 4096) + 2048) >> 12) + t49;
    t49a = vadd(vsra(vadd(vadd(vmul(t46, -1189), vmul(t49, (3920 - 4096))), vdup(2048)), 12), t49);
    // t50a = ((t45 * (3920 - 4096) + t50 * 1189 + 2048) >> 12) + t45;
    t50a = vadd(vsra(vadd(vadd(vmul(t45, (3920 - 4096)), vmul(t50, 1189)), vdup(2048)), 12), t45);
    // t53a = ((t42 * (4096 - 3612) + t53 * 1931 + 2048) >> 12) - t42;
    t53a = vsub(vsra(vadd(vadd(vmul(t42, (4096 - 3612)), vmul(t53, 1931)), vdup(2048)), 12), t42);
    // t54a = ((t41 * 1931 + t54 * (3612 - 4096) + 2048) >> 12) + t54;
    t54a = vadd(vsra(vadd(vadd(vmul(t41, 1931), vmul(t54, (3612 - 4096))), vdup(2048)), 12), t54);
    // t57a = (t38 * -1299 + t57 * 1583 + 1024) >> 11;
    t57a = vsra(vadd(vadd(vmul(t38, -1299), vmul(t57, 1583)), vdup(1024)), 11);
    // t58a = (t37 * 1583 + t58 * 1299 + 1024) >> 11;
    t58a = vsra(vadd(vadd(vmul(t37, 1583), vmul(t58, 1299)), vdup(1024)), 11);
    // t61a = ((t34 * (4096 - 4076) + t61 * 401 + 2048) >> 12) - t34;
    t61a = vsub(vsra(vadd(vadd(vmul(t34, (4096 - 4076)), vmul(t61, 401)), vdup(2048)), 12), t34);
    // t62a = ((t33 * 401 + t62 * (4076 - 4096) + 2048) >> 12) + t62;
    t62a = vadd(vsra(vadd(vadd(vmul(t33, 401), vmul(t62, (4076 - 4096))), vdup(2048)), 12), t62);

    // t32a = CLIP(t32 + t35);
    t32a = CLIP(vadd(t32, t35));
    // t33 = CLIP(t33a + t34a);
    t33 = CLIP(vadd(t33a, t34a));
    // t34 = CLIP(t33a - t34a);
    t34 = CLIP(vsub(t33a, t34a));
    // t35a = CLIP(t32 - t35);
    t35a = CLIP(vsub(t32, t35));
    // t36a = CLIP(t39 - t36);
    t36a = CLIP(vsub(t39, t36));
    // t37 = CLIP(t38a - t37a);
    t37 = CLIP(vsub(t38a, t37a));
    // t38 = CLIP(t38a + t37a);
    t38 = CLIP(vadd(t38a, t37a));
    // t39a = CLIP(t39 + t36);
    t39a = CLIP(vadd(t39, t36));
    // t40a = CLIP(t40 + t43);
    t40a = CLIP(vadd(t40, t43));
    // t41 = CLIP(t41a + t42a);
    t41 = CLIP(vadd(t41a, t42a));
    // t42 = CLIP(t41a - t42a);
    t42 = CLIP(vsub(t41a, t42a));
    // t43a = CLIP(t40 - t43);
    t43a = CLIP(vsub(t40, t43));
    // t44a = CLIP(t47 - t44);
    t44a = CLIP(vsub(t47, t44));
    // t45 = CLIP(t46a - t45a);
    t45 = CLIP(vsub(t46a, t45a));
    // t46 = CLIP(t46a + t45a);
    t46 = CLIP(vadd(t46a, t45a));
    // t47a = CLIP(t47 + t44);
    t47a = CLIP(vadd(t47, t44));
    // t48a = CLIP(t48 + t51);
    t48a = CLIP(vadd(t48, t51));
    // t49 = CLIP(t49a + t50a);
    t49 = CLIP(vadd(t49a, t50a));
    // t50 = CLIP(t49a - t50a);
    t50 = CLIP(vsub(t49a, t50a));
    // t51a = CLIP(t48 - t51);
    t51a = CLIP(vsub(t48, t51));
    // t52a = CLIP(t55 - t52);
    t52a = CLIP(vsub(t55, t52));
    // t53 = CLIP(t54a - t53a);
    t53 = CLIP(vsub(t54a, t53a));
    // t54 = CLIP(t54a + t53a);
    t54 = CLIP(vadd(t54a, t53a));
    // t55a = CLIP(t55 + t52);
    t55a = CLIP(vadd(t55, t52));
    // t56a = CLIP(t56 + t59);
    t56a = CLIP(vadd(t56, t59));
    // t57 = CLIP(t57a + t58a);
    t57 = CLIP(vadd(t57a, t58a));
    // t58 = CLIP(t57a - t58a);
    t58 = CLIP(vsub(t57a, t58a));
    // t59a = CLIP(t56 - t59);
    t59a = CLIP(vsub(t56, t59));
    // t60a = CLIP(t63 - t60);
    t60a = CLIP(vsub(t63, t60));
    // t61 = CLIP(t62a - t61a);
    t61 = CLIP(vsub(t62a, t61a));
    // t62 = CLIP(t62a + t61a);
    t62 = CLIP(vadd(t62a, t61a));
    // t63a = CLIP(t63 + t60);
    t63a = CLIP(vadd(t63, t60));

    // t34a = ((t34 * (4096 - 4017) + t61 * 799 + 2048) >> 12) - t34;
    t34a = vsub(vsra(vadd(vadd(vmul(t34, (4096 - 4017)), vmul(t61, 799)), vdup(2048)), 12), t34);
    // t35 = ((t35a * (4096 - 4017) + t60a * 799 + 2048) >> 12) - t35a;
    t35 = vsub(vsra(vadd(vadd(vmul(t35a, (4096 - 4017)), vmul(t60a, 799)), vdup(2048)), 12), t35a);
    // t36 = ((t36a * -799 + t59a * (4096 - 4017) + 2048) >> 12) - t59a;
    t36 = vsub(vsra(vadd(vadd(vmul(t36a, -799), vmul(t59a, (4096 - 4017))), vdup(2048)), 12), t59a);
    // t37a = ((t37 * -799 + t58 * (4096 - 4017) + 2048) >> 12) - t58;
    t37a = vsub(vsra(vadd(vadd(vmul(t37, -799), vmul(t58, (4096 - 4017))), vdup(2048)), 12), t58);
    // t42a = (t42 * -1138 + t53 * 1703 + 1024) >> 11;
    t42a = vsra(vadd(vadd(vmul(t42, -1138), vmul(t53, 1703)), vdup(1024)), 11);
    // t43 = (t43a * -1138 + t52a * 1703 + 1024) >> 11;
    t43 = vsra(vadd(vadd(vmul(t43a, -1138), vmul(t52a, 1703)), vdup(1024)), 11);
    // t44 = (t44a * -1703 + t51a * -1138 + 1024) >> 11;
    t44 = vsra(vadd(vadd(vmul(t44a, -1703), vmul(t51a, -1138)), vdup(1024)), 11);
    // t45a = (t45 * -1703 + t50 * -1138 + 1024) >> 11;
    t45a = vsra(vadd(vadd(vmul(t45, -1703), vmul(t50, -1138)), vdup(1024)), 11);
    // t50a = (t45 * -1138 + t50 * 1703 + 1024) >> 11;
    t50a = vsra(vadd(vadd(vmul(t45, -1138), vmul(t50, 1703)), vdup(1024)), 11);
    // t51 = (t44a * -1138 + t51a * 1703 + 1024) >> 11;
    t51 = vsra(vadd(vadd(vmul(t44a, -1138), vmul(t51a, 1703)), vdup(1024)), 11);
    // t52 = (t43a * 1703 + t52a * 1138 + 1024) >> 11;
    t52 = vsra(vadd(vadd(vmul(t43a, 1703), vmul(t52a, 1138)), vdup(1024)), 11);
    // t53a = (t42 * 1703 + t53 * 1138 + 1024) >> 11;
    t53a = vsra(vadd(vadd(vmul(t42, 1703), vmul(t53, 1138)), vdup(1024)), 11);
    // t58a = ((t37 * (4096 - 4017) + t58 * 799 + 2048) >> 12) - t37;
    t58a = vsub(vsra(vadd(vadd(vmul(t37, (4096 - 4017)), vmul(t58, 799)), vdup(2048)), 12), t37);
    // t59 = ((t36a * (4096 - 4017) + t59a * 799 + 2048) >> 12) - t36a;
    t59 = vsub(vsra(vadd(vadd(vmul(t36a, (4096 - 4017)), vmul(t59a, 799)), vdup(2048)), 12), t36a);
    // t60 = ((t35a * 799 + t60a * (4017 - 4096) + 2048) >> 12) + t60a;
    t60 = vadd(vsra(vadd(vadd(vmul(t35a, 799), vmul(t60a, (4017 - 4096))), vdup(2048)), 12), t60a);
    // t61a = ((t34 * 799 + t61 * (4017 - 4096) + 2048) >> 12) + t61;
    t61a = vadd(vsra(vadd(vadd(vmul(t34, 799), vmul(t61, (4017 - 4096))), vdup(2048)), 12), t61);

    // t32 = CLIP(t32a + t39a);
    t32 = CLIP(vadd(t32a, t39a));
    // t33a = CLIP(t33 + t38);
    t33a = CLIP(vadd(t33, t38));
    // t34 = CLIP(t34a + t37a);
    t34 = CLIP(vadd(t34a, t37a));
    // t35a = CLIP(t35 + t36);
    t35a = CLIP(vadd(t35, t36));
    // t36a = CLIP(t35 - t36);
    t36a = CLIP(vsub(t35, t36));
    // t37 = CLIP(t34a - t37a);
    t37 = CLIP(vsub(t34a, t37a));
    // t38a = CLIP(t33 - t38);
    t38a = CLIP(vsub(t33, t38));
    // t39 = CLIP(t32a - t39a);
    t39 = CLIP(vsub(t32a, t39a));
    // t40 = CLIP(t47a - t40a);
    t40 = CLIP(vsub(t47a, t40a));
    // t41a = CLIP(t46 - t41);
    t41a = CLIP(vsub(t46, t41));
    // t42 = CLIP(t45a - t42a);
    t42 = CLIP(vsub(t45a, t42a));
    // t43a = CLIP(t44 - t43);
    t43a = CLIP(vsub(t44, t43));
    // t44a = CLIP(t44 + t43);
    t44a = CLIP(vadd(t44, t43));
    // t45 = CLIP(t45a + t42a);
    t45 = CLIP(vadd(t45a, t42a));
    // t46a = CLIP(t46 + t41);
    t46a = CLIP(vadd(t46, t41));
    // t47 = CLIP(t47a + t40a);
    t47 = CLIP(vadd(t47a, t40a));
    // t48 = CLIP(t48a + t55a);
    t48 = CLIP(vadd(t48a, t55a));
    // t49a = CLIP(t49 + t54);
    t49a = CLIP(vadd(t49, t54));
    // t50 = CLIP(t50a + t53a);
    t50 = CLIP(vadd(t50a, t53a));
    // t51a = CLIP(t51 + t52);
    t51a = CLIP(vadd(t51, t52));
    // t52a = CLIP(t51 - t52);
    t52a = CLIP(vsub(t51, t52));
    // t53 = CLIP(t50a - t53a);
    t53 = CLIP(vsub(t50a, t53a));
    // t54a = CLIP(t49 - t54);
    t54a = CLIP(vsub(t49, t54));
    // t55 = CLIP(t48a - t55a);
    t55 = CLIP(vsub(t48a, t55a));
    // t56 = CLIP(t63a - t56a);
    t56 = CLIP(vsub(t63a, t56a));
    // t57a = CLIP(t62 - t57);
    t57a = CLIP(vsub(t62, t57));
    // t58 = CLIP(t61a - t58a);
    t58 = CLIP(vsub(t61a, t58a));
    // t59a = CLIP(t60 - t59);
    t59a = CLIP(vsub(t60, t59));
    // t60a = CLIP(t60 + t59);
    t60a = CLIP(vadd(t60, t59));
    // t61 = CLIP(t61a + t58a);
    t61 = CLIP(vadd(t61a, t58a));
    // t62a = CLIP(t62 + t57);
    t62a = CLIP(vadd(t62, t57));
    // t63 = CLIP(t63a + t56a);
    t63 = CLIP(vadd(t63a, t56a));

    // t36 = ((t36a * (4096 - 3784) + t59a * 1567 + 2048) >> 12) - t36a;
    t36 = vsub(vsra(vadd(vadd(vmul(t36a, (4096 - 3784)), vmul(t59a, 1567)), vdup(2048)), 12), t36a);
    // t37a = ((t37 * (4096 - 3784) + t58 * 1567 + 2048) >> 12) - t37;
    t37a = vsub(vsra(vadd(vadd(vmul(t37, (4096 - 3784)), vmul(t58, 1567)), vdup(2048)), 12), t37);
    // t38 = ((t38a * (4096 - 3784) + t57a * 1567 + 2048) >> 12) - t38a;
    t38 = vsub(vsra(vadd(vadd(vmul(t38a, (4096 - 3784)), vmul(t57a, 1567)), vdup(2048)), 12), t38a);
    // t39a = ((t39 * (4096 - 3784) + t56 * 1567 + 2048) >> 12) - t39;
    t39a = vsub(vsra(vadd(vadd(vmul(t39, (4096 - 3784)), vmul(t56, 1567)), vdup(2048)), 12), t39);
    // t40a = ((t40 * -1567 + t55 * (4096 - 3784) + 2048) >> 12) - t55;
    t40a = vsub(vsra(vadd(vadd(vmul(t40, -1567), vmul(t55, (4096 - 3784))), vdup(2048)), 12), t55);
    // t41 = ((t41a * -1567 + t54a * (4096 - 3784) + 2048) >> 12) - t54a;
    t41 = vsub(vsra(vadd(vadd(vmul(t41a, -1567), vmul(t54a, (4096 - 3784))), vdup(2048)), 12), t54a);
    // t42a = ((t42 * -1567 + t53 * (4096 - 3784) + 2048) >> 12) - t53;
    t42a = vsub(vsra(vadd(vadd(vmul(t42, -1567), vmul(t53, (4096 - 3784))), vdup(2048)), 12), t53);
    // t43 = ((t43a * -1567 + t52a * (4096 - 3784) + 2048) >> 12) - t52a;
    t43 = vsub(vsra(vadd(vadd(vmul(t43a, -1567), vmul(t52a, (4096 - 3784))), vdup(2048)), 12), t52a);
    // t52 = ((t43a * (4096 - 3784) + t52a * 1567 + 2048) >> 12) - t43a;
    t52 = vsub(vsra(vadd(vadd(vmul(t43a, (4096 - 3784)), vmul(t52a, 1567)), vdup(2048)), 12), t43a);
    // t53a = ((t42 * (4096 - 3784) + t53 * 1567 + 2048) >> 12) - t42;
    t53a = vsub(vsra(vadd(vadd(vmul(t42, (4096 - 3784)), vmul(t53, 1567)), vdup(2048)), 12), t42);
    // t54 = ((t41a * (4096 - 3784) + t54a * 1567 + 2048) >> 12) - t41a;
    t54 = vsub(vsra(vadd(vadd(vmul(t41a, (4096 - 3784)), vmul(t54a, 1567)), vdup(2048)), 12), t41a);
    // t55a = ((t40 * (4096 - 3784) + t55 * 1567 + 2048) >> 12) - t40;
    t55a = vsub(vsra(vadd(vadd(vmul(t40, (4096 - 3784)), vmul(t55, 1567)), vdup(2048)), 12), t40);
    // t56a = ((t39 * 1567 + t56 * (3784 - 4096) + 2048) >> 12) + t56;
    t56a = vadd(vsra(vadd(vadd(vmul(t39, 1567), vmul(t56, (3784 - 4096))), vdup(2048)), 12), t56);
    // t57 = ((t38a * 1567 + t57a * (3784 - 4096) + 2048) >> 12) + t57a;
    t57 = vadd(vsra(vadd(vadd(vmul(t38a, 1567), vmul(t57a, (3784 - 4096))), vdup(2048)), 12), t57a);
    // t58a = ((t37 * 1567 + t58 * (3784 - 4096) + 2048) >> 12) + t58;
    t58a = vadd(vsra(vadd(vadd(vmul(t37, 1567), vmul(t58, (3784 - 4096))), vdup(2048)), 12), t58);
    // t59 = ((t36a * 1567 + t59a * (3784 - 4096) + 2048) >> 12) + t59a;
    t59 = vadd(vsra(vadd(vadd(vmul(t36a, 1567), vmul(t59a, (3784 - 4096))), vdup(2048)), 12), t59a);

    // t32a = CLIP(t32 + t47);
    t32a = CLIP(vadd(t32, t47));
    // t33 = CLIP(t33a + t46a);
    t33 = CLIP(vadd(t33a, t46a));
    // t34a = CLIP(t34 + t45);
    t34a = CLIP(vadd(t34, t45));
    // t35 = CLIP(t35a + t44a);
    t35 = CLIP(vadd(t35a, t44a));
    // t36a = CLIP(t36 + t43);
    t36a = CLIP(vadd(t36, t43));
    // t37 = CLIP(t37a + t42a);
    t37 = CLIP(vadd(t37a, t42a));
    // t38a = CLIP(t38 + t41);
    t38a = CLIP(vadd(t38, t41));
    // t39 = CLIP(t39a + t40a);
    t39 = CLIP(vadd(t39a, t40a));
    // t40 = CLIP(t39a - t40a);
    t40 = CLIP(vsub(t39a, t40a));
    // t41a = CLIP(t38 - t41);
    t41a = CLIP(vsub(t38, t41));
    // t42 = CLIP(t37a - t42a);
    t42 = CLIP(vsub(t37a, t42a));
    // t43a = CLIP(t36 - t43);
    t43a = CLIP(vsub(t36, t43));
    // t44 = CLIP(t35a - t44a);
    t44 = CLIP(vsub(t35a, t44a));
    // t45a = CLIP(t34 - t45);
    t45a = CLIP(vsub(t34, t45));
    // t46 = CLIP(t33a - t46a);
    t46 = CLIP(vsub(t33a, t46a));
    // t47a = CLIP(t32 - t47);
    t47a = CLIP(vsub(t32, t47));
    // t48a = CLIP(t63 - t48);
    t48a = CLIP(vsub(t63, t48));
    // t49 = CLIP(t62a - t49a);
    t49 = CLIP(vsub(t62a, t49a));
    // t50a = CLIP(t61 - t50);
    t50a = CLIP(vsub(t61, t50));
    // t51 = CLIP(t60a - t51a);
    t51 = CLIP(vsub(t60a, t51a));
    // t52a = CLIP(t59 - t52);
    t52a = CLIP(vsub(t59, t52));
    // t53 = CLIP(t58a - t53a);
    t53 = CLIP(vsub(t58a, t53a));
    // t54a = CLIP(t57 - t54);
    t54a = CLIP(vsub(t57, t54));
    // t55 = CLIP(t56a - t55a);
    t55 = CLIP(vsub(t56a, t55a));
    // t56 = CLIP(t56a + t55a);
    t56 = CLIP(vadd(t56a, t55a));
    // t57a = CLIP(t57 + t54);
    t57a = CLIP(vadd(t57, t54));
    // t58 = CLIP(t58a + t53a);
    t58 = CLIP(vadd(t58a, t53a));
    // t59a = CLIP(t59 + t52);
    t59a = CLIP(vadd(t59, t52));
    // t60 = CLIP(t60a + t51a);
    t60 = CLIP(vadd(t60a, t51a));
    // t61a = CLIP(t61 + t50);
    t61a = CLIP(vadd(t61, t50));
    // t62 = CLIP(t62a + t49a);
    t62 = CLIP(vadd(t62a, t49a));
    // t63a = CLIP(t63 + t48);
    t63a = CLIP(vadd(t63, t48));

    // t40a = ((t55 - t40 ) * 181 + 128) >> 8;
    t40a = vsra(vadd(vmul(vsub(t55, t40), 181), vdup(128)), 8);
    // t41 = ((t54a - t41a) * 181 + 128) >> 8;
    t41 = vsra(vadd(vmul(vsub(t54a, t41a), 181), vdup(128)), 8);
    // t42a = ((t53 - t42 ) * 181 + 128) >> 8;
    t42a = vsra(vadd(vmul(vsub(t53, t42), 181), vdup(128)), 8);
    // t43 = ((t52a - t43a) * 181 + 128) >> 8;
    t43 = vsra(vadd(vmul(vsub(t52a, t43a), 181), vdup(128)), 8);
    // t44a = ((t51 - t44 ) * 181 + 128) >> 8;
    t44a = vsra(vadd(vmul(vsub(t51, t44), 181), vdup(128)), 8);
    // t45 = ((t50a - t45a) * 181 + 128) >> 8;
    t45 = vsra(vadd(vmul(vsub(t50a, t45a), 181), vdup(128)), 8);
    // t46a = ((t49 - t46 ) * 181 + 128) >> 8;
    t46a = vsra(vadd(vmul(vsub(t49, t46), 181), vdup(128)), 8);
    // t47 = ((t48a - t47a) * 181 + 128) >> 8;
    t47 = vsra(vadd(vmul(vsub(t48a, t47a), 181), vdup(128)), 8);
    // t48 = ((t47a + t48a) * 181 + 128) >> 8;
    t48 = vsra(vadd(vmul(vadd(t47a, t48a), 181), vdup(128)), 8);
    // t49a = ((t46 + t49 ) * 181 + 128) >> 8;
    t49a = vsra(vadd(vmul(vadd(t46, t49), 181), vdup(128)), 8);
    // t50 = ((t45a + t50a) * 181 + 128) >> 8;
    t50 = vsra(vadd(vmul(vadd(t45a, t50a), 181), vdup(128)), 8);
    // t51a = ((t44 + t51 ) * 181 + 128) >> 8;
    t51a = vsra(vadd(vmul(vadd(t44, t51), 181), vdup(128)), 8);
    // t52 = ((t43a + t52a) * 181 + 128) >> 8;
    t52 = vsra(vadd(vmul(vadd(t43a, t52a), 181), vdup(128)), 8);
    // t53a = ((t42 + t53 ) * 181 + 128) >> 8;
    t53a = vsra(vadd(vmul(vadd(t42, t53), 181), vdup(128)), 8);
    // t54 = ((t41a + t54a) * 181 + 128) >> 8;
    t54 = vsra(vadd(vmul(vadd(t41a, t54a), 181), vdup(128)), 8);
    // t55a = ((t40 + t55 ) * 181 + 128) >> 8;
    t55a = vsra(vadd(vmul(vadd(t40, t55), 181), vdup(128)), 8);

    // const v8 t0 = c[ 0 * stride];
    const v8 t0 = c[0 * stride];
    // const v8 t1 = c[ 2 * stride];
    const v8 t1 = c[2 * stride];
    // const v8 t2 = c[ 4 * stride];
    const v8 t2 = c[4 * stride];
    // const v8 t3 = c[ 6 * stride];
    const v8 t3 = c[6 * stride];
    // const v8 t4 = c[ 8 * stride];
    const v8 t4 = c[8 * stride];
    const v8 t5  = c[10 * stride];
    const v8 t6  = c[12 * stride];
    const v8 t7  = c[14 * stride];
    const v8 t8  = c[16 * stride];
    const v8 t9  = c[18 * stride];
    const v8 t10 = c[20 * stride];
    const v8 t11 = c[22 * stride];
    const v8 t12 = c[24 * stride];
    const v8 t13 = c[26 * stride];
    const v8 t14 = c[28 * stride];
    const v8 t15 = c[30 * stride];
    const v8 t16 = c[32 * stride];
    const v8 t17 = c[34 * stride];
    const v8 t18 = c[36 * stride];
    const v8 t19 = c[38 * stride];
    const v8 t20 = c[40 * stride];
    const v8 t21 = c[42 * stride];
    const v8 t22 = c[44 * stride];
    const v8 t23 = c[46 * stride];
    const v8 t24 = c[48 * stride];
    const v8 t25 = c[50 * stride];
    const v8 t26 = c[52 * stride];
    const v8 t27 = c[54 * stride];
    const v8 t28 = c[56 * stride];
    const v8 t29 = c[58 * stride];
    const v8 t30 = c[60 * stride];
    const v8 t31 = c[62 * stride];

    // c[ 0 * stride] = CLIP(t0 + t63a);
    c[0 * stride] = CLIP(vadd(t0, t63a));
    // c[ 1 * stride] = CLIP(t1 + t62);
    c[1 * stride] = CLIP(vadd(t1, t62));
    // c[ 2 * stride] = CLIP(t2 + t61a);
    c[2 * stride] = CLIP(vadd(t2, t61a));
    // c[ 3 * stride] = CLIP(t3 + t60);
    c[3 * stride] = CLIP(vadd(t3, t60));
    // c[ 4 * stride] = CLIP(t4 + t59a);
    c[4 * stride] = CLIP(vadd(t4, t59a));
    // c[ 5 * stride] = CLIP(t5 + t58);
    c[5 * stride] = CLIP(vadd(t5, t58));
    // c[ 6 * stride] = CLIP(t6 + t57a);
    c[6 * stride] = CLIP(vadd(t6, t57a));
    // c[ 7 * stride] = CLIP(t7 + t56);
    c[7 * stride] = CLIP(vadd(t7, t56));
    // c[ 8 * stride] = CLIP(t8 + t55a);
    c[8 * stride] = CLIP(vadd(t8, t55a));
    // c[ 9 * stride] = CLIP(t9 + t54);
    c[9 * stride] = CLIP(vadd(t9, t54));
    // c[10 * stride] = CLIP(t10 + t53a);
    c[10 * stride] = CLIP(vadd(t10, t53a));
    // c[11 * stride] = CLIP(t11 + t52);
    c[11 * stride] = CLIP(vadd(t11, t52));
    // c[12 * stride] = CLIP(t12 + t51a);
    c[12 * stride] = CLIP(vadd(t12, t51a));
    // c[13 * stride] = CLIP(t13 + t50);
    c[13 * stride] = CLIP(vadd(t13, t50));
    // c[14 * stride] = CLIP(t14 + t49a);
    c[14 * stride] = CLIP(vadd(t14, t49a));
    // c[15 * stride] = CLIP(t15 + t48);
    c[15 * stride] = CLIP(vadd(t15, t48));
    // c[16 * stride] = CLIP(t16 + t47);
    c[16 * stride] = CLIP(vadd(t16, t47));
    // c[17 * stride] = CLIP(t17 + t46a);
    c[17 * stride] = CLIP(vadd(t17, t46a));
    // c[18 * stride] = CLIP(t18 + t45);
    c[18 * stride] = CLIP(vadd(t18, t45));
    // c[19 * stride] = CLIP(t19 + t44a);
    c[19 * stride] = CLIP(vadd(t19, t44a));
    // c[20 * stride] = CLIP(t20 + t43);
    c[20 * stride] = CLIP(vadd(t20, t43));
    // c[21 * stride] = CLIP(t21 + t42a);
    c[21 * stride] = CLIP(vadd(t21, t42a));
    // c[22 * stride] = CLIP(t22 + t41);
    c[22 * stride] = CLIP(vadd(t22, t41));
    // c[23 * stride] = CLIP(t23 + t40a);
    c[23 * stride] = CLIP(vadd(t23, t40a));
    // c[24 * stride] = CLIP(t24 + t39);
    c[24 * stride] = CLIP(vadd(t24, t39));
    // c[25 * stride] = CLIP(t25 + t38a);
    c[25 * stride] = CLIP(vadd(t25, t38a));
    // c[26 * stride] = CLIP(t26 + t37);
    c[26 * stride] = CLIP(vadd(t26, t37));
    // c[27 * stride] = CLIP(t27 + t36a);
    c[27 * stride] = CLIP(vadd(t27, t36a));
    // c[28 * stride] = CLIP(t28 + t35);
    c[28 * stride] = CLIP(vadd(t28, t35));
    // c[29 * stride] = CLIP(t29 + t34a);
    c[29 * stride] = CLIP(vadd(t29, t34a));
    // c[30 * stride] = CLIP(t30 + t33);
    c[30 * stride] = CLIP(vadd(t30, t33));
    // c[31 * stride] = CLIP(t31 + t32a);
    c[31 * stride] = CLIP(vadd(t31, t32a));
    // c[32 * stride] = CLIP(t31 - t32a);
    c[32 * stride] = CLIP(vsub(t31, t32a));
    // c[33 * stride] = CLIP(t30 - t33);
    c[33 * stride] = CLIP(vsub(t30, t33));
    // c[34 * stride] = CLIP(t29 - t34a);
    c[34 * stride] = CLIP(vsub(t29, t34a));
    // c[35 * stride] = CLIP(t28 - t35);
    c[35 * stride] = CLIP(vsub(t28, t35));
    // c[36 * stride] = CLIP(t27 - t36a);
    c[36 * stride] = CLIP(vsub(t27, t36a));
    // c[37 * stride] = CLIP(t26 - t37);
    c[37 * stride] = CLIP(vsub(t26, t37));
    // c[38 * stride] = CLIP(t25 - t38a);
    c[38 * stride] = CLIP(vsub(t25, t38a));
    // c[39 * stride] = CLIP(t24 - t39);
    c[39 * stride] = CLIP(vsub(t24, t39));
    // c[40 * stride] = CLIP(t23 - t40a);
    c[40 * stride] = CLIP(vsub(t23, t40a));
    // c[41 * stride] = CLIP(t22 - t41);
    c[41 * stride] = CLIP(vsub(t22, t41));
    // c[42 * stride] = CLIP(t21 - t42a);
    c[42 * stride] = CLIP(vsub(t21, t42a));
    // c[43 * stride] = CLIP(t20 - t43);
    c[43 * stride] = CLIP(vsub(t20, t43));
    // c[44 * stride] = CLIP(t19 - t44a);
    c[44 * stride] = CLIP(vsub(t19, t44a));
    // c[45 * stride] = CLIP(t18 - t45);
    c[45 * stride] = CLIP(vsub(t18, t45));
    // c[46 * stride] = CLIP(t17 - t46a);
    c[46 * stride] = CLIP(vsub(t17, t46a));
    // c[47 * stride] = CLIP(t16 - t47);
    c[47 * stride] = CLIP(vsub(t16, t47));
    // c[48 * stride] = CLIP(t15 - t48);
    c[48 * stride] = CLIP(vsub(t15, t48));
    // c[49 * stride] = CLIP(t14 - t49a);
    c[49 * stride] = CLIP(vsub(t14, t49a));
    // c[50 * stride] = CLIP(t13 - t50);
    c[50 * stride] = CLIP(vsub(t13, t50));
    // c[51 * stride] = CLIP(t12 - t51a);
    c[51 * stride] = CLIP(vsub(t12, t51a));
    // c[52 * stride] = CLIP(t11 - t52);
    c[52 * stride] = CLIP(vsub(t11, t52));
    // c[53 * stride] = CLIP(t10 - t53a);
    c[53 * stride] = CLIP(vsub(t10, t53a));
    // c[54 * stride] = CLIP(t9 - t54);
    c[54 * stride] = CLIP(vsub(t9, t54));
    // c[55 * stride] = CLIP(t8 - t55a);
    c[55 * stride] = CLIP(vsub(t8, t55a));
    // c[56 * stride] = CLIP(t7 - t56);
    c[56 * stride] = CLIP(vsub(t7, t56));
    // c[57 * stride] = CLIP(t6 - t57a);
    c[57 * stride] = CLIP(vsub(t6, t57a));
    // c[58 * stride] = CLIP(t5 - t58);
    c[58 * stride] = CLIP(vsub(t5, t58));
    // c[59 * stride] = CLIP(t4 - t59a);
    c[59 * stride] = CLIP(vsub(t4, t59a));
    // c[60 * stride] = CLIP(t3 - t60);
    c[60 * stride] = CLIP(vsub(t3, t60));
    // c[61 * stride] = CLIP(t2 - t61a);
    c[61 * stride] = CLIP(vsub(t2, t61a));
    // c[62 * stride] = CLIP(t1 - t62);
    c[62 * stride] = CLIP(vsub(t1, t62));
    // c[63 * stride] = CLIP(t0 - t63a);
    c[63 * stride] = CLIP(vsub(t0, t63a));
}

static void
vinv_adst4_1d_internal(const v8 *const in, const ptrdiff_t in_s,
                        const int min, const int max,
                        v8 *const out, const ptrdiff_t out_s)
{
    assert(in_s > 0 && out_s != 0);
    const v8 in0 = in[0 * in_s], in1 = in[1 * in_s];
    const v8 in2 = in[2 * in_s], in3 = in[3 * in_s];

    // out[0 * out_s] = (( 1321 * in0 + (3803 - 4096) * in2 + (2482 - 4096) * in3 + (3344 - 4096) * in1 + 2048) >> 12) + in2 + in3 + in1;
    out[0 * out_s] = vadd(vadd(vadd(vsra(vadd(vadd(vadd(vadd(vmul(in0, 1321), vmul(in2, (3803 - 4096))), vmul(in3, (2482 - 4096))), vmul(in1, (3344 - 4096))), vdup(2048)), 12), in2), in3), in1);
    // out[1 * out_s] = (((2482 - 4096) * in0 - 1321 * in2 - (3803 - 4096) * in3 + (3344 - 4096) * in1 + 2048) >> 12) + in0 - in3 + in1;
    out[1 * out_s] = vadd(vsub(vadd(vsra(vadd(vadd(vsub(vsub(vmul(in0, (2482 - 4096)), vmul(in2, 1321)), vmul(in3, (3803 - 4096))), vmul(in1, (3344 - 4096))), vdup(2048)), 12), in0), in3), in1);
    // out[2 * out_s] = (209 * (in0 - in2 + in3) + 128) >> 8;
    out[2 * out_s] = vsra(vadd(vmul(vadd(vsub(in0, in2), in3), 209), vdup(128)), 8);
    // out[3 * out_s] = (((3803 - 4096) * in0 + (2482 - 4096) * in2 - 1321 * in3 - (3344 - 4096) * in1 + 2048) >> 12) + in0 + in2 - in1;
    out[3 * out_s] = vsub(vadd(vadd(vsra(vadd(vsub(vsub(vadd(vmul(in0, (3803 - 4096)), vmul(in2, (2482 - 4096))), vmul(in3, 1321)), vmul(in1, (3344 - 4096))), vdup(2048)), 12), in0), in2), in1);
}

static void
vinv_adst8_1d_internal(const v8 *const in, const ptrdiff_t in_s,
                        const int min, const int max,
                        v8 *const out, const ptrdiff_t out_s)
{
    CLIP_SETUP;
    assert(in_s > 0 && out_s != 0);
    const v8 in0 = in[0 * in_s], in1 = in[1 * in_s];
    const v8 in2 = in[2 * in_s], in3 = in[3 * in_s];
    const v8 in4 = in[4 * in_s], in5 = in[5 * in_s];
    const v8 in6 = in[6 * in_s], in7 = in[7 * in_s];

    // const v8 t0a = (((4076 - 4096) * in7 + 401 * in0 + 2048) >> 12) + in7;
    const v8 t0a = vadd(vsra(vadd(vadd(vmul(in7, (4076 - 4096)), vmul(in0, 401)), vdup(2048)), 12), in7);
    // const v8 t1a = (( 401 * in7 - (4076 - 4096) * in0 + 2048) >> 12) - in0;
    const v8 t1a = vsub(vsra(vadd(vsub(vmul(in7, 401), vmul(in0, (4076 - 4096))), vdup(2048)), 12), in0);
    // const v8 t2a = (((3612 - 4096) * in5 + 1931 * in2 + 2048) >> 12) + in5;
    const v8 t2a = vadd(vsra(vadd(vadd(vmul(in5, (3612 - 4096)), vmul(in2, 1931)), vdup(2048)), 12), in5);
    // const v8 t3a = (( 1931 * in5 - (3612 - 4096) * in2 + 2048) >> 12) - in2;
    const v8 t3a = vsub(vsra(vadd(vsub(vmul(in5, 1931), vmul(in2, (3612 - 4096))), vdup(2048)), 12), in2);
          // v8 t4a = ( 1299 * in3 + 1583 * in4 + 1024) >> 11;
          v8 t4a = vsra(vadd(vadd(vmul(in3, 1299), vmul(in4, 1583)), vdup(1024)), 11);
          // v8 t5a = ( 1583 * in3 - 1299 * in4 + 1024) >> 11;
          v8 t5a = vsra(vadd(vsub(vmul(in3, 1583), vmul(in4, 1299)), vdup(1024)), 11);
          // v8 t6a = (( 1189 * in1 + (3920 - 4096) * in6 + 2048) >> 12) + in6;
          v8 t6a = vadd(vsra(vadd(vadd(vmul(in1, 1189), vmul(in6, (3920 - 4096))), vdup(2048)), 12), in6);
          // v8 t7a = (((3920 - 4096) * in1 - 1189 * in6 + 2048) >> 12) + in1;
          v8 t7a = vadd(vsra(vadd(vsub(vmul(in1, (3920 - 4096)), vmul(in6, 1189)), vdup(2048)), 12), in1);

    // const v8 t0 = CLIP(t0a + t4a);
    const v8 t0 = CLIP(vadd(t0a, t4a));
    // const v8 t1 = CLIP(t1a + t5a);
    const v8 t1 = CLIP(vadd(t1a, t5a));
          // v8 t2 = CLIP(t2a + t6a);
          v8 t2 = CLIP(vadd(t2a, t6a));
          // v8 t3 = CLIP(t3a + t7a);
          v8 t3 = CLIP(vadd(t3a, t7a));
    // const v8 t4 = CLIP(t0a - t4a);
    const v8 t4 = CLIP(vsub(t0a, t4a));
    // const v8 t5 = CLIP(t1a - t5a);
    const v8 t5 = CLIP(vsub(t1a, t5a));
          // v8 t6 = CLIP(t2a - t6a);
          v8 t6 = CLIP(vsub(t2a, t6a));
          // v8 t7 = CLIP(t3a - t7a);
          v8 t7 = CLIP(vsub(t3a, t7a));

    // t4a = (((3784 - 4096) * t4 + 1567 * t5 + 2048) >> 12) + t4;
    t4a = vadd(vsra(vadd(vadd(vmul(t4, (3784 - 4096)), vmul(t5, 1567)), vdup(2048)), 12), t4);
    // t5a = (( 1567 * t4 - (3784 - 4096) * t5 + 2048) >> 12) - t5;
    t5a = vsub(vsra(vadd(vsub(vmul(t4, 1567), vmul(t5, (3784 - 4096))), vdup(2048)), 12), t5);
    // t6a = (((3784 - 4096) * t7 - 1567 * t6 + 2048) >> 12) + t7;
    t6a = vadd(vsra(vadd(vsub(vmul(t7, (3784 - 4096)), vmul(t6, 1567)), vdup(2048)), 12), t7);
    // t7a = (( 1567 * t7 + (3784 - 4096) * t6 + 2048) >> 12) + t6;
    t7a = vadd(vsra(vadd(vadd(vmul(t7, 1567), vmul(t6, (3784 - 4096))), vdup(2048)), 12), t6);

    // out[0 * out_s] = CLIP(t0 + t2 );
    out[0 * out_s] = CLIP(vadd(t0, t2));
    // out[7 * out_s] = -CLIP(t1 + t3 );
    out[7 * out_s] = vneg(CLIP(vadd(t1, t3)));
    // t2 = CLIP(t0 - t2 );
    t2 = CLIP(vsub(t0, t2));
    // t3 = CLIP(t1 - t3 );
    t3 = CLIP(vsub(t1, t3));
    // out[1 * out_s] = -CLIP(t4a + t6a);
    out[1 * out_s] = vneg(CLIP(vadd(t4a, t6a)));
    // out[6 * out_s] = CLIP(t5a + t7a);
    out[6 * out_s] = CLIP(vadd(t5a, t7a));
    // t6 = CLIP(t4a - t6a);
    t6 = CLIP(vsub(t4a, t6a));
    // t7 = CLIP(t5a - t7a);
    t7 = CLIP(vsub(t5a, t7a));

    // out[3 * out_s] = -(((t2 + t3) * 181 + 128) >> 8);
    out[3 * out_s] = vneg(vsra(vadd(vmul(vadd(t2, t3), 181), vdup(128)), 8));
    // out[4 * out_s] = ((t2 - t3) * 181 + 128) >> 8;
    out[4 * out_s] = vsra(vadd(vmul(vsub(t2, t3), 181), vdup(128)), 8);
    // out[2 * out_s] = ((t6 + t7) * 181 + 128) >> 8;
    out[2 * out_s] = vsra(vadd(vmul(vadd(t6, t7), 181), vdup(128)), 8);
    // out[5 * out_s] = -(((t6 - t7) * 181 + 128) >> 8);
    out[5 * out_s] = vneg(vsra(vadd(vmul(vsub(t6, t7), 181), vdup(128)), 8));
}

static void
vinv_adst16_1d_internal(const v8 *const in, const ptrdiff_t in_s,
                         const int min, const int max,
                         v8 *const out, const ptrdiff_t out_s)
{
    CLIP_SETUP;
    assert(in_s > 0 && out_s != 0);
    // const v8 in0 = in[ 0 * in_s], in1 = in[ 1 * in_s];
    const v8 in0 = in[0 * in_s], in1 = in[1 * in_s];
    // const v8 in2 = in[ 2 * in_s], in3 = in[ 3 * in_s];
    const v8 in2 = in[2 * in_s], in3 = in[3 * in_s];
    // const v8 in4 = in[ 4 * in_s], in5 = in[ 5 * in_s];
    const v8 in4 = in[4 * in_s], in5 = in[5 * in_s];
    // const v8 in6 = in[ 6 * in_s], in7 = in[ 7 * in_s];
    const v8 in6 = in[6 * in_s], in7 = in[7 * in_s];
    // const v8 in8 = in[ 8 * in_s], in9 = in[ 9 * in_s];
    const v8 in8 = in[8 * in_s], in9 = in[9 * in_s];
    const v8 in10 = in[10 * in_s], in11 = in[11 * in_s];
    const v8 in12 = in[12 * in_s], in13 = in[13 * in_s];
    const v8 in14 = in[14 * in_s], in15 = in[15 * in_s];

    // v8 t0 = ((in15 * (4091 - 4096) + in0 * 201 + 2048) >> 12) + in15;
    v8 t0 = vadd(vsra(vadd(vadd(vmul(in15, (4091 - 4096)), vmul(in0, 201)), vdup(2048)), 12), in15);
    // v8 t1 = ((in15 * 201 - in0 * (4091 - 4096) + 2048) >> 12) - in0;
    v8 t1 = vsub(vsra(vadd(vsub(vmul(in15, 201), vmul(in0, (4091 - 4096))), vdup(2048)), 12), in0);
    // v8 t2 = ((in13 * (3973 - 4096) + in2 * 995 + 2048) >> 12) + in13;
    v8 t2 = vadd(vsra(vadd(vadd(vmul(in13, (3973 - 4096)), vmul(in2, 995)), vdup(2048)), 12), in13);
    // v8 t3 = ((in13 * 995 - in2 * (3973 - 4096) + 2048) >> 12) - in2;
    v8 t3 = vsub(vsra(vadd(vsub(vmul(in13, 995), vmul(in2, (3973 - 4096))), vdup(2048)), 12), in2);
    // v8 t4 = ((in11 * (3703 - 4096) + in4 * 1751 + 2048) >> 12) + in11;
    v8 t4 = vadd(vsra(vadd(vadd(vmul(in11, (3703 - 4096)), vmul(in4, 1751)), vdup(2048)), 12), in11);
    // v8 t5 = ((in11 * 1751 - in4 * (3703 - 4096) + 2048) >> 12) - in4;
    v8 t5 = vsub(vsra(vadd(vsub(vmul(in11, 1751), vmul(in4, (3703 - 4096))), vdup(2048)), 12), in4);
    // v8 t6 = (in9 * 1645 + in6 * 1220 + 1024) >> 11;
    v8 t6 = vsra(vadd(vadd(vmul(in9, 1645), vmul(in6, 1220)), vdup(1024)), 11);
    // v8 t7 = (in9 * 1220 - in6 * 1645 + 1024) >> 11;
    v8 t7 = vsra(vadd(vsub(vmul(in9, 1220), vmul(in6, 1645)), vdup(1024)), 11);
    // v8 t8 = ((in7 * 2751 + in8 * (3035 - 4096) + 2048) >> 12) + in8;
    v8 t8 = vadd(vsra(vadd(vadd(vmul(in7, 2751), vmul(in8, (3035 - 4096))), vdup(2048)), 12), in8);
    // v8 t9 = ((in7 * (3035 - 4096) - in8 * 2751 + 2048) >> 12) + in7;
    v8 t9 = vadd(vsra(vadd(vsub(vmul(in7, (3035 - 4096)), vmul(in8, 2751)), vdup(2048)), 12), in7);
    // v8 t10 = ((in5 * 2106 + in10 * (3513 - 4096) + 2048) >> 12) + in10;
    v8 t10 = vadd(vsra(vadd(vadd(vmul(in5, 2106), vmul(in10, (3513 - 4096))), vdup(2048)), 12), in10);
    // v8 t11 = ((in5 * (3513 - 4096) - in10 * 2106 + 2048) >> 12) + in5;
    v8 t11 = vadd(vsra(vadd(vsub(vmul(in5, (3513 - 4096)), vmul(in10, 2106)), vdup(2048)), 12), in5);
    // v8 t12 = ((in3 * 1380 + in12 * (3857 - 4096) + 2048) >> 12) + in12;
    v8 t12 = vadd(vsra(vadd(vadd(vmul(in3, 1380), vmul(in12, (3857 - 4096))), vdup(2048)), 12), in12);
    // v8 t13 = ((in3 * (3857 - 4096) - in12 * 1380 + 2048) >> 12) + in3;
    v8 t13 = vadd(vsra(vadd(vsub(vmul(in3, (3857 - 4096)), vmul(in12, 1380)), vdup(2048)), 12), in3);
    // v8 t14 = ((in1 * 601 + in14 * (4052 - 4096) + 2048) >> 12) + in14;
    v8 t14 = vadd(vsra(vadd(vadd(vmul(in1, 601), vmul(in14, (4052 - 4096))), vdup(2048)), 12), in14);
    // v8 t15 = ((in1 * (4052 - 4096) - in14 * 601 + 2048) >> 12) + in1;
    v8 t15 = vadd(vsra(vadd(vsub(vmul(in1, (4052 - 4096)), vmul(in14, 601)), vdup(2048)), 12), in1);

    // v8 t0a = CLIP(t0 + t8 );
    v8 t0a = CLIP(vadd(t0, t8));
    // v8 t1a = CLIP(t1 + t9 );
    v8 t1a = CLIP(vadd(t1, t9));
    // v8 t2a = CLIP(t2 + t10);
    v8 t2a = CLIP(vadd(t2, t10));
    // v8 t3a = CLIP(t3 + t11);
    v8 t3a = CLIP(vadd(t3, t11));
    // v8 t4a = CLIP(t4 + t12);
    v8 t4a = CLIP(vadd(t4, t12));
    // v8 t5a = CLIP(t5 + t13);
    v8 t5a = CLIP(vadd(t5, t13));
    // v8 t6a = CLIP(t6 + t14);
    v8 t6a = CLIP(vadd(t6, t14));
    // v8 t7a = CLIP(t7 + t15);
    v8 t7a = CLIP(vadd(t7, t15));
    // v8 t8a = CLIP(t0 - t8 );
    v8 t8a = CLIP(vsub(t0, t8));
    // v8 t9a = CLIP(t1 - t9 );
    v8 t9a = CLIP(vsub(t1, t9));
    // v8 t10a = CLIP(t2 - t10);
    v8 t10a = CLIP(vsub(t2, t10));
    // v8 t11a = CLIP(t3 - t11);
    v8 t11a = CLIP(vsub(t3, t11));
    // v8 t12a = CLIP(t4 - t12);
    v8 t12a = CLIP(vsub(t4, t12));
    // v8 t13a = CLIP(t5 - t13);
    v8 t13a = CLIP(vsub(t5, t13));
    // v8 t14a = CLIP(t6 - t14);
    v8 t14a = CLIP(vsub(t6, t14));
    // v8 t15a = CLIP(t7 - t15);
    v8 t15a = CLIP(vsub(t7, t15));

    // t8 = ((t8a * (4017 - 4096) + t9a * 799 + 2048) >> 12) + t8a;
    t8 = vadd(vsra(vadd(vadd(vmul(t8a, (4017 - 4096)), vmul(t9a, 799)), vdup(2048)), 12), t8a);
    // t9 = ((t8a * 799 - t9a * (4017 - 4096) + 2048) >> 12) - t9a;
    t9 = vsub(vsra(vadd(vsub(vmul(t8a, 799), vmul(t9a, (4017 - 4096))), vdup(2048)), 12), t9a);
    // t10 = ((t10a * 2276 + t11a * (3406 - 4096) + 2048) >> 12) + t11a;
    t10 = vadd(vsra(vadd(vadd(vmul(t10a, 2276), vmul(t11a, (3406 - 4096))), vdup(2048)), 12), t11a);
    // t11 = ((t10a * (3406 - 4096) - t11a * 2276 + 2048) >> 12) + t10a;
    t11 = vadd(vsra(vadd(vsub(vmul(t10a, (3406 - 4096)), vmul(t11a, 2276)), vdup(2048)), 12), t10a);
    // t12 = ((t13a * (4017 - 4096) - t12a * 799 + 2048) >> 12) + t13a;
    t12 = vadd(vsra(vadd(vsub(vmul(t13a, (4017 - 4096)), vmul(t12a, 799)), vdup(2048)), 12), t13a);
    // t13 = ((t13a * 799 + t12a * (4017 - 4096) + 2048) >> 12) + t12a;
    t13 = vadd(vsra(vadd(vadd(vmul(t13a, 799), vmul(t12a, (4017 - 4096))), vdup(2048)), 12), t12a);
    // t14 = ((t15a * 2276 - t14a * (3406 - 4096) + 2048) >> 12) - t14a;
    t14 = vsub(vsra(vadd(vsub(vmul(t15a, 2276), vmul(t14a, (3406 - 4096))), vdup(2048)), 12), t14a);
    // t15 = ((t15a * (3406 - 4096) + t14a * 2276 + 2048) >> 12) + t15a;
    t15 = vadd(vsra(vadd(vadd(vmul(t15a, (3406 - 4096)), vmul(t14a, 2276)), vdup(2048)), 12), t15a);

    // t0 = CLIP(t0a + t4a);
    t0 = CLIP(vadd(t0a, t4a));
    // t1 = CLIP(t1a + t5a);
    t1 = CLIP(vadd(t1a, t5a));
    // t2 = CLIP(t2a + t6a);
    t2 = CLIP(vadd(t2a, t6a));
    // t3 = CLIP(t3a + t7a);
    t3 = CLIP(vadd(t3a, t7a));
    // t4 = CLIP(t0a - t4a);
    t4 = CLIP(vsub(t0a, t4a));
    // t5 = CLIP(t1a - t5a);
    t5 = CLIP(vsub(t1a, t5a));
    // t6 = CLIP(t2a - t6a);
    t6 = CLIP(vsub(t2a, t6a));
    // t7 = CLIP(t3a - t7a);
    t7 = CLIP(vsub(t3a, t7a));
    // t8a = CLIP(t8 + t12);
    t8a = CLIP(vadd(t8, t12));
    // t9a = CLIP(t9 + t13);
    t9a = CLIP(vadd(t9, t13));
    // t10a = CLIP(t10 + t14);
    t10a = CLIP(vadd(t10, t14));
    // t11a = CLIP(t11 + t15);
    t11a = CLIP(vadd(t11, t15));
    // t12a = CLIP(t8 - t12);
    t12a = CLIP(vsub(t8, t12));
    // t13a = CLIP(t9 - t13);
    t13a = CLIP(vsub(t9, t13));
    // t14a = CLIP(t10 - t14);
    t14a = CLIP(vsub(t10, t14));
    // t15a = CLIP(t11 - t15);
    t15a = CLIP(vsub(t11, t15));

    // t4a = ((t4 * (3784 - 4096) + t5 * 1567 + 2048) >> 12) + t4;
    t4a = vadd(vsra(vadd(vadd(vmul(t4, (3784 - 4096)), vmul(t5, 1567)), vdup(2048)), 12), t4);
    // t5a = ((t4 * 1567 - t5 * (3784 - 4096) + 2048) >> 12) - t5;
    t5a = vsub(vsra(vadd(vsub(vmul(t4, 1567), vmul(t5, (3784 - 4096))), vdup(2048)), 12), t5);
    // t6a = ((t7 * (3784 - 4096) - t6 * 1567 + 2048) >> 12) + t7;
    t6a = vadd(vsra(vadd(vsub(vmul(t7, (3784 - 4096)), vmul(t6, 1567)), vdup(2048)), 12), t7);
    // t7a = ((t7 * 1567 + t6 * (3784 - 4096) + 2048) >> 12) + t6;
    t7a = vadd(vsra(vadd(vadd(vmul(t7, 1567), vmul(t6, (3784 - 4096))), vdup(2048)), 12), t6);
    // t12 = ((t12a * (3784 - 4096) + t13a * 1567 + 2048) >> 12) + t12a;
    t12 = vadd(vsra(vadd(vadd(vmul(t12a, (3784 - 4096)), vmul(t13a, 1567)), vdup(2048)), 12), t12a);
    // t13 = ((t12a * 1567 - t13a * (3784 - 4096) + 2048) >> 12) - t13a;
    t13 = vsub(vsra(vadd(vsub(vmul(t12a, 1567), vmul(t13a, (3784 - 4096))), vdup(2048)), 12), t13a);
    // t14 = ((t15a * (3784 - 4096) - t14a * 1567 + 2048) >> 12) + t15a;
    t14 = vadd(vsra(vadd(vsub(vmul(t15a, (3784 - 4096)), vmul(t14a, 1567)), vdup(2048)), 12), t15a);
    // t15 = ((t15a * 1567 + t14a * (3784 - 4096) + 2048) >> 12) + t14a;
    t15 = vadd(vsra(vadd(vadd(vmul(t15a, 1567), vmul(t14a, (3784 - 4096))), vdup(2048)), 12), t14a);

    // out[ 0 * out_s] = CLIP(t0 + t2 );
    out[0 * out_s] = CLIP(vadd(t0, t2));
    // out[15 * out_s] = -CLIP(t1 + t3 );
    out[15 * out_s] = vneg(CLIP(vadd(t1, t3)));
    // t2a = CLIP(t0 - t2 );
    t2a = CLIP(vsub(t0, t2));
    // t3a = CLIP(t1 - t3 );
    t3a = CLIP(vsub(t1, t3));
    // out[ 3 * out_s] = -CLIP(t4a + t6a );
    out[3 * out_s] = vneg(CLIP(vadd(t4a, t6a)));
    // out[12 * out_s] = CLIP(t5a + t7a );
    out[12 * out_s] = CLIP(vadd(t5a, t7a));
    // t6 = CLIP(t4a - t6a );
    t6 = CLIP(vsub(t4a, t6a));
    // t7 = CLIP(t5a - t7a );
    t7 = CLIP(vsub(t5a, t7a));
    // out[ 1 * out_s] = -CLIP(t8a + t10a);
    out[1 * out_s] = vneg(CLIP(vadd(t8a, t10a)));
    // out[14 * out_s] = CLIP(t9a + t11a);
    out[14 * out_s] = CLIP(vadd(t9a, t11a));
    // t10 = CLIP(t8a - t10a);
    t10 = CLIP(vsub(t8a, t10a));
    // t11 = CLIP(t9a - t11a);
    t11 = CLIP(vsub(t9a, t11a));
    // out[ 2 * out_s] = CLIP(t12 + t14 );
    out[2 * out_s] = CLIP(vadd(t12, t14));
    // out[13 * out_s] = -CLIP(t13 + t15 );
    out[13 * out_s] = vneg(CLIP(vadd(t13, t15)));
    // t14a = CLIP(t12 - t14 );
    t14a = CLIP(vsub(t12, t14));
    // t15a = CLIP(t13 - t15 );
    t15a = CLIP(vsub(t13, t15));

    // out[ 7 * out_s] = -(((t2a + t3a) * 181 + 128) >> 8);
    out[7 * out_s] = vneg(vsra(vadd(vmul(vadd(t2a, t3a), 181), vdup(128)), 8));
    // out[ 8 * out_s] = ((t2a - t3a) * 181 + 128) >> 8;
    out[8 * out_s] = vsra(vadd(vmul(vsub(t2a, t3a), 181), vdup(128)), 8);
    // out[ 4 * out_s] = ((t6 + t7) * 181 + 128) >> 8;
    out[4 * out_s] = vsra(vadd(vmul(vadd(t6, t7), 181), vdup(128)), 8);
    // out[11 * out_s] = -(((t6 - t7) * 181 + 128) >> 8);
    out[11 * out_s] = vneg(vsra(vadd(vmul(vsub(t6, t7), 181), vdup(128)), 8));
    // out[ 6 * out_s] = ((t10 + t11) * 181 + 128) >> 8;
    out[6 * out_s] = vsra(vadd(vmul(vadd(t10, t11), 181), vdup(128)), 8);
    // out[ 9 * out_s] = -(((t10 - t11) * 181 + 128) >> 8);
    out[9 * out_s] = vneg(vsra(vadd(vmul(vsub(t10, t11), 181), vdup(128)), 8));
    // out[ 5 * out_s] = -(((t14a + t15a) * 181 + 128) >> 8);
    out[5 * out_s] = vneg(vsra(vadd(vmul(vadd(t14a, t15a), 181), vdup(128)), 8));
    // out[10 * out_s] = ((t14a - t15a) * 181 + 128) >> 8;
    out[10 * out_s] = vsra(vadd(vmul(vsub(t14a, t15a), 181), vdup(128)), 8);
}

#define vinv_adst_1d(sz) \
static void vinv_adst##sz##_1d(v8 *const c, const ptrdiff_t stride, \
                                const int min, const int max) \
{ \
    vinv_adst##sz##_1d_internal(c, stride, min, max, c, stride); \
} \
static void vinv_flipadst##sz##_1d(v8 *const c, const ptrdiff_t stride, \
                                          const int min, const int max) \
{ \
    vinv_adst##sz##_1d_internal(c, stride, min, max, \
                                 &c[(sz - 1) * stride], -stride); \
}

vinv_adst_1d( 4)
vinv_adst_1d( 8)
vinv_adst_1d(16)

#undef vinv_adst_1d

static void vinv_identity4_1d(v8 *const c, const ptrdiff_t stride,
                               const int min, const int max)
{
    assert(stride > 0);
    for (int i = 0; i < 4; i++) {
        const v8 in = c[stride * i];
        // c[stride * i] = in + ((in * 1697 + 2048) >> 12);
        c[stride * i] = vadd(in, vsra(vadd(vmul(in, 1697), vdup(2048)), 12));
    }
}

static void vinv_identity8_1d(v8 *const c, const ptrdiff_t stride,
                               const int min, const int max)
{
    assert(stride > 0);
    for (int i = 0; i < 8; i++)
        // c[stride * i] *= 2;
        c[stride * i] = vmul(c[stride * i], 2);
}

static void vinv_identity16_1d(v8 *const c, const ptrdiff_t stride,
                                const int min, const int max)
{
    assert(stride > 0);
    for (int i = 0; i < 16; i++) {
        const v8 in = c[stride * i];
        // c[stride * i] = 2 * in + ((in * 1697 + 1024) >> 11);
        c[stride * i] = vadd(vmul(in, 2), vsra(vadd(vmul(in, 1697), vdup(1024)), 11));
    }
}

static void vinv_identity32_1d(v8 *const c, const ptrdiff_t stride,
                                const int min, const int max)
{
    assert(stride > 0);
    for (int i = 0; i < 32; i++)
        // c[stride * i] *= 4;
        c[stride * i] = vmul(c[stride * i], 4);
}

#undef CLIP

static const vitx_1d_fn vtx1d_fns[N_TX_SIZES][N_TX_1D_TYPES] = {
    [TX_4X4] = {
        [DCT] = vinv_dct4_1d,
        [ADST] = vinv_adst4_1d,
        [FLIPADST] = vinv_flipadst4_1d,
        [IDENTITY] = vinv_identity4_1d,
    }, [TX_8X8] = {
        [DCT] = vinv_dct8_1d,
        [ADST] = vinv_adst8_1d,
        [FLIPADST] = vinv_flipadst8_1d,
        [IDENTITY] = vinv_identity8_1d,
    }, [TX_16X16] = {
        [DCT] = vinv_dct16_1d,
        [ADST] = vinv_adst16_1d,
        [FLIPADST] = vinv_flipadst16_1d,
        [IDENTITY] = vinv_identity16_1d,
    }, [TX_32X32] = {
        [DCT] = vinv_dct32_1d,
        [IDENTITY] = vinv_identity32_1d,
    }, [TX_64X64] = {
        [DCT] = vinv_dct64_1d,
    },
};
