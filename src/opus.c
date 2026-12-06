// SPDX-License-Identifier: BSD-3-Clause
// Follows the Opus reference decoder (libopus, RFC 6716), under its licence: see NOTICE.
// opus.c - Opus packets and frames. See opus.h. Section numbers refer to
// RFC 6716; the flow follows the reference decoder's opus_decoder.c.
#include "opus.h"

enum { MODE_SILK = 1, MODE_HYBRID, MODE_CELT };

// Samples per frame at 48 kHz, from the configuration in the TOC byte (3.1).
static int frame_samples(int toc)
{
    if (toc & 0x80) // CELT: 2.5, 5, 10 or 20 ms
        return 120 << ((toc >> 3) & 3);
    if ((toc & 0x60) == 0x60) // hybrid: 10 or 20 ms
        return toc & 0x08 ? 960 : 480;
    int s = (toc >> 3) & 3; // SILK: 10, 20, 40 or 60 ms
    return s == 3 ? 2880 : 480 << s;
}

// A frame length: one byte below 252, else two (3.2.1).
static int parse_size(const uint8_t *p, int len, int *size)
{
    if (len < 1)
        return -1;
    if (p[0] < 252) {
        *size = p[0];
        return 1;
    }
    if (len < 2)
        return -1;
    *size = 4 * p[1] + p[0];
    return 2;
}

bool opus_parse(const uint8_t *data, size_t size, OpusPacket *p)
{
    if (size < 1 || size > 1 << 20)
        return false;
    int len = (int)size - 1, count, last = len;
    const uint8_t *d = data + 1;
    p->toc = data[0];
    p->frame_samples = frame_samples(p->toc);
    switch (p->toc & 3) {
    case 0: // one frame
        count = 1;
        break;
    case 1: // two frames of the same size
        count = 2;
        if (len & 1)
            return false;
        last = p->size[0] = len / 2;
        break;
    case 2: { // two frames, the first one's size given
        count = 2;
        int n = parse_size(d, len, &p->size[0]);
        if (n < 0)
            return false;
        len -= n;
        d += n;
        if (p->size[0] > len)
            return false;
        last = len - p->size[0];
        break;
    }
    default: { // up to 48 frames, sizes given unless all equal, then padding (3.2.5)
        if (len < 1)
            return false;
        int flags = *d++;
        len--;
        count = flags & 0x3f;
        if (count == 0 || count * p->frame_samples > OPUS_MAX_SAMPLES)
            return false;
        if (flags & 0x40) {
            int b;
            do {
                if (len <= 0)
                    return false;
                b = *d++;
                len--;
                len -= b == 255 ? 254 : b;
            } while (b == 255);
        }
        if (len < 0)
            return false;
        if (flags & 0x80) {
            last = len;
            for (int i = 0; i < count - 1; i++) {
                int n = parse_size(d, len, &p->size[i]);
                if (n < 0)
                    return false;
                len -= n;
                d += n;
                if (p->size[i] > len)
                    return false;
                last -= n + p->size[i];
            }
            if (last < 0)
                return false;
        } else {
            last = len / count;
            if (last * count != len)
                return false;
            for (int i = 0; i < count - 1; i++)
                p->size[i] = last;
        }
        break;
    }
    }
    if (last > 1275)
        return false;
    p->size[count - 1] = last;
    p->count = count;
    for (int i = 0; i < count; i++) {
        p->frame[i] = d;
        d += p->size[i];
    }
    return true;
}

int opus_packet_samples(const uint8_t *data, size_t len)
{
    OpusPacket p;
    return opus_parse(data, len, &p) ? p.count * p.frame_samples : 0;
}

void opus_init(OpusDecoder *d, int channels)
{
    memset(d, 0, sizeof(*d));
    d->channels = channels;
    silk_init(&d->silk);
    celt_init(&d->celt, channels);
}

// The 2.5 ms cross-fade between two versions of the same audio (smooth_fade).
static void smooth_fade(const float *in1, const float *in2, float *out, int overlap, int channels)
{
    const float *window = celt_window();
    for (int c = 0; c < channels; c++) {
        for (int i = 0; i < overlap; i++) {
            float w = window[i] * window[i];
            out[i * channels + c] = w * in2[i * channels + c] + (1.0f - w) * in1[i * channels + c];
        }
    }
}

