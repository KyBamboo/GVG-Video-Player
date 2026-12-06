// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// avi.c - AVI files. See avi.h.
//
// A RIFF file of form 'AVI ': a 'hdrl' list with each stream's header (strh) and
// format (strf, a BITMAPINFOHEADER or WAVEFORMATEX), then a 'movi' list of chunks
// named by stream number and kind ("00dc", "01wb"), possibly gathered in 'rec '
// lists, then an 'idx1' index. OpenDML adds further RIFF 'AVIX' pieces, each with
// its own 'movi', and two-level indexes ('indx' in the header, 'ix##' chunks).
//
// Opening builds a table of the track's chunks: from the OpenDML index, else
// from idx1, else, for a file that lost its index, by walking the 'movi' lists.
//
// AVI has no timestamps. A video chunk's time is its number over the stream's
// rate, and that is the order of decoding: with B-frames, pictures come out
// numbered in output order (DemuxTrack.no_pts), counting from the time of the
// first packet after opening, a seek or a stretch of empty chunks (which repeat
// the picture before). Audio is counted the same way: its first packet carries
// its time and the rest follow on, because a header's rate for variable bit rate
// audio is often only roughly true.
//
// What's in the chunks is made to what the decoders take: H.264 and HEVC from
// start codes to lengths, with a configuration record from the parameter sets
// found; MPEG audio, AC-3 and DTS, which chunks may cut anywhere, into whole frames.
#include "avi.h"
#include "pcm.h"
#include "mp3.h"
#include "ac3.h"
#include "dts.h"

#define MAX_HEADER (16u << 20)   // the 'hdrl' list, at most
#define MAX_CHUNK (256u << 20)   // a chunk, at most
#define MAX_MOVI 4096            // RIFF pieces
#define MAX_STREAMS 64

#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

typedef struct Entry {
    uint64_t offset; // of the data
    uint32_t size;
    bool key;
    int64_t pts;     // 100 ns
} Entry;

typedef struct Range {
    uint64_t start, end;
} Range;

typedef enum Cut {
    CUT_WHOLE,  // a chunk is a packet
    CUT_BLOCKS, // whole blocks of block_align bytes
    CUT_MP3,
    CUT_AC3,
    CUT_DTS,
} Cut;

struct Avi {
    HANDLE file;
    uint64_t size;
    DemuxKind kind;
    Entry *index;
    uint32_t count, cap, next;
    bool resync;        // the next packet says its time
    bool no_pts;        // the rest of the packets don't
    uint8_t *config;
    // video
    bool start_codes;   // H.264 or HEVC with start codes, to be made lengths
    uint8_t *raw;
    uint32_t raw_cap;
    uint8_t *out;
    uint32_t out_cap;
    int64_t frame_duration;
    // audio
    Cut cut;
    uint32_t block_align;
    uint32_t avg_bytes;
    uint8_t *buf;       // bytes waiting to be cut
    size_t buf_len, buf_cap;
    int64_t buf_pts;    // time of the chunk the bytes begin in
    bool at_end;
};

static uint32_t rd16(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8;
}

static uint32_t rd32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t rd64(const uint8_t *p)
{
    return rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// ---------------------------------------------------------------------------
// The chunks

static bool add_entry(Avi *a, uint64_t offset, uint32_t size, bool key)
{
    if (a->count == a->cap) {
        uint32_t cap = a->cap ? a->cap * 2 : 4096;
        Entry *bigger = rt_realloc(a->index, (size_t)cap * sizeof(Entry));
        if (!bigger)
            return false;
        a->index = bigger;
        a->cap = cap;
    }
    a->index[a->count++] = (Entry){ offset, size, key, 0 };
    return true;
}

// The stream number and kind in a chunk's name: "00dc", "01wb"; -1 if it's no such chunk.
static int chunk_stream(uint32_t id)
{
    int c0 = (int)(id & 255) - '0', c1 = (int)(id >> 8 & 255) - '0';
    if (c0 < 0 || c0 > 9 || c1 < 0 || c1 > 9)
        return -1;
    return c0 * 10 + c1;
}

static bool is_data(uint32_t id, DemuxKind kind)
{
    uint32_t two = id >> 16;
    if (kind == DEMUX_AUDIO) // (or type-1 DV's "##__", its sound in the video's DIF frames)
        return two == ('w' | 'b' << 8) || two == ('_' | '_' << 8);
    return two == ('d' | 'c' << 8) || two == ('d' | 'b' << 8) || two == ('_' | '_' << 8); // ("##__": type-1 DV's)
}

// OpenDML: the stream's 'indx' from its header, and the chunks of 'ix##' it points to.
static void read_standard_index(Avi *a, const uint8_t *b, uint32_t n)
{
    if (n < 24 || rd16(b) != 2 || b[2] != 0 || b[3] != 1)
        return;
    uint32_t count = rd32(b + 4);
    uint64_t base = rd64(b + 12);
    if (count > (n - 24) / 8)
        count = (n - 24) / 8;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = rd32(b + 24 + 8 * i), size = rd32(b + 28 + 8 * i);
        uint32_t bytes = size & 0x7fffffff;
        if (base + off + bytes > a->size)
            break;
        if (!add_entry(a, base + off, bytes, !(size >> 31)))
            return;
    }
}

static void read_opendml_index(Avi *a, const uint8_t *indx, uint32_t n)
{
    if (n < 24 || indx[2] != 0)
        return;
    if (indx[3] == 1) { // a one-level index
        read_standard_index(a, indx, n);
        return;
    }
    if (indx[3] != 0 || rd16(indx) != 4)
        return;
    uint32_t count = rd32(indx + 4);
    if (count > (n - 24) / 16)
        count = (n - 24) / 16;
    uint8_t *b = NULL;
    uint32_t cap = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t off = rd64(indx + 24 + 16 * i);
        uint32_t size = rd32(indx + 32 + 16 * i);
        if (!off || off + size > a->size || size < 32 || size > MAX_CHUNK)
            continue;
        if (size > cap) {
            rt_free(b);
            b = rt_alloc(size);
            cap = b ? size : 0;
            if (!b)
                return;
        }
        if (read_at(a->file, off, b, size) && (rd32(b) & 0xffff) == ('i' | 'x' << 8))
            read_standard_index(a, b + 8, size - 8);
    }
    rt_free(b);
}

