// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_pcm.c - files that are nothing but uncompressed audio: RIFF WAVE
// (with RIFX, RF64/BW64 and Sony Wave64, its variants past 4 GB and in big
// endian), AIFF and AIFC, Sun/NeXT AU. See pcm.c for the samples.
//
// Finding the data is all there is to it, and these files are often not quite
// right: a program that was recording when it stopped leaves a size of 0 or
// all ones, so such a size means "up to the end of the file", as does one
// past it. Chunks in a RIFF file may come in any order. Compressed audio in a
// RIFF file (MP3, AC-3, ADPCM...) isn't ours: the next backend tries it.
#include "media.h"
#include "pcm.h"

#define CHUNK_FRAMES 4096 // output per read
#define UNKNOWN UINT64_MAX

typedef struct PcmSource {
    AudioSource base;
    HANDLE file;
    PcmFormat fmt;
    uint64_t data_pos, blocks, next; // in blocks
    uint32_t block, block_frames;
    uint8_t *raw;
    float *pcm;
    WAVEFORMATEXTENSIBLE wfx;
} PcmSource;

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// ---------------------------------------------------------------------------
// AudioSource

static MediaStatus pcm_read(AudioSource *as, AudioChunk *out)
{
    PcmSource *s = (PcmSource *)as;
    memset(out, 0, sizeof(*out));
    if (s->next >= s->blocks)
        return MEDIA_EOF;
    uint32_t blocks = (uint32_t)RT_MIN(s->blocks - s->next, (uint64_t)(CHUNK_FRAMES / s->block_frames));
    if (!read_at(s->file, s->data_pos + s->next * s->block, s->raw, blocks * s->block))
        return MEDIA_EOF; // cut short since it was opened, or unreadable
    pcm_decode(&s->fmt, s->raw, blocks, s->pcm);
    out->pts = rt_muldiv64((int64_t)(s->next * s->block_frames), HNS_PER_SEC, s->fmt.rate);
    out->data = (const uint8_t *)s->pcm;
    out->size = blocks * s->block_frames * s->fmt.channels * (uint32_t)sizeof(float);
    s->next += blocks;
    return MEDIA_OK;
}

static void pcm_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

static bool pcm_seek(AudioSource *as, int64_t pts)
{
    PcmSource *s = (PcmSource *)as;
    uint64_t block = (uint64_t)rt_muldiv64(pts < 0 ? 0 : pts, s->fmt.rate, HNS_PER_SEC) / s->block_frames;
    if (block >= s->blocks)
        return false;
    s->next = block;
    return true;
}

static void pcm_close(AudioSource *as)
{
    PcmSource *s = (PcmSource *)as;
    if (!s)
        return;
    CloseHandle(s->file);
    rt_free(s->raw);
    rt_free(s->pcm);
    rt_free(s);
}

static const AudioSourceVtbl pcm_vtbl = { pcm_read, pcm_release, pcm_seek, pcm_close };

// ---------------------------------------------------------------------------
// The containers. Each finds the format and the data's place and size
// (UNKNOWN: to the end of the file); false: not uncompressed audio we read.

typedef struct Found {
    PcmFormat fmt;
    bool have_fmt, have_data;
    uint64_t pos, size;
} Found;

static uint64_t le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static uint64_t be(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 8 | p[i];
    return v;
}

static bool ascii_id(const uint8_t *p)
{
    for (int i = 0; i < 4; i++)
        if (p[i] < 0x20 || p[i] > 0x7e)
            return false;
    return true;
}

// RIFF: chunks of a 4-byte id and size, padded to even sizes. RIFX is RIFF
// in big endian, samples too. RF64 and BW64 keep the sizes that don't fit in
// a "ds64" chunk that comes first.
static bool parse_riff(HANDLE file, uint64_t file_size, const uint8_t *head, bool big, bool wide, Found *o)
{
    uint64_t riff = big ? be(head + 4, 4) : le(head + 4, 4), data64 = UNKNOWN;
    bool riff_unknown = !riff || riff == 0xffffffff;
    for (uint64_t off = 12; off + 8 <= file_size;) {
        uint8_t h[8], b[64];
        if (!read_at(file, off, h, 8))
            break;
        uint64_t size = big ? be(h + 4, 4) : le(h + 4, 4);
        if (wide && !memcmp(h, "ds64", 4) && size >= 24 && read_at(file, off + 8, b, 24)) {
            data64 = le(b + 8, 8);
        } else if (!memcmp(h, "fmt ", 4) && !o->have_fmt) {
            uint32_t n = (uint32_t)RT_MIN(size, (uint64_t)sizeof(b));
            if (!read_at(file, off + 8, b, n) || !pcm_from_wave(b, n, big, &o->fmt))
                return false;
            o->have_fmt = true;
        } else if (!memcmp(h, "data", 4) && !o->have_data) {
            o->have_data = true;
            o->pos = off + 8;
            o->size = size;
            if (wide && size == 0xffffffff)
                o->size = data64;
            else if (size == 0xffffffff || (!size && riff_unknown))
                o->size = UNKNOWN;
            if (o->size == UNKNOWN)
                return o->have_fmt; // nothing can be told to come after it
        }
        if (o->have_fmt && o->have_data)
            return true;
        uint64_t real = !memcmp(h, "data", 4) && o->size != UNKNOWN ? o->size : size, next = off + 8 + real;
        // Padded, as chunks should be; some writers don't.
        if (real & 1) {
            uint8_t id[4];
            if (!read_at(file, next + 1, id, 4) || ascii_id(id))
                next++;
        }
        off = next;
    }
    return o->have_fmt && o->have_data;
}

