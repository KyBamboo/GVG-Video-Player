// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mxf.c - MXF files. See mxf.h.
//
// An MXF file is KLV items one after another (ST 336: a 16-byte key, a BER length, the value), in partitions: a
// header partition (its pack, then the header metadata), body partitions with essence and index tables, a footer.
// Up to 64 KiB of run-in may come first (ST 377-1 6.6): the file starts where the first partition pack's key does,
// and offsets count from there. A partition pack (key 06 0E 2B 34 02 05 01 vv 0D 01 02 01 01 kk ss 00, kk 02 header,
// 03 body, 04 footer; ss its status, 1 and 2 incomplete) says where the footer is and how many bytes of header
// metadata follow it, counted from the primer pack.
//
// Header metadata: the primer pack (each local tag's UL), then local sets (key 06 0E 2B 34 02 53 01 vv 0D 01 01 01
// 01 01 yy 00, yy the set's kind) of items, each a 2-byte local tag, a 2-byte length and the value. Sets refer to each
// other by their InstanceID. What matters here: the source packages that describe essence in the file (a file
// descriptor; the EssenceContainerData sets link them), their timeline tracks (TrackID, EditRate, and TrackNumber,
// which is the last four bytes of the keys of the track's essence elements), each track's sequence (whose data
// definition says picture, sound or data), and the descriptors: one, or a MultipleDescriptor of one for each track,
// linked by LinkedTrackID, with the picture's compression and size or the sound's rate, channels and bits. When the
// header partition says it's incomplete, the footer's copy (complete once the file is written) is read instead.
// Tags are looked up through the primer, so dynamic tags work; ULs are matched without their version byte.
//
// Essence (ST 379-1's generic container): elements with keys 06 0E 2B 34 01 02 01 vv 0D 01 03 01, then the item type
// (05, 06 the D-10 and SDTI-CP picture and sound; 15 picture, 16 sound, 17 data, 18 compound: DV), element count,
// element type and number. Frame-wrapped elements hold an edit unit each; clip-wrapped ones the whole track; custom
// wrapping something between (a GOP, two seconds). The essence of the chosen track is indexed by walking every KLV
// from the start (index table segments aren't needed for that, and many files lack them or have them wrong): DV is
// cut into its DIF frames whatever the wrapping; sound into pieces of about 40 ms; MPEG and H.264 pictures that come
// more than one to an element are cut where their start codes say a picture begins.
//
// What each holds: DV (ST 383; DIF frames, their sound read as DV sound tracks, one for each DIF channel's pair);
// D-10 (ST 386: MPEG-2 4:2:2 I frames; sound as ST 331's eight-channel AES3 element, made PCM as it's read); MPEG-2
// and MPEG-4 Part 2 (ST 381-1) and H.264 (ST 381-3, start codes, made into lengths with an avcC from the stream's
// own parameter sets), told apart by the descriptor's compression label, the essence container label, or the stream;
// sound (ST 382: Broadcast Wave and AES3 elements are both packed little-endian PCM, as many bytes a sample as the
// bits need; A-law). Pictures are in decode order and carry no times (as AVI's), but for MPEG-4 Part 2, whose decoder
// orders them itself.
#include "mxf.h"
#include "dv.h"
#include "pcm.h"

#define MAX_HEADER (32u << 20) // header metadata read
#define MAX_UNIT (64u << 20)
#define WIN 65536

// ---------------------------------------------------------------------------
// Keys and KLV

static bool ul_is(const uint8_t *k, const char *head7, const char *mid, int mid_len)
{
    return !memcmp(k, head7, 7) && !memcmp(k + 8, mid, (size_t)mid_len); // (byte 7, the version, ignored)
}

static bool is_partition(const uint8_t *k) // kk 02-04
{
    return ul_is(k, "\x06\x0e\x2b\x34\x02\x05\x01", "\x0d\x01\x02\x01\x01", 5) && k[13] >= 2 && k[13] <= 4;
}

static bool is_primer(const uint8_t *k)
{
    return ul_is(k, "\x06\x0e\x2b\x34\x02\x05\x01", "\x0d\x01\x02\x01\x01\x05\x01", 7);
}

static bool is_set(const uint8_t *k)
{
    return ul_is(k, "\x06\x0e\x2b\x34\x02\x53\x01", "\x0d\x01\x01\x01\x01\x01", 6);
}

// (bytes 5 and 6, the registry and structure, aren't looked at; Avid's own keys have 0E 04 for 0D 01)
static bool is_element(const uint8_t *k)
{
    return !memcmp(k, "\x06\x0e\x2b\x34\x01", 5) &&
           (!memcmp(k + 8, "\x0d\x01\x03\x01", 4) || !memcmp(k + 8, "\x0e\x04\x03\x01", 4));
}

static uint64_t be(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 8 | p[i];
    return v;
}

// A BER length at p (n bytes there): the bytes it takes, 0 if it isn't one.
static int ber(const uint8_t *p, int n, uint64_t *len)
{
    if (n < 1)
        return 0;
    if (p[0] < 0x80) {
        *len = p[0];
        return 1;
    }
    int k = p[0] & 0x7f;
    if (!k || k > 8 || k + 1 > n)
        return 0;
    *len = be(p + 1, k);
    return k + 1;
}

// ---------------------------------------------------------------------------
// Header metadata

enum { S_OTHER, S_ESSENCE_DATA, S_SOURCE, S_TRACK, S_SEQUENCE, S_DESC };
enum { D_FILE, D_PICTURE, D_SOUND, D_DATA, D_MULTIPLE };

enum {
    F_NONE, F_ID, F_PACKAGE_ID, F_TRACKS, F_DESCRIPTOR, F_TRACK_ID, F_TRACK_NUMBER, F_SEGMENT, F_EDIT_RATE,
    F_DATA_DEF, F_COMPONENTS, F_SAMPLE_RATE, F_CONTAINER, F_LINKED_TRACK, F_FILE_DESCRIPTORS, F_COMPRESSION,
    F_HEIGHT, F_WIDTH, F_DISPLAY_HEIGHT, F_DISPLAY_WIDTH, F_LAYOUT, F_AUDIO_RATE, F_CHANNELS, F_BITS,
    F_SOUND_COMPRESSION, F_BLOCK_ALIGN, F_LINKED_PACKAGE, F_DISPLAY_Y,
};

