// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_vc1.c - WMV 9 and VC-1 video (vc1.c) from ASF, AVI and Matroska files, and VC-1 (Advanced profile) from MP4
// and MPEG transport streams too, in software.
// The decoder's frames come out in display order and are copied out as NV12
// for the player. Each frame carries its container timestamp; it lasts until
// the next one, or the track's frame time if that's all there is to go by.
#include "media.h"
#include "demux.h"
#include "vc1.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

bool vc1_native_interlace; // (kept for gvg --compare; interlaced sequences are ours now)
bool vc1_mf_interlace;     // interlaced sequences to Media Foundation instead (a switch for comparing by eye)

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct Vc1Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    Vc1Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int64_t frame_time;  // 100 ns
    int64_t next_pts;    // of the next frame, for one without a timestamp
    int64_t seek_target;
    bool waiting_key;    // after a seek: nothing is decoded before a sync packet
    bool eof;
    int damaged;
} Vc1Source;

static bool copy_out(OutFrame *o, const Vc1Picture *p)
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
    Vc1Source *s = (Vc1Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        Vc1Picture pic;
        if (vc1_output(s->dec, &pic, s->eof)) {
            int64_t pts = pic.pts != VC1_NO_PTS ? pic.pts : s->next_pts;
            int64_t duration = s->frame_time;
            s->next_pts = pts + duration;
            if (pic.damaged && s->damaged++ < 5)
                rt_log("vc1: damaged frame at %.3f s", (double)pts / HNS_PER_SEC);
            if (pts + duration <= s->seek_target)
                continue; // before where a seek asked for
            int k = pool_acquire(&s->pool);
            if (k < 0) {
                rt_log("vc1: no free output frame");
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
            out->format.interlaced = media_deinterlace ? pic.interlaced : 0; // (interlaced frames and field pairs: woven)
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
        vc1_decode(s->dec, pkt.data, pkt.size, pkt.pts != DEMUX_NO_PTS ? pkt.pts : VC1_NO_PTS);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Vc1Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    Vc1Source *s = (Vc1Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    vc1_reset(s->dec);
    s->seek_target = pts;
    s->next_pts = pts;
    s->waiting_key = true;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    Vc1Source *s = (Vc1Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("vc1: %d damaged frames in all", s->damaged);
    vc1_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl vc1_vtbl = { v_read, v_release, v_seek, v_close };

// The track's frame time from the first few timestamps (whole milliseconds in ASF, and out of order with B frames):
// from first to last over the steps between, leaving out any step more than twice the shortest (a dropped frame).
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

MediaStatus vc1_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (t->codec != DEMUX_WMV3 && t->codec != DEMUX_WVC1) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    bool wvc1 = t->codec == DEMUX_WVC1;
    Vc1Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &vc1_vtbl;
    s->base.backend = wvc1 ? "GVG VC-1 (software)" : "GVG WMV 9 (software)";
    s->dmx = dmx;
    s->track = t;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    s->dec = vc1_create(wvc1 ? VC1_FOURCC_WVC1 : VC1_FOURCC_WMV3, t->width, t->height, t->config, t->config_size);
    if (!s->dec) {
        rt_strcpy(err, errcap, wvc1 ? "VC-1 video in a form we don't decode" : "WMV 9 video in a form we don't decode");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    const Vc1Info *in = vc1_info(s->dec);
    if (in->interlace && vc1_mf_interlace) {
        // (--mf-interlaced-vc1: interlaced sequences left to Media Foundation, as before vc1.c decoded them)
        rt_log("vc1: an interlaced sequence: left to Media Foundation");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->frame_time = t->frame_duration;
    if (!s->frame_time && in->fps_num)
        s->frame_time = rt_muldiv64(HNS_PER_SEC, in->fps_den, in->fps_num);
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
    f->matrix = in->bt709 || in->height > 576 ? COLOR_BT709 : COLOR_BT601;
    s->base.display_width = (uint32_t)((uint64_t)(uint32_t)in->width * f->par_num / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), wvc1 ? "VC-1" : "WMV 9");
    rt_log("vc1: %s, %s %ux%u, %.3f fps, %.3f s", demux_container(dmx), wvc1 ? "VC-1" : "WMV 9", in->width, in->height, s->base.fps,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
