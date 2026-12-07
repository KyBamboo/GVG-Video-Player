// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media_mf.c - Media Foundation decoder backend.
//
// Each source owns its own IMFSourceReader with only one stream selected, so
// the video and audio threads never contend for a reader. Video is requested
// as NV12; with advanced video processing enabled the reader converts
// anything else (and deinterlaces) for us. With a DXGI device manager the
// frames stay on the GPU as D3D11 textures.
#include "media.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <strmif.h> // ICodecAPI

#define VIDEO_STREAM ((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM)
#define AUDIO_STREAM ((DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM)

bool mf_video_p010;           // ask for P010 before NV12 (gvg --compare --ref mf on 10-bit streams)
bool mf_video_no_postprocess; // turn off the decoder's own post-filter (gvg --compare --ref mf)

typedef struct MFVideo {
    VideoSource base;
    IMFSourceReader *reader;
    IMFDXGIDeviceManager *manager;
    VideoFormat format;
    int32_t stride; // the current type's MF_MT_DEFAULT_STRIDE, bytes (0: not said)
    int64_t frame_duration;
    bool logged_path;
    uint32_t reads;                // frames read, and the time ReadSample took for them (logged on close)
    int64_t read_time, read_max;
} MFVideo;

typedef struct MFAudio {
    AudioSource base;
    IMFSourceReader *reader;
    DWORD stream; // the reader's stream index, or MF_SOURCE_READER_FIRST_AUDIO_STREAM
    WAVEFORMATEX *wfx;
} MFAudio;

// ---------------------------------------------------------------------------
// Helpers

static uint32_t type_u32(IMFMediaType *t, const GUID *key, uint32_t def)
{
    UINT32 v;
    return t && SUCCEEDED(IMFMediaType_GetUINT32(t, key, &v)) ? v : def;
}

static uint64_t type_u64(IMFMediaType *t, const GUID *key, uint64_t def)
{
    UINT64 v;
    return t && SUCCEEDED(IMFMediaType_GetUINT64(t, key, &v)) ? v : def;
}

static const char *hr_reason(HRESULT hr)
{
    if (hr == (HRESULT)0x80070002 || hr == (HRESULT)0x80070003)
        return "file not found";
    if (hr == (HRESULT)0x80070005)
        return "access denied";
    if (hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE)
        return "unsupported file type";
    if (hr == MF_E_INVALIDMEDIATYPE || hr == MF_E_TOPO_CODEC_NOT_FOUND)
        return "no decoder installed";
    if (hr == MF_E_UNSUPPORTED_SCHEME)
        return "unsupported URL scheme";
    return "error";
}

// MF subtypes are mostly "FOURCC/format tag + a fixed base GUID".
static bool is_base_guid(const GUID *g)
{
    static const BYTE tail[8] = { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 };
    return g->Data2 == 0x0000 && g->Data3 == 0x0010 && memcmp(g->Data4, tail, 8) == 0;
}

static void video_codec_name(const GUID *g, char *out, size_t cap)
{
    if (IsEqualGUID(g, &MFVideoFormat_MPEG2)) {
        rt_strcpy(out, cap, "MPEG-2");
        return;
    }
    if (!is_base_guid(g)) {
        rt_snprintf(out, cap, "{%08lx}", g->Data1);
        return;
    }
    char cc[5];
    for (int i = 0; i < 4; i++) {
        char c = (char)((g->Data1 >> (8 * i)) & 0xff);
        cc[i] = (c >= 32 && c < 127) ? c : '?';
    }
    cc[4] = 0;
    rt_strcpy(out, cap, cc);
}

