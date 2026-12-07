// SPDX-License-Identifier: MIT AND BSD-3-Clause
// Copyright (c) 2026 Kyle Tucker (LICENSE); where it follows libvpx, libvpx's licence (NOTICE).
// media_vp9.c - native VP9 backend (WebM, Matroska and MP4 files), decoded
// by the GPU or by our software decoder (vp9.c).
//
// Our own code reads the container (demux.c) and splits superframes. On the
// GPU, it parses each frame's uncompressed header (frame size, reference
// slots, loop filter, quantiser, segmentation and tile parameters), keeps
// the eight reference slots and fills DXVA's picture parameters; the GPU's
// VP9 engine does the rest: the compressed header, the probability contexts
// and the pixels. Profile 0 (8-bit 4:2:0) and profile 2 (10-bit 4:2:0) play
// this way where the GPU decodes them. Everything else (no VP9 GPU decoder,
// --no-hwdec, 12-bit, 4:2:2, 4:4:0, 4:4:4) goes to the software decoder,
// whose pictures are copied out as NV12 or P010 (other chroma formats
// averaged down to 4:2:0).
//
// As libvpx does, a packet shows at most one frame, its last shown one (a
// superframe of spatial layers shows the top layer), and decoding may start
// at an intra-only frame as well as a key frame. Frames can change size
// without a key frame, so the GPU decoder is made for the largest frame of
// the first packets.
//
// Section numbers refer to the VP9 Bitstream & Decoding Process
// Specification v0.6.
#include "media.h"
#include "demux.h"
#include "bits.h"
#include "vdec.h"
#include "vp9.h"
#include <dxva.h>

#define SURFACES 24  // 8 reference slots, the frame being decoded, the output queue and the player's
#define MAX_OUTPUT 8 // frames decoded but not yet read
#define CPU_FRAMES 12 // software decoding: the player's queue and the frames on screen

typedef struct CpuFrame {
    uint8_t *mem; // luma, then interleaved chroma
    int pitch, rows;
} CpuFrame;

typedef struct Slot {
    int surface; // -1 if empty
    int width, height;
} Slot;

typedef struct OutFrame {
    int surface;
    int width, height;
    int64_t pts;
} OutFrame;

// The uncompressed header (6.2) of one frame.
typedef struct Vp9Header {
    int profile;
    bool show_existing;
    int show_idx;
    bool key, show, error_res, intra_only;
    int reset_ctx, refresh;
    int ref_idx[3];
    bool sign_bias[3];
    int width, height;
    bool high_precision_mv;
    int interp_filter; // 0 eight-tap, 1 smooth, 2 sharp, 3 bilinear, 4 switchable
    bool refresh_ctx, parallel;
    int ctx_idx;
    int lf_level, lf_sharpness;
    bool lf_delta_enabled, lf_delta_update;
    int base_q, dq_y_dc, dq_uv_dc, dq_uv_ac;
    int tile_cols_log2, tile_rows_log2;
    int compressed_size, uncompressed_size;
} Vp9Header;

typedef struct Vp9Source {
    VideoSource base;
    Demux *dmx;
    const DemuxTrack *track;
    int64_t frame_duration;
    int64_t seek_target; // frames ending before it aren't output

    // Stream state carried from frame to frame
    int profile, bit_depth, ss_x, ss_y, color_space;
    bool full_range;
    int8_t lf_ref[4], lf_mode[2];
    struct {
        bool enabled, update_map, temporal, abs;
        uint8_t tree[7], pred[3];
        uint8_t mask[8];     // features on: bit 0 quantiser, 1 loop filter, 2 reference, 3 skip
        int16_t data[8][4];
    } seg;
    Slot slots[8];
    bool have_key;
    int last_width, last_height;
    bool last_shown; // the last decoded frame was displayed

    // GPU decoding
    GpuDecoder gpu;
    SurfacePool pool;
    int dec_width, dec_height, dec_depth; // the largest frame the decoder takes
    UINT report_id;
    VideoFormat format;
    DXVA_PicParams_VP9 pp;
    uint8_t *bitstream;
    size_t bitstream_cap;

    OutFrame out[MAX_OUTPUT];
    int out_head, out_count;
    bool eof;
    uint32_t bad, skipped;

    // Software decoding
    Vp9Decoder *sw;
    CpuFrame cpu[CPU_FRAMES];

    struct { // what the stream used, for the log
        uint32_t frames, keys, hidden, intra_only, shown_again, superframes, error_res, segmented, temporal_seg;
        uint32_t lf_updates, switchable, high_mv, refresh_ctx, parallel, reset_ctx, sign_bias, prev_mvs, lossless;
        int max_tile_cols, max_tile_rows;
        uint8_t contexts; // frame context indexes used
    } stats;
} Vp9Source;

// ---------------------------------------------------------------------------
// Bitstream (6.2, annex B)

