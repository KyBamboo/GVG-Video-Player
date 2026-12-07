// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_track.c - the audio track of any file demux.c reads (MP4, Matroska/WebM,
// MPEG streams, ASF, AVI, FLV, MXF, DVD folders), decoded by our own decoders: AAC-LC and HE-AAC v1/v2 (aac.c,
// sbr.c, ps.c), MP3 (mp3.c), Opus (opus.c), Vorbis (vorbis.c), FLAC (flac.c),
// AC-3 and E-AC-3 (ac3.c), WMA (wma.c), WMA Pro (wmapro.c), WMA Lossless (wmall.c),
// WMA Voice (wmavoice.c), DTS's core (dts.c), PCM and LPCM (pcm.c) or DV's sound
// (dv.c, in raw DV's, type-1 AVI's, QuickTime's and MXF's DIF frames). Other
// codecs are left to Media Foundation.
//
// The container's timestamps place the decoded audio. A packet without one
// (a laced frame) follows on from the one before, and so does one within
// 200 ms of where that ended: Matroska rounds to milliseconds, and phones
// stamp audio with a jittery capture clock, which players (and Media
// Foundation) ignore. Bigger jumps are lost data, or a stream that resumes.
// Vorbis timestamps mark where a packet's audio starts or, in files whose
// muxer copied Ogg granule positions, where it ends: the first packets tell.
// What comes before time 0 is dropped: the encoder's priming, which an MP4
// edit list or Matroska's CodecDelay puts there. So is the end padding that
// Matroska's DiscardPadding marks. A gap between packets is filled with
// silence. Seeks decode ahead of the target (one AAC frame, two with SBR, ten MP3
// frames, 80 ms of Opus, a long Vorbis block) and drop what precedes it.
#include "media.h"
#include "demux.h"
#include "aac.h"
#include "mp3.h"
#include "opus.h"
#include "vorbis.h"
#include "flac.h"
#include "ac3.h"
#include "wma.h"
#include "wmapro.h"
#include "wmall.h"
#include "wmavoice.h"
#include "pcm.h"
#include "dts.h"
#include "dv.h"

static const GUID subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

typedef struct TrackSource {
    AudioSource base;
    Demux *dmx;
    const DemuxTrack *t;
    uint32_t codec;
    int channels, rate, max_samples;
    int64_t preroll;   // samples decoded ahead of a seek target
    int64_t tolerance; // timestamp differences ignored, in samples
    bool ts_at_end;    // timestamps mark where packets' audio ends
    float gain;
    AacDecoder *aac;
    Mp3Decoder *mp3;
    OpusDecoder *opus;
    VorbisDecoder *vorbis;
    FlacDecoder *flac;
    int flac_bits;
    PcmFormat pcmf;
    DtsDecoder *dts;
    uint32_t dts_mask;
    int dv_pal;       // DV: the stream's system (its first frame's)
    int dv_dif;       // the DIF channel its pair is in (DVCPRO50's and DVCPRO HD's CH3 and on), the track's config
    int dv_last;      // the samples of the last frame decoded, for a frame without sound
    float dv_hold[2]; // each channel's last good sample, for invalid ones
    uint32_t dv_bad;
    Ac3Decoder *ac3; // its output runs one access unit behind
    uint32_t ac3_mask;
    bool ac3_holding;     // the decoder holds a unit back
    int64_t ac3_held_pts; // that unit's timestamp (DEMUX_NO_PTS: it follows on)
    WmaDecoder *wma;
    int wma_align;         // bytes in a superframe
    int wma_start_drop;    // frames the stream's output starts after (see wma.h)
    int64_t wma_start;     // the first superframe's time since opening
    bool wma_have_start;
    int64_t wma_from;      // after a seek: the object decoding starts at (earlier ones are skipped), else DEMUX_NO_PTS
    int64_t wma_from_pos;  // and where its output starts, in samples
    // Superframe times aren't exact, but every frame is frame_len long from the
    // start: an index of the ASF objects read so far (their times, and the
    // frames that begin before their first superframe's first) places output
    // after a seek to the sample.
    int64_t *wma_index;    // pairs: time, frames before
    int wma_index_n, wma_index_cap;
    int64_t wma_index_frames; // frames before the next object
    bool wma_index_done;
    // WMA Pro (the same ASF objects and index): a packet's frames come out one at a time
    WmaProDecoder *wmapro;
    bool pro_fed;          // a packet given to the decoder whose frames aren't all out
    int64_t pro_frame;     // after a seek: the index of the first frame that begins in the object decoding starts at
    // WMA Lossless (the index holds whether each object's first packet has a seekable frame)
    WmaLlDecoder *wmall;
    bool ll_fed, ll_flushed;
    int64_t ll_base;       // the stream's first object's time: frame 0's
    int32_t *ipcm;
    // WMA Voice (ll_base its first object's time; the index counts the superframes that begin before each object,
    // 480 samples each from that time)
    WmaVoiceDecoder *wmavoice;
    bool wv_fed, wv_flushed;
    int64_t wv_start;      // where the first superframe decoded after opening or a seek starts, in samples
    // the packet being decoded: MP3 packets may hold several frames
    DemuxPacket pkt;
    uint32_t pkt_off;
    // positions in samples
    int64_t pos; // where the next decoded sample belongs
    bool pos_known;
    int64_t out_end;    // where the output stands
    int64_t skip_until; // drop what comes before: priming, a seek's pre-roll
    bool held;          // pcm holds [held_from, held_to), waiting behind a gap's silence
    bool in_gap;        // silence for the gap before it is being output
    int64_t held_from, held_to, held_start;
    float *pcm, *silence;
    WAVEFORMATEXTENSIBLE wfx;
    uint32_t bad, jumps, gaps;
} TrackSource;

// To the nearest sample.
static int64_t to_samples(int64_t hns, int rate)
{
    int64_t a = hns < 0 ? -hns : hns, s = (rt_muldiv64(a, 2 * (int64_t)rate, HNS_PER_SEC) + 1) / 2;
    return hns < 0 ? -s : s;
}

static int64_t to_hns(int64_t samples, int rate)
{
    return rt_muldiv64(samples, HNS_PER_SEC, rate);
}

static void codec_reset(TrackSource *s)
{
    switch (s->codec) {
    case DEMUX_AAC: aac_reset(s->aac); break;
    case DEMUX_MP3: mp3_reset(s->mp3); break;
    case DEMUX_OPUS: opus_init(s->opus, s->channels); break;
    case DEMUX_VORBIS: vorbis_reset(s->vorbis); break;
    case DEMUX_DTS: dts_reset(s->dts); break;
    case DEMUX_DVAUDIO: s->dv_hold[0] = s->dv_hold[1] = 0; break;
    case DEMUX_AC3:
        ac3_reset(s->ac3);
        s->ac3_holding = false;
        break;
    case DEMUX_WMA:
        if (s->wmapro) {
            wmapro_reset(s->wmapro, s->pro_frame);
            s->pro_fed = false;
        } else if (s->wmall) {
            wmall_reset(s->wmall, s->pro_frame);
            s->ll_fed = s->ll_flushed = false;
        } else if (s->wmavoice) {
            wmavoice_reset(s->wmavoice);
            s->wv_fed = s->wv_flushed = false;
        } else {
            wma_reset(s->wma);
        }
        break;
    }
}

