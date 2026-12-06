// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_dv.c - DV video (dv.c) from raw .dv files, AVI (type 1 and 2), QuickTime and Matroska, in software. Every
// frame is a key frame and is shown next, with its container timestamp (or the one before plus the frame time). Its
// planes come out of the decoder in DV's own sampling and are copied out as NV12: 625/50 DV's 4:2:0 as it is (its
// chroma rows alternate between the fields, as NV12's interlaced pictures have them); 4:1:1 (525/60, DVCPRO) widened
// (each sample, then the average of it and the next) and 4:1:1's and 4:2:2's (DVCPRO50, DVCPRO HD 1080i) chroma
// lines put together two by two within each field (720p's, two by two).
// The frames are woven fields (DV's the bottom one first, DVCPRO HD's the top), for the renderer to deinterlace; a
// 720p frame is two pictures, the second shown half a frame's time after the first.
#include "media.h"
#include "demux.h"
#include "dv.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} OutFrame;

typedef struct DvSource {
    VideoSource base;
    Demux *dmx;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    DvInfo first;       // the stream's kind, from its first frame
    uint8_t *chroma;    // the decoder's Cb then Cr
    int64_t frame_time; // 100 ns, a DIF frame's
    int64_t next_pts;
    int64_t seek_target;
    int pitch;          // the output frames'
    uint8_t *held;      // 720p: the frame whose second picture is still to come (a copy), its kind and time
    DvInfo held_in;
    int64_t held_pts;
    bool second, eof;
    int damaged, skipped, unread;
} DvSource;

// The frame's chroma (DV's own sampling) into the NV12 frame's interleaved plane.
static void chroma_out(const DvInfo *in, const uint8_t *cb, const uint8_t *cr, uint8_t *uv, int pitch, int rows)
{
    int cw = in->chroma_w;
    if (!in->c411 && !in->c422) {
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < 360; x++) {
                uv[(size_t)y * pitch + 2 * x] = cb[(size_t)y * cw + x];
                uv[(size_t)y * pitch + 2 * x + 1] = cr[(size_t)y * cw + x];
            }
        return;
    }
    bool fields = in->hd != 720;
    for (int r = 0; r < rows; r++) {
        // the two lines: the field's (r's field, r % 2), or 720p's two
        int a = fields ? (r >> 1) * 4 + (r & 1) : 2 * r, b = a + (fields ? 2 : 1);
        if (b >= in->height)
            b = a;
        uint8_t *d = uv + (size_t)r * pitch;
        for (int c = 0; c < 2; c++) {
            const uint8_t *pa = (c ? cr : cb) + (size_t)a * cw, *pb = (c ? cr : cb) + (size_t)b * cw;
            if (in->c422) {
                for (int x = 0; x < cw; x++)
                    d[2 * x + c] = (uint8_t)((pa[x] + pb[x] + 1) >> 1);
                continue;
            }
            for (int x = 0; x < 360; x++) {
                int i = x >> 1, j = (x & 1) && i + 1 < cw ? i + 1 : i;
                int va = (pa[i] + pa[j] + 1) >> 1, vb = (pb[i] + pb[j] + 1) >> 1;
                d[2 * x + c] = (uint8_t)((va + vb + 1) >> 1);
            }
        }
    }
}

// PAR of the format's pictures as coded (DVCPRO HD's are 1920 or 1280 wide shown)
static void dv_par(const DvInfo *in, uint32_t *num, uint32_t *den)
{
    if (in->hd) {
        *num = in->hd == 1080 && !in->pal ? 3 : 4;
        *den = in->hd == 1080 && !in->pal ? 2 : 3;
    } else {
        *num = in->wide ? (in->pal ? 64 : 32) : (in->pal ? 16 : 8);
        *den = in->wide ? (in->pal ? 45 : 27) : (in->pal ? 15 : 9);
    }
}