// A superframe ends with an index of the sizes of the frames it packs (annex B).
static int split_superframe(const uint8_t *data, size_t size, const uint8_t **frames, size_t *sizes)
{
    uint8_t m = size ? data[size - 1] : 0;
    if ((m & 0xe0) == 0xc0) {
        int n = (m & 7) + 1, bytes = ((m >> 3) & 3) + 1;
        size_t index = 2 + (size_t)bytes * (size_t)n;
        if (size >= index && data[size - index] == m) {
            const uint8_t *p = data + size - index + 1;
            size_t at = 0;
            int count = 0;
            for (int i = 0; i < n; i++, p += bytes) {
                size_t len = 0;
                for (int k = 0; k < bytes; k++)
                    len |= (size_t)p[k] << (8 * k);
                if (len > size - index - at)
                    break;
                if (len) {
                    frames[count] = data + at;
                    sizes[count++] = len;
                }
                at += len;
            }
            return count;
        }
    }
    frames[0] = data;
    sizes[0] = size;
    return 1;
}

static int read_signed(Bits *b, int n) // su(n): magnitude, then sign
{
    int v = (int)bits_u(b, n);
    return bits_u1(b) ? -v : v;
}

static int read_delta_q(Bits *b)
{
    return bits_u1(b) ? read_signed(b, 4) : 0;
}

static int read_prob(Bits *b)
{
    return bits_u1(b) ? (int)bits_u(b, 8) : 255;
}

// color_config (6.2.2); false for RGB in the 4:2:0 profiles.
static bool read_color_config(Vp9Source *s, Bits *b, int profile)
{
    s->bit_depth = profile >= 2 ? (bits_u1(b) ? 12 : 10) : 8;
    s->color_space = (int)bits_u(b, 3);
    if (s->color_space != 7) { // not sRGB
        s->full_range = bits_u1(b);
        if (profile == 1 || profile == 3) {
            s->ss_x = (int)bits_u1(b);
            s->ss_y = (int)bits_u1(b);
            bits_u1(b);
        } else {
            s->ss_x = s->ss_y = 1;
        }
        return true;
    }
    s->full_range = true;
    s->ss_x = s->ss_y = 0;
    if (profile == 1 || profile == 3) {
        bits_u1(b);
        return true;
    }
    return false;
}

