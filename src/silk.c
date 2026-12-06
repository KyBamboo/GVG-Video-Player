// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// silk.c - the SILK decoder. See silk.h. Section numbers refer to RFC 6716;
// each routine names the reference decoder's function it follows, whose
// arithmetic it reproduces exactly.
#include "silk.h"
#include "silk_fix.h"
#include "silk_tables.h"

#define MAX_ORDER 16
#define LTP_ORDER 5
#define TYPE_NO_VOICE 0
#define TYPE_VOICED 2
#define CODE_INDEPENDENTLY 0
#define CODE_INDEPENDENTLY_NO_LTP_SCALING 1
#define CODE_CONDITIONALLY 2

typedef struct NlsfCodebook { // silk_NLSF_CB_struct
    int n_vectors, order;
    int32_t quant_step_q16;
    const uint8_t *cb1_q8;
    const int16_t *cb1_wght_q9;
    const uint8_t *cb1_icdf;
    const uint8_t *pred_q8;
    const uint8_t *ec_sel;
    const uint8_t *ec_icdf;
    const int16_t *delta_min_q15;
} NlsfCodebook;

// Quantisation step sizes 0.18 and 0.15 in Q16.
static const NlsfCodebook cb_nb_mb = {
    32, 10, 11796, &NLSF_CB1_NB_MB_Q8[0][0], &NLSF_CB1_Wght_Q9[0][0], NLSF_CB1_iCDF_NB_MB, NLSF_PRED_NB_MB_Q8,
    NLSF_CB2_SELECT_NB_MB, NLSF_CB2_iCDF_NB_MB, NLSF_DELTA_MIN_NB_MB_Q15,
};
static const NlsfCodebook cb_wb = {
    32, 16, 9830, &NLSF_CB1_WB_Q8[0][0], &NLSF_CB1_WB_Wght_Q9[0][0], NLSF_CB1_iCDF_WB, NLSF_PRED_WB_Q8,
    NLSF_CB2_SELECT_WB, NLSF_CB2_iCDF_WB, NLSF_DELTA_MIN_WB_Q15,
};

static const int16_t quant_offsets_q10[2][2] = { { 100, 240 }, { 32, 100 } };
static const uint8_t *const ltp_gain_icdf[3] = { LTP_gain_iCDF_0, LTP_gain_iCDF_1, LTP_gain_iCDF_2 };
static const int8_t *const ltp_vq_q7[3] = { &LTP_gain_vq_0[0][0], &LTP_gain_vq_1[0][0], &LTP_gain_vq_2[0][0] };

typedef struct FrameParams { // silk_decoder_control
    int pitch_l[4];
    int32_t gains_q16[4];
    int16_t pred_coef_q12[2][MAX_ORDER];
    int16_t ltp_coef_q14[4 * LTP_ORDER];
    int32_t ltp_scale_q14;
} FrameParams;

// ---------------------------------------------------------------------------
// Resampling to 48 kHz (4.2.9): 2x upsampling by allpass filters, then a
// 12-phase FIR interpolator.

static void resampler_init(SilkResampler *s, int fs_in_khz) // silk_resampler_init
{
    memset(s, 0, sizeof(*s));
    s->input_delay = fs_in_khz == 8 ? 0 : fs_in_khz == 12 ? 4 : 7;
    s->fs_in_khz = fs_in_khz;
    s->batch = fs_in_khz * 10;
    int32_t in_hz = fs_in_khz * 1000;
    s->inv_ratio_q16 = lshift32((in_hz << 15) / 48000, 2);
    while (smulww(s->inv_ratio_q16, 48000) < in_hz << 1) // round up
        s->inv_ratio_q16++;
}

static void up2_hq(int32_t *state, int16_t *out, const int16_t *in, int len) // silk_resampler_private_up2_HQ
{
    for (int k = 0; k < len; k++) {
        int32_t in32 = (int32_t)in[k] << 10; // Q10
        for (int phase = 0; phase < 2; phase++) { // even, then odd output sample
            const int16_t *c = phase ? resampler_up2_hq_1 : resampler_up2_hq_0;
            int32_t *s = state + 3 * phase;
            int32_t y = in32 - s[0], x = smulwb(y, c[0]);
            int32_t out1 = s[0] + x;
            s[0] = in32 + x;
            y = out1 - s[1];
            x = smulwb(y, c[1]);
            int32_t out2 = s[1] + x;
            s[1] = out1 + x;
            y = out2 - s[2];
            x = smlawb(y, y, c[2]);
            out1 = s[2] + x;
            s[2] = out2 + x;
            out[2 * k + phase] = (int16_t)sat16(rshift_round(out1, 10));
        }
    }
}

static int16_t *fir_interpolate(int16_t *out, const int16_t *buf, int32_t max_index_q16, int32_t step_q16)
{
    for (int32_t index_q16 = 0; index_q16 < max_index_q16; index_q16 += step_q16) {
        int t = smulwb(index_q16 & 0xffff, 12);
        const int16_t *b = &buf[index_q16 >> 16], *c0 = resampler_frac_FIR_12[t], *c1 = resampler_frac_FIR_12[11 - t];
        int32_t res = smulbb(b[0], c0[0]);
        res = smlabb(res, b[1], c0[1]);
        res = smlabb(res, b[2], c0[2]);
        res = smlabb(res, b[3], c0[3]);
        res = smlabb(res, b[4], c1[3]);
        res = smlabb(res, b[5], c1[2]);
        res = smlabb(res, b[6], c1[1]);
        res = smlabb(res, b[7], c1[0]);
        *out++ = (int16_t)sat16(rshift_round(res, 15));
    }
    return out;
}

static void iir_fir(SilkResampler *s, int16_t *out, const int16_t *in, int len) // silk_resampler_private_IIR_FIR
{
    int16_t buf[2 * 160 + 8];
    memcpy(buf, s->fir, sizeof(s->fir));
    int n;
    for (;;) {
        n = RT_MIN(len, s->batch);
        up2_hq(s->iir, buf + 8, in, n);
        out = fir_interpolate(out, buf, n << 17, s->inv_ratio_q16);
        in += n;
        len -= n;
        if (len <= 0)
            break;
        memcpy(buf, buf + 2 * n, 8 * sizeof(int16_t));
    }
    memcpy(s->fir, buf + 2 * n, sizeof(s->fir));
}

// The first millisecond goes through a delay line that aligns the modes.
static void resample(SilkResampler *s, int16_t *out, const int16_t *in, int len) // silk_resampler
{
    int n = s->fs_in_khz - s->input_delay;
    memcpy(s->delay + s->input_delay, in, (size_t)n * sizeof(int16_t));
    iir_fir(s, out, s->delay, s->fs_in_khz);
    iir_fir(s, out + 48, in + n, len - s->fs_in_khz);
    memcpy(s->delay, in + len - s->input_delay, (size_t)s->input_delay * sizeof(int16_t));
}

// ---------------------------------------------------------------------------
// Decoder state

static void plc_reset(SilkChannel *c);
static void cng_reset(SilkChannel *c);

static void channel_init(SilkChannel *c) // silk_init_decoder
{
    memset(c, 0, sizeof(*c));
    c->first_frame_after_reset = true;
    c->prev_gain_q16 = 65536;
    cng_reset(c);
    plc_reset(c);
}

void silk_init(SilkDecoder *d)
{
    memset(d, 0, sizeof(*d));
    channel_init(&d->ch[0]);
    channel_init(&d->ch[1]);
}

static void set_fs(SilkChannel *c, int fs_khz) // silk_decoder_set_fs
{
    c->subfr_length = 5 * fs_khz;
    int frame_length = c->nb_subfr * c->subfr_length;
    if (c->fs_khz != fs_khz)
        resampler_init(&c->resampler, fs_khz);
    if (c->fs_khz != fs_khz || frame_length != c->frame_length) {
        if (fs_khz == 8)
            c->contour_icdf = c->nb_subfr == 4 ? pitch_contour_NB_iCDF : pitch_contour_10_ms_NB_iCDF;
        else
            c->contour_icdf = c->nb_subfr == 4 ? pitch_contour_iCDF : pitch_contour_10_ms_iCDF;
        if (c->fs_khz != fs_khz) {
            c->ltp_mem_length = 20 * fs_khz;
            c->lpc_order = fs_khz == 16 ? 16 : 10;
            c->cb = fs_khz == 16 ? &cb_wb : &cb_nb_mb;
            c->lag_low_icdf = fs_khz == 16 ? uniform8_iCDF : fs_khz == 12 ? uniform6_iCDF : uniform4_iCDF;
            c->first_frame_after_reset = true;
            c->lag_prev = 100;
            c->last_gain_index = 10;
            c->prev_signal_type = TYPE_NO_VOICE;
            memset(c->out_buf, 0, sizeof(c->out_buf));
            memset(c->slpc_q14, 0, sizeof(c->slpc_q14));
        }
        c->fs_khz = fs_khz;
        c->frame_length = frame_length;
    }
}

