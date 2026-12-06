// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mp4.c - ISO base media file (MP4/MOV) demuxer. See mp4.h.
#include "mp4.h"

#define MAX_MOOV_SIZE (512u << 20)
#define MAX_SAMPLES (64u << 20)

// ---------------------------------------------------------------------------
// Big-endian reading from memory

typedef struct Rd {
    const uint8_t *p, *end;
    bool bad;
} Rd;

static Rd rd_make(const uint8_t *data, size_t size)
{
    Rd r = { data, data + size, false };
    return r;
}

static bool rd_need(Rd *r, size_t n)
{
    if ((size_t)(r->end - r->p) < n) {
        r->bad = true;
        r->p = r->end;
        return false;
    }
    return true;
}

static uint8_t rd8(Rd *r)
{
    return rd_need(r, 1) ? *r->p++ : 0;
}

static uint16_t rd16(Rd *r)
{
    if (!rd_need(r, 2))
        return 0;
    uint16_t v = (uint16_t)(r->p[0] << 8 | r->p[1]);
    r->p += 2;
    return v;
}

static uint32_t rd32(Rd *r)
{
    if (!rd_need(r, 4))
        return 0;
    uint32_t v = (uint32_t)r->p[0] << 24 | (uint32_t)r->p[1] << 16 | (uint32_t)r->p[2] << 8 | r->p[3];
    r->p += 4;
    return v;
}

static uint64_t rd64(Rd *r)
{
    uint64_t hi = rd32(r);
    return hi << 32 | rd32(r);
}

static void rd_skip(Rd *r, size_t n)
{
    if (rd_need(r, n))
        r->p += n;
}

// ---------------------------------------------------------------------------
// Boxes

typedef struct Box {
    uint32_t type;
    const uint8_t *data; // payload
    size_t size;
} Box;

static bool next_box(Rd *r, Box *b)
{
    size_t left = (size_t)(r->end - r->p);
    if (left < 8)
        return false;
    uint64_t size = rd32(r);
    b->type = rd32(r);
    size_t header = 8;
    if (size == 1) {
        size = rd64(r);
        header = 16;
    } else if (size == 0) {
        size = left;
    }
    if (size < header || size > left) {
        r->bad = true;
        return false;
    }
    b->data = r->p;
    b->size = (size_t)size - header;
    r->p += b->size;
    return true;
}

static bool find_box(const uint8_t *data, size_t size, uint32_t type, Box *out)
{
    Rd r = rd_make(data, size);
    Box b;
    while (next_box(&r, &b)) {
        if (b.type == type) {
            *out = b;
            return true;
        }
    }
    return false;
}

// Follow a path of nested boxes, e.g. "mdia/minf/stbl".
static bool find_path(const uint8_t *data, size_t size, const uint32_t *types, int n, Box *out)
{
    Box b = { 0, data, size };
    for (int i = 0; i < n; i++)
        if (!find_box(b.data, b.size, types[i], &b))
            return false;
    *out = b;
    return true;
}

// ---------------------------------------------------------------------------
// File access

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// ---------------------------------------------------------------------------
// Track parsing

typedef struct Tables {
    Box stts, ctts, stsc, stsz, stz2, stco, co64, stss;
    bool has_ctts, has_stz2, has_co64, has_stss;
} Tables;

// A fragmented file's per-track defaults (mvex/trex).
typedef struct Trex {
    uint32_t id, duration, size, flags;
} Trex;

// What a track's fragments need from its moov, and how far they've got.
typedef struct Frag {
    int64_t media_start, delay_hns; // from the edit list, as for the tables
    int64_t next_dts;               // decode time of the next sample
    int64_t first_dts, end_dts;     // of the first sample and after the last
    uint32_t frame_bytes;           // uncompressed audio: bytes per frame, else 0
    uint32_t cap;                   // room in the track's samples
    bool started, from_tfdt, any, full;
} Frag;