static void audio_codec_name(const GUID *g, char *out, size_t cap)
{
    static const struct { uint16_t tag; const char *name; } tags[] = {
        { 0x0001, "PCM" },    { 0x0003, "Float" },  { 0x0050, "MP2" },
        { 0x0055, "MP3" },    { 0x0092, "AC3" },    { 0x0161, "WMA" },
        { 0x0162, "WMA Pro" }, { 0x0163, "WMA LL" }, { 0x1600, "AAC" },
        { 0x1610, "AAC" },    { 0x2000, "AC3" },    { 0x0008, "DTS" },
        { 0x704f, "Opus" },   { 0xf1ac, "FLAC" },   { 0x6c61, "ALAC" },
    };
    if (IsEqualGUID(g, &MFAudioFormat_Dolby_AC3)) {
        rt_strcpy(out, cap, "AC3");
        return;
    }
    if (IsEqualGUID(g, &MFAudioFormat_Dolby_DDPlus)) {
        rt_strcpy(out, cap, "E-AC3");
        return;
    }
    if (is_base_guid(g)) {
        for (size_t i = 0; i < ARRAY_COUNT(tags); i++) {
            if (tags[i].tag == g->Data1) {
                rt_strcpy(out, cap, tags[i].name);
                return;
            }
        }
    }
    rt_snprintf(out, cap, "0x%04lx", g->Data1);
}

static HRESULT create_reader(const wchar_t *path, IMFDXGIDeviceManager *manager, bool video,
                             IMFSourceReader **out)
{
    IMFAttributes *attrs = NULL;
    HRESULT hr = MFCreateAttributes(&attrs, 3);
    if (FAILED(hr))
        return hr;
    IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    if (video)
        IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    if (manager)
        IMFAttributes_SetUnknown(attrs, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)manager);
    hr = MFCreateSourceReaderFromURL(path, attrs, out);
    IMFAttributes_Release(attrs);
    return hr;
}

// Select only `stream`. Returns its native subtype, or false if absent.
static bool select_only(IMFSourceReader *r, DWORD stream, GUID *native_subtype)
{
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFMediaType *native = NULL;
    if (FAILED(IMFSourceReader_GetNativeMediaType(r, stream, 0, &native)))
        return false;
    IMFMediaType_GetGUID(native, &MF_MT_SUBTYPE, native_subtype);
    IMFMediaType_Release(native);
    return SUCCEEDED(IMFSourceReader_SetStreamSelection(r, stream, TRUE));
}

static HRESULT set_output_type(IMFSourceReader *r, DWORD stream, const GUID *major, const GUID *subtype)
{
    IMFMediaType *t = NULL;
    HRESULT hr = MFCreateMediaType(&t);
    if (FAILED(hr))
        return hr;
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, major);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, subtype);
    hr = IMFSourceReader_SetCurrentMediaType(r, stream, NULL, t);
    IMFMediaType_Release(t);
    return hr;
}

static int64_t reader_duration(IMFSourceReader *r)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    int64_t d = 0;
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(r, (DWORD)MF_SOURCE_READER_MEDIASOURCE,
                                                           &MF_PD_DURATION, &v))
        && v.vt == VT_UI8)
        d = (int64_t)v.uhVal.QuadPart;
    PropVariantClear(&v);
    return d;
}

static bool reader_seek(IMFSourceReader *r, int64_t pts)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_I8;
    v.hVal.QuadPart = pts;
    HRESULT hr = IMFSourceReader_SetCurrentPosition(r, &GUID_NULL, &v);
    if (FAILED(hr))
        rt_log("mf: seek to %lld failed: 0x%08lx", (long long)pts, (unsigned long)hr);
    return SUCCEEDED(hr);
}

