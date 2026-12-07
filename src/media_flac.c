// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_flac.c - native FLAC files: metadata (STREAMINFO, SEEKTABLE), a
// sliding read buffer, resynchronisation over damaged data, and seeking
// through the seek table and bisection, around our FLAC decoder (flac.c).
//
// Every frame header carries its first sample's position, so the timeline
// survives damage: a frame that fails its checks becomes silence of the
// same length, samples lost with whole frames are filled with silence, and
// repeated ones are dropped. Frames don't depend on each other, so a seek
// starts right at the frame holding the target.
#include "media.h"
#include "flac.h"

#define READ_CHUNK (1 << 20)

typedef struct SeekPoint {
    uint64_t sample, offset; // offset from the first frame
} SeekPoint;

typedef struct FlacSource {
    AudioSource base;
    HANDLE file;
    uint64_t file_size, first_frame;
    FlacInfo info;
    bool variable; // variable block size stream
    FlacDecoder *dec;
    SeekPoint *seek;
    int seek_count;
    WAVEFORMATEXTENSIBLE wfx;
    uint8_t *buf; // file bytes [buf_at, buf_at + len); the next frame at buf_at + pos
    size_t cap, len, pos;
    uint64_t buf_at;
    int32_t *pcm_int;
    float *pcm;
    uint64_t next_sample; // where the output stands in the stream
    bool pending;         // pcm_int holds the frame `held`, not yet returned (a gap came first)
    FlacFrame held;
    uint32_t damaged;
} FlacSource;

static const GUID subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// ---------------------------------------------------------------------------
// Read buffer

// At least `need` bytes from the read position, unless the file ends first.
static bool fill(FlacSource *s, size_t need)
{
    if (s->len - s->pos >= need || s->buf_at + s->len >= s->file_size)
        return true;
    memmove(s->buf, s->buf + s->pos, s->len - s->pos);
    s->buf_at += s->pos;
    s->len -= s->pos;
    s->pos = 0;
    if (need > s->cap) {
        uint8_t *bigger = rt_realloc(s->buf, need + READ_CHUNK);
        if (!bigger)
            return false;
        s->buf = bigger;
        s->cap = need + READ_CHUNK;
    }
    uint64_t left = s->file_size - (s->buf_at + s->len);
    uint32_t want = (uint32_t)RT_MIN((uint64_t)(s->cap - s->len), left);
    if (!read_at(s->file, s->buf_at + s->len, s->buf + s->len, want)) {
        s->file_size = s->buf_at + s->len; // unreadable: treat as the end
        return false;
    }
    s->len += want;
    return true;
}

static void jump(FlacSource *s, uint64_t offset)
{
    s->buf_at = offset;
    s->len = s->pos = 0;
}

static uint64_t position(const FlacSource *s)
{
    return s->buf_at + s->pos;
}

// A header that belongs to this stream (a sync pattern in the audio data
// would rarely also pass the CRC-8 and all of these).
static bool our_header(const FlacSource *s, const uint8_t *p, size_t avail, FlacFrame *f)
{
    return flac_frame_header(p, avail, &s->info, f) && f->channels == s->info.channels && f->bits == s->info.bits
        && f->sample_rate == s->info.sample_rate && f->variable == s->variable
        && (!s->info.max_block || f->block_size <= s->info.max_block);
}

// Decode the frame at the read position into pcm_int and move past it.
// FLAC_NEED_DATA means the file ends (or is cut off) here.
static FlacResult next_frame(FlacSource *s, FlacFrame *f)
{
    size_t need = s->info.max_frame ? (size_t)s->info.max_frame + 64 : 65536;
    for (;;) {
        fill(s, need);
        size_t avail = s->len - s->pos, size = 0;
        if (!avail)
            return FLAC_NEED_DATA;
        FlacResult r = flac_decode_frame(s->dec, s->buf + s->pos, avail, f, &size, s->pcm_int);
        if (r == FLAC_NEED_DATA) {
            if (s->buf_at + s->len >= s->file_size)
                return FLAC_NEED_DATA;
            need = avail * 2; // a frame bigger than STREAMINFO said
            continue;
        }
        if (r == FLAC_OK)
            s->pos += size;
        return r;
    }
}