static void parse_sample_entry(Mp4Track *t, Box entry)
{
    t->codec = entry.type;
    size_t skip = 0;
    if (mp4_is_text(t->handler)) {
        // 3GPP timed text: the entry's own fields are its configuration; WebVTT's is its vttC box
        if (entry.type == MP4_FOURCC('t', 'x', '3', 'g') && entry.size < (1u << 16) && (t->config = rt_alloc(entry.size))) {
            memcpy(t->config, entry.data, entry.size);
            t->config_size = (uint32_t)entry.size;
        } else if (entry.type == MP4_FOURCC('w', 'v', 't', 't') && entry.size > 8) {
            Box c;
            if (find_box(entry.data + 8, entry.size - 8, MP4_FOURCC('v', 't', 't', 'C'), &c) && c.size < (1u << 16)
                && (t->config = rt_alloc(c.size + 1))) {
                memcpy(t->config, c.data, c.size);
                t->config_size = (uint32_t)c.size;
            }
        }
        return;
    }
    if (t->handler == MP4_FOURCC('v', 'i', 'd', 'e') || t->handler == MP4_FOURCC('p', 'i', 'c', 't')
        || t->handler == MP4_FOURCC('a', 'u', 'x', 'v')) { // (video; HEIF's picture sequences and auxiliary ones)
        Rd r = rd_make(entry.data, entry.size);
        rd_skip(&r, 24);
        t->width = rd16(&r);
        t->height = rd16(&r);
        skip = 78;
    } else if (t->handler == MP4_FOURCC('s', 'o', 'u', 'n')) {
        Rd r = rd_make(entry.data, entry.size);
        rd_skip(&r, 8);
        int version = rd16(&r);
        rd_skip(&r, 6);
        t->channels = rd16(&r);
        t->sample_bits = rd16(&r);
        rd_skip(&r, 4);
        t->sample_rate = rd32(&r) >> 16;
        skip = 28;
        // QuickTime's later sound descriptions have more fields here; in ISO's version 1 boxes follow
        // at once, where a box's type would be what is QuickTime's small second field
        if (version == 1 && entry.size >= 28 + 16 && !entry.data[28 + 4]) {
            t->qt_packet_samples = rd32(&r);
            rd32(&r);
            t->qt_packet_bytes = rd32(&r);
            skip += 16;
        } else if (version == 2 && entry.size >= 28 + 36) { // the size of it, rate as a double, channels, then the layout
            rd_skip(&r, 4);
            uint64_t bits = rd64(&r);
            double rate;
            memcpy(&rate, &bits, 8);
            t->sample_rate = rate >= 1 && rate < 4e9 ? (uint32_t)(rate + 0.5) : 0;
            t->channels = (uint16_t)rd32(&r);
            rd_skip(&r, 4);
            t->sample_bits = (uint16_t)rd32(&r);
            t->lpcm_flags = rd32(&r);
            t->lpcm_frame_bytes = rd32(&r);
            skip += 36;
        }
    }
    if (!skip || entry.size < skip)
        return;

    Rd r = rd_make(entry.data + skip, entry.size - skip);
    Box b;
    while (next_box(&r, &b)) {
        switch (b.type) {
        case MP4_FOURCC('h', 'v', 'c', 'C'):
        case MP4_FOURCC('a', 'v', 'c', 'C'):
        case MP4_FOURCC('e', 's', 'd', 's'):
        case MP4_FOURCC('d', 'O', 'p', 's'):
        case MP4_FOURCC('d', 'f', 'L', 'a'):
        case MP4_FOURCC('a', 'v', '1', 'C'):
        case MP4_FOURCC('d', 'v', 'c', '1'): // VC-1 (SMPTE RP 2025)
            if (!t->config && b.size < (1u << 20)) {
                t->config = rt_alloc(b.size);
                memcpy(t->config, b.data, b.size);
                t->config_size = (uint32_t)b.size;
            }
            break;
        case MP4_FOURCC('w', 'a', 'v', 'e'): { // QuickTime's extras, with the byte order
            Box e;
            if (find_box(b.data, b.size, MP4_FOURCC('e', 'n', 'd', 'a'), &e) && e.size >= 2)
                t->little_endian = e.data[1] != 0;
        } break;
        case MP4_FOURCC('e', 'n', 'd', 'a'):
            if (b.size >= 2)
                t->little_endian = b.data[1] != 0;
            break;
        case MP4_FOURCC('p', 'c', 'm', 'C'): // ISO/IEC 23003-5: a full box with the byte order and sample size
            if (b.size >= 6) {
                t->little_endian = b.data[4] & 1;
                t->sample_bits = b.data[5];
                t->have_pcmc = true;
            }
            break;
        case MP4_FOURCC('s', 'r', 'a', 't'): // rates that don't fit in the entry
            if (b.size >= 8)
                t->sample_rate = (uint32_t)b.data[4] << 24 | (uint32_t)b.data[5] << 16 | (uint32_t)b.data[6] << 8 | b.data[7];
            break;
        case MP4_FOURCC('a', 'u', 'x', 'i'): // HEIF's auxiliary type: a full box, then a URN
            for (size_t i = 4; i < b.size && i - 4 < sizeof(t->aux_type) - 1 && b.data[i]; i++)
                t->aux_type[i - 4] = (char)b.data[i];
            break;
        case MP4_FOURCC('c', 'o', 'l', 'r'): {
            Rd c = rd_make(b.data, b.size);
            uint32_t kind = rd32(&c);
            if (kind == MP4_FOURCC('n', 'c', 'l', 'x') || kind == MP4_FOURCC('n', 'c', 'l', 'c')) {
                t->colr_primaries = rd16(&c);
                t->colr_transfer = rd16(&c);
                t->colr_matrix = rd16(&c);
                if (kind == MP4_FOURCC('n', 'c', 'l', 'x'))
                    t->colr_full_range = (rd8(&c) & 0x80) != 0;
            }
        } break;
        case MP4_FOURCC('c', 'l', 'a', 'p'): // the clean aperture: four fractions
            if (b.size >= 32 && !t->has_clap) {
                for (int i = 0; i < 8; i++)
                    t->clap[i] = (int32_t)((uint32_t)b.data[4 * i] << 24 | (uint32_t)b.data[4 * i + 1] << 16 |
                                           (uint32_t)b.data[4 * i + 2] << 8 | b.data[4 * i + 3]);
                t->has_clap = true;
            }
            break;
        case MP4_FOURCC('p', 'a', 's', 'p'): // the pixel aspect ratio
            if (b.size >= 8 && !t->pasp[0]) {
                Rd c = rd_make(b.data, b.size);
                t->pasp[0] = rd32(&c);
                t->pasp[1] = rd32(&c);
            }
            break;
        case MP4_FOURCC('c', 'l', 'l', 'i'): // content light level: max_content_light_level, max_pic_average_light_level
            if (b.size >= 4)
                t->max_cll = (uint16_t)(b.data[0] << 8 | b.data[1]);
            break;
        case MP4_FOURCC('m', 'd', 'c', 'v'): // mastering display: 3 primaries, a white point, max and min luminance
            if (b.size >= 24) {                // (0.0001 cd/m2)
                uint32_t max = (uint32_t)b.data[16] << 24 | (uint32_t)b.data[17] << 16 | (uint32_t)b.data[18] << 8 | b.data[19];
                t->mastering_max = (uint16_t)RT_MIN(max / 10000, 10000u);
            }
            break;
        case MP4_FOURCC('v', 'p', 'c', 'C'): // VP9's configuration (a full box): its colour, where colr doesn't say
            if (b.size >= 10 && b.data[0] >= 1 && !t->colr_primaries && !t->colr_transfer) {
                t->colr_primaries = b.data[7];
                t->colr_transfer = b.data[8];
                t->colr_matrix = b.data[9];
                t->colr_full_range = b.data[6] & 1;
            }
            break;
        }
    }
}

