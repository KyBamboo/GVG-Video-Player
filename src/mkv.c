// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mkv.c - Matroska and WebM reader (RFC 9559; WebM is a subset).
//
// A Matroska file is a tree of EBML elements, each an ID, a size and a
// body. Opening reads the EBML header, then the Segment's top-level
// elements up to the first Cluster: the SeekHead (where the others are),
// Info (the timestamp scale and the duration) and Tracks. Clusters are then
// read in order as packets are asked for, through a sliding buffer; each
// holds a timestamp and Blocks, whose frames may be laced together (Xiph,
// EBML or fixed-size lacing). Live recordings leave sizes unknown: such an
// element ends where one that can't be its child begins. Damaged data is
// skipped to the next Cluster that looks right.
//
// Seeking uses the Cues (the index, usually at the end of the file) when
// there are any, else bisects the file on the Clusters' timestamps. A file
// without a Duration gets one from its last Cluster.
#include "mkv.h"
#include "inflate.h"
#include "pcm.h"

#define UNKNOWN_SIZE UINT64_MAX
#define BUF_SIZE (256u << 10)
#define MAX_LACES 256
#define MAX_BLOCK (256u << 20)
#define MAX_HEADER_ELEMENT (16u << 20) // SeekHead, Info, Tracks
#define MAX_CUES (64u << 20)

enum {
    ID_EBML = 0x1A45DFA3,
    ID_DOCTYPE = 0x4282,
    ID_SEGMENT = 0x18538067,
    ID_SEEKHEAD = 0x114D9B74,
    ID_SEEK = 0x4DBB,
    ID_SEEKID = 0x53AB,
    ID_SEEKPOSITION = 0x53AC,
    ID_INFO = 0x1549A966,
    ID_TIMESTAMPSCALE = 0x2AD7B1,
    ID_DURATION = 0x4489,
    ID_TRACKS = 0x1654AE6B,
    ID_TRACKENTRY = 0xAE,
    ID_TRACKNUMBER = 0xD7,
    ID_TRACKTYPE = 0x83,
    ID_FLAGENABLED = 0xB9,
    ID_FLAGDEFAULT = 0x88,
    ID_FLAGFORCED = 0x55AA,
    ID_NAME = 0x536E,
    ID_LANGUAGE = 0x22B59C,
    ID_LANGUAGEBCP47 = 0x22B59D,
    ID_DEFAULTDURATION = 0x23E383,
    ID_CODECID = 0x86,
    ID_CODECPRIVATE = 0x63A2,
    ID_CODECDELAY = 0x56AA,
    ID_VIDEO = 0xE0,
    ID_PIXELWIDTH = 0xB0,
    ID_PIXELHEIGHT = 0xBA,
    ID_PIXELCROPBOTTOM = 0x54AA,
    ID_PIXELCROPTOP = 0x54BB,
    ID_PIXELCROPLEFT = 0x54CC,
    ID_PIXELCROPRIGHT = 0x54DD,
    ID_DISPLAYWIDTH = 0x54B0,
    ID_DISPLAYHEIGHT = 0x54BA,
    ID_DISPLAYUNIT = 0x54B2,
    ID_COLOUR = 0x55B0,
    ID_MATRIXCOEFFICIENTS = 0x55B1,
    ID_RANGE = 0x55B9,
    ID_TRANSFERCHARACTERISTICS = 0x55BA,
    ID_PRIMARIES = 0x55BB,
    ID_MAXCLL = 0x55BC,
    ID_MASTERINGMETADATA = 0x55D0,
    ID_LUMINANCEMAX = 0x55D9,
    ID_PROJECTION = 0x7670,
    ID_PROJECTIONPOSEROLL = 0x7675,
    ID_AUDIO = 0xE1,
    ID_SAMPLINGFREQUENCY = 0xB5,
    ID_CHANNELS = 0x9F,
    ID_BITDEPTH = 0x6264,
    ID_CONTENTENCODINGS = 0x6D80,
    ID_CONTENTENCODING = 0x6240,
    ID_CONTENTENCODINGSCOPE = 0x5032,
    ID_CONTENTENCODINGTYPE = 0x5033,
    ID_CONTENTCOMPRESSION = 0x5034,
    ID_CONTENTCOMPALGO = 0x4254,
    ID_CONTENTCOMPSETTINGS = 0x4255,
    ID_CONTENTENCRYPTION = 0x5035,
    ID_CLUSTER = 0x1F43B675,
    ID_TIMESTAMP = 0xE7,
    ID_SIMPLEBLOCK = 0xA3,
    ID_BLOCKGROUP = 0xA0,
    ID_BLOCK = 0xA1,
    ID_BLOCKDURATION = 0x9B,
    ID_REFERENCEBLOCK = 0xFB,
    ID_DISCARDPADDING = 0x75A2,
    ID_CUES = 0x1C53BB6B,
    ID_CUEPOINT = 0xBB,
    ID_CUETIME = 0xB3,
    ID_CUETRACKPOSITIONS = 0xB7,
    ID_CUETRACK = 0xF7,
    ID_CUECLUSTERPOSITION = 0xF1,
    ID_TAGS = 0x1254C367,
    ID_CHAPTERS = 0x1043A770,
    ID_EDITIONENTRY = 0x45B9,
    ID_EDITIONFLAGDEFAULT = 0x45DB,
    ID_EDITIONFLAGORDERED = 0x45DD,
    ID_CHAPTERATOM = 0xB6,
    ID_CHAPTERTIMESTART = 0x91,
    ID_CHAPTERFLAGHIDDEN = 0x98,
    ID_CHAPTERFLAGENABLED = 0x4598,
    ID_ATTACHMENTS = 0x1941A469,
    ID_VOID = 0xEC,
    ID_CRC32 = 0xBF,
};

typedef struct CuePoint {
    int64_t time; // in timestamp units
    uint64_t pos; // of the Cluster, in the file
    bool ours;    // indexes our track
} CuePoint;

struct MkvFile {
    HANDLE file;
    uint64_t size;
    uint8_t *buf; // file bytes [buf_at, buf_at + buf_len)
    uint64_t buf_at;
    uint32_t buf_len;
    char doctype[16];
    uint64_t seg_data, seg_end; // the Segment's body
    uint64_t scale;             // TimestampScale: nanoseconds per timestamp unit
    uint64_t first_cluster;
    uint64_t cues_pos; // 0 if not known
    int64_t chapter[MKV_MAX_CHAPTERS]; // the chapters' starts, 100 ns, in order
    int chapter_count;
    bool cues_loaded;
    bool cues_other; // the Cues only index other tracks
    CuePoint *cues;
    int cue_count;

    DemuxKind kind;
    uint64_t track;           // its TrackNumber
    int64_t delay;            // CodecDelay, 100 ns: subtracted from the timestamps
    int64_t default_duration; // 100 ns, 0 if not known
    uint8_t *config;
    uint32_t config_size;
    uint8_t *strip; // header stripping: bytes removed from the front of every frame
    uint32_t strip_size;

    // Reading
    uint64_t pos;         // the next element
    uint64_t cluster_pos; // the Cluster we're in, 0 between Clusters
    uint64_t cluster_end;
    int64_t cluster_ts;
    bool wait_sync, discontinuity;
    uint32_t resyncs;
    // The current Block and its frames
    uint8_t *block;
    uint32_t block_cap;
    uint32_t lace_off[MAX_LACES], lace_size[MAX_LACES];
    int lace_count, lace_next;
    int64_t block_pts, block_duration, block_discard; // 100 ns
    bool block_key;
    uint8_t *frame; // a frame with its stripped header put back
    bool zlib;      // frames compressed with zlib: inflated into unz
    uint8_t *unz;
    size_t unz_cap;
    uint32_t frame_cap;
};

static bool streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static bool starts_with(const char *s, const char *prefix)
{
    while (*prefix && *s == *prefix)
        s++, prefix++;
    return !*prefix;
}