// The frame's uncompressed header; also updates the loop filter deltas and
// segmentation that carry over between frames.
static bool parse_header(Vp9Source *s, const uint8_t *data, size_t size, Vp9Header *h)
{
    Bits b;
    bits_init(&b, data, size);
    memset(h, 0, sizeof(*h));
    if (bits_u(&b, 2) != 2) // frame marker
        return false;
    h->profile = (int)bits_u1(&b);
    h->profile |= (int)bits_u1(&b) << 1;
    if (h->profile == 3)
        bits_u1(&b);
    if ((h->show_existing = bits_u1(&b))) {
        h->show_idx = (int)bits_u(&b, 3);
        return !b.overrun;
    }
    h->key = !bits_u1(&b);
    h->show = bits_u1(&b);
    h->error_res = bits_u1(&b);
    if (h->key) {
        if (bits_u(&b, 24) != 0x498342 || !read_color_config(s, &b, h->profile))
            return false;
        s->profile = h->profile;
        h->width = (int)bits_u(&b, 16) + 1;
        h->height = (int)bits_u(&b, 16) + 1;
        if (bits_u1(&b)) // render size: a display hint
            bits_skip(&b, 32);
        h->refresh = 0xff;
    } else {
        h->intra_only = h->show ? false : bits_u1(&b);
        h->reset_ctx = h->error_res ? 0 : (int)bits_u(&b, 2);
        if (h->intra_only) {
            if (bits_u(&b, 24) != 0x498342)
                return false;
            if (h->profile > 0) {
                if (!read_color_config(s, &b, h->profile))
                    return false;
            } else {
                s->bit_depth = 8;
                s->ss_x = s->ss_y = 1;
                s->color_space = 1;
                s->full_range = false;
            }
            h->refresh = (int)bits_u(&b, 8);
            h->width = (int)bits_u(&b, 16) + 1;
            h->height = (int)bits_u(&b, 16) + 1;
            if (bits_u1(&b))
                bits_skip(&b, 32);
        } else {
            h->refresh = (int)bits_u(&b, 8);
            for (int i = 0; i < 3; i++) {
                h->ref_idx[i] = (int)bits_u(&b, 3);
                h->sign_bias[i] = bits_u1(&b) && !h->error_res;
                if (s->slots[h->ref_idx[i]].surface < 0)
                    return false; // a reference we never decoded
            }
            int found = -1; // the size of a reference, or explicit (6.2.6)
            for (int i = 0; i < 3 && found < 0; i++)
                if (bits_u1(&b))
                    found = i;
            if (found >= 0) {
                h->width = s->slots[h->ref_idx[found]].width;
                h->height = s->slots[h->ref_idx[found]].height;
            } else {
                h->width = (int)bits_u(&b, 16) + 1;
                h->height = (int)bits_u(&b, 16) + 1;
            }
            if (bits_u1(&b))
                bits_skip(&b, 32);
            h->high_precision_mv = bits_u1(&b);
            static const int literal_to_type[4] = { 1, 0, 2, 3 };
            h->interp_filter = bits_u1(&b) ? 4 : literal_to_type[bits_u(&b, 2)];
        }
    }
    if (!h->error_res) {
        h->refresh_ctx = bits_u1(&b);
        h->parallel = bits_u1(&b);
    } else {
        h->parallel = true;
    }
    h->ctx_idx = (int)bits_u(&b, 2);
    if (h->key || h->intra_only) // libvpx uses context 0 for these whatever the field says
        h->ctx_idx = 0;
    if (h->key || h->error_res || h->intra_only) { // setup_past_independence (7.2)
        static const int8_t ref_defaults[4] = { 1, 0, -1, -1 };
        memcpy(s->lf_ref, ref_defaults, sizeof(s->lf_ref));
        memset(s->lf_mode, 0, sizeof(s->lf_mode));
        memset(s->seg.mask, 0, sizeof(s->seg.mask));
        memset(s->seg.data, 0, sizeof(s->seg.data));
        s->seg.abs = false;
    }

    // loop_filter_params (6.2.8)
    h->lf_level = (int)bits_u(&b, 6);
    h->lf_sharpness = (int)bits_u(&b, 3);
    if ((h->lf_delta_enabled = bits_u1(&b)) && (h->lf_delta_update = bits_u1(&b))) {
        for (int i = 0; i < 4; i++)
            if (bits_u1(&b))
                s->lf_ref[i] = (int8_t)read_signed(&b, 6);
        for (int i = 0; i < 2; i++)
            if (bits_u1(&b))
                s->lf_mode[i] = (int8_t)read_signed(&b, 6);
    }

    // quantization_params (6.2.9)
    h->base_q = (int)bits_u(&b, 8);
    h->dq_y_dc = read_delta_q(&b);
    h->dq_uv_dc = read_delta_q(&b);
    h->dq_uv_ac = read_delta_q(&b);

    // segmentation_params (6.2.11)
    s->seg.update_map = s->seg.temporal = false;
    if ((s->seg.enabled = bits_u1(&b))) {
        if ((s->seg.update_map = bits_u1(&b))) {
            for (int i = 0; i < 7; i++)
                s->seg.tree[i] = (uint8_t)read_prob(&b);
            s->seg.temporal = bits_u1(&b);
            for (int i = 0; i < 3; i++)
                s->seg.pred[i] = (uint8_t)(s->seg.temporal ? read_prob(&b) : 255);
        }
        if (bits_u1(&b)) { // update_data
            static const int feature_bits[4] = { 8, 6, 2, 0 };
            s->seg.abs = bits_u1(&b);
            for (int i = 0; i < 8; i++) {
                s->seg.mask[i] = 0;
                for (int j = 0; j < 4; j++) {
                    int v = 0;
                    if (bits_u1(&b)) {
                        s->seg.mask[i] |= (uint8_t)(1 << j);
                        v = (int)bits_u(&b, feature_bits[j]);
                        if (j < 2 && bits_u1(&b))
                            v = -v;
                    }
                    s->seg.data[i][j] = (int16_t)v;
                }
            }
        }
    }

    // tile_info (6.2.12)
    int sb_cols = (h->width + 63) >> 6, min_log2 = 0, max_log2 = 1;
    while ((64 << min_log2) < sb_cols)
        min_log2++;
    while ((sb_cols >> max_log2) >= 4)
        max_log2++;
    max_log2--;
    h->tile_cols_log2 = min_log2;
    while (h->tile_cols_log2 < max_log2 && bits_u1(&b))
        h->tile_cols_log2++;
    h->tile_rows_log2 = (int)bits_u1(&b);
    if (h->tile_rows_log2)
        h->tile_rows_log2 += (int)bits_u1(&b);

    h->compressed_size = (int)bits_u(&b, 16);
    h->uncompressed_size = (int)((b.pos + 7) >> 3);
    return !b.overrun && h->compressed_size && (size_t)h->uncompressed_size + h->compressed_size <= size;
}

// ---------------------------------------------------------------------------
// GPU decoding

// VP9's colour spaces (7.2): 1 BT.601, 2 BT.709, 3 SMPTE 170, 4 SMPTE 240, 5 BT.2020; 0 unknown
static ColorMatrix matrix_for(const Vp9Source *s, int cs, int height)
{
    int m = s->track->colr_matrix;
    if (cs == 2 || (cs == 0 && m == 1))
        return COLOR_BT709;
    if (cs == 5 || (cs == 0 && (m == 9 || m == 10)))
        return COLOR_BT2020;
    if (cs == 0 && !m)
        return height > 576 ? COLOR_BT709 : COLOR_BT601;
    return COLOR_BT601;
}

static void set_format(Vp9Source *s)
{
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = s->dec_depth > 8 ? PIXFMT_P010 : PIXFMT_NV12;
    f->width = (uint32_t)(s->dec_width + 15) & ~15u;
    f->height = (uint32_t)(s->dec_height + 15) & ~15u;
    f->crop_w = (uint32_t)s->dec_width;
    f->crop_h = (uint32_t)s->dec_height;
    f->par_num = f->par_den = 1;
    f->matrix = matrix_for(s, s->color_space, s->dec_height);
    f->full_range = s->full_range || s->track->colr_full_range;
    f->primaries = (uint8_t)(s->color_space == 5 && !s->track->colr_primaries ? 9 : s->track->colr_primaries);
    f->transfer = (uint8_t)s->track->colr_transfer; // (VP9 itself doesn't say: the container does)
    f->peak = s->track->hdr_peak;
    f->rotation = s->track->rotation;
}

