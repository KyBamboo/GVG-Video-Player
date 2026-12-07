// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// flv.c - Flash Video files. See flv.h.
//
// A 9-byte header ("FLV", version 1, which streams it says it has, the header's size), then tags, each after the
// size of the one before (PreviousTagSize, 0 before the first): a type (8 sound, 9 video, 18 script data; bit 5:
// filtered, that is encrypted), the data's size (24 bits), a timestamp in milliseconds (24 bits, then 8 more that
// go on top), a stream ID (always 0) and the data.
//
// Video data starts with the frame type (1 key frame, 2 inter, 5 a command, not a picture) and codec. H.264 (7),
// and HEVC as codec 12 (a Chinese extension, as streaming sites write it), go on with a packet type (0: the decoder
// configuration record, 1: NAL units with their lengths before them, 2: end of sequence) and the composition time
// offset (signed 24 bits, ms). Enhanced RTMP sets the top bit of the first byte: the frame type is in the next
// three bits and a packet type in the low four (0: sequence start, the codec's configuration record; 1: coded
// frames, after a composition time offset for AVC and HEVC; 3: coded frames without one; 2: sequence end), then a
// FourCC names the codec (avc1, hvc1, av01, vp09, vp08).
// Sound data starts with the format, rate, sample size and channels. AAC (10) goes on with a packet type (0: the
// AudioSpecificConfig, 1: a raw frame); MP3 (2, and 14 at 8 kHz) is whole frames; PCM (0, 3: little-endian; 8-bit
// unsigned, 16-bit signed) and G.711 (7 A-law, 8 mu-law, at 8 kHz) are samples. Enhanced RTMP's format 9 is a
// packet type and a FourCC (mp4a, .mp3, ac-3, ec-3, Opus).
//
// Files can be hours of a stream's recording, and each track opens the file on its own, so tags are read in order
// as playback goes rather than indexed first. Seeking uses the keyframe index some writers put in onMetaData
// (keyframes: times, filepositions); otherwise it halves the file until it finds a tag from a little before the
// time (a tag is recognised by its type, its stream ID and the PreviousTagSize after it), then reads forward to the
// last sync packet at or before it. The duration comes from the last tag, which the file's last four bytes point
// at. A configuration record that changes mid-stream (a recording whose resolution changed) is sent on as
// parameter sets before the next H.264 or HEVC frame.
#include "flv.h"
#include "pcm.h"

#define CHUNK 65536
#define MAX_TAG (16u << 20)
#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

typedef struct Tag {
    uint64_t off; // the tag's own
    int type;     // 8, 9, 18
    bool filtered;
    uint32_t size; // its data's
    int64_t ms;    // timestamp: decode time
} Tag;

typedef enum { F_SKIP, F_FRAME, F_CONFIG, F_END } FrameKind;

typedef struct Frame {
    FrameKind kind;
    bool key;
    int64_t cts;    // ms
    uint32_t hdr;   // bytes before the codec's own data
    uint32_t codec; // DEMUX_*, 0 if not ours
    int id;         // FLV's codec or sound format number, -1 for a FourCC
    uint32_t fourcc;
} Frame;

struct Flv {
    HANDLE f;
    uint64_t size;
    DemuxKind kind;
    uint64_t first_tag, pos;
    uint8_t *win; // what was read last: win_len bytes from win_off
    size_t win_cap, win_len;
    uint64_t win_off;
    uint8_t *pkt; // a frame with parameter sets before it
    size_t pkt_cap;
    uint32_t codec;
    int id;
    uint32_t fourcc;
    uint8_t *config; // the first configuration record
    uint32_t config_size;
    uint8_t *cur; // the one in force
    uint32_t cur_size;
    uint8_t *pending; // parameter sets for the next frame
    uint32_t pending_size;
    int nal_len;
    int64_t *kf_ms; // onMetaData's keyframes
    uint64_t *kf_pos;
    uint32_t kf_count;
    double meta_duration, meta_fps, meta_w, meta_h;
    int64_t first_ms;
    bool discontinuity;
    PcmFormat pcm;
};

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }
static uint32_t be32(const uint8_t *p) { return be24(p) << 8 | p[3]; }
static int32_t si24(const uint8_t *p) { return (int32_t)(be24(p) << 8) >> 8; }