static void bad_packet(TrackSource *s, const char *what)
{
    if (s->bad++ < 3)
        rt_log("%s: %s", s->base.codec, what);
}

// A packet's timestamp, once it has decoded to n samples: where they start.
static void place(TrackSource *s, int64_t pts, int n)
{
    int64_t p = to_samples(pts, s->rate) - (s->ts_at_end ? n : 0), d = p - s->pos;
    if (!s->pos_known) {
        s->pos = p;
    } else if (d > s->tolerance || d < -s->tolerance) {
        if (s->jumps++ < 3)
            rt_log("%s: timestamps jump by %lld samples", s->base.codec, (long long)d);
        s->pos = p;
    }
    s->pos_known = true;
}

// One MP3 frame from the packet; its channels made the stream's.
static int decode_mp3(TrackSource *s, const uint8_t *p, uint32_t avail)
{
    Mp3Header h;
    if (avail < 4 || !mp3_parse_header(p, &h) || !h.frame_size || (uint32_t)h.frame_size > avail) {
        s->pkt_off = s->pkt.size;
        bad_packet(s, "a packet that isn't whole MPEG audio frames");
        return 0;
    }
    s->pkt_off += (uint32_t)h.frame_size;
    if (mp3_decode(s->mp3, p, (size_t)h.frame_size, s->pcm) == MP3_NOT_LAYER3)
        return 0;
    int n = h.samples;
    if (h.channels == 1 && s->channels == 2) {
        for (int i = n - 1; i >= 0; i--)
            s->pcm[2 * i] = s->pcm[2 * i + 1] = s->pcm[i];
    } else if (h.channels == 2 && s->channels == 1) {
        for (int i = 0; i < n; i++)
            s->pcm[i] = 0.5f * (s->pcm[2 * i] + s->pcm[2 * i + 1]);
    }
    return n;
}

// One AC-3 access unit from the packet. What comes out is the unit before,
// so *pts becomes that unit's timestamp.
static int decode_ac3(TrackSource *s, const uint8_t *p, uint32_t avail, int64_t *pts)
{
    size_t used;
    bool damaged;
    int n = ac3_decode(s->ac3, p, avail, &used, s->pcm, &damaged);
    if (!used) {
        s->pkt_off = s->pkt.size;
        bad_packet(s, "a packet that isn't whole AC-3 syncframes");
        return 0;
    }
    s->pkt_off += (uint32_t)used;
    if (damaged)
        bad_packet(s, "a damaged syncframe");
    int64_t unit_pts = *pts;
    *pts = s->ac3_holding ? s->ac3_held_pts : DEMUX_NO_PTS;
    s->ac3_held_pts = unit_pts;
    s->ac3_holding = true;
    return n;
}

// Where Windows' decoder places the stream's first output, after the first
// object's time: there when the stream starts with the encoder's priming
// frame (two frames dropped), else one frame later (one dropped). In
// samples.
static int64_t wma_lead(const TrackSource *s)
{
    return (2 - s->wma_start_drop) * (int64_t)wma_frame_len(s->wma);
}

// One WMA superframe from the packet (an ASF media object holds one or
// more). Output runs on from where it starts: wma_lead() after the first
// object's time when decoding from the start, and after a seek at the frame
// the index says (the first frame decoded then lacks the overlap before it
// and is dropped, so output starts with the next).
static int decode_wma(TrackSource *s, const uint8_t *p, uint32_t avail, int64_t *pts)
{
    if (s->wma_from != DEMUX_NO_PTS && *pts != DEMUX_NO_PTS && *pts < s->wma_from) {
        s->pkt_off = s->pkt.size; // an object before the one the seek chose
        *pts = DEMUX_NO_PTS;
        return 0;
    }
    if (avail < (uint32_t)s->wma_align) {
        s->pkt_off = s->pkt.size;
        bad_packet(s, "a packet that isn't whole superframes");
        *pts = DEMUX_NO_PTS;
        return 0;
    }
    s->pkt_off += (uint32_t)s->wma_align;
    if (!s->wma_have_start && *pts != DEMUX_NO_PTS) {
        s->wma_start = *pts;
        s->wma_have_start = true;
    }
    bool damaged;
    int n = wma_decode(s->wma, p, (size_t)s->wma_align, s->pcm, &damaged);
    if (damaged)
        bad_packet(s, "a damaged superframe");
    *pts = DEMUX_NO_PTS;
    if (n > 0 && !s->pos_known) {
        if (s->wma_from != DEMUX_NO_PTS) // from the first object's time, as when opening
            *pts = s->wma_index[0] + to_hns(wma_lead(s) + s->wma_from_pos, s->rate);
        else if (s->wma_have_start)
            *pts = s->wma_start + to_hns(wma_lead(s), s->rate);
    }
    if (n > 0)
        s->wma_from = DEMUX_NO_PTS;
    return n;
}

// WMA Pro: a packet into the decoder, then its frames one by one. Output is
// placed by the decoder's own count of samples (frame k's from k * frame_len,
// the stream's output from frame_len): from the first object's time, as
// Windows places it.
static int decode_wmapro(TrackSource *s, const uint8_t *p, uint32_t avail, int64_t *pts)
{
    if (!s->pro_fed) {
        if (s->wma_from != DEMUX_NO_PTS && *pts != DEMUX_NO_PTS && *pts < s->wma_from) {
            s->pkt_off = s->pkt.size; // before the object the seek landed on
            *pts = DEMUX_NO_PTS;
            return 0;
        }
        if (avail < (uint32_t)s->wma_align) {
            s->pkt_off = s->pkt.size;
            *pts = DEMUX_NO_PTS;
            return 0;
        }
        if (!s->wma_have_start && *pts != DEMUX_NO_PTS) {
            s->wma_start = *pts;
            s->wma_have_start = true;
        }
        wmapro_packet(s->wmapro, p, (size_t)s->wma_align);
        s->pro_fed = true;
    }
    bool damaged;
    int n = wmapro_frame(s->wmapro, s->pcm, &damaged);
    *pts = DEMUX_NO_PTS;
    if (n < 0) { // the packet is done
        s->pro_fed = false;
        s->pkt_off += (uint32_t)s->wma_align;
        return 0;
    }
    if (damaged)
        bad_packet(s, "a damaged frame");
    if (n > 0 && !s->pos_known) {
        int64_t start = wmapro_position(s->wmapro) - n - wmapro_frame_len(s->wmapro);
        if (s->wma_from != DEMUX_NO_PTS && s->wma_index_n)
            *pts = s->wma_index[0] + to_hns(start, s->rate);
        else if (s->wma_have_start)
            *pts = s->wma_start + to_hns(start, s->rate);
    }
    if (n > 0)
        s->wma_from = DEMUX_NO_PTS;
    return n;
}

