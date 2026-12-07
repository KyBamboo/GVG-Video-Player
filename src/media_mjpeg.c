// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_mjpeg.c - Motion JPEG video (jpeg.c) from AVI, Matroska and MP4/MOV, in software.
// Each packet is a JPEG picture (decoded to its planes and written out as NV12: full range, BT.601, as JFIF's YCbCr
// is), or for interlaced video two, a field each, one after the other (the first the top field), woven into a
// frame. Frames without Huffman tables (as AVI's Motion JPEG leaves them out) use T.81 Annex K's.
#include "media.h"
#include "demux.h"
#include "jpeg.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct MjpegSource {
    VideoSource base;
    Demux *dmx;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    uint32_t width, height;
    int64_t frame_time, next_pts, seek_target;
    bool eof;
    int damaged, failed;
    int fields; // the last frame's: 2 when woven from two
} MjpegSource;

// Rows y0, y0 + step, ... of the frame from a picture's planes: luma as decoded, chroma averaged into 4:2:0
static void put_nv12(const JpegPlanes *p, uint8_t *mem, int pitch, int rows, int y0, int step)
{
    uint32_t w = p->width, h = p->height;
    uint8_t *uv = mem + (size_t)pitch * rows;
    bool full_luma = p->h[0] == p->hmax && p->v[0] == p->vmax;
    for (uint32_t y = 0; y < h && y0 + (int)y * step < rows; y++) {
        uint8_t *o = mem + (size_t)(y0 + (int)y * step) * pitch;
        if (full_luma) {
            memcpy(o, p->plane[0] + (size_t)y * p->stride[0], w);
        } else { // (a luma that is itself subsampled: repeated)
            const uint8_t *r = p->plane[0] + (size_t)(y * (uint32_t)p->v[0] / (uint32_t)p->vmax) * p->stride[0];
            for (uint32_t x = 0; x < w; x++)
                o[x] = r[x * (uint32_t)p->h[0] / (uint32_t)p->hmax];
        }
    }
    // chroma: each 4:2:0 sample from the samples covering its 2x2 pixels (two of them averaged where a component has
    // more than one there, the one where it has one)
    uint32_t cw = (w + 1) / 2, ch = (h + 1) / 2;
    for (uint32_t cy = 0; cy < ch; cy++) {
        int row = step == 2 ? y0 + 2 * (int)cy : (int)cy; // (fields: their chroma rows woven too)
        if (row >= rows / 2)
            break;
        uint8_t *o = uv + (size_t)row * pitch;
        for (int c = 1; c <= 2; c++) {
            if (p->components < 3) {
                for (uint32_t cx = 0; cx < cw; cx++)
                    o[2 * cx + (uint32_t)c - 1] = 128;
                continue;
            }
            uint32_t sy0 = 2 * cy * (uint32_t)p->v[c] / (uint32_t)p->vmax, sy1 = (2 * cy + 1) * (uint32_t)p->v[c] / (uint32_t)p->vmax;
            sy0 = RT_MIN(sy0, p->ph[c] - 1);
            sy1 = RT_MIN(sy1, p->ph[c] - 1);
            const uint8_t *r0 = p->plane[c] + (size_t)sy0 * p->stride[c], *r1 = p->plane[c] + (size_t)sy1 * p->stride[c];
            for (uint32_t cx = 0; cx < cw; cx++) {
                uint32_t sx0 = RT_MIN(2 * cx * (uint32_t)p->h[c] / (uint32_t)p->hmax, p->pw[c] - 1);
                uint32_t sx1 = RT_MIN((2 * cx + 1) * (uint32_t)p->h[c] / (uint32_t)p->hmax, p->pw[c] - 1);
                o[2 * cx + (uint32_t)c - 1] = (uint8_t)((r0[sx0] + r0[sx1] + r1[sx0] + r1[sx1] + 2) / 4);
            }
        }
    }
}

