// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// demux.c - one track of an MP4 (mp4.c), Matroska/WebM (mkv.c) or IVF file, an MPEG
// program or transport stream (mpegsys.c; DVD and Blu-ray too), ASF, AVI, FLV, MXF, or raw video or DV.
//
// For MP4 this also turns the sample entry's configuration box into the
// layout demux.h promises for the codec: the AudioSpecificConfig inside an
// 'esds', an OpusHead from a 'dOps', FLAC's metadata blocks from a 'dfLa'.
// IVF, libvpx's raw frame container (VP8/VP9 test vectors use it), is read
// here: a 32-byte header, then each frame after its size and timestamp. So
// are raw HEVC and H.264 byte streams (Annex B, as conformance bitstreams,
// .hevc and .264 files come): access units are found by their NAL units' types
// and handed on in the MP4 layout, with an hvcC or avcC made from the
// parameter sets.
#include "demux.h"
#include "mkv.h"
#include "mpegsys.h"
#include "asf.h"
#include "avi.h"
#include "flv.h"
#include "mxf.h"
#include "dvd.h"
#include "h264.h"
#include "bits.h"
#include "dv.h"
#include "vc3.h"

typedef struct IvfFrame {
    uint64_t offset;
    uint32_t size;
    int64_t pts;
    bool key;
} IvfFrame;

struct Demux {
    DemuxTrack track;
    const char *container;
    // MP4
    Mp4File mp4;
    Mp4Track *mt;
    uint32_t next;
    uint8_t *sample;
    uint32_t sample_cap;
    uint8_t *config; // the configuration, when it isn't the box's body as it stands
    // Matroska
    MkvFile *mkv;
    // IVF (next and sample as for MP4)
    HANDLE ivf;
    IvfFrame *frames;
    uint32_t frame_count;
    // Raw HEVC: frames are its access units (pts: decode order), read into
    // `raw` and handed on as `sample`
    HANDLE es;
    uint8_t *raw;
    uint32_t raw_cap;
    bool es_resync; // the next packet carries its time
    bool es_mpeg;   // an MPEG-1/2 video stream: packets as they are
    // MPEG program stream
    MpegSys *ps;
    // ASF
    Asf *asf;
    // AVI
    Avi *avi;
    Flv *flv;
    Mxf *mxf;
};

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// Whether a VP8 or VP9 frame is a key frame, from its first byte, or an AV1
// temporal unit starts with a sequence header (as those with key frames do),
// from its first three.
static bool vpx_key_frame(uint32_t codec, const uint8_t *p)
{
    uint8_t b = p[0];
    if (codec == DEMUX_AV1) {
        if ((b >> 3 & 15) == 2 && (b & 2) && !(b & 4) && !p[1]) // an empty temporal delimiter first
            b = p[2];
        return (b >> 3 & 15) == 1;
    }
    if (codec == DEMUX_VP8)
        return !(b & 1);
    if (b >> 6 != 2) // VP9's frame marker
        return false;
    int profile = (b >> 5 & 1) | (b >> 4 & 1) << 1, at = profile == 3 ? 2 : 3; // show_existing_frame's bit
    return !(b >> at & 1) && !(b >> (at - 1) & 1);
}

// 1: an IVF file, indexed; 0: not one; -1: one we can't read (err says why).
static int ivf_open(Demux *d, const wchar_t *path, DemuxKind kind, char *err, size_t errcap)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    uint8_t h[32];
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    if (!read_at(f, 0, h, 32) || memcmp(h, "DKIF", 4)) {
        CloseHandle(f);
        return 0;
    }
    d->ivf = f;
    if (kind != DEMUX_VIDEO) {
        rt_strcpy(err, errcap, kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        return -1;
    }
    DemuxTrack *t = &d->track;
    uint32_t fourcc = MP4_FOURCC(h[8], h[9], h[10], h[11]);
    t->codec = fourcc == MP4_FOURCC('V', 'P', '8', '0')   ? DEMUX_VP8
               : fourcc == MP4_FOURCC('V', 'P', '9', '0') ? DEMUX_VP9
               : fourcc == MP4_FOURCC('A', 'V', '0', '1') ? DEMUX_AV1
                                                          : 0;
    uint8_t first[12 + 10];
    if (!t->codec && read_at(f, (uint64_t)(h[6] | h[7] << 8), first, sizeof(first))) {
        // Some old files say "I420": tell VP8 and VP9 key frames apart by their start codes.
        const uint8_t *p = first + 12;
        if (p[3] == 0x9d && p[4] == 0x01 && p[5] == 0x2a)
            t->codec = DEMUX_VP8;
        else if (p[0] >> 6 == 2 && p[1] == 0x49 && p[2] == 0x83 && p[3] == 0x42)
            t->codec = DEMUX_VP9;
    }
    rt_snprintf(t->codec_name, sizeof(t->codec_name), "%.4s", (const char *)h + 8);
    t->width = (uint16_t)(h[12] | h[13] << 8);
    t->height = (uint16_t)(h[14] | h[15] << 8);
    uint32_t rate = (uint32_t)h[16] | (uint32_t)h[17] << 8 | (uint32_t)h[18] << 16 | (uint32_t)h[19] << 24;
    uint32_t scale = (uint32_t)h[20] | (uint32_t)h[21] << 8 | (uint32_t)h[22] << 16 | (uint32_t)h[23] << 24;
    if (!rate || !scale)
        rate = 30, scale = 1;
    LARGE_INTEGER size;
    GetFileSizeEx(f, &size);
    uint32_t cap = 0;
    for (uint64_t pos = (uint64_t)(h[6] | h[7] << 8); pos + 12 < (uint64_t)size.QuadPart;) {
        uint8_t fh[12 + 4] = { 0 };
        if (!read_at(f, pos, fh, 13))
            break;
        read_at(f, pos + 13, fh + 13, 3); // more of an AV1 unit's start, when there is that much
        uint32_t n = (uint32_t)fh[0] | (uint32_t)fh[1] << 8 | (uint32_t)fh[2] << 16 | (uint32_t)fh[3] << 24;
        if (!n || n > (256u << 20) || pos + 12 + n > (uint64_t)size.QuadPart)
            break;
        uint64_t ts = 0;
        for (int i = 7; i >= 0; i--)
            ts = ts << 8 | fh[4 + i];
        if (d->frame_count == cap) {
            cap = cap ? cap * 2 : 256;
            IvfFrame *bigger = rt_realloc(d->frames, cap * sizeof(IvfFrame));
            if (!bigger)
                break;
            d->frames = bigger;
        }
        d->frames[d->frame_count++] = (IvfFrame){ pos + 12, n, rt_muldiv64((int64_t)ts * scale, HNS_PER_SEC, rate),
                                                  vpx_key_frame(t->codec, fh + 12) };
        pos += 12 + n;
    }
    if (!d->frame_count) {
        rt_strcpy(err, errcap, "IVF file without frames");
        return -1;
    }
    t->frame_duration = rt_muldiv64(scale, HNS_PER_SEC, rate);
    t->duration = d->frames[d->frame_count - 1].pts + t->frame_duration;
    t->packet_count = d->frame_count;
    return 1;
}

// ---------------------------------------------------------------------------
// Raw DV: DIF frames one after another (IEC 61834 / SMPTE 314M), indexed as IVF frames are