// WMA Lossless: a packet into the decoder, then the frames ready (those that
// began in the packet before, which this one finishes). The first frame
// that begins in a packet starts at the time of the object it opens, so a
// frame's index is its time over the frame length, frame 0 at the first
// object's time; that places the output.
static int64_t ll_frame_at(const TrackSource *s, int64_t pts)
{
    int64_t F = wmall_frame_len(s->wmall), at = to_samples(pts - s->ll_base, s->rate);
    return (at + F / 2) / F;
}

static int ll_output(TrackSource *s, int n, bool damaged, int64_t *pts)
{
    if (damaged)
        bad_packet(s, "a damaged frame");
    if (n > 0 && !s->pos_known)
        *pts = s->ll_base + to_hns(wmall_position(s->wmall) - n, s->rate);
    return n;
}

static int decode_wmall(TrackSource *s, const uint8_t *p, uint32_t avail, int64_t *pts)
{
    if (!s->ll_fed) {
        if (avail < (uint32_t)s->wma_align) {
            s->pkt_off = s->pkt.size;
            *pts = DEMUX_NO_PTS;
            return 0;
        }
        wmall_packet(s->wmall, p, (size_t)s->wma_align, *pts != DEMUX_NO_PTS ? ll_frame_at(s, *pts) : -1);
        s->ll_fed = true;
    }
    bool damaged;
    int n = wmall_frame(s->wmall, s->pcm, &damaged);
    *pts = DEMUX_NO_PTS;
    if (n < 0) { // all out: on to the next packet
        s->ll_fed = false;
        s->pkt_off += (uint32_t)s->wma_align;
        return 0;
    }
    return ll_output(s, n, damaged, pts);
}

// At the end of the file: the frames that began in the last packet.
static int flush_wmall(TrackSource *s)
{
    if (!s->ll_flushed) {
        wmall_packet(s->wmall, NULL, 0, -1);
        s->ll_flushed = true;
    }
    bool damaged;
    int64_t pts = DEMUX_NO_PTS;
    int n = wmall_frame(s->wmall, s->pcm, &damaged);
    if (n < 0)
        return -1;
    n = ll_output(s, n, damaged, &pts);
    if (n > 0 && pts != DEMUX_NO_PTS)
        place(s, pts, n);
    return n;
}

// WMA Voice: a packet into the decoder, then the superframes it finishes.
// Output runs on from the first superframe's place: the first object's time
// plus 480 samples for each superframe begun before (after a seek, before
// the object decoding restarts at).
static int wv_output(TrackSource *s, int n, bool damaged, int64_t *pts)
{
    if (damaged)
        bad_packet(s, "a damaged superframe");
    if (n > 0 && !s->pos_known)
        *pts = s->ll_base + to_hns(s->wv_start, s->rate);
    return n;
}

static int decode_wmavoice(TrackSource *s, const uint8_t *p, uint32_t avail, int64_t *pts)
{
    if (!s->wv_fed) {
        if (avail < (uint32_t)s->wma_align) {
            s->pkt_off = s->pkt.size;
            bad_packet(s, "a packet that isn't whole Voice packets");
            *pts = DEMUX_NO_PTS;
            return 0;
        }
        wmavoice_packet(s->wmavoice, p, (size_t)s->wma_align);
        s->wv_fed = true;
    }
    bool damaged;
    int n = wmavoice_frame(s->wmavoice, s->pcm, &damaged);
    *pts = DEMUX_NO_PTS;
    if (n < 0) { // all out: on to the next packet
        s->wv_fed = false;
        s->pkt_off += (uint32_t)s->wma_align;
        return 0;
    }
    return wv_output(s, n, damaged, pts);
}

// At the end of the file: the superframes that began in the last packet.
static int flush_wmavoice(TrackSource *s)
{
    if (!s->wv_flushed) {
        wmavoice_packet(s->wmavoice, NULL, 0);
        s->wv_flushed = true;
    }
    bool damaged;
    int64_t pts = DEMUX_NO_PTS;
    int n = wmavoice_frame(s->wmavoice, s->pcm, &damaged);
    if (n < 0)
        return -1;
    n = wv_output(s, n, damaged, &pts);
    if (n > 0 && pts != DEMUX_NO_PTS)
        place(s, pts, n);
    return n;
}

// Extends the WMA index until it holds an object at or after `until` (or
// the file ends), reading on from its last object.
static void wma_index_to(TrackSource *s, int64_t until)
{
    int n = s->wma_index_n;
    if (s->wma_index_done || (n && s->wma_index[2 * (n - 1)] >= until))
        return;
    demux_seek(s->dmx, n ? s->wma_index[2 * (n - 1)] : INT64_MIN / 4);
    DemuxPacket p;
    while (demux_read(s->dmx, &p)) {
        if (n && p.pts <= s->wma_index[2 * (n - 1)])
            continue; // indexed already
        if (n == s->wma_index_cap) {
            int cap = n ? 2 * n : 1024;
            int64_t *bigger = rt_realloc(s->wma_index, (size_t)cap * 2 * sizeof(int64_t));
            if (!bigger)
                return;
            s->wma_index = bigger;
            s->wma_index_cap = cap;
        }
        s->wma_index[2 * n] = p.pts;
        s->wma_index[2 * n + 1] = s->wma_index_frames;
        s->wma_index_n = ++n;
        // each superframe's 4-bit count: the frames that begin in it; without superframes, a frame each;
        // WMA Pro's packets: the frames whose lengths begin in them; WMA Lossless: whether a seekable frame
        // begins in the object's first packet; WMA Voice: the superframes that begin in its packets
        if (s->wmall)
            s->wma_index[2 * n - 1] = wmall_seekable_packet(p.data, p.size);
        for (uint32_t at = 0; at + (uint32_t)s->wma_align <= p.size && !s->wmall; at += (uint32_t)s->wma_align)
            s->wma_index_frames += s->wmavoice ? wmavoice_superframes_begun(p.data + at, (size_t)s->wma_align)
                                  : s->wmapro  ? wmapro_frames_begun(s->wmapro, p.data + at, (size_t)s->wma_align)
                                  : wma_superframes(s->wma) ? p.data[at] & 15
                                                            : 1;
        if (p.pts >= until)
            return;
    }
    s->wma_index_done = true;
}

