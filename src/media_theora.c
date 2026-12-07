// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_theora.c - Theora video in Ogg (.ogv), around our Ogg reader (ogg.c) and Theora decoder (theora.c), as the
// Theora specification's appendix A maps one into the other.
//
// Every data packet is one frame; a 0-byte packet repeats the one before, so nothing is output for it (the frame
// before stays up longer, as with Windows' Theora decoder). A page's granule position places the
// last packet ending on it: the frame number of the latest key frame in its upper bits, frames since then in the
// lower KFGSHIFT bits, their sum counting the frames decoded once it is (streams of VREV 0 number the frame instead,
// one less). Packets are held until such a page and numbered back from it. A seek bisects on the pages' positions
// for the target frame, takes the key frame its position names, and starts reading just before that.
//
// Frames come out as NV12, the whole coded frame turned the right way up (Theora stores the bottom row first) with
// the picture region as the crop; 4:2:2 and 4:4:4 chroma averaged down to 4:2:0 (the decoder's own planes in
// VideoFrame.full, for gvg --compare --yuv). Both colour spaces Theora names
// (Rec. 470M and 470BG) are BT.601's YCbCr at video range.
//
// Chained files (streams one after another, appendix A's "chaining") play link after link: each link's Theora
// stream gets its own headers (its size and rate may differ), its frames' times follow on from the links before,
// and a seek picks the link before bisecting in it.
#include "media.h"
#include "ogg.h"
#include "theora.h"
#include "vdec.h"

#define OUT_FRAMES 10  // the player's queue and the frame being shown
#define QUEUE_MAX 1024 // packets waiting for a page that places them

typedef struct OutFrame {
    uint8_t *mem; // luma, then interleaved chroma; for 4:2:2 and 4:4:4 then the decoder's own Cb and Cr planes
    size_t cap;
} OutFrame;

typedef struct LinkInfo {
    bool video;     // it has a Theora stream
    int64_t t0;     // where it starts, 100 ns, after the links before
    int64_t length; // 100 ns
} LinkInfo;

typedef struct Queued {
    size_t off, size;
    int64_t index; // the frame it is
} Queued;

typedef struct TheoraSource {
    VideoSource base;
    OggReader r;
    OggLink *links;
    LinkInfo *li;
    int nlinks, link; // the links, and the one being read
    TheoraDecoder *dec;
    TheoraInfo info;
    SurfacePool pool;
    OutFrame out[OUT_FRAMES];
    VideoFormat format;
    int pitch, rows;
    uint8_t *qbuf;
    size_t qlen, qcap;
    Queued q[QUEUE_MAX];
    int qcount, qnext;
    int64_t pos; // the frame the next packet read is
    bool pos_known;
    int64_t skip_until; // frames before this aren't output (after a seek)
    int64_t total;      // frames in the stream, -1 if unknown
    bool eof, decoded_any;
    uint32_t resyncs, undecodable;
} TheoraSource;

// The frame a page's granule position places: the last packet ending on the page
static int64_t granule_frame(const TheoraSource *s, int64_t g)
{
    int64_t kf = g >> s->info.kfgshift, off = g & (((int64_t)1 << s->info.kfgshift) - 1);
    return kf + off - (s->info.vrev >= 1 ? 1 : 0);
}

// The key frame a granule position names
static int64_t granule_keyframe(const TheoraSource *s, int64_t g)
{
    return (g >> s->info.kfgshift) - (s->info.vrev >= 1 ? 1 : 0);
}

static int64_t frame_pts(const TheoraSource *s, int64_t index)
{
    return rt_muldiv64(index, (int64_t)s->info.frd * HNS_PER_SEC, s->info.frn);
}

static bool next_link(TheoraSource *s);

static bool queue(TheoraSource *s, const uint8_t *data, size_t size)
{
    if (s->qlen + size > s->qcap) {
        size_t cap = (s->qlen + size) * 2 + 4096;
        uint8_t *bigger = rt_realloc(s->qbuf, cap);
        if (!bigger)
            return false;
        s->qbuf = bigger;
        s->qcap = cap;
    }
    if (size)
        memcpy(s->qbuf + s->qlen, data, size);
    s->q[s->qcount++] = (Queued){ s->qlen, size, -1 };
    s->qlen += size;
    return true;
}

