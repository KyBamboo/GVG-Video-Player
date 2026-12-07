// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_h264.c - native H.264 backend (any file demux.c reads: MP4, Matroska, AVI, FLV, MXF, MPEG
// streams, raw H.264).
//
// Our own code does everything up to the pixels: the demuxers (demux.c),
// the H.264 parser (h264.c), picture order counts, frame_num gaps,
// reference picture marking, the decoded picture buffer and output order
// (this file). The pixels are reconstructed by the GPU through D3D11 video
// decoding, or by our software decoder (h264_sw*.c).
//
// Interlaced video: field pictures (each field a picture of its own, two of
// them decoded into one frame's surface, the second often in the same sample)
// and MBAFF frames, on the GPU or in software.
//
// Clause numbers refer to ITU-T H.264.
#include "media.h"
#include "demux.h"
#include "h264.h"
#include "h264_sw.h"
#include "bits.h"
#include "vdec.h"
#include <dxva.h>

#define MAX_SURFACES VDEC_MAX_SURFACES
#define MAX_SLICES 1800 // slice NAL units per picture (data partitioning: up to three per slice)
#define MAX_OUTPUT (H264_MAX_DPB + 2 + 16)

// A picture's structure: a field, or the frame (both)
enum { TOP = 1, BOTTOM = 2, FRAME = 3 };

// A frame store of reference pictures (8.2.4, 8.2.5): a frame, a complementary
// field pair or a single field, each field marked on its own.
typedef struct RefPic {
    bool used;         // a field of it is a reference
    uint8_t st, lt;    // its fields marked "used for short-term" and "long-term reference" (TOP, BOTTOM)
    bool non_existing; // inferred for a gap in frame_num (8.2.5.2)
    uint32_t frame_num;
    int32_t long_term_idx; // LongTermFrameIdx
    int32_t poc_top, poc_bottom;
    int surface;
} RefPic;

typedef struct OutPic {
    uint32_t cvs; // pictures before an IDR or MMCO 5 are output first
    int32_t poc;
    int surface;
    int64_t pts, duration;
    bool waiting; // a first field, waiting for its second
    uint8_t order; // interlaced: 1 the top field first, 2 the bottom (VideoFormat.interlaced); 0 progressive
    VideoFormat format;       // the picture's own: an IDR may bring another size and format
    ID3D11Texture2D *texture; // GPU: the texture array it was decoded into
} OutPic;

// What decode surfaces are made for. An IDR may activate an SPS of another
// size or format (7.4.1.2.1): new surfaces then.
typedef struct DecFormat {
    uint32_t width, height;
    uint8_t chroma, depth[2], rgb, interlaced, planes;
} DecFormat;

#define MAX_RETIRED 8 // GPU texture arrays of earlier formats whose pictures are still out

typedef struct H264Source {
    VideoSource base;

    // Demuxing
    Demux *dmx;
    const DemuxTrack *track;
    int nal_length_size;
    int64_t frame_duration;
    int64_t next_pts; // an AVI's pictures, numbered in output order
    int64_t last_pts; // the last picture's out
    uint8_t *rbsp;
    size_t rbsp_cap;

    // Parsing and reference state
    H264Params *ps;
    int sps_id; // SPS the decoder was created for
    RefPic dpb[H264_MAX_DPB + 1];
    int32_t max_long_term_idx; // MaxLongTermFrameIdx, -1 for "no long-term frame indices"
    OutPic out[MAX_OUTPUT];
    int out_count;
    uint32_t cvs;
    bool first_picture; // decoding (re)starts: wait for an IDR or intra picture
    // Started at an intra picture that isn't an IDR (after a seek, say): pictures of its sequence that come out
    // before it (an open GOP's leading pictures) may refer to pictures before it, and are dropped. lead_surface
    // is its surface until it is out, else -1; lead_start: it is still to reach the output queue.
    int lead_surface;
    uint32_t lead_cvs;
    bool lead_start;
    // Picture order count state (8.2.1)
    int32_t prev_poc_msb, prev_poc_lsb;    // previous reference picture (type 0)
    int32_t prev_frame_num_offset;         // previous picture (types 1, 2)
    uint32_t prev_frame_num;
    bool prev_mmco5;
    uint32_t prev_ref_frame_num;           // PrevRefFrameNum (7.4.3), for gaps
    // The first field of a frame, decoded, until its second comes
    bool field_pending;
    int pend_structure, pend_surface;
    uint32_t pend_frame_num;
    RefPic *pend_store; // its frame store when it's a reference
    int32_t pend_poc_top, pend_poc_bottom;
    bool eof;
    int bad_samples;

    // Decoding: surface_count surfaces, on the GPU or in software. A picture
    // being decoded in software holds references on its own surface and on
    // the reference pictures' until the decoder is done.
    SurfacePool pool;
    int surface_count;
    GpuDecoder gpu;
    bool software, hw_ok; // hw_ok: the GPU may and can be used at all (an IDR may move decoding to or from it)
    H264SwDecoder *sw;
    H264SwFrame *frames[MAX_SURFACES];
    int held[2 * MAX_SURFACES][H264_MAX_DPB + 2]; // by job: a surface's frame (or first field), its second field
    int held_count[2 * MAX_SURFACES];
    uint32_t dec_width, dec_height;
    DecFormat dec;                           // what the surfaces are made for
    ID3D11Texture2D *slot_tex[MAX_SURFACES]; // GPU: the texture array each surface's picture is in
    ID3D11Texture2D *retired[MAX_RETIRED];   // earlier texture arrays, kept while a picture in them is referenced
    int retired_count;
    UINT report_id;
    VideoFormat format;

    // Per-picture data
    H264SliceHeader sh; // first slice
    H264PicId pic_id;   // the picture's (its first slice's), which tells the next picture's first slice
    uint8_t has_mb0;    // the colour planes (bits) where a slice of it starts at macroblock 0
    bool all_intra;
    bool gpu_warned;
    DXVA_PicParams_H264 pp;
    DXVA_Qmatrix_H264 qm;
    uint8_t *bitstream;
    size_t bitstream_size, bitstream_cap;
    DXVA_Slice_H264_Short slices[MAX_SLICES];
    H264SwNal nals[MAX_SLICES]; // the picture's slice NAL units (in the sample buffer)
    int slice_count;
    int gpu_slice_count; // of `slices` (the GPU's copy of them, made when it decodes the picture)
} H264Source;

// ---------------------------------------------------------------------------
// Decoder setup

static void destroy_decoder(H264Source *s)
{
    h264_sw_destroy(s->sw); // first: its threads may still be decoding into frames
    s->sw = NULL;
    for (int i = 0; i < MAX_SURFACES; i++) {
        h264_sw_frame_free(s->frames[i]);
        s->frames[i] = NULL;
        s->slot_tex[i] = NULL;
    }
    gpu_destroy(&s->gpu);
    for (int i = 0; i < s->retired_count; i++)
        ID3D11Texture2D_Release(s->retired[i]);
    s->retired_count = 0;
    s->surface_count = s->pool.count = 0;
}

static DecFormat dec_format(const H264Sps *sps)
{
    DecFormat f;
    memset(&f, 0, sizeof(f)); // (compared with memcmp)
    f.width = sps->width;
    f.height = sps->height;
    f.chroma = sps->chroma_format_idc;
    f.depth[0] = sps->bit_depth_luma;
    f.depth[1] = (uint8_t)h264_chroma_depth(sps);
    f.rgb = sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0;
    f.interlaced = !sps->frame_mbs_only;
    f.planes = sps->separate_colour_plane ? 3 : 1;
    return f;
}

// Whether a software frame was made for this SPS (h264_sw_frame_alloc).
static bool frame_fits(const H264SwFrame *f, const H264Sps *sps)
{
    return f && f->width == (int)sps->width && f->height == (int)sps->height && f->chroma == sps->chroma_format_idc
        && f->bit_depth[0] == sps->bit_depth_luma && f->bit_depth[1] == h264_chroma_depth(sps)
        && f->interlaced == !sps->frame_mbs_only && f->planes == (sps->separate_colour_plane ? 3 : 1)
        && f->rgb == (sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0);
}

// Release the texture arrays of earlier formats once no surface still holds a picture in them.
static void release_retired(H264Source *s)
{
    for (int k = 0; k < s->retired_count;) {
        bool used = false;
        for (int i = 0; i < MAX_SURFACES && !used; i++)
            used = s->slot_tex[i] == s->retired[k] && s->pool.refs[i] > 0;
        if (used) {
            k++;
            continue;
        }
        for (int i = 0; i < MAX_SURFACES; i++)
            if (s->slot_tex[i] == s->retired[k])
                s->slot_tex[i] = NULL;
        ID3D11Texture2D_Release(s->retired[k]);
        s->retired[k] = s->retired[--s->retired_count];
    }
}

