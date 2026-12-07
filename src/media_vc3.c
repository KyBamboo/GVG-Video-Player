// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_vc3.c - VC-3 video (vc3.c: Avid DNxHD and DNxHR) from MXF, QuickTime, AVI, Matroska and raw files, in
// software. Every frame is a key frame and is shown next, with its container timestamp (or the one before plus the
// frame time). The decoder's 16-bit planes are copied out as NV12 (8-bit Y'CbCr), P010 (10 and 12-bit, with the
// depth said) or BGRA (RGB, 4:4:4 at 10 or 12 bits, rounded to 8); 4:2:2 and 4:4:4 chroma made 4:2:0 by averaging
// (an interlaced picture's lines within each field). Alpha isn't shown.
// Under gvg --compare --yuv (vc3_yuv_planes), each frame keeps the decoder's own planes too (VideoFrame.full).
#include "media.h"
#include "demux.h"
#include "vc3.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

bool vc3_yuv_planes; // gvg --compare --yuv: 4:2:2 and 4:4:4 frames' own planes too (VideoFrame.full)

typedef struct OutFrame {
    uint8_t *mem;     // the picture as shown: luma then interleaved chroma, or BGRA
    uint16_t *planes; // vc3_yuv_planes: the decoder's planes, for VideoFrame.full
} OutFrame;

typedef struct Vc3Source {
    VideoSource base;
    Demux *dmx;
    Vc3Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    Vc3Info first;          // the stream's kind, from its first frame
    int pw, ph;             // the decoder's planes: whole macroblocks (luma), both fields
    int cw, ch;             // their chroma's
    size_t planes_size;     // samples, all three
    uint16_t *planes;       // the decoder's planes, when frames don't keep their own
    size_t mem_size;        // bytes of a shown picture
    int pitch;              // its bytes a row
    int64_t frame_time;     // 100 ns
    int64_t next_pts;
    int64_t seek_target;
    bool eof;
    int damaged, skipped;
} Vc3Source;

// The decoder's three planes in a block of planes_size samples
static void plane_ptrs(const Vc3Source *s, uint16_t *base, Vc3Planes *p)
{
    memset(p, 0, sizeof(*p));
    p->plane[0] = base;
    p->plane[1] = base + (size_t)s->pw * s->ph;
    p->plane[2] = p->plane[1] + (size_t)s->cw * s->ch;
    p->stride[0] = s->pw;
    p->stride[1] = p->stride[2] = s->cw;
    p->depth = s->first.bits;
}

// The decoder's planes into the picture as shown
static void put_out(const Vc3Source *s, const Vc3Planes *p, uint8_t *mem)
{
    const Vc3Info *in = &s->first;
    int w = s->pw, h = s->ph, bits = in->bits;
    if (in->rgb) { // BGRA
        int sh = bits - 8, round = sh ? 1 << (sh - 1) : 0;
        for (int y = 0; y < h; y++) {
            const uint16_t *r = p->plane[0] + (size_t)y * p->stride[0], *g = p->plane[1] + (size_t)y * p->stride[1],
                           *b = p->plane[2] + (size_t)y * p->stride[2];
            uint8_t *o = mem + (size_t)y * s->pitch;
            for (int x = 0; x < w; x++) {
                o[4 * x] = (uint8_t)RT_MIN((b[x] + round) >> sh, 255);
                o[4 * x + 1] = (uint8_t)RT_MIN((g[x] + round) >> sh, 255);
                o[4 * x + 2] = (uint8_t)RT_MIN((r[x] + round) >> sh, 255);
                o[4 * x + 3] = 255;
            }
        }
        return;
    }
    bool wide = bits > 8; // P010: the samples in the top bits
    int up = 16 - bits;
    for (int y = 0; y < h; y++) {
        const uint16_t *l = p->plane[0] + (size_t)y * p->stride[0];
        if (wide) {
            uint16_t *o = (uint16_t *)(mem + (size_t)y * s->pitch);
            for (int x = 0; x < w; x++)
                o[x] = (uint16_t)(l[x] << up);
        } else {
            uint8_t *o = mem + (size_t)y * s->pitch;
            for (int x = 0; x < w; x++)
                o[x] = (uint8_t)l[x];
        }
    }
    uint8_t *uv = mem + (size_t)s->pitch * h;
    bool fields = in->interlaced || in->fields;
    for (int r = 0; r < h / 2; r++) {
        // the chroma lines this row of 4:2:0 chroma comes from: 4:2:0's own; 4:2:2's and 4:4:4's two, the field's
        // (r's field, r % 2) when interlaced
        int a = in->chroma == 1 ? r : fields ? (r >> 1) * 4 + (r & 1) : 2 * r;
        int b = in->chroma == 1 ? r : a + (fields ? 2 : 1);
        if (b >= s->ch)
            b = a;
        for (int c = 0; c < 2; c++) {
            const uint16_t *pa = p->plane[1 + c] + (size_t)a * p->stride[1 + c],
                           *pb = p->plane[1 + c] + (size_t)b * p->stride[1 + c];
            for (int x = 0; x < w / 2; x++) {
                int v;
                if (in->chroma == 3)
                    v = (pa[2 * x] + pa[2 * x + 1] + pb[2 * x] + pb[2 * x + 1] + 2) >> 2;
                else
                    v = (pa[x] + pb[x] + 1) >> 1;
                if (wide)
                    ((uint16_t *)(uv + (size_t)r * s->pitch))[2 * x + c] = (uint16_t)(v << up);
                else
                    uv[(size_t)r * s->pitch + 2 * x + c] = (uint8_t)v;
            }
        }
    }
}