static bool wma_seek(TrackSource *s, int64_t target)
{
    if (s->wmavoice) { // the last object whose first superframe starts at or before the pre-roll
        int64_t want = target - s->preroll;
        wma_index_to(s, s->ll_base + to_hns(want, s->rate));
        int n = s->wma_index_n, j = 0;
        if (!n)
            return false;
        while (j + 1 < n && s->wma_index[2 * (j + 1) + 1] * WMAVOICE_MAX_FRAME <= want)
            j++;
        if (!demux_seek(s->dmx, s->wma_index[2 * j]))
            return false;
        s->wv_start = s->wma_index[2 * j + 1] * WMAVOICE_MAX_FRAME;
        return true;
    }
    if (s->wmall) { // the last object at or before the target whose packet has a seekable frame
        int64_t want = s->ll_base + to_hns(target - s->preroll, s->rate);
        wma_index_to(s, want);
        int n = s->wma_index_n, j = -1;
        for (int i = 0; i < n && s->wma_index[2 * i] <= want; i++)
            if (s->wma_index[2 * i + 1])
                j = i;
        if (j < 0 || !demux_seek(s->dmx, s->wma_index[2 * j]))
            return false;
        s->pro_frame = ll_frame_at(s, s->wma_index[2 * j]);
        return true;
    }
    if (s->wmapro) { // an object at least a frame and the overlap before the target
        int64_t want = to_hns(target - s->preroll, s->rate);
        wma_index_to(s, want);
        int n = s->wma_index_n, j = 0;
        if (!n)
            return false;
        while (j + 1 < n && s->wma_index[2 * (j + 1)] <= want)
            j++;
        if (!demux_seek(s->dmx, s->wma_index[2 * j]))
            return false;
        s->wma_from = s->wma_index[2 * j];
        s->pro_frame = s->wma_index[2 * j + 1];
        return true;
    }
    int64_t want = to_hns(target - s->preroll - wma_lead(s), s->rate);
    wma_index_to(s, want);
    int n = s->wma_index_n, j = 0;
    if (!n)
        return false;
    while (j + 1 < n && s->wma_index[2 * (j + 1)] <= want)
        j++;
    if (!demux_seek(s->dmx, s->wma_index[2 * j]))
        return false;
    s->wma_from = s->wma_index[2 * j];
    s->wma_from_pos = (s->wma_index[2 * j + 1] + 1 - s->wma_start_drop) * (int64_t)wma_frame_len(s->wma);
    return true;
}

// Decode the next frame into s->pcm: its samples per channel (0 if none
// came out), or -1 at the end. s->pos says where it belongs; *discard is
// how much of its end to drop.
static int decode_next(TrackSource *s, int64_t *discard)
{
    *discard = 0;
    int64_t pts = DEMUX_NO_PTS;
    if (s->pkt_off >= s->pkt.size) {
        if (!demux_read(s->dmx, &s->pkt)) {
            if (s->wmall)
                return flush_wmall(s);
            if (s->wmavoice)
                return flush_wmavoice(s);
            if (s->codec != DEMUX_AC3 || !s->ac3_holding)
                return -1;
            int n = ac3_flush(s->ac3, s->pcm); // the end: the unit held back
            s->ac3_holding = false;
            if (n > 0 && s->ac3_held_pts != DEMUX_NO_PTS)
                place(s, s->ac3_held_pts, n);
            return n;
        }
        s->pkt_off = 0;
        if (s->pkt.discontinuity) {
            if (s->codec == DEMUX_MP3)
                mp3_discontinuity(s->mp3);
            else
                codec_reset(s);
        }
        pts = s->pkt.pts;
        if (!s->pkt.size)
            return 0;
    }
    const uint8_t *p = s->pkt.data + s->pkt_off;
    uint32_t avail = s->pkt.size - s->pkt_off;
    int n = 0;
    if (s->codec == DEMUX_MP3) {
        n = decode_mp3(s, p, avail);
    } else if (s->codec == DEMUX_AC3) {
        n = decode_ac3(s, p, avail, &pts);
    } else if (s->codec == DEMUX_DTS) {
        size_t used, ext = dts_extension_size(p, avail);
        bool damaged = false;
        n = ext ? 0 : dts_decode(s->dts, p, avail, &used, s->pcm, &damaged);
        if (ext) { // DTS-HD's extension substream after the core: not read
            s->pkt_off += RT_MIN((uint32_t)ext, avail);
        } else if (!used) {
            s->pkt_off = s->pkt.size;
            bad_packet(s, "a packet that isn't whole DTS frames");
        } else {
            s->pkt_off += (uint32_t)used;
        }
        if (damaged)
            bad_packet(s, "a damaged frame");
    } else if (s->codec == DEMUX_PCM) {
        // As much of the packet as fits, the rest next time; part of a block at its end is lost
        uint32_t size = pcm_block_bytes(&s->pcmf), frames = pcm_block_frames(&s->pcmf);
        uint32_t blocks = RT_MIN(avail / size, (uint32_t)s->max_samples / frames);
        s->pkt_off = blocks ? s->pkt_off + blocks * size : s->pkt.size;
        pcm_decode(&s->pcmf, p, blocks, s->pcm);
        n = (int)(blocks * frames);
    } else if (s->codec == DEMUX_DVAUDIO) {
        // A frame's sound; one without (a dropout), or of another rate, is as long, to keep the time
        s->pkt_off = s->pkt.size;
        DvAudioInfo ai;
        if (dv_audio_info(p, avail, s->dv_pal, s->dv_dif, &ai) && ai.rate == s->rate) {
            n = dv_decode_audio(p, avail, &ai, s->pcm, s->dv_hold);
            s->dv_last = n;
        } else { // the last good samples held, as through a frame of error codes
            if (s->dv_bad++ < 3)
                rt_log("DV: a frame without sound we can read: the last samples held");
            n = s->dv_last;
            for (int i = 0; i < n; i++) {
                s->pcm[2 * i] = s->dv_hold[0];
                s->pcm[2 * i + 1] = s->dv_hold[1];
            }
        }
    } else if (s->codec == DEMUX_WMA) {
        n = s->wmapro     ? decode_wmapro(s, p, avail, &pts)
            : s->wmall    ? decode_wmall(s, p, avail, &pts)
            : s->wmavoice ? decode_wmavoice(s, p, avail, &pts)
                          : decode_wma(s, p, avail, &pts);
    } else {
        s->pkt_off = s->pkt.size;
        switch (s->codec) {
        case DEMUX_AAC:
            if (!aac_decode(s->aac, p, avail, s->pcm))
                bad_packet(s, "an undecodable frame");
            n = aac_frame_length(s->aac);
            break;
        case DEMUX_OPUS:
            n = opus_decode(s->opus, p, avail, s->pcm);
            if (n < 0) {
                bad_packet(s, "a malformed packet");
                n = 0;
            }
            break;
        case DEMUX_VORBIS:
            n = vorbis_decode(s->vorbis, p, avail, s->pcm);
            break;
        case DEMUX_FLAC: {
            FlacFrame f;
            size_t used;
            if (flac_decode_frame(s->flac, p, avail, &f, &used, s->ipcm) != FLAC_OK) {
                bad_packet(s, "an undecodable frame");
                break;
            }
            n = f.block_size;
            float scale = (float)rt_ldexp(1, 1 - s->flac_bits);
            for (size_t i = 0, count = (size_t)n * (size_t)s->channels; i < count; i++)
                s->pcm[i] = (float)s->ipcm[i] * scale;
        } break;
        }
    }
    if (n > 0 && pts != DEMUX_NO_PTS) {
        place(s, pts, n);
    } else if (!n && pts != DEMUX_NO_PTS && s->ts_at_end && !s->pos_known) { // empty: it ends where it starts
        s->pos = to_samples(pts, s->rate);
        s->pos_known = true;
    } else if (n > 0 && !s->pos_known) {
        s->pos = s->out_end;
        s->pos_known = true;
    }
    if (s->pkt_off >= s->pkt.size && s->pkt.discard_end > 0)
        *discard = to_samples(s->pkt.discard_end, s->rate);
    return n;
}

