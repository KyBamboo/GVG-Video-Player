// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_ogg.c - Ogg files holding Opus (RFC 7845) or Vorbis (Vorbis I
// specification, appendix A), around our Ogg reader (ogg.c) and decoders
// (opus.c, vorbis.c).
//
// Granule positions count samples (48 kHz ones for Opus). A page's position
// is where the last packet ending on it ends, which places the packets in
// time; the first page's tells where the stream starts. Opus drops the
// encoder's delay (`pre_skip`) from there; a Vorbis stream starting before
// 0 drops what precedes 0. The last page's position cuts the final packet
// short, and pages lost in between leave a gap, filled with silence. A seek
// bisects on the pages' positions and decodes ahead of the target: 80 ms
// for Opus, which is how long its decoder takes to converge, and a long
// block for Vorbis, whose first packet only primes the overlap.
//
// Chained files (RFC 3533 4: streams one after another, as recorded radio
// keeps each song) play link after link: each link's stream gets its own
// headers and decoder, its time follows on from the links before, and a
// seek picks the link before bisecting in it. Links in another format than
// the first are converted to it (channels mixed or repeated, the rate by
// linear interpolation).
#include "media.h"
#include "ogg.h"
#include "opus.h"
#include "vorbis.h"

#define QUEUE_MAX 256

enum { CODEC_OPUS, CODEC_VORBIS };

static const GUID subtype_float = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

typedef struct Queued {
    size_t off, size;
} Queued;

typedef struct LinkInfo {
    bool audio;     // it has a stream of ours
    int rate, channels;
    int64_t t0;     // where it starts, 100 ns, after the links before
    int64_t length; // 100 ns
} LinkInfo;

typedef struct OggSource {
    AudioSource base;
    OggReader r;
    OggLink *links;
    LinkInfo *info;
    int nlinks, link; // the links, and the one being read
    bool quiet;       // (a link set up only to measure it)
    bool dead;        // no link could be set up again: nothing more comes
    int out_rate, out_channels;
    float *conv;      // a chunk converted to the output's format
    size_t conv_cap;
    double rs_t;      // the rate conversion: where the next output sample falls, in input samples of this chunk
    float rs_last[8]; // and the input's last sample before it
    bool rs_primed;
    int codec;
    OpusDecoder *opus;
    VorbisDecoder *vorbis;
    int vorbis_prev_block; // block size of the last packet queued, 0 after a reset
    int channels, rate, pre_skip, preroll, max_samples;
    float gain;     // output gain from the header, as a factor
    int64_t total;  // granule position of the end, -1 if unknown
    int64_t origin; // granule position of time 0: the stream's start (plus Opus's pre-skip)
    WAVEFORMATEXTENSIBLE wfx;
    // packets up to the end of the current page, not yet decoded
    uint8_t *qbuf;
    size_t qlen, qcap;
    Queued q[QUEUE_MAX];
    int qcount, qnext;
    int64_t pos; // granule position where the next packet starts
    bool pos_known;
    int64_t out_end;    // where the output stands, as a granule position
    int64_t skip_until; // drop what comes before (the pre-skip, a seek's pre-roll)
    bool held;          // pcm holds [held_from, held_to), waiting behind a gap's silence
    bool in_gap;        // silence for the gap before it is being output
    int64_t held_from, held_to, held_start;
    float *pcm, *silence;
    uint32_t bad_packets, resyncs, gaps;
} OggSource;

// ---------------------------------------------------------------------------
// The codecs

static void codec_reset(OggSource *s)
{
    if (s->codec == CODEC_OPUS) {
        opus_init(s->opus, s->channels);
    } else {
        vorbis_reset(s->vorbis);
        s->vorbis_prev_block = 0;
    }
}

// Samples a packet will decode to, in order (Vorbis's depend on the packet
// before); -1 for one that won't decode at all.
static int packet_samples(OggSource *s, const uint8_t *p, size_t n)
{
    if (s->codec == CODEC_OPUS) {
        int samples = opus_packet_samples(p, n);
        return samples ? samples : -1;
    }
    int block = vorbis_packet_blocksize(s->vorbis, p, n);
    if (!block)
        return -1;
    int samples = s->vorbis_prev_block ? (s->vorbis_prev_block + block) / 4 : 0;
    s->vorbis_prev_block = block;
    return samples;
}

