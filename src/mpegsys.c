// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpegsys.c - MPEG program streams and transport streams (ISO/IEC 11172-1,
// ISO/IEC 13818-1).
//
// A program stream is a sequence of packs whose PES packets carry the
// elementary streams. Opening looks at the first megabytes for the streams
// there (video in 0xE0-0xEF, MPEG audio in 0xC0-0xDF, AC-3 and LPCM in private
// stream 1 as DVDs carry them, DTS likewise) and picks the first of the kind asked for.
//
// A transport stream is a sequence of 188-byte packets (192 in Blu-ray and
// AVCHD files, with a 4-byte timestamp first; 204 with Reed-Solomon parity
// after) on numbered PIDs. The program association table (PID 0) lists the
// programs and their map tables, which list the elementary streams by type:
// MPEG-1/2 video, H.264, HEVC, VC-1 (SMPTE RP 227: Advanced profile), MPEG
// audio, AAC in ADTS, AC-3 and E-AC-3, DTS, and Blu-ray's LPCM.
// Opening picks the first program with video we decode (else audio), and
// in it the first stream of the kind asked for; its PES packets are put back
// together from the transport packets.
//
// Reading gathers the track's payload and cuts it into access units: whole
// pictures (from the headers before a picture to the next one; H.264 and
// HEVC with 4-byte NAL unit lengths in place of start codes) or whole audio
// frames. Each takes the timestamp of the PES packet its first byte arrived
// in, as the standard has it, counted from the file's first clock reference
// (SCR, PCR) as Media Foundation counts them, so that our decoders and its
// can play a file's tracks together. Seeking bisects the file on timestamps.
//
// A DVD-Video title (dvd.c) is read as one program stream: its cells, one after another, from the title set's VOB
// files. Where a cell's clock starts again (an STC discontinuity) its timestamps are moved on to follow the cells
// before, by their playback times, so that the title's timestamps run on as one stream's.
#include "mpegsys.h"
#include "ac3.h"
#include "pcm.h"
#include "dts.h"
#include "dvd.h"

#define WINDOW (2u << 20)      // file bytes held at a time
#define PROBE (4u << 20)       // looked at for the streams
#define PROBE_READ (16u << 20) // read for a transport stream track's parameters, at most
#define TAIL (1u << 20)        // read back from the end for the duration, per step
#define MAX_UNIT (16u << 20)   // an access unit's size, at most
#define PTS_WRAP (1LL << 33)
#define NO_TS INT64_MIN
#define TS_PACKET 188
#define MAX_PROGRAMS 16
#define MAX_STREAMS 32

enum { KIND_NONE, KIND_MPEGV, KIND_MPEGA, KIND_AC3, KIND_AAC, KIND_H264, KIND_HEVC, KIND_DVDPCM, KIND_BDPCM, KIND_DTS, KIND_MPEG4V,
       KIND_SPU, KIND_PGS, KIND_VC1 };

static bool kind_is_video(int kind)
{
    return kind == KIND_MPEGV || kind == KIND_H264 || kind == KIND_HEVC || kind == KIND_MPEG4V || kind == KIND_VC1;
}

static bool kind_is_sub(int kind)
{
    return kind == KIND_SPU || kind == KIND_PGS;
}

static bool kind_matches(int es_kind, DemuxKind kind)
{
    if (!es_kind)
        return false;
    if (kind == DEMUX_SUBTITLE || kind_is_sub(es_kind))
        return kind == DEMUX_SUBTITLE && kind_is_sub(es_kind);
    return kind_is_video(es_kind) == (kind == DEMUX_VIDEO);
}

// A list entry for a stream of ours
static void list_kind(int es_kind, const char *lang, DemuxTrackInfo *e)
{
    static const struct { int kind; uint32_t codec; const char *name; } kinds[] = {
        { KIND_MPEGV, DEMUX_MPEG2V, "MPEG video" }, { KIND_H264, DEMUX_H264, "H.264" }, { KIND_HEVC, DEMUX_HEVC, "HEVC" },
        { KIND_MPEGA, DEMUX_MP3, "MPEG audio" }, { KIND_AC3, DEMUX_AC3, "AC-3" }, { KIND_AAC, DEMUX_AAC, "AAC" },
        { KIND_DVDPCM, DEMUX_PCM, "DVD LPCM" }, { KIND_BDPCM, DEMUX_PCM, "Blu-ray LPCM" }, { KIND_DTS, DEMUX_DTS, "DTS" },
        { KIND_MPEG4V, DEMUX_MPEG4V, "MPEG-4 video" }, { KIND_SPU, DEMUX_VOBSUB, "DVD subpictures" },
        { KIND_PGS, DEMUX_PGS, "PGS" }, { KIND_VC1, DEMUX_WVC1, "VC-1" },
    };
    memset(e, 0, sizeof(*e));
    for (size_t i = 0; i < RT_COUNTOF(kinds); i++)
        if (kinds[i].kind == es_kind) {
            e->codec = kinds[i].codec;
            rt_strcpy(e->codec_name, sizeof(e->codec_name), kinds[i].name);
        }
    if (lang)
        rt_strcpy(e->lang, sizeof(e->lang), lang);
}

// The list into the track, once read_params has described the one opened
static void set_list(DemuxTrack *t, const DemuxTrackInfo *list, int n, int chosen)
{
    memcpy(t->list, list, (size_t)n * sizeof(list[0]));
    t->count = n;
    t->index = chosen;
    rt_strcpy(t->list[chosen].codec_name, sizeof(t->list[chosen].codec_name), t->codec_name);
    t->list[chosen].channels = t->channels;
    t->list[chosen].sample_rate = t->sample_rate;
}

typedef struct Pending {
    size_t at; // offset in es where the PES payload began
    int64_t pts;
    bool used;
} Pending;

// A stretch of a DVD title: a cell, from a sector of the title set's VOBs, its timestamps moved by delta (90 kHz)
typedef struct Seg {
    uint64_t at, len, sector;
    int64_t delta;
} Seg;

struct MpegSys {
    HANDLE file;
    uint64_t size;
    DvdTitle *dvd; // a DVD title, read from its VOB files: then file is unused and size the cells' bytes
    HANDLE vob[DVD_MAX_VOB];
    uint64_t vob_first[DVD_MAX_VOB + 1]; // the sector each VOB file starts at
    Seg *seg;
    int nseg, seg_last;
    DemuxKind kind;
    int es_kind;
    int64_t base; // 90 kHz: time 0, the first clock reference (or the earliest timestamp)
    int64_t frame_duration;
    uint8_t *config; // the decoder configuration made for the track
    uint8_t adts[7]; // AAC: the last frame's ADTS header
    PcmFormat pcm;   // LPCM: as the stream's first packet has it (packets that differ are left out)
    bool have_pcm;
    uint32_t pcm_changes;

    // Program stream: the track's PES stream_id, and for private stream 1 its sub-stream
    int stream_id, sub_id;
    int video_pid; // a transport stream subtitle track's program's video (seeking goes by its times)

    // Transport stream
    bool ts;
    uint32_t pkt_size, sync_off; // 188, 192 or 204 bytes a packet; where its 0x47 sync byte is
    uint64_t first_pkt;          // file offset of the first packet
    int pid;                     // the track's
    int cc;                      // its last continuity_counter, -1 after a restart
    bool in_pes;                 // a PES packet's start was seen since the restart
    bool in_head;                // gathering the PES packet's header
    uint8_t head[320];
    uint32_t head_len;

    // Reading window
    uint8_t *win;
    uint64_t win_pos; // file offset of win[0]
    uint32_t win_len;
    uint64_t pos;     // next byte to parse
    bool eof;

    // The track's elementary stream, waiting to be cut
    uint8_t *es;
    size_t es_len, es_cap, scan;
    size_t unit_start, unit_pic; // SIZE_MAX: none yet
    bool unit_vcl, unit_key;     // H.264, HEVC: the unit has slices; decoding can start at it
    Pending pend[64];
    int npend;
    bool need_sync; // after a seek: skip to where decoding can start (video)

    uint8_t *out;
    size_t out_cap;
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

// The DVD title's stretch holding stream byte pos
static int seg_find(MpegSys *m, uint64_t pos)
{
    int i = m->seg_last;
    if (i < 0 || i >= m->nseg || pos < m->seg[i].at || pos >= m->seg[i].at + m->seg[i].len) {
        int lo = 0, hi = m->nseg - 1;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            if (m->seg[mid].at <= pos)
                lo = mid;
            else
                hi = mid - 1;
        }
        i = m->seg_last = lo;
    }
    return i;
}

// Stream bytes from offset: the file's, or the DVD title's cells' from their VOB files
static bool src_read(MpegSys *m, uint64_t offset, void *buf, uint32_t size, uint32_t *got)
{
    if (!m->dvd)
        return read_at(m->file, offset, buf, size, got);
    *got = 0;
    uint8_t *out = buf;
    while (*got < size && offset < m->size) {
        const Seg *g = &m->seg[seg_find(m, offset)];
        uint64_t in = offset - g->at, vobs = g->sector * DVD_SECTOR + in; // where in the VOBs' sector space
        uint32_t want = (uint32_t)RT_MIN((uint64_t)(size - *got), g->len - in);
        int v = 0;
        while (v + 1 < m->dvd->nvob && vobs >= m->vob_first[v + 1] * DVD_SECTOR)
            v++;
        uint64_t at = vobs - m->vob_first[v] * DVD_SECTOR, left = m->dvd->vob_sectors[v] * DVD_SECTOR - at;
        want = (uint32_t)RT_MIN((uint64_t)want, left);
        uint32_t n = 0;
        if (!want || !read_at(m->vob[v], at, out + *got, want, &n) || !n)
            break;
        *got += n;
        offset += n;
    }
    return *got > 0;
}

// Bytes [pos, pos + n) of the file in the window; NULL past the end.
static const uint8_t *peek(MpegSys *m, uint64_t pos, uint32_t n)
{
    if (pos + n > m->size)
        return NULL;
    if (pos < m->win_pos || pos + n > m->win_pos + m->win_len) {
        uint32_t got = 0;
        uint32_t want = (uint32_t)RT_MIN((uint64_t)WINDOW, m->size - pos);
        if (!src_read(m, pos, m->win, want, &got) || got < n)
            return NULL;
        m->win_pos = pos;
        m->win_len = got;
    }
    return m->win + (pos - m->win_pos);
}

static int64_t read_ts(const uint8_t *p)
{
    return (int64_t)((p[0] >> 1) & 7) << 30 | (int64_t)p[1] << 22 | (int64_t)(p[2] >> 1) << 15 | (int64_t)p[3] << 7 | p[4] >> 1;
}

// ---------------------------------------------------------------------------
// Program stream packets

// One packet of the stream at pos (a pack header, system header or PES
// packet): its size, its stream_id (0 for pack and system headers), and for
// PES packets the payload's place and timestamp (for pack headers the SCR's
// 90 kHz part). 0 if pos isn't a start code.
typedef struct Packet {
    uint32_t size;
    int id;
    uint32_t payload, payload_size; // relative to pos
    int64_t pts;
} Packet;

static bool parse_raw(MpegSys *m, uint64_t pos, Packet *k)
{
    memset(k, 0, sizeof(*k));
    k->pts = NO_TS;
    const uint8_t *h = peek(m, pos, 6);
    if (!h || h[0] || h[1] || h[2] != 1)
        return false;
    int code = h[3];
    if (code == 0xba) { // pack header
        h = peek(m, pos, 14);
        if (!h)
            return false;
        if ((h[4] >> 6) == 1) { // MPEG-2
            k->size = 14 + (h[13] & 7);
            k->pts = (int64_t)(h[4] >> 3 & 7) << 30 | (int64_t)(h[4] & 3) << 28 | (int64_t)h[5] << 20
                   | (int64_t)(h[6] >> 3) << 15 | (int64_t)(h[6] & 3) << 13 | (int64_t)h[7] << 5 | h[8] >> 3;
        } else if ((h[4] >> 4) == 2) { // MPEG-1
            k->size = 12;
            k->pts = read_ts(h + 4);
        } else {
            return false;
        }
        return true;
    }
    if (code == 0xb9) { // end of the program stream
        k->size = 4;
        return true;
    }
    if (code < 0xbb)
        return false;
    uint32_t len = (uint32_t)(h[4] << 8 | h[5]);
    k->size = 6 + len;
    if (code == 0xbb)
        return true;
    k->id = code;
    if (code == 0xbc || code == 0xbe || code == 0xbf || code == 0xf0 || code == 0xf1 || code == 0xff || code == 0xf2
        || code == 0xf8) { // no PES header
        k->payload = 6;
        k->payload_size = len;
        return true;
    }
    const uint8_t *p = peek(m, pos, RT_MIN(k->size, 6 + 64));
    if (!p)
        return false;
    uint32_t at = 6, end = RT_MIN(k->size, 6 + 64);
    if ((p[6] >> 6) == 2) { // MPEG-2 PES header
        if (end < 9)
            return false;
        uint32_t hl = p[8];
        if ((p[7] & 0x80) && end >= 14)
            k->pts = read_ts(p + 9);
        at = 9 + hl;
    } else { // MPEG-1: stuffing, STD buffer, then the timestamps
        while (at < end && p[at] == 0xff)
            at++;
        if (at < end && (p[at] >> 6) == 1)
            at += 2;
        if (at + 5 <= end && (p[at] >> 4) == 2) {
            k->pts = read_ts(p + at);
            at += 5;
        } else if (at + 10 <= end && (p[at] >> 4) == 3) {
            k->pts = read_ts(p + at);
            at += 10;
        } else {
            at++; // 0000 1111
        }
    }
    if (at > k->size)
        return false;
    k->payload = at;
    k->payload_size = k->size - at;
    return true;
}