// ---------------------------------------------------------------------------
// Side information (4.2.7.1 - 4.2.7.6)

static void nlsf_unpack(int16_t *ec_ix, uint8_t *pred_q8, const NlsfCodebook *cb, int cb1) // silk_NLSF_unpack
{
    const uint8_t *sel = &cb->ec_sel[cb1 * cb->order / 2];
    int npred = 2 * (cb->order - 1);
    for (int i = 0; i < cb->order; i += 2) {
        int e = *sel++, k = i + ((e >> 4) & 1) * (cb->order - 1) + 1;
        ec_ix[i] = (int16_t)(((e >> 1) & 7) * 9);
        pred_q8[i] = cb->pred_q8[i + (e & 1) * (cb->order - 1)];
        ec_ix[i + 1] = (int16_t)(((e >> 5) & 7) * 9);
        pred_q8[i + 1] = k < npred ? cb->pred_q8[k] : 0; // the last coefficient's predictor is never used
    }
}

static void decode_indices(SilkChannel *c, RangeDecoder *rc, int frame, bool lbrr, int cond) // silk_decode_indices
{
    SilkIndices *ind = &c->ind;
    int ix = lbrr || c->vad[frame] ? rc_icdf(rc, type_offset_VAD_iCDF, 8) + 2 : rc_icdf(rc, type_offset_no_VAD_iCDF, 8);
    ind->signal_type = (int8_t)(ix >> 1);
    ind->quant_offset_type = (int8_t)(ix & 1);

    // Gains: the first absolute or relative to the last frame, then deltas
    if (cond == CODE_CONDITIONALLY) {
        ind->gains[0] = (int8_t)rc_icdf(rc, delta_gain_iCDF, 8);
    } else {
        ind->gains[0] = (int8_t)(rc_icdf(rc, gain_iCDF[ind->signal_type], 8) << 3);
        ind->gains[0] = (int8_t)(ind->gains[0] + rc_icdf(rc, uniform8_iCDF, 8));
    }
    for (int i = 1; i < c->nb_subfr; i++)
        ind->gains[i] = (int8_t)rc_icdf(rc, delta_gain_iCDF, 8);

    // Line spectral frequencies: first-stage vector, then the residuals
    const NlsfCodebook *cb = c->cb;
    int16_t ec_ix[MAX_ORDER];
    uint8_t pred_q8[MAX_ORDER];
    ind->nlsf[0] = (int8_t)rc_icdf(rc, &cb->cb1_icdf[(ind->signal_type >> 1) * cb->n_vectors], 8);
    nlsf_unpack(ec_ix, pred_q8, cb, ind->nlsf[0]);
    for (int i = 0; i < cb->order; i++) {
        ix = rc_icdf(rc, &cb->ec_icdf[ec_ix[i]], 8);
        if (ix == 0)
            ix -= rc_icdf(rc, NLSF_EXT_iCDF, 8);
        else if (ix == 8)
            ix += rc_icdf(rc, NLSF_EXT_iCDF, 8);
        ind->nlsf[i + 1] = (int8_t)(ix - 4);
    }
    ind->nlsf_interp_q2 = (int8_t)(c->nb_subfr == 4 ? rc_icdf(rc, NLSF_interpolation_factor_iCDF, 8) : 4);

    if (ind->signal_type == TYPE_VOICED) {
        // Pitch lag: relative to the last frame's where possible
        bool absolute = true;
        if (cond == CODE_CONDITIONALLY && c->ec_prev_signal_type == TYPE_VOICED) {
            int delta = rc_icdf(rc, pitch_delta_iCDF, 8);
            if (delta > 0) {
                ind->lag_index = (int16_t)(c->ec_prev_lag_index + delta - 9);
                absolute = false;
            }
        }
        if (absolute) {
            ind->lag_index = (int16_t)(rc_icdf(rc, pitch_lag_iCDF, 8) * (c->fs_khz >> 1));
            ind->lag_index = (int16_t)(ind->lag_index + rc_icdf(rc, c->lag_low_icdf, 8));
        }
        c->ec_prev_lag_index = ind->lag_index;
        ind->contour = (int8_t)rc_icdf(rc, c->contour_icdf, 8);

        // Long-term prediction filters and scaling
        ind->per_index = (int8_t)rc_icdf(rc, LTP_per_index_iCDF, 8);
        for (int k = 0; k < c->nb_subfr; k++)
            ind->ltp[k] = (int8_t)rc_icdf(rc, ltp_gain_icdf[ind->per_index], 8);
        ind->ltp_scale_index = (int8_t)(cond == CODE_INDEPENDENTLY ? rc_icdf(rc, LTPscale_iCDF, 8) : 0);
    }
    c->ec_prev_signal_type = ind->signal_type;
    ind->seed = (int8_t)rc_icdf(rc, uniform4_iCDF, 8);
}

// ---------------------------------------------------------------------------
// Excitation pulses (4.2.7.8)

static void decode_split(int16_t *child1, int16_t *child2, RangeDecoder *rc, int p, const uint8_t *table)
{
    if (p > 0) {
        *child1 = (int16_t)rc_icdf(rc, &table[shell_code_table_offsets[p]], 8);
        *child2 = (int16_t)(p - *child1);
    } else {
        *child1 = *child2 = 0;
    }
}

// Split a block's pulse count down a binary tree to its 16 positions.
static void shell_decoder(int16_t *p0, RangeDecoder *rc, int p4) // silk_shell_decoder
{
    int16_t p3[2], p2[4], p1[8];
    decode_split(&p3[0], &p3[1], rc, p4, shell_code_table3);
    decode_split(&p2[0], &p2[1], rc, p3[0], shell_code_table2);
    decode_split(&p1[0], &p1[1], rc, p2[0], shell_code_table1);
    decode_split(&p0[0], &p0[1], rc, p1[0], shell_code_table0);
    decode_split(&p0[2], &p0[3], rc, p1[1], shell_code_table0);
    decode_split(&p1[2], &p1[3], rc, p2[1], shell_code_table1);
    decode_split(&p0[4], &p0[5], rc, p1[2], shell_code_table0);
    decode_split(&p0[6], &p0[7], rc, p1[3], shell_code_table0);
    decode_split(&p2[2], &p2[3], rc, p3[1], shell_code_table2);
    decode_split(&p1[4], &p1[5], rc, p2[2], shell_code_table1);
    decode_split(&p0[8], &p0[9], rc, p1[4], shell_code_table0);
    decode_split(&p0[10], &p0[11], rc, p1[5], shell_code_table0);
    decode_split(&p1[6], &p1[7], rc, p2[3], shell_code_table1);
    decode_split(&p0[12], &p0[13], rc, p1[6], shell_code_table0);
    decode_split(&p0[14], &p0[15], rc, p1[7], shell_code_table0);
}

static void decode_pulses(RangeDecoder *rc, int16_t *pulses, int signal_type, int quant_offset_type,
                          int frame_length) // silk_decode_pulses
{
    int sum[20], lshifts[20];
    int rate_level = rc_icdf(rc, rate_levels_iCDF[signal_type >> 1], 8);
    int iter = (frame_length + 15) >> 4; // 16-sample blocks; 10 ms at 12 kHz ends with a partial one

    // Pulses per block; 17 escapes to one more bit of each amplitude
    for (int i = 0; i < iter; i++) {
        lshifts[i] = 0;
        sum[i] = rc_icdf(rc, pulses_per_block_iCDF[rate_level], 8);
        while (sum[i] == 17) {
            lshifts[i]++;
            sum[i] = rc_icdf(rc, pulses_per_block_iCDF[9] + (lshifts[i] == 10), 8);
        }
    }
    for (int i = 0; i < iter; i++) {
        if (sum[i] > 0)
            shell_decoder(&pulses[i * 16], rc, sum[i]);
        else
            memset(&pulses[i * 16], 0, 16 * sizeof(int16_t));
    }

    // The escaped low bits
    for (int i = 0; i < iter; i++) {
        if (lshifts[i] > 0) {
            int16_t *p = &pulses[i * 16];
            for (int k = 0; k < 16; k++) {
                int a = p[k];
                for (int j = 0; j < lshifts[i]; j++)
                    a = (a << 1) + rc_icdf(rc, lsb_iCDF, 8);
                p[k] = (int16_t)a;
            }
            sum[i] |= lshifts[i] << 5;
        }
    }

    // Signs, with probabilities by signal type and pulse count (silk_decode_signs)
    const uint8_t *icdf_ptr = &sign_iCDF[7 * (quant_offset_type + (signal_type << 1))];
    uint8_t icdf[2] = { 0, 0 };
    int16_t *q = pulses;
    for (int i = 0; i < ((frame_length + 8) >> 4); i++, q += 16) {
        if (sum[i] <= 0)
            continue;
        icdf[0] = icdf_ptr[RT_MIN(sum[i] & 0x1f, 6)];
        for (int j = 0; j < 16; j++)
            if (q[j] > 0)
                q[j] = (int16_t)(q[j] * (2 * rc_icdf(rc, icdf, 8) - 1));
    }
}

