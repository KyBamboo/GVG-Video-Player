// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_mpeg2.c - MPEG-1 and MPEG-2 video (mpeg2.c) from raw streams,
// MPEG program and transport streams, Matroska, MP4, AVI and MXF, in software. The decoder's
// frames come out in display order and are copied out as NV12 for the
// player; 4:2:2 chroma (4:2:2 profile: D-10, XDCAM HD422) has its lines put
// together two by two, within each field for interlaced pictures, and its
// own planes are kept for gvg --compare --yuv.
//
// Program streams time each picture by its PES timestamp; pictures without
// one (and raw streams) follow on from the frame before, each lasting the
// fields it is shown for (repeat_first_field makes 3:2 pull-down last 2.5
// frames in two).
//
// Interlaced frames are deinterlaced on the way out, one frame for each, as
// Media Foundation's video processing does: the field shown first is kept,
// and each line of the other is kept where the picture stands still (it
// matches the frame before) or where it lies between the lines above and
// below it; elsewhere, where the two fields' moments apart would comb, it
// becomes their average.
#include <emmintrin.h>
#include "media.h"
#include "demux.h"
#include "mpeg2.h"
#include "vdec.h"

#define OUT_FRAMES 10 // the player's queue and the frame being shown

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma; for 4:2:2 then the decoder's own Cb and Cr planes
    int pitch, rows, chroma;
} OutFrame;

typedef struct Mpeg2Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    Mpeg2Decoder *dec;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int64_t field_time; // 100 ns
    int64_t next_pts;   // of the next frame, for those without a timestamp
    int64_t seek_target;
    bool eof;
    int damaged;

    // The deinterlacer: the frame before (planar, as decoded) for telling
    // still parts from moving ones, and room for the chroma it makes
    uint8_t *prev, *chroma;
    int prev_w, prev_h;
    bool have_prev;
    uint8_t *c420; // 4:2:2 chroma made 4:2:0 (planar)
    size_t c420_size;
    int crop_top;  // lines at the top not to show (the container's display rectangle: D-10's VBI lines)
} Mpeg2Source;

static void set_format(Mpeg2Source *s, const Mpeg2Info *in)
{
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)((in->width + 15) & ~15);
    f->height = (uint32_t)((in->height + 31) & ~31);
    f->crop_w = (uint32_t)in->width;
    f->crop_h = (uint32_t)in->height;
    f->par_num = in->sar_num > 0 ? (uint32_t)in->sar_num : 1;
    f->par_den = in->sar_den > 0 ? (uint32_t)in->sar_den : 1;
    // The container's display rectangle starts lower down (D-10: 576 of 608 lines, below the VBI): those lines go,
    // and the display aspect ratio is the picture's that's left
    int t = s->track->crop_top;
    s->crop_top = t > 0 && t % 2 == 0 && in->height == s->track->height + t ? t : 0;
    if (s->crop_top) {
        f->crop_y = (uint32_t)s->crop_top;
        f->crop_h -= (uint32_t)s->crop_top;
        uint64_t num = (uint64_t)f->par_num * f->crop_h, den = (uint64_t)f->par_den * (uint32_t)in->height, a = num, b = den;
        while (b) { // their greatest common divisor
            uint64_t r = a % b;
            a = b;
            b = r;
        }
        f->par_num = (uint32_t)(num / a);
        f->par_den = (uint32_t)(den / a);
    }
    int m = in->matrix;
    f->matrix = m == 1 ? COLOR_BT709 : (m == 5 || m == 6) ? COLOR_BT601 : m == 7 ? COLOR_BT601
              : in->height > 576 ? COLOR_BT709 : COLOR_BT601;
    s->base.display_width = (uint32_t)((uint64_t)f->crop_w * f->par_num / f->par_den);
    s->base.display_height = f->crop_h;
    int num = in->frame_rate_num > 0 ? in->frame_rate_num : 30, den = in->frame_rate_den > 0 ? in->frame_rate_den : 1;
    s->field_time = rt_muldiv64(HNS_PER_SEC, den, 2 * (int64_t)num);
    s->base.fps = (double)num / den;
}

