// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_vp8.c - native VP8 backend (WebM, Matroska, IVF, AVI and FLV files): our demuxer
// (demux.c) and software decoder (vp8.c). Each displayed frame is copied
// out as NV12 into a small pool of frames the player can hold on to, so
// the decoder's reference frames stay its own. Alt-ref frames, which are
// decoded only to be predicted from, produce no output, and neither do the
// frames a seek decodes on the way from a key frame to its target.
#include "media.h"
#include "demux.h"
#include "vp8.h"
#include "vdec.h"

#define OUT_FRAMES 12 // the player's queue and the frames on screen

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct Vp8Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    Vp8Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    int64_t frame_duration;
    int64_t seek_target; // frames ending before it are decoded but not output
    uint32_t bad, skipped;
} Vp8Source;

static void v8_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Vp8Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

// Copy a decoded picture into an output frame: luma as it is, chroma interleaved.
static bool copy_out(OutFrame *o, const Vp8Image *img)
{
    int w = img->coded_width, h = img->coded_height, pitch = (w + 63) & ~63;
    if (o->pitch != pitch || o->rows != h) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)h * 3 / 2);
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? h : 0;
        if (!o->mem)
            return false;
    }
    for (int y = 0; y < h; y++)
        memcpy(o->mem + (size_t)y * pitch, img->plane[0] + (ptrdiff_t)y * img->stride[0], (size_t)w);
    uint8_t *uv = o->mem + (size_t)pitch * h;
    for (int y = 0; y < h / 2; y++) {
        const uint8_t *u = img->plane[1] + (ptrdiff_t)y * img->stride[1], *v = img->plane[2] + (ptrdiff_t)y * img->stride[2];
        uint8_t *d = uv + (size_t)y * pitch;
        for (int x = 0; x < w / 2; x++) {
            d[2 * x] = u[x];
            d[2 * x + 1] = v[x];
        }
    }
    return true;
}

static MediaStatus v8_read(VideoSource *vs, VideoFrame *out)
{
    Vp8Source *s = (Vp8Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt))
            return MEDIA_EOF;
        Vp8Image img;
        Vp8Result r = vp8_decode(s->dec, pkt.data, pkt.size, &img);
        if (r == VP8_BAD) {
            if (s->bad++ < 5)
                rt_log("vp8: undecodable frame at %.3f s", (double)pkt.pts / HNS_PER_SEC);
            continue;
        }
        if (r == VP8_SKIPPED)
            s->skipped++;
        if (r != VP8_SHOWN || (pkt.pts != DEMUX_NO_PTS && pkt.pts + s->frame_duration <= s->seek_target))
            continue;
        int i = pool_acquire(&s->pool);
        if (i < 0) {
            rt_log("vp8: no free output frame");
            return MEDIA_ERROR;
        }
        OutFrame *o = &s->out[i];
        if (!copy_out(o, &img)) {
            pool_unref(&s->pool, i);
            return MEDIA_ERROR;
        }
        const DemuxTrack *t = s->track;
        VideoFormat *f = &out->format;
        f->pixfmt = PIXFMT_NV12;
        f->width = (uint32_t)img.coded_width;
        f->height = (uint32_t)img.coded_height;
        f->crop_w = (uint32_t)img.width;
        f->crop_h = (uint32_t)img.height;
        f->par_num = f->par_den = 1;
        // VP8 is BT.601 limited range (RFC 6386 9.2) unless the container says otherwise.
        f->matrix = t->colr_matrix == 1 ? COLOR_BT709 : t->colr_matrix == 9 ? COLOR_BT2020 : COLOR_BT601;
        f->full_range = t->colr_full_range;
        f->primaries = (uint8_t)t->colr_primaries, f->transfer = (uint8_t)t->colr_transfer, f->peak = t->hdr_peak;
        f->rotation = t->rotation;
        out->pts = pkt.pts;
        out->duration = s->frame_duration;
        out->plane[0] = o->mem;
        out->pitch[0] = o->pitch;
        out->plane[1] = o->mem + (size_t)o->pitch * o->rows;
        out->pitch[1] = o->pitch;
        out->priv[0] = s;
        out->priv[1] = (void *)(intptr_t)i;
        return MEDIA_OK;
    }
}

static bool v8_seek(VideoSource *vs, int64_t pts)
{
    Vp8Source *s = (Vp8Source *)vs;
    vp8_reset(s->dec);
    s->seek_target = pts;
    return demux_seek(s->dmx, pts);
}

static void v8_close(VideoSource *vs)
{
    Vp8Source *s = (Vp8Source *)vs;
    if (!s)
        return;
    if (s->bad || s->skipped)
        rt_log("vp8: %u undecodable frames, %u frames before a key frame", s->bad, s->skipped);
    if (s->dec) {
        char tools[640];
        vp8_describe(s->dec, tools, sizeof(tools));
        rt_log("vp8: %s", tools);
    }
    vp8_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl vp8_vtbl = { v8_read, v8_release, v8_seek, v8_close };

// VP8 in WebM or Matroska, decoded in software. Anything else returns
// MEDIA_UNSUPPORTED so the next backend can try.
MediaStatus vp8_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (demux_track(dmx)->codec != DEMUX_VP8) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Vp8Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &vp8_vtbl;
    s->base.backend = "GVG VP8 (software)";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "VP8");
    s->dmx = dmx;
    s->track = demux_track(dmx);
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    if (!(s->dec = vp8_create())) {
        v8_close(&s->base);
        return MEDIA_ERROR;
    }

    // The picture size, from the first key frame
    DemuxPacket pkt;
    int w = 0, h = 0;
    for (int i = 0; i < 64 && !w && demux_read(dmx, &pkt); i++)
        vp8_key_frame_size(pkt.data, pkt.size, &w, &h);
    demux_seek(dmx, INT64_MIN / 4);
    if (!w) {
        rt_strcpy(err, errcap, "VP8 stream without a key frame");
        v8_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    const DemuxTrack *t = s->track;
    s->base.duration = t->duration;
    s->frame_duration = t->frame_duration > 0 ? t->frame_duration : HNS_PER_SEC / 30;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_duration;
    bool sideways = t->rotation == 90 || t->rotation == 270;
    s->base.display_width = (uint32_t)(sideways ? h : w);
    s->base.display_height = (uint32_t)(sideways ? w : h);
    rt_log("vp8: %s, %dx%d, %.3f s, %.2f fps", demux_container(dmx), w, h, (double)t->duration / HNS_PER_SEC,
           s->base.fps);
    *out = &s->base;
    return MEDIA_OK;
}
