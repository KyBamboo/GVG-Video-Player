// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_ac3.c - native AC-3 and E-AC-3 files (.ac3, .eac3, .ec3): our
// syncframe scanner and decoder (ac3.c).
//
// Opening indexes every access unit (an independent syncframe with the
// substreams that follow it), resynchronising over damage, which gives
// exact durations and seeking. The decoder outputs each unit one unit late
// (for transient pre-noise processing), so reading pairs every output with
// the unit before.
#include "media.h"
#include "ac3.h"

#define SCAN_BUFFER (1 << 20)
#define MAX_UNIT (64 * 1024) // an independent frame and its substreams; frames are at most 4 KB

typedef struct Ac3Source {
    AudioSource base;
    HANDLE file;
    uint32_t *offsets; // access units
    uint32_t *sizes;
    uint32_t count, cap;
    int channels, rate, spu; // samples per unit
    Ac3Decoder *dec;
    WAVEFORMATEXTENSIBLE wfx;
    uint32_t next;     // the unit to decode next
    int64_t held_unit; // the unit the decoder holds back, -1 if none
    bool flushed;
    uint32_t damaged;
    uint8_t unit[MAX_UNIT];
    float pcm[AC3_MAX_SAMPLES * AC3_MAX_CHANNELS];
} Ac3Source;

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// ---------------------------------------------------------------------------
// Scanning

typedef struct Scan {
    HANDLE file;
    uint64_t size;
    uint8_t *buf;
    uint64_t base; // file offset of buf[0]
    uint32_t len;
} Scan;

// Up to n bytes at pos (fewer at the end of the file), valid until the next
// call; *got says how many.
static const uint8_t *peek(Scan *s, uint64_t pos, uint32_t n, uint32_t *got)
{
    if (pos >= s->size)
        return NULL;
    n = (uint32_t)RT_MIN((uint64_t)n, s->size - pos);
    if (pos < s->base || pos + n > s->base + s->len) {
        uint32_t want = (uint32_t)RT_MIN((uint64_t)SCAN_BUFFER, s->size - pos);
        if (!read_at(s->file, pos, s->buf, want))
            return NULL;
        s->base = pos;
        s->len = want;
    }
    *got = n;
    return s->buf + (pos - s->base);
}

// The access unit at pos: its size, 0 if none starts there.
static uint32_t unit_at(Scan *s, uint64_t pos, Ac3Header *h)
{
    uint32_t got;
    const uint8_t *p = peek(s, pos, MAX_UNIT, &got);
    return p ? (uint32_t)ac3_parse_unit(p, got, h) : 0;
}

// A unit followed by two more of the same sample rate (or the end of the
// file): a real stream rather than a stray sync pattern.
static bool stream_at(Scan *s, uint64_t pos, Ac3Header *first)
{
    uint32_t size = unit_at(s, pos, first);
    if (!size)
        return false;
    uint64_t p = pos + size;
    for (int k = 0; k < 2 && p < s->size; k++) {
        Ac3Header h;
        uint32_t n = unit_at(s, p, &h);
        if (!n || h.sample_rate != first->sample_rate)
            return false;
        p += n;
    }
    return true;
}

static bool add_unit(Ac3Source *s, uint64_t pos, uint32_t size)
{
    if (s->count == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 4096;
        s->offsets = rt_realloc(s->offsets, s->cap * sizeof(*s->offsets));
        s->sizes = rt_realloc(s->sizes, s->cap * sizeof(*s->sizes));
        if (!s->offsets || !s->sizes)
            return false;
    }
    s->offsets[s->count] = (uint32_t)pos;
    s->sizes[s->count++] = size;
    return true;
}

