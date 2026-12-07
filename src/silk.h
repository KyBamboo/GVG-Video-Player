// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// silk.h - the SILK decoder (RFC 6716 4.2), Opus's linear-prediction layer
// for speech: 8, 12 or 16 kHz internally, resampled to 48 kHz.
//
// The reference decoder defines SILK's output exactly, so silk.c follows
// its fixed-point arithmetic operation for operation.
#pragma once
#include "rt.h"
#include "opus_rc.h"

#define SILK_MAX_FRAME 320 // 20 ms at 16 kHz

typedef struct SilkResampler { // to 48 kHz: 2x allpass upsampler, then FIR interpolation
    int32_t iir[6];
    int16_t fir[8];
    int16_t delay[16];
    int fs_in_khz, input_delay, batch;
    int32_t inv_ratio_q16;
} SilkResampler;

typedef struct SilkIndices { // one frame's parameters as coded
    int8_t gains[4];
    int8_t ltp[4];
    int8_t nlsf[17];
    int16_t lag_index;
    int8_t contour, signal_type, quant_offset_type, nlsf_interp_q2, per_index, ltp_scale_index, seed;
} SilkIndices;

typedef struct SilkPlc { // packet loss concealment (4.4)
    int32_t pitch_l_q8;
    int16_t ltp_coef_q14[5];
    int16_t prev_lpc_q12[16];
    bool last_frame_lost;
    int32_t rand_seed;
    int16_t rand_scale_q14;
    int32_t conc_energy;
    int conc_energy_shift;
    int16_t prev_ltp_scale_q14;
    int32_t prev_gain_q16[2];
    int fs_khz, nb_subfr, subfr_length;
} SilkPlc;

typedef struct SilkCng { // comfort noise for lost and empty (DTX) frames
    int32_t exc_buf_q14[SILK_MAX_FRAME];
    int16_t smth_nlsf_q15[16];
    int32_t synth_state[16];
    int32_t smth_gain_q16;
    int32_t rand_seed;
    int fs_khz;
} SilkCng;

typedef struct SilkChannel {
    int fs_khz, nb_subfr, frame_length, subfr_length, ltp_mem_length, lpc_order;
    const struct NlsfCodebook *cb;
    const uint8_t *lag_low_icdf, *contour_icdf;
    int frames_per_packet, frames_decoded;
    bool vad[3], lbrr_flag, lbrr[3];
    // memory carried from frame to frame
    int32_t prev_gain_q16;
    int32_t slpc_q14[16];
    int32_t exc_q14[SILK_MAX_FRAME]; // the last frame's excitation
    int16_t out_buf[SILK_MAX_FRAME + 160];
    int16_t prev_nlsf_q15[16];
    int lag_prev, last_gain_index, prev_signal_type, ec_prev_signal_type, loss_cnt;
    int16_t ec_prev_lag_index;
    bool first_frame_after_reset;
    SilkResampler resampler;
    SilkIndices ind;
    SilkPlc plc;
    SilkCng cng;
} SilkChannel;

typedef struct SilkDecoder {
    SilkChannel ch[2];
    int16_t pred_prev_q13[2], s_mid[2], s_side[2]; // stereo unmixing
    int channels_api, channels_internal;           // of the previous frame
    int prev_decode_only_middle;
} SilkDecoder;

void silk_init(SilkDecoder *d);

// Concealment is not normative. By default it follows libopus 1.4; this
// selects libopus 1.3's, which Windows' Opus decoder uses (the noise holds
// its level through silence, comfort noise adapts more slowly), so that
// --compare can check even concealed frames bit for bit.
extern bool silk_conceal_like_1_3;

// Decode the next SILK frame (10 or 20 ms) of an Opus frame of
// `payload_ms` from `rc`. `first` marks the first call for an Opus frame;
// frames of 40 and 60 ms take two and three calls. With `rc` NULL the
// frame is lost (or empty) and is concealed instead. `out` receives 48 kHz
// samples, `channels_api` interleaved; returns samples per channel.
int silk_decode(SilkDecoder *d, RangeDecoder *rc, int channels_api, int channels_internal, int internal_rate,
                int payload_ms, bool first, int16_t *out);