// One frame of a packet, or with no data (len <= 1) a concealed one, as the
// reference's opus_decode_frame. Returns the samples per channel.
static int decode_frame(OpusDecoder *d, const uint8_t *data, int len, float *pcm, int frame_size)
{
    enum { F20 = 960, F10 = 480, F5 = 240, F2_5 = 120 };
    int ch = d->channels, audiosize, mode, bandwidth;
    RangeDecoder dec;
    if (frame_size < F2_5)
        return -1;
    frame_size = RT_MIN(frame_size, 2880);
    if (len <= 1) { // empty (DTX) or lost: conceal no more than the packet said
        data = NULL;
        frame_size = RT_MIN(frame_size, d->frame_size);
    }
    if (data) {
        audiosize = d->frame_size;
        mode = d->mode;
        bandwidth = d->bandwidth;
        rc_init(&dec, data, (uint32_t)len);
    } else {
        audiosize = frame_size;
        mode = d->prev_mode;
        bandwidth = 0;
        if (mode == 0) { // nothing to go on yet
            memset(pcm, 0, (size_t)audiosize * (size_t)ch * sizeof(float));
            return audiosize;
        }
        if (audiosize > F20) { // conceal in pieces of 20 ms
            for (int left = audiosize; left > 0;) {
                int got = decode_frame(d, NULL, 0, pcm, RT_MIN(left, F20));
                if (got <= 0)
                    return -1;
                pcm += got * ch;
                left -= got;
            }
            return frame_size;
        }
        if (audiosize < F20) {
            if (audiosize > F10)
                audiosize = F10;
            else if (mode != MODE_SILK && audiosize > F5 && audiosize < F10)
                audiosize = F5;
        }
    }

    // Switching to or from CELT without a redundant frame: conceal 5 ms of
    // the old mode to fade from
    float transition_pcm[F5 * 2];
    bool transition = data && d->prev_mode > 0
                   && ((mode == MODE_CELT && d->prev_mode != MODE_CELT && !d->prev_redundancy)
                       || (mode != MODE_CELT && d->prev_mode == MODE_CELT));
    if (transition && mode == MODE_CELT)
        decode_frame(d, NULL, 0, transition_pcm, RT_MIN(F5, audiosize));
    if (audiosize > frame_size)
        return -1;
    frame_size = audiosize;

    // SILK
    if (mode != MODE_CELT) {
        if (d->prev_mode == MODE_CELT)
            silk_init(&d->silk);
        int payload_ms = RT_MAX(10, audiosize / 48);
        if (data) {
            d->silk_channels = d->stream_channels;
            d->silk_rate = mode == MODE_HYBRID || bandwidth >= 3 ? 16000 : bandwidth == 2 ? 12000 : 8000;
        }
        for (int done = 0; done < frame_size;) {
            int got = silk_decode(&d->silk, data ? &dec : NULL, ch, d->silk_channels, d->silk_rate, payload_ms,
                                  done == 0, d->pcm16 + done * ch);
            if (got <= 0) { // can't happen; be safe
                memset(d->pcm16 + done * ch, 0, (size_t)(frame_size - done) * (size_t)ch * sizeof(int16_t));
                break;
            }
            done += got;
        }
    }

    // A redundant CELT frame smoothing a switch (4.5.1)
    int redundancy = 0, celt_to_silk = 0, redundancy_bytes = 0;
    if (data && mode != MODE_CELT && rc_tell(&dec) + 17 + 20 * (d->mode == MODE_HYBRID) <= 8 * len) {
        redundancy = mode == MODE_HYBRID ? rc_bit_logp(&dec, 12) : 1;
        if (redundancy) {
            celt_to_silk = rc_bit_logp(&dec, 1);
            redundancy_bytes = mode == MODE_HYBRID ? (int)rc_uint(&dec, 256) + 2 : len - ((rc_tell(&dec) + 7) >> 3);
            len -= redundancy_bytes;
            if (len * 8 < rc_tell(&dec)) {
                len = 0;
                redundancy_bytes = 0;
                redundancy = 0;
            }
            dec.storage -= (uint32_t)redundancy_bytes; // its raw bits end before the redundant frame
        }
    }
    int start_band = mode != MODE_CELT ? 17 : 0;
    if (redundancy)
        transition = false;
    if (transition && mode != MODE_CELT)
        decode_frame(d, NULL, 0, transition_pcm, RT_MIN(F5, audiosize));
    if (bandwidth) {
        static const int end_bands[6] = { 21, 13, 17, 17, 19, 21 };
        d->celt.end = end_bands[bandwidth];
    }
    d->celt.stream_channels = d->stream_channels;

    float redundant_audio[F5 * 2];
    if (redundancy && celt_to_silk) {
        d->celt.start = 0;
        celt_decode(&d->celt, data + len, redundancy_bytes, redundant_audio, F5, NULL);
    }
    d->celt.start = start_band;

    // CELT
    if (mode != MODE_SILK) {
        if (mode != d->prev_mode && d->prev_mode > 0 && !d->prev_redundancy)
            celt_reset(&d->celt);
        celt_decode(&d->celt, data, len, pcm, RT_MIN(F20, frame_size), data ? &dec : NULL);
    } else {
        static const uint8_t silence[2] = { 0xff, 0xff };
        memset(pcm, 0, (size_t)frame_size * (size_t)ch * sizeof(float));
        if (d->prev_mode == MODE_HYBRID && !(redundancy && celt_to_silk && d->prev_redundancy)) {
            d->celt.start = 0; // let the CELT MDCT fade out: decode a silence frame
            celt_decode(&d->celt, silence, 2, pcm, F2_5, NULL);
        }
    }
    if (mode != MODE_CELT)
        for (int i = 0; i < frame_size * ch; i++)
            pcm[i] = pcm[i] + (1.f / 32768.f) * d->pcm16[i];

    if (redundancy && !celt_to_silk) { // fade into the redundant frame at the end
        celt_reset(&d->celt);
        d->celt.start = 0;
        celt_decode(&d->celt, data + len, redundancy_bytes, redundant_audio, F5, NULL);
        smooth_fade(pcm + ch * (frame_size - F2_5), redundant_audio + ch * F2_5, pcm + ch * (frame_size - F2_5), F2_5,
                    ch);
    }
    if (redundancy && celt_to_silk) { // start with the redundant frame, then fade out of it
        for (int i = 0; i < F2_5 * ch; i++)
            pcm[i] = redundant_audio[i];
        smooth_fade(redundant_audio + ch * F2_5, pcm + ch * F2_5, pcm + ch * F2_5, F2_5, ch);
    }
    if (transition) {
        if (audiosize >= F5) {
            for (int i = 0; i < ch * F2_5; i++)
                pcm[i] = transition_pcm[i];
            smooth_fade(transition_pcm + ch * F2_5, pcm + ch * F2_5, pcm + ch * F2_5, F2_5, ch);
        } else {
            smooth_fade(transition_pcm, pcm, pcm, F2_5, ch);
        }
    }
    d->prev_mode = mode;
    d->prev_redundancy = redundancy && !celt_to_silk;
    return audiosize;
}