// The items read: static local tag, and the element's UL (06 0E 2B 34 01 01 01 vv, then these 8 bytes)
static const struct {
    uint16_t tag;
    uint8_t ul[8];
    uint8_t field;
} items[] = {
    { 0x3c0a, { 0x01, 0x01, 0x15, 0x02 }, F_ID },
    { 0x4401, { 0x01, 0x01, 0x15, 0x10 }, F_PACKAGE_ID },
    { 0x4403, { 0x06, 0x01, 0x01, 0x04, 0x06, 0x05 }, F_TRACKS },
    { 0x4701, { 0x06, 0x01, 0x01, 0x04, 0x02, 0x03 }, F_DESCRIPTOR },
    { 0x4801, { 0x01, 0x07, 0x01, 0x01 }, F_TRACK_ID },
    { 0x4804, { 0x01, 0x04, 0x01, 0x03 }, F_TRACK_NUMBER },
    { 0x4803, { 0x06, 0x01, 0x01, 0x04, 0x02, 0x04 }, F_SEGMENT },
    { 0x4b01, { 0x05, 0x30, 0x04, 0x05 }, F_EDIT_RATE },
    { 0x0201, { 0x04, 0x07, 0x01 }, F_DATA_DEF },
    { 0x1001, { 0x06, 0x01, 0x01, 0x04, 0x06, 0x09 }, F_COMPONENTS },
    { 0x3001, { 0x04, 0x06, 0x01, 0x01 }, F_SAMPLE_RATE },
    { 0x3004, { 0x06, 0x01, 0x01, 0x04, 0x01, 0x02 }, F_CONTAINER },
    { 0x3006, { 0x06, 0x01, 0x01, 0x03, 0x05 }, F_LINKED_TRACK },
    { 0x3f01, { 0x06, 0x01, 0x01, 0x04, 0x06, 0x0b }, F_FILE_DESCRIPTORS },
    { 0x3201, { 0x04, 0x01, 0x06, 0x01 }, F_COMPRESSION },
    { 0x3202, { 0x04, 0x01, 0x05, 0x02, 0x01 }, F_HEIGHT },
    { 0x3203, { 0x04, 0x01, 0x05, 0x02, 0x02 }, F_WIDTH },
    { 0x3208, { 0x04, 0x01, 0x05, 0x01, 0x0b }, F_DISPLAY_HEIGHT },
    { 0x3209, { 0x04, 0x01, 0x05, 0x01, 0x0c }, F_DISPLAY_WIDTH },
    { 0x320b, { 0x04, 0x01, 0x05, 0x01, 0x0e }, F_DISPLAY_Y },
    { 0x320c, { 0x04, 0x01, 0x03, 0x01, 0x04 }, F_LAYOUT },
    { 0x3d03, { 0x04, 0x02, 0x03, 0x01, 0x01, 0x01 }, F_AUDIO_RATE },
    { 0x3d07, { 0x04, 0x02, 0x01, 0x01, 0x04 }, F_CHANNELS },
    { 0x3d01, { 0x04, 0x02, 0x03, 0x03, 0x04 }, F_BITS },
    { 0x3d06, { 0x04, 0x02, 0x04, 0x02 }, F_SOUND_COMPRESSION },
    { 0x3d0a, { 0x04, 0x02, 0x03, 0x02, 0x01 }, F_BLOCK_ALIGN },
    { 0x2701, { 0x06, 0x01, 0x01, 0x06, 0x01 }, F_LINKED_PACKAGE },
};

typedef struct Set {
    uint8_t id[16];
    uint8_t type, desc; // S_*, D_*
    uint32_t refs, nrefs;       // a batch of references (tracks, components, file descriptors) in Mxf's pool
    uint8_t ref[16];            // the descriptor (package), the sequence (track)
    uint8_t umid[32];           // PackageID; EssenceContainerData's LinkedPackageID
    uint32_t track_id, number, linked_track;
    int32_t rate_num, rate_den; // EditRate, SampleRate
    uint8_t ul[16];             // data definition, picture or sound compression
    uint8_t container[16];
    uint32_t width, height, display_w, display_h, layout;
    uint32_t display_y;         // DisplayYOffset, if have_display_y
    bool have_display_y;
    int32_t audio_num, audio_den;
    uint32_t channels, bits, block_align;
    uint8_t headers[128];       // a picture descriptor's item holding the stream's headers (an MPEG-4 VOL), if any
    uint32_t headers_len;
} Set;

typedef struct Track {
    uint32_t number, id;
    DemuxKind kind;  // DEMUX_VIDEO, DEMUX_AUDIO, or DEMUX_SUBTITLE for neither
    const Set *desc; // NULL if none
    int32_t rate_num, rate_den;
    int slot, slots; // tracks sharing a number (Sony's XAVC sound): the track's place among them, and how many
} Track;

typedef struct Unit {
    uint64_t off;
    uint32_t size;
    int8_t key; // 1, 0, or -1 not yet known
    int64_t pts;
} Unit;

typedef struct Elem {
    uint64_t off, size;
    uint8_t type; // the key's element type
} Elem;

struct Mxf {
    HANDLE f;
    uint64_t size, run_in;
    uint8_t *win; // the bytes read last: win_len from win_off
    uint64_t win_off;
    uint32_t win_len;
    // header metadata
    Set *sets;
    uint32_t nsets, sets_cap;
    uint8_t (*pool)[16];
    uint32_t npool, pool_cap;
    uint8_t field_of_tag[65536];
    Track tracks[64];
    int ntracks;
    // the track read
    uint32_t number;
    uint32_t codec;
    bool start_codes, no_pts;
    int64_t frame_duration;
    Unit *units;
    uint32_t count, cap, next;
    bool resync;
    uint8_t *buf, *out;
    uint32_t buf_cap, out_cap;
    uint8_t *config;
    uint32_t config_size;
    uint8_t dif; // DV sound: the DIF channel
    PcmFormat pcm;
    bool aes3;   // D-10 sound: ST 331 eight-channel AES3 elements, made plain PCM in mxf_read
};

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// n bytes at pos (up to WIN), through a window of the file: NULL if the file hasn't that many there.
static const uint8_t *peek(Mxf *m, uint64_t pos, uint32_t n)
{
    if (pos + n > m->size || n > WIN)
        return NULL;
    if (pos < m->win_off || pos + n > m->win_off + m->win_len) {
        uint32_t len = (uint32_t)RT_MIN((uint64_t)WIN, m->size - pos);
        if (!read_at(m->f, pos, m->win, len))
            return NULL;
        m->win_off = pos;
        m->win_len = len;
    }
    return m->win + (pos - m->win_off);
}

// The KLV at pos: its key, where its value starts, and its length (which may run past the file's end). False if
// there isn't one there.
static bool klv_at(Mxf *m, uint64_t pos, uint8_t key[16], uint64_t *val, uint64_t *len)
{
    if (pos + 17 > m->size)
        return false;
    uint32_t n = (uint32_t)RT_MIN((uint64_t)25, m->size - pos);
    const uint8_t *h = peek(m, pos, n);
    if (!h)
        return false;
    memcpy(key, h, 16);
    int b = ber(h + 16, (int)n - 16, len);
    if (!b)
        return false;
    *val = pos + 16 + (uint64_t)b;
    return true;
}

static void tag_fields(Mxf *m, const uint8_t *primer, uint64_t n)
{
    memset(m->field_of_tag, 0, sizeof(m->field_of_tag));
    for (size_t i = 0; i < RT_COUNTOF(items); i++) // static tags, for files whose primer leaves some out
        if (items[i].tag)
            m->field_of_tag[items[i].tag] = items[i].field;
    if (n < 8)
        return;
    uint32_t count = (uint32_t)be(primer, 4), size = (uint32_t)be(primer + 4, 4);
    if (size < 18)
        return;
    for (uint32_t i = 0; i < count && 8 + (uint64_t)(i + 1) * size <= n; i++) {
        const uint8_t *e = primer + 8 + (size_t)i * size, *ul = e + 2;
        uint16_t tag = (uint16_t)be(e, 2);
        uint8_t field = F_NONE;
        if (!memcmp(ul, "\x06\x0e\x2b\x34\x01\x01\x01", 7))
            for (size_t k = 0; k < RT_COUNTOF(items) && !field; k++)
                if (!memcmp(ul + 8, items[k].ul, 8))
                    field = items[k].field;
        m->field_of_tag[tag] = field;
    }
}

static uint32_t add_refs(Mxf *m, const uint8_t *v, uint32_t n, uint32_t *count)
{
    *count = 0;
    if (n < 8)
        return 0;
    uint32_t c = (uint32_t)be(v, 4), size = (uint32_t)be(v + 4, 4);
    if (size != 16 || 8 + (uint64_t)c * 16 > n)
        return 0;
    if (m->npool + c > m->pool_cap) {
        uint32_t cap = RT_MAX(m->pool_cap * 2, m->npool + c + 256);
        void *bigger = rt_realloc(m->pool, (size_t)cap * 16);
        if (!bigger)
            return 0;
        m->pool = bigger;
        m->pool_cap = cap;
    }
    uint32_t at = m->npool;
    memcpy(m->pool[at], v + 8, (size_t)c * 16);
    m->npool += c;
    *count = c;
    return at;
}