bool mp4_pcm_format(const Mp4Track *t, PcmFormat *f)
{
    memset(f, 0, sizeof(*f));
    if (t->handler != MP4_FOURCC('s', 'o', 'u', 'n') || !t->channels || t->channels > PCM_MAX_CHANNELS || !t->sample_rate)
        return false;
    uint8_t name[4] = { (uint8_t)(t->codec >> 24), (uint8_t)(t->codec >> 16), (uint8_t)(t->codec >> 8), (uint8_t)t->codec };
    if (t->codec == MP4_FOURCC('l', 'p', 'c', 'm')) { // kAudioFormatFlags: float, big-endian, signed, packed, aligned high, non-interleaved
        uint32_t flags = t->lpcm_flags, bytes = t->lpcm_frame_bytes / t->channels;
        if ((flags & 0x20) || !bytes || bytes > 8 || t->lpcm_frame_bytes % t->channels || t->sample_bits > bytes * 8
            || (t->sample_bits != bytes * 8 && !(flags & 0x10)) || ((flags & 1) && bytes != 4 && bytes != 8))
            return false;
        f->kind = flags & 1 ? PCM_FLOAT : bytes == 1 && !(flags & 4) ? PCM_UINT : PCM_INT;
        f->bytes = (uint8_t)bytes;
        f->bits = (uint8_t)t->sample_bits;
        f->big_endian = (flags & 2) != 0;
    } else if (t->codec == MP4_FOURCC('i', 'p', 'c', 'm') || t->codec == MP4_FOURCC('f', 'p', 'c', 'm')) {
        bool flt = t->codec == MP4_FOURCC('f', 'p', 'c', 'm');
        if (!t->have_pcmc || !t->sample_bits || t->sample_bits > 64 || (flt && t->sample_bits != 32 && t->sample_bits != 64))
            return false;
        f->kind = flt ? PCM_FLOAT : PCM_INT;
        f->bytes = (uint8_t)((t->sample_bits + 7) / 8);
        f->bits = (uint8_t)t->sample_bits;
        f->big_endian = !t->little_endian;
    } else {
        if (!pcm_layout_by_name(name, t->sample_bits, f))
            return false;
        if (t->little_endian && f->kind != PCM_ALAW && f->kind != PCM_MULAW)
            f->big_endian = false;
    }
    f->channels = (uint8_t)t->channels;
    f->rate = t->sample_rate;
    pcm_finish(f);
    return true;
}

// Uncompressed audio has a table entry per frame, millions that say nothing:
// one Mp4Sample per chunk instead, or per this many frames of a longer one.
#define PCM_PIECE 32768u

// The same for QuickTime's sound of fixed-size packets (DV's, 'dvca'): one Mp4Sample a packet of unit_frames frames,
// unit_bytes long (PCM: one frame, its bytes, in pieces).
static bool build_pcm_chunks(Mp4Track *t, const Tables *tb, int64_t media_start, int64_t delay_hns, uint32_t unit_frames,
                             uint32_t unit_bytes)
{
    uint32_t piece = unit_frames > 1 ? unit_frames : PCM_PIECE;
    Rd sz = rd_make(tb->stsz.data, tb->stsz.size);
    rd_skip(&sz, 8);
    uint32_t total = rd32(&sz), pieces = 0;
    for (int pass = 0; pass < 2; pass++) {
        Rd co = rd_make(tb->has_co64 ? tb->co64.data : tb->stco.data, tb->has_co64 ? tb->co64.size : tb->stco.size);
        rd_skip(&co, 4);
        uint32_t chunk_count = rd32(&co);
        Rd sc = rd_make(tb->stsc.data, tb->stsc.size);
        rd_skip(&sc, 4);
        uint32_t stsc_count = rd32(&sc);
        rd32(&sc);
        uint32_t per_chunk = rd32(&sc);
        rd32(&sc);
        uint32_t next_first = stsc_count > 1 ? rd32(&sc) : UINT32_MAX, stsc_used = 1;
        Rd ts = rd_make(tb->stts.data, tb->stts.size);
        rd_skip(&ts, 4);
        uint32_t runs = rd32(&ts), run_left = 0, delta = 1, left = total, done = 0;
        int64_t dts = 0;
        for (uint32_t chunk = 1; chunk <= chunk_count && left && !co.bad; chunk++) {
            while (chunk >= next_first) {
                per_chunk = rd32(&sc);
                rd32(&sc);
                stsc_used++;
                next_first = stsc_used < stsc_count ? rd32(&sc) : UINT32_MAX;
            }
            uint64_t offset = tb->has_co64 ? rd64(&co) : rd32(&co);
            uint32_t frames = RT_MIN(per_chunk, left);
            left -= frames;
            while (frames) {
                uint32_t n = RT_MIN(frames, piece), units = unit_frames > 1 ? (n + unit_frames / 2) / unit_frames : n;
                if (pass && units) {
                    Mp4Sample *s = &t->samples[done];
                    s->offset = offset;
                    s->size = units * unit_bytes;
                    s->sync = true;
                    s->pts = rt_muldiv64(dts - media_start, HNS_PER_SEC, t->timescale) + delay_hns;
                }
                done += units != 0;
                offset += (uint64_t)units * unit_bytes;
                frames -= n;
                for (uint32_t m = n; m;) { // the decode times, run by run
                    if (!run_left) {
                        if (runs) {
                            run_left = rd32(&ts);
                            delta = rd32(&ts);
                            runs--;
                            continue;
                        }
                        run_left = m; // the table is short: the last spacing goes on
                    }
                    uint32_t k = RT_MIN(m, run_left);
                    dts += (int64_t)k * delta;
                    run_left -= k;
                    m -= k;
                }
            }
        }
        if (!pass) {
            pieces = done;
            if (left || !pieces || !(t->samples = rt_alloc((size_t)pieces * sizeof(Mp4Sample))))
                return false;
        }
    }
    t->sample_count = pieces;
    return true;
}