// 1: a raw DV file (its first DIF blocks a header, subcode and VAUX ones), indexed; 0: not one; -1: one we can't
// read here (err says why).
static int dv_open(Demux *d, const wchar_t *path, DemuxKind kind, int index, char *err, size_t errcap)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    uint8_t h[6 * 80];
    bool dv = read_at(f, 0, h, sizeof(h)) && (h[0] & 0xE0) == 0 && !(h[1] & 0xF0) && !h[2]; // the header block
    for (int b = 1; b < 6 && dv; b++) // then 2 subcode and 3 VAUX blocks, numbered
        dv = (h[80 * b] >> 5) == (b < 3 ? 1 : 2) && !(h[80 * b + 1] & 0xF0) && h[80 * b + 2] == (b < 3 ? b - 1 : b - 3);
    if (!dv) {
        CloseHandle(f);
        return 0;
    }
    d->ivf = f;
    bool pal = h[3] >> 7;
    uint32_t fs = pal ? 144000 : 120000;
    // the frame's DIF channels (1, 2 at 50 Mb/s, 4 at 100) as its VS pack says, if the file holds that much; or
    // without it, 50 Mb/s by a second channel's header block (FSC 1) where the first channel ends
    DvInfo info = { 0 };
    uint8_t *first = rt_alloc(4 * fs);
    int channels = 0;
    for (int c = 4; c >= 1 && first && !channels; c >>= 1)
        if (read_at(f, 0, first, c * fs) && dv_frame_info(first, c * fs, &info) && info.channels <= c)
            channels = info.channels;
    uint8_t h2[3];
    if (!channels)
        channels = read_at(f, fs, h2, 3) && (h2[0] >> 5) == 0 && (h2[1] & 0xF8) == 0x08 && !h2[2] ? 2 : 1;
    fs *= (uint32_t)channels;
    if (kind == DEMUX_AUDIO) {
        // its sound is in the DIF frames: a track for each DIF channel's pair the first frame has (CH1 and CH2;
        // DVCPRO50's CH3 and CH4; DVCPRO HD's up to CH7 and CH8), the track's config its DIF channel
        DemuxTrack *t = &d->track;
        DvAudioInfo ai;
        int pick = -1;
        bool got = first && read_at(f, 0, first, fs);
        for (int c = 0; c < channels && got; c++) {
            if (!dv_audio_info(first, fs, pal, c, &ai))
                continue;
            DemuxTrackInfo *e = &t->list[t->count];
            memset(e, 0, sizeof(*e));
            e->codec = DEMUX_DVAUDIO;
            rt_strcpy(e->codec_name, sizeof(e->codec_name), "DV audio");
            if (channels > 1)
                rt_snprintf(e->name, sizeof(e->name), "CH%d, CH%d", 2 * c + 1, 2 * c + 2);
            e->channels = ai.channels;
            e->sample_rate = (uint32_t)ai.rate;
            if (pick < 0 && (index < 0 || t->count == index)) {
                pick = t->count;
                t->sample_rate = (uint32_t)ai.rate;
                t->channels = ai.channels;
                if ((d->config = rt_alloc(1))) {
                    d->config[0] = (uint8_t)c;
                    t->config = d->config;
                    t->config_size = 1;
                }
            }
            t->count++;
        }
        rt_free(first);
        if (pick < 0) {
            rt_strcpy(err, errcap, t->count ? "no such track" : "no audio track");
            return -1;
        }
        t->index = pick;
    } else {
        rt_free(first);
        if (kind != DEMUX_VIDEO) {
            rt_strcpy(err, errcap, "no subtitle track");
            return -1;
        }
    }
    LARGE_INTEGER size;
    GetFileSizeEx(f, &size);
    uint32_t n = (uint32_t)RT_MIN((uint64_t)size.QuadPart / fs, 1u << 24);
    if (!n || !(d->frames = rt_alloc((size_t)n * sizeof(IvfFrame)))) {
        rt_strcpy(err, errcap, "DV file without frames");
        return -1;
    }
    DemuxTrack *t = &d->track;
    t->codec = kind == DEMUX_AUDIO ? DEMUX_DVAUDIO : DEMUX_DV;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), kind == DEMUX_AUDIO ? "DV audio" : "DV");
    if (kind == DEMUX_VIDEO) {
        bool hd = channels == 4;
        t->width = hd ? (uint32_t)info.width : 720;
        t->height = hd ? (uint32_t)info.height : pal ? 576 : 480;
        if (channels > 1)
            rt_strcpy(t->codec_name, sizeof(t->codec_name), hd ? "DVCPRO HD" : "DVCPRO50");
    }
    int64_t num = pal ? 1 : 1001, den = pal ? 25 : 30000;
    for (uint32_t i = 0; i < n; i++)
        d->frames[i] = (IvfFrame){ (uint64_t)i * fs, fs, rt_muldiv64((int64_t)i * num, HNS_PER_SEC, den), true };
    d->frame_count = n;
    t->frame_duration = rt_muldiv64(num, HNS_PER_SEC, den);
    t->duration = rt_muldiv64((int64_t)n * num, HNS_PER_SEC, den);
    t->packet_count = n;
    return 1;
}

// ---------------------------------------------------------------------------
// Raw VC-3 (SMPTE ST 2019-1): coding units one after another, a frame each, or two (a field each), indexed as IVF
// frames are. A coding unit's size is its header's (CUS) or its compression ID's; failing both, it ends where the
// next one's header is found. Anything between units that isn't one of the stream's (another compression ID's, or
// damage) is skipped.

#define VC3_HEAD 8192 // enough for any coding unit's header (its row table: 0x170 + 4 bytes a row of macroblocks)

static uint32_t vc3_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Where the next coding unit of compression ID `cid` starts (its header found from `from` on), or the file's end
static uint64_t vc3_find_next(HANDLE f, uint64_t from, uint64_t end, uint32_t cid, uint8_t *buf)
{
    const uint32_t chunk = 1u << 20;
    for (uint64_t at = from; at + 0x2c <= end; at += chunk - 0x2c) {
        uint32_t n = (uint32_t)RT_MIN((uint64_t)chunk, end - at);
        if (!read_at(f, at, buf, n))
            break;
        for (uint32_t i = 0; i + 0x2c <= n; i++) {
            uint32_t hs = vc3_be32(buf + i);
            if (hs >= 0x280 && hs < VC3_HEAD && buf[i + 4] >= 1 && buf[i + 4] <= 5 && (buf[i + 5] & 3) &&
                vc3_be32(buf + i + 0x28) == cid)
                return at + i;
        }
        if (n < chunk)
            break;
    }
    return end;
}

static bool vc3_add(Demux *d, uint32_t *cap, uint64_t at, uint64_t size)
{
    if (d->frame_count == *cap) {
        *cap = *cap ? 2 * *cap : 256;
        IvfFrame *bigger = rt_realloc(d->frames, *cap * sizeof(IvfFrame));
        if (!bigger)
            return false;
        d->frames = bigger;
    }
    d->frames[d->frame_count++] = (IvfFrame){ at, (uint32_t)size, 0, true };
    return true;
}

// 1: a raw VC-3 file (its first bytes a coding unit's header we know), indexed; 0: not one; -1: one we can't read
// here (err says why)
static int vc3_open(Demux *d, const wchar_t *path, DemuxKind kind, char *err, size_t errcap)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    LARGE_INTEGER fsize;
    GetFileSizeEx(f, &fsize);
    uint64_t end = (uint64_t)fsize.QuadPart;
    uint8_t *h = rt_alloc(VC3_HEAD);
    uint32_t got = (uint32_t)RT_MIN((uint64_t)VC3_HEAD, end);
    Vc3Info info;
    if (!h || got < 0x280 || !read_at(f, 0, h, got) || !vc3_frame_info(h, got, &info)) {
        rt_free(h);
        CloseHandle(f);
        return 0;
    }
    d->ivf = f;
    if (kind != DEMUX_VIDEO) {
        rt_free(h);
        rt_strcpy(err, errcap, kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        return -1;
    }
    uint8_t *buf = rt_alloc(1u << 20);
    uint32_t cap = 0;
    uint64_t pos = 0, field_at = 0;
    bool field = false; // a frame's first coding unit at field_at, a field's, its frame going on to the next unit
    int opener = 0;     // the field a frame's units start with: FFC 2 (the first field), or 3 where a writer labels
                        // its top fields so (as the first field-coded unit in the file has it)
    bool ok = buf != NULL;
    while (ok && pos + 0x280 <= end) {
        got = (uint32_t)RT_MIN((uint64_t)VC3_HEAD, end - pos);
        size_t last = 0, size = read_at(f, pos, h, got) ? vc3_unit_size(h, got, &last) : 0;
        if (!last || vc3_be32(h + 0x28) != info.cid) { // not a coding unit of the stream's: on to the next one
            pos = vc3_find_next(f, pos + 1, end, info.cid, buf);
            continue;
        }
        int ffc = h[5] & 3;
        if (!opener && (ffc == 2 || ffc == 3) && info.cid != 1260)
            opener = ffc;
        uint64_t next = size && pos + size <= end ? pos + size : vc3_find_next(f, pos + last + 1, end, info.cid, buf);
        if (field && ffc != 5 - opener) { // a frame's first field without the other: a frame on its own
            ok = vc3_add(d, &cap, field_at, pos - field_at);
            field = false;
        }
        if (opener && ffc == opener) {
            field = true;
            field_at = pos;
        } else if (ffc < 2 || field) { // (a field without the one before it: skipped)
            uint64_t at = field ? field_at : pos;
            ok = ok && vc3_add(d, &cap, at, next - at);
            field = false;
        }
        pos = next;
    }
    if (ok && field)
        vc3_add(d, &cap, field_at, pos - field_at);
    rt_free(buf);
    rt_free(h);
    uint32_t n = d->frame_count;
    if (!n) {
        rt_strcpy(err, errcap, "VC-3 file without whole frames");
        return -1;
    }
    DemuxTrack *t = &d->track;
    t->codec = DEMUX_VC3;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), info.cid >= 1270 ? "VC-3 (DNxHR)" : "VC-3 (DNxHD)");
    t->width = (uint16_t)info.width;
    t->height = (uint16_t)info.height;
    t->frame_duration = HNS_PER_SEC / 25; // (a raw stream says nothing of its rate)
    for (uint32_t i = 0; i < n; i++)
        d->frames[i].pts = (int64_t)i * t->frame_duration;
    t->duration = (int64_t)n * t->frame_duration;
    t->packet_count = n;
    return 1;
}