static bool grow(uint8_t **buf, uint32_t *cap, uint32_t need)
{
    if (*cap >= need)
        return true;
    uint32_t n = need + (need >> 2) + 4096;
    uint8_t *p = rt_alloc(n);
    if (!p)
        return false;
    rt_free(*buf);
    *buf = p;
    *cap = n;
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

// n bytes at pos, through the buffer; NULL past the end of the file.
static const uint8_t *peek(MkvFile *m, uint64_t pos, uint32_t n)
{
    if (pos > m->size || n > m->size - pos || n > BUF_SIZE)
        return NULL;
    if (pos < m->buf_at || pos + n > m->buf_at + m->buf_len) {
        uint32_t len = (uint32_t)RT_MIN((uint64_t)BUF_SIZE, m->size - pos);
        m->buf_len = 0;
        if (!read_at(m->file, pos, m->buf, len))
            return NULL;
        m->buf_at = pos;
        m->buf_len = len;
    }
    return m->buf + (pos - m->buf_at);
}

// Small reads go through the buffer, large ones straight to dst.
static bool read_bytes(MkvFile *m, uint64_t pos, void *dst, uint32_t n)
{
    if (n <= BUF_SIZE / 4) {
        const uint8_t *p = peek(m, pos, n);
        if (!p)
            return false;
        memcpy(dst, p, n);
        return true;
    }
    return pos <= m->size && n <= m->size - pos && read_at(m->file, pos, dst, n);
}

// ---------------------------------------------------------------------------
// EBML (RFC 8794)

// Length of a variable-size integer from its first byte, 0 if invalid.
static int vint_length(uint8_t b)
{
    if (!b)
        return 0;
    int n = 1;
    while (!(b & 0x80)) {
        b = (uint8_t)(b << 1);
        n++;
    }
    return n;
}

static bool mem_vint(const uint8_t *p, size_t avail, uint64_t *v, int *len)
{
    int n = avail ? vint_length(p[0]) : 0;
    if (!n || (size_t)n > avail)
        return false;
    uint64_t x = p[0] & (0xffu >> n);
    for (int i = 1; i < n; i++)
        x = x << 8 | p[i];
    *v = x;
    *len = n;
    return true;
}

// An element header: the ID (with its length marker, as IDs are written),
// the body's size (UNKNOWN_SIZE if left unknown) and the header's length.
static bool parse_header(const uint8_t *p, size_t avail, uint32_t *id, uint64_t *size, int *len)
{
    if (avail < 2)
        return false;
    int n = vint_length(p[0]);
    if (!n || n > 4 || (size_t)n >= avail)
        return false;
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 8 | p[i];
    int k = vint_length(p[n]);
    if (!k || (size_t)(n + k) > avail)
        return false;
    uint64_t s = p[n] & (0xffu >> k);
    bool ones = s == (0xffu >> k);
    for (int i = 1; i < k; i++) {
        s = s << 8 | p[n + i];
        ones = ones && p[n + i] == 0xff;
    }
    *id = v;
    *size = ones ? UNKNOWN_SIZE : s;
    *len = n + k;
    return true;
}

static bool header_at(MkvFile *m, uint64_t pos, uint32_t *id, uint64_t *size, int *len)
{
    if (pos >= m->size)
        return false;
    uint32_t avail = (uint32_t)RT_MIN(m->size - pos, 12);
    const uint8_t *p = peek(m, pos, avail);
    return p && parse_header(p, avail, id, size, len);
}

static uint64_t be_uint(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && i < 8; i++)
        v = v << 8 | p[i];
    return v;
}

static int64_t be_int(const uint8_t *p, size_t n)
{
    if (!n || n > 8)
        return 0;
    uint64_t v = be_uint(p, n);
    if (n < 8 && (p[0] & 0x80))
        v |= ~(uint64_t)0 << (8 * n);
    return (int64_t)v;
}

static double be_float(const uint8_t *p, size_t n)
{
    if (n == 4) {
        union { uint32_t u; float f; } c = { (uint32_t)be_uint(p, 4) };
        return c.f;
    }
    if (n == 8) {
        union { uint64_t u; double d; } c = { be_uint(p, 8) };
        return c.d;
    }
    return 0;
}

// Elements of a master element already in memory.
typedef struct Elem {
    uint32_t id;
    const uint8_t *data;
    size_t size;
} Elem;

// The next one in [*p, end); an unknown or overlong size runs to the end.
static bool next_elem(const uint8_t **p, const uint8_t *end, Elem *e)
{
    uint32_t id;
    uint64_t size;
    int len;
    if (*p >= end || !parse_header(*p, (size_t)(end - *p), &id, &size, &len))
        return false;
    const uint8_t *d = *p + len;
    if (size > (uint64_t)(end - d))
        size = (uint64_t)(end - d);
    e->id = id;
    e->data = d;
    e->size = (size_t)size;
    *p = d + size;
    return true;
}

static uint64_t e_uint(const Elem *e)
{
    return be_uint(e->data, e->size);
}

static double e_float(const Elem *e)
{
    return be_float(e->data, e->size);
}

// The body of the element at pos, if it has this ID and a sensible size.
static uint8_t *load_element(MkvFile *m, uint64_t pos, uint32_t want, uint32_t max, uint32_t *size)
{
    uint32_t id;
    uint64_t s;
    int len;
    if (!header_at(m, pos, &id, &s, &len) || id != want || s > max || pos + len + s > m->size)
        return NULL;
    uint8_t *body = rt_alloc((size_t)s + 1);
    if (!body || !read_bytes(m, pos + len, body, (uint32_t)s)) {
        rt_free(body);
        return NULL;
    }
    *size = (uint32_t)s;
    return body;
}

static int64_t ts_to_hns(const MkvFile *m, int64_t ts)
{
    return rt_muldiv64(ts, (int64_t)m->scale, 100);
}