// ---------------------------------------------------------------------------
// From parameters to filters (4.2.7.4 - 4.2.7.6)

static void gains_dequant(int32_t *gain_q16, const int8_t *ind, int *prev_ind, bool conditional,
                          int nb_subfr) // silk_gains_dequant
{
    for (int k = 0; k < nb_subfr; k++) {
        if (k == 0 && !conditional) {
            *prev_ind = RT_MAX(ind[k], *prev_ind - 16); // down by at most 16 steps
        } else {
            int delta = ind[k] - 4, threshold = 2 * 36 - 64 + *prev_ind;
            *prev_ind += delta > threshold ? 2 * delta - threshold : delta;
        }
        *prev_ind = RT_CLAMP(*prev_ind, 0, 63);
        // 2 to 88 dB in 64 steps, as log2 in Q7
        gain_q16[k] = log2lin(RT_MIN(smulwb(1907825, *prev_ind) + 2090, 3967));
    }
}

static void nlsf_stabilize(int16_t *nlsf, const int16_t *delta_min, int order) // silk_NLSF_stabilize
{
    int loops;
    for (loops = 0; loops < 20; loops++) {
        // The smallest distance below its minimum
        int32_t min_diff = nlsf[0] - delta_min[0];
        int at = 0;
        for (int i = 1; i < order; i++) {
            int32_t diff = nlsf[i] - (nlsf[i - 1] + delta_min[i]);
            if (diff < min_diff) {
                min_diff = diff;
                at = i;
            }
        }
        int32_t diff = (1 << 15) - (nlsf[order - 1] + delta_min[order]);
        if (diff < min_diff) {
            min_diff = diff;
            at = order;
        }
        if (min_diff >= 0)
            return;

        if (at == 0) {
            nlsf[0] = delta_min[0];
        } else if (at == order) {
            nlsf[order - 1] = (int16_t)((1 << 15) - delta_min[order]);
        } else {
            // Move the pair apart around its centre, within what the others allow
            int32_t min_center = 0, max_center = 1 << 15;
            for (int k = 0; k < at; k++)
                min_center += delta_min[k];
            min_center += delta_min[at] >> 1;
            for (int k = order; k > at; k--)
                max_center -= delta_min[k];
            max_center -= delta_min[at] >> 1;
            int16_t center = (int16_t)limit32(rshift_round((int32_t)nlsf[at - 1] + nlsf[at], 1), min_center, max_center);
            nlsf[at - 1] = (int16_t)(center - (delta_min[at] >> 1));
            nlsf[at] = (int16_t)(nlsf[at - 1] + delta_min[at]);
        }
    }

    // Fallback: sort, then enforce the distances from both ends
    for (int i = 1; i < order; i++) {
        int v = nlsf[i], j;
        for (j = i - 1; j >= 0 && v < nlsf[j]; j--)
            nlsf[j + 1] = nlsf[j];
        nlsf[j + 1] = (int16_t)v;
    }
    nlsf[0] = (int16_t)RT_MAX(nlsf[0], delta_min[0]);
    for (int i = 1; i < order; i++)
        nlsf[i] = (int16_t)RT_MAX(nlsf[i], sat16(nlsf[i - 1] + delta_min[i]));
    nlsf[order - 1] = (int16_t)RT_MIN(nlsf[order - 1], (1 << 15) - delta_min[order]);
    for (int i = order - 2; i >= 0; i--)
        nlsf[i] = (int16_t)RT_MIN(nlsf[i], nlsf[i + 1] - delta_min[i + 1]);
}

static void nlsf_decode(int16_t *nlsf_q15, const int8_t *ind, const NlsfCodebook *cb) // silk_NLSF_decode
{
    int16_t ec_ix[MAX_ORDER], res_q10[MAX_ORDER];
    uint8_t pred_q8[MAX_ORDER];
    nlsf_unpack(ec_ix, pred_q8, cb, ind[0]);

    // Residuals, each predicted from the next one (silk_NLSF_residual_dequant)
    int out_q10 = 0;
    for (int i = cb->order - 1; i >= 0; i--) {
        int pred_q10 = smulbb(out_q10, pred_q8[i]) >> 8;
        out_q10 = ind[i + 1] * 1024;
        if (out_q10 > 0)
            out_q10 -= 102; // 0.1 in Q10
        else if (out_q10 < 0)
            out_q10 += 102;
        out_q10 = smlawb(pred_q10, out_q10, cb->quant_step_q16);
        res_q10[i] = (int16_t)out_q10;
    }

    // Add the weighted residuals to the first-stage vector
    const uint8_t *e = &cb->cb1_q8[ind[0] * cb->order];
    const int16_t *w = &cb->cb1_wght_q9[ind[0] * cb->order];
    for (int i = 0; i < cb->order; i++) {
        int32_t v = lshift32(res_q10[i], 14) / w[i] + ((int32_t)e[i] << 7);
        nlsf_q15[i] = (int16_t)limit32(v, 0, 32767);
    }
    nlsf_stabilize(nlsf_q15, cb->delta_min_q15, cb->order);
}

static void bwexpander(int16_t *ar, int d, int32_t chirp_q16) // silk_bwexpander
{
    int32_t chirp_minus_one_q16 = chirp_q16 - 65536;
    for (int i = 0; i < d - 1; i++) {
        ar[i] = (int16_t)rshift_round(chirp_q16 * ar[i], 16);
        chirp_q16 += rshift_round(chirp_q16 * chirp_minus_one_q16, 16);
    }
    ar[d - 1] = (int16_t)rshift_round(chirp_q16 * ar[d - 1], 16);
}

static void bwexpander_32(int32_t *ar, int d, int32_t chirp_q16) // silk_bwexpander_32
{
    int32_t chirp_minus_one_q16 = chirp_q16 - 65536;
    for (int i = 0; i < d - 1; i++) {
        ar[i] = smulww(chirp_q16, ar[i]);
        chirp_q16 += rshift_round(chirp_q16 * chirp_minus_one_q16, 16);
    }
    ar[d - 1] = smulww(chirp_q16, ar[d - 1]);
}

// Convert to 16 bits, shrinking the filter until its coefficients fit.
static void lpc_fit(int16_t *a_qout, int32_t *a_qin, int qout, int qin, int d) // silk_LPC_fit
{
    int i, idx = 0;
    for (i = 0; i < 10; i++) {
        int32_t maxabs = 0;
        for (int k = 0; k < d; k++) {
            int32_t v = silk_abs(a_qin[k]);
            if (v > maxabs) {
                maxabs = v;
                idx = k;
            }
        }
        maxabs = rshift_round(maxabs, qin - qout);
        if (maxabs <= 32767)
            break;
        maxabs = RT_MIN(maxabs, 163838);
        int32_t chirp_q16 = 65470 - lshift32(maxabs - 32767, 14) / ((maxabs * (idx + 1)) >> 2); // 0.999 in Q16
        bwexpander_32(a_qin, d, chirp_q16);
    }
    if (i == 10) {
        for (int k = 0; k < d; k++) {
            a_qout[k] = (int16_t)sat16(rshift_round(a_qin[k], qin - qout));
            a_qin[k] = lshift32(a_qout[k], qin - qout);
        }
    } else {
        for (int k = 0; k < d; k++)
            a_qout[k] = (int16_t)rshift_round(a_qin[k], qin - qout);
    }
}