// Expand the sample tables into one Mp4Sample per sample.
static bool build_samples(Mp4Track *t, const Tables *tb, int64_t media_start, int64_t delay_hns)
{
    // Sizes.
    Rd sz = rd_make(tb->has_stz2 ? tb->stz2.data : tb->stsz.data, tb->has_stz2 ? tb->stz2.size : tb->stsz.size);
    rd_skip(&sz, 4);
    uint32_t fixed_size = 0, field_bits = 32;
    if (tb->has_stz2) {
        field_bits = rd32(&sz) & 0xff;
        if (field_bits != 4 && field_bits != 8 && field_bits != 16)
            return false;
    } else {
        fixed_size = rd32(&sz);
    }
    uint32_t count = rd32(&sz);
    if (sz.bad || !count || count > MAX_SAMPLES)
        return false;
    t->samples = rt_alloc((size_t)count * sizeof(Mp4Sample));
    if (!t->samples)
        return false;
    t->sample_count = count;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t s = fixed_size;
        if (!s) {
            if (field_bits == 32)
                s = rd32(&sz);
            else if (field_bits == 16)
                s = rd16(&sz);
            else if (field_bits == 8)
                s = rd8(&sz);
            else {
                uint8_t byte = (i & 1) ? sz.p[-1] : rd8(&sz);
                s = (i & 1) ? (byte & 0x0f) : (byte >> 4);
            }
        }
        t->samples[i].size = s;
    }
    if (sz.bad)
        return false;

    // Offsets: chunks from stco/co64, samples per chunk from stsc.
    Rd co = rd_make(tb->has_co64 ? tb->co64.data : tb->stco.data, tb->has_co64 ? tb->co64.size : tb->stco.size);
    rd_skip(&co, 4);
    uint32_t chunk_count = rd32(&co);
    Rd sc = rd_make(tb->stsc.data, tb->stsc.size);
    rd_skip(&sc, 4);
    uint32_t stsc_count = rd32(&sc);
    uint32_t first = rd32(&sc), per_chunk = rd32(&sc);
    rd32(&sc);
    uint32_t next_first = stsc_count > 1 ? rd32(&sc) : UINT32_MAX;
    uint32_t sample = 0, stsc_used = 1;
    for (uint32_t chunk = 1; chunk <= chunk_count && sample < count && !co.bad; chunk++) {
        while (chunk >= next_first) {
            first = next_first;
            per_chunk = rd32(&sc);
            rd32(&sc);
            stsc_used++;
            next_first = stsc_used < stsc_count ? rd32(&sc) : UINT32_MAX;
        }
        (void)first;
        uint64_t offset = tb->has_co64 ? rd64(&co) : rd32(&co);
        for (uint32_t k = 0; k < per_chunk && sample < count; k++) {
            t->samples[sample].offset = offset;
            offset += t->samples[sample].size;
            sample++;
        }
    }
    if (sample < count || sc.bad)
        return false;

    // Timestamps: decode times from stts plus composition offsets from ctts.
    Rd ts = rd_make(tb->stts.data, tb->stts.size);
    rd_skip(&ts, 4);
    uint32_t stts_count = rd32(&ts);
    Rd ct = rd_make(tb->has_ctts ? tb->ctts.data : NULL, tb->has_ctts ? tb->ctts.size : 0);
    uint32_t ctts_count = 0, ctts_left = 0;
    int32_t ctts_offset = 0;
    if (tb->has_ctts) {
        rd_skip(&ct, 4);
        ctts_count = rd32(&ct);
    }
    int64_t dts = 0;
    sample = 0;
    for (uint32_t e = 0; e < stts_count && sample < count; e++) {
        uint32_t n = rd32(&ts), delta = rd32(&ts);
        for (uint32_t k = 0; k < n && sample < count; k++) {
            if (!ctts_left && ctts_count) {
                ctts_left = rd32(&ct);
                ctts_offset = (int32_t)rd32(&ct); // v0 is unsigned, but negative values are common
                ctts_count--;
            }
            if (ctts_left)
                ctts_left--;
            int64_t cts = dts + (tb->has_ctts ? ctts_offset : 0);
            t->samples[sample].pts = rt_muldiv64(cts - media_start, HNS_PER_SEC, t->timescale) + delay_hns;
            dts += delta;
            sample++;
        }
    }
    for (; sample < count; sample++) // truncated stts: keep the last spacing
        t->samples[sample].pts = sample ? t->samples[sample - 1].pts : 0;

    // Sync samples; without stss every sample is a sync sample.
    if (tb->has_stss) {
        Rd ss = rd_make(tb->stss.data, tb->stss.size);
        rd_skip(&ss, 4);
        uint32_t n = rd32(&ss);
        for (uint32_t i = 0; i < n && !ss.bad; i++) {
            uint32_t idx = rd32(&ss);
            if (idx >= 1 && idx <= count)
                t->samples[idx - 1].sync = true;
        }
    } else {
        for (uint32_t i = 0; i < count; i++)
            t->samples[i].sync = true;
    }
    return !ts.bad;
}

// Rotation of a track's transformation matrix (ISO/IEC 14496-12 8.3.2):
// x' = a x + c y, y' = b x + d y, y pointing down. Only the four right-angle
// rotations count; anything else (mirroring, scaling) is shown unrotated.
static uint16_t matrix_rotation(const int32_t *m)
{
    int q[4]; // a, b, c, d rounded to -1, 0 or 1
    for (int i = 0; i < 4; i++)
        q[i] = m[i] >= 0x8000 ? 1 : m[i] <= -0x8000 ? -1 : 0;
    if (q[0] == 0 && q[1] == 1 && q[2] == -1 && q[3] == 0)
        return 90;
    if (q[0] == -1 && q[1] == 0 && q[2] == 0 && q[3] == -1)
        return 180;
    if (q[0] == 0 && q[1] == -1 && q[2] == 1 && q[3] == 0)
        return 270;
    return 0;
}

// Decode time after the tables' last sample.
static int64_t stts_end(Box stts)
{
    Rd r = rd_make(stts.data, stts.size);
    rd_skip(&r, 4);
    uint32_t n = rd32(&r);
    int64_t end = 0;
    for (uint32_t i = 0; i < n && !r.bad; i++) {
        uint32_t count = rd32(&r), delta = rd32(&r);
        end += (int64_t)count * delta;
    }
    return end;
}

