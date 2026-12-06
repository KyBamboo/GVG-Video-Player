// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_av1.c - native AV1 backend (MP4, Matroska/WebM and IVF files),
// decoded by the GPU where it can, in software by our port of dav1d
// (src/av1) otherwise.
//
// Our demuxers hand over temporal units. In software, each is wrapped as the
// decoder's input with its packet's timestamp; the decoder returns pictures
// with the timestamp of the unit that showed them, film grain applied. With
// frame threading it holds several units at once, so pictures come out a few
// units behind and the end of the file drains the rest. Pictures are copied
// out as NV12 or P010 (monochrome gets grey chroma, 4:2:2 and 4:4:4 are
// averaged down to 4:2:0); an 8-bit picture of even size is shown with its
// own luma plane instead, the output frame holding the picture.
//
// On the GPU (D3D11 video, DXVA's AV1 profile 0: 8- and 10-bit 4:2:0) the
// same decoder only parses (its GPU hooks, av1/api.h). For each frame it
// hands us the sequence and frame headers, its reference slots' headers and
// its tile groups; we fill DXVA's picture parameters and tile table from
// them, and the GPU does the rest, film grain included. We keep the surface
// in each of the 8 reference slots, and a temporal unit shows its last shown
// frame (a scalable stream's top spatial layer). The decoder is made for the
// sequence header's largest frame, and made again for a later sequence that
// is larger. Monochrome, 4:2:2, 4:4:4, 12 bits, --no-hwdec and GPUs without
// an AV1 decoder decode in software, and so does a stream whose first frame
// the GPU refuses.
//
// The dry run (gvg --compare --gpu-dry-run) takes the GPU path without a GPU:
// all of it but the submission, with a software decoder alongside that checks
// what each frame's reference slots hold and what each shown picture is (its
// order hint, type, size and time), and whose pictures it outputs.
#include "media.h"
#include "demux.h"
#include "vdec.h"
#include <errno.h> // EAGAIN and EPERM, for AV1_ERR()
#include <emmintrin.h>
#include <dxva.h>
#include "av1/api.h"

#define CPU_FRAMES 12 // the player's queue and the frames on screen
#define SURFACES 24   // 8 reference slots, the frame being decoded, the output queue and the player's
#define MAX_OUTPUT 8  // frames decoded but not yet read
#define MAX_RETIRED 4 // texture arrays of earlier decoders the player may still show

bool av1_gpu_dry_run; // gvg --compare --gpu-dry-run
bool av1_no_grain;    // gvg --compare --no-grain: pictures without their film grain
bool av1_all_layers;  // gvg --compare --all-layers: every spatial layer of a scalable stream
bool av1_yuv_planes;  // gvg --compare --yuv: 4:2:2 and 4:4:4 pictures' own planes too (VideoFrame.full)

// DXVA_ModeAV1_VLD_Profile0 (dxva.h declares it without defining it)
static const GUID av1_profile0 = { 0xb8be4ccb, 0xcf53, 0x46ba, { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } };

typedef struct CpuFrame {
    uint8_t *mem;   // interleaved chroma, after a copy of the luma if the frame has its own (luma)
    int pitch, rows;
    bool luma;
    Av1Picture pic; // else the picture whose luma plane it shows (or, for --yuv, whose 4:2:2 or 4:4:4
                    // planes it hands over too), held while the frame is out
} CpuFrame;

typedef struct OutFrame {
    int surface;
    int width, height, render_w, render_h;
    bool grain;
    int64_t pts, duration;
} OutFrame;

typedef struct SurfaceInfo { // the frame decoded into a surface, for the dry run's checks
    int order_hint, type, width, height;
} SurfaceInfo;

typedef struct Av1Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    int64_t frame_duration;
    int64_t seek_target; // frames ending before it aren't output
    Av1Context *dec;     // decoding in software, or parsing for the GPU
    Av1Data pending;     // software: input the decoder hasn't taken yet
    bool eof;            // the demuxer is done: the decoder drains
    SurfacePool cpu_pool;
    CpuFrame cpu[CPU_FRAMES];
    uint32_t frames, errors, grain;
    bool own_planes;     // a picture track's: every frame's own planes in VideoFrame.full

    // GPU decoding
    bool gpu_mode, dry;
    GpuDecoder gpu;
    SurfacePool pool;            // the decoder's surfaces
    intptr_t generation;         // counts decoders made, so frames of an earlier one aren't released into this one's pool
    ID3D11Texture2D *retired[MAX_RETIRED];
    int dec_width, dec_height, dec_depth;
    int slot[8];                 // the surface in each reference slot, -1 if none
    SurfaceInfo info[SURFACES];
    OutFrame shown;              // the frame the temporal unit being parsed shows
    OutFrame out[MAX_OUTPUT];
    int out_head, out_count;
    VideoFormat format;
    DXVA_PicParams_AV1 pp;
    DXVA_Tile_AV1 *tiles;
    int tiles_cap;
    uint8_t *bitstream;
    size_t bitstream_cap;
    bool gpu_worked;             // a frame has gone to the GPU
    bool gpu_refused;            // ... or the GPU refused one
    struct { // what the stream used, for the log
        uint32_t frames, keys, intra_only, switch_frames, hidden, shown_again, superres, scaled_refs, intrabc;
        uint32_t film_grain, segmented, qm, multi_tile_groups, failed;
        int max_tiles;
    } stats;

    // the dry run: a software decoder alongside, and its pictures not yet matched
    Av1Context *check;
    Av1Picture check_pics[MAX_OUTPUT];
    int check_head, check_count;
    uint32_t checked, dry_bad;
} Av1Source;

static ColorMatrix matrix_for(const Av1Source *s, const Av1SequenceHeader *seq, int height)
{
    int m = seq->mtrx != AV1_MC_UNKNOWN ? (int)seq->mtrx : s->track->colr_matrix;
    if (m == AV1_MC_BT709)
        return COLOR_BT709;
    if (m == AV1_MC_BT2020_NCL || m == AV1_MC_BT2020_CL)
        return COLOR_BT2020;
    if (m == AV1_MC_BT470BG || m == AV1_MC_BT601 || m == AV1_MC_SMPTE240)
        return COLOR_BT601;
    return height > 576 ? COLOR_BT709 : COLOR_BT601;
}

// The colour primaries and transfer: the sequence header's (H.273's codes), else the container's; the HDR peak the
// container gives (the metadata OBUs' come with each picture)
static void colour_for(const Av1Source *s, const Av1SequenceHeader *seq, VideoFormat *f)
{
    f->primaries = (uint8_t)(seq->pri != 2 ? (int)seq->pri : s->track->colr_primaries);
    f->transfer = (uint8_t)(seq->trc != 2 ? (int)seq->trc : s->track->colr_transfer);
    f->peak = s->track->hdr_peak;
}

// ---------------------------------------------------------------------------
// Software decoding

// n samples moved up into the top bits of 16 (P010)
static void shift_row(uint16_t *d, const uint16_t *s, int n, int shift)
{
    const __m128i sh = _mm_cvtsi32_si128(shift);
    int x = 0;
    for (; x + 8 <= n; x += 8)
        _mm_storeu_si128((__m128i *)(d + x), _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(s + x)), sh));
    for (; x < n; x++)
        d[x] = (uint16_t)(s[x] << shift);
}

