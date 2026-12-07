// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmvoracle.c - build\wmvoracle.dll: Windows' WMV encoders and decoder (their
// Media Foundation transforms) as black boxes for the scripts in
// tools\wmvprobe. The encoder makes test streams from raw frames; the decoder
// turns access units we hand it, ours or the encoder's, into raw frames.
// Nothing else of them is looked at.
//
// Built by build.bat (no C runtime, like the rest of GVG), loaded with ctypes.
#include "../../src/rt.h"
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <mediaobj.h>
#include <propsys.h>
#include <icodecapi.h>

DEFINE_GUID(IID_IWMCodecPrivateData_, 0x73f0be8e, 0x57f7, 0x4f01, 0xaa, 0x66, 0x9f, 0x57, 0x34, 0x0c, 0xfe, 0x0e);
DEFINE_GUID(FORMAT_VideoInfo_, 0x05589f80, 0xc356, 0x11ce, 0xbf, 0x01, 0x00, 0xaa, 0x00, 0x55, 0x59, 0x5a);
DEFINE_GUID(FORMAT_VideoInfo2_, 0xf72a76a0, 0xeb0a, 0x11d0, 0xac, 0xe4, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba);
DEFINE_GUID(IID_IPropertyBag_, 0x55272a00, 0x42cb, 0x11ce, 0x81, 0x35, 0x00, 0xaa, 0x00, 0x4b, 0xb8, 0x51);

// Extra attributes for the media types and samples (wv_set_attrs; for the interlace probes), and what came back on the
// samples out (wv_flags). None set: everything as before.
#pragma pack(push, 1)
typedef struct Attr {
    GUID key;
    int32_t kind; // 0 UINT32, 1 UINT64
    int32_t pad;
    uint64_t value;
} Attr;
#pragma pack(pop)
enum { AT_ENC_IN, AT_ENC_OUT, AT_DEC_IN, AT_ENC_SAMPLE, AT_DEC_SAMPLE, AT_COUNT, AT_MAX = 16 };
static Attr g_attrs[AT_COUNT][AT_MAX];
static int g_nattrs[AT_COUNT];
static int g_vih2;            // the partial output type as a VIDEOINFOHEADER2 (keeps the interlace flags)
static int g_dec_interlace = -1; // MF_MT_INTERLACE_MODE of the decoder's output type, -1 none
#define FLAG_MAX 4096
static int32_t g_flags[2][FLAG_MAX][4]; // encoder out, decoder out: Interlaced, BottomFieldFirst, RepeatFirstField, SingleField (-1 absent)
static int g_nflags[2];
static const uint16_t *g_bag_names; // IPropertyBag writes on the encoder (wv_bag_props): names one after another
static const int32_t *g_bag_vals;   // vt, value for each
static int g_nbag;

typedef struct CodecPrivate CodecPrivate;
typedef struct CodecPrivateVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(CodecPrivate *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(CodecPrivate *);
    ULONG(STDMETHODCALLTYPE *Release)(CodecPrivate *);
    HRESULT(STDMETHODCALLTYPE *SetPartialOutputType)(CodecPrivate *, DMO_MEDIA_TYPE *);
    HRESULT(STDMETHODCALLTYPE *GetPrivateData)(CodecPrivate *, BYTE *, ULONG *);
} CodecPrivateVtbl;
struct CodecPrivate {
    const CodecPrivateVtbl *lpVtbl;
};

static void start(void)
{
    static bool started;
    if (!started) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_FULL);
        started = true;
    }
}

static GUID fourcc_guid(uint32_t f)
{
    GUID g = MFVideoFormat_Base;
    g.Data1 = f;
    return g;
}