// A packet's picture, or its two fields (a second SOI right after the first picture's EOI), into out
static bool decode_frame(MjpegSource *s, const uint8_t *data, uint32_t size, OutFrame *o, bool *damaged)
{
    uint32_t split = 0;
    for (uint32_t i = 2; i + 4 <= size; i++)
        if (data[i] == 0xff && data[i + 1] == 0xd9 && data[i + 2] == 0xff && data[i + 3] == 0xd8) {
            split = i + 2;
            break;
        }
    int fields = split ? 2 : 1;
    JpegPlanes p[2];
    char err[96];
    if (!jpeg_decode_planes(data, split ? split : size, &p[0], err, sizeof(err))) {
        if (s->failed++ < 5)
            rt_log("mjpeg: a frame we can't decode: %s", err);
        return false;
    }
    if (fields == 2 && !jpeg_decode_planes(data + split, size - split, &p[1], err, sizeof(err)))
        fields = 1; // (a broken second field: the first alone, doubled)
    uint32_t w = p[0].width, h = fields == 2 ? p[0].height + p[1].height : p[0].height;
    int pitch = (int)((w + 63) & ~63u), rows = (int)((h + 1) & ~1u);
    if (o->pitch != pitch || o->rows != rows) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)rows * 3 / 2);
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? rows : 0;
        if (!o->mem) {
            jpeg_free_planes(&p[0]);
            if (fields == 2)
                jpeg_free_planes(&p[1]);
            return false;
        }
    }
    *damaged = p[0].damaged;
    if (fields == 2) {
        put_nv12(&p[0], o->mem, pitch, rows, 0, 2);
        put_nv12(&p[1], o->mem, pitch, rows, 1, 2);
        *damaged |= p[1].damaged;
        jpeg_free_planes(&p[1]);
    } else {
        put_nv12(&p[0], o->mem, pitch, rows, 0, 1);
    }
    jpeg_free_planes(&p[0]);
    s->width = w;
    s->height = h;
    s->fields = fields;
    return true;
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    MjpegSource *s = (MjpegSource *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        if (s->eof)
            return MEDIA_EOF;
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            continue;
        }
        int64_t pts = pkt.pts != DEMUX_NO_PTS ? pkt.pts : s->next_pts;
        int64_t duration = pkt.duration > 0 ? pkt.duration : s->frame_time;
        s->next_pts = pts + duration;
        if (pts + duration <= s->seek_target || !pkt.size)
            continue; // before where a seek asked for (every frame is a key frame: none needs decoding)
        int k = pool_acquire(&s->pool);
        if (k < 0) {
            rt_log("mjpeg: no free output frame");
            return MEDIA_ERROR;
        }
        bool damaged = false;
        if (!decode_frame(s, pkt.data, pkt.size, &s->out[k], &damaged)) {
            pool_unref(&s->pool, k);
            continue;
        }
        if (damaged && s->damaged++ < 5)
            rt_log("mjpeg: damaged frame at %.3f s", (double)pts / HNS_PER_SEC);
        const OutFrame *o = &s->out[k];
        out->format = s->format;
        out->format.width = (uint32_t)o->pitch;
        out->format.height = (uint32_t)o->rows;
        out->format.crop_w = s->width;
        out->format.crop_h = s->height;
        out->format.interlaced = s->fields == 2 && media_deinterlace ? 1 : 0; // (woven, the top field first)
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
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((MjpegSource *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    MjpegSource *s = (MjpegSource *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    s->seek_target = pts;
    s->next_pts = pts;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    MjpegSource *s = (MjpegSource *)vs;
    if (!s)
        return;
    if (s->damaged > 5 || s->failed > 5)
        rt_log("mjpeg: %d damaged and %d undecodable frames in all", s->damaged, s->failed);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl mjpeg_vtbl = { v_read, v_release, v_seek, v_close };

MediaStatus mjpeg_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap)
{
    (void)device;
    (void)allow_hw;
    *out = NULL;
    char why[160];
    Demux *dmx;
    if (!demux_open(&dmx, path, DEMUX_VIDEO, why, sizeof(why)))
        return MEDIA_UNSUPPORTED;
    const DemuxTrack *t = demux_track(dmx);
    if (t->codec != DEMUX_MJPEG) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    MjpegSource *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &mjpeg_vtbl;
    s->base.backend = "GVG Motion JPEG (software)";
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    // the first frame's size (decoded once, then from the start again)
    DemuxPacket pkt;
    bool damaged;
    OutFrame probe = { 0 };
    bool ok = false;
    for (int i = 0; i < 8 && !ok && demux_read(dmx, &pkt); i++)
        ok = decode_frame(s, pkt.data, pkt.size, &probe, &damaged);
    rt_free(probe.mem);
    demux_seek(dmx, 0);
    if (!ok) {
        rt_strcpy(err, errcap, "Motion JPEG video in a form we don't decode");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->frame_time = t->frame_duration ? t->frame_duration : HNS_PER_SEC / 25;
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_NV12;
    f->width = (s->width + 63) & ~63u;
    f->height = (s->height + 1) & ~1u;
    f->crop_w = s->width;
    f->crop_h = s->height;
    f->par_num = f->par_den = 1;
    f->matrix = COLOR_BT601; // (JFIF: BT.601's YCbCr at full range, whatever the size)
    f->full_range = true;
    s->base.display_width = s->width;
    s->base.display_height = s->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "Motion JPEG");
    rt_log("mjpeg: %s, %ux%u, %.3f fps, %.3f s", demux_container(dmx), s->width, s->height, s->base.fps,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