// Packets up to the end of the next page that places one, numbered. False at the end of the stream.
static bool fill_queue(TheoraSource *s)
{
    s->qcount = s->qnext = 0;
    s->qlen = 0;
    for (;;) {
        const uint8_t *data;
        size_t size;
        int64_t granule;
        bool disc;
        if (!ogg_next_packet(&s->r, &data, &size, &granule, &disc)) {
            if (!s->qcount)
                return false;
            break; // (the last packets, numbered on from what came before if anything did)
        }
        if (disc) {
            s->resyncs++;
            theora_reset(s->dec); // (frames predicted across the gap would be wrong: wait for a key frame)
            if (s->qcount) // (packets before the gap that can't be placed: dropped)
                s->qcount = 0, s->qlen = 0;
        }
        if (size && data[0] & 0x80)
            continue; // a header (reading again from the start)
        if (s->qcount == QUEUE_MAX) {
            if (!s->pos_known)
                s->qcount = 0, s->qlen = 0; // (no page places them: dropped)
            else
                break;
        }
        if (!queue(s, data, size))
            return false;
        if (granule != -1) {
            int64_t last = granule_frame(s, granule);
            for (int i = 0; i < s->qcount; i++)
                s->q[i].index = last - (s->qcount - 1 - i);
            s->pos = last + 1;
            s->pos_known = true;
            return true;
        }
    }
    if (!s->pos_known)
        return s->qcount = 0, false;
    for (int i = 0; i < s->qcount; i++)
        s->q[i].index = s->pos++;
    return true;
}

// The decoded frame into an output frame: the right way up, chroma made 4:2:0
static void put_nv12(const TheoraSource *s, const TheoraImage *im, uint8_t *mem)
{
    int pitch = s->pitch, w = im->width[0], h = im->height[0];
    for (int y = 0; y < h; y++)
        memcpy(mem + (size_t)y * (size_t)pitch, im->plane[0] + (ptrdiff_t)(h - 1 - y) * im->stride[0], (size_t)w);
    uint8_t *uv = mem + (size_t)pitch * (size_t)s->rows;
    int cw = im->width[1], ch = im->height[1];
    const uint8_t *cb = im->plane[1], *cr = im->plane[2];
    int cs = im->stride[1];
    if (s->info.pf) { // the planes themselves, the right way up
        uint8_t *full = uv + (size_t)pitch * (size_t)(s->rows / 2);
        for (int c = 0; c < 2; c++)
            for (int y = 0; y < ch; y++)
                memcpy(full + ((size_t)c * (size_t)ch + (size_t)y) * (size_t)cw,
                       (c ? cr : cb) + (ptrdiff_t)(ch - 1 - y) * cs, (size_t)cw);
    }
    for (int y = 0; y < h / 2; y++) {
        uint8_t *o = uv + (size_t)y * (size_t)pitch;
        if (s->info.pf == 0) {
            const uint8_t *b = cb + (ptrdiff_t)(ch - 1 - y) * cs, *r = cr + (ptrdiff_t)(ch - 1 - y) * cs;
            for (int x = 0; x < cw; x++) {
                o[2 * x] = b[x];
                o[2 * x + 1] = r[x];
            }
        } else { // the two rows (4:2:2), or 2 x 2 samples (4:4:4), over each 4:2:0 sample
            const uint8_t *b0 = cb + (ptrdiff_t)(ch - 1 - 2 * y) * cs, *b1 = b0 - cs;
            const uint8_t *r0 = cr + (ptrdiff_t)(ch - 1 - 2 * y) * cs, *r1 = r0 - cs;
            if (s->info.pf == 2) {
                for (int x = 0; x < cw; x++) {
                    o[2 * x] = (uint8_t)((b0[x] + b1[x] + 1) >> 1);
                    o[2 * x + 1] = (uint8_t)((r0[x] + r1[x] + 1) >> 1);
                }
            } else {
                for (int x = 0; x < cw / 2; x++) {
                    o[2 * x] = (uint8_t)((b0[2 * x] + b0[2 * x + 1] + b1[2 * x] + b1[2 * x + 1] + 2) >> 2);
                    o[2 * x + 1] = (uint8_t)((r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1] + 2) >> 2);
                }
            }
        }
    }
}