// The same, a DVD title's timestamps moved on as its cell's are
static bool parse_packet(MpegSys *m, uint64_t pos, Packet *k)
{
    if (!parse_raw(m, pos, k))
        return false;
    if (m->dvd && k->pts != NO_TS)
        k->pts = (k->pts + m->seg[seg_find(m, pos)].delta) & (PTS_WRAP - 1);
    return true;
}

// The next packet at or after pos, resynchronising over damage: its position.
static bool next_packet(MpegSys *m, uint64_t *pos, Packet *k, uint64_t limit)
{
    for (uint64_t p = *pos; p + 6 <= m->size && p < limit; p++) {
        const uint8_t *h = peek(m, p, 4);
        if (!h)
            return false;
        if (h[0] || h[1] || h[2] != 1) {
            continue;
        }
        if (parse_packet(m, p, k)) {
            *pos = p;
            return true;
        }
    }
    return false;
}

// The private stream 1 sub-stream id and the bytes before its data (DVD layout).
static int private_sub(MpegSys *m, uint64_t pos, const Packet *k, uint32_t *skip)
{
    const uint8_t *p = peek(m, pos + k->payload, RT_MIN(k->payload_size, 8));
    if (!p || !k->payload_size)
        return -1;
    int sub = p[0];
    *skip = sub >= 0x80 && sub <= 0x8f ? 4 : sub >= 0xa0 && sub <= 0xaf ? 7 : 1;
    return sub;
}

// A DVD-Video LPCM packet's header, from its sub-stream id on: that, the
// count of frame headers and the pointer to the first; emphasis, mute and the
// frame number; sample size, rate and channels; dynamic range.
static bool dvd_pcm_format(const uint8_t *h, PcmFormat *f)
{
    static const uint32_t rates[4] = { 48000, 96000, 44100, 32000 };
    int size = h[5] >> 6;
    if (size == 3)
        return false;
    memset(f, 0, sizeof(*f));
    f->kind = size == 0 ? PCM_INT : size == 1 ? PCM_DVD20 : PCM_DVD24;
    f->bytes = 2;
    f->bits = (uint8_t)(16 + 4 * size);
    f->big_endian = true;
    f->channels = (uint8_t)((h[5] & 7) + 1);
    f->rate = rates[h[5] >> 4 & 3];
    pcm_finish(f);
    return true;
}

// The header before each Blu-ray LPCM unit: the unit's size; the channel
// assignment and rate; the sample size. Odd channel counts are stored with
// one sample more that is empty; where WAVE order differs, the order maps
// them. False if it isn't one (a whole number of frames is part of that).
static bool bd_pcm_format(const uint8_t *h, PcmFormat *f, uint32_t *size)
{
    static const struct { uint8_t channels, stored, order[8]; uint32_t mask; } layouts[12] = {
        [1] = { 1, 2, { 0 }, 0x4 },                          // C
        [3] = { 2, 2, { 0, 1 }, 0x3 },                       // L R
        [4] = { 3, 4, { 0, 1, 2 }, 0x7 },                    // L R C
        [5] = { 3, 4, { 0, 1, 2 }, 0x103 },                  // L R S
        [6] = { 4, 4, { 0, 1, 2, 3 }, 0x107 },               // L R C S
        [7] = { 4, 4, { 0, 1, 2, 3 }, 0x603 },               // L R Ls Rs
        [8] = { 5, 6, { 0, 1, 2, 3, 4 }, 0x607 },            // L R C Ls Rs
        [9] = { 6, 6, { 0, 1, 2, 5, 3, 4 }, 0x60f },         // L R C Ls Rs LFE
        [10] = { 7, 8, { 0, 1, 2, 4, 5, 3, 6 }, 0x637 },     // L R C Ls Rls Rrs Rs
        [11] = { 8, 8, { 0, 1, 2, 7, 4, 5, 3, 6 }, 0x63f },  // L R C Ls Rls Rrs Rs LFE
    };
    int code = h[2] >> 4, rate = h[2] & 15, bits = h[3] >> 6;
    *size = (uint32_t)(h[0] << 8 | h[1]);
    if (code >= 12 || !layouts[code].channels || (rate != 1 && rate != 4 && rate != 5) || !bits || !*size)
        return false;
    memset(f, 0, sizeof(*f));
    f->kind = PCM_INT;
    f->bytes = bits == 1 ? 2 : 3; // 20 bits are left-justified in 3 bytes
    f->bits = (uint8_t)(12 + 4 * bits);
    f->big_endian = true;
    f->channels = layouts[code].channels;
    f->rate = rate == 1 ? 48000 : rate == 4 ? 96000 : 192000;
    f->mask = layouts[code].mask;
    pcm_finish(f);
    f->stored = layouts[code].stored;
    memcpy(f->order, layouts[code].order, sizeof(f->order));
    return *size % pcm_block_bytes(f) == 0;
}

// ---------------------------------------------------------------------------
// Transport stream packets

typedef struct TsPayload {
    int pid, cc;
    bool start; // payload_unit_start_indicator: a PES packet or a section starts in it
    const uint8_t *data;
    uint32_t size;
} TsPayload;

// The transport packet at pos (from its sync byte), NULL past the end or out of sync.
static const uint8_t *ts_packet(MpegSys *m, uint64_t pos)
{
    const uint8_t *p = peek(m, pos + m->sync_off, TS_PACKET);
    return p && p[0] == 0x47 ? p : NULL;
}

// The packet's PID and payload; false if it has none or is marked damaged.
static bool ts_payload(const uint8_t *p, TsPayload *t)
{
    t->pid = (p[1] & 0x1f) << 8 | p[2];
    t->start = (p[1] & 0x40) != 0;
    t->cc = p[3] & 15;
    int afc = p[3] >> 4 & 3; // adaptation_field_control
    uint32_t at = 4 + ((afc & 2) ? 1u + p[4] : 0u);
    t->data = p + at;
    t->size = at < TS_PACKET ? TS_PACKET - at : 0;
    return !(p[1] & 0x80) && (afc & 1) && t->size;
}

// The packet boundary at or before pos.
static uint64_t ts_align(const MpegSys *m, uint64_t pos)
{
    return pos <= m->first_pkt ? m->first_pkt : m->first_pkt + (pos - m->first_pkt) / m->pkt_size * m->pkt_size;
}

// After damage: the next place after pos where three packets in a row are in sync.
static bool ts_resync(MpegSys *m, uint64_t *pos)
{
    uint64_t limit = RT_MIN(m->size, *pos + (1u << 20));
    for (uint64_t p = *pos + 1; p + 3 * (uint64_t)m->pkt_size <= limit; p++) {
        const uint8_t *h = peek(m, p + m->sync_off, 2 * m->pkt_size + 1);
        if (h && h[0] == 0x47 && h[m->pkt_size] == 0x47 && h[2 * m->pkt_size] == 0x47) {
            *pos = p;
            return true;
        }
    }
    return false;
}

// The packet at *pos, or after damage the next one in sync (*pos moves); NULL at the limit.
static const uint8_t *ts_next(MpegSys *m, uint64_t *pos, uint64_t limit)
{
    if (*pos + m->pkt_size > limit)
        return NULL;
    const uint8_t *p = ts_packet(m, *pos);
    if (!p && ts_resync(m, pos) && *pos + m->pkt_size <= limit)
        p = ts_packet(m, *pos);
    return p;
}

// The PTS in the PES packet header at d, NO_TS if there is none (or not all of it is there).
static int64_t pes_pts(const uint8_t *d, uint32_t n)
{
    if (n < 14 || d[0] || d[1] || d[2] != 1 || (d[6] >> 6) != 2 || !(d[7] & 0x80) || d[8] < 5)
        return NO_TS;
    return read_ts(d + 9);
}

// ---------------------------------------------------------------------------
// Elementary streams