// One row of 4:2:0 chroma interleaved as NV12 (bps 1) or P010 (bps 2)
static void interleave_row(uint8_t *d, const uint8_t *u, const uint8_t *v, int n, int bps, int shift)
{
    int x = 0;
    if (bps == 1) {
        for (; x + 16 <= n; x += 16) {
            const __m128i a = _mm_loadu_si128((const __m128i *)(u + x)), b = _mm_loadu_si128((const __m128i *)(v + x));
            _mm_storeu_si128((__m128i *)(d + 2 * x), _mm_unpacklo_epi8(a, b));
            _mm_storeu_si128((__m128i *)(d + 2 * x + 16), _mm_unpackhi_epi8(a, b));
        }
        for (; x < n; x++) {
            d[2 * x] = u[x];
            d[2 * x + 1] = v[x];
        }
        return;
    }
    const uint16_t *u16 = (const uint16_t *)u, *v16 = (const uint16_t *)v;
    uint16_t *d16 = (uint16_t *)d;
    const __m128i sh = _mm_cvtsi32_si128(shift);
    for (; x + 8 <= n; x += 8) {
        const __m128i a = _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(u16 + x)), sh);
        const __m128i b = _mm_sll_epi16(_mm_loadu_si128((const __m128i *)(v16 + x)), sh);
        _mm_storeu_si128((__m128i *)(d16 + 2 * x), _mm_unpacklo_epi16(a, b));
        _mm_storeu_si128((__m128i *)(d16 + 2 * x + 8), _mm_unpackhi_epi16(a, b));
    }
    for (; x < n; x++) {
        d16[2 * x] = (uint16_t)(u16[x] << shift);
        d16[2 * x + 1] = (uint16_t)(v16[x] << shift);
    }
}

// A picture as the player takes it: NV12 at 8 bits, P010 (samples in the top
// bits of 16) above. Chroma other than 4:2:0 is averaged down to it, and an
// odd last row or column is repeated to fill whole 2x2 blocks. An 8-bit
// picture of even size keeps its own luma plane, which is NV12's as it is:
// only the chroma is made here (see deliver).
static bool copy_out(CpuFrame *o, const Av1Picture *pic)
{
    int w = pic->p.w, h = pic->p.h, cw = (w + 1) >> 1, ch = (h + 1) >> 1;
    int bps = pic->p.bpc > 8 ? 2 : 1, shift = 16 - pic->p.bpc;
    int pitch = (cw * 2 * bps + 63) & ~63, rows = ch * 2;
    bool luma = bps > 1 || (w & 1) || (h & 1);
    if (o->pitch != pitch || o->rows != rows || o->luma != luma) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)ch * (luma ? 3 : 1));
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? rows : 0;
        o->luma = luma;
        if (!o->mem)
            return false;
    }
    for (int y = 0; y < (luma ? rows : 0); y++) {
        const uint8_t *src = (const uint8_t *)pic->data[0] + (ptrdiff_t)RT_MIN(y, h - 1) * pic->stride[0];
        uint8_t *dst = o->mem + (size_t)y * pitch;
        if (bps == 1) {
            memcpy(dst, src, (size_t)w);
            if (w & 1)
                dst[w] = dst[w - 1];
        } else {
            uint16_t *d16 = (uint16_t *)dst;
            shift_row(d16, (const uint16_t *)src, w, shift);
            if (w & 1)
                d16[w] = d16[w - 1];
        }
    }
    uint8_t *uv = o->mem + (luma ? (size_t)pitch * rows : 0);
    if (pic->p.layout == AV1_PIXEL_LAYOUT_I400) {
        for (int y = 0; y < ch; y++) {
            uint8_t *d = uv + (size_t)y * pitch;
            if (bps == 1)
                memset(d, 128, (size_t)cw * 2);
            else
                for (int x = 0; x < cw * 2; x++)
                    ((uint16_t *)d)[x] = 0x8000;
        }
        return true;
    }
    if (pic->p.layout == AV1_PIXEL_LAYOUT_I420) { // as it is, interleaved
        for (int y = 0; y < ch; y++)
            interleave_row(uv + (size_t)y * pitch, (const uint8_t *)pic->data[1] + (ptrdiff_t)y * pic->stride[1],
                           (const uint8_t *)pic->data[2] + (ptrdiff_t)y * pic->stride[1], cw, bps, shift);
        return true;
    }
    int ss_x = pic->p.layout != AV1_PIXEL_LAYOUT_I444, ss_y = pic->p.layout == AV1_PIXEL_LAYOUT_I420;
    int src_w = (w + ss_x) >> ss_x, src_h = (h + ss_y) >> ss_y;
    for (int y = 0; y < ch; y++) {
        int y0 = ss_y ? y : 2 * y, y1 = ss_y ? y : RT_MIN(2 * y + 1, src_h - 1);
        for (int p = 0; p < 2; p++) {
            const uint8_t *r0 = (const uint8_t *)pic->data[1 + p] + (ptrdiff_t)y0 * pic->stride[1];
            const uint8_t *r1 = (const uint8_t *)pic->data[1 + p] + (ptrdiff_t)y1 * pic->stride[1];
            for (int x = 0; x < cw; x++) {
                int x0 = ss_x ? x : 2 * x, x1 = ss_x ? x : RT_MIN(2 * x + 1, src_w - 1);
                if (bps == 1) {
                    int v = (r0[x0] + r0[x1] + r1[x0] + r1[x1] + 2) >> 2;
                    uv[(size_t)y * pitch + 2 * x + p] = (uint8_t)v;
                } else {
                    const uint16_t *a = (const uint16_t *)r0, *b = (const uint16_t *)r1;
                    int v = (a[x0] + a[x1] + b[x0] + b[x1] + 2) >> 2;
                    ((uint16_t *)(uv + (size_t)y * pitch))[2 * x + p] = (uint16_t)(v << shift);
                }
            }
        }
    }
    return true;
}

// A packet as a decoder's input; false if out of memory.
static bool wrap_packet(Av1Data *d, const DemuxPacket *pkt)
{
    uint8_t *p = av1_data_create(d, pkt->size);
    if (!p)
        return false;
    memcpy(p, pkt->data, pkt->size);
    d->m.timestamp = pkt->pts;
    d->m.duration = pkt->duration;
    return true;
}

// The next packet as the decoder's input; false at the end of the file.
static bool next_input(Av1Source *s)
{
    DemuxPacket pkt;
    return demux_read(s->dmx, &pkt) && wrap_packet(&s->pending, &pkt);
}

