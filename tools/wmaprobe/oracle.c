// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// oracle.c - build\wmaoracle.dll: Windows' own WMA decoder (the WMA decoder
// MFT) as a black box for the scripts in tools\wmaprobe. Superframes go in
// as we build them; the float PCM it returns, and the times it stamps on it,
// come back out. Nothing else of Windows' decoder is looked at: this is how
// everything in src\wma_tables.h was measured. Windows' WMA encoder (the
// WMA encoder MFT) is here too, to make real streams from PCM: wo_types
// lists what it offers and wo_encode runs it; wo_qtypes and wo_qencode do
// the same with the types the encoder offers itself, in its variable bit
// rate mode at a quality (100: WMA Lossless). Format 0x000a (WMA Voice) has
// its own decoder and encoder, which these use for it.
//
// Built by build.bat (no C runtime, like the rest of GVG), loaded with ctypes.
#include "../../src/rt.h"
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <propsys.h>

DEFINE_GUID(CLSID_WmaDecoder, 0x2eeb4adf, 0x4578, 0x4d10, 0xbc, 0xa7, 0xbb, 0x95, 0x5f, 0x56, 0x32, 0x0a);
DEFINE_GUID(CLSID_WmaEncoder, 0x70f598e9, 0xf4ab, 0x495a, 0x99, 0xe2, 0xa7, 0xc4, 0xd3, 0xd8, 0x9a, 0xbf);
DEFINE_GUID(IID_PropStore, 0x886d8eeb, 0x8cf2, 0x4446, 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99);
// The decoder's one boolean property that, set, lets it output more than two channels or 16 bits (its "high
// resolution output"; listed through its IPropertyStore)
DEFINE_GUID(KEY_HIRES, 0x8d3fe592, 0xeecc, 0x4f4e, 0x9a, 0xff, 0x5a, 0xf1, 0x67, 0x9d, 0x38, 0xd2);
DEFINE_GUID(SUB_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
// The encoder's variable bit rate properties (wmcodecdsp.h): quality 100 is WMA Lossless
DEFINE_GUID(KEY_VBR, 0xe48d9459, 0x6abe, 0x4eb5, 0x92, 0x11, 0x60, 0x08, 0x0c, 0x1a, 0xb9, 0x84);         // pid 0x14
DEFINE_GUID(KEY_PASSES, 0xb1653ac1, 0xcb7d, 0x43ee, 0x84, 0x54, 0x3f, 0x9d, 0x81, 0x1b, 0x03, 0x31);      // pid 0x13
DEFINE_GUID(KEY_QUALITY, 0x6dbdf03b, 0xb05c, 0x4a03, 0x8e, 0xc1, 0xbb, 0xe6, 0x3d, 0xb1, 0x0c, 0xb4);     // pid 25, 26
// WMA Voice (format 0x000a) has its own decoder and encoder
DEFINE_GUID(CLSID_VoiceDecoder, 0x874131cb, 0x4ecc, 0x443b, 0x89, 0x48, 0x74, 0x6b, 0x89, 0x59, 0x5d, 0x20);

typedef struct Out {
    int channels;
    int bits; // 0: float output; else integer PCM of these bits, converted
    float *pcm;
    int cap, n;           // floats
    int64_t *stamps;      // pairs: time (100 ns), samples per channel
    int stamps_cap, nstamps;
} Out;

// Takes every output sample the decoder has ready.
static void drain(IMFTransform *t, Out *o)
{
    MFT_OUTPUT_STREAM_INFO si;
    IMFTransform_GetOutputStreamInfo(t, 0, &si);
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob = { 0 };
        IMFSample *s = NULL;
        IMFMediaBuffer *mb = NULL;
        if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            MFCreateSample(&s);
            MFCreateMemoryBuffer(si.cbSize ? si.cbSize : 1 << 20, &mb);
            IMFSample_AddBuffer(s, mb);
            ob.pSample = s;
        }
        DWORD status = 0;
        HRESULT hr = IMFTransform_ProcessOutput(t, 0, 1, &ob, &status);
        if (FAILED(hr)) {
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            return; // MF_E_TRANSFORM_NEED_MORE_INPUT, or an error: either way nothing more comes
        }
        IMFMediaBuffer *cb = NULL;
        IMFSample_ConvertToContiguousBuffer(ob.pSample, &cb);
        BYTE *data;
        DWORD len = 0;
        IMFMediaBuffer_Lock(cb, &data, NULL, &len);
        int k = (int)(len / (o->bits ? (DWORD)o->bits / 8 : sizeof(float)));
        LONGLONG tm = 0;
        if (FAILED(IMFSample_GetSampleTime(ob.pSample, &tm)))
            tm = INT64_MIN;
        if (o->stamps && o->nstamps < o->stamps_cap) {
            o->stamps[2 * o->nstamps] = tm;
            o->stamps[2 * o->nstamps + 1] = k / o->channels;
            o->nstamps++;
        }
        if (o->n + k > o->cap)
            k = o->cap - o->n;
        if (!o->bits) {
            memcpy(o->pcm + o->n, data, (size_t)k * sizeof(float));
        } else { // integer PCM (16, 24 or 32 bits, little-endian) to full scale 1.0
            int w = o->bits / 8;
            for (int i = 0; i < k; i++) {
                const BYTE *q = data + (size_t)i * w;
                int32_t v = w == 2 ? (int16_t)(q[0] | q[1] << 8)
                          : w == 3 ? (int32_t)((uint32_t)(q[0] << 8 | q[1] << 16 | q[2] << 24)) >> 8
                                   : (int32_t)(q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24);
                o->pcm[o->n + i] = (float)((double)v / (double)(1u << (o->bits - 1)));
            }
        }
        o->n += k;
        IMFMediaBuffer_Unlock(cb);
        IMFMediaBuffer_Release(cb);
        if (ob.pSample)
            IMFSample_Release(ob.pSample);
        if (ob.pEvents)
            IMFCollection_Release(ob.pEvents);
        SAFE_RELEASE(mb);
    }
}