static const uint16_t mpa_kbps[2][3][15] = {
    { { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
      { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
      { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } },
    { { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
      { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
      { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } },
};

// An MPEG audio frame header (ISO/IEC 11172-3, 13818-3): its size in bytes, 0 if invalid.
static uint32_t mpa_frame(const uint8_t *h, int *rate, int *channels, int *samples)
{
    if (h[0] != 0xff || (h[1] & 0xe0) != 0xe0)
        return 0;
    int version = (h[1] >> 3) & 3, layer = 4 - ((h[1] >> 1) & 3), bri = h[2] >> 4, sri = (h[2] >> 2) & 3;
    if (version == 1 || layer == 4 || bri == 0 || bri == 15 || sri == 3)
        return 0;
    static const int rates[3] = { 44100, 48000, 32000 };
    int sr = rates[sri] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    int kbps = mpa_kbps[version == 3 ? 0 : 1][layer - 1][bri], pad = (h[2] >> 1) & 1;
    uint32_t size;
    if (layer == 1)
        size = (uint32_t)((12 * kbps * 1000 / sr + pad) * 4);
    else if (layer == 3 && version != 3)
        size = (uint32_t)(72 * kbps * 1000 / sr + pad);
    else
        size = (uint32_t)(144 * kbps * 1000 / sr + pad);
    if (rate)
        *rate = sr;
    if (channels)
        *channels = (h[3] >> 6) == 3 ? 1 : 2;
    if (samples)
        *samples = layer == 1 ? 384 : (layer == 3 && version != 3) ? 576 : 1152;
    return size;
}

// An ADTS frame header (ISO/IEC 13818-7 6.2, 14496-3 1.A.2): the frame's
// size in bytes and its header's, the sound's properties and the
// AudioSpecificConfig saying the same. 0 if invalid.
static uint32_t adts_frame(const uint8_t *h, uint32_t *header, int *rate, int *channels, uint8_t asc[2])
{
    if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0)
        return 0;
    int profile = h[2] >> 6, sfi = h[2] >> 2 & 15, ch = (h[2] & 1) << 2 | h[3] >> 6;
    uint32_t len = (uint32_t)((h[3] & 3) << 11 | h[4] << 3 | h[5] >> 5), hl = (h[1] & 1) ? 7 : 9;
    if (sfi >= 13 || len <= hl)
        return 0;
    static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    if (header)
        *header = hl;
    if (rate)
        *rate = rates[sfi];
    if (channels)
        *channels = ch == 7 ? 8 : ch;
    if (asc) {
        asc[0] = (uint8_t)((profile + 1) << 3 | sfi >> 1);
        asc[1] = (uint8_t)((sfi & 1) << 7 | ch << 3);
    }
    return len;
}

static void es_append(MpegSys *m, const uint8_t *data, uint32_t n, int64_t pts)
{
    if (m->es_len + n > m->es_cap) {
        size_t cap = RT_MAX(m->es_cap * 2, m->es_len + n + 65536);
        uint8_t *bigger = rt_realloc(m->es, cap);
        if (!bigger)
            return;
        m->es = bigger;
        m->es_cap = cap;
    }
    if (pts != NO_TS) {
        if (m->npend == (int)RT_COUNTOF(m->pend)) { // forget the oldest
            memmove(m->pend, m->pend + 1, sizeof(m->pend) - sizeof(m->pend[0]));
            m->npend--;
        }
        m->pend[m->npend++] = (Pending){ m->es_len, pts, false };
    }
    memcpy(m->es + m->es_len, data, n);
    m->es_len += n;
}

// The timestamp of the access unit starting at es offset `at`: its PES
// packet's, if this is the first unit to start in that packet.
static int64_t unit_pts(MpegSys *m, size_t at)
{
    int k = -1;
    for (int i = 0; i < m->npend && m->pend[i].at <= at; i++)
        k = i;
    if (k < 0 || m->pend[k].used)
        return NO_TS;
    m->pend[k].used = true;
    return m->pend[k].pts;
}

// Drop the first n bytes of es (handed out or skipped).
static void es_consume(MpegSys *m, size_t n)
{
    if (!n)
        return;
    memmove(m->es, m->es + n, m->es_len - n);
    m->es_len -= n;
    m->scan = m->scan > n ? m->scan - n : 0;
    if (m->unit_start != SIZE_MAX)
        m->unit_start -= n;
    if (m->unit_pic != SIZE_MAX)
        m->unit_pic -= n;
    int keep = 0;
    for (int i = 0; i < m->npend; i++) { // keep the last packet that began before the cut, and what came after
        bool last_before = m->pend[i].at < n && (i + 1 == m->npend || m->pend[i + 1].at > n);
        if (m->pend[i].at >= n || last_before) {
            Pending e = m->pend[i];
            e.at = e.at >= n ? e.at - n : 0;
            m->pend[keep++] = e;
        }
    }
    m->npend = keep;
}

static int64_t to_hns(MpegSys *m, int64_t ts)
{
    if (ts == NO_TS)
        return DEMUX_NO_PTS;
    int64_t rel = (ts - m->base) & (PTS_WRAP - 1);
    if (rel > PTS_WRAP - 90000LL * 3600) // a little before the first: no wrap
        rel -= PTS_WRAP;
    return rt_muldiv64(rel, 1000, 9);
}

// Time 0: the first clock reference when it comes a little before the
// earliest timestamp, as it should, or a little after it (an audio
// encoder's priming stamped before time 0, to be dropped as an edit list
// would), else the earliest timestamp.
static int64_t time_base(int64_t clock, int64_t earliest)
{
    if (earliest == NO_TS)
        return clock == NO_TS ? 0 : clock;
    int64_t after = (earliest - clock) & (PTS_WRAP - 1);
    if (clock != NO_TS && (after <= 90000LL * 10 || after >= PTS_WRAP - 90000LL))
        return clock;
    return earliest;
}

static void sort_ts(int64_t *v, int n)
{
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) {
            int64_t x = v[j];
            v[j] = v[j - 1];
            v[j - 1] = x;
        }
}

static bool out_room(MpegSys *m, size_t n)
{
    if (n <= m->out_cap)
        return true;
    rt_free(m->out);
    m->out_cap = n + n / 2;
    if (!(m->out = rt_alloc(m->out_cap))) {
        m->out_cap = 0;
        return false;
    }
    return true;
}

static void set_packet(MpegSys *m, DemuxPacket *p, size_t n, int64_t ts, bool sync)
{
    memset(p, 0, sizeof(*p));
    p->data = m->out;
    p->size = (uint32_t)n;
    p->pts = to_hns(m, ts);
    p->duration = m->frame_duration;
    p->sync = sync;
}

static bool emit(MpegSys *m, DemuxPacket *p, size_t start, size_t end, int64_t ts, bool sync)
{
    size_t n = end - start;
    if (!out_room(m, n))
        return false;
    memcpy(m->out, m->es + start, n);
    set_packet(m, p, n, ts, sync);
    return true;
}

// An H.264 or HEVC access unit, with 4-byte NAL unit lengths in place of the start codes.
static bool emit_nal(MpegSys *m, DemuxPacket *p, size_t start, size_t end, int64_t ts, bool sync)
{
    size_t n = end - start, o = 0, i = start;
    if (!out_room(m, n + n / 2 + 16))
        return false;
    const uint8_t *r = m->es;
    while (i + 3 <= end) {
        if (r[i] || r[i + 1] || r[i + 2] != 1) {
            i++;
            continue;
        }
        size_t s = i + 3, e = s;
        while (e + 3 <= end && (r[e] || r[e + 1] || r[e + 2] != 1))
            e++;
        if (e + 3 > end)
            e = end;
        i = e;
        while (e > s && !r[e - 1]) // trailing zeros and the next four-byte start code's
            e--;
        size_t len = e - s;
        if (!len)
            continue;
        m->out[o] = (uint8_t)(len >> 24);
        m->out[o + 1] = (uint8_t)(len >> 16);
        m->out[o + 2] = (uint8_t)(len >> 8);
        m->out[o + 3] = (uint8_t)len;
        memcpy(m->out + o + 4, r + s, len);
        o += 4 + len;
    }
    set_packet(m, p, o, ts, sync);
    return true;
}

// The next whole picture (MPEG video): from its first header to the next
// sequence header, GOP header, picture or sequence end after its picture.
static bool cut_video(MpegSys *m, DemuxPacket *p, bool at_end)
{
    for (; m->scan + 4 <= m->es_len; m->scan++) {
        const uint8_t *e = m->es + m->scan;
        if (e[0] || e[1] || e[2] != 1)
            continue;
        int code = e[3];
        if (m->need_sync) { // after a seek: from a sequence or GOP header on
            if (code != 0xb3 && code != 0xb8)
                continue;
            m->need_sync = false;
            es_consume(m, m->scan);
            m->unit_start = m->unit_pic = SIZE_MAX;
            e = m->es + m->scan;
        }
        if (m->unit_start == SIZE_MAX)
            m->unit_start = m->scan;
        if ((code == 0xb3 || code == 0xb8 || code == 0x00 || code == 0xb7) && m->unit_pic != SIZE_MAX) {
            size_t start = m->unit_start, end = m->scan, pic = m->unit_pic;
            bool intra = pic + 5 < m->es_len && ((m->es[pic + 5] >> 3) & 7) == 1;
            int64_t ts = unit_pts(m, pic);
            m->unit_start = m->scan;
            m->unit_pic = code == 0x00 ? m->scan : SIZE_MAX;
            m->scan += 4;
            bool ok = emit(m, p, start, end, ts, intra);
            es_consume(m, m->unit_start);
            return ok;
        }
        if (code == 0x00)
            m->unit_pic = m->scan;
        m->scan += 3;
    }
    if (at_end && m->unit_pic != SIZE_MAX) {
        size_t start = m->unit_start, pic = m->unit_pic;
        bool intra = pic + 5 < m->es_len && ((m->es[pic + 5] >> 3) & 7) == 1;
        bool ok = emit(m, p, start, m->es_len, unit_pts(m, pic), intra);
        es_consume(m, m->es_len);
        m->unit_start = m->unit_pic = SIZE_MAX;
        return ok;
    }
    if (m->es_len > MAX_UNIT) { // no picture boundary in sight: damaged
        es_consume(m, m->es_len - 4);
        m->unit_start = m->unit_pic = SIZE_MAX;
    }
    return false;
}

// MPEG-4 Part 2: a VOP with the headers before it (VOS, VO, VOL, GOV); decoding can start at those headers or at
// an I VOP.
static bool cut_mp4v(MpegSys *m, DemuxPacket *p, bool at_end)
{
    for (; m->scan + 5 <= m->es_len; m->scan++) {
        const uint8_t *e = m->es + m->scan;
        if (e[0] || e[1] || e[2] != 1)
            continue;
        int code = e[3];
        bool header = code <= 0x2f || code == 0xb0 || code == 0xb3 || code == 0xb5;
        if (m->need_sync) { // after a seek
            if (!header && !(code == 0xb6 && !(e[4] >> 6)))
                continue;
            m->need_sync = false;
            es_consume(m, m->scan);
            m->unit_start = m->unit_pic = SIZE_MAX;
            e = m->es + m->scan;
        }
        if (m->unit_start == SIZE_MAX)
            m->unit_start = m->scan;
        if ((header || code == 0xb6) && m->unit_pic != SIZE_MAX) {
            size_t start = m->unit_start, end = m->scan, pic = m->unit_pic;
            bool intra = !(m->es[pic + 4] >> 6);
            int64_t ts = unit_pts(m, pic);
            m->unit_start = m->scan;
            m->unit_pic = code == 0xb6 ? m->scan : SIZE_MAX;
            m->scan += 4;
            bool ok = emit(m, p, start, end, ts, intra);
            es_consume(m, m->unit_start);
            return ok;
        }
        if (code == 0xb6)
            m->unit_pic = m->scan;
        m->scan += 3;
    }
    if (at_end && m->unit_pic != SIZE_MAX) {
        size_t start = m->unit_start, pic = m->unit_pic;
        bool intra = pic + 4 < m->es_len && !(m->es[pic + 4] >> 6);
        bool ok = emit(m, p, start, m->es_len, unit_pts(m, pic), intra);
        es_consume(m, m->es_len);
        m->unit_start = m->unit_pic = SIZE_MAX;
        return ok;
    }
    if (m->es_len > MAX_UNIT) { // no VOP boundary in sight: damaged
        es_consume(m, m->es_len - 4);
        m->unit_start = m->unit_pic = SIZE_MAX;
    }
    return false;
}

// VC-1 Advanced profile (SMPTE 421M Annex E, RP 227): a frame (start code 0x0D) with what follows it that is its own
// (a second field 0x0C, slices 0x0B, their user data 0x1B-0x1D), and before it the headers that came since the frame
// before (sequence 0x0F, entry point 0x0E, their user data 0x1F, 0x1E, an end of sequence 0x0A). Decoding can start at
// a sequence header or an entry point.
static bool cut_vc1(MpegSys *m, DemuxPacket *p, bool at_end)
{
    for (; m->scan + 4 <= m->es_len; m->scan++) {
        const uint8_t *e = m->es + m->scan;
        if (e[0] || e[1] || e[2] != 1)
            continue;
        int code = e[3];
        bool entry = code == 0x0f || code == 0x0e, header = entry || code == 0x1e || code == 0x1f || code == 0x0a;
        if (m->need_sync) { // after a seek
            if (!entry)
                continue;
            m->need_sync = false;
            es_consume(m, m->scan);
            m->unit_start = m->unit_pic = SIZE_MAX;
            m->unit_key = false;
            e = m->es + m->scan;
        }
        if (m->unit_start == SIZE_MAX)
            m->unit_start = m->scan;
        if ((header || code == 0x0d) && m->unit_pic != SIZE_MAX) {
            size_t start = m->unit_start, end = m->scan, pic = m->unit_pic;
            bool key = m->unit_key;
            int64_t ts = unit_pts(m, pic);
            m->unit_start = m->scan;
            m->unit_pic = code == 0x0d ? m->scan : SIZE_MAX;
            m->unit_key = entry;
            m->scan += 4;
            bool ok = emit(m, p, start, end, ts, key);
            es_consume(m, m->unit_start);
            return ok;
        }
        if (code == 0x0d)
            m->unit_pic = m->scan;
        if (entry)
            m->unit_key = true;
        m->scan += 3;
    }
    if (at_end && m->unit_pic != SIZE_MAX) {
        bool ok = emit(m, p, m->unit_start, m->es_len, unit_pts(m, m->unit_pic), m->unit_key);
        es_consume(m, m->es_len);
        m->unit_start = m->unit_pic = SIZE_MAX;
        m->unit_key = false;
        return ok;
    }
    if (m->es_len > MAX_UNIT) { // no frame boundary in sight: damaged
        es_consume(m, m->es_len - 4);
        m->unit_start = m->unit_pic = SIZE_MAX;
        m->unit_key = false;
    }
    return false;
}

// H.264 (7.4.1.2.3) and HEVC (7.4.2.4.4): NAL unit types that start an
// access unit when they follow its pictures' slices.
static bool nal_starts_unit(bool hevc, int type)
{
    if (hevc)
        return (type >= 32 && type <= 35) || type == 39 || (type >= 41 && type <= 44) || (type >= 48 && type <= 55);
    return (type >= 6 && type <= 9) || (type >= 14 && type <= 18);
}

// The next whole access unit (H.264, HEVC): its NAL units up to the next
// unit's first, which is a parameter set, delimiter or SEI after slices, or
// the first slice of the next picture. Decoding can start at an IDR picture
// or a recovery point (H.264) or at an IRAP picture (HEVC).
static bool cut_nal(MpegSys *m, DemuxPacket *p, bool at_end)
{
    bool hevc = m->es_kind == KIND_HEVC;
    for (; m->scan + 6 <= m->es_len; m->scan++) {
        const uint8_t *e = m->es + m->scan;
        if (e[0] || e[1] || e[2] != 1)
            continue;
        int type = hevc ? e[3] >> 1 & 63 : e[3] & 31;
        bool vcl = hevc ? type < 32 : type >= 1 && type <= 5;
        bool first_slice = vcl && (e[hevc ? 5 : 4] & 0x80); // first_slice_segment_in_pic_flag; first_mb_in_slice 0
        bool cut = m->unit_vcl && (first_slice || nal_starts_unit(hevc, type));
        size_t start = m->unit_start, end = m->scan;
        bool key = m->unit_key;
        if (cut || m->unit_start == SIZE_MAX) {
            m->unit_start = m->scan;
            m->unit_vcl = m->unit_key = false;
        }
        m->unit_vcl |= vcl;
        m->unit_key |= hevc ? type >= 16 && type <= 23 : type == 5 || (type == 6 && e[4] == 6);
        m->scan += 3;
        if (cut) {
            int64_t ts = unit_pts(m, start);
            bool wanted = !m->need_sync || key, ok = true;
            if (wanted) {
                m->need_sync = false;
                ok = emit_nal(m, p, start, end, ts, key);
            }
            es_consume(m, m->unit_start);
            if (wanted)
                return ok;
        }
    }
    if (at_end && m->unit_start != SIZE_MAX && m->unit_vcl) {
        size_t start = m->unit_start;
        bool wanted = !m->need_sync || m->unit_key, ok = false;
        if (wanted)
            ok = emit_nal(m, p, start, m->es_len, unit_pts(m, start), m->unit_key);
        es_consume(m, m->es_len);
        m->unit_start = SIZE_MAX;
        m->unit_vcl = m->unit_key = false;
        return ok;
    }
    if (m->es_len > MAX_UNIT) { // no unit boundary in sight: damaged
        es_consume(m, m->es_len - 6);
        m->unit_start = SIZE_MAX;
        m->unit_vcl = m->unit_key = false;
    }
    return false;
}

// The next whole audio frame (MPEG audio, AAC without its ADTS header), or
// AC-3 access unit: a syncframe and the E-AC-3 substreams that depend on it.
static bool cut_audio(MpegSys *m, DemuxPacket *p, bool at_end)
{
    while (m->scan + 9 <= m->es_len) {
        const uint8_t *e = m->es + m->scan;
        size_t avail = m->es_len - m->scan;
        uint32_t size = 0, skip = 0;
        if (m->es_kind == KIND_MPEGA) {
            size = mpa_frame(e, NULL, NULL, NULL);
        } else if (m->es_kind == KIND_AAC) {
            size = adts_frame(e, &skip, NULL, NULL, NULL);
        } else {
            Ac3Header h;
            if (ac3_parse_header(e, avail, &h) && !(h.eac3 && (h.strmtyp == 1 || h.substreamid))) {
                size_t off = (size_t)h.frame_size;
                for (;;) { // what follows decides where the unit ends
                    Ac3Header f;
                    if (off + 8 > avail) {
                        if (!at_end)
                            return false;
                        break;
                    }
                    if (!ac3_parse_header(e + off, avail - off, &f) || !f.eac3 || (f.strmtyp != 1 && !f.substreamid))
                        break;
                    off += (size_t)f.frame_size;
                }
                size = (uint32_t)off;
            }
        }
        if (!size) {
            m->scan++;
            continue;
        }
        if (m->scan + size > m->es_len)
            break;
        if (m->es_kind != KIND_AC3) { // against false syncs: the next frame follows
            if (m->scan + size + 8 > m->es_len) {
                if (!at_end)
                    return false;
            } else if (!(m->es_kind == KIND_MPEGA ? mpa_frame(e + size, NULL, NULL, NULL)
                                                  : adts_frame(e + size, NULL, NULL, NULL, NULL))) {
                m->scan++;
                continue;
            }
        }
        size_t at = m->scan;
        if (m->es_kind == KIND_AAC)
            memcpy(m->adts, e, sizeof(m->adts));
        bool ok = emit(m, p, at + skip, at + size, unit_pts(m, at), true);
        m->scan = at + size;
        es_consume(m, m->scan);
        return ok;
    }
    if (m->scan > 65536) // garbage
        es_consume(m, m->scan - 9);
    return false;
}

// DVD LPCM: the whole blocks there are, each packet's as it arrives. (The
// format was read from the packet headers.) A block split between packets waits.
static bool cut_dvd_pcm(MpegSys *m, DemuxPacket *p)
{
    uint32_t block = m->have_pcm ? pcm_block_bytes(&m->pcm) : 0;
    size_t n = block ? m->es_len - m->es_len % block : 0;
    if (!n)
        return false;
    bool ok = emit(m, p, 0, n, unit_pts(m, 0), true);
    es_consume(m, n);
    return ok;
}

// Blu-ray LPCM: a header and its unit, the next header confirming it. A header
// saying something else than the stream's first is damage, like any other
// that doesn't read: what follows is searched for the next.
static bool cut_bd_pcm(MpegSys *m, DemuxPacket *p, bool at_end)
{
    while (m->scan + 4 <= m->es_len) {
        const uint8_t *e = m->es + m->scan;
        PcmFormat f, g;
        uint32_t size, next;
        if (!bd_pcm_format(e, &f, &size) || (m->have_pcm && memcmp(&f, &m->pcm, sizeof(f)))) {
            m->scan++;
            continue;
        }
        size_t end = m->scan + 4 + (size_t)size;
        if (end > m->es_len)
            break;
        if (end + 4 > m->es_len) {
            if (!at_end)
                break;
        } else if (!bd_pcm_format(m->es + end, &g, &next) || memcmp(&f, &g, sizeof(f))) {
            m->scan++;
            continue;
        }
        size_t at = m->scan;
        m->pcm = f;
        m->have_pcm = true;
        bool ok = emit(m, p, at + 4, end, unit_pts(m, at), true);
        m->scan = end;
        es_consume(m, end);
        return ok;
    }
    if (m->scan > 65536) // garbage
        es_consume(m, m->scan - 3);
    return false;
}

// DTS: core frames, each with the next frame's start confirming it. An
// extension substream's frame between them (DTS-HD) is left out: the core
// plays without it. A stream with no core has nothing we read.
static bool cut_dts(MpegSys *m, DemuxPacket *p, bool at_end)
{
    while (m->scan + 18 <= m->es_len) {
        const uint8_t *e = m->es + m->scan;
        size_t avail = m->es_len - m->scan, ext = dts_extension_size(e, avail);
        if (ext) { // whole or not, it isn't wanted: on past it once it's all here
            if (ext > avail) {
                if (!at_end)
                    return false;
                m->scan = m->es_len;
                break;
            }
            m->scan += ext;
            es_consume(m, m->scan);
            continue;
        }
        DtsHeader h, next;
        if (!dts_parse_header(e, avail, &h)) {
            m->scan++;
            continue;
        }
        size_t size = (size_t)h.frame_size;
        if (size > avail)
            break;
        if (size + 18 > avail) {
            if (!at_end)
                return false;
        } else if (!dts_parse_header(e + size, avail - size, &next) && !dts_extension_size(e + size, avail - size)) {
            m->scan++;
            continue;
        }
        size_t at = m->scan;
        bool ok = emit(m, p, at, at + size, unit_pts(m, at), true);
        m->scan = at + size;
        es_consume(m, m->scan);
        return ok;
    }
    if (m->scan > 65536) // garbage
        es_consume(m, m->scan - 17);
    return false;
}

// A DVD subpicture unit, whole (its size in its first two bytes); units without a time aren't handed out
static bool cut_spu(MpegSys *m, DemuxPacket *p)
{
    while (m->es_len >= 2) {
        size_t size = (size_t)(m->es[0] << 8 | m->es[1]);
        if (size < 4) { // damaged: what's waiting is dropped
            es_consume(m, m->es_len);
            return false;
        }
        if (m->es_len < size)
            return false;
        int64_t ts = unit_pts(m, 0);
        bool ok = ts != NO_TS && emit(m, p, 0, size, ts, true);
        es_consume(m, size);
        if (ok)
            return true;
    }
    return false;
}

// PGS segments (type, length, body): a PES packet's, once it's whole (the next has begun, or nothing more comes),
// together with its time; what of it isn't a whole segment is left out
static bool cut_pgs(MpegSys *m, DemuxPacket *p, bool at_end)
{
    while (m->es_len) {
        size_t limit = 0; // where the next PES packet's payload begins
        for (int i = 0; i < m->npend && !limit; i++)
            if (m->pend[i].at > 0)
                limit = m->pend[i].at;
        if (!limit) {
            if (!at_end)
                return false;
            limit = m->es_len;
        }
        size_t end = 0;
        while (end + 3 <= limit) {
            size_t len = 3 + (size_t)(m->es[end + 1] << 8 | m->es[end + 2]);
            if (end + len > limit)
                break;
            end += len;
        }
        int64_t ts = unit_pts(m, 0);
        bool ok = end && ts != NO_TS && emit(m, p, 0, end, ts, true);
        es_consume(m, limit);
        if (ok)
            return true;
    }
    return false;
}

static bool cut(MpegSys *m, DemuxPacket *p, bool at_end)
{
    switch (m->es_kind) {
    case KIND_SPU:
        return cut_spu(m, p);
    case KIND_PGS:
        return cut_pgs(m, p, at_end);
    case KIND_DTS:
        return cut_dts(m, p, at_end);
    case KIND_DVDPCM:
        return cut_dvd_pcm(m, p);
    case KIND_BDPCM:
        return cut_bd_pcm(m, p, at_end);
    case KIND_MPEGV:
        return cut_video(m, p, at_end);
    case KIND_MPEG4V:
        return cut_mp4v(m, p, at_end);
    case KIND_VC1:
        return cut_vc1(m, p, at_end);
    case KIND_H264:
    case KIND_HEVC:
        return cut_nal(m, p, at_end);
    default:
        return cut_audio(m, p, at_end);
    }
}

// Feed the next program stream packet to es; false at the end.
static bool ps_feed(MpegSys *m)
{
    Packet k;
    uint64_t pos = m->pos;
    if (!next_packet(m, &pos, &k, m->size))
        return false;
    if (pos != m->pos && m->es_kind == KIND_DVDPCM) // damage skipped: part of a block waiting would put all that follows out of step
        es_consume(m, m->es_len);
    m->pos = pos + RT_MAX(k.size, 4u);
    if (k.id != m->stream_id || !k.payload_size)
        return true;
    uint32_t skip = 0;
    if (k.id == 0xbd && m->sub_id >= 0 && private_sub(m, pos, &k, &skip) != m->sub_id)
        return true;
    if (skip >= k.payload_size)
        return true;
    if (m->es_kind == KIND_SPU && k.pts != NO_TS && m->es_len) // a unit starts: one left unfinished was damaged
        es_consume(m, m->es_len);
    if (m->es_kind == KIND_DVDPCM) { // the format, in every packet
        const uint8_t *h = peek(m, pos + k.payload, skip);
        PcmFormat f;
        if (skip != 7 || !h || !dvd_pcm_format(h, &f))
            return true;
        if (m->have_pcm && memcmp(&f, &m->pcm, sizeof(f))) {
            if (m->pcm_changes++ < 3)
                rt_log("mpeg: LPCM changes format at byte %llu: left out", (unsigned long long)pos);
            return true;
        }
        m->pcm = f;
        m->have_pcm = true;
    }
    const uint8_t *data = peek(m, pos + k.payload + skip, k.payload_size - skip);
    if (data)
        es_append(m, data, k.payload_size - skip, k.pts);
    return true;
}

// Feed the next transport packet to es; false at the end.
static bool ts_feed(MpegSys *m)
{
    uint64_t pos = m->pos;
    const uint8_t *p = ts_next(m, &pos, m->size);
    if (!p)
        return false;
    if (pos != m->pos)
        m->cc = -1; // damage skipped
    m->pos = pos + m->pkt_size;
    TsPayload t;
    if (!ts_payload(p, &t) || t.pid != m->pid)
        return true;
    if (t.cc == m->cc && !t.start)
        return true; // a duplicate packet
    m->cc = t.cc;
    if (t.start) {
        m->in_pes = m->in_head = true;
        m->head_len = 0;
    }
    if (!m->in_pes)
        return true; // the rest of a PES packet begun before the restart
    if (!m->in_head) {
        es_append(m, t.data, t.size, NO_TS);
        return true;
    }
    uint32_t take = RT_MIN(t.size, (uint32_t)sizeof(m->head) - m->head_len);
    memcpy(m->head + m->head_len, t.data, take);
    m->head_len += take;
    const uint8_t *h = m->head;
    if (m->head_len < 9)
        return true;
    if (h[0] || h[1] || h[2] != 1 || (h[6] >> 6) != 2) { // not a PES packet we read
        m->in_pes = m->in_head = false;
        return true;
    }
    uint32_t hl = 9u + h[8]; // fits in head
    if (m->head_len < hl)
        return true;
    m->in_head = false;
    es_append(m, h + hl, m->head_len - hl, (h[7] & 0x80) && hl >= 14 ? read_ts(h + 9) : NO_TS);
    if (take < t.size)
        es_append(m, t.data + take, t.size - take, NO_TS);
    return true;
}

bool mpegsys_read(MpegSys *m, DemuxPacket *p)
{
    for (;;) {
        if (cut(m, p, m->eof))
            return true;
        if (m->eof)
            return false;
        if (!(m->ts ? ts_feed(m) : ps_feed(m)))
            m->eof = true;
    }
}

// ---------------------------------------------------------------------------
// Timestamps for the duration and seeking

// The first timestamp of the track at or after pos, within `span` bytes; NO_TS if none.
static int64_t first_ts(MpegSys *m, uint64_t pos, uint64_t span)
{
    if (m->ts) {
        pos = ts_align(m, pos);
        uint64_t limit = RT_MIN(m->size, pos + span);
        TsPayload t;
        for (const uint8_t *p; (p = ts_next(m, &pos, limit)) != NULL; pos += m->pkt_size)
            if (ts_payload(p, &t) && (t.pid == m->pid || (kind_is_sub(m->es_kind) && t.pid == m->video_pid)) && t.start) {
                int64_t ts = pes_pts(t.data, t.size);
                if (ts != NO_TS)
                    return ts;
            }
        return NO_TS;
    }
    uint64_t limit = RT_MIN(m->size, pos + span);
    Packet k;
    while (next_packet(m, &pos, &k, limit)) {
        if (kind_is_sub(m->es_kind) && k.id >= 0xe0 && k.id <= 0xef && k.pts != NO_TS) // (sparse: by the video's)
            return k.pts;
        if (k.id == m->stream_id && k.pts != NO_TS) {
            uint32_t skip;
            if (k.id != 0xbd || m->sub_id < 0 || private_sub(m, pos, &k, &skip) == m->sub_id)
                return k.pts;
        }
        pos += RT_MAX(k.size, 4u);
    }
    return NO_TS;
}

// The last timestamp of the track in the file.
static int64_t last_ts(MpegSys *m)
{
    for (uint64_t back = TAIL; back <= 16 * (uint64_t)TAIL; back += TAIL) {
        uint64_t pos = m->size > back ? m->size - back : 0, end = RT_MIN(m->size, pos + TAIL + 65536);
        int64_t last = NO_TS;
        if (m->ts) {
            pos = ts_align(m, pos);
            TsPayload t;
            for (const uint8_t *p; (p = ts_next(m, &pos, end)) != NULL; pos += m->pkt_size)
                if (ts_payload(p, &t) && t.pid == m->pid && t.start) {
                    int64_t ts = pes_pts(t.data, t.size);
                    if (ts != NO_TS)
                        last = ts;
                }
            if (last != NO_TS || m->size <= back)
                return last;
            continue;
        }
        Packet k;
        while (next_packet(m, &pos, &k, end)) {
            if (k.id == m->stream_id && k.pts != NO_TS) {
                uint32_t skip;
                if (k.id != 0xbd || m->sub_id < 0 || private_sub(m, pos, &k, &skip) == m->sub_id)
                    last = k.pts;
            }
            pos += RT_MAX(k.size, 4u);
        }
        if (last != NO_TS || pos == 0)
            return last;
    }
    return NO_TS;
}

static void restart_at(MpegSys *m, uint64_t pos)
{
    m->pos = m->ts ? ts_align(m, pos) : pos;
    m->eof = false;
    m->es_len = m->scan = 0;
    m->unit_start = m->unit_pic = SIZE_MAX;
    m->unit_vcl = m->unit_key = false;
    m->npend = 0;
    m->cc = -1;
    m->in_pes = m->in_head = false;
    m->need_sync = kind_is_video(m->es_kind);
}

// Where the track's timestamps pass `target` (90 kHz), by bisection.
static uint64_t bisect(MpegSys *m, int64_t target)
{
    uint64_t lo = m->ts ? m->first_pkt : 0, hi = m->size;
    int64_t rel = (target - m->base) & (PTS_WRAP - 1);
    while (hi - lo > 65536) {
        uint64_t mid = lo + (hi - lo) / 2;
        int64_t ts = first_ts(m, mid, 2u << 20);
        if (ts == NO_TS || ((ts - m->base) & (PTS_WRAP - 1)) > rel)
            hi = mid;
        else
            lo = mid;
    }
    return lo;
}

bool mpegsys_seek(MpegSys *m, int64_t pts)
{
    // Video lands a second early, to start from a picture decoding can start
    // at before the target; further back when the first after that point is
    // past the target or there is none (up to a minute, then the start).
    bool video = kind_is_video(m->es_kind);
    if (pts < 0)
        pts = 0;
    for (int64_t back = video ? HNS_PER_SEC : 0;; back *= 2) {
        int64_t from = back > 64 * HNS_PER_SEC ? 0 : pts - back;
        uint64_t at = from <= 0 ? 0 : bisect(m, from * 9 / 1000 + m->base);
        restart_at(m, at);
        if (!video || from <= 0)
            return true;
        DemuxPacket p;
        if (mpegsys_read(m, &p) && (p.pts == DEMUX_NO_PTS || p.pts <= pts)) {
            restart_at(m, at);
            return true;
        }
    }
}

// ---------------------------------------------------------------------------
// Opening: the stream types, and a track's parameters

// What we read a stream of this stream_type as, from its descriptors when the type is private data.
static int ts_kind(int type, const uint8_t *d, uint32_t n, bool hdmv)
{
    switch (type) {
    case 0x01:
    case 0x02:
        return KIND_MPEGV;
    case 0x03:
    case 0x04:
        return KIND_MPEGA;
    case 0x0f:
        return KIND_AAC;
    case 0x10:
        return KIND_MPEG4V;
    case 0x1b:
        return KIND_H264;
    case 0x24:
        return KIND_HEVC;
    case 0x80: // Blu-ray LPCM (elsewhere DigiCipher II video)
        return hdmv ? KIND_BDPCM : KIND_NONE;
    case 0x82: // Blu-ray DTS, and its DTS-HD streams, whose cores we read
    case 0x85:
    case 0x86:
        return hdmv ? KIND_DTS : KIND_NONE;
    case 0x88: // DTS as ATSC's registry has it (ETSI TS 102 114 F.3.1.2)
        return KIND_DTS;
    case 0x81: // ATSC (A/52) and Blu-ray AC-3
    case 0x87: // ATSC E-AC-3
        return KIND_AC3;
    case 0x84: // Blu-ray E-AC-3, and as secondary audio
    case 0xa1:
        return hdmv ? KIND_AC3 : KIND_NONE;
    case 0x90: // Blu-ray's presentation graphics: PGS subtitles
        return KIND_PGS;
    case 0xea: // VC-1 (SMPTE RP 227), with or without its registration descriptor; Blu-ray's too
        return KIND_VC1;
    case 0x06: // PES private data: DVB's AC-3, E-AC-3 and DTS descriptors, or a registration
        for (uint32_t i = 0; i + 2 <= n && i + 2u + d[i + 1] <= n; i += 2u + d[i + 1]) {
            if (d[i] == 0x05 && d[i + 1] >= 4 && !memcmp(d + i + 2, "VC-1", 4))
                return KIND_VC1;
            if (d[i] == 0x6a || d[i] == 0x7a)
                return KIND_AC3;
            if (d[i] == 0x05 && d[i + 1] >= 4 && (!memcmp(d + i + 2, "AC-3", 4) || !memcmp(d + i + 2, "EAC3", 4)))
                return KIND_AC3;
            if (d[i] == 0x7b || (d[i] == 0x7f && d[i + 1] >= 1 && d[i + 2] == 0x0e)) // DVB's DTS descriptors
                return KIND_DTS;
            if (d[i] == 0x05 && d[i + 1] >= 4 && !memcmp(d + i + 2, "DTS", 3) && d[i + 5] >= '1' && d[i + 5] <= '3')
                return KIND_DTS;
        }
        return KIND_NONE;
    default:
        return KIND_NONE;
    }
}

static void mpeg_video_track(MpegSys *m, DemuxTrack *t, const uint8_t *seq)
{
    static const int rates[9][2] = { { 30, 1 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 },
                                     { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
    int frc = seq[3] & 15, fr = frc >= 1 && frc <= 8 ? frc : 0;
    m->frame_duration = rt_muldiv64(HNS_PER_SEC, rates[fr][1], rates[fr][0]);
    t->codec = DEMUX_MPEG2V;
    t->width = (uint16_t)(seq[0] << 4 | seq[1] >> 4);
    t->height = (uint16_t)((seq[1] & 15) << 8 | seq[2]);
    rt_strcpy(t->codec_name, sizeof(t->codec_name), "MPEG video");
}

// The step between frames: the median between timestamps in presentation order (muxers round them to a tick either
// way). Sorts pts.
static int64_t median_step(int64_t *pts, int npts)
{
    sort_ts(pts, npts);
    int64_t steps[32];
    int nsteps = 0;
    for (int i = 1; i < npts && nsteps < (int)RT_COUNTOF(steps); i++)
        if (pts[i] > pts[i - 1])
            steps[nsteps++] = pts[i] - pts[i - 1];
    sort_ts(steps, nsteps);
    return nsteps ? steps[nsteps / 2] : HNS_PER_SEC / 25;
}

// The track's parameters, from its first access units.
// A subtitle track's description: DVD subpictures get VobSub's .idx lines for their frame and palette (when known)
static int sub_params(MpegSys *m, DemuxTrack *t, int w, int h, const uint32_t *palette, char *err, size_t errcap)
{
    if (m->es_kind == KIND_PGS) {
        t->codec = DEMUX_PGS;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "PGS");
    } else {
        char head[256];
        int n = w > 0 && h > 0 ? rt_snprintf(head, sizeof(head), "size: %dx%d\n", w, h) : 0;
        if (palette) {
            n += rt_snprintf(head + n, sizeof(head) - (size_t)n, "palette:");
            for (int i = 0; i < 16; i++)
                n += rt_snprintf(head + n, sizeof(head) - (size_t)n, "%s %06x", i ? "," : "", (unsigned)palette[i]);
            n += rt_snprintf(head + n, sizeof(head) - (size_t)n, "\n");
        }
        if (n > 0) {
            if (!(m->config = rt_alloc((size_t)n))) {
                rt_strcpy(err, errcap, "out of memory");
                return -1;
            }
            memcpy(m->config, head, (size_t)n);
            t->config = m->config;
            t->config_size = (uint32_t)n;
        }
        t->codec = DEMUX_VOBSUB;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), m->dvd ? "DVD subpictures" : "DVD subpictures (MPEG-PS)");
    }
    restart_at(m, m->ts ? m->first_pkt : 0);
    return 1;
}

// Where the next start code (0, 0, 1 and a code byte) is from `from` on, or n.
static uint32_t start_code_after(const uint8_t *d, uint32_t n, uint32_t from)
{
    for (uint32_t k = from; k + 4 <= n; k++)
        if (!d[k] && !d[k + 1] && d[k + 2] == 1)
            return k;
    return n;
}

static int read_params(MpegSys *m, DemuxTrack *t, char *err, size_t errcap)
{
    enum { PS_CAP = 8192 };
    bool hevc = m->es_kind == KIND_HEVC, nal = m->es_kind == KIND_H264 || hevc;
    uint8_t *ps = nal ? rt_alloc(3 * PS_CAP) : NULL; // H.264 SPS, PPS; HEVC VPS, SPS, PPS: 2-byte sizes and NAL units
    uint32_t ps_size[3] = { 0 }, ps_count[3] = { 0 };
    int sps = hevc ? 1 : 0, pps = sps + 1;
    int64_t pts[32];
    int npts = 0, rate = 0, channels = 0, samples = 0, dts_kbps = 0, vc1_w = 0, vc1_h = 0;
    uint32_t vc1_size = 0;
    uint8_t seq[4], asc[2];
    bool done = false, eac3 = false, have_vol = false;
    if (nal && !ps)
        return -1;
    restart_at(m, m->first_pkt);
    DemuxPacket p;
    for (int units = 0; !done && units < 4096 && m->pos < m->first_pkt + PROBE_READ && mpegsys_read(m, &p); units++) {
        if (m->es_kind == KIND_MPEGV) {
            for (uint32_t i = 0; i + 8 <= p.size && !done; i++)
                if (!p.data[i] && !p.data[i + 1] && p.data[i + 2] == 1 && p.data[i + 3] == 0xb3) {
                    memcpy(seq, p.data + i + 4, 4);
                    done = true;
                }
        } else if (m->es_kind == KIND_MPEG4V) { // a video object layer header, and timestamps for the frame rate
            if (p.pts != DEMUX_NO_PTS && npts < (int)RT_COUNTOF(pts))
                pts[npts++] = p.pts;
            for (uint32_t i = 0; i + 4 <= p.size && !have_vol; i++)
                have_vol = !p.data[i] && !p.data[i + 1] && p.data[i + 2] == 1 && (p.data[i + 3] & 0xf0) == 0x20;
            done = have_vol && npts >= 16;
        } else if (m->es_kind == KIND_VC1) { // the sequence header and entry point, and timestamps for the frame rate
            if (p.pts != DEMUX_NO_PTS && npts < (int)RT_COUNTOF(pts))
                pts[npts++] = p.pts;
            for (uint32_t i = 0; i + 9 <= p.size && !m->config; i++) {
                if (p.data[i] || p.data[i + 1] || p.data[i + 2] != 1 || p.data[i + 3] != 0x0f || p.data[i + 4] >> 6 != 3)
                    continue;
                // the entry point next (the sequence's user data perhaps between), and up to the start code after it
                uint32_t j = start_code_after(p.data, p.size, i + 4), end = 0;
                while (j < p.size && p.data[j + 3] == 0x1f)
                    j = start_code_after(p.data, p.size, j + 4);
                if (j < p.size && p.data[j + 3] == 0x0e)
                    end = start_code_after(p.data, p.size, j + 4);
                if (end && (m->config = rt_alloc(end - i))) {
                    memcpy(m->config, p.data + i, end - i);
                    vc1_size = end - i;
                    const uint8_t *s = p.data + i + 4; // profile, level, ..., max_coded_width (12), max_coded_height (12)
                    vc1_w = ((s[2] << 4 | s[3] >> 4) + 1) * 2;
                    vc1_h = (((s[3] & 15) << 8 | s[4]) + 1) * 2;
                }
            }
            done = m->config && npts >= 16;
        } else if (m->es_kind == KIND_DTS) {
            DtsHeader h;
            if ((done = dts_parse_header(p.data, p.size, &h))) {
                rate = h.rate;
                channels = h.channels;
                samples = h.samples;
                dts_kbps = h.bitrate;
            }
        } else if (m->es_kind == KIND_DVDPCM || m->es_kind == KIND_BDPCM) {
            done = m->have_pcm;
            rate = (int)m->pcm.rate;
            channels = m->pcm.channels;
            samples = done ? (int)(p.size / pcm_block_bytes(&m->pcm) * pcm_block_frames(&m->pcm)) : 0;
        } else if (m->es_kind == KIND_MPEGA) {
            done = mpa_frame(p.data, &rate, &channels, &samples) != 0;
        } else if (m->es_kind == KIND_AAC) {
            done = adts_frame(m->adts, NULL, &rate, &channels, asc) != 0;
            samples = 1024;
        } else if (m->es_kind == KIND_AC3) {
            Ac3Header h;
            if ((done = ac3_parse_unit(p.data, p.size, &h) != 0)) {
                rate = h.sample_rate;
                channels = h.channels;
                samples = h.blocks * 256;
                eac3 = h.eac3;
            }
        } else { // the parameter sets of the first unit that has an SPS, and some timestamps for the frame rate
            if (p.pts != DEMUX_NO_PTS && npts < (int)RT_COUNTOF(pts))
                pts[npts++] = p.pts;
            bool had_sps = ps_count[sps] != 0;
            for (const uint8_t *q = p.data, *end = p.data + p.size; !had_sps && end - q >= 4;) {
                uint32_t len = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
                q += 4;
                if (!len || len > (size_t)(end - q))
                    break;
                int type = hevc ? q[0] >> 1 & 63 : q[0] & 31;
                int k = hevc ? (type >= 32 && type <= 34 ? type - 32 : -1) : type == 7 ? 0 : type == 8 ? 1 : -1;
                if (k >= 0 && len >= 4 && ps_size[k] + 2 + len <= PS_CAP) {
                    uint8_t *d = ps + k * PS_CAP + ps_size[k];
                    d[0] = (uint8_t)(len >> 8);
                    d[1] = (uint8_t)len;
                    memcpy(d + 2, q, len);
                    ps_size[k] += 2 + len;
                    ps_count[k]++;
                }
                q += len;
            }
            done = ps_count[sps] && ps_count[pps] && npts >= 16;
        }
    }
    if (nal)
        done = ps_count[sps] && ps_count[pps];
    if (m->es_kind == KIND_MPEG4V)
        done = have_vol;
    if (m->es_kind == KIND_VC1)
        done = m->config != NULL;
    if (!done) {
        rt_free(ps);
        rt_snprintf(err, errcap, "%s: no %s found", mpegsys_container(m),
                    m->es_kind == KIND_MPEGV    ? "sequence header"
                    : m->es_kind == KIND_MPEG4V ? "video object layer header"
                    : m->es_kind == KIND_VC1    ? "VC-1 Advanced profile sequence header and entry point"
                    : nal                       ? "SPS and PPS"
                                                : "audio frame");
        return -1;
    }
    memset(t, 0, sizeof(*t));
    if (m->es_kind == KIND_MPEGV) {
        mpeg_video_track(m, t, seq);
    } else if (m->es_kind == KIND_MPEG4V) { // the headers come in the stream: the decoder reads them there
        m->frame_duration = median_step(pts, npts);
        t->codec = DEMUX_MPEG4V;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "MPEG-4 video");
    } else if (m->es_kind == KIND_VC1) { // the first sequence header and entry point, as ASF's WVC1 carries them
        m->frame_duration = median_step(pts, npts);
        t->codec = DEMUX_WVC1;
        t->width = (uint16_t)vc1_w;
        t->height = (uint16_t)vc1_h;
        t->config = m->config;
        t->config_size = vc1_size;
        rt_strcpy(t->codec_name, sizeof(t->codec_name), "VC-1");
    } else if (!nal) {
        if (!channels) {
            rt_snprintf(err, errcap, "%s: AAC with its channel layout in the stream", mpegsys_container(m));
            return -1;
        }
        m->frame_duration = rate ? rt_muldiv64(samples, HNS_PER_SEC, rate) : 0;
        t->sample_rate = (uint32_t)rate;
        t->channels = channels;
        if (m->es_kind == KIND_DTS) {
            t->codec = DEMUX_DTS;
            rt_snprintf(t->codec_name, sizeof(t->codec_name), "DTS, %d kbit/s", dts_kbps);
        } else if (m->es_kind == KIND_DVDPCM || m->es_kind == KIND_BDPCM) {
            if (!(m->config = rt_alloc(sizeof(m->pcm))))
                return -1;
            memcpy(m->config, &m->pcm, sizeof(m->pcm));
            t->config = m->config;
            t->config_size = sizeof(m->pcm);
            t->codec = DEMUX_PCM;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), m->es_kind == KIND_DVDPCM ? "DVD LPCM" : "Blu-ray LPCM");
        } else if (m->es_kind == KIND_AAC) {
            if (!(m->config = rt_alloc(2)))
                return -1;
            memcpy(m->config, asc, 2);
            t->config = m->config;
            t->config_size = 2;
            t->codec = DEMUX_AAC;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), "AAC (ADTS)");
        } else {
            t->codec = m->es_kind == KIND_AC3 ? DEMUX_AC3 : DEMUX_MP3;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), m->es_kind == KIND_MPEGA ? "MPEG audio" : eac3 ? "E-AC-3" : "AC-3");
        }
    } else {
        m->frame_duration = median_step(pts, npts);
        uint32_t size;
        if (hevc) { // hvcC (ISO/IEC 14496-15 8.3.3.1): the fields before the arrays aren't read by our decoder
            size = 23;
            for (int k = 0; k < 3; k++)
                size += ps_count[k] ? 3 + ps_size[k] : 0;
            uint8_t *c = m->config = rt_alloc(size);
            if (c) {
                c[0] = 1;
                c[21] = 0xfc | 3; // 4-byte NAL unit lengths
                uint8_t *o = c + 23;
                for (int k = 0; k < 3; k++) {
                    if (!ps_count[k])
                        continue;
                    c[22]++;
                    *o++ = (uint8_t)(0x80 | (32 + k));
                    *o++ = (uint8_t)(ps_count[k] >> 8);
                    *o++ = (uint8_t)ps_count[k];
                    memcpy(o, ps + k * PS_CAP, ps_size[k]);
                    o += ps_size[k];
                }
            }
            t->codec = DEMUX_HEVC;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), "HEVC");
        } else { // avcC (ISO/IEC 14496-15 5.3.3.1)
            size = 7 + ps_size[0] + ps_size[1];
            uint8_t *c = m->config = rt_alloc(size);
            if (c) {
                const uint8_t *s = ps + 2; // the first SPS: profile, constraints, level
                c[0] = 1;
                c[1] = s[1];
                c[2] = s[2];
                c[3] = s[3];
                c[4] = 0xfc | 3; // 4-byte NAL unit lengths
                c[5] = (uint8_t)(0xe0 | RT_MIN(ps_count[0], 31u));
                memcpy(c + 6, ps, ps_size[0]);
                c[6 + ps_size[0]] = (uint8_t)RT_MIN(ps_count[1], 255u);
                memcpy(c + 7 + ps_size[0], ps + PS_CAP, ps_size[1]);
            }
            t->codec = DEMUX_H264;
            rt_strcpy(t->codec_name, sizeof(t->codec_name), "H.264");
        }
        rt_free(ps);
        if (!m->config)
            return -1;
        t->config = m->config;
        t->config_size = size;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// Opening a program stream