// One picture of a frame (in->picture's) decoded into an output frame.
static MediaStatus put_picture(DvSource *s, const DvInfo *in, const uint8_t *data, size_t size, int64_t pts,
                               VideoFrame *out)
{
    int k = pool_acquire(&s->pool);
    if (k < 0) {
        rt_log("dv: no free output frame");
        return MEDIA_ERROR;
    }
    OutFrame *o = &s->out[k];
    int h = in->height, pitch = s->pitch;
    if (!o->mem && !(o->mem = rt_alloc((size_t)pitch * h * 3 / 2))) {
        pool_unref(&s->pool, k);
        return MEDIA_ERROR;
    }
    o->pitch = pitch;
    o->rows = h;
    uint8_t *cb = s->chroma, *cr = s->chroma + (size_t)in->chroma_w * in->chroma_h;
    int bad = dv_decode_video_as(in, data, size, o->mem, pitch, cb, cr, in->chroma_w);
    if (bad && s->damaged++ < 5)
        rt_log("dv: %d video segments damaged at %.3f s", bad, (double)pts / HNS_PER_SEC);
    chroma_out(in, cb, cr, o->mem + (size_t)pitch * h, pitch, h / 2);
    out->format = s->format;
    out->format.width = (uint32_t)pitch;
    out->format.height = (uint32_t)h;
    out->format.interlaced = media_deinterlace && in->interlaced ? (in->top_first ? 1 : 2) : 0;
    dv_par(in, &out->format.par_num, &out->format.par_den);
    out->pts = pts;
    out->duration = s->frame_time / in->pictures;
    out->plane[0] = o->mem;
    out->pitch[0] = pitch;
    out->plane[1] = o->mem + (size_t)pitch * h;
    out->pitch[1] = pitch;
    out->priv[0] = s;
    out->priv[1] = (void *)(intptr_t)k;
    return MEDIA_OK;
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    DvSource *s = (DvSource *)vs;
    memset(out, 0, sizeof(*out));
    if (s->second) { // 720p: the frame's second picture
        s->second = false;
        return put_picture(s, &s->held_in, s->held, s->held_in.channels * s->held_in.frame_size, s->held_pts, out);
    }
    for (;;) {
        if (s->eof)
            return MEDIA_EOF;
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            continue;
        }
        int64_t pts = pkt.pts != DEMUX_NO_PTS ? pkt.pts : s->next_pts;
        s->next_pts = pts + s->frame_time;
        if (pts + s->frame_time <= s->seek_target)
            continue; // before where a seek asked for
        DvInfo in;
        if (dv_frame_info(pkt.data, pkt.size, &in)) {
            if (in.pal != s->first.pal || in.c411 != s->first.c411 || in.c422 != s->first.c422 ||
                in.hd != s->first.hd) {
                if (s->skipped++ < 5)
                    rt_log("dv: a frame of another kind at %.3f s, skipped", (double)pts / HNS_PER_SEC);
                continue;
            }
        } else if (pkt.size >= s->first.channels * s->first.frame_size) {
            // its header block unreadable (a dropout): decoded as the stream's kind, as Windows' decoder does
            in = s->first;
            if (s->unread++ < 5)
                rt_log("dv: a frame whose header can't be read at %.3f s, decoded as the stream's kind",
                       (double)pts / HNS_PER_SEC);
        } else {
            if (s->skipped++ < 5)
                rt_log("dv: a frame cut short at %.3f s (%u bytes), skipped", (double)pts / HNS_PER_SEC, pkt.size);
            continue;
        }
        in.picture = 0;
        if (in.pictures > 1) { // 720p: the second picture next time (or now, if a seek asked for past the first)
            int64_t half = s->frame_time / 2;
            memcpy(s->held, pkt.data, in.channels * in.frame_size);
            s->held_in = in;
            s->held_in.picture = 1;
            s->held_pts = pts + half;
            if (pts + half <= s->seek_target)
                return put_picture(s, &s->held_in, s->held, in.channels * in.frame_size, s->held_pts, out);
            s->second = true;
        }
        return put_picture(s, &in, pkt.data, pkt.size, pts, out);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((DvSource *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    DvSource *s = (DvSource *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    s->seek_target = pts;
    s->next_pts = pts;
    s->eof = false;
    s->second = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    DvSource *s = (DvSource *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("dv: %d frames with damage in all", s->damaged);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    rt_free(s->chroma);
    rt_free(s->held);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl dv_vtbl = { v_read, v_release, v_seek, v_close };

MediaStatus dv_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (t->codec != DEMUX_DV) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    DvSource *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &dv_vtbl;
    s->base.backend = "GVG DV (software)";
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    DemuxPacket pkt; // the stream's kind from its first frame
    bool found = false;
    for (int i = 0; i < 8 && !found && demux_read(dmx, &pkt); i++)
        found = dv_frame_info(pkt.data, pkt.size, &s->first);
    demux_seek(dmx, 0);
    const DvInfo *in = &s->first;
    if (!found || !(s->chroma = rt_alloc((size_t)2 * in->chroma_w * in->chroma_h)) ||
        (in->pictures > 1 && !(s->held = rt_alloc((size_t)in->channels * in->frame_size)))) {
        rt_snprintf(err, errcap, "DV video in a form we don't decode (no 25, 50 or 100 Mb/s DIF frames)");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->frame_time = t->frame_duration ? t->frame_duration : in->pal ? HNS_PER_SEC / 25 : HNS_PER_SEC * 1001 / 30000;
    s->pitch = in->hd ? (in->width + 63) & ~63 : 768;
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)s->pitch;
    f->height = (uint32_t)in->height;
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    dv_par(in, &f->par_num, &f->par_den);
    f->matrix = in->hd ? COLOR_BT709 : COLOR_BT601;
    // The window takes the pixels' shape: 720 PAL pixels at 16:15 are 768 wide, NTSC's at 8:9 are 640.
    s->base.display_width = (uint32_t)(((uint64_t)in->width * f->par_num + f->par_den / 2) / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    s->base.fps = (double)HNS_PER_SEC * in->pictures / (double)s->frame_time;
    s->base.duration = t->duration;
    const char *name = in->hd ? "DVCPRO HD" : in->c422 ? "DVCPRO50" : in->pal && in->c411 ? "DVCPRO" : "DV";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), name);
    const char *sys = in->hd == 1080 ? (in->pal ? "1080/50i" : "1080/60i") : in->hd ? (in->pal ? "720/50p" : "720/60p")
                                     : in->pal ? "625/50" : "525/60";
    rt_log("dv: %s, %s %s %dx%d %s %s, %.3f fps, %.3f s", demux_container(dmx), name, sys, in->width, in->height,
           in->c411 ? "4:1:1" : in->c422 ? "4:2:2" : "4:2:0", in->wide ? "16:9" : "4:3", s->base.fps,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
