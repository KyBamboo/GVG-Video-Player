// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_hevc.c - native HEVC backend (any file demux.c reads: MP4, Matroska, AVI, FLV, MPEG
// streams, raw HEVC).
//
// Our own code does everything up to the pixels: the demuxers (demux.c),
// the HEVC parser (hevc.c), picture order counts, reference picture sets,
// the decoded picture buffer and output order (this file). The pixels are
// reconstructed either by the GPU's HEVC engine through D3D11 video decoding
// (DXVA, part of d3d11.dll) or by our software decoder (hevc_sw*.c).
//
// Clause numbers refer to ITU-T H.265.
#include "media.h"
#include "demux.h"
#include "hevc.h"
#include "hevc_sw.h"
#include "bits.h"
#include "vdec.h"
#include <dxva.h>

#define MAX_SURFACES VDEC_MAX_SURFACES
#define MAX_SLICES 600
#define MAX_OUTPUT (HEVC_MAX_DPB + 2 + 16) // + pictures still being decoded by software threads

typedef struct DpbPic {
    bool used;
    bool long_term;
    int32_t poc;
    int surface;
} DpbPic;

typedef struct OutPic {
    uint32_t cvs; // coded video sequence counter: older sequences are output first
    int32_t poc;
    int surface;
    int64_t pts, duration;
    bool bumped; // output is due (C.5.2: the "bumping" process chose it); the others may still be discarded
    VideoFormat format;       // the picture's own: a new sequence may change size and format
    ID3D11Texture2D *texture; // GPU: the texture array it was decoded into
} OutPic;

// What decode surfaces are made for. A coded video sequence may bring
// another (an SPS of another size or format at an IRAP): new surfaces then.
typedef struct DecFormat {
    uint32_t width, height;
    uint8_t chroma, depth[2], rgb;
} DecFormat;

#define MAX_RETIRED 8 // GPU texture arrays of earlier formats whose pictures are still out

typedef struct HevcSource {
    VideoSource base;

    // Demuxing
    Demux *dmx;
    const DemuxTrack *track;
    int nal_length_size;
    int64_t frame_duration;
    int64_t next_pts; // a raw stream's: of the next picture output
    uint8_t *rbsp;
    size_t rbsp_cap;
    uint16_t sei_peak; // HDR: the content's peak its SEI gives (MaxCLL, else the mastering display's), cd/m2

    // Parsing and reference state
    HevcParams *ps;
    int sps_id; // SPS the decoder was created for
    DpbPic dpb[HEVC_MAX_DPB + 1];
    OutPic out[MAX_OUTPUT];
    int out_count;
    uint32_t cvs;
    bool first_picture; // next IRAP starts a sequence (start, seek, end of sequence)
    bool skip_rasl;     // RASL pictures of that IRAP reference pictures we never decoded
    bool started;       // a picture was decoded since the start or the last seek (C.5.2.2: "not picture 0")
    int32_t prev_tid0_poc;
    bool eof;
    int bad_samples;

    // Decoding: surface_count surfaces, on the GPU or in software
    SurfacePool pool;
    int surface_count;
    GpuDecoder gpu;
    uint32_t dec_width, dec_height;
    DecFormat dec;                         // what the surfaces are made for
    ID3D11Texture2D *slot_tex[MAX_SURFACES]; // GPU: the texture array each surface's picture is in
    ID3D11Texture2D *retired[MAX_RETIRED];  // earlier texture arrays, kept while a picture in them is referenced
    int retired_count;
    UINT report_id;
    VideoFormat format;

    // Software decoding. A picture being decoded holds references on its
    // own surface and on its reference pictures' until the decoder is done.
    // A new sequence may move decoding between the GPU and software (its
    // format decides): hw_ok while the GPU may and can be used at all.
    bool software, hw_ok;
    bool own_planes; // a picture track's: every frame's own planes in VideoFrame.full
    HevcSwDecoder *sw;
    HevcSwFrame *frames[MAX_SURFACES];
    int held[MAX_SURFACES][HEVC_MAX_DPB + 2]; // indexed by the picture's surface
    int held_count[MAX_SURFACES];

    // Per-picture submission data
    DXVA_PicParams_HEVC pp;
    DXVA_Qmatrix_HEVC qm;
    uint8_t *bitstream;
    size_t bitstream_size, bitstream_cap;
    DXVA_Slice_HEVC_Short slices[MAX_SLICES];
    HevcSwNal nals[MAX_SLICES]; // the picture's slice NAL units (in the sample buffer)
    int slice_count;
    int gpu_slice_count; // of `slices` (the GPU's copy of them, made when it decodes the picture)
} HevcSource;

// ---------------------------------------------------------------------------
// D3D11 decoder

static void destroy_decoder(HevcSource *s)
{
    hevc_sw_destroy(s->sw); // first: its threads may still be decoding into frames
    s->sw = NULL;
    for (int i = 0; i < MAX_SURFACES; i++) {
        hevc_sw_frame_free(s->frames[i]);
        s->frames[i] = NULL;
        s->slot_tex[i] = NULL;
    }
    gpu_destroy(&s->gpu);
    for (int i = 0; i < s->retired_count; i++)
        ID3D11Texture2D_Release(s->retired[i]);
    s->retired_count = 0;
    s->surface_count = s->pool.count = 0;
}

static DecFormat dec_format(const HevcSps *sps)
{
    DecFormat f;
    memset(&f, 0, sizeof(f)); // (compared with memcmp)
    f.width = sps->width;
    f.height = sps->height;
    f.chroma = sps->chroma_format_idc;
    f.depth[0] = sps->bit_depth_luma;
    f.depth[1] = sps->bit_depth_chroma;
    f.rgb = sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0;
    return f;
}

// Release the texture arrays of earlier formats once no surface still holds a picture in them.
static void release_retired(HevcSource *s)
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