#define MAX_CAND 48

typedef struct Candidate {
    int id, sub;
    uint8_t head[4096]; // the start of its elementary stream
    uint32_t head_len;
} Candidate;

// A program stream map (13818-1 2.5.4): what each stream_id carries, as
// kinds[id] = KIND_* + 1 (0: not in the map).
static bool parse_psm(const uint8_t *b, uint32_t n, uint8_t kinds[256])
{
    if (n < 6)
        return false;
    uint32_t at = 4 + ((uint32_t)b[2] << 8 | b[3]); // past program_stream_info
    if (at + 2 > n)
        return false;
    uint32_t end = RT_MIN(n, at + 2 + ((uint32_t)b[at] << 8 | b[at + 1]));
    for (at += 2; at + 4 <= end;) {
        uint32_t dl = (uint32_t)b[at + 2] << 8 | b[at + 3];
        if (at + 4 + dl > end)
            break;
        kinds[b[at + 1]] = (uint8_t)(ts_kind(b[at], b + at + 4, dl, false) + 1);
        at += 4 + dl;
    }
    return true;
}

// Without a map: what a stream's first bytes look like. MPEG video has a
// sequence header (and goes first: its slice start codes can look like NAL
// units), H.264 an SPS with a profile we know, HEVC a VPS or SPS; audio two
// frames in a row (or one at the very start), MPEG audio or ADTS.
static int sniff_kind(const Candidate *cd)
{
    const uint8_t *h = cd->head;
    uint32_t n = cd->head_len;
    if (cd->id == 0xbd && cd->sub >= 0x20 && cd->sub <= 0x3f) // a DVD's subpictures
        return KIND_SPU;
    if (cd->id == 0xbd && cd->sub >= 0xa0) // a DVD's LPCM
        return KIND_DVDPCM;
    if (cd->id == 0xbd && cd->sub >= 0x88 && cd->sub <= 0x8f) // a DVD's DTS: a frame there, or it isn't
        for (uint32_t i = 0; i + 18 <= n; i++) {
            DtsHeader dh;
            if (dts_parse_header(h + i, n - i, &dh))
                return KIND_DTS;
        }
    if (cd->id == 0xbd && cd->sub >= 0x88 && cd->sub <= 0x8f)
        return KIND_NONE;
    if (cd->id == 0xbd) { // a DVD's AC-3
        for (uint32_t i = 0; i + 8 <= n; i++) {
            Ac3Header ah;
            if (ac3_parse_header(h + i, n - i, &ah))
                return KIND_AC3;
        }
        return KIND_NONE;
    }
    if (cd->id >= 0xe0) {
        static const uint8_t profiles[] = { 66, 77, 88, 100, 110, 122, 244, 44 };
        int kind = KIND_NONE;
        for (uint32_t i = 0; i + 6 <= n; i++) {
            if (h[i] || h[i + 1] || h[i + 2] != 1)
                continue;
            int b = h[i + 3];
            if (b == 0xb3)
                return KIND_MPEGV;
            if (b == 0xb0) // MPEG-4's visual object sequence (a code MPEG-1/2 doesn't use)
                return KIND_MPEG4V;
            for (size_t k = 0; !kind && !(b & 0x80) && (b & 31) == 7 && k < sizeof(profiles); k++)
                if (h[i + 4] == profiles[k])
                    kind = KIND_H264;
            if (!kind && (b == 0x40 || b == 0x42) && h[i + 4] == 0x01)
                kind = KIND_HEVC;
        }
        return kind;
    }
    for (uint32_t i = 0; i + 8 <= n; i++) {
        uint32_t a = adts_frame(h + i, NULL, NULL, NULL, NULL), b = a ? 0 : mpa_frame(h + i, NULL, NULL, NULL);
        if (a && (i + a + 8 <= n ? adts_frame(h + i + a, NULL, NULL, NULL, NULL) != 0 : i == 0))
            return KIND_AAC;
        if (b && (i + b + 8 <= n ? mpa_frame(h + i + b, NULL, NULL, NULL) != 0 : i == 0))
            return KIND_MPEGA;
    }
    return KIND_NONE;
}

