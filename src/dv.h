// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dv.h - DV video: IEC 61834 / SMPTE 314M at 25 Mb/s (consumer DV and DVCPRO) and 50 Mb/s (DVCPRO50), from SMPTE
// 314M-2005, checked against Windows' DV decoder (tools/dvprobe); SMPTE 370M's 100 Mb/s (DVCPRO HD: 1080i, 720p),
// from SMPTE 370M-2006. A frame is 1, 2 or 4 DIF channels of 10 (60 Hz) or 12 (50 Hz) DIF sequences of 150 DIF
// blocks of 80 bytes; its video comes out in the format's own sampling: 4:1:1 (525/60, and 625/50 DVCPRO), 4:2:0
// (625/50 DV) or 4:2:2 (DVCPRO50, DVCPRO HD), at the coded width (DVCPRO HD's is narrower than it is shown).
#pragma once
#include "rt.h"

#define DV_FRAME_525 120000
#define DV_FRAME_625 144000

typedef struct DvInfo {
    bool pal;       // 625/50 (12 DIF sequences), else 525/60 (10): for DVCPRO HD, 50 Hz or 60 Hz
    bool c411;      // 4:1:1 chroma (525/60; 625/50 DVCPRO, application ID 001), else 4:2:0 (or 4:2:2)
    bool c422;      // 4:2:2 chroma: DVCPRO50 (the VS pack's STYPE 00100, two DIF channels) and DVCPRO HD
    int hd;         // DVCPRO HD (four DIF channels): 1080 (1080i, STYPE 10100 or 10101) or 720 (720p, 11000), else 0
    int channels;   // DIF channels: 1 (25 Mb/s), 2 (50 Mb/s) or 4 (100 Mb/s), each 10 or 12 sequences
    size_t frame_size;          // 120000 or 144000 a channel
    int width, height;          // 720 x 480 or 576; DVCPRO HD: 1280 (60 Hz) or 1440 (50 Hz) x 1080, 960 x 720
    int chroma_w, chroma_h;     // 180 x height, 360 x 288, or (4:2:2) width / 2 x height
    int pictures;   // pictures a frame holds: 1, or 2 (720p's frame takes 1080i's time and holds two)
    int picture;    // the one dv_decode_video_as decodes (0 or 1, 720p)
    bool wide;      // VAUX display select: 16:9, else 4:3
    bool top_first; // VAUX: the top field first (DV: field 2, unusual; DVCPRO HD: field 1, usual), else the bottom
    bool interlaced;            // VAUX's interlace flag (or no VAUX); DVCPRO HD: 1080i
} DvInfo;

// What a frame says of itself (its header and VAUX packs); false if it isn't a DV frame. size: the bytes there
// (a frame needs 120000 or 144000 a DIF channel).
bool dv_frame_info(const uint8_t *data, size_t size, DvInfo *info);

// A frame's video into planes of the format's own sampling (dv_frame_info's sizes; 720p: the first picture). Returns
// the number of video segments whose bits ran out or made no sense (0: the whole frame was read cleanly); -1 if it
// isn't a frame.
int dv_decode_video(const uint8_t *data, size_t size, uint8_t *y, ptrdiff_t ystride, uint8_t *cb, uint8_t *cr,
                    ptrdiff_t cstride);

// The same as the kind `as` says (pal, c411, c422, hd; its picture), whatever the frame's own header block says: for a
// frame whose header is damaged in a stream of known kind, as Windows' decoder takes every frame as its media type's.
// -1 if it's short.
int dv_decode_video_as(const DvInfo *as, const uint8_t *data, size_t size, uint8_t *y, ptrdiff_t ystride, uint8_t *cb,
                       uint8_t *cr, ptrdiff_t cstride);

// A frame's sound: two channels (the first audio block's, and the second's; 12-bit sound's first block holds both, the
// second block's pair isn't read) at 48, 44.1 or 32 kHz, 16-bit linear or (32 kHz) 12-bit nonlinear, as many
// samples as its first AAUX source pack says. DVCPRO50's four channels and DVCPRO HD's eight are pairs like these,
// one to a DIF channel (SMPTE 314M 4.6.2.2, 370M 4.6.2.2): CH1 and CH2 in the first, CH3 and CH4 in the second...
typedef struct DvAudioInfo {
    bool pal;
    int rate;     // 48000, 44100, 32000
    int channels; // 2
    int samples;  // this frame's, a channel
    bool bits12;  // 12-bit nonlinear, two channels to an audio block
    int dif;      // the DIF channel the pair is in (0-3): channels 2 dif + 1 and 2 dif + 2
    int blocks;   // audio blocks a frame, as the AS pack's STYPE says: 2, 4 (DVCPRO50) or 8 (DVCPRO HD)
} DvAudioInfo;

// What the sound in a frame's DIF channel `dif` is (its first AAUX source pack); false if it has none, or a kind we
// don't decode. pal: the system (0, 1), or -1 to read it from the frame's header block. In DVCPRO50 and DVCPRO HD (the
// pack's STYPE: 4 or 8 audio blocks) a pair whose blocks both say AUDIO MODE 1111b (invalid) has none.
bool dv_audio_info(const uint8_t *data, size_t size, int pal, int dif, DvAudioInfo *info);

// The frame's sound as info says it is (its DIF channel's pair), info->samples frames of two interleaved floats. A
// sample marked invalid (the error code, as dropouts leave) is the channel's last good one before it in the frame,
// or before any, the first good one, as Windows' decoder has it (but for runs of them at a frame's start); in a
// frame with none good, the last good one of the frames before, hold[c] (0 to start with; kept up to date). Returns
// the number of frames.
int dv_decode_audio(const uint8_t *data, size_t size, const DvAudioInfo *info, float *out, float hold[2]);