// ---------------------------------------------------------------------------
// AudioSource

static MediaStatus tr_read(AudioSource *as, AudioChunk *out)
{
    TrackSource *s = (TrackSource *)as;
    memset(out, 0, sizeof(*out));
    int ch = s->channels;
    for (;;) {
        if (!s->held) {
            int64_t discard;
            int n = decode_next(s, &discard);
            if (n < 0)
                return MEDIA_EOF;
            if (n == 0)
                continue;
            int64_t start = s->pos, end = start + n;
            s->pos = end;
            int64_t from = RT_MAX(start, RT_MAX(s->skip_until, s->out_end)), to = end - RT_MIN(discard, (int64_t)n);
            if (to <= from)
                continue;
            s->held = true;
            s->in_gap = false;
            s->held_from = from;
            s->held_to = to;
            s->held_start = start;
        }
        if (s->held_from > s->out_end && s->held_from - s->out_end <= (int64_t)s->rate * 10) {
            // A gap in the stream: silence first
            int64_t gap = RT_MIN(s->held_from - s->out_end, s->max_samples);
            if (!s->in_gap && s->gaps++ < 3)
                rt_log("%s: %lld samples missing at %lld", s->base.codec, (long long)(s->held_from - s->out_end),
                       (long long)s->out_end);
            s->in_gap = true;
            out->pts = to_hns(s->out_end, s->rate);
            out->data = (const uint8_t *)s->silence;
            out->size = (uint32_t)((size_t)gap * (size_t)ch * sizeof(float));
            s->out_end += gap;
            return MEDIA_OK;
        }
        s->held = false;
        float *p = s->pcm + (size_t)(s->held_from - s->held_start) * (size_t)ch;
        size_t count = (size_t)(s->held_to - s->held_from) * (size_t)ch;
        if (s->gain != 1)
            for (size_t i = 0; i < count; i++)
                p[i] *= s->gain;
        out->pts = to_hns(s->held_from, s->rate);
        out->data = (const uint8_t *)p;
        out->size = (uint32_t)(count * sizeof(float));
        s->out_end = s->held_to;
        return MEDIA_OK;
    }
}

static void tr_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

static bool tr_seek(AudioSource *as, int64_t pts)
{
    TrackSource *s = (TrackSource *)as;
    if (s->base.duration > 0 && pts >= s->base.duration)
        return false;
    int64_t target = to_samples(pts < 0 ? 0 : pts, s->rate);
    if (s->codec == DEMUX_WMA ? !wma_seek(s, target) : !demux_seek(s->dmx, to_hns(target - s->preroll, s->rate)))
        return false;
    codec_reset(s);
    s->pkt.size = s->pkt_off = 0;
    s->held = false;
    s->pos_known = false;
    s->skip_until = s->out_end = target;
    return true;
}

static void tr_close(AudioSource *as)
{
    TrackSource *s = (TrackSource *)as;
    if (!s)
        return;
    if (s->bad > 3)
        rt_log("%s: %u bad packets in all", s->base.codec, s->bad);
    demux_close(s->dmx);
    aac_destroy(s->aac);
    mp3_destroy(s->mp3);
    rt_free(s->opus);
    vorbis_destroy(s->vorbis);
    flac_destroy(s->flac);
    ac3_destroy(s->ac3);
    dts_destroy(s->dts);
    wma_destroy(s->wma);
    wmapro_destroy(s->wmapro);
    wmall_destroy(s->wmall);
    wmavoice_destroy(s->wmavoice);
    rt_free(s->wma_index);
    rt_free(s->ipcm);
    rt_free(s->pcm);
    rt_free(s->silence);
    rt_free(s);
}

static const AudioSourceVtbl track_vtbl = { tr_read, tr_release, tr_seek, tr_close };

// ---------------------------------------------------------------------------
// The codecs' configurations

static void restart(TrackSource *s)
{
    demux_seek(s->dmx, INT64_MIN / 4);
    s->pkt.size = s->pkt_off = 0;
}

// Decodes the stream's first frames (then goes back to its start), for what
// only the stream itself may say: SBR, parametric stereo.
static void probe_aac(TrackSource *s, int channels)
{
    float *pcm = rt_alloc((size_t)AAC_MAX_FRAME * (size_t)channels * sizeof(float));
    DemuxPacket p;
    for (int i = 0; pcm && i < 8 && demux_read(s->dmx, &p); i++)
        aac_decode(s->aac, p.data, p.size, pcm);
    rt_free(pcm);
    restart(s);
}

static bool open_aac(TrackSource *s)
{
    AacConfig cfg;
    if (!aac_parse_config(s->t->config, s->t->config_size, &cfg)) {
        rt_log("aac: unreadable AudioSpecificConfig");
        return false;
    }
    if (!(s->aac = aac_create(&cfg))) {
        rt_log("aac: object type %d%s, %d Hz, %d channels: left to Media Foundation", cfg.object_type,
               cfg.ps ? " with parametric stereo" : cfg.sbr ? " with SBR" : "", cfg.sample_rate, cfg.channels);
        return false;
    }
    // HE-AAC can also be signalled only inside the stream: look at the first
    // frames, twice when a first look finds SBR (its data is only read with
    // SBR on). Mono HE-AAC always comes out in stereo, as from Windows'
    // decoder: parametric stereo (HE-AAC v2) may start at any frame.
    bool ps_signalled = cfg.ps;
    for (int round = 0; round < 2; round++) {
        probe_aac(s, aac_output_channels(s->aac));
        bool sbr = cfg.sbr || aac_saw_sbr(s->aac), ps = cfg.ps || (sbr && cfg.channels == 1);
        if (sbr == cfg.sbr && ps == cfg.ps)
            break;
        cfg.sbr = sbr;
        cfg.ps = ps;
        aac_destroy(s->aac);
        if (!(s->aac = aac_create(&cfg))) {
            rt_log("aac: SBR at %d Hz: left to Media Foundation", cfg.sample_rate);
            return false;
        }
    }
    aac_reset(s->aac);
    s->channels = aac_output_channels(s->aac);
    s->rate = aac_output_rate(s->aac);
    s->max_samples = aac_frame_length(s->aac);
    s->preroll = cfg.sbr ? 2 * AAC_MAX_FRAME : AAC_FRAME; // with SBR, a frame more for its time deltas
    bool v2 = cfg.ps && (ps_signalled || aac_saw_ps(s->aac)); // (in the frames looked at)
    s->base.backend = v2 ? "GVG HE-AAC v2" : cfg.sbr ? "GVG HE-AAC" : "GVG AAC";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), v2 ? "HE-AAC v2" : cfg.sbr ? "HE-AAC" : "AAC");
    rt_log("aac: %s%s, %d Hz, %d channels", s->base.codec, cfg.sbr && cfg.downsampled ? " (downsampled SBR)" : "", s->rate,
           s->channels);
    return true;
}