static void set_format(H264Source *s, const H264Sps *sps)
{
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = PIXFMT_NV12;
    if (s->software && (sps->bit_depth_luma > 8 || h264_chroma_depth(sps) > 8 || h264_sw_force_16bit)) { // (as frames are made)
        f->pixfmt = PIXFMT_P010;
        f->depth[0] = (uint8_t)sps->bit_depth_luma;
        f->depth[1] = (uint8_t)h264_chroma_depth(sps);
    }
    f->width = sps->width;
    f->height = sps->height;
    f->crop_x = sps->crop_left;
    f->crop_y = sps->crop_top;
    f->crop_w = sps->width - sps->crop_left - sps->crop_right;
    f->crop_h = sps->height - sps->crop_top - sps->crop_bottom;
    f->par_num = sps->sar_num && sps->sar_den ? sps->sar_num : 1;
    f->par_den = sps->sar_num && sps->sar_den ? sps->sar_den : 1;
    uint32_t matrix = sps->matrix_coeffs != 2 ? sps->matrix_coeffs : s->track->colr_matrix;
    f->matrix = matrix == 1 ? COLOR_BT709 : (matrix == 5 || matrix == 6) ? COLOR_BT601
              : (matrix == 9 || matrix == 10) ? COLOR_BT2020 : f->crop_h > 576 ? COLOR_BT709 : COLOR_BT601;
    if (sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0) // G, B, R: turned into BT.709 for display
        f->matrix = COLOR_BT709;
    f->full_range = sps->full_range || s->track->colr_full_range;
    f->primaries = (uint8_t)(sps->colour_primaries != 2 ? sps->colour_primaries : s->track->colr_primaries);
    f->transfer = (uint8_t)(sps->transfer != 2 ? sps->transfer : s->track->colr_transfer);
    f->peak = s->track->hdr_peak;
    f->rotation = s->track->rotation;
    s->base.display_width = (uint32_t)((uint64_t)f->crop_w * f->par_num / f->par_den);
    s->base.display_height = f->crop_h;
    if (f->rotation == 90 || f->rotation == 270) { // portrait video stored sideways
        uint32_t t = s->base.display_width;
        s->base.display_width = s->base.display_height;
        s->base.display_height = t;
    }
    char threads[24] = "";
    if (s->sw && s->software)
        rt_snprintf(threads, sizeof(threads), ", %d threads", h264_sw_threads(s->sw));
    rt_log("h264: %s decoder %ux%u, %d frames%s, crop %ux%u, matrix %u%s", s->software ? "software" : "D3D11",
           sps->width, sps->height, s->surface_count, threads, f->crop_w, f->crop_h, matrix,
           f->full_range ? " full range" : "");
    const H264Pps *pps = NULL;
    for (int i = 0; i < H264_MAX_PPS && !pps; i++)
        if (s->ps->pps[i].valid)
            pps = &s->ps->pps[i];
    static const char *const chroma[4] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
    rt_log("h264: profile %u level %u, %s %u-bit, %s, POC type %u, %u refs, DPB %u, reorder %u%s%s", sps->profile_idc,
           sps->level_idc, chroma[sps->chroma_format_idc & 3], sps->bit_depth_luma, pps && pps->cabac ? "CABAC" : "CAVLC", sps->poc_type,
           sps->max_num_ref_frames, sps->max_dec_frame_buffering, sps->max_num_reorder_frames,
           sps->scaling_matrix_present ? ", scaling matrices" : "", sps->gaps_in_frame_num_allowed ? ", gaps" : "");
}

// Why we can't decode a stream with this SPS (in software, or on the GPU), or NULL if we can.
static const char *unsupported(const H264Sps *sps, bool software)
{
    if (!software && sps->chroma_format_idc != 1) { // (the DXVA profile is 4:2:0's)
        static const char *const what[4] = { "H.264 monochrome (4:0:0) on the GPU", "", "H.264 4:2:2 on the GPU",
                                             "H.264 4:4:4 on the GPU" };
        return what[sps->chroma_format_idc & 3];
    }
    if (!software && sps->transform_bypass)
        return "Lossless H.264 on the GPU";
    if (!software && (sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8))
        return "H.264 above 8 bits on the GPU"; // (DXVA has no such profile)
    return NULL;
}

// What of a stream the GPU's decoder can't do that the software one can, as far as its parameter sets tell (those
// known so far; a raw stream's demuxer has seen them all): the Extended profile's SP and SI slices and data
// partitioning, and slice groups
// (DXVA's profile is the one without them)
static const char *gpu_unsupported(const H264Source *s, const H264Sps *sps)
{
    if (sps->profile_idc == 88)
        return "H.264 Extended profile (SP and SI slices, data partitioning) on the GPU";
    bool groups = s->track && s->track->avc_slice_groups;
    for (int i = 0; i < H264_MAX_PPS && !groups; i++)
        groups = s->ps->pps[i].valid && s->ps->pps[i].num_slice_groups > 1;
    return groups ? "H.264 slice groups (FMO) on the GPU" : NULL;
}

// Room for the reference frames, reordering, the player's frame queue and
// frames in flight, plus the pictures that software decoding threads work on.
static int pool_size(const H264Sps *sps, int threads)
{
    return RT_MIN((int)sps->max_dec_frame_buffering + (int)sps->max_num_reorder_frames + 12 + threads, MAX_SURFACES);
}

static bool create_sw_decoder(H264Source *s, int sps_id, char *err, size_t errcap)
{
    const H264Sps *sps = &s->ps->sps[sps_id];
    s->sw = h264_sw_create(media_decode_threads);
    if (!s->sw) {
        rt_strcpy(err, errcap, "Cannot start the software decoder");
        return false;
    }
    s->surface_count = s->pool.count = pool_size(sps, h264_sw_threads(s->sw));
    for (int i = 0; i < s->surface_count; i++) {
        s->frames[i] = h264_sw_frame_alloc(sps);
        s->pool.refs[i] = 0;
        if (!s->frames[i]) {
            rt_strcpy(err, errcap, "Out of memory for decoded pictures");
            destroy_decoder(s);
            return false;
        }
    }
    s->sps_id = sps_id;
    s->dec_width = sps->width;
    s->dec_height = sps->height;
    s->dec = dec_format(sps);
    set_format(s, sps);
    return true;
}

// The GPU decoder and a texture array of surfaces for an SPS. The surfaces'
// reference counts are left as they are (after an IDR of another format,
// pictures of the previous one may still be out).
static bool gpu_decoder_for(H264Source *s, const H264Sps *sps, char *err, size_t errcap)
{
    int surfaces = pool_size(sps, 0);
    static const UINT raw[] = { 2 }; // short slice format: the GPU parses the slice headers
    if (!gpu_create(&s->gpu, "H.264", &D3D11_DECODER_PROFILE_H264_VLD_NOFGT, DXGI_FORMAT_NV12, sps->width, sps->height,
                    raw, 1, surfaces, NULL, err, errcap))
        return false;
    s->surface_count = s->pool.count = surfaces;
    return true;
}

static bool create_decoder(H264Source *s, int sps_id, char *err, size_t errcap)
{
    const H264Sps *sps = &s->ps->sps[sps_id];
    destroy_decoder(s);
    const char *why = unsupported(sps, s->software);
    if (!why && !s->software)
        why = gpu_unsupported(s, sps);
    if (why) {
        rt_snprintf(err, errcap, "%s is not supported", why);
        return false;
    }
    if (s->software)
        return create_sw_decoder(s, sps_id, err, errcap);
    if (!gpu_decoder_for(s, sps, err, errcap))
        return false;
    for (int i = 0; i < s->surface_count; i++)
        s->pool.refs[i] = 0;
    s->sps_id = sps_id;
    s->dec_width = sps->width;
    s->dec_height = sps->height;
    s->dec = dec_format(sps);
    set_format(s, sps);
    return true;
}

// Why the GPU can't decode a stream with this SPS, or NULL if it can.
static const char *gpu_why(const H264Source *s, const H264Sps *sps)
{
    const char *why = unsupported(sps, false);
    return why ? why : gpu_unsupported(s, sps);
}

// Keep the current GPU texture array alive for the pictures in it (release_retired lets it go).
static bool retire_gpu_surfaces(H264Source *s)
{
    if (!s->gpu.surfaces)
        return true;
    if (s->retired_count == MAX_RETIRED) {
        rt_log("h264: too many format changes in a row");
        return false;
    }
    ID3D11Texture2D_AddRef(s->gpu.surfaces);
    s->retired[s->retired_count++] = s->gpu.surfaces;
    return true;
}

