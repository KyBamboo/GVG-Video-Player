// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// aacoracle.c - build\aacoracle.dll: Windows' own AAC decoder (the AAC
// decoder MFT, which decodes HE-AAC v1 and v2) as a black box for the
// scripts in tools\aacprobe. Raw access units go in as we build them, with
// the AudioSpecificConfig we choose; the float PCM it returns comes back out,
// with the rate and channels it says it outputs. Nothing else of Windows'
// decoder is looked at.
//
// Built by build.bat (no C runtime, like the rest of GVG), loaded with ctypes.
#include "../../src/rt.h"
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>

DEFINE_GUID(CLSID_AacDecoder, 0x32d186a7, 0x218f, 0x4c75, 0x88, 0x76, 0xdd, 0x77, 0x27, 0x3a, 0x89, 0x99);
DEFINE_GUID(SUB_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

typedef struct Out {
    int channels;
    int bits; // 0: float output; else 16-bit PCM, converted
    float *pcm;
    int cap, n;      // floats
    int rate;        // of the output type, which the decoder may change on its way
    int changes;     // how often it did
} Out;

// After MF_E_TRANSFORM_STREAM_CHANGE: the first offered type of the kind in
// use (float or 16-bit PCM) becomes the output type.
static bool renew_type(IMFTransform *t, Out *o)
{
    for (DWORD i = 0;; i++) {
        IMFMediaType *ot = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
            return false;
        GUID sub;
        UINT32 b = 0, r = 0, c = 0;
        IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, &b);
        bool fl = IsEqualGUID(&sub, &SUB_FLOAT);
        if ((o->bits ? !fl && b == 16 : fl) && SUCCEEDED(IMFTransform_SetOutputType(t, 0, ot, 0))) {
            IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &r);
            IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_NUM_CHANNELS, &c);
            o->rate = (int)r;
            o->channels = (int)c;
            o->changes++;
            IMFMediaType_Release(ot);
            return true;
        }
        IMFMediaType_Release(ot);
    }
}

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
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE && o->changes < 8 && renew_type(t, o)) {
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            IMFTransform_GetOutputStreamInfo(t, 0, &si);
            continue;
        }
        if (FAILED(hr)) {
            SAFE_RELEASE(s);
            SAFE_RELEASE(mb);
            return;
        }
        IMFMediaBuffer *cb = NULL;
        IMFSample_ConvertToContiguousBuffer(ob.pSample, &cb);
        BYTE *data;
        DWORD len = 0;
        IMFMediaBuffer_Lock(cb, &data, NULL, &len);
        int k = (int)(len / (o->bits ? 2 : sizeof(float)));
        if (o->n + k > o->cap)
            k = o->cap - o->n;
        if (!o->bits) {
            memcpy(o->pcm + o->n, data, (size_t)k * sizeof(float));
        } else {
            for (int i = 0; i < k; i++)
                o->pcm[o->n + i] = (float)(int16_t)(data[2 * i] | data[2 * i + 1] << 8) / 32768.0f;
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

static void start(void)
{
    static bool started;
    if (!started) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_FULL);
        started = true;
    }
}

static IMFTransform *decoder(const uint8_t *asc, int asc_len, int rate, int channels, int profile, int *err)
{
    start();
    IMFTransform *t = NULL;
    if (FAILED(CoCreateInstance(&CLSID_AacDecoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&t))) {
        *err = -1;
        return NULL;
    }
    IMFMediaType *in = NULL;
    MFCreateMediaType(&in);
    IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)rate);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    IMFMediaType_SetUINT32(in, &MF_MT_AAC_PAYLOAD_TYPE, 0);
    IMFMediaType_SetUINT32(in, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, (UINT32)profile);
    // HEAACWAVEINFO after its WAVEFORMATEX: payload type, profile, struct type, reserved; then the config
    uint8_t user[64] = { 0 };
    user[2] = (uint8_t)profile;
    if (asc_len > 48)
        asc_len = 48;
    memcpy(user + 12, asc, (size_t)asc_len);
    IMFMediaType_SetBlob(in, &MF_MT_USER_DATA, user, (UINT32)(12 + asc_len));
    HRESULT hr = IMFTransform_SetInputType(t, 0, in, 0);
    IMFMediaType_Release(in);
    if (FAILED(hr)) {
        IMFTransform_Release(t);
        *err = -2;
        return NULL;
    }
    return t;
}