// ---------------------------------------------------------------------------
// Raw HEVC and H.264 byte streams (Annex B)

#define ES_CHUNK (1u << 20)
#define ES_MAX_UNIT (64u << 20)

// NAL unit types that start an access unit when they follow its pictures'
// slices (7.4.2.4.4): VPS, SPS, PPS, access unit delimiter, prefix SEI, and
// the reserved 41..44 and unspecified 48..55.
static bool es_starts_unit(int type)
{
    return (type >= 32 && type <= 35) || type == 39 || (type >= 41 && type <= 44) || (type >= 48 && type <= 55);
}

// H.264's (7.4.1.2.3): access unit delimiter, SPS, PPS, SEI, and 14..18.
static bool avc_starts_unit(int type)
{
    return (type >= 6 && type <= 9) || (type >= 14 && type <= 18);
}

static bool es_add_unit(Demux *d, uint32_t *cap, uint64_t offset, uint64_t end, bool key)
{
    if (end - offset > ES_MAX_UNIT)
        return false;
    if (d->frame_count == *cap) {
        *cap = *cap ? *cap * 2 : 256;
        IvfFrame *bigger = rt_realloc(d->frames, *cap * sizeof(IvfFrame));
        if (!bigger)
            return false;
        d->frames = bigger;
    }
    d->frames[d->frame_count++] = (IvfFrame){ offset, (uint32_t)(end - offset), 0, key };
    return true;
}

// Appends a parameter set NAL unit to an hvcC array of its type.
static void es_keep_ps(uint8_t *ps, uint32_t *ps_size, uint32_t cap, const uint8_t *nal, uint32_t n)
{
    if (*ps_size + 2 + n > cap)
        return;
    ps[(*ps_size)++] = (uint8_t)(n >> 8);
    ps[(*ps_size)++] = (uint8_t)n;
    memcpy(ps + *ps_size, nal, n);
    *ps_size += n;
}

// An H.264 SPS or PPS at [start, end) of the file, parsed into hp (buf: room for it and its RBSP). True if it is
// a PPS with slice groups.
static bool avc_parse_ps(HANDLE f, H264Params *hp, uint8_t **buf, uint32_t *cap, uint64_t start, uint64_t end, int type)
{
    if (end <= start || end - start > (1u << 20))
        return false;
    uint32_t n = (uint32_t)(end - start);
    if (2 * n > *cap) {
        rt_free(*buf);
        *cap = 2 * n + 64;
        *buf = rt_alloc(*cap);
        if (!*buf) {
            *cap = 0;
            return false;
        }
    }
    if (!read_at(f, start, *buf, n))
        return false;
    size_t m = bits_unescape(*buf, n, *buf + n);
    if (type == H264_NAL_SPS) {
        h264_parse_sps(hp, *buf + n, m);
        return false;
    }
    if (m < 2 || !h264_parse_pps(hp, *buf + n, m))
        return false;
    Bits b;
    bits_init(&b, *buf + n + 1, m - 1);
    uint32_t id = bits_ue(&b); // pic_parameter_set_id, which the parse checked
    return id < H264_MAX_PPS && hp->pps[id].num_slice_groups > 1;
}

// A raw H.264 stream's track, once indexed: an avcC (ISO/IEC 14496-15 5.3.3.1, 4-byte NAL unit lengths) with
// the SPS (ps[1]) and PPS (ps[2]) found before the first picture. Frees ps.
static int avc_finish(Demux *d, uint8_t *ps[3], const uint32_t ps_size[3], const uint32_t ps_count[3], char *err,
                      size_t errcap)
{
    uint32_t cfg_size = 7 + ps_size[1] + ps_size[2];
    d->config = ps_count[1] && ps_size[1] >= 6 ? rt_alloc(cfg_size) : NULL;
    if (d->config) {
        uint8_t *c = d->config;
        c[0] = 1;
        memcpy(c + 1, ps[1] + 3, 3); // profile, compatibility, level: the first SPS's (after its length and header)
        c[4] = 0xfc | 3;
        c[5] = (uint8_t)(0xe0 | RT_MIN(ps_count[1], 31u));
        memcpy(c + 6, ps[1], ps_size[1]);
        c[6 + ps_size[1]] = (uint8_t)RT_MIN(ps_count[2], 255u);
        memcpy(c + 7 + ps_size[1], ps[2], ps_size[2]);
    }
    for (int k = 0; k < 3; k++)
        rt_free(ps[k]);
    if (!d->frame_count || !d->config) {
        rt_strcpy(err, errcap, "H.264 stream without pictures or an SPS");
        return -1;
    }
    DemuxTrack *t = &d->track;
    t->codec = DEMUX_H264;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), "H.264 (Annex B)");
    t->config = d->config;
    t->config_size = cfg_size;
    t->frame_duration = HNS_PER_SEC / 25; // the VUI's timing isn't read: conformance streams are 25 Hz or so
    t->no_pts = true;
    // Each unit's pts holds its length in fields (es_open): a field picture
    // lasts half a frame, so that field pairs take a frame's time, as they
    // come out of the decoder.
    int64_t halves = 0;
    for (uint32_t i = 0; i < d->frame_count; i++) {
        int64_t n = d->frames[i].pts ? d->frames[i].pts : 2;
        d->frames[i].pts = halves * t->frame_duration / 2;
        halves += n;
    }
    t->duration = halves * t->frame_duration / 2;
    t->packet_count = d->frame_count;
    d->es_resync = true;
    return 1;
}