static IMFTransform *find_mft(uint32_t fourcc, bool enc)
{
    start();
    GUID sub = fourcc_guid(fourcc);
    MFT_REGISTER_TYPE_INFO ti = { MFMediaType_Video, sub };
    IMFActivate **a = NULL;
    UINT32 n = 0;
    IMFTransform *t = NULL;
    // (decoders: Windows' own software ones, never a GPU driver's, which a graphics driver may register for some
    // formats, AMD's for MPEG-4 Part 2 here, and which refuse to work without a Direct3D device)
    UINT32 flags = enc ? MFT_ENUM_FLAG_ALL : MFT_ENUM_FLAG_ALL & ~(UINT32)MFT_ENUM_FLAG_HARDWARE;
    HRESULT hr = MFTEnumEx(enc ? MFT_CATEGORY_VIDEO_ENCODER : MFT_CATEGORY_VIDEO_DECODER, flags,
                           enc ? NULL : &ti, enc ? &ti : NULL, &a, &n);
    if (SUCCEEDED(hr) && n)
        IMFActivate_ActivateObject(a[0], &IID_IMFTransform, (void **)&t);
    for (UINT32 i = 0; i < n; i++)
        IMFActivate_Release(a[i]);
    CoTaskMemFree(a);
    return t;
}

// One property to set on the encoder: on its property store when pid >= 0 (key
// fmtid, pid), on its ICodecAPI when pid < 0 (key the API's GUID).
#pragma pack(push, 1)
typedef struct Prop {
    GUID key;
    int32_t pid;
    int32_t vt; // VT_I4 3, VT_UI4 19, VT_BOOL 11
    int32_t value;
} Prop;
#pragma pack(pop)

// Up to cap property store keys (20 bytes each: GUID, pid) of the encoder for fourcc (the decoder with
// wv_list_props_dec). Returns the count, or -1.
static int list_props(uint32_t fourcc, bool enc, uint8_t *out, int cap);

__declspec(dllexport) int wv_list_props(uint32_t fourcc, uint8_t *out, int cap)
{
    return list_props(fourcc, true, out, cap);
}

__declspec(dllexport) int wv_list_props_dec(uint32_t fourcc, uint8_t *out, int cap)
{
    return list_props(fourcc, false, out, cap);
}

// Whether the decoder's ICodecAPI supports each of count GUIDs, as wv_codecapi.
__declspec(dllexport) int wv_codecapi_dec(uint32_t fourcc, const GUID *keys, int count, int32_t *flags)
{
    IMFTransform *t = find_mft(fourcc, false);
    if (!t)
        return -1;
    ICodecAPI *api = NULL;
    int r = -2;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_ICodecAPI, (void **)&api))) {
        for (int i = 0; i < count; i++)
            flags[i] = ICodecAPI_IsSupported(api, &keys[i]) == S_OK;
        ICodecAPI_Release(api);
        r = 0;
    }
    IMFTransform_Release(t);
    return r;
}

static int list_props(uint32_t fourcc, bool enc, uint8_t *out, int cap)
{
    IMFTransform *t = find_mft(fourcc, enc);
    if (!t)
        return -1;
    IPropertyStore *ps = NULL;
    int n = -2;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_IPropertyStore, (void **)&ps))) {
        DWORD c = 0;
        IPropertyStore_GetCount(ps, &c);
        n = (int)c;
        for (int i = 0; i < n && i < cap; i++) {
            PROPERTYKEY k;
            IPropertyStore_GetAt(ps, (DWORD)i, &k);
            memcpy(out + 20 * i, &k.fmtid, 16);
            memcpy(out + 20 * i + 16, &k.pid, 4);
        }
        IPropertyStore_Release(ps);
    }
    IMFTransform_Release(t);
    return n;
}

// Whether the encoder's ICodecAPI supports each of count GUIDs: sets flags[i] to 1 (supported) or 0. -1: no ICodecAPI.
__declspec(dllexport) int wv_codecapi(uint32_t fourcc, const GUID *keys, int count, int32_t *flags)
{
    IMFTransform *t = find_mft(fourcc, true);
    if (!t)
        return -1;
    ICodecAPI *api = NULL;
    int r = -2;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_ICodecAPI, (void **)&api))) {
        for (int i = 0; i < count; i++)
            flags[i] = ICodecAPI_IsSupported(api, &keys[i]) == S_OK;
        ICodecAPI_Release(api);
        r = 0;
    }
    IMFTransform_Release(t);
    return r;
}

