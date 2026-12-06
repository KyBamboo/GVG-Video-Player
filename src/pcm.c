// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// pcm.c - uncompressed audio into float. See pcm.h.
#include "pcm.h"

// ---------------------------------------------------------------------------
// Layout

void pcm_finish(PcmFormat *f)
{
    // WAVE's order for each count, FLAC's choice of speakers for it
    static const uint32_t masks[PCM_MAX_CHANNELS + 1] = { 0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3f, 0x70f, 0x63f };
    f->stored = f->channels;
    for (int i = 0; i < PCM_MAX_CHANNELS; i++)
        f->order[i] = (uint8_t)i;
    if (!f->mask && f->channels <= PCM_MAX_CHANNELS)
        f->mask = masks[f->channels];
}

uint32_t pcm_block_bytes(const PcmFormat *f)
{
    // A group of two frames per channel: 4 bytes of top bits per channel, then a byte or two of low bits
    if (f->kind == PCM_DVD20)
        return 5u * f->channels;
    if (f->kind == PCM_DVD24)
        return 6u * f->channels;
    return (uint32_t)f->stored * f->bytes;
}

uint32_t pcm_block_frames(const PcmFormat *f)
{
    return f->kind == PCM_DVD20 || f->kind == PCM_DVD24 ? 2 : 1;
}

const char *pcm_name(const PcmFormat *f)
{
    switch (f->kind) {
    case PCM_FLOAT: return "PCM float";
    case PCM_ALAW: return "A-law";
    case PCM_MULAW: return "mu-law";
    case PCM_DVD20:
    case PCM_DVD24: return "LPCM";
    default: return "PCM";
    }
}

void pcm_output_format(const PcmFormat *f, WAVEFORMATEXTENSIBLE *w)
{
    static const GUID subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
    memset(w, 0, sizeof(*w));
    w->Format.nChannels = f->channels;
    w->Format.nSamplesPerSec = f->rate;
    w->Format.wBitsPerSample = 32;
    w->Format.nBlockAlign = (WORD)(f->channels * 4);
    w->Format.nAvgBytesPerSec = f->rate * w->Format.nBlockAlign;
    if (f->channels <= 2) {
        w->Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    } else {
        w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        w->Samples.wValidBitsPerSample = 32;
        w->dwChannelMask = f->mask;
        w->SubFormat = subtype_float;
    }
}

// ---------------------------------------------------------------------------
// WAVEFORMATEX

static uint32_t field(const uint8_t *p, int n, bool big)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint32_t)p[i] << (8 * (big ? n - 1 - i : i));
    return v;
}

static int popcount(uint32_t v)
{
    int n = 0;
    for (; v; v &= v - 1)
        n++;
    return n;
}

bool pcm_from_wave(const uint8_t *w, size_t n, bool big, PcmFormat *f)
{
    if (n < 14)
        return false;
    memset(f, 0, sizeof(*f));
    uint32_t tag = field(w, 2, big), channels = field(w + 2, 2, big), rate = field(w + 4, 4, big),
             align = field(w + 12, 2, big), bits = n >= 16 ? field(w + 14, 2, big) : 0, mask = 0;
    if (tag == WAVE_FORMAT_EXTENSIBLE) {
        // the subformat's own tag, with the rest of the GUID that says it is one
        static const uint8_t tail[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 };
        if (n < 40 || memcmp(w + 28, tail, 12))
            return false;
        tag = field(w + 24, 4, big);
        mask = field(w + 20, 4, big);
    }
    if (!channels || channels > PCM_MAX_CHANNELS || !rate)
        return false;
    // The container: what the block alignment says, if that fits the bits (24 bits in 32 happen).
    uint32_t per = align && !(align % channels) ? align / channels : 0, bytes = (bits + 7) / 8;
    switch (tag) {
    case WAVE_FORMAT_PCM:
        if (!bytes)
            bytes = per;
        if (per > bytes && per <= 8)
            bytes = per;
        if (!bytes || bytes > 8)
            return false;
        f->kind = bytes == 1 ? PCM_UINT : PCM_INT;
        break;
    case WAVE_FORMAT_IEEE_FLOAT:
        if (bits != 32 && bits != 64)
            return false;
        f->kind = PCM_FLOAT;
        break;
    case WAVE_FORMAT_ALAW:
    case WAVE_FORMAT_MULAW:
        if (bits && bits != 8)
            return false;
        f->kind = tag == WAVE_FORMAT_ALAW ? PCM_ALAW : PCM_MULAW;
        bytes = 1;
        bits = 8;
        break;
    default:
        return false;
    }
    f->bytes = (uint8_t)bytes;
    f->bits = (uint8_t)(bits ? bits : bytes * 8);
    f->big_endian = big;
    f->channels = (uint8_t)channels;
    f->rate = rate;
    f->mask = popcount(mask) == (int)channels ? mask : 0;
    pcm_finish(f);
    return true;
}