static bool is_top_level(uint32_t id)
{
    switch (id) {
    case ID_CLUSTER:
    case ID_CUES:
    case ID_SEEKHEAD:
    case ID_INFO:
    case ID_TRACKS:
    case ID_TAGS:
    case ID_CHAPTERS:
    case ID_ATTACHMENTS:
    case ID_EBML:
    case ID_SEGMENT:
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Clusters

// Whether a Cluster that looks right starts at pos: a Cluster ID and a
// Timestamp as its first child (after a CRC-32 or Void). *ts receives it.
static bool check_cluster(MkvFile *m, uint64_t pos, int64_t *ts)
{
    uint32_t id;
    uint64_t size;
    int len;
    if (pos >= m->seg_end || !header_at(m, pos, &id, &size, &len) || id != ID_CLUSTER)
        return false;
    uint64_t at = pos + len;
    for (int i = 0; i < 3; i++) {
        if (!header_at(m, at, &id, &size, &len) || size == UNKNOWN_SIZE)
            return false;
        if (id == ID_TIMESTAMP) {
            const uint8_t *p = size <= 8 ? peek(m, at + len, (uint32_t)size) : NULL;
            if (!p)
                return false;
            *ts = (int64_t)be_uint(p, (size_t)size);
            return true;
        }
        if (id != ID_CRC32 && id != ID_VOID)
            return false;
        at += len + size;
    }
    return false;
}

// The first Cluster that looks right starting in [from, limit - 4].
static bool find_cluster(MkvFile *m, uint64_t from, uint64_t limit, uint64_t *at, int64_t *ts)
{
    limit = RT_MIN(limit, m->seg_end);
    for (uint64_t pos = from; pos + 4 <= limit;) {
        uint32_t chunk = (uint32_t)RT_MIN((uint64_t)(BUF_SIZE / 2), limit - pos);
        const uint8_t *p = peek(m, pos, chunk);
        if (!p)
            return false;
        for (uint32_t i = 0; i + 4 <= chunk; i++) {
            if (p[i] != 0x1F || p[i + 1] != 0x43 || p[i + 2] != 0xB6 || p[i + 3] != 0x75)
                continue;
            if (check_cluster(m, pos + i, ts)) {
                *at = pos + i;
                return true;
            }
            if (!(p = peek(m, pos, chunk))) // the check may have moved the buffer
                return false;
        }
        pos += chunk - 3;
    }
    return false;
}

// The Cluster after the one at `at`: straight after it when its size is
// known (past other top-level elements), else the next one found.
static bool next_cluster(MkvFile *m, uint64_t at, uint64_t *next, int64_t *ts)
{
    uint32_t id;
    uint64_t size;
    int len;
    if (header_at(m, at, &id, &size, &len) && size != UNKNOWN_SIZE) {
        uint64_t n = at + len + size;
        for (int i = 0; i < 8 && n < m->seg_end; i++) {
            if (check_cluster(m, n, ts)) {
                *next = n;
                return true;
            }
            if (!header_at(m, n, &id, &size, &len) || size == UNKNOWN_SIZE || id == ID_CLUSTER)
                break;
            n += len + size;
        }
    }
    return find_cluster(m, at + 1, m->seg_end, next, ts);
}

// The last Cluster whose timestamp is at or before ts (else the first), by
// bisecting the file.
static uint64_t bisect(MkvFile *m, int64_t ts)
{
    uint64_t lo = m->first_cluster, hi = m->seg_end, at;
    int64_t cts;
    if (!check_cluster(m, lo, &cts) || cts > ts)
        return lo;
    while (hi - lo > 65536) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (find_cluster(m, mid, hi, &at, &cts) && cts <= ts)
            lo = at;
        else
            hi = mid;
    }
    while (next_cluster(m, lo, &at, &cts) && cts <= ts)
        lo = at;
    return lo;
}

// ---------------------------------------------------------------------------
// Blocks

// Split a Block's frames (RFC 9559 10.4); the frames start at `at`.
static bool unlace(MkvFile *m, uint32_t at, uint32_t end, int lacing)
{
    const uint8_t *b = m->block;
    if (!lacing) {
        m->lace_off[0] = at;
        m->lace_size[0] = end - at;
        m->lace_count = 1;
        return true;
    }
    if (at >= end)
        return false;
    int count = b[at++] + 1;
    uint64_t sum = 0;
    if (lacing == 1) { // Xiph: each size a run of 255s and a final byte
        for (int i = 0; i < count - 1; i++) {
            uint32_t s = 0;
            uint8_t c;
            do {
                if (at >= end)
                    return false;
                c = b[at++];
                s += c;
            } while (c == 255);
            m->lace_size[i] = s;
            sum += s;
        }
    } else if (lacing == 3 && count > 1) { // EBML: the first size, then signed differences
        uint64_t v;
        int len;
        if (!mem_vint(b + at, end - at, &v, &len) || v > MAX_BLOCK)
            return false;
        at += (uint32_t)len;
        int64_t s = (int64_t)v;
        m->lace_size[0] = (uint32_t)s;
        sum = (uint64_t)s;
        for (int i = 1; i < count - 1; i++) {
            if (!mem_vint(b + at, end - at, &v, &len))
                return false;
            at += (uint32_t)len;
            s += (int64_t)v - (((int64_t)1 << (7 * len - 1)) - 1);
            if (s < 0 || s > MAX_BLOCK)
                return false;
            m->lace_size[i] = (uint32_t)s;
            sum += (uint64_t)s;
        }
    } else if (lacing == 2) { // fixed: equal sizes
        if ((end - at) % (uint32_t)count)
            return false;
        for (int i = 0; i < count - 1; i++) {
            m->lace_size[i] = (end - at) / (uint32_t)count;
            sum += m->lace_size[i];
        }
    }
    if (sum > end - at)
        return false;
    m->lace_size[count - 1] = (uint32_t)(end - at - sum);
    for (int i = 0; i < count; i++) {
        m->lace_off[i] = at;
        at += m->lace_size[i];
    }
    m->lace_count = count;
    return true;
}

// Read a Block (RFC 9559 10.1) if it belongs to our track, and split its
// frames. *damaged if it doesn't parse.
static bool load_block(MkvFile *m, uint64_t pos, uint64_t size, uint8_t *flags, bool *damaged)
{
    uint32_t head = (uint32_t)RT_MIN(size, 12);
    const uint8_t *p = peek(m, pos, head);
    int n = p ? vint_length(p[0]) : 0;
    if (!n || n > 8 || (uint32_t)n + 3 > head) {
        *damaged = true;
        return false;
    }
    uint64_t track = p[0] & (0xffu >> n);
    for (int i = 1; i < n; i++)
        track = track << 8 | p[i];
    if (track != m->track)
        return false;
    int16_t rel = (int16_t)(p[n] << 8 | p[n + 1]);
    *flags = p[n + 2];
    uint32_t total = (uint32_t)size;
    if (size > MAX_BLOCK || !grow(&m->block, &m->block_cap, total) || !read_bytes(m, pos, m->block, total)
        || !unlace(m, (uint32_t)n + 3, total, (*flags >> 1) & 3)) {
        m->lace_count = 0;
        *damaged = true;
        return false;
    }
    m->block_pts = ts_to_hns(m, m->cluster_ts + rel) - m->delay;
    return true;
}

// A BlockGroup: its Block, and whether it references others, its duration
// and the padding to discard.
static bool load_group(MkvFile *m, uint64_t pos, uint64_t size, bool *damaged)
{
    uint64_t end = pos + size, block = 0, block_size = 0;
    bool reference = false;
    int64_t duration = -1, discard = 0;
    while (pos < end) {
        uint32_t id;
        uint64_t s;
        int len;
        if (!header_at(m, pos, &id, &s, &len) || s == UNKNOWN_SIZE || s > end - pos - (uint64_t)len) {
            *damaged = true;
            return false;
        }
        uint64_t body = pos + len;
        const uint8_t *p = s <= 8 ? peek(m, body, (uint32_t)s) : NULL;
        if (id == ID_BLOCK) {
            block = body;
            block_size = s;
        } else if (id == ID_REFERENCEBLOCK) {
            reference = true;
        } else if (id == ID_BLOCKDURATION && p) {
            duration = (int64_t)be_uint(p, (size_t)s);
        } else if (id == ID_DISCARDPADDING && p) {
            discard = be_int(p, (size_t)s);
        }
        pos = body + s;
    }
    uint8_t flags;
    if (!block || !load_block(m, block, block_size, &flags, damaged))
        return false;
    m->block_key = !reference;
    m->block_duration = duration >= 0 ? ts_to_hns(m, duration) : 0;
    m->block_discard = discard > 0 ? discard / 100 : 0;
    return true;
}

// Skip damaged data: carry on at the next Cluster that looks right.
static bool resync(MkvFile *m)
{
    uint64_t at;
    int64_t ts;
    if (m->resyncs++ < 3)
        rt_log("mkv: damaged data at byte %llu, skipping to the next cluster", (unsigned long long)m->pos);
    if (!find_cluster(m, m->pos + 1, m->seg_end, &at, &ts))
        return false;
    m->pos = at;
    m->cluster_pos = 0;
    m->discontinuity = true;
    return true;
}

// Read on to the next Block of our track and split its frames. False at
// the end.
static bool next_block(MkvFile *m)
{
    m->lace_count = m->lace_next = 0;
    for (;;) {
        if (m->cluster_pos && m->pos >= m->cluster_end)
            m->cluster_pos = 0;
        if (m->pos >= m->seg_end)
            return false;
        uint32_t id;
        uint64_t size;
        int len;
        if (!header_at(m, m->pos, &id, &size, &len)) {
            if (!resync(m))
                return false;
            continue;
        }
        uint64_t body = m->pos + len;
        if (id == ID_CLUSTER) {
            m->cluster_pos = m->pos;
            m->cluster_end = size == UNKNOWN_SIZE || size > m->seg_end - body ? m->seg_end : body + size;
            m->cluster_ts = 0;
            m->pos = body;
            continue;
        }
        if (m->cluster_pos && is_top_level(id)) { // the end of a Cluster of unknown size
            m->cluster_pos = 0;
            continue;
        }
        if (!m->cluster_pos) { // between Clusters: Cues, Tags and so on
            if (id == ID_EBML || id == ID_SEGMENT || size == UNKNOWN_SIZE)
                return false; // another Segment, or something we can't skip
            m->pos = size > m->seg_end - body ? m->seg_end : body + size;
            continue;
        }
        if (size == UNKNOWN_SIZE || size > m->cluster_end - body) {
            if (!resync(m))
                return false;
            continue;
        }
        m->pos = body + size;
        bool damaged = false;
        if (id == ID_TIMESTAMP && size <= 8) {
            const uint8_t *p = peek(m, body, (uint32_t)size);
            if (p)
                m->cluster_ts = (int64_t)be_uint(p, (size_t)size);
        } else if (id == ID_SIMPLEBLOCK) {
            uint8_t flags;
            if (load_block(m, body, size, &flags, &damaged)) {
                m->block_key = (flags & 0x80) != 0;
                m->block_duration = m->block_discard = 0;
                return true;
            }
        } else if (id == ID_BLOCKGROUP) {
            if (load_group(m, body, size, &damaged))
                return true;
        }
        if (damaged) {
            m->pos = body;
            if (!resync(m))
                return false;
        }
    }
}

static void rewind_to(MkvFile *m, uint64_t at)
{
    m->pos = at;
    m->cluster_pos = 0;
    m->lace_count = m->lace_next = 0;
}

bool mkv_read(MkvFile *m, DemuxPacket *p)
{
    memset(p, 0, sizeof(*p));
    for (;;) {
        if (m->lace_next >= m->lace_count && !next_block(m))
            return false;
        int i = m->lace_next++, count = m->lace_count;
        const uint8_t *data = m->block + m->lace_off[i];
        uint32_t size = m->lace_size[i];
        if (m->wait_sync && !m->block_key)
            continue;
        m->wait_sync = false;
        if (m->zlib) {
            size_t len = 0;
            if (!inflate_data(data, size, true, &m->unz, &m->unz_cap, &len, 64u << 20))
                continue; // (damaged: the next frame)
            data = m->unz;
            size = (uint32_t)len;
        }
        if (m->strip_size) {
            if (!grow(&m->frame, &m->frame_cap, m->strip_size + size))
                return false;
            memcpy(m->frame, m->strip, m->strip_size);
            memcpy(m->frame + m->strip_size, data, size);
            data = m->frame;
            size += m->strip_size;
        }
        int64_t duration = m->block_duration ? m->block_duration / count : m->default_duration;
        p->data = data;
        p->size = size;
        p->duration = duration;
        // Frames laced after the first follow on from it.
        p->pts = !i ? m->block_pts : m->kind == DEMUX_VIDEO && duration ? m->block_pts + i * duration : DEMUX_NO_PTS;
        p->discard_end = i == count - 1 ? m->block_discard : 0;
        p->sync = m->block_key;
        p->discontinuity = m->discontinuity;
        m->discontinuity = false;
        return true;
    }
}

// ---------------------------------------------------------------------------
// Seeking

static void load_cues(MkvFile *m)
{
    m->cues_loaded = true;
    uint32_t size;
    uint8_t *b = m->cues_pos ? load_element(m, m->cues_pos, ID_CUES, MAX_CUES, &size) : NULL;
    if (!b)
        return;
    int cap = 0, ours = 0;
    const uint8_t *p = b, *end = b + size;
    Elem point, e, tp;
    while (next_elem(&p, end, &point)) {
        if (point.id != ID_CUEPOINT)
            continue;
        int64_t time = -1;
        const uint8_t *q = point.data, *qend = q + point.size;
        while (next_elem(&q, qend, &e)) {
            if (e.id == ID_CUETIME) {
                time = (int64_t)e_uint(&e);
            } else if (e.id == ID_CUETRACKPOSITIONS && time >= 0) {
                uint64_t track = 0, pos = UINT64_MAX;
                const uint8_t *r = e.data, *rend = r + e.size;
                while (next_elem(&r, rend, &tp)) {
                    if (tp.id == ID_CUETRACK)
                        track = e_uint(&tp);
                    else if (tp.id == ID_CUECLUSTERPOSITION)
                        pos = e_uint(&tp);
                }
                if (pos >= m->seg_end - m->seg_data)
                    continue;
                if (m->cue_count == cap) {
                    cap = cap ? cap * 2 : 256;
                    CuePoint *bigger = rt_realloc(m->cues, (size_t)cap * sizeof(CuePoint));
                    if (!bigger)
                        break;
                    m->cues = bigger;
                }
                m->cues[m->cue_count++] = (CuePoint){ time, m->seg_data + pos, track == m->track };
                ours += track == m->track;
            }
        }
    }
    rt_free(b);
    if (ours) { // only our track's
        int n = 0;
        for (int i = 0; i < m->cue_count; i++)
            if (m->cues[i].ours)
                m->cues[n++] = m->cues[i];
        m->cue_count = n;
    } else {
        m->cues_other = true;
    }
}

// For video without Cues: the last Cluster with one of our keyframes at or
// before pts (else the first Cluster).
static uint64_t key_cluster_before(MkvFile *m, int64_t ts, int64_t pts)
{
    for (int tries = 0; tries < 64; tries++) {
        uint64_t at = bisect(m, ts);
        int64_t cts;
        if (at == m->first_cluster || !check_cluster(m, at, &cts))
            return at;
        rewind_to(m, at);
        while (next_block(m) && m->cluster_pos == at)
            if (m->block_key && m->block_pts <= pts)
                return at;
        ts = cts - 1;
    }
    return m->first_cluster;
}

bool mkv_seek(MkvFile *m, int64_t pts)
{
    if (!m->cues_loaded)
        load_cues(m);
    int64_t ts = pts + m->delay < 0 ? -1 : rt_muldiv64(pts + m->delay, 100, (int64_t)m->scale);
    uint64_t at = 0;
    if (ts < 0) {
        at = m->first_cluster;
    } else if (m->cue_count) {
        int64_t want = ts;
        if (m->cues_other && m->kind == DEMUX_AUDIO) // other tracks' Clusters may begin after our audio does
            want -= rt_muldiv64(HNS_PER_SEC, 100, (int64_t)m->scale);
        int best = -1;
        for (int i = 0; i < m->cue_count; i++)
            if (m->cues[i].time <= want && (best < 0 || m->cues[i].time >= m->cues[best].time))
                best = i;
        at = best < 0 ? m->first_cluster : m->cues[best].pos;
        int64_t cts;
        if (!check_cluster(m, at, &cts)) {
            rt_log("mkv: the index points to byte %llu, where there is no cluster; not using it",
                   (unsigned long long)at);
            m->cue_count = 0;
            at = 0;
        }
    }
    if (!at)
        at = m->kind == DEMUX_VIDEO ? key_cluster_before(m, ts, pts) : bisect(m, ts);
    rewind_to(m, at);
    // Video resumes at a key frame, except from the start (a stream may open with intra-only frames).
    m->wait_sync = m->kind == DEMUX_VIDEO && at != m->first_cluster;
    m->discontinuity = false;
    return true;
}

// ---------------------------------------------------------------------------
// Opening

// Where the SeekHead says the other top-level elements are.
typedef struct Layout {
    uint64_t info, tracks, cues, chapters, seekhead2;
} Layout;

static void parse_seekhead(MkvFile *m, uint64_t pos, Layout *l)
{
    uint32_t size;
    uint8_t *b = load_element(m, pos, ID_SEEKHEAD, MAX_HEADER_ELEMENT, &size);
    if (!b)
        return;
    const uint8_t *p = b, *end = b + size;
    Elem seek, e;
    while (next_elem(&p, end, &seek)) {
        if (seek.id != ID_SEEK)
            continue;
        uint32_t id = 0;
        uint64_t rel = UINT64_MAX;
        const uint8_t *q = seek.data, *qend = q + seek.size;
        while (next_elem(&q, qend, &e)) {
            if (e.id == ID_SEEKID)
                id = (uint32_t)e_uint(&e);
            else if (e.id == ID_SEEKPOSITION)
                rel = e_uint(&e);
        }
        if (rel >= m->seg_end - m->seg_data)
            continue;
        uint64_t at = m->seg_data + rel;
        if (id == ID_INFO && !l->info)
            l->info = at;
        else if (id == ID_TRACKS && !l->tracks)
            l->tracks = at;
        else if (id == ID_CUES && !l->cues)
            l->cues = at;
        else if (id == ID_CHAPTERS && !l->chapters)
            l->chapters = at;
        else if (id == ID_SEEKHEAD && at != pos && !l->seekhead2)
            l->seekhead2 = at;
    }
    rt_free(b);
}

static void parse_info(MkvFile *m, uint64_t pos, double *duration)
{
    uint32_t size;
    uint8_t *b = load_element(m, pos, ID_INFO, MAX_HEADER_ELEMENT, &size);
    if (!b)
        return;
    const uint8_t *p = b, *end = b + size;
    Elem e;
    while (next_elem(&p, end, &e)) {
        if (e.id == ID_TIMESTAMPSCALE && e_uint(&e))
            m->scale = e_uint(&e);
        else if (e.id == ID_DURATION)
            *duration = e_float(&e);
    }
    rt_free(b);
}

// The chapters of the default edition (else the first), the top level's that aren't hidden or disabled: their
// starts in order. An ordered edition's chapters are parts of other timelines, so none then.
static void parse_chapters(MkvFile *m, uint64_t pos)
{
    uint32_t size;
    uint8_t *b = load_element(m, pos, ID_CHAPTERS, MAX_HEADER_ELEMENT, &size);
    if (!b)
        return;
    const uint8_t *p = b, *end = b + size;
    Elem ed, chosen = { 0 }, e;
    while (next_elem(&p, end, &ed)) {
        if (ed.id != ID_EDITIONENTRY)
            continue;
        bool is_default = false;
        const uint8_t *q = ed.data, *qend = q + ed.size;
        while (next_elem(&q, qend, &e))
            if (e.id == ID_EDITIONFLAGDEFAULT && e_uint(&e))
                is_default = true;
        if (!chosen.data || is_default)
            chosen = ed;
        if (is_default)
            break;
    }
    m->chapter_count = 0;
    const uint8_t *q = chosen.data, *qend = chosen.data ? chosen.data + chosen.size : NULL;
    bool ordered = false;
    while (q && next_elem(&q, qend, &e))
        if (e.id == ID_EDITIONFLAGORDERED && e_uint(&e))
            ordered = true;
    q = ordered ? NULL : chosen.data;
    Elem atom;
    while (q && next_elem(&q, qend, &atom)) {
        if (atom.id != ID_CHAPTERATOM)
            continue;
        int64_t start = -1;
        bool shown = true;
        const uint8_t *r = atom.data, *rend = r + atom.size;
        while (next_elem(&r, rend, &e)) {
            if (e.id == ID_CHAPTERTIMESTART && e.size <= 8)
                start = (int64_t)(e_uint(&e) / 100);
            else if ((e.id == ID_CHAPTERFLAGHIDDEN && e_uint(&e)) || (e.id == ID_CHAPTERFLAGENABLED && !e_uint(&e)))
                shown = false;
        }
        if (start < 0 || !shown || m->chapter_count == MKV_MAX_CHAPTERS)
            continue;
        int i = m->chapter_count++; // in order
        while (i > 0 && m->chapter[i - 1] > start) {
            m->chapter[i] = m->chapter[i - 1];
            i--;
        }
        m->chapter[i] = start;
    }
    rt_free(b);
}

int mkv_chapters(const MkvFile *m, int64_t *out, int cap)
{
    int n = 0;
    for (int i = 0; i < m->chapter_count && n < cap; i++)
        if (!n || m->chapter[i] != out[n - 1])
            out[n++] = m->chapter[i];
    return n;
}

typedef struct TrackInfo {
    uint64_t number, type;
    bool enabled, is_default, forced;
    char codec_id[48];
    char lang[16], name[96];
    bool bcp47; // lang is LanguageBCP47's, which wins over Language
    const uint8_t *priv;
    uint32_t priv_size;
    uint64_t default_duration, codec_delay; // ns
    uint32_t width, height;
    uint64_t crop[4]; // PixelCrop: left, top, right, bottom
    uint64_t display[2], display_unit; // DisplayWidth, DisplayHeight (0: not given), DisplayUnit
    uint16_t matrix, transfer, primaries;
    bool full_range;
    uint32_t max_cll;     // HDR: MaxCLL (cd/m2)
    double mastering_max; // and the mastering display's LuminanceMax (cd/m2)
    double roll; // degrees, counterclockwise
    double rate;
    uint64_t channels, bit_depth;
    bool encrypted, compressed; // compressed: other than by header stripping or zlib
    bool zlib, zlib_private;    // zlib: the frames, CodecPrivate
    const uint8_t *strip;
    uint32_t strip_size;
} TrackInfo;

static void parse_encodings(TrackInfo *t, const Elem *encodings)
{
    const uint8_t *p = encodings->data, *end = p + encodings->size;
    Elem enc, e, c;
    while (next_elem(&p, end, &enc)) {
        if (enc.id != ID_CONTENTENCODING)
            continue;
        uint64_t type = 0, algo = 0, scope = 1;
        const uint8_t *settings = NULL;
        size_t settings_size = 0;
        const uint8_t *q = enc.data, *qend = q + enc.size;
        while (next_elem(&q, qend, &e)) {
            if (e.id == ID_CONTENTENCODINGTYPE) {
                type = e_uint(&e);
            } else if (e.id == ID_CONTENTENCODINGSCOPE) {
                scope = e_uint(&e);
            } else if (e.id == ID_CONTENTENCRYPTION) {
                t->encrypted = true;
            } else if (e.id == ID_CONTENTCOMPRESSION) {
                const uint8_t *r = e.data, *rend = r + e.size;
                while (next_elem(&r, rend, &c)) {
                    if (c.id == ID_CONTENTCOMPALGO)
                        algo = e_uint(&c);
                    else if (c.id == ID_CONTENTCOMPSETTINGS)
                        settings = c.data, settings_size = c.size;
                }
            }
        }
        if (type != 0)
            t->encrypted = true;
        else if (algo == 3 && !t->strip)
            t->strip = settings, t->strip_size = (uint32_t)settings_size;
        else if (algo == 0 && !t->zlib && !t->zlib_private) // zlib: the frames, or CodecPrivate, or both
            t->zlib = (scope & 1) != 0, t->zlib_private = (scope & 2) != 0;
        else
            t->compressed = true;
    }
}

static void copy_string(char *dst, size_t cap, const Elem *e)
{
    size_t n = RT_MIN(e->size, cap - 1);
    memcpy(dst, e->data, n);
    dst[n] = 0;
}

static void parse_track(const Elem *entry, TrackInfo *t)
{
    memset(t, 0, sizeof(*t));
    t->enabled = t->is_default = true;
    rt_strcpy(t->lang, sizeof(t->lang), "eng"); // Language's default
    t->rate = 8000;
    t->channels = 1;
    const uint8_t *p = entry->data, *end = p + entry->size;
    Elem e, v, c;
    while (next_elem(&p, end, &e)) {
        switch (e.id) {
        case ID_TRACKNUMBER: t->number = e_uint(&e); break;
        case ID_TRACKTYPE: t->type = e_uint(&e); break;
        case ID_FLAGENABLED: t->enabled = e_uint(&e) != 0; break;
        case ID_FLAGDEFAULT: t->is_default = e_uint(&e) != 0; break;
        case ID_FLAGFORCED: t->forced = e_uint(&e) != 0; break;
        case ID_NAME: copy_string(t->name, sizeof(t->name), &e); break;
        case ID_LANGUAGE:
            if (!t->bcp47)
                copy_string(t->lang, sizeof(t->lang), &e);
            break;
        case ID_LANGUAGEBCP47:
            copy_string(t->lang, sizeof(t->lang), &e);
            t->bcp47 = true;
            break;
        case ID_DEFAULTDURATION: t->default_duration = e_uint(&e); break;
        case ID_CODECDELAY: t->codec_delay = e_uint(&e); break;
        case ID_CODECPRIVATE:
            t->priv = e.data;
            t->priv_size = (uint32_t)e.size;
            break;
        case ID_CODECID: {
            size_t n = RT_MIN(e.size, sizeof(t->codec_id) - 1);
            memcpy(t->codec_id, e.data, n);
            t->codec_id[n] = 0;
        } break;
        case ID_CONTENTENCODINGS: parse_encodings(t, &e); break;
        case ID_VIDEO: {
            const uint8_t *q = e.data, *qend = q + e.size;
            while (next_elem(&q, qend, &v)) {
                if (v.id == ID_PIXELWIDTH) {
                    t->width = (uint32_t)e_uint(&v);
                } else if (v.id == ID_PIXELHEIGHT) {
                    t->height = (uint32_t)e_uint(&v);
                } else if (v.id == ID_PIXELCROPLEFT || v.id == ID_PIXELCROPTOP || v.id == ID_PIXELCROPRIGHT
                           || v.id == ID_PIXELCROPBOTTOM) {
                    t->crop[v.id == ID_PIXELCROPLEFT ? 0 : v.id == ID_PIXELCROPTOP ? 1 : v.id == ID_PIXELCROPRIGHT ? 2 : 3] =
                        e_uint(&v);
                } else if (v.id == ID_DISPLAYWIDTH || v.id == ID_DISPLAYHEIGHT) {
                    t->display[v.id == ID_DISPLAYHEIGHT] = e_uint(&v);
                } else if (v.id == ID_DISPLAYUNIT) {
                    t->display_unit = e_uint(&v);
                } else if (v.id == ID_COLOUR || v.id == ID_PROJECTION) {
                    const uint8_t *r = v.data, *rend = r + v.size;
                    while (next_elem(&r, rend, &c)) {
                        if (c.id == ID_MATRIXCOEFFICIENTS)
                            t->matrix = (uint16_t)e_uint(&c);
                        else if (c.id == ID_TRANSFERCHARACTERISTICS)
                            t->transfer = (uint16_t)e_uint(&c);
                        else if (c.id == ID_PRIMARIES)
                            t->primaries = (uint16_t)e_uint(&c);
                        else if (c.id == ID_RANGE)
                            t->full_range = e_uint(&c) == 2;
                        else if (c.id == ID_MAXCLL)
                            t->max_cll = (uint32_t)e_uint(&c);
                        else if (c.id == ID_MASTERINGMETADATA) {
                            const uint8_t *mr = c.data, *mend = mr + c.size;
                            Elem mm;
                            while (next_elem(&mr, mend, &mm))
                                if (mm.id == ID_LUMINANCEMAX)
                                    t->mastering_max = e_float(&mm);
                        }
                        else if (c.id == ID_PROJECTIONPOSEROLL)
                            t->roll = e_float(&c);
                    }
                }
            }
        } break;
        case ID_AUDIO: {
            const uint8_t *q = e.data, *qend = q + e.size;
            while (next_elem(&q, qend, &v)) {
                if (v.id == ID_SAMPLINGFREQUENCY)
                    t->rate = e_float(&v);
                else if (v.id == ID_CHANNELS)
                    t->channels = e_uint(&v);
                else if (v.id == ID_BITDEPTH)
                    t->bit_depth = e_uint(&v);
            }
        } break;
        }
    }
}

// An AudioSpecificConfig for the old A_AAC/MPEG2/LC-style codec IDs, which
// come without one.
static uint32_t make_asc(const TrackInfo *t, uint8_t *asc)
{
    static const uint32_t rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                        22050, 16000, 12000, 11025, 8000, 7350 };
    const char *id = t->codec_id;
    int type = 2; // LC
    for (const char *s = id; *s; s++) {
        if (starts_with(s, "/MAIN"))
            type = 1;
        else if (starts_with(s, "/SSR"))
            type = 3;
        else if (starts_with(s, "/LTP"))
            type = 4;
    }
    uint32_t rate = (uint32_t)(t->rate + 0.5);
    int index = 15;
    for (int i = 0; i < 13; i++)
        if (rates[i] == rate)
            index = i;
    int channels = t->channels >= 1 && t->channels <= 6 ? (int)t->channels : t->channels == 8 ? 7 : 0;
    uint64_t bits = (uint64_t)type << 4 | (uint64_t)index;
    int n = 9;
    if (index == 15) {
        bits = bits << 24 | rate;
        n += 24;
    }
    bits = bits << 7 | (uint64_t)channels << 3; // and frameLengthFlag, dependsOnCoreCoder, extensionFlag: 0
    n += 7;
    uint32_t bytes = (uint32_t)(n + 7) / 8;
    bits <<= bytes * 8 - (uint32_t)n;
    for (uint32_t i = 0; i < bytes; i++)
        asc[i] = (uint8_t)(bits >> (8 * (bytes - 1 - i)));
    return bytes;
}