static void set_props(IMFTransform *t, const Prop *props, int count)
{
    IPropertyStore *ps = NULL;
    ICodecAPI *api = NULL;
    IMFTransform_QueryInterface(t, &IID_IPropertyStore, (void **)&ps);
    IMFTransform_QueryInterface(t, &IID_ICodecAPI, (void **)&api);
    for (int i = 0; i < count; i++) {
        PROPVARIANT v;
        PropVariantInit(&v);
        v.vt = (VARTYPE)props[i].vt;
        if (v.vt == VT_BOOL)
            v.boolVal = props[i].value ? VARIANT_TRUE : VARIANT_FALSE;
        else
            v.lVal = props[i].value;
        if (props[i].pid >= 0 && ps) {
            PROPERTYKEY k;
            k.fmtid = props[i].key;
            k.pid = (DWORD)props[i].pid;
            IPropertyStore_SetValue(ps, &k, &v);
        } else if (props[i].pid < 0 && api) {
            VARIANT w;
            VariantInit(&w);
            w.vt = v.vt;
            if (w.vt == VT_BOOL)
                w.boolVal = v.boolVal;
            else
                w.lVal = v.lVal;
            ICodecAPI_SetValue(api, &props[i].key, &w);
        }
    }
    if (ps)
        IPropertyStore_Release(ps);
    if (api)
        ICodecAPI_Release(api);
}

static void apply_attrs(IMFAttributes *x, int which)
{
    for (int i = 0; i < g_nattrs[which]; i++) {
        const Attr *a = &g_attrs[which][i];
        if (a->kind == 1)
            IMFAttributes_SetUINT64(x, &a->key, a->value);
        else
            IMFAttributes_SetUINT32(x, &a->key, (UINT32)a->value);
    }
}

static void record_flags(IMFSample *s, int which)
{
    static const GUID *const keys[4] = { &MFSampleExtension_Interlaced, &MFSampleExtension_BottomFieldFirst,
                                         &MFSampleExtension_RepeatFirstField, &MFSampleExtension_SingleField };
    if (g_nflags[which] >= FLAG_MAX)
        return;
    int32_t *f = g_flags[which][g_nflags[which]++];
    for (int k = 0; k < 4; k++) {
        UINT32 v = 0;
        f[k] = SUCCEEDED(IMFSample_GetUINT32(s, keys[k], &v)) ? (int32_t)v : -1;
    }
}

// Extra attributes on a media type or sample from now on: which 0 encoder input type, 1 encoder output type, 2 decoder
// input type, 3 each encoder input sample, 4 each decoder input sample (records as Attr, copied); n 0 clears.
__declspec(dllexport) int wv_set_attrs(int which, const Attr *a, int n)
{
    if (which < 0 || which >= AT_COUNT || n < 0 || n > AT_MAX)
        return -1;
    memcpy(g_attrs[which], a, (size_t)n * sizeof(Attr));
    g_nattrs[which] = n;
    return 0;
}

// Options: 0 the encoder's partial output type as a VIDEOINFOHEADER2 (value 1) or VIDEOINFOHEADER (0, as before).
__declspec(dllexport) int wv_set_option(int option, int value)
{
    if (option != 0)
        return -1;
    g_vih2 = value;
    return 0;
}

// The flags of the samples out of the last encode (which 0) or decode (1): 4 per sample (Interlaced, BottomFieldFirst,
// RepeatFirstField, SingleField; -1 absent), up to cap samples. Returns the count. info[0]: the decoder output type's
// MF_MT_INTERLACE_MODE (-1 none).
__declspec(dllexport) int wv_flags(int which, int32_t *out, int cap, int32_t *info)
{
    if (which < 0 || which > 1)
        return -1;
    int n = g_nflags[which] < cap ? g_nflags[which] : cap;
    memcpy(out, g_flags[which], (size_t)n * 16);
    if (info)
        info[0] = g_dec_interlace;
    return g_nflags[which];
}

// IPropertyBag writes on every later encoder, before its types: names (NUL-terminated UTF-16, one after another) and
// vt, value pairs (vt 3, 19, 11 as Prop). The arrays must stay alive; n 0 for none.
__declspec(dllexport) void wv_bag_props(const uint16_t *names, const int32_t *vals, int n)
{
    g_bag_names = names;
    g_bag_vals = vals;
    g_nbag = n;
}

