// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_mp3.c - native MP3 files: our MPEG audio frame scanner (ID3v2 tags,
// Xing/Info and LAME headers, resynchronisation over junk) and Layer III
// decoder (mp3.c), which decodes Layers I and II too. Free-format streams
// (no bit rate in their headers) return MEDIA_UNSUPPORTED so that Media
// Foundation decodes them instead.
//
// Opening indexes every frame, which gives exact durations and seeking for
// VBR files too. The decoder's own delay (529 samples) is trimmed, and with a
// LAME header also the encoder delay and padding (gapless playback).
#include "media.h"
#include "mp3.h"

#define SCAN_BUFFER (1 << 20)
#define MAX_FRAME 2048         // largest Layer I-III frame is 1728 bytes (free format excluded)
#define FIXED_MASK 0xfffe0c00u // sync, version, layer, sampling frequency: equal in every frame
#define DECODER_DELAY 529     // Layer III: the IMDCT's overlap and the synthesis filterbank
#define L12_DECODER_DELAY 0   // Layers I and II

typedef struct Mp3Source {
    AudioSource base;
    HANDLE file;
    uint32_t *offsets; // audio frames; a Xing/Info/VBRI frame is not one
    uint16_t *sizes;
    uint32_t count, cap;
    int channels, rate, spf;
    int64_t skip;  // samples dropped at the start: encoder delay + decoder delay
    int64_t total; // samples after the skip
    Mp3Decoder *dec;
    WAVEFORMATEX wfx;
    uint32_t next;
    int discard; // frames decoded only to refill the bit reservoir and filters after a seek
    uint32_t damaged; // frames with damaged data so far
    uint8_t frame[MAX_FRAME];
    float pcm[MP3_MAX_SAMPLES * 2], out[MP3_MAX_SAMPLES * 2];
} Mp3Source;

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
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

// n bytes at pos (n <= MAX_FRAME), valid until the next call; NULL past the end.
static const uint8_t *peek(Scan *s, uint64_t pos, uint32_t n)
{
    if (pos + n > s->size)
        return NULL;
    if (pos < s->base || pos + n > s->base + s->len) {
        uint32_t want = (uint32_t)RT_MIN((uint64_t)SCAN_BUFFER, s->size - pos);
        if (!read_at(s->file, pos, s->buf, want))
            return NULL;
        s->base = pos;
        s->len = want;
    }
    return s->buf + (pos - s->base);
}

// A complete frame at pos whose fixed header bits match (any, if fixed is 0).
static bool frame_at(Scan *s, uint64_t pos, uint32_t fixed, Mp3Header *h)
{
    const uint8_t *p = peek(s, pos, 4);
    return p && (!fixed || (be32(p) & FIXED_MASK) == fixed) && mp3_parse_header(p, h) && h->frame_size
        && pos + (uint64_t)h->frame_size <= s->size;
}

// A frame followed by two more of the same stream (or the end of the file):
// a real stream rather than a stray sync pattern.
static bool stream_at(Scan *s, uint64_t pos, uint32_t *fixed)
{
    Mp3Header h;
    if (!frame_at(s, pos, 0, &h))
        return false;
    uint32_t f = be32(peek(s, pos, 4)) & FIXED_MASK;
    uint64_t p = pos + (uint64_t)h.frame_size;
    for (int k = 0; k < 2 && p < s->size; k++) {
        if (!frame_at(s, p, f, &h))
            return false;
        p += (uint64_t)h.frame_size;
    }
    *fixed = f;
    return true;
}

// The next frame at or after pos that is followed by another (or ends the
// file), skipping tags and damage; 0 if there is none.
static uint64_t resync(Scan *s, uint64_t pos, uint32_t fixed)
{
    for (; pos + 4 <= s->size; pos++) {
        const uint8_t *p = peek(s, pos, 4);
        if (!p)
            return 0;
        Mp3Header h;
        if (p[0] != 0xff || (be32(p) & FIXED_MASK) != fixed || !frame_at(s, pos, fixed, &h))
            continue;
        uint64_t n = pos + (uint64_t)h.frame_size;
        if (n == s->size || frame_at(s, n, fixed, &h))
            return pos;
    }
    return 0;
}

