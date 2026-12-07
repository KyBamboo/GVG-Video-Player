// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mp3.h - MPEG-1/2/2.5 audio decoder (ISO/IEC 11172-3, 13818-3), Layers I,
// II and III.
//
// Decodes one frame at a time. Layer III: header, side information, the bit
// reservoir (main data that starts in earlier frames), MPEG-1 and LSF scale
// factors, Huffman spectral data, requantisation, M/S and intensity stereo,
// short block reordering, alias reduction, the IMDCT with its four window
// shapes. Layers I and II: bit allocation (Layer II's tables by bit rate and
// sampling frequency), scale factors, grouped samples, requantisation and
// intensity ("joint") stereo. All three end in the polyphase synthesis
// filterbank. Output is interleaved 32-bit float.
#pragma once
#include "rt.h"

#define MP3_MAX_SAMPLES 1152 // per channel per frame

typedef struct Mp3Header {
    bool lsf;     // MPEG-2 or 2.5 (low sampling frequencies): one granule per frame
    bool mpeg25;
    int layer;    // 1..3
    bool crc;
    int bitrate;  // bits per second, 0 for free format
    int sample_rate;
    int sr_index; // 0..8: 44.1, 48, 32, 22.05, 24, 16, 11.025, 12, 8 kHz
    int padding;
    int mode;     // 0 stereo, 1 joint stereo, 2 dual channel, 3 mono
    int mode_ext;
    int channels;
    int samples;    // per channel
    int frame_size; // bytes including the header, 0 for free format
} Mp3Header;

// The 4-byte frame header; false if it isn't a valid MPEG audio header.
bool mp3_parse_header(const uint8_t *p, Mp3Header *h);

// Bytes of side information in a Layer III frame (after header and CRC).
int mp3_side_info_size(const Mp3Header *h);

typedef struct Mp3Decoder Mp3Decoder;

Mp3Decoder *mp3_create(void);
void mp3_destroy(Mp3Decoder *d);
void mp3_reset(Mp3Decoder *d); // forget the reservoir and the filter states after a seek
// Bytes are missing before the next frame (junk skipped): the bit reservoir
// no longer holds what frames that reach back past the gap refer to.
void mp3_discontinuity(Mp3Decoder *d);

typedef enum Mp3Result {
    MP3_OK,
    MP3_NO_RESERVOIR, // main data begins in frames not seen since the last reset: silence
    MP3_DAMAGED,      // bad side information or spectral data: silence where it failed
    MP3_NOT_LAYER3,   // not an MPEG audio frame (or a free-format one): nothing written
} Mp3Result;

// Decode one frame (header included) into samples * channels interleaved
// floats, full scale 1.0 but not clipped.
Mp3Result mp3_decode(Mp3Decoder *d, const uint8_t *frame, size_t size, float *out);