// Decodes `count` superframes of block_align bytes of WMA format `tag`
// (0x160 WMA 1, 0x161 WMA 2), `per` of them to an input sample (as an ASF
// object holds them), the k-th stamped times[k] (100 ns units), or k times
// their duration when times is NULL. Writes up to
// out_cap floats (interleaved) and, when stamps isn't NULL, each output
// sample's time and length per channel (pairs) up to stamps_cap of them.
// Returns the floats written and sets *nstamps; -1 if there is no WMA
// decoder, -2 if it refuses the input type, -3 if it offers no float output.
static void start(void)
{
    static bool started;
    if (!started) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_FULL);
        started = true;
    }
}

// wo_decode with the sample size (16 or 24, as the codec data says) and,
// for more than two channels, the channel mask (0: none set).
__declspec(dllexport) int wo_decode_ex(int tag, const uint8_t *codec_data, int codec_len, int rate, int channels,
                                       int bits, int mask, int avg_bytes, int block_align, const uint8_t *data,
                                       int count, int per, const int64_t *times, float *out, int out_cap,
                                       int64_t *stamps, int stamps_cap, int *nstamps);

__declspec(dllexport) int wo_decode(int tag, const uint8_t *codec_data, int codec_len, int rate, int channels, int avg_bytes,
                                    int block_align, const uint8_t *data, int count, int per, const int64_t *times,
                                    float *out, int out_cap, int64_t *stamps, int stamps_cap, int *nstamps)
{
    return wo_decode_ex(tag, codec_data, codec_len, rate, channels, 16, 0, avg_bytes, block_align, data, count, per,
                        times, out, out_cap, stamps, stamps_cap, nstamps);
}

