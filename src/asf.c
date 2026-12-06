// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// asf.c - ASF files. See asf.h.
//
// The header object holds the file's properties (the data packets' size,
// the play duration, the preroll) and its streams (media type, codec data,
// error correction). The data object follows: packets of one size, each
// with optional error correction data, the payload parsing information
// (which fields follow and their widths, padding, the send time) and one
// payload or several. A payload is a fragment of one stream's media object:
// the object's number, the fragment's offset in it, and replicated data
// with the object's size and presentation time; a "compressed" payload
// holds several small whole objects. Reading puts the track's objects back
// together in order (undoing audio spread); their times, in milliseconds,
// lose the preroll.
// Seeking bisects the packets on the times of the track's objects that
// begin in them (send times are no guide: packets go out at a steady rate,
// while objects cover varying lengths of time).
#include "asf.h"
#include "pcm.h"

#define WINDOW (1u << 20) // file bytes held at a time
#define QUEUE 64          // objects completed by a packet, waiting to be read

static const uint8_t g_header[16] = { 0x30, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
                                      0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c };
static const uint8_t g_data[16] = { 0x36, 0x26, 0xb2, 0x75, 0x8e, 0x66, 0xcf, 0x11,
                                    0xa6, 0xd9, 0x00, 0xaa, 0x00, 0x62, 0xce, 0x6c };
static const uint8_t g_file[16] = { 0xa1, 0xdc, 0xab, 0x8c, 0x47, 0xa9, 0xcf, 0x11,
                                    0x8e, 0xe4, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65 };
static const uint8_t g_stream[16] = { 0x91, 0x07, 0xdc, 0xb7, 0xb7, 0xa9, 0xcf, 0x11,
                                      0x8e, 0xe6, 0x00, 0xc0, 0x0c, 0x20, 0x53, 0x65 };
static const uint8_t g_audio[16] = { 0x40, 0x9e, 0x69, 0xf8, 0x4d, 0x5b, 0xcf, 0x11,
                                     0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b };
static const uint8_t g_video[16] = { 0xc0, 0xef, 0x19, 0xbc, 0x4d, 0x5b, 0xcf, 0x11,
                                     0xa8, 0xfd, 0x00, 0x80, 0x5f, 0x5c, 0x44, 0x2b };
static const uint8_t g_spread[16] = { 0x50, 0xcd, 0xc3, 0xbf, 0x8f, 0x61, 0xcf, 0x11,
                                      0x8b, 0xb2, 0x00, 0xaa, 0x00, 0xb4, 0xe2, 0x20 };

typedef struct Object {
    uint8_t *data;
    uint32_t size;
    int64_t pts; // 100 ns
    bool key;
} Object;

struct Asf {
    HANDLE file;
    uint64_t size;
    uint64_t data_pos;   // the first packet
    uint32_t packet_size;
    uint64_t packets;
    int64_t preroll;     // ms
    int stream;          // the track's number
    // audio spread (error correction): a media object of span virtual
    // packets of vpl bytes holds the stream's chunks of vcl bytes spread over
    // them, chunk t in virtual packet t % span (so a lost packet costs
    // scattered chunks, not a run). The order shows in the data: a track's
    // silent opening, as stored, falls on every (vpl / vcl)th chunk of its
    // first object. Media Foundation's ASF source leaves the chunks as
    // stored, and so plays these files out of order.
    uint32_t spread_span, spread_vpl, spread_vcl;
    // reading
    uint8_t *win;
    uint64_t win_pos;
    uint32_t win_len;
    uint64_t next;       // the next packet to parse
    // the object being put together
    uint8_t *obj;
    uint32_t obj_cap, obj_size, obj_have, obj_number;
    int64_t obj_pts;
    bool in_obj, obj_key;
    bool video;
    Object queue[QUEUE];
    int qhead, qlen;
    uint8_t *out;        // the object handed out
    uint8_t *config;
};

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size, uint32_t *got)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD n = 0;
    bool ok = ReadFile(file, buf, size, &n, &ov) != 0;
    *got = n;
    return ok || n;
}

