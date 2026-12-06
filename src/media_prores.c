// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_prores.c - Apple ProRes video (prores.c) from QuickTime, MXF, Matroska and AVI, in software. Every frame is a
// key frame and is shown next, with its container timestamp (or the one before plus the frame time). The decoder's
// 16-bit planes (10 bits for 4:2:2, 12 for 4:4:4) are copied out as P010 with the depth said, chroma made 4:2:0 by
// averaging (an interlaced frame's lines within each field). Alpha isn't shown.
// Under gvg --compare --yuv (prores_yuv_planes), each frame keeps the decoder's own planes too (VideoFrame.full).
#include "media.h"
#include "demux.h"
#include "prores.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

bool prores_yuv_planes; // gvg --compare --yuv: frames' own planes too (VideoFrame.full)

typedef struct OutFrame {
    uint8_t *mem;     // the picture as shown: luma then interleaved chroma
    uint16_t *planes; // prores_yuv_planes: the decoder's planes, for VideoFrame.full
} OutFrame;

typedef struct ProresSource {
    VideoSource base;
    Demux *dmx;
    ProresDecoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    ProresInfo first;       // the stream's kind, from its first frame
    int depth;              // the planes' bits: 10 (4:2:2) or 12 (4:4:4)
    int pw, ph;             // the decoder's planes: whole macroblocks (luma), both fields
    int cw;                 // chroma's width
    size_t planes_size;     // samples, all three
    uint16_t *planes;       // the decoder's planes, when frames don't keep their own
    size_t mem_size;        // bytes of a shown picture
    int pitch;              // its bytes a row
    int64_t frame_time;     // 100 ns
    int64_t next_pts;
    int64_t seek_target;
    bool eof;
    int damaged, skipped;
} ProresSource;

// The decoder's three planes in a block of planes_size samples
static void plane_ptrs(const ProresSource *s, uint16_t *base, ProresPlanes *p)
{
    memset(p, 0, sizeof(*p));
    p->plane[0] = base;
    p->plane[1] = base + (size_t)s->pw * s->ph;
    p->plane[2] = p->plane[1] + (size_t)s->cw * s->ph;
    p->stride[0] = s->pw;
    p->stride[1] = p->stride[2] = s->cw;
    p->depth = s->depth;
}

// The decoder's planes into the picture as shown: P010
static void put_out(const ProresSource *s, const ProresPlanes *p, uint8_t *mem)
{
    const ProresInfo *in = &s->first;
    int w = s->pw, h = s->ph, up = 16 - s->depth;
    for (int y = 0; y < h; y++) {
        const uint16_t *l = p->plane[0] + (size_t)y * p->stride[0];
        uint16_t *o = (uint16_t *)(mem + (size_t)y * s->pitch);
        for (int x = 0; x < w; x++)
            o[x] = (uint16_t)(l[x] << up);
    }
    uint8_t *uv = mem + (size_t)s->pitch * h;
    bool fields = in->interlace != 0;
    for (int r = 0; r < h / 2; r++) {
        // the two chroma lines this row of 4:2:0 chroma comes from: the field's (r's field, r % 2) when interlaced
        int a = fields ? (r >> 1) * 4 + (r & 1) : 2 * r, b = a + (fields ? 2 : 1);
        if (b >= h)
            b = a;
        for (int c = 0; c < 2; c++) {
            const uint16_t *pa = p->plane[1 + c] + (size_t)a * p->stride[1 + c],
                           *pb = p->plane[1 + c] + (size_t)b * p->stride[1 + c];
            uint16_t *o = (uint16_t *)(uv + (size_t)r * s->pitch) + c;
            if (in->chroma == 3)
                for (int x = 0; x < w / 2; x++)
                    o[2 * x] = (uint16_t)(((pa[2 * x] + pa[2 * x + 1] + pb[2 * x] + pb[2 * x + 1] + 2) >> 2) << up);
            else
                for (int x = 0; x < w / 2; x++)
                    o[2 * x] = (uint16_t)(((pa[x] + pb[x] + 1) >> 1) << up);
        }
    }
}