// idx1: offsets from the 'movi' fourcc, or (some writers) from the start of the file.
static void read_idx1(Avi *a, uint64_t pos, uint32_t size, uint64_t movi, int stream)
{
    if (size < 16 || pos + size > a->size || size > (1u << 30))
        return;
    uint8_t *b = rt_alloc(size);
    if (!b)
        return;
    if (read_at(a->file, pos, b, size)) {
        uint32_t n = size / 16;
        uint64_t base = movi;
        for (uint32_t i = 0; i < n; i++) { // the first data chunk's name must be where its entry says
            uint32_t id = rd32(b + 16 * i);
            if (chunk_stream(id) < 0)
                continue;
            uint8_t h[4];
            uint32_t off = rd32(b + 16 * i + 8);
            if (read_at(a->file, base + off, h, 4) && rd32(h) == id)
                break;
            base = read_at(a->file, off, h, 4) && rd32(h) == id ? 0 : movi;
            break;
        }
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = b + 16 * i;
            uint32_t id = rd32(e), flags = rd32(e + 4), off = rd32(e + 8), bytes = rd32(e + 12);
            if (chunk_stream(id) != stream || !is_data(id, a->kind) || (flags & 1))
                continue;
            if (base + off + 8 + bytes > a->size) // the file is cut short
                break;
            if (!add_entry(a, base + off + 8, bytes, (flags & 0x10) != 0))
                break;
        }
    }
    rt_free(b);
}

// Is the picture at the start of this chunk one decoding can start at?
// Only for a file without an index, which says so for the others.
static bool looks_key(uint32_t codec, const uint8_t *p, uint32_t n)
{
    if (codec == DEMUX_H264 || codec == DEMUX_HEVC) {
        for (uint32_t i = 0; i + 4 < n; i++)
            if (!p[i] && !p[i + 1] && p[i + 2] == 1) {
                int t = codec == DEMUX_H264 ? p[i + 3] & 31 : p[i + 3] >> 1 & 63;
                if (codec == DEMUX_H264 ? t == 5 || t == 7 : (t >= 16 && t <= 23) || t == 33)
                    return true;
            }
        return false;
    }
    if (codec == DEMUX_MPEG2V) {
        for (uint32_t i = 0; i + 4 < n; i++)
            if (!p[i] && !p[i + 1] && p[i + 2] == 1 && (p[i + 3] == 0xb3 || p[i + 3] == 0xb8))
                return true;
        return false;
    }
    if (codec == DEMUX_VP8)
        return n && !(p[0] & 1);
    return true;
}

// A file without a usable index: the 'movi' lists, chunk by chunk.
static void walk_movi(Avi *a, const Range *r, int ranges, int stream, uint32_t codec)
{
    uint8_t h[8 + 256];
    for (int k = 0; k < ranges; k++) {
        uint64_t pos = r[k].start;
        while (pos + 8 <= r[k].end) {
            uint32_t want = (uint32_t)RT_MIN(r[k].end - pos, (uint64_t)sizeof(h));
            if (!read_at(a->file, pos, h, want))
                return;
            uint32_t id = rd32(h), size = rd32(h + 4);
            if (id == FOURCC('L', 'I', 'S', 'T')) { // 'rec ': its chunks are read as if at this level
                pos += 12;
                continue;
            }
            if (pos + 8 + size > r[k].end && pos + 8 + size > a->size) { // cut short: what's there of it is lost
                return;
            }
            if (chunk_stream(id) < 0 && id != FOURCC('J', 'U', 'N', 'K') && (id & 0xffff) != ('i' | 'x' << 8)
                && id != FOURCC('i', 'd', 'x', '1') && !size) { // nothing here we know: search on word by word
                pos += 2;
                continue;
            }
            if (chunk_stream(id) == stream && is_data(id, a->kind))
                if (!add_entry(a, pos + 8, size, looks_key(codec, h + 8, RT_MIN(size, want - 8))))
                    return;
            pos += 8 + (uint64_t)size + (size & 1);
        }
    }
}

// ---------------------------------------------------------------------------
// Video: parameter sets and start codes

static bool out_room(Avi *a, uint32_t n)
{
    if (n <= a->out_cap)
        return true;
    rt_free(a->out);
    a->out_cap = n + n / 2;
    if (!(a->out = rt_alloc(a->out_cap))) {
        a->out_cap = 0;
        return false;
    }
    return true;
}

// Reads the chunk into raw.
static bool read_chunk(Avi *a, const Entry *e)
{
    if (e->size > MAX_CHUNK)
        return false;
    if (e->size > a->raw_cap) {
        rt_free(a->raw);
        a->raw_cap = e->size + e->size / 4 + 4096;
        if (!(a->raw = rt_alloc(a->raw_cap))) {
            a->raw_cap = 0;
            return false;
        }
    }
    return read_at(a->file, e->offset, a->raw, e->size);
}

// Each NAL unit in the start-coded bytes [p, p + n): its start and length.
static const uint8_t *next_nal(const uint8_t *p, const uint8_t *end, uint32_t *len, const uint8_t **after)
{
    while (end - p >= 3 && (p[0] || p[1] || p[2] != 1))
        p++;
    if (end - p < 3)
        return NULL;
    const uint8_t *s = p + 3, *e = s;
    while (end - e >= 3 && (e[0] || e[1] || e[2] != 1))
        e++;
    if (end - e < 3)
        e = end;
    *after = e;
    while (e > s && !e[-1]) // trailing zeros and the next four-byte start code's
        e--;
    *len = (uint32_t)(e - s);
    return s;
}

// Parameter sets from an AVI's format data and first chunks, into the MP4 layout.
enum { PS_CAP = 8192 };

typedef struct ParamSets {
    uint8_t ps[3][PS_CAP]; // H.264 SPS, PPS; HEVC VPS, SPS, PPS: 2-byte sizes and NAL units
    uint32_t size[3], count[3];
} ParamSets;