int opus_decode(OpusDecoder *d, const uint8_t *data, size_t len, float *pcm)
{
    OpusPacket p;
    if (!opus_parse(data, len, &p))
        return -1;
    int toc = p.toc;
    d->mode = toc & 0x80 ? MODE_CELT : (toc & 0x60) == 0x60 ? MODE_HYBRID : MODE_SILK;
    if (toc & 0x80) // bandwidth, 1 (narrow) to 5 (full)
        d->bandwidth = ((toc >> 5) & 3) == 0 ? 1 : 2 + ((toc >> 5) & 3);
    else if ((toc & 0x60) == 0x60)
        d->bandwidth = toc & 0x10 ? 5 : 4;
    else
        d->bandwidth = 1 + ((toc >> 5) & 3);
    d->frame_size = p.frame_samples;
    d->stream_channels = toc & 4 ? 2 : 1;
    int n = 0;
    for (int f = 0; f < p.count; f++) {
        float *out = pcm + n * d->channels;
        int got = decode_frame(d, p.frame[f], p.size[f], out, OPUS_MAX_SAMPLES - n);
        if (got <= 0) { // can't happen for a parsed packet; keep the timing anyway
            got = p.frame_samples;
            memset(out, 0, (size_t)got * (size_t)d->channels * sizeof(float));
        }
        n += got;
    }
    return n;
}
