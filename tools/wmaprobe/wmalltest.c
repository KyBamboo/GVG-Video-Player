// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmalltest.c - build\wmalltest.dll: GVG's WMA Lossless decoder (src\wmall.c)
// for the scripts in tools\wmaprobe, to check it against Windows' decoder
// and the input PCM on the same packets (wmalllib.ours). Built by
// build.bat, loaded with ctypes.
#include "../../src/wmall.h"

// Decodes `count` packets of block_align bytes into interleaved integer
// samples (up to pcm_cap) and returns the samples per channel, or -1 with
// `err` set if the decoder refuses the stream; *damaged counts the damaged
// frames.
__declspec(dllexport) int wlt_decode(int rate, int channels, int bitrate, int block_align, const uint8_t *extra,
                                     int extra_size, const uint8_t *data, int count, int32_t *pcm, int pcm_cap,
                                     char *err, int *damaged)
{
    WmaLlFormat f = { rate, channels, bitrate, block_align, extra, extra_size };
    WmaLlDecoder *d = wmall_create(&f, err, 128);
    if (!d)
        return -1;
    int F = wmall_frame_len(d), bits = wmall_bits(d);
    float *buf = rt_alloc((size_t)F * (size_t)channels * sizeof(float));
    int n = 0;
    *damaged = 0;
    double scale = (double)(1u << (bits - 1));
    for (int k = 0; k <= count; k++) {
        wmall_packet(d, k < count ? data + (size_t)k * (size_t)block_align : NULL, (size_t)block_align, -1);
        int m;
        bool dmg;
        while ((m = wmall_frame(d, buf, &dmg)) >= 0) {
            *damaged += dmg;
            for (int i = 0; i < m * channels && (n + 1) * channels <= pcm_cap; i++) {
                double v = (double)buf[i] * scale;
                pcm[(size_t)n * channels + i] = (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
            }
            n += m;
            if (n * channels > pcm_cap)
                n = pcm_cap / channels;
        }
    }
    rt_free(buf);
    wmall_destroy(d);
    return n;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