static inline __m128i absdiff(__m128i a, __m128i b)
{
    return _mm_or_si128(_mm_subs_epu8(a, b), _mm_subs_epu8(b, a));
}

#define DEINT_SLACK 6 // how far outside the lines around it a sample may be without counting as combing
#define DEINT_STILL 10 // how far from the frame before still parts may be (noise)

// One line of the field shown second (c), from the lines above and below it
// (a, b) and the same three lines of the frame before (pa, pc, pb; NULL if
// there is none).
static void deint_line(uint8_t *d, const uint8_t *a, const uint8_t *c, const uint8_t *b, const uint8_t *pa,
                       const uint8_t *pc, const uint8_t *pb, int n)
{
    const __m128i slack = _mm_set1_epi8(DEINT_SLACK), still = _mm_set1_epi8(DEINT_STILL), zero = _mm_setzero_si128();
    int x = 0;
    for (; x + 16 <= n; x += 16) {
        __m128i va = _mm_loadu_si128((const __m128i *)(a + x)), vc = _mm_loadu_si128((const __m128i *)(c + x)),
                vb = _mm_loadu_si128((const __m128i *)(b + x));
        __m128i lo = _mm_subs_epu8(_mm_min_epu8(va, vb), slack), hi = _mm_adds_epu8(_mm_max_epu8(va, vb), slack);
        __m128i keep = _mm_and_si128(_mm_cmpeq_epi8(_mm_max_epu8(vc, lo), vc), _mm_cmpeq_epi8(_mm_min_epu8(vc, hi), vc));
        if (pc) {
            __m128i m = _mm_max_epu8(absdiff(vc, _mm_loadu_si128((const __m128i *)(pc + x))),
                                     _mm_max_epu8(absdiff(va, _mm_loadu_si128((const __m128i *)(pa + x))),
                                                  absdiff(vb, _mm_loadu_si128((const __m128i *)(pb + x)))));
            keep = _mm_or_si128(keep, _mm_cmpeq_epi8(_mm_subs_epu8(m, still), zero));
        }
        __m128i avg = _mm_avg_epu8(va, vb);
        _mm_storeu_si128((__m128i *)(d + x), _mm_or_si128(_mm_and_si128(keep, vc), _mm_andnot_si128(keep, avg)));
    }
    for (; x < n; x++) {
        int lo = (a[x] < b[x] ? a[x] : b[x]) - DEINT_SLACK, hi = (a[x] > b[x] ? a[x] : b[x]) + DEINT_SLACK;
        bool keep = c[x] >= lo && c[x] <= hi;
        if (pc && !keep) {
            int dc = c[x] - pc[x], da = a[x] - pa[x], db = b[x] - pb[x];
            keep = dc <= DEINT_STILL && dc >= -DEINT_STILL && da <= DEINT_STILL && da >= -DEINT_STILL
                && db <= DEINT_STILL && db >= -DEINT_STILL;
        }
        d[x] = keep ? c[x] : (uint8_t)((a[x] + b[x] + 1) >> 1);
    }
}

// A plane with the lines of the field shown second (second: 1 for the
// bottom field's, the odd lines) deinterlaced; prev is the frame before.
static void deint_plane(uint8_t *dst, int dpitch, const uint8_t *src, int spitch, const uint8_t *prev, int ppitch,
                        int w, int h, int second)
{
    for (int y = 0; y < h; y++) {
        const uint8_t *c = src + (size_t)y * spitch;
        uint8_t *d = dst + (size_t)y * dpitch;
        if ((y & 1) != second || h < 2) {
            memcpy(d, c, (size_t)w);
            continue;
        }
        int ya = y > 0 ? y - 1 : y + 1, yb = y + 1 < h ? y + 1 : y - 1;
        deint_line(d, src + (size_t)ya * spitch, c, src + (size_t)yb * spitch, prev ? prev + (size_t)ya * ppitch : NULL,
                   prev ? prev + (size_t)y * ppitch : NULL, prev ? prev + (size_t)yb * ppitch : NULL, w);
    }
}