// Sony Wave64: the same with 16-byte GUIDs for ids and 8-byte sizes that
// include the header, aligned to 8 bytes.
static bool parse_w64(HANDLE file, uint64_t file_size, Found *o)
{
    static const uint8_t tail[12] = { 0xf3, 0xac, 0xd3, 0x11, 0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a };
    for (uint64_t off = 40; off + 24 <= file_size;) {
        uint8_t h[24], b[64];
        if (!read_at(file, off, h, 24))
            break;
        uint64_t size = le(h + 16, 8);
        if (size < 24)
            break;
        if (!memcmp(h + 4, tail, 12) && !memcmp(h, "fmt ", 4) && !o->have_fmt) {
            uint32_t n = (uint32_t)RT_MIN(size - 24, (uint64_t)sizeof(b));
            if (!read_at(file, off + 24, b, n) || !pcm_from_wave(b, n, false, &o->fmt))
                return false;
            o->have_fmt = true;
        } else if (!memcmp(h + 4, tail, 12) && !memcmp(h, "data", 4) && !o->have_data) {
            o->have_data = true;
            o->pos = off + 24;
            o->size = size - 24;
        }
        if (o->have_fmt && o->have_data)
            return true;
        off += (size + 7) & ~(uint64_t)7;
    }
    return false;
}

// AIFF and AIFC: big-endian chunks, as RIFF. COMM's rate is an 80-bit float.
static bool parse_aiff(HANDLE file, uint64_t file_size, bool aifc, Found *o)
{
    uint64_t frames = 0;
    for (uint64_t off = 12; off + 8 <= file_size;) {
        uint8_t h[8], b[32];
        if (!read_at(file, off, h, 8))
            break;
        uint64_t size = be(h + 4, 4);
        if (!memcmp(h, "COMM", 4) && !o->have_fmt) {
            if (size < 18 || !read_at(file, off + 8, b, 18 + (aifc && size >= 22 ? 4 : 0)))
                return false;
            PcmFormat *f = &o->fmt;
            int channels = (int)be(b, 2), bits = (int)be(b + 6, 2), exponent = (int)be(b + 8, 2) & 0x7fff;
            frames = be(b + 2, 4);
            double rate = rt_ldexp((double)be(b + 10, 8), exponent - 16383 - 63);
            memset(f, 0, sizeof(*f));
            if (!pcm_layout_by_name(aifc && size >= 22 ? b + 18 : (const uint8_t *)"NONE", bits, f))
                return false;
            if (channels < 1 || channels > PCM_MAX_CHANNELS || rate < 1 || rate > 4e9)
                return false;
            f->channels = (uint8_t)channels;
            f->rate = (uint32_t)(rate + 0.5);
            pcm_finish(f);
            o->have_fmt = true;
        } else if (!memcmp(h, "SSND", 4) && !o->have_data) {
            if ((size && size < 8) || !read_at(file, off + 8, b, 8))
                return false;
            o->have_data = true;
            o->pos = off + 16 + be(b, 4); // past the offset field's zeros
            o->size = size ? size - 8 - RT_MIN(size - 8, be(b, 4)) : UNKNOWN;
        }
        if (o->have_fmt && o->have_data) {
            uint64_t block = (uint64_t)o->fmt.channels * o->fmt.bytes;
            if (frames && o->size != UNKNOWN && frames * block < o->size)
                o->size = frames * block;
            return true;
        }
        off += 8 + size + (size & 1);
    }
    return false;
}

