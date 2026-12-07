// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mp4vtest.c - build\mp4vtest.dll: GVG's MPEG-4 Part 2 decoder (src/mpeg4.c) as a DLL, for the scripts in
// tools\mp4vprobe to run on the same packets they give Windows' decoder.
#include "../../src/mpeg4.h"

// Decodes `count` packets (config: the stream's headers, or none): frames as I420 to out (cropped to the picture),
// info[0] frames with damage, info[1] the width, info[2] the height. Returns the frames written, -1 if the stream
// is refused (out then holds the reason as text).
__declspec(dllexport) int mt_decode(const uint8_t *config, int config_len, const uint8_t *data, const int32_t *sizes,
                                    int count, uint8_t *out, size_t cap, int32_t *info)
{
    Mp4vDecoder *d = mp4v_create(config, (size_t)config_len);
    if (!d)
        return -1;
    size_t at = 0, used = 0;
    int frames = 0, damaged = 0;
    for (int i = 0; i <= count; i++) {
        if (i < count) {
            mp4v_decode(d, data + at, (size_t)sizes[i], i);
            at += (size_t)sizes[i];
        }
        if (mp4v_unsupported(d)) {
            rt_strcpy((char *)out, cap, mp4v_unsupported(d));
            mp4v_destroy(d);
            return -1;
        }
        Mp4vPicture p;
        while (mp4v_output(d, &p, i == count)) {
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
    info[1] = mp4v_info(d)->width;
    info[2] = mp4v_info(d)->height;
    mp4v_destroy(d);
    return frames;
}

#ifdef MP4V_PROBES
extern int mp4v_probe_fail[3];

__declspec(dllexport) const int *mt_fail(void)
{
    return mp4v_probe_fail;
}
#endif

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