// Inverse prediction gain in Q30, or 0 if the filter is (nearly) unstable.
static int32_t lpc_inverse_pred_gain(const int16_t *a_q12, int order) // silk_LPC_inverse_pred_gain
{
    const int32_t a_limit = 16773022; // 0.99975 in Q24
    const int32_t min_gain = 107374;  // 1 / 1e4 in Q30
    int32_t a[MAX_ORDER], dc_resp = 0;
    for (int k = 0; k < order; k++) {
        dc_resp += a_q12[k];
        a[k] = lshift32(a_q12[k], 24 - 12);
    }
    if (dc_resp >= 4096)
        return 0;

    int32_t inv_gain_q30 = 1 << 30;
    int k;
    for (k = order - 1; k > 0; k--) {
        if (a[k] > a_limit || a[k] < -a_limit)
            return 0;
        int32_t rc_q31 = -lshift32(a[k], 31 - 24);
        int32_t rc_mult1_q30 = (1 << 30) - smmul(rc_q31, rc_q31);
        inv_gain_q30 = lshift32(smmul(inv_gain_q30, rc_mult1_q30), 2);
        if (inv_gain_q30 < min_gain)
            return 0;
        int mult2q = 32 - clz32(silk_abs(rc_mult1_q30));
        int32_t rc_mult2 = inverse32_varq(rc_mult1_q30, mult2q + 30);
        for (int n = 0; n < (k + 1) >> 1; n++) {
            int32_t t1 = a[n], t2 = a[k - n - 1];
            int64_t v = rshift_round64((int64_t)sub_sat32(t1, (int32_t)rshift_round64((int64_t)t2 * rc_q31, 31)) * rc_mult2,
                                       mult2q);
            if (v > INT32_MAX || v < INT32_MIN)
                return 0;
            a[n] = (int32_t)v;
            v = rshift_round64((int64_t)sub_sat32(t2, (int32_t)rshift_round64((int64_t)t1 * rc_q31, 31)) * rc_mult2, mult2q);
            if (v > INT32_MAX || v < INT32_MIN)
                return 0;
            a[k - n - 1] = (int32_t)v;
        }
    }
    if (a[k] > a_limit || a[k] < -a_limit)
        return 0;
    int32_t rc_q31 = -lshift32(a[0], 31 - 24);
    int32_t rc_mult1_q30 = (1 << 30) - smmul(rc_q31, rc_q31);
    inv_gain_q30 = lshift32(smmul(inv_gain_q30, rc_mult1_q30), 2);
    return inv_gain_q30 < min_gain ? 0 : inv_gain_q30;
}

#define QA 16

static void nlsf2a_find_poly(int32_t *out, const int32_t *c_lsf, int dd) // silk_NLSF2A_find_poly
{
    out[0] = 1 << QA;
    out[1] = -c_lsf[0];
    for (int k = 1; k < dd; k++) {
        int32_t f = c_lsf[2 * k];
        out[k + 1] = lshift32(out[k - 1], 1) - (int32_t)rshift_round64((int64_t)f * out[k], QA);
        for (int n = k; n > 1; n--)
            out[n] += out[n - 2] - (int32_t)rshift_round64((int64_t)f * out[n - 1], QA);
        out[1] -= f;
    }
}

// Line spectral frequencies to prediction coefficients (4.2.7.5.8).
static void nlsf2a(int16_t *a_q12, const int16_t *nlsf, int d) // silk_NLSF2A
{
    static const uint8_t ordering16[16] = { 0, 15, 8, 7, 4, 11, 12, 3, 2, 13, 10, 5, 6, 9, 14, 1 };
    static const uint8_t ordering10[10] = { 0, 9, 6, 3, 4, 5, 8, 1, 2, 7 };
    const uint8_t *ordering = d == 16 ? ordering16 : ordering10;
    int32_t cos_lsf_qa[MAX_ORDER] = { 0 }, p[MAX_ORDER / 2 + 1], q[MAX_ORDER / 2 + 1], a32_qa1[MAX_ORDER];

    // 2 cos(LSF) by linear interpolation in the table
    for (int k = 0; k < d; k++) {
        int32_t f_int = nlsf[k] >> 8, f_frac = nlsf[k] - (f_int << 8);
        int32_t cos_val = LSFCosTab_FIX_Q12[f_int], delta = LSFCosTab_FIX_Q12[f_int + 1] - cos_val;
        cos_lsf_qa[ordering[k]] = rshift_round(cos_val * 256 + delta * f_frac, 20 - QA);
    }

    // The even and odd polynomials, and from them the filter
    int dd = d >> 1;
    nlsf2a_find_poly(p, &cos_lsf_qa[0], dd);
    nlsf2a_find_poly(q, &cos_lsf_qa[1], dd);
    for (int k = 0; k < dd; k++) {
        int32_t ptmp = p[k + 1] + p[k], qtmp = q[k + 1] - q[k];
        a32_qa1[k] = -qtmp - ptmp;
        a32_qa1[d - k - 1] = qtmp - ptmp;
    }
    lpc_fit(a_q12, a32_qa1, 12, QA + 1, d);

    // Widen the bandwidth until the filter is stable
    for (int i = 0; lpc_inverse_pred_gain(a_q12, d) == 0 && i < 16; i++) {
        bwexpander_32(a32_qa1, d, 65536 - lshift32(2, i));
        for (int k = 0; k < d; k++)
            a_q12[k] = (int16_t)rshift_round(a32_qa1[k], QA + 1 - 12);
    }
}

static void decode_pitch(int lag_index, int contour, int *pitch_l, int fs_khz, int nb_subfr) // silk_decode_pitch
{
    const int8_t *cb;
    int size;
    if (fs_khz == 8) {
        cb = nb_subfr == 4 ? &CB_lags_stage2[0][0] : &CB_lags_stage2_10_ms[0][0];
        size = nb_subfr == 4 ? 11 : 3;
    } else {
        cb = nb_subfr == 4 ? &CB_lags_stage3[0][0] : &CB_lags_stage3_10_ms[0][0];
        size = nb_subfr == 4 ? 34 : 12;
    }
    int min_lag = 2 * fs_khz, max_lag = 18 * fs_khz, lag = min_lag + lag_index;
    for (int k = 0; k < nb_subfr; k++)
        pitch_l[k] = limit32(lag + cb[k * size + contour], min_lag, max_lag);
}

static void decode_parameters(SilkChannel *c, FrameParams *p, int cond) // silk_decode_parameters
{
    SilkIndices *ind = &c->ind;
    gains_dequant(p->gains_q16, ind->gains, &c->last_gain_index, cond == CODE_CONDITIONALLY, c->nb_subfr);

    // Filters for both halves of the frame; the first may interpolate from the last frame
    int16_t nlsf_q15[MAX_ORDER], nlsf0_q15[MAX_ORDER];
    nlsf_decode(nlsf_q15, ind->nlsf, c->cb);
    nlsf2a(p->pred_coef_q12[1], nlsf_q15, c->lpc_order);
    if (c->first_frame_after_reset)
        ind->nlsf_interp_q2 = 4;
    if (ind->nlsf_interp_q2 < 4) {
        for (int i = 0; i < c->lpc_order; i++)
            nlsf0_q15[i] = (int16_t)(c->prev_nlsf_q15[i] + ((ind->nlsf_interp_q2 * (nlsf_q15[i] - c->prev_nlsf_q15[i])) >> 2));
        nlsf2a(p->pred_coef_q12[0], nlsf0_q15, c->lpc_order);
    } else {
        memcpy(p->pred_coef_q12[0], p->pred_coef_q12[1], (size_t)c->lpc_order * sizeof(int16_t));
    }
    memcpy(c->prev_nlsf_q15, nlsf_q15, (size_t)c->lpc_order * sizeof(int16_t));
    if (c->loss_cnt) {
        bwexpander(p->pred_coef_q12[0], c->lpc_order, 63570);
        bwexpander(p->pred_coef_q12[1], c->lpc_order, 63570);
    }

    if (ind->signal_type == TYPE_VOICED) {
        decode_pitch(ind->lag_index, ind->contour, p->pitch_l, c->fs_khz, c->nb_subfr);
        const int8_t *cbk = ltp_vq_q7[ind->per_index];
        for (int k = 0; k < c->nb_subfr; k++)
            for (int i = 0; i < LTP_ORDER; i++)
                p->ltp_coef_q14[k * LTP_ORDER + i] = (int16_t)(cbk[ind->ltp[k] * LTP_ORDER + i] * 128);
        p->ltp_scale_q14 = LTPScales_table_Q14[ind->ltp_scale_index];
    } else {
        memset(p->pitch_l, 0, sizeof(p->pitch_l));
        memset(p->ltp_coef_q14, 0, sizeof(p->ltp_coef_q14));
        ind->per_index = 0;
        p->ltp_scale_q14 = 0;
    }
}

// ---------------------------------------------------------------------------
// Synthesis (4.2.7.9)

static void lpc_analysis_filter(int16_t *out, const int16_t *in, const int16_t *b, int len,
                                int d) // silk_LPC_analysis_filter
{
    for (int ix = d; ix < len; ix++) {
        const int16_t *x = &in[ix - 1];
        int32_t acc = smulbb(x[0], b[0]);
        for (int j = 1; j < d; j++) // may wrap, as the reference does
            acc = (int32_t)((uint32_t)acc + (uint32_t)(x[-j] * b[j]));
        acc = sub32_ovflw(lshift32(x[1], 12), acc);
        out[ix] = (int16_t)sat16(rshift_round(acc, 12));
    }
    memset(out, 0, (size_t)d * sizeof(int16_t));
}