static void set_bag(IMFTransform *t)
{
    IPropertyBag *bag = NULL;
    if (!g_nbag || FAILED(IMFTransform_QueryInterface(t, &IID_IPropertyBag_, (void **)&bag)))
        return;
    const uint16_t *name = g_bag_names;
    for (int i = 0; i < g_nbag; i++) {
        VARIANT v;
        VariantInit(&v);
        v.vt = (VARTYPE)g_bag_vals[2 * i];
        if (v.vt == VT_BOOL)
            v.boolVal = g_bag_vals[2 * i + 1] ? VARIANT_TRUE : VARIANT_FALSE;
        else
            v.lVal = g_bag_vals[2 * i + 1];
        IPropertyBag_Write(bag, (LPCOLESTR)name, &v);
        while (*name)
            name++;
        name++;
    }
    IPropertyBag_Release(bag);
}

// Which of count interface IDs the encoder (enc 1) or decoder (0) for fourcc answers to: flags[i] 1 or 0.
__declspec(dllexport) int wv_interfaces(uint32_t fourcc, int enc, const GUID *iids, int count, int32_t *flags)
{
    IMFTransform *t = find_mft(fourcc, enc != 0);
    if (!t)
        return -1;
    for (int i = 0; i < count; i++) {
        IUnknown *u = NULL;
        flags[i] = SUCCEEDED(IMFTransform_QueryInterface(t, &iids[i], (void **)&u));
        if (u)
            IUnknown_Release(u);
    }
    IMFTransform_Release(t);
    return 0;
}

// The values of count property store keys (20 bytes each: GUID, pid) of the encoder (enc 1) or decoder (0): out gets
// hr, vt, value (lVal, or boolVal for VT_BOOL) for each.
__declspec(dllexport) int wv_get_props(uint32_t fourcc, int enc, const uint8_t *keys, int count, int32_t *out)
{
    IMFTransform *t = find_mft(fourcc, enc != 0);
    if (!t)
        return -1;
    IPropertyStore *ps = NULL;
    int r = -2;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_IPropertyStore, (void **)&ps))) {
        for (int i = 0; i < count; i++) {
            PROPERTYKEY k;
            memcpy(&k.fmtid, keys + 20 * i, 16);
            memcpy(&k.pid, keys + 20 * i + 16, 4);
            PROPVARIANT v;
            PropVariantInit(&v);
            HRESULT hr = IPropertyStore_GetValue(ps, &k, &v);
            out[3 * i] = (int32_t)hr;
            out[3 * i + 1] = v.vt;
            out[3 * i + 2] = v.vt == VT_BOOL ? (v.boolVal != 0) : v.lVal;
            PropVariantClear(&v);
        }
        IPropertyStore_Release(ps);
        r = 0;
    }
    IMFTransform_Release(t);
    return r;
}

// A named property of the encoder (enc 1) or decoder (0) through IPropertyBag: out gets hr, vt, value. -2: no bag.
__declspec(dllexport) int wv_bag_read(uint32_t fourcc, int enc, const uint16_t *name, int32_t *out)
{
    IMFTransform *t = find_mft(fourcc, enc != 0);
    if (!t)
        return -1;
    IPropertyBag *bag = NULL;
    int r = -2;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_IPropertyBag_, (void **)&bag))) {
        VARIANT v;
        VariantInit(&v);
        HRESULT hr = IPropertyBag_Read(bag, (LPCOLESTR)name, &v, NULL);
        out[0] = (int32_t)hr;
        out[1] = v.vt;
        out[2] = v.vt == VT_BOOL ? (v.boolVal != 0) : v.lVal;
        VariantClear(&v);
        IPropertyBag_Release(bag);
        r = 0;
    }
    IMFTransform_Release(t);
    return r;
}