// n bytes at off through the window (valid until the next call); NULL if the file doesn't hold them
static const uint8_t *at(Flv *v, uint64_t off, size_t n)
{
    if (off >= v->win_off && off + n <= v->win_off + v->win_len)
        return v->win + (off - v->win_off);
    if (off > v->size || n > v->size - off)
        return NULL;
    size_t want = (size_t)RT_MIN((uint64_t)RT_MAX(n, (size_t)CHUNK), v->size - off);
    if (v->win_cap < want) {
        uint8_t *w = rt_realloc(v->win, want);
        if (!w)
            return NULL;
        v->win = w;
        v->win_cap = want;
    }
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    v->win_len = 0;
    if (!SetFilePointerEx(v->f, li, NULL, FILE_BEGIN))
        return NULL;
    while (v->win_len < want) {
        DWORD got = 0;
        if (!ReadFile(v->f, v->win + v->win_len, (DWORD)(want - v->win_len), &got, NULL) || !got)
            break;
        v->win_len += got;
    }
    v->win_off = off;
    return v->win_len >= n ? v->win : NULL;
}

static bool tag_at(Flv *v, uint64_t off, Tag *t)
{
    const uint8_t *h = at(v, off, 11);
    if (!h)
        return false;
    t->off = off;
    t->type = h[0] & 0x1f;
    t->filtered = (h[0] & 0x20) != 0;
    t->size = be24(h + 1);
    t->ms = (int32_t)((uint32_t)h[7] << 24 | be24(h + 4));
    return (t->type == 8 || t->type == 9 || t->type == 18) && !(h[0] & 0xc0) && t->size <= MAX_TAG &&
           off + 11 + t->size <= v->size;
}

static uint64_t next_tag(const Tag *t)
{
    return t->off + 11 + t->size + 4;
}

// A tag at off that looks like one: stream ID 0 and the size after it right (or a tag header after that)
static bool plausible(Flv *v, uint64_t off, Tag *t)
{
    if (!tag_at(v, off, t))
        return false;
    const uint8_t *h = at(v, off, 11);
    if (!h || h[8] || h[9] || h[10])
        return false;
    uint64_t end = off + 11 + t->size;
    if (end + 4 >= v->size)
        return end <= v->size;
    const uint8_t *p = at(v, end, 15 <= v->size - end ? 15 : 4);
    if (!p)
        return false;
    if (be32(p) == t->size + 11)
        return true;
    return end + 15 <= v->size && (p[4] == 8 || p[4] == 9 || p[4] == 18) && !p[12] && !p[13] && !p[14];
}

// The first tag that looks like one at or after from, within limit bytes; 0 if none
static uint64_t resync(Flv *v, uint64_t from, uint64_t limit, Tag *t)
{
    uint64_t end = RT_MIN(from + limit, v->size);
    for (uint64_t q = RT_MAX(from, v->first_tag); q + 11 <= end; q++) {
        const uint8_t *h = at(v, q, 11);
        if (!h)
            return 0;
        int type = h[0] & 0x1f;
        if ((type == 8 || type == 9 || type == 18) && !(h[0] & 0xc0) && !h[8] && !h[9] && !h[10] && plausible(v, q, t))
            return q;
    }
    return 0;
}

static uint32_t codec_by_fourcc(uint32_t cc, bool video)
{
    if (video)
        return cc == FOURCC('a', 'v', 'c', '1') ? DEMUX_H264 : cc == FOURCC('h', 'v', 'c', '1') ? DEMUX_HEVC
             : cc == FOURCC('a', 'v', '0', '1') ? DEMUX_AV1  : cc == FOURCC('v', 'p', '0', '9') ? DEMUX_VP9
             : cc == FOURCC('v', 'p', '0', '8') ? DEMUX_VP8  : 0;
    return cc == FOURCC('m', 'p', '4', 'a') ? DEMUX_AAC : cc == FOURCC('.', 'm', 'p', '3') ? DEMUX_MP3
         : cc == FOURCC('a', 'c', '-', '3') || cc == FOURCC('e', 'c', '-', '3') ? DEMUX_AC3
         : cc == FOURCC('O', 'p', 'u', 's') ? DEMUX_OPUS : 0;
}