// A fragmented file's tracks may have no samples in their tables: they're all
// in the fragments, which f is ready for.
static bool parse_track(Mp4Track *t, Box trak, uint32_t movie_timescale, bool fragmented, Frag *f)
{
    Box b;
    if (find_box(trak.data, trak.size, MP4_FOURCC('t', 'k', 'h', 'd'), &b)) {
        Rd r = rd_make(b.data, b.size);
        uint8_t version = rd8(&r);
        t->tkhd_flags = (uint32_t)rd8(&r) << 16;
        t->tkhd_flags |= rd16(&r);
        rd_skip(&r, version == 1 ? 16 : 8); // creation and modification times
        t->id = rd32(&r);
        rd_skip(&r, 4);
        uint64_t d = version == 1 ? rd64(&r) : rd32(&r);
        // (all 1s: indefinite)
        t->tkhd_duration = d == (version == 1 ? ~(uint64_t)0 : 0xffffffffu) || d >> 62 ? -1 : (int64_t)d;
        rd_skip(&r, 8 + 8); // reserved[2], layer, alternate_group, volume, reserved
        int32_t m[4]; // a, b, u, c, d of the matrix: a, b, c, d are 16.16
        m[0] = (int32_t)rd32(&r);
        m[1] = (int32_t)rd32(&r);
        rd32(&r);
        m[2] = (int32_t)rd32(&r);
        m[3] = (int32_t)rd32(&r);
        if (!r.bad)
            t->rotation = matrix_rotation(m);
    }
    if (find_box(trak.data, trak.size, MP4_FOURCC('t', 'r', 'e', 'f'), &b)) { // HEIF's: auxl and prem
        Rd r = rd_make(b.data, b.size);
        Box ref;
        while (next_box(&r, &ref))
            if (ref.size >= 4 && (ref.type == MP4_FOURCC('a', 'u', 'x', 'l') || ref.type == MP4_FOURCC('p', 'r', 'e', 'm'))) {
                uint32_t id = (uint32_t)ref.data[0] << 24 | (uint32_t)ref.data[1] << 16 | (uint32_t)ref.data[2] << 8 | ref.data[3];
                *(ref.type == MP4_FOURCC('a', 'u', 'x', 'l') ? &t->auxl : &t->prem) = id;
            }
    }
    static const uint32_t mdhd_path[] = { MP4_FOURCC('m', 'd', 'i', 'a'), MP4_FOURCC('m', 'd', 'h', 'd') };
    static const uint32_t hdlr_path[] = { MP4_FOURCC('m', 'd', 'i', 'a'), MP4_FOURCC('h', 'd', 'l', 'r') };
    static const uint32_t stbl_path[] = { MP4_FOURCC('m', 'd', 'i', 'a'), MP4_FOURCC('m', 'i', 'n', 'f'),
                                          MP4_FOURCC('s', 't', 'b', 'l') };
    static const uint32_t elst_path[] = { MP4_FOURCC('e', 'd', 't', 's'), MP4_FOURCC('e', 'l', 's', 't') };

    uint64_t media_duration = 0;
    if (find_path(trak.data, trak.size, mdhd_path, 2, &b)) {
        Rd r = rd_make(b.data, b.size);
        uint8_t version = rd8(&r);
        rd_skip(&r, 3 + (version == 1 ? 16 : 8));
        t->timescale = rd32(&r);
        media_duration = version == 1 ? rd64(&r) : rd32(&r);
        uint16_t lang = rd16(&r); // ISO 639-2/T, three letters less 0x60 in 5 bits each
        if (!r.bad && lang && lang != 0x7fff) {
            for (int i = 0; i < 3; i++)
                t->lang[i] = (char)(((lang >> (10 - 5 * i)) & 31) + 0x60);
            if (t->lang[0] < 'a' || t->lang[1] < 'a' || t->lang[2] < 'a' || !memcmp(t->lang, "und", 3))
                t->lang[0] = 0;
        }
    }
    if (find_path(trak.data, trak.size, hdlr_path, 2, &b)) {
        Rd r = rd_make(b.data, b.size);
        rd_skip(&r, 8);
        t->handler = rd32(&r);
    }
    if (!t->timescale)
        return false;
    t->duration = rt_muldiv64((int64_t)media_duration, HNS_PER_SEC, t->timescale);

    // Edit list: leading empty edits delay the track, the first real edit
    // says which media time is presented first.
    int64_t media_start = 0, delay_hns = 0;
    if (find_path(trak.data, trak.size, elst_path, 2, &b) && movie_timescale) {
        Rd r = rd_make(b.data, b.size);
        uint8_t version = rd8(&r);
        rd_skip(&r, 2);
        t->repeat = rd8(&r) & 1; // (the edits repeat: HEIF's sequences that loop)
        uint32_t n = rd32(&r);
        bool started = false;
        t->movie_timescale = movie_timescale;
        if (n && n <= 1024)
            t->edits = rt_alloc(n * sizeof(*t->edits));
        for (uint32_t i = 0; i < n && !r.bad; i++) {
            int64_t seg = version == 1 ? (int64_t)rd64(&r) : rd32(&r);
            int64_t media_time = version == 1 ? (int64_t)rd64(&r) : (int32_t)rd32(&r);
            rd32(&r); // rate
            if (t->edits && !r.bad && seg >= 0) {
                t->edits[t->edit_count].seg_hns = rt_muldiv64(seg, HNS_PER_SEC, movie_timescale);
                t->edits[t->edit_count++].media_hns = media_time < 0 ? -1 : rt_muldiv64(media_time, HNS_PER_SEC, t->timescale);
            }
            t->edit_duration += seg;
            if (started)
                continue;
            if (media_time == -1) {
                delay_hns += rt_muldiv64(seg, HNS_PER_SEC, movie_timescale);
            } else {
                media_start = media_time;
                started = true;
            }
        }
    }
    t->media_start_hns = rt_muldiv64(media_start, HNS_PER_SEC, t->timescale);
    t->delay_hns = delay_hns;

    Box stbl;
    if (!find_path(trak.data, trak.size, stbl_path, 3, &stbl))
        return false;
    Tables tb = { 0 };
    Box stsd;
    if (!find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 's', 'd'), &stsd) || stsd.size < 8)
        return false;
    Rd r = rd_make(stsd.data + 8, stsd.size - 8);
    Box entry;
    if (next_box(&r, &entry))
        parse_sample_entry(t, entry);

    bool ok = find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 't', 's'), &tb.stts)
           && find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 's', 'c'), &tb.stsc);
    tb.has_stz2 = !find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 's', 'z'), &tb.stsz)
               && find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 'z', '2'), &tb.stz2);
    tb.has_co64 = !find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 'c', 'o'), &tb.stco)
               && find_box(stbl.data, stbl.size, MP4_FOURCC('c', 'o', '6', '4'), &tb.co64);
    tb.has_ctts = find_box(stbl.data, stbl.size, MP4_FOURCC('c', 't', 't', 's'), &tb.ctts);
    tb.has_stss = find_box(stbl.data, stbl.size, MP4_FOURCC('s', 't', 's', 's'), &tb.stss);
    PcmFormat pcm;
    bool is_pcm = mp4_pcm_format(t, &pcm);
    if (fragmented) {
        f->media_start = media_start;
        f->delay_hns = delay_hns;
        f->frame_bytes = is_pcm ? pcm_block_bytes(&pcm) : 0;
        Rd sz = rd_make(tb.has_stz2 ? tb.stz2.data : tb.stsz.data, tb.has_stz2 ? tb.stz2.size : tb.stsz.size);
        rd_skip(&sz, 8);
        if (!ok || !rd32(&sz) || (!tb.stco.data && !tb.has_co64))
            return true; // the usual: no samples before the first fragment
        f->next_dts = stts_end(tb.stts);
    }
    if (!ok || (!tb.stsz.data && !tb.has_stz2) || (!tb.stco.data && !tb.has_co64))
        return false;
    bool built = false, chunks = false;
    if (!tb.has_stz2 && is_pcm) { // sizes for single frames (QuickTime has them as 1)
        Rd sz = rd_make(tb.stsz.data, tb.stsz.size);
        rd_skip(&sz, 4);
        uint32_t fixed = rd32(&sz), frame_bytes = pcm_block_bytes(&pcm);
        if (!sz.bad && (fixed == 1 || fixed == frame_bytes)) {
            built = build_pcm_chunks(t, &tb, media_start, delay_hns, 1, frame_bytes);
            chunks = true;
        }
    } else if (!tb.has_stz2 && t->codec == MP4_FOURCC('d', 'v', 'c', 'a') && t->qt_packet_samples > 1
               && t->qt_packet_bytes) { // frames counted one by one: whole DIF frames instead
        Rd sz = rd_make(tb.stsz.data, tb.stsz.size);
        rd_skip(&sz, 4);
        if (rd32(&sz) == 1 && !sz.bad) {
            built = build_pcm_chunks(t, &tb, media_start, delay_hns, t->qt_packet_samples, t->qt_packet_bytes);
            chunks = true;
        }
    }
    if (!chunks)
        built = build_samples(t, &tb, media_start, delay_hns);
    f->cap = t->sample_count;
    return built;
}