// 1: a raw HEVC or H.264 stream, indexed; 0: not one; -1: one we can't read.
static int es_open(Demux *d, const wchar_t *path, DemuxKind kind, char *err, size_t errcap)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    // It starts with a start code and an HEVC VPS, SPS, access unit delimiter or SEI, or (H.264) an SPS, access
    // unit delimiter or SEI.
    uint8_t h[8];
    int at = -1;
    if (read_at(f, 0, h, 8))
        at = !h[0] && !h[1] && h[2] == 1 ? 3 : !h[0] && !h[1] && !h[2] && h[3] == 1 ? 4 : -1;
    int first = at > 0 ? h[at] >> 1 & 0x3f : -1, first_avc = at > 0 ? h[at] & 31 : -1;
    bool hevc = at > 0 && !(h[at] & 0x81) && (h[at + 1] & 7) && (first == 32 || first == 33 || first == 35 || first == 39);
    bool avc = !hevc && at > 0 && !(h[at] & 0x80) && (first_avc == 7 || first_avc == 9 || first_avc == 6);
    if (!hevc && !avc) {
        CloseHandle(f);
        return 0;
    }
    d->es = f;
    if (kind != DEMUX_VIDEO) {
        rt_strcpy(err, errcap, kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        return -1;
    }
    LARGE_INTEGER fsize;
    GetFileSizeEx(f, &fsize);
    uint64_t size = (uint64_t)fsize.QuadPart;

    // Find every start code and the NAL unit after it; parameter sets before
    // the first picture also go into the hvcC (H.264: the avcC's SPS and PPS
    // arrays, kept in ps[1] and ps[2]).
    uint8_t *buf = rt_alloc(ES_CHUNK + 16);
    enum { PS_CAP = 16384 };
    uint8_t *ps[3] = { rt_alloc(PS_CAP), rt_alloc(PS_CAP), rt_alloc(PS_CAP) }; // VPS, SPS, PPS arrays
    uint32_t ps_size[3] = { 0 }, ps_count[3] = { 0 }, cap = 0;
    if (!buf || !ps[0] || !ps[1] || !ps[2]) {
        rt_free(buf);
        for (int i = 0; i < 3; i++)
            rt_free(ps[i]);
        rt_strcpy(err, errcap, "out of memory");
        return -1;
    }
    uint64_t unit_start = 0, nal_start = 0; // file offsets: the unit's first start code, the current NAL unit's
    bool unit_vcl = false, unit_key = false, in_nal = false, seen_vcl = false, ok = true;
    bool unit_field = false; // H.264: the unit's picture is a field (avc_finish times it as half a frame)
    int nal_type = -1;
    // H.264: the parameter sets as they come, so that the slice headers tell where each picture starts
    // (7.4.1.2.4; with arbitrary slice order a picture's first slice needn't start at macroblock 0)
    H264Params *hp = avc ? rt_alloc(sizeof(H264Params)) : NULL;
    uint8_t *ps_buf = NULL;
    uint32_t ps_cap = 0;
    H264PicId pic_id;
    bool have_id = false;
    int has_mb0 = 0; // the colour planes (bits) where a slice of the picture starts at macroblock 0
    for (uint64_t base = 0; base < size && ok;) {
        uint32_t n = (uint32_t)RT_MIN((uint64_t)ES_CHUNK + 16, size - base);
        if (!read_at(f, base, buf, n))
            break;
        bool last = base + n >= size;
        uint32_t limit = last ? n : n - 16; // start codes past this are found in the next chunk
        for (uint32_t i = 0; i + 2 < limit + (last ? 0 : 2) && i < limit; i++) {
            if (buf[i] || buf[i + 1] || buf[i + 2] != 1 || i + 5 > n)
                continue;
            uint64_t sc = base + i; // the NAL unit before ends here (less trailing zeros)
            if (i && !buf[i - 1])
                sc--; // four-byte start code
            int type = avc ? buf[i + 3] & 31 : buf[i + 3] >> 1 & 0x3f;
            bool vcl = avc ? type >= 1 && type <= 5 : type < 32;
            // (H.264's data partitions B and C have no slice header: they go with their partition A's picture)
            bool header = vcl && (!avc || (type != H264_NAL_DPB && type != H264_NAL_DPC));
            bool first_slice = header && (buf[i + (avc ? 4 : 5)] & 0x80); // first_mb_in_slice / first_slice_segment_in_pic_flag
            // The parameter sets before the first picture, for the hvcC or avcC (their bytes are in this chunk
            // when they're short, which parameter sets are)
            int kind_ps = avc ? (nal_type == 7 ? 1 : nal_type == 8 ? 2 : -1) : nal_type >= 32 && nal_type <= 34 ? nal_type - 32 : -1;
            if (in_nal && !seen_vcl && kind_ps >= 0 && nal_start >= base) {
                uint64_t end = sc;
                while (end > nal_start && !buf[end - 1 - base])
                    end--;
                es_keep_ps(ps[kind_ps], &ps_size[kind_ps], PS_CAP, buf + (nal_start - base), (uint32_t)(end - nal_start));
                ps_count[kind_ps]++;
            }
            if (hp && in_nal && (nal_type == H264_NAL_SPS || nal_type == H264_NAL_PPS)
                && avc_parse_ps(f, hp, &ps_buf, &ps_cap, nal_start, sc, nal_type))
                d->track.avc_slice_groups = true;
            bool new_pic = first_slice, pic_field = false;
            if (hp && header) { // the slice header's first fields (from the file when they run past the chunk)
                uint8_t head[64], rbsp[64];
                uint64_t at = base + i + 3;
                uint32_t hn = (uint32_t)RT_MIN((uint64_t)sizeof(head), size - at);
                bool got = i + 3 + hn <= n ? (memcpy(head, buf + i + 3, hn), true) : read_at(f, at, head, hn);
                H264PicId id;
                if (got && h264_parse_pic_id(hp, rbsp, bits_unescape(head, hn, rbsp), &id)) {
                    int bit = 1 << (id.colour_plane_id & 3);
                    new_pic = !have_id || h264_new_picture(&pic_id, &id)
                           || (id.first_mb == 0 && !id.redundant_pic_cnt && (has_mb0 & bit));
                    if (new_pic) {
                        pic_id = id;
                        have_id = true;
                        has_mb0 = 0;
                    }
                    if (id.first_mb == 0 && !id.redundant_pic_cnt)
                        has_mb0 |= bit;
                    pic_field = id.field_pic;
                }
            }
            if (unit_vcl && (new_pic || (avc ? avc_starts_unit(type) : es_starts_unit(type)))) {
                ok = es_add_unit(d, &cap, unit_start, sc, unit_key);
                if (ok)
                    d->frames[d->frame_count - 1].pts = unit_field ? 1 : 2; // fields, for avc_finish
                unit_start = sc;
                unit_vcl = unit_key = false;
            }
            if (header && new_pic)
                unit_field = pic_field;
            if (!in_nal)
                unit_start = sc;
            unit_vcl = unit_vcl || vcl;
            unit_key = unit_key || (avc ? type == 5 : type >= 16 && type <= 23);
            seen_vcl = seen_vcl || vcl;
            in_nal = true;
            nal_type = type;
            nal_start = base + i + 3;
            i += 2;
        }
        if (last)
            break;
        base += limit;
    }
    if (ok && in_nal && unit_vcl && es_add_unit(d, &cap, unit_start, size, unit_key))
        d->frames[d->frame_count - 1].pts = unit_field ? 1 : 2;
    rt_free(buf);
    h264_params_free(hp);
    rt_free(hp);
    rt_free(ps_buf);

    if (avc) // the avcC
        return avc_finish(d, ps, ps_size, ps_count, err, errcap);
    // hvcC (ISO/IEC 14496-15 8.3.3.1): the fields before the arrays aren't
    // read by our decoders; 4-byte NAL unit lengths.
    uint32_t cfg_size = 23;
    for (int k = 0; k < 3; k++)
        cfg_size += ps_count[k] ? 3 + ps_size[k] : 0;
    d->config = rt_alloc(cfg_size);
    if (d->config) {
        uint8_t *c = d->config;
        c[0] = 1;
        c[21] = 0xfc | 3;
        uint8_t *p = c + 23;
        for (int k = 0; k < 3; k++) {
            if (!ps_count[k])
                continue;
            c[22]++;
            *p++ = (uint8_t)(0x80 | (32 + k));
            *p++ = (uint8_t)(ps_count[k] >> 8);
            *p++ = (uint8_t)ps_count[k];
            memcpy(p, ps[k], ps_size[k]);
            p += ps_size[k];
        }
    }
    for (int k = 0; k < 3; k++)
        rt_free(ps[k]);
    if (!d->frame_count || !d->config || !ps_count[1]) {
        rt_strcpy(err, errcap, "HEVC stream without pictures or an SPS");
        return -1;
    }
    DemuxTrack *t = &d->track;
    t->codec = DEMUX_HEVC;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), "HEVC (Annex B)");
    t->config = d->config;
    t->config_size = cfg_size;
    t->frame_duration = HNS_PER_SEC / 25; // the VUI's timing isn't read: conformance streams are 25 Hz or so
    t->no_pts = true;
    for (uint32_t i = 0; i < d->frame_count; i++)
        d->frames[i].pts = (int64_t)i * t->frame_duration;
    t->duration = (int64_t)d->frame_count * t->frame_duration;
    t->packet_count = d->frame_count;
    d->es_resync = true;
    return 1;
}