static void end_pending(H264Source *s);

// An IDR (or the intra picture decoding restarts at) of another size or
// format, decoded on the GPU when it can be (and the GPU may be used), else
// in software: decoding may move between them. Pictures of the old format
// may still wait for output or be on screen: software frames are replaced as
// their surfaces come free (decode_picture), and the GPU's old texture array
// is kept until its pictures are released (release_retired).
static bool switch_format(H264Source *s, int sps_id)
{
    const H264Sps *sps = &s->ps->sps[sps_id];
    char err[160];
    bool gpu = s->hw_ok && !gpu_why(s, sps), was_software = s->software;
    end_pending(s); // a first field without its second ends where it was decoded
    if (gpu) {
        if (!retire_gpu_surfaces(s))
            return false;
        if (!gpu_decoder_for(s, sps, err, sizeof(err))) { // the GPU can't after all: software from now on
            rt_log("h264: %s; using the software decoder", err);
            s->hw_ok = gpu = false;
        }
    }
    if (!gpu) {
        const char *why = unsupported(sps, true);
        if (why) {
            rt_log("h264: the stream changes to %s, which is not supported", why);
            return false;
        }
        if (!was_software) { // the GPU decoder goes; its surfaces stay while pictures in them are out
            if (!retire_gpu_surfaces(s))
                return false;
            gpu_destroy(&s->gpu);
        }
        if (!s->sw && !(s->sw = h264_sw_create(media_decode_threads))) {
            rt_log("h264: cannot start the software decoder");
            return false;
        }
        s->surface_count = s->pool.count =
            RT_MAX(was_software ? s->surface_count : 0, pool_size(sps, h264_sw_threads(s->sw)));
    }
    s->software = !gpu;
    s->base.backend = s->software ? "GVG H.264 (software)" : "GVG H.264 (D3D11)";
    s->base.hardware = !s->software;
    s->sps_id = sps_id;
    s->dec_width = sps->width;
    s->dec_height = sps->height;
    s->dec = dec_format(sps);
    rt_log("h264: an IDR changes the picture format%s", was_software == s->software ? ""
                                                        : s->software ? ", decoded in software"
                                                                      : ", decoded on the GPU");
    set_format(s, sps);
    return true;
}

// ---------------------------------------------------------------------------
// Reference pictures (8.2.4, 8.2.5)

static void ref_remove(H264Source *s, RefPic *r)
{
    if (r->used) {
        pool_unref(&s->pool, r->surface);
        r->used = false;
    }
    r->st = r->lt = 0;
}

// Fields of a frame store no longer references (both: the frame)
static void unmark(H264Source *s, RefPic *r, int fields, bool long_term)
{
    if (long_term)
        r->lt &= (uint8_t)~fields;
    else
        r->st &= (uint8_t)~fields;
    if (r->used && !r->st && !r->lt)
        ref_remove(s, r);
}

static void end_pending(H264Source *s);

static void reset_state(H264Source *s)
{
    end_pending(s); // (a first field without its second: finished, as later pictures and the pool wait on it)
    for (int i = 0; i < H264_MAX_DPB + 1; i++)
        ref_remove(s, &s->dpb[i]);
    for (int i = 0; i < s->out_count; i++)
        pool_unref(&s->pool, s->out[i].surface);
    s->out_count = 0;
    s->max_long_term_idx = -1;
    s->first_picture = true;
    s->lead_surface = -1;
    s->lead_start = false;
    s->eof = false;
}

// FrameNumWrap (8-27): frame_num relative to the current picture's.
static int32_t frame_num_wrap(const RefPic *r, uint32_t cur_frame_num, uint32_t max_frame_num)
{
    return r->frame_num > cur_frame_num ? (int32_t)r->frame_num - (int32_t)max_frame_num : (int32_t)r->frame_num;
}

// Sliding window marking (8.2.5.3): keep at most max_num_ref_frames - 1
// frames so the current one fits.
static void sliding_window(H264Source *s, const H264Sps *sps, uint32_t cur_frame_num)
{
    uint32_t max_frame_num = 1u << sps->log2_max_frame_num;
    for (;;) {
        int st = 0, lt = 0;
        RefPic *oldest = NULL;
        for (int i = 0; i < H264_MAX_DPB + 1; i++) {
            RefPic *r = &s->dpb[i];
            if (!r->used)
                continue;
            lt += r->lt != 0;
            if (!r->st)
                continue;
            st++;
            if (!oldest || frame_num_wrap(r, cur_frame_num, max_frame_num)
                               < frame_num_wrap(oldest, cur_frame_num, max_frame_num))
                oldest = r;
        }
        if (st + lt < RT_MAX((int)sps->max_num_ref_frames, 1) || !oldest)
            return;
        unmark(s, oldest, FRAME, false);
    }
}

static RefPic *free_slot(H264Source *s, const H264Sps *sps, uint32_t cur_frame_num)
{
    for (int i = 0; i < H264_MAX_DPB + 1; i++)
        if (!s->dpb[i].used)
            return &s->dpb[i];
    // A damaged stream kept too many references: drop the oldest short-term one.
    uint32_t max_frame_num = 1u << sps->log2_max_frame_num;
    RefPic *victim = NULL;
    for (int i = 0; i < H264_MAX_DPB + 1; i++) {
        RefPic *r = &s->dpb[i];
        if (!victim || (r->st && (!victim->st || frame_num_wrap(r, cur_frame_num, max_frame_num)
                                                     < frame_num_wrap(victim, cur_frame_num, max_frame_num))))
            victim = r;
    }
    ref_remove(s, victim);
    return victim;
}

// Adaptive marking (8.2.5.4). Returns true if the current picture became a
// long-term reference (MMCO 6); sets *mmco5.
static bool apply_mmco(H264Source *s, const H264SliceHeader *sh, uint32_t max_frame_num, int structure,
                       const RefPic *cur_store, int32_t *cur_lt_idx, bool *mmco5)
{
    bool cur_long = false, field = structure != FRAME;
    int32_t cur_pic_num = field ? 2 * (int32_t)sh->frame_num + 1 : (int32_t)sh->frame_num; // CurrPicNum (7-..)
    for (int k = 0; k < sh->mmco_count; k++) {
        const H264Mmco *m = &sh->mmco[k];
        int32_t pic_num_x = cur_pic_num - (int32_t)(m->difference_of_pic_nums_minus1 + 1);
        switch (m->op) {
        case 1: // a short-term picture -> unused
        case 3: // -> long-term
            for (int i = 0; i < H264_MAX_DPB + 1; i++) {
                RefPic *r = &s->dpb[i];
                if (!r->used || !r->st)
                    continue;
                int32_t wrap = frame_num_wrap(r, sh->frame_num, max_frame_num);
                int which = 0; // the fields picNumX names: PicNum 2 FrameNumWrap + 1 for the same parity, 2 FrameNumWrap the other
                if (!field && r->st == FRAME && wrap == pic_num_x)
                    which = FRAME;
                for (int f = TOP; field && f <= BOTTOM && !which; f++)
                    if ((r->st & f) && 2 * wrap + (f == structure) == pic_num_x)
                        which = f;
                if (!which)
                    continue;
                if (m->op == 1) {
                    unmark(s, r, which, false);
                } else {
                    int32_t idx = (int32_t)m->long_term_frame_idx;
                    for (int j = 0; j < H264_MAX_DPB + 1; j++) // the index's holder elsewhere loses it
                        if (&s->dpb[j] != r && s->dpb[j].used && s->dpb[j].lt && s->dpb[j].long_term_idx == idx)
                            unmark(s, &s->dpb[j], FRAME, true);
                    if (r->lt && r->long_term_idx != idx) // its other field, long-term under another index
                        unmark(s, r, FRAME, true);
                    r->st &= (uint8_t)~which;
                    r->lt |= (uint8_t)which;
                    r->long_term_idx = idx;
                }
                break;
            }
            break;
        case 2: // a long-term picture -> unused (LongTermPicNum: 2 LongTermFrameIdx + 1 for the same parity)
            for (int i = 0; i < H264_MAX_DPB + 1; i++) {
                RefPic *r = &s->dpb[i];
                if (!r->used || !r->lt)
                    continue;
                if (!field && r->lt == FRAME && r->long_term_idx == (int32_t)m->long_term_pic_num) {
                    unmark(s, r, FRAME, true);
                    break;
                }
                for (int f = TOP; field && f <= BOTTOM; f++)
                    if ((r->lt & f) && 2 * r->long_term_idx + (f == structure) == (int32_t)m->long_term_pic_num) {
                        unmark(s, r, f, true);
                        break;
                    }
            }
            break;
        case 4: // new MaxLongTermFrameIdx
            s->max_long_term_idx = (int32_t)m->max_long_term_frame_idx_plus1 - 1;
            for (int i = 0; i < H264_MAX_DPB + 1; i++)
                if (s->dpb[i].used && s->dpb[i].lt && s->dpb[i].long_term_idx > s->max_long_term_idx)
                    unmark(s, &s->dpb[i], FRAME, true);
            break;
        case 5: // everything -> unused
            for (int i = 0; i < H264_MAX_DPB + 1; i++)
                ref_remove(s, &s->dpb[i]);
            s->max_long_term_idx = -1;
            *mmco5 = true;
            break;
        case 6: // the current picture -> long-term (its own frame's other field keeps the index)
            for (int i = 0; i < H264_MAX_DPB + 1; i++)
                if (&s->dpb[i] != cur_store && s->dpb[i].used && s->dpb[i].lt
                    && s->dpb[i].long_term_idx == (int32_t)m->long_term_frame_idx)
                    unmark(s, &s->dpb[i], FRAME, true);
            cur_long = true;
            *cur_lt_idx = (int32_t)m->long_term_frame_idx;
            break;
        }
    }
    return cur_long;
}