// Frame format for the renderer, from the SPS (and the MP4 'colr' box).
static void set_format(HevcSource *s, const HevcSps *sps, PixelFormat pixfmt)
{
    VideoFormat *f = &s->format;
    memset(f, 0, sizeof(*f));
    f->pixfmt = pixfmt;
    f->width = sps->width;
    f->height = sps->height;
    f->crop_x = sps->crop_left;
    f->crop_y = sps->crop_top;
    f->crop_w = sps->width - sps->crop_left - sps->crop_right;
    f->crop_h = sps->height - sps->crop_top - sps->crop_bottom;
    f->par_num = sps->sar_num ? sps->sar_num : 1;
    f->par_den = sps->sar_num ? sps->sar_den : 1;
    uint32_t matrix = sps->matrix_coeffs != 2 ? sps->matrix_coeffs : s->track->colr_matrix;
    f->matrix = matrix == 1 ? COLOR_BT709 : (matrix == 5 || matrix == 6) ? COLOR_BT601
              : (matrix == 9 || matrix == 10) ? COLOR_BT2020 : f->crop_h > 576 ? COLOR_BT709 : COLOR_BT601;
    if (sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0) // G, B, R: turned into BT.709 for display
        f->matrix = COLOR_BT709;
    f->full_range = sps->full_range || s->track->colr_full_range;
    f->primaries = (uint8_t)(sps->colour_primaries != 2 ? sps->colour_primaries : s->track->colr_primaries);
    f->transfer = (uint8_t)(sps->transfer != 2 ? sps->transfer : s->track->colr_transfer);
    f->peak = s->sei_peak ? s->sei_peak : s->track->hdr_peak;
    f->rotation = s->track->rotation;
    if (pixfmt == PIXFMT_P010) {
        f->depth[0] = (uint8_t)sps->bit_depth_luma;
        f->depth[1] = (uint8_t)sps->bit_depth_chroma;
    }
    s->base.display_width = (uint32_t)((uint64_t)f->crop_w * f->par_num / f->par_den);
    s->base.display_height = f->crop_h;
    if (f->rotation == 90 || f->rotation == 270) { // portrait video stored sideways
        uint32_t t = s->base.display_width;
        s->base.display_width = s->base.display_height;
        s->base.display_height = t;
    }
    int top = sps->max_sub_layers - 1;
    char threads[24] = "";
    if (s->sw && s->software)
        rt_snprintf(threads, sizeof(threads), ", %d threads", hevc_sw_threads(s->sw));
    rt_log("hevc: %s decoder %ux%u, %d frames%s, crop %ux%u, matrix %u%s", s->software ? "software" : "D3D11",
           sps->width, sps->height, s->surface_count, threads, f->crop_w, f->crop_h, matrix,
           f->full_range ? " full range" : "");
    static const char *const formats[4] = { "4:0:0", "4:2:0", "4:2:2", "4:4:4" };
    char depth[16];
    if (sps->bit_depth_luma == sps->bit_depth_chroma || !sps->chroma_format_idc)
        rt_snprintf(depth, sizeof(depth), "%u-bit", sps->bit_depth_luma);
    else
        rt_snprintf(depth, sizeof(depth), "%u/%u-bit", sps->bit_depth_luma, sps->bit_depth_chroma);
    rt_log("hevc: profile %u, %s %s%s, CTB %u, DPB %u, reorder %u, %u st-RPS%s%s%s%s%s", sps->profile_idc,
           formats[sps->chroma_format_idc & 3], depth, sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0 ? " RGB" : "",
           1u << sps->ctb_log2, sps->max_dec_pic_buffering[top], sps->max_num_reorder[top], sps->num_st_rps,
           sps->long_term_refs_present ? ", long-term refs" : "", sps->scaling_list_enabled ? ", scaling lists" : "",
           sps->sao ? ", SAO" : "", sps->amp ? ", AMP" : "", sps->range_extension ? ", range extension" : "");
}

// Room for the DPB, reordering, the player's frame queue and frames in
// flight, plus the pictures that software decoding threads work on.
static int pool_size(const HevcSps *sps, int threads)
{
    int top = sps->max_sub_layers - 1;
    return RT_MIN(sps->max_dec_pic_buffering[top] + sps->max_num_reorder[top] + 12 + threads, MAX_SURFACES);
}

// Whether the GPU path (Main, Main 10) or the software decoder can decode a stream with this SPS.
static bool gpu_format_ok(const HevcSps *sps)
{
    return sps->chroma_format_idc == 1 && sps->bit_depth_luma == sps->bit_depth_chroma
        && (sps->bit_depth_luma == 8 || sps->bit_depth_luma == 10) && sps->profile_idc <= 3 && !sps->range_extension;
}

static bool sw_format_ok(const HevcSps *sps)
{
    return !sps->separate_colour_plane && sps->profile_idc != 9 && sps->profile_idc != 11;
}