// 4:2:2 chroma lines two by two into 4:2:0: an interlaced picture's within
// each field (4:2:0 line r is of field r % 2), a progressive one's in turn.
static void chroma_420(uint8_t *dst, const uint8_t *src, int sstride, int cw, int ch, bool fields)
{
    for (int r = 0; r < ch; r++) {
        int a = fields ? (r >> 1) * 4 + (r & 1) : 2 * r, b = a + (fields ? 2 : 1);
        const uint8_t *sa = src + (size_t)a * sstride, *sb = src + (size_t)b * sstride;
        uint8_t *d = dst + (size_t)r * cw;
        int x = 0;
        for (; x + 16 <= cw; x += 16)
            _mm_storeu_si128((__m128i *)(d + x), _mm_avg_epu8(_mm_loadu_si128((const __m128i *)(sa + x)),
                                                              _mm_loadu_si128((const __m128i *)(sb + x))));
        for (; x < cw; x++)
            d[x] = (uint8_t)((sa[x] + sb[x] + 1) >> 1);
    }
}

// A decoded frame as NV12 in an output frame, deinterlaced if it is interlaced.
static bool copy_out(Mpeg2Source *s, OutFrame *o, const Mpeg2Picture *pic)
{
    int w = (pic->width + 1) & ~1, h = (pic->height + 1) & ~1, cw = w / 2, ch = h / 2;
    int pitch = (w + 63) & ~63;
    int full = pic->chroma_format == 2 ? pitch * h : 0; // 4:2:2's own planes after the NV12 picture (pitch / 2 apart)
    if (o->pitch != pitch || o->rows != h || o->chroma != pic->chroma_format) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)h * 3 / 2 + (size_t)full);
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? h : 0;
        o->chroma = o->mem ? pic->chroma_format : 0;
        if (!o->mem)
            return false;
    }
    Mpeg2Picture q = *pic;
    const Mpeg2Picture *p = &q;
    if (pic->chroma_format == 2) {
        uint8_t *own = o->mem + (size_t)pitch * h * 3 / 2;
        for (int c = 0; c < 2; c++)
            for (int y = 0; y < h; y++)
                memcpy(own + (size_t)c * (pitch / 2) * h + (size_t)y * (pitch / 2),
                       pic->plane[1 + c] + (size_t)y * pic->stride[1 + c], (size_t)cw);
        size_t need = (size_t)cw * ch * 2;
        if (s->c420_size < need) {
            rt_free(s->c420);
            s->c420 = rt_alloc(need);
            s->c420_size = s->c420 ? need : 0;
            if (!s->c420)
                return false;
        }
        for (int c = 0; c < 2; c++) {
            uint8_t *dst = s->c420 + (size_t)c * cw * ch;
            chroma_420(dst, pic->plane[1 + c], pic->stride[1 + c], cw, ch, !pic->progressive);
            q.plane[1 + c] = dst;
            q.stride[1 + c] = cw;
        }
    }
    const Mpeg2Info *in = mpeg2_info(s->dec);
    bool track = media_deinterlace && in && !in->progressive_sequence && p->height >= 4 && p->height == h;
    if (track && (s->prev_w != w || s->prev_h != h)) { // the frame before, kept from now on
        rt_free(s->prev);
        rt_free(s->chroma);
        s->prev = rt_alloc((size_t)w * h * 3 / 2);
        s->chroma = rt_alloc((size_t)w * h / 2);
        s->prev_w = s->prev && s->chroma ? w : 0;
        s->prev_h = s->prev && s->chroma ? h : 0;
        s->have_prev = false;
    }
    track = track && s->prev_w;
    uint8_t *uv = o->mem + (size_t)pitch * h;
    if (track && !p->progressive) {
        const uint8_t *prev = s->have_prev ? s->prev : NULL;
        int second = p->top_field_first ? 1 : 0;
        deint_plane(o->mem, pitch, p->plane[0], p->stride[0], prev, w, w, h, second);
        uint8_t *u = s->chroma, *v = s->chroma + (size_t)cw * ch;
        deint_plane(u, cw, p->plane[1], p->stride[1], prev ? prev + (size_t)w * h : NULL, cw, cw, ch, second);
        deint_plane(v, cw, p->plane[2], p->stride[2], prev ? prev + (size_t)w * h + (size_t)cw * ch : NULL, cw, cw, ch,
                    second);
        for (int y = 0; y < ch; y++) {
            uint8_t *d = uv + (size_t)y * pitch;
            for (int x = 0; x < cw; x++) {
                d[2 * x] = u[(size_t)y * cw + x];
                d[2 * x + 1] = v[(size_t)y * cw + x];
            }
        }
    } else {
        for (int y = 0; y < h; y++)
            memcpy(o->mem + (size_t)y * pitch, p->plane[0] + (size_t)RT_MIN(y, p->height - 1) * p->stride[0], (size_t)w);
        for (int y = 0; y < ch; y++) {
            const uint8_t *u = p->plane[1] + (size_t)y * p->stride[1], *v = p->plane[2] + (size_t)y * p->stride[2];
            uint8_t *d = uv + (size_t)y * pitch;
            for (int x = 0; x < cw; x++) {
                d[2 * x] = u[x];
                d[2 * x + 1] = v[x];
            }
        }
    }
    if (track) { // this frame, for the next one's still parts
        for (int y = 0; y < h; y++)
            memcpy(s->prev + (size_t)y * w, p->plane[0] + (size_t)y * p->stride[0], (size_t)w);
        for (int c = 1; c < 3; c++)
            for (int y = 0; y < ch; y++)
                memcpy(s->prev + (size_t)w * h + (size_t)(c - 1) * cw * ch + (size_t)y * cw,
                       p->plane[c] + (size_t)y * p->stride[c], (size_t)cw);
        s->have_prev = true;
    }
    return true;
}