// Move the read position to the next frame of this stream that decodes
// cleanly, at or after the current position; false at the end of the file.
static bool sync_forward(FlacSource *s)
{
    size_t need = s->info.max_frame ? (size_t)s->info.max_frame * 2 + 64 : 131072;
    for (;;) {
        fill(s, need);
        size_t avail = s->len - s->pos;
        if (avail < 16)
            return false;
        const uint8_t *p = s->buf + s->pos;
        size_t i = 0;
        FlacFrame f;
        for (; i + 16 <= avail; i++) {
            if (p[i] != 0xff || (p[i + 1] & 0xfe) != 0xf8 || !our_header(s, p + i, avail - i, &f))
                continue;
            size_t size;
            FlacResult r = flac_decode_frame(s->dec, p + i, avail - i, &f, &size, s->pcm_int);
            if (r == FLAC_OK || (r == FLAC_NEED_DATA && s->buf_at + s->len < s->file_size))
                break; // a real frame (or one that needs more data to tell)
        }
        s->pos += i;
        if (i + 16 <= avail)
            return true;
        if (s->buf_at + s->len >= s->file_size)
            return false;
    }
}

// ---------------------------------------------------------------------------
// AudioSource

static MediaStatus fl_read(AudioSource *as, AudioChunk *out)
{
    FlacSource *s = (FlacSource *)as;
    memset(out, 0, sizeof(*out));
    int ch = s->info.channels;
    float scale = (float)rt_ldexp(1.0, 1 - s->info.bits);
    for (;;) {
        FlacFrame f;
        if (s->pending) {
            f = s->held;
            s->pending = false;
        } else {
            uint64_t at = position(s);
            FlacResult r = next_frame(s, &f);
            if (r == FLAC_NEED_DATA)
                return MEDIA_EOF;
            if (r == FLAC_BAD_FRAME) {
                // A damaged frame whose header is intact still holds its
                // place in time: silence. Then find the next good frame.
                FlacFrame h;
                bool known = our_header(s, s->buf + s->pos, s->len - s->pos, &h);
                if (s->damaged++ < 3)
                    rt_log("flac: damaged frame at byte %llu", (unsigned long long)at);
                s->pos++;
                if (!sync_forward(s) && !known)
                    return MEDIA_EOF;
                if (!known)
                    continue;
                f = h;
                memset(s->pcm_int, 0, (size_t)f.block_size * (size_t)ch * sizeof(int32_t));
            }
        }
        uint64_t first = f.first_sample, end = first + (uint64_t)f.block_size;
        if (s->info.total_samples && end > s->info.total_samples)
            end = s->info.total_samples;
        if (end <= s->next_sample) // repeats samples already played
            continue;
        if (first > s->next_sample && first - s->next_sample <= (uint64_t)s->info.sample_rate * 10) {
            // Whole frames went missing: silence up to this one, which waits.
            uint64_t gap = RT_MIN(first - s->next_sample, (uint64_t)FLAC_MAX_BLOCK);
            memset(s->pcm, 0, (size_t)gap * (size_t)ch * sizeof(float));
            out->pts = rt_muldiv64((int64_t)s->next_sample, HNS_PER_SEC, s->info.sample_rate);
            out->data = (const uint8_t *)s->pcm;
            out->size = (uint32_t)(gap * (uint64_t)ch * sizeof(float));
            s->next_sample += gap;
            s->held = f;
            s->pending = true;
            return MEDIA_OK;
        }
        uint64_t from = first < s->next_sample ? s->next_sample : first; // overlap: drop the repeated start
        const int32_t *src = s->pcm_int + (from - first) * (uint64_t)ch;
        size_t count = (size_t)(end - from) * (size_t)ch;
        for (size_t i = 0; i < count; i++)
            s->pcm[i] = (float)src[i] * scale;
        out->pts = rt_muldiv64((int64_t)from, HNS_PER_SEC, s->info.sample_rate);
        out->data = (const uint8_t *)s->pcm;
        out->size = (uint32_t)(count * sizeof(float));
        s->next_sample = end;
        return MEDIA_OK;
    }
}

static void fl_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

// First sample of the next good frame at or after offset (the read position
// is left on it); false if there is none.
static bool frame_after(FlacSource *s, uint64_t offset, uint64_t *sample)
{
    jump(s, offset);
    if (!sync_forward(s))
        return false;
    FlacFrame f;
    if (!our_header(s, s->buf + s->pos, s->len - s->pos, &f))
        return false;
    *sample = f.first_sample;
    return true;
}