static int ps_tracks(MpegSys *m, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    uint64_t limit = RT_MIN(m->size, (uint64_t)PROBE), pos = 0;
    Packet k;
    // A program stream map, if there is one: then it says what the streams are.
    uint8_t psm[256] = { 0 };
    bool have_psm = false;
    while (!have_psm && next_packet(m, &pos, &k, limit)) {
        const uint8_t *b = k.id == 0xbc ? peek(m, pos + k.payload, k.payload_size) : NULL;
        have_psm = b && parse_psm(b, k.payload_size, psm);
        pos += RT_MAX(k.size, 4u);
    }

    // The streams in the first megabytes, in order of appearance; the first SCR and the earliest timestamp.
    Candidate *cand = rt_alloc(MAX_CAND * sizeof(Candidate));
    if (!cand)
        return -1;
    int ncand = 0;
    int64_t earliest = NO_TS, scr = NO_TS;
    pos = 0;
    while (next_packet(m, &pos, &k, limit)) {
        int id = k.id, sub = -1;
        uint32_t skip = 0;
        if (!id && scr == NO_TS)
            scr = k.pts;
        bool av = have_psm ? psm[id] > 1 : (id >= 0xe0 && id <= 0xef) || (id >= 0xc0 && id <= 0xdf);
        if (id == 0xbd && !av) { // a DVD's sub-streams: AC-3 in 0x80-0x87, DTS in 0x88-0x8f, LPCM in 0xa0-0xa7 (a map doesn't cover them)
            sub = private_sub(m, pos, &k, &skip);
            av = (sub >= 0x80 && sub <= 0x8f) || (sub >= 0xa0 && sub <= 0xa7) || (sub >= 0x20 && sub <= 0x3f);
        }
        bool subpic = id == 0xbd && sub >= 0x20 && sub <= 0x3f; // (their times don't set time 0)
        if (av && !subpic && k.pts != NO_TS && (earliest == NO_TS || ((k.pts - earliest) & (PTS_WRAP - 1)) > PTS_WRAP / 2))
            earliest = k.pts;
        if (av && k.payload_size > skip) {
            int c = 0;
            while (c < ncand && (cand[c].id != id || cand[c].sub != sub))
                c++;
            if (c == ncand && ncand < MAX_CAND) {
                cand[c].id = id;
                cand[c].sub = sub;
                cand[c].head_len = 0;
                ncand++;
            }
            if (c < ncand && cand[c].head_len < sizeof(cand[c].head)) {
                uint32_t n = RT_MIN(k.payload_size - skip, (uint32_t)sizeof(cand[c].head) - cand[c].head_len);
                const uint8_t *d = peek(m, pos + k.payload + skip, n);
                if (d) {
                    memcpy(cand[c].head + cand[c].head_len, d, n);
                    cand[c].head_len += n;
                }
            }
        }
        pos += RT_MAX(k.size, 4u);
    }
    m->base = time_base(scr, earliest);

    // A DVD title's audio: its streams as the title set lists them, in their order and with their languages
    if (m->dvd && kind == DEMUX_AUDIO && m->dvd->naudio) {
        rt_free(cand);
        const DvdTitle *dv = m->dvd;
        DemuxTrackInfo list[8];
        int n = 0, chosen = -1;
        for (int i = 0; i < dv->naudio; i++) {
            const DvdAudio *a = &dv->audio[i];
            int ck = a->coding == DVD_AC3 ? KIND_AC3 : a->coding == DVD_DTS ? KIND_DTS : a->coding == DVD_LPCM ? KIND_DVDPCM
                                                                                                                : KIND_MPEGA;
            list_kind(ck, a->lang[0] ? a->lang : NULL, &list[n]);
            list[n].channels = a->channels;
            if (a->extension == 2)
                rt_strcpy(list[n].name, sizeof(list[n].name), "for the visually impaired");
            else if (a->extension == 3 || a->extension == 4)
                rt_strcpy(list[n].name, sizeof(list[n].name), "director's comments");
            if (chosen < 0 && (index < 0 || n == index)) {
                chosen = n;
                m->es_kind = ck;
                m->stream_id = ck == KIND_MPEGA ? 0xc0 + a->stream : 0xbd;
                m->sub_id = ck == KIND_AC3 ? 0x80 + a->stream : ck == KIND_DTS ? 0x88 + a->stream
                          : ck == KIND_DVDPCM ? 0xa0 + a->stream : -1;
            }
            n++;
        }
        if (chosen < 0) {
            rt_strcpy(err, errcap, "DVD: no such audio stream");
            return -1;
        }
        int r = read_params(m, t, err, errcap);
        if (r > 0)
            set_list(t, list, n, chosen);
        return r;
    }

    // A DVD title's subpictures: as the title set lists them, with their languages, the palette and the frame
    if (m->dvd && kind == DEMUX_SUBTITLE) {
        rt_free(cand);
        const DvdTitle *dv = m->dvd;
        DemuxTrackInfo list[32];
        int n = 0, chosen = -1;
        for (int i = 0; i < dv->nsub; i++) {
            list_kind(KIND_SPU, dv->sub_lang[i][0] ? dv->sub_lang[i] : NULL, &list[n]);
            int ext = dv->sub_ext[i];
            rt_strcpy(list[n].name, sizeof(list[n].name), ext == 9 ? "forced" : ext >= 13 && ext <= 15 ? "director's comments"
                                                         : ext >= 5 && ext <= 7 ? "captions" : ext == 3 ? "for children" : "");
            if (chosen < 0 && (index < 0 || n == index)) {
                chosen = n;
                m->sub_id = 0x20 + dv->sub_stream[i];
            }
            n++;
        }
        if (chosen < 0) {
            rt_strcpy(err, errcap, n ? "DVD: no such subtitle stream" : "no subtitle track");
            return -1;
        }
        m->es_kind = KIND_SPU;
        m->stream_id = 0xbd;
        int r = sub_params(m, t, 720, dv->pal ? 576 : 480, dv->palette, err, errcap);
        if (r > 0)
            set_list(t, list, n, chosen);
        return r;
    }

    // The first stream of the kind asked for that we read, or the one asked for.
    int pick = -1, n = 0, chosen = -1;
    DemuxTrackInfo list[16];
    for (int c = 0; c < ncand; c++) {
        int ck = have_psm && cand[c].sub < 0 ? psm[cand[c].id] - 1 : sniff_kind(&cand[c]);
        if (!kind_matches(ck, kind))
            continue;
        list_kind(ck, NULL, &list[n]);
        if (pick < 0 && (index < 0 || n == index)) {
            pick = c;
            chosen = n;
            m->es_kind = ck;
        }
        n++;
    }
    if (pick < 0) {
        rt_free(cand);
        rt_strcpy(err, errcap, index >= 0 && n ? "MPEG-PS: no such track"
                               : kind == DEMUX_VIDEO ? "MPEG-PS: no video stream we read"
                               : kind == DEMUX_AUDIO ? "MPEG-PS: no audio stream we read" : "no subtitle track");
        return -1;
    }
    m->stream_id = cand[pick].id;
    m->sub_id = cand[pick].sub; // -1: private stream 1 without a DVD's sub-stream header
    int fw = 0, fh = 0; // subpictures: the frame, from an MPEG video sequence header
    for (int c = 0; c < ncand && kind == DEMUX_SUBTITLE && !fw; c++)
        for (uint32_t i = 0; cand[c].id >= 0xe0 && i + 7 <= cand[c].head_len && !fw; i++) {
            const uint8_t *h = cand[c].head + i;
            if (!h[0] && !h[1] && h[2] == 1 && h[3] == 0xb3)
                fw = h[4] << 4 | h[5] >> 4, fh = (h[5] & 15) << 8 | h[6];
        }
    rt_free(cand);
    int r = kind_is_sub(m->es_kind) ? sub_params(m, t, fw, fh, NULL, err, errcap) : read_params(m, t, err, errcap);
    if (r > 0)
        set_list(t, list, n, chosen);
    return r;
}