static void decode_core(SilkChannel *c, FrameParams *p, int16_t *xq, const int16_t *pulses) // silk_decode_core
{
    int16_t sltp[SILK_MAX_FRAME];
    int32_t sltp_q15[2 * SILK_MAX_FRAME], res_q14[80], slpc_q14[80 + MAX_ORDER], *exc_q14 = c->exc_q14;
    const SilkIndices *ind = &c->ind;
    int32_t offset_q10 = quant_offsets_q10[ind->signal_type >> 1][ind->quant_offset_type];
    bool interp = ind->nlsf_interp_q2 < 4;
    memset(sltp_q15, 0, sizeof(sltp_q15));

    // Excitation: pulses nudged toward zero plus the offset, signs scrambled
    int32_t seed = ind->seed;
    for (int i = 0; i < c->frame_length; i++) {
        seed = SILK_RAND(seed);
        int32_t e = lshift32(pulses[i], 14);
        if (e > 0)
            e -= 80 << 4;
        else if (e < 0)
            e += 80 << 4;
        e += offset_q10 << 4;
        exc_q14[i] = seed < 0 ? -e : e;
        seed = add32_ovflw(seed, pulses[i]);
    }

    memcpy(slpc_q14, c->slpc_q14, sizeof(c->slpc_q14));
    const int32_t *pexc = exc_q14;
    int16_t *pxq = xq;
    int sltp_buf_idx = c->ltp_mem_length, lag = 0;
    for (int k = 0; k < c->nb_subfr; k++) {
        const int16_t *a_q12 = p->pred_coef_q12[k >> 1];
        int16_t *b_q14 = &p->ltp_coef_q14[k * LTP_ORDER];
        int signal_type = ind->signal_type;
        int32_t gain_q10 = p->gains_q16[k] >> 6, inv_gain_q31 = inverse32_varq(p->gains_q16[k], 47), gain_adj_q16;

        // Rescale the filter memory to the new gain
        if (p->gains_q16[k] != c->prev_gain_q16) {
            gain_adj_q16 = div32_varq(c->prev_gain_q16, p->gains_q16[k], 16);
            for (int i = 0; i < MAX_ORDER; i++)
                slpc_q14[i] = smulww(gain_adj_q16, slpc_q14[i]);
        } else {
            gain_adj_q16 = 1 << 16;
        }
        c->prev_gain_q16 = p->gains_q16[k];

        // After a lost voiced frame, fade out its pitch rather than cut it
        if (c->loss_cnt && c->prev_signal_type == TYPE_VOICED && ind->signal_type != TYPE_VOICED && k < 2) {
            memset(b_q14, 0, LTP_ORDER * sizeof(int16_t));
            b_q14[LTP_ORDER / 2] = 4096; // 0.25 in Q14
            signal_type = TYPE_VOICED;
            p->pitch_l[k] = c->lag_prev;
        }

        const int32_t *pres = pexc;
        if (signal_type == TYPE_VOICED) {
            lag = p->pitch_l[k];
            if (k == 0 || (k == 2 && interp)) {
                // Re-whiten the past output with this subframe's filter
                int start = c->ltp_mem_length - lag - c->lpc_order - LTP_ORDER / 2;
                if (k == 2)
                    memcpy(&c->out_buf[c->ltp_mem_length], xq, 2 * (size_t)c->subfr_length * sizeof(int16_t));
                lpc_analysis_filter(&sltp[start], &c->out_buf[start + k * c->subfr_length], a_q12,
                                    c->ltp_mem_length - start, c->lpc_order);
                if (k == 0) // scale down to limit the dependence on earlier packets
                    inv_gain_q31 = lshift32(smulwb(inv_gain_q31, p->ltp_scale_q14), 2);
                for (int i = 0; i < lag + LTP_ORDER / 2; i++)
                    sltp_q15[sltp_buf_idx - i - 1] = smulwb(inv_gain_q31, sltp[c->ltp_mem_length - i - 1]);
            } else if (gain_adj_q16 != 1 << 16) {
                for (int i = 0; i < lag + LTP_ORDER / 2; i++)
                    sltp_q15[sltp_buf_idx - i - 1] = smulww(gain_adj_q16, sltp_q15[sltp_buf_idx - i - 1]);
            }

            // Long-term (pitch) prediction
            const int32_t *pred_lag = &sltp_q15[sltp_buf_idx - lag + LTP_ORDER / 2];
            for (int i = 0; i < c->subfr_length; i++, pred_lag++) {
                int32_t ltp_pred_q13 = 2;
                ltp_pred_q13 = smlawb(ltp_pred_q13, pred_lag[0], b_q14[0]);
                ltp_pred_q13 = smlawb(ltp_pred_q13, pred_lag[-1], b_q14[1]);
                ltp_pred_q13 = smlawb(ltp_pred_q13, pred_lag[-2], b_q14[2]);
                ltp_pred_q13 = smlawb(ltp_pred_q13, pred_lag[-3], b_q14[3]);
                ltp_pred_q13 = smlawb(ltp_pred_q13, pred_lag[-4], b_q14[4]);
                res_q14[i] = add32_ovflw(pexc[i], lshift32(ltp_pred_q13, 1));
                sltp_q15[sltp_buf_idx++] = lshift32(res_q14[i], 1);
            }
            pres = res_q14;
        }

        // Short-term (LPC) prediction, then the gain
        for (int i = 0; i < c->subfr_length; i++) {
            int32_t lpc_pred_q10 = c->lpc_order >> 1;
            for (int j = 0; j < c->lpc_order; j++)
                lpc_pred_q10 = smlawb(lpc_pred_q10, slpc_q14[MAX_ORDER + i - 1 - j], a_q12[j]);
            slpc_q14[MAX_ORDER + i] = add_sat32(pres[i], lshift_sat32(lpc_pred_q10, 4));
            pxq[i] = (int16_t)sat16(rshift_round(smulww(slpc_q14[MAX_ORDER + i], gain_q10), 8));
        }
        memmove(slpc_q14, &slpc_q14[c->subfr_length], MAX_ORDER * sizeof(int32_t));
        pexc += c->subfr_length;
        pxq += c->subfr_length;
    }
    memcpy(c->slpc_q14, slpc_q14, sizeof(c->slpc_q14));
}

// ---------------------------------------------------------------------------
// Lost and empty frames (4.4): the last frame's pitch and excitation carried
// on and faded out (silk_PLC), comfort noise shaped like the recent
// background (silk_CNG), and a fade from concealment back to real frames.

bool silk_conceal_like_1_3;

static const int16_t harm_att_q15[2] = { 32440, 31130 };     // 0.99, 0.95
static const int16_t rand_att_v_q15[2] = { 31130, 26214 };   // 0.95, 0.8
static const int16_t rand_att_uv_q15[2] = { 32440, 29491 };  // 0.99, 0.9

// Energy of a signal, with the right shift that keeps it in 32 bits.
static void sum_sqr_shift(int32_t *energy, int *shift, const int16_t *x, int len) // silk_sum_sqr_shift
{
    int shft = 31 - clz32(len), i;
    uint32_t nrg = (uint32_t)len; // first with the largest possible shift
    for (int pass = 0; pass < 2; pass++) {
        for (i = 0; i < len - 1; i += 2)
            nrg += ((uint32_t)(x[i] * x[i]) + (uint32_t)(x[i + 1] * x[i + 1])) >> shft;
        if (i < len)
            nrg += (uint32_t)(x[i] * x[i]) >> shft;
        if (pass == 0) { // then with room for two more bits
            shft = RT_MAX(0, shft + 3 - clz32((int32_t)nrg));
            nrg = 0;
        }
    }
    *shift = shft;
    *energy = (int32_t)nrg;
}

static void plc_reset(SilkChannel *c) // silk_PLC_Reset
{
    c->plc.pitch_l_q8 = c->frame_length << 7;
    c->plc.prev_gain_q16[0] = c->plc.prev_gain_q16[1] = 1 << 16;
    c->plc.subfr_length = 20;
    c->plc.nb_subfr = 2;
}

static void cng_reset(SilkChannel *c) // silk_CNG_Reset
{
    int step = 32767 / (c->lpc_order + 1), acc = 0;
    for (int i = 0; i < c->lpc_order; i++) {
        acc += step;
        c->cng.smth_nlsf_q15[i] = (int16_t)acc;
    }
    c->cng.smth_gain_q16 = 0;
    c->cng.rand_seed = 3176576;
}