static bool open_mp3(TrackSource *s)
{
    DemuxPacket p;
    Mp3Header h;
    bool ok = demux_read(s->dmx, &p) && p.size >= 4 && mp3_parse_header(p.data, &h);
    restart(s);
    if (!ok) {
        rt_log("mp3: no MPEG audio frame header: left to Media Foundation");
        return false;
    }
    if (!(s->mp3 = mp3_create()))
        return false;
    s->channels = h.channels;
    s->rate = h.sample_rate;
    s->max_samples = MP3_MAX_SAMPLES;
    s->preroll = 10 * h.samples;
    s->base.backend = h.layer == 3 ? "GVG MP3" : h.layer == 2 ? "GVG MP2" : "GVG MP1";
    rt_snprintf(s->base.codec, sizeof(s->base.codec), "MP%d", h.layer);
    return true;
}

// OpusHead (RFC 7845 5.1).
static bool open_opus(TrackSource *s)
{
    const uint8_t *h = s->t->config;
    if (s->t->config_size < 19 || memcmp(h, "OpusHead", 8) || (h[8] & 0xf0)) {
        rt_log("opus: damaged OpusHead");
        return false;
    }
    int channels = h[9], family = h[18], gain_q8 = (int16_t)(h[16] | h[17] << 8);
    if (family != 0 || channels < 1 || channels > 2) {
        rt_log("opus: %d channels, mapping family %d: left to Media Foundation", channels, family);
        return false;
    }
    if (!(s->opus = rt_alloc(sizeof(OpusDecoder))))
        return false;
    opus_init(s->opus, channels);
    s->gain = gain_q8 ? (float)rt_exp2(gain_q8 / 256.0 * 0.16609640474436813) : 1; // dB/20 * log2(10)
    s->channels = channels;
    s->rate = 48000;
    s->max_samples = OPUS_MAX_SAMPLES;
    s->preroll = 3840; // 80 ms
    s->base.backend = "GVG Opus";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "Opus");
    return true;
}

// The three Vorbis headers, Xiph-laced (Matroska's A_VORBIS CodecPrivate).
static bool open_vorbis(TrackSource *s)
{
    const uint8_t *c = s->t->config, *end = c + s->t->config_size, *q = c + 1;
    uint32_t size[2];
    if (s->t->config_size < 3 || c[0] != 2)
        return false;
    for (int k = 0; k < 2; k++) {
        uint32_t v = 0;
        uint8_t b;
        do {
            if (q >= end)
                return false;
            b = *q++;
            v += b;
        } while (b == 255);
        size[k] = v;
    }
    if (size[0] + size[1] > (size_t)(end - q))
        return false;
    const uint8_t *setup = q + size[0] + size[1];
    char err[160];
    if (!(s->vorbis = vorbis_create(q, size[0], setup, (size_t)(end - setup), err, sizeof(err)))) {
        rt_log("vorbis: %s", err);
        return false;
    }
    s->channels = vorbis_channels(s->vorbis);
    s->rate = (int)vorbis_rate(s->vorbis);
    s->max_samples = vorbis_long_block(s->vorbis) / 2;
    s->preroll = vorbis_long_block(s->vorbis);
    s->base.backend = "GVG Vorbis";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "Vorbis");
    if (s->channels > 8 || s->rate <= 0 || s->rate > 384000)
        return false;

    // Do the timestamps match where the first packets' audio starts, or
    // where it ends? (The first packet's audio is empty: it's the origin.)
    DemuxPacket p;
    int64_t origin = 0, at = 0, off_start = 0, off_end = 0;
    int prev = 0;
    for (int i = 0; i < 32 && demux_read(s->dmx, &p); i++) {
        int block = vorbis_packet_blocksize(s->vorbis, p.data, p.size);
        if (!block)
            continue;
        int n = prev ? (prev + block) / 4 : 0;
        prev = block;
        if (p.pts != DEMUX_NO_PTS && !i)
            origin = to_samples(p.pts, s->rate);
        if (p.pts != DEMUX_NO_PTS && n) {
            int64_t t = to_samples(p.pts, s->rate) - origin, a = t - at, b = t - (at + n);
            off_start += a < 0 ? -a : a;
            off_end += b < 0 ? -b : b;
        }
        at += n;
    }
    restart(s);
    s->ts_at_end = off_end < off_start;
    if (s->ts_at_end)
        rt_log("vorbis: the timestamps mark where packets end");
    return true;
}

// "fLaC" and the metadata blocks, STREAMINFO first (RFC 9639 8).
static bool open_flac(TrackSource *s)
{
    const uint8_t *c = s->t->config;
    FlacInfo info;
    if (s->t->config_size < 42 || memcmp(c, "fLaC", 4) || (c[4] & 0x7f) != 0
        || !flac_parse_streaminfo(c + 8, 34, &info) || info.channels > FLAC_MAX_CHANNELS)
        return false;
    if (!(s->flac = flac_create(&info)))
        return false;
    s->channels = info.channels;
    s->rate = info.sample_rate;
    s->flac_bits = info.bits;
    s->max_samples = FLAC_MAX_BLOCK;
    s->preroll = 0;
    if (!(s->ipcm = rt_alloc((size_t)FLAC_MAX_BLOCK * (size_t)info.channels * sizeof(int32_t))))
        return false;
    s->base.backend = "GVG FLAC";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "FLAC");
    return true;
}

// DTS: the layout of the first frame. Only its core is read.
static bool open_dts(TrackSource *s)
{
    DemuxPacket p;
    DtsHeader h;
    bool ok = demux_read(s->dmx, &p) && dts_parse_header(p.data, p.size, &h);
    restart(s);
    if (!ok) {
        rt_log("dts: no core frame in the first packet");
        return false;
    }
    if (!(s->dts = dts_create(&h)))
        return false;
    s->dts_mask = h.mask;
    s->channels = h.channels;
    s->rate = h.rate;
    s->max_samples = DTS_MAX_SAMPLES;
    s->preroll = h.samples; // the frame before, for the filters and the predictors
    s->base.backend = "GVG DTS";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "DTS");
    rt_log("dts: %d Hz, %d channels, %d-sample frames, %d kbit/s%s", h.rate, h.channels, h.samples, h.bitrate,
           h.ext_audio ? ", with an extension left out" : "");
    return true;
}