// ---------------------------------------------------------------------------
// Picture order count (8.2.1)

typedef struct Poc {
    int32_t top, bottom;
    int32_t msb;          // PicOrderCntMsb (type 0)
    int32_t frame_num_offset; // FrameNumOffset (types 1, 2)
} Poc;

static Poc compute_poc(H264Source *s, const H264Sps *sps, const H264SliceHeader *sh)
{
    Poc p = { 0, 0, 0, 0 };
    bool idr = sh->nal_type == H264_NAL_IDR, field = sh->field_pic, bottom = field && sh->bottom_field;
    uint32_t max_frame_num = 1u << sps->log2_max_frame_num;
    if (sps->poc_type == 0) {
        int32_t prev_msb = idr ? 0 : s->prev_poc_msb, prev_lsb = idr ? 0 : s->prev_poc_lsb;
        int32_t max_lsb = 1 << sps->log2_max_poc_lsb, lsb = (int32_t)sh->poc_lsb;
        if (lsb < prev_lsb && prev_lsb - lsb >= max_lsb / 2)
            p.msb = prev_msb + max_lsb;
        else if (lsb > prev_lsb && lsb - prev_lsb > max_lsb / 2)
            p.msb = prev_msb - max_lsb;
        else
            p.msb = prev_msb;
        if (bottom) { // a bottom field's own count (8-5)
            p.bottom = p.msb + lsb;
        } else {
            p.top = p.msb + lsb;
            if (!field)
                p.bottom = p.top + sh->delta_poc_bottom;
        }
        return p;
    }
    int32_t prev_offset = s->prev_mmco5 ? 0 : s->prev_frame_num_offset;
    if (idr)
        p.frame_num_offset = 0;
    else if (s->prev_frame_num > sh->frame_num)
        p.frame_num_offset = prev_offset + (int32_t)max_frame_num;
    else
        p.frame_num_offset = prev_offset;
    if (sps->poc_type == 1) {
        int32_t n = sps->num_ref_frames_in_poc_cycle;
        int32_t abs_frame_num = n ? p.frame_num_offset + (int32_t)sh->frame_num : 0;
        if (sh->nal_ref_idc == 0 && abs_frame_num > 0)
            abs_frame_num--;
        int32_t expected = 0;
        if (abs_frame_num > 0) {
            int32_t delta_cycle = 0;
            for (int i = 0; i < n; i++)
                delta_cycle += sps->offset_for_ref_frame[i];
            int32_t cycles = (abs_frame_num - 1) / n, in_cycle = (abs_frame_num - 1) % n;
            expected = cycles * delta_cycle;
            for (int i = 0; i <= in_cycle; i++)
                expected += sps->offset_for_ref_frame[i];
        }
        if (sh->nal_ref_idc == 0)
            expected += sps->offset_for_non_ref_pic;
        if (!field) {
            p.top = expected + sh->delta_poc[0];
            p.bottom = p.top + sps->offset_for_top_to_bottom_field + sh->delta_poc[1];
        } else if (!bottom) {
            p.top = expected + sh->delta_poc[0];
        } else {
            p.bottom = expected + sps->offset_for_top_to_bottom_field + sh->delta_poc[0];
        }
    } else {
        int32_t t = idr ? 0 : 2 * (p.frame_num_offset + (int32_t)sh->frame_num) - (sh->nal_ref_idc == 0);
        if (!bottom)
            p.top = t;
        if (!field || bottom)
            p.bottom = t;
    }
    return p;
}

// Frames missing from frame_num (8.2.5.2) become "non-existing" short-term
// references, so the sliding window and the reference lists come out right.
static void fill_frame_num_gap(H264Source *s, const H264Sps *sps, const H264SliceHeader *sh)
{
    uint32_t max_frame_num = 1u << sps->log2_max_frame_num;
    if (sh->nal_type == H264_NAL_IDR || sh->frame_num == s->prev_ref_frame_num
        || sh->frame_num == (s->prev_ref_frame_num + 1) % max_frame_num)
        return;
    const RefPic *last = NULL; // non-existing frames borrow a real frame's surface
    for (int i = 0; i < H264_MAX_DPB + 1; i++)
        if (s->dpb[i].used && !s->dpb[i].non_existing
            && (!last || frame_num_wrap(&s->dpb[i], sh->frame_num, max_frame_num)
                             > frame_num_wrap(last, sh->frame_num, max_frame_num)))
            last = &s->dpb[i];
    if (!last)
        return;
    int surface = last->surface;
    uint32_t missing = (sh->frame_num + max_frame_num - s->prev_ref_frame_num - 1) % max_frame_num;
    static int logged;
    if (!sps->gaps_in_frame_num_allowed && logged++ < 5)
        rt_log("h264: %u frames missing before frame_num %u", missing, sh->frame_num);
    // Only the last max_num_ref_frames can survive the sliding window.
    uint32_t skip = missing > sps->max_num_ref_frames ? missing - sps->max_num_ref_frames : 0;
    for (uint32_t k = skip; k < missing; k++) {
        uint32_t fn = (s->prev_ref_frame_num + 1 + k) % max_frame_num;
        H264SliceHeader gap = *sh;
        gap.frame_num = fn;
        gap.nal_ref_idc = 1;
        gap.nal_type = H264_NAL_SLICE;
        gap.delta_poc[0] = gap.delta_poc[1] = 0;
        Poc poc = compute_poc(s, sps, &gap);
        sliding_window(s, sps, fn);
        RefPic *r = free_slot(s, sps, fn);
        r->used = true;
        r->st = FRAME;
        r->lt = 0;
        r->non_existing = true;
        r->frame_num = fn;
        r->poc_top = poc.top;
        r->poc_bottom = poc.bottom;
        r->surface = surface;
        pool_ref(&s->pool, surface);
        s->prev_frame_num = fn;
        s->prev_frame_num_offset = poc.frame_num_offset;
        s->prev_mmco5 = false;
    }
    s->prev_ref_frame_num = (sh->frame_num + max_frame_num - 1) % max_frame_num;
}

// ---------------------------------------------------------------------------
// DXVA parameters