static void video_frame(const uint8_t *p, uint32_t n, Frame *f)
{
    memset(f, 0, sizeof(*f));
    if (n < 1)
        return;
    if (p[0] & 0x80) { // Enhanced RTMP
        if (n < 5)
            return;
        int ftype = p[0] >> 4 & 7, ptype = p[0] & 15;
        f->id = -1;
        f->fourcc = be32(p + 1);
        f->codec = codec_by_fourcc(f->fourcc, true);
        f->key = ftype == 1;
        f->hdr = 5;
        if (ftype == 5)
            return;
        if (ptype == 0) {
            f->kind = F_CONFIG;
        } else if (ptype == 1 || ptype == 3) {
            f->kind = F_FRAME;
            if (ptype == 1 && (f->codec == DEMUX_H264 || f->codec == DEMUX_HEVC)) {
                if (n < 8) {
                    f->kind = F_SKIP;
                    return;
                }
                f->cts = si24(p + 5);
                f->hdr = 8;
            }
        } else if (ptype == 2) {
            f->kind = F_END;
        }
        return;
    }
    int ftype = p[0] >> 4, id = p[0] & 15;
    f->id = id;
    f->key = ftype == 1;
    f->codec = id == 7 ? DEMUX_H264 : id == 12 ? DEMUX_HEVC : id == 2 ? DEMUX_FLV1 : 0;
    if (ftype == 5)
        return;
    if (id == 7 || id == 12) {
        if (n < 5)
            return;
        f->hdr = 5;
        f->kind = p[1] == 0 ? F_CONFIG : p[1] == 1 ? F_FRAME : p[1] == 2 ? F_END : F_SKIP;
        f->cts = si24(p + 2);
    } else {
        f->kind = F_FRAME;
        f->hdr = 1;
    }
}

static void audio_frame(const uint8_t *p, uint32_t n, Frame *f)
{
    memset(f, 0, sizeof(*f));
    if (n < 1)
        return;
    int fmt = p[0] >> 4;
    f->key = true;
    f->id = fmt;
    f->hdr = 1;
    f->kind = F_FRAME;
    switch (fmt) {
    case 9: // Enhanced RTMP: a packet type and a FourCC
        f->kind = F_SKIP;
        if (n < 5)
            return;
        f->id = -1;
        f->fourcc = be32(p + 1);
        f->codec = codec_by_fourcc(f->fourcc, false);
        f->hdr = 5;
        f->kind = (p[0] & 15) == 0 ? F_CONFIG : (p[0] & 15) == 1 ? F_FRAME : F_SKIP;
        break;
    case 10:
        f->codec = DEMUX_AAC;
        f->hdr = 2;
        f->kind = n < 2 ? F_SKIP : p[1] == 0 ? F_CONFIG : F_FRAME;
        break;
    case 2:
    case 14: f->codec = DEMUX_MP3; break;
    case 0:
    case 3:
    case 7:
    case 8: f->codec = DEMUX_PCM; break;
    }
}

// The tag's data (whole, or its first bytes with whole false) and the frame it holds; false if it isn't ours
static bool parse(Flv *v, const Tag *t, Frame *f, const uint8_t **data, bool whole)
{
    if (t->filtered || t->type != (v->kind == DEMUX_VIDEO ? 9 : 8))
        return false;
    uint32_t n = whole ? t->size : RT_MIN(t->size, 8u);
    const uint8_t *p = at(v, t->off + 11, n);
    if (!p)
        return false;
    if (v->kind == DEMUX_VIDEO)
        video_frame(p, n, f);
    else
        audio_frame(p, n, f);
    if (f->kind == F_FRAME && !whole && t->size < f->hdr)
        f->kind = F_SKIP;
    *data = p;
    return true;
}

// ---------------------------------------------------------------------------
// onMetaData (AMF0): the duration, frame rate, size and the keyframe index

typedef struct Amf {
    const uint8_t *p;
    size_t n, i;
    bool bad;
} Amf;

static const uint8_t *amf_take(Amf *a, size_t k)
{
    if (a->bad || k > a->n - a->i) {
        a->bad = true;
        return NULL;
    }
    a->i += k;
    return a->p + a->i - k;
}

static double amf_bits(const uint8_t *p)
{
    uint64_t b = (uint64_t)be32(p) << 32 | be32(p + 4);
    double d;
    memcpy(&d, &b, 8);
    return d;
}

static void amf_skip(Amf *a, int depth);

// The pairs of an object or ECMA array, skipped up to its end marker
static void amf_skip_pairs(Amf *a, int depth)
{
    while (!a->bad) {
        const uint8_t *k = amf_take(a, 2);
        if (!k)
            return;
        uint32_t len = be16(k);
        if (!len && a->i < a->n && a->p[a->i] == 9) {
            a->i++;
            return;
        }
        amf_take(a, len);
        amf_skip(a, depth + 1);
    }
}

