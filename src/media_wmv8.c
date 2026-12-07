// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_wmv8.c - WMV 7 and WMV 8 video, and Microsoft MPEG-4 v3 (DivX 3), v2 and v1, (wmv8.c) from ASF, AVI and
// Matroska, in software. Neither has B frames: each frame decoded is shown next, copied out as
// NV12 for the player, with its container timestamp (or the one before plus the
// frame time). WMV 8's X8 key frames included (wmv8x8.c).
#include "media.h"
#include "demux.h"
#include "wmv8.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct Wmv8Source {
    VideoSource base;
    Demux *dmx;
    Wmv8Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int64_t frame_time; // 100 ns
    int64_t next_pts;   // of the next frame, for one without a timestamp
    int64_t seek_target;
    bool waiting_key;   // after a seek: nothing is decoded before a sync packet
    bool eof;
    int damaged;
} Wmv8Source;

static bool copy_out(OutFrame *o, const Wmv8Picture *p)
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
    Wmv8Source *s = (Wmv8Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        Wmv8Picture pic;
        if (wmv8_output(s->dec, &pic)) {
            int64_t pts = pic.pts != WMV8_NO_PTS ? pic.pts : s->next_pts;
            int64_t duration = s->frame_time;
            s->next_pts = pts + duration;
            if (pic.damaged && s->damaged++ < 5)
                rt_log("wmv8: damaged frame at %.3f s", (double)pts / HNS_PER_SEC);
            if (pts + duration <= s->seek_target)
                continue; // before where a seek asked for
            int k = pool_acquire(&s->pool);
            if (k < 0) {
                rt_log("wmv8: no free output frame");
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
        wmv8_decode(s->dec, pkt.data, pkt.size, pkt.pts != DEMUX_NO_PTS ? pkt.pts : WMV8_NO_PTS);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Wmv8Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    Wmv8Source *s = (Wmv8Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    wmv8_reset(s->dec);
    s->seek_target = pts;
    s->next_pts = pts;
    s->waiting_key = true;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    Wmv8Source *s = (Wmv8Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("wmv8: %d damaged frames in all", s->damaged);
    wmv8_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl wmv8_vtbl = { v_read, v_release, v_seek, v_close };

MediaStatus wmv8_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    static const struct { uint32_t codec, fourcc; const char *name, *backend; } kinds[] = {
        { DEMUX_WMV1, WMV8_FOURCC_WMV1, "WMV 7", "GVG WMV 7 (software)" },
        { DEMUX_WMV2, WMV8_FOURCC_WMV2, "WMV 8", "GVG WMV 8 (software)" },
        { DEMUX_MP43, WMV8_FOURCC_MP43, "MPEG-4 v3", "GVG MPEG-4 v3 (software)" },
        { DEMUX_MP42, WMV8_FOURCC_MP42, "MPEG-4 v2", "GVG MPEG-4 v2 (software)" },
        { DEMUX_MPG4, WMV8_FOURCC_MPG4, "MPEG-4 v1", "GVG MPEG-4 v1 (software)" },
    };
    int kind = -1;
    for (int i = 0; i < (int)RT_COUNTOF(kinds); i++)
        if (t->codec == kinds[i].codec)
            kind = i;
    if (kind < 0) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    const char *name = kinds[kind].name;
    Wmv8Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &wmv8_vtbl;
    s->base.backend = kinds[kind].backend;
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    s->dec = wmv8_create(kinds[kind].fourcc, t->width, t->height, t->config, t->config_size);
    if (!s->dec) {
        rt_snprintf(err, errcap, "%s video in a form we don't decode", name);
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    if (t->codec == DEMUX_MP43 || t->codec == DEMUX_MP42) { // the first key frame's slice count, which MPEG-4 v3 and v2
                                                             // keep for the stream (as Windows' decoder does)
        DemuxPacket pkt;
        for (int i = 0; i < 8 && demux_read(dmx, &pkt); i++)
            if (pkt.sync && pkt.size && wmv8_decode(s->dec, pkt.data, pkt.size, WMV8_NO_PTS) > 0)
                break;
        demux_seek(dmx, 0);
        wmv8_reset(s->dec);
    }
    s->frame_time = t->frame_duration ? t->frame_duration : HNS_PER_SEC / 30;
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)((t->width + 15) & ~15);
    f->height = (uint32_t)((t->height + 15) & ~15);
    f->crop_w = (uint32_t)t->width;
    f->crop_h = (uint32_t)t->height;
    f->par_num = f->par_den = 1;
    f->matrix = COLOR_BT601;
    s->base.display_width = (uint32_t)t->width;
    s->base.display_height = (uint32_t)t->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), name);
    rt_log("wmv8: %s, %s %ux%u, %.3f fps, %.3f s%s", demux_container(dmx), name, t->width, t->height,
           s->base.fps, (double)s->base.duration / HNS_PER_SEC, wmv8_may_use_x8(s->dec) ? ", X8 key frames allowed" : "");
    *out = &s->base;
    return MEDIA_OK;
}