// A decoder for this frame size and bit depth (a key frame's).
static bool create_decoder(Vp9Source *s, int width, int height, int depth, char *err, size_t errcap)
{
    for (int i = 0; i < 8; i++) {
        if (s->slots[i].surface >= 0)
            pool_unref(&s->pool, s->slots[i].surface);
        s->slots[i].surface = -1;
    }
    while (s->out_count) { // frames of the old size not read yet
        pool_unref(&s->pool, s->out[s->out_head].surface);
        s->out_head = (s->out_head + 1) % MAX_OUTPUT;
        s->out_count--;
    }
    gpu_destroy(&s->gpu);
    s->pool.count = 0;
    if (depth != 8 && depth != 10) {
        rt_snprintf(err, errcap, "VP9 at %d bits is not supported", depth);
        return false;
    }
    if (s->ss_x != 1 || s->ss_y != 1) {
        rt_strcpy(err, errcap, "VP9 other than 4:2:0 is not supported");
        return false;
    }
    static const UINT raw[] = { 1 }; // the short slice format
    bool ten = depth == 10;
    // GPUs want decoders of whole 16-pixel blocks (an odd size decodes nothing); frames say their own size.
    if (!gpu_create(&s->gpu, ten ? "VP9 profile 2" : "VP9", ten ? &D3D11_DECODER_PROFILE_VP9_VLD_10BIT_PROFILE2
                    : &D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0, ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12,
                    (UINT)(width + 15) & ~15u, (UINT)(height + 15) & ~15u, raw, 1, SURFACES, NULL, err, errcap))
        return false;
    s->pool.count = SURFACES;
    for (int i = 0; i < SURFACES; i++)
        s->pool.refs[i] = 0;
    s->dec_width = width;
    s->dec_height = height;
    s->dec_depth = depth;
    set_format(s);
    rt_log("vp9: D3D11 decoder %dx%d, profile %d, %d-bit, colour space %d%s", width, height, s->profile, depth,
           s->color_space, s->full_range ? " full range" : "");
    return true;
}

static UCHAR entry(int surface)
{
    return surface < 0 ? 0xff : (UCHAR)surface;
}

static void fill_pic_params(Vp9Source *s, const Vp9Header *h, int surface)
{
    DXVA_PicParams_VP9 *pp = &s->pp;
    memset(pp, 0, sizeof(*pp));
    pp->CurrPic.bPicEntry = entry(surface);
    pp->profile = (UCHAR)h->profile;
    pp->frame_type = !h->key;
    pp->show_frame = h->show;
    pp->error_resilient_mode = h->error_res;
    pp->subsampling_x = (USHORT)s->ss_x;
    pp->subsampling_y = (USHORT)s->ss_y;
    pp->refresh_frame_context = h->refresh_ctx;
    pp->frame_parallel_decoding_mode = h->parallel;
    pp->intra_only = h->intra_only;
    pp->frame_context_idx = (USHORT)h->ctx_idx;
    pp->reset_frame_context = (USHORT)(h->key ? 0 : h->reset_ctx);
    pp->allow_high_precision_mv = !h->key && h->high_precision_mv;
    pp->width = (UINT)h->width;
    pp->height = (UINT)h->height;
    pp->BitDepthMinus8Luma = pp->BitDepthMinus8Chroma = (UCHAR)(s->bit_depth - 8);
    pp->interp_filter = (UCHAR)h->interp_filter;
    for (int i = 0; i < 8; i++) {
        pp->ref_frame_map[i].bPicEntry = entry(s->slots[i].surface);
        pp->ref_frame_coded_width[i] = (UINT)s->slots[i].width;
        pp->ref_frame_coded_height[i] = (UINT)s->slots[i].height;
    }
    bool inter = !h->key && !h->intra_only;
    for (int i = 0; i < 3; i++) {
        pp->frame_refs[i].bPicEntry = inter ? entry(s->slots[h->ref_idx[i]].surface) : 0xff;
        pp->ref_frame_sign_bias[i + 1] = (CHAR)h->sign_bias[i];
    }
    pp->filter_level = (CHAR)h->lf_level;
    pp->sharpness_level = (CHAR)h->lf_sharpness;
    pp->mode_ref_delta_enabled = h->lf_delta_enabled;
    pp->mode_ref_delta_update = h->lf_delta_update;
    // The previous frame's motion vectors join the candidates if it was shown and is the same size.
    pp->use_prev_in_find_mv_refs = !h->error_res && s->last_shown && h->width == s->last_width
                                && h->height == s->last_height;
    for (int i = 0; i < 4; i++)
        pp->ref_deltas[i] = s->lf_ref[i];
    for (int i = 0; i < 2; i++)
        pp->mode_deltas[i] = s->lf_mode[i];
    pp->base_qindex = (SHORT)h->base_q;
    pp->y_dc_delta_q = (CHAR)h->dq_y_dc;
    pp->uv_dc_delta_q = (CHAR)h->dq_uv_dc;
    pp->uv_ac_delta_q = (CHAR)h->dq_uv_ac;
    DXVA_segmentation_VP9 *sg = &pp->stVP9Segments;
    sg->enabled = s->seg.enabled;
    sg->update_map = s->seg.update_map;
    sg->temporal_update = s->seg.temporal;
    sg->abs_delta = s->seg.abs;
    memcpy(sg->tree_probs, s->seg.tree, sizeof(sg->tree_probs));
    if (s->seg.temporal)
        memcpy(sg->pred_probs, s->seg.pred, sizeof(sg->pred_probs));
    else
        memset(sg->pred_probs, 255, sizeof(sg->pred_probs));
    for (int i = 0; i < 8; i++) {
        sg->feature_mask[i] = s->seg.mask[i];
        for (int j = 0; j < 3; j++)
            sg->feature_data[i][j] = s->seg.data[i][j];
    }
    pp->log2_tile_cols = (UCHAR)h->tile_cols_log2;
    pp->log2_tile_rows = (UCHAR)h->tile_rows_log2;
    pp->uncompressed_header_size_byte_aligned = (USHORT)h->uncompressed_size;
    pp->first_partition_size = (USHORT)h->compressed_size;
    pp->StatusReportFeedbackNumber = ++s->report_id;
}