static void gather(ParamSets *g, bool hevc, const uint8_t *p, const uint8_t *end)
{
    const uint8_t *after;
    uint32_t len;
    const uint8_t *s;
    while ((s = next_nal(p, end, &len, &after)) != NULL) {
        p = after;
        if (len < 4)
            continue;
        int type = hevc ? s[0] >> 1 & 63 : s[0] & 31;
        int k = hevc ? (type >= 32 && type <= 34 ? type - 32 : -1) : type == 7 ? 0 : type == 8 ? 1 : -1;
        if (k >= 0 && g->size[k] + 2 + len <= PS_CAP) {
            uint8_t *d = g->ps[k] + g->size[k];
            d[0] = (uint8_t)(len >> 8);
            d[1] = (uint8_t)len;
            memcpy(d + 2, s, len);
            g->size[k] += 2 + len;
            g->count[k]++;
        }
    }
}

static bool make_config(Avi *a, DemuxTrack *t, const ParamSets *g, bool hevc)
{
    uint32_t size;
    if (hevc) { // hvcC: the fields before the arrays aren't read by our decoder
        size = 23;
        for (int k = 0; k < 3; k++)
            size += g->count[k] ? 3 + g->size[k] : 0;
        uint8_t *c = a->config = rt_alloc(size);
        if (!c)
            return false;
        c[0] = 1;
        c[21] = 0xfc | 3;
        uint8_t *o = c + 23;
        for (int k = 0; k < 3; k++) {
            if (!g->count[k])
                continue;
            c[22]++;
            *o++ = (uint8_t)(0x80 | (32 + k));
            *o++ = (uint8_t)(g->count[k] >> 8);
            *o++ = (uint8_t)g->count[k];
            memcpy(o, g->ps[k], g->size[k]);
            o += g->size[k];
        }
    } else { // avcC
        size = 7 + g->size[0] + g->size[1];
        uint8_t *c = a->config = rt_alloc(size);
        if (!c)
            return false;
        const uint8_t *s = g->ps[0] + 2;
        c[0] = 1;
        c[1] = s[1];
        c[2] = s[2];
        c[3] = s[3];
        c[4] = 0xfc | 3;
        c[5] = (uint8_t)(0xe0 | RT_MIN(g->count[0], 31u));
        memcpy(c + 6, g->ps[0], g->size[0]);
        c[6 + g->size[0]] = (uint8_t)RT_MIN(g->count[1], 255u);
        memcpy(c + 7 + g->size[0], g->ps[1], g->size[1]);
    }
    t->config = a->config;
    t->config_size = size;
    return true;
}

// H.264 and HEVC: the configuration, from the format data if it has a record;
// else the parameter sets in it or in the first chunks.
static bool nal_config(Avi *a, DemuxTrack *t, const uint8_t *extra, uint32_t extra_size, bool hevc)
{
    // A chunk starting with a start code says how they all are
    a->start_codes = false;
    for (uint32_t i = 0; i < a->count && i < 8 && !a->start_codes; i++) {
        uint8_t h[4];
        if (a->index[i].size >= 4 && read_at(a->file, a->index[i].offset, h, 4))
            a->start_codes = (!h[0] && !h[1] && h[2] == 1) || (!h[0] && !h[1] && !h[2] && h[3] == 1);
    }
    if (extra_size >= 7 && extra[0] == 1) { // a record, as MP4 has it
        if (!(a->config = rt_alloc(extra_size)))
            return false;
        memcpy(a->config, extra, extra_size);
        t->config = a->config;
        t->config_size = extra_size;
        return true;
    }
    ParamSets *g = rt_alloc(sizeof(*g));
    if (!g)
        return false;
    gather(g, hevc, extra, extra + extra_size);
    int sps = hevc ? 1 : 0, pps = sps + 1;
    for (uint32_t i = 0; i < a->count && i < 256 && !(g->count[sps] && g->count[pps]); i++)
        if (read_chunk(a, &a->index[i]))
            gather(g, hevc, a->raw, a->raw + a->index[i].size);
    bool ok = g->count[sps] && g->count[pps] && make_config(a, t, g, hevc);
    rt_free(g);
    return ok;
}

// ---------------------------------------------------------------------------
// Reading

// The next video packet.
static bool read_video(Avi *a, DemuxPacket *p)
{
    while (a->next < a->count && !a->index[a->next].size) { // an empty chunk: the picture before again
        a->next++;
        a->resync = true;
    }
    if (a->next >= a->count)
        return false;
    const Entry *e = &a->index[a->next++];
    if (!read_chunk(a, e))
        return false;
    memset(p, 0, sizeof(*p));
    p->data = a->raw;
    p->size = e->size;
    if (a->start_codes) {
        if (!out_room(a, e->size + e->size / 2 + 16))
            return false;
        uint32_t o = 0, len;
        const uint8_t *q = a->raw, *end = a->raw + e->size, *after, *s;
        while ((s = next_nal(q, end, &len, &after)) != NULL) {
            q = after;
            if (!len)
                continue;
            if (o + 4 + len > a->out_cap)
                break;
            a->out[o] = (uint8_t)(len >> 24);
            a->out[o + 1] = (uint8_t)(len >> 16);
            a->out[o + 2] = (uint8_t)(len >> 8);
            a->out[o + 3] = (uint8_t)len;
            memcpy(a->out + o + 4, s, len);
            o += 4 + len;
        }
        p->data = a->out;
        p->size = o;
    }
    p->pts = a->no_pts && !a->resync ? DEMUX_NO_PTS : e->pts;
    a->resync = false;
    p->duration = a->frame_duration;
    p->sync = e->key;
    return true;
}

// Whole frames out of bytes that chunks may have cut anywhere.
static bool buf_add(Avi *a, const uint8_t *d, uint32_t n)
{
    if (a->buf_len + n > a->buf_cap) {
        size_t cap = RT_MAX(a->buf_cap * 2, a->buf_len + n + 65536);
        uint8_t *bigger = rt_realloc(a->buf, cap);
        if (!bigger)
            return false;
        a->buf = bigger;
        a->buf_cap = cap;
    }
    memcpy(a->buf + a->buf_len, d, n);
    a->buf_len += n;
    return true;
}

