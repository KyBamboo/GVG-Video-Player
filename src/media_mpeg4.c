// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_mpeg4.c - MPEG-4 Part 2 video (mpeg4.c: DivX, Xvid and the like) from
// AVI, MP4, Matroska, MXF and MPEG program and transport streams, in software. The decoder's frames come out in
// display order and are copied out as NV12 for the player; their timestamps
// are the container's, put in display order by the decoder, or for frames
// without one, the last frame's plus the track's frame time.
#include "media.h"
#include "demux.h"
#include "mpeg4.h"
#include "vdec.h"

#define OUT_FRAMES 10    // the player's queue and the frame being shown
#define HEADER_PACKETS 8 // without headers in the track's configuration: how far into the stream to look for them

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct Mpeg4Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    Mp4vDecoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int64_t frame_time;  // 100 ns
    int64_t next_pts;    // of the next frame, for one without a timestamp
    int64_t seek_target;
    bool waiting_key;    // after a seek: nothing is decoded before a sync packet
    bool eof;
    bool told;           // that the stream turned out to use what we don't decode
    int damaged;
} Mpeg4Source;

static bool copy_out(OutFrame *o, const Mp4vPicture *p)
{
    int w = (p->width + 1) & ~1, h = (p->height + 1) & ~1, cw = w / 2, ch = h / 2;
    int pitch = (w + 63) & ~63;
    if (o->pitch != pitch || o->rows != h) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)h * 3 / 2);
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? h : 0;
        if (!o->mem)
            return false;
    }
    for (int y = 0; y < h; y++)
        memcpy(o->mem + (size_t)y * pitch, p->plane[0] + (size_t)y * p->stride[0], (size_t)w);
    uint8_t *uv = o->mem + (size_t)pitch * h;
    for (int y = 0; y < ch; y++) {
        const uint8_t *u = p->plane[1] + (size_t)y * p->stride[1], *v = p->plane[2] + (size_t)y * p->stride[2];
        uint8_t *d = uv + (size_t)y * pitch;
        for (int x = 0; x < cw; x++) {
            d[2 * x] = u[x];
            d[2 * x + 1] = v[x];
        }
    }
    return true;
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    Mpeg4Source *s = (Mpeg4Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        Mp4vPicture pic;
        if (mp4v_output(s->dec, &pic, s->eof)) {
            int64_t pts = pic.pts != MP4V_NO_PTS ? pic.pts : s->next_pts;
            int64_t duration = s->frame_time;
            s->next_pts = pts + duration;
            if (pic.damaged && s->damaged++ < 5)
                rt_log("mpeg4: damaged frame at %.3f s", (double)pts / HNS_PER_SEC);
            if (pts + duration <= s->seek_target)
                continue; // before where a seek asked for
            int k = pool_acquire(&s->pool);
            if (k < 0) {
                rt_log("mpeg4: no free output frame");
                return MEDIA_ERROR;
            }
            if (!copy_out(&s->out[k], &pic)) {
                pool_unref(&s->pool, k);
                return MEDIA_ERROR;
            }
            const OutFrame *o = &s->out[k];
            out->format = s->format;
            out->format.width = (uint32_t)o->pitch;
            out->format.height = (uint32_t)o->rows;
            out->format.crop_w = (uint32_t)pic.width;
            out->format.crop_h = (uint32_t)pic.height;
            out->pts = pts;
            out->duration = duration;
            out->plane[0] = o->mem;
            out->pitch[0] = o->pitch;
            out->plane[1] = o->mem + (size_t)o->pitch * o->rows;
            out->pitch[1] = o->pitch;
            out->priv[0] = s;
            out->priv[1] = (void *)(intptr_t)k;
            return MEDIA_OK;
        }
        if (s->eof)
            return MEDIA_EOF;
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            continue;
        }
        if (s->waiting_key && !pkt.sync)
            continue;
        s->waiting_key = false;
        mp4v_decode(s->dec, pkt.data, pkt.size, pkt.pts != DEMUX_NO_PTS ? pkt.pts : MP4V_NO_PTS);
        const char *why = mp4v_unsupported(s->dec);
        if (why && !s->told) { // a header later in the stream: nothing more can be decoded
            rt_log("mpeg4: %s from %.3f s on", why, pkt.pts != DEMUX_NO_PTS ? (double)pkt.pts / HNS_PER_SEC : -1.0);
            s->told = true;
        }
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Mpeg4Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    Mpeg4Source *s = (Mpeg4Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    mp4v_reset(s->dec);
    s->seek_target = pts;
    s->next_pts = pts;
    s->waiting_key = true;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    Mpeg4Source *s = (Mpeg4Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("mpeg4: %d damaged frames in all", s->damaged);
    mp4v_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl mpeg4_vtbl = { v_read, v_release, v_seek, v_close };

// The track's frame time from the first few timestamps (out of order with B frames): from first to last over the
// steps between, leaving out any step more than twice the shortest (a dropped frame).
static int64_t measure_frame_time(Demux *dmx)
{
    enum { COUNT = 32 };
    int64_t t[COUNT];
    int n = 0;
    DemuxPacket pkt;
    while (n < COUNT && demux_read(dmx, &pkt))
        if (pkt.pts != DEMUX_NO_PTS)
            t[n++] = pkt.pts;
    demux_seek(dmx, 0);
    for (int i = 1; i < n; i++) // in order
        for (int j = i; j > 0 && t[j - 1] > t[j]; j--) {
            int64_t x = t[j];
            t[j] = t[j - 1];
            t[j - 1] = x;
        }
    int64_t shortest = 0, total = 0;
    int steps = 0;
    for (int i = 1; i < n; i++)
        if (t[i] > t[i - 1] && (!shortest || t[i] - t[i - 1] < shortest))
            shortest = t[i] - t[i - 1];
    for (int i = 1; i < n; i++)
        if (t[i] > t[i - 1] && t[i] - t[i - 1] <= 2 * shortest) {
            total += t[i] - t[i - 1];
            steps++;
        }
    return steps ? total / steps : 0;
}

static const char *profile_name(int p)
{
    if (p >= 0x01 && p <= 0x08)
        return "Simple";
    if (p >= 0xf0 && p <= 0xf7)
        return "Advanced Simple";
    return NULL;
}

MediaStatus mpeg4_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap)
{
    (void)device;
    (void)allow_hw;
    *out = NULL;
    if (errcap)
        err[0] = 0;
    char why[160];
    Demux *dmx;
    if (!demux_open(&dmx, path, DEMUX_VIDEO, why, sizeof(why)))
        return MEDIA_UNSUPPORTED;
    const DemuxTrack *t = demux_track(dmx);
    if (t->codec != DEMUX_MPEG4V) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Mpeg4Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &mpeg4_vtbl;
    s->base.backend = "GVG MPEG-4 Part 2 (software)";
    s->dmx = dmx;
    s->track = t;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    s->dec = mp4v_create(t->config, t->config_size);
    if (!s->dec) {
        v_close(&s->base);
        return MEDIA_ERROR;
    }
    const Mp4vInfo *in = mp4v_info(s->dec);
    if (!in->width && !mp4v_unsupported(s->dec)) { // the headers come with the first picture (AVI's usual way)
        DemuxPacket pkt;
        for (int i = 0; i < HEADER_PACKETS && !in->width && !mp4v_unsupported(s->dec) && demux_read(dmx, &pkt); i++)
            mp4v_headers(s->dec, pkt.data, pkt.size);
        demux_seek(dmx, 0);
    }
    const char *no = mp4v_unsupported(s->dec);
    if (no || !in->width) {
        rt_strcpy(err, errcap, no ? no : "MPEG-4 video without a video object layer header");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->frame_time = t->frame_duration;
    if (!s->frame_time && in->fixed_increment && in->time_resolution)
        s->frame_time = rt_muldiv64(HNS_PER_SEC, in->fixed_increment, in->time_resolution);
    if (!s->frame_time)
        s->frame_time = measure_frame_time(dmx);
    if (!s->frame_time)
        s->frame_time = HNS_PER_SEC / 30;
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)((in->width + 15) & ~15);
    f->height = (uint32_t)((in->height + 15) & ~15);
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    f->par_num = in->par_num ? (uint32_t)in->par_num : 1;
    f->par_den = in->par_den ? (uint32_t)in->par_den : 1;
    f->matrix = in->height > 576 ? COLOR_BT709 : COLOR_BT601;
    s->base.display_width = (uint32_t)((uint64_t)(uint32_t)in->width * f->par_num / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "MPEG-4 Part 2");
    const char *prof = profile_name(in->profile);
    rt_log("mpeg4: %s, MPEG-4 Part 2 (%s profile) %ux%u, %.3f fps, %.3f s%s%s%s%s%s%s", demux_container(dmx),
           prof ? prof : "unnamed", in->width, in->height, s->base.fps,
           (double)s->base.duration / HNS_PER_SEC, in->quarter ? ", quarter-sample" : "",
           in->mpeg_quant ? ", MPEG quantisation" : "", in->packed ? ", packed B frames" : "",
           in->interlaced ? ", interlaced" : "", in->gmc ? ", global motion compensation" : "",
           in->partitioned ? (in->reversible ? ", data partitioning (reversible)" : ", data partitioning") : "");
    *out = &s->base;
    return MEDIA_OK;
}