// ---------------------------------------------------------------------------
// Opening a transport stream

typedef struct TsStream {
    int pid, type, kind;
    bool unnamed; // private data whose descriptors don't say what it is
    char lang[4]; // its ISO 639 language descriptor's, "" if none
} TsStream;

typedef struct TsProgram {
    int number, pmt_pid, pcr_pid;
    bool parsed, hdmv;
    int count;
    TsStream s[MAX_STREAMS];
} TsProgram;

typedef struct Section {
    bool on;
    uint32_t len;
    uint8_t buf[1024 + 3];
} Section;

static uint32_t crc32_mpeg(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xffffffff;
    while (n--) {
        crc ^= (uint32_t)*p++ << 24;
        for (int k = 0; k < 8; k++)
            crc = crc & 0x80000000 ? crc << 1 ^ 0x04c11db7 : crc << 1;
    }
    return crc;
}

// Gathers a PSI section (13818-1 2.4.4) from its PID's packets: its length
// once one is whole with its CRC right, else 0.
static uint32_t section_add(Section *s, const TsPayload *t)
{
    const uint8_t *d = t->data;
    uint32_t n = t->size;
    if (t->start) {
        uint32_t skip = 1u + d[0]; // pointer_field
        if (skip >= n) {
            s->on = false;
            return 0;
        }
        d += skip;
        n -= skip;
        s->on = true;
        s->len = 0;
    } else if (!s->on) {
        return 0;
    }
    uint32_t take = RT_MIN(n, (uint32_t)sizeof(s->buf) - s->len);
    memcpy(s->buf + s->len, d, take);
    s->len += take;
    if (s->len < 3)
        return 0;
    uint32_t need = 3u + ((s->buf[1] & 15u) << 8 | s->buf[2]);
    if (need > sizeof(s->buf) || need < 12) {
        s->on = false;
        return 0;
    }
    if (s->len < need)
        return 0;
    s->on = false;
    return crc32_mpeg(s->buf, need) == 0 ? need : 0;
}