// Queue a frame for output; the queue takes over the caller's reference on its surface.
static void push_output(Vp9Source *s, const OutFrame *o)
{
    if (s->out_count == MAX_OUTPUT || (o->pts != DEMUX_NO_PTS && o->pts + s->frame_duration <= s->seek_target)) {
        pool_unref(&s->pool, o->surface);
        return;
    }
    s->out[(s->out_head + s->out_count++) % MAX_OUTPUT] = *o;
}

// The frame a packet will show (holding a reference on its surface).
static void set_shown(Vp9Source *s, OutFrame *shown, int surface, int width, int height)
{
    pool_ref(&s->pool, surface);
    if (shown->surface >= 0)
        pool_unref(&s->pool, shown->surface);
    shown->surface = surface;
    shown->width = width;
    shown->height = height;
}

// Decode one frame of a packet; false if it couldn't be. A frame to show
// replaces *shown.
static bool decode_frame(Vp9Source *s, const uint8_t *data, size_t size, OutFrame *shown)
{
    Vp9Header h;
    if (!parse_header(s, data, size, &h))
        return false;
    s->stats.shown_again += h.show_existing;
    if (h.show_existing) { // display a reference again
        Slot *slot = &s->slots[h.show_idx];
        if (slot->surface >= 0)
            set_shown(s, shown, slot->surface, slot->width, slot->height);
        return true;
    }
    if (!h.key && !h.intra_only && !s->have_key) {
        s->skipped++;
        return true;
    }
    if ((h.key || h.intra_only)
        && (h.width > s->dec_width || h.height > s->dec_height || s->bit_depth != s->dec_depth)) {
        char err[160];
        bool same_depth = s->bit_depth == s->dec_depth;
        if (!create_decoder(s, same_depth ? RT_MAX(h.width, s->dec_width) : h.width,
                            same_depth ? RT_MAX(h.height, s->dec_height) : h.height, s->bit_depth, err, sizeof(err))) {
            rt_log("vp9: %s", err);
            s->have_key = false;
            return false;
        }
    }
    if (h.width > s->dec_width || h.height > s->dec_height || s->bit_depth != s->dec_depth) {
        rt_log("vp9: a %dx%d frame without a key frame does not fit the %dx%d decoder", h.width, h.height,
               s->dec_width, s->dec_height);
        return false;
    }
    int surface = pool_acquire(&s->pool);
    if (surface < 0)
        return false;
    fill_pic_params(s, &h, surface);
    s->stats.frames++;
    s->stats.keys += h.key;
    s->stats.hidden += !h.show;
    s->stats.intra_only += h.intra_only;
    s->stats.error_res += h.error_res;
    s->stats.segmented += s->seg.enabled;
    s->stats.temporal_seg += s->seg.temporal;
    s->stats.lf_updates += h.lf_delta_update;
    s->stats.switchable += h.interp_filter == 4;
    s->stats.high_mv += h.high_precision_mv;
    s->stats.refresh_ctx += h.refresh_ctx;
    s->stats.parallel += h.parallel;
    s->stats.reset_ctx += h.reset_ctx != 0;
    s->stats.sign_bias += h.sign_bias[0] || h.sign_bias[1] || h.sign_bias[2];
    s->stats.prev_mvs += s->pp.use_prev_in_find_mv_refs;
    s->stats.lossless += !h.base_q && !h.dq_y_dc && !h.dq_uv_dc && !h.dq_uv_ac;
    s->stats.max_tile_cols = RT_MAX(s->stats.max_tile_cols, 1 << h.tile_cols_log2);
    s->stats.max_tile_rows = RT_MAX(s->stats.max_tile_rows, 1 << h.tile_rows_log2);
    s->stats.contexts |= (uint8_t)(1 << h.ctx_idx);

    // The frame's data, padded to 128 bytes
    size_t padded = (size + 127) & ~(size_t)127;
    if (padded > s->bitstream_cap) {
        rt_free(s->bitstream);
        s->bitstream_cap = padded + (padded >> 2);
        if (!(s->bitstream = rt_alloc(s->bitstream_cap))) {
            s->bitstream_cap = 0;
            pool_unref(&s->pool, surface);
            return false;
        }
    }
    memcpy(s->bitstream, data, size);
    memset(s->bitstream + size, 0, padded - size);
    DXVA_Slice_VPx_Short slice = { 0, (UINT)padded, 0 };
    GpuBuffer b[3] = {
        { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &s->pp, sizeof(s->pp) },
        { D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, &slice, sizeof(slice) },
        { D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, s->bitstream, (UINT)padded },
    };
    HRESULT hr = gpu_submit(&s->gpu, surface, b, 3);
    if (FAILED(hr)) {
        if (s->bad < 5)
            rt_log("vp9: decoding failed (0x%08lx)", (unsigned long)hr);
        pool_unref(&s->pool, surface);
        return false;
    }

    // The new frame goes into the slots it refreshes, and out if shown.
    for (int i = 0; i < 8; i++) {
        if (!(h.refresh & (1 << i)))
            continue;
        if (s->slots[i].surface >= 0)
            pool_unref(&s->pool, s->slots[i].surface);
        pool_ref(&s->pool, surface);
        s->slots[i] = (Slot){ surface, h.width, h.height };
    }
    if (h.show)
        set_shown(s, shown, surface, h.width, h.height);
    pool_unref(&s->pool, surface);
    if (h.key || h.intra_only)
        s->have_key = true;
    s->last_width = h.width;
    s->last_height = h.height;
    s->last_shown = h.show;
    return true;
}