static IMFMediaType *video_type(const GUID *sub, int w, int h, int fps_n, int fps_d)
{
    IMFMediaType *mt = NULL;
    MFCreateMediaType(&mt);
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, sub);
    IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_SIZE, (UINT64)(UINT32)w << 32 | (UINT32)h);
    IMFMediaType_SetUINT64(mt, &MF_MT_FRAME_RATE, (UINT64)(UINT32)fps_n << 32 | (UINT32)fps_d);
    IMFMediaType_SetUINT64(mt, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
    IMFMediaType_SetUINT32(mt, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(mt, &MF_MT_ALL_SAMPLES_INDEPENDENT, 0);
    return mt;
}

typedef struct EncOut {
    uint8_t *data;
    int cap, used, count, max;
    int32_t *sizes;
    int32_t *keys;
    int64_t *times;
} EncOut;

static void enc_drain(IMFTransform *t, EncOut *o)
{
    MFT_OUTPUT_STREAM_INFO si;
    IMFTransform_GetOutputStreamInfo(t, 0, &si);
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob = { 0 };
        IMFSample *s = NULL;
        IMFMediaBuffer *mb = NULL;
        if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            MFCreateSample(&s);
            MFCreateMemoryBuffer(si.cbSize ? si.cbSize : 1 << 22, &mb);
            IMFSample_AddBuffer(s, mb);
            ob.pSample = s;
        }
        DWORD status = 0;
        HRESULT hr = IMFTransform_ProcessOutput(t, 0, 1, &ob, &status);
        if (FAILED(hr)) {
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            return;
        }
        IMFMediaBuffer *cb = NULL;
        IMFSample_ConvertToContiguousBuffer(ob.pSample, &cb);
        BYTE *p;
        DWORD len = 0;
        IMFMediaBuffer_Lock(cb, &p, NULL, &len);
        if (o->count < o->max && o->used + (int)len <= o->cap) {
            memcpy(o->data + o->used, p, len);
            o->used += (int)len;
            o->sizes[o->count] = (int32_t)len;
            UINT32 clean = 0;
            IMFSample_GetUINT32(ob.pSample, &MFSampleExtension_CleanPoint, &clean);
            o->keys[o->count] = (int32_t)clean;
            LONGLONG tm = 0;
            IMFSample_GetSampleTime(ob.pSample, &tm);
            if (o->times)
                o->times[o->count] = tm;
            record_flags(ob.pSample, 0);
            o->count++;
        }
        IMFMediaBuffer_Unlock(cb);
        IMFMediaBuffer_Release(cb);
        if (ob.pSample)
            IMFSample_Release(ob.pSample);
        if (ob.pEvents)
            IMFCollection_Release(ob.pEvents);
        SAFE_RELEASE(mb);
    }
}