static bool is_header(const OggSource *s, const uint8_t *p, size_t n)
{
    if (s->codec == CODEC_OPUS)
        return n >= 8 && (!memcmp(p, "OpusHead", 8) || !memcmp(p, "OpusTags", 8));
    return n >= 7 && (p[0] & 1) && !memcmp(p + 1, "vorbis", 6);
}

static int decode(OggSource *s, const uint8_t *p, size_t n)
{
    return s->codec == CODEC_OPUS ? opus_decode(s->opus, p, n, s->pcm) : vorbis_decode(s->vorbis, p, n, s->pcm);
}

// ---------------------------------------------------------------------------
// Packets in time

static bool queue(OggSource *s, const uint8_t *data, size_t size)
{
    if (s->qlen + size > s->qcap) {
        size_t cap = (s->qlen + size) * 2;
        uint8_t *bigger = rt_realloc(s->qbuf, cap);
        if (!bigger)
            return false;
        s->qbuf = bigger;
        s->qcap = cap;
    }
    memcpy(s->qbuf + s->qlen, data, size);
    s->q[s->qcount++] = (Queued){ s->qlen, size };
    s->qlen += size;
    return true;
}

// The packets up to the end of the next page that completes one, placed in
// time by its granule position. False at the end of the stream.
static bool refill(OggSource *s)
{
    s->qcount = s->qnext = 0;
    s->qlen = 0;
    int64_t sum = 0;
    for (;;) {
        const uint8_t *data;
        size_t size;
        int64_t granule;
        bool lost;
        if (!ogg_next_packet(&s->r, &data, &size, &granule, &lost))
            break;
        if (lost) {
            // Pages went missing: what came before is cut off, and the decoder starts afresh.
            s->qcount = 0;
            s->qlen = 0;
            sum = 0;
            s->pos_known = false;
            codec_reset(s);
        }
        if (is_header(s, data, size))
            continue; // when reading from the start
        int n = packet_samples(s, data, size);
        if (n < 0) {
            if (s->bad_packets++ < 3)
                rt_log("%s: undecodable packet near byte %llu", s->base.codec, (unsigned long long)s->r.page_offset);
        } else if (!queue(s, data, size)) {
            return false;
        } else {
            sum += n;
        }
        if (granule == -1 && s->qcount < QUEUE_MAX)
            continue;
        if (granule == -1) { // no page ends here (damaged stream): carry on from where we are
            if (!s->pos_known)
                s->pos = s->out_end;
            s->pos_known = true;
            return true;
        }

        int64_t start = granule - sum;
        if (!s->pos_known) {
            s->pos = start;
            s->pos_known = true;
        } else if (start != s->pos) {
            // The last page ends early, trimming its packets; any other mismatch trusts the page.
            bool last = s->total >= 0 && granule >= s->total;
            if (!(last && start < s->pos)) {
                if (s->resyncs++ < 3)
                    rt_log("%s: timestamps jump by %lld samples", s->base.codec, (long long)(start - s->pos));
                s->pos = start;
            }
        }
        if (s->qcount)
            return true;
        sum = 0; // a page of damaged packets only
    }
    if (s->qcount && !s->pos_known) {
        s->pos = s->out_end;
        s->pos_known = true;
    }
    return s->qcount > 0;
}

// ---------------------------------------------------------------------------
// AudioSource

static MediaStatus link_setup(OggSource *s, int k, char *err, size_t errcap);
static bool next_link(OggSource *s);