// Uncompressed audio: the container said what it looks like.
static bool open_pcm(TrackSource *s)
{
    if (!s->t->config || s->t->config_size != sizeof(s->pcmf))
        return false;
    memcpy(&s->pcmf, s->t->config, sizeof(s->pcmf));
    s->channels = s->pcmf.channels;
    s->rate = (int)s->pcmf.rate;
    s->max_samples = 4096;
    s->preroll = 0;
    s->base.backend = "GVG PCM";
    rt_strcpy(s->base.codec, sizeof(s->base.codec),
              !memcmp(s->t->codec_name, "DVD", 3) || !memcmp(s->t->codec_name, "Blu", 3) ? "LPCM" : pcm_name(&s->pcmf));
    rt_log("pcm: %s, %d Hz, %d channels, %d bits", s->t->codec_name, s->rate, s->channels, s->pcmf.bits);
    return true;
}

// DV's sound: what the first frames with any say of it (the rest of a recording at another rate is left silent).
static bool open_dvaudio(TrackSource *s)
{
    DemuxPacket pkt;
    DvAudioInfo ai;
    bool found = false;
    s->dv_dif = s->t->config && s->t->config_size == 1 ? s->t->config[0] : 0;
    for (int i = 0; i < 30 && !found && demux_read(s->dmx, &pkt); i++)
        found = dv_audio_info(pkt.data, pkt.size, -1, s->dv_dif, &ai);
    restart(s);
    if (!found)
        return false;
    s->dv_pal = ai.pal;
    s->dv_last = ai.pal ? ai.rate / 25 : (int)((int64_t)ai.rate * 1001 / 30000);
    s->channels = ai.channels;
    s->rate = ai.rate;
    s->max_samples = 1944; // a frame's most (625/50 at 48 kHz)
    s->preroll = 0;
    s->base.backend = "GVG DV";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "DV audio");
    if (ai.blocks > 2 || s->dv_dif)
        rt_log("dv audio: %d Hz, %s, %d channels (CH%d, CH%d of %d)", s->rate, ai.bits12 ? "12-bit nonlinear" : "16-bit",
               s->channels, 2 * s->dv_dif + 1, 2 * s->dv_dif + 2, ai.blocks);
    else
        rt_log("dv audio: %d Hz, %s, %d channels", s->rate, ai.bits12 ? "12-bit nonlinear" : "16-bit", s->channels);
    return true;
}

// AC-3 and E-AC-3 syncframes: the layout of the first access unit (with any
// dependent substreams' channels).
static bool open_ac3(TrackSource *s)
{
    DemuxPacket p;
    Ac3Header h;
    bool ok = demux_read(s->dmx, &p) && ac3_parse_unit(p.data, p.size, &h);
    restart(s);
    if (!ok) {
        rt_log("ac3: no syncframe in the first packet");
        return false;
    }
    if (!(s->ac3 = ac3_create(h.mask)))
        return false;
    s->ac3_mask = h.mask;
    s->channels = h.channels;
    s->rate = h.sample_rate;
    s->max_samples = AC3_MAX_SAMPLES;
    s->preroll = h.blocks * 256; // the unit before, whose overlap the target's needs
    s->base.backend = "GVG AC-3";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), h.eac3 ? "E-AC-3" : "AC-3");
    return true;
}

// WMA 1 or 2 (in ASF): the WAVEFORMATEX and its codec data.
static bool open_wmapro(TrackSource *s, const uint8_t *w)
{
    WmaProFormat f = { (int)(w[4] | w[5] << 8 | w[6] << 16 | (uint32_t)w[7] << 24), w[2] | w[3] << 8,
                       (int)(w[8] | w[9] << 8 | w[10] << 16 | (uint32_t)w[11] << 24) * 8, w[12] | w[13] << 8, w + 18,
                       (int)s->t->config_size - 18 };
    char why[120];
    if (!(s->wmapro = wmapro_create(&f, why, sizeof(why)))) {
        rt_log("wma: %s: left to Media Foundation", why);
        return false;
    }
    restart(s);
    s->wma_from = DEMUX_NO_PTS;
    s->channels = f.channels;
    s->rate = f.rate;
    s->wma_align = f.block_align;
    s->max_samples = wmapro_max_samples(s->wmapro);
    s->preroll = (int64_t)wmapro_preroll_frames(s->wmapro) * wmapro_frame_len(s->wmapro); // see wmapro.h
    s->base.backend = "GVG WMA Pro";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "WMA Pro");
    int mode = f.extra_size >= 18 ? (f.extra[16] | f.extra[17] << 8) : 0; // codec data bytes 16-17: low bit rate
    rt_log("wma: WMA Pro, %d Hz, %d channels, %d bits, %d kbit/s, %d-byte packets%s", f.rate, f.channels,
           f.extra[0] | f.extra[1] << 8, f.bitrate / 1000, f.block_align, mode ? ", low bit rate mode" : "");
    return true;
}

// WMA Lossless: likewise.
static bool open_wmall(TrackSource *s, const uint8_t *w)
{
    WmaLlFormat f = { (int)(w[4] | w[5] << 8 | w[6] << 16 | (uint32_t)w[7] << 24), w[2] | w[3] << 8,
                      (int)(w[8] | w[9] << 8 | w[10] << 16 | (uint32_t)w[11] << 24) * 8, w[12] | w[13] << 8, w + 18,
                      (int)s->t->config_size - 18 };
    char why[120];
    if (!(s->wmall = wmall_create(&f, why, sizeof(why)))) {
        rt_log("wma: %s: left to Media Foundation", why);
        return false;
    }
    DemuxPacket p;
    s->ll_base = demux_read(s->dmx, &p) && p.pts != DEMUX_NO_PTS ? p.pts : 0;
    restart(s);
    s->wma_from = DEMUX_NO_PTS;
    s->channels = f.channels;
    s->rate = f.rate;
    s->wma_align = f.block_align;
    s->max_samples = wmall_frame_len(s->wmall);
    s->preroll = wmall_frame_len(s->wmall); // the object's time is rounded to the millisecond
    s->base.backend = "GVG WMA Lossless";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "WMA Lossless");
    rt_log("wma: WMA Lossless, %d Hz, %d channels, %d bits, %d-byte packets", f.rate, f.channels,
           wmall_bits(s->wmall), f.block_align);
    return true;
}