static void set_kind(Set *s, uint8_t yy)
{
    switch (yy) {
    case 0x23: s->type = S_ESSENCE_DATA; break;
    case 0x37: s->type = S_SOURCE; break;
    case 0x3b: s->type = S_TRACK; break;
    case 0x0f: s->type = S_SEQUENCE; break;
    case 0x25: s->type = S_DESC; s->desc = D_FILE; break;
    case 0x27: case 0x28: case 0x29: case 0x51: s->type = S_DESC; s->desc = D_PICTURE; break;
    case 0x42: case 0x47: case 0x48: s->type = S_DESC; s->desc = D_SOUND; break;
    case 0x43: case 0x5b: case 0x5c: s->type = S_DESC; s->desc = D_DATA; break;
    case 0x44: s->type = S_DESC; s->desc = D_MULTIPLE; break;
    default: s->type = S_OTHER;
    }
}

static void read_set(Mxf *m, Set *s, const uint8_t *v, uint64_t n)
{
    for (uint64_t q = 0; q + 4 <= n;) {
        uint16_t tag = (uint16_t)be(v + q, 2);
        uint32_t len = (uint32_t)be(v + q + 2, 2);
        const uint8_t *p = v + q + 4;
        q += 4 + (uint64_t)len;
        if (q > n)
            break;
        switch (m->field_of_tag[tag]) {
        case F_ID: if (len == 16) memcpy(s->id, p, 16); break;
        case F_PACKAGE_ID: if (len == 32) memcpy(s->umid, p, 32); break;
        case F_LINKED_PACKAGE: if (len == 32) memcpy(s->umid, p, 32); break;
        case F_TRACKS: case F_COMPONENTS: case F_FILE_DESCRIPTORS: s->refs = add_refs(m, p, len, &s->nrefs); break;
        case F_DESCRIPTOR: case F_SEGMENT: if (len == 16) memcpy(s->ref, p, 16); break;
        case F_TRACK_ID: if (len <= 4) s->track_id = (uint32_t)be(p, (int)len); break;
        case F_TRACK_NUMBER: if (len <= 4) s->number = (uint32_t)be(p, (int)len); break;
        case F_LINKED_TRACK: if (len <= 4) s->linked_track = (uint32_t)be(p, (int)len); break;
        case F_EDIT_RATE: case F_SAMPLE_RATE:
            if (len == 8 && !s->rate_den) {
                s->rate_num = (int32_t)be(p, 4);
                s->rate_den = (int32_t)be(p + 4, 4);
            }
            break;
        case F_AUDIO_RATE:
            if (len == 8) {
                s->audio_num = (int32_t)be(p, 4);
                s->audio_den = (int32_t)be(p + 4, 4);
            }
            break;
        case F_DATA_DEF: case F_COMPRESSION: case F_SOUND_COMPRESSION: if (len == 16) memcpy(s->ul, p, 16); break;
        case F_CONTAINER: if (len == 16) memcpy(s->container, p, 16); break;
        case F_HEIGHT: if (len <= 4) s->height = (uint32_t)be(p, (int)len); break;
        case F_WIDTH: if (len <= 4) s->width = (uint32_t)be(p, (int)len); break;
        case F_DISPLAY_HEIGHT: if (len <= 4) s->display_h = (uint32_t)be(p, (int)len); break;
        case F_DISPLAY_WIDTH: if (len <= 4) s->display_w = (uint32_t)be(p, (int)len); break;
        case F_LAYOUT: if (len <= 4) s->layout = (uint32_t)be(p, (int)len); break;
        case F_DISPLAY_Y:
            if (len <= 4) {
                s->display_y = (uint32_t)be(p, (int)len);
                s->have_display_y = true;
            }
            break;
        case F_CHANNELS: if (len <= 4) s->channels = (uint32_t)be(p, (int)len); break;
        case F_BITS: if (len <= 4) s->bits = (uint32_t)be(p, (int)len); break;
        case F_BLOCK_ALIGN: if (len <= 4) s->block_align = (uint32_t)be(p, (int)len); break;
        default:
            // an item of some maker's own that holds start-coded headers (Sony's proxies: a video object and its
            // layer, which the stream leaves out)
            if (s->type == S_DESC && len >= 8 && len <= sizeof(s->headers) && !p[0] && !p[1] && p[2] == 1 &&
                !s->headers_len) {
                memcpy(s->headers, p, len);
                s->headers_len = len;
            }
            break;
        }
    }
}

// The header metadata at [pos, pos + n): its sets. False if it holds no primer.
static bool read_metadata(Mxf *m, uint64_t pos, uint64_t n)
{
    if (pos >= m->size)
        return false;
    if (!n || n > MAX_HEADER)
        n = MAX_HEADER;
    n = RT_MIN(n, m->size - pos);
    uint8_t *d = rt_alloc((size_t)n + 32);
    if (!d || !read_at(m->f, pos, d, (uint32_t)n)) {
        rt_free(d);
        return false;
    }
    m->nsets = m->npool = 0;
    bool primed = false;
    for (uint64_t q = 0; q + 17 <= n;) {
        const uint8_t *k = d + q;
        uint64_t len;
        int b = ber(k + 16, (int)RT_MIN((uint64_t)9, n - q - 16), &len);
        if (!b)
            break;
        uint64_t v = q + 16 + (uint64_t)b;
        if (v + len > n)
            break;
        if (is_partition(k) && primed) // (header metadata given no byte count: up to the next partition)
            break;
        if (is_primer(k)) {
            tag_fields(m, d + v, len);
            primed = true;
        } else if (primed && is_set(k)) {
            if (m->nsets == m->sets_cap) {
                uint32_t cap = m->sets_cap ? m->sets_cap * 2 : 256;
                Set *bigger = rt_realloc(m->sets, (size_t)cap * sizeof(Set));
                if (!bigger)
                    break;
                m->sets = bigger;
                m->sets_cap = cap;
            }
            Set *s = &m->sets[m->nsets];
            memset(s, 0, sizeof(*s));
            set_kind(s, k[14]);
            if (s->type != S_OTHER) {
                read_set(m, s, d + v, len);
                m->nsets++;
            }
        }
        q = v + len;
    }
    rt_free(d);
    return primed;
}

static const Set *find_set(const Mxf *m, const uint8_t id[16], int type)
{
    for (uint32_t i = 0; i < m->nsets; i++)
        if (m->sets[i].type == type && !memcmp(m->sets[i].id, id, 16))
            return &m->sets[i];
    return NULL;
}

static bool picture_item(uint32_t number)
{
    int item = (int)(number >> 24);
    return item == 0x05 || item == 0x15 || item == 0x18;
}

static bool sound_item(uint32_t number)
{
    int item = (int)(number >> 24);
    return item == 0x06 || item == 0x16;
}

// Track numbers that no essence has (0; one another track has too, as some writers leave a sound track with its
// picture's; or wrong): the element numbers in the file's first KLVs that no track claims, given in order to the
// tracks of the same kind. Tracks still without one are dropped.
static void fix_numbers(Mxf *m)
{
    uint32_t found[64];
    int nf = 0;
    uint8_t key[16];
    uint64_t val, len, pos = m->run_in;
    for (int k = 0; k < 4096 && nf < 64 && klv_at(m, pos, key, &val, &len); k++) {
        if (is_element(key)) {
            uint32_t num = (uint32_t)be(key + 12, 4);
            bool seen = false;
            for (int i = 0; i < nf; i++)
                seen |= found[i] == num;
            if (!seen)
                found[nf++] = num;
        }
        if (val + len > m->size || val + len < val)
            break;
        pos = val + len;
    }
    bool claimed[64] = { false }, ok[RT_COUNTOF(m->tracks)] = { false };
    for (int t = 0; t < m->ntracks; t++)
        for (int i = 0; i < nf && !ok[t]; i++)
            if (found[i] == m->tracks[t].number && !claimed[i])
                ok[t] = claimed[i] = true;
    for (int t = 0; t < m->ntracks; t++)
        for (int i = 0; i < nf && !ok[t]; i++)
            if (!claimed[i] && (m->tracks[t].kind == DEMUX_VIDEO ? picture_item(found[i]) : sound_item(found[i]))) {
                m->tracks[t].number = found[i];
                ok[t] = claimed[i] = true;
            }
    // Left with another track's number, of its kind: Sony's XAVC gives its sound tracks one number, their elements
    // (custom-wrapped, a GOP's time each) taking turns, so the track takes its turn
    for (int t = 0; t < m->ntracks; t++)
        for (int u = 0; u < m->ntracks && !ok[t]; u++)
            if (ok[u] && m->tracks[u].number == m->tracks[t].number && m->tracks[u].kind == m->tracks[t].kind &&
                (m->tracks[t].kind == DEMUX_VIDEO ? picture_item(m->tracks[t].number)
                                                  : sound_item(m->tracks[t].number)))
                ok[t] = true;
    int n = 0;
    for (int t = 0; t < m->ntracks; t++)
        if (ok[t] || (!nf && m->tracks[t].number))
            m->tracks[n++] = m->tracks[t];
    m->ntracks = n;
    for (int t = 0; t < n; t++) {
        m->tracks[t].slot = m->tracks[t].slots = 0;
        for (int u = 0; u < n; u++)
            if (m->tracks[u].number == m->tracks[t].number) {
                m->tracks[t].slot += u < t;
                m->tracks[t].slots++;
            }
    }
}