// A_PCM/INT/LIT, A_PCM/INT/BIG, A_PCM/FLOAT/IEEE (little-endian); 8-bit
// samples are unsigned in the little-endian ID, as WAV's, and signed in the
// other. A_MS/ACM holds a WAVEFORMATEX, which may say the same.
static bool pcm_track(const TrackInfo *ti, PcmFormat *f)
{
    const char *id = ti->codec_id;
    if (streq(id, "A_MS/ACM"))
        return pcm_from_wave(ti->priv, ti->priv_size, false, f);
    bool big = streq(id, "A_PCM/INT/BIG"), lit = streq(id, "A_PCM/INT/LIT"), flt = streq(id, "A_PCM/FLOAT/IEEE");
    uint64_t bits = ti->bit_depth ? ti->bit_depth : flt ? 32 : 16, bytes = (bits + 7) / 8;
    if ((!big && !lit && !flt) || bytes > 8 || (flt && bits != 32 && bits != 64) || !ti->channels
        || ti->channels > PCM_MAX_CHANNELS || ti->rate < 1)
        return false;
    memset(f, 0, sizeof(*f));
    f->kind = flt ? PCM_FLOAT : lit && bytes == 1 ? PCM_UINT : PCM_INT;
    f->bytes = (uint8_t)bytes;
    f->bits = (uint8_t)bits;
    f->big_endian = big;
    f->channels = (uint8_t)ti->channels;
    f->rate = (uint32_t)(ti->rate + 0.5);
    pcm_finish(f);
    return true;
}