// ---------------------------------------------------------------------------
// Movie fragments (ISO/IEC 14496-12 8.8)
//
// After the moov, any number of moof boxes, each followed by its data. A moof
// holds a track fragment (traf) per track: a header (tfhd) whose defaults
// override the track's in mvex/trex, an optional decode time for its first
// sample (tfdt; without it, the track's time goes on from its last fragment),
// and runs of samples (trun), each sample's duration, size, flags and
// composition offset given or taken from those defaults.
//
// Where a run's data is: its offset (or the end of the run before) from the
// traf's base, which is given, or the moof's start (with default-base-is-moof,
// or in the moof's first traf), or else where the traf before's data ended.

#define MAX_MOOF_SIZE (64u << 20)

static bool frag_push(Mp4Track *t, Frag *f, uint64_t offset, uint32_t size, bool sync, int64_t pts)
{
    if (t->sample_count == f->cap) {
        uint32_t cap = f->cap >= MAX_SAMPLES / 2 ? MAX_SAMPLES : f->cap ? f->cap * 2 : 1024;
        Mp4Sample *grown = cap > f->cap ? rt_realloc(t->samples, (size_t)cap * sizeof(Mp4Sample)) : NULL;
        if (!grown) {
            f->full = true;
            return false;
        }
        t->samples = grown;
        f->cap = cap;
    }
    Mp4Sample *s = &t->samples[t->sample_count++];
    s->offset = offset;
    s->size = size;
    s->sync = sync;
    s->pts = pts;
    f->any = true;
    return true;
}

static int64_t frag_time(const Mp4Track *t, const Frag *f, int64_t cts)
{
    return rt_muldiv64(cts - f->media_start, HNS_PER_SEC, t->timescale) + f->delay_hns;
}

// One sample of a run. Uncompressed audio's become pieces of up to PCM_PIECE
// frames, as from the tables: runs of frames in a row joined, long ones split.
static void frag_sample(Mp4Track *t, Frag *f, uint64_t offset, uint32_t size, uint32_t duration, bool sync, int64_t cts)
{
    uint32_t fb = f->frame_bytes;
    if (!fb || !size || size % fb) {
        frag_push(t, f, offset, size, sync, frag_time(t, f, cts));
        return;
    }
    uint32_t frames = size / fb;
    Mp4Sample *last = f->any ? &t->samples[t->sample_count - 1] : NULL;
    if (last && last->offset + last->size == offset && last->size % fb == 0 && last->size / fb + frames <= PCM_PIECE) {
        last->size += size;
        return;
    }
    for (uint32_t done = 0; done < frames;) {
        uint32_t n = RT_MIN(frames - done, PCM_PIECE);
        int64_t at = cts + (int64_t)duration * done / frames;
        if (!frag_push(t, f, offset + (uint64_t)done * fb, n * fb, true, frag_time(t, f, at)))
            return;
        done += n;
    }
}

