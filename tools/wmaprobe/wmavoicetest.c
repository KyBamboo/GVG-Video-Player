// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmavoicetest.c - build\wmavoicetest.dll: GVG's WMA Voice decoder
// (src\wmavoice.c, built with WMAVOICE_PROBES) for the scripts in
// tools\wmaprobe, to check it against Windows' decoder on the same packets
// and to fit its tables. Built by build.bat, loaded with ctypes
// (wmavoicelib.py).
#include "../../src/wmavoice.h"

extern bool wmavoice_probe_raw;
extern int wmavoice_probe_sf[1 << 14], wmavoice_probe_sf_n;
extern float wmavoice_probe_units[1 << 16];
extern int wmavoice_probe_units_n;
float *wmavoice_probe_table(int which, int *count);

// 1: output the synthesis, before the postfilter.
__declspec(dllexport) void wvt_raw(int on)
{
    wmavoice_probe_raw = on;
}

// Sets entry i of measured table `which` (see wmavoice_probe_table) and
// returns its old value; i < 0 just returns the table's size.
__declspec(dllexport) double wvt_table(int which, int i, double value)
{
    int n;
    float *t = wmavoice_probe_table(which, &n);
    if (!t)
        return -1;
    if (i < 0)
        return n;
    if (i >= n)
        return 0;
    double old = t[i];
    t[i] = (float)value;
    return old;
}

// Per superframe of the last decode: start bit, end bit (in the reassembled
// stream), the three frame types.
__declspec(dllexport) int wvt_superframes(int *out, int cap)
{
    int n = wmavoice_probe_sf_n < cap ? wmavoice_probe_sf_n : cap;
    for (int i = 0; i < n; i++)
        out[i] = wmavoice_probe_sf[i];
    return n;
}

// Per postfilter unit of the last decode: smoothed, pitch, LPC[16], the
// gain control's ratio and its gain at the unit's end.
__declspec(dllexport) int wvt_units(float *out, int cap)
{
    int n = wmavoice_probe_units_n < cap ? wmavoice_probe_units_n : cap;
    for (int i = 0; i < n; i++)
        out[i] = wmavoice_probe_units[i];
    return n;
}

static WmaVoiceDecoder *start(int rate, int bitrate, int block_align, const uint8_t *extra, int extra_size, char *err)
{
    WmaVoiceFormat f = { rate, bitrate, block_align, extra, extra_size };
    wmavoice_probe_sf_n = 0;
    wmavoice_probe_units_n = 0;
    return wmavoice_create(&f, err, 128);
}

// Decodes `count` packets of block_align bytes into 16-bit samples (up to
// pcm_cap) and returns how many, or -1 with `err` set if the decoder
// refuses the stream; *damaged counts the damaged superframes.
__declspec(dllexport) int wvt_decode(int rate, int bitrate, int block_align, const uint8_t *extra, int extra_size,
                                     const uint8_t *data, int count, int16_t *pcm, int pcm_cap, char *err,
                                     int *damaged)
{
    WmaVoiceDecoder *d = start(rate, bitrate, block_align, extra, extra_size, err);
    if (!d)
        return -1;
    float buf[WMAVOICE_MAX_FRAME];
    int n = 0;
    *damaged = 0;
    for (int k = 0; k <= count; k++) {
        wmavoice_packet(d, k < count ? data + (size_t)k * (size_t)block_align : NULL, (size_t)block_align);
        int m;
        bool dmg;
        while ((m = wmavoice_frame(d, buf, &dmg)) >= 0) {
            *damaged += dmg;
            for (int i = 0; i < m && n < pcm_cap; i++) {
                double v = (double)buf[i] * 32768;
                v = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
                pcm[n++] = (int16_t)(v < 0 ? v - 0.5 : v + 0.5);
            }
        }
    }
    wmavoice_destroy(d);
    return n;
}

// As wvt_decode, but the samples unrounded (times 32768), for finite
// differences.
__declspec(dllexport) int wvt_decode_f(int rate, int bitrate, int block_align, const uint8_t *extra, int extra_size,
                                       const uint8_t *data, int count, float *pcm, int pcm_cap, char *err)
{
    WmaVoiceDecoder *d = start(rate, bitrate, block_align, extra, extra_size, err);
    if (!d)
        return -1;
    float buf[WMAVOICE_MAX_FRAME];
    int n = 0;
    for (int k = 0; k <= count; k++) {
        wmavoice_packet(d, k < count ? data + (size_t)k * (size_t)block_align : NULL, (size_t)block_align);
        int m;
        bool dmg;
        while ((m = wmavoice_frame(d, buf, &dmg)) >= 0)
            for (int i = 0; i < m && n < pcm_cap; i++)
                pcm[n++] = buf[i] * 32768;
    }
    wmavoice_destroy(d);
    return n;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