static bool get_aperture(IMFMediaType *t, uint32_t w, uint32_t h, VideoFormat *f)
{
    static const GUID *keys[] = { &MF_MT_MINIMUM_DISPLAY_APERTURE, &MF_MT_GEOMETRIC_APERTURE };
    for (size_t i = 0; t && i < ARRAY_COUNT(keys); i++) {
        MFVideoArea a;
        UINT32 got = 0;
        if (FAILED(IMFMediaType_GetBlob(t, keys[i], (UINT8 *)&a, sizeof(a), &got)) || got != sizeof(a))
            continue;
        if (a.OffsetX.value < 0 || a.OffsetY.value < 0 || a.Area.cx <= 0 || a.Area.cy <= 0)
            continue;
        uint32_t x = (uint32_t)a.OffsetX.value, y = (uint32_t)a.OffsetY.value;
        if (x + (uint32_t)a.Area.cx > w || y + (uint32_t)a.Area.cy > h)
            continue;
        f->crop_x = x;
        f->crop_y = y;
        f->crop_w = (uint32_t)a.Area.cx;
        f->crop_h = (uint32_t)a.Area.cy;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Video

static void video_update_format(MFVideo *s)
{
    IMFMediaType *cur = NULL, *native = NULL;
    IMFSourceReader_GetCurrentMediaType(s->reader, VIDEO_STREAM, &cur);
    IMFSourceReader_GetNativeMediaType(s->reader, VIDEO_STREAM, (DWORD)MF_SOURCE_READER_CURRENT_TYPE_INDEX, &native);

    VideoFormat f = { 0 };
    GUID sub = { 0 };
    if (cur)
        IMFMediaType_GetGUID(cur, &MF_MT_SUBTYPE, &sub);
    if (IsEqualGUID(&sub, &MFVideoFormat_NV12))
        f.pixfmt = PIXFMT_NV12;
    else if (IsEqualGUID(&sub, &MFVideoFormat_P010))
        f.pixfmt = PIXFMT_P010;
    else if (IsEqualGUID(&sub, &MFVideoFormat_RGB32) || IsEqualGUID(&sub, &MFVideoFormat_ARGB32))
        f.pixfmt = PIXFMT_BGRA;

    uint64_t size = type_u64(cur, &MF_MT_FRAME_SIZE, 0);
    f.width = (uint32_t)(size >> 32);
    f.height = (uint32_t)size;
    f.crop_w = f.width;
    f.crop_h = f.height;
    uint64_t native_size = type_u64(native, &MF_MT_FRAME_SIZE, 0);
    if (!get_aperture(cur, f.width, f.height, &f) && native_size == size)
        get_aperture(native, f.width, f.height, &f);

    uint64_t par = type_u64(cur, &MF_MT_PIXEL_ASPECT_RATIO, type_u64(native, &MF_MT_PIXEL_ASPECT_RATIO, 0));
    f.par_num = (uint32_t)(par >> 32);
    f.par_den = (uint32_t)par;
    if (!f.par_num || !f.par_den)
        f.par_num = f.par_den = 1;

    uint32_t matrix = type_u32(cur, &MF_MT_YUV_MATRIX, type_u32(native, &MF_MT_YUV_MATRIX, 0));
    switch (matrix) {
    case MFVideoTransferMatrix_BT709: f.matrix = COLOR_BT709; break;
    case MFVideoTransferMatrix_BT601: f.matrix = COLOR_BT601; break;
    case MFVideoTransferMatrix_BT2020_10:
    case MFVideoTransferMatrix_BT2020_12: f.matrix = COLOR_BT2020; break;
    default: f.matrix = (f.crop_w > 1024 || f.crop_h > 576) ? COLOR_BT709 : COLOR_BT601; break;
    }
    uint32_t range = type_u32(cur, &MF_MT_VIDEO_NOMINAL_RANGE, type_u32(native, &MF_MT_VIDEO_NOMINAL_RANGE, 0));
    f.full_range = range == MFNominalRange_0_255;
    // Its primaries and transfer function, as H.273's codes
    uint32_t prim = type_u32(cur, &MF_MT_VIDEO_PRIMARIES, type_u32(native, &MF_MT_VIDEO_PRIMARIES, 0));
    uint32_t tf = type_u32(cur, &MF_MT_TRANSFER_FUNCTION, type_u32(native, &MF_MT_TRANSFER_FUNCTION, 0));
    f.primaries = prim == MFVideoPrimaries_BT709 ? 1 : prim == MFVideoPrimaries_BT2020 ? 9 : prim == MFVideoPrimaries_DCI_P3 ? 11
                : prim == MFVideoPrimaries_BT470_2_SysBG ? 5 : prim == MFVideoPrimaries_SMPTE170M ? 6
                : prim == MFVideoPrimaries_SMPTE240M ? 7 : 0;
    f.transfer = tf == MFVideoTransFunc_709 ? 1 : tf == MFVideoTransFunc_2020 ? 14 : tf == MFVideoTransFunc_sRGB ? 13
               : tf == MFVideoTransFunc_2084 ? 16 : tf == MFVideoTransFunc_HLG ? 18 : tf == MFVideoTransFunc_22 ? 4
               : tf == MFVideoTransFunc_28 ? 5 : tf == MFVideoTransFunc_10 ? 8 : 0;

    uint64_t rate = type_u64(cur, &MF_MT_FRAME_RATE, type_u64(native, &MF_MT_FRAME_RATE, 0));
    uint32_t rn = (uint32_t)(rate >> 32), rd = (uint32_t)rate;
    if (rn && rd) {
        s->base.fps = (double)rn / rd;
        s->frame_duration = (int64_t)rd * HNS_PER_SEC / rn;
    } else {
        s->frame_duration = HNS_PER_SEC / 25;
    }

    // MFVideoRotationFormat: how far the stored picture is turned counterclockwise,
    // so the display turns it that far clockwise.
    uint32_t rotation = type_u32(cur, &MF_MT_VIDEO_ROTATION, type_u32(native, &MF_MT_VIDEO_ROTATION, 0));
    f.rotation = (uint16_t)(rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0);

    s->format = f;
    s->stride = (int32_t)type_u32(cur, &MF_MT_DEFAULT_STRIDE, 0);
    s->base.display_height = f.crop_h;
    s->base.display_width = (uint32_t)((uint64_t)f.crop_w * f.par_num / f.par_den);
    if (f.rotation == 90 || f.rotation == 270) {
        uint32_t t = s->base.display_width;
        s->base.display_width = s->base.display_height;
        s->base.display_height = t;
    }
    rt_log("mf: video %ux%u crop %u,%u %ux%u par %u:%u %s %s range, %.3f fps, rotation %u", f.width, f.height,
           f.crop_x, f.crop_y, f.crop_w, f.crop_h, f.par_num, f.par_den,
           f.matrix == COLOR_BT709 ? "BT.709" : f.matrix == COLOR_BT2020 ? "BT.2020" : "BT.601",
           f.full_range ? "full" : "limited", s->base.fps, f.rotation);

    SAFE_RELEASE(cur);
    SAFE_RELEASE(native);
}

static void mfv_release(VideoSource *vs, VideoFrame *f)
{
    (void)vs;
    IMF2DBuffer *b2 = f->priv[2];
    if (b2) {
        IMF2DBuffer_Unlock2D(b2);
        IMF2DBuffer_Release(b2);
    }
    IMFMediaBuffer *buf = f->priv[1];
    if (buf) {
        if (f->priv[3])
            IMFMediaBuffer_Unlock(buf);
        IMFMediaBuffer_Release(buf);
    }
    if (f->texture)
        ID3D11Texture2D_Release(f->texture);
    IMFSample *sample = f->priv[0];
    if (sample)
        IMFSample_Release(sample);
    memset(f, 0, sizeof(*f));
}

static bool fill_frame(MFVideo *s, IMFSample *sample, VideoFrame *out)
{
    IMFMediaBuffer *buf = NULL;
    if (FAILED(IMFSample_GetBufferByIndex(sample, 0, &buf)))
        return false;
    out->priv[0] = sample;
    out->format = s->format;

    // GPU frame?
    IMFDXGIBuffer *dx = NULL;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMFDXGIBuffer, (void **)&dx))) {
        HRESULT hr = IMFDXGIBuffer_GetResource(dx, &IID_ID3D11Texture2D, (void **)&out->texture);
        if (SUCCEEDED(hr))
            hr = IMFDXGIBuffer_GetSubresourceIndex(dx, &out->subresource);
        IMFDXGIBuffer_Release(dx);
        IMFMediaBuffer_Release(buf);
        if (FAILED(hr))
            return false;
        s->base.hardware = true;
        return true;
    }

    // CPU frame: keep the buffer locked until the frame is released.
    const VideoFormat *f = &s->format;
    BYTE *scan0 = NULL;
    LONG pitch = 0;
    IMF2DBuffer *b2 = NULL;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMF2DBuffer, (void **)&b2))) {
        if (SUCCEEDED(IMF2DBuffer_Lock2D(b2, &scan0, &pitch))) {
            out->priv[2] = b2;
        } else {
            IMF2DBuffer_Release(b2);
            scan0 = NULL;
        }
    }
    if (!scan0) {
        BYTE *data = NULL;
        DWORD len = 0;
        if (FAILED(IMFMediaBuffer_Lock(buf, &data, NULL, &len))) {
            IMFMediaBuffer_Release(buf);
            return false;
        }
        out->priv[3] = (void *)1; // locked with Lock(), not Lock2D()
        pitch = (LONG)(f->pixfmt == PIXFMT_BGRA ? f->width * 4 : f->pixfmt == PIXFMT_P010 ? f->width * 2 : f->width);
        // rows padded past the width (an odd width, say): the type's stride, else what the buffer's length says
        // when it is a whole number of such rows a little wider (not rows padded below, as a 1088-row 1080p has)
        DWORD rows = f->height + (f->height + 1) / 2;
        if (s->stride > pitch)
            pitch = s->stride;
        else if ((f->pixfmt == PIXFMT_NV12 || f->pixfmt == PIXFMT_P010) && rows && len % rows == 0 &&
                 len / rows > (DWORD)pitch && len / rows < (DWORD)pitch + 128)
            pitch = (LONG)(len / rows);
        scan0 = data;
    }
    out->priv[1] = buf;
    out->plane[0] = scan0;
    out->pitch[0] = pitch;
    if (f->pixfmt == PIXFMT_NV12 || f->pixfmt == PIXFMT_P010) {
        out->plane[1] = scan0 + (ptrdiff_t)pitch * f->height;
        out->pitch[1] = pitch;
    }
    return true;
}