static void fill_pic_params(H264Source *s, const H264Sps *sps, const H264Pps *pps, const H264SliceHeader *sh,
                            int surface, const Poc *poc, int structure)
{
    DXVA_PicParams_H264 *pp = &s->pp;
    memset(pp, 0, sizeof(*pp));
    pp->wFrameWidthInMbsMinus1 = (USHORT)(sps->width_mbs - 1);
    pp->wFrameHeightInMbsMinus1 = (USHORT)(sps->height_mbs - 1);
    pp->CurrPic.Index7Bits = (UCHAR)surface;
    pp->CurrPic.AssociatedFlag = structure == BOTTOM;
    pp->num_ref_frames = sps->max_num_ref_frames;
    pp->field_pic_flag = sh->field_pic;
    pp->MbaffFrameFlag = sps->mbaff && !sh->field_pic;
    pp->residual_colour_transform_flag = sps->separate_colour_plane;
    pp->sp_for_switch_flag = sh->sp_for_switch;
    pp->chroma_format_idc = sps->chroma_format_idc;
    pp->RefPicFlag = sh->nal_ref_idc != 0;
    pp->constrained_intra_pred_flag = pps->constrained_intra_pred;
    pp->weighted_pred_flag = pps->weighted_pred;
    pp->weighted_bipred_idc = pps->weighted_bipred_idc;
    pp->MbsConsecutiveFlag = 1;
    pp->frame_mbs_only_flag = sps->frame_mbs_only;
    pp->transform_8x8_mode_flag = pps->transform_8x8_mode;
    pp->MinLumaBipredSize8x8Flag = sps->level_idc >= 31;
    pp->IntraPicFlag = s->all_intra;
    pp->bit_depth_luma_minus8 = (UCHAR)(sps->bit_depth_luma - 8);
    pp->bit_depth_chroma_minus8 = (UCHAR)(sps->bit_depth_chroma - 8);
    pp->Reserved16Bits = 3; // what drivers expect in practice
    pp->StatusReportFeedbackNumber = ++s->report_id;
    pp->CurrFieldOrderCnt[0] = (structure & TOP) ? poc->top : 0; // a field's own count only
    pp->CurrFieldOrderCnt[1] = (structure & BOTTOM) ? poc->bottom : 0;
    for (int i = 0; i < 16; i++)
        pp->RefFrameList[i].bPicEntry = 0xff;
    int n = 0;
    for (int i = 0; i < H264_MAX_DPB + 1 && n < 16; i++) {
        const RefPic *r = &s->dpb[i];
        if (!r->used)
            continue;
        int fields = r->st | r->lt;
        pp->RefFrameList[n].Index7Bits = (UCHAR)r->surface;
        pp->RefFrameList[n].AssociatedFlag = r->lt != 0;
        pp->FieldOrderCntList[n][0] = (fields & TOP) ? r->poc_top : 0;
        pp->FieldOrderCntList[n][1] = (fields & BOTTOM) ? r->poc_bottom : 0;
        pp->FrameNumList[n] = (USHORT)(r->lt ? (uint32_t)r->long_term_idx : r->frame_num);
        pp->UsedForReferenceFlags |= (UINT)fields << (2 * n);
        if (r->non_existing)
            pp->NonExistingFrameFlags |= (USHORT)(1u << n);
        n++;
    }
    pp->pic_init_qs_minus26 = (CHAR)(pps->pic_init_qs - 26);
    pp->chroma_qp_index_offset = pps->chroma_qp_index_offset;
    pp->second_chroma_qp_index_offset = pps->second_chroma_qp_index_offset;
    pp->ContinuationFlag = 1;
    pp->pic_init_qp_minus26 = (CHAR)(pps->pic_init_qp - 26);
    pp->num_ref_idx_l0_active_minus1 = (UCHAR)(pps->num_ref_idx_default[0] - 1);
    pp->num_ref_idx_l1_active_minus1 = (UCHAR)(pps->num_ref_idx_default[1] - 1);
    pp->frame_num = (USHORT)sh->frame_num;
    pp->log2_max_frame_num_minus4 = (UCHAR)(sps->log2_max_frame_num - 4);
    pp->pic_order_cnt_type = sps->poc_type;
    if (sps->poc_type == 0)
        pp->log2_max_pic_order_cnt_lsb_minus4 = (UCHAR)(sps->log2_max_poc_lsb - 4);
    pp->delta_pic_order_always_zero_flag = sps->delta_pic_order_always_zero;
    pp->direct_8x8_inference_flag = sps->direct_8x8_inference;
    pp->entropy_coding_mode_flag = pps->cabac;
    pp->pic_order_present_flag = pps->bottom_field_pic_order_in_frame_present;
    pp->num_slice_groups_minus1 = (UCHAR)(pps->num_slice_groups - 1);
    pp->slice_group_map_type = pps->slice_group_map_type;
    pp->deblocking_filter_control_present_flag = pps->deblocking_filter_control_present;
    pp->redundant_pic_cnt_present_flag = pps->redundant_pic_cnt_present;
    if (pps->slice_group_change_rate)
        pp->slice_group_change_rate_minus1 = (USHORT)(pps->slice_group_change_rate - 1);

    uint8_t l4[6][16], l8[6][64];
    h264_scaling_lists(sps, pps, l4, l8);
    memcpy(s->qm.bScalingLists4x4, l4, sizeof(s->qm.bScalingLists4x4));
    memcpy(s->qm.bScalingLists8x8[0], l8[0], 64);
    memcpy(s->qm.bScalingLists8x8[1], l8[1], 64);
}

// Submit one picture to the GPU: its slices (not data partitions, which DXVA lacks), each after a start code,
// into one bitstream buffer (padded to 128 bytes: the padding belongs to the last slice).
static HRESULT submit_picture(H264Source *s, int surface)
{
    s->bitstream_size = 0;
    s->gpu_slice_count = 0;
    for (int i = 0; i < s->slice_count; i++) {
        int type = s->nals[i].data[0] & 31;
        if (type != H264_NAL_SLICE && type != H264_NAL_IDR)
            continue;
        size_t len = s->nals[i].size, need = s->bitstream_size + 3 + len + 128;
        if (need > s->bitstream_cap) {
            uint8_t *grown = rt_alloc(need * 2);
            if (!grown)
                return E_OUTOFMEMORY;
            memcpy(grown, s->bitstream, s->bitstream_size);
            rt_free(s->bitstream);
            s->bitstream = grown;
            s->bitstream_cap = need * 2;
        }
        DXVA_Slice_H264_Short *slice = &s->slices[s->gpu_slice_count++];
        slice->BSNALunitDataLocation = (UINT)s->bitstream_size;
        slice->SliceBytesInBuffer = (UINT)(3 + len);
        slice->wBadSliceChopping = 0;
        uint8_t *dst = s->bitstream + s->bitstream_size;
        dst[0] = 0;
        dst[1] = 0;
        dst[2] = 1; // start code
        memcpy(dst + 3, s->nals[i].data, len);
        s->bitstream_size += 3 + len;
    }
    if (!s->gpu_slice_count)
        return E_FAIL;
    size_t padded = (s->bitstream_size + 127) & ~(size_t)127;
    memset(s->bitstream + s->bitstream_size, 0, padded - s->bitstream_size);
    s->slices[s->gpu_slice_count - 1].SliceBytesInBuffer += (UINT)(padded - s->bitstream_size);
    GpuBuffer b[4] = {
        { D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &s->pp, sizeof(s->pp) },
        { D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &s->qm, sizeof(s->qm) },
        { D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, s->slices,
          (UINT)(s->gpu_slice_count * sizeof(DXVA_Slice_H264_Short)) },
        { D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, s->bitstream, (UINT)padded },
    };
    return gpu_submit(&s->gpu, surface, b, 4);
}

// ---------------------------------------------------------------------------
// Decoding process

// A software decoding thread finished the picture in surface `tag`.
static void picture_done(void *user, int tag)
{
    H264Source *s = user;
    int held[H264_MAX_DPB + 2], n = s->held_count[tag];
    memcpy(held, s->held[tag], (size_t)n * sizeof(int)); // the surface may be reused once released
    for (int i = 0; i < n; i++)
        pool_unref(&s->pool, held[i]);
}

// Hand the picture to the software decoder with the reference frames as they
// are before this picture's marking.
static void submit_sw(H264Source *s, const H264SliceHeader *sh, int surface, const Poc *poc, int structure, bool second)
{
    H264SwRef refs[H264_MAX_DPB];
    int tag = 2 * surface + second, n = 0, *held = s->held[tag], n_held = 0;
    held[n_held++] = surface;
    for (int i = 0; i < H264_MAX_DPB + 1 && n < H264_MAX_DPB; i++) {
        const RefPic *r = &s->dpb[i];
        if (!r->used)
            continue;
        int fields = r->st | r->lt;
        refs[n].frame = s->frames[r->surface];
        refs[n].frame_num = r->frame_num;
        refs[n].long_term = r->lt != 0;
        refs[n].long_term_idx = r->long_term_idx;
        refs[n].fields = (uint8_t)fields;
        refs[n].poc_field[0] = r->poc_top;
        refs[n].poc_field[1] = r->poc_bottom;
        refs[n].poc = fields == FRAME ? RT_MIN(r->poc_top, r->poc_bottom) : fields == TOP ? r->poc_top : r->poc_bottom;
        n++;
        held[n_held++] = r->surface;
    }
    s->held_count[tag] = n_held;
    for (int i = 0; i < n_held; i++)
        pool_ref(&s->pool, held[i]);
    // the frame's counts as far as decoded: a first field's own stands for both
    int32_t own = structure == BOTTOM ? poc->bottom : structure == TOP ? poc->top : RT_MIN(poc->top, poc->bottom);
    int32_t top = structure == FRAME ? poc->top : structure == TOP ? poc->top : second ? s->pend_poc_top : own;
    int32_t bottom = structure == FRAME ? poc->bottom : structure == BOTTOM ? poc->bottom : second ? s->pend_poc_bottom : own;
    H264SwPicture pic = { .ps = s->ps, .pps_id = sh->pps_id, .structure = structure, .second_field = second,
                          .poc = own, .poc_field = { top, bottom }, .frame_num = sh->frame_num,
                          .out = s->frames[surface], .refs = refs, .ref_count = n, .nals = s->nals,
                          .nal_count = s->slice_count, .display = true, .done = picture_done, .user = s, .tag = tag };
    h264_sw_submit(s->sw, &pic);
}