// Our codec code and configuration for the track's CodecID.
static void map_codec(MkvFile *m, const TrackInfo *ti, DemuxTrack *t)
{
    const char *id = ti->codec_id;
    uint32_t codec = 0;
    if (streq(id, "V_MPEG4/ISO/AVC"))
        codec = DEMUX_H264;
    else if (streq(id, "V_MPEGH/ISO/HEVC"))
        codec = DEMUX_HEVC;
    else if (streq(id, "V_VP8"))
        codec = DEMUX_VP8;
    else if (streq(id, "V_VP9"))
        codec = DEMUX_VP9;
    else if (streq(id, "V_AV1"))
        codec = DEMUX_AV1;
    else if (streq(id, "A_AAC") || starts_with(id, "A_AAC/"))
        codec = DEMUX_AAC;
    else if (streq(id, "A_MPEG/L3"))
        codec = DEMUX_MP3;
    else if (streq(id, "A_OPUS"))
        codec = DEMUX_OPUS;
    else if (streq(id, "A_VORBIS"))
        codec = DEMUX_VORBIS;
    else if (streq(id, "A_FLAC"))
        codec = DEMUX_FLAC;
    else if (streq(id, "A_AC3") || streq(id, "A_EAC3"))
        codec = DEMUX_AC3;
    else if (streq(id, "A_DTS") || starts_with(id, "A_DTS/"))
        codec = DEMUX_DTS;
    else if (streq(id, "V_MPEG2") || streq(id, "V_MPEG1"))
        codec = DEMUX_MPEG2V;
    else if (streq(id, "V_MPEG4/ISO/ASP") || streq(id, "V_MPEG4/ISO/SP") || streq(id, "V_MPEG4/ISO/AP"))
        codec = DEMUX_MPEG4V;
    else if (streq(id, "V_MJPEG"))
        codec = DEMUX_MJPEG;
    else if (streq(id, "V_PRORES")) // (frames without frame_size and 'icpf'; the private data: the QuickTime fourcc)
        codec = DEMUX_PRORES;
    else if (streq(id, "S_TEXT/UTF8"))
        codec = DEMUX_SRT;
    else if (streq(id, "S_TEXT/ASS") || streq(id, "S_TEXT/SSA") || streq(id, "S_ASS") || streq(id, "S_SSA"))
        codec = DEMUX_ASS;
    else if (streq(id, "S_TEXT/WEBVTT"))
        codec = DEMUX_VTT;
    else if (streq(id, "S_VOBSUB"))
        codec = DEMUX_VOBSUB;
    else if (streq(id, "S_HDMV/PGS"))
        codec = DEMUX_PGS;
    PcmFormat pcm;
    if (ti->type == 2 && pcm_track(ti, &pcm))
        codec = DEMUX_PCM;
    uint32_t vfw_skip = 0;
    if (streq(id, "V_MS/VFW/FOURCC") && ti->priv_size >= 40) { // a BITMAPINFOHEADER, the codec's data after it
        const uint8_t *c = ti->priv + 16;
        static const char mpeg4[][5] = { "DIVX", "DX50", "XVID", "FMP4", "MP4V", "M4S2", "MP4S", "3IV2", "XVIX", "DXGM" };
        char up[4]; // MPEG-4 Part 2's fourccs come in either case
        for (int i = 0; i < 4; i++)
            up[i] = c[i] >= 'a' && c[i] <= 'z' ? (char)(c[i] - 32) : (char)c[i];
        if (!memcmp(c, "WMV3", 4))
            codec = DEMUX_WMV3;
        else if (!memcmp(c, "WVC1", 4) || !memcmp(c, "WMVA", 4))
            codec = DEMUX_WVC1;
        else if (!memcmp(c, "WMV1", 4))
            codec = DEMUX_WMV1;
        else if (!memcmp(c, "WMV2", 4))
            codec = DEMUX_WMV2;
        else if (!memcmp(up, "MJPG", 4) || !memcmp(up, "AVRN", 4) || !memcmp(up, "DMB1", 4))
            codec = DEMUX_MJPEG;
        else if (!memcmp(up, "H263", 4) || !memcmp(up, "S263", 4) || !memcmp(up, "U263", 4) || !memcmp(up, "X263", 4))
            codec = DEMUX_H263;
        else if (!memcmp(up, "FLV1", 4))
            codec = DEMUX_FLV1;
        else if (!memcmp(up, "MP43", 4) || !memcmp(up, "DIV3", 4) || !memcmp(up, "DIV4", 4) || !memcmp(up, "MPG3", 4))
            codec = DEMUX_MP43;
        else if (!memcmp(up, "MP42", 4) || !memcmp(up, "DIV2", 4))
            codec = DEMUX_MP42;
        else if (!memcmp(up, "MPG4", 4) || !memcmp(up, "MP41", 4) || !memcmp(up, "DIV1", 4))
            codec = DEMUX_MPG4;
        else if (!memcmp(up, "DVSD", 4) || !memcmp(up, "DV25", 4) || !memcmp(up, "CDVC", 4)
                 || !memcmp(up, "DV50", 4) || !memcmp(up, "DVH1", 4))
            codec = DEMUX_DV;
        else if (!memcmp(up, "AVDN", 4) || !memcmp(up, "AVDH", 4))
            codec = DEMUX_VC3;
        else if (!memcmp(up, "APCO", 4) || !memcmp(up, "APCS", 4) || !memcmp(up, "APCN", 4) || !memcmp(up, "APCH", 4)
                 || !memcmp(up, "AP4H", 4) || !memcmp(up, "AP4X", 4))
            codec = DEMUX_PRORES;
        for (size_t i = 0; i < RT_COUNTOF(mpeg4); i++)
            if (!memcmp(up, mpeg4[i], 4))
                codec = DEMUX_MPEG4V;
        if (codec)
            vfw_skip = 40;
    }
    rt_snprintf(t->codec_name, sizeof(t->codec_name), "%s%s", id,
                ti->encrypted ? " (encrypted)" : ti->compressed ? " (compressed)" : "");
    if (ti->encrypted || ti->compressed)
        codec = 0;

    uint8_t asc[8], *unz = NULL;
    const uint8_t *config = ti->priv + vfw_skip;
    uint32_t config_size = ti->priv_size - vfw_skip;
    size_t unz_cap = 0, unz_len = 0;
    if (ti->zlib_private && config_size) {
        if (inflate_data(config, config_size, true, &unz, &unz_cap, &unz_len, 16u << 20))
            config = unz, config_size = (uint32_t)unz_len;
        else
            codec = 0;
    }
    if (codec == DEMUX_AAC && !config_size) { // (an ID's /SBR is found in the stream, as implicit HE-AAC is)
        config_size = make_asc(ti, asc);
        config = asc;
    }
    if (codec == DEMUX_PCM) {
        config_size = sizeof(pcm);
        config = (const uint8_t *)&pcm;
    }
    if (config_size && (m->config = rt_alloc(config_size))) {
        memcpy(m->config, config, config_size);
        m->config_size = config_size;
        t->config = m->config;
        t->config_size = config_size;
    }
    rt_free(unz);
    m->zlib = ti->zlib;
    if (codec && codec != DEMUX_MP3 && codec != DEMUX_AC3 && codec != DEMUX_DTS && codec != DEMUX_VP8 && codec != DEMUX_VP9 && codec != DEMUX_AV1 &&
        codec != DEMUX_MPEG2V && codec != DEMUX_MPEG4V && codec != DEMUX_SRT && codec != DEMUX_ASS && codec != DEMUX_VTT &&
        codec != DEMUX_VOBSUB && codec != DEMUX_PGS && codec != DEMUX_WMV1 && codec != DEMUX_MJPEG && codec != DEMUX_H263 &&
        codec != DEMUX_FLV1 && codec != DEMUX_MP43 && codec != DEMUX_MP42 && codec != DEMUX_MPG4 && codec != DEMUX_DV &&
        codec != DEMUX_VC3 && codec != DEMUX_PRORES && !t->config)
        codec = 0; // the decoder needs its configuration
    t->codec = codec;

    m->delay = (int64_t)(ti->codec_delay / 100);
    if (codec == DEMUX_OPUS && !ti->codec_delay && t->config_size >= 12) // no CodecDelay: OpusHead's pre-skip
        m->delay = rt_muldiv64(t->config[10] | t->config[11] << 8, HNS_PER_SEC, 48000);
    m->default_duration = (int64_t)(ti->default_duration / 100);
    if (ti->strip_size && (m->strip = rt_alloc(ti->strip_size))) {
        memcpy(m->strip, ti->strip, ti->strip_size);
        m->strip_size = ti->strip_size;
    }

    t->frame_duration = m->default_duration;
    t->width = (uint16_t)RT_MIN(ti->width, 65535u);
    t->height = (uint16_t)RT_MIN(ti->height, 65535u);
    // PixelCrop: pixels of the PixelWidth x PixelHeight picture not to show at each edge
    if ((ti->crop[0] | ti->crop[1] | ti->crop[2] | ti->crop[3]) < 65536)
        for (int i = 0; i < 4; i++)
            t->aperture.pixel_crop[i] = (uint16_t)ti->crop[i];
    t->aperture.width = t->width;
    t->aperture.height = t->height;
    // DisplayWidth and DisplayHeight: the shape of the part shown, in pixels, centimetres, inches or as a ratio (but
    // not DisplayUnit 4, unknown); left out, the bitstream's (their default is the pixels' own count)
    if (ti->display_unit <= 3 && ti->display[0] && ti->display[1] && (ti->display[0] | ti->display[1]) <= 0xFFFFFFFFu) {
        t->aperture.display[0] = (uint32_t)ti->display[0];
        t->aperture.display[1] = (uint32_t)ti->display[1];
    }
    int roll = (int)(ti->roll < 0 ? ti->roll - 0.5 : ti->roll + 0.5);
    t->rotation = (uint16_t)((((360 - roll) % 360 + 360) % 360 + 45) / 90 % 4 * 90);
    t->colr_matrix = ti->matrix;
    t->colr_transfer = ti->transfer;
    t->colr_primaries = ti->primaries;
    double peak = ti->max_cll ? (double)ti->max_cll : ti->mastering_max;
    t->hdr_peak = (uint16_t)(peak > 0 && peak <= 10000 ? peak + 0.5 : 0);
    t->colr_full_range = ti->full_range;
    t->sample_rate = (uint32_t)(ti->rate + 0.5);
    t->channels = (int)RT_MIN(ti->channels, 255u);
}