__declspec(dllexport) int wo_decode_ex(int tag, const uint8_t *codec_data, int codec_len, int rate, int channels,
                                       int bits, int mask, int avg_bytes, int block_align, const uint8_t *data,
                                       int count, int per, const int64_t *times, float *out, int out_cap,
                                       int64_t *stamps, int stamps_cap, int *nstamps)
{
    start();
    IMFTransform *t = NULL;
    if (FAILED(CoCreateInstance(tag == 0x000a ? &CLSID_VoiceDecoder : &CLSID_WmaDecoder, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IMFTransform, (void **)&t)))
        return -1;
    IPropertyStore *ps = NULL;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_PropStore, (void **)&ps))) {
        PROPERTYKEY key = { KEY_HIRES, 0 };
        PROPVARIANT v;
        memset(&v, 0, sizeof(v));
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        IPropertyStore_SetValue(ps, &key, &v);
        IPropertyStore_Release(ps);
    }
    IMFMediaType *in = NULL;
    MFCreateMediaType(&in);
    IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    GUID sub = MFAudioFormat_Base;
    sub.Data1 = (DWORD)tag;
    IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &sub);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)rate);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)avg_bytes);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, (UINT32)block_align);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)bits);
    if (mask)
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_CHANNEL_MASK, (UINT32)mask);
    IMFMediaType_SetBlob(in, &MF_MT_USER_DATA, codec_data, (UINT32)codec_len);
    HRESULT hr = IMFTransform_SetInputType(t, 0, in, 0);
    IMFMediaType_Release(in);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return -2;
    }
    // float output if offered (Windows' decoder offers it up to two channels at 48 kHz), else the widest PCM
    bool ok = false;
    int pcm_bits = 0;
    IMFMediaType *pcm = NULL;
    for (DWORD i = 0; !ok; i++) {
        IMFMediaType *ot = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
            break;
        GUID sub;
        UINT32 b = 0;
        IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, &b);
        ok = IsEqualGUID(&sub, &SUB_FLOAT) && SUCCEEDED(IMFTransform_SetOutputType(t, 0, ot, 0));
        if (!ok && IsEqualGUID(&sub, &MFAudioFormat_PCM) && (int)b > pcm_bits) {
            SAFE_RELEASE(pcm);
            pcm = ot;
            IMFMediaType_AddRef(pcm);
            pcm_bits = (int)b;
        }
        IMFMediaType_Release(ot);
    }
    if (!ok && pcm && SUCCEEDED(IMFTransform_SetOutputType(t, 0, pcm, 0)))
        ok = true;
    else
        pcm_bits = 0;
    SAFE_RELEASE(pcm);
    if (!ok) {
        IMFTransform_Release(t);
        return -3;
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    Out o = { channels, pcm_bits, out, out_cap, 0, stamps, stamps_cap, 0 };
    LONGLONG dur = (LONGLONG)block_align * 10000000 / avg_bytes; // of one superframe
    for (int i = 0, k = 0; i < count; i += per, k++) {
        int m = count - i < per ? count - i : per;
        IMFMediaBuffer *mb = NULL;
        IMFSample *s = NULL;
        BYTE *p;
        MFCreateMemoryBuffer((DWORD)(block_align * m), &mb);
        IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
        memcpy(p, data + (size_t)i * block_align, (size_t)block_align * m);
        IMFMediaBuffer_Unlock(mb);
        IMFMediaBuffer_SetCurrentLength(mb, (DWORD)(block_align * m));
        MFCreateSample(&s);
        IMFSample_AddBuffer(s, mb);
        IMFSample_SetSampleTime(s, times ? times[k] : (LONGLONG)i * dur);
        IMFSample_SetSampleDuration(s, dur * m);
        if (IMFTransform_ProcessInput(t, 0, s, 0) == MF_E_NOTACCEPTING) {
            drain(t, &o);
            IMFTransform_ProcessInput(t, 0, s, 0);
        }
        IMFSample_Release(s);
        IMFMediaBuffer_Release(mb);
        drain(t, &o);
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_COMMAND_DRAIN, 0);
    drain(t, &o);
    IMFTransform_Release(t);
    if (nstamps)
        *nstamps = o.nstamps;
    return o.n;
}