// A raw MPEG-1/2 video stream (.m1v, .m2v): it starts with a sequence
// header. Units are pictures with the headers before them; I pictures are
// where decoding can start. 1: indexed; 0: not one.
static int mpv_open(Demux *d, const wchar_t *path, DemuxKind kind, char *err, size_t errcap)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return 0;
    // A sequence header first, after any zero stuffing
    uint8_t head[1024], *h = NULL;
    if (read_at(f, 0, head, sizeof(head))) {
        uint32_t z = 0;
        while (z < sizeof(head) - 12 && !head[z])
            z++;
        if (z >= 2 && head[z] == 1 && head[z + 1] == 0xb3)
            h = head + z - 2;
    }
    if (!h) {
        CloseHandle(f);
        return 0;
    }
    d->es = f;
    d->es_mpeg = true;
    if (kind != DEMUX_VIDEO) {
        rt_strcpy(err, errcap, kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        return -1;
    }
    LARGE_INTEGER fsize;
    GetFileSizeEx(f, &fsize);
    uint64_t size = (uint64_t)fsize.QuadPart;
    static const int rates[9][2] = { { 30, 1 }, { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 },
                                     { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
    int frc = h[7] & 15;
    if (frc < 1 || frc > 8)
        frc = 0;
    DemuxTrack *t = &d->track;
    t->width = (uint16_t)(h[4] << 4 | h[5] >> 4);
    t->height = (uint16_t)((h[5] & 15) << 8 | h[6]);
    t->frame_duration = rt_muldiv64(HNS_PER_SEC, rates[frc][1], rates[frc][0]);

    uint8_t *buf = rt_alloc(ES_CHUNK + 16);
    if (!buf) {
        rt_strcpy(err, errcap, "out of memory");
        return -1;
    }
    uint32_t cap = 0;
    uint64_t unit_start = (uint64_t)(h - head);
    bool have_pic = false, key = false, ok = true;
    int64_t halves = 0; // frames shown, in fields: field pictures count one, frame pictures two
    int structure = 3;
    for (uint64_t base = 0; base < size && ok;) {
        uint32_t n = (uint32_t)RT_MIN((uint64_t)ES_CHUNK + 16, size - base);
        if (!read_at(f, base, buf, n))
            break;
        bool last = base + n >= size;
        uint32_t limit = last ? n : n - 16;
        for (uint32_t i = 0; i < limit; i++) {
            if (buf[i] || buf[i + 1] || buf[i + 2] != 1 || i + 9 > n)
                continue;
            int code = buf[i + 3];
            if ((code == 0xb3 || code == 0xb8 || code == 0x00 || code == 0xb7) && have_pic) {
                ok = es_add_unit(d, &cap, unit_start, base + i, key);
                halves += structure == 3 ? 2 : 1;
                unit_start = base + i;
                have_pic = key = false;
                structure = 3;
            }
            if (code == 0x00) {
                have_pic = true;
                key = ((buf[i + 5] >> 3) & 7) == 1;
            } else if (code == 0xb5 && (buf[i + 4] >> 4) == 8) { // picture coding extension
                structure = buf[i + 6] & 3;
            }
            i += 3;
        }
        if (last)
            break;
        base += limit;
    }
    if (ok && have_pic) {
        es_add_unit(d, &cap, unit_start, size, key);
        halves += structure == 3 ? 2 : 1;
    }
    rt_free(buf);
    if (!d->frame_count) {
        rt_strcpy(err, errcap, "MPEG video stream without pictures");
        return -1;
    }
    t->codec = DEMUX_MPEG2V;
    rt_strcpy(t->codec_name, sizeof(t->codec_name), "MPEG video (elementary stream)");
    t->no_pts = true;
    int64_t pos = 0;
    for (uint32_t i = 0; i < d->frame_count; i++) { // decode order: roughly where each picture is
        d->frames[i].pts = pos;
        pos += t->frame_duration * halves / (2 * (int64_t)d->frame_count);
    }
    t->duration = t->frame_duration * halves / 2;
    t->packet_count = d->frame_count;
    d->es_resync = true;
    return 1;
}

// An access unit's NAL units with 4-byte lengths in place of start codes.
static bool es_read(Demux *d, DemuxPacket *p)
{
    if (d->next >= d->frame_count)
        return false;
    uint32_t idx = d->next++;
    const IvfFrame *f = &d->frames[idx];
    uint32_t out_cap = f->size + f->size / 2 + 16;
    if (d->raw_cap < f->size || d->sample_cap < out_cap) {
        rt_free(d->raw);
        rt_free(d->sample);
        d->raw = rt_alloc(f->size);
        d->sample = rt_alloc(out_cap);
        d->raw_cap = d->raw ? f->size : 0;
        d->sample_cap = d->sample ? out_cap : 0;
        if (!d->raw || !d->sample)
            return false;
    }
    if (!read_at(d->es, f->offset, d->raw, f->size))
        return false;
    if (d->es_mpeg) { // MPEG video: the picture as it is
        p->data = d->raw;
        p->size = f->size;
        p->pts = d->es_resync ? f->pts : DEMUX_NO_PTS;
        p->duration = d->track.frame_duration;
        p->sync = f->key;
        d->es_resync = false;
        return true;
    }
    const uint8_t *r = d->raw;
    uint32_t n = f->size, o = 0, i = 0;
    while (i + 3 <= n) {
        if (r[i] || r[i + 1] || r[i + 2] != 1) {
            i++;
            continue;
        }
        uint32_t start = i + 3, end = start;
        while (end + 3 <= n && (r[end] || r[end + 1] || r[end + 2] != 1))
            end++;
        if (end + 3 > n)
            end = n;
        i = end;
        while (end > start && !r[end - 1]) // trailing zeros and the next four-byte start code's
            end--;
        uint32_t len = end - start;
        if (!len || o + 4 + len > d->sample_cap)
            continue;
        d->sample[o] = (uint8_t)(len >> 24);
        d->sample[o + 1] = (uint8_t)(len >> 16);
        d->sample[o + 2] = (uint8_t)(len >> 8);
        d->sample[o + 3] = (uint8_t)len;
        memcpy(d->sample + o + 4, r + start, len);
        o += 4 + len;
    }
    p->data = d->sample;
    p->size = o;
    p->pts = d->es_resync ? f->pts : DEMUX_NO_PTS;
    p->duration = d->track.frame_duration;
    p->sync = f->key;
    d->es_resync = false;
    return true;
}

// The DecoderConfigDescriptor's objectTypeIndication and the
// DecoderSpecificInfo inside an 'esds' box (ISO/IEC 14496-1 7.2.6).
static bool find_asc(const uint8_t *p, uint32_t size, const uint8_t **asc, uint32_t *asc_size, int *oti)
{
    const uint8_t *end = p + size;
    p += 4; // version, flags
    while (p < end) {
        int tag = *p++;
        uint32_t len = 0;
        for (int i = 0; i < 4 && p < end; i++) {
            uint8_t c = *p++;
            len = len << 7 | (c & 0x7f);
            if (!(c & 0x80))
                break;
        }
        if (len > (size_t)(end - p))
            return false;
        if (tag == 3) { // ES_Descriptor: skip its header, descend
            if (len < 3)
                return false;
            int flags = p[2];
            p += 3;
            if (flags & 0x80)
                p += 2; // dependsOn_ES_ID
            if (flags & 0x40 && p < end)
                p += 1 + *p; // URL
            if (flags & 0x20)
                p += 2; // OCR_ES_Id
            continue;
        }
        if (tag == 4) { // DecoderConfigDescriptor: descend into its descriptors
            if (len < 13)
                return false;
            *oti = p[0];
            *asc = NULL;
            *asc_size = 0;
            p += 13;
            continue;
        }
        if (tag == 5) { // DecoderSpecificInfo
            *asc = p;
            *asc_size = len;
            return true;
        }
        p += len;
    }
    return *oti != 0;
}

static void set_config(Demux *d, const uint8_t *data, uint32_t size)
{
    d->track.config = data;
    d->track.config_size = size;
}

// The codec of an MP4 track, and its configuration in our layout.
static void mp4_codec(Demux *d)
{
    Mp4Track *mt = d->mt;
    DemuxTrack *t = &d->track;
    uint32_t c = mt->codec;
    rt_snprintf(t->codec_name, sizeof(t->codec_name), "%c%c%c%c", (char)(c >> 24), (char)(c >> 16), (char)(c >> 8),
                (char)c);
    const uint8_t *cfg = mt->config;
    uint32_t n = mt->config_size;
    PcmFormat pcm;
    if (mp4_pcm_format(mt, &pcm)) {
        if ((d->config = rt_alloc(sizeof(pcm)))) {
            memcpy(d->config, &pcm, sizeof(pcm));
            t->codec = DEMUX_PCM;
            set_config(d, d->config, sizeof(pcm));
        }
        return;
    }
    switch (c) {
    case MP4_FOURCC('a', 'v', 'c', '1'):
    case MP4_FOURCC('a', 'v', 'c', '3'):
        if (cfg) {
            t->codec = DEMUX_H264;
            set_config(d, cfg, n);
        }
        break;
    case MP4_FOURCC('h', 'v', 'c', '1'):
    case MP4_FOURCC('h', 'e', 'v', '1'):
        if (cfg) {
            t->codec = DEMUX_HEVC;
            set_config(d, cfg, n);
        }
        break;
    case MP4_FOURCC('v', 'p', '0', '9'):
        t->codec = DEMUX_VP9;
        break;
    case MP4_FOURCC('s', '2', '6', '3'): // 3GPP's H.263 (TS 26.244: its d263 box holds no decoder configuration)
    case MP4_FOURCC('h', '2', '6', '3'): // QuickTime's
    case MP4_FOURCC('H', '2', '6', '3'):
        t->codec = DEMUX_H263;
        break;
    case MP4_FOURCC('d', 'v', 'c', ' '): // QuickTime's DV (525/60), DV (625/50), DVCPRO (625/50): whole DIF frames
    case MP4_FOURCC('d', 'v', 'c', 'p'):
    case MP4_FOURCC('d', 'v', 'p', 'p'):
    case MP4_FOURCC('d', 'v', '5', 'n'): // DVCPRO50 (525/60, 625/50)
    case MP4_FOURCC('d', 'v', '5', 'p'):
    case MP4_FOURCC('d', 'v', 'h', '5'): // DVCPRO HD: 1080/50i, 1080/60i, 720/50p, 720/60p (and 1080 at 24 and 25)
    case MP4_FOURCC('d', 'v', 'h', '6'):
    case MP4_FOURCC('d', 'v', 'h', 'q'):
    case MP4_FOURCC('d', 'v', 'h', 'p'):
    case MP4_FOURCC('d', 'v', 'h', '2'):
    case MP4_FOURCC('d', 'v', 'h', '3'):
        t->codec = DEMUX_DV;
        break;
    case MP4_FOURCC('A', 'V', 'd', 'n'): // VC-3: Avid DNxHD, DNxHR
    case MP4_FOURCC('A', 'V', 'd', 'h'):
        t->codec = DEMUX_VC3;
        break;
    case MP4_FOURCC('a', 'p', 'c', 'o'): // Apple ProRes: 422 Proxy, LT, 422, HQ, 4444, 4444 XQ
    case MP4_FOURCC('a', 'p', 'c', 's'):
    case MP4_FOURCC('a', 'p', 'c', 'n'):
    case MP4_FOURCC('a', 'p', 'c', 'h'):
    case MP4_FOURCC('a', 'p', '4', 'h'):
    case MP4_FOURCC('a', 'p', '4', 'x'):
        t->codec = DEMUX_PRORES;
        break;
    case MP4_FOURCC('d', 'v', 'c', 'a'): // QuickTime's DV sound: whole DIF frames, one a packet (mp4.c)
        t->codec = DEMUX_DVAUDIO;
        break;
    case MP4_FOURCC('j', 'p', 'e', 'g'): // QuickTime's Photo JPEG, and Motion JPEG format A (a JPEG a field)
    case MP4_FOURCC('m', 'j', 'p', 'a'):
        t->codec = DEMUX_MJPEG;
        break;
    case MP4_FOURCC('a', 'v', '0', '1'):
        t->codec = DEMUX_AV1;
        if (cfg)
            set_config(d, cfg, n);
        break;
    case MP4_FOURCC('m', 'p', '4', 'a'): {
        const uint8_t *asc = NULL;
        uint32_t asc_size = 0;
        int oti = 0;
        if (!cfg || n < 4 || !find_asc(cfg, n, &asc, &asc_size, &oti))
            break;
        if ((oti == 0x40 || (oti >= 0x66 && oti <= 0x68)) && asc) { // MPEG-4 audio, MPEG-2 AAC
            t->codec = DEMUX_AAC;
            set_config(d, asc, asc_size);
        } else if (oti == 0x69 || oti == 0x6B) { // MPEG-2 and MPEG-1 audio
            t->codec = DEMUX_MP3;
        }
        rt_snprintf(t->codec_name, sizeof(t->codec_name), "mp4a, object type 0x%02x", oti);
    } break;
    case MP4_FOURCC('.', 'm', 'p', '3'):
        t->codec = DEMUX_MP3;
        break;
    case MP4_FOURCC('m', 'p', '4', 'v'): { // MPEG-1 and MPEG-2 video, and MPEG-4 Part 2 (object type 0x20)
        const uint8_t *dsi = NULL;
        uint32_t dsi_size = 0;
        int oti = 0;
        if (cfg && n >= 4 && find_asc(cfg, n, &dsi, &dsi_size, &oti) && ((oti >= 0x60 && oti <= 0x65) || oti == 0x6a)) {
            t->codec = DEMUX_MPEG2V;
            if (dsi)
                set_config(d, dsi, dsi_size);
        } else if (cfg && n >= 4 && oti == 0x20) {
            t->codec = DEMUX_MPEG4V; // its headers (the decoder specific info), if given
            if (dsi)
                set_config(d, dsi, dsi_size);
        }
        rt_snprintf(t->codec_name, sizeof(t->codec_name), "mp4v, object type 0x%02x", oti);
    } break;
    case MP4_FOURCC('v', 'c', '-', '1'): // SMPTE RP 2025: dvc1 holds an Advanced profile stream's sequence header and
                                         // entry point behind their start codes, after its own fields; samples are frames
        for (uint32_t i = 0; cfg && i + 5 <= n; i++)
            if (!cfg[i] && !cfg[i + 1] && cfg[i + 2] == 1 && cfg[i + 3] == 0x0f && cfg[i + 4] >> 6 == 3) {
                t->codec = DEMUX_WVC1;
                set_config(d, cfg + i, n - i);
                break;
            }
        break;
    case MP4_FOURCC('a', 'c', '-', '3'): // ETSI TS 102 366 Annex F: whole syncframes; dac3/dec3 aren't needed
    case MP4_FOURCC('e', 'c', '-', '3'):
        t->codec = DEMUX_AC3;
        break;
    case MP4_FOURCC('d', 't', 's', 'c'): // ETSI TS 102 114 Annex E: frames with their syncwords; a core is what we read
    case MP4_FOURCC('d', 't', 's', 'h'):
    case MP4_FOURCC('d', 't', 's', 'l'):
        t->codec = DEMUX_DTS;
        break;
    case MP4_FOURCC('O', 'p', 'u', 's'): // dOps (Opus in ISOBMFF 4.3.2): OpusHead's fields, big-endian
        if (cfg && n >= 11 && (d->config = rt_alloc(n + 8))) {
            uint8_t *h = d->config;
            memcpy(h, "OpusHead", 8);
            h[8] = 1;
            h[9] = cfg[1];
            h[10] = cfg[3], h[11] = cfg[2];                                     // pre-skip
            h[12] = cfg[7], h[13] = cfg[6], h[14] = cfg[5], h[15] = cfg[4];     // input sample rate
            h[16] = cfg[9], h[17] = cfg[8];                                     // output gain
            memcpy(h + 18, cfg + 10, n - 10);                                   // mapping family and table
            t->codec = DEMUX_OPUS;
            set_config(d, h, n + 8);
        }
        break;
    case MP4_FOURCC('f', 'L', 'a', 'C'): // dfLa: a full box around FLAC's metadata blocks
        if (cfg && n > 4 && (d->config = rt_alloc(n))) {
            memcpy(d->config, "fLaC", 4);
            memcpy(d->config + 4, cfg + 4, n - 4);
            t->codec = DEMUX_FLAC;
            set_config(d, d->config, n);
        }
        break;
    case MP4_FOURCC('t', 'x', '3', 'g'):
        if (mp4_is_text(mt->handler)) {
            t->codec = DEMUX_TX3G;
            if (cfg)
                set_config(d, cfg, n);
        }
        break;
    case MP4_FOURCC('w', 'v', 't', 't'):
        if (mp4_is_text(mt->handler)) {
            t->codec = DEMUX_WVTT;
            if (cfg)
                set_config(d, cfg, n);
        }
        break;
    default: { // QuickTime's names for MPEG-2 video, a picture a sample: HDV (hdv1-hdva), XDCAM HD and EX (xdv1-xdvf,
               // xdhd), XDCAM HD422 (xd5*, xdh2), IMX (mx3p-mx5n: D-10, 608 or 512 lines with the VBI above the
               // picture), Avid's IMX (AVmp), and others' (mp2v, m2v1)
        char a = (char)(c >> 24), b = (char)(c >> 16), e = (char)(c >> 8), f = (char)c;
        bool imx = a == 'm' && b == 'x' && e >= '3' && e <= '5' && (f == 'p' || f == 'n');
        if ((a == 'h' && b == 'd' && e == 'v') || (a == 'x' && b == 'd' && (e == 'v' || e == '5')) || imx ||
            c == MP4_FOURCC('x', 'd', 'h', 'd') || c == MP4_FOURCC('x', 'd', 'h', '2') ||
            c == MP4_FOURCC('A', 'V', 'm', 'p') || c == MP4_FOURCC('m', 'p', '2', 'v') ||
            c == MP4_FOURCC('m', '2', 'v', '1')) {
            t->codec = DEMUX_MPEG2V;
            if (imx) // the picture is below the VBI lines (ST 356: 32 of 608, 26 of 512)
                t->crop_top = f == 'p' ? 32 : 26;
        }
    } break;
    }
}

static uint32_t kind_handler(DemuxKind kind)
{
    return kind == DEMUX_VIDEO       ? MP4_FOURCC('v', 'i', 'd', 'e')
           : kind == DEMUX_AUDIO     ? MP4_FOURCC('s', 'o', 'u', 'n')
           : kind == DEMUX_AUX_VIDEO ? MP4_FOURCC('a', 'u', 'x', 'v')
                                     : MP4_FOURCC('t', 'e', 'x', 't');
}

// Every MP4 track of the kind for the list; the default pick: the first, or
// for sound and subtitles the first enabled one if any is.
static int mp4_list(Demux *d, DemuxKind kind)
{
    DemuxTrack *t = &d->track;
    uint32_t handler = kind_handler(kind);
    int n = 0, pick = -1;
    for (Mp4Track *mt; n < DEMUX_MAX_TRACKS && (mt = mp4_nth_track(&d->mp4, handler, n)); n++) {
        Demux tmp;
        memset(&tmp.track, 0, sizeof(tmp.track));
        tmp.mt = mt;
        tmp.config = NULL;
        mp4_codec(&tmp);
        rt_free(tmp.config);
        DemuxTrackInfo *e = &t->list[n];
        memset(e, 0, sizeof(*e));
        e->codec = tmp.track.codec;
        rt_strcpy(e->codec_name, sizeof(e->codec_name), tmp.track.codec_name);
        rt_strcpy(e->lang, sizeof(e->lang), mt->lang);
        e->is_default = (mt->tkhd_flags & 1) != 0;
        e->channels = mt->channels;
        e->sample_rate = mt->sample_rate;
        if (pick < 0 && e->is_default && kind != DEMUX_VIDEO)
            pick = n;
    }
    t->count = n;
    return pick < 0 ? 0 : pick;
}

static int64_t floor_div(int64_t a, int64_t b) // (b > 0)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// floor(a / b + c / d), exactly (0 < b, d < 2^32)
static int64_t floor_sum(int64_t a, int64_t b, int64_t c, int64_t d)
{
    int64_t ia = floor_div(a, b), ic = floor_div(c, d);
    uint64_t fa = (uint64_t)(a - ia * b), fc = (uint64_t)(c - ic * d); // (0 <= fa < b, 0 <= fc < d)
    return ia + ic + (fa * (uint64_t)d + fc * (uint64_t)b >= (uint64_t)b * (uint64_t)d);
}

// A clean aperture (ISO/IEC 14496-12 12.1.4, QuickTime's 'clap') is centred on the picture's centre, (w - 1) / 2 and
// (h - 1) / 2, moved by the offsets: it starts at (w - its width) / 2 + the horizontal offset and ends its width
// further on, likewise down. Both edges are rounded down to whole pixels: a fraction of one at the left goes, one at
// the right stays (so DV's 702 54/59-pixel aperture shows 703 of 720).
bool demux_aperture_rect(const DemuxAperture *a, uint32_t w, uint32_t h, uint32_t rect[4])
{
    int64_t x, y, cw, ch;
    if (w >= 65536 || h >= 65536)
        return false;
    if (a->clap) {
        const int32_t *c = a->fractions;
        if (c[0] <= 0 || c[1] <= 0 || c[2] <= 0 || c[3] <= 0 || c[5] <= 0 || c[7] <= 0)
            return false;
        // (w - cw) / 2 + offset = (w * D - N) / 2D + offset, with the clean width N / D
        x = floor_sum((int64_t)w * c[1] - c[0], 2 * (int64_t)c[1], c[4], c[5]);
        y = floor_sum((int64_t)h * c[3] - c[2], 2 * (int64_t)c[3], c[6], c[7]);
        cw = floor_sum((int64_t)w * c[1] + c[0], 2 * (int64_t)c[1], c[4], c[5]) - x;
        ch = floor_sum((int64_t)h * c[3] + c[2], 2 * (int64_t)c[3], c[6], c[7]) - y;
    } else {
        const uint16_t *p = a->pixel_crop;
        if (!(p[0] | p[1] | p[2] | p[3]) || w != a->width || h != a->height)
            return false;
        x = p[0], y = p[1], cw = (int64_t)w - p[0] - p[2], ch = (int64_t)h - p[1] - p[3];
    }
    if (cw <= 0 || ch <= 0 || x < 0 || y < 0 || x + cw > w || y + ch > h || (cw == w && ch == h))
        return false;
    rect[0] = (uint32_t)x, rect[1] = (uint32_t)y, rect[2] = (uint32_t)cw, rect[3] = (uint32_t)ch;
    return true;
}

bool demux_aperture_par(const DemuxAperture *a, uint32_t w, uint32_t h, uint32_t par[2])
{
    uint64_t n, d;
    if (a->display[0] && a->display[1]) { // the track's size after PixelCrop is display[0] across, display[1] down
        uint32_t tw = a->width - a->pixel_crop[0] - a->pixel_crop[2], th = a->height - a->pixel_crop[1] - a->pixel_crop[3];
        if (a->width > a->pixel_crop[0] + a->pixel_crop[2] && a->height > a->pixel_crop[1] + a->pixel_crop[3])
            w = tw, h = th; // (not the picture as decoded: a track of 1088 lines for 1080 is the same shape)
        n = (uint64_t)a->display[0] * h, d = (uint64_t)a->display[1] * w;
    } else if (a->pasp[0] && a->pasp[1])
        n = a->pasp[0], d = a->pasp[1];
    else
        return false;
    if (!n || !d)
        return false;
    uint64_t x = n, y = d;
    while (y) {
        uint64_t t = x % y;
        x = y, y = t;
    }
    n /= x, d /= x;
    while (n > 0xFFFFFFFFu || d > 0xFFFFFFFFu)
        n = (n + 1) >> 1, d = (d + 1) >> 1;
    par[0] = (uint32_t)n, par[1] = (uint32_t)d;
    return true;
}

bool demux_aperture_any(const DemuxAperture *a)
{
    return a->clap || (a->pixel_crop[0] | a->pixel_crop[1] | a->pixel_crop[2] | a->pixel_crop[3]) ||
           (a->pasp[0] && a->pasp[1]) || (a->display[0] && a->display[1]);
}

bool demux_open(Demux **out, const wchar_t *path, DemuxKind kind, char *err, size_t errcap)
{
    return demux_open_track(out, path, kind, -1, err, errcap);
}

bool demux_open_track(Demux **out, const wchar_t *path, DemuxKind kind, int index, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    Demux *d = rt_alloc(sizeof(*d));
    if (!d)
        return false;
    if (kind == DEMUX_AUX_VIDEO) { // (only MP4 has them)
        if (!mp4_open(&d->mp4, path, err, errcap)) {
            rt_free(d);
            return false;
        }
        goto mp4;
    }
    int r = mkv_open(&d->mkv, path, kind, index, &d->track, err, errcap);
    bool subs = kind == DEMUX_SUBTITLE; // only Matroska, MP4 and MPEG streams (DVD's, Blu-ray's) carry ones we read
    if (r > 0) {
        d->container = mkv_doctype(d->mkv)[0] == 'w' ? "WebM" : "Matroska";
        *out = d;
        return true;
    }
    if (!r && !subs && (r = ivf_open(d, path, kind, err, errcap)) != 0) {
        d->container = "IVF";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = mpv_open(d, path, kind, err, errcap)) != 0) {
        d->container = "MPEG video";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = asf_open(&d->asf, path, kind, index, &d->track, err, errcap)) != 0) {
        d->container = "ASF";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = avi_open(&d->avi, path, kind, index, &d->track, err, errcap)) != 0) {
        d->container = "AVI";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = flv_open(&d->flv, path, kind, index, &d->track, err, errcap)) != 0) {
        d->container = "FLV";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = mxf_open(&d->mxf, path, kind, index, &d->track, err, errcap)) != 0) {
        d->container = "MXF";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = dv_open(d, path, kind, index, err, errcap)) != 0) {
        d->container = "raw DV";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && (r = vc3_open(d, path, kind, err, errcap)) != 0) {
        d->container = "raw VC-3";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && (r = mpegsys_open(&d->ps, path, kind, index, &d->track, err, errcap)) != 0) {
        d->container = d->ps ? mpegsys_container(d->ps) : "MPEG-PS";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (!r && !subs && (r = es_open(d, path, kind, err, errcap)) != 0) {
        d->container = d->track.codec == DEMUX_H264 ? "H.264" : "HEVC";
        if (r > 0) {
            *out = d;
            return true;
        }
        demux_close(d);
        return false;
    }
    if (r < 0 || !mp4_open(&d->mp4, path, err, errcap)) {
        rt_free(d);
        return false;
    }
mp4:
    d->container = "MP4";
    int pick = mp4_list(d, kind);
    if (index >= 0)
        pick = index;
    d->mt = mp4_nth_track(&d->mp4, kind_handler(kind), pick);
    if (!d->mt) {
        rt_strcpy(err, errcap, index >= 0 && d->track.count ? "no such track"
                               : kind == DEMUX_VIDEO ? "no video track" : kind == DEMUX_AUDIO ? "no audio track" : "no subtitle track");
        demux_close(d);
        return false;
    }
    Mp4Track *mt = d->mt;
    DemuxTrack *t = &d->track;
    t->index = pick;
    mp4_codec(d);
    t->duration = mt->duration;
    t->frame_duration = mt->sample_count ? mt->duration / mt->sample_count : 0;
    t->packet_count = mt->sample_count;
    t->width = mt->width;
    t->height = mt->height; // (IMX: the picture's, below the VBI, whichever the sample entry gives)
    if (t->crop_top && (mt->height == 608 || mt->height == 512))
        t->height = (uint16_t)(mt->height - t->crop_top);
    else if (mt->has_clap && !t->crop_top) { // (IMX's VBI lines: cropped already)
        t->aperture.clap = true;
        memcpy(t->aperture.fractions, mt->clap, sizeof(mt->clap));
    }
    t->aperture.width = t->width;
    t->aperture.height = t->height;
    t->aperture.pasp[0] = mt->pasp[0];
    t->aperture.pasp[1] = mt->pasp[1];
    t->rotation = mt->rotation;
    t->colr_primaries = mt->colr_primaries;
    t->colr_transfer = mt->colr_transfer;
    t->colr_matrix = mt->colr_matrix;
    t->colr_full_range = mt->colr_full_range;
    t->hdr_peak = mt->max_cll ? mt->max_cll : mt->mastering_max;
    t->sample_rate = mt->sample_rate;
    t->channels = mt->channels;
    *out = d;
    return true;
}