// Pick the next picture in output order: once more pictures wait than the
// stream may reorder, or unconditionally when flushing. -1 if none.
static int next_output(H264Source *s, bool flush)
{
    int reorder = s->surface_count ? (int)s->ps->sps[s->sps_id].max_num_reorder_frames : 0, ready = 0;
    for (int i = 0; i < s->out_count; i++)
        ready += !s->out[i].waiting || flush;
    if (ready == 0 || (!flush && ready <= reorder))
        return -1;
    int best = -1;
    for (int i = 0; i < s->out_count; i++) {
        const OutPic *a = &s->out[i];
        if (a->waiting && !flush)
            continue;
        if (best < 0 || a->cvs < s->out[best].cvs || (a->cvs == s->out[best].cvs && a->poc < s->out[best].poc))
            best = i;
    }
    return best;
}

// The first field waiting won't get its second: it goes out as it is
static void end_pending(H264Source *s)
{
    if (!s->field_pending)
        return;
    s->field_pending = false;
    if (s->software && s->frames[s->pend_surface]) // (its other lines left as they are)
        h264_sw_end_field(s->frames[s->pend_surface], s->pend_structure);
    for (int i = 0; i < s->out_count; i++)
        if (s->out[i].surface == s->pend_surface)
            s->out[i].waiting = false;
}

// Decode the picture whose slices were collected by decode_sample.
static bool decode_picture(H264Source *s, int64_t pts)
{
    const H264SliceHeader *sh = &s->sh;
    const H264Pps *pps = &s->ps->pps[sh->pps_id];
    const H264Sps *sps = &s->ps->sps[pps->sps_id];
    bool idr = sh->nal_type == H264_NAL_IDR;

    // Start at an IDR picture, or at an intra picture after a seek.
    if (s->first_picture && !idr && !s->all_intra)
        return true;
    // The decoder's surfaces are made for one format, compared by value: an SPS may come again with the same id
    // and another size.
    DecFormat want = dec_format(sps);
    if (!s->surface_count) {
        char err[160];
        if (!s->software && !create_decoder(s, pps->sps_id, err, sizeof(err))) { // as h264_open_video does
            rt_log("h264: %s; using the software decoder", err);
            s->software = true;
            s->hw_ok = gpu_why(s, sps) != NULL; // (a GPU without the decoder won't do a later sequence either)
            s->base.backend = "GVG H.264 (software)";
            s->base.hardware = false;
        }
        if (s->software && !s->sw && !create_decoder(s, pps->sps_id, err, sizeof(err))) {
            rt_log("h264: %s", err);
            return false;
        }
    } else if (memcmp(&want, &s->dec, sizeof(want))) {
        if (!idr && !s->first_picture) { // (an SPS takes effect at an IDR; after a seek, at the intra picture we start at)
            rt_log("h264: the picture format changes without an IDR");
            return false;
        }
        if (!switch_format(s, pps->sps_id))
            return false;
    }
    if (pps->sps_id != s->sps_id) {
        const char *why = unsupported(sps, s->software);
        if (why) {
            rt_log("h264: %s is not supported", why);
            return false;
        }
        s->sps_id = pps->sps_id;
    }
    if (!s->software && !s->gpu_warned
        && (pps->num_slice_groups > 1 || sh->slice_type == H264_SLICE_SP || sh->slice_type == H264_SLICE_SI)) {
        s->gpu_warned = true; // (only parameter sets after the decoder was made can bring them to the GPU)
        rt_log("h264: slice groups or SP/SI slices on the GPU, which decodes them wrongly");
    }
    if (s->first_picture && !idr) { // intra picture: no references to miss
        s->lead_start = true;
        for (int i = 0; i < H264_MAX_DPB + 1; i++)
            ref_remove(s, &s->dpb[i]);
        s->prev_ref_frame_num = sh->frame_num;
        s->prev_frame_num = sh->frame_num;
        s->prev_poc_msb = 0;
        s->prev_poc_lsb = (int32_t)sh->poc_lsb;
    }
    // A field: the second of the frame whose first came just before (same frame_num, the other parity), or a
    // first one
    int structure = !sh->field_pic ? FRAME : sh->bottom_field ? BOTTOM : TOP;
    bool second = structure != FRAME && s->field_pending && s->pend_structure != structure
               && s->pend_frame_num == sh->frame_num && !idr;
    if (!second)
        end_pending(s);
    if (s->first_picture || idr)
        s->cvs++;
    s->first_picture = false;
    if (idr) {
        for (int i = 0; i < H264_MAX_DPB + 1; i++)
            ref_remove(s, &s->dpb[i]);
        s->max_long_term_idx = -1;
        s->prev_ref_frame_num = 0;
    } else if (!second) {
        fill_frame_num_gap(s, sps, sh);
    }

    Poc poc = compute_poc(s, sps, sh);
    int surface = second ? s->pend_surface : pool_acquire(&s->pool);
    if (surface < 0)
        return false;
    // Nothing holds a newly acquired surface: a software frame of an earlier format (or none yet) is made anew; a
    // GPU surface takes the current texture array's slice.
    if (!second && s->software) {
        s->slot_tex[surface] = NULL;
        if (!frame_fits(s->frames[surface], sps)) {
            h264_sw_frame_free(s->frames[surface]);
            s->frames[surface] = h264_sw_frame_alloc(sps);
            if (!s->frames[surface]) {
                pool_unref(&s->pool, surface);
                return false;
            }
        }
    } else if (!second) {
        s->slot_tex[surface] = s->gpu.surfaces;
        h264_sw_frame_free(s->frames[surface]); // (one from software decoding before)
        s->frames[surface] = NULL;
    }
    if (s->software) {
        submit_sw(s, sh, surface, &poc, structure, second);
    } else {
        fill_pic_params(s, sps, pps, sh, surface, &poc, structure);
        HRESULT hr = submit_picture(s, surface);
        if (FAILED(hr)) {
            static int logged;
            if (logged++ < 5)
                rt_log("h264: decode of frame_num %u failed (0x%08lx)", sh->frame_num, (unsigned long)hr);
            if (second)
                end_pending(s);
            else
                pool_unref(&s->pool, surface);
            return false;
        }
    }

    // Reference marking (8.2.5), then the POC state for the next picture. The second field of a reference
    // pair joins its first's frame store (no sliding window for it, 8.2.5.3).
    uint32_t max_frame_num = 1u << sps->log2_max_frame_num;
    bool mmco5 = false, long_term = false;
    int32_t lt_idx = 0;
    RefPic *pair = second && s->pend_store && s->pend_store->used && s->pend_store->surface == surface ? s->pend_store : NULL;
    if (sh->nal_ref_idc) {
        if (idr) {
            long_term = sh->long_term_reference;
            s->max_long_term_idx = long_term ? 0 : -1;
        } else if (sh->adaptive_marking) {
            long_term = apply_mmco(s, sh, max_frame_num, structure, pair, &lt_idx, &mmco5);
        } else if (!(pair && pair->st)) {
            sliding_window(s, sps, sh->frame_num);
        }
    }
    if (pair && !pair->used)
        pair = NULL; // (its first field was marked unused just now)
    int32_t own_poc = structure == BOTTOM ? poc.bottom : structure == TOP ? poc.top : RT_MIN(poc.top, poc.bottom);
    if (mmco5) { // the picture now counts as POC 0 of a new sequence
        if (structure == FRAME) {
            int32_t temp = RT_MIN(poc.top, poc.bottom);
            poc.top -= temp;
            poc.bottom -= temp;
        } else if (structure == TOP) {
            poc.top = 0;
        } else {
            poc.bottom = 0;
        }
        own_poc = 0;
        s->cvs++;
    }
    if (sh->nal_ref_idc) {
        RefPic *r = pair;
        if (!r) {
            r = free_slot(s, sps, sh->frame_num);
            r->used = true;
            r->st = r->lt = 0;
            r->poc_top = r->poc_bottom = 0;
            r->surface = surface;
            pool_ref(&s->pool, surface);
        }
        if (long_term)
            r->lt |= (uint8_t)structure;
        else
            r->st |= (uint8_t)structure;
        r->long_term_idx = long_term ? lt_idx : r->long_term_idx;
        r->non_existing = false;
        r->frame_num = mmco5 ? 0 : sh->frame_num;
        if (structure & TOP)
            r->poc_top = poc.top;
        if (structure & BOTTOM)
            r->poc_bottom = poc.bottom;
        s->prev_ref_frame_num = r->frame_num;
        if (sps->poc_type == 0) {
            s->prev_poc_msb = mmco5 ? 0 : poc.msb;
            s->prev_poc_lsb = mmco5 ? (structure == BOTTOM ? 0 : poc.top) : (int32_t)sh->poc_lsb;
        }
        if (structure != FRAME && !second)
            s->pend_store = r;
    } else if (structure != FRAME && !second) {
        s->pend_store = NULL;
    }
    s->prev_frame_num = mmco5 ? 0 : sh->frame_num;
    s->prev_frame_num_offset = poc.frame_num_offset;
    s->prev_mmco5 = mmco5;

    // The picture waits for output (the queue owns the reference from pool_acquire); a second field completes
    // its frame's place in the queue.
    if (second) {
        s->field_pending = false;
        int32_t other = structure == BOTTOM ? s->pend_poc_top : s->pend_poc_bottom;
        for (int i = 0; i < s->out_count; i++)
            if (s->out[i].surface == surface && s->out[i].waiting) {
                s->out[i].waiting = false;
                s->out[i].poc = mmco5 ? own_poc : RT_MIN(own_poc, other);
            }
        return true;
    }
    if (s->out_count < MAX_OUTPUT) {
        OutPic *o = &s->out[s->out_count++];
        if (s->lead_start) {
            s->lead_surface = surface;
            s->lead_cvs = s->cvs;
            s->lead_start = false;
        }
        o->cvs = s->cvs;
        o->poc = own_poc;
        o->surface = surface;
        o->pts = pts;
        o->duration = s->frame_duration;
        o->waiting = structure != FRAME;
        o->order = sps->frame_mbs_only ? 0 : structure == BOTTOM ? 2 : structure == TOP ? 1 : poc.top <= poc.bottom ? 1 : 2;
        o->format = s->format;
        o->texture = s->software ? NULL : s->gpu.surfaces;
    } else { // (hv_read keeps room, so only a stream that never lets pictures out gets here)
        static int logged;
        if (logged++ < 5)
            rt_log("h264: output queue full, picture POC %d dropped", own_poc);
        pool_unref(&s->pool, surface);
        return true;
    }
    if (structure != FRAME) {
        s->field_pending = true;
        s->pend_structure = structure;
        s->pend_surface = surface;
        s->pend_frame_num = sh->frame_num;
        s->pend_poc_top = poc.top;
        s->pend_poc_bottom = poc.bottom;
    }
    return true;
}