// A picture to show into the next free output frame. Where the frame shows
// the picture's own luma plane it takes the picture (leaving *pic empty) and
// holds it until the frame is released, which saves copying that plane; so
// it does where it hands over the picture's 4:2:2 or 4:4:4 planes as well
// (VideoFrame.full, for gvg --compare --yuv).
static MediaStatus deliver(Av1Source *s, Av1Picture *pic, VideoFrame *out)
{
    int64_t pts = pic->m.timestamp;
    if (pts != DEMUX_NO_PTS && pts + s->frame_duration <= s->seek_target)
        return MEDIA_NO_STREAM; // before the seek target: skip it
    int i = pool_acquire(&s->cpu_pool);
    if (i < 0) {
        rt_log("av1: no free output frame");
        return MEDIA_ERROR;
    }
    if (!copy_out(&s->cpu[i], pic)) {
        pool_unref(&s->cpu_pool, i);
        return MEDIA_ERROR;
    }
    CpuFrame *o = &s->cpu[i];
    VideoFormat *f = &out->format;
    memset(out, 0, sizeof(*out));
    f->pixfmt = pic->p.bpc > 8 ? PIXFMT_P010 : PIXFMT_NV12;
    f->width = (uint32_t)(pic->p.w + 1) & ~1u;
    f->height = (uint32_t)o->rows;
    f->crop_w = (uint32_t)pic->p.w;
    f->crop_h = (uint32_t)pic->p.h;
    f->par_num = f->par_den = 1;
    if (pic->frame_hdr && pic->frame_hdr->render_width && pic->frame_hdr->render_height) {
        // the size to show it at: a frame coded smaller (or larger) is stretched to it
        f->par_num = (uint32_t)pic->frame_hdr->render_width * (uint32_t)pic->p.h;
        f->par_den = (uint32_t)pic->frame_hdr->render_height * (uint32_t)pic->p.w;
    }
    f->matrix = matrix_for(s, pic->seq_hdr, pic->p.h);
    f->full_range = pic->seq_hdr->color_range || s->track->colr_full_range;
    colour_for(s, pic->seq_hdr, f);
    if (pic->content_light && pic->content_light->max_content_light_level) // (HDR metadata OBUs: MaxCLL, else the
        f->peak = pic->content_light->max_content_light_level;           // mastering display's peak, 24.8 cd/m2)
    else if (pic->mastering_display && pic->mastering_display->max_luminance >> 8)
        f->peak = (uint16_t)RT_MIN(pic->mastering_display->max_luminance >> 8, 10000u);
    f->rotation = s->track->rotation;
    out->pts = pts;
    out->duration = pic->m.duration > 0 ? pic->m.duration : s->frame_duration;
    out->plane[0] = o->luma ? o->mem : (const uint8_t *)pic->data[0];
    out->pitch[0] = o->luma ? o->pitch : (int32_t)pic->stride[0];
    out->plane[1] = o->mem + (o->luma ? (size_t)o->pitch * o->rows : 0);
    out->pitch[1] = o->pitch;
    // 4:2:2 and 4:4:4 for gvg --compare --yuv: the picture's own planes too (a picture track's: whatever its format)
    bool full = (av1_yuv_planes && (pic->p.layout == AV1_PIXEL_LAYOUT_I422 || pic->p.layout == AV1_PIXEL_LAYOUT_I444))
             || s->own_planes;
    if (full) {
        for (int c = 0; c < 3; c++) {
            out->full[c] = (const uint8_t *)pic->data[c];
            out->full_pitch[c] = (int32_t)pic->stride[c > 0];
        }
        out->full_bps = pic->p.bpc > 8 ? 2 : 1;
        out->full_chroma = pic->p.layout == AV1_PIXEL_LAYOUT_I400   ? 0
                         : pic->p.layout == AV1_PIXEL_LAYOUT_I420   ? 1
                         : pic->p.layout == AV1_PIXEL_LAYOUT_I422   ? 2 : 3;
        out->full_bits = (uint8_t)pic->p.bpc;
    }
    out->priv[0] = s;
    out->priv[1] = (void *)(intptr_t)i;
    out->priv[2] = 0; // a CPU frame
    s->frames++;
    s->grain += pic->frame_hdr && pic->frame_hdr->film_grain.present;
    if (!o->luma || full) { // the frame keeps the picture (moved, as av1_picture_move_ref does)
        o->pic = *pic;
        memset(pic, 0, sizeof(*pic));
    }
    return MEDIA_OK;
}

static MediaStatus sw_read(Av1Source *s, VideoFrame *out)
{
    for (;;) {
        if (!s->pending.sz && !s->eof && !next_input(s))
            s->eof = true;
        if (s->pending.sz) {
            int r = av1_send_data(s->dec, &s->pending);
            if (r < 0 && r != AV1_ERR(EAGAIN)) {
                if (s->errors++ < 5)
                    rt_log("av1: undecodable data at %.3f s (%d)", (double)s->pending.m.timestamp / HNS_PER_SEC, r);
                av1_data_unref(&s->pending);
            }
        }
        Av1Picture pic = { 0 };
        int r = av1_get_picture(s->dec, &pic);
        if (r == 0) {
            MediaStatus st = deliver(s, &pic, out);
            av1_picture_unref(&pic);
            if (st != MEDIA_NO_STREAM)
                return st;
            continue;
        }
        if (r != AV1_ERR(EAGAIN)) {
            if (s->errors++ < 5)
                rt_log("av1: decoding error (%d)", r);
            continue;
        }
        if (s->eof && !s->pending.sz)
            return MEDIA_EOF; // drained: getting a picture twice without input returns the frames in flight
    }
}

// ---------------------------------------------------------------------------
// GPU decoding

static bool gpu_capable(const Av1SequenceHeader *seq)
{
    return seq->profile == 0 && seq->layout == AV1_PIXEL_LAYOUT_I420 && seq->hbd <= 1;
}

// Forget the reference slots, the output queue and the frame being shown.
static void drop_gpu_state(Av1Source *s)
{
    for (int i = 0; i < 8; i++) {
        if (s->slot[i] >= 0)
            pool_unref(&s->pool, s->slot[i]);
        s->slot[i] = -1;
    }
    while (s->out_count) {
        pool_unref(&s->pool, s->out[s->out_head].surface);
        s->out_head = (s->out_head + 1) % MAX_OUTPUT;
        s->out_count--;
    }
    if (s->shown.surface >= 0)
        pool_unref(&s->pool, s->shown.surface);
    s->shown.surface = -1;
}