static MediaStatus mfv_read(VideoSource *vs, VideoFrame *out)
{
    MFVideo *s = (MFVideo *)vs;
    memset(out, 0, sizeof(*out));
    for (;;) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        int64_t t0 = rt_now_hns();
        HRESULT hr = IMFSourceReader_ReadSample(s->reader, VIDEO_STREAM, 0, NULL, &flags, &ts, &sample);
        int64_t took = rt_now_hns() - t0;
        s->read_time += took;
        s->read_max = RT_MAX(s->read_max, took);
        s->reads += sample != NULL;
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            rt_log("mf: video ReadSample failed: 0x%08lx", (unsigned long)hr);
            SAFE_RELEASE(sample);
            return MEDIA_ERROR;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
            video_update_format(s);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            SAFE_RELEASE(sample);
            return MEDIA_EOF;
        }
        if (!sample)
            continue; // stream tick (gap in the stream)

        if (!fill_frame(s, sample, out)) {
            mfv_release(vs, out);
            continue;
        }
        LONGLONG dur = 0;
        IMFSample_GetSampleDuration(sample, &dur);
        out->pts = ts;
        out->duration = dur > 0 ? dur : s->frame_duration;
        if (!s->logged_path) {
            s->logged_path = true;
            rt_log("mf: video frames are in %s memory", out->texture ? "GPU" : "system");
        }
        return MEDIA_OK;
    }
}