// The frame at the start of the buffer: its size; 0 if there is none here;
// *more if there may be, with more bytes.
static size_t frame_here(const Avi *a, const uint8_t *q, size_t n, bool *more)
{
    *more = false;
    switch (a->cut) {
    case CUT_MP3: {
        Mp3Header h;
        if (n < 4) {
            *more = true;
            return 0;
        }
        if (!mp3_parse_header(q, &h) || !h.frame_size)
            return 0;
        if ((size_t)h.frame_size + 4 > n) { // the next frame confirms it
            *more = !a->at_end;
            return a->at_end && (size_t)h.frame_size <= n ? (size_t)h.frame_size : 0;
        }
        Mp3Header g;
        return mp3_parse_header(q + h.frame_size, &g) ? (size_t)h.frame_size : 0;
    }
    case CUT_AC3: {
        Ac3Header h;
        if (n < 8) {
            *more = true;
            return 0;
        }
        if (!ac3_parse_header(q, n, &h) || (h.eac3 && (h.strmtyp == 1 || h.substreamid)))
            return 0;
        size_t off = (size_t)h.frame_size;
        for (;;) { // what follows decides where the unit ends
            Ac3Header f;
            if (off + 8 > n) {
                *more = !a->at_end;
                return a->at_end && off <= n ? off : 0;
            }
            if (!ac3_parse_header(q + off, n - off, &f) || !f.eac3 || (f.strmtyp != 1 && !f.substreamid))
                return off;
            off += (size_t)f.frame_size;
        }
    }
    case CUT_DTS: {
        DtsHeader h, g;
        if (n < 18) {
            *more = true;
            return 0;
        }
        if (!dts_parse_header(q, n, &h))
            return 0;
        size_t size = (size_t)h.frame_size;
        if (size + 18 > n) {
            *more = !a->at_end;
            return a->at_end && size <= n ? size : 0;
        }
        return dts_parse_header(q + size, n - size, &g) ? size : 0;
    }
    default:
        return 0;
    }
}

static bool read_audio(Avi *a, DemuxPacket *p)
{
    memset(p, 0, sizeof(*p));
    if (a->cut == CUT_WHOLE) {
        while (a->next < a->count && !a->index[a->next].size)
            a->next++;
        if (a->next >= a->count)
            return false;
        const Entry *e = &a->index[a->next++];
        if (!read_chunk(a, e))
            return false;
        p->data = a->raw;
        p->size = e->size;
        p->pts = a->resync ? e->pts : DEMUX_NO_PTS;
        a->resync = false;
        p->sync = true;
        return true;
    }
    for (;;) {
        size_t skipped = 0;
        if (a->cut == CUT_BLOCKS) {
            size_t whole = a->buf_len - a->buf_len % a->block_align;
            if (whole) {
                if (!out_room(a, (uint32_t)whole))
                    return false;
                memcpy(a->out, a->buf, whole);
                memmove(a->buf, a->buf + whole, a->buf_len - whole);
                a->buf_len -= whole;
                p->data = a->out;
                p->size = (uint32_t)whole;
                p->pts = a->resync ? a->buf_pts : DEMUX_NO_PTS;
                a->resync = false;
                p->sync = true;
                return true;
            }
        } else {
            while (skipped < a->buf_len) {
                bool more;
                size_t size = frame_here(a, a->buf + skipped, a->buf_len - skipped, &more);
                if (size) {
                    if (!out_room(a, (uint32_t)size))
                        return false;
                    memcpy(a->out, a->buf + skipped, size);
                    int64_t at = a->avg_bytes ? rt_muldiv64((int64_t)skipped, HNS_PER_SEC, a->avg_bytes) : 0;
                    p->data = a->out;
                    p->size = (uint32_t)size;
                    p->pts = a->resync ? a->buf_pts + at : DEMUX_NO_PTS;
                    a->resync = false;
                    p->sync = true;
                    memmove(a->buf, a->buf + skipped + size, a->buf_len - skipped - size);
                    a->buf_len -= skipped + size;
                    return true;
                }
                if (more)
                    break;
                skipped++;
            }
            if (skipped) {
                memmove(a->buf, a->buf + skipped, a->buf_len - skipped);
                a->buf_len -= skipped;
            }
        }
        if (a->at_end)
            return false;
        if (a->next >= a->count) {
            a->at_end = true;
            continue;
        }
        const Entry *e = &a->index[a->next++];
        if (!e->size)
            continue;
        if (!read_chunk(a, e) || !buf_add(a, a->raw, e->size)) {
            a->at_end = true;
            continue;
        }
        if (a->buf_len == e->size)
            a->buf_pts = e->pts;
    }
}

bool avi_read(Avi *a, DemuxPacket *p)
{
    return a->kind == DEMUX_VIDEO ? read_video(a, p) : read_audio(a, p);
}

bool avi_seek(Avi *a, int64_t pts)
{
    // The last chunk decoding can start at that isn't after the target
    uint32_t lo = 0, hi = a->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (a->index[mid].pts <= pts)
            lo = mid + 1;
        else
            hi = mid;
    }
    uint32_t at = lo ? lo - 1 : 0;
    while (at && !a->index[at].key)
        at--;
    a->next = at;
    a->resync = true;
    a->buf_len = 0;
    a->at_end = false;
    return true;
}

void avi_close(Avi *a)
{
    if (!a)
        return;
    if (a->file)
        CloseHandle(a->file);
    rt_free(a->index);
    rt_free(a->config);
    rt_free(a->raw);
    rt_free(a->out);
    rt_free(a->buf);
    rt_free(a);
}

// ---------------------------------------------------------------------------
// Opening