// WMA Voice: likewise. Mono; after a seek, decoding starts three
// superframes early, for the decoder's history.
static bool open_wmavoice(TrackSource *s, const uint8_t *w)
{
    WmaVoiceFormat f = { (int)(w[4] | w[5] << 8 | w[6] << 16 | (uint32_t)w[7] << 24),
                         (int)(w[8] | w[9] << 8 | w[10] << 16 | (uint32_t)w[11] << 24) * 8, w[12] | w[13] << 8, w + 18,
                         (int)s->t->config_size - 18 };
    char why[120];
    if ((w[2] | w[3] << 8) != 1) {
        rt_log("wma: WMA Voice with %d channels: left to Media Foundation", w[2] | w[3] << 8);
        return false;
    }
    if (!(s->wmavoice = wmavoice_create(&f, why, sizeof(why)))) {
        rt_log("wma: %s: left to Media Foundation", why);
        return false;
    }
    DemuxPacket p;
    s->ll_base = demux_read(s->dmx, &p) && p.pts != DEMUX_NO_PTS ? p.pts : 0;
    restart(s);
    s->wma_from = DEMUX_NO_PTS;
    s->channels = 1;
    s->rate = f.rate;
    s->wma_align = f.block_align;
    s->max_samples = WMAVOICE_MAX_FRAME;
    s->preroll = 3 * WMAVOICE_MAX_FRAME;
    s->base.backend = "GVG WMA Voice";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "WMA Voice");
    rt_log("wma: WMA Voice, %d Hz, %d bit/s, %d-byte packets", f.rate, f.bitrate, f.block_align);
    return true;
}

static bool open_wma(TrackSource *s)
{
    const uint8_t *w = s->t->config;
    if (!w || s->t->config_size < 18)
        return false;
    if ((w[0] | w[1] << 8) == 0x162)
        return open_wmapro(s, w);
    if ((w[0] | w[1] << 8) == 0x163)
        return open_wmall(s, w);
    if ((w[0] | w[1] << 8) == 0x00a)
        return open_wmavoice(s, w);
    WmaFormat f = { w[0] | w[1] << 8, (int)(w[4] | w[5] << 8 | w[6] << 16 | (uint32_t)w[7] << 24), w[2] | w[3] << 8,
                    (int)(w[8] | w[9] << 8 | w[10] << 16 | (uint32_t)w[11] << 24) * 8, w[12] | w[13] << 8, w + 18,
                    (int)s->t->config_size - 18 };
    char why[120];
    if (!(s->wma = wma_create(&f, why, sizeof(why)))) {
        rt_log("wma: %s: left to Media Foundation", why);
        return false;
    }
    // How many frames the output starts after: decode the first superframe once.
    WmaDecoder *probe = wma_create(&f, why, sizeof(why));
    float *pcm = rt_alloc((size_t)wma_max_samples(s->wma) * (size_t)f.channels * sizeof(float));
    DemuxPacket p;
    bool damaged;
    if (probe && pcm && demux_read(s->dmx, &p) && p.size >= (uint32_t)f.block_align)
        wma_decode(probe, p.data, (size_t)f.block_align, pcm, &damaged);
    s->wma_start_drop = probe ? wma_start_drop(probe) : 1;
    wma_destroy(probe);
    rt_free(pcm);
    restart(s);
    s->wma_from = DEMUX_NO_PTS;
    s->channels = f.channels;
    s->rate = f.rate;
    s->wma_align = f.block_align;
    s->max_samples = wma_max_samples(s->wma);
    s->preroll = 2 * wma_frame_len(s->wma); // the frame dropped after a reset, and the overlap before the target
    s->base.backend = "GVG WMA";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "WMA");
    rt_log("wma: WMA %d, %d Hz, %d channels, %d kbit/s, %d-byte %s", f.tag - 0x15f, f.rate, f.channels,
           f.bitrate / 1000, f.block_align, wma_superframes(s->wma) ? "superframes" : "frames");
    return true;
}

static DWORD channel_mask(TrackSource *s)
{
    static const DWORD aac_masks[9] = { 0, 0, 0, 0x7, 0x107, 0x37, 0x3f, 0, 0x63f }; // FL FR FC (LFE) BC/BL BR (SL SR)
    static const DWORD flac_masks[9] = { 0, 0, 0, 0x7, 0x33, 0x37, 0x3f, 0x70f, 0x63f };
    int ch = s->channels;
    if (s->codec == DEMUX_VORBIS)
        return vorbis_channel_mask(ch);
    if (s->codec == DEMUX_AC3)
        return s->ac3_mask;
    if (s->codec == DEMUX_PCM)
        return s->pcmf.mask;
    if (s->codec == DEMUX_DTS)
        return s->dts_mask;
    return s->codec == DEMUX_AAC ? aac_masks[ch] : flac_masks[ch];
}

// The audio track of an MP4 or Matroska/WebM file. Files that are neither
// return MEDIA_UNSUPPORTED, for the next backend to try; a track that
// isn't ours MEDIA_NO_STREAM, which sends it to Media Foundation.
MediaStatus track_open_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    char why[160];
    Demux *dmx;
    if (!demux_open_track(&dmx, path, DEMUX_AUDIO, track, why, sizeof(why)))
        return MEDIA_UNSUPPORTED;
    TrackSource *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &track_vtbl;
    s->dmx = dmx;
    s->t = demux_track(dmx);
    s->codec = s->t->codec;
    s->gain = 1;
    bool ok = false;
    switch (s->codec) {
    case DEMUX_AAC: ok = open_aac(s); break;
    case DEMUX_MP3: ok = open_mp3(s); break;
    case DEMUX_OPUS: ok = open_opus(s); break;
    case DEMUX_VORBIS: ok = open_vorbis(s); break;
    case DEMUX_FLAC: ok = open_flac(s); break;
    case DEMUX_AC3: ok = open_ac3(s); break;
    case DEMUX_WMA: ok = open_wma(s); break;
    case DEMUX_PCM: ok = open_pcm(s); break;
    case DEMUX_DTS: ok = open_dts(s); break;
    case DEMUX_DVAUDIO: ok = open_dvaudio(s); break;
    default: rt_log("track: %s audio (%s) is not ours", demux_container(dmx), s->t->codec_name); break;
    }
    int ch = s->channels;
    if (ok && (ch < 1 || ch > 8 || s->rate <= 0))
        ok = false;
    if (ok) {
        s->pcm = rt_alloc((size_t)s->max_samples * (size_t)ch * sizeof(float));
        s->silence = rt_alloc((size_t)s->max_samples * (size_t)ch * sizeof(float));
        if (!s->pcm || !s->silence) {
            tr_close(&s->base);
            return MEDIA_ERROR;
        }
    }
    if (!ok) {
        tr_close(&s->base);
        return MEDIA_NO_STREAM;
    }
    s->tolerance = s->rate / 5; // 200 ms

    WAVEFORMATEXTENSIBLE *w = &s->wfx;
    w->Format.nChannels = (WORD)ch;
    w->Format.nSamplesPerSec = (DWORD)s->rate;
    w->Format.wBitsPerSample = 32;
    w->Format.nBlockAlign = (WORD)(ch * 4);
    w->Format.nAvgBytesPerSec = w->Format.nSamplesPerSec * w->Format.nBlockAlign;
    if (ch <= 2) {
        w->Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    } else {
        w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        w->Samples.wValidBitsPerSample = 32;
        w->dwChannelMask = channel_mask(s);
        w->SubFormat = subtype_float;
    }
    s->base.format = &w->Format;
    s->base.duration = s->t->duration;
    s->base.track = s->t->index;
    rt_log("track: %s in %s, %d Hz, %d channels, %.3f s", s->base.codec, demux_container(dmx), s->rate, ch,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