// The encoder's output types for WMA format `tag` (0x161 WMA 2, 0x162 Pro,
// 0x163 Lossless): up to `cap` records of 16 int32 each: sample rate,
// channels, bits per sample, average bytes per second, block align, channel
// mask, the codec data's size, then its first 36 bytes. Returns the count
// (all of them, even past cap), or -1.
static IMFCollection *encoder_types(int tag)
{
    start();
    GUID sub = MFAudioFormat_Base;
    sub.Data1 = (DWORD)tag;
    IMFCollection *types = NULL;
    if (FAILED(MFTranscodeGetAudioOutputAvailableTypes(&sub, MFT_ENUM_FLAG_ALL, NULL, &types)))
        return NULL;
    return types;
}

static IMFMediaType *type_at(IMFCollection *types, DWORD i)
{
    IUnknown *u = NULL;
    IMFMediaType *t = NULL;
    if (SUCCEEDED(IMFCollection_GetElement(types, i, &u))) {
        IUnknown_QueryInterface(u, &IID_IMFMediaType, (void **)&t);
        IUnknown_Release(u);
    }
    return t;
}

__declspec(dllexport) int wo_types(int tag, int32_t *rec, int cap)
{
    IMFCollection *types = encoder_types(tag);
    if (!types)
        return -1;
    DWORD n = 0;
    IMFCollection_GetElementCount(types, &n);
    for (DWORD i = 0; i < n && (int)i < cap; i++) {
        IMFMediaType *t = type_at(types, i);
        int32_t *r = rec + 16 * i;
        memset(r, 0, 16 * sizeof(int32_t));
        if (!t)
            continue;
        UINT32 v = 0, size = 0;
        static const GUID *keys[6] = { &MF_MT_AUDIO_SAMPLES_PER_SECOND, &MF_MT_AUDIO_NUM_CHANNELS,
                                       &MF_MT_AUDIO_BITS_PER_SAMPLE, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                                       &MF_MT_AUDIO_BLOCK_ALIGNMENT, &MF_MT_AUDIO_CHANNEL_MASK };
        for (int k = 0; k < 6; k++) {
            v = 0;
            IMFMediaType_GetUINT32(t, keys[k], &v);
            r[k] = (int32_t)v;
        }
        uint8_t user[64] = { 0 };
        if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_USER_DATA, user, sizeof(user), &size)))
            r[6] = (int32_t)size;
        memcpy(r + 7, user, 36);
        IMFMediaType_Release(t);
    }
    IMFCollection_Release(types);
    return (int)n;
}

static IMFTransform *encoder(int tag, int rate, int channels, int bits, int mask, int quality);