// The list's entry for a track: map_codec's codec, without keeping anything.
static void list_track(const TrackInfo *ti, DemuxTrackInfo *out)
{
    MkvFile scratch = { 0 };
    DemuxTrack t = { 0 };
    map_codec(&scratch, ti, &t);
    rt_free(scratch.config);
    rt_free(scratch.strip);
    out->codec = t.codec;
    rt_strcpy(out->codec_name, sizeof(out->codec_name), t.codec_name);
    rt_strcpy(out->lang, sizeof(out->lang), ti->lang);
    rt_strcpy(out->name, sizeof(out->name), ti->name);
    out->is_default = ti->is_default;
    out->forced = ti->forced;
    out->channels = ti->type == 2 ? (int)RT_MIN(ti->channels, 255u) : 0;
    out->sample_rate = ti->type == 2 ? (uint32_t)(ti->rate + 0.5) : 0;
}

// Every track of the kind, in the file's order; then the one asked for, or by
// default the first enabled default one, else the first enabled one, else
// the first.
static const char *choose_track(MkvFile *m, uint64_t pos, int index, DemuxTrack *t)
{
    uint32_t size;
    uint8_t *b = load_element(m, pos, ID_TRACKS, MAX_HEADER_ELEMENT, &size);
    if (!b)
        return "damaged track list";
    uint64_t want = m->kind == DEMUX_VIDEO ? 1 : m->kind == DEMUX_AUDIO ? 2 : 0x11;
    TrackInfo best = { 0 }, ti;
    int best_score = -1, best_index = -1, n = 0;
    DemuxTrackInfo list[DEMUX_MAX_TRACKS];
    const uint8_t *p = b, *end = b + size;
    Elem e;
    while (next_elem(&p, end, &e)) {
        if (e.id != ID_TRACKENTRY)
            continue;
        parse_track(&e, &ti);
        if (ti.type != want || !ti.number || n == DEMUX_MAX_TRACKS)
            continue;
        memset(&list[n], 0, sizeof(list[n]));
        list_track(&ti, &list[n]);
        int score = ti.enabled * 2 + ti.is_default;
        if (index >= 0 ? n == index : score > best_score) {
            best = ti;
            best_score = score;
            best_index = n;
        }
        n++;
    }
    if (best_index < 0) {
        rt_free(b);
        return index >= 0 && n ? "no such track"
             : m->kind == DEMUX_VIDEO ? "no video track" : m->kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track";
    }
    m->track = best.number;
    map_codec(m, &best, t); // before b goes: best's CodecPrivate is in it
    rt_free(b);
    memcpy(t->list, list, (size_t)n * sizeof(list[0]));
    t->count = n;
    t->index = best_index;
    return NULL;
}