// Returns where this traf's data ends (data_end, the traf before's, if it has none).
static uint64_t parse_traf(Mp4File *m, Frag *frags, const Trex *trex, int ntrex, Box traf, uint64_t moof_pos,
                           uint64_t data_end, bool first)
{
    Box b;
    if (!find_box(traf.data, traf.size, MP4_FOURCC('t', 'f', 'h', 'd'), &b))
        return data_end;
    Rd h = rd_make(b.data, b.size);
    uint32_t flags = rd32(&h) & 0xffffff, id = rd32(&h);
    Trex d = { id, 0, 0, 0 };
    for (int i = 0; i < ntrex; i++)
        if (trex[i].id == id)
            d = trex[i];
    uint64_t base = (flags & 0x1) ? rd64(&h) : (flags & 0x20000) || first ? moof_pos : data_end;
    if (flags & 0x2)
        rd32(&h); // sample description index: only the first description is read
    if (flags & 0x8)
        d.duration = rd32(&h);
    if (flags & 0x10)
        d.size = rd32(&h);
    if (flags & 0x20)
        d.flags = rd32(&h);
    if (h.bad)
        return data_end;
    Mp4Track *t = NULL;
    Frag *f = NULL;
    for (int i = 0; i < m->track_count && !t; i++)
        if (m->tracks[i].id == id) {
            t = &m->tracks[i];
            f = &frags[i];
        }
    bool sound = t && t->handler == MP4_FOURCC('s', 'o', 'u', 'n');
    int64_t dts = f ? f->next_dts : 0;
    bool timed = false;
    if (find_box(traf.data, traf.size, MP4_FOURCC('t', 'f', 'd', 't'), &b)) {
        Rd r = rd_make(b.data, b.size);
        uint8_t version = rd8(&r);
        rd_skip(&r, 3);
        uint64_t at = version == 1 ? rd64(&r) : rd32(&r);
        if (!r.bad && at < ((uint64_t)1 << 62)) {
            dts = (int64_t)at;
            timed = true;
        }
    }
    if (f && !f->started) {
        f->started = true;
        f->from_tfdt = timed && !t->sample_count;
        f->first_dts = t->sample_count ? 0 : dts;
    }

    uint64_t pos = base;
    bool runs = false;
    Rd r = rd_make(traf.data, traf.size);
    while (next_box(&r, &b)) {
        if (b.type != MP4_FOURCC('t', 'r', 'u', 'n'))
            continue;
        Rd u = rd_make(b.data, b.size);
        uint32_t tf = rd32(&u) & 0xffffff, n = rd32(&u);
        if (tf & 0x1)
            pos = base + (uint64_t)(int64_t)(int32_t)rd32(&u);
        else if (!runs)
            pos = base;
        uint32_t first_flags = (tf & 0x4) ? rd32(&u) : d.flags;
        uint32_t per = 4 * (!!(tf & 0x100) + !!(tf & 0x200) + !!(tf & 0x400) + !!(tf & 0x800));
        if (u.bad)
            break;
        if (per && n > (size_t)(u.end - u.p) / per)
            n = (uint32_t)((size_t)(u.end - u.p) / per);
        // A run's samples are in the file: a damaged count of default-sized ones stops at its end
        uint64_t room = pos < m->size ? m->size - pos : 0;
        if (!per && n > room / RT_MAX(d.size, 1u))
            n = (uint32_t)(room / RT_MAX(d.size, 1u));
        runs = true;
        if (!per && (!t || f->full || !d.size)) { // nothing to read or keep
            pos += (uint64_t)n * d.size;
            dts += (int64_t)n * d.duration;
            continue;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t sd = (tf & 0x100) ? rd32(&u) : d.duration;
            uint32_t ss = (tf & 0x200) ? rd32(&u) : d.size;
            uint32_t sf = (tf & 0x400) ? rd32(&u) : i == 0 ? first_flags : d.flags;
            int32_t co = (tf & 0x800) ? (int32_t)rd32(&u) : 0; // signed in version 1, and in practice in 0
            if (pos > m->size || ss > m->size - pos)
                break; // past the end of the file: cut short, or damaged
            // not a sync sample: sample_is_non_sync_sample, or sample_depends_on others
            if (t && !f->full)
                frag_sample(t, f, pos, ss, sd, sound || (!(sf & 0x10000) && (sf >> 24 & 3) != 1), dts + co);
            pos += ss;
            dts += sd;
        }
    }
    if (!runs && (flags & 0x10000)) // duration-is-empty: time with no samples
        dts += d.duration;
    if (f) {
        f->next_dts = dts;
        f->end_dts = RT_MAX(f->end_dts, dts);
    }
    return runs ? pos : data_end;
}

static void parse_moof(Mp4File *m, Frag *frags, const Trex *trex, int ntrex, const uint8_t *moof, size_t size,
                       uint64_t moof_pos)
{
    Rd r = rd_make(moof, size);
    Box b;
    uint64_t data_end = moof_pos;
    bool first = true;
    while (next_box(&r, &b)) {
        if (b.type != MP4_FOURCC('t', 'r', 'a', 'f'))
            continue;
        data_end = parse_traf(m, frags, trex, ntrex, b, moof_pos, data_end, first);
        first = false;
    }
}

// Durations from the fragments; and segments picked up partway into a stream,
// every track's times from tfdt, start at 0:00 rather than at how far in they are.
static void frag_finish(Mp4File *m, Frag *frags)
{
    int64_t earliest = INT64_MAX;
    bool shift = true;
    for (int i = 0; i < m->track_count; i++) {
        Mp4Track *t = &m->tracks[i];
        const Frag *f = &frags[i];
        if (!t->sample_count)
            continue;
        if (f->started) {
            int64_t d = rt_muldiv64(f->end_dts - f->first_dts, HNS_PER_SEC, t->timescale);
            t->duration = RT_MAX(t->duration, d);
        }
        shift = shift && f->from_tfdt;
        for (uint32_t k = 0; k < t->sample_count && k < 64; k++) // the first in presentation order is among these
            earliest = RT_MIN(earliest, t->samples[k].pts);
    }
    if (!shift || earliest == INT64_MAX || earliest <= 0)
        return;
    for (int i = 0; i < m->track_count; i++)
        for (uint32_t k = 0; k < m->tracks[i].sample_count; k++)
            m->tracks[i].samples[k].pts -= earliest;
}

// The header of the top-level box at pos; false at the end or on a bad size.
static bool box_at(const Mp4File *m, uint64_t pos, uint32_t *type, uint64_t *size, uint32_t *header)
{
    uint8_t hdr[16];
    if (pos + 8 > m->size || !read_at(m->file, pos, hdr, 8))
        return false;
    Rd r = rd_make(hdr, 8);
    *size = rd32(&r);
    *type = rd32(&r);
    *header = 8;
    if (*size == 1) {
        if (!read_at(m->file, pos + 8, hdr + 8, 8))
            return false;
        Rd r64 = rd_make(hdr + 8, 8);
        *size = rd64(&r64);
        *header = 16;
    } else if (*size == 0) {
        *size = m->size - pos;
    }
    return *size >= *header;
}

// ---------------------------------------------------------------------------
// Public API