// A program map section (13818-1 2.4.4.8).
static void parse_pmt(TsProgram *pr, const uint8_t *b, uint32_t n)
{
    pr->parsed = true;
    pr->pcr_pid = (b[8] & 0x1f) << 8 | b[9];
    uint32_t end = n - 4, pil = (b[10] & 15u) << 8 | b[11], i = 12;
    for (uint32_t j = i; j + 2 <= i + pil && j + 2u + b[j + 1] <= RT_MIN(i + pil, end); j += 2u + b[j + 1])
        if (b[j] == 0x05 && b[j + 1] >= 4 && !memcmp(b + j + 2, "HDMV", 4)) // Blu-ray, AVCHD
            pr->hdmv = true;
    i += pil;
    while (i + 5 <= end && pr->count < MAX_STREAMS) {
        uint32_t eil = (b[i + 3] & 15u) << 8 | b[i + 4];
        if (i + 5 + eil > end)
            break;
        TsStream *s = &pr->s[pr->count++];
        s->type = b[i];
        s->pid = (b[i + 1] & 0x1f) << 8 | b[i + 2];
        s->kind = ts_kind(s->type, b + i + 5, eil, pr->hdmv);
        s->unnamed = s->type == 0x06 && !s->kind;
        for (uint32_t j = i + 5; j + 2 <= i + 5 + eil && j + 2u + b[j + 1] <= i + 5 + eil; j += 2u + b[j + 1])
            if (b[j] == 0x0a && b[j + 1] >= 4 && b[j + 2] >= 'a' && b[j + 2] <= 'z') { // ISO_639_language_descriptor
                memcpy(s->lang, b + j + 2, 3);
                s->lang[3] = 0;
            }
        i += 5 + eil;
    }
}