static MediaStatus m2_read(VideoSource *vs, VideoFrame *out)
{
    Mpeg2Source *s = (Mpeg2Source *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        Mpeg2Picture pic;
        if (mpeg2_output(s->dec, &pic, s->eof)) {
            s->next_pts += mpeg2_dropped_fields(s->dec) * s->field_time; // (they'd have come before this one)
            int64_t pts = pic.pts != MPEG2_NO_PTS && !s->track->no_pts ? pic.pts : s->next_pts;
            int64_t duration = pic.fields * s->field_time;
            s->next_pts = pts + duration;
            if (pic.damaged && s->damaged++ < 5)
                rt_log("mpeg2: damaged picture at %.3f s", (double)pts / HNS_PER_SEC);
            if (pts + duration <= s->seek_target)
                continue; // before where a seek asked for
            int k = pool_acquire(&s->pool);
            if (k < 0) {
                rt_log("mpeg2: no free output frame");
                return MEDIA_ERROR;
            }
            if (!copy_out(s, &s->out[k], &pic)) {
                pool_unref(&s->pool, k);
                return MEDIA_ERROR;
            }
            const OutFrame *o = &s->out[k];
            out->format = s->format;
            out->format.width = (uint32_t)o->pitch;
            out->format.height = (uint32_t)o->rows;
            out->format.crop_w = (uint32_t)pic.width;
            out->format.crop_h = (uint32_t)(pic.height - s->crop_top);
            out->format.crop_y = (uint32_t)s->crop_top;
            out->pts = pts;
            out->duration = duration;
            out->plane[0] = o->mem;
            out->pitch[0] = o->pitch;
            out->plane[1] = o->mem + (size_t)o->pitch * o->rows;
            out->pitch[1] = o->pitch;
            if (o->chroma == 2) { // the decoder's own 4:2:2 planes
                int cw = o->pitch / 2;
                const uint8_t *own = o->mem + (size_t)o->pitch * o->rows * 3 / 2;
                out->full[0] = o->mem;
                out->full_pitch[0] = o->pitch;
                out->full[1] = own;
                out->full[2] = own + (size_t)cw * o->rows;
                out->full_pitch[1] = out->full_pitch[2] = cw;
                out->full_bps = 1;
                out->full_chroma = 2;
                out->full_bits = 8;
            }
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
        if (s->track->no_pts && pkt.pts != DEMUX_NO_PTS)
            s->next_pts = pkt.pts;
        const Mpeg2Info *before = mpeg2_info(s->dec);
        int width = before ? before->width : 0, height = before ? before->height : 0;
        mpeg2_decode(s->dec, pkt.data, pkt.size, s->track->no_pts ? MPEG2_NO_PTS : pkt.pts);
        const Mpeg2Info *in = mpeg2_info(s->dec);
        if (in && (in->width != width || in->height != height || !before))
            set_format(s, in);
    }
}

static void m2_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Mpeg2Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static bool m2_seek(VideoSource *vs, int64_t pts)
{
    Mpeg2Source *s = (Mpeg2Source *)vs;
    if (!demux_seek(s->dmx, pts))
        return false;
    mpeg2_reset(s->dec);
    s->have_prev = false;
    s->seek_target = pts;
    s->next_pts = pts;
    s->eof = false;
    return true;
}

static void m2_close(VideoSource *vs)
{
    Mpeg2Source *s = (Mpeg2Source *)vs;
    if (!s)
        return;
    if (s->damaged > 5)
        rt_log("mpeg2: %d damaged pictures in all", s->damaged);
    mpeg2_destroy(s->dec);
    demux_close(s->dmx);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    rt_free(s->prev);
    rt_free(s->chroma);
    rt_free(s->c420);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl mpeg2_vtbl = { m2_read, m2_release, m2_seek, m2_close };

MediaStatus mpeg2_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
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
    if (demux_track(dmx)->codec != DEMUX_MPEG2V) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Mpeg2Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &mpeg2_vtbl;
    s->base.backend = "GVG MPEG-2 (software)";
    s->dmx = dmx;
    s->track = demux_track(dmx);
    s->seek_target = INT64_MIN;
    s->dec = mpeg2_create();
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    if (!s->dec) {
        m2_close(&s->base);
        return MEDIA_ERROR;
    }
    if (s->track->config) // Matroska's CodecPrivate, MP4's decoder specific info: the sequence header
        mpeg2_decode(s->dec, s->track->config, s->track->config_size, MPEG2_NO_PTS);
    // The sequence header says how big and how fast: decode until there is one.
    for (int i = 0; i < 64 && !mpeg2_info(s->dec); i++) {
        DemuxPacket pkt;
        if (!demux_read(dmx, &pkt))
            break;
        if (s->track->no_pts && pkt.pts != DEMUX_NO_PTS)
            s->next_pts = pkt.pts;
        mpeg2_decode(s->dec, pkt.data, pkt.size, s->track->no_pts ? MPEG2_NO_PTS : pkt.pts);
    }
    const Mpeg2Info *in = mpeg2_info(s->dec);
    if (!in) {
        rt_strcpy(err, errcap, "MPEG video without a usable sequence header");
        m2_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    set_format(s, in);
    rt_strcpy(s->base.codec, sizeof(s->base.codec), in->mpeg1 ? "MPEG-1" : "MPEG-2");
    s->base.duration = s->track->duration;
    rt_log("mpeg2: %s, %s %dx%d%s, %.3f fps, %s, aspect %d:%d, %d kbit/s, %.3f s", demux_container(dmx),
           in->mpeg1 ? "MPEG-1" : "MPEG-2", in->width, in->height, in->chroma_format == 2 ? " 4:2:2" : "", s->base.fps,
           in->progressive_sequence ? "progressive" : "interlaced", in->sar_num, in->sar_den, in->bit_rate / 1000,
           (double)s->base.duration / HNS_PER_SEC);
    *out = &s->base;
    return MEDIA_OK;
}
