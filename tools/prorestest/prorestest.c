// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// prorestest.c - src/prores.c as a DLL for tests/prores_check.py: a frame's header, and its decoded planes, each
// block's quantized coefficients and each slice's quantization index. build.bat builds it (build/prorestest.dll),
// with -DPRORES_TEST.
#include "../../src/prores.h"

static ProresDecoder *dec;
static int threads = 1;

__declspec(dllexport) void prt_threads(int n) // before the first decode
{
    threads = n;
}

// v: version, encoder, width, height, chroma, interlace, alpha, aspect, rate, primaries, transfer, matrix,
// mb_width, mb_rows[0], mb_rows[1], lines, start
__declspec(dllexport) int prt_info(const uint8_t *data, size_t size, int *v)
{
    ProresInfo in;
    if (!prores_frame_info(data, size, &in))
        return 0;
    int a[] = { in.version, (int)in.encoder, in.width, in.height, in.chroma, in.interlace, in.alpha, in.aspect,
                in.rate, in.primaries, in.transfer, in.matrix, in.mb_width, in.mb_rows[0], in.mb_rows[1], in.lines,
                (int)in.start };
    for (size_t i = 0; i < sizeof(a) / sizeof(a[0]); i++)
        v[i] = a[i];
    return 1;
}

// planes as ProresPlanes says (any may be NULL), strides in samples; coef and qindex NULL or big enough. Returns
// prores_decode's.
__declspec(dllexport) int prt_decode(const uint8_t *data, size_t size, int depth, uint16_t *p0, uint16_t *p1,
                                     uint16_t *p2, uint16_t *p3, const int *strides, int32_t *coef, uint8_t *qindex)
{
    ProresInfo in;
    if (!prores_frame_info(data, size, &in))
        return -2;
    if (!dec && !(dec = prores_create(threads)))
        return -3;
    ProresPlanes out = { { p0, p1, p2, p3 }, { strides[0], strides[1], strides[2], strides[3] }, depth };
    prores_test_coef = coef;
    prores_test_qindex = qindex;
    int r = prores_decode(dec, &in, data, size, &out);
    prores_test_coef = NULL;
    prores_test_qindex = NULL;
    return r;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