// The codec of a video stream by its fourcc, upper-cased.
static uint32_t video_codec(uint32_t cc, const char **name)
{
    static const struct { char cc[5]; uint32_t codec; const char *name; } known[] = {
        { "H264", DEMUX_H264, "H.264" },   { "X264", DEMUX_H264, "H.264" },   { "AVC1", DEMUX_H264, "H.264" },
        { "DAVC", DEMUX_H264, "H.264" },   { "VSSH", DEMUX_H264, "H.264" },   { "HEVC", DEMUX_HEVC, "HEVC" },
        { "H265", DEMUX_HEVC, "HEVC" },    { "X265", DEMUX_HEVC, "HEVC" },    { "HVC1", DEMUX_HEVC, "HEVC" },
        { "HEV1", DEMUX_HEVC, "HEVC" },    { "VP80", DEMUX_VP8, "VP8" },      { "VP90", DEMUX_VP9, "VP9" },
        { "AV01", DEMUX_AV1, "AV1" },      { "MPG1", DEMUX_MPEG2V, "MPEG video" }, { "MPG2", DEMUX_MPEG2V, "MPEG video" },
        { "MP2V", DEMUX_MPEG2V, "MPEG video" }, { "MPEG", DEMUX_MPEG2V, "MPEG video" }, { "PIM1", DEMUX_MPEG2V, "MPEG video" },
        { "PIM2", DEMUX_MPEG2V, "MPEG video" }, { "EM2V", DEMUX_MPEG2V, "MPEG video" }, { "LMP2", DEMUX_MPEG2V, "MPEG video" },
        { "WMV3", DEMUX_WMV3, "WMV 9" },   { "WVC1", DEMUX_WVC1, "VC-1" },    { "WMVA", DEMUX_WVC1, "VC-1" },
        { "WMV1", DEMUX_WMV1, "WMV 7" },   { "WMV2", DEMUX_WMV2, "WMV 8" },
        // Microsoft MPEG-4 v3 and the names DivX 3 and its copies gave it
        { "MP43", DEMUX_MP43, "MPEG-4 v3" }, { "DIV3", DEMUX_MP43, "DivX 3" }, { "DIV4", DEMUX_MP43, "DivX 3" },
        { "DIV5", DEMUX_MP43, "DivX 3" },  { "DIV6", DEMUX_MP43, "DivX 3" },  { "MPG3", DEMUX_MP43, "MPEG-4 v3" },
        { "AP41", DEMUX_MP43, "MPEG-4 v3" }, { "COL1", DEMUX_MP43, "MPEG-4 v3" }, { "NAVI", DEMUX_MP43, "MPEG-4 v3" },
        // its v2 and v1 (and DivX's names for them)
        { "MP42", DEMUX_MP42, "MPEG-4 v2" }, { "DIV2", DEMUX_MP42, "MPEG-4 v2" }, { "MPG4", DEMUX_MPG4, "MPEG-4 v1" },
        { "MP41", DEMUX_MPG4, "MPEG-4 v1" }, { "DIV1", DEMUX_MPG4, "MPEG-4 v1" },
        // DV at 25 Mb/s (and DVCPRO), and its names; DVCPRO50 and DVCPRO HD
        { "DVSD", DEMUX_DV, "DV" }, { "DV25", DEMUX_DV, "DVCPRO" }, { "CDVC", DEMUX_DV, "DV" }, { "DSVD", DEMUX_DV, "DV" },
        { "DV50", DEMUX_DV, "DVCPRO50" }, { "DVH1", DEMUX_DV, "DVCPRO HD" },
        { "AVDN", DEMUX_VC3, "VC-3 (DNxHD)" }, { "AVDH", DEMUX_VC3, "VC-3 (DNxHR)" },
        { "APCO", DEMUX_PRORES, "ProRes 422 Proxy" }, { "APCS", DEMUX_PRORES, "ProRes 422 LT" },
        { "APCN", DEMUX_PRORES, "ProRes 422" }, { "APCH", DEMUX_PRORES, "ProRes 422 HQ" },
        { "AP4H", DEMUX_PRORES, "ProRes 4444" }, { "AP4X", DEMUX_PRORES, "ProRes 4444 XQ" },
        { "MJPG", DEMUX_MJPEG, "Motion JPEG" }, { "AVRN", DEMUX_MJPEG, "Motion JPEG" }, { "DMB1", DEMUX_MJPEG, "Motion JPEG" },
        { "JPEG", DEMUX_MJPEG, "Motion JPEG" },
        { "H263", DEMUX_H263, "H.263" },   { "S263", DEMUX_H263, "H.263" },   { "U263", DEMUX_H263, "H.263" },
        { "M263", DEMUX_H263, "H.263" },   { "X263", DEMUX_H263, "H.263" },   { "T263", DEMUX_H263, "H.263" },
        { "L263", DEMUX_H263, "H.263" },   { "VX1K", DEMUX_H263, "H.263" },   { "ZYGO", DEMUX_H263, "H.263" },
        { "FLV1", DEMUX_FLV1, "Sorenson H.263" },
        // MPEG-4 Part 2 under its many names (not DIV3 and the like: Microsoft's MPEG-4 v3, another codec)
        { "DIVX", DEMUX_MPEG4V, "MPEG-4" }, { "DX50", DEMUX_MPEG4V, "MPEG-4" }, { "XVID", DEMUX_MPEG4V, "MPEG-4" },
        { "FMP4", DEMUX_MPEG4V, "MPEG-4" }, { "MP4V", DEMUX_MPEG4V, "MPEG-4" }, { "M4S2", DEMUX_MPEG4V, "MPEG-4" },
        { "MP4S", DEMUX_MPEG4V, "MPEG-4" }, { "3IV2", DEMUX_MPEG4V, "MPEG-4" }, { "RMP4", DEMUX_MPEG4V, "MPEG-4" },
        { "SMP4", DEMUX_MPEG4V, "MPEG-4" }, { "UMP4", DEMUX_MPEG4V, "MPEG-4" }, { "DM4V", DEMUX_MPEG4V, "MPEG-4" },
        { "BLZ0", DEMUX_MPEG4V, "MPEG-4" }, { "DIGI", DEMUX_MPEG4V, "MPEG-4" }, { "WV1F", DEMUX_MPEG4V, "MPEG-4" },
        { "XVIX", DEMUX_MPEG4V, "MPEG-4" }, { "LMP4", DEMUX_MPEG4V, "MPEG-4" }, { "FVFW", DEMUX_MPEG4V, "MPEG-4" },
        { "DXGM", DEMUX_MPEG4V, "MPEG-4" }, { "HDX4", DEMUX_MPEG4V, "MPEG-4" }, { "SEDG", DEMUX_MPEG4V, "MPEG-4" },
        { "EM4A", DEMUX_MPEG4V, "MPEG-4" }, { "M4CC", DEMUX_MPEG4V, "MPEG-4" }, { "SN40", DEMUX_MPEG4V, "MPEG-4" },
        { "UNDX", DEMUX_MPEG4V, "MPEG-4" }, { "GEOX", DEMUX_MPEG4V, "MPEG-4" }, { "VIDM", DEMUX_MPEG4V, "MPEG-4" },
    };
    char up[4];
    for (int i = 0; i < 4; i++) {
        char c = (char)(cc >> (8 * i));
        up[i] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    for (size_t i = 0; i < RT_COUNTOF(known); i++)
        if (!memcmp(up, known[i].cc, 4)) {
            *name = known[i].name;
            return known[i].codec;
        }
    // VfW's numbers for MPEG-1 and MPEG-2
    if (cc == 0x10000001 || cc == 0x10000002) {
        *name = "MPEG video";
        return DEMUX_MPEG2V;
    }
    return 0;
}

// What a WAVEFORMATEX's tag says the chunks hold; false if it isn't ours.
static bool audio_format(Avi *a, DemuxTrack *t, const uint8_t *w, uint32_t n)
{
    if (n < 16)
        return false;
    uint32_t tag = rd16(w), cb = n >= 18 ? RT_MIN(rd16(w + 16), n - 18) : 0;
    const uint8_t *extra = w + 18;
    a->block_align = rd16(w + 12);
    a->avg_bytes = rd32(w + 8);
    PcmFormat pcm;
    if (pcm_from_wave(w, n, false, &pcm)) {
        if (!(a->config = rt_alloc(sizeof(pcm))))
            return false;
        memcpy(a->config, &pcm, sizeof(pcm));
        t->config = a->config;
        t->config_size = sizeof(pcm);
        t->codec = DEMUX_PCM;
        a->block_align = pcm_block_bytes(&pcm);
        a->cut = CUT_BLOCKS;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), pcm_name(&pcm));
        return true;
    }
    switch (tag) {
    case 0x0050: // MPEG audio: layer I, II; III
    case 0x0055:
        t->codec = DEMUX_MP3;
        a->cut = CUT_MP3;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "MPEG audio");
        return true;
    case 0x2000:
        t->codec = DEMUX_AC3;
        a->cut = CUT_AC3;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "AC-3");
        return true;
    case 0x2001:
        t->codec = DEMUX_DTS;
        a->cut = CUT_DTS;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "DTS");
        return true;
    case 0x00ff: // AAC, raw, its configuration after the format
    case 0x706d:
    case 0xa106:
    case 0x4143:
        if (cb < 2 || !(a->config = rt_alloc(cb)))
            return false;
        memcpy(a->config, extra, cb);
        t->config = a->config;
        t->config_size = cb;
        t->codec = DEMUX_AAC;
        a->cut = CUT_WHOLE;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "AAC");
        return true;
    case 0x0160:
    case 0x0161:
    case 0x0162:
    case 0x0163:
    case 0x000a:
        if (!a->block_align || !(a->config = rt_alloc(18 + cb)))
            return false;
        memcpy(a->config, w, 18);
        memcpy(a->config + 18, extra, cb);
        t->config = a->config;
        t->config_size = 18 + cb;
        t->codec = DEMUX_WMA;
        a->cut = CUT_BLOCKS;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "WMA");
        return true;
    default:
        return false;
    }
}