static void handle_parameter_set(H264Source *s, const uint8_t *nal, size_t size, int type)
{
    if (size > s->rbsp_cap) {
        rt_free(s->rbsp);
        s->rbsp_cap = size + 4096;
        s->rbsp = rt_alloc(s->rbsp_cap);
    }
    size_t n = bits_unescape(nal, size, s->rbsp);
    bool ok = type == H264_NAL_SPS ? h264_parse_sps(s->ps, s->rbsp, n) : h264_parse_pps(s->ps, s->rbsp, n);
    if (!ok)
        rt_log("h264: could not parse %s", type == H264_NAL_SPS ? "SPS" : "PPS");
}

static bool parse_slice_header(H264Source *s, const uint8_t *nal, size_t size, H264SliceHeader *sh)
{
    // The header sits in the first few hundred bytes; fall back to the whole NAL.
    for (size_t take = RT_MIN(size, (size_t)1024);; take = size) {
        if (take > s->rbsp_cap) {
            rt_free(s->rbsp);
            s->rbsp_cap = take + 4096;
            s->rbsp = rt_alloc(s->rbsp_cap);
        }
        size_t n = bits_unescape(nal, take, s->rbsp);
        if (h264_parse_slice_header(s->ps, s->rbsp, n, sh))
            return true;
        if (take == size)
            return false;
    }
}

// A slice NAL whose first_mb_in_slice is 0: a picture's first (arbitrary slice order aside)
static bool starts_picture(const uint8_t *nal, size_t size)
{
    return size >= 2 && (nal[1] & 0x80);
}

static bool parse_pic_id(H264Source *s, const uint8_t *nal, size_t size, H264PicId *id)
{
    size_t take = RT_MIN(size, (size_t)64); // (unescaped, the fields fit in fewer)
    if (take > s->rbsp_cap) {
        rt_free(s->rbsp);
        s->rbsp_cap = take + 4096;
        s->rbsp = rt_alloc(s->rbsp_cap);
    }
    return h264_parse_pic_id(s->ps, s->rbsp, bits_unescape(nal, take, s->rbsp), id);
}

// slice_type of a slice NAL without parsing the whole header.
static int peek_slice_type(const uint8_t *nal, size_t size)
{
    uint8_t buf[16];
    size_t n = bits_unescape(nal + 1, RT_MIN(size - 1, sizeof(buf)), buf);
    Bits b;
    bits_init(&b, buf, n);
    bits_ue(&b); // first_mb_in_slice
    return (int)(bits_ue(&b) % 5);
}

// One MP4 sample is one access unit or more: parameter sets, SEI and the slices of a picture (interlaced
// video: often of both fields, each a picture, its first slice starting at macroblock 0).
static bool decode_sample(H264Source *s, const uint8_t *data, uint32_t size, int64_t pts)
{
    s->bitstream_size = 0;
    s->slice_count = 0;
    s->all_intra = true;
    bool have_header = false, ok = true, end_of_sequence = false;
    int pictures = 0;
    const uint8_t *p = data, *end = data + size;
    int nls = s->nal_length_size;
    while (end - p >= nls) {
        uint32_t len = 0;
        for (int i = 0; i < nls; i++)
            len = len << 8 | *p++;
        if (len < 2 || len > (size_t)(end - p))
            break;
        const uint8_t *nal = p;
        p += len;
        int type = nal[0] & 31;
        if (type == H264_NAL_SPS || type == H264_NAL_PPS) {
            handle_parameter_set(s, nal, len, type);
            continue;
        }
        if (type == H264_NAL_END_SEQ || type == H264_NAL_END_STREAM) { // ends the sequence of the picture before it
            if (have_header)
                end_of_sequence = true;
            else
                s->first_picture = true;
            continue;
        }
        if (type == H264_NAL_DPB || type == H264_NAL_DPC) { // with the slice (partition A) before them
            if (have_header && s->slice_count < MAX_SLICES) {
                s->nals[s->slice_count].data = nal;
                s->nals[s->slice_count].size = len;
                s->slice_count++;
            }
            continue;
        }
        // (partitioned slices only in software: DXVA has no data partitioning, and only the Extended profile has it)
        if (type == H264_NAL_DPA && !s->software && !s->gpu_warned) {
            s->gpu_warned = true;
            rt_log("h264: data partitioning outside the Extended profile, on the GPU, which can't decode it");
        }
        if (type != H264_NAL_SLICE && type != H264_NAL_IDR && type != H264_NAL_DPA)
            continue;
        // The next picture (7.4.1.2.4): its first slice's header says so, or (arbitrary slice order: a picture's
        // first slice needn't start at macroblock 0) it is a second slice at macroblock 0. The one collected goes first.
        H264PicId id;
        bool id_ok = parse_pic_id(s, nal, len, &id);
        int plane_bit = 1 << (id.colour_plane_id & 3);
        if (have_header && (id_ok ? h264_new_picture(&s->pic_id, &id)
                                        || (id.first_mb == 0 && !id.redundant_pic_cnt && (s->has_mb0 & plane_bit))
                                  : starts_picture(nal, len))) {
            ok = decode_picture(s, pictures++ ? DEMUX_NO_PTS : pts) && ok;
            if (end_of_sequence) {
                s->first_picture = true;
                end_of_sequence = false;
            }
            s->bitstream_size = 0;
            s->slice_count = 0;
            s->all_intra = true;
            have_header = false;
        }
        if (!have_header) {
            if (!id_ok || !parse_slice_header(s, nal, len, &s->sh))
                return false;
            if (s->sh.redundant_pic_cnt)
                return ok; // redundant pictures are only for error recovery
            s->pic_id = id;
            s->has_mb0 = 0;
            have_header = true;
        }
        if (id_ok && id.first_mb == 0 && !id.redundant_pic_cnt)
            s->has_mb0 |= (uint8_t)plane_bit;
        if (!h264_slice_is_intra(peek_slice_type(nal, len)))
            s->all_intra = false;
        if (s->slice_count == MAX_SLICES)
            return false;
        // Decoded straight from the sample buffer: by the software decoder, or copied for the GPU's
        // (submit_picture), whichever the picture's format calls for.
        s->nals[s->slice_count].data = nal;
        s->nals[s->slice_count].size = len;
        s->slice_count++;
    }
    bool decoded = !have_header || decode_picture(s, pictures ? DEMUX_NO_PTS : pts);
    if (end_of_sequence)
        s->first_picture = true;
    return decoded && ok;
}