// A chunk of the current link's samples in the output's format: channels mixed down, repeated or left out, the rate
// by linear interpolation (carried on from chunk to chunk)
static bool convert(OggSource *s, AudioChunk *out, const float *in, size_t frames)
{
    int ci = RT_MIN(s->channels, 8), co = s->out_channels;
    double step = (double)s->rate / s->out_rate;
    size_t most = (size_t)((double)frames / step) + 2;
    if (most * (size_t)co > s->conv_cap) {
        float *bigger = rt_realloc(s->conv, most * (size_t)co * 2 * sizeof(float));
        if (!bigger)
            return false;
        s->conv = bigger;
        s->conv_cap = most * (size_t)co * 2;
    }
    if (!s->rs_primed) {
        for (int c = 0; c < ci; c++)
            s->rs_last[c] = in[c];
        s->rs_t = 0;
        s->rs_primed = true;
    }
    float *o = s->conv, v[8];
    size_t n = 0;
    // output samples at rs_t, rs_t + step...: between input samples i and i + 1 (i = -1: the last chunk's last)
    for (; s->rs_t <= (double)frames - 1 && n < most; s->rs_t += step, n++) {
        double fl = s->rs_t < 0 ? -1 : (double)(size_t)s->rs_t;
        int64_t i = (int64_t)fl;
        double f = s->rs_t - fl;
        for (int c = 0; c < ci; c++) {
            float a = i < 0 ? s->rs_last[c] : in[(size_t)i * (size_t)s->channels + (size_t)c];
            float b = f > 0 ? in[(size_t)(i + 1) * (size_t)s->channels + (size_t)c] : a;
            v[c] = a + (float)((b - a) * f);
        }
        if (ci == co || co > 1) {
            for (int c = 0; c < co; c++)
                o[c] = ci == 1 ? v[0] : c < ci ? v[c] : 0; // (mono to every channel; extra channels left out)
        } else {
            float sum = 0; // to mono: the mean
            for (int c = 0; c < ci; c++)
                sum += v[c];
            o[0] = sum / (float)ci;
        }
        o += co;
    }
    s->rs_t -= (double)frames;
    for (int c = 0; c < ci; c++)
        s->rs_last[c] = in[(frames - 1) * (size_t)s->channels + (size_t)c];
    out->data = (const uint8_t *)s->conv;
    out->size = (uint32_t)(n * (size_t)co * sizeof(float));
    return true;
}

static MediaStatus og_read(AudioSource *as, AudioChunk *out)
{
    OggSource *s = (OggSource *)as;
    memset(out, 0, sizeof(*out));
    if (s->dead)
        return MEDIA_EOF;
    for (;;) {
        int ch = s->channels;
        bool same = s->channels == s->out_channels && s->rate == s->out_rate;
        int64_t t0 = s->info[s->link].t0;
        if (!s->held) {
            if (s->qnext >= s->qcount && !refill(s)) {
                if (!next_link(s))
                    return MEDIA_EOF;
                continue;
            }
            Queued *q = &s->q[s->qnext++];
            int n = decode(s, s->qbuf + q->off, q->size);
            if (n <= 0)
                continue;
            int64_t start = s->pos, end = start + n;
            s->pos = end;
            // Drop the pre-skip or pre-roll, repeats, and what lies past the end
            int64_t from = RT_MAX(start, RT_MAX(s->skip_until, s->out_end)), to = end;
            if (s->total >= 0 && to > s->total)
                to = s->total;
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
                       (long long)(s->out_end - s->origin));
            s->in_gap = true;
            out->pts = t0 + rt_muldiv64(s->out_end - s->origin, HNS_PER_SEC, s->rate);
            out->data = (const uint8_t *)s->silence;
            out->size = (uint32_t)((size_t)gap * (size_t)ch * sizeof(float));
            s->out_end += gap;
            if (!same && !convert(s, out, s->silence, (size_t)gap))
                return MEDIA_ERROR;
            return MEDIA_OK;
        }
        s->held = false;
        float *p = s->pcm + (size_t)(s->held_from - s->held_start) * (size_t)ch;
        size_t count = (size_t)(s->held_to - s->held_from) * (size_t)ch;
        if (s->gain != 1)
            for (size_t i = 0; i < count; i++)
                p[i] *= s->gain;
        out->pts = t0 + rt_muldiv64(s->held_from - s->origin, HNS_PER_SEC, s->rate);
        out->data = (const uint8_t *)p;
        out->size = (uint32_t)(count * sizeof(float));
        s->out_end = s->held_to;
        if (!same && !convert(s, out, p, (size_t)(s->held_to - s->held_from)))
            return MEDIA_ERROR;
        return MEDIA_OK;
    }
}