static int ts_tracks(MpegSys *m, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    TsProgram *prog = rt_alloc(MAX_PROGRAMS * sizeof(TsProgram));
    Section *sec = rt_alloc((1 + MAX_PROGRAMS) * sizeof(Section)); // the PAT's, then one per program
    if (!prog || !sec) {
        rt_free(prog);
        rt_free(sec);
        return -1;
    }

    // The program association table, then each program's map.
    int nprog = 0, parsed = 0;
    bool pat = false;
    uint64_t limit = RT_MIN(m->size, m->first_pkt + PROBE), pos = m->first_pkt;
    TsPayload tp;
    for (const uint8_t *p; (!pat || parsed < nprog) && (p = ts_next(m, &pos, limit)) != NULL; pos += m->pkt_size) {
        if (!ts_payload(p, &tp))
            continue;
        if (tp.pid == 0) {
            uint32_t n = pat ? 0 : section_add(&sec[0], &tp);
            const uint8_t *b = sec[0].buf;
            if (n && b[0] == 0 && (b[5] & 1)) {
                for (uint32_t i = 8; i + 4 <= n - 4 && nprog < MAX_PROGRAMS; i += 4) {
                    int number = b[i] << 8 | b[i + 1];
                    if (!number) // the network information table's PID
                        continue;
                    memset(&prog[nprog], 0, sizeof(prog[nprog]));
                    prog[nprog].number = number;
                    prog[nprog].pmt_pid = (b[i + 2] & 0x1f) << 8 | b[i + 3];
                    nprog++;
                }
                pat = true;
            }
            continue;
        }
        for (int k = 0; k < nprog; k++) {
            if (tp.pid != prog[k].pmt_pid)
                continue;
            // Programs can share a PID for their maps: the first's buffer gathers them.
            uint32_t n = section_add(&sec[1 + k], &tp);
            const uint8_t *b = sec[1 + k].buf;
            if (n && b[0] == 2 && (b[5] & 1))
                for (int j = k; j < nprog; j++)
                    if (prog[j].pmt_pid == tp.pid && prog[j].number == (b[3] << 8 | b[4]) && !prog[j].parsed) {
                        parse_pmt(&prog[j], b, n);
                        parsed++;
                    }
            break;
        }
    }
    rt_free(sec);

    // Private data with nothing to say what it is: DTS, if a PES packet starts with a frame of it (as they must).
    for (int k = 0; k < nprog; k++)
        for (int j = 0; j < prog[k].count; j++) {
            TsStream *s = &prog[k].s[j];
            if (!s->unnamed)
                continue;
            uint64_t q = m->first_pkt;
            for (const uint8_t *p; (p = ts_next(m, &q, limit)) != NULL; q += m->pkt_size) {
                if (!ts_payload(p, &tp) || tp.pid != s->pid || !tp.start || tp.size < 9)
                    continue;
                uint32_t hl = 9u + tp.data[8];
                DtsHeader dh;
                if (hl + 18 <= tp.size && dts_parse_header(tp.data + hl, tp.size - hl, &dh))
                    s->kind = KIND_DTS;
                break;
            }
        }

    // The first program with video we decode (else audio), and in it the first stream of the kind asked for.
    int pick = -1;
    for (int pass = 0; pass < 2 && pick < 0; pass++)
        for (int k = 0; k < nprog && pick < 0; k++)
            for (int j = 0; j < prog[k].count && pick < 0; j++)
                if (prog[k].s[j].kind && kind_is_video(prog[k].s[j].kind) == (pass == 0))
                    pick = k;
    const TsStream *st = NULL;
    DemuxTrackInfo list[MAX_STREAMS];
    int n = 0, chosen = -1;
    for (int j = 0; pick >= 0 && j < prog[pick].count; j++) {
        const TsStream *c = &prog[pick].s[j];
        if (!kind_matches(c->kind, kind))
            continue;
        list_kind(c->kind, c->lang, &list[n]);
        if (!st && (index < 0 || n == index)) {
            st = c;
            chosen = n;
        }
        n++;
    }
    if (!st && index >= 0 && n) {
        rt_strcpy(err, errcap, "MPEG-TS: no such track");
        rt_free(prog);
        return -1;
    }
    if (!st && kind == DEMUX_SUBTITLE) {
        rt_strcpy(err, errcap, "no subtitle track");
        rt_free(prog);
        return -1;
    }
    if (!st) {
        if (!pat || !parsed) {
            rt_strcpy(err, errcap, pat ? "MPEG-TS without a program map" : "MPEG-TS without a program association table");
        } else { // name the stream types, for the log
            const TsProgram *pr = &prog[pick >= 0 ? pick : 0];
            int n = rt_snprintf(err, errcap, "MPEG-TS: no %s stream we read (stream types", kind == DEMUX_VIDEO ? "video" : "audio");
            for (int j = 0; j < pr->count && j < 8 && n > 0 && (size_t)n + 8 < errcap; j++)
                n += rt_snprintf(err + n, errcap - (size_t)n, " 0x%02x", pr->s[j].type);
            if (n > 0 && (size_t)n + 2 < errcap)
                rt_strcpy(err + n, errcap - (size_t)n, ")");
        }
        rt_free(prog);
        return -1;
    }

    // The program's first clock reference and earliest timestamp.
    const TsProgram *pr = &prog[pick];
    int64_t earliest = NO_TS, pcr = NO_TS;
    pos = m->first_pkt;
    for (const uint8_t *p; (p = ts_next(m, &pos, limit)) != NULL; pos += m->pkt_size) {
        int pid = (p[1] & 0x1f) << 8 | p[2];
        if (pcr == NO_TS && pid == pr->pcr_pid && (p[3] & 0x20) && p[4] >= 7 && (p[5] & 0x10))
            pcr = (int64_t)p[6] << 25 | (int64_t)p[7] << 17 | (int64_t)p[8] << 9 | (int64_t)p[9] << 1 | p[10] >> 7;
        if (!ts_payload(p, &tp) || !tp.start)
            continue;
        bool av = false;
        for (int j = 0; j < pr->count && !av; j++)
            av = pr->s[j].pid == tp.pid && pr->s[j].kind && !kind_is_sub(pr->s[j].kind);
        int64_t ts = av ? pes_pts(tp.data, tp.size) : NO_TS;
        if (ts != NO_TS && (earliest == NO_TS || ((ts - earliest) & (PTS_WRAP - 1)) > PTS_WRAP / 2))
            earliest = ts;
    }
    m->base = time_base(pcr, earliest);
    m->pid = st->pid;
    m->es_kind = st->kind;
    for (int j = 0; j < pr->count && !m->video_pid; j++) // (a subtitle track seeks by the video's times)
        if (kind_is_video(pr->s[j].kind))
            m->video_pid = pr->s[j].pid;
    rt_free(prog);
    int r = kind_is_sub(m->es_kind) ? sub_params(m, t, 0, 0, NULL, err, errcap) : read_params(m, t, err, errcap);
    if (r > 0)
        set_list(t, list, n, chosen);
    return r;
}

// Transport packets at the start of the file: their size, where the sync
// byte is in one, and the first's offset (after up to 1 KB of junk).
static bool ts_detect(const uint8_t *h, uint32_t n, uint32_t *pkt, uint32_t *sync_off, uint64_t *first)
{
    static const uint32_t sizes[3] = { 188, 192, 204 };
    for (uint32_t o = 0; o < 1024; o++)
        for (int k = 0; k < 3; k++) {
            uint32_t s = sizes[k], so = s == 192 ? 4 : 0;
            if (o + so + 7 * s >= n)
                continue;
            int i = 0;
            while (i < 8 && h[o + so + (uint32_t)i * s] == 0x47)
                i++;
            if (i == 8) {
                *pkt = s;
                *sync_off = so;
                *first = o;
                return true;
            }
        }
    return false;
}

// A DVD-Video title (dvd.c) as one program stream: its cells from the title set's VOB files, each cell whose clock
// starts again moved on to follow the cells before by their playback times
static int open_dvd(MpegSys **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    MpegSys *m = rt_alloc(sizeof(*m));
    DvdTitle *dv = rt_alloc(sizeof(*dv));
    if (!m || !dv || !(m->win = rt_alloc(WINDOW))) {
        if (m)
            rt_free(m->win);
        rt_free(m);
        rt_free(dv);
        rt_strcpy(err, errcap, "out of memory");
        return -1;
    }
    if (!dvd_open(path, dvd_chosen_title(), dv, err, errcap)) {
        rt_free(m->win);
        rt_free(m);
        rt_free(dv);
        return -1;
    }
    m->dvd = dv;
    m->kind = kind;
    m->unit_start = m->unit_pic = SIZE_MAX;
    m->sub_id = -1;
    m->seg_last = -1;
    for (int v = 0; v < dv->nvob; v++) {
        m->vob[v] = CreateFileW(dv->vob[v], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (m->vob[v] == INVALID_HANDLE_VALUE) {
            m->vob[v] = NULL;
            rt_snprintf(err, errcap, "DVD: %ls can't be opened", rt_path_filename(dv->vob[v]));
            mpegsys_close(m);
            return -1;
        }
        m->vob_first[v + 1] = m->vob_first[v] + dv->vob_sectors[v];
    }
    if (!(m->seg = rt_alloc((size_t)dv->ncells * sizeof(Seg)))) {
        rt_strcpy(err, errcap, "out of memory");
        mpegsys_close(m);
        return -1;
    }
    m->nseg = dv->ncells;
    uint64_t at = 0;
    for (int c = 0; c < dv->ncells; c++) {
        uint64_t len = (uint64_t)(dv->cell[c].last - dv->cell[c].first + 1) * DVD_SECTOR;
        m->seg[c] = (Seg){ at, len, dv->cell[c].first, 0 };
        at += len;
    }
    m->size = at;
    // Each cell's first clock reference (its VOBU's pack header), as recorded: a cell whose clock starts again, or
    // jumps more than 2 s from where the cells before end (a disc that doesn't say), follows them
    int64_t scr0 = NO_TS, t90 = 0, delta = 0;
    for (int c = 0; c < dv->ncells; c++) {
        Packet k;
        int64_t scr = parse_raw(m, m->seg[c].at, &k) && !k.id ? k.pts : NO_TS;
        if (!c) {
            scr0 = scr;
        } else if (scr != NO_TS && scr0 != NO_TS) {
            int64_t want = (scr0 + t90 - scr) & (PTS_WRAP - 1), off = (want - delta) & (PTS_WRAP - 1);
            if (off > PTS_WRAP / 2)
                off = PTS_WRAP - off;
            if (dv->cell[c].restart || off > 2 * 90000)
                delta = want;
        }
        m->seg[c].delta = delta;
        t90 += rt_muldiv64(dv->cell[c].duration, 9, 1000);
    }
    int r = ps_tracks(m, kind, index, t, err, errcap);
    if (r <= 0) {
        if (errcap && !err[0])
            rt_strcpy(err, errcap, "out of memory");
        mpegsys_close(m);
        return -1;
    }
    t->frame_duration = m->frame_duration;
    t->duration = dv->duration;
    restart_at(m, 0);
    if (m->es_kind == KIND_MPEGV)
        m->need_sync = false;
    int interleaved = 0;
    for (int c = 0; c < dv->ncells; c++)
        interleaved += dv->cell[c].interleaved;
    rt_log("dvd: title %d of %d (title set %d): %d cells, %d chapters, %d audio streams, %d VOB files%s%s", dv->title,
           dv->titles, dv->vts, dv->ncells, dv->nchapters, dv->naudio, dv->nvob, dv->angles ? ", first angle" : "",
           interleaved ? ", interleaved cells read whole (seamless branching isn't followed yet)" : "");
    *out = m;
    return 1;
}

int mpegsys_open(MpegSys **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap)
{
    *out = NULL;
    if (dvd_is_path(path))
        return open_dvd(out, path, kind, index, t, err, errcap);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    LARGE_INTEGER size;
    enum { HEAD = 8192 };
    uint8_t *head = rt_alloc(HEAD);
    uint32_t got = 0;
    if (!head || !GetFileSizeEx(f, &size) || !read_at(f, 0, head, HEAD, &got) || got < 16) {
        rt_free(head);
        CloseHandle(f);
        return 0;
    }
    // Transport packets, or a pack header first (some program streams start with zeros or junk: within 2 KB), with
    // its marker bits (an MP4's sample sizes can hold 00 00 01 BA, a 442-byte frame)
    uint32_t pkt = 0, sync_off = 0;
    uint64_t first = 0;
    bool ts = ts_detect(head, got, &pkt, &sync_off, &first), ps = false;
    for (uint32_t i = 0; !ts && i + 14 <= RT_MIN(got, 2048u) && !ps; i++) {
        const uint8_t *p = head + i;
        ps = !p[0] && !p[1] && p[2] == 1 && p[3] == 0xba &&
             ((p[4] & 0xf1) == 0x21 ? (p[6] & 1) && (p[8] & 1) && (p[9] & 0x80) && (p[11] & 1)        // MPEG-1
                                    : (p[4] & 0xc4) == 0x44 && (p[6] & 4) && (p[8] & 4) && (p[9] & 1) && // MPEG-2
                                          (p[12] & 3) == 3);
    }
    rt_free(head);
    if (!ts && !ps) {
        CloseHandle(f);
        return 0;
    }
    MpegSys *m = rt_alloc(sizeof(*m));
    if (!m || !(m->win = rt_alloc(WINDOW))) {
        rt_free(m);
        CloseHandle(f);
        return 0;
    }
    m->file = f;
    m->size = (uint64_t)size.QuadPart;
    m->kind = kind;
    m->ts = ts;
    m->pkt_size = pkt;
    m->sync_off = sync_off;
    m->first_pkt = first;
    m->unit_start = m->unit_pic = SIZE_MAX;
    m->sub_id = -1;
    int r = ts ? ts_tracks(m, kind, index, t, err, errcap) : ps_tracks(m, kind, index, t, err, errcap);
    if (r <= 0) {
        if (errcap && !err[0])
            rt_strcpy(err, errcap, "out of memory");
        mpegsys_close(m);
        return -1;
    }
    t->frame_duration = m->frame_duration;
    int64_t last = last_ts(m);
    if (last != NO_TS)
        t->duration = to_hns(m, last) + m->frame_duration;
    restart_at(m, 0);
    if (!ts && m->es_kind == KIND_MPEGV)
        m->need_sync = false; // a program stream starts where decoding can (as the reference decoder takes it)
    *out = m;
    return 1;
}

const char *mpegsys_container(const MpegSys *m)
{
    return m->dvd ? "DVD-Video" : m->ts ? "MPEG-TS" : "MPEG-PS";
}

void mpegsys_close(MpegSys *m)
{
    if (!m)
        return;
    if (m->file)
        CloseHandle(m->file);
    for (int v = 0; v < DVD_MAX_VOB; v++)
        if (m->vob[v])
            CloseHandle(m->vob[v]);
    if (m->dvd) {
        dvd_close(m->dvd);
        rt_free(m->dvd);
    }
    rt_free(m->seg);
    rt_free(m->win);
    rt_free(m->es);
    rt_free(m->out);
    rt_free(m->config);
    rt_free(m);
}