static bool mfv_seek(VideoSource *vs, int64_t pts)
{
    return reader_seek(((MFVideo *)vs)->reader, pts);
}

static void mfv_close(VideoSource *vs)
{
    MFVideo *s = (MFVideo *)vs;
    if (!s)
        return;
    if (s->reads)
        rt_log("mf: %u video frames read, %.1f ms a frame on average (longest %.1f ms)", s->reads,
               (double)s->read_time / s->reads / HNS_PER_MS, (double)s->read_max / HNS_PER_MS);
    SAFE_RELEASE(s->reader);
    SAFE_RELEASE(s->manager);
    rt_free(s);
}

static const VideoSourceVtbl mf_video_vtbl = { mfv_read, mfv_release, mfv_seek, mfv_close };

// CODECAPI_AVDecDisableVideoPostProcessing on the reader's video decoder: Windows' MPEG-4 Part 2 decoder deblocks
// and derings its pictures by default, which a decoder following the standard doesn't.
static void disable_postprocess(IMFSourceReader *r)
{
    static const GUID iid_codecapi = { 0x901db4c7, 0x31ce, 0x41a2, { 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda } };
    static const GUID api = { 0xf8749193, 0x667a, 0x4f2c, { 0xa9, 0xe8, 0x5d, 0x4a, 0xf9, 0x24, 0xf0, 0x8f } };
    IMFSourceReaderEx *rx = NULL;
    if (FAILED(IMFSourceReader_QueryInterface(r, &IID_IMFSourceReaderEx, (void **)&rx)))
        return;
    for (DWORD i = 0;; i++) {
        GUID category;
        IMFTransform *t = NULL;
        if (FAILED(IMFSourceReaderEx_GetTransformForStream(rx, VIDEO_STREAM, i, &category, &t)))
            break;
        ICodecAPI *c = NULL;
        if (IsEqualGUID(&category, &MFT_CATEGORY_VIDEO_DECODER)
            && SUCCEEDED(IMFTransform_QueryInterface(t, &iid_codecapi, (void **)&c))) {
            VARIANT v;
            memset(&v, 0, sizeof(v)); // (VariantInit would need oleaut32)
            v.vt = VT_UI4;
            v.ulVal = 1;
            HRESULT hr = ICodecAPI_SetValue(c, &api, &v);
            rt_log("mf: the decoder's post-processing %s (0x%08lx)", SUCCEEDED(hr) ? "turned off" : "stays",
                   (unsigned long)hr);
            ICodecAPI_Release(c);
        }
        IMFTransform_Release(t);
    }
    IMFSourceReaderEx_Release(rx);
}

