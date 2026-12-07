// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// aactest.c - build\aactest.dll: GVG's AAC decoder (src/aac.c) as a DLL, for
// the scripts in tools\aacprobe to run on the same access units they give
// Windows' decoder (aacoracle.dll).
#include "../../src/aac.h"

// Decodes `count` raw access units (sizes[i] bytes each, one after another in
// data) with the AudioSpecificConfig asc. Writes up to out_cap floats
// (interleaved) and sets *out_rate, *out_channels and *damaged (access units
// that failed). Returns the floats written, -1 if the config is refused.
__declspec(dllexport) int at_decode(const uint8_t *asc, int asc_len, const uint8_t *data, const int *sizes, int count,
                                    float *out, int out_cap, int *out_rate, int *out_channels, int *damaged)
{
    AacConfig cfg;
    if (!aac_parse_config(asc, (size_t)asc_len, &cfg))
        return -1;
    AacDecoder *d = aac_create(&cfg);
    if (!d)
        return -1;
    int ch = aac_output_channels(d), n = 0, frame = aac_frame_length(d);
    *out_rate = aac_output_rate(d);
    *out_channels = ch;
    *damaged = 0;
    static float buf[AAC_MAX_FRAME * 8];
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        if (!aac_decode(d, data + at, (size_t)sizes[i], buf))
            (*damaged)++;
        at += (size_t)sizes[i];
        int k = frame * ch;
        if (n + k > out_cap)
            k = out_cap - n;
        memcpy(out + n, buf, (size_t)k * sizeof(float));
        n += k;
    }
    aac_destroy(d);
    return n;
}

// The SBR probe knobs of src/sbr.c (built with SBR_PROBES).
extern double sbr_probe_one, sbr_probe_cap, sbr_probe_eps;
void sbr_probe_code(int t, const uint32_t *code, const uint8_t *bits);
void ps_probe_code(int t, const uint32_t *code, const uint8_t *bits);

__declspec(dllexport) void at_ps_code(int t, const uint32_t *code, const uint8_t *bits)
{
    ps_probe_code(t, code, bits);
}

__declspec(dllexport) void at_code(int t, const uint32_t *code, const uint8_t *bits)
{
    sbr_probe_code(t, code, bits);
}

__declspec(dllexport) void at_knobs(double one, double cap, double eps)
{
    sbr_probe_one = one;
    sbr_probe_cap = cap;
    sbr_probe_eps = eps;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