// Encodes `frames` I420 frames (w x h, chroma half each way). cfg: fourcc, w, h, fps_n, fps_d, kbps; props: nprops
// records (Prop). Writes the access units to out, each one's size, clean point flag and time to sizes, keys and
// times (up to max), and the codec private data to priv (*priv_len: its capacity on entry, its size on return).
// Returns the access units written, or a negative error: -1 no encoder, -2 input type refused, -3 private data
// refused, -4 output type refused.
__declspec(dllexport) int wv_encode(const int32_t *cfg, const Prop *props, int nprops, const uint8_t *i420, int frames,
                                    uint8_t *out, int out_cap, int32_t *sizes, int32_t *keys, int64_t *times, int max,
                                    uint8_t *priv, int *priv_len)
{
    uint32_t fourcc = (uint32_t)cfg[0];
    int w = cfg[1], h = cfg[2], fps_n = cfg[3], fps_d = cfg[4], kbps = cfg[5];
    IMFTransform *t = find_mft(fourcc, true);
    if (!t)
        return -1;
    g_nflags[0] = 0;
    set_props(t, props, nprops);
    set_bag(t);
    GUID sub = fourcc_guid(fourcc);
    IMFMediaType *in = video_type(&MFVideoFormat_IYUV, w, h, fps_n, fps_d);
    IMFMediaType_SetUINT32(in, &MF_MT_DEFAULT_STRIDE, (UINT32)w);
    apply_attrs((IMFAttributes *)in, AT_ENC_IN);
    HRESULT hr = IMFTransform_SetInputType(t, 0, in, 0);
    bool in_after = FAILED(hr); // some encoders (H.263's) take the input type only once the output type is set
    IMFMediaType *ot = video_type(&sub, w, h, fps_n, fps_d);
    IMFMediaType_SetUINT32(ot, &MF_MT_AVG_BITRATE, (UINT32)kbps * 1000);
    apply_attrs((IMFAttributes *)ot, AT_ENC_OUT);
    CodecPrivate *cp = NULL;
    int plen = 0;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_IWMCodecPrivateData_, (void **)&cp))) {
        DMO_MEDIA_TYPE *amp = NULL; // (an AM_MEDIA_TYPE, the same layout: the partial type as a VIDEOINFOHEADER)
        hr = MFCreateAMMediaTypeFromMFMediaType(ot, g_vih2 ? FORMAT_VideoInfo2_ : FORMAT_VideoInfo_, (AM_MEDIA_TYPE **)&amp);
        if (SUCCEEDED(hr)) {
            hr = cp->lpVtbl->SetPartialOutputType(cp, amp);
            CoTaskMemFree(amp->pbFormat);
            CoTaskMemFree(amp);
        }
        ULONG n = (ULONG)*priv_len;
        if (SUCCEEDED(hr))
            hr = cp->lpVtbl->GetPrivateData(cp, priv, &n);
        cp->lpVtbl->Release(cp);
        if (FAILED(hr)) {
            IMFMediaType_Release(ot);
            IMFMediaType_Release(in);
            IMFTransform_Release(t);
            return -3;
        }
        plen = (int)n;
        IMFMediaType_SetBlob(ot, &MF_MT_USER_DATA, priv, n);
    }
    *priv_len = plen;
    hr = IMFTransform_SetOutputType(t, 0, ot, 0);
    IMFMediaType_Release(ot);
    if (SUCCEEDED(hr) && in_after && FAILED(IMFTransform_SetInputType(t, 0, in, 0))) {
        IMFMediaType_Release(in);
        IMFTransform_Release(t);
        return -2;
    }
    IMFMediaType_Release(in);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return in_after ? -2 : -4;
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    EncOut o = { out, out_cap, 0, 0, max, sizes, keys, times };
    DWORD fsize = (DWORD)(w * h + 2 * ((w + 1) / 2) * ((h + 1) / 2));
    LONGLONG dur = (LONGLONG)10000000 * fps_d / fps_n;
    for (int i = 0; i < frames; i++) {
        IMFMediaBuffer *mb = NULL;
        IMFSample *s = NULL;
        BYTE *p;
        MFCreateMemoryBuffer(fsize, &mb);
        IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
        memcpy(p, i420 + (size_t)i * fsize, fsize);
        IMFMediaBuffer_Unlock(mb);
        IMFMediaBuffer_SetCurrentLength(mb, fsize);
        MFCreateSample(&s);
        IMFSample_AddBuffer(s, mb);
        IMFSample_SetSampleTime(s, (LONGLONG)i * dur);
        IMFSample_SetSampleDuration(s, dur);
        apply_attrs((IMFAttributes *)s, AT_ENC_SAMPLE);
        if (IMFTransform_ProcessInput(t, 0, s, 0) == MF_E_NOTACCEPTING) {
            enc_drain(t, &o);
            IMFTransform_ProcessInput(t, 0, s, 0);
        }
        IMFSample_Release(s);
        IMFMediaBuffer_Release(mb);
        enc_drain(t, &o);
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_COMMAND_DRAIN, 0);
    enc_drain(t, &o);
    IMFTransform_Release(t);
    return o.count;
}

typedef struct DecOut {
    uint8_t *data;
    size_t cap, used;
    int w, h, count, fails;
    int32_t stride;
    GUID sub;
    int64_t *times;
    int max;
} DecOut;

// (YUY2 last: Windows' MPEG-4 v3 decoder gives only packed 4:2:2; turned into I420 from each row pair's first chroma
// row, with g_yuy2_rows_differ counting the pairs whose second chroma row isn't a copy of the first)
static const GUID *const dec_subs[] = { &MFVideoFormat_IYUV, &MFVideoFormat_I420, &MFVideoFormat_YV12, &MFVideoFormat_NV12,
                                        &MFVideoFormat_YUY2 };
static int g_yuy2_rows_differ;
static int g_yuy2_full; // (wv_yuy2_full: YUY2 given as 4:2:2 planes, every chroma row kept, for DV's 4:1:1 and 4:2:0)

__declspec(dllexport) void wv_yuy2_full(int on)
{
    g_yuy2_full = on;
}

__declspec(dllexport) int wv_yuy2_rows_differ(void)
{
    int n = g_yuy2_rows_differ;
    g_yuy2_rows_differ = 0;
    return n;
}

