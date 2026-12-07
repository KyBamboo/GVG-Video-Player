// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// heifseq.c - HEIF image sequences (ISO/IEC 23008-12 7; AVIF's 'avis'), for the picture viewer. See heif.h.
//
// The sequence is a track of handler 'pict' (or 'vide') whose samples are HEVC ('hvc1', 'hev1') or AV1 ('av01')
// pictures, as video is; its alpha, an auxiliary track (handler 'auxv') referring to it with 'auxl' whose 'auxi'
// names alpha (or names nothing), the luma of each of its pictures, frame for frame; a 'prem' reference between
// them says the colours were multiplied by alpha. Both are decoded by the video decoders, in software
// (media_open_picture_track), and converted as still items are (heif_planes_to_rgba): with the track's colr nclx,
// else the bitstream's own colour description, BT.601 where neither says.
//
// What shows when (ISO/IEC 14496-12 8.6.6): the edit list, each edit a stretch of the media from a media time for
// a duration, or an empty one (nothing shown: a pause); its frames those whose composition times fall in the stretch
// (a sample with the offset 0x80000000 never does: it isn't for showing), the last one held where the stretch goes
// on past the media's end; with the list's repeat flag, all over again until the track's duration (all 1s:
// forever), the last time as far as it reaches. Without an edit list: every frame, forever (as browsers loop them).
// The decoder gives frames in presentation order; a stretch that goes back starts it again.
#include "heif.h"
#include "media.h"
#include "mp4.h"
#include "hevc_still.h"
#include <errno.h> // EAGAIN, for AV1_ERR()
#include "av1/api.h"

struct HeifSeq {
    wchar_t *path;
    int colour_index, alpha_index; // the tracks, as media_open_picture_track numbers them (alpha: -1 for none)
    VideoSource *colour, *alpha;
    uint32_t w, h;
    int frames, plays, bit_depth;
    char codec[8];
    int matrix;        // matrix_coefficients (2: unspecified)
    bool full_range;
    int primaries, transfer; // the colours': the track's colr, else the bitstream's (2: unspecified)
    int chroma_pos;    // HeifPlanes.chroma_pos (AV1's from its sequence header)
    bool prem;
    int64_t *pts, *dur; // the samples' presentation times in order, and how long each shows (100 ns)
    uint8_t *rgba;
    // what shows: frame (in presentation order; -1 nothing) and for how long, one play's worth
    struct Shown { int frame; int64_t dur; } *tl;
    int tl_n, limit, tpos;
    int next;          // the frame the decoder gives next
    int cur;           // the frame in rgba (-1: none)
    bool alpha_ended;  // the alpha track ran out before the colour track
};