// The end of our track's last Block, from the last Cluster: for files
// without a Duration (live recordings).
static int64_t last_timestamp(MkvFile *m)
{
    uint64_t end = m->seg_end, at = 0, c;
    int64_t cts;
    for (int k = 0; k < 64 && !at && end > m->first_cluster; k++) {
        uint64_t from = end - m->first_cluster > (1u << 20) ? end - (1u << 20) : m->first_cluster;
        for (uint64_t p = from; find_cluster(m, p, RT_MIN(end + 3, m->seg_end), &c, &cts); p = c + 1)
            at = c;
        end = from;
    }
    if (!at)
        return 0;
    int64_t last = 0, prev = 0, frame = 0; // frame: without durations, frames last until the next one
    int prev_count = 0;
    uint32_t resyncs = m->resyncs;
    rewind_to(m, at);
    while (next_block(m)) {
        int64_t duration = m->block_duration ? m->block_duration : m->default_duration * m->lace_count;
        if (prev_count && m->block_pts > prev)
            frame = (m->block_pts - prev) / prev_count;
        prev = m->block_pts;
        prev_count = m->lace_count;
        last = RT_MAX(last, m->block_pts + (duration ? duration : frame * m->lace_count));
    }
    m->resyncs = resyncs;
    return last;
}