static const uint8_t *peek(Asf *a, uint64_t pos, uint32_t n)
{
    if (pos + n > a->size || n > WINDOW)
        return NULL;
    if (pos < a->win_pos || pos + n > a->win_pos + a->win_len) {
        uint32_t got = 0, want = (uint32_t)RT_MIN((uint64_t)WINDOW, a->size - pos);
        if (!read_at(a->file, pos, a->win, want, &got) || got < n)
            return NULL;
        a->win_pos = pos;
        a->win_len = got;
    }
    return a->win + (pos - a->win_pos);
}

static uint32_t le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le(p + 4, 4) << 32 | le(p, 4);
}

// A field of width type t (0: none, 1: byte, 2: word, 3: double word) at *at, within end.
static bool field(const uint8_t *k, uint32_t *at, uint32_t end, int t, uint32_t *v)
{
    static const int width[4] = { 0, 1, 2, 4 };
    int w = width[t & 3];
    if (*at + (uint32_t)w > end)
        return false;
    *v = w ? le(k + *at, w) : 0;
    *at += (uint32_t)w;
    return true;
}

static void finish_object(Asf *a)
{
    if (a->qlen == QUEUE) { // no room: the oldest goes
        rt_free(a->queue[a->qhead].data);
        a->qhead = (a->qhead + 1) % QUEUE;
        a->qlen--;
    }
    Object *o = &a->queue[(a->qhead + a->qlen) % QUEUE];
    o->data = rt_alloc(a->obj_size ? a->obj_size : 1);
    if (!o->data)
        return;
    uint32_t span = a->spread_span, vcl = a->spread_vcl, cols = vcl ? a->spread_vpl / vcl : 0;
    if (span > 1 && cols && a->obj_size == span * a->spread_vpl) { // back in time order
        for (uint32_t t = 0; t < span * cols; t++)
            memcpy(o->data + (size_t)t * vcl, a->obj + ((size_t)(t % span) * cols + t / span) * vcl, vcl);
    } else {
        memcpy(o->data, a->obj, a->obj_size);
    }
    o->size = a->obj_size;
    o->pts = a->obj_pts;
    o->key = a->obj_key;
    a->qlen++;
}

static void add_whole(Asf *a, const uint8_t *data, uint32_t n, int64_t pts)
{
    if (n > a->obj_cap) {
        uint8_t *bigger = rt_realloc(a->obj, n);
        if (!bigger)
            return;
        a->obj = bigger;
        a->obj_cap = n;
    }
    memcpy(a->obj, data, n);
    a->obj_size = n;
    a->obj_pts = pts;
    finish_object(a);
}

// One fragment of a media object of the track.
static void fragment(Asf *a, uint32_t number, uint32_t offset, uint32_t size, int64_t pts, bool key, const uint8_t *data,
                     uint32_t n)
{
    if (offset == 0) {
        if (size > (64u << 20))
            return;
        if (size > a->obj_cap) {
            uint8_t *bigger = rt_realloc(a->obj, size);
            if (!bigger)
                return;
            a->obj = bigger;
            a->obj_cap = size;
        }
        a->in_obj = true;
        a->obj_number = number;
        a->obj_size = size;
        a->obj_have = 0;
        a->obj_pts = pts;
        a->obj_key = key;
    } else if (!a->in_obj || number != a->obj_number || offset != a->obj_have) {
        a->in_obj = false; // a fragment whose start we didn't see (after a seek, or lost)
        return;
    }
    if (offset + n > a->obj_size)
        n = a->obj_size - offset;
    memcpy(a->obj + offset, data, n);
    a->obj_have = offset + n;
    if (a->obj_have >= a->obj_size) {
        a->in_obj = false;
        finish_object(a);
    }
}