// ---------------------------------------------------------------------------
// VideoSource

static void hv_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((H264Source *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static MediaStatus hv_read(VideoSource *vs, VideoFrame *out)
{
    H264Source *s = (H264Source *)vs;
    memset(out, 0, sizeof(*out));
    if (s->retired_count)
        release_retired(s);
    for (;;) {
        int next = next_output(s, s->eof);
        // A software picture may still be decoding: keep the other threads
        // busy with the pictures after it before waiting for it, while there
        // is room for them. Later pictures can finish first and free their
        // threads, so without a bound the queue would fill up and drop
        // pictures (and the surfaces run out).
        if (next >= 0 && s->software && !s->out[next].texture && !s->eof
            && !h264_sw_finished(s->frames[s->out[next].surface]) && h264_sw_worker_idle(s->sw)
            && s->out_count + 2 <= MAX_OUTPUT && pool_free_count(&s->pool) >= 2)
            next = -1;
        if (next >= 0) {
            OutPic o = s->out[next];
            s->out[next] = s->out[--s->out_count];
            if (s->track->no_pts || o.pts == DEMUX_NO_PTS) { // frames are numbered in output order
                o.pts = s->track->no_pts || s->last_pts == DEMUX_NO_PTS ? s->next_pts : s->last_pts + o.duration;
                s->next_pts = o.pts + o.duration;
            }
            s->last_pts = o.pts;
            if (s->lead_surface >= 0 && o.cvs == s->lead_cvs) {
                if (o.surface != s->lead_surface) { // a leading picture, dropped (its time counted all the same)
                    if (!o.texture)
                        h264_sw_wait(s->frames[o.surface]);
                    pool_unref(&s->pool, o.surface);
                    continue;
                }
                s->lead_surface = -1;
            }
            out->pts = o.pts;
            out->duration = o.duration;
            out->format = o.format;
            out->format.interlaced = media_deinterlace ? o.order : 0;
            if (!o.texture) { // (decoded in software: by its own record, decoding may since have moved)
                const H264SwFrame *f = s->frames[o.surface];
                h264_sw_wait(f);
                out->plane[0] = f->out_y ? f->out_y : f->plane[0];
                out->pitch[0] = f->out_y ? f->out_pitch : f->stride[0];
                out->plane[1] = f->out_uv;
                out->pitch[1] = f->out_pitch;
                if (f->chroma >= 2) { // the 4:2:2 or 4:4:4 planes the picture above came from (gvg --compare --yuv)
                    for (int c = 0; c < 3; c++) {
                        out->full[c] = f->plane[c];
                        out->full_pitch[c] = f->stride[c] * f->bps;
                    }
                    out->full_bps = (uint8_t)f->bps;
                    out->full_chroma = (uint8_t)f->chroma;
                }
            } else {
                out->texture = o.texture;
                out->subresource = (UINT)o.surface;
            }
            out->priv[0] = s;
            out->priv[1] = (void *)(intptr_t)o.surface;
            return MEDIA_OK;
        }
        if (s->eof)
            return MEDIA_EOF;
        DemuxPacket pkt;
        if (!demux_read(s->dmx, &pkt)) {
            s->eof = true;
            end_pending(s); // (the last picture a first field without its second: it goes out as it is)
            continue;
        }
        if (s->track->no_pts && pkt.pts != DEMUX_NO_PTS)
            s->next_pts = pkt.pts;
        if (decode_sample(s, pkt.data, pkt.size, pkt.pts)) {
            s->bad_samples = 0;
        } else if (++s->bad_samples > 50) {
            rt_log("h264: too many undecodable pictures");
            return MEDIA_ERROR;
        }
    }
}

static bool hv_seek(VideoSource *vs, int64_t pts)
{
    H264Source *s = (H264Source *)vs;
    reset_state(s);
    return demux_seek(s->dmx, pts);
}

static void hv_close(VideoSource *vs)
{
    H264Source *s = (H264Source *)vs;
    if (!s)
        return;
    reset_state(s);
    destroy_decoder(s);
    gpu_close(&s->gpu);
    demux_close(s->dmx);
    pool_close(&s->pool);
    rt_free(s->bitstream);
    rt_free(s->rbsp);
    h264_params_free(s->ps);
    rt_free(s->ps);
    rt_free(s);
}

static const VideoSourceVtbl h264_vtbl = { hv_read, hv_release, hv_seek, hv_close };

// AVCDecoderConfigurationRecord (ISO/IEC 14496-15 5.3.3.1).
static bool parse_avcc(H264Source *s, const uint8_t *c, uint32_t size)
{
    if (size < 7 || c[0] != 1)
        return false;
    s->nal_length_size = (c[4] & 3) + 1;
    const uint8_t *p = c + 5, *end = c + size;
    for (int list = 0; list < 2; list++) {
        if (p >= end)
            return false;
        int count = list == 0 ? (*p++ & 31) : *p++;
        for (int k = 0; k < count; k++) {
            if (end - p < 2)
                return false;
            uint32_t len = (uint32_t)(p[0] << 8 | p[1]);
            p += 2;
            if (len > (size_t)(end - p))
                return false;
            if (len >= 2)
                handle_parameter_set(s, p, len, list == 0 ? H264_NAL_SPS : H264_NAL_PPS);
            p += len;
        }
    }
    return true;
}

// H.264 in MP4 or Matroska. Decodes on the GPU when allowed and possible,
// otherwise in software. Anything else returns MEDIA_UNSUPPORTED so the next
// backend can try; `err` explains why when the file is H.264.
MediaStatus h264_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    H264Source *s = rt_alloc(sizeof(*s));
    s->base.vt = &h264_vtbl;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "H.264");
    s->ps = rt_alloc(sizeof(H264Params));
    pool_init(&s->pool);
    s->first_picture = true;
    s->lead_surface = -1;
    s->last_pts = DEMUX_NO_PTS;
    s->max_long_term_idx = -1;

    char why[160];
    if (!demux_open(&s->dmx, path, DEMUX_VIDEO, why, sizeof(why))) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->track = demux_track(s->dmx);
    if (s->track->codec != DEMUX_H264) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    if (!parse_avcc(s, s->track->config, s->track->config_size)) {
        rt_strcpy(err, errcap, "Invalid H.264 configuration record");
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    int sps_id = -1;
    for (int i = 0; i < H264_MAX_SPS && sps_id < 0; i++)
        if (s->ps->sps[i].valid)
            sps_id = i;
    if (sps_id >= 0 && unsupported(&s->ps->sps[sps_id], true)) { // (what the GPU can't do, software may)
        rt_snprintf(err, errcap, "%s is not supported by our decoder", unsupported(&s->ps->sps[sps_id], true));
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->software = !device || !allow_hw || !gpu_open(&s->gpu, device);
    s->hw_ok = !s->software;
    if (s->software && sps_id >= 0 && unsupported(&s->ps->sps[sps_id], true)) {
        rt_snprintf(err, errcap, "%s is not supported by our decoder", unsupported(&s->ps->sps[sps_id], true));
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    if (!s->software && sps_id >= 0 && !create_decoder(s, sps_id, err, errcap)) {
        rt_log("h264: %s; using the software decoder", err);
        s->software = true;
        // A format the GPU doesn't do may give way to one it does at a later IDR; a GPU without the decoder won't.
        s->hw_ok = gpu_why(s, &s->ps->sps[sps_id]) != NULL;
    }
    if (s->software && sps_id >= 0 && !create_decoder(s, sps_id, err, errcap)) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->base.backend = s->software ? "GVG H.264 (software)" : "GVG H.264 (D3D11)";

    const DemuxTrack *t = s->track;
    s->base.duration = t->duration;
    s->frame_duration = t->frame_duration > 0 ? t->frame_duration : HNS_PER_SEC / 30;
    s->base.fps = (double)HNS_PER_SEC / (double)s->frame_duration;
    s->base.hardware = !s->software;
    if (!s->base.display_width) {
        bool sideways = t->rotation == 90 || t->rotation == 270;
        s->base.display_width = sideways ? t->height : t->width;
        s->base.display_height = sideways ? t->width : t->height;
    }
    rt_log("h264: H.264 in %s, %u samples, %.3f s, %.2f fps, NAL length %d, rotation %u", demux_container(s->dmx),
           t->packet_count, (double)t->duration / HNS_PER_SEC, s->base.fps, s->nal_length_size, t->rotation);
    *out = &s->base;
    return MEDIA_OK;
}
