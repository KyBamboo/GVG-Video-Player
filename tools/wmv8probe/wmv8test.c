// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmv8test.c - build\wmv8test.dll: GVG's WMV 7 and 8 decoder (src/wmv8.c) as a DLL, for the scripts in
// tools\wmv8probe to run on the same access units they give Windows' decoder (wmvoracle.dll).
#include "../../src/wmv8.h"

// Decodes `count` access units: pictures as I420 to out (cropped to the frame size), info[0] pictures with damage,
// info[1] units wmv8_decode refused (below 0). Returns the pictures written, -1 if the stream is refused.
__declspec(dllexport) int w8_decode(uint32_t fourcc, int w, int h, const uint8_t *priv, int priv_len, const uint8_t *data,
                                    const int32_t *sizes, int count, uint8_t *out, size_t cap, int32_t *info)
{
    Wmv8Decoder *d = wmv8_create(fourcc, w, h, priv, (size_t)priv_len);
    if (!d)
        return -1;
    size_t at = 0, used = 0;
    int frames = 0, damaged = 0, skipped = 0;
    for (int i = 0; i < count; i++) {
        if (wmv8_decode(d, data + at, (size_t)sizes[i], i) < 0)
            skipped++;
        at += (size_t)sizes[i];
        Wmv8Picture p;
        while (wmv8_output(d, &p)) {
            damaged += p.damaged;
            for (int c = 0; c < 3; c++) {
                int pw = c ? (w + 1) / 2 : w, ph = c ? (h + 1) / 2 : h;
                for (int y = 0; y < ph && used + (size_t)pw <= cap; y++) {
                    memcpy(out + used, p.plane[c] + (size_t)y * p.stride[c], (size_t)pw);
                    used += (size_t)pw;
                }
            }
            frames++;
        }
    }
    wmv8_destroy(d);
    info[0] = damaged;
    info[1] = skipped;
    return frames;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