// The usual spacing of the first frames, for video without a DefaultDuration:
// the mean of the gaps near the median one (timestamps are rounded).
static int64_t guess_frame_duration(MkvFile *m)
{
    int64_t pts[33];
    int n = 0;
    DemuxPacket p;
    rewind_to(m, m->first_cluster);
    while (n < 33 && mkv_read(m, &p))
        if (p.pts != DEMUX_NO_PTS)
            pts[n++] = p.pts;
    for (int i = 1; i < n; i++) // in presentation order
        for (int j = i; j > 0 && pts[j - 1] > pts[j]; j--) {
            int64_t x = pts[j];
            pts[j] = pts[j - 1];
            pts[j - 1] = x;
        }
    int gaps = 0;
    for (int i = 1; i < n; i++)
        if (pts[i] > pts[i - 1])
            pts[gaps++] = pts[i] - pts[i - 1];
    for (int i = 1; i < gaps; i++)
        for (int j = i; j > 0 && pts[j - 1] > pts[j]; j--) {
            int64_t x = pts[j];
            pts[j] = pts[j - 1];
            pts[j - 1] = x;
        }
    if (!gaps)
        return 0;
    int64_t median = pts[gaps / 2], sum = 0;
    int count = 0;
    for (int i = 0; i < gaps; i++) {
        if (pts[i] * 4 >= median * 3 && pts[i] * 4 <= median * 5) {
            sum += pts[i];
            count++;
        }
    }
    return sum / count;
}

static const char *open_segment(MkvFile *m, int index, DemuxTrack *t)
{
    uint32_t size32;
    uint8_t *h = load_element(m, 0, ID_EBML, 4096, &size32);
    if (!h)
        return "damaged EBML header";
    const uint8_t *p = h, *end = h + size32;
    Elem e;
    while (next_elem(&p, end, &e)) {
        if (e.id == ID_DOCTYPE) {
            size_t n = RT_MIN(e.size, sizeof(m->doctype) - 1);
            memcpy(m->doctype, e.data, n);
            m->doctype[n] = 0;
        }
    }
    rt_free(h);
    if (!streq(m->doctype, "matroska") && !streq(m->doctype, "webm"))
        return "an EBML file, but not Matroska or WebM";

    // The Segment, after anything else at the top level
    uint32_t id;
    uint64_t size, pos = 0;
    int len;
    for (int i = 0;; i++) {
        if (i > 64 || !header_at(m, pos, &id, &size, &len))
            return "no Matroska segment";
        if (id == ID_SEGMENT)
            break;
        if (size == UNKNOWN_SIZE)
            return "no Matroska segment";
        pos += len + size;
    }
    m->seg_data = pos + len;
    m->seg_end = size == UNKNOWN_SIZE || size > m->size - m->seg_data ? m->size : m->seg_data + size;

    // Its top-level elements up to the first Cluster
    Layout l = { 0 };
    pos = m->seg_data;
    while (pos < m->seg_end && header_at(m, pos, &id, &size, &len)) {
        if (id == ID_CLUSTER) {
            m->first_cluster = pos;
            break;
        }
        if (id == ID_SEEKHEAD)
            parse_seekhead(m, pos, &l);
        else if (id == ID_INFO)
            l.info = pos;
        else if (id == ID_TRACKS)
            l.tracks = pos;
        else if (id == ID_CUES)
            l.cues = pos;
        else if (id == ID_CHAPTERS)
            l.chapters = pos;
        if (size == UNKNOWN_SIZE || size > m->seg_end - pos - len)
            break;
        pos += len + size;
    }
    if (l.seekhead2)
        parse_seekhead(m, l.seekhead2, &l);
    int64_t ts;
    if (!m->first_cluster && !find_cluster(m, pos, m->seg_end, &m->first_cluster, &ts))
        return "no media data";
    double duration = 0;
    if (l.info)
        parse_info(m, l.info, &duration);
    if (!l.tracks)
        return "no track list";
    m->cues_pos = l.cues;
    if (l.chapters)
        parse_chapters(m, l.chapters);
    const char *why = choose_track(m, l.tracks, index, t);
    if (why)
        return why;

    t->duration = duration > 0 ? (int64_t)(duration * (double)m->scale / 100.0) : 0;
    if (t->codec && !t->duration)
        t->duration = last_timestamp(m);
    if (t->codec && m->kind == DEMUX_VIDEO && !t->frame_duration)
        t->frame_duration = guess_frame_duration(m);
    rewind_to(m, m->first_cluster);
    m->discontinuity = false;
    m->resyncs = 0;
    return NULL;
}

int mkv_open(MkvFile **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    memset(t, 0, sizeof(*t));
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    static const uint8_t magic[4] = { 0x1A, 0x45, 0xDF, 0xA3 };
    uint8_t head[4];
    if (!read_at(f, 0, head, 4) || memcmp(head, magic, 4)) {
        CloseHandle(f);
        return 0;
    }
    MkvFile *m = rt_alloc(sizeof(*m));
    if (!m) {
        CloseHandle(f);
        return -1;
    }
    m->file = f;
    LARGE_INTEGER size;
    GetFileSizeEx(f, &size);
    m->size = (uint64_t)size.QuadPart;
    m->buf = rt_alloc(BUF_SIZE);
    m->kind = kind;
    m->scale = 1000000;
    const char *why = m->buf ? open_segment(m, index, t) : "out of memory";
    if (why) {
        rt_strcpy(err, errcap, why);
        mkv_close(m);
        memset(t, 0, sizeof(*t));
        return -1;
    }
    *out = m;
    return 1;
}

void mkv_close(MkvFile *m)
{
    if (!m)
        return;
    if (m->file)
        CloseHandle(m->file);
    rt_free(m->buf);
    rt_free(m->cues);
    rt_free(m->config);
    rt_free(m->strip);
    rt_free(m->unz);
    rt_free(m->block);
    rt_free(m->frame);
    rt_free(m);
}

const char *mkv_doctype(const MkvFile *m)
{
    return m->doctype;
}