static bool fl_seek(AudioSource *as, int64_t pts)
{
    FlacSource *s = (FlacSource *)as;
    uint64_t target = (uint64_t)rt_muldiv64(pts < 0 ? 0 : pts, s->info.sample_rate, HNS_PER_SEC);
    if (s->info.total_samples && target >= s->info.total_samples)
        return false;

    // Narrow down with the seek table, then bisect on the file.
    uint64_t lo = s->first_frame, hi = s->file_size, best = 0;
    for (int i = 0; i < s->seek_count; i++) {
        const SeekPoint *p = &s->seek[i];
        uint64_t off = s->first_frame + p->offset;
        if (off >= s->file_size)
            continue;
        if (p->sample <= target && p->sample >= best) {
            best = p->sample;
            lo = off;
        } else if (p->sample > target && off < hi) {
            hi = off;
        }
    }
    while (hi - lo > 256 * 1024) {
        uint64_t mid = lo + (hi - lo) / 2, sample;
        if (!frame_after(s, mid, &sample) || sample > target)
            hi = mid;
        else
            lo = position(s);
    }

    // Walk forward to the frame that holds the target.
    jump(s, lo);
    if (!sync_forward(s))
        return false;
    for (;;) {
        uint64_t at = position(s);
        FlacFrame f;
        FlacResult r = next_frame(s, &f);
        if (r == FLAC_NEED_DATA)
            return false;
        if (r == FLAC_BAD_FRAME) {
            s->pos++;
            if (!sync_forward(s))
                return false;
            continue;
        }
        if (f.first_sample + (uint64_t)f.block_size > target) {
            jump(s, at);
            s->next_sample = f.first_sample;
            s->pending = false;
            return true;
        }
    }
}

static void fl_close(AudioSource *as)
{
    FlacSource *s = (FlacSource *)as;
    if (!s)
        return;
    if (s->damaged > 3)
        rt_log("flac: %u damaged frames in all", s->damaged);
    if (s->file)
        CloseHandle(s->file);
    flac_destroy(s->dec);
    rt_free(s->seek);
    rt_free(s->buf);
    rt_free(s->pcm_int);
    rt_free(s->pcm);
    rt_free(s);
}

static const AudioSourceVtbl flac_vtbl = { fl_read, fl_release, fl_seek, fl_close };