static void amf_skip(Amf *a, int depth)
{
    const uint8_t *t = amf_take(a, 1), *q;
    if (!t || depth > 16) {
        a->bad = true;
        return;
    }
    switch (*t) {
    case 0: amf_take(a, 8); break;
    case 1: amf_take(a, 1); break;
    case 2:
        if ((q = amf_take(a, 2)))
            amf_take(a, be16(q));
        break;
    case 3: amf_skip_pairs(a, depth); break;
    case 5:
    case 6: break;
    case 7: amf_take(a, 2); break;
    case 8:
        amf_take(a, 4);
        amf_skip_pairs(a, depth);
        break;
    case 10:
        if ((q = amf_take(a, 4)))
            for (uint32_t i = be32(q); i-- && !a->bad;)
                amf_skip(a, depth + 1);
        break;
    case 11: amf_take(a, 10); break;
    case 12:
    case 15:
        if ((q = amf_take(a, 4)))
            amf_take(a, be32(q));
        break;
    case 16:
        if ((q = amf_take(a, 2)))
            amf_take(a, be16(q));
        amf_skip_pairs(a, depth);
        break;
    default: a->bad = true; break;
    }
}

// A number value; any other kind of value is skipped (false)
static bool amf_number(Amf *a, double *d)
{
    if (a->i < a->n && a->p[a->i] == 0) {
        const uint8_t *q = amf_take(a, 9);
        if (q) {
            *d = amf_bits(q + 1);
            return true;
        }
        return false;
    }
    amf_skip(a, 0);
    return false;
}