// A list entry from a stream's format: its codec as the format tag or fourcc says.
static void list_format(DemuxKind kind, const uint8_t *f, uint32_t n, DemuxTrackInfo *e)
{
    if (kind == DEMUX_VIDEO) {
        if (n >= 20)
            rt_snprintf(e->codec_name, sizeof(e->codec_name), "%.4s", (const char *)f + 16);
        return;
    }
    if (n < 16)
        return;
    static const struct { uint32_t tag, codec; const char *name; } tags[] = {
        { 0x0001, DEMUX_PCM, "PCM" }, { 0x0003, DEMUX_PCM, "PCM" }, { 0xfffe, DEMUX_PCM, "PCM" },
        { 0x0050, DEMUX_MP3, "MPEG audio" }, { 0x0055, DEMUX_MP3, "MPEG audio" }, { 0x2000, DEMUX_AC3, "AC-3" },
        { 0x2001, DEMUX_DTS, "DTS" }, { 0x00ff, DEMUX_AAC, "AAC" }, { 0x706d, DEMUX_AAC, "AAC" }, { 0xa106, DEMUX_AAC, "AAC" },
        { 0x0161, DEMUX_WMA, "WMA" }, { 0x0162, DEMUX_WMA, "WMA Pro" },
    };
    uint32_t tag = rd16(f);
    rt_snprintf(e->codec_name, sizeof(e->codec_name), "AVI audio 0x%x", tag);
    for (size_t i = 0; i < RT_COUNTOF(tags); i++)
        if (tags[i].tag == tag) {
            e->codec = tags[i].codec;
            rt_strcpy(e->codec_name, sizeof(e->codec_name), tags[i].name);
        }
    e->channels = (int)rd16(f + 2);
    e->sample_rate = rd32(f + 4);
}