// After a good frame: what a concealment would continue from (silk_PLC_update).
static void plc_update(SilkChannel *c, const FrameParams *p)
{
    SilkPlc *s = &c->plc;
    c->prev_signal_type = c->ind.signal_type;
    int32_t ltp_gain_q14 = 0;
    if (c->ind.signal_type == TYPE_VOICED) {
        // The pitch of the last subframe with a pitch pulse, the strongest one
        for (int j = 0; j * c->subfr_length < p->pitch_l[c->nb_subfr - 1] && j < c->nb_subfr; j++) {
            int32_t g = 0;
            for (int i = 0; i < LTP_ORDER; i++)
                g += p->ltp_coef_q14[(c->nb_subfr - 1 - j) * LTP_ORDER + i];
            if (g > ltp_gain_q14) {
                ltp_gain_q14 = g;
                s->pitch_l_q8 = p->pitch_l[c->nb_subfr - 1 - j] << 8;
            }
        }
        // A one-tap filter of that gain, kept within 0.7 to 0.95
        memset(s->ltp_coef_q14, 0, sizeof(s->ltp_coef_q14));
        s->ltp_coef_q14[LTP_ORDER / 2] = (int16_t)ltp_gain_q14;
        if (ltp_gain_q14 < 11469) {
            int32_t scale_q10 = (11469 << 10) / RT_MAX(ltp_gain_q14, 1);
            for (int i = 0; i < LTP_ORDER; i++)
                s->ltp_coef_q14[i] = (int16_t)(smulbb(s->ltp_coef_q14[i], scale_q10) >> 10);
        } else if (ltp_gain_q14 > 15565) {
            int32_t scale_q14 = (15565 << 14) / RT_MAX(ltp_gain_q14, 1);
            for (int i = 0; i < LTP_ORDER; i++)
                s->ltp_coef_q14[i] = (int16_t)(smulbb(s->ltp_coef_q14[i], scale_q14) >> 14);
        }
    } else {
        s->pitch_l_q8 = (18 * c->fs_khz) << 8;
        memset(s->ltp_coef_q14, 0, sizeof(s->ltp_coef_q14));
    }
    memcpy(s->prev_lpc_q12, p->pred_coef_q12[1], (size_t)c->lpc_order * sizeof(int16_t));
    s->prev_ltp_scale_q14 = (int16_t)p->ltp_scale_q14;
    s->prev_gain_q16[0] = p->gains_q16[c->nb_subfr - 2];
    s->prev_gain_q16[1] = p->gains_q16[c->nb_subfr - 1];
    s->subfr_length = c->subfr_length;
    s->nb_subfr = c->nb_subfr;
}

static void plc_conceal(SilkChannel *c, FrameParams *p, int16_t *frame) // silk_PLC_conceal
{
    SilkPlc *s = &c->plc;
    int16_t sltp[SILK_MAX_FRAME], a_q12[MAX_ORDER], exc_buf[2 * 80];
    int32_t sltp_q14[2 * SILK_MAX_FRAME];
    int32_t prev_gain_q10[2] = { s->prev_gain_q16[0] >> 6, s->prev_gain_q16[1] >> 6 };
    memset(sltp_q14, 0, sizeof(sltp_q14));
    if (c->first_frame_after_reset)
        memset(s->prev_lpc_q12, 0, sizeof(s->prev_lpc_q12));

    // Noise from the quieter of the last two subframes' excitation
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < c->subfr_length; i++)
            exc_buf[k * c->subfr_length + i] = (int16_t)sat16(
                smulww(c->exc_q14[i + (k + c->nb_subfr - 2) * c->subfr_length], prev_gain_q10[k]) >> 8);
    int32_t energy1, energy2;
    int shift1, shift2;
    sum_sqr_shift(&energy1, &shift1, exc_buf, c->subfr_length);
    sum_sqr_shift(&energy2, &shift2, exc_buf + c->subfr_length, c->subfr_length);
    const int32_t *rand_ptr = (energy1 >> shift2) < (energy2 >> shift1)
                                  ? &c->exc_q14[RT_MAX(0, (s->nb_subfr - 1) * s->subfr_length - 128)]
                                  : &c->exc_q14[RT_MAX(0, s->nb_subfr * s->subfr_length - 128)];

    // Attenuation, stronger from the second lost frame on
    int16_t *b_q14 = s->ltp_coef_q14, rand_scale_q14 = s->rand_scale_q14;
    int att = RT_MIN(1, c->loss_cnt);
    int32_t harm_gain_q15 = harm_att_q15[att];
    int32_t rand_gain_q15 = c->prev_signal_type == TYPE_VOICED ? rand_att_v_q15[att] : rand_att_uv_q15[att];
    bwexpander(s->prev_lpc_q12, c->lpc_order, 64881); // 0.99 in Q16
    memcpy(a_q12, s->prev_lpc_q12, (size_t)c->lpc_order * sizeof(int16_t));
    if (c->loss_cnt == 0) { // the first lost frame
        rand_scale_q14 = 1 << 14;
        if (c->prev_signal_type == TYPE_VOICED) { // less noise the more pitch there is
            for (int i = 0; i < LTP_ORDER; i++)
                rand_scale_q14 = (int16_t)(rand_scale_q14 - b_q14[i]);
            rand_scale_q14 = (int16_t)RT_MAX(3277, rand_scale_q14); // 0.2
            rand_scale_q14 = (int16_t)(smulbb(rand_scale_q14, s->prev_ltp_scale_q14) >> 14);
        } else { // less noise through filters of high gain
            int32_t inv_gain_q30 = lpc_inverse_pred_gain(s->prev_lpc_q12, c->lpc_order);
            int32_t down_scale_q30 = RT_MIN((1 << 30) >> 3, inv_gain_q30);
            down_scale_q30 = RT_MAX((1 << 30) >> 8, down_scale_q30) << 3;
            rand_gain_q15 = smulwb(down_scale_q30, rand_gain_q15) >> 14;
        }
    }

    // Re-whiten the past output into the pitch buffer
    int32_t rand_seed = s->rand_seed;
    int lag = rshift_round(s->pitch_l_q8, 8), sltp_buf_idx = c->ltp_mem_length;
    int idx = c->ltp_mem_length - lag - c->lpc_order - LTP_ORDER / 2;
    lpc_analysis_filter(&sltp[idx], &c->out_buf[idx], a_q12, c->ltp_mem_length - idx, c->lpc_order);
    int32_t inv_gain_q30 = RT_MIN(inverse32_varq(s->prev_gain_q16[1], 46), INT32_MAX >> 1);
    for (int i = idx + c->lpc_order; i < c->ltp_mem_length; i++)
        sltp_q14[i] = smulwb(inv_gain_q30, sltp[i]);

    // Pitch prediction plus scaled noise, fading, the lag drifting up
    for (int k = 0; k < c->nb_subfr; k++) {
        const int32_t *pred_lag = &sltp_q14[sltp_buf_idx - lag + LTP_ORDER / 2];
        for (int i = 0; i < c->subfr_length; i++, pred_lag++) {
            int32_t ltp_pred_q12 = 2;
            ltp_pred_q12 = smlawb(ltp_pred_q12, pred_lag[0], b_q14[0]);
            ltp_pred_q12 = smlawb(ltp_pred_q12, pred_lag[-1], b_q14[1]);
            ltp_pred_q12 = smlawb(ltp_pred_q12, pred_lag[-2], b_q14[2]);
            ltp_pred_q12 = smlawb(ltp_pred_q12, pred_lag[-3], b_q14[3]);
            ltp_pred_q12 = smlawb(ltp_pred_q12, pred_lag[-4], b_q14[4]);
            rand_seed = SILK_RAND(rand_seed);
            int r = (rand_seed >> 25) & 127;
            sltp_q14[sltp_buf_idx++] = lshift32(smlawb(ltp_pred_q12, rand_ptr[r], rand_scale_q14), 2);
        }
        for (int j = 0; j < LTP_ORDER; j++)
            b_q14[j] = (int16_t)(smulbb(harm_gain_q15, b_q14[j]) >> 15);
        if (!silk_conceal_like_1_3 || c->ind.signal_type != TYPE_NO_VOICE) // 1.3: hold the noise in silence
            rand_scale_q14 = (int16_t)(smulbb(rand_scale_q14, rand_gain_q15) >> 15);
        s->pitch_l_q8 = smlawb(s->pitch_l_q8, s->pitch_l_q8, 655); // + 1%
        s->pitch_l_q8 = RT_MIN(s->pitch_l_q8, (18 * c->fs_khz) << 8);
        lag = rshift_round(s->pitch_l_q8, 8);
    }

    // The last filter, at the last gain
    int32_t *slpc = &sltp_q14[c->ltp_mem_length - MAX_ORDER];
    memcpy(slpc, c->slpc_q14, sizeof(c->slpc_q14));
    for (int i = 0; i < c->frame_length; i++) {
        int32_t lpc_pred_q10 = c->lpc_order >> 1;
        for (int j = 0; j < c->lpc_order; j++)
            lpc_pred_q10 = smlawb(lpc_pred_q10, slpc[MAX_ORDER + i - j - 1], a_q12[j]);
        slpc[MAX_ORDER + i] = add_sat32(slpc[MAX_ORDER + i], lshift_sat32(lpc_pred_q10, 4));
        frame[i] = (int16_t)sat16(rshift_round(smulww(slpc[MAX_ORDER + i], prev_gain_q10[1]), 8));
    }
    memcpy(c->slpc_q14, &slpc[c->frame_length], sizeof(c->slpc_q14));

    s->rand_seed = rand_seed;
    s->rand_scale_q14 = rand_scale_q14;
    for (int i = 0; i < 4; i++)
        p->pitch_l[i] = lag;
}