// The reader for the file's video (with s->manager, if any), its codec named (*native) and
// its output NV12 (or RGB32; P010 first with mf_video_p010)
static MediaStatus open_video_reader(MFVideo *s, const wchar_t *path, GUID *native, char *err, size_t errcap)
{
    HRESULT hr = create_reader(path, s->manager, true, &s->reader);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Cannot open file (%s, 0x%08lx)", hr_reason(hr), (unsigned long)hr);
        // A file type it doesn't know (raw E-AC-3, say): no video it can find
        return hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE ? MEDIA_NO_STREAM : MEDIA_ERROR;
    }
    if (!select_only(s->reader, VIDEO_STREAM, native)) {
        rt_snprintf(err, errcap, "No video stream");
        return MEDIA_NO_STREAM;
    }
    video_codec_name(native, s->base.codec, sizeof(s->base.codec));
    hr = E_FAIL;
    if (mf_video_p010)
        hr = set_output_type(s->reader, VIDEO_STREAM, &MFMediaType_Video, &MFVideoFormat_P010);
    if (FAILED(hr))
        hr = set_output_type(s->reader, VIDEO_STREAM, &MFMediaType_Video, &MFVideoFormat_NV12);
    if (FAILED(hr))
        hr = set_output_type(s->reader, VIDEO_STREAM, &MFMediaType_Video, &MFVideoFormat_RGB32);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "No decoder for video codec %s (0x%08lx)", s->base.codec, (unsigned long)hr);
        return MEDIA_UNSUPPORTED;
    }
    if (mf_video_no_postprocess)
        disable_postprocess(s->reader);
    return MEDIA_OK;
}

// Codecs graphics chips decode (DXVA), for which the reader gets the D3D11 device. For the
// others Windows decodes in software, and with the device the reader copies each frame into
// GPU memory through a video processor: 46 ms a 720p WMV 8 frame here (when Windows decoded it), more
// than a frame lasts, against 1 ms, decoding included, into system memory for the renderer to
// upload. (Windows' WMV decoder calls itself D3D11-aware for WMV 9's sake, so asking the
// decoder doesn't tell.)
#define FOURCC_LE(a, b, c, d) ((DWORD)(a) | (DWORD)(b) << 8 | (DWORD)(c) << 16 | (DWORD)(d) << 24)
static bool gpu_codec(const GUID *g)
{
    static const DWORD fourcc[] = { FOURCC_LE('H', '2', '6', '4'), FOURCC_LE('A', 'V', 'C', '1'),
                                    FOURCC_LE('H', 'E', 'V', 'C'), FOURCC_LE('H', 'V', 'C', '1'),
                                    FOURCC_LE('V', 'P', '9', '0'), FOURCC_LE('A', 'V', '0', '1'),
                                    FOURCC_LE('W', 'M', 'V', '3'), FOURCC_LE('W', 'V', 'C', '1') };
    if (IsEqualGUID(g, &MFVideoFormat_MPEG2))
        return true;
    for (size_t i = 0; is_base_guid(g) && i < ARRAY_COUNT(fourcc); i++)
        if (g->Data1 == fourcc[i])
            return true;
    return false;
}