// Sun/NeXT AU: six big-endian fields, then the data at the offset they say.
static bool parse_au(const uint8_t *head, Found *o)
{
    static const struct { uint8_t kind, bytes; } encodings[28] = {
        [1] = { PCM_MULAW, 1 }, [2] = { PCM_INT, 1 },   [3] = { PCM_INT, 2 },   [4] = { PCM_INT, 3 },
        [5] = { PCM_INT, 4 },   [6] = { PCM_FLOAT, 4 }, [7] = { PCM_FLOAT, 8 }, [27] = { PCM_ALAW, 1 },
    };
    uint64_t pos = be(head + 4, 4), size = be(head + 8, 4), encoding = be(head + 12, 4), rate = be(head + 16, 4),
             channels = be(head + 20, 4);
    if (pos < 24 || encoding >= 28 || !encodings[encoding].bytes || !rate || !channels || channels > PCM_MAX_CHANNELS)
        return false;
    PcmFormat *f = &o->fmt;
    memset(f, 0, sizeof(*f));
    f->kind = encodings[encoding].kind;
    f->bytes = encodings[encoding].bytes;
    f->bits = (uint8_t)(f->bytes * 8);
    f->big_endian = true;
    f->channels = (uint8_t)channels;
    f->rate = (uint32_t)rate;
    pcm_finish(f);
    o->pos = pos;
    o->size = size == 0xffffffff ? UNKNOWN : size;
    return true;
}

MediaStatus pcm_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return MEDIA_UNSUPPORTED;
    LARGE_INTEGER size;
    uint8_t head[40];
    Found f;
    memset(&f, 0, sizeof(f));
    const char *container = NULL;
    bool ok = false;
    if (GetFileSizeEx(file, &size) && (uint64_t)size.QuadPart >= sizeof(head) && read_at(file, 0, head, sizeof(head))) {
        uint64_t n = (uint64_t)size.QuadPart;
        static const uint8_t w64_riff[16] = { 'r', 'i', 'f', 'f', 0x2e, 0x91, 0xcf, 0x11, 0xa5, 0xd6, 0x28, 0xdb, 0x04, 0xc1, 0x00, 0x00 };
        static const uint8_t w64_wave[16] = { 'w', 'a', 'v', 'e', 0xf3, 0xac, 0xd3, 0x11, 0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a };
        if (!memcmp(head + 8, "WAVE", 4) && !memcmp(head, "RIFF", 4)) {
            container = "WAV";
            ok = parse_riff(file, n, head, false, false, &f);
        } else if (!memcmp(head + 8, "WAVE", 4) && !memcmp(head, "RIFX", 4)) {
            container = "RIFX";
            ok = parse_riff(file, n, head, true, false, &f);
        } else if (!memcmp(head + 8, "WAVE", 4) && (!memcmp(head, "RF64", 4) || !memcmp(head, "BW64", 4))) {
            container = "RF64";
            ok = parse_riff(file, n, head, false, true, &f);
        } else if (!memcmp(head, w64_riff, 16) && !memcmp(head + 24, w64_wave, 16)) {
            container = "Wave64";
            ok = parse_w64(file, n, &f);
        } else if (!memcmp(head, "FORM", 4) && (!memcmp(head + 8, "AIFF", 4) || !memcmp(head + 8, "AIFC", 4))) {
            container = head[11] == 'F' ? "AIFF" : "AIFC";
            ok = parse_aiff(file, n, head[11] == 'C', &f);
        } else if (!memcmp(head, ".snd", 4)) {
            container = "AU";
            ok = parse_au(head, &f);
        }
    }
    uint64_t room = ok && (uint64_t)size.QuadPart > f.pos ? (uint64_t)size.QuadPart - f.pos : 0;
    if (!ok || !room) {
        if (container && !ok)
            rt_log("pcm: %s, not uncompressed audio we read", container);
        CloseHandle(file);
        return MEDIA_UNSUPPORTED;
    }
    PcmSource *s = rt_alloc(sizeof(*s));
    if (!s) {
        CloseHandle(file);
        return MEDIA_ERROR;
    }
    s->base.vt = &pcm_vtbl;
    s->base.backend = "GVG PCM";
    s->file = file;
    s->fmt = f.fmt;
    s->block = pcm_block_bytes(&s->fmt);
    s->block_frames = pcm_block_frames(&s->fmt);
    s->data_pos = f.pos;
    s->blocks = (f.size == UNKNOWN || f.size > room ? room : f.size) / s->block;
    s->raw = rt_alloc((size_t)(CHUNK_FRAMES / s->block_frames) * s->block);
    s->pcm = rt_alloc((size_t)CHUNK_FRAMES * s->fmt.channels * sizeof(float));
    if (!s->raw || !s->pcm) {
        pcm_close(&s->base);
        return MEDIA_ERROR;
    }
    pcm_output_format(&s->fmt, &s->wfx);
    s->base.format = &s->wfx.Format;
    s->base.duration = rt_muldiv64((int64_t)(s->blocks * s->block_frames), HNS_PER_SEC, s->fmt.rate);
    rt_strcpy(s->base.codec, sizeof(s->base.codec), pcm_name(&s->fmt));
    rt_log("pcm: %s, %u Hz, %d channels, %d bits, %llu frames", container, (unsigned)s->fmt.rate, s->fmt.channels,
           s->fmt.bits, (unsigned long long)(s->blocks * s->block_frames));
    *out = &s->base;
    return MEDIA_OK;
}