// A decoder for the sequence's largest frames. Frames of the previous one
// that the player still has keep its texture array (retired[]).
static bool create_decoder(Av1Source *s, const Av1SequenceHeader *seq, char *err, size_t errcap)
{
    drop_gpu_state(s);
    if (s->gpu.surfaces) {
        if (s->retired[MAX_RETIRED - 1])
            ID3D11Texture2D_Release(s->retired[MAX_RETIRED - 1]);
        memmove(s->retired + 1, s->retired, (MAX_RETIRED - 1) * sizeof(s->retired[0]));
        s->retired[0] = s->gpu.surfaces;
        ID3D11Texture2D_AddRef(s->retired[0]);
    }
    gpu_destroy(&s->gpu);
    s->pool.count = 0;
    s->generation++;
    if (!gpu_capable(seq)) {
        static const char *const layouts[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
        rt_snprintf(err, errcap, "AV1 profile %d (%d-bit %s) is not decoded on the GPU", seq->profile,
                    8 + 2 * seq->hbd, layouts[seq->layout]);
        return false;
    }
    int w = seq->max_width, h = seq->max_height, depth = 8 + 2 * seq->hbd;
    static const UINT raw[] = { 1 };
    if (!s->dry && !gpu_create(&s->gpu, depth > 8 ? "AV1 10-bit" : "AV1", &av1_profile0,
                               depth > 8 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, (UINT)(w + 15) & ~15u,
                               (UINT)(h + 15) & ~15u, raw, 1, SURFACES, NULL, err, errcap))
        return false;
    s->pool.count = SURFACES;
    for (int i = 0; i < SURFACES; i++)
        s->pool.refs[i] = 0;
    s->dec_width = w;
    s->dec_height = h;
    s->dec_depth = depth;
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = depth > 8 ? PIXFMT_P010 : PIXFMT_NV12;
    f->width = (uint32_t)(w + 15) & ~15u;
    f->height = (uint32_t)(h + 15) & ~15u;
    f->crop_w = (uint32_t)w;
    f->crop_h = (uint32_t)h;
    f->par_num = f->par_den = 1;
    f->matrix = matrix_for(s, seq, h);
    f->full_range = seq->color_range || s->track->colr_full_range;
    colour_for(s, seq, f);
    f->rotation = s->track->rotation;
    rt_log("av1: D3D11 decoder %dx%d, %d-bit%s", w, h, depth, s->dry ? " (dry run, no GPU)" : "");
    return true;
}

// The frame the temporal unit shows (holding a reference on its surface).
static void set_shown(Av1Source *s, int surface, const Av1FrameHeader *h)
{
    pool_ref(&s->pool, surface);
    if (s->shown.surface >= 0)
        pool_unref(&s->pool, s->shown.surface);
    s->shown.surface = surface;
    s->shown.width = h->width[1];
    s->shown.height = h->height;
    s->shown.render_w = h->render_width;
    s->shown.render_h = h->render_height;
    s->shown.grain = h->film_grain.present;
}

static int clip(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

// DXVA's picture parameters (the DXVA AV1 specification, which follows the
// AV1 specification's names) from the parser's headers. The decoder's names
// differ: width[1] is UpscaledWidth, frame_offset OrderHint, refidx
// ref_frame_idx, and some values are stored decoded (damping + 3, the film
// grain's coefficients - 128, its offsets - 256, restoration types in the
// syntax's order), so they are coded back here.
static void fill_pic_params(Av1Source *s, const Av1GpuFrame *f, int surface)
{
    const Av1SequenceHeader *seq = f->seq;
    const Av1FrameHeader *h = f->hdr;
    DXVA_PicParams_AV1 *pp = &s->pp;
    memset(pp, 0, sizeof(*pp));
    pp->width = (UINT)h->width[1];
    pp->height = (UINT)h->height;
    pp->max_width = (UINT)seq->max_width;
    pp->max_height = (UINT)seq->max_height;
    pp->CurrPicTextureIndex = (UCHAR)surface;
    pp->superres_denom = h->super_res.enabled ? h->super_res.width_scale_denominator : 8;
    pp->bitdepth = (UCHAR)(8 + 2 * seq->hbd);
    pp->seq_profile = seq->profile;

    // tile sizes in superblocks
    pp->tiles.cols = h->tiling.cols;
    pp->tiles.rows = h->tiling.rows;
    pp->tiles.context_update_id = h->tiling.update;
    for (int i = 0; i < h->tiling.cols; i++)
        pp->tiles.widths[i] = (USHORT)(h->tiling.col_start_sb[i + 1] - h->tiling.col_start_sb[i]);
    for (int i = 0; i < h->tiling.rows; i++)
        pp->tiles.heights[i] = (USHORT)(h->tiling.row_start_sb[i + 1] - h->tiling.row_start_sb[i]);

    pp->coding.use_128x128_superblock = seq->sb128;
    pp->coding.intra_edge_filter = seq->intra_edge_filter;
    pp->coding.interintra_compound = seq->inter_intra;
    pp->coding.masked_compound = seq->masked_compound;
    pp->coding.warped_motion = h->warp_motion;
    pp->coding.dual_filter = seq->dual_filter;
    pp->coding.jnt_comp = seq->jnt_comp;
    pp->coding.screen_content_tools = h->allow_screen_content_tools;
    pp->coding.integer_mv = h->force_integer_mv;
    pp->coding.cdef = seq->cdef;
    pp->coding.restoration = seq->restoration;
    pp->coding.film_grain = seq->film_grain_present;
    pp->coding.intrabc = h->allow_intrabc;
    pp->coding.high_precision_mv = h->hp;
    pp->coding.switchable_motion_mode = h->switchable_motion_mode;
    pp->coding.filter_intra = seq->filter_intra;
    pp->coding.disable_frame_end_update_cdf = !h->refresh_context;
    pp->coding.disable_cdf_update = h->disable_cdf_update;
    pp->coding.reference_mode = h->switchable_comp_refs; // reference_select
    pp->coding.skip_mode = h->skip_mode_enabled;           // skip_mode_present
    pp->coding.reduced_tx_set = h->reduced_txtp_set;
    pp->coding.superres = h->super_res.enabled;
    pp->coding.tx_mode = h->txfm_mode; // ONLY_4X4, TX_MODE_LARGEST, TX_MODE_SELECT
    pp->coding.use_ref_frame_mvs = h->use_ref_frame_mvs;
    pp->coding.enable_ref_frame_mvs = seq->ref_frame_mvs;
    pp->coding.reference_frame_update = 1; // frames shown again don't come here

    pp->format.frame_type = h->frame_type;
    pp->format.show_frame = h->show_frame;
    pp->format.showable_frame = h->showable_frame;
    pp->format.subsampling_x = seq->ss_hor;
    pp->format.subsampling_y = seq->ss_ver;
    pp->format.mono_chrome = seq->monochrome;

    pp->primary_ref_frame = h->primary_ref_frame;
    pp->order_hint = h->frame_offset;
    pp->order_hint_bits = seq->order_hint ? seq->order_hint_n_bits : 0;
    const bool inter = h->frame_type == AV1_FRAME_TYPE_INTER || h->frame_type == AV1_FRAME_TYPE_SWITCH;
    for (int i = 0; i < 7; i++) {
        DXVA_PicEntry_AV1 *e = &pp->frame_refs[i];
        const int slot = h->refidx[i];
        const Av1FrameHeader *r = inter && slot >= 0 && slot < 8 ? f->ref[slot] : NULL;
        if (r && s->slot[slot] >= 0) {
            e->width = (UINT)r->width[1];
            e->height = (UINT)r->height;
            e->Index = (UCHAR)slot; // into RefFrameMapTextureIndex
        } else {
            e->Index = 0xff;
        }
        const Av1WarpedMotionParams *gm = &h->gmv[i];
        e->wminvalid = f->gm_invalid[i];
        e->wmtype = gm->type; // IDENTITY, TRANSLATION, ROTZOOM, AFFINE
        for (int j = 0; j < 6; j++)
            e->wmmat[j] = gm->matrix[j];
    }
    for (int i = 0; i < 8; i++)
        pp->RefFrameMapTextureIndex[i] = s->slot[i] >= 0 ? (UCHAR)s->slot[i] : 0xff;

    pp->loop_filter.filter_level[0] = h->loopfilter.level_y[0];
    pp->loop_filter.filter_level[1] = h->loopfilter.level_y[1];
    pp->loop_filter.filter_level_u = h->loopfilter.level_u;
    pp->loop_filter.filter_level_v = h->loopfilter.level_v;
    pp->loop_filter.sharpness_level = h->loopfilter.sharpness;
    pp->loop_filter.mode_ref_delta_enabled = h->loopfilter.mode_ref_delta_enabled;
    pp->loop_filter.mode_ref_delta_update = h->loopfilter.mode_ref_delta_update;
    pp->loop_filter.delta_lf_multi = h->delta.lf.multi;
    pp->loop_filter.delta_lf_present = h->delta.lf.present;
    for (int i = 0; i < 8; i++)
        pp->loop_filter.ref_deltas[i] = h->loopfilter.mode_ref_deltas.ref_delta[i];
    for (int i = 0; i < 2; i++)
        pp->loop_filter.mode_deltas[i] = h->loopfilter.mode_ref_deltas.mode_delta[i];
    pp->loop_filter.delta_lf_res = h->delta.lf.res_log2;
    // FrameRestorationType: NONE, WIENER, SGRPROJ, SWITCHABLE (the decoder keeps lr_type's NONE, SWITCHABLE, WIENER, SGRPROJ)
    static const UCHAR lr_type[4] = { 0, 3, 1, 2 };
    bool restored = false;
    for (int p = 0; p < 3; p++) {
        pp->loop_filter.frame_restoration_type[p] = lr_type[h->restoration.type[p] & 3];
        restored |= h->restoration.type[p] != AV1_RESTORATION_NONE;
    }
    pp->loop_filter.log2_restoration_unit_size[0] = restored ? h->restoration.unit_size[0] : 8;
    pp->loop_filter.log2_restoration_unit_size[1] = restored ? h->restoration.unit_size[1] : 8;
    pp->loop_filter.log2_restoration_unit_size[2] = restored ? h->restoration.unit_size[1] : 8;

    pp->quantization.delta_q_present = h->delta.q.present;
    pp->quantization.delta_q_res = h->delta.q.res_log2;
    pp->quantization.base_qindex = h->quant.yac;
    pp->quantization.y_dc_delta_q = h->quant.ydc_delta;
    pp->quantization.u_dc_delta_q = h->quant.udc_delta;
    pp->quantization.v_dc_delta_q = h->quant.vdc_delta;
    pp->quantization.u_ac_delta_q = h->quant.uac_delta;
    pp->quantization.v_ac_delta_q = h->quant.vac_delta;
    pp->quantization.qm_y = h->quant.qm ? h->quant.qm_y : 0xff;
    pp->quantization.qm_u = h->quant.qm ? h->quant.qm_u : 0xff;
    pp->quantization.qm_v = h->quant.qm ? h->quant.qm_v : 0xff;

    pp->cdef.damping = h->cdef.damping >= 3 ? h->cdef.damping - 3 : 0; // cdef_damping_minus_3
    pp->cdef.bits = h->cdef.n_bits;
    for (int i = 0; i < 8; i++) { // the decoder keeps each strength's 6 bits: primary << 2 | secondary
        pp->cdef.y_strengths[i].primary = h->cdef.y_strength[i] >> 2;
        pp->cdef.y_strengths[i].secondary = h->cdef.y_strength[i] & 3;
        pp->cdef.uv_strengths[i].primary = h->cdef.uv_strength[i] >> 2;
        pp->cdef.uv_strengths[i].secondary = h->cdef.uv_strength[i] & 3;
    }

    pp->interp_filter = (UCHAR)h->subpel_filter_mode; // EIGHTTAP, SMOOTH, SHARP, BILINEAR, SWITCHABLE

    pp->segmentation.enabled = h->segmentation.enabled;
    pp->segmentation.update_map = h->segmentation.update_map;
    pp->segmentation.update_data = h->segmentation.update_data;
    pp->segmentation.temporal_update = h->segmentation.temporal;
    for (int i = 0; i < 8; i++) {
        const Av1SegmentationData *d = &h->segmentation.seg_data.d[i];
        pp->segmentation.feature_mask[i].mask = d->enabled;
        pp->segmentation.feature_data[i][0] = (SHORT)clip(d->delta_q, -255, 255);
        pp->segmentation.feature_data[i][1] = (SHORT)clip(d->delta_lf_y_v, -63, 63);
        pp->segmentation.feature_data[i][2] = (SHORT)clip(d->delta_lf_y_h, -63, 63);
        pp->segmentation.feature_data[i][3] = (SHORT)clip(d->delta_lf_u, -63, 63);
        pp->segmentation.feature_data[i][4] = (SHORT)clip(d->delta_lf_v, -63, 63);
        pp->segmentation.feature_data[i][5] = (SHORT)((d->enabled & (1 << 5)) ? d->ref : 0);
    }

    if (h->film_grain.present) {
        const Av1FilmGrainData *g = &h->film_grain.data;
        pp->film_grain.apply_grain = 1;
        pp->film_grain.scaling_shift_minus8 = g->scaling_shift - 8;
        pp->film_grain.chroma_scaling_from_luma = g->chroma_scaling_from_luma;
        pp->film_grain.ar_coeff_lag = g->ar_coeff_lag;
        pp->film_grain.ar_coeff_shift_minus6 = g->ar_coeff_shift - 6;
        pp->film_grain.grain_scale_shift = g->grain_scale_shift;
        pp->film_grain.overlap_flag = g->overlap_flag;
        pp->film_grain.clip_to_restricted_range = g->clip_to_restricted_range;
        pp->film_grain.matrix_coeff_is_identity = seq->mtrx == AV1_MC_IDENTITY;
        pp->film_grain.grain_seed = (USHORT)g->seed;
        pp->film_grain.num_y_points = (UCHAR)g->num_y_points;
        for (int i = 0; i < 14; i++) {
            pp->film_grain.scaling_points_y[i][0] = g->y_points[i][0];
            pp->film_grain.scaling_points_y[i][1] = g->y_points[i][1];
        }
        pp->film_grain.num_cb_points = (UCHAR)g->num_uv_points[0];
        pp->film_grain.num_cr_points = (UCHAR)g->num_uv_points[1];
        for (int i = 0; i < 10; i++) {
            pp->film_grain.scaling_points_cb[i][0] = g->uv_points[0][i][0];
            pp->film_grain.scaling_points_cb[i][1] = g->uv_points[0][i][1];
            pp->film_grain.scaling_points_cr[i][0] = g->uv_points[1][i][0];
            pp->film_grain.scaling_points_cr[i][1] = g->uv_points[1][i][1];
        }
        for (int i = 0; i < 24; i++) // as coded: plus 128
            pp->film_grain.ar_coeffs_y[i] = (UCHAR)(g->ar_coeffs_y[i] + 128);
        for (int i = 0; i < 25; i++) {
            pp->film_grain.ar_coeffs_cb[i] = (UCHAR)(g->ar_coeffs_uv[0][i] + 128);
            pp->film_grain.ar_coeffs_cr[i] = (UCHAR)(g->ar_coeffs_uv[1][i] + 128);
        }
        pp->film_grain.cb_mult = (UCHAR)(g->uv_mult[0] + 128);
        pp->film_grain.cb_luma_mult = (UCHAR)(g->uv_luma_mult[0] + 128);
        pp->film_grain.cr_mult = (UCHAR)(g->uv_mult[1] + 128);
        pp->film_grain.cr_luma_mult = (UCHAR)(g->uv_luma_mult[1] + 128);
        pp->film_grain.cb_offset = (SHORT)(g->uv_offset[0] + 256);
        pp->film_grain.cr_offset = (SHORT)(g->uv_offset[1] + 256);
    }
    // StatusReportFeedbackNumber stays 0: FFmpeg found that setting it breaks decoding on some NVIDIA drivers
}

// Each tile's data (after the size field before it) laid end to end in the
// bitstream buffer, and DXVA's tile table pointing into it; false if a tile
// group doesn't hold its tiles. *size is the data padded with at least 1 and
// up to 128 zero bytes to a multiple of 128.
static bool build_tiles(Av1Source *s, const Av1GpuFrame *f, UINT *size)
{
    const Av1FrameHeader *h = f->hdr;
    const int n = h->tiling.cols * h->tiling.rows, nb = h->tiling.n_bytes;
    if (n > s->tiles_cap) {
        rt_free(s->tiles);
        s->tiles_cap = 0;
        if (!(s->tiles = rt_alloc((size_t)n * sizeof(*s->tiles))))
            return false;
        s->tiles_cap = n;
    }
    size_t total = 0;
    for (int i = 0; i < f->n_tg; i++)
        total += f->tg[i].data.sz;
    if (total + 128 > s->bitstream_cap) {
        rt_free(s->bitstream);
        s->bitstream_cap = 0;
        size_t cap = total + 128 + (total >> 2);
        if (!(s->bitstream = rt_alloc(cap)))
            return false;
        s->bitstream_cap = cap;
    }
    size_t at = 0;
    for (int i = 0; i < f->n_tg; i++) {
        const uint8_t *p = f->tg[i].data.data;
        size_t left = f->tg[i].data.sz;
        for (int t = f->tg[i].start; t <= f->tg[i].end; t++) {
            size_t sz = left; // the group's last tile takes the rest
            if (t != f->tg[i].end) {
                if ((size_t)nb > left)
                    return false;
                sz = 0;
                for (int k = 0; k < nb; k++)
                    sz |= (size_t)p[k] << (8 * k);
                sz++;
                p += nb;
                left -= (size_t)nb;
                if (sz > left)
                    return false;
            }
            if (t >= n || !sz)
                return false;
            DXVA_Tile_AV1 *e = &s->tiles[t];
            memset(e, 0, sizeof(*e));
            e->DataOffset = (UINT)at;
            e->DataSize = (UINT)sz;
            e->row = (USHORT)(t / h->tiling.cols);
            e->column = (USHORT)(t % h->tiling.cols);
            e->anchor_frame = 0xff; // no large-scale tiles
            memcpy(s->bitstream + at, p, sz);
            at += sz;
            p += sz;
            left -= sz;
        }
    }
    size_t padded = (at + 128) & ~(size_t)127;
    memset(s->bitstream + at, 0, padded - at);
    *size = (UINT)padded;
    return true;
}

// A dry run's mismatch (the first few are logged)
static void dry_fail(Av1Source *s, const char *what)
{
    if (s->dry_bad++ < 10)
        rt_log("av1: dry run: %s", what);
}

// The dry run's checks of a frame: the slots hold what the parser says, and
// the tiles cover the frame's superblocks.
static void dry_check(Av1Source *s, const Av1GpuFrame *f)
{
    char msg[200];
    for (int i = 0; i < 8; i++) {
        const Av1FrameHeader *r = f->ref[i];
        if (!r)
            continue; // a slot the parser has forgotten (a new sequence) may still hold an old surface
        const SurfaceInfo *si = s->slot[i] >= 0 ? &s->info[s->slot[i]] : NULL;
        if (!si || si->order_hint != r->frame_offset || si->type != (int)r->frame_type || si->width != r->width[1]
            || si->height != r->height) {
            rt_snprintf(msg, sizeof(msg), "frame %u: slot %d holds surface %d (order hint %d), the parser's has %d",
                        s->stats.frames, i, s->slot[i], si ? si->order_hint : -1, r->frame_offset);
            dry_fail(s, msg);
        }
    }
    const Av1FrameHeader *h = f->hdr;
    const int mi = f->seq->sb128 ? 32 : 16, mi_cols = 2 * ((h->width[0] + 7) >> 3), mi_rows = 2 * ((h->height + 7) >> 3);
    int sw = 0, sh = 0;
    for (int i = 0; i < s->pp.tiles.cols; i++)
        sw += s->pp.tiles.widths[i];
    for (int i = 0; i < s->pp.tiles.rows; i++)
        sh += s->pp.tiles.heights[i];
    if (sw != (mi_cols + mi - 1) / mi || sh != (mi_rows + mi - 1) / mi) {
        rt_snprintf(msg, sizeof(msg), "frame %u: tiles of %dx%d superblocks for a %dx%d frame", s->stats.frames, sw, sh,
                    h->width[0], h->height);
        dry_fail(s, msg);
    }
}

// The parser's hook for each frame: decode it on the GPU.
static int gpu_frame(void *cookie, const Av1GpuFrame *f)
{
    Av1Source *s = cookie;
    const Av1SequenceHeader *seq = f->seq;
    const Av1FrameHeader *h = f->hdr;
    if (!s->pool.count || seq->max_width > s->dec_width || seq->max_height > s->dec_height
        || 8 + 2 * seq->hbd != s->dec_depth || !gpu_capable(seq)) {
        char err[160];
        if (!create_decoder(s, seq, err, sizeof(err))) {
            if (s->stats.failed++ < 5)
                rt_log("av1: %s", err);
            return AV1_ERR(EINVAL);
        }
    }
    UINT size;
    if (!build_tiles(s, f, &size)) {
        if (s->stats.failed++ < 5)
            rt_log("av1: frame %u: tile data that doesn't hold its tiles", s->stats.frames);
        return AV1_ERR(EINVAL);
    }
    int surface = pool_acquire(&s->pool);
    if (surface < 0)
        return AV1_ERR(ENOMEM);
    fill_pic_params(s, f, surface);
    if (s->dry) {
        dry_check(s, f);
    } else {
        GpuBuffer b[3] = {
            { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &s->pp, sizeof(s->pp) },
            { D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, s->bitstream, size },
            { D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, s->tiles,
              (UINT)(h->tiling.cols * h->tiling.rows) * (UINT)sizeof(DXVA_Tile_AV1) },
        };
        HRESULT hr = gpu_submit(&s->gpu, surface, b, 3);
        if (FAILED(hr)) {
            if (s->stats.failed++ < 5)
                rt_log("av1: frame %u: the GPU refused it (0x%08lx)", s->stats.frames, (unsigned long)hr);
            s->gpu_refused = true;
            pool_unref(&s->pool, surface);
            return AV1_ERR(EINVAL);
        }
    }
    s->gpu_worked = true;
    s->info[surface] = (SurfaceInfo){ h->frame_offset, (int)h->frame_type, h->width[1], h->height };

    // The new frame goes into the slots it refreshes, and out if shown.
    for (int i = 0; i < 8; i++) {
        if (!(h->refresh_frame_flags & (1 << i)))
            continue;
        if (s->slot[i] >= 0)
            pool_unref(&s->pool, s->slot[i]);
        pool_ref(&s->pool, surface);
        s->slot[i] = surface;
    }
    if (h->show_frame)
        set_shown(s, surface, h);
    pool_unref(&s->pool, surface);

    s->stats.frames++;
    s->stats.keys += h->frame_type == AV1_FRAME_TYPE_KEY;
    s->stats.intra_only += h->frame_type == AV1_FRAME_TYPE_INTRA;
    s->stats.switch_frames += h->frame_type == AV1_FRAME_TYPE_SWITCH;
    s->stats.hidden += !h->show_frame;
    s->stats.superres += h->super_res.enabled;
    s->stats.intrabc += h->allow_intrabc;
    s->stats.film_grain += h->film_grain.present;
    s->stats.segmented += h->segmentation.enabled;
    s->stats.qm += h->quant.qm;
    s->stats.multi_tile_groups += f->n_tg > 1;
    s->stats.max_tiles = RT_MAX(s->stats.max_tiles, h->tiling.cols * h->tiling.rows);
    for (int i = 0; i < 7; i++) {
        const DXVA_PicEntry_AV1 *e = &s->pp.frame_refs[i];
        if (e->Index != 0xff && (e->width != (UINT)h->width[1] || e->height != (UINT)h->height)) {
            s->stats.scaled_refs++;
            break;
        }
    }
    return 0;
}

// The parser's hook for a frame shown again (show_existing_frame).
static int gpu_show(void *cookie, int slot, const Av1FrameHeader *h)
{
    Av1Source *s = cookie;
    int surface = s->slot[slot];
    if (surface < 0)
        return AV1_ERR(EINVAL);
    if (s->dry && (s->info[surface].order_hint != h->frame_offset || s->info[surface].type != (int)h->frame_type)) {
        char msg[160];
        rt_snprintf(msg, sizeof(msg), "slot %d shown again holds order hint %d, the parser's has %d", slot,
                    s->info[surface].order_hint, h->frame_offset);
        dry_fail(s, msg);
    }
    set_shown(s, surface, h);
    s->stats.shown_again++;
    if (h->frame_type == AV1_FRAME_TYPE_KEY) // a key frame shown again refreshes every slot (7.21)
        for (int i = 0; i < 8; i++) {
            if (i == slot)
                continue;
            if (s->slot[i] >= 0)
                pool_unref(&s->pool, s->slot[i]);
            pool_ref(&s->pool, surface);
            s->slot[i] = surface;
        }
    return 0;
}

static bool open_decoder(Av1Source *s, Av1Context **dec, bool parse_only, int threads)
{
    Av1Settings set;
    av1_default_settings(&set);
    set.n_threads = threads;
    set.max_frame_delay = threads == 1 ? 1 : 0;
    set.all_layers = av1_all_layers; // a scalable stream shows its top layer
    set.apply_grain = !av1_no_grain;
    if (parse_only) {
        set.gpu.cookie = s;
        set.gpu.frame = gpu_frame;
        set.gpu.show = gpu_show;
    }
    return av1_open(dec, &set) >= 0;
}

// The dry run: the packet to the software decoder too (NULL at the end, to
// drain it), its pictures queued to be matched with ours.
static void dry_feed(Av1Source *s, const DemuxPacket *pkt)
{
    Av1Data d = { 0 };
    if (pkt && !wrap_packet(&d, pkt))
        return;
    for (;;) {
        if (d.sz) {
            int r = av1_send_data(s->check, &d);
            if (r < 0 && r != AV1_ERR(EAGAIN))
                av1_data_unref(&d);
        }
        Av1Picture pic = { 0 };
        int r = av1_get_picture(s->check, &pic);
        if (r == 0) {
            if (s->check_count == MAX_OUTPUT) {
                dry_fail(s, "the software decoder is far ahead");
                av1_picture_unref(&pic);
            } else {
                s->check_pics[(s->check_head + s->check_count++) % MAX_OUTPUT] = pic;
            }
            continue;
        }
        if (!d.sz)
            break;
    }
}

// The dry run's output: our frame checked against the software decoder's
// picture, which goes out in its place.
static MediaStatus dry_deliver(Av1Source *s, const OutFrame *o, VideoFrame *out)
{
    Av1Picture pic = s->check_pics[s->check_head];
    s->check_head = (s->check_head + 1) % MAX_OUTPUT;
    s->check_count--;
    const SurfaceInfo *si = &s->info[o->surface];
    if (!pic.frame_hdr || si->order_hint != pic.frame_hdr->frame_offset || si->type != (int)pic.frame_hdr->frame_type
        || o->width != pic.p.w || o->height != pic.p.h || o->pts != pic.m.timestamp) {
        char msg[200];
        rt_snprintf(msg, sizeof(msg), "picture %u: ours has order hint %d, %dx%d at %.3f s; the software decoder's %d, "
                    "%dx%d at %.3f s", s->checked, si->order_hint, o->width, o->height, (double)o->pts / HNS_PER_SEC,
                    pic.frame_hdr ? pic.frame_hdr->frame_offset : -1, pic.p.w, pic.p.h,
                    (double)pic.m.timestamp / HNS_PER_SEC);
        dry_fail(s, msg);
    }
    s->checked++;
    pool_unref(&s->pool, o->surface);
    MediaStatus st = deliver(s, &pic, out);
    av1_picture_unref(&pic);
    return st;
}

// Give up on the GPU (it refused the stream's first frame): decode in software from the start (or the seek target).
static bool to_software(Av1Source *s)
{
    rt_log("av1: the GPU refused the first frame; decoding in software");
    drop_gpu_state(s);
    av1_close(&s->dec);
    gpu_close(&s->gpu);
    s->pool.count = 0;
    s->gpu_mode = false;
    s->base.backend = "GVG AV1 (software)";
    s->base.hardware = false;
    s->eof = false;
    if (!open_decoder(s, &s->dec, false, media_decode_threads))
        return false;
    return demux_seek(s->dmx, s->seek_target != INT64_MIN ? s->seek_target : INT64_MIN / 4);
}

static MediaStatus gpu_read(Av1Source *s, VideoFrame *out)
{
    for (;;) {
        if (s->out_count && (!s->dry || s->check_count)) {
            OutFrame o = s->out[s->out_head];
            s->out_head = (s->out_head + 1) % MAX_OUTPUT;
            s->out_count--;
            if (o.pts != DEMUX_NO_PTS && o.pts + s->frame_duration <= s->seek_target) { // before the seek target
                pool_unref(&s->pool, o.surface);
                if (s->dry && s->check_count) {
                    av1_picture_unref(&s->check_pics[s->check_head]);
                    s->check_head = (s->check_head + 1) % MAX_OUTPUT;
                    s->check_count--;
                }
                continue;
            }
            if (s->dry) {
                MediaStatus st = dry_deliver(s, &o, out);
                if (st != MEDIA_NO_STREAM)
                    return st;
                continue;
            }
            out->pts = o.pts;
            out->duration = o.duration > 0 ? o.duration : s->frame_duration;
            out->format = s->format;
            out->format.crop_w = (uint32_t)o.width;
            out->format.crop_h = (uint32_t)o.height;
            if (o.render_w && o.render_h) { // the size to show it at
                out->format.par_num = (uint32_t)o.render_w * (uint32_t)o.height;
                out->format.par_den = (uint32_t)o.render_h * (uint32_t)o.width;
            }
            out->texture = s->gpu.surfaces;
            out->subresource = (UINT)o.surface;
            out->priv[0] = s;
            out->priv[1] = (void *)(intptr_t)o.surface;
            out->priv[2] = (void *)s->generation;
            s->frames++;
            s->grain += o.grain;
            return MEDIA_OK;
        }
        if (s->eof) {
            if (s->dry && (s->out_count || s->check_count)) {
                char msg[80];
                rt_snprintf(msg, sizeof(msg), "%d of our pictures and %d of the software decoder's unmatched at the end",
                            s->out_count, s->check_count);
                dry_fail(s, msg);
            }
            return MEDIA_EOF;
        }
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            if (s->dry)
                dry_feed(s, NULL);
            continue;
        }
        Av1Data d = { 0 };
        if (!wrap_packet(&d, &pkt))
            return MEDIA_ERROR;
        int r = av1_send_data(s->dec, &d); // parses the temporal unit, the hooks decoding its frames
        if (r < 0) {
            if (s->errors++ < 5)
                rt_log("av1: undecodable data at %.3f s (%d)", (double)pkt.pts / HNS_PER_SEC, r);
            av1_data_unref(&d);
        }
        if (s->gpu_refused && !s->gpu_worked) {
            if (!to_software(s))
                return MEDIA_ERROR;
            return sw_read(s, out);
        }
        if (s->shown.surface >= 0) { // the queue takes over its reference
            s->shown.pts = pkt.pts;
            s->shown.duration = pkt.duration;
            if (s->out_count == MAX_OUTPUT)
                pool_unref(&s->pool, s->shown.surface);
            else
                s->out[(s->out_head + s->out_count++) % MAX_OUTPUT] = s->shown;
            s->shown.surface = -1;
        }
        if (s->dry)
            dry_feed(s, &pkt);
    }
}

// ---------------------------------------------------------------------------
// VideoSource

static MediaStatus a1_read(VideoSource *vs, VideoFrame *out)
{
    Av1Source *s = (Av1Source *)vs;
    memset(out, 0, sizeof(*out));
    return s->gpu_mode ? gpu_read(s, out) : sw_read(s, out);
}

static void a1_release(VideoSource *vs, VideoFrame *f)
{
    Av1Source *s = (Av1Source *)vs;
    if (f->priv[0]) {
        int i = (int)(intptr_t)f->priv[1];
        intptr_t gen = (intptr_t)f->priv[2];
        if (!gen) {
            av1_picture_unref(&s->cpu[i].pic); // the picture it showed the luma of, if any (before the frame is free)
            pool_unref(&s->cpu_pool, i);
        } else if (gen == s->generation && s->pool.count)
            pool_unref(&s->pool, i); // (a surface of an earlier decoder has nothing to release into)
    }
    memset(f, 0, sizeof(*f));
}

static void drop_check(Av1Source *s)
{
    while (s->check_count) {
        av1_picture_unref(&s->check_pics[s->check_head]);
        s->check_head = (s->check_head + 1) % MAX_OUTPUT;
        s->check_count--;
    }
}

static bool a1_seek(VideoSource *vs, int64_t pts)
{
    Av1Source *s = (Av1Source *)vs;
    av1_data_unref(&s->pending);
    av1_flush(s->dec);
    if (s->gpu_mode)
        drop_gpu_state(s);
    if (s->check) {
        av1_flush(s->check);
        drop_check(s);
    }
    s->eof = false;
    s->seek_target = pts;
    return demux_seek(s->dmx, pts);
}

static void a1_close(VideoSource *vs)
{
    Av1Source *s = (Av1Source *)vs;
    if (!s)
        return;
    rt_log("av1: %u frames shown (%u with film grain), %u errors", s->frames, s->grain, s->errors);
    if (s->stats.frames || s->stats.failed)
        rt_log("av1: GPU: %u frames (%u key, %u intra-only, %u switch, %u hidden, %u shown again), %u failed, "
               "superres %u, scaled references %u, intra block copy %u, film grain %u, segmentation %u, "
               "quantizer matrices %u, several tile groups %u, tiles up to %d",
               s->stats.frames, s->stats.keys, s->stats.intra_only, s->stats.switch_frames, s->stats.hidden,
               s->stats.shown_again, s->stats.failed, s->stats.superres, s->stats.scaled_refs, s->stats.intrabc,
               s->stats.film_grain, s->stats.segmented, s->stats.qm, s->stats.multi_tile_groups, s->stats.max_tiles);
    if (s->dry)
        rt_log("av1: dry run: %u pictures checked, %u mismatches", s->checked, s->dry_bad);
    av1_data_unref(&s->pending);
    if (s->gpu_mode)
        drop_gpu_state(s);
    drop_check(s);
    if (s->dec)
        av1_close(&s->dec);
    if (s->check)
        av1_close(&s->check);
    gpu_close(&s->gpu);
    for (int i = 0; i < MAX_RETIRED; i++)
        SAFE_RELEASE(s->retired[i]);
    pool_close(&s->pool);
    pool_close(&s->cpu_pool);
    demux_close(s->dmx);
    for (int i = 0; i < CPU_FRAMES; i++) {
        av1_picture_unref(&s->cpu[i].pic); // (pictures outlive their decoder)
        rt_free(s->cpu[i].mem);
    }
    rt_free(s->tiles);
    rt_free(s->bitstream);
    rt_free(s);
}

static const VideoSourceVtbl av1_vtbl = { a1_read, a1_release, a1_seek, a1_close };

// The stream's sequence header: from the track's av1C (its configOBUs) or
// one of the first packets.
static bool find_sequence_header(Av1Source *s, Av1SequenceHeader *seq)
{
    const DemuxTrack *t = s->track;
    if (t->config && t->config_size > 4 && !av1_parse_sequence_header(seq, t->config + 4, t->config_size - 4))
        return true;
    DemuxPacket pkt;
    bool found = false;
    for (int i = 0; i < 16 && !found && demux_read(s->dmx, &pkt); i++)
        found = pkt.size && !av1_parse_sequence_header(seq, pkt.data, pkt.size);
    demux_seek(s->dmx, INT64_MIN / 4);
    return found;
}

// AV1 in MP4, Matroska/WebM or IVF: on the GPU where it can, in software
// otherwise. Anything else returns MEDIA_UNSUPPORTED so the next backend can
// try.
static MediaStatus open_av1(const wchar_t *path, DemuxKind kind, int index, ID3D11Device *device, bool allow_hw,
                            bool own_planes, VideoSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    char why[160];
    Demux *dmx;
    if (!demux_open_track(&dmx, path, kind, index, why, sizeof(why)))
        return MEDIA_UNSUPPORTED;
    if (demux_track(dmx)->codec != DEMUX_AV1) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Av1Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &av1_vtbl;
    s->base.backend = "GVG AV1 (software)";
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "AV1");
    s->dmx = dmx;
    s->track = demux_track(dmx);
    s->own_planes = own_planes;
    s->seek_target = INT64_MIN;
    for (int i = 0; i < 8; i++)
        s->slot[i] = -1;
    s->shown.surface = -1;
    pool_init(&s->pool);
    pool_init(&s->cpu_pool);
    s->cpu_pool.count = CPU_FRAMES;

    Av1SequenceHeader seq;
    if (!find_sequence_header(s, &seq)) {
        rt_strcpy(err, errcap, "AV1 stream without a sequence header");
        a1_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    // The GPU where it has a decoder for the stream; the dry run goes that way without one.
    s->dry = av1_gpu_dry_run && !own_planes;
    if (s->dry || (device && allow_hw)) {
        char why_not[160] = "No GPU video decoding";
        if ((s->dry || gpu_open(&s->gpu, device)) && create_decoder(s, &seq, why_not, sizeof(why_not)))
            s->gpu_mode = true;
        else
            rt_log("av1: %s; decoding in software", why_not);
    }
    if (s->gpu_mode) {
        s->base.backend = s->dry ? "GVG AV1 (dry run)" : "GVG AV1 (D3D11)";
        s->base.hardware = !s->dry;
        if (!open_decoder(s, &s->dec, true, 1) || (s->dry && !open_decoder(s, &s->check, false, 1))) {
            a1_close(&s->base);
            return MEDIA_ERROR;
        }
    } else {
        s->dry = false;
        gpu_close(&s->gpu);
        if (!open_decoder(s, &s->dec, false, media_decode_threads)) {
            a1_close(&s->base);
            return MEDIA_ERROR;
        }
    }

    const DemuxTrack *t = s->track;
    int w = t->width ? t->width : seq.max_width, h = t->height ? t->height : seq.max_height;
    s->base.duration = t->duration;
    s->frame_duration = t->frame_duration > 0 ? t->frame_duration : HNS_PER_SEC / 30;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_duration;
    bool sideways = t->rotation == 90 || t->rotation == 270;
    s->base.display_width = (uint32_t)(sideways ? h : w);
    s->base.display_height = (uint32_t)(sideways ? w : h);
    static const char *const layouts[] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
    rt_log("av1: %s, %dx%d, profile %d, %d-bit %s, %.3f s, %.2f fps, film grain %s, %s", demux_container(dmx), w, h,
           seq.profile, seq.hbd ? 8 + 2 * seq.hbd : 8, layouts[seq.layout], (double)t->duration / HNS_PER_SEC,
           s->base.fps, seq.film_grain_present ? "yes" : "no", s->gpu_mode ? (s->dry ? "dry run" : "GPU") : "software");
    *out = &s->base;
    return MEDIA_OK;
}

MediaStatus av1_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap)
{
    return open_av1(path, DEMUX_VIDEO, -1, device, allow_hw, false, out, err, errcap);
}

MediaStatus av1_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                   size_t errcap)
{
    return open_av1(path, kind, index, NULL, false, true, out, err, errcap);
}