MediaStatus mf_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw,
                          VideoSource **out, char *err, size_t errcap)
{
    *out = NULL;
    MFVideo *s = rt_alloc(sizeof(*s));
    s->base.vt = &mf_video_vtbl;
    s->base.backend = "Media Foundation";

    if (device && allow_hw) {
        UINT token = 0;
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &s->manager))
            && FAILED(IMFDXGIDeviceManager_ResetDevice(s->manager, (IUnknown *)device, token)))
            SAFE_RELEASE(s->manager);
    }

    // First without the device: only a codec graphics chips decode gets it (gpu_codec), the file
    // then opened again
    IMFDXGIDeviceManager *manager = s->manager;
    s->manager = NULL;
    GUID native = { 0 };
    MediaStatus st = open_video_reader(s, path, &native, err, errcap);
    if (st == MEDIA_OK && manager && gpu_codec(&native)) {
        SAFE_RELEASE(s->reader);
        s->manager = manager;
        manager = NULL;
        st = open_video_reader(s, path, &native, err, errcap);
    }
    SAFE_RELEASE(manager);
    if (st != MEDIA_OK) {
        mfv_close(&s->base);
        return st;
    }

    video_update_format(s);
    if (s->format.pixfmt == PIXFMT_NONE || !s->format.width || !s->format.height) {
        rt_snprintf(err, errcap, "Unusable video output format for %s", s->base.codec);
        mfv_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }
    s->base.duration = reader_duration(s->reader);
    rt_log("mf: video codec %s, duration %.3f s, d3d manager %s", s->base.codec,
           (double)s->base.duration / HNS_PER_SEC, s->manager ? "yes" : "no");
    *out = &s->base;
    return MEDIA_OK;
}

// ---------------------------------------------------------------------------
// Audio

static void mfa_release(AudioSource *as, AudioChunk *c)
{
    (void)as;
    IMFMediaBuffer *buf = c->priv[1];
    if (buf) {
        IMFMediaBuffer_Unlock(buf);
        IMFMediaBuffer_Release(buf);
    }
    IMFSample *sample = c->priv[0];
    if (sample)
        IMFSample_Release(sample);
    memset(c, 0, sizeof(*c));
}

static MediaStatus mfa_read(AudioSource *as, AudioChunk *out)
{
    MFAudio *s = (MFAudio *)as;
    memset(out, 0, sizeof(*out));
    for (;;) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(s->reader, s->stream, 0, NULL, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR)) {
            rt_log("mf: audio ReadSample failed: 0x%08lx", (unsigned long)hr);
            SAFE_RELEASE(sample);
            return MEDIA_ERROR;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
            rt_log("mf: audio format changed mid-stream (ignored)");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            SAFE_RELEASE(sample);
            return MEDIA_EOF;
        }
        if (!sample)
            continue;

        IMFMediaBuffer *buf = NULL;
        BYTE *data = NULL;
        DWORD len = 0;
        if (FAILED(IMFSample_ConvertToContiguousBuffer(sample, &buf))) {
            IMFSample_Release(sample);
            continue;
        }
        if (FAILED(IMFMediaBuffer_Lock(buf, &data, NULL, &len))) {
            IMFMediaBuffer_Release(buf);
            IMFSample_Release(sample);
            continue;
        }
        out->pts = ts;
        out->data = data;
        out->size = len;
        out->priv[0] = sample;
        out->priv[1] = buf;
        return MEDIA_OK;
    }
}

static bool mfa_seek(AudioSource *as, int64_t pts)
{
    return reader_seek(((MFAudio *)as)->reader, pts);
}

static void mfa_close(AudioSource *as)
{
    MFAudio *s = (MFAudio *)as;
    if (!s)
        return;
    SAFE_RELEASE(s->reader);
    if (s->wfx)
        CoTaskMemFree(s->wfx);
    rt_free(s);
}

static const AudioSourceVtbl mf_audio_vtbl = { mfa_read, mfa_release, mfa_seek, mfa_close };

// The reader's index of the n'th audio stream, or -1.
static int nth_audio_stream(IMFSourceReader *r, int n)
{
    for (DWORD i = 0; i < 64; i++) {
        IMFMediaType *t = NULL;
        HRESULT hr = IMFSourceReader_GetNativeMediaType(r, i, 0, &t);
        if (hr == MF_E_INVALIDSTREAMNUMBER)
            break;
        GUID major = { 0 };
        if (SUCCEEDED(hr))
            IMFMediaType_GetGUID(t, &MF_MT_MAJOR_TYPE, &major);
        SAFE_RELEASE(t);
        if (SUCCEEDED(hr) && IsEqualGUID(&major, &MFMediaType_Audio) && !n--)
            return (int)i;
    }
    return -1;
}