static void og_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    memset(c, 0, sizeof(*c));
}

static bool og_seek(AudioSource *as, int64_t pts)
{
    OggSource *s = (OggSource *)as;
    // the link the time falls in
    int k = -1;
    for (int i = 0; i < s->nlinks; i++)
        if (s->info[i].audio && (k < 0 || s->info[i].t0 <= pts))
            k = i;
    if (k < 0 || pts >= s->info[k].t0 + s->info[k].length)
        return false; // (past the end: as with one link, nothing changes)
    if (k != s->link) {
        char err[160];
        if (link_setup(s, k, err, sizeof(err)) != MEDIA_OK) {
            if (link_setup(s, s->link, err, sizeof(err)) != MEDIA_OK) // (back to the link it was in)
                s->dead = true;
            return false;
        }
    }
    int64_t local = pts - s->info[k].t0;
    int64_t target = rt_muldiv64(local < 0 ? 0 : local, s->rate, HNS_PER_SEC) + s->origin;
    if (s->total >= 0 && target >= s->total)
        return false;
    int64_t preroll = RT_MAX(target - s->preroll, 0);

    // The last page ending at or before the pre-roll point: bisect, then walk.
    // The header pages are at position 0, so there always is one.
    uint64_t lo = s->links[k].start, hi = s->links[k].end, off;
    int64_t g;
    while (hi - lo > 65536) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (ogg_seek_page(&s->r, mid, &g, &off) && g <= preroll && off > lo)
            lo = off;
        else
            hi = mid;
    }
    if (!ogg_seek_page(&s->r, lo, &g, &off) || g > preroll)
        return false;
    for (;;) {
        uint64_t next_off;
        int64_t next_g;
        if (!ogg_seek_page(&s->r, off + 1, &next_g, &next_off) || next_g > preroll)
            break;
        g = next_g;
        off = next_off;
    }
    if (!ogg_seek_page(&s->r, off, &g, &off))
        return false;

    // Decoding restarts after that page; the next one to end places the packets.
    codec_reset(s);
    s->qcount = s->qnext = 0;
    s->held = false;
    s->pos_known = false;
    s->skip_until = s->out_end = target;
    s->rs_primed = false;
    return true;
}

static void og_close(AudioSource *as)
{
    OggSource *s = (OggSource *)as;
    if (!s)
        return;
    ogg_close(&s->r);
    rt_free(s->links);
    rt_free(s->info);
    rt_free(s->conv);
    rt_free(s->opus);
    vorbis_destroy(s->vorbis);
    rt_free(s->qbuf);
    rt_free(s->pcm);
    rt_free(s->silence);
    rt_free(s);
}

static const AudioSourceVtbl ogg_vtbl = { og_read, og_release, og_seek, og_close };

// Opus identification header (RFC 7845 5.1).
static MediaStatus open_opus(OggSource *s, char *err, size_t errcap)
{
    const uint8_t *h;
    size_t size;
    int64_t granule;
    bool lost;
    if (!ogg_next_packet(&s->r, &h, &size, &granule, &lost) || size < 19 || (h[8] & 0xf0)) {
        rt_snprintf(err, errcap, "damaged or unsupported Opus header");
        return MEDIA_ERROR;
    }
    s->channels = h[9];
    s->pre_skip = h[10] | h[11] << 8;
    int gain_q8 = (int16_t)(h[16] | h[17] << 8), family = h[18];
    uint32_t input_rate = (uint32_t)h[12] | (uint32_t)h[13] << 8 | (uint32_t)h[14] << 16 | (uint32_t)h[15] << 24;
    if (family != 0 || s->channels < 1 || s->channels > 2) // multichannel mappings: not yet
        return MEDIA_UNSUPPORTED;
    s->gain = gain_q8 ? (float)rt_exp2(gain_q8 / 256.0 * 0.16609640474436813) : 1; // dB/20 * log2(10)
    s->rate = 48000;
    s->preroll = 3840; // 80 ms
    s->max_samples = OPUS_MAX_SAMPLES;
    if (!(s->opus = rt_alloc(sizeof(OpusDecoder))))
        return MEDIA_ERROR;
    opus_init(s->opus, s->channels);
    if (!s->base.backend) {
        s->base.backend = "GVG Opus";
        rt_snprintf(s->base.codec, sizeof(s->base.codec), "Opus");
    }
    if (!s->quiet)
        rt_log("opus: %d channels, pre-skip %d, gain %d/256 dB, input %u Hz", s->channels, s->pre_skip, gain_q8,
               input_rate);
    return MEDIA_OK;
}