// Fade a good frame in from the energy of the concealment before it.
static void plc_glue_frames(SilkChannel *c, int16_t *frame, int len) // silk_PLC_glue_frames
{
    SilkPlc *s = &c->plc;
    if (c->loss_cnt) {
        sum_sqr_shift(&s->conc_energy, &s->conc_energy_shift, frame, len);
        s->last_frame_lost = true;
        return;
    }
    if (s->last_frame_lost) {
        int32_t energy;
        int shift;
        sum_sqr_shift(&energy, &shift, frame, len);
        if (shift > s->conc_energy_shift)
            s->conc_energy >>= shift - s->conc_energy_shift;
        else if (shift < s->conc_energy_shift)
            energy >>= s->conc_energy_shift - shift;
        if (energy > s->conc_energy) {
            int32_t lz = clz32(s->conc_energy) - 1;
            s->conc_energy = lshift32(s->conc_energy, lz);
            energy >>= RT_MAX(24 - lz, 0);
            int32_t frac_q24 = s->conc_energy / RT_MAX(energy, 1);
            int32_t gain_q16 = lshift32(sqrt_approx(frac_q24), 4);
            int32_t slope_q16 = lshift32(((1 << 16) - gain_q16) / len, 2); // 4x steeper, not to miss onsets after DTX
            for (int i = 0; i < len; i++) {
                frame[i] = (int16_t)smulwb(gain_q16, frame[i]);
                gain_q16 += slope_q16;
                if (gain_q16 > 1 << 16)
                    break;
            }
        }
    }
    s->last_frame_lost = false;
}

static void cng(SilkChannel *c, const FrameParams *p, int16_t *frame, int len) // silk_CNG
{
    SilkCng *s = &c->cng;
    if (c->fs_khz != s->fs_khz) {
        cng_reset(c);
        s->fs_khz = c->fs_khz;
    }
    if (c->loss_cnt == 0 && c->prev_signal_type == TYPE_NO_VOICE) {
        // Follow the background: smoothed spectrum, excitation of the loudest subframe, smoothed gain
        for (int i = 0; i < c->lpc_order; i++)
            s->smth_nlsf_q15[i] = (int16_t)(s->smth_nlsf_q15[i]
                                            + smulwb((int32_t)c->prev_nlsf_q15[i] - s->smth_nlsf_q15[i], 16348));
        int32_t max_gain_q16 = 0;
        int subfr = 0;
        for (int i = 0; i < c->nb_subfr; i++) {
            if (p->gains_q16[i] > max_gain_q16) {
                max_gain_q16 = p->gains_q16[i];
                subfr = i;
            }
        }
        memmove(&s->exc_buf_q14[c->subfr_length], s->exc_buf_q14,
                (size_t)((c->nb_subfr - 1) * c->subfr_length) * sizeof(int32_t));
        memcpy(s->exc_buf_q14, &c->exc_q14[subfr * c->subfr_length], (size_t)c->subfr_length * sizeof(int32_t));
        for (int i = 0; i < c->nb_subfr; i++) {
            s->smth_gain_q16 += smulwb(p->gains_q16[i] - s->smth_gain_q16, 4634);
            if (!silk_conceal_like_1_3 && smulww(s->smth_gain_q16, 46396) > p->gains_q16[i]) // 3 dB above: faster
                s->smth_gain_q16 = p->gains_q16[i];
        }
    }

    if (!c->loss_cnt) {
        memset(s->synth_state, 0, (size_t)c->lpc_order * sizeof(int32_t));
        return;
    }
    // Noise at the background's level less what the concealment already has
    int32_t sig[SILK_MAX_FRAME + MAX_ORDER];
    int32_t gain_q16 = smulww(c->plc.rand_scale_q14, c->plc.prev_gain_q16[1]);
    if (gain_q16 >= 1 << 21 || s->smth_gain_q16 > 1 << 23) {
        gain_q16 = (gain_q16 >> 16) * (gain_q16 >> 16);
        gain_q16 = sub32_ovflw((s->smth_gain_q16 >> 16) * (s->smth_gain_q16 >> 16), lshift32(gain_q16, 5));
        gain_q16 = lshift32(sqrt_approx(gain_q16), 16);
    } else {
        gain_q16 = smulww(gain_q16, gain_q16);
        gain_q16 = sub32_ovflw(smulww(s->smth_gain_q16, s->smth_gain_q16), lshift32(gain_q16, 5));
        gain_q16 = lshift32(sqrt_approx(gain_q16), 8);
    }
    int32_t gain_q10 = gain_q16 >> 6;

    // Excitation drawn at random from the buffer (silk_CNG_exc)
    int mask = 255;
    while (mask > len)
        mask >>= 1;
    int32_t seed = s->rand_seed;
    for (int i = 0; i < len; i++) {
        seed = SILK_RAND(seed);
        sig[MAX_ORDER + i] = s->exc_buf_q14[(seed >> 24) & mask];
    }
    s->rand_seed = seed;

    int16_t a_q12[MAX_ORDER];
    nlsf2a(a_q12, s->smth_nlsf_q15, c->lpc_order);
    memcpy(sig, s->synth_state, sizeof(s->synth_state));
    for (int i = 0; i < len; i++) {
        int32_t lpc_pred_q10 = c->lpc_order >> 1;
        for (int j = 0; j < c->lpc_order; j++)
            lpc_pred_q10 = smlawb(lpc_pred_q10, sig[MAX_ORDER + i - 1 - j], a_q12[j]);
        sig[MAX_ORDER + i] = add_sat32(sig[MAX_ORDER + i], lshift_sat32(lpc_pred_q10, 4));
        frame[i] = (int16_t)sat16(frame[i] + sat16(rshift_round(smulww(sig[MAX_ORDER + i], gain_q10), 8)));
    }
    memcpy(s->synth_state, &sig[len], sizeof(s->synth_state));
}

static void decode_frame(SilkChannel *c, RangeDecoder *rc, int16_t *out, int cond) // silk_decode_frame
{
    FrameParams p;
    memset(&p, 0, sizeof(p));
    if (c->fs_khz != c->plc.fs_khz) {
        plc_reset(c);
        c->plc.fs_khz = c->fs_khz;
    }
    if (rc) {
        int16_t pulses[SILK_MAX_FRAME];
        decode_indices(c, rc, c->frames_decoded, false, cond);
        decode_pulses(rc, pulses, c->ind.signal_type, c->ind.quant_offset_type, c->frame_length);
        decode_parameters(c, &p, cond);
        decode_core(c, &p, out, pulses);
        plc_update(c, &p);
        c->loss_cnt = 0;
        c->prev_signal_type = c->ind.signal_type;
        c->first_frame_after_reset = false;
    } else {
        plc_conceal(c, &p, out);
        c->loss_cnt++;
    }

    int keep = c->ltp_mem_length - c->frame_length;
    memmove(c->out_buf, c->out_buf + c->frame_length, (size_t)keep * sizeof(int16_t));
    memcpy(c->out_buf + keep, out, (size_t)c->frame_length * sizeof(int16_t));
    cng(c, &p, out, c->frame_length);
    plc_glue_frames(c, out, c->frame_length);
    c->lag_prev = p.pitch_l[c->nb_subfr - 1];
}

// ---------------------------------------------------------------------------
// Stereo (4.2.7.1, 4.2.8)

static void stereo_decode_pred(RangeDecoder *rc, int32_t *pred_q13) // silk_stereo_decode_pred
{
    int ix[2][3];
    int n = rc_icdf(rc, stereo_pred_joint_iCDF, 8);
    ix[0][2] = n / 5;
    ix[1][2] = n - 5 * ix[0][2];
    for (n = 0; n < 2; n++) {
        ix[n][0] = rc_icdf(rc, uniform3_iCDF, 8);
        ix[n][1] = rc_icdf(rc, uniform5_iCDF, 8);
    }
    for (n = 0; n < 2; n++) {
        ix[n][0] += 3 * ix[n][2];
        int32_t low = stereo_pred_quant_Q13[ix[n][0]];
        int32_t step = smulwb(stereo_pred_quant_Q13[ix[n][0] + 1] - low, 6554); // 0.5 / 5 in Q16
        pred_q13[n] = smlabb(low, step, 2 * ix[n][1] + 1);
    }
    pred_q13[0] -= pred_q13[1];
}