static int64_t to_hns(Asf *a, int64_t ms)
{
    return (ms - a->preroll) * 10000;
}

// The payloads of packet i that belong to the track; false if past the end.
// With `first` set, nothing is kept: *first becomes the time (ms) of the
// first of the track's objects that begins in the packet, or stays -1
// (with `keys`, the first key frame's).
static bool packet(Asf *a, uint64_t i, int64_t *first, bool keys)
{
    if (i >= a->packets)
        return false;
    const uint8_t *k = peek(a, a->data_pos + i * a->packet_size, a->packet_size);
    if (!k)
        return false;
    uint32_t end = a->packet_size, at = 0, v;
    if (k[0] & 0x80) // error correction data
        at = 1 + (k[0] & 15);
    if (at + 2 > end)
        return true;
    int flags = k[at], prop = k[at + 1];
    at += 2;
    uint32_t len, pad;
    if (!field(k, &at, end, flags >> 5, &len) || !field(k, &at, end, flags >> 1, &v) || !field(k, &at, end, flags >> 3, &pad)
        || at + 6 > end)
        return true;
    if (len && len < end) // a packet shorter than the rest: the difference is padding too
        pad += end - len;
    at += 6; // send time, duration
    if (pad > end - at)
        return true;
    end -= pad;
    int count = 1, len_type = 0;
    bool multiple = flags & 1;
    if (multiple) {
        if (at >= end)
            return true;
        count = k[at] & 0x3f;
        len_type = k[at] >> 6;
        at++;
    }
    for (int p = 0; p < count; p++) {
        if (at >= end)
            return true;
        bool key = k[at] >> 7;
        int number = k[at++] & 0x7f;
        uint32_t obj, off, rlen, n;
        if (!field(k, &at, end, prop >> 4, &obj) || !field(k, &at, end, prop >> 2, &off) || !field(k, &at, end, prop, &rlen)
            || at + rlen > end)
            return true;
        const uint8_t *rep = k + at;
        at += rlen;
        if (multiple) {
            if (!field(k, &at, end, len_type, &n))
                return true;
        } else {
            n = end - at;
        }
        if (at + n > end)
            return true;
        const uint8_t *data = k + at;
        at += n;
        if (number != a->stream)
            continue;
        if (first) {
            if (*first < 0 && (rlen == 1 || (rlen >= 8 && off == 0)) && (key || !keys))
                *first = rlen == 1 ? (int64_t)off : (int64_t)le(rep + 4, 4);
            continue;
        }
        if (rlen == 1) { // compressed: sub-payloads of whole objects; `off` holds the time
            int64_t t = off, delta = rep[0];
            for (uint32_t q = 0; q < n;) {
                uint32_t m = data[q];
                if (q + 1 + m > n)
                    break;
                a->obj_key = key;
                add_whole(a, data + q + 1, m, to_hns(a, t));
                q += 1 + m;
                t += delta;
            }
        } else if (rlen >= 8) {
            fragment(a, obj, off, le(rep, 4), to_hns(a, (int64_t)le(rep + 4, 4)), key, data, n);
        }
    }
    return true;
}

bool asf_read(Asf *a, DemuxPacket *p)
{
    while (!a->qlen) {
        if (!packet(a, a->next, NULL, false))
            return false;
        a->next++;
    }
    Object *o = &a->queue[a->qhead];
    a->qhead = (a->qhead + 1) % QUEUE;
    a->qlen--;
    rt_free(a->out);
    a->out = o->data;
    memset(p, 0, sizeof(*p));
    p->data = o->data;
    p->size = o->size;
    p->pts = o->pts;
    p->sync = !a->video || o->key;
    return true;
}

static void drop_queue(Asf *a)
{
    while (a->qlen) {
        rt_free(a->queue[a->qhead].data);
        a->qhead = (a->qhead + 1) % QUEUE;
        a->qlen--;
    }
    a->in_obj = false;
}