int demux_chapters(const wchar_t *path, int64_t *out, int cap)
{
    int n = 0;
    char err[128];
    if (dvd_is_path(path)) {
        DvdTitle *t = rt_alloc(sizeof(*t));
        if (t && dvd_open(path, dvd_chosen_title(), t, err, sizeof(err))) {
            for (int i = 0; i < t->nchapters && n < cap; i++)
                if (!n || t->chapter[i] > out[n - 1])
                    out[n++] = t->chapter[i];
            dvd_close(t);
        }
        rt_free(t);
        return n;
    }
    DemuxTrack *t = rt_alloc(sizeof(*t));
    if (!t)
        return 0;
    MkvFile *m = NULL;
    int r = mkv_open(&m, path, DEMUX_VIDEO, -1, t, err, sizeof(err));
    if (r < 0)
        r = mkv_open(&m, path, DEMUX_AUDIO, -1, t, err, sizeof(err));
    if (r > 0) {
        n = mkv_chapters(m, out, cap);
        mkv_close(m);
    }
    rt_free(t);
    return n;
}

void demux_codec_label(const DemuxTrackInfo *t, char *out, size_t cap)
{
    static const struct { uint32_t codec; const char *name; } names[] = {
        { DEMUX_H264, "H.264" }, { DEMUX_HEVC, "HEVC" }, { DEMUX_VP8, "VP8" }, { DEMUX_VP9, "VP9" }, { DEMUX_AV1, "AV1" },
        { DEMUX_AAC, "AAC" }, { DEMUX_MP3, "MP3" }, { DEMUX_OPUS, "Opus" }, { DEMUX_VORBIS, "Vorbis" },
        { DEMUX_FLAC, "FLAC" }, { DEMUX_DTS, "DTS" }, { DEMUX_PCM, "PCM" }, { DEMUX_MPEG2V, "MPEG-2" },
        { DEMUX_WMV3, "WMV 9" }, { DEMUX_WVC1, "VC-1" }, { DEMUX_WMV1, "WMV 7" }, { DEMUX_WMV2, "WMV 8" }, { DEMUX_MPEG4V, "MPEG-4" }, { DEMUX_MJPEG, "Motion JPEG" }, { DEMUX_H263, "H.263" }, { DEMUX_MP43, "MPEG-4 v3" }, { DEMUX_MP42, "MPEG-4 v2" }, { DEMUX_MPG4, "MPEG-4 v1" }, { DEMUX_DV, "DV" }, { DEMUX_DVAUDIO, "DV audio" }, { DEMUX_VC3, "VC-3" }, { DEMUX_PRORES, "ProRes" },
        { DEMUX_FLV1, "Sorenson H.263" }, { DEMUX_SRT, "SRT" }, { DEMUX_ASS, "ASS" },
        { DEMUX_VTT, "WebVTT" }, { DEMUX_WVTT, "WebVTT" }, { DEMUX_TX3G, "Timed Text" }, { DEMUX_VOBSUB, "VobSub" },
        { DEMUX_PGS, "PGS" },
    };
    const char *c = t->codec_name;
    bool eac3 = c[0] == 'E' || c[0] == 'e' || (c[0] == 'A' && c[1] == '_' && c[2] == 'E');
    bool lpcm = false;
    for (const char *q = c; *q && !lpcm; q++)
        lpcm = q[0] == 'L' && q[1] == 'P' && q[2] == 'C' && q[3] == 'M';
    if (t->codec == DEMUX_AC3) {
        rt_strcpy(out, cap, eac3 ? "E-AC-3" : "AC-3");
        return;
    }
    if (t->codec == DEMUX_VOBSUB && c[0] == 'D') { // a DVD's subpictures
        rt_strcpy(out, cap, "DVD");
        return;
    }
    if (t->codec == DEMUX_WMA || (t->codec == DEMUX_MP3 && c[0] == 'M') || (t->codec == DEMUX_PCM && lpcm)) {
        rt_strcpy(out, cap, c); // the container's name says more: "WMA Pro", "MPEG audio", "DVD LPCM"
        return;
    }
    for (size_t i = 0; i < RT_COUNTOF(names); i++)
        if (names[i].codec == t->codec) {
            rt_strcpy(out, cap, names[i].name);
            return;
        }
    // Not ours: the container's name, without Matroska's prefix ("A_TRUEHD", "S_HDMV/PGS")
    if ((c[0] == 'A' || c[0] == 'V' || c[0] == 'S') && c[1] == '_')
        c += 2;
    rt_strcpy(out, cap, c[0] ? c : "unknown");
}

