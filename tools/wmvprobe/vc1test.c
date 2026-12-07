// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vc1test.c - build\vc1test.dll: GVG's VC-1 decoder (src/vc1.c) as a DLL, for the scripts in tools\wmvprobe to run on
// the same access units they give Windows' decoder (wmvoracle.dll).
#include "../../src/vc1.h"

// Decodes `count` access units: frames as I420 to out (cropped to the frame size), info[0] frames with damage. Returns
// the frames written, -1 if the private data is refused.
__declspec(dllexport) int vt_decode(uint32_t fourcc, int w, int h, const uint8_t *priv, int priv_len, const uint8_t *data,
                                    const int32_t *sizes, int count, uint8_t *out, size_t cap, int32_t *info)
{
    Vc1Decoder *d = vc1_create(fourcc, w, h, priv, (size_t)priv_len);
    if (!d)
        return -1;
    size_t at = 0, used = 0;
    int frames = 0, damaged = 0;
    for (int i = 0; i <= count; i++) {
        if (i < count) {
            vc1_decode(d, data + at, (size_t)sizes[i], i);
            at += (size_t)sizes[i];
        }
        Vc1Picture p;
        while (vc1_output(d, &p, i == count)) {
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
    vc1_destroy(d);
    info[0] = damaged;
    return frames;
}

#ifdef VC1_PROBES
extern int vc1_probe_frame, vc1_probe_at, vc1_probe_rnd, vc1_probe_mode, vc1_probe_pq, vc1_probe_tt;
extern int16_t vc1_probe_data[];

extern int vc1_probe_lf_pq, vc1_ib_other, vc1_ib_kept, vc1_field_scan;
extern int vc1_bfield_hybrid, vc1_bfield_dscale;

// (switches of vc1.c's measured rules, for trying the others again: see their comments there)
__declspec(dllexport) void vt_field_scan(int v)
{
    vc1_field_scan = v;
}

__declspec(dllexport) void vt_bfield_dscale(int v)
{
    vc1_bfield_dscale = v;
}

__declspec(dllexport) void vt_bfield_hybrid(int v)
{
    vc1_bfield_hybrid = v;
}

__declspec(dllexport) void vt_ib_kept(int v)
{
    vc1_ib_kept = v;
}

__declspec(dllexport) void vt_ib_other(int v)
{
    vc1_ib_other = v;
}

__declspec(dllexport) void vt_lf_pq(int pq)
{
    vc1_probe_lf_pq = pq;
}

// Chooses the frame the next vt_decode reports on; afterwards vt_probe_data gives the macroblocks and info the rest.
__declspec(dllexport) void vt_probe(int frame)
{
    vc1_probe_frame = frame;
    vc1_probe_at = 0;
}

__declspec(dllexport) const int16_t *vt_probe_data(int32_t *info)
{
    info[0] = vc1_probe_rnd;
    info[1] = vc1_probe_mode;
    info[2] = vc1_probe_pq;
    info[3] = vc1_probe_tt;
    return vc1_probe_data;
}
#endif

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