// Feeds `frames` of PCM to an encoder whose types are set and takes its output (see wo_encode).
static int run_encoder(IMFTransform *t, int rate, int ch, int bits, const void *pcm, int frames, uint8_t *out,
                       int out_cap, int64_t *stamps, int stamps_cap, int *nstamps)
{
    int align = ch * (bits / 8);
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    MFT_OUTPUT_STREAM_INFO si;
    IMFTransform_GetOutputStreamInfo(t, 0, &si);
    int written = 0, chunk = (int)rate / 10, fed = 0;
    *nstamps = 0;
    for (int at = 0, last = 0; !last;) {
        int m = frames - at < chunk ? frames - at : chunk;
        last = at + m >= frames;
        if (m > 0) {
            IMFMediaBuffer *mb = NULL;
            IMFSample *s = NULL;
            BYTE *p;
            MFCreateMemoryBuffer((DWORD)m * align, &mb);
            IMFMediaBuffer_Lock(mb, &p, NULL, NULL);
            if (bits == 16) {
                memcpy(p, (const int16_t *)pcm + (size_t)at * ch, (size_t)m * align);
            } else {
                const int32_t *src = (const int32_t *)pcm + (size_t)at * ch;
                for (size_t k = 0; k < (size_t)m * ch; k++) {
                    p[3 * k] = (BYTE)src[k];
                    p[3 * k + 1] = (BYTE)(src[k] >> 8);
                    p[3 * k + 2] = (BYTE)(src[k] >> 16);
                }
            }
            IMFMediaBuffer_Unlock(mb);
            IMFMediaBuffer_SetCurrentLength(mb, (DWORD)m * align);
            MFCreateSample(&s);
            IMFSample_AddBuffer(s, mb);
            IMFSample_SetSampleTime(s, (LONGLONG)at * 10000000 / rate);
            IMFSample_SetSampleDuration(s, (LONGLONG)m * 10000000 / rate);
            IMFTransform_ProcessInput(t, 0, s, 0);
            IMFSample_Release(s);
            IMFMediaBuffer_Release(mb);
            at += m;
            fed = at;
        }
        if (last) {
            IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            IMFTransform_ProcessMessage(t, MFT_MESSAGE_COMMAND_DRAIN, 0);
        }
        for (;;) { // the output so far
            MFT_OUTPUT_DATA_BUFFER ob = { 0 };
            IMFSample *s = NULL;
            IMFMediaBuffer *mb = NULL;
            if (!(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
                MFCreateSample(&s);
                MFCreateMemoryBuffer(si.cbSize ? si.cbSize : 1 << 20, &mb);
                IMFSample_AddBuffer(s, mb);
                ob.pSample = s;
            }
            DWORD status = 0;
            if (FAILED(IMFTransform_ProcessOutput(t, 0, 1, &ob, &status))) {
                SAFE_RELEASE(s);
                SAFE_RELEASE(mb);
                break;
            }
            IMFMediaBuffer *cb = NULL;
            IMFSample_ConvertToContiguousBuffer(ob.pSample, &cb);
            BYTE *data;
            DWORD len = 0;
            IMFMediaBuffer_Lock(cb, &data, NULL, &len);
            LONGLONG tm = 0;
            if (FAILED(IMFSample_GetSampleTime(ob.pSample, &tm)))
                tm = INT64_MIN;
            if (*nstamps < stamps_cap) {
                stamps[2 * *nstamps] = tm;
                stamps[2 * *nstamps + 1] = ((int64_t)fed << 32) | len;
                (*nstamps)++;
            }
            if (written + (int)len <= out_cap) {
                memcpy(out + written, data, len);
                written += (int)len;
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
    return written;
}

// Encodes `frames` of interleaved PCM (16-bit, or 24-bit in the low bytes of
// int32 when the type's bits per sample is 24) with the encoder's output
// type `index` from wo_types. The packets go to out (block_align bytes each,
// up to out_cap bytes), their times (100 ns) and the input sample count
// before each output sample to stamps (pairs, up to stamps_cap): *nstamps
// of them. Returns the bytes written, or < 0: -1 no such type, -2 no
// encoder (or it refuses the input type), -3 the output type refused.
__declspec(dllexport) int wo_encode(int tag, int index, const void *pcm, int frames, uint8_t *out, int out_cap,
                                    int64_t *stamps, int stamps_cap, int *nstamps)
{
    IMFCollection *types = encoder_types(tag);
    if (!types)
        return -1;
    IMFMediaType *ot = type_at(types, (DWORD)index);
    IMFCollection_Release(types);
    if (!ot)
        return -1;
    UINT32 rate = 0, ch = 0, bits = 16, mask = 0;
    IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
    IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_CHANNEL_MASK, &mask);
    if (bits != 24)
        bits = 16;
    IMFTransform *t = encoder(tag, (int)rate, (int)ch, (int)bits, (int)mask, -1);
    if (!t) {
        IMFMediaType_Release(ot);
        return -2;
    }
    HRESULT hr = IMFTransform_SetOutputType(t, 0, ot, 0);
    IMFMediaType_Release(ot);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return -3;
    }
    int n = run_encoder(t, (int)rate, (int)ch, (int)bits, pcm, frames, out, out_cap, stamps, stamps_cap, nstamps);
    IMFTransform_Release(t);
    return n;
}

// The encoder of format `tag` (the first Media Foundation lists), its input type set to PCM of `rate`, `channels`,
// `bits` and channel `mask`, and with `quality` >= 0 its variable bit rate mode on at that quality (100: WMA
// Lossless). NULL if there is none or it refuses the input.
static IMFTransform *encoder(int tag, int rate, int channels, int bits, int mask, int quality)
{
    start();
    GUID sub = MFAudioFormat_Base;
    sub.Data1 = (DWORD)tag;
    MFT_REGISTER_TYPE_INFO info = { MFMediaType_Audio, sub };
    IMFActivate **acts = NULL;
    UINT32 n = 0;
    IMFTransform *t = NULL;
    if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_ALL, NULL, &info, &acts, &n))) {
        for (UINT32 i = 0; i < n; i++) {
            if (!t)
                IMFActivate_ActivateObject(acts[i], &IID_IMFTransform, (void **)&t);
            IMFActivate_Release(acts[i]);
        }
        CoTaskMemFree(acts);
    }
    if (!t)
        return NULL;
    if (quality >= 0) {
        IPropertyStore *ps = NULL;
        if (SUCCEEDED(IMFTransform_QueryInterface(t, &IID_PropStore, (void **)&ps))) {
            PROPVARIANT v;
            memset(&v, 0, sizeof(v));
            PROPERTYKEY k_vbr = { KEY_VBR, 0x14 }, k_passes = { KEY_PASSES, 0x13 }, k_q = { KEY_QUALITY, 25 },
                        k_constrain = { KEY_QUALITY, 26 };
            v.vt = VT_BOOL;
            v.boolVal = VARIANT_TRUE;
            IPropertyStore_SetValue(ps, &k_vbr, &v);
            IPropertyStore_SetValue(ps, &k_constrain, &v);
            v.vt = VT_I4;
            v.lVal = 1;
            IPropertyStore_SetValue(ps, &k_passes, &v);
            v.vt = VT_UI4;
            v.ulVal = (ULONG)quality;
            IPropertyStore_SetValue(ps, &k_q, &v);
            IPropertyStore_Release(ps);
        }
    }
    IMFMediaType *in = NULL;
    MFCreateMediaType(&in);
    UINT32 align = (UINT32)(channels * bits / 8);
    IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)rate);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)bits);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, (UINT32)bits);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, align);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)rate * align);
    if (mask)
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_CHANNEL_MASK, (UINT32)mask);
    HRESULT hr = IMFTransform_SetInputType(t, 0, in, 0);
    IMFMediaType_Release(in);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return NULL;
    }
    return t;
}