// The output types the decoder offers for this input: up to cap records of
// 4 int32 (1 if float else 0, bits per sample, rate, channels). Returns the
// count, or a negative error as ao_decode's.
__declspec(dllexport) int ao_types(const uint8_t *asc, int asc_len, int rate, int channels, int profile, int32_t *rec,
                                   int cap)
{
    int err = 0;
    IMFTransform *t = decoder(asc, asc_len, rate, channels, profile, &err);
    if (!t)
        return err;
    int n = 0;
    for (DWORD i = 0;; i++) {
        IMFMediaType *ot = NULL;
        if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
            break;
        GUID sub;
        UINT32 b = 0, r = 0, c = 0;
        IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, &b);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &r);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_NUM_CHANNELS, &c);
        if (n < cap) {
            rec[4 * n] = IsEqualGUID(&sub, &SUB_FLOAT);
            rec[4 * n + 1] = (int32_t)b;
            rec[4 * n + 2] = (int32_t)r;
            rec[4 * n + 3] = (int32_t)c;
        }
        n++;
        IMFMediaType_Release(ot);
    }
    IMFTransform_Release(t);
    return n;
}

// Decodes `count` raw access units (sizes[i] bytes each, one after another in
// data) of an AAC stream whose AudioSpecificConfig is asc, with the output
// type ao_types listed at index `pick` (float or 16-bit PCM). rate and
// channels go into the input type as given. Writes up to out_cap floats
// (interleaved) and sets *out_rate and *out_channels to the output type's.
// Returns the floats written; -1 if there is no AAC decoder, -2 if it refuses
// the input type, -3 if it refuses that output type.
__declspec(dllexport) int ao_decode(const uint8_t *asc, int asc_len, int rate, int channels, int profile, int pick,
                                    const uint8_t *data, const int *sizes, int count, float *out, int out_cap,
                                    int *out_rate, int *out_channels)
{
    int err = 0;
    IMFTransform *t = decoder(asc, asc_len, rate, channels, profile, &err);
    if (!t)
        return err;
    bool ok = false;
    int bits = 0;
    UINT32 orate = 0, och = 0;
    IMFMediaType *ot = NULL;
    if (SUCCEEDED(IMFTransform_GetOutputAvailableType(t, 0, (DWORD)pick, &ot))) {
        GUID sub;
        UINT32 b = 0;
        IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_BITS_PER_SAMPLE, &b);
        bits = IsEqualGUID(&sub, &SUB_FLOAT) ? 0 : 16;
        ok = (bits == 0 || b == 16) && SUCCEEDED(IMFTransform_SetOutputType(t, 0, ot, 0));
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &orate);
        IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_NUM_CHANNELS, &och);
        IMFMediaType_Release(ot);
    }
    if (!ok) {
        IMFTransform_Release(t);
        return -3;
    }
    IMFTransform_ProcessMessage(t, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    Out o = { (int)och, bits, out, out_cap, 0, (int)orate, 0 };
    LONGLONG dur = (LONGLONG)1024 * 10000000 / rate;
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
        IMFSample_SetSampleTime(s, (LONGLONG)i * dur);
        IMFSample_SetSampleDuration(s, dur);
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
    *out_rate = o.rate;
    *out_channels = o.channels;
    return o.n;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, void *reserved)
{
    (void)h;
    (void)reason;
    (void)reserved;
    return TRUE;
}