// Mid/side to left/right; both signals start two samples back, in the
// buffers carried over from the last frame.
static void ms_to_lr(SilkDecoder *d, int16_t *x1, int16_t *x2, const int32_t *pred_q13, int fs_khz,
                     int len) // silk_stereo_MS_to_LR
{
    memcpy(x1, d->s_mid, 2 * sizeof(int16_t));
    memcpy(x2, d->s_side, 2 * sizeof(int16_t));
    memcpy(d->s_mid, &x1[len], 2 * sizeof(int16_t));
    memcpy(d->s_side, &x2[len], 2 * sizeof(int16_t));

    // Predict the side from the mid, interpolating from the last predictors over 8 ms
    int32_t pred0 = d->pred_prev_q13[0], pred1 = d->pred_prev_q13[1];
    int32_t denom_q16 = 65536 / (8 * fs_khz);
    int32_t delta0 = rshift_round(smulbb(pred_q13[0] - d->pred_prev_q13[0], denom_q16), 16);
    int32_t delta1 = rshift_round(smulbb(pred_q13[1] - d->pred_prev_q13[1], denom_q16), 16);
    for (int n = 0; n < len; n++) {
        if (n < 8 * fs_khz) {
            pred0 += delta0;
            pred1 += delta1;
        } else if (n == 8 * fs_khz) {
            pred0 = pred_q13[0];
            pred1 = pred_q13[1];
        }
        int32_t sum = lshift32(x1[n] + (int32_t)x1[n + 2] + lshift32(x1[n + 1], 1), 9); // Q11
        sum = smlawb(lshift32(x2[n + 1], 8), sum, pred0);                               // Q8
        sum = smlawb(sum, lshift32(x1[n + 1], 11), pred1);                              // Q8
        x2[n + 1] = (int16_t)sat16(rshift_round(sum, 8));
    }
    d->pred_prev_q13[0] = (int16_t)pred_q13[0];
    d->pred_prev_q13[1] = (int16_t)pred_q13[1];

    for (int n = 0; n < len; n++) {
        int32_t sum = x1[n + 1] + (int32_t)x2[n + 1], diff = x1[n + 1] - (int32_t)x2[n + 1];
        x1[n + 1] = (int16_t)sat16(sum);
        x2[n + 1] = (int16_t)sat16(diff);
    }
}

// ---------------------------------------------------------------------------
// One frame (silk_Decode)

int silk_decode(SilkDecoder *d, RangeDecoder *rc, int channels_api, int channels_internal, int internal_rate,
                int payload_ms, bool first, int16_t *out)
{
    SilkChannel *ch = d->ch;
    bool lost = !rc;
    int decode_only_middle = 0;
    int32_t ms_pred_q13[2] = { 0, 0 };

    if (first)
        for (int n = 0; n < channels_internal; n++)
            ch[n].frames_decoded = 0;
    if (channels_internal > d->channels_internal) // mono to stereo: start the side channel afresh
        channel_init(&ch[1]);
    bool stereo_to_mono = channels_internal == 1 && d->channels_internal == 2 && internal_rate == 1000 * ch[0].fs_khz;
    if (ch[0].frames_decoded == 0) {
        for (int n = 0; n < channels_internal; n++) {
            ch[n].frames_per_packet = payload_ms == 60 ? 3 : payload_ms == 40 ? 2 : 1;
            ch[n].nb_subfr = payload_ms == 10 || payload_ms == 0 ? 2 : 4;
            set_fs(&ch[n], (internal_rate >> 10) + 1);
        }
    }
    if (channels_api == 2 && channels_internal == 2 && (d->channels_api == 1 || d->channels_internal == 1)) {
        d->pred_prev_q13[0] = d->pred_prev_q13[1] = 0;
        d->s_side[0] = d->s_side[1] = 0;
        ch[1].resampler = ch[0].resampler;
    }
    d->channels_api = channels_api;
    d->channels_internal = channels_internal;

    if (ch[0].frames_decoded == 0 && !lost) {
        // Voice activity and redundancy flags for the whole packet (4.2.3, 4.2.4)
        for (int n = 0; n < channels_internal; n++) {
            for (int i = 0; i < ch[n].frames_per_packet; i++)
                ch[n].vad[i] = rc_bit_logp(rc, 1);
            ch[n].lbrr_flag = rc_bit_logp(rc, 1);
        }
        for (int n = 0; n < channels_internal; n++) {
            memset(ch[n].lbrr, 0, sizeof(ch[n].lbrr));
            if (!ch[n].lbrr_flag)
                continue;
            if (ch[n].frames_per_packet == 1) {
                ch[n].lbrr[0] = true;
            } else {
                int sym = rc_icdf(rc, ch[n].frames_per_packet == 2 ? LBRR_flags_2_iCDF : LBRR_flags_3_iCDF, 8) + 1;
                for (int i = 0; i < ch[n].frames_per_packet; i++)
                    ch[n].lbrr[i] = (sym >> i) & 1;
            }
        }
        // The low-bitrate redundancy only stands in for a lost packet: skip it
        for (int i = 0; i < ch[0].frames_per_packet; i++) {
            for (int n = 0; n < channels_internal; n++) {
                if (!ch[n].lbrr[i])
                    continue;
                int16_t pulses[SILK_MAX_FRAME];
                if (channels_internal == 2 && n == 0) {
                    stereo_decode_pred(rc, ms_pred_q13);
                    if (!ch[1].lbrr[i])
                        decode_only_middle = rc_icdf(rc, stereo_only_code_mid_iCDF, 8);
                }
                int cond = i > 0 && ch[n].lbrr[i - 1] ? CODE_CONDITIONALLY : CODE_INDEPENDENTLY;
                decode_indices(&ch[n], rc, i, true, cond);
                decode_pulses(rc, pulses, ch[n].ind.signal_type, ch[n].ind.quant_offset_type, ch[n].frame_length);
            }
        }
    }

    if (channels_internal == 2 && lost) {
        ms_pred_q13[0] = d->pred_prev_q13[0];
        ms_pred_q13[1] = d->pred_prev_q13[1];
    } else if (channels_internal == 2) {
        stereo_decode_pred(rc, ms_pred_q13);
        decode_only_middle = ch[1].vad[ch[0].frames_decoded] ? 0 : rc_icdf(rc, stereo_only_code_mid_iCDF, 8);
    }
    if (channels_internal == 2 && !decode_only_middle && d->prev_decode_only_middle) {
        // The side channel resumes: clear its prediction memory
        SilkChannel *s = &ch[1];
        memset(s->out_buf, 0, sizeof(s->out_buf));
        memset(s->slpc_q14, 0, sizeof(s->slpc_q14));
        s->lag_prev = 100;
        s->last_gain_index = 10;
        s->prev_signal_type = TYPE_NO_VOICE;
        s->first_frame_after_reset = true;
    }

    int16_t tmp[2][SILK_MAX_FRAME + 2];
    int len = 0;
    bool has_side = lost ? !d->prev_decode_only_middle : !decode_only_middle;
    for (int n = 0; n < channels_internal; n++) {
        if (n == 0 || has_side) {
            int frame = ch[0].frames_decoded - n, cond;
            if (frame <= 0)
                cond = CODE_INDEPENDENTLY;
            else if (n > 0 && d->prev_decode_only_middle)
                cond = CODE_INDEPENDENTLY_NO_LTP_SCALING;
            else
                cond = CODE_CONDITIONALLY;
            decode_frame(&ch[n], rc, &tmp[n][2], cond);
            len = ch[n].frame_length;
        } else {
            memset(&tmp[n][2], 0, (size_t)len * sizeof(int16_t));
        }
        ch[n].frames_decoded++;
    }

    if (channels_api == 2 && channels_internal == 2) {
        ms_to_lr(d, tmp[0], tmp[1], ms_pred_q13, ch[0].fs_khz, len);
    } else {
        memcpy(tmp[0], d->s_mid, 2 * sizeof(int16_t));
        memcpy(d->s_mid, &tmp[0][len], 2 * sizeof(int16_t));
    }

    // To 48 kHz; the output lags one sample behind the decoded signal
    int n_out = len * 48 / ch[0].fs_khz;
    int16_t res[960];
    for (int n = 0; n < RT_MIN(channels_api, channels_internal); n++) {
        resample(&ch[n].resampler, channels_api == 2 ? res : out, &tmp[n][1], len);
        if (channels_api == 2)
            for (int i = 0; i < n_out; i++)
                out[n + 2 * i] = res[i];
    }
    if (channels_api == 2 && channels_internal == 1) {
        if (stereo_to_mono) {
            resample(&ch[1].resampler, res, &tmp[0][1], len);
            for (int i = 0; i < n_out; i++)
                out[1 + 2 * i] = res[i];
        } else {
            for (int i = 0; i < n_out; i++)
                out[1 + 2 * i] = out[2 * i];
        }
    }
    if (lost) // let the gain fall freely after a loss
        for (int n = 0; n < channels_internal; n++)
            ch[n].last_gain_index = 10;
    else
        d->prev_decode_only_middle = decode_only_middle;
    return n_out;
}