// ---------------------------------------------------------------------------
// Software decoding

// A decoded picture as the player takes it: NV12 at 8 bits, P010 (samples in
// the top bits of 16) above. Chroma other than 4:2:0 is averaged down to it,
// and an odd last row or column is repeated to fill whole 2x2 blocks.
static bool sw_copy_out(CpuFrame *o, const Vp9Image *img)
{
    int w = img->width, h = img->height, cw = (w + 1) >> 1, ch = (h + 1) >> 1;
    int bps = img->bit_depth > 8 ? 2 : 1, shift = 16 - img->bit_depth;
    int pitch = (cw * 2 * bps + 63) & ~63, rows = ch * 2;
    if (o->pitch != pitch || o->rows != rows) {
        rt_free(o->mem);
        o->mem = rt_alloc((size_t)pitch * (size_t)rows * 3 / 2);
        o->pitch = o->mem ? pitch : 0;
        o->rows = o->mem ? rows : 0;
        if (!o->mem)
            return false;
    }
    for (int y = 0; y < rows; y++) {
        int sy = RT_MIN(y, h - 1);
        const uint8_t *src = img->plane[0] + (ptrdiff_t)sy * img->stride[0];
        uint8_t *dst = o->mem + (size_t)y * pitch;
        if (bps == 1) {
            memcpy(dst, src, (size_t)w);
            if (w & 1)
                dst[w] = dst[w - 1];
        } else {
            const uint16_t *s16 = (const uint16_t *)src;
            uint16_t *d16 = (uint16_t *)dst;
            for (int x = 0; x < w; x++)
                d16[x] = (uint16_t)(s16[x] << shift);
            if (w & 1)
                d16[w] = d16[w - 1];
        }
    }
    uint8_t *uv = o->mem + (size_t)pitch * rows;
    int ss_x = img->ss_x, ss_y = img->ss_y;
    int src_w = (w + ss_x) >> ss_x, src_h = (h + ss_y) >> ss_y;
    for (int y = 0; y < ch; y++) {
        int y0 = ss_y ? y : 2 * y, y1 = ss_y ? y : RT_MIN(2 * y + 1, src_h - 1);
        for (int p = 0; p < 2; p++) {
            const uint8_t *r0 = img->plane[1 + p] + (ptrdiff_t)y0 * img->stride[1 + p];
            const uint8_t *r1 = img->plane[1 + p] + (ptrdiff_t)y1 * img->stride[1 + p];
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

static MediaStatus sw_read(Vp9Source *s, VideoFrame *out)
{
    for (;;) {
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt))
            return MEDIA_EOF;
        const uint8_t *frames[8];
        size_t sizes[8];
        int n = split_superframe(pkt.data, pkt.size, frames, sizes);
        int shown = -1;
        Vp9Image img = { 0 };
        for (int i = 0; i < n; i++) {
            Vp9Image fi;
            Vp9Result r = vp9_decode(s->sw, frames[i], sizes[i], &fi);
            if (r == VP9_BAD && s->bad++ < 5)
                rt_log("vp9: undecodable frame at %.3f s", (double)pkt.pts / HNS_PER_SEC);
            s->skipped += r == VP9_SKIPPED;
            if (r != VP9_SHOWN)
                continue;
            // The packet shows its last shown frame: copy each, as later frames may reuse its buffer
            if (shown < 0 && (shown = pool_acquire(&s->pool)) < 0) {
                rt_log("vp9: no free output frame");
                return MEDIA_ERROR;
            }
            if (!sw_copy_out(&s->cpu[shown], &fi)) {
                pool_unref(&s->pool, shown);
                return MEDIA_ERROR;
            }
            img = fi;
        }
        if (shown < 0)
            continue;
        if (pkt.pts != DEMUX_NO_PTS && pkt.pts + s->frame_duration <= s->seek_target) {
            pool_unref(&s->pool, shown);
            continue;
        }
        const CpuFrame *o = &s->cpu[shown];
        VideoFormat *f = &out->format;
        memset(out, 0, sizeof(*out));
        f->pixfmt = img.bit_depth > 8 ? PIXFMT_P010 : PIXFMT_NV12;
        f->width = (uint32_t)(img.width + 1) & ~1u;
        f->height = (uint32_t)o->rows;
        f->crop_w = (uint32_t)img.width;
        f->crop_h = (uint32_t)img.height;
        f->par_num = f->par_den = 1;
        f->matrix = matrix_for(s, img.color_space, img.height);
        f->full_range = img.full_range || s->track->colr_full_range;
        f->rotation = s->track->rotation;
        out->pts = pkt.pts;
        out->duration = s->frame_duration;
        out->plane[0] = o->mem;
        out->pitch[0] = o->pitch;
        out->plane[1] = o->mem + (size_t)o->pitch * o->rows;
        out->pitch[1] = o->pitch;
        out->priv[0] = s;
        out->priv[1] = (void *)(intptr_t)shown;
        return MEDIA_OK;
    }
}

// ---------------------------------------------------------------------------
// VideoSource

static void v9_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((Vp9Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static MediaStatus v9_read(VideoSource *vs, VideoFrame *out)
{
    Vp9Source *s = (Vp9Source *)vs;
    memset(out, 0, sizeof(*out));
    if (s->sw)
        return sw_read(s, out);
    for (;;) {
        if (s->out_count) {
            OutFrame o = s->out[s->out_head];
            s->out_head = (s->out_head + 1) % MAX_OUTPUT;
            s->out_count--;
            out->pts = o.pts;
            out->duration = s->frame_duration;
            out->format = s->format;
            out->format.crop_w = (uint32_t)o.width;
            out->format.crop_h = (uint32_t)o.height;
            out->texture = s->gpu.surfaces;
            out->subresource = (UINT)o.surface;
            out->priv[0] = s;
            out->priv[1] = (void *)(intptr_t)o.surface;
            return MEDIA_OK;
        }
        if (s->eof)
            return MEDIA_EOF;
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            continue;
        }
        const uint8_t *frames[8];
        size_t sizes[8];
        int n = split_superframe(pkt.data, pkt.size, frames, sizes);
        s->stats.superframes += n > 1;
        OutFrame shown = { -1, 0, 0, pkt.pts };
        for (int i = 0; i < n; i++)
            if (!decode_frame(s, frames[i], sizes[i], &shown) && s->bad++ < 5)
                rt_log("vp9: undecodable frame at %.3f s", (double)pkt.pts / HNS_PER_SEC);
        if (shown.surface >= 0)
            push_output(s, &shown);
    }
}

static void reset_state(Vp9Source *s)
{
    for (int i = 0; i < 8; i++) {
        if (s->slots[i].surface >= 0)
            pool_unref(&s->pool, s->slots[i].surface);
        s->slots[i].surface = -1;
    }
    while (s->out_count) {
        pool_unref(&s->pool, s->out[s->out_head].surface);
        s->out_head = (s->out_head + 1) % MAX_OUTPUT;
        s->out_count--;
    }
    s->have_key = false;
    s->last_shown = false;
    s->eof = false;
    if (s->sw)
        vp9_reset(s->sw);
}

static bool v9_seek(VideoSource *vs, int64_t pts)
{
    Vp9Source *s = (Vp9Source *)vs;
    reset_state(s);
    s->seek_target = pts;
    return demux_seek(s->dmx, pts);
}

static void v9_close(VideoSource *vs)
{
    Vp9Source *s = (Vp9Source *)vs;
    if (!s)
        return;
    if (s->bad || s->skipped)
        rt_log("vp9: %u undecodable frames, %u frames before a key frame", s->bad, s->skipped);
    if (s->sw) {
        char tools[640];
        vp9_describe(s->sw, tools, sizeof(tools));
        rt_log("vp9: %s", tools);
    } else {
        rt_log("vp9: %u frames (%u key, %u hidden, %u intra-only, %u shown again, %u superframes), error resilient %u, "
           "segmentation %u (temporal %u), filter delta updates %u, switchable filters %u, high-precision vectors %u, "
           "context refresh %u (parallel %u, resets %u, contexts used 0x%x), sign bias %u, previous vectors %u, "
           "lossless %u, tiles up to %dx%d",
           s->stats.frames, s->stats.keys, s->stats.hidden, s->stats.intra_only, s->stats.shown_again,
           s->stats.superframes, s->stats.error_res, s->stats.segmented, s->stats.temporal_seg, s->stats.lf_updates,
           s->stats.switchable, s->stats.high_mv, s->stats.refresh_ctx, s->stats.parallel, s->stats.reset_ctx,
           s->stats.contexts, s->stats.sign_bias, s->stats.prev_mvs, s->stats.lossless, s->stats.max_tile_cols,
           s->stats.max_tile_rows);
    }
    reset_state(s);
    gpu_close(&s->gpu);
    pool_close(&s->pool);
    demux_close(s->dmx);
    vp9_destroy(s->sw);
    for (int i = 0; i < CPU_FRAMES; i++)
        rt_free(s->cpu[i].mem);
    rt_free(s->bitstream);
    rt_free(s);
}

static const VideoSourceVtbl vp9_vtbl = { v9_read, v9_release, v9_seek, v9_close };

// VP9 in WebM, Matroska or MP4: on the GPU where it can, in software
// otherwise. Anything else returns MEDIA_UNSUPPORTED so the next backend can
// try.
MediaStatus vp9_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    char why[160];
    Demux *dmx;
    if (!demux_open(&dmx, path, DEMUX_VIDEO, why, sizeof(why)))
        return MEDIA_UNSUPPORTED;
    if (demux_track(dmx)->codec != DEMUX_VP9) {
        demux_close(dmx);
        return MEDIA_UNSUPPORTED;
    }
    Vp9Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        demux_close(dmx);
        return MEDIA_ERROR;
    }
    s->base.vt = &vp9_vtbl;
    s->base.backend = "GVG VP9 (D3D11)";
    s->base.hardware = true;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "VP9");
    s->dmx = dmx;
    s->track = demux_track(dmx);
    s->seek_target = INT64_MIN;
    for (int i = 0; i < 8; i++)
        s->slots[i].surface = -1;
    pool_init(&s->pool);
    bool use_gpu = device && allow_hw && gpu_open(&s->gpu, device);

    // The first key or intra-only frame says what decoder the stream needs,
    // and the first packets how large its frames get.
    DemuxPacket pkt;
    Vp9Header h = { 0 };
    int depth = 0, ss_x = 0, ss_y = 0, max_w = 0, max_h = 0;
    for (int i = 0; i < 64 && demux_read(dmx, &pkt); i++) {
        const uint8_t *frames[8];
        size_t sizes[8];
        int n = split_superframe(pkt.data, pkt.size, frames, sizes);
        for (int k = 0; k < n; k++) {
            if (!parse_header(s, frames[k], sizes[k], &h) || h.show_existing || (!depth && !h.key && !h.intra_only))
                continue;
            if (!depth)
                depth = s->bit_depth, ss_x = s->ss_x, ss_y = s->ss_y;
            max_w = RT_MAX(max_w, h.width);
            max_h = RT_MAX(max_h, h.height);
            for (int b = 0; b < 8; b++) // stand-ins, for frames that take their size from a reference
                if (h.refresh >> b & 1)
                    s->slots[b] = (Slot){ 0, h.width, h.height };
        }
    }
    for (int b = 0; b < 8; b++)
        s->slots[b].surface = -1;
    demux_seek(dmx, INT64_MIN / 4);
    if (!depth) {
        rt_strcpy(err, errcap, "VP9 stream without a key frame");
        v9_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->bit_depth = depth;
    s->ss_x = ss_x;
    s->ss_y = ss_y;
    char why_not[160];
    if (use_gpu && !create_decoder(s, max_w, max_h, depth, why_not, sizeof(why_not))) {
        rt_log("vp9: %s; decoding in software", why_not);
        use_gpu = false;
    }
    if (!use_gpu) {
        gpu_close(&s->gpu);
        if (!(s->sw = vp9_create(media_decode_threads))) {
            v9_close(&s->base);
            return MEDIA_ERROR;
        }
        s->pool.count = CPU_FRAMES;
        for (int i = 0; i < CPU_FRAMES; i++)
            s->pool.refs[i] = 0;
        s->base.backend = "GVG VP9 (software)";
        s->base.hardware = false;
    }
    const DemuxTrack *t = s->track;
    s->base.duration = t->duration;
    s->frame_duration = t->frame_duration > 0 ? t->frame_duration : HNS_PER_SEC / 30;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_duration;
    bool sideways = t->rotation == 90 || t->rotation == 270;
    s->base.display_width = (uint32_t)(sideways ? max_h : max_w);
    s->base.display_height = (uint32_t)(sideways ? max_w : max_h);
    rt_log("vp9: %s, %dx%d, profile %d, %d-bit, %.3f s, %.2f fps, %s", demux_container(dmx), max_w, max_h,
           s->profile, depth, (double)t->duration / HNS_PER_SEC, s->base.fps, use_gpu ? "GPU" : "software");
    *out = &s->base;
    return MEDIA_OK;
}