// The essence tracks: those of source packages with a file descriptor (only the ones EssenceContainerData links,
// if it links any), each with its own descriptor.
static void find_tracks(Mxf *m)
{
    m->ntracks = 0;
    bool any_linked = false;
    for (uint32_t i = 0; i < m->nsets; i++)
        if (m->sets[i].type == S_ESSENCE_DATA)
            for (uint32_t j = 0; j < m->nsets; j++)
                any_linked |= m->sets[j].type == S_SOURCE && !memcmp(m->sets[j].umid, m->sets[i].umid, 32);
    for (uint32_t i = 0; i < m->nsets; i++) {
        const Set *pkg = &m->sets[i];
        if (pkg->type != S_SOURCE)
            continue;
        const Set *desc = find_set(m, pkg->ref, S_DESC);
        if (!desc)
            continue;
        bool linked = false;
        for (uint32_t j = 0; j < m->nsets && !linked; j++)
            linked = m->sets[j].type == S_ESSENCE_DATA && !memcmp(m->sets[j].umid, pkg->umid, 32);
        if (any_linked && !linked)
            continue;
        for (uint32_t r = 0; r < pkg->nrefs && m->ntracks < (int)RT_COUNTOF(m->tracks); r++) {
            const Set *tr = find_set(m, m->pool[pkg->refs + r], S_TRACK);
            if (!tr)
                continue;
            const Set *d = desc;
            if (desc->desc == D_MULTIPLE) {
                d = NULL;
                for (uint32_t s = 0; s < desc->nrefs && !d; s++) {
                    const Set *sub = find_set(m, m->pool[desc->refs + s], S_DESC);
                    if (sub && sub->linked_track == tr->track_id)
                        d = sub;
                }
            }
            Track *t = &m->tracks[m->ntracks++];
            t->number = tr->number;
            t->id = tr->track_id;
            t->desc = d;
            t->rate_num = tr->rate_num;
            t->rate_den = tr->rate_den;
            if ((!t->rate_num || !t->rate_den) && d) {
                t->rate_num = d->rate_num;
                t->rate_den = d->rate_den;
            }
            // picture or sound: by the descriptor, else the sequence's data definition, else the element's item
            int item = (int)(tr->number >> 24);
            const Set *seq = find_set(m, tr->ref, S_SEQUENCE);
            const uint8_t *dd = seq ? seq->ul : NULL;
            bool dd_ok = dd && !memcmp(dd, "\x06\x0e\x2b\x34\x04\x01\x01", 7) && !memcmp(dd + 8, "\x01\x03\x02\x02", 4);
            if (d && (d->desc == D_PICTURE || d->desc == D_SOUND))
                t->kind = d->desc == D_PICTURE ? DEMUX_VIDEO : DEMUX_AUDIO;
            else if (dd_ok && (dd[12] == 1 || dd[12] == 2))
                t->kind = dd[12] == 1 ? DEMUX_VIDEO : DEMUX_AUDIO;
            else if (item == 0x18 || item == 0x05 || item == 0x15)
                t->kind = DEMUX_VIDEO;
            else if (item == 0x06 || item == 0x16)
                t->kind = DEMUX_AUDIO;
            else
                t->kind = DEMUX_SUBTITLE;
            if (t->kind == DEMUX_SUBTITLE) // (timecode, data)
                m->ntracks--;
        }
    }
    fix_numbers(m);
}

// ---------------------------------------------------------------------------
// Essence

// The track's essence elements, up to max of them (0: all): where each value is and how long (cut at the file's end,
// where a file was cut short).
static Elem *scan(Mxf *m, uint32_t number, int slot, int slots, uint32_t max, uint32_t *count)
{
    Elem *e = NULL;
    uint32_t n = 0, cap = 0;
    uint8_t key[16];
    uint64_t val, len;
    int run = 0; // the element's place in a run of the number's (other essence between runs)
    for (uint64_t pos = m->run_in; klv_at(m, pos, key, &val, &len);) {
        bool cut = val + len > m->size || val + len < val;
        bool element = is_element(key), same = element && (uint32_t)be(key + 12, 4) == number;
        if (element && !same)
            run = 0;
        if (same && (slots <= 1 || run++ % slots == slot)) {
            if (n == cap) {
                cap = cap ? cap * 2 : 1024;
                Elem *bigger = rt_realloc(e, (size_t)cap * sizeof(Elem));
                if (!bigger)
                    break;
                e = bigger;
            }
            e[n++] = (Elem){ val, cut ? m->size - val : len, key[14] };
            if (max && n >= max)
                break;
        }
        if (cut)
            break;
        pos = val + len;
    }
    *count = n;
    return e;
}

static bool add_unit(Mxf *m, uint64_t off, uint64_t size, int key, int64_t pts)
{
    if (!size || size > MAX_UNIT)
        return true;
    if (m->count == m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 1024;
        Unit *bigger = rt_realloc(m->units, (size_t)cap * sizeof(Unit));
        if (!bigger)
            return false;
        m->units = bigger;
        m->cap = cap;
    }
    m->units[m->count++] = (Unit){ off, (uint32_t)size, (int8_t)key, pts };
    return true;
}

static bool room(uint8_t **buf, uint32_t *cap, uint32_t n)
{
    if (n <= *cap)
        return true;
    rt_free(*buf);
    *cap = n + n / 4 + 4096;
    if (!(*buf = rt_alloc(*cap))) {
        *cap = 0;
        return false;
    }
    return true;
}

// Each NAL unit in the start-coded bytes [p, end): its start and length.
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

// Whether a picture's bytes (start codes) are one decoding can start at: an MPEG-1/2 I picture, an MPEG-4 I-VOP, an
// H.264 IDR picture or one with a sequence parameter set before its slices.
static bool key_picture(uint32_t codec, const uint8_t *p, uint32_t n)
{
    if (codec == DEMUX_VC3 || codec == DEMUX_PRORES) // every frame its own
        return true;
    if (codec == DEMUX_H264) {
        const uint8_t *s, *after, *end = p + n;
        uint32_t len;
        bool sps = false;
        while ((s = next_nal(p, end, &len, &after)) != NULL) {
            p = after;
            int type = len ? s[0] & 31 : 0;
            if (type == 7)
                sps = true;
            if (type == 5)
                return true;
            if (type == 1)
                return sps;
        }
        return sps;
    }
    for (uint32_t i = 0; i + 5 < n; i++) {
        if (p[i] || p[i + 1] || p[i + 2] != 1)
            continue;
        if (codec == DEMUX_MPEG2V && p[i + 3] == 0x00)
            return ((p[i + 5] >> 3) & 7) == 1;
        if (codec == DEMUX_MPEG4V && p[i + 3] == 0xb6)
            return (p[i + 4] >> 6) == 0;
    }
    return false;
}

