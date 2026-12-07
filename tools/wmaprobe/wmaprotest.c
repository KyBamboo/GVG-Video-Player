// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmaprotest.c - build\wmaprotest.dll: GVG's WMA Pro decoder (src\wmapro.c)
// for the scripts in tools\wmaprobe, to check it against Windows' decoder on
// the same packets (wmaprolib.ours). Built by build.bat, loaded with ctypes.
#include "../../src/wmapro.h"

// Decodes `count` packets of block_align bytes into interleaved floats (up to
// pcm_cap) and returns the samples per channel, or -1 with `err` set if the
// decoder refuses the stream; *damaged counts the damaged frames.
__declspec(dllexport) int wpt_decode(int rate, int channels, int bitrate, int block_align, const uint8_t *extra,
                                     int extra_size, const uint8_t *data, int count, float *pcm, int pcm_cap,
                                     char *err, int *damaged)
{
    WmaProFormat f = { rate, channels, bitrate, block_align, extra, extra_size };
    WmaProDecoder *d = wmapro_create(&f, err, 128);
    if (!d)
        return -1;
    int total = 0;
    *damaged = 0;
    for (int i = 0; i < count; i++) {
        wmapro_packet(d, data + (size_t)i * block_align, (size_t)block_align);
        int n;
        bool dmg;
        while (total + wmapro_max_samples(d) <= pcm_cap / channels &&
               (n = wmapro_frame(d, pcm + (size_t)total * channels, &dmg)) >= 0) {
            *damaged += dmg;
            total += n;
        }
    }
    wmapro_destroy(d);
    return total;
}

// As wpt_decode, but as after a seek: from packet `first` (the stream's frame `frame` the first to begin in it),
// through wmapro_reset. *start gets where the first sample returned belongs (wmapro_position's count, less a frame:
// the stream's output starting at 0).
__declspec(dllexport) int wpt_decode_from(int rate, int channels, int bitrate, int block_align, const uint8_t *extra,
                                          int extra_size, const uint8_t *data, int count, int first, int64_t frame,
                                          float *pcm, int pcm_cap, char *err, int64_t *start)
{
    WmaProFormat f = { rate, channels, bitrate, block_align, extra, extra_size };
    WmaProDecoder *d = wmapro_create(&f, err, 128);
    if (!d)
        return -1;
    wmapro_reset(d, frame);
    int total = 0;
    *start = -1;
    for (int i = first; i < count; i++) {
        wmapro_packet(d, data + (size_t)i * block_align, (size_t)block_align);
        int n;
        bool dmg;
        while (total + wmapro_max_samples(d) <= pcm_cap / channels &&
               (n = wmapro_frame(d, pcm + (size_t)total * channels, &dmg)) >= 0) {
            if (n > 0 && *start < 0)
                *start = wmapro_position(d) - n - wmapro_frame_len(d);
            total += n;
        }
    }
    wmapro_destroy(d);
    return total;
}

// How many frames begin in each packet (for wpt_decode_from's frame index)
__declspec(dllexport) int wpt_frames_begun(int rate, int channels, int bitrate, int block_align, const uint8_t *extra,
                                           int extra_size, const uint8_t *packet)
{
    WmaProFormat f = { rate, channels, bitrate, block_align, extra, extra_size };
    char err[128];
    WmaProDecoder *d = wmapro_create(&f, err, sizeof(err));
    if (!d)
        return -1;
    int n = wmapro_frames_begun(d, packet, (size_t)block_align);
    wmapro_destroy(d);
    return n;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