// Vorbis identification, comment and setup headers (4.2).
static MediaStatus open_vorbis(OggSource *s, char *err, size_t errcap)
{
    const uint8_t *p;
    size_t size;
    int64_t granule;
    bool lost;
    uint8_t ident[64];
    size_t ident_len = 0;
    for (int i = 0; i < 3; i++) {
        if (!ogg_next_packet(&s->r, &p, &size, &granule, &lost) || size < 7 || p[0] != 2 * i + 1
            || memcmp(p + 1, "vorbis", 6)) {
            rt_snprintf(err, errcap, "damaged Vorbis headers");
            return MEDIA_ERROR;
        }
        if (i == 0) {
            ident_len = RT_MIN(size, sizeof(ident));
            memcpy(ident, p, ident_len);
        }
    }
    s->vorbis = vorbis_create(ident, ident_len, p, size, err, errcap);
    if (!s->vorbis)
        return MEDIA_ERROR;
    s->channels = vorbis_channels(s->vorbis);
    s->rate = (int)vorbis_rate(s->vorbis);
    if (s->channels > 8 || s->rate > 384000)
        return MEDIA_UNSUPPORTED;
    s->gain = 1;
    s->preroll = vorbis_long_block(s->vorbis);
    s->max_samples = vorbis_long_block(s->vorbis) / 2;
    if (!s->base.backend) {
        s->base.backend = "GVG Vorbis";
        rt_snprintf(s->base.codec, sizeof(s->base.codec), "Vorbis");
    }
    if (!s->quiet)
        rt_log("vorbis: %d channels, %d Hz, blocks up to %d", s->channels, s->rate, vorbis_long_block(s->vorbis));
    return MEDIA_OK;
}

// Link k's stream ready to play from its start: its headers read, a decoder for it, where it starts and ends.
// MEDIA_NO_STREAM if the link has no stream of ours.
static MediaStatus link_setup(OggSource *s, int k, char *err, size_t errcap)
{
    rt_free(s->opus);
    s->opus = NULL;
    vorbis_destroy(s->vorbis);
    s->vorbis = NULL;
    s->pre_skip = 0; // (what a link before set)
    s->vorbis_prev_block = 0;
    MediaStatus st = MEDIA_NO_STREAM;
    if (ogg_select_link(&s->r, &s->links[k], "OpusHead", 8)) {
        s->codec = CODEC_OPUS;
        st = open_opus(s, err, errcap);
    } else if (ogg_select_link(&s->r, &s->links[k], "\x01vorbis", 7)) {
        s->codec = CODEC_VORBIS;
        st = open_vorbis(s, err, errcap);
    }
    if (st != MEDIA_OK)
        return st;
    size_t need = (size_t)s->max_samples * (size_t)s->channels;
    rt_free(s->pcm);
    rt_free(s->silence);
    s->pcm = rt_alloc(need * sizeof(float));
    s->silence = rt_alloc(need * sizeof(float)); // (zeroed)
    if (!s->pcm || !s->silence)
        return MEDIA_ERROR;
    // where the stream starts, from its first page; and where it ends, from its last
    s->link = k;
    s->total = ogg_last_granule(&s->r);
    s->qcount = s->qnext = 0;
    s->held = false;
    s->pos_known = false;
    s->out_end = s->skip_until = 0;
    refill(s);
    s->origin = RT_MAX(s->pos, 0) + s->pre_skip;
    s->skip_until = s->out_end = s->origin;
    s->rs_primed = false;
    s->rs_t = 0;
    return MEDIA_OK;
}

