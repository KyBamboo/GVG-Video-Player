// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// picsubtest.c - build\picsubtest.dll: our picture subtitle decoders (src\picsub.c) for tools\picsubtest\fuzz.py,
// which feeds them damaged units and display sets. Built by build.bat, loaded with ctypes.
#include "../../src/picsub.h"

// A DVD subpicture unit: its picture's place and size into info (x, y, w, h, start ms, stop ms or -1, forced), and
// the sum of its pixels (a check that they were all written). 1 shown, 0 not.
__declspec(dllexport) int pt_spu(const uint8_t *d, int n, const char *setup, int setup_len, int64_t *info)
{
    SpuSetup s;
    memset(&s, 0, sizeof(s));
    spu_setup_parse(&s, setup, (size_t)setup_len);
    SubImage img;
    int64_t start, stop;
    bool forced;
    if (!spu_decode(&s, d, (uint32_t)n, &img, &start, &stop, &forced))
        return 0;
    uint64_t sum = 0;
    for (int i = 0; i < img.w * img.h; i++)
        sum += img.pixels[i];
    int64_t v[8] = { img.x, img.y, img.w, img.h, start / HNS_PER_MS, stop < 0 ? -1 : stop / HNS_PER_MS, forced, (int64_t)sum };
    memcpy(info, v, sizeof(v));
    subimage_free(&img);
    return 1;
}

// A .sup's segments ("PG", PTS, DTS, segment) one after another: how many pictures they showed and cleared, and
// the pixels' sum.
__declspec(dllexport) int pt_sup(const uint8_t *d, int n, int64_t *info)
{
    Pgs *p = pgs_create();
    if (!p)
        return -1;
    int64_t shows = 0, clears = 0, sum = 0;
    for (int at = 0; at + 13 <= n && d[at] == 'P' && d[at + 1] == 'G';) {
        int len = d[at + 11] << 8 | d[at + 12];
        if (len > n - at - 13)
            len = n - at - 13; // (cut short: what's there)
        SubImage img;
        int cw, ch;
        int64_t when;
        int r = pgs_segment(p, d[at + 10], d + at + 13, (uint32_t)len, 0, &img, &cw, &ch, &when);
        if (r == PGS_SHOW) {
            shows++;
            for (int i = 0; i < img.w * img.h; i++)
                sum += img.pixels[i];
            subimage_free(&img);
        } else if (r == PGS_CLEAR) {
            clears++;
        }
        at += 13 + len;
    }
    pgs_destroy(p);
    info[0] = shows, info[1] = clears, info[2] = sum;
    return 1;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h, (void)reason, (void)reserved;
    return TRUE;
}