// A stream's language or name, as the source describes it
static void stream_string(IMFSourceReader *r, DWORD i, const GUID *key, char *out, size_t cap)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    out[0] = 0;
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(r, i, key, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
        rt_snprintf(out, cap, "%ls", v.pwszVal);
    PropVariantClear(&v);
}

int mf_audio_tracks(const wchar_t *path, DemuxTrackInfo *out, int cap)
{
    IMFSourceReader *r = NULL;
    if (FAILED(create_reader(path, NULL, false, &r)))
        return 0;
    int n = 0;
    for (int k = 0; n < cap; k++) {
        int i = nth_audio_stream(r, k);
        if (i < 0)
            break;
        IMFMediaType *t = NULL;
        DemuxTrackInfo *e = &out[n++];
        memset(e, 0, sizeof(*e));
        if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(r, (DWORD)i, 0, &t))) {
            GUID sub = { 0 };
            IMFMediaType_GetGUID(t, &MF_MT_SUBTYPE, &sub);
            audio_codec_name(&sub, e->codec_name, sizeof(e->codec_name));
            e->channels = (int)type_u32(t, &MF_MT_AUDIO_NUM_CHANNELS, 0);
            e->sample_rate = type_u32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
            IMFMediaType_Release(t);
        }
        stream_string(r, (DWORD)i, &MF_SD_LANGUAGE, e->lang, sizeof(e->lang));
        stream_string(r, (DWORD)i, &MF_SD_STREAM_NAME, e->name, sizeof(e->name));
    }
    IMFSourceReader_Release(r);
    return n;
}

MediaStatus mf_open_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap)
{
    *out = NULL;
    MFAudio *s = rt_alloc(sizeof(*s));
    s->base.vt = &mf_audio_vtbl;
    s->base.backend = "Media Foundation";
    s->stream = AUDIO_STREAM;

    HRESULT hr = create_reader(path, NULL, false, &s->reader);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Cannot open file (%s, 0x%08lx)", hr_reason(hr), (unsigned long)hr);
        mfa_close(&s->base);
        return hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE ? MEDIA_UNSUPPORTED : MEDIA_ERROR;
    }
    if (track >= 0) {
        int i = nth_audio_stream(s->reader, track);
        if (i < 0) {
            rt_snprintf(err, errcap, "No audio track %d", track + 1);
            mfa_close(&s->base);
            return MEDIA_NO_STREAM;
        }
        s->stream = (DWORD)i;
        s->base.track = track;
    }

    GUID native = { 0 };
    if (!select_only(s->reader, s->stream, &native)) {
        rt_snprintf(err, errcap, "No audio stream");
        mfa_close(&s->base);
        return MEDIA_NO_STREAM;
    }
    audio_codec_name(&native, s->base.codec, sizeof(s->base.codec));

    hr = set_output_type(s->reader, s->stream, &MFMediaType_Audio, &MFAudioFormat_Float);
    if (FAILED(hr))
        hr = set_output_type(s->reader, s->stream, &MFMediaType_Audio, &MFAudioFormat_PCM);
    IMFMediaType *cur = NULL;
    if (SUCCEEDED(hr))
        hr = IMFSourceReader_GetCurrentMediaType(s->reader, s->stream, &cur);
    UINT32 wfx_size = 0;
    if (SUCCEEDED(hr))
        hr = MFCreateWaveFormatExFromMFMediaType(cur, &s->wfx, &wfx_size, MFWaveFormatExConvertFlag_Normal);
    SAFE_RELEASE(cur);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "No decoder for audio codec %s (0x%08lx)", s->base.codec, (unsigned long)hr);
        mfa_close(&s->base);
        return MEDIA_UNSUPPORTED;
    }

    s->base.format = s->wfx;
    s->base.duration = reader_duration(s->reader);
    rt_log("mf: audio codec %s -> %u Hz, %u ch, %u bit", s->base.codec, (unsigned)s->wfx->nSamplesPerSec,
           (unsigned)s->wfx->nChannels, (unsigned)s->wfx->wBitsPerSample);
    *out = &s->base;
    return MEDIA_OK;
}