static bool next_link(OggSource *s)
{
    for (int k = s->link + 1; k < s->nlinks; k++)
        if (s->info[k].audio) {
            char err[160];
            if (link_setup(s, k, err, sizeof(err)) == MEDIA_OK) {
                rt_log("%s: link %d of %d at %.3f s", s->base.codec, k + 1, s->nlinks, (double)s->info[k].t0 / HNS_PER_SEC);
                return true;
            }
        }
    return false;
}

MediaStatus ogg_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    OggSource *s = rt_alloc(sizeof(*s));
    if (!s)
        return MEDIA_ERROR;
    memset(s, 0, sizeof(*s));
    s->base.vt = &ogg_vtbl;
    if (!ogg_open(&s->r, path)) {
        rt_free(s);
        return MEDIA_UNSUPPORTED;
    }
    s->links = rt_alloc(sizeof(OggLink) * OGG_MAX_LINKS);
    s->info = rt_alloc(sizeof(LinkInfo) * OGG_MAX_LINKS);
    if (!s->links || !s->info) {
        og_close(&s->base);
        return MEDIA_ERROR;
    }
    s->nlinks = ogg_find_links(&s->r, s->links, OGG_MAX_LINKS);
    // each link once, to measure it; then the first with audio, to play
    MediaStatus st = MEDIA_UNSUPPORTED;
    int first = -1;
    int64_t t = 0;
    for (int k = 0; k < s->nlinks; k++) {
        s->quiet = first >= 0;
        MediaStatus ls = link_setup(s, k, err, errcap);
        LinkInfo *li = &s->info[k];
        li->t0 = t;
        if (ls != MEDIA_OK) {
            if (first < 0 && ls != MEDIA_NO_STREAM)
                st = ls; // (the first link's reason, if no link plays)
            continue;
        }
        li->audio = true;
        li->rate = s->rate;
        li->channels = s->channels;
        li->length = s->total > s->origin ? rt_muldiv64(s->total - s->origin, HNS_PER_SEC, s->rate) : 0;
        t += li->length;
        if (first < 0)
            first = k;
    }
    s->quiet = true; // (each link was logged as it was measured; switching to one logs its own line)
    if (first < 0 || link_setup(s, first, err, errcap) != MEDIA_OK) {
        og_close(&s->base);
        return st == MEDIA_OK ? MEDIA_UNSUPPORTED : st;
    }
    int ch = s->out_channels = s->channels;
    s->out_rate = s->rate;
    WAVEFORMATEXTENSIBLE *w = &s->wfx;
    w->Format.nChannels = (WORD)ch;
    w->Format.nSamplesPerSec = (DWORD)s->rate;
    w->Format.wBitsPerSample = 32;
    w->Format.nBlockAlign = (WORD)(ch * 4);
    w->Format.nAvgBytesPerSec = w->Format.nSamplesPerSec * w->Format.nBlockAlign;
    if (ch <= 2) {
        w->Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    } else { // Vorbis's layouts, delivered in WAVE order
        w->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        w->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        w->Samples.wValidBitsPerSample = 32;
        w->dwChannelMask = vorbis_channel_mask(ch);
        w->SubFormat = subtype_float;
    }
    s->base.format = &w->Format;
    s->base.duration = t;
    rt_log("%s: starts at %lld, %lld samples", s->base.codec, (long long)s->pos, (long long)(s->total - s->origin));
    if (s->nlinks > 1) {
        int audio = 0, other = 0;
        for (int k = 0; k < s->nlinks; k++)
            audio += s->info[k].audio, other += s->info[k].audio && (s->info[k].rate != s->out_rate ||
                                                                      s->info[k].channels != s->out_channels);
        rt_log("ogg: a chained file, %d links (%d with sound%s), %.3f s in all", s->nlinks, audio,
               other ? ", some in another format, converted" : "", (double)t / HNS_PER_SEC);
    }
    *out = &s->base;
    return MEDIA_OK;
}
