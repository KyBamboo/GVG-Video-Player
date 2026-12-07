// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dvtest.c - build\dvtest.dll: GVG's DV decoder (src/dv.c) as a DLL, for the scripts in tools\dvprobe to run on the
// same frames they give Windows' decoder (wmvoracle.dll).
#include "../../src/dv.h"

// One 25 or 50 Mb/s frame: its planes in the format's own sampling to y (720 x height), cb and cr (chroma_w x
// chroma_h each); info: pal, c411, wide, top_first, interlaced. Returns the segments that ran out or made no sense,
// -1 if not DV (or DVCPRO HD, whose planes are bigger: dt_decode_picture).
__declspec(dllexport) int dt_decode(const uint8_t *data, int size, uint8_t *y, uint8_t *cb, uint8_t *cr, int32_t *info)
{
    DvInfo in;
    if (!dv_frame_info(data, (size_t)size, &in) || in.hd)
        return -1;
    info[0] = in.pal;
    info[1] = in.c411;
    info[2] = in.wide;
    info[3] = in.top_first;
    info[4] = in.interlaced;
    return dv_decode_video(data, (size_t)size, y, 720, cb, cr, in.chroma_w);
}

// The same, as a 625/50 (pal) or 525/60 frame of 4:1:1 (c411) or 4:2:0 chroma, whatever its header says.
__declspec(dllexport) int dt_decode_as(const uint8_t *data, int size, int pal, int c411, uint8_t *y, uint8_t *cb,
                                       uint8_t *cr)
{
    DvInfo in = { 0 };
    in.pal = pal != 0;
    in.c411 = c411 != 0;
    in.channels = 1;
    in.frame_size = pal ? DV_FRAME_625 : DV_FRAME_525;
    in.width = 720;
    in.height = pal ? 576 : 480;
    in.chroma_w = c411 ? 180 : 360;
    in.chroma_h = c411 ? in.height : in.height / 2;
    in.pictures = 1;
    return dv_decode_video_as(&in, data, (size_t)size, y, 720, cb, cr, in.chroma_w);
}

// What any frame (25, 50 or 100 Mb/s) is: info = width, height, chroma_w, chroma_h, channels, hd, pictures,
// top_first. -1 if not DV.
__declspec(dllexport) int dt_info(const uint8_t *data, int size, int32_t *info)
{
    DvInfo in;
    if (!dv_frame_info(data, (size_t)size, &in))
        return -1;
    info[0] = in.width;
    info[1] = in.height;
    info[2] = in.chroma_w;
    info[3] = in.chroma_h;
    info[4] = in.channels;
    info[5] = in.hd;
    info[6] = in.pictures;
    info[7] = in.top_first;
    return 0;
}

// One picture of any frame into planes of dt_info's sizes (strides their widths); as dt_decode returns.
__declspec(dllexport) int dt_decode_picture(const uint8_t *data, int size, int picture, uint8_t *y, uint8_t *cb,
                                            uint8_t *cr)
{
    DvInfo in;
    if (!dv_frame_info(data, (size_t)size, &in))
        return -1;
    in.picture = picture;
    return dv_decode_video_as(&in, data, (size_t)size, y, in.width, cb, cr, in.chroma_w);
}

// The sound of a frame's DIF channel dif (its pair: CH2dif+1, CH2dif+2) as the player decodes it: out holds up to
// 1944 frames of two floats; info = rate, samples, bits12, blocks. Returns the frames, -1 if it has none we read.
// hold: the channels' last good samples, kept from frame to frame.
__declspec(dllexport) int dt_audio(const uint8_t *data, int size, int dif, float *out, float *hold, int32_t *info)
{
    DvAudioInfo ai;
    if (!dv_audio_info(data, (size_t)size, -1, dif, &ai))
        return -1;
    info[0] = ai.rate;
    info[1] = ai.samples;
    info[2] = ai.bits12;
    info[3] = ai.blocks;
    return dv_decode_audio(data, (size_t)size, &ai, out, hold);
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