static uint64_t skip_id3v2(Scan *s, uint64_t pos)
{
    const uint8_t *p;
    while ((p = peek(s, pos, 10)) && p[0] == 'I' && p[1] == 'D' && p[2] == '3') {
        uint32_t size = (uint32_t)(p[6] & 0x7f) << 21 | (uint32_t)(p[7] & 0x7f) << 14 | (uint32_t)(p[8] & 0x7f) << 7
                      | (p[9] & 0x7f);
        pos += 10 + (uint64_t)size + (p[5] & 0x10 ? 10 : 0); // header, tag, footer
    }
    return pos;
}

static bool add_frame(Mp3Source *s, uint64_t pos, int size)
{
    if (s->count == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 4096;
        s->offsets = rt_realloc(s->offsets, s->cap * sizeof(*s->offsets));
        s->sizes = rt_realloc(s->sizes, s->cap * sizeof(*s->sizes));
        if (!s->offsets || !s->sizes)
            return false;
    }
    s->offsets[s->count] = (uint32_t)pos;
    s->sizes[s->count++] = (uint16_t)size;
    return true;
}

// A Xing/Info or VBRI header in the first frame marks it as a tag, not
// audio. LAME and FFmpeg extend Xing with the encoder delay and padding.
static bool read_vbr_tag(Scan *sc, uint64_t pos, int size, int *delay, int *padding)
{
    const uint8_t *p = peek(sc, pos, (uint32_t)size);
    Mp3Header h;
    if (!p || !mp3_parse_header(p, &h))
        return false;
    if (size >= 40 && !memcmp(p + 36, "VBRI", 4))
        return true;
    int side = mp3_side_info_size(&h);
    for (int off = 4 + side; off <= 6 + side; off += 2) {
        if (off + 8 > size || (memcmp(p + off, "Xing", 4) && memcmp(p + off, "Info", 4)))
            continue;
        uint32_t flags = be32(p + off + 4);
        int q = off + 8 + (flags & 1 ? 4 : 0) + (flags & 2 ? 4 : 0) + (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
        if (q + 24 <= size && (!memcmp(p + q, "LAME", 4) || !memcmp(p + q, "Lavf", 4) || !memcmp(p + q, "Lavc", 4))) {
            *delay = p[q + 21] << 4 | p[q + 22] >> 4;
            *padding = (p[q + 22] & 15) << 8 | p[q + 23];
        }
        return true;
    }
    return false;
}

static bool mpeg_audio_extension(const wchar_t *path)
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
    static const char *const known[] = { "mp3", "mp2", "mp1", "mpa", "mpga" };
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

// Decode frame i into s->out in the stream's channel count; damaged or
// unreadable frames become silence.
static void decode_frame(Mp3Source *s, uint32_t i)
{
    int n = s->spf;
    Mp3Header h;
    bool ok = read_at(s->file, s->offsets[i], s->frame, s->sizes[i]) && mp3_parse_header(s->frame, &h)
           && h.samples == n;
    if (i > 0 && s->offsets[i] != s->offsets[i - 1] + s->sizes[i - 1])
        mp3_discontinuity(s->dec);
    // A stream cut out of a longer one starts with frames whose bit
    // reservoir is missing: silence, but not worth a log line.
    if (ok && mp3_decode(s->dec, s->frame, s->sizes[i], s->pcm) == MP3_DAMAGED && s->discard == 0
        && s->damaged++ < 3)
        rt_log("mp3: frame %u is damaged", i);
    if (!ok) {
        memset(s->out, 0, (size_t)n * (size_t)s->channels * sizeof(float));
    } else if (h.channels == s->channels) {
        memcpy(s->out, s->pcm, (size_t)n * (size_t)s->channels * sizeof(float));
    } else if (h.channels == 1) { // mono frame in a stereo stream
        for (int k = 0; k < n; k++)
            s->out[2 * k] = s->out[2 * k + 1] = s->pcm[k];
    } else {
        for (int k = 0; k < n; k++)
            s->out[k] = (s->pcm[2 * k] + s->pcm[2 * k + 1]) * 0.5f;
    }
}

static MediaStatus mp_read(AudioSource *as, AudioChunk *out)
{
    Mp3Source *s = (Mp3Source *)as;
    memset(out, 0, sizeof(*out));
    for (;;) {
        if (s->next >= s->count)
            return MEDIA_EOF;
        uint32_t i = s->next++;
        decode_frame(s, i);
        if (s->discard > 0) {
            s->discard--;
            continue;
        }
        int64_t first = (int64_t)i * s->spf - s->skip; // stream position of the frame's first sample
        int64_t from = first < 0 ? -first : 0, to = RT_MIN((int64_t)s->spf, s->total - first);
        if (to <= 0)
            return MEDIA_EOF;
        if (from >= to)
            continue;
        out->pts = rt_muldiv64(first + from, HNS_PER_SEC, s->rate);
        out->data = (const uint8_t *)(s->out + from * s->channels);
        out->size = (uint32_t)((to - from) * s->channels * (int64_t)sizeof(float));
        return MEDIA_OK;
    }
}

static void mp_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

// main_data_begin of frame i and the size of its own main data.
static bool frame_main_data(Mp3Source *s, uint32_t i, int *begin, int *size)
{
    uint8_t b[8];
    Mp3Header h;
    if (!read_at(s->file, s->offsets[i], b, sizeof(b)) || !mp3_parse_header(b, &h))
        return false;
    int pos = h.crc ? 6 : 4;
    *begin = h.lsf ? b[pos] : (b[pos] << 1 | b[pos + 1] >> 7);
    *size = s->sizes[i] - pos - mp3_side_info_size(&h);
    return true;
}

// First frame to decode so that frame f comes out right: frame f - 1 must
// decode too (its second half overlaps f), and both need the earlier frames
// their main data reaches back into.
static uint32_t preroll_start(Mp3Source *s, uint32_t f)
{
    if (f == 0)
        return 0;
    uint32_t start = f - 1;
    for (uint32_t k = f - 1; k <= f; k++) {
        int need, size;
        if (!frame_main_data(s, k, &need, &size))
            continue;
        uint32_t j = k;
        while (need > 0 && j > 0) {
            int begin;
            if (!frame_main_data(s, --j, &begin, &size))
                break;
            need -= size;
        }
        if (j < start)
            start = j;
    }
    return start;
}

static bool mp_seek(AudioSource *as, int64_t pts)
{
    Mp3Source *s = (Mp3Source *)as;
    int64_t target = rt_muldiv64(pts < 0 ? 0 : pts, s->rate, HNS_PER_SEC) + s->skip;
    uint32_t f = (uint32_t)(target / s->spf);
    if (f >= s->count || pts >= s->base.duration)
        return false;
    uint32_t start = preroll_start(s, f);
    mp3_reset(s->dec);
    s->next = start;
    s->discard = (int)(f - start);
    return true;
}

static void mp_close(AudioSource *as)
{
    Mp3Source *s = (Mp3Source *)as;
    if (!s)
        return;
    if (s->damaged > 3)
        rt_log("mp3: %u damaged frames in all", s->damaged);
    if (s->file)
        CloseHandle(s->file);
    mp3_destroy(s->dec);
    rt_free(s->offsets);
    rt_free(s->sizes);
    rt_free(s);
}

static const AudioSourceVtbl mp3_vtbl = { mp_read, mp_release, mp_seek, mp_close };

MediaStatus mp3_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return MEDIA_UNSUPPORTED;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 4 || size.QuadPart >= 0xffffffffLL) {
        CloseHandle(file);
        return MEDIA_UNSUPPORTED;
    }
    Mp3Source *s = rt_alloc(sizeof(*s));
    s->base.vt = &mp3_vtbl;
    s->base.backend = "GVG MP3";
    s->file = file;
    Scan sc = { file, (uint64_t)size.QuadPart, rt_alloc(SCAN_BUFFER), 0, 0 };

    // The stream starts after any ID3v2 tags; a file named as MPEG audio
    // may also have some junk before its first frame.
    uint64_t pos = skip_id3v2(&sc, 0), limit = pos + (mpeg_audio_extension(path) ? 256 * 1024 : 1);
    uint32_t fixed = 0;
    while (pos < limit && pos + 4 <= sc.size && !stream_at(&sc, pos, &fixed))
        pos++;
    Mp3Header first;
    if (!fixed || !frame_at(&sc, pos, fixed, &first)) {
        rt_free(sc.buf);
        mp_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    // Index every frame, resynchronising over tags (ID3v1, APE) and damage.
    int delay = -1, padding = 0;
    Mp3Header h;
    while (pos + 4 <= sc.size) {
        if (frame_at(&sc, pos, fixed, &h)) {
            bool tag = s->count == 0 && read_vbr_tag(&sc, pos, h.frame_size, &delay, &padding);
            if (!tag && !add_frame(s, pos, h.frame_size))
                break;
            pos += (uint64_t)h.frame_size;
        } else if (!(pos = resync(&sc, pos + 1, fixed))) {
            break;
        }
    }
    rt_free(sc.buf);
    uint32_t gaps = 0;
    for (uint32_t i = 1; i < s->count; i++)
        gaps += s->offsets[i] != s->offsets[i - 1] + s->sizes[i - 1];
    if (gaps)
        rt_log("mp3: %u gaps between frames (damaged or spliced stream)", gaps);
    if (!s->count) {
        mp_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    s->channels = first.channels;
    s->rate = first.sample_rate;
    s->spf = first.samples;
    int64_t samples = (int64_t)s->count * s->spf;
    int decoder_delay = first.layer == 3 ? DECODER_DELAY : L12_DECODER_DELAY;
    s->skip = decoder_delay;
    s->total = samples - decoder_delay;
    if (delay >= 0 && delay + padding < samples) {
        s->skip = delay + decoder_delay;
        s->total = samples - delay - padding;
        if (s->skip + s->total > samples)
            s->total = samples - s->skip;
    }
    if (!(s->dec = mp3_create())) {
        mp_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    rt_snprintf(s->base.codec, sizeof(s->base.codec), "MP%d", first.layer);
    s->base.backend = first.layer == 3 ? "GVG MP3" : first.layer == 2 ? "GVG MP2" : "GVG MP1";
    WAVEFORMATEX *w = &s->wfx;
    w->wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    w->nChannels = (WORD)s->channels;
    w->nSamplesPerSec = (DWORD)s->rate;
    w->wBitsPerSample = 32;
    w->nBlockAlign = (WORD)(s->channels * 4);
    w->nAvgBytesPerSec = w->nSamplesPerSec * w->nBlockAlign;
    s->base.format = w;
    s->base.duration = rt_muldiv64(s->total, HNS_PER_SEC, s->rate);
    rt_log("mp3: MPEG-%s Layer %s, %d Hz, %d channels, %u frames%s", first.mpeg25 ? "2.5" : first.lsf ? "2" : "1",
           first.layer == 3 ? "III" : first.layer == 2 ? "II" : "I", s->rate, s->channels, s->count, delay >= 0 ? ", gapless" : "");
    if (delay >= 0)
        rt_log("mp3: encoder delay %d, padding %d", delay, padding);
    *out = &s->base;
    return MEDIA_OK;
}