// A media type as a record of 40 int32: format tag, sample rate, channels, bits per sample, average bytes per
// second, block align, channel mask, the codec data's size, then its first 128 bytes.
static void type_record(IMFMediaType *t, int32_t *r)
{
    memset(r, 0, 40 * sizeof(int32_t));
    GUID sub;
    if (SUCCEEDED(IMFMediaType_GetGUID(t, &MF_MT_SUBTYPE, &sub)))
        r[0] = (int32_t)sub.Data1;
    static const GUID *keys[6] = { &MF_MT_AUDIO_SAMPLES_PER_SECOND, &MF_MT_AUDIO_NUM_CHANNELS,
                                   &MF_MT_AUDIO_BITS_PER_SAMPLE, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND,
                                   &MF_MT_AUDIO_BLOCK_ALIGNMENT, &MF_MT_AUDIO_CHANNEL_MASK };
    for (int k = 0; k < 6; k++) {
        UINT32 v = 0;
        IMFMediaType_GetUINT32(t, keys[k], &v);
        r[1 + k] = (int32_t)v;
    }
    uint8_t user[256] = { 0 };
    UINT32 size = 0;
    if (SUCCEEDED(IMFMediaType_GetBlob(t, &MF_MT_USER_DATA, user, sizeof(user), &size)))
        r[7] = (int32_t)size;
    memcpy(r + 8, user, 128);
}