// ProRes frames one after another in an element (all of a clip-wrapped track's, or a frame-wrapped element's one),
// each starting with its size and 'icpf' (RDD 36 5.1): a unit each, up to the first that doesn't fit
static bool split_prores(Mxf *m, const Elem *e)
{
    uint64_t at = e->off, end = e->off + e->size;
    uint8_t h[8];
    while (at + 28 <= end && read_at(m->f, at, h, 8) && !memcmp(h + 4, "icpf", 4)) {
        uint32_t size = (uint32_t)be(h, 4);
        if (size < 28 || size > end - at)
            break;
        if (!add_unit(m, at, size, 1, 0))
            return false;
        at += size;
    }
    return true;
}

// Whether a start code (the byte after 00 00 01) begins a new picture, given that the one being gathered has its
// picture already; and whether it is a picture's.
static bool unit_start(uint32_t codec, const uint8_t *c, uint32_t left)
{
    int code = c[0];
    if (codec == DEMUX_MPEG2V)
        return code == 0xb3 || code == 0xb8 || code == 0x00 || code == 0xb7;
    if (codec == DEMUX_MPEG4V)
        return code == 0xb0 || code == 0xb3 || code == 0xb6 || code <= 0x2f;
    int type = code & 31; // H.264: an access unit delimiter, parameter set or SEI, or a slice starting a picture
    return type == 9 || type == 7 || type == 8 || type == 6 || ((type == 1 || type == 5) && left > 1 && (c[1] & 0x80));
}

static bool is_picture(uint32_t codec, const uint8_t *c)
{
    if (codec == DEMUX_MPEG2V)
        return c[0] == 0x00;
    if (codec == DEMUX_MPEG4V)
        return c[0] == 0xb6;
    return (c[0] & 31) == 1 || (c[0] & 31) == 5;
}

// An element holding more than one picture (clip or custom wrapped): its pictures as units, cut where a start code
// begins the next.
static bool split_pictures(Mxf *m, const Elem *e)
{
    uint8_t *buf = rt_alloc(WIN + 16);
    if (!buf)
        return false;
    uint64_t start = e->off;
    bool have = false, ok = true;
    for (uint64_t base = 0; base < e->size && ok;) {
        uint32_t n = (uint32_t)RT_MIN((uint64_t)WIN + 16, e->size - base);
        if (!read_at(m->f, e->off + base, buf, n))
            break;
        bool last = base + n >= e->size;
        uint32_t limit = last ? n : n - 16;
        for (uint32_t i = 0; i + 4 <= n && i < limit; i++) {
            if (buf[i] || buf[i + 1] || buf[i + 2] != 1)
                continue;
            uint64_t at = e->off + base + i;
            if (m->codec == DEMUX_H264 && i && !buf[i - 1]) // a four-byte start code begins a byte early
                at--;
            if (have && unit_start(m->codec, buf + i + 3, n - i - 3)) {
                ok = add_unit(m, start, at - start, -1, 0);
                start = at;
                have = false;
            }
            have |= is_picture(m->codec, buf + i + 3);
            i += 2;
        }
        if (last)
            break;
        base += limit;
    }
    if (ok && have)
        ok = add_unit(m, start, e->off + e->size - start, -1, 0);
    rt_free(buf);
    return ok;
}

// ---------------------------------------------------------------------------
// The tracks' codecs

// MPEG-2, MPEG-4 Part 2 or H.264 by the stream's first start codes: an MPEG-2 sequence header; an MPEG-4 visual
// object sequence, or a video object then its layer; an H.264 NAL unit header.
static uint32_t sniff(const uint8_t *p, uint32_t n)
{
    if (n >= 28 && !memcmp(p + 4, "icpf", 4)) // a ProRes frame: frame_size, 'icpf', the frame header
        return DEMUX_PRORES;
    for (uint32_t i = 0; i + 4 < n; i++) {
        if (p[i] || p[i + 1] || p[i + 2] != 1)
            continue;
        int c = p[i + 3];
        if (c == 0xb3)
            return DEMUX_MPEG2V;
        if (c == 0xb0 || c == 0xb5)
            return DEMUX_MPEG4V;
        if (c <= 0x1f)
            for (uint32_t j = i + 4; j + 4 < n; j++)
                if (!p[j] && !p[j + 1] && p[j + 2] == 1)
                    return p[j + 3] >= 0x20 && p[j + 3] <= 0x2f ? DEMUX_MPEG4V : 0;
        if (!(c & 0x80) && ((c & 31) == 9 || (c & 31) == 7 || (c & 31) == 6 || (c & 31) == 5))
            return DEMUX_H264;
        return 0;
    }
    return 0;
}

// What a picture track holds (DEMUX_*, 0 for none of ours; name: what it is).
static uint32_t picture_codec(Mxf *m, const Track *t, char *name, size_t cap)
{
    int item = (int)(t->number >> 24);
    static const uint8_t zero[16];
    const uint8_t *comp = t->desc ? t->desc->ul : zero, *cont = t->desc ? t->desc->container : zero;
    rt_strcpy(name, cap, "MXF picture");
    if (item == 0x18) {
        rt_strcpy(name, cap, "DV");
        return DEMUX_DV;
    }
    if (item == 0x05) { // D-10: MPEG-2 4:2:2 profile I frames (ST 356)
        rt_strcpy(name, cap, "MPEG-2 4:2:2 (D-10)");
        return DEMUX_MPEG2V;
    }
    if (!memcmp(comp, "\x06\x0e\x2b\x34\x04\x01\x01", 7) && !memcmp(comp + 8, "\x04\x01\x02\x02", 4)) {
        switch (comp[12]) {
        case 0x01:
            if (comp[13] == 0x02 || comp[13] == 0x04) { // 4:2:2P@ML, 4:2:2P@HL (XDCAM HD422)
                rt_strcpy(name, cap, "MPEG-2 4:2:2");
                return DEMUX_MPEG2V;
            }
            if (comp[13] < 0x20) {
                rt_strcpy(name, cap, "MPEG-2");
                return DEMUX_MPEG2V;
            }
            if (comp[13] < 0x30) {
                rt_strcpy(name, cap, "MPEG-4");
                return DEMUX_MPEG4V;
            }
            if (comp[13] < 0x40) {
                rt_strcpy(name, cap, "H.264");
                return DEMUX_H264;
            }
            rt_strcpy(name, cap, "MXF MPEG");
            break;
        case 0x02: rt_strcpy(name, cap, "DV"); return DEMUX_DV;
        case 0x03:
            if (comp[13] == 0x06) { // RDD 44: ProRes, comp[14] its profile
                static const char *const names[] = { "ProRes", "ProRes 422 Proxy", "ProRes 422 LT", "ProRes 422",
                                                     "ProRes 422 HQ", "ProRes 4444", "ProRes 4444 XQ" };
                rt_strcpy(name, cap, names[comp[14] < RT_COUNTOF(names) ? comp[14] : 0]);
                return DEMUX_PRORES;
            }
            rt_strcpy(name, cap, comp[13] == 1 ? "JPEG 2000" : "MXF pictures");
            return 0;
        case 0x71: rt_strcpy(name, cap, "VC-3 (DNxHD)"); return DEMUX_VC3;
        case 0x72: rt_strcpy(name, cap, "VC-1"); return 0;
        default: break;
        }
    }
    if (!memcmp(cont, "\x06\x0e\x2b\x34\x04\x01\x01", 7) && !memcmp(cont + 8, "\x0d\x01\x03\x01\x02", 5)) {
        if (cont[13] == 0x01) {
            rt_strcpy(name, cap, "MPEG-2 4:2:2 (D-10)");
            return DEMUX_MPEG2V;
        }
        if (cont[13] == 0x02) {
            rt_strcpy(name, cap, "DV");
            return DEMUX_DV;
        }
        if (cont[13] == 0x10) {
            rt_strcpy(name, cap, "H.264");
            return DEMUX_H264;
        }
        if (cont[13] == 0x11) { // ST 2019-4
            rt_strcpy(name, cap, "VC-3 (DNxHD)");
            return DEMUX_VC3;
        }
        if (cont[13] == 0x1c) { // RDD 44
            rt_strcpy(name, cap, "ProRes");
            return DEMUX_PRORES;
        }
    }
    if (item != 0x15)
        return 0;
    uint32_t n;
    Elem *e = scan(m, t->number, t->slot, t->slots, 1, &n);
    uint8_t head[1024];
    uint32_t got = n ? (uint32_t)RT_MIN((uint64_t)sizeof(head), e[0].size) : 0;
    uint32_t c = got && read_at(m->f, e[0].off, head, got) ? sniff(head, got) : 0;
    rt_free(e);
    rt_strcpy(name, cap, c == DEMUX_MPEG2V ? "MPEG-2" : c == DEMUX_MPEG4V ? "MPEG-4" : c == DEMUX_H264 ? "H.264" :
                         c == DEMUX_PRORES ? "ProRes" : "MXF picture");
    return c;
}