void demux_close(Demux *d)
{
    if (!d)
        return;
    mkv_close(d->mkv);
    if (d->mp4.file)
        mp4_close(&d->mp4);
    if (d->ivf)
        CloseHandle(d->ivf);
    if (d->es)
        CloseHandle(d->es);
    mpegsys_close(d->ps);
    asf_close(d->asf);
    avi_close(d->avi);
    flv_close(d->flv);
    mxf_close(d->mxf);
    rt_free(d->raw);
    rt_free(d->frames);
    rt_free(d->sample);
    rt_free(d->config);
    rt_free(d);
}

const DemuxTrack *demux_track(const Demux *d)
{
    return &d->track;
}

const char *demux_container(const Demux *d)
{
    return d->container;
}

bool demux_read(Demux *d, DemuxPacket *p)
{
    if (d->mkv)
        return mkv_read(d->mkv, p);
    memset(p, 0, sizeof(*p));
    if (d->ps)
        return mpegsys_read(d->ps, p);
    if (d->asf)
        return asf_read(d->asf, p);
    if (d->avi)
        return avi_read(d->avi, p);
    if (d->flv)
        return flv_read(d->flv, p);
    if (d->mxf)
        return mxf_read(d->mxf, p);
    if (d->es)
        return es_read(d, p);
    if (d->ivf) {
        if (d->next >= d->frame_count)
            return false;
        const IvfFrame *f = &d->frames[d->next++];
        if (d->sample_cap < f->size) {
            rt_free(d->sample);
            d->sample_cap = f->size + 4096;
            if (!(d->sample = rt_alloc(d->sample_cap))) {
                d->sample_cap = 0;
                return false;
            }
        }
        if (!read_at(d->ivf, f->offset, d->sample, f->size))
            return false;
        p->data = d->sample;
        p->size = f->size;
        p->pts = f->pts;
        p->duration = d->track.frame_duration;
        p->sync = f->key;
        return true;
    }
    if (d->next >= d->mt->sample_count)
        return false;
    uint32_t i = d->next++;
    if (!mp4_read_sample(&d->mp4, d->mt, i, &d->sample, &d->sample_cap)) {
        rt_log("demux: cannot read sample %u", i);
        d->next = d->mt->sample_count;
        return false;
    }
    const Mp4Sample *s = &d->mt->samples[i];
    p->data = d->sample;
    p->size = s->size;
    p->pts = s->pts;
    p->sync = s->sync;
    if (mp4_is_text(d->mt->handler)) // a text sample lasts until the next one
        p->duration = (i + 1 < d->mt->sample_count ? d->mt->samples[i + 1].pts : d->mt->duration) - s->pts;
    return true;
}

bool demux_seek(Demux *d, int64_t pts)
{
    if (d->mkv)
        return mkv_seek(d->mkv, pts);
    if (d->ps)
        return mpegsys_seek(d->ps, pts);
    if (d->asf)
        return asf_seek(d->asf, pts);
    if (d->avi)
        return avi_seek(d->avi, pts);
    if (d->flv)
        return flv_seek(d->flv, pts);
    if (d->mxf)
        return mxf_seek(d->mxf, pts);
    if (d->ivf || d->es) { // the last key frame at or before pts
        d->next = 0;
        d->es_resync = true;
        for (uint32_t i = 0; i < d->frame_count && d->frames[i].pts <= pts; i++)
            if (d->frames[i].key)
                d->next = i;
        return true;
    }
    d->next = mp4_sync_sample_before(d->mt, pts);
    return true;
}