static MediaStatus put_frame(ProresSource *s, const ProresInfo *in, const uint8_t *data, size_t size, int64_t pts,
                             VideoFrame *out)
{
    int k = pool_acquire(&s->pool);
    if (k < 0) {
        rt_log("prores: no free output frame");
        return MEDIA_ERROR;
    }
    OutFrame *o = &s->out[k];
    bool full = prores_yuv_planes;
    if ((!o->mem && !(o->mem = rt_alloc(s->mem_size))) ||
        (full && !o->planes && !(o->planes = rt_alloc(s->planes_size * sizeof(uint16_t))))) {
        pool_unref(&s->pool, k);
        return MEDIA_ERROR;
    }
    ProresPlanes p;
    plane_ptrs(s, full ? o->planes : s->planes, &p);
    int bad = prores_decode(s->dec, in, data, size, &p);
    if (bad && s->damaged++ < 5) {
        if (bad < 0)
            rt_log("prores: a frame that can't be decoded at %.3f s", (double)pts / HNS_PER_SEC);
        else
            rt_log("prores: %d slices damaged at %.3f s", bad, (double)pts / HNS_PER_SEC);
    }
    put_out(s, &p, o->mem);
    out->format = s->format;
    out->format.interlaced = media_deinterlace ? (uint8_t)in->interlace : 0; // (woven fields; 1 the top first)
    out->pts = pts;
    out->duration = s->frame_time;
    out->plane[0] = o->mem;
    out->pitch[0] = s->pitch;
    out->plane[1] = o->mem + (size_t)s->pitch * s->ph;
    out->pitch[1] = s->pitch;
    if (full) {
        for (int c = 0; c < 3; c++) {
            out->full[c] = (const uint8_t *)p.plane[c];
            out->full_pitch[c] = (int32_t)(p.stride[c] * 2);
        }
        out->full_bps = 2;
        out->full_chroma = (uint8_t)in->chroma;
        out->full_bits = (uint8_t)s->depth;
    }
    out->priv[0] = s;
    out->priv[1] = (void *)(intptr_t)k;
    return MEDIA_OK;
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    ProresSource *s = (ProresSource *)vs;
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
        ProresInfo in;
        const ProresInfo *f = &s->first;
        bool ok = prores_frame_info(pkt.data, pkt.size, &in);
        if (!ok || in.width != f->width || in.height != f->height || in.chroma != f->chroma ||
            in.interlace != f->interlace) {
            if (s->skipped++ < 5)
                rt_log("prores: a frame %s at %.3f s, skipped", ok ? "of another kind" : "that isn't one",
                       (double)pts / HNS_PER_SEC);
            continue;
        }
        return put_frame(s, &in, pkt.data, pkt.size, pts, out);
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((ProresSource *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool v_seek(VideoSource *vs, int64_t pts)
{
    ProresSource *s = (ProresSource *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    s->seek_target = pts;
    s->next_pts = pts;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    ProresSource *s = (ProresSource *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("prores: %d frames with damage in all", s->damaged);
    demux_close(s->dmx);
    prores_destroy(s->dec);
    for (int i = 0; i < OUT_FRAMES; i++) {
        rt_free(s->out[i].mem);
        rt_free(s->out[i].planes);
    }
    rt_free(s->planes);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl prores_vtbl = { v_read, v_release, v_seek, v_close };

static uint32_t gcd32(uint32_t a, uint32_t b)
{
    while (b) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

MediaStatus prores_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (t->codec != DEMUX_PRORES) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    ProresSource *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    memset(s, 0, sizeof(*s));
    s->base.vt = &prores_vtbl;
    s->base.backend = "GVG ProRes (software)";
    s->dmx = dmx;
    s->seek_target = INT64_MIN;
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    DemuxPacket pkt; // the stream's kind from its first frame
    bool found = false;
    for (int i = 0; i < 8 && !found && demux_read(dmx, &pkt); i++)
        found = prores_frame_info(pkt.data, pkt.size, &s->first);
    demux_seek(dmx, 0);
    const ProresInfo *in = &s->first;
    if (!found) {
        rt_snprintf(err, errcap, "ProRes video in a form we don't decode (no frame of bitstream version 0 or 1)");
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->depth = in->chroma == 3 ? 12 : 10;
    s->pw = in->mb_width * 16;
    s->ph = in->lines;
    s->cw = in->chroma == 3 ? s->pw : s->pw / 2;
    s->planes_size = (size_t)s->pw * s->ph + 2 * (size_t)s->cw * s->ph;
    VideoFormat *f = &s->format;
    f->pixfmt = PIXFMT_P010;
    s->pitch = (s->pw * 2 + 63) & ~63;
    s->mem_size = (size_t)s->pitch * s->ph * 3 / 2;
    if ((!prores_yuv_planes && !(s->planes = rt_alloc(s->planes_size * sizeof(uint16_t)))) ||
        !(s->dec = prores_create(0))) {
        v_close(&s->base);
        return MEDIA_ERROR;
    }
    f->width = (uint32_t)(s->pitch / 2);
    f->height = (uint32_t)s->ph;
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    f->par_num = f->par_den = 1;
    if (in->aspect == 2 || in->aspect == 3) { // a 4:3 or 16:9 picture: the pixels' shape from the frame's size
        uint32_t n = (in->aspect == 2 ? 4u : 16u) * (uint32_t)in->height, d = (in->aspect == 2 ? 3u : 9u) * (uint32_t)in->width,
                 g = gcd32(n, d);
        f->par_num = n / g;
        f->par_den = d / g;
    }
    int m = in->matrix && in->matrix != 2 ? in->matrix : t->colr_matrix;
    f->matrix = m == 1 ? COLOR_BT709 : (m == 5 || m == 6) ? COLOR_BT601 : (m == 9 || m == 10) ? COLOR_BT2020
              : in->height > 576 ? COLOR_BT709 : COLOR_BT601;
    f->primaries = (uint8_t)(in->primaries && in->primaries != 2 ? in->primaries : t->colr_primaries);
    f->transfer = (uint8_t)(in->transfer && in->transfer != 2 ? in->transfer : t->colr_transfer);
    f->peak = t->hdr_peak;
    f->rotation = t->rotation;
    f->depth[0] = f->depth[1] = (uint8_t)s->depth;
    static const uint32_t rates[12][2] = { { 0, 1 },        { 24000, 1001 }, { 24, 1 },  { 25, 1 },
                                           { 30000, 1001 }, { 30, 1 },       { 50, 1 },  { 60000, 1001 },
                                           { 60, 1 },       { 100, 1 },      { 120000, 1001 }, { 120, 1 } };
    s->frame_time = t->frame_duration          ? t->frame_duration
                  : in->rate > 0 && in->rate < 12 ? rt_muldiv64(HNS_PER_SEC, rates[in->rate][1], rates[in->rate][0])
                                               : HNS_PER_SEC / 25;
    s->base.display_width = (uint32_t)((uint64_t)in->width * f->par_num / f->par_den);
    s->base.display_height = (uint32_t)in->height;
    if (f->rotation == 90 || f->rotation == 270) { // portrait video stored sideways
        uint32_t w = s->base.display_width;
        s->base.display_width = s->base.display_height;
        s->base.display_height = w;
    }
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_time;
    s->base.duration = t->duration;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), in->chroma == 3 ? "ProRes 4444" : "ProRes 422");
    char enc[5];
    for (int i = 0; i < 4; i++) {
        char c = (char)(in->encoder >> (24 - 8 * i));
        enc[i] = c >= 32 && c < 127 ? c : '?';
    }
    enc[4] = 0;
    rt_log("prores: %s (%s), bitstream version %d from '%s', %dx%d %s%s%s, %.3f fps, %.3f s", demux_container(dmx),
           t->codec_name, in->version, enc, in->width, in->height, in->chroma == 3 ? "4:4:4" : "4:2:2",
           in->interlace == 1 ? " interlaced (top field first)" : in->interlace == 2 ? " interlaced (bottom field first)" : "",
           in->alpha == 1 ? " with 8-bit alpha" : in->alpha == 2 ? " with 16-bit alpha" : "", s->base.fps,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