// A sound track's PCM layout (false if it isn't PCM we read; name: what it is).
static bool sound_format(const Track *t, PcmFormat *f, char *name, size_t cap)
{
    int item = (int)(t->number >> 24);
    const Set *d = t->desc;
    memset(f, 0, sizeof(*f));
    if (item == 0x06) { // D-10: ST 331's AES3 element, as PCM of the bits the descriptor gives, in the first channels
        uint32_t bits = d && d->bits ? d->bits : 16, channels = d && d->channels ? d->channels : 4;
        f->kind = PCM_INT;
        f->bytes = (uint8_t)(bits > 16 ? 3 : 2);
        f->bits = (uint8_t)(bits > 16 ? 24 : 16);
        f->channels = (uint8_t)RT_MIN(channels, 8u);
        f->rate = 48000;
        pcm_finish(f);
        rt_strcpy(name, cap, "D-10 AES3");
        return true;
    }
    rt_strcpy(name, cap, "MXF sound");
    if (item != 0x16 || !d)
        return false;
    const uint8_t *c = d->ul;
    bool alaw = !memcmp(c, "\x06\x0e\x2b\x34\x04\x01\x01", 7) && !memcmp(c + 8, "\x04\x02\x02\x02\x03\x01\x01", 7);
    bool coded = !memcmp(c, "\x06\x0e\x2b\x34\x04\x01\x01", 7) && !memcmp(c + 8, "\x04\x02\x02\x02", 4);
    if (coded && !alaw)
        return false;
    uint32_t bits = d->bits ? d->bits : 16, bytes = alaw ? 1 : (bits + 7) / 8;
    uint32_t channels = d->channels ? d->channels : d->block_align && bytes ? d->block_align / bytes : 1;
    uint32_t rate = d->audio_den > 0 && d->audio_num > 0 ? (uint32_t)(d->audio_num / d->audio_den) : 48000;
    if (bits > 32 || bytes > 4 || !channels || channels > PCM_MAX_CHANNELS || rate < 1000 || rate > 768000)
        return false;
    f->kind = alaw ? PCM_ALAW : PCM_INT;
    f->bytes = (uint8_t)bytes;
    f->bits = (uint8_t)(alaw ? 8 : bits);
    f->channels = (uint8_t)channels;
    f->rate = rate;
    pcm_finish(f);
    rt_strcpy(name, cap, alaw ? "A-law" : "PCM");
    return true;
}

// The first DV frame of a compound track: its frame size, and the frame (to be freed). 0 if none.
static uint32_t first_dv_frame(Mxf *m, uint32_t number, uint8_t **frame, DvInfo *info)
{
    *frame = NULL;
    uint32_t n;
    Elem *e = scan(m, number, 0, 1, 1, &n);
    uint32_t got = n ? (uint32_t)RT_MIN((uint64_t)576000, e[0].size) : 0;
    uint8_t *f = got ? rt_alloc(576000) : NULL;
    uint64_t off = n ? e[0].off : 0;
    rt_free(e);
    if (!f || !read_at(m->f, off, f, got) || !dv_frame_info(f, got, info)) {
        rt_free(f);
        return 0;
    }
    uint32_t fs = (uint32_t)(info->channels * info->frame_size);
    if (fs > got) {
        rt_free(f);
        return 0;
    }
    *frame = f;
    return fs;
}

// The tracks of a kind, in the order the file has them (sound: then DV sound, a track for each DIF channel's pair):
// DemuxTrackInfo entries, and for each the track and DIF channel (-1 for none).
static int list_tracks(Mxf *m, DemuxKind kind, DemuxTrackInfo *list, int *track_of, int *dif_of)
{
    int n = 0;
    for (int i = 0; i < m->ntracks && n < DEMUX_MAX_TRACKS; i++) {
        const Track *t = &m->tracks[i];
        if (t->kind != kind)
            continue;
        DemuxTrackInfo *e = &list[n];
        memset(e, 0, sizeof(*e));
        if (kind == DEMUX_VIDEO) {
            e->codec = picture_codec(m, t, e->codec_name, sizeof(e->codec_name));
        } else {
            PcmFormat f;
            e->codec = sound_format(t, &f, e->codec_name, sizeof(e->codec_name)) ? DEMUX_PCM : 0;
            e->channels = f.channels;
            e->sample_rate = f.rate;
        }
        track_of[n] = i;
        dif_of[n++] = -1;
    }
    for (int i = 0; i < m->ntracks && kind == DEMUX_AUDIO; i++) {
        if ((m->tracks[i].number >> 24) != 0x18)
            continue;
        uint8_t *frame;
        DvInfo info;
        uint32_t fs = first_dv_frame(m, m->tracks[i].number, &frame, &info);
        for (int c = 0; fs && c < info.channels && n < DEMUX_MAX_TRACKS; c++) {
            DvAudioInfo ai;
            if (!dv_audio_info(frame, fs, info.pal, c, &ai))
                continue;
            DemuxTrackInfo *e = &list[n];
            memset(e, 0, sizeof(*e));
            e->codec = DEMUX_DVAUDIO;
            rt_strcpy(e->codec_name, sizeof(e->codec_name), "DV audio");
            rt_snprintf(e->name, sizeof(e->name), "DV CH%d, CH%d", 2 * c + 1, 2 * c + 2);
            e->channels = ai.channels;
            e->sample_rate = (uint32_t)ai.rate;
            track_of[n] = i;
            dif_of[n++] = c;
        }
        rt_free(frame);
    }
    return n;
}

// The units of a DV track: its elements cut into DIF frames, each a 25 Hz or 29.97 Hz frame's time (720p's two
// pictures).
static bool dv_units(Mxf *m, const Elem *e, uint32_t n, uint32_t fs, bool pal, DemuxTrack *t)
{
    int64_t num = pal ? 1 : 1001, den = pal ? 25 : 30000, k = 0;
    for (uint32_t i = 0; i < n; i++)
        for (uint64_t at = 0; at + fs <= e[i].size; at += fs, k++)
            if (!add_unit(m, e[i].off + at, fs, 1, rt_muldiv64(k * num, HNS_PER_SEC, den)))
                return false;
    t->frame_duration = m->frame_duration = rt_muldiv64(num, HNS_PER_SEC, den);
    t->duration = rt_muldiv64(k * num, HNS_PER_SEC, den);
    return true;
}

// Sound: about 40 ms a unit, whole sample frames.
static bool pcm_units(Mxf *m, const Elem *e, uint32_t n, DemuxTrack *t)
{
    uint32_t block = pcm_block_bytes(&m->pcm), rate = m->pcm.rate;
    uint64_t chunk = (uint64_t)RT_MAX(rate / 25, 1u) * block, frames = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t size = e[i].size - e[i].size % block;
        for (uint64_t at = 0; at < size;) {
            uint64_t len = size - at <= 2 * chunk ? size - at : chunk;
            if (!add_unit(m, e[i].off + at, len, 1, rt_muldiv64((int64_t)frames, HNS_PER_SEC, rate)))
                return false;
            frames += len / block;
            at += len;
        }
    }
    t->duration = rt_muldiv64((int64_t)frames, HNS_PER_SEC, rate);
    return true;
}