static MediaStatus put_frame(Vc3Source *s, const Vc3Info *in, const uint8_t *data, size_t size, int64_t pts,
                             VideoFrame *out)
{
    int k = pool_acquire(&s->pool);
    if (k < 0) {
        rt_log("vc3: no free output frame");
        return MEDIA_ERROR;
    }
    OutFrame *o = &s->out[k];
    bool full = vc3_yuv_planes && s->first.chroma >= 2;
    if ((!o->mem && !(o->mem = rt_alloc(s->mem_size))) ||
        (full && !o->planes && !(o->planes = rt_alloc(s->planes_size * sizeof(uint16_t))))) {
        pool_unref(&s->pool, k);
        return MEDIA_ERROR;
    }
    Vc3Planes p;
    plane_ptrs(s, full ? o->planes : s->planes, &p);
    int bad = vc3_decode(s->dec, in, data, size, &p);
    if (bad && s->damaged++ < 5) {
        if (bad < 0)
            rt_log("vc3: a frame that can't be decoded at %.3f s", (double)pts / HNS_PER_SEC);
        else
            rt_log("vc3: %d rows of macroblocks damaged at %.3f s", bad, (double)pts / HNS_PER_SEC);
    }
    put_out(s, &p, o->mem);
    out->format = s->format;
    out->format.interlaced = media_deinterlace && in->interlaced && s->format.pixfmt == PIXFMT_NV12 ? 1 : 0;
    out->pts = pts;
    out->duration = s->frame_time;
    out->plane[0] = o->mem;
    out->pitch[0] = s->pitch;
    out->plane[1] = s->first.rgb ? NULL : o->mem + (size_t)s->pitch * s->ph;
    out->pitch[1] = s->first.rgb ? 0 : s->pitch;
    if (full) { // Y, Cb, Cr; RGB's as G, B, R
        static const int order[2][3] = { { 0, 1, 2 }, { 1, 2, 0 } };
        for (int c = 0; c < 3; c++) {
            int i = order[s->first.rgb][c];
            out->full[c] = (const uint8_t *)p.plane[i];
            out->full_pitch[c] = (int32_t)(p.stride[i] * 2);
        }
        out->full_bps = 2;
        out->full_chroma = (uint8_t)s->first.chroma;
        out->full_bits = (uint8_t)s->first.bits;
    }
    out->priv[0] = s;
    out->priv[1] = (void *)(intptr_t)k;
    return MEDIA_OK;
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    Vc3Source *s = (Vc3Source *)vs;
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
        s->next_pts = pts + s->frame_time;
        if (pts + s->frame_time <= s->seek_target)
            continue; // before where a seek asked for
        Vc3Info in;
        const Vc3Info *f = &s->first;
        if (!vc3_frame_info(pkt.data, pkt.size, &in) || in.width != f->width || in.height != f->height ||
            in.chroma != f->chroma || in.bits != f->bits || in.rgb != f->rgb || in.fields != f->fields) {
            if (s->skipped++ < 5)
                rt_log("vc3: a frame %s at %.3f s, skipped", in.cid ? "of another kind" : "that isn't one",
                       (double)pts / HNS_PER_SEC);
            continue;
        }
        return put_frame(s, &in, pkt.data, pkt.size, pts, out);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Vc3Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    Vc3Source *s = (Vc3Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    s->seek_target = pts;
    s->next_pts = pts;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    Vc3Source *s = (Vc3Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("vc3: %d frames with damage in all", s->damaged);
    demux_close(s->dmx);
    vc3_destroy(s->dec);
    for (int i = 0; i < OUT_FRAMES; i++) {
        rt_free(s->out[i].mem);
        rt_free(s->out[i].planes);
    }
    rt_free(s->planes);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl vc3_vtbl = { v_read, v_release, v_seek, v_close };

MediaStatus vc3_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (t->codec != DEMUX_VC3) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Vc3Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    memset(s, 0, sizeof(*s));
    s->base.vt = &vc3_vtbl;
    s->base.backend = "GVG VC-3 (software)";
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    DemuxPacket pkt; // the stream's kind from its first frame
    bool found = false;
    for (int i = 0; i < 8 && !found && demux_read(dmx, &pkt); i++)
        found = vc3_frame_info(pkt.data, pkt.size, &s->first);
    demux_seek(dmx, 0);
    const Vc3Info *in = &s->first;
    if (!found) {
        rt_snprintf(err, errcap, "VC-3 video in a form we don't decode (no coding unit of a compression ID we know)");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->pw = in->mb_width * 16;
    s->ph = in->mb_rows * 16 * (in->fields ? 2 : 1);
    s->cw = in->chroma == 3 ? s->pw : s->pw / 2;
    s->ch = in->chroma == 1 ? s->ph / 2 : s->ph;
    s->planes_size = (size_t)s->pw * s->ph + 2 * (size_t)s->cw * s->ch;
    VideoFormat *f = &s->format;
    f->pixfmt = in->rgb ? PIXFMT_BGRA : in->bits > 8 ? PIXFMT_P010 : PIXFMT_NV12;
    int bpp = in->rgb ? 4 : in->bits > 8 ? 2 : 1;
    s->pitch = (s->pw * bpp + 63) & ~63;
    s->mem_size = in->rgb ? (size_t)s->pitch * s->ph : (size_t)s->pitch * s->ph * 3 / 2;
    bool full = vc3_yuv_planes && in->chroma >= 2;
    if ((!full && !(s->planes = rt_alloc(s->planes_size * sizeof(uint16_t)))) || !(s->dec = vc3_create(0))) {
        v_close(&s->base);
        return MEDIA_ERROR;
    }
    f->width = (uint32_t)(s->pitch / bpp);
    f->height = (uint32_t)s->ph;
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    f->par_num = in->par_num ? in->par_num : 1;
    f->par_den = in->par_num ? in->par_den : 1;
    f->matrix = in->clv == 1 || in->clv == 2 ? COLOR_BT2020 : COLOR_BT709;
    f->primaries = in->clv == 1 || in->clv == 2 ? 9 : 1;
    f->full_range = in->rgb;
    if (in->bits > 8 && !in->rgb)
        f->depth[0] = f->depth[1] = (uint8_t)in->bits;
    s->frame_time = t->frame_duration ? t->frame_duration : HNS_PER_SEC / 25;
    s->base.display_width = (uint32_t)((uint64_t)in->width * f->par_num / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), in->cid >= 1270 ? "DNxHR" : "DNxHD");
    rt_log("vc3: %s, VC-3 compression ID %u (header version %d) %dx%d %s %s%d-bit%s%s, %.3f fps, %.3f s",
           demux_container(dmx), (unsigned)in->cid, in->hvn, in->width, in->height,
           in->chroma == 1 ? "4:2:0" : in->chroma == 2 ? "4:2:2" : "4:4:4", in->rgb ? "RGB " : "", in->bits,
           in->fields ? " fields" : in->interlaced ? " interlaced" : "", in->alpha ? " with alpha" : "",
           s->base.fps, (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