// The output types the encoder of format `tag` offers itself for PCM of `rate`, `channels`, `bits` and `mask`,
// with `quality` >= 0 in its variable bit rate mode at that quality (100: lossless): up to `cap` records of 40
// int32 (type_record; the encoder may list other formats too). Returns the count, or -1 (no encoder, or it
// refuses the input).
__declspec(dllexport) int wo_qtypes(int tag, int rate, int channels, int bits, int mask, int quality, int32_t *rec,
                                    int cap)
{
    IMFTransform *t = encoder(tag, rate, channels, bits, mask, quality);
    if (!t)
        return -1;
    int n = 0;
    for (DWORD i = 0;; i++) {
        IMFMediaType *ot = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
            break;
        if (n < cap)
            type_record(ot, rec + 40 * n);
        n++;
        IMFMediaType_Release(ot);
    }
    IMFTransform_Release(t);
    return n;
}

// Encodes like wo_encode, with the output type `index` of wo_qtypes for the same arguments; the type used goes
// to `type` (a type_record). Returns the bytes written, or < 0: -2 no encoder (or it refuses the input), -1 no
// such type, -3 the output type refused.
__declspec(dllexport) int wo_qencode(int tag, int rate, int channels, int bits, int mask, int quality, int index,
                                     const void *pcm, int frames, uint8_t *out, int out_cap, int64_t *stamps,
                                     int stamps_cap, int *nstamps, int32_t *type)
{
    IMFTransform *t = encoder(tag, rate, channels, bits, mask, quality);
    if (!t)
        return -2;
    IMFMediaType *ot = NULL;
    if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, (DWORD)index, &ot))) {
        IMFTransform_Release(t);
        return -1;
    }
    type_record(ot, type);
    HRESULT hr = IMFTransform_SetOutputType(t, 0, ot, 0);
    IMFMediaType_Release(ot);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        return -3;
    }
    int n = run_encoder(t, rate, channels, bits, pcm, frames, out, out_cap, stamps, stamps_cap, nstamps);
    IMFTransform_Release(t);
    return n;
}

// A file's first audio track through Media Foundation's source reader as 16-bit PCM at `rate` Hz with `channels`
// channels, up to `frames` per channel: real audio to feed the encoder. Returns the frames written, or -1.
__declspec(dllexport) int wo_read_file(const wchar_t *path, int rate, int channels, int16_t *out, int frames)
{
    start();
    IMFSourceReader *r = NULL;
    if (FAILED(MFCreateSourceReaderFromURL(path, NULL, &r)))
        return -1;
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    IMFMediaType *t = NULL;
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)rate);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BLOCK_ALIGNMENT, (UINT32)channels * 2);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(rate * channels * 2));
    HRESULT hr = IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, t);
    IMFMediaType_Release(t);
    if (FAILED(hr)) {
        IMFSourceReader_Release(r);
        return -1;
    }
    int n = 0;
    while (n < frames) {
        DWORD flags = 0;
        IMFSample *s = NULL;
        hr = IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
            break;
        IMFMediaBuffer *b = NULL;
        BYTE *p;
        DWORD len = 0;
        if (s && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &b)) && SUCCEEDED(IMFMediaBuffer_Lock(b, &p, NULL, &len))) {
            int k = (int)(len / (DWORD)(2 * channels));
            if (k > frames - n)
                k = frames - n;
            memcpy(out + (size_t)n * channels, p, (size_t)k * channels * 2);
            n += k;
            IMFMediaBuffer_Unlock(b);
        }
        SAFE_RELEASE(b);
        SAFE_RELEASE(s);
    }
    IMFSourceReader_Release(r);
    return n;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    return TRUE;
}
