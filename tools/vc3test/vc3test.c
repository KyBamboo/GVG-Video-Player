// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc3test.c - src/vc3.c as a DLL for tests/vc3_conformance.py: a frame's header, and its decoded planes and the
// coefficients its blocks' inverse transforms take (the SMPTE reference decoder's diagnostic output's form).
// build.bat builds it (build/vc3test.dll), with -DVC3_TEST.
#include "../../src/vc3.h"

static Vc3Decoder *dec;
static int threads = 1;

__declspec(dllexport) void vc3t_threads(int n) // before the first decode
{
    threads = n;
}

// v: cid, hvn, width, height, mb_width, mb_rows, chroma, bits, rgb, alpha, rle_alpha, interlaced, fields,
// clv, par_num, par_den, second
__declspec(dllexport) int vc3t_info(const uint8_t *data, size_t size, int *v)
{
    Vc3Info in;
    if (!vc3_frame_info(data, size, &in))
        return 0;
    int a[] = { (int)in.cid, in.hvn, in.width, in.height, in.mb_width, in.mb_rows, in.chroma, in.bits, in.rgb,
                in.alpha, in.rle_alpha, in.interlaced, in.fields, in.clv, (int)in.par_num, (int)in.par_den,
                (int)in.second };
    for (size_t i = 0; i < sizeof(a) / sizeof(a[0]); i++)
        v[i] = a[i];
    return 1;
}

// The same, with each macroblock's ACF flag to acf (if not NULL), and noacf: leave ACF macroblocks as Y, Cb, Cr
__declspec(dllexport) int vc3t_decode_acf(const uint8_t *data, size_t size, int depth, uint16_t *p0, uint16_t *p1,
                                          uint16_t *p2, uint16_t *p3, const int *strides, int16_t *dct, uint8_t *acf,
                                          int noacf)
{
    Vc3Info in;
    if (!vc3_frame_info(data, size, &in))
        return -2;
    if (!dec && !(dec = vc3_create(threads)))
        return -3;
    Vc3Planes out = { { p0, p1, p2, p3 }, { strides[0], strides[1], strides[2], strides[3] }, depth };
    vc3_test_dct = dct;
    vc3_test_acf = acf;
    vc3_test_noacf = noacf;
    int r = vc3_decode(dec, &in, data, size, &out);
    vc3_test_dct = NULL;
    vc3_test_acf = NULL;
    vc3_test_noacf = 0;
    return r;
}

// planes as Vc3Planes says (alpha may be NULL), strides in samples; dct NULL or big enough. Returns vc3_decode's.
__declspec(dllexport) int vc3t_decode(const uint8_t *data, size_t size, int depth, uint16_t *p0, uint16_t *p1,
                                      uint16_t *p2, uint16_t *p3, const int *strides, int16_t *dct)
{
    return vc3t_decode_acf(data, size, depth, p0, p1, p2, p3, strides, dct, NULL, 0);
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