// The time (ms) of the first of the track's objects to begin at or after packet i (within a few
// hundred packets); -1 if none.
static int64_t object_time(Asf *a, uint64_t i)
{
    for (uint64_t j = i; j < a->packets && j < i + 256; j++) {
        int64_t t = -1;
        if (!packet(a, j, &t, false))
            return -1;
        if (t >= 0)
            return t;
    }
    return -1;
}

bool asf_seek(Asf *a, int64_t pts)
{
    // The last packet where an object begins at or before the target.
    int64_t target = (pts < 0 ? 0 : pts) / 10000 + a->preroll;
    uint64_t lo = 0, hi = a->packets;
    while (hi - lo > 1) {
        uint64_t mid = lo + (hi - lo) / 2;
        int64_t t = object_time(a, mid);
        if (t >= 0 && t <= target)
            lo = mid;
        else
            hi = mid;
    }
    drop_queue(a);
    a->next = lo;
    if (a->video) { // back to the last key frame at or before the target, a window's worth of packets at a time
        uint64_t chunk = RT_MAX((uint64_t)WINDOW / a->packet_size, (uint64_t)1), stop = lo + 1;
        for (;;) {
            uint64_t start = stop > chunk ? stop - chunk : 0;
            bool found = false;
            for (uint64_t j = start; j < stop; j++) {
                int64_t t = -1;
                if (packet(a, j, &t, true) && t >= 0 && t <= target) {
                    a->next = j;
                    found = true;
                }
            }
            if (found || !start) {
                if (!found)
                    a->next = 0;
                break;
            }
            stop = start;
        }
    }
    return true;
}

void asf_close(Asf *a)
{
    if (!a)
        return;
    drop_queue(a);
    if (a->file)
        CloseHandle(a->file);
    rt_free(a->win);
    rt_free(a->obj);
    rt_free(a->out);
    rt_free(a->config);
    rt_free(a);
}

// A list entry for a stream that isn't the one opened: what its format says.
static void list_stream(bool audio, const uint8_t *w, uint32_t tlen, DemuxTrackInfo *e)
{
    memset(e, 0, sizeof(*e));
    if (audio && tlen >= 18) {
        static const struct { int tag; const char *name; } tags[] = {
            { 0x160, "WMA 1" }, { 0x161, "WMA 2" }, { 0x162, "WMA Pro" }, { 0x163, "WMA Lossless" },
            { 0x00a, "WMA Voice" }, { 0x001, "PCM" }, { 0x003, "PCM" }, { 0xfffe, "PCM" }, { 0x055, "MP3" },
        };
        int tag = (int)le(w, 2);
        rt_snprintf(e->codec_name, sizeof(e->codec_name), "ASF audio 0x%x", tag);
        for (size_t i = 0; i < RT_COUNTOF(tags); i++)
            if (tags[i].tag == tag) {
                rt_strcpy(e->codec_name, sizeof(e->codec_name), tags[i].name);
                e->codec = i < 5 ? DEMUX_WMA : i < 8 ? DEMUX_PCM : 0;
            }
        e->channels = (int)le(w + 2, 2);
        e->sample_rate = le(w + 4, 4);
    } else if (!audio && tlen >= 51) {
        rt_snprintf(e->codec_name, sizeof(e->codec_name), "%.4s", (const char *)w + 27);
    }
}