bool pcm_layout_by_name(const uint8_t *name, int bits, PcmFormat *f)
{
    static const struct { char name[5]; uint8_t kind, bits; bool big; } kinds[] = {
        { "NONE", PCM_INT, 0, true },     { "twos", PCM_INT, 0, true },     { "sowt", PCM_INT, 0, false },
        { "raw ", PCM_UINT, 0, true },    { "in24", PCM_INT, 24, true },    { "in32", PCM_INT, 32, true },
        { "fl32", PCM_FLOAT, 32, true },  { "FL32", PCM_FLOAT, 32, true },  { "fl64", PCM_FLOAT, 64, true },
        { "FL64", PCM_FLOAT, 64, true },  { "alaw", PCM_ALAW, 8, true },    { "ALAW", PCM_ALAW, 8, true },
        { "ulaw", PCM_MULAW, 8, true },   { "ULAW", PCM_MULAW, 8, true },
    };
    for (size_t i = 0; i < RT_COUNTOF(kinds); i++)
        if (!memcmp(name, kinds[i].name, 4)) {
            f->kind = kinds[i].kind;
            f->big_endian = kinds[i].big;
            f->bits = (uint8_t)(kinds[i].bits ? kinds[i].bits : bits);
            f->bytes = (uint8_t)((f->bits + 7) / 8);
            if (f->kind == PCM_UINT && f->bytes > 1) // 'raw ' over 8 bits is signed
                f->kind = PCM_INT;
            return f->bits >= 1 && f->bytes <= 8;
        }
    return false;
}

// ---------------------------------------------------------------------------
// Samples

// ITU-T G.711, as 16-bit values.
static inline int mulaw(uint8_t code)
{
    int v = (uint8_t)~code, s = (((v & 15) << 3) + 0x84) << (v >> 4 & 7);
    return v & 0x80 ? 0x84 - s : s - 0x84;
}

static inline int alaw(uint8_t code)
{
    int v = code ^ 0x55, e = v >> 4 & 7, m = (v & 15) << 4, s = e ? (m + 0x108) << (e - 1) : m + 8;
    return v & 0x80 ? s : -s;
}

static inline float keep_finite(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    return (u & 0x7f800000) == 0x7f800000 ? 0.0f : x;
}

static inline float read_f32(const uint8_t *p, bool big)
{
    uint32_t u = field(p, 4, big);
    float x;
    memcpy(&x, &u, 4);
    return keep_finite(x);
}

static inline float read_f64(const uint8_t *p, bool big)
{
    uint64_t u = 0;
    for (int i = 0; i < 8; i++)
        u |= (uint64_t)p[i] << (8 * (big ? 7 - i : i));
    double x;
    memcpy(&x, &u, 8);
    return keep_finite((float)x);
}

// Every output channel of every frame through `expr`, p at its sample.
#define EACH_SAMPLE(expr)                                        \
    for (size_t i = 0; i < blocks; i++, src += frame)            \
        for (int c = 0; c < ch; c++) {                           \
            const uint8_t *p = src + (size_t)order[c] * size;    \
            *dst++ = (expr);                                     \
        }

// DVD-Video's groups: for two frames, the top 16 bits of each sample, big-endian, in order; then
// the rest of each in the same order: bytes for 24 bits, two to a byte (high nibble first) for 20.
static void decode_dvd(const PcmFormat *f, const uint8_t *src, size_t blocks, float *dst)
{
    int samples = 2 * f->channels;
    size_t block = pcm_block_bytes(f);
    bool nibbles = f->kind == PCM_DVD20;
    float scale = 1.0f / 2147483648.0f;
    for (size_t b = 0; b < blocks; b++, src += block) {
        const uint8_t *low = src + 2 * samples;
        for (int k = 0; k < samples; k++) {
            uint32_t rest = nibbles ? (uint32_t)((k & 1 ? low[k / 2] : low[k / 2] >> 4) & 15) << 12 : (uint32_t)low[k] << 8;
            uint32_t u = (uint32_t)src[2 * k] << 24 | (uint32_t)src[2 * k + 1] << 16 | rest;
            *dst++ = (float)(int32_t)u * scale;
        }
    }
}

void pcm_decode(const PcmFormat *f, const uint8_t *src, size_t blocks, float *dst)
{
    int ch = f->channels;
    size_t size = f->bytes, frame = pcm_block_bytes(f);
    bool big = f->big_endian;
    const uint8_t *order = f->order;
    // Of a container over 4 bytes only the top 4 count, for a float's precision.
    size_t top4 = big || size <= 4 ? 0 : size - 4;
    switch (f->kind) {
    case PCM_UINT:
        EACH_SAMPLE((float)((int)p[big ? 0 : size - 1] - 128) / 128.0f)
        break;
    case PCM_INT:
        if (size == 1) {
            EACH_SAMPLE((float)(int8_t)p[0] / 128.0f)
        } else if (size == 2 && !big) {
            EACH_SAMPLE((float)(int16_t)(p[0] | p[1] << 8) / 32768.0f)
        } else if (size == 2) {
            EACH_SAMPLE((float)(int16_t)(p[1] | p[0] << 8) / 32768.0f)
        } else if (size == 3) {
            EACH_SAMPLE((float)(int32_t)(big ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8
                                             : (uint32_t)p[2] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 8)
                        / 2147483648.0f)
        } else {
            EACH_SAMPLE((float)(int32_t)field(p + top4, 4, big) / 2147483648.0f)
        }
        break;
    case PCM_FLOAT:
        if (size == 4) {
            EACH_SAMPLE(read_f32(p, big))
        } else {
            EACH_SAMPLE(read_f64(p, big))
        }
        break;
    case PCM_ALAW:
        EACH_SAMPLE((float)alaw(p[0]) / 32768.0f)
        break;
    case PCM_MULAW:
        EACH_SAMPLE((float)mulaw(p[0]) / 32768.0f)
        break;
    default:
        decode_dvd(f, src, blocks, dst);
        break;
    }
}