static bool create_sw_decoder(HevcSource *s, int sps_id, char *err, size_t errcap)
{
    const HevcSps *sps = &s->ps->sps[sps_id];
    // Main, Main 10, Main Still Picture and the range extensions' profiles
    // (4 and 5: monochrome to 4:4:4, up to 16 bits). Not separate colour
    // planes, nor the screen content coding tools (profiles 9 and 11).
    if (!sw_format_ok(sps)) {
        rt_snprintf(err, errcap, "The software HEVC decoder handles neither %s (profile %u)",
                    sps->separate_colour_plane ? "separate colour planes" : "screen content coding", sps->profile_idc);
        return false;
    }
    s->sw = hevc_sw_create(media_decode_threads);
    if (!s->sw) {
        rt_strcpy(err, errcap, "Cannot start the software decoder");
        return false;
    }
    s->surface_count = s->pool.count = pool_size(sps, hevc_sw_threads(s->sw));
    for (int i = 0; i < s->surface_count; i++) {
        s->frames[i] = hevc_sw_frame_alloc(sps);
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
    set_format(s, sps, s->frames[0]->bps == 2 ? PIXFMT_P010 : PIXFMT_NV12);
    return true;
}

// The GPU decoder and a texture array of surfaces for an SPS. The surfaces'
// reference counts are left as they are (a new sequence may still have
// pictures of the previous format out).
static bool gpu_decoder_for(HevcSource *s, const HevcSps *sps, char *err, size_t errcap)
{
    if (!gpu_format_ok(sps)) {
        rt_snprintf(err, errcap, "The GPU decodes HEVC Main and Main 10 only (this is profile %u, %u-bit, chroma format %u)",
                    sps->profile_idc, sps->bit_depth_luma, sps->chroma_format_idc);
        return false;
    }
    bool main10 = sps->bit_depth_luma == 10;
    int surfaces = pool_size(sps, 0);
    static const UINT raw[] = { 1 }; // HEVC defines only the short slice format
    if (!gpu_create(&s->gpu, main10 ? "HEVC Main 10" : "HEVC Main",
                    main10 ? &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN10 : &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN,
                    main10 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, sps->width, sps->height, raw, 1, surfaces, NULL, err,
                    errcap))
        return false;
    s->surface_count = s->pool.count = surfaces;
    return true;
}

static bool create_decoder(HevcSource *s, int sps_id, char *err, size_t errcap)
{
    const HevcSps *sps = &s->ps->sps[sps_id];
    destroy_decoder(s);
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
    set_format(s, sps, sps->bit_depth_luma == 10 ? PIXFMT_P010 : PIXFMT_NV12);
    return true;
}

// Keep the current GPU texture array alive for the pictures in it (release_retired lets it go).
static bool retire_gpu_surfaces(HevcSource *s)
{
    if (!s->gpu.surfaces)
        return true;
    if (s->retired_count == MAX_RETIRED) {
        rt_log("hevc: too many format changes in a row");
        return false;
    }
    ID3D11Texture2D_AddRef(s->gpu.surfaces);
    s->retired[s->retired_count++] = s->gpu.surfaces;
    return true;
}

// A coded video sequence of another size or format (7.4.3.2: at an IRAP that
// starts one), decoded on the GPU when it can be (and the GPU may be used),
// else in software: decoding may move between them. Pictures of the old
// format may still wait for output or be on screen: software frames are
// replaced as their surfaces come free (decode_picture), and the GPU's old
// texture array is kept until its pictures are released (release_retired).
static bool switch_format(HevcSource *s, int sps_id)
{
    const HevcSps *sps = &s->ps->sps[sps_id];
    char err[160];
    bool gpu = s->hw_ok && gpu_format_ok(sps), was_software = s->software;
    if (gpu) {
        if (!retire_gpu_surfaces(s))
            return false;
        if (!gpu_decoder_for(s, sps, err, sizeof(err))) { // the GPU lacks the profile: software from now on
            rt_log("hevc: %s; using the software decoder", err);
            s->hw_ok = gpu = false;
        }
    }
    if (!gpu) {
        if (!sw_format_ok(sps)) {
            rt_log("hevc: the stream changes to a format the software decoder lacks (profile %u)", sps->profile_idc);
            return false;
        }
        if (!was_software) { // the GPU decoder goes; its surfaces stay while pictures in them are out
            if (!retire_gpu_surfaces(s))
                return false;
            gpu_destroy(&s->gpu);
        }
        if (!s->sw && !(s->sw = hevc_sw_create(media_decode_threads))) {
            rt_log("hevc: cannot start the software decoder");
            return false;
        }
        s->surface_count = s->pool.count =
            RT_MAX(was_software ? s->surface_count : 0, pool_size(sps, hevc_sw_threads(s->sw)));
    }
    s->software = !gpu;
    s->base.backend = s->software ? "GVG HEVC (software)" : "GVG HEVC (D3D11)";
    s->base.hardware = !s->software;
    s->sps_id = sps_id;
    s->dec_width = sps->width;
    s->dec_height = sps->height;
    s->dec = dec_format(sps);
    rt_log("hevc: a new sequence changes the picture format%s", was_software == s->software ? ""
                                                                : s->software ? ", decoded in software"
                                                                              : ", decoded on the GPU");
    set_format(s, sps, s->software ? (sps->bit_depth_luma > 8 || sps->bit_depth_chroma > 8 ? PIXFMT_P010 : PIXFMT_NV12)
                                   : (sps->bit_depth_luma == 10 ? PIXFMT_P010 : PIXFMT_NV12));
    return true;
}

// Submit one picture to the GPU: its slices, each after a start code, into
// one bitstream buffer (padded to 128 bytes: the padding belongs to the last slice).
static HRESULT submit_picture(HevcSource *s, int surface, bool scaling_lists)
{
    s->bitstream_size = 0;
    s->gpu_slice_count = 0;
    for (int i = 0; i < s->slice_count; i++) {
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
        DXVA_Slice_HEVC_Short *slice = &s->slices[s->gpu_slice_count++];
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

    GpuBuffer b[4];
    int n = 0;
    b[n++] = (GpuBuffer){ D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &s->pp, sizeof(s->pp) };
    if (scaling_lists)
        b[n++] = (GpuBuffer){ D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &s->qm, sizeof(s->qm) };
    b[n++] = (GpuBuffer){ D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL, s->slices,
                          (UINT)(s->gpu_slice_count * sizeof(DXVA_Slice_HEVC_Short)) };
    b[n++] = (GpuBuffer){ D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, s->bitstream, (UINT)padded };
    return gpu_submit(&s->gpu, surface, b, n);
}

// ---------------------------------------------------------------------------
// DXVA parameters (DXVA_PicParams_HEVC follows the SPS/PPS almost 1:1)

static void fill_scaling_lists(HevcSource *s, const HevcSps *sps, const HevcPps *pps)
{
    const HevcScalingList *sl = pps->scaling_list_present ? &pps->scaling : &sps->scaling;
    DXVA_Qmatrix_HEVC *qm = &s->qm;
    for (int i = 0; i < 6; i++) {
        memcpy(qm->ucScalingLists0[i], sl->coef[0][i], 16);
        memcpy(qm->ucScalingLists1[i], sl->coef[1][i], 64);
        memcpy(qm->ucScalingLists2[i], sl->coef[2][i], 64);
        qm->ucScalingListDCCoefSizeID2[i] = sl->dc[2][i];
    }
    for (int i = 0; i < 2; i++) {
        memcpy(qm->ucScalingLists3[i], sl->coef[3][i * 3], 64);
        qm->ucScalingListDCCoefSizeID3[i] = sl->dc[3][i * 3];
    }
}

static void fill_pic_params(HevcSource *s, const HevcSps *sps, const HevcPps *pps, const HevcSliceHeader *sh,
                            int32_t poc, int surface)
{
    DXVA_PicParams_HEVC *pp = &s->pp;
    memset(pp, 0, sizeof(*pp));
    int top = sps->max_sub_layers - 1;
    bool irap = hevc_is_irap(sh->nal_type);

    pp->PicWidthInMinCbsY = (USHORT)sps->min_cb_width;
    pp->PicHeightInMinCbsY = (USHORT)sps->min_cb_height;
    pp->chroma_format_idc = sps->chroma_format_idc;
    pp->separate_colour_plane_flag = sps->separate_colour_plane;
    pp->bit_depth_luma_minus8 = (USHORT)(sps->bit_depth_luma - 8);
    pp->bit_depth_chroma_minus8 = (USHORT)(sps->bit_depth_chroma - 8);
    pp->log2_max_pic_order_cnt_lsb_minus4 = (USHORT)(sps->log2_max_poc_lsb - 4);
    pp->CurrPic.Index7Bits = (UCHAR)surface;
    pp->sps_max_dec_pic_buffering_minus1 = (UCHAR)(sps->max_dec_pic_buffering[top] - 1);
    pp->log2_min_luma_coding_block_size_minus3 = (UCHAR)(sps->log2_min_cb - 3);
    pp->log2_diff_max_min_luma_coding_block_size = sps->log2_diff_max_min_cb;
    pp->log2_min_transform_block_size_minus2 = (UCHAR)(sps->log2_min_tb - 2);
    pp->log2_diff_max_min_transform_block_size = sps->log2_diff_max_min_tb;
    pp->max_transform_hierarchy_depth_inter = sps->max_th_depth_inter;
    pp->max_transform_hierarchy_depth_intra = sps->max_th_depth_intra;
    pp->num_short_term_ref_pic_sets = sps->num_st_rps;
    pp->num_long_term_ref_pics_sps = sps->num_lt_sps;
    pp->num_ref_idx_l0_default_active_minus1 = (UCHAR)(pps->num_ref_idx_l0_default - 1);
    pp->num_ref_idx_l1_default_active_minus1 = (UCHAR)(pps->num_ref_idx_l1_default - 1);
    pp->init_qp_minus26 = pps->init_qp_minus26;
    if (!hevc_is_idr(sh->nal_type) && !sh->st_rps_from_sps) {
        pp->ucNumDeltaPocsOfRefRpsIdx = sh->st_rps.ref_num_delta_pocs;
        pp->wNumBitsForShortTermRPSInSlice = (USHORT)sh->st_rps_bits;
    }

    pp->scaling_list_enabled_flag = sps->scaling_list_enabled;
    pp->amp_enabled_flag = sps->amp;
    pp->sample_adaptive_offset_enabled_flag = sps->sao;
    pp->pcm_enabled_flag = sps->pcm;
    if (sps->pcm) {
        pp->pcm_sample_bit_depth_luma_minus1 = (UINT32)(sps->pcm_bit_depth_luma - 1);
        pp->pcm_sample_bit_depth_chroma_minus1 = (UINT32)(sps->pcm_bit_depth_chroma - 1);
        pp->log2_min_pcm_luma_coding_block_size_minus3 = (UINT32)(sps->log2_min_pcm_cb - 3);
        pp->log2_diff_max_min_pcm_luma_coding_block_size = sps->log2_diff_max_min_pcm_cb;
    }
    pp->pcm_loop_filter_disabled_flag = sps->pcm_loop_filter_disabled;
    pp->long_term_ref_pics_present_flag = sps->long_term_refs_present;
    pp->sps_temporal_mvp_enabled_flag = sps->temporal_mvp;
    pp->strong_intra_smoothing_enabled_flag = sps->strong_intra_smoothing;
    pp->dependent_slice_segments_enabled_flag = pps->dependent_slice_segments;
    pp->output_flag_present_flag = pps->output_flag_present;
    pp->num_extra_slice_header_bits = pps->num_extra_slice_header_bits;
    pp->sign_data_hiding_enabled_flag = pps->sign_data_hiding;
    pp->cabac_init_present_flag = pps->cabac_init_present;

    pp->constrained_intra_pred_flag = pps->constrained_intra_pred;
    pp->transform_skip_enabled_flag = pps->transform_skip;
    pp->cu_qp_delta_enabled_flag = pps->cu_qp_delta_enabled;
    pp->pps_slice_chroma_qp_offsets_present_flag = pps->slice_chroma_qp_offsets_present;
    pp->weighted_pred_flag = pps->weighted_pred;
    pp->weighted_bipred_flag = pps->weighted_bipred;
    pp->transquant_bypass_enabled_flag = pps->transquant_bypass;
    pp->tiles_enabled_flag = pps->tiles_enabled;
    pp->entropy_coding_sync_enabled_flag = pps->entropy_coding_sync;
    pp->uniform_spacing_flag = pps->uniform_spacing;
    pp->loop_filter_across_tiles_enabled_flag = pps->tiles_enabled && pps->loop_filter_across_tiles;
    pp->pps_loop_filter_across_slices_enabled_flag = pps->loop_filter_across_slices;
    pp->deblocking_filter_override_enabled_flag = pps->deblocking_override_enabled;
    pp->pps_deblocking_filter_disabled_flag = pps->deblocking_disabled;
    pp->lists_modification_present_flag = pps->lists_modification_present;
    pp->slice_segment_header_extension_present_flag = pps->slice_header_extension_present;
    pp->IrapPicFlag = irap;
    pp->IdrPicFlag = hevc_is_idr(sh->nal_type);
    pp->IntraPicFlag = irap;

    pp->pps_cb_qp_offset = pps->cb_qp_offset;
    pp->pps_cr_qp_offset = pps->cr_qp_offset;
    if (pps->tiles_enabled) {
        pp->num_tile_columns_minus1 = (UCHAR)(pps->num_tile_columns - 1);
        pp->num_tile_rows_minus1 = (UCHAR)(pps->num_tile_rows - 1);
        if (!pps->uniform_spacing) { // explicit sizes; the last one takes what's left (6-3, 6-4)
            uint32_t used = 0;
            for (int i = 0; i + 1 < pps->num_tile_columns; i++) {
                pp->column_width_minus1[i] = (USHORT)(pps->column_width[i] - 1);
                used += pps->column_width[i];
            }
            pp->column_width_minus1[pps->num_tile_columns - 1] = (USHORT)(sps->width_in_ctbs - used - 1);
            used = 0;
            for (int i = 0; i + 1 < pps->num_tile_rows; i++) {
                pp->row_height_minus1[i] = (USHORT)(pps->row_height[i] - 1);
                used += pps->row_height[i];
            }
            pp->row_height_minus1[pps->num_tile_rows - 1] = (USHORT)(sps->height_in_ctbs - used - 1);
        }
    }
    pp->diff_cu_qp_delta_depth = pps->diff_cu_qp_delta_depth;
    pp->pps_beta_offset_div2 = pps->beta_offset_div2;
    pp->pps_tc_offset_div2 = pps->tc_offset_div2;
    pp->log2_parallel_merge_level_minus2 = (UCHAR)(pps->log2_parallel_merge_level - 2);
    pp->CurrPicOrderCntVal = poc;
    pp->StatusReportFeedbackNumber = ++s->report_id;

    // Every picture still used for reference, then the current RPS lists as
    // indices into that array.
    memset(pp->RefPicList, 0xff, sizeof(pp->RefPicList));
    memset(pp->RefPicSetStCurrBefore, 0xff, sizeof(pp->RefPicSetStCurrBefore));
    memset(pp->RefPicSetStCurrAfter, 0xff, sizeof(pp->RefPicSetStCurrAfter));
    memset(pp->RefPicSetLtCurr, 0xff, sizeof(pp->RefPicSetLtCurr));
    int n = 0;
    for (int i = 0; i < HEVC_MAX_DPB + 1 && n < 15; i++) {
        if (!s->dpb[i].used)
            continue;
        pp->RefPicList[n].Index7Bits = (UCHAR)s->dpb[i].surface;
        pp->RefPicList[n].AssociatedFlag = s->dpb[i].long_term;
        pp->PicOrderCntValList[n] = s->dpb[i].poc;
        n++;
    }
}

// Index into pp->RefPicList of the reference with this POC (0xff if missing).
static UCHAR ref_index(const DXVA_PicParams_HEVC *pp, int32_t poc, bool long_term)
{
    for (int i = 0; i < 15; i++)
        if (pp->RefPicList[i].bPicEntry != 0xff && pp->PicOrderCntValList[i] == poc
            && pp->RefPicList[i].AssociatedFlag == long_term)
            return (UCHAR)i;
    return 0xff;
}

// ---------------------------------------------------------------------------
// Decoding process

static void dpb_remove(HevcSource *s, DpbPic *p)
{
    if (p->used) {
        pool_unref(&s->pool, p->surface);
        p->used = false;
    }
}

static void reset_state(HevcSource *s)
{
    for (int i = 0; i < HEVC_MAX_DPB + 1; i++)
        dpb_remove(s, &s->dpb[i]);
    for (int i = 0; i < s->out_count; i++)
        pool_unref(&s->pool, s->out[i].surface);
    s->out_count = 0;
    s->first_picture = true;
    s->skip_rasl = false;
    s->started = false;
    s->prev_tid0_poc = 0;
    s->eof = false;
}

// The waiting picture first in output order (the lowest sequence, then POC), optionally among the unbumped. -1 if none.
static int first_waiting(const HevcSource *s, bool unbumped_only)
{
    int best = -1;
    for (int i = 0; i < s->out_count; i++) {
        const OutPic *a = &s->out[i], *b = best >= 0 ? &s->out[best] : NULL;
        if (unbumped_only && a->bumped)
            continue;
        if (!b || a->cvs < b->cvs || (a->cvs == b->cvs && a->poc < b->poc))
            best = i;
    }
    return best;
}

// The "bumping" process of C.5.2.2 and C.5.2.3: pictures become due for
// output while more wait than the stream may reorder, or (before a picture is
// decoded) while the DPB is full. The DPB holds the reference pictures and
// those waiting for output; latency limits are left out, as HM does.
static void bump(HevcSource *s, bool before_decoding)
{
    if (!s->surface_count)
        return;
    const HevcSps *sps = &s->ps->sps[s->sps_id];
    int top = sps->max_sub_layers - 1, reorder = sps->max_num_reorder[top], size = sps->max_dec_pic_buffering[top];
    for (;;) {
        int waiting = 0, in_dpb = 0;
        for (int i = 0; i < s->out_count; i++) {
            if (s->out[i].bumped)
                continue;
            waiting++;
            bool ref = false;
            for (int k = 0; k < HEVC_MAX_DPB + 1 && !ref; k++)
                ref = s->dpb[k].used && s->dpb[k].surface == s->out[i].surface;
            in_dpb += !ref;
        }
        for (int k = 0; k < HEVC_MAX_DPB + 1; k++)
            in_dpb += s->dpb[k].used;
        if (!(waiting > reorder || (before_decoding && waiting && in_dpb >= size)))
            return;
        s->out[first_waiting(s, true)].bumped = true;
    }
}

// The next picture in output order (C.5.2): the first if its output is due,
// or unconditionally when flushing. -1 if none.
static int next_output(HevcSource *s, bool flush)
{
    int best = first_waiting(s, false);
    return best >= 0 && (flush || s->out[best].bumped) ? best : -1;
}

// A software decoding thread finished the picture in surface `tag`.
static void picture_done(void *user, int tag)
{
    HevcSource *s = user;
    int held[HEVC_MAX_DPB + 2], n = s->held_count[tag];
    memcpy(held, s->held[tag], (size_t)n * sizeof(int)); // the surface may be reused once released
    for (int i = 0; i < n; i++)
        pool_unref(&s->pool, held[i]);
}

// Decode one picture whose first slice header is `sh`; the slices are
// already in s->bitstream. Returns false only if something went wrong;
// pictures skipped on purpose count as success.
static bool decode_picture(HevcSource *s, const HevcSliceHeader *sh, int64_t pts)
{
    const HevcPps *pps = &s->ps->pps[sh->pps_id];
    const HevcSps *sps = &s->ps->sps[pps->sps_id];
    int type = sh->nal_type;
    bool irap = hevc_is_irap(type), idr = hevc_is_idr(type);

    // Decoding can only start at an IRAP picture. An IRAP that starts a coded
    // video sequence (NoRaslOutputFlag = 1) makes its RASL pictures undecodable.
    if (s->first_picture && !irap)
        return true;
    bool no_rasl_output = irap && (idr || hevc_is_bla(type) || s->first_picture);
    if (irap)
        s->skip_rasl = no_rasl_output;
    if (hevc_is_rasl(type) && s->skip_rasl)
        return true;
    s->first_picture = false;

    // The decoder's surfaces are made for one format, compared by value: an
    // SPS may come again with the same id and another size (RAP_B_Bossen).
    DecFormat want = dec_format(sps);
    if (!s->surface_count) {
        char err[160];
        if (!create_decoder(s, pps->sps_id, err, sizeof(err))) {
            rt_log("hevc: %s", err);
            return false;
        }
    } else if (memcmp(&want, &s->dec, sizeof(want))) {
        if (!no_rasl_output) { // only a new coded video sequence may change it
            rt_log("hevc: the picture format changes inside a coded video sequence");
            return false;
        }
        if (!switch_format(s, pps->sps_id))
            return false;
    }
    s->sps_id = pps->sps_id;

    if (no_rasl_output) {
        // C.5.2.2: an IRAP starting a coded video sequence after the first lets
        // every picture still waiting go out, or with NoOutputOfPriorPicsFlag
        // drops those not yet due: when no_output_of_prior_pics_flag says so,
        // and always at a CRA (one after an end of sequence).
        bool drop = s->started && (type == HEVC_NAL_CRA || sh->no_output_of_prior_pics);
        int kept = 0;
        for (int i = 0; i < s->out_count; i++) {
            if (drop && !s->out[i].bumped) {
                pool_unref(&s->pool, s->out[i].surface);
                continue;
            }
            s->out[i].bumped = true;
            s->out[kept++] = s->out[i];
        }
        s->out_count = kept;
        s->cvs++;
        for (int i = 0; i < HEVC_MAX_DPB + 1; i++)
            dpb_remove(s, &s->dpb[i]);
    }

    // Picture order count, 8.3.1.
    int32_t max_lsb = 1 << sps->log2_max_poc_lsb, msb = 0;
    if (!(irap && no_rasl_output)) {
        int32_t prev_lsb = s->prev_tid0_poc & (max_lsb - 1), prev_msb = s->prev_tid0_poc - prev_lsb;
        int32_t lsb = (int32_t)sh->poc_lsb;
        if (lsb < prev_lsb && prev_lsb - lsb >= max_lsb / 2)
            msb = prev_msb + max_lsb;
        else if (lsb > prev_lsb && lsb - prev_lsb > max_lsb / 2)
            msb = prev_msb - max_lsb;
        else
            msb = prev_msb;
    }
    int32_t poc = msb + (int32_t)sh->poc_lsb;
    if (sh->temporal_id == 0 && !hevc_is_slnr_or_leading(type))
        s->prev_tid0_poc = poc;

    // Reference picture set, 8.3.2: which earlier pictures stay references.
    int32_t before[HEVC_MAX_DPB], after[HEVC_MAX_DPB], foll[HEVC_MAX_DPB];
    int32_t lt_curr[HEVC_MAX_LT], lt_foll[HEVC_MAX_LT];
    bool lt_curr_msb[HEVC_MAX_LT], lt_foll_msb[HEVC_MAX_LT];
    int n_before = 0, n_after = 0, n_foll = 0, n_lt_curr = 0, n_lt_foll = 0;
    if (!idr) {
        const HevcStRps *rps = &sh->st_rps;
        for (int i = 0; i < rps->num_negative; i++) {
            if (rps->used_s0[i])
                before[n_before++] = poc + rps->delta_s0[i];
            else
                foll[n_foll++] = poc + rps->delta_s0[i];
        }
        for (int i = 0; i < rps->num_positive; i++) {
            if (rps->used_s1[i])
                after[n_after++] = poc + rps->delta_s1[i];
            else if (n_foll < HEVC_MAX_DPB)
                foll[n_foll++] = poc + rps->delta_s1[i];
        }
        for (int i = 0; i < sh->num_lt; i++) {
            int32_t p = sh->lt_poc_lsb[i];
            if (sh->lt_msb_present[i])
                p += poc - (int32_t)sh->lt_msb_cycle[i] * max_lsb - (poc & (max_lsb - 1));
            if (sh->lt_used[i]) {
                lt_curr_msb[n_lt_curr] = sh->lt_msb_present[i];
                lt_curr[n_lt_curr++] = p;
            } else {
                lt_foll_msb[n_lt_foll] = sh->lt_msb_present[i];
                lt_foll[n_lt_foll++] = p;
            }
        }
    }
    for (int i = 0; i < HEVC_MAX_DPB + 1; i++) {
        DpbPic *d = &s->dpb[i];
        if (!d->used)
            continue;
        bool keep = false, lt = false;
        for (int k = 0; k < n_lt_curr && !lt; k++)
            lt = lt_curr_msb[k] ? d->poc == lt_curr[k] : (d->poc & (max_lsb - 1)) == lt_curr[k];
        for (int k = 0; k < n_lt_foll && !lt; k++)
            lt = lt_foll_msb[k] ? d->poc == lt_foll[k] : (d->poc & (max_lsb - 1)) == lt_foll[k];
        if (lt) {
            keep = true;
            d->long_term = true;
        } else if (!d->long_term) {
            for (int k = 0; k < n_before && !keep; k++)
                keep = d->poc == before[k];
            for (int k = 0; k < n_after && !keep; k++)
                keep = d->poc == after[k];
            for (int k = 0; k < n_foll && !keep; k++)
                keep = d->poc == foll[k];
        }
        if (!keep)
            dpb_remove(s, d);
    }
    if (!no_rasl_output)
        bump(s, true);

    int surface = pool_acquire(&s->pool);
    if (surface < 0)
        return false;
    // Nothing holds the surface now: a software frame of an earlier format (or
    // none yet) is made anew; a GPU surface takes the current texture array's slice.
    if (s->software) {
        HevcSwFrame *f = s->frames[surface];
        s->slot_tex[surface] = NULL;
        if (!f || f->width != (int)sps->width || f->height != (int)sps->height || f->chroma != sps->chroma_format_idc
            || f->bit_depth[0] != sps->bit_depth_luma || f->bit_depth[1] != sps->bit_depth_chroma
            || f->rgb != (sps->chroma_format_idc == 3 && sps->matrix_coeffs == 0)) {
            hevc_sw_frame_free(f);
            s->frames[surface] = hevc_sw_frame_alloc(sps);
            if (!s->frames[surface]) {
                pool_unref(&s->pool, surface);
                return false;
            }
        }
    } else {
        s->slot_tex[surface] = s->gpu.surfaces;
        hevc_sw_frame_free(s->frames[surface]); // (one from software decoding before)
        s->frames[surface] = NULL;
    }

    if (s->software) {
        // Hand the reference picture set over as frames (missing ones stay NULL).
        HevcSwRps rps;
        memset(&rps, 0, sizeof(rps));
        for (int i = 0; i < n_before; i++) {
            rps.poc_before[i] = before[i];
            for (int k = 0; k < HEVC_MAX_DPB + 1; k++)
                if (s->dpb[k].used && !s->dpb[k].long_term && s->dpb[k].poc == before[i])
                    rps.st_before[i] = s->frames[s->dpb[k].surface];
        }
        for (int i = 0; i < n_after; i++) {
            rps.poc_after[i] = after[i];
            for (int k = 0; k < HEVC_MAX_DPB + 1; k++)
                if (s->dpb[k].used && !s->dpb[k].long_term && s->dpb[k].poc == after[i])
                    rps.st_after[i] = s->frames[s->dpb[k].surface];
        }
        for (int i = 0; i < n_lt_curr && i < HEVC_MAX_DPB; i++) {
            rps.poc_lt[i] = lt_curr[i];
            for (int k = 0; k < HEVC_MAX_DPB + 1; k++) {
                const DpbPic *p = &s->dpb[k];
                if (p->used && p->long_term && (lt_curr_msb[i] ? p->poc == lt_curr[i] : (p->poc & (max_lsb - 1)) == lt_curr[i])) {
                    rps.lt_curr[i] = s->frames[p->surface];
                    rps.poc_lt[i] = p->poc;
                }
            }
        }
        rps.n_before = n_before;
        rps.n_after = n_after;
        rps.n_lt = RT_MIN(n_lt_curr, HEVC_MAX_DPB);
        int *held = s->held[surface], n_held = 0;
        held[n_held++] = surface;
        for (int k = 0; k < HEVC_MAX_DPB + 1; k++) {
            if (!s->dpb[k].used)
                continue;
            const HevcSwFrame *f = s->frames[s->dpb[k].surface];
            bool used = false;
            for (int i = 0; i < rps.n_before; i++)
                used = used || rps.st_before[i] == f;
            for (int i = 0; i < rps.n_after; i++)
                used = used || rps.st_after[i] == f;
            for (int i = 0; i < rps.n_lt; i++)
                used = used || rps.lt_curr[i] == f;
            if (used)
                held[n_held++] = s->dpb[k].surface;
        }
        s->held_count[surface] = n_held;
        for (int i = 0; i < n_held; i++)
            pool_ref(&s->pool, held[i]);
        HevcSwPicture pic = { .ps = s->ps, .pps_id = (int)sh->pps_id, .poc = poc, .out = s->frames[surface],
                              .rps = &rps, .nals = s->nals, .nal_count = s->slice_count, .display = sh->pic_output,
                              .done = picture_done, .user = s, .tag = surface };
        hevc_sw_submit(s->sw, &pic);
        goto decoded;
    }

    fill_pic_params(s, sps, pps, sh, poc, surface);
    DXVA_PicParams_HEVC *pp = &s->pp;
    for (int i = 0; i < n_before && i < 8; i++)
        pp->RefPicSetStCurrBefore[i] = ref_index(pp, before[i], false);
    for (int i = 0; i < n_after && i < 8; i++)
        pp->RefPicSetStCurrAfter[i] = ref_index(pp, after[i], false);
    for (int i = 0; i < n_lt_curr && i < 8; i++) {
        UCHAR idx = 0xff;
        for (int k = 0; k < 15 && idx == 0xff; k++) {
            if (pp->RefPicList[k].bPicEntry == 0xff || !pp->RefPicList[k].AssociatedFlag)
                continue;
            int32_t p = pp->PicOrderCntValList[k];
            if (lt_curr_msb[i] ? p == lt_curr[i] : (p & (max_lsb - 1)) == lt_curr[i])
                idx = (UCHAR)k;
        }
        pp->RefPicSetLtCurr[i] = idx;
    }
    if (sps->scaling_list_enabled)
        fill_scaling_lists(s, sps, pps);

    HRESULT hr = submit_picture(s, surface, sps->scaling_list_enabled);
    if (FAILED(hr)) {
        static int logged;
        if (logged++ < 5)
            rt_log("hevc: decode of POC %d failed (0x%08lx)", poc, (unsigned long)hr);
        pool_unref(&s->pool, surface);
        return false;
    }

decoded:
    // The decoded picture becomes a short-term reference (8.3.2) and, unless
    // pic_output_flag says otherwise, waits for output.
    DpbPic *slot = NULL;
    for (int i = 0; i < HEVC_MAX_DPB + 1 && !slot; i++)
        if (!s->dpb[i].used)
            slot = &s->dpb[i];
    if (!slot) { // corrupt stream kept too many references: drop the oldest
        slot = &s->dpb[0];
        for (int i = 1; i < HEVC_MAX_DPB + 1; i++)
            if (s->dpb[i].poc < slot->poc)
                slot = &s->dpb[i];
        dpb_remove(s, slot);
    }
    slot->used = true;
    slot->long_term = false;
    slot->poc = poc;
    slot->surface = surface; // the DPB owns the reference from surface_acquire

    if (sh->pic_output && s->out_count >= MAX_OUTPUT) { // (hv_read keeps room, so only a stream that never lets
        static int logged;                             // pictures out gets here)
        if (logged++ < 5)
            rt_log("hevc: output queue full, picture POC %d dropped", poc);
    } else if (sh->pic_output) {
        pool_ref(&s->pool, surface);
        OutPic *o = &s->out[s->out_count++];
        o->cvs = s->cvs;
        o->poc = poc;
        o->surface = surface;
        o->pts = pts;
        o->duration = s->frame_duration;
        o->bumped = false;
        o->format = s->format;
        o->texture = s->software ? NULL : s->gpu.surfaces;
    }
    s->started = true;
    bump(s, false); // C.5.2.3: "additional bumping"
    return true;
}

static void handle_parameter_set(HevcSource *s, const uint8_t *nal, size_t size, int type)
{
    if (size > s->rbsp_cap) {
        rt_free(s->rbsp);
        s->rbsp_cap = size + 4096;
        s->rbsp = rt_alloc(s->rbsp_cap);
    }
    size_t n = bits_unescape(nal, size, s->rbsp);
    bool ok = type == HEVC_NAL_SPS ? hevc_parse_sps(s->ps, s->rbsp, n) : hevc_parse_pps(s->ps, s->rbsp, n);
    if (!ok)
        rt_log("hevc: could not parse %s", type == HEVC_NAL_SPS ? "SPS" : "PPS");
}

// A prefix SEI's HDR metadata, for tone mapping: H.265 D.2.28's mastering display colour volume (its
// max_display_mastering_luminance, in 0.0001 cd/m2, after the primaries and white point's 16 bytes) and D.2.35's
// content light level (max_content_light_level, cd/m2), which wins
static void handle_sei(HevcSource *s, const uint8_t *nal, size_t size)
{
    if (size > s->rbsp_cap) {
        rt_free(s->rbsp);
        s->rbsp_cap = size + 4096;
        s->rbsp = rt_alloc(s->rbsp_cap);
        if (!s->rbsp)
            return;
    }
    size_t n = bits_unescape(nal, size, s->rbsp);
    const uint8_t *p = s->rbsp + 2, *end = s->rbsp + n; // (after the NAL unit header)
    uint32_t mastering = 0, cll = 0;
    while (end - p >= 2 && *p != 0x80) { // (to rbsp_trailing_bits)
        uint32_t type = 0, len = 0;
        while (p < end && *p == 0xFF)
            type += 255, p++;
        if (p >= end)
            break;
        type += *p++;
        while (p < end && *p == 0xFF)
            len += 255, p++;
        if (p >= end)
            break;
        len += *p++;
        if (len > (size_t)(end - p))
            break;
        if (type == 137 && len >= 24)
            mastering = ((uint32_t)p[16] << 24 | (uint32_t)p[17] << 16 | (uint32_t)p[18] << 8 | p[19]) / 10000;
        else if (type == 144 && len >= 4)
            cll = (uint32_t)p[0] << 8 | p[1];
        p += len;
    }
    uint32_t peak = cll ? cll : mastering;
    if (peak && peak <= 10000 && peak != s->sei_peak) {
        s->sei_peak = (uint16_t)peak;
        s->format.peak = (uint16_t)peak;
        rt_log("hevc: HDR metadata: peak %u cd/m2 (%s)", peak, cll ? "MaxCLL" : "mastering display");
    }
}

static bool parse_slice_header(HevcSource *s, const uint8_t *nal, size_t size, HevcSliceHeader *sh)
{
    // The fields we need sit in the first few hundred bytes; fall back to the whole NAL.
    for (size_t take = RT_MIN(size, (size_t)1024);; take = size) {
        if (take > s->rbsp_cap) {
            rt_free(s->rbsp);
            s->rbsp_cap = take + 4096;
            s->rbsp = rt_alloc(s->rbsp_cap);
        }
        size_t n = bits_unescape(nal, take, s->rbsp);
        if (hevc_parse_slice_header(s->ps, s->rbsp, n, NULL, sh)) // the first segment is never dependent
            return true;
        if (take == size)
            return false;
    }
}

// One MP4 sample is one access unit: parameter sets, SEI and the slices of a picture.
static bool decode_sample(HevcSource *s, const uint8_t *data, uint32_t size, int64_t pts)
{
    s->slice_count = 0;
    HevcSliceHeader sh;
    bool have_header = false, end_of_sequence = false;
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
        int type = (nal[0] >> 1) & 0x3f;
        int layer = ((nal[0] & 1) << 5) | (nal[1] >> 3);
        if (layer)
            continue;
        if (type == HEVC_NAL_SPS || type == HEVC_NAL_PPS) {
            handle_parameter_set(s, nal, len, type);
            continue;
        }
        if (type == 39) { // prefix SEI: HDR metadata, if any
            handle_sei(s, nal, len);
            continue;
        }
        if (type == HEVC_NAL_EOS || type == HEVC_NAL_EOB) { // ends the picture's sequence (it comes after its slices)
            if (have_header)
                end_of_sequence = true;
            else
                s->first_picture = true;
            continue;
        }
        if (!hevc_is_slice(type))
            continue;
        if (!have_header) {
            if (!parse_slice_header(s, nal, len, &sh) || !sh.first_slice_in_pic)
                return false;
            have_header = true;
        }
        if (s->slice_count == MAX_SLICES)
            return false;
        // Decoded straight from the sample buffer: by the software decoder, or
        // copied for the GPU's (submit_picture), whichever the picture's format calls for.
        s->nals[s->slice_count].data = nal;
        s->nals[s->slice_count].size = len;
        s->slice_count++;
    }
    bool ok = !have_header || decode_picture(s, &sh, pts); // no slices (e.g. only SEI): nothing to do
    if (end_of_sequence)
        s->first_picture = true;
    return ok;
}

// ---------------------------------------------------------------------------
// VideoSource

static void hv_release(VideoSource *vs, VideoFrame *f)
{
    if (f->priv[0])
        pool_unref(&((HevcSource *)vs)->pool, (int)(intptr_t)f->priv[1]);
    memset(f, 0, sizeof(*f));
}

static MediaStatus hv_read(VideoSource *vs, VideoFrame *out)
{
    HevcSource *s = (HevcSource *)vs;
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
            && !hevc_sw_finished(s->frames[s->out[next].surface]) && hevc_sw_worker_idle(s->sw)
            && s->out_count + 2 <= MAX_OUTPUT && pool_free_count(&s->pool) >= 2)
            next = -1;
        if (next >= 0) {
            // Containers give presentation times, so the picture output next
            // (the lowest POC) has the lowest of those waiting, in a sound
            // file. Some lack composition offsets (MP4s Windows writes from
            // hardware encoders with B-frames carry decode times): taking the
            // lowest waiting time puts theirs in order.
            int k = next;
            for (int i = 0; i < s->out_count; i++)
                if (s->out[i].cvs == s->out[next].cvs && s->out[i].pts != DEMUX_NO_PTS
                    && (s->out[k].pts == DEMUX_NO_PTS || s->out[i].pts < s->out[k].pts))
                    k = i;
            int64_t t = s->out[k].pts;
            s->out[k].pts = s->out[next].pts;
            s->out[next].pts = t;
            OutPic o = s->out[next];
            s->out[next] = s->out[--s->out_count];
            if (!o.texture) // (a picture decoded in software: by its own record, decoding may since have moved)
                hevc_sw_wait(s->frames[o.surface]);
            if (s->track->no_pts) { // frames are numbered in output order
                o.pts = s->next_pts;
                s->next_pts += o.duration;
            }
            out->pts = o.pts;
            out->duration = o.duration;
            out->format = o.format;
            if (!o.texture) {
                const HevcSwFrame *f = s->frames[o.surface];
                out->plane[0] = f->out_y ? f->out_y : f->plane[0];
                out->pitch[0] = f->out_y ? f->out_pitch : f->stride[0];
                out->plane[1] = f->out_uv;
                out->pitch[1] = f->out_pitch;
                if (f->chroma != 1 || s->own_planes) { // the planes the picture above came from (gvg --compare --yuv)
                    for (int c = 0; c < 3; c++) {
                        out->full[c] = f->plane[c];
                        out->full_pitch[c] = f->stride[c] * f->bps;
                    }
                    out->full_bps = (uint8_t)f->bps;
                    out->full_chroma = (uint8_t)f->chroma;
                    out->full_bits = (uint8_t)f->bit_depth[0];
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
            continue;
        }
        if (s->track->no_pts && pkt.pts != DEMUX_NO_PTS)
            s->next_pts = pkt.pts;
        if (decode_sample(s, pkt.data, pkt.size, pkt.pts)) {
            s->bad_samples = 0;
        } else if (++s->bad_samples > 50) {
            rt_log("hevc: too many undecodable pictures");
            return MEDIA_ERROR;
        }
    }
}

static bool hv_seek(VideoSource *vs, int64_t pts)
{
    HevcSource *s = (HevcSource *)vs;
    reset_state(s);
    return demux_seek(s->dmx, pts);
}

static void hv_close(VideoSource *vs)
{
    HevcSource *s = (HevcSource *)vs;
    if (!s)
        return;
    reset_state(s);
    destroy_decoder(s);
    gpu_close(&s->gpu);
    demux_close(s->dmx);
    pool_close(&s->pool);
    rt_free(s->bitstream);
    rt_free(s->rbsp);
    rt_free(s->ps);
    rt_free(s);
}

static const VideoSourceVtbl hevc_vtbl = { hv_read, hv_release, hv_seek, hv_close };

static bool parse_hvcc(HevcSource *s, const uint8_t *c, uint32_t size)
{
    if (size < 23)
        return false;
    s->nal_length_size = (c[21] & 3) + 1;
    const uint8_t *p = c + 23, *end = c + size;
    for (int a = 0, arrays = c[22]; a < arrays && end - p >= 3; a++) {
        int type = p[0] & 0x3f, count = p[1] << 8 | p[2];
        p += 3;
        for (int k = 0; k < count && end - p >= 2; k++) {
            uint32_t len = (uint32_t)(p[0] << 8 | p[1]);
            p += 2;
            if (len > (size_t)(end - p))
                return false;
            if ((type == HEVC_NAL_SPS || type == HEVC_NAL_PPS) && len >= 2)
                handle_parameter_set(s, p, len, type);
            else if (type == 39 && len >= 2) // (declarative SEI: HDR metadata)
                handle_sei(s, p, len);
            p += len;
        }
    }
    return true;
}

// HEVC in MP4 or Matroska. Decodes on the GPU when allowed and possible,
// otherwise in software. Anything that isn't HEVC returns MEDIA_UNSUPPORTED
// so the next backend can try; `err` is set only when the file is HEVC and
// we still can't play it.
static MediaStatus open_hevc(const wchar_t *path, DemuxKind kind, int index, ID3D11Device *device, bool allow_hw,
                             bool own_planes, VideoSource **out, char *err, size_t errcap)
{
    *out = NULL;
    if (errcap)
        err[0] = 0;
    HevcSource *s = rt_alloc(sizeof(*s));
    s->base.vt = &hevc_vtbl;
    rt_strcpy(s->base.codec, sizeof(s->base.codec), "HEVC");
    s->ps = rt_alloc(sizeof(HevcParams));
    pool_init(&s->pool);
    s->first_picture = true;
    s->own_planes = own_planes;

    char why[160];
    if (!demux_open_track(&s->dmx, path, kind, index, why, sizeof(why))) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->track = demux_track(s->dmx);
    if (s->track->codec != DEMUX_HEVC) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    if (!parse_hvcc(s, s->track->config, s->track->config_size)) {
        rt_strcpy(err, errcap, "Invalid HEVC configuration record");
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    // Create the decoder now from the SPS in the configuration record, so we
    // know whether the GPU can do it; if not, decode in software.
    int sps_id = -1;
    for (int i = 0; i < HEVC_MAX_SPS && sps_id < 0; i++)
        if (s->ps->sps[i].valid)
            sps_id = i;
    s->software = !device || !allow_hw || !gpu_open(&s->gpu, device);
    s->hw_ok = !s->software;
    if (!s->software && sps_id >= 0 && !create_decoder(s, sps_id, err, errcap)) {
        rt_log("hevc: %s; using the software decoder", err);
        s->software = true;
        // A format the GPU doesn't do may give way to one it does in a later sequence; a GPU without the decoder won't.
        s->hw_ok = !gpu_format_ok(&s->ps->sps[sps_id]);
    }
    if (s->software && sps_id >= 0 && !create_decoder(s, sps_id, err, errcap)) {
        hv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->base.backend = s->software ? "GVG HEVC (software)" : "GVG HEVC (D3D11)";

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
    rt_log("hevc: %s, %u samples, %.3f s, %.2f fps, NAL length %d, rotation %u", demux_container(s->dmx),
           t->packet_count, (double)t->duration / HNS_PER_SEC, s->base.fps, s->nal_length_size, t->rotation);
    *out = &s->base;
    return MEDIA_OK;
}

MediaStatus hevc_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap)
{
    return open_hevc(path, DEMUX_VIDEO, -1, device, allow_hw, false, out, err, errcap);
}

MediaStatus hevc_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                    size_t errcap)
{
    return open_hevc(path, kind, index, NULL, false, true, out, err, errcap);
}