int asf_open(Asf **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    uint8_t h[30];
    uint32_t got = 0;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(f, &size) || !read_at(f, 0, h, 30, &got) || got < 30 || memcmp(h, g_header, 16)) {
        CloseHandle(f);
        return 0;
    }
    Asf *a = rt_alloc(sizeof(*a));
    if (!a || !(a->win = rt_alloc(WINDOW))) {
        rt_free(a);
        CloseHandle(f);
        return 0;
    }
    a->file = f;
    a->size = (uint64_t)size.QuadPart;
    a->stream = -1;
    uint64_t hsize = le64(h + 16);
    uint32_t nobj = le(h + 24, 4);
    uint64_t pos = 30, play = 0;
    const uint8_t *k;
    DemuxTrackInfo list[DEMUX_MAX_TRACKS];
    int nlist = 0, chosen = -1;
    for (uint32_t i = 0; i < nobj && pos + 24 <= hsize; i++) {
        if (!(k = peek(a, pos, 24)))
            break;
        uint64_t osize = le64(k + 16);
        if (osize < 24 || pos + osize > hsize)
            break;
        uint8_t g[16];
        memcpy(g, k, 16);
        if (!memcmp(g, g_file, 16) && osize >= 104 && (k = peek(a, pos, 104))) {
            a->packets = le64(k + 56);
            play = le64(k + 64);
            a->preroll = (int64_t)le64(k + 80);
            a->packet_size = le(k + 92, 4);
            if (le(k + 96, 4) != a->packet_size)
                a->packet_size = 0; // packets of varying size (a live stream): not ours
        } else if (!memcmp(g, g_stream, 16) && osize >= 78 && osize < (1u << 20) && (k = peek(a, pos, (uint32_t)osize))) {
            bool audio = !memcmp(k + 24, g_audio, 16), video = !memcmp(k + 24, g_video, 16);
            uint32_t tlen = le(k + 64, 4), elen = le(k + 68, 4);
            bool ours = 78 + (uint64_t)tlen + elen <= osize && ((kind == DEMUX_AUDIO && audio) || (kind == DEMUX_VIDEO && video));
            int n = ours && nlist < DEMUX_MAX_TRACKS ? nlist++ : -1;
            if (n >= 0)
                list_stream(audio, k + 78, tlen, &list[n]);
            if (n >= 0 && a->stream < 0 && (index < 0 || n == index)) {
                chosen = n;
                a->stream = k[72] & 0x7f;
                memset(t, 0, sizeof(*t));
                if (audio && tlen >= 18) {
                    const uint8_t *w = k + 78;
                    uint32_t cb = RT_MIN((uint32_t)le(w + 16, 2), tlen - 18);
                    int tag = (int)le(w, 2);
                    PcmFormat pcm;
                    t->channels = (int)le(w + 2, 2);
                    t->sample_rate = le(w + 4, 4);
                    if (!memcmp(k + 40, g_spread, 16) && elen >= 5 && k[78 + tlen] > 1) {
                        const uint8_t *e = k + 78 + tlen;
                        a->spread_span = e[0];
                        a->spread_vpl = le(e + 1, 2);
                        a->spread_vcl = le(e + 3, 2);
                        if (!a->spread_vcl || a->spread_vpl % a->spread_vcl) {
                            rt_snprintf(err, errcap, "ASF audio spread with %u-byte packets of %u-byte chunks",
                                        a->spread_vpl, a->spread_vcl);
                            asf_close(a);
                            return -1;
                        }
                    }
                    if ((tag == 0x160 || tag == 0x161 || tag == 0x162 || tag == 0x163 || tag == 0x00a)
                        && (a->config = rt_alloc(18 + cb))) {
                        // WMA 1, 2, Pro, Lossless or Voice: the WAVEFORMATEX and its codec data
                        memcpy(a->config, w, 18 + cb);
                        t->config = a->config;
                        t->config_size = 18 + cb;
                        t->codec = DEMUX_WMA;
                        rt_strcpy(t->codec_name, sizeof(t->codec_name), "WMA");
                    } else if (pcm_from_wave(w, 18 + cb, false, &pcm) && (a->config = rt_alloc(sizeof(pcm)))) {
                        memcpy(a->config, &pcm, sizeof(pcm));
                        t->config = a->config;
                        t->config_size = sizeof(pcm);
                        t->codec = DEMUX_PCM;
                        rt_strcpy(t->codec_name, sizeof(t->codec_name), pcm_name(&pcm));
                    } else {
                        rt_snprintf(t->codec_name, sizeof(t->codec_name), "ASF audio 0x%x", tag);
                    }
                } else if (video && tlen >= 51) {
                    // width, height, flags, size of the format data, then a BITMAPINFOHEADER and the codec data
                    const uint8_t *w = k + 78;
                    uint32_t fourcc = le(w + 27, 4), extra = RT_MIN(le(w + 11, 4) >= 40 ? (uint32_t)le(w + 9, 2) - RT_MIN((uint32_t)le(w + 9, 2), 40u) : 0u, tlen - 51);
                    a->video = true;
                    t->width = (uint16_t)le(w + 15, 4);
                    t->height = (uint16_t)le(w + 19, 4);
                    bool wmv3 = fourcc == 0x33564d57, wvc1 = fourcc == 0x31435657 || fourcc == 0x41564d57; // WMV3; WVC1, WMVA
                    bool wmv1 = fourcc == 0x31564d57, wmv2 = fourcc == 0x32564d57;
                    bool mp43 = fourcc == 0x3334504d || fourcc == 0x3334706d; // MP43, mp43 (Microsoft MPEG-4 v3)
                    bool mp42 = fourcc == 0x3234504d || fourcc == 0x3234706d; // MP42, mp42 (v2)
                    bool mpg4 = fourcc == 0x3447504d || fourcc == 0x3467706d; // MPG4, mpg4 (v1)
                    if ((wmv3 || wvc1 || wmv1 || wmv2 || mp43 || mp42 || mpg4) && (a->config = rt_alloc(extra ? extra : 1))) {
                        memcpy(a->config, w + 51, extra);
                        t->config = a->config;
                        t->config_size = extra;
                        t->codec = wmv3 ? DEMUX_WMV3 : wvc1 ? DEMUX_WVC1 : wmv1 ? DEMUX_WMV1 : mp43 ? DEMUX_MP43 :
                                   mp42 ? DEMUX_MP42 : mpg4 ? DEMUX_MPG4 : DEMUX_WMV2;
                        rt_strcpy(t->codec_name, sizeof(t->codec_name), wmv3 ? "WMV 9" : wvc1 ? "VC-1" : wmv1 ? "WMV 7" :
                                  mp43 ? "MPEG-4 v3" : mp42 ? "MPEG-4 v2" : mpg4 ? "MPEG-4 v1" : "WMV 8");
                    } else {
                        rt_snprintf(t->codec_name, sizeof(t->codec_name), "ASF video %.4s", (const char *)w + 27);
                    }
                } else {
                    rt_strcpy(t->codec_name, sizeof(t->codec_name), video ? "ASF video" : "ASF");
                }
            }
        }
        pos += osize;
    }
    // the data object
    if (!(k = peek(a, hsize, 50)) || memcmp(k, g_data, 16) || !a->packet_size) {
        rt_strcpy(err, errcap, a->packet_size ? "ASF without a data object" : "ASF with packets of varying size");
        asf_close(a);
        return -1;
    }
    a->data_pos = hsize + 50;
    uint64_t room = (a->size - a->data_pos) / a->packet_size;
    if (!a->packets || a->packets > room) // still being written, or cut short
        a->packets = room;
    if (a->stream < 0) {
        rt_strcpy(err, errcap, index >= 0 && nlist ? "no such track"
                               : kind == DEMUX_VIDEO ? "no video track" : kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        asf_close(a);
        return -1;
    }
    t->duration = play > (uint64_t)a->preroll * 10000 ? (int64_t)play - a->preroll * 10000 : 0;
    memcpy(t->list, list, (size_t)nlist * sizeof(list[0]));
    t->count = nlist;
    t->index = chosen;
    rt_strcpy(t->list[chosen].codec_name, sizeof(t->list[chosen].codec_name), t->codec_name);
    t->list[chosen].codec = t->codec;
    *out = a;
    return 1;
}