// The next key of an object (false at its end, or when it's damaged)
static bool amf_key(Amf *a, char *key, size_t cap)
{
    const uint8_t *k = amf_take(a, 2);
    if (!k)
        return false;
    uint32_t len = be16(k);
    if (!len && a->i < a->n && a->p[a->i] == 9) {
        a->i++;
        return false;
    }
    const uint8_t *s = amf_take(a, len);
    if (!s)
        return false;
    size_t m = RT_MIN((size_t)len, cap - 1);
    memcpy(key, s, m);
    key[m] = 0;
    return true;
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// A strict array of numbers into a new array (count in *n); NULL if it isn't one
static double *amf_numbers(Amf *a, uint32_t *n)
{
    *n = 0;
    if (a->i >= a->n || a->p[a->i] != 10) {
        amf_skip(a, 0);
        return NULL;
    }
    a->i++;
    const uint8_t *q = amf_take(a, 4);
    uint32_t count = q ? be32(q) : 0;
    if (!count || count > (a->n - a->i) / 9) {
        a->bad = true;
        return NULL;
    }
    double *d = rt_alloc((size_t)count * sizeof(double));
    for (uint32_t i = 0; i < count && !a->bad; i++)
        if (!amf_number(a, d ? &d[i] : &(double){ 0 }) && d)
            d[i] = -1;
    *n = count;
    return d;
}

static void meta_keyframes(Flv *v, Amf *a)
{
    if (a->i >= a->n || (a->p[a->i] != 3 && a->p[a->i] != 8)) {
        amf_skip(a, 0);
        return;
    }
    if (a->p[a->i++] == 8)
        amf_take(a, 4);
    double *times = NULL, *pos = NULL;
    uint32_t nt = 0, np = 0;
    char key[32];
    while (amf_key(a, key, sizeof(key))) {
        if (same(key, "times") && !times)
            times = amf_numbers(a, &nt);
        else if (same(key, "filepositions") && !pos)
            pos = amf_numbers(a, &np);
        else
            amf_skip(a, 1);
    }
    uint32_t n = RT_MIN(nt, np);
    if (times && pos && n) {
        v->kf_ms = rt_alloc((size_t)n * sizeof(int64_t));
        v->kf_pos = rt_alloc((size_t)n * sizeof(uint64_t));
        for (uint32_t i = 0; v->kf_ms && v->kf_pos && i < n; i++)
            if (times[i] >= 0 && times[i] < 1e9 && pos[i] > 0 && pos[i] < (double)v->size &&
                (!v->kf_count || times[i] * 1000.0 >= (double)v->kf_ms[v->kf_count - 1])) {
                v->kf_ms[v->kf_count] = (int64_t)(times[i] * 1000.0);
                v->kf_pos[v->kf_count++] = (uint64_t)pos[i];
            }
    }
    rt_free(times);
    rt_free(pos);
}

static void meta(Flv *v, const uint8_t *p, uint32_t n)
{
    Amf a = { p, n, 0, false };
    const uint8_t *t = amf_take(&a, 3);
    if (!t || t[0] != 2 || be16(t + 1) != 10)
        return;
    const uint8_t *name = amf_take(&a, 10);
    if (!name || memcmp(name, "onMetaData", 10) || a.i >= a.n)
        return;
    uint8_t type = a.p[a.i++];
    if (type == 8)
        amf_take(&a, 4);
    else if (type != 3)
        return;
    char key[32];
    while (amf_key(&a, key, sizeof(key))) {
        double d = 0;
        if (same(key, "keyframes")) {
            meta_keyframes(v, &a);
        } else if (amf_number(&a, &d) && d > 0 && d < 1e9) {
            if (same(key, "duration"))
                v->meta_duration = d;
            else if (same(key, "framerate"))
                v->meta_fps = d;
            else if (same(key, "width"))
                v->meta_w = d;
            else if (same(key, "height"))
                v->meta_h = d;
        }
    }
}

// ---------------------------------------------------------------------------
// Configuration records

static bool keep(uint8_t **dst, uint32_t *dst_size, const uint8_t *src, uint32_t n)
{
    uint8_t *c = rt_alloc(n ? n : 1);
    if (!c)
        return false;
    memcpy(c, src, n);
    rt_free(*dst);
    *dst = c;
    *dst_size = n;
    return true;
}

// An avcC's or hvcC's parameter sets as NAL units with nal_len-byte lengths before them; their size
static uint32_t param_sets(uint32_t codec, const uint8_t *c, uint32_t n, int nal_len, uint8_t *out, uint32_t cap)
{
    uint32_t o = 0, i;
#define PUT(src, len)                                                                                                  \
    do {                                                                                                               \
        if ((src) + (len) > c + n || o + (uint32_t)nal_len + (len) > cap)                                              \
            return o;                                                                                                  \
        for (int k = 0; k < nal_len; k++)                                                                              \
            out[o + k] = (uint8_t)((len) >> (8 * (nal_len - 1 - k)));                                                  \
        memcpy(out + o + nal_len, (src), (len));                                                                       \
        o += (uint32_t)nal_len + (len);                                                                                \
    } while (0)
    if (codec == DEMUX_H264) {
        if (n < 7)
            return 0;
        i = 6;
        for (int s = 0, count = c[5] & 31; s < count && i + 2 <= n; s++) {
            uint32_t len = be16(c + i);
            PUT(c + i + 2, len);
            i += 2 + len;
        }
        if (i >= n)
            return o;
        for (int s = 0, count = c[i++]; s < count && i + 2 <= n; s++) {
            uint32_t len = be16(c + i);
            PUT(c + i + 2, len);
            i += 2 + len;
        }
    } else {
        if (n < 23)
            return 0;
        i = 23;
        for (int arr = 0, arrays = c[22]; arr < arrays && i + 3 <= n; arr++) {
            uint32_t count = be16(c + i + 1);
            i += 3;
            for (uint32_t s = 0; s < count && i + 2 <= n; s++) {
                uint32_t len = be16(c + i);
                PUT(c + i + 2, len);
                i += 2 + len;
            }
        }
    }
#undef PUT
    return o;
}

// A configuration record from the stream: one that differs from the one in force sends its parameter sets on
static void new_config(Flv *v, const uint8_t *c, uint32_t n)
{
    if (v->cur && n == v->cur_size && !memcmp(c, v->cur, n))
        return;
    if (!keep(&v->cur, &v->cur_size, c, n))
        return;
    if (v->codec != DEMUX_H264 && v->codec != DEMUX_HEVC)
        return; // (the others' records hold nothing a decoder would need mid-stream)
    uint32_t cap = n * 2 + 64;
    uint8_t *ps = rt_alloc(cap);
    if (!ps)
        return;
    uint32_t len = param_sets(v->codec, c, n, v->nal_len, ps, cap);
    rt_free(v->pending);
    v->pending = ps;
    v->pending_size = len;
    rt_log("flv: a new %s configuration record: its parameter sets go before the next frame",
           v->codec == DEMUX_H264 ? "H.264" : "HEVC");
}

// ---------------------------------------------------------------------------

void flv_close(Flv *v)
{
    if (!v)
        return;
    if (v->f != INVALID_HANDLE_VALUE)
        CloseHandle(v->f);
    rt_free(v->win);
    rt_free(v->pkt);
    rt_free(v->config);
    rt_free(v->cur);
    rt_free(v->pending);
    rt_free(v->kf_ms);
    rt_free(v->kf_pos);
    rt_free(v);
}

static const char *codec_name(bool video, int id, uint32_t fourcc, char *buf, size_t cap)
{
    static const char *const vnames[16] = { NULL, NULL, "Sorenson H.263", "Screen video", "VP6", "VP6 with alpha",
                                            "Screen video 2", "H.264", NULL, NULL, NULL, NULL, "HEVC" };
    static const char *const anames[16] = { "PCM", "ADPCM", "MP3", "PCM", "Nellymoser", "Nellymoser", "Nellymoser",
                                            "G.711 A-law", "G.711 mu-law", NULL, "AAC", "Speex", NULL, NULL, "MP3",
                                            "device-specific sound" };
    if (id < 0) {
        rt_snprintf(buf, cap, "%c%c%c%c", (char)(fourcc >> 24), (char)(fourcc >> 16), (char)(fourcc >> 8), (char)fourcc);
        return buf;
    }
    const char *n = (video ? vnames : anames)[id & 15];
    if (n)
        return n;
    rt_snprintf(buf, cap, "%s codec %d", video ? "video" : "sound", id);
    return buf;
}

int flv_open(Flv **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    uint8_t h[9];
    DWORD got = 0;
    LARGE_INTEGER size;
    if (!ReadFile(f, h, 9, &got, NULL) || got != 9 || h[0] != 'F' || h[1] != 'L' || h[2] != 'V' || h[3] != 1 ||
        !GetFileSizeEx(f, &size)) {
        CloseHandle(f);
        return 0;
    }
    Flv *v = rt_alloc(sizeof(*v));
    if (!v) {
        CloseHandle(f);
        return -1;
    }
    v->f = f;
    v->size = (uint64_t)size.QuadPart;
    v->kind = kind;
    v->first_tag = (uint64_t)RT_MAX(be32(h + 5), 9u) + 4;
    v->first_ms = INT64_MIN;
    if (kind == DEMUX_SUBTITLE || index > 0) {
        rt_strcpy(err, errcap, kind == DEMUX_SUBTITLE ? "no subtitle track" : "no such track");
        flv_close(v);
        return -1;
    }
    bool video = kind == DEMUX_VIDEO;

    // The first tags: onMetaData, the codec, its configuration record, the frame step
    Frame first = { 0 };
    uint8_t first_byte = 0;
    bool found = false, have_meta = false;
    int64_t steps[33];
    int nsteps = 0;
    Tag tag;
    uint64_t off = v->first_tag;
    for (int seen = 0; seen < 4000 && off - v->first_tag < (64u << 20) && tag_at(v, off, &tag); seen++) {
        if (tag.type == 18 && !tag.filtered && !have_meta) {
            const uint8_t *p = at(v, off + 11, tag.size);
            if (p)
                meta(v, p, tag.size);
            have_meta = true;
        } else {
            Frame fr;
            const uint8_t *p;
            if (parse(v, &tag, &fr, &p, true) && fr.kind != F_SKIP) {
                if (!found) {
                    first = fr;
                    first_byte = p[0];
                    found = true;
                }
                if (fr.kind == F_CONFIG && !v->config && fr.codec == first.codec && tag.size > fr.hdr)
                    keep(&v->config, &v->config_size, p + fr.hdr, tag.size - fr.hdr);
                if (fr.kind == F_FRAME) {
                    if (v->first_ms == INT64_MIN)
                        v->first_ms = tag.ms;
                    if (nsteps < 33)
                        steps[nsteps++] = tag.ms;
                }
            }
        }
        bool needs_config = first.codec == DEMUX_H264 || first.codec == DEMUX_HEVC || first.codec == DEMUX_AAC ||
                            first.codec == DEMUX_OPUS;
        if (found && (v->config || !needs_config) && nsteps >= 33)
            break;
        off = next_tag(&tag);
    }
    if (!found || v->first_ms == INT64_MIN) {
        rt_strcpy(err, errcap, video ? "no video track" : "no audio track");
        flv_close(v);
        return -1;
    }

    memset(t, 0, sizeof(*t));
    char buf[40];
    rt_strcpy(t->codec_name, sizeof(t->codec_name), codec_name(video, first.id, first.fourcc, buf, sizeof(buf)));
    v->codec = first.codec;
    v->id = first.id;
    v->fourcc = first.fourcc;
    if (v->codec == DEMUX_H264 && v->config_size >= 7)
        v->nal_len = (v->config[4] & 3) + 1;
    else if (v->codec == DEMUX_HEVC && v->config_size >= 23)
        v->nal_len = (v->config[21] & 3) + 1;
    bool ok = true;
    if ((v->codec == DEMUX_H264 || v->codec == DEMUX_HEVC) && !v->nal_len)
        ok = false;
    if ((v->codec == DEMUX_AAC && !v->config) ||
        (v->codec == DEMUX_OPUS && (v->config_size < 19 || memcmp(v->config, "OpusHead", 8))))
        ok = false;
    if (v->codec == DEMUX_PCM) { // the format byte: rate, sample size, channels
        PcmFormat *pf = &v->pcm;
        int fmt = first_byte >> 4;
        static const uint32_t rates[4] = { 5512, 11025, 22050, 44100 };
        if (fmt == 7 || fmt == 8) {
            pf->kind = fmt == 7 ? PCM_ALAW : PCM_MULAW;
            pf->bytes = 1;
            pf->bits = 8;
            pf->rate = 8000;
        } else {
            bool wide = first_byte & 2;
            pf->kind = wide ? PCM_INT : PCM_UINT;
            pf->bytes = wide ? 2 : 1;
            pf->bits = wide ? 16 : 8;
            pf->rate = rates[first_byte >> 2 & 3];
        }
        pf->channels = (first_byte & 1) ? 2 : 1;
        pcm_finish(pf);
        t->config = (const uint8_t *)pf;
        t->config_size = sizeof(*pf);
        t->sample_rate = pf->rate;
        t->channels = pf->channels;
    } else if (v->codec != DEMUX_VP9 && v->codec != DEMUX_VP8 && v->config) {
        t->config = v->config;
        t->config_size = v->config_size;
    }
    if (ok && v->config)
        keep(&v->cur, &v->cur_size, v->config, v->config_size);
    t->codec = ok ? v->codec : 0;

    // the frame step: the commonest step between the first timestamps, or onMetaData's frame rate
    if (video) {
        int64_t best = 0;
        int best_n = 0;
        for (int i = 1; i < nsteps; i++) {
            int64_t d = steps[i] - steps[i - 1], n = 0;
            for (int j = 1; j < nsteps; j++)
                n += steps[j] - steps[j - 1] == d;
            if (d > 0 && n > best_n)
                best = d, best_n = (int)n;
        }
        t->frame_duration = v->meta_fps > 0 ? (int64_t)((double)HNS_PER_SEC / v->meta_fps) : best * HNS_PER_MS;
        t->width = (uint16_t)RT_MIN(v->meta_w, 65535.0);
        t->height = (uint16_t)RT_MIN(v->meta_h, 65535.0);
    }
    // the duration: to the last tag's time, else as onMetaData says
    const uint8_t *p = at(v, v->size - 4, 4);
    uint32_t last = p ? be32(p) : 0;
    if (last >= 11 && last <= v->size - 4 - v->first_tag && tag_at(v, v->size - 4 - last, &tag) && tag.size + 11 == last &&
        tag.ms > v->first_ms)
        t->duration = (tag.ms - v->first_ms) * HNS_PER_MS + t->frame_duration;
    else if (v->meta_duration > 0)
        t->duration = (int64_t)(v->meta_duration * (double)HNS_PER_SEC);
    t->count = 1;
    t->index = 0;
    DemuxTrackInfo *e = &t->list[0];
    e->codec = t->codec;
    rt_strcpy(e->codec_name, sizeof(e->codec_name), t->codec_name);
    e->is_default = true;
    e->channels = t->channels;
    e->sample_rate = t->sample_rate;
    rt_log("flv: %s %s%s%s, %.3f s%s", video ? "video" : "sound", t->codec_name, ok ? "" : " (without its configuration)",
           v->config ? ", configuration record" : "", (double)t->duration / HNS_PER_SEC,
           v->kf_count ? ", a keyframe index" : "");
    v->pos = v->first_tag;
    *out = v;
    return 1;
}

bool flv_read(Flv *v, DemuxPacket *p)
{
    for (;;) {
        Tag t;
        if (!tag_at(v, v->pos, &t)) {
            if (v->pos + 15 >= v->size)
                return false;
            uint64_t q = resync(v, v->pos + 1, 4u << 20, &t); // damaged: on to the next tag that looks whole
            if (!q)
                return false;
            rt_log("flv: damaged at %llu: on from %llu", (unsigned long long)v->pos, (unsigned long long)q);
            v->pos = q;
            v->discontinuity = true;
            continue;
        }
        v->pos = next_tag(&t);
        Frame f;
        const uint8_t *d;
        if (!parse(v, &t, &f, &d, true))
            continue;
        if (f.kind == F_CONFIG && f.codec == v->codec && t.size > f.hdr) {
            new_config(v, d + f.hdr, t.size - f.hdr);
            continue;
        }
        if (f.kind != F_FRAME || f.codec != v->codec || t.size <= f.hdr)
            continue;
        const uint8_t *data = d + f.hdr;
        uint32_t n = t.size - f.hdr;
        if (v->pending_size) {
            size_t need = (size_t)v->pending_size + n;
            if (v->pkt_cap < need) {
                uint8_t *b = rt_realloc(v->pkt, need);
                if (!b)
                    return false;
                v->pkt = b;
                v->pkt_cap = need;
            }
            memcpy(v->pkt, v->pending, v->pending_size);
            memcpy(v->pkt + v->pending_size, data, n);
            data = v->pkt;
            n += v->pending_size;
            v->pending_size = 0;
        }
        p->data = data;
        p->size = n;
        p->pts = (t.ms + f.cts) * HNS_PER_MS;
        p->sync = v->kind == DEMUX_AUDIO || f.key;
        p->discontinuity = v->discontinuity;
        v->discontinuity = false;
        return true;
    }
}

// From from on, the last tag of ours that decoding can start at, at or before ms (by its presentation time);
// with the last configuration record before it in *cfg (0: none)
static bool scan(Flv *v, uint64_t from, int64_t ms, uint64_t *hit, uint64_t *cfg)
{
    bool found = false;
    uint64_t cfg_seen = 0;
    *cfg = 0;
    Tag t;
    for (uint64_t off = from, n = 0; n < 200000 && tag_at(v, off, &t); off = next_tag(&t), n++) {
        if (t.ms > ms + 2000) // (sound and video interleave loosely)
            break;
        Frame f;
        const uint8_t *d;
        if (!parse(v, &t, &f, &d, false) || f.codec != v->codec)
            continue;
        if (f.kind == F_CONFIG)
            cfg_seen = off;
        if (f.kind == F_FRAME && (v->kind == DEMUX_AUDIO || f.key) && t.ms + f.cts <= ms) {
            *hit = off;
            *cfg = cfg_seen;
            found = true;
        }
    }
    return found;
}

// A tag whose time is at or before ms, found by halving the file (the first tag if none is)
static uint64_t locate(Flv *v, int64_t ms)
{
    uint64_t lo = v->first_tag, hi = v->size;
    for (int i = 0; i < 64 && hi - lo > 256 * 1024; i++) {
        uint64_t mid = lo + (hi - lo) / 2;
        Tag t;
        uint64_t q = resync(v, mid, 1u << 20, &t);
        if (!q || q >= hi)
            hi = mid;
        else if (t.ms <= ms)
            lo = q;
        else
            hi = mid;
    }
    return lo;
}

bool flv_seek(Flv *v, int64_t pts)
{
    int64_t ms = pts >= 0 ? pts / HNS_PER_MS : -1;
    uint64_t start = v->first_tag, hit = 0, cfg = 0;
    bool found = false;
    if (ms > v->first_ms) {
        if (v->kf_count) { // onMetaData's index: from the last keyframe at or before ms
            uint32_t k = 0;
            while (k + 1 < v->kf_count && v->kf_ms[k + 1] <= ms)
                k++;
            Tag t;
            if (v->kf_ms[k] <= ms && plausible(v, v->kf_pos[k], &t))
                found = scan(v, v->kf_pos[k], ms, &hit, &cfg);
        }
        for (int64_t back = 2000; !found; back *= 2) { // halving the file, from a little before, and further back
            uint64_t q = locate(v, ms - back);
            found = scan(v, q, ms, &hit, &cfg);
            if (q == v->first_tag || back > 24 * 3600 * 1000LL)
                break;
        }
        if (found)
            start = hit;
    }
    v->pos = start;
    v->pending_size = 0;
    v->discontinuity = false;
    // after the seek, the configuration in force there
    if (v->config)
        keep(&v->cur, &v->cur_size, v->config, v->config_size);
    if (cfg) {
        Tag t;
        Frame f;
        const uint8_t *d;
        if (tag_at(v, cfg, &t) && parse(v, &t, &f, &d, true) && f.kind == F_CONFIG && t.size > f.hdr)
            new_config(v, d + f.hdr, t.size - f.hdr);
    }
    return true;
}