static MediaStatus v_read(VideoSource *vs, VideoFrame *out)
{
    TheoraSource *s = (TheoraSource *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        if (s->eof)
            return MEDIA_EOF;
        if (s->qnext == s->qcount && !fill_queue(s)) {
            if (!next_link(s))
                s->eof = true;
            continue;
        }
        const Queued *q = &s->q[s->qnext++];
        if (!q->size)
            continue; // (the previous frame again)
        TheoraImage im;
        if (!theora_decode(s->dec, s->qbuf + q->off, q->size, &im)) {
            if (theora_is_intra(s->qbuf + q->off, q->size) && s->undecodable++ < 5)
                rt_log("theora: a key frame we can't decode at frame %lld", (long long)q->index);
            continue; // (an inter frame with no key frame before it: skipped)
        }
        s->decoded_any = true;
        if (q->index < s->skip_until)
            continue;
        int k = pool_acquire(&s->pool);
        if (k < 0) {
            rt_log("theora: no free output frame");
            return MEDIA_ERROR;
        }
        size_t need = (size_t)s->pitch * (size_t)s->rows * 3 / 2 +
                      (s->info.pf ? 2 * (size_t)s->pitch * (size_t)s->rows / (s->info.pf == 2 ? 2 : 1) : 0);
        if (s->out[k].cap < need) { // (a link with larger pictures)
            rt_free(s->out[k].mem);
            s->out[k].mem = rt_alloc(need);
            s->out[k].cap = s->out[k].mem ? need : 0;
            if (!s->out[k].mem) {
                pool_unref(&s->pool, k);
                return MEDIA_ERROR;
            }
        }
        put_nv12(s, &im, s->out[k].mem);
        out->format = s->format;
        out->pts = s->li[s->link].t0 + frame_pts(s, q->index);
        out->duration = frame_pts(s, q->index + 1) - frame_pts(s, q->index);
        out->plane[0] = s->out[k].mem;
        out->pitch[0] = s->pitch;
        out->plane[1] = s->out[k].mem + (size_t)s->pitch * (size_t)s->rows;
        out->pitch[1] = s->pitch;
        if (s->info.pf) {
            int cw = im.width[1], ch = im.height[1];
            const uint8_t *full = out->plane[1] + (size_t)s->pitch * (size_t)(s->rows / 2);
            out->full[0] = out->plane[0];
            out->full_pitch[0] = s->pitch;
            for (int c = 0; c < 2; c++) {
                out->full[1 + c] = full + (size_t)c * (size_t)cw * (size_t)ch;
                out->full_pitch[1 + c] = cw;
            }
            out->full_bps = 1;
            out->full_chroma = (uint8_t)(s->info.pf == 2 ? 2 : 3);
            out->full_bits = 8;
        }
        out->priv[0] = s;
        out->priv[1] = (void *)(intptr_t)k;
        return MEDIA_OK;
    }
}