static bool dec_pick_type(IMFTransform *t, DecOut *o)
{
    for (int want = 0; want < (int)(sizeof(dec_subs) / sizeof(dec_subs[0])); want++)
        for (DWORD i = 0;; i++) {
            IMFMediaType *ot = NULL;
            if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
                break;
            GUID sub;
            IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub);
            if (IsEqualGUID(&sub, dec_subs[want]) && SUCCEEDED(IMFTransform_SetOutputType(t, 0, ot, 0))) {
                UINT64 fs = 0;
                UINT32 st = 0;
                IMFMediaType_GetUINT64(ot, &MF_MT_FRAME_SIZE, &fs);
                o->w = (int)(fs >> 32);
                o->h = (int)(uint32_t)fs;
                o->stride = SUCCEEDED(IMFMediaType_GetUINT32(ot, &MF_MT_DEFAULT_STRIDE, &st)) ? (int32_t)st : o->w;
                o->sub = sub;
                UINT32 im = 0;
                g_dec_interlace = SUCCEEDED(IMFMediaType_GetUINT32(ot, &MF_MT_INTERLACE_MODE, &im)) ? (int)im : -1;
                IMFMediaType_Release(ot);
                return true;
            }
            IMFMediaType_Release(ot);
        }
    return false;
}

static void put_plane(DecOut *o, const uint8_t *src, int stride, int w, int h)
{
    for (int y = 0; y < h && o->used + (size_t)w <= o->cap; y++) {
        memcpy(o->data + o->used, src + (ptrdiff_t)y * stride, (size_t)w);
        o->used += (size_t)w;
    }
}

static void dec_drain(IMFTransform *t, DecOut *o)
{
    MFT_OUTPUT_STREAM_INFO si;
    IMFTransform_GetOutputStreamInfo(t, 0, &si);
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob = { 0 };
        IMFSample *s = NULL;
        IMFMediaBuffer *mb = NULL;
        if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            MFCreateSample(&s);
            MFCreateMemoryBuffer(si.cbSize ? si.cbSize : (DWORD)(o->w * o->h * 2 + 4096), &mb);
            IMFSample_AddBuffer(s, mb);
            ob.pSample = s;
        }
        DWORD status = 0;
        HRESULT hr = IMFTransform_ProcessOutput(t, 0, 1, &ob, &status);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE && dec_pick_type(t, o)) {
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            IMFTransform_GetOutputStreamInfo(t, 0, &si);
            continue;
        }
        if (FAILED(hr)) {
            if (hr != MF_E_TRANSFORM_NEED_MORE_INPUT)
                o->fails++;
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            return;
        }
        IMFMediaBuffer *cb = NULL;
        IMFSample_ConvertToContiguousBuffer(ob.pSample, &cb);
        BYTE *p;
        DWORD len = 0;
        IMFMediaBuffer_Lock(cb, &p, NULL, &len);
        int w = o->w, h = o->h, cw = (w + 1) / 2, ch = (h + 1) / 2, st = o->stride;
        if (IsEqualGUID(&o->sub, &MFVideoFormat_YUY2)) {
            int ys = st < 2 * w ? 2 * w : st; // (YUY2's stride counts bytes: 2 a pixel)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w && o->used < o->cap; x++)
                    o->data[o->used++] = p[(ptrdiff_t)y * ys + 2 * x];
            for (int c = 0; c < 2; c++)
                for (int y = 0; y < (g_yuy2_full ? h : ch); y++)
                    for (int x = 0; x < cw && o->used < o->cap; x++) {
                        const uint8_t *r = p + (ptrdiff_t)(g_yuy2_full ? y : 2 * y) * ys + 4 * x + 1 + 2 * c;
                        if (g_yuy2_full) {
                            o->data[o->used++] = *r;
                            continue;
                        }
                        o->data[o->used++] = *r;
                        if (2 * y + 1 < h && r[ys] != *r)
                            g_yuy2_rows_differ++;
                    }
        } else if (IsEqualGUID(&o->sub, &MFVideoFormat_NV12)) {
            put_plane(o, p, st, w, h);
            const uint8_t *uv = p + (ptrdiff_t)st * h;
            for (int c = 0; c < 2; c++)
                for (int y = 0; y < ch; y++)
                    for (int x = 0; x < cw && o->used < o->cap; x++)
                        o->data[o->used++] = uv[(ptrdiff_t)y * st + 2 * x + c];
        } else {
            int cs = st / 2;
            const uint8_t *a = p + (ptrdiff_t)st * h, *b = a + (ptrdiff_t)cs * ch;
            put_plane(o, p, st, w, h);
            put_plane(o, IsEqualGUID(&o->sub, &MFVideoFormat_YV12) ? b : a, cs, cw, ch);
            put_plane(o, IsEqualGUID(&o->sub, &MFVideoFormat_YV12) ? a : b, cs, cw, ch);
        }
        if (o->times && o->count < o->max) {
            LONGLONG tm = 0;
            IMFSample_GetSampleTime(ob.pSample, &tm);
            o->times[o->count] = tm;
        }
        record_flags(ob.pSample, 1);
        o->count++;
        IMFMediaBuffer_Unlock(cb);
        IMFMediaBuffer_Release(cb);
        if (ob.pSample)
            IMFSample_Release(ob.pSample);
        if (ob.pEvents)
            IMFCollection_Release(ob.pEvents);
        SAFE_RELEASE(mb);
    }
}