static bool ac3_extension(const wchar_t *path)
{
    const wchar_t *dot = NULL;
    for (const wchar_t *p = path; *p; p++) {
        if (*p == L'.')
            dot = p + 1;
        else if (*p == L'\\' || *p == L'/')
            dot = NULL;
    }
    if (!dot)
        return false;
    char ext[8];
    int n = 0;
    for (; dot[n] && n < 7; n++)
        ext[n] = (char)(dot[n] >= L'A' && dot[n] <= L'Z' ? dot[n] + 32 : dot[n]);
    ext[n] = 0;
    static const char *const known[] = { "ac3", "eac3", "ec3", "a52" };
    for (size_t i = 0; i < RT_COUNTOF(known); i++) {
        const char *a = known[i], *b = ext;
        while (*a && *a == *b)
            a++, b++;
        if (!*a && !*b)
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// AudioSource

static MediaStatus ac_read(AudioSource *as, AudioChunk *out)
{
    Ac3Source *s = (Ac3Source *)as;
    memset(out, 0, sizeof(*out));
    for (;;) {
        int n;
        int64_t unit = s->held_unit;
        if (s->next < s->count) {
            uint32_t i = s->next++;
            size_t used = 0;
            bool damaged = false;
            n = 0;
            if (read_at(s->file, s->offsets[i], s->unit, s->sizes[i]))
                n = ac3_decode(s->dec, s->unit, s->sizes[i], &used, s->pcm, &damaged);
            if ((!used || damaged) && s->damaged++ < 3)
                rt_log("ac3: unit %u is damaged", i);
            if (!used) { // unreadable: what the decoder held comes out as silence, and it starts over
                ac3_reset(s->dec);
                n = s->held_unit >= 0 ? s->spu : 0;
                memset(s->pcm, 0, sizeof(float) * (size_t)n * (size_t)s->channels);
                s->held_unit = -1;
            } else {
                s->held_unit = i;
            }
        } else if (!s->flushed) {
            s->flushed = true;
            n = ac3_flush(s->dec, s->pcm);
            s->held_unit = -1;
        } else {
            return MEDIA_EOF;
        }
        if (n <= 0 || unit < 0)
            continue;
        out->pts = rt_muldiv64(unit * s->spu, HNS_PER_SEC, s->rate);
        out->data = (const uint8_t *)s->pcm;
        out->size = (uint32_t)((size_t)n * (size_t)s->channels * sizeof(float));
        return MEDIA_OK;
    }
}

static void ac_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

// Decoding restarts a unit early: its second half overlaps the target's.
static bool ac_seek(AudioSource *as, int64_t pts)
{
    Ac3Source *s = (Ac3Source *)as;
    int64_t target = rt_muldiv64(pts < 0 ? 0 : pts, s->rate, HNS_PER_SEC);
    uint32_t f = (uint32_t)(target / s->spu);
    if (f >= s->count || pts >= s->base.duration)
        return false;
    ac3_reset(s->dec);
    s->next = f ? f - 1 : 0;
    s->held_unit = -1;
    s->flushed = false;
    return true;
}

static void ac_close(AudioSource *as)
{
    Ac3Source *s = (Ac3Source *)as;
    if (!s)
        return;
    if (s->damaged > 3)
        rt_log("ac3: %u damaged units in all", s->damaged);
    if (s->file)
        CloseHandle(s->file);
    ac3_destroy(s->dec);
    rt_free(s->offsets);
    rt_free(s->sizes);
    rt_free(s);
}

static const AudioSourceVtbl ac3_vtbl = { ac_read, ac_release, ac_seek, ac_close };

MediaStatus ac3_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return MEDIA_UNSUPPORTED;
    LARGE_INTEGER size;
    uint8_t head[2];
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 8 || size.QuadPart >= 0xffffffffLL ||
        (!ac3_extension(path) && (!read_at(file, 0, head, 2) || head[0] != 0x0b || head[1] != 0x77))) {
        CloseHandle(file); // not named as AC-3, and doesn't start like it
        return MEDIA_UNSUPPORTED;
    }
    Ac3Source *s = rt_alloc(sizeof(*s));
    s->base.vt = &ac3_vtbl;
    s->base.backend = "GVG AC-3";
    s->file = file;
    s->held_unit = -1;
    Scan sc = { file, (uint64_t)size.QuadPart, rt_alloc(SCAN_BUFFER), 0, 0 };

    // The stream starts within the first 64 KB (some files have junk first).
    Ac3Header first;
    uint64_t pos = 0;
    while (pos < 65536 && pos + 8 <= sc.size && !stream_at(&sc, pos, &first))
        pos++;
    if (pos >= 65536 || pos + 8 > sc.size) {
        rt_free(sc.buf);
        ac_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    // Index every unit, resynchronising over damage.
    uint32_t gaps = 0;
    while (pos + 8 <= sc.size) {
        Ac3Header h;
        uint32_t n = unit_at(&sc, pos, &h);
        if (n && h.sample_rate == first.sample_rate) {
            if (!add_unit(s, pos, n))
                break;
            pos += n;
            continue;
        }
        uint64_t p = pos + 1;
        while (p + 8 <= sc.size && !stream_at(&sc, p, &h))
            p++;
        if (p + 8 > sc.size)
            break;
        gaps++;
        pos = p;
    }
    rt_free(sc.buf);
    if (gaps)
        rt_log("ac3: %u gaps between frames (damaged or spliced stream)", gaps);
    if (!s->count) {
        ac_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    s->channels = first.channels;
    s->rate = first.sample_rate;
    s->spu = first.blocks * 256;
    s->dec = ac3_create(first.mask);
    rt_snprintf(s->base.codec, sizeof(s->base.codec), first.eac3 ? "E-AC-3" : "AC-3");
    WAVEFORMATEXTENSIBLE *w = &s->wfx;
    w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    w->Format.nChannels = (WORD)s->channels;
    w->Format.nSamplesPerSec = (DWORD)s->rate;
    w->Format.wBitsPerSample = 32;
    w->Format.nBlockAlign = (WORD)(s->channels * 4);
    w->Format.nAvgBytesPerSec = w->Format.nSamplesPerSec * w->Format.nBlockAlign;
    w->Format.cbSize = sizeof(*w) - sizeof(WAVEFORMATEX);
    w->Samples.wValidBitsPerSample = 32;
    w->dwChannelMask = first.mask;
    static const GUID subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
    w->SubFormat = subtype_float;
    s->base.format = &w->Format;
    s->base.duration = rt_muldiv64((int64_t)s->count * s->spu, HNS_PER_SEC, s->rate);
    rt_log("ac3: %s, %d Hz, %d channels (mask 0x%x), %d kbit/s, %u units of %d samples", s->base.codec, s->rate,
           s->channels, first.mask, first.bitrate, s->count, s->spu);
    *out = &s->base;
    return MEDIA_OK;
}