int avi_open(Avi **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    LARGE_INTEGER fsize;
    uint8_t head[12];
    if (!GetFileSizeEx(f, &fsize) || !read_at(f, 0, head, 12) || memcmp(head, "RIFF", 4) || memcmp(head + 8, "AVI ", 4)) {
        CloseHandle(f);
        return 0;
    }
    Avi *a = rt_alloc(sizeof(*a));
    Range *movi = rt_alloc(MAX_MOVI * sizeof(Range));
    uint8_t *hdrl = NULL;
    if (!a || !movi) {
        rt_free(a);
        rt_free(movi);
        CloseHandle(f);
        return 0;
    }
    a->file = f;
    a->size = (uint64_t)fsize.QuadPart;
    a->kind = kind;
    a->resync = true;
    memset(t, 0, sizeof(*t));

    // The RIFF pieces: where the header, the 'movi' lists and idx1 are.
    int ranges = 0;
    uint64_t idx1_pos = 0, first_movi = 0;
    uint32_t idx1_size = 0, hdrl_size = 0;
    uint64_t pos = 0;
    while (pos + 12 <= a->size) {
        uint8_t h[12];
        if (!read_at(f, pos, h, 12) || memcmp(h, "RIFF", 4))
            break;
        uint64_t riff_size = rd32(h + 4), end = pos + 8 + riff_size;
        if (!riff_size || end > a->size) // still being written, or cut short
            end = a->size;
        uint64_t q = pos + 12;
        while (q + 8 <= end) {
            if (!read_at(f, q, h, 12 <= end - q ? 12 : 8))
                break;
            uint32_t id = rd32(h), size = rd32(h + 4);
            if (id == FOURCC('L', 'I', 'S', 'T') && q + 12 <= end) {
                uint32_t list = rd32(h + 8);
                uint64_t list_end = q + 8 + (uint64_t)size;
                if (!size || list_end > end)
                    list_end = end;
                if (list == FOURCC('h', 'd', 'r', 'l') && !hdrl && size >= 4 && size <= MAX_HEADER) {
                    hdrl_size = size - 4;
                    hdrl = rt_alloc(hdrl_size + 1);
                    if (hdrl && !read_at(f, q + 12, hdrl, hdrl_size))
                        hdrl_size = 0;
                } else if (list == FOURCC('m', 'o', 'v', 'i') && ranges < MAX_MOVI) {
                    if (!first_movi)
                        first_movi = q + 8;
                    movi[ranges].start = q + 12;
                    movi[ranges].end = list_end;
                    ranges++;
                }
                q = list_end + ((list_end - q) & 1);
                continue;
            }
            if (id == FOURCC('i', 'd', 'x', '1') && !idx1_pos) {
                idx1_pos = q + 8;
                idx1_size = size;
            }
            q += 8 + (uint64_t)size + (size & 1);
        }
        pos = end + ((end - pos) & 1);
    }
    if (!hdrl || !hdrl_size) {
        rt_strcpy(err, errcap, "AVI without a header list");
        rt_free(hdrl);
        rt_free(movi);
        avi_close(a);
        return -1;
    }

    // The streams: the first of the kind asked for, or the one asked for
    uint32_t us_per_frame = 0, avi_width = 0, avi_height = 0, avi_frames = 0;
    int number = 0, stream = -1, nlist = 0, chosen = -1;
    DemuxTrackInfo list[DEMUX_MAX_TRACKS];
    uint32_t strh_scale = 0, strh_rate = 0, strh_start = 0, strh_sample = 0, strh_handler = 0, strh_length = 0;
    bool iavs = false; // the chosen stream is type-1 DV's: whole DIF frames, its sound in them
    const uint8_t *strf = NULL, *indx = NULL;
    uint32_t strf_size = 0, indx_size = 0;
    uint32_t want = kind == DEMUX_VIDEO ? FOURCC('v', 'i', 'd', 's') : kind == DEMUX_AUDIO ? FOURCC('a', 'u', 'd', 's') : 0;
    for (uint32_t i = 0; i + 8 <= hdrl_size;) {
        uint32_t id = rd32(hdrl + i), size = rd32(hdrl + i + 4);
        const uint8_t *d = hdrl + i + 8;
        uint32_t room = hdrl_size - i - 8;
        if (id == FOURCC('a', 'v', 'i', 'h') && size >= 40 && room >= 40) {
            us_per_frame = rd32(d);
            avi_frames = rd32(d + 16);
            avi_width = rd32(d + 32);
            avi_height = rd32(d + 36);
        } else if (id == FOURCC('L', 'I', 'S', 'T') && room >= 4 && rd32(d) == FOURCC('s', 't', 'r', 'l')) {
            uint32_t n = RT_MIN(size, room);
            bool mine = false;
            DemuxTrackInfo *e = NULL; // the stream's entry in the list, if it's of the kind
            bool e_dv1 = false;       // and it's type-1 DV's (its format a DVINFO)
            for (uint32_t k = 4; k + 8 <= n;) {
                uint32_t cid = rd32(d + k), csize = rd32(d + k + 4), left = n - k - 8;
                const uint8_t *c = d + k + 8;
                bool dv1 = (kind == DEMUX_VIDEO || kind == DEMUX_AUDIO) && cid == FOURCC('s', 't', 'r', 'h')
                           && csize >= 36 && left >= 36 && rd32(c) == FOURCC('i', 'a', 'v', 's');
                if (cid == FOURCC('s', 't', 'r', 'h') && csize >= 36 && left >= 36 && want && (rd32(c) == want || dv1)
                    && nlist < DEMUX_MAX_TRACKS) {
                    e = &list[nlist];
                    memset(e, 0, sizeof(*e));
                    e_dv1 = dv1;
                    if (stream < 0 && (index < 0 || nlist == index)) {
                        stream = number;
                        mine = true;
                        chosen = nlist;
                    }
                    nlist++;
                }
                if (cid == FOURCC('s', 't', 'r', 'f') && e && e_dv1 && kind == DEMUX_AUDIO) {
                    e->codec = DEMUX_DVAUDIO;
                    rt_strcpy(e->codec_name, sizeof(e->codec_name), "DV audio");
                } else if (cid == FOURCC('s', 't', 'r', 'f') && e) {
                    list_format(kind, c, RT_MIN(csize, left), e);
                }
                else if (cid == FOURCC('s', 't', 'r', 'n') && e) { // the stream's name
                    uint32_t len = RT_MIN(RT_MIN(csize, left), (uint32_t)sizeof(e->name) - 1);
                    memcpy(e->name, c, len);
                    e->name[len] = 0;
                }
                if (cid == FOURCC('s', 't', 'r', 'h') && mine && stream == number && !strf) {
                    iavs = rd32(c) == FOURCC('i', 'a', 'v', 's');
                    strh_handler = rd32(c + 4);
                    strh_scale = rd32(c + 20);
                    strh_rate = rd32(c + 24);
                    strh_start = rd32(c + 28);
                    strh_length = rd32(c + 32);
                    strh_sample = left >= 48 ? rd32(c + 44) : 0;
                } else if (cid == FOURCC('s', 't', 'r', 'f') && mine) {
                    strf = c;
                    strf_size = RT_MIN(csize, left);
                } else if (cid == FOURCC('i', 'n', 'd', 'x') && mine) {
                    indx = c;
                    indx_size = RT_MIN(csize, left);
                }
                k += 8 + csize + (csize & 1);
            }
            number++;
        }
        i += 8 + size + (size & 1);
    }
    (void)strh_length;
    if (stream < 0 || !strf) {
        rt_strcpy(err, errcap, index >= 0 && nlist ? "no such track"
                               : kind == DEMUX_VIDEO ? "no video track" : kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        rt_free(hdrl);
        rt_free(movi);
        avi_close(a);
        return -1;
    }

    // What the stream holds
    const uint8_t *extra = NULL;
    uint32_t extra_size = 0, codec = 0;
    if (kind == DEMUX_VIDEO) {
        if (strf_size >= 40) {
            // The codec's data follows the 40 bytes, whether biSize counts it or not, as writers differ
            uint32_t bi = 40;
            int32_t height = (int32_t)rd32(strf + 8);
            uint32_t cc = rd32(strf + 16);
            const char *name = "";
            t->width = (uint16_t)rd32(strf + 4);
            t->height = (uint16_t)(height < 0 ? -height : height);
            extra = strf + bi;
            extra_size = strf_size - bi;
            codec = video_codec(cc, &name);
            if (!codec) // some writers leave the format's fourcc to the header
                codec = video_codec(strh_handler, &name);
            if (codec)
                rt_strcpy(t->codec_name, sizeof(t->codec_name), name);
            else
                rt_snprintf(t->codec_name, sizeof(t->codec_name), "AVI video %.4s", (const char *)&cc);
        } else if (iavs) { // (its format a DVINFO, not a BITMAPINFOHEADER)
            codec = DEMUX_DV;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), "DV");
            t->width = (uint16_t)avi_width;
            t->height = (uint16_t)avi_height;
        } else {
            rt_strcpy(t->codec_name, sizeof(t->codec_name), "AVI video");
        }
    }

    // The track's chunks
    if (indx)
        read_opendml_index(a, indx, indx_size);
    if (!a->count && idx1_pos)
        read_idx1(a, idx1_pos, idx1_size, first_movi, stream);
    if (!a->count)
        walk_movi(a, movi, ranges, stream, codec);

    // Their times: frames at the header's rate, or for audio with a fixed sample size, bytes
    uint64_t rate = strh_rate, scale = strh_scale;
    if (!rate || !scale) {
        rate = kind == DEMUX_VIDEO && us_per_frame ? 1000000 : 25;
        scale = kind == DEMUX_VIDEO && us_per_frame ? us_per_frame : 1;
    }
    int64_t start = rt_muldiv64((int64_t)strh_start, (int64_t)scale * HNS_PER_SEC, (int64_t)rate);
    bool by_bytes = kind == DEMUX_AUDIO && strh_sample > 0 && !iavs;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < a->count; i++) {
        Entry *e = &a->index[i];
        int64_t units = by_bytes ? (int64_t)(bytes / strh_sample) : (int64_t)i;
        e->pts = start + rt_muldiv64(units, (int64_t)scale * HNS_PER_SEC, (int64_t)rate);
        bytes += e->size;
    }
    t->packet_count = a->count;
    {
        int64_t units = by_bytes ? (int64_t)(bytes / strh_sample) : (int64_t)a->count;
        t->duration = start + rt_muldiv64(units, (int64_t)scale * HNS_PER_SEC, (int64_t)rate);
    }

    bool ok = true;
    if (kind == DEMUX_VIDEO) {
        a->frame_duration = rt_muldiv64((int64_t)scale, HNS_PER_SEC, (int64_t)rate);
        t->frame_duration = a->frame_duration;
        if (!t->width)
            t->width = (uint16_t)avi_width;
        if (!t->height)
            t->height = (uint16_t)avi_height;
        if (codec == DEMUX_H264 || codec == DEMUX_HEVC) {
            ok = nal_config(a, t, extra, extra_size, codec == DEMUX_HEVC);
            if (!ok)
                codec = 0; // left to Media Foundation
        } else if (extra_size && (codec == DEMUX_WMV3 || codec == DEMUX_WVC1 || codec == DEMUX_MPEG2V || codec == DEMUX_AV1 ||
                                  codec == DEMUX_MPEG4V || codec == DEMUX_WMV1 || codec == DEMUX_WMV2)) {
            if ((a->config = rt_alloc(extra_size))) {
                memcpy(a->config, extra, extra_size);
                t->config = a->config;
                t->config_size = extra_size;
            }
        }
        t->codec = codec;
        // Without timestamps pictures are numbered in output order; VP8, VP9 and AV1 have no reordering of their own here,
        // and the MPEG-4 decoder puts decode-order times in order itself
        a->no_pts = codec == DEMUX_H264 || codec == DEMUX_HEVC || codec == DEMUX_MPEG2V || codec == DEMUX_WMV3 || codec == DEMUX_WVC1;
        t->no_pts = a->no_pts;
    } else if (iavs) { // type-1 DV: its sound read from the DIF frames
        t->codec = DEMUX_DVAUDIO;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "DV audio");
    } else if (!audio_format(a, t, strf, strf_size)) {
        rt_snprintf(t->codec_name, sizeof(t->codec_name), "AVI audio 0x%x", strf_size >= 2 ? rd16(strf) : 0);
        t->codec = 0;
        rt_free(a->config);
        a->config = NULL;
    } else {
        t->sample_rate = rd32(strf + 4);
        t->channels = (int)rd16(strf + 2);
    }
    (void)avi_frames;
    memcpy(t->list, list, (size_t)nlist * sizeof(list[0]));
    t->count = nlist;
    t->index = chosen;
    rt_strcpy(t->list[chosen].codec_name, sizeof(t->list[chosen].codec_name), t->codec_name);
    t->list[chosen].codec = t->codec;
    rt_free(hdrl);
    rt_free(movi);
    if (!a->count) {
        rt_strcpy(err, errcap, "AVI: no chunks of the track");
        avi_close(a);
        return -1;
    }
    *out = a;
    return 1;
}
