// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// celt.h - the CELT decoder (RFC 6716 4.3), Opus's transform layer for
// music and full bandwidth: 2.5 to 20 ms frames of MDCT bands, each coded
// as an energy and a normalised shape (pyramid vector quantisation).
//
// It follows the reference decoder's float build (libopus 1.3), function by
// function, so that the bit allocation, which the bitstream depends on,
// matches exactly; the synthesis matches to float rounding.
#pragma once
#include "rt.h"
#include "opus_rc.h"

#define CELT_BUFFER 2048 // decoder history per channel, plus the overlap
#define CELT_OVERLAP 120
#define CELT_BANDS 21

typedef struct CeltDecoder {
    int channels;        // output channels
    int stream_channels; // coded channels
    int start, end;      // coded bands (hybrid frames start at band 17)
    bool disable_inv;
    uint32_t rng;
    int loss_count;
    bool skip_plc;
    int postfilter_period, postfilter_period_old, postfilter_tapset, postfilter_tapset_old;
    float postfilter_gain, postfilter_gain_old;
    float preemph_mem[2];
    float decode_mem[2][CELT_BUFFER + CELT_OVERLAP];
    float old_band_e[2 * CELT_BANDS], old_log_e[2 * CELT_BANDS], old_log_e2[2 * CELT_BANDS];
    float background_log_e[2 * CELT_BANDS];
} CeltDecoder;

void celt_init(CeltDecoder *d, int channels);
void celt_reset(CeltDecoder *d);

// Decode a frame of 120, 240, 480 or 960 samples at 48 kHz into `pcm`
// (channels interleaved, full scale 1.0). `rc` continues a range decoder
// already started on the packet (hybrid frames); NULL starts one on `data`.
// With no data (or len <= 1) the frame is concealed. Returns the samples
// per channel, or -1 for an unsupported frame size.
int celt_decode(CeltDecoder *d, const uint8_t *data, int len, float *pcm, int frame_size, RangeDecoder *rc);

// The MDCT window's rising half (for Opus's cross-fades).
const float *celt_window(void);
