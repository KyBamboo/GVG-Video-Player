// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// h263test.c - build\h263test.dll: GVG's H.263 decoder (src/h263.c) as a DLL, for tests/h263_check.py to run on the
// same packets it gives its own encoder's model and Windows' decoder.
#include "../src/h263.h"

// Decodes `count` packets (sorenson: Flash Video's flavour): frames as I420 to out (the picture's size), info[0]
// frames with damage, info[1] the width, info[2] the height, info[3] the modes seen. Returns the frames written, -1
// if a picture was refused (out then holds the reason as text).
__declspec(dllexport) int ht_decode(int sorenson, const uint8_t *data, const int32_t *sizes, int count, uint8_t *out,
                                    size_t cap, int32_t *info)
{
    H263Decoder *d = h263_create(sorenson ? H263_SORENSON : H263_PLAIN);
    if (!d)
        return -1;
    size_t at = 0, used = 0;
    int frames = 0, damaged = 0;
    for (int i = 0; i < count; i++) {
        h263_decode(d, data + at, (size_t)sizes[i], i);
        at += (size_t)sizes[i];
        if (h263_unsupported(d)) {
            rt_strcpy((char *)out, cap, h263_unsupported(d));
            h263_destroy(d);
            return -1;
        }
        H263Picture p;
        while (h263_output(d, &p)) {
            damaged += p.damaged;
            for (int c = 0; c < 3; c++) {
                int pw = c ? (p.width + 1) / 2 : p.width, ph = c ? (p.height + 1) / 2 : p.height;
                for (int y = 0; y < ph && used + (size_t)pw <= cap; y++) {
                    memcpy(out + used, p.plane[c] + (size_t)y * p.stride[c], (size_t)pw);
                    used += (size_t)pw;
                }
            }
            frames++;
        }
    }
    info[0] = damaged;
    info[1] = h263_info(d)->width;
    info[2] = h263_info(d)->height;
    info[3] = (int32_t)h263_info(d)->modes;
    h263_destroy(d);
    return frames;
}

extern bool h263_sorenson_long_vectors;

// Sorenson H.263 read with Annex D.2's longer vector range (on) or the baseline's (off, as h263.c does): an experiment
__declspec(dllexport) void ht_sorenson_long(int on)
{
    h263_sorenson_long_vectors = on != 0;
}

// The inverse DCT's cosines as h263.c computes them ([x][u]: C(u) / 2 cos((2x + 1) u pi / 16)), so that a model can
// do the same sums in the same order and come out exactly as the decoder does.
__declspec(dllexport) void ht_cosines(double *out)
{
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            out[x * 8 + u] = (u ? 1.0 : rt_sqrt(0.5)) / 2 * rt_cos((2 * x + 1) * u * RT_PI / 16);
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
