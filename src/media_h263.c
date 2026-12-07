// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_h263.c - H.263 video (h263.c) from MP4/3GP, AVI, Matroska and FLV (Sorenson H.263), and MPEG-4 Part 2
// tracks made of short-header pictures (H.263's baseline), in software. Pictures come out as decoded (a PB-frame's
// B picture before its P picture), copied out as NV12 for the player, with their container timestamps (or the one
// before plus the frame time).
#include "media.h"
#include "demux.h"
#include "h263.h"
#include "vdec.h"

#define OUT_FRAMES 10    // the player's queue and the frame being shown
#define HEADER_PACKETS 8 // packets read at open for the first picture header

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct H263Source {
    VideoSource base;
    Demux *dmx;
    H263Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int64_t frame_time; // 100 ns
    int64_t next_pts;   // of the next frame, for one without a timestamp
    int64_t seek_target;
    bool waiting_key;   // after a seek: nothing is decoded before a sync packet
    bool eof;
    int damaged;
} H263Source;

static bool copy_out(OutFrame *o, const H263Picture *p)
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
        memcpy(o->mem + (size_t)y * pitch, p->plane[0] + (ptrdiff_t)y * p->stride[0], (size_t)w);
    uint8_t *uv = o->mem + (size_t)pitch * h;
    for (int y = 0; y < ch; y++) {
        const uint8_t *u = p->plane[1] + (ptrdiff_t)y * p->stride[1], *v = p->plane[2] + (ptrdiff_t)y * p->stride[2];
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
    H263Source *s = (H263Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        H263Picture pic;
        if (h263_output(s->dec, &pic)) {
            int64_t pts = pic.pts != H263_NO_PTS ? pic.pts : s->next_pts;
            int64_t duration = s->frame_time;
            if (pts + duration > s->next_pts || pic.pts != H263_NO_PTS)
                s->next_pts = pts + duration;
            if (pic.damaged && s->damaged++ < 5)
                rt_log("h263: damaged picture at %.3f s", (double)pts / HNS_PER_SEC);
            if (pts + duration <= s->seek_target)
                continue; // before where a seek asked for
            int k = pool_acquire(&s->pool);
            if (k < 0) {
                rt_log("h263: no free output frame");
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
        h263_decode(s->dec, pkt.data, pkt.size, pkt.pts != DEMUX_NO_PTS ? pkt.pts : H263_NO_PTS);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((H263Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    H263Source *s = (H263Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    h263_reset(s->dec);
    s->seek_target = pts;
    s->next_pts = pts;
    s->waiting_key = true;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    H263Source *s = (H263Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("h263: %d damaged pictures in all", s->damaged);
    h263_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl h263_vtbl = { v_read, v_release, v_seek, v_close };

// Whether an MPEG-4 Part 2 track is short-header pictures: no headers of its own, and an H.263 picture first
static bool short_header_track(Demux *dmx, const DemuxTrack *t)
{
    for (uint32_t i = 0; i + 3 < t->config_size; i++)
        if (!t->config[i] && !t->config[i + 1] && t->config[i + 2] == 1)
            return false; // a visual object sequence or video object layer header
    DemuxPacket pkt;
    bool yes = demux_read(dmx, &pkt) && h263_probe(H263_PLAIN, pkt.data, pkt.size);
    demux_seek(dmx, 0);
    return yes;
}

static const char *mode_names(uint32_t m, char *buf, size_t cap)
{
    rt_snprintf(buf, cap, "%s%s%s%s%s%s%s%s%s", m & H263_MODE_PLUS ? ", PLUSPTYPE" : "",
                m & H263_MODE_UMV ? ", unrestricted vectors" : "", m & H263_MODE_AP ? ", advanced prediction" : "",
                m & H263_MODE_PB ? ", PB-frames" : "", m & H263_MODE_AIC ? ", advanced intra" : "",
                m & H263_MODE_DF ? ", deblocking" : "", m & H263_MODE_SS ? ", slices" : "",
                m & H263_MODE_AIV ? ", alternative inter VLC" : "", m & H263_MODE_MQ ? ", modified quantization" : "");
    return buf;
}

MediaStatus h263_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    bool sorenson = t->codec == DEMUX_FLV1;
    if (t->codec != DEMUX_H263 && !sorenson && !(t->codec == DEMUX_MPEG4V && short_header_track(dmx, t))) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    H263Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &h263_vtbl;
    s->base.backend = sorenson ? "GVG Sorenson H.263 (software)" : "GVG H.263 (software)";
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    s->dec = h263_create(sorenson ? H263_SORENSON : H263_PLAIN);
    if (!s->dec) {
        v_close(&s->base);
        return MEDIA_ERROR;
    }
    // the first picture header: its size, aspect ratio and clock
    const H263Info *in = h263_info(s->dec);
    DemuxPacket pkt;
    for (int i = 0; i < HEADER_PACKETS && !in->width && !h263_unsupported(s->dec) && demux_read(dmx, &pkt); i++)
        h263_decode(s->dec, pkt.data, pkt.size, H263_NO_PTS);
    demux_seek(dmx, 0);
    h263_reset(s->dec);
    if (!in->width) {
        const char *no = h263_unsupported(s->dec);
        rt_strcpy(err, errcap, no ? no : sorenson ? "Sorenson H.263 video without a picture we could read"
                                                  : "H.263 video without a picture we could read");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->frame_time = t->frame_duration;
    if (!s->frame_time)
        s->frame_time = rt_muldiv64(HNS_PER_SEC, in->clock_den, in->clock_num);
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)((in->width + 15) & ~15);
    f->height = (uint32_t)((in->height + 15) & ~15);
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    f->par_num = (uint32_t)in->par_num;
    f->par_den = (uint32_t)in->par_den;
    f->matrix = COLOR_BT601;
    s->base.display_width = (uint32_t)((uint64_t)(uint32_t)in->width * f->par_num / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), sorenson ? "Sorenson H.263" : "H.263");
    char modes[200];
    rt_log("h263: %s, %s%s %dx%d (%d:%d pixels), %.3f fps, %.3f s%s", demux_container(dmx),
           sorenson ? "Sorenson H.263" : "H.263", sorenson ? (in->version ? " version 1" : " version 0") : "",
           in->width, in->height, in->par_num, in->par_den, s->base.fps, (double)s->base.duration / HNS_PER_SEC,
           mode_names(in->modes, modes, sizeof(modes)));
    *out = &s->base;
    return MEDIA_OK;
}
