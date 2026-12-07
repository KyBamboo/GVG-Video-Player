// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// aac.h - AAC-LC decoder (ISO/IEC 14496-3 subpart 4, "General Audio"),
// with SBR and parametric stereo (HE-AAC v1 and v2, sbr.c and ps.c).
//
// Decodes raw_data_block()s, one per MP4 sample: single channel, channel
// pair and LFE elements with M/S and intensity stereo, perceptual noise
// substitution, pulse data, TNS and the long/start/short/stop filterbank
// with sine and KBD windows. With SBR on, each frame is upsampled to twice
// the core rate and the band above the core rebuilt from the SBR data in the
// fill elements (or, downsampled SBR, kept at the core rate with the band
// up to its Nyquist frequency rebuilt). Output is interleaved 32-bit float.
//
// With parametric stereo (HE-AAC v2, ps.c) a single channel becomes two.
//
// Not handled: the Main/SSR/LTP profiles, coupling channels and 960-sample
// frames; the caller leaves those to another decoder.
#pragma once
#include "rt.h"

#define AAC_FRAME 1024     // samples per channel per access unit (core)
#define AAC_MAX_FRAME 2048 // with SBR

typedef struct AacConfig {
    int object_type;   // audioObjectType: 2 = AAC LC
    int sr_index;      // samplingFrequencyIndex
    int sample_rate;
    int channel_config; // channelConfiguration 1..7 (for 0, the one a program_config_element's layout matches)
    int channels;
    bool sbr, ps;      // HE-AAC (v2): signalled explicitly, or set by the caller after aac_saw_sbr()
    bool downsampled;  // the extension rate signalled is the core's: SBR at the core rate
    bool frame_960;
} AacConfig;

// AudioSpecificConfig (1.6.2.1).
bool aac_parse_config(const uint8_t *data, size_t size, AacConfig *out);

typedef struct AacDecoder AacDecoder;

AacDecoder *aac_create(const AacConfig *cfg); // NULL if the configuration isn't supported
int aac_frame_length(const AacDecoder *d);    // output samples per channel per access unit
int aac_output_rate(const AacDecoder *d);     // core rate, or twice it with SBR (not downsampled)
int aac_output_channels(const AacDecoder *d); // with parametric stereo two for one
void aac_destroy(AacDecoder *d);
void aac_reset(AacDecoder *d); // forget the overlap after a seek

// Decode one access unit into aac_frame_length() * aac_output_channels() interleaved samples,
// full scale 1.0 but not clipped (WAVE channel order). On a bitstream error
// the output is silence and false is returned.
bool aac_decode(AacDecoder *d, const uint8_t *data, size_t size, float *out);

// Whether the stream carried SBR data (implicitly signalled HE-AAC when
// cfg.sbr wasn't set: the caller then makes a decoder with it set).
bool aac_saw_sbr(const AacDecoder *d);

// Whether its SBR data carried parametric stereo (HE-AAC v2 signalled
// implicitly when cfg.ps wasn't set: the caller then makes one with it set).
bool aac_saw_ps(const AacDecoder *d);