// How long the frame presented at pts shows: until the next one (the last: until the track ends)
static int64_t frame_duration(const HeifSeq *s, int64_t pts, int64_t fallback)
{
    int lo = 0, hi = s->frames - 1;
    while (s->pts && lo <= hi) {
        int mid = (lo + hi) / 2;
        if (s->pts[mid] == pts)
            return s->dur[mid] > 0 ? s->dur[mid] : fallback;
        if (s->pts[mid] < pts)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return fallback;
}

static int to_ms(int64_t d)
{
    return (int)((d + 5000) / 10000);
}

uint32_t heif_seq_width(const HeifSeq *s) { return s->w; }
uint32_t heif_seq_height(const HeifSeq *s) { return s->h; }
int heif_seq_frames(const HeifSeq *s) { return s->tl_n; }
int heif_seq_plays(const HeifSeq *s) { return s->plays; }
int heif_seq_limit(const HeifSeq *s) { return s->limit; }
const char *heif_seq_codec(const HeifSeq *s) { return s->codec; }
int heif_seq_bit_depth(const HeifSeq *s) { return s->bit_depth; }
bool heif_seq_alpha(const HeifSeq *s) { return s->alpha_index >= 0; }

static bool coded(const Mp4Track *t)
{
    return t->codec == MP4_FOURCC('h', 'v', 'c', '1') || t->codec == MP4_FOURCC('h', 'e', 'v', '1')
        || t->codec == MP4_FOURCC('a', 'v', '0', '1');
}

static bool contains(const char *s, const char *t)
{
    for (; *s; s++) {
        size_t k = 0;
        while (t[k] && s[k] == t[k])
            k++;
        if (!t[k])
            return true;
    }
    return false;
}

void heif_seq_close(HeifSeq *s)
{
    if (!s)
        return;
    if (s->colour)
        s->colour->vt->close(s->colour);
    if (s->alpha)
        s->alpha->vt->close(s->alpha);
    rt_free(s->path);
    rt_free(s->pts);
    rt_free(s->dur);
    rt_free(s->rgba);
    rt_free(s->tl);
    rt_free(s);
}

static void shown_add(HeifSeq *s, int *cap, int frame, int64_t dur)
{
    if (dur <= 0)
        return;
    if (s->tl_n == *cap) {
        int c = *cap ? *cap * 2 : 64;
        struct Shown *more = rt_realloc(s->tl, (size_t)c * sizeof(*more));
        if (!more)
            return;
        s->tl = more, *cap = c;
    }
    s->tl[s->tl_n].frame = frame;
    s->tl[s->tl_n++].dur = dur;
}

// What shows, from the edit list (s->pts and s->dur set: the frames' presentation times and durations)
static void timeline(HeifSeq *s, const Mp4Track *t)
{
    int cap = 0;
    // the frames' composition times on the media's own clock (the pts had the edit list's start applied)
    int64_t shift = t->media_start_hns - t->delay_hns;
    int64_t media_end = s->frames ? s->pts[s->frames - 1] + shift + s->dur[s->frames - 1] : 0;
    if (!t->edit_count) {
        for (int k = 0; k < s->frames; k++)
            if (s->pts[k] + shift >= 0) // (a sample before the media's start isn't for showing)
                shown_add(s, &cap, k, s->dur[k]);
    } else {
        for (int e = 0; e < t->edit_count; e++) {
            int64_t start = t->edits[e].media_hns, seg = t->edits[e].seg_hns;
            if (start < 0) { // an empty edit: a pause
                shown_add(s, &cap, -1, seg);
                continue;
            }
            int last = -1;
            for (int k = 0; k < s->frames; k++) {
                int64_t a = RT_MAX(s->pts[k] + shift, start), b = RT_MIN(s->pts[k] + shift + s->dur[k], start + seg);
                if (b > a) {
                    shown_add(s, &cap, k, b - a);
                    last = s->tl_n - 1;
                }
            }
            if (last >= 0 && start + seg > media_end) // (past the media's end: its last frame stays)
                s->tl[last].dur += start + seg - RT_MAX(media_end, start);
        }
    }
    if (!s->tl_n) { // (nothing it says to show: every frame)
        for (int k = 0; k < s->frames; k++)
            shown_add(s, &cap, k, s->dur[k] > 0 ? s->dur[k] : HNS_PER_SEC / 10);
    }
    // how much shows: an edit list once, or repeated to the track's duration; without one, forever
    s->limit = s->plays = 0;
    if (t->edit_count && !t->repeat) {
        s->limit = s->tl_n, s->plays = 1;
    } else if (t->edit_count && t->tkhd_duration > 0 && t->movie_timescale) {
        int64_t total = rt_muldiv64(t->tkhd_duration, HNS_PER_SEC, t->movie_timescale), once = 0;
        for (int i = 0; i < s->tl_n; i++)
            once += s->tl[i].dur;
        if (once > 0) {
            int64_t full = RT_MIN(total / once, (int64_t)1 << 20), rest = total - full * once;
            int extra = 0;
            for (int64_t at = 0; extra < s->tl_n && at < rest; extra++)
                at += s->tl[extra].dur;
            s->plays = (int)full + (extra > 0);
            s->limit = (int)(full * s->tl_n) + extra;
            if (!s->limit)
                s->limit = 1;
        }
    }
}

// An AV1 track's chroma siting and (colour) colour, from its av1C's sequence header or else its first samples'
static void av1_colour(HeifSeq *s, const Mp4Track *t, bool colour)
{
    Av1SequenceHeader seq;
    bool found = t->config && t->config_size > 4 && !av1_parse_sequence_header(&seq, t->config + 4, t->config_size - 4);
    Demux *d = NULL;
    char why[96];
    if (!found && demux_open_track(&d, s->path, DEMUX_VIDEO, s->colour_index, why, sizeof(why))) {
        DemuxPacket pkt;
        for (int i = 0; i < 8 && !found && demux_read(d, &pkt); i++)
            found = pkt.size && !av1_parse_sequence_header(&seq, pkt.data, pkt.size);
        demux_close(d);
    }
    if (found)
        s->chroma_pos = heif_av1_chroma_pos((int)seq.chr);
    if (found && colour) {
        s->matrix = (int)seq.mtrx;
        s->full_range = seq.color_range != 0;
        s->primaries = (int)seq.pri;
        s->transfer = (int)seq.trc;
    }
}

void heif_seq_colour(const HeifSeq *s, int *primaries, int *transfer)
{
    *primaries = s->primaries;
    *transfer = s->transfer;
}

static bool open_sources(HeifSeq *s, char *err, size_t errcap)
{
    if (media_open_picture_track(s->path, DEMUX_VIDEO, s->colour_index, &s->colour, err, errcap) != MEDIA_OK)
        return false;
    if (s->alpha_index >= 0) {
        char why[160] = "";
        if (media_open_picture_track(s->path, DEMUX_AUX_VIDEO, s->alpha_index, &s->alpha, why, sizeof(why)) != MEDIA_OK) {
            rt_log("heif: the sequence's alpha track won't decode (%s)", why);
            s->alpha_index = -1;
            s->alpha = NULL;
        }
    }
    return true;
}

HeifSeq *heif_seq_open(const wchar_t *path, char *err, size_t errcap)
{
    if (errcap)
        err[0] = 0;
    HeifSeq *s = rt_alloc(sizeof(*s));
    if (!s || !(s->path = rt_wcsdup(path))) {
        rt_free(s);
        rt_strcpy(err, errcap, "out of memory");
        return NULL;
    }
    Mp4File m;
    if (!mp4_open(&m, path, err, errcap)) {
        heif_seq_close(s);
        return NULL;
    }
    // the picture track: the first 'pict' one we decode, else the first such 'vide' one
    const Mp4Track *ct = NULL, *t;
    s->colour_index = s->alpha_index = -1;
    for (int pass = 0; pass < 2 && !ct; pass++)
        for (int n = 0; (t = mp4_nth_track(&m, MP4_FOURCC('v', 'i', 'd', 'e'), n)) != NULL; n++)
            if (coded(t) && (pass || t->handler == MP4_FOURCC('p', 'i', 'c', 't'))) {
                ct = t;
                s->colour_index = n;
                break;
            }
    if (!ct) {
        rt_strcpy(err, errcap, "no HEVC or AV1 picture track");
        mp4_close(&m);
        heif_seq_close(s);
        return NULL;
    }
    // its alpha
    const Mp4Track *at = NULL;
    for (int n = 0; (t = mp4_nth_track(&m, MP4_FOURCC('a', 'u', 'x', 'v'), n)) != NULL; n++)
        if (coded(t) && t->auxl == ct->id
            && (!t->aux_type[0] || contains(t->aux_type, "alpha") || contains(t->aux_type, "auxid:1"))) {
            at = t;
            s->alpha_index = n;
            break;
        }
    s->prem = at && (ct->prem == at->id || at->prem == ct->id);
    s->frames = (int)ct->sample_count;
    s->w = ct->width, s->h = ct->height;
    s->pts = rt_alloc((size_t)RT_MAX(s->frames, 1) * sizeof(int64_t));
    s->dur = rt_alloc((size_t)RT_MAX(s->frames, 1) * sizeof(int64_t));
    if (s->pts && s->dur && s->frames) { // in presentation order (decode order nearly is: an insertion sort)
        for (int i = 0; i < s->frames; i++) {
            int64_t v = ct->samples[i].pts;
            int j = i;
            for (; j > 0 && s->pts[j - 1] > v; j--)
                s->pts[j] = s->pts[j - 1];
            s->pts[j] = v;
        }
        for (int i = 0; i + 1 < s->frames; i++)
            s->dur[i] = s->pts[i + 1] - s->pts[i];
        int64_t last = ct->duration - (s->pts[s->frames - 1] - s->pts[0]);
        s->dur[s->frames - 1] = last > 0 ? last : s->frames > 1 ? s->dur[s->frames - 2] : 0;
    }
    bool hevc = ct->codec != MP4_FOURCC('a', 'v', '0', '1');
    rt_strcpy(s->codec, sizeof(s->codec), hevc ? "HEVC" : "AV1");
    if (s->pts && s->dur)
        timeline(s, ct);
    s->cur = -1;
    // colour: the track's colr, else the bitstream's
    s->matrix = s->primaries = s->transfer = 2;
    bool colr = ct->colr_primaries || ct->colr_transfer || ct->colr_matrix;
    if (colr) {
        s->matrix = ct->colr_matrix;
        s->full_range = ct->colr_full_range;
        s->primaries = ct->colr_primaries;
        s->transfer = ct->colr_transfer;
    } else if (hevc && ct->config) {
        hevc_config_colour(ct->config, ct->config_size, &s->matrix, &s->full_range, &s->primaries, &s->transfer);
    }
    if (!hevc)
        av1_colour(s, ct, !colr);
    if (s->matrix == 2 || s->matrix == 3 || s->matrix > 14)
        s->matrix = 6;
    mp4_close(&m);
    if (!s->frames || !s->tl_n || !open_sources(s, err, errcap)) {
        if (!err[0])
            rt_strcpy(err, errcap, "a track without pictures");
        heif_seq_close(s);
        return NULL;
    }
    return s;
}

// A track from its start again (reopened); false if it won't open
static bool restart(HeifSeq *s, bool alpha)
{
    VideoSource **src = alpha ? &s->alpha : &s->colour;
    if (*src)
        (*src)->vt->close(*src);
    *src = NULL;
    char why[160] = "";
    return media_open_picture_track(s->path, alpha ? DEMUX_AUX_VIDEO : DEMUX_VIDEO,
                                    alpha ? s->alpha_index : s->colour_index, src, why, sizeof(why)) == MEDIA_OK;
}

// The next frame of a track (with the decoder's own planes); false if none comes
static bool next_frame(HeifSeq *s, bool alpha, VideoFrame *f)
{
    VideoSource *src = alpha ? s->alpha : s->colour;
    if (!src)
        return false;
    MediaStatus st = src->vt->read(src, f);
    if (st == MEDIA_OK && f->full[0])
        return true;
    if (st == MEDIA_OK)
        src->vt->release(src, f);
    return false;
}

// Both tracks from their starts again
static bool restart_both(HeifSeq *s)
{
    if (!restart(s, false))
        return false;
    if (s->alpha_index >= 0 && !restart(s, true))
        s->alpha_index = -1;
    s->next = 0;
    s->alpha_ended = false;
    return true;
}

// A frame's own planes, inside its crop
static void frame_planes(const VideoFrame *f, HeifPlanes *p)
{
    memset(p, 0, sizeof(*p));
    p->w = (int)f->format.crop_w, p->h = (int)f->format.crop_h;
    p->bits = f->full_bits ? f->full_bits : (f->full_bps > 1 ? 10 : 8);
    p->chroma = f->full_chroma;
    int bps = f->full_bps ? f->full_bps : 1;
    int sx = p->chroma == 1 || p->chroma == 2, sy = p->chroma == 1;
    for (int c = 0; c < (p->chroma ? 3 : 1); c++) {
        uint32_t x0 = c ? f->format.crop_x >> sx : f->format.crop_x, y0 = c ? f->format.crop_y >> sy : f->format.crop_y;
        p->plane[c] = f->full[c] + (size_t)y0 * (size_t)f->full_pitch[c] + (size_t)x0 * (size_t)bps;
        p->stride[c] = f->full_pitch[c] / bps;
    }
    p->full_range = f->format.full_range;
}

// Frame k (in presentation order) into rgba: the decoder run on to it, from the start again if it's behind
static bool decode_to(HeifSeq *s, int k)
{
    if (k == s->cur && s->rgba)
        return true;
    if (k < s->next && !restart_both(s))
        return false;
    while (s->next <= k) {
        VideoFrame f, a;
        if (!next_frame(s, false, &f))
            return s->cur >= 0; // (the track ended sooner: its last frame stays)
        bool want = s->next == k, have_alpha = false;
        if (s->alpha_index >= 0 && !s->alpha_ended) {
            have_alpha = next_frame(s, true, &a);
            s->alpha_ended = !have_alpha; // (an alpha track that ends sooner leaves the frames after it opaque)
        }
        bool ok = true;
        if (want) {
            HeifPlanes p;
            frame_planes(&f, &p);
            p.matrix = s->matrix, p.full_range = s->full_range, p.chroma_pos = s->chroma_pos;
            if (!s->bit_depth)
                s->bit_depth = p.bits;
            if (!s->rgba || (uint32_t)p.w != s->w || (uint32_t)p.h != s->h) { // (the track's size, else its pictures')
                rt_free(s->rgba);
                s->w = (uint32_t)p.w, s->h = (uint32_t)p.h;
                s->rgba = rt_alloc((size_t)s->w * s->h * 4);
            }
            ok = s->rgba != NULL;
            if (ok)
                heif_planes_to_rgba(&p, s->rgba, s->w, s->h, 0, 0);
            if (ok && have_alpha) {
                HeifPlanes ap;
                frame_planes(&a, &ap);
                ap.chroma = 0; // (its luma)
                ap.matrix = 6;
                uint8_t *grey = (uint32_t)ap.w == s->w && (uint32_t)ap.h == s->h ? rt_alloc((size_t)s->w * s->h * 4) : NULL;
                if (grey) {
                    heif_planes_to_rgba(&ap, grey, s->w, s->h, 0, 0);
                    for (size_t i = 0; i < (size_t)s->w * s->h; i++)
                        s->rgba[4 * i + 3] = grey[4 * i];
                    if (s->prem)
                        heif_unpremultiply(s->rgba, (size_t)s->w * s->h);
                    rt_free(grey);
                }
            }
            s->cur = k;
        }
        s->colour->vt->release(s->colour, &f);
        if (have_alpha)
            s->alpha->vt->release(s->alpha, &a);
        s->next++;
        if (!ok)
            return false;
    }
    return true;
}

const uint8_t *heif_seq_next(HeifSeq *s, int *delay_ms)
{
    if (s->tpos >= s->tl_n)
        s->tpos = 0; // (the next play)
    const struct Shown *e = &s->tl[s->tpos++];
    if (e->frame < 0) { // a pause: nothing shown
        if (!s->rgba && !(s->rgba = rt_alloc((size_t)s->w * s->h * 4)))
            return NULL;
        memset(s->rgba, 0, (size_t)s->w * s->h * 4);
        s->cur = -1;
    } else if (!decode_to(s, e->frame)) {
        return NULL;
    }
    int ms = to_ms(e->dur);
    *delay_ms = ms <= 10 ? 100 : ms; // (as browsers show them)
    return s->rgba;
}

bool heif_seq_next_planes(HeifSeq *s, bool alpha, uint8_t **out, size_t *len, int *delay_ms)
{
    *out = NULL;
    *len = 0;
    VideoFrame f;
    VideoSource *src = alpha ? s->alpha : s->colour;
    if (!src || src->vt->read(src, &f) != MEDIA_OK)
        return false;
    if (!f.full[0]) {
        src->vt->release(src, &f);
        return false;
    }
    HeifPlanes p;
    frame_planes(&f, &p);
    int bps = p.bits > 8 ? 2 : 1, sx = p.chroma == 1 || p.chroma == 2, sy = p.chroma == 1;
    int cw = (p.w + sx) >> sx, ch = (p.h + sy) >> sy;
    size_t n = 7 * 4 + ((size_t)p.w * p.h + (p.chroma ? 2 * (size_t)cw * ch : 0)) * bps;
    uint8_t *o = rt_alloc(n);
    if (o) {
        uint32_t head[7] = { (uint32_t)p.w, (uint32_t)p.h, (uint32_t)p.bits, (uint32_t)p.chroma,
                             (uint32_t)(alpha ? 2 : s->matrix), alpha ? p.full_range : s->full_range,
                             (uint32_t)to_ms(frame_duration(s, f.pts, f.duration)) };
        memcpy(o, head, sizeof(head));
        uint8_t *q = o + sizeof(head);
        for (int c = 0; c < (p.chroma ? 3 : 1); c++)
            for (int y = 0; y < (c ? ch : p.h); y++) {
                size_t row = (size_t)(c ? cw : p.w) * bps;
                memcpy(q, (const uint8_t *)p.plane[c] + (size_t)y * (size_t)p.stride[c] * bps, row);
                q += row;
            }
        *out = o;
        *len = n;
        *delay_ms = (int)head[6];
    }
    src->vt->release(src, &f);
    return o != NULL;
}