// Decodes `count` access units (sizes[i] bytes each, one after another in data) of a stream whose codec private
// data is priv, frame times count apart by 1 (in sample time units of 100 ns x 1000, so that order can be read back).
// Writes the frames as I420 to out and each one's time to times (up to max_times), and sets info[0], [1] to the size
// the decoder gives, info[2] to the failures it reported. Returns the frames written, or -1 no decoder, -2 input type
// refused, -3 no usable output type.
static const Prop *g_dec_props; // set on the decoder before its types (wv_decode_props)
static int g_dec_nprops;

__declspec(dllexport) int wv_decode(uint32_t fourcc, int w, int h, const uint8_t *priv, int priv_len, const uint8_t *data,
                                    const int32_t *sizes, int count, uint8_t *out, size_t out_cap, int64_t *times,
                                    int max_times, int32_t *info)
{
    IMFTransform *t = find_mft(fourcc, false);
    if (!t)
        return -1;
    if (g_dec_nprops)
        set_props(t, g_dec_props, g_dec_nprops);
    g_nflags[1] = 0;
    g_dec_interlace = -1;
    GUID sub = fourcc_guid(fourcc);
    IMFMediaType *in = video_type(&sub, w, h, 30, 1);
    if (priv_len > 0)
        IMFMediaType_SetBlob(in, &MF_MT_USER_DATA, priv, (UINT32)priv_len);
    apply_attrs((IMFAttributes *)in, AT_DEC_IN);
    HRESULT hr = IMFTransform_SetInputType(t, 0, in, 0);
    IMFMediaType_Release(in);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return -2;
    }
    DecOut o = { out, out_cap, 0, w, h, 0, 0, w, MFVideoFormat_IYUV, times, max_times };
    if (!dec_pick_type(t, &o)) {
        IMFTransform_Release(t);
        return -3;
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        IMFMediaBuffer *mb = NULL;
        IMFSample *s = NULL;
        BYTE *p;
        DWORD n = (DWORD)sizes[i];
        MFCreateMemoryBuffer(n ? n : 1, &mb);
        IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
        memcpy(p, data + at, n);
        IMFMediaBuffer_Unlock(mb);
        IMFMediaBuffer_SetCurrentLength(mb, n);
        at += n;
        MFCreateSample(&s);
        IMFSample_AddBuffer(s, mb);
        IMFSample_SetSampleTime(s, (LONGLONG)i * 1000);
        IMFSample_SetSampleDuration(s, 1000);
        apply_attrs((IMFAttributes *)s, AT_DEC_SAMPLE);
        hr = IMFTransform_ProcessInput(t, 0, s, 0);
        if (hr == MF_E_NOTACCEPTING) {
            dec_drain(t, &o);
            hr = IMFTransform_ProcessInput(t, 0, s, 0);
        }
        if (FAILED(hr))
            o.fails++;
        IMFSample_Release(s);
        IMFMediaBuffer_Release(mb);
        dec_drain(t, &o);
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_COMMAND_DRAIN, 0);
    dec_drain(t, &o);
    IMFTransform_Release(t);
    info[0] = o.w;
    info[1] = o.h;
    info[2] = o.fails;
    return o.count;
}

// Properties every later wv_decode sets on the decoder (records as Prop; the array must stay alive), 0 for none.
__declspec(dllexport) void wv_decode_props(const Prop *props, int nprops)
{
    g_dec_props = props;
    g_dec_nprops = nprops;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