// Metadata blocks after "fLaC" (8.1): STREAMINFO first, SEEKTABLE if any.
static bool read_metadata(FlacSource *s, uint64_t off)
{
    bool have_info = false;
    for (int blocks = 0; blocks < 1024; blocks++) {
        uint8_t h[4];
        if (!read_at(s->file, off, h, 4))
            return false;
        int type = h[0] & 0x7f;
        uint32_t len = (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
        off += 4;
        if (off + len > s->file_size)
            return false;
        if (type == 0) {
            uint8_t p[34];
            if (len < 34 || !read_at(s->file, off, p, 34) || !flac_parse_streaminfo(p, 34, &s->info))
                return false;
            have_info = true;
        } else if (type == 3 && !s->seek && len >= 18) { // SEEKTABLE: sample, offset, samples in frame
            uint8_t *p = rt_alloc(len);
            s->seek = rt_alloc((len / 18) * sizeof(SeekPoint));
            if (!p || !s->seek || !read_at(s->file, off, p, len)) {
                rt_free(p);
                return false;
            }
            for (uint32_t i = 0; i + 18 <= len; i += 18) {
                uint64_t sample = 0, offset = 0;
                for (int k = 0; k < 8; k++) {
                    sample = sample << 8 | p[i + (uint32_t)k];
                    offset = offset << 8 | p[i + 8 + (uint32_t)k];
                }
                if (sample != ~0ull) // placeholder
                    s->seek[s->seek_count++] = (SeekPoint){ sample, offset };
            }
            rt_free(p);
        } else if (type == 127) {
            return false;
        }
        off += len;
        if (h[0] & 0x80) { // last metadata block
            s->first_frame = off;
            return have_info;
        }
    }
    return false;
}

MediaStatus flac_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return MEDIA_UNSUPPORTED;
    LARGE_INTEGER size;
    uint8_t head[10];
    uint64_t off = 0;
    if (!GetFileSizeEx(file, &size) || !read_at(file, 0, head, sizeof(head))) {
        CloseHandle(file);
        return MEDIA_UNSUPPORTED;
    }
    if (head[0] == 'I' && head[1] == 'D' && head[2] == '3') { // an ID3v2 tag in front, as some taggers write
        off = 10 + ((uint32_t)(head[6] & 0x7f) << 21 | (uint32_t)(head[7] & 0x7f) << 14 | (uint32_t)(head[8] & 0x7f) << 7
                    | (head[9] & 0x7f)) + (head[5] & 0x10 ? 10 : 0);
        if (!read_at(file, off, head, 4))
            head[0] = 0;
    } else if (head[0] != 'f') {
        head[0] = 0;
    }
    if (memcmp(head, "fLaC", 4)) {
        CloseHandle(file);
        return MEDIA_UNSUPPORTED;
    }

    FlacSource *s = rt_alloc(sizeof(*s));
    s->base.vt = &flac_vtbl;
    s->base.backend = "GVG FLAC";
    s->file = file;
    s->file_size = (uint64_t)size.QuadPart;
    if (!read_metadata(s, off + 4) || s->info.bits > 32) {
        rt_snprintf(err, errcap, "damaged or unsupported FLAC metadata");
        fl_close(&s->base);
        return MEDIA_ERROR;
    }
    s->cap = READ_CHUNK;
    s->buf = rt_alloc(s->cap);
    s->pcm_int = rt_alloc((size_t)FLAC_MAX_BLOCK * (size_t)s->info.channels * sizeof(int32_t));
    s->pcm = rt_alloc((size_t)FLAC_MAX_BLOCK * (size_t)s->info.channels * sizeof(float));
    s->dec = flac_create(&s->info);
    if (!s->buf || !s->pcm_int || !s->pcm || !s->dec) {
        fl_close(&s->base);
        return MEDIA_ERROR;
    }

    // The first frame tells the blocking strategy (and must be there).
    jump(s, s->first_frame);
    fill(s, 16);
    FlacFrame f;
    if (!flac_frame_header(s->buf, s->len, &s->info, &f)) {
        rt_snprintf(err, errcap, "no FLAC frame after the metadata");
        fl_close(&s->base);
        return MEDIA_ERROR;
    }
    s->variable = f.variable;
    if (!s->info.total_samples) { // unknown length: find the last frame
        uint64_t tail = s->file_size > s->first_frame + 262144 ? s->file_size - 262144 : s->first_frame, last = 0;
        jump(s, tail);
        FlacFrame g;
        while (sync_forward(s) && next_frame(s, &g) == FLAC_OK)
            last = g.first_sample + (uint64_t)g.block_size;
        s->info.total_samples = last;
    }
    jump(s, s->first_frame);

    int ch = s->info.channels;
    WAVEFORMATEXTENSIBLE *w = &s->wfx;
    w->Format.nChannels = (WORD)ch;
    w->Format.nSamplesPerSec = (DWORD)s->info.sample_rate;
    w->Format.wBitsPerSample = 32;
    w->Format.nBlockAlign = (WORD)(ch * 4);
    w->Format.nAvgBytesPerSec = w->Format.nSamplesPerSec * w->Format.nBlockAlign;
    if (ch <= 2) {
        w->Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    } else { // FLAC's channel orders for 3-8 channels (RFC 9639 9.1.3)
        static const DWORD masks[9] = { 0, 0, 0, 0x7, 0x33, 0x37, 0x3f, 0x70f, 0x63f };
        w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        w->Samples.wValidBitsPerSample = 32;
        w->dwChannelMask = masks[ch];
        w->SubFormat = subtype_float;
    }
    s->base.format = &w->Format;
    s->base.duration = rt_muldiv64((int64_t)s->info.total_samples, HNS_PER_SEC, s->info.sample_rate);
    rt_snprintf(s->base.codec, sizeof(s->base.codec), "FLAC");
    rt_log("flac: %d Hz, %d channels, %d bits, %llu samples, blocks %d-%d%s, %d seek points", s->info.sample_rate, ch,
           s->info.bits, (unsigned long long)s->info.total_samples, s->info.min_block, s->info.max_block,
           s->variable ? " (variable)" : "", s->seek_count);
    *out = &s->base;
    return MEDIA_OK;
}