// D-10 sound: an element a unit, timed by the samples each says it holds (ST 331 7.1: a header byte, the sample
// count, little-endian, a byte of channel valid flags, then 4 bytes for each sample of each of 8 channels).
static bool aes3_units(Mxf *m, const Elem *e, uint32_t n, DemuxTrack *t)
{
    uint64_t frames = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *h = e[i].size >= 4 ? peek(m, e[i].off, 4) : NULL;
        uint32_t count = h ? (uint32_t)(h[1] | h[2] << 8) : 0;
        if (!count || 4 + (uint64_t)count * 32 > e[i].size)
            continue;
        if (!add_unit(m, e[i].off, (uint32_t)(4 + count * 32), 1, rt_muldiv64((int64_t)frames, HNS_PER_SEC, m->pcm.rate)))
            return false;
        frames += count;
    }
    t->duration = rt_muldiv64((int64_t)frames, HNS_PER_SEC, m->pcm.rate);
    return true;
}

// H.264: an avcC from the parameter sets in the first pictures (ISO/IEC 14496-15 5.3.3.1, 4-byte lengths).
static bool avc_config(Mxf *m)
{
    enum { CAP = 8192 };
    uint8_t *ps[2] = { rt_alloc(CAP), rt_alloc(CAP) };
    uint32_t size[2] = { 0, 0 }, count[2] = { 0, 0 };
    for (uint32_t i = 0; i < m->count && i < 64 && ps[0] && ps[1] && !(count[0] && count[1]); i++) {
        const Unit *u = &m->units[i];
        if (!room(&m->buf, &m->buf_cap, u->size) || !read_at(m->f, u->off, m->buf, u->size))
            break;
        const uint8_t *p = m->buf, *end = m->buf + u->size, *s, *after;
        uint32_t len;
        while ((s = next_nal(p, end, &len, &after)) != NULL) {
            p = after;
            int k = len >= 4 && (s[0] & 31) == 7 ? 0 : len >= 1 && (s[0] & 31) == 8 ? 1 : -1;
            if (k >= 0 && size[k] + 2 + len <= CAP && count[k] < 31) {
                ps[k][size[k]] = (uint8_t)(len >> 8);
                ps[k][size[k] + 1] = (uint8_t)len;
                memcpy(ps[k] + size[k] + 2, s, len);
                size[k] += 2 + len;
                count[k]++;
            }
        }
    }
    bool ok = count[0] && count[1] && (m->config = rt_alloc(7 + size[0] + size[1])) != NULL;
    if (ok) {
        uint8_t *c = m->config;
        const uint8_t *sps = ps[0] + 2;
        c[0] = 1;
        c[1] = sps[1];
        c[2] = sps[2];
        c[3] = sps[3];
        c[4] = 0xfc | 3;
        c[5] = (uint8_t)(0xe0 | count[0]);
        memcpy(c + 6, ps[0], size[0]);
        c[6 + size[0]] = (uint8_t)count[1];
        memcpy(c + 7 + size[0], ps[1], size[1]);
        m->config_size = 7 + size[0] + size[1];
    }
    rt_free(ps[0]);
    rt_free(ps[1]);
    return ok;
}

// ---------------------------------------------------------------------------

void mxf_close(Mxf *m)
{
    if (!m)
        return;
    if (m->f != INVALID_HANDLE_VALUE && m->f)
        CloseHandle(m->f);
    rt_free(m->win);
    rt_free(m->sets);
    rt_free(m->pool);
    rt_free(m->units);
    rt_free(m->buf);
    rt_free(m->out);
    rt_free(m->config);
    rt_free(m);
}

// The partition pack at pos: its kind (2-4), status, footer and header byte count; false if there isn't one.
static bool partition_at(Mxf *m, uint64_t pos, int *kind, int *status, uint64_t *footer, uint64_t *header_bytes,
                         uint64_t *after)
{
    uint8_t key[16];
    uint64_t val, len;
    if (!klv_at(m, pos, key, &val, &len) || !is_partition(key) || len < 88 || val + 88 > m->size)
        return false;
    const uint8_t *v = peek(m, val, 88);
    if (!v)
        return false;
    *kind = key[13];
    *status = key[14];
    *footer = be(v + 24, 8); // (after the versions, KAG size, this partition's offset and the one before's)
    *header_bytes = be(v + 32, 8);
    *after = val + len;
    return true;
}