bool mp4_open(Mp4File *m, const wchar_t *path, char *err, size_t errcap)
{
    memset(m, 0, sizeof(*m));
    m->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                          OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (m->file == INVALID_HANDLE_VALUE) {
        m->file = NULL;
        rt_snprintf(err, errcap, "cannot open file (error %lu)", GetLastError());
        return false;
    }
    LARGE_INTEGER size;
    GetFileSizeEx(m->file, &size);
    m->size = (uint64_t)size.QuadPart;

    // Walk the top-level boxes to find moov (often at the end).
    uint64_t pos = 0, moov_pos = 0, moov_size = 0, box_size;
    uint32_t type, header;
    bool is_mp4 = false;
    while (box_at(m, pos, &type, &box_size, &header)) {
        if (pos == 0)
            is_mp4 = type == MP4_FOURCC('f', 't', 'y', 'p') || type == MP4_FOURCC('m', 'o', 'o', 'v')
                  || type == MP4_FOURCC('w', 'i', 'd', 'e') || type == MP4_FOURCC('m', 'd', 'a', 't')
                  || type == MP4_FOURCC('s', 't', 'y', 'p');
        if (!is_mp4)
            break;
        if (type == MP4_FOURCC('m', 'o', 'o', 'v')) {
            moov_pos = pos + header;
            moov_size = box_size - header;
            break;
        }
        pos += box_size;
    }
    uint64_t moov_end = moov_pos + moov_size;
    if (!is_mp4 || !moov_size || moov_size > MAX_MOOV_SIZE) {
        rt_strcpy(err, errcap, !is_mp4 ? "not an MP4 file" : "no usable moov box");
        mp4_close(m);
        return false;
    }

    uint8_t *moov = rt_alloc((size_t)moov_size);
    if (!moov || !read_at(m->file, moov_pos, moov, (uint32_t)moov_size)) {
        rt_strcpy(err, errcap, "cannot read moov");
        rt_free(moov);
        mp4_close(m);
        return false;
    }

    Box b;
    Trex *trex = NULL;
    int ntrex = 0;
    bool fragmented = find_box(moov, moov_size, MP4_FOURCC('m', 'v', 'e', 'x'), &b);
    if (fragmented) {
        Rd x = rd_make(b.data, b.size);
        Box e;
        while (next_box(&x, &e)) {
            if (e.type != MP4_FOURCC('t', 'r', 'e', 'x'))
                continue;
            Rd q = rd_make(e.data, e.size);
            rd32(&q); // version, flags
            Trex v;
            v.id = rd32(&q);
            rd32(&q); // default sample description index
            v.duration = rd32(&q);
            v.size = rd32(&q);
            v.flags = rd32(&q);
            Trex *grown = q.bad ? NULL : rt_realloc(trex, (size_t)(ntrex + 1) * sizeof(Trex));
            if (grown) {
                trex = grown;
                trex[ntrex++] = v;
            }
        }
    }
    uint32_t movie_timescale = 0;
    if (find_box(moov, moov_size, MP4_FOURCC('m', 'v', 'h', 'd'), &b)) {
        Rd r = rd_make(b.data, b.size);
        uint8_t version = rd8(&r);
        rd_skip(&r, 3 + (version == 1 ? 16 : 8));
        movie_timescale = rd32(&r);
    }

    int traks = 0;
    Rd r = rd_make(moov, moov_size);
    while (next_box(&r, &b))
        traks += b.type == MP4_FOURCC('t', 'r', 'a', 'k');
    Frag *frags = rt_alloc((size_t)(traks + 1) * sizeof(Frag));
    r = rd_make(moov, moov_size);
    while (frags && next_box(&r, &b)) {
        if (b.type != MP4_FOURCC('t', 'r', 'a', 'k'))
            continue;
        Mp4Track t = { 0 };
        Frag f = { 0 };
        Mp4Track *grown = NULL;
        if (parse_track(&t, b, movie_timescale, fragmented, &f)
            && (grown = rt_realloc(m->tracks, (size_t)(m->track_count + 1) * sizeof(Mp4Track)))) {
            m->tracks = grown;
            frags[m->track_count] = f;
            m->tracks[m->track_count++] = t;
        } else {
            rt_free(t.config);
            rt_free(t.samples);
        }
    }
    rt_free(moov);

    // The fragments: every moof after the moov.
    if (fragmented && frags && m->track_count) {
        for (pos = moov_end; box_at(m, pos, &type, &box_size, &header); pos += box_size) {
            if (type != MP4_FOURCC('m', 'o', 'o', 'f') || box_size - header > MAX_MOOF_SIZE)
                continue;
            uint8_t *moof = rt_alloc((size_t)(box_size - header));
            if (moof && read_at(m->file, pos + header, moof, (uint32_t)(box_size - header)))
                parse_moof(m, frags, trex, ntrex, moof, (size_t)(box_size - header), pos);
            rt_free(moof);
        }
        frag_finish(m, frags);
    }
    rt_free(frags);
    rt_free(trex);
    if (!m->track_count) {
        rt_strcpy(err, errcap, "no readable tracks");
        mp4_close(m);
        return false;
    }
    return true;
}

void mp4_close(Mp4File *m)
{
    for (int i = 0; i < m->track_count; i++) {
        rt_free(m->tracks[i].config);
        rt_free(m->tracks[i].samples);
        rt_free(m->tracks[i].edits);
    }
    rt_free(m->tracks);
    if (m->file)
        CloseHandle(m->file);
    memset(m, 0, sizeof(*m));
}

bool mp4_is_text(uint32_t handler)
{
    return handler == MP4_FOURCC('t', 'e', 'x', 't') || handler == MP4_FOURCC('s', 'b', 't', 'l')
        || handler == MP4_FOURCC('s', 'u', 'b', 't');
}

static bool handler_is(const Mp4Track *t, uint32_t handler)
{
    return t->sample_count && (t->handler == handler || (mp4_is_text(handler) && mp4_is_text(t->handler))
                               || (handler == MP4_FOURCC('v', 'i', 'd', 'e') && t->handler == MP4_FOURCC('p', 'i', 'c', 't')));
}

Mp4Track *mp4_find_track(Mp4File *m, uint32_t handler)
{
    for (int i = 0; i < m->track_count; i++)
        if (handler_is(&m->tracks[i], handler))
            return &m->tracks[i];
    return NULL;
}

Mp4Track *mp4_nth_track(Mp4File *m, uint32_t handler, int n)
{
    for (int i = 0; i < m->track_count; i++)
        if (handler_is(&m->tracks[i], handler) && !n--)
            return &m->tracks[i];
    return NULL;
}

bool mp4_read_sample(Mp4File *m, const Mp4Track *t, uint32_t index, uint8_t **buf, uint32_t *cap)
{
    if (index >= t->sample_count)
        return false;
    const Mp4Sample *s = &t->samples[index];
    if (s->size > (256u << 20) || s->offset + s->size > m->size)
        return false;
    if (*cap < s->size) {
        rt_free(*buf);
        *cap = s->size + (s->size >> 2) + 4096;
        *buf = rt_alloc(*cap);
        if (!*buf) {
            *cap = 0;
            return false;
        }
    }
    return read_at(m->file, s->offset, *buf, s->size);
}

uint32_t mp4_sync_sample_before(const Mp4Track *t, int64_t pts)
{
    uint32_t best = 0;
    for (uint32_t i = 0; i < t->sample_count; i++) {
        if (t->samples[i].sync && t->samples[i].pts <= pts)
            best = i;
    }
    return best;
}