static void v_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((TheoraSource *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

// The last page (offset) whose last frame ending on it comes before `frame`; the header pages qualify for any frame
// after the first
static bool page_before(TheoraSource *s, int64_t frame, uint64_t *page)
{
    uint64_t lo = s->links[s->link].start, hi = s->links[s->link].end, off;
    int64_t g;
    while (hi - lo > 65536) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (ogg_seek_page(&s->r, mid, &g, &off) && granule_frame(s, g) < frame && off > lo)
            lo = off;
        else
            hi = mid;
    }
    if (!ogg_seek_page(&s->r, lo, &g, &off) || granule_frame(s, g) >= frame)
        return false;
    for (;;) {
        uint64_t next_off;
        int64_t next_g;
        if (!ogg_seek_page(&s->r, off + 1, &next_g, &next_off) || granule_frame(s, next_g) >= frame)
            break;
        off = next_off;
    }
    *page = off;
    return true;
}

static bool link_setup(TheoraSource *s, int k, char *why, size_t cap);

static bool v_seek(VideoSource *vs, int64_t pts)
{
    TheoraSource *s = (TheoraSource *)vs;
    int lk = -1; // the link the time falls in
    for (int i = 0; i < s->nlinks; i++)
        if (s->li[i].video && (lk < 0 || s->li[i].t0 <= pts))
            lk = i;
    if (lk < 0)
        return false;
    if (lk != s->link) {
        char why[160];
        if (!link_setup(s, lk, why, sizeof(why)))
            return false;
    }
    pts -= s->li[lk].t0;
    int64_t target = rt_muldiv64(pts < 0 ? 0 : pts, s->info.frn, (int64_t)s->info.frd * HNS_PER_SEC);
    if (s->total >= 0 && target >= s->total)
        target = s->total - 1;
    // the key frame before the target: named by the last page ending at or before it
    uint64_t page, kf_page;
    int64_t g, keyframe = 0;
    if (target > 0 && page_before(s, target + 1, &page) && ogg_seek_page(&s->r, page, &g, &page))
        keyframe = RT_MAX(granule_keyframe(s, g), 0);
    if (keyframe > 0 && page_before(s, keyframe, &kf_page)) {
        if (!ogg_seek_page(&s->r, kf_page, &g, &kf_page))
            return false;
    } else if (!ogg_seek_page(&s->r, s->links[lk].start, &g, &kf_page)) { // from the link's start (its headers skipped)
        return false;
    }
    theora_reset(s->dec);
    s->qcount = s->qnext = 0;
    s->pos_known = false;
    s->skip_until = target;
    s->eof = false;
    return true;
}

static void v_close(VideoSource *vs)
{
    TheoraSource *s = (TheoraSource *)vs;
    if (!s)
        return;
    if (s->resyncs || s->undecodable)
        rt_log("theora: %u resyncs, %u undecodable key frames", s->resyncs, s->undecodable);
    theora_destroy(s->dec);
    ogg_close(&s->r);
    rt_free(s->links);
    rt_free(s->li);
    rt_free(s->qbuf);
    for (int i = 0; i < OUT_FRAMES; i++)
        rt_free(s->out[i].mem);
    pool_close(&s->pool);
    rt_free(s);
}

static const VideoSourceVtbl theora_vtbl = { v_read, v_release, v_seek, v_close };

// Link k's Theora stream ready to play from its start: a decoder from its headers, its frame count, the format of
// its frames. False if it has none, or one we can't decode (why says).
static bool link_setup(TheoraSource *s, int k, char *why, size_t cap)
{
    why[0] = 0;
    if (!ogg_select_link(&s->r, &s->links[k], "\x80theora", 7))
        return false;
    theora_destroy(s->dec);
    s->dec = theora_create();
    if (!s->dec) {
        rt_strcpy(why, cap, "out of memory");
        return false;
    }
    int st = 0;
    while (st == 0) { // the three headers
        const uint8_t *data;
        size_t size;
        int64_t granule;
        bool disc;
        if (!ogg_next_packet(&s->r, &data, &size, &granule, &disc)) {
            rt_strcpy(why, cap, "the Theora headers are cut short");
            return false;
        }
        st = theora_header(s->dec, data, size, why, cap);
    }
    if (st < 0)
        return false;
    s->link = k;
    s->info = *theora_info(s->dec);
    const TheoraInfo *in = &s->info;
    uint32_t fw = (uint32_t)in->fmbw * 16, fh = (uint32_t)in->fmbh * 16;
    s->pitch = (int)((fw + 63) & ~63u);
    s->rows = (int)fh;
    int64_t last = ogg_last_granule(&s->r);
    s->total = last > 0 ? granule_frame(s, last) + 1 : -1;
    // reading starts after the headers: the first frame is frame 0 until a page says otherwise
    s->pos = 0;
    s->pos_known = true;
    s->qcount = s->qnext = 0;
    s->skip_until = INT64_MIN;
    s->eof = false;
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = PIXFMT_NV12;
    f->width = (uint32_t)s->pitch;
    f->height = fh;
    f->crop_x = in->picx;
    f->crop_y = fh - in->picy - in->pich; // (the offset is from the bottom)
    f->crop_w = in->picw;
    f->crop_h = in->pich;
    f->par_num = in->parn && in->pard ? in->parn : 1;
    f->par_den = in->parn && in->pard ? in->pard : 1;
    f->matrix = COLOR_BT601;
    f->full_range = false;
    // (Rec. 470M's primaries are 1953's NTSC ones, which files marked so seldom hold: shown as SMPTE 170M's)
    f->primaries = in->cs == 1 ? 6 : in->cs == 2 ? 5 : 2;
    f->transfer = in->cs ? 6 : 2;
    return true;
}

static bool next_link(TheoraSource *s)
{
    for (int k = s->link + 1; k < s->nlinks; k++) {
        char why[160];
        if (s->li[k].video && link_setup(s, k, why, sizeof(why))) {
            rt_log("theora: link %d of %d at %.3f s, %ux%u", k + 1, s->nlinks, (double)s->li[k].t0 / HNS_PER_SEC,
                   s->info.picw, s->info.pich);
            return true;
        }
    }
    return false;
}

MediaStatus theora_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                              size_t errcap)
{
    (void)device;
    (void)allow_hw;
    *out = NULL;
    TheoraSource *s = rt_alloc(sizeof(*s));
    if (!s)
        return MEDIA_ERROR;
    if (!ogg_open(&s->r, path)) {
        rt_free(s);
        return MEDIA_UNSUPPORTED;
    }
    s->links = rt_alloc(sizeof(OggLink) * OGG_MAX_LINKS);
    s->li = rt_alloc(sizeof(LinkInfo) * OGG_MAX_LINKS);
    s->base.vt = &theora_vtbl;
    s->base.backend = "GVG Theora (software)";
    pool_init(&s->pool);
    s->pool.count = OUT_FRAMES;
    if (!s->links || !s->li) {
        v_close(&s->base);
        return MEDIA_ERROR;
    }
    s->nlinks = ogg_find_links(&s->r, s->links, OGG_MAX_LINKS);
    // each link once, to measure it; then the first with Theora, to play
    char why[160] = "", first_why[160] = "";
    int first = -1;
    bool any = false;
    int64_t t = 0;
    for (int k = 0; k < s->nlinks; k++) {
        s->li[k].t0 = t;
        bool has = false;
        for (int i = 0; i < s->links[k].streams; i++)
            has |= !memcmp(s->links[k].head[i], "\x80theora", 7);
        any |= has;
        if (!link_setup(s, k, why, sizeof(why))) {
            if (has && !first_why[0])
                rt_strcpy(first_why, sizeof(first_why), why);
            continue;
        }
        s->li[k].video = true;
        s->li[k].length = s->total > 0 ? frame_pts(s, s->total) : 0;
        t += s->li[k].length;
        if (first < 0)
            first = k;
    }
    if (!any) {
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    if (first < 0 || !link_setup(s, first, why, sizeof(why))) {
        rt_snprintf(err, errcap, "Theora video we can't decode: %s", first_why[0] ? first_why : why);
        v_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    const TheoraInfo *in = &s->info;
    uint32_t fw = (uint32_t)in->fmbw * 16, fh = (uint32_t)in->fmbh * 16;
    s->base.display_width = (uint32_t)((uint64_t)in->picw * s->format.par_num / s->format.par_den);
    s->base.display_height = in->pich;
    s->base.fps = (double)in->frn / (double)in->frd;
    s->base.duration = t;
    static const char *const pf_names[4] = { "4:2:0", "?", "4:2:2", "4:4:4" };
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "Theora");
    rt_log("theora: %ux%u in %ux%u, %s, %.3f fps, colour space %d, %.3f s", in->picw, in->pich, fw, fh,
           pf_names[in->pf], s->base.fps, in->cs, (double)s->base.duration / HNS_PER_SEC);
    if (s->nlinks > 1)
        rt_log("ogg: a chained file, %d links", s->nlinks);
    *out = &s->base;
    return MEDIA_OK;
}