int mxf_open(Mxf **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    LARGE_INTEGER fsize;
    Mxf *m = rt_alloc(sizeof(*m));
    if (!m || !GetFileSizeEx(f, &fsize) || !(m->win = rt_alloc(WIN))) {
        CloseHandle(f);
        rt_free(m);
        return 0;
    }
    m->f = f;
    m->size = (uint64_t)fsize.QuadPart;
    // the header partition pack, after up to 64 KiB of run-in
    const uint8_t *h = peek(m, 0, (uint32_t)RT_MIN((uint64_t)WIN, m->size));
    uint32_t hn = (uint32_t)RT_MIN((uint64_t)WIN, m->size);
    bool found = false;
    for (uint32_t i = 0; h && i + 16 <= hn && !found; i++)
        if (h[i] == 0x06 && is_partition(h + i) && h[i + 13] == 2) {
            m->run_in = i;
            found = true;
        }
    if (!found) {
        mxf_close(m);
        return 0;
    }
    *out = m;
    int pk, status;
    uint64_t footer, header_bytes, after;
    if (!partition_at(m, m->run_in, &pk, &status, &footer, &header_bytes, &after)) {
        rt_strcpy(err, errcap, "MXF file with a damaged header partition");
        return -1;
    }
    // the header metadata: the footer's, if the header partition's is incomplete and the footer has a copy
    int fk, fstatus;
    uint64_t ffooter, fheader_bytes, fafter;
    bool read = false;
    if ((status == 1 || status == 2) && footer && m->run_in + footer < m->size &&
        partition_at(m, m->run_in + footer, &fk, &fstatus, &ffooter, &fheader_bytes, &fafter) && fk == 4 &&
        fheader_bytes) {
        read = read_metadata(m, fafter, fheader_bytes + 4096) && m->nsets;
        find_tracks(m);
        read = read && m->ntracks;
    }
    if (!read) {
        read_metadata(m, after, header_bytes + 4096);
        find_tracks(m);
    }
    if (!m->ntracks) {
        rt_strcpy(err, errcap, "MXF file without essence tracks we can find");
        return -1;
    }
    if (kind != DEMUX_VIDEO && kind != DEMUX_AUDIO) {
        rt_strcpy(err, errcap, "no subtitle track");
        return -1;
    }
    int track_of[DEMUX_MAX_TRACKS], dif_of[DEMUX_MAX_TRACKS];
    int n = list_tracks(m, kind, t->list, track_of, dif_of);
    t->count = n;
    int pick = index;
    if (pick < 0)
        for (int i = 0; i < n && pick < 0; i++)
            if (t->list[i].codec)
                pick = i;
    if (pick < 0)
        pick = n ? 0 : -1;
    if (pick < 0 || pick >= n) {
        rt_strcpy(err, errcap, pick >= n && n ? "no such track" : kind == DEMUX_VIDEO ? "no video track" : "no audio track");
        return -1;
    }
    t->index = pick;
    const Track *tr = &m->tracks[track_of[pick]];
    m->number = tr->number;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), t->list[pick].codec_name);
    m->codec = t->list[pick].codec;
    if (!m->codec) { // (described, for the message)
        t->codec = 0;
        return 1;
    }
    uint32_t ne;
    Elem *e = scan(m, m->number, tr->slot, tr->slots, 0, &ne);
    bool ok = ne > 0;
    int64_t num = tr->rate_den > 0 ? tr->rate_den : 1, den = tr->rate_num > 0 ? tr->rate_num : 25;
    if (ok && (m->codec == DEMUX_DV || m->codec == DEMUX_DVAUDIO)) {
        uint8_t *frame;
        DvInfo info;
        uint32_t fs = first_dv_frame(m, m->number, &frame, &info);
        ok = fs && dv_units(m, e, ne, fs, info.pal, t);
        if (ok && m->codec == DEMUX_DV) {
            t->width = (uint16_t)info.width;
            t->height = (uint16_t)info.height;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), info.hd ? "DVCPRO HD" : info.channels > 1 ? "DVCPRO50" : "DV");
        } else if (ok) {
            m->dif = (uint8_t)dif_of[pick];
            t->config = &m->dif;
            t->config_size = 1;
            t->sample_rate = t->list[pick].sample_rate;
            t->channels = t->list[pick].channels;
        }
        rt_free(frame);
    } else if (ok && m->codec == DEMUX_PCM) {
        char name[40];
        sound_format(tr, &m->pcm, name, sizeof(name));
        m->aes3 = tr->number >> 24 == 0x06;
        ok = m->aes3 ? aes3_units(m, e, ne, t) : pcm_units(m, e, ne, t);
        t->config = (const uint8_t *)&m->pcm;
        t->config_size = sizeof(m->pcm);
        t->sample_rate = m->pcm.rate;
        t->channels = m->pcm.channels;
    } else if (ok) { // MPEG-2, MPEG-4, H.264, VC-3, ProRes: a picture an element (frame wrapped), or cut out of them
        for (uint32_t i = 0; i < ne && ok; i++) {
            // clip or custom wrapped (and Avid's, whose element types are its own): cut where pictures start
            bool many = e[i].type == 0x06 || e[i].type == 0x07 || ne <= 4;
            if (m->codec == DEMUX_PRORES) // (whichever way it's wrapped: its frames say their sizes)
                ok = split_prores(m, &e[i]);
            else if (tr->number >> 24 == 0x15 && many)
                ok = split_pictures(m, &e[i]);
            else
                ok = add_unit(m, e[i].off, e[i].size, -1, 0);
        }
        m->frame_duration = rt_muldiv64(num, HNS_PER_SEC, den);
        for (uint32_t i = 0; i < m->count; i++)
            m->units[i].pts = rt_muldiv64((int64_t)i * num, HNS_PER_SEC, den);
        if (m->count)
            m->units[0].key = 1;
        t->frame_duration = m->frame_duration;
        t->duration = rt_muldiv64((int64_t)m->count * num, HNS_PER_SEC, den);
        m->no_pts = m->codec != DEMUX_MPEG4V;
        t->no_pts = m->no_pts;
        if ((m->codec == DEMUX_MPEG4V || m->codec == DEMUX_MPEG2V) && tr->desc && tr->desc->headers_len &&
            (m->config = rt_alloc(tr->desc->headers_len))) {
            memcpy(m->config, tr->desc->headers, tr->desc->headers_len);
            m->config_size = tr->desc->headers_len;
            t->config = m->config;
            t->config_size = m->config_size;
        }
        if (m->codec == DEMUX_H264) {
            m->start_codes = true;
            if (!avc_config(m)) { // AVC-Intra may leave them out: SMPTE RP 2027 has them, the file needn't
                rt_strcpy(t->codec_name, sizeof(t->codec_name), "AVC-Intra (no parameter sets)");
                rt_strcpy(t->list[pick].codec_name, sizeof(t->list[pick].codec_name), t->codec_name);
                t->list[pick].codec = t->codec = 0;
                rt_free(e);
                return 1;
            }
            t->config = m->config;
            t->config_size = m->config_size;
        }
        const Set *d = tr->desc;
        if (d) {
            uint32_t w = d->display_w ? d->display_w : d->width, hh = d->display_h ? d->display_h : d->height;
            uint32_t fields = d->layout == 1 || d->layout == 4 ? 2 : 1; // separate fields, segmented frame: a field's
            hh *= fields;
            t->width = (uint16_t)RT_MIN(w, 65535u);
            t->height = (uint16_t)RT_MIN(hh, 65535u);
            // Lines above the display rectangle: its offset, or D-10's VBI lines (ST 356: 608 coded, 576 shown)
            bool d10 = tr->number >> 24 == 0x05 || !memcmp(t->codec_name, "MPEG-2 4:2:2 (D-10)", sizeof("MPEG-2 4:2:2 (D-10)"));
            uint32_t top = d->have_display_y ? d->display_y : d10 && d->display_h && d->height > d->display_h
                         ? d->height - d->display_h : 0;
            t->crop_top = (uint16_t)RT_MIN(top * fields, 4096u);
        }
    }
    rt_free(e);
    if (!ok || !m->count) {
        rt_strcpy(err, errcap, "MXF track without essence we can read");
        return -1;
    }
    t->codec = m->codec;
    t->packet_count = m->count;
    t->list[pick].codec = m->codec;
    m->resync = true;
    return 1;
}

bool mxf_read(Mxf *m, DemuxPacket *p)
{
    if (m->next >= m->count)
        return false;
    Unit *u = &m->units[m->next];
    if (!room(&m->buf, &m->buf_cap, u->size) || !read_at(m->f, u->off, m->buf, u->size))
        return false;
    m->next++;
    memset(p, 0, sizeof(*p));
    p->data = m->buf;
    p->size = u->size;
    if (u->key < 0)
        u->key = (int8_t)key_picture(m->codec, m->buf, u->size);
    if (m->start_codes) { // H.264: 4-byte lengths for start codes
        if (!room(&m->out, &m->out_cap, u->size + u->size / 2 + 16))
            return false;
        uint32_t o = 0, len;
        const uint8_t *q = m->buf, *end = m->buf + u->size, *after, *s;
        while ((s = next_nal(q, end, &len, &after)) != NULL) {
            q = after;
            if (!len || o + 4 + len > m->out_cap)
                continue;
            m->out[o] = (uint8_t)(len >> 24);
            m->out[o + 1] = (uint8_t)(len >> 16);
            m->out[o + 2] = (uint8_t)(len >> 8);
            m->out[o + 3] = (uint8_t)len;
            memcpy(m->out + o + 4, s, len);
            o += 4 + len;
        }
        p->data = m->out;
        p->size = o;
    }
    if (m->aes3) { // each word: channel number (3 bits), F, the 24 bits a0-a23, then V, U, C and P (ST 331 figure 2)
        uint32_t count = (u->size - 4) / 32, ch = m->pcm.channels, bytes = m->pcm.bytes;
        if (!room(&m->out, &m->out_cap, count * ch * bytes))
            return false;
        uint8_t *o = m->out;
        for (uint32_t k = 0; k < count; k++)
            for (uint32_t c = 0; c < ch; c++) {
                const uint8_t *w = m->buf + 4 + (k * 8 + c) * 4;
                uint32_t v = ((uint32_t)w[0] | (uint32_t)w[1] << 8 | (uint32_t)w[2] << 16 | (uint32_t)w[3] << 24) >> 4;
                if (bytes == 3)
                    *o++ = (uint8_t)v;
                o[0] = (uint8_t)(v >> 8);
                o[1] = (uint8_t)(v >> 16);
                o += 2;
            }
        p->data = m->out;
        p->size = (uint32_t)(o - m->out);
    }
    p->pts = m->no_pts && !m->resync ? DEMUX_NO_PTS : u->pts;
    m->resync = false;
    p->duration = m->next < m->count ? m->units[m->next].pts - u->pts : m->frame_duration;
    p->sync = u->key > 0;
    return true;
}

bool mxf_seek(Mxf *m, int64_t pts)
{
    if (!m->count)
        return false;
    uint32_t lo = 0, hi = m->count; // the last unit at or before pts
    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (m->units[mid].pts <= pts)
            lo = mid;
        else
            hi = mid;
    }
    // back to one decoding can start at (pictures' kinds found as needed)
    for (; lo > 0; lo--) {
        Unit *u = &m->units[lo];
        if (u->key < 0) {
            uint32_t n = RT_MIN(u->size, (uint32_t)WIN);
            if (!room(&m->buf, &m->buf_cap, n) || !read_at(m->f, u->off, m->buf, n))
                break;
            u->key = (int8_t)key_picture(m->codec, m->buf, n);
        }
        if (u->key > 0)
            break;
    }
    m->next = lo;
    m->resync = true;
    return true;
}
