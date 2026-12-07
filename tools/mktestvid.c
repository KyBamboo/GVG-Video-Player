// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mktestvid.c - writes test clips with Windows' own encoders (no CRT either).
//
// Every frame shows color bars, a moving box and its own timestamp. For the
// first 100 ms of every second a red dot is shown and a 1 kHz beep plays, so
// A/V sync and seek accuracy can be checked by eye (or from a screenshot).
//
// Usage: mktestvid OUT.mp4 [--seconds N] [--fps N] [--size WxH] [--no-audio] [--no-video]
//                  [--input FILE] [--profile base|main|high] [--bframes N] [--refs N]
//                  [--gop N] [--slices N] [--cavlc|--cabac] [--qp N] [--sw-encoder]
//                  [--audio-input FILE] [--rate N] [--channels 1|2|6|8] [--kbps N] [--he-aac]
//                  [--flac [--bits 16|24]] [--ac3] [--wma] [--wmapro [--bits 16|24] [--lbr]]
//                  [--wmalossless [--bits 16|24]] [--wmavoice] [--hevc [--main10]] [--mpg] [--wmv] [--wvc1] [--wmv8] [--wmv7]
//                  [--fragmented] [--interlaced [--bottom-first]]
//
// --input re-encodes the video of an existing file instead of drawing test
// frames (no audio then), which gives decoders realistic motion to chew on.
// The other options set up Windows' H.264 encoder, to produce the stream
// features our decoder has to handle: B-frames, CAVLC, several reference
// frames and several slices per picture. --hevc encodes HEVC instead, with
// the GPU's encoder (Windows has no software one without the HEVC
// extension); --main10 makes it 10-bit (Main 10), the drawn frames getting a
// moving 2-bit dither below their 8 bits so that the low bits carry data.
//
// --audio-input likewise encodes the audio of an existing file instead of
// the beep; --rate, --channels, --kbps and --he-aac set up the AAC encoder.
// A stereo source is spread over 5.1 as L, R, C, LFE and two surround mixes.
// --flac writes a .flac file with Windows' FLAC encoder instead (audio only).
// --ac3 encodes the audio as AC-3 with Windows' Dolby Digital encoder
// instead of AAC (48 kHz stereo; it turns down 5.1 here). --mpg writes an
// MPEG-2 program stream with Windows' muxer instead of MP4 (H.264 in it:
// the sink writer finds no MPEG-2 video encoder to use). --wma writes a
// .wma (ASF) file with Windows' WMA encoder (audio only), at the bitrate
// it offers nearest --kbps for the rate and channels; --wmapro the same in
// WMA Pro (2, 6 or 8 channels, 16 or 24 bits; with --lbr a low bit rate
// type of WMA 10 Pro, else a standard one). 8 channels spread a stereo
// source as 7.1: L, R, C, LFE, two back and two side mixes. --wmalossless
// writes WMA Lossless (the encoder's quality 100: 44.1 kHz stereo at 16 or
// 24 bits, 48 kHz stereo at 24, 6 channels at 24 bits and 48 to 96 kHz).
// --fragmented writes a fragmented MP4 with Windows' own fragmented muxer.
// --interlaced asks the H.264 encoder for interlaced video (fields woven in each frame, the top first or with
// --bottom-first the bottom), each field drawn at its own time.
// --wmv writes a .wmv (ASF) file with Windows' WMV 9 encoder, with WMA audio;
// --wvc1 the same in VC-1 Advanced profile, --wmv8 in WMV 8, --wmv7 in WMV 7.
// --wmavoice writes WMA Voice with Windows' Voice encoder (mono at 8,
// 11.025, 16 or 22.05 kHz; the type it offers nearest --kbps).
#include "../src/rt.h"
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <codecapi.h>

typedef struct Options {
    const wchar_t *path, *input;
    int seconds, fps, width, height;
    bool audio, video;
    int profile; // eAVEncH264VProfile_*, 0 = encoder default
    int bframes, refs, gop, slices, qp; // -1 = encoder default
    bool cavlc, cabac, sw_encoder, size_set, interlaced, bottom_first;
    const wchar_t *audio_input;
    int rate, channels, kbps;
    bool he_aac, flac, ac3, wma, wmapro, lbr, wmall, wmavoice;
    bool hevc, main10, mpg, wmv, wvc1, wmv8, wmv7, fragmented;
    int bits; // PCM sample size fed to the encoder
} Options;

static GUID make_guid(unsigned long a, unsigned short b, unsigned short c, int d0, int d1, int d2, int d3, int d4,
                      int d5, int d6, int d7)
{
    GUID g = { a, b, c, { (BYTE)d0, (BYTE)d1, (BYTE)d2, (BYTE)d3, (BYTE)d4, (BYTE)d5, (BYTE)d6, (BYTE)d7 } };
    return g;
}
#define CODECAPI(name) make_guid(STATIC_CODECAPI_##name)

// Encoder settings, passed to SetInputMediaType as encoding parameters.
static IMFAttributes *encoder_params(const Options *o)
{
    IMFAttributes *a = NULL;
    if (FAILED(MFCreateAttributes(&a, 8)))
        return NULL;
    GUID g;
    if (o->bframes >= 0) {
        g = CODECAPI(AVEncMPVDefaultBPictureCount);
        IMFAttributes_SetUINT32(a, &g, (UINT32)o->bframes);
    }
    if (o->refs >= 0) {
        g = CODECAPI(AVEncVideoMaxNumRefFrame);
        IMFAttributes_SetUINT32(a, &g, (UINT32)o->refs);
    }
    if (o->gop >= 0) {
        g = CODECAPI(AVEncMPVGOPSize);
        IMFAttributes_SetUINT32(a, &g, (UINT32)o->gop);
    }
    if (o->slices > 0) {
        g = CODECAPI(AVEncSliceControlMode);
        IMFAttributes_SetUINT32(a, &g, 2); // slice size in macroblock rows
        g = CODECAPI(AVEncSliceControlSize);
        IMFAttributes_SetUINT32(a, &g, (UINT32)RT_MAX(1, (o->height / 16 + o->slices - 1) / o->slices));
    }
    if (o->cavlc || o->cabac) {
        g = CODECAPI(AVEncH264CABACEnable);
        IMFAttributes_SetUINT32(a, &g, o->cabac);
    }
    if (o->interlaced) {
        g = CODECAPI(AVEncVideoOutputScanType);
        IMFAttributes_SetUINT32(a, &g, eAVEncVideoOutputScan_Interlaced);
        g = CODECAPI(AVEncVideoForceSourceScanType);
        IMFAttributes_SetUINT32(a, &g, 1); // interlaced
    }
    if (o->qp >= 0) {
        g = CODECAPI(AVEncCommonRateControlMode);
        IMFAttributes_SetUINT32(a, &g, eAVEncCommonRateControlMode_Quality);
        g = CODECAPI(AVEncVideoEncodeQP);
        IMFAttributes_SetUINT64(a, &g, (UINT64)o->qp);
    }
    return a;
}

static UINT32 scan_mode(const Options *o)
{
    return !o->interlaced ? MFVideoInterlace_Progressive
         : o->bottom_first ? MFVideoInterlace_FieldInterleavedLowerFirst : MFVideoInterlace_FieldInterleavedUpperFirst;
}

static HRESULT add_video_stream(IMFSinkWriter *w, const Options *o, DWORD *index)
{
    IMFMediaType *out = NULL, *in = NULL;
    HRESULT hr = MFCreateMediaType(&out);
    IMFMediaType_SetGUID(out, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(out, &MF_MT_SUBTYPE, o->wvc1 ? &MFVideoFormat_WVC1 : o->wmv8 ? &MFVideoFormat_WMV2 : o->wmv7 ? &MFVideoFormat_WMV1 : o->wmv ? &MFVideoFormat_WMV3 : o->hevc ? &MFVideoFormat_HEVC : &MFVideoFormat_H264);
    IMFMediaType_SetUINT32(out, &MF_MT_AVG_BITRATE, (UINT32)(o->width * o->height * o->fps / 8));
    IMFMediaType_SetUINT32(out, &MF_MT_INTERLACE_MODE, scan_mode(o));
    IMFMediaType_SetUINT64(out, &MF_MT_FRAME_SIZE, ((UINT64)o->width << 32) | (UINT32)o->height);
    IMFMediaType_SetUINT64(out, &MF_MT_FRAME_RATE, ((UINT64)o->fps << 32) | 1);
    IMFMediaType_SetUINT64(out, &MF_MT_PIXEL_ASPECT_RATIO, (1ULL << 32) | 1);
    if (o->hevc)
        IMFMediaType_SetUINT32(out, &MF_MT_MPEG2_PROFILE,
                               o->main10 ? eAVEncH265VProfile_Main_420_10 : eAVEncH265VProfile_Main_420_8);
    else if (o->profile)
        IMFMediaType_SetUINT32(out, &MF_MT_MPEG2_PROFILE, (UINT32)o->profile);
    if (SUCCEEDED(hr) && FAILED(hr = IMFSinkWriter_AddStream(w, out, index)))
        rt_log("the container takes no such video stream");

    if (SUCCEEDED(hr))
        hr = MFCreateMediaType(&in);
    if (SUCCEEDED(hr)) {
        IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, o->main10 ? &MFVideoFormat_P010 : &MFVideoFormat_NV12);
        IMFMediaType_SetUINT32(in, &MF_MT_INTERLACE_MODE, scan_mode(o));
        IMFMediaType_SetUINT64(in, &MF_MT_FRAME_SIZE, ((UINT64)o->width << 32) | (UINT32)o->height);
        IMFMediaType_SetUINT64(in, &MF_MT_FRAME_RATE, ((UINT64)o->fps << 32) | 1);
        IMFMediaType_SetUINT64(in, &MF_MT_PIXEL_ASPECT_RATIO, (1ULL << 32) | 1);
        IMFMediaType_SetUINT32(in, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        IMFMediaType_SetUINT32(in, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        IMFAttributes *params = encoder_params(o);
        hr = IMFSinkWriter_SetInputMediaType(w, *index, in, params);
        SAFE_RELEASE(params);
    }
    SAFE_RELEASE(in);
    SAFE_RELEASE(out);
    return hr;
}

// WMA Lossless: the WMA encoder's output type in its variable bit rate mode
// at quality 100 (wmcodecdsp.h's MFPKEY_VBRENABLED, _PASSESUSED,
// _DESIRED_VBRQUALITY, _CONSTRAIN_ENUMERATED_VBRQUALITY), for the input.
static const GUID iid_store = { 0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };

static void wmall_properties(IPropertyStore *ps)
{
    static const PROPERTYKEY vbr = { { 0xe48d9459, 0x6abe, 0x4eb5, { 0x92, 0x11, 0x60, 0x08, 0x0c, 0x1a, 0xb9, 0x84 } }, 0x14 };
    static const PROPERTYKEY passes = { { 0xb1653ac1, 0xcb7d, 0x43ee, { 0x84, 0x54, 0x3f, 0x9d, 0x81, 0x1b, 0x03, 0x31 } }, 0x13 };
    static const PROPERTYKEY quality = { { 0x6dbdf03b, 0xb05c, 0x4a03, { 0x8e, 0xc1, 0xbb, 0xe6, 0x3d, 0xb1, 0x0c, 0xb4 } }, 25 };
    static const PROPERTYKEY constrain = { { 0x6dbdf03b, 0xb05c, 0x4a03, { 0x8e, 0xc1, 0xbb, 0xe6, 0x3d, 0xb1, 0x0c, 0xb4 } }, 26 };
    PROPVARIANT v;
    memset(&v, 0, sizeof(v));
    v.vt = VT_BOOL;
    v.boolVal = VARIANT_TRUE;
    IPropertyStore_SetValue(ps, &vbr, &v);
    IPropertyStore_SetValue(ps, &constrain, &v);
    v.vt = VT_I4;
    v.lVal = 1;
    IPropertyStore_SetValue(ps, &passes, &v);
    v.vt = VT_UI4;
    v.ulVal = 100;
    IPropertyStore_SetValue(ps, &quality, &v);
}

static IMFMediaType *wmall_output_type(const Options *o, IMFMediaType *in)
{
    static const GUID clsid = { 0x70f598e9, 0xf4ab, 0x495a, { 0x99, 0xe2, 0xa7, 0xc4, 0xd3, 0xd8, 0x9a, 0xbf } };
    IMFTransform *t = NULL;
    IPropertyStore *ps = NULL;
    IMFMediaType *found = NULL;
    if (FAILED(CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&t)))
        return NULL;
    if (SUCCEEDED(IMFTransform_QueryInterface(t, &iid_store, (void **)&ps))) {
        wmall_properties(ps);
        IPropertyStore_Release(ps);
    }
    if (SUCCEEDED(IMFTransform_SetInputType(t, 0, in, 0)))
        for (DWORD i = 0; !found; i++) {
            IMFMediaType *ot = NULL;
            GUID sub;
            if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
                break;
            if (SUCCEEDED(IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &sub)) && sub.Data1 == 0x163)
                found = ot;
            else
                IMFMediaType_Release(ot);
        }
    IMFTransform_Release(t);
    if (!found)
        rt_log("no WMA Lossless type for %d Hz, %d channels, %d bits", o->rate, o->channels, o->bits);
    return found;
}

// WMA Voice: the type Windows' Voice encoder offers for the rate nearest
// --kbps (its encoder is found by its output format, 0x000a).
static IMFMediaType *voice_output_type(const Options *o)
{
    GUID sub = MFAudioFormat_Base;
    sub.Data1 = 0x000a;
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
    if (!t) {
        rt_log("no WMA Voice encoder");
        return NULL;
    }
    IMFMediaType *in = NULL, *best = NULL;
    MFCreateMediaType(&in);
    IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)o->rate);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, 1);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 2);
    IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)o->rate * 2);
    UINT32 best_diff = 0xffffffff, want = (UINT32)o->kbps * 125;
    if (SUCCEEDED(IMFTransform_SetInputType(t, 0, in, 0)))
        for (DWORD i = 0;; i++) {
            IMFMediaType *ot = NULL;
            GUID g;
            UINT32 rate = 0, bytes = 0;
            if (FAILED(IMFTransform_GetOutputAvailableType(t, 0, i, &ot)))
                break;
            IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
            IMFMediaType_GetUINT32(ot, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytes);
            UINT32 diff = bytes > want ? bytes - want : want - bytes;
            if (SUCCEEDED(IMFMediaType_GetGUID(ot, &MF_MT_SUBTYPE, &g)) && g.Data1 == 0x000a && rate == (UINT32)o->rate
                && diff < best_diff) {
                SAFE_RELEASE(best);
                best = ot;
                best_diff = diff;
            } else {
                IMFMediaType_Release(ot);
            }
        }
    SAFE_RELEASE(in);
    IMFTransform_Release(t);
    if (best) {
        UINT32 bytes = 0, align = 0;
        IMFMediaType_GetUINT32(best, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytes);
        IMFMediaType_GetUINT32(best, &MF_MT_AUDIO_BLOCK_ALIGNMENT, &align);
        rt_log("wma voice: %u bit/s, block_align %u", bytes * 8, align);
    } else {
        rt_log("no WMA Voice type for %d Hz", o->rate);
    }
    return best;
}

// Windows' WMA encoder takes only the output types it lists: the one with
// the sample rate and channels asked for and the bitrate nearest --kbps
// (WMA Pro: and the sample size, and low bit rate or not as asked).
static IMFMediaType *wma_output_type(const Options *o)
{
    IMFCollection *types = NULL;
    IMFMediaType *best = NULL;
    DWORD n = 0;
    UINT32 best_diff = 0xffffffff, want = (UINT32)o->kbps * 125;
    if (FAILED(MFTranscodeGetAudioOutputAvailableTypes(o->wmapro ? &MFAudioFormat_WMAudioV9 : &MFAudioFormat_WMAudioV8,
                                                       MFT_ENUM_FLAG_ALL, NULL, &types)))
        return NULL;
    IMFCollection_GetElementCount(types, &n);
    for (DWORD i = 0; i < n; i++) {
        IUnknown *u = NULL;
        IMFMediaType *t = NULL;
        if (FAILED(IMFCollection_GetElement(types, i, &u)))
            continue;
        if (SUCCEEDED(IUnknown_QueryInterface(u, &IID_IMFMediaType, (void **)&t))) {
            UINT32 rate = 0, ch = 0, bytes = 0, bits = 16, size = 0;
            uint8_t user[32] = { 0 };
            IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
            IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
            IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytes);
            IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
            IMFMediaType_GetBlob(t, &MF_MT_USER_DATA, user, sizeof(user), &size);
            bool lbr = size >= 18 && (user[16] | user[17]); // WMA 10 Pro's low bit rate mode
            UINT32 diff = bytes > want ? bytes - want : want - bytes;
            bool fits = !o->wmapro || (bits == (UINT32)o->bits && lbr == o->lbr);
            if (rate == (UINT32)o->rate && ch == (UINT32)o->channels && fits && diff < best_diff) {
                SAFE_RELEASE(best);
                best = t;
                best_diff = diff;
                IMFMediaType_AddRef(best);
            }
            SAFE_RELEASE(t);
        }
        SAFE_RELEASE(u);
    }
    SAFE_RELEASE(types);
    if (best) {
        UINT32 bytes = 0, align = 0, size = 0;
        uint8_t user[32];
        IMFMediaType_GetUINT32(best, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytes);
        IMFMediaType_GetUINT32(best, &MF_MT_AUDIO_BLOCK_ALIGNMENT, &align);
        char hex[65] = "";
        if (SUCCEEDED(IMFMediaType_GetBlob(best, &MF_MT_USER_DATA, user, sizeof(user), &size)))
            for (UINT32 i = 0; i < size && i < 32; i++)
                rt_snprintf(hex + 2 * i, 3, "%02x", user[i]);
        rt_log("wma: %u bit/s, block_align %u, codec data %s", bytes * 8, align, hex);
    }
    return best;
}

static HRESULT add_audio_stream(IMFSinkWriter *w, const Options *o, DWORD *index)
{
    IMFMediaType *out = NULL, *in = NULL;
    if (o->wmall) {
        IMFMediaType *pcm = NULL;
        MFCreateMediaType(&pcm);
        UINT32 align = (UINT32)(o->channels * o->bits / 8);
        IMFMediaType_SetGUID(pcm, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(pcm, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)o->bits);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, (UINT32)o->bits);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)o->rate);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)o->channels);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_BLOCK_ALIGNMENT, align);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)o->rate * align);
        IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_CHANNEL_MASK, o->channels == 6 ? 0x3f : 3);
        out = wmall_output_type(o, pcm);
        SAFE_RELEASE(pcm);
        if (!out)
            return E_FAIL;
    } else if (o->wmavoice) {
        if (!(out = voice_output_type(o)))
            return E_FAIL;
    } else if (o->wma && !(out = wma_output_type(o))) {
        rt_log("no WMA encoder type for %d Hz, %d channels", o->rate, o->channels);
        return E_FAIL;
    }
    HRESULT hr = out ? S_OK : MFCreateMediaType(&out);
    if (!o->wma) {
        IMFMediaType_SetGUID(out, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(out, &MF_MT_SUBTYPE,
                             o->flac ? &MFAudioFormat_FLAC : o->ac3 ? &MFAudioFormat_Dolby_AC3 : &MFAudioFormat_AAC);
        IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)o->bits);
        IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)o->rate);
        IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)o->channels);
        if (!o->flac) // lossless: no bitrate to choose
            IMFMediaType_SetUINT32(out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)o->kbps * 125);
        if (o->he_aac) // High Efficiency AAC Profile, level 2 (ISO/IEC 14496-3 1.5.2.4)
            IMFMediaType_SetUINT32(out, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x2c);
    }
    if (SUCCEEDED(hr))
        hr = IMFSinkWriter_AddStream(w, out, index);

    if (SUCCEEDED(hr))
        hr = MFCreateMediaType(&in);
    if (SUCCEEDED(hr)) {
        IMFMediaType_SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(in, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
        UINT32 align = (UINT32)(o->channels * o->bits / 8);
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BITS_PER_SAMPLE, (UINT32)o->bits);
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)o->rate);
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_NUM_CHANNELS, (UINT32)o->channels);
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, align);
        IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)o->rate * align);
        if (o->channels == 6)
            IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_CHANNEL_MASK, 0x3f); // FL FR FC LFE BL BR
        if (o->channels == 8)
            IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_CHANNEL_MASK, 0x63f); // and SL SR
        if (o->bits == 24)
            IMFMediaType_SetUINT32(in, &MF_MT_AUDIO_VALID_BITS_PER_SAMPLE, 24);
        hr = IMFSinkWriter_SetInputMediaType(w, *index, in, NULL);
        IPropertyStore *ps = NULL; // WMA Lossless: the sink writer's encoder in its quality mode as well
        if (SUCCEEDED(hr) && o->wmall) {
            HRESULT h = IMFSinkWriter_GetServiceForStream(w, *index, &GUID_NULL, &iid_store, (void **)&ps);
            if (SUCCEEDED(h)) {
                wmall_properties(ps);
                IPropertyStore_Release(ps);
            } else {
                rt_log("the sink writer's WMA encoder has no property store (0x%08lx)", (unsigned long)h);
            }
        }
    }
    SAFE_RELEASE(in);
    SAFE_RELEASE(out);
    return hr;
}

static HRESULT write_buffer(IMFSinkWriter *w, DWORD stream, const void *data, DWORD size, int64_t time, int64_t dur)
{
    IMFMediaBuffer *buf = NULL;
    IMFSample *sample = NULL;
    BYTE *dst = NULL;
    HRESULT hr = MFCreateMemoryBuffer(size, &buf);
    if (SUCCEEDED(hr))
        hr = IMFMediaBuffer_Lock(buf, &dst, NULL, NULL);
    if (SUCCEEDED(hr)) {
        memcpy(dst, data, size);
        IMFMediaBuffer_Unlock(buf);
        IMFMediaBuffer_SetCurrentLength(buf, size);
        hr = MFCreateSample(&sample);
    }
    if (SUCCEEDED(hr)) {
        IMFSample_AddBuffer(sample, buf);
        IMFSample_SetSampleTime(sample, time);
        IMFSample_SetSampleDuration(sample, dur);
        hr = IMFSinkWriter_WriteSample(w, stream, sample);
    }
    SAFE_RELEASE(sample);
    SAFE_RELEASE(buf);
    return hr;
}

// Draw frame `n` with GDI into a BGRA DIB, then convert to NV12 (BT.709, limited range). half: 0 or 1, the box
// where it is at the frame's first or second field's time.
static void render_frame(HDC dc, const uint32_t *bgra, uint8_t *nv12, const Options *o, int n, int half)
{
    static const COLORREF bars[] = { RGB(191, 191, 191), RGB(191, 191, 0), RGB(0, 191, 191), RGB(0, 191, 0),
                                     RGB(191, 0, 191), RGB(191, 0, 0), RGB(0, 0, 191) };
    int w = o->width, h = o->height;
    for (int i = 0; i < 7; i++) {
        RECT rc = { w * i / 7, 0, w * (i + 1) / 7, h * 2 / 3 };
        HBRUSH b = CreateSolidBrush(bars[i]);
        FillRect(dc, &rc, b);
        DeleteObject(b);
    }
    RECT low = { 0, h * 2 / 3, w, h };
    FillRect(dc, &low, (HBRUSH)GetStockObject(BLACK_BRUSH));

    // Moving box: one full sweep every 4 seconds.
    int period = o->fps * 4, box = h / 8;
    int bx = (int)((int64_t)(w - box) * ((2 * n + half) % (2 * period)) / (2 * period));
    RECT rb = { bx, h * 2 / 3 - box / 2, bx + box, h * 2 / 3 + box / 2 };
    FillRect(dc, &rb, (HBRUSH)GetStockObject(WHITE_BRUSH));

    // Sync marker: visible for the first 100 ms of each second, like the beep.
    if (n % o->fps < (o->fps + 9) / 10) {
        HBRUSH red = CreateSolidBrush(RGB(255, 40, 40));
        HGDIOBJ old = SelectObject(dc, red);
        SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, w / 20, h - h / 4, w / 20 + h / 6, h - h / 4 + h / 6);
        SelectObject(dc, old);
        DeleteObject(red);
    }

    int64_t t = (int64_t)n * 1000 / o->fps;
    char text[64];
    wchar_t wtext[64];
    rt_snprintf(text, sizeof(text), "%02d:%02d.%03d  #%d", (int)(t / 60000), (int)(t / 1000 % 60), (int)(t % 1000), n);
    rt_utf8_to_wide(text, wtext, 64);
    HFONT font = CreateFontW(-h / 9, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
    HGDIOBJ old_font = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT tr = { 0, h * 2 / 3 + box / 2, w, h };
    DrawTextW(dc, wtext, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old_font);
    DeleteObject(font);
    GdiFlush();

    uint8_t *y_plane = nv12, *uv_plane = nv12 + (size_t)w * h;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = bgra[(size_t)y * w + x];
            int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            y_plane[(size_t)y * w + x] = (uint8_t)(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8));
            if (!(x & 1) && !(y & 1)) {
                uint8_t *uv = uv_plane + (size_t)(y / 2) * w + x;
                uv[0] = (uint8_t)(128 + ((-26 * r - 87 * g + 113 * b + 128) >> 8));
                uv[1] = (uint8_t)(128 + ((112 * r - 102 * g - 10 * b + 128) >> 8));
            }
        }
    }
}

// PCM for [first, first + count): 1 kHz triangle beep in the first 100 ms of each second.
static void render_audio(const Options *o, int16_t *pcm, int64_t first, int count)
{
    int period = o->rate / 1000; // samples per 1 kHz cycle
    for (int i = 0; i < count; i++) {
        int64_t s = first + i;
        int in_second = (int)(s % o->rate);
        int16_t v = 0;
        if (in_second < o->rate / 10) {
            int phase = (int)(s % period);
            int tri = phase < period / 2 ? phase * 2 - period / 2 : period * 3 / 2 - phase * 2; // about -24..24
            v = (int16_t)(tri * 400);
        }
        for (int c = 0; c < o->channels; c++)
            pcm[i * o->channels + c] = v;
    }
}

// The audio of an existing file as 16-bit PCM at the requested rate and
// channel count, up to the clip's length; NULL if it can't be decoded.
static int16_t *load_audio(const Options *o, int64_t *frames)
{
    IMFSourceReader *r = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(o->audio_input, NULL, &r);
    if (FAILED(hr)) {
        rt_log("cannot open %ls: 0x%08lx", o->audio_input, (unsigned long)hr);
        return NULL;
    }
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    IMFMediaType *t = NULL;
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)o->rate);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)o->rate * 4);
    hr = IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, t);
    SAFE_RELEASE(t);
    if (FAILED(hr)) {
        rt_log("cannot decode the audio of %ls to %d Hz stereo: 0x%08lx", o->audio_input, o->rate, (unsigned long)hr);
        SAFE_RELEASE(r);
        return NULL;
    }
    int64_t cap = (int64_t)o->seconds * o->rate, n = 0;
    int16_t *pcm = rt_alloc((size_t)cap * (size_t)o->channels * sizeof(int16_t));
    while (n < cap) {
        DWORD flags = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
            break;
        IMFMediaBuffer *buf = NULL;
        BYTE *src = NULL;
        DWORD len = 0;
        if (sample && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf))
            && SUCCEEDED(IMFMediaBuffer_Lock(buf, &src, NULL, &len))) {
            const int16_t *in = (const int16_t *)src;
            for (DWORD i = 0; i < len / 4 && n < cap; i++, n++) {
                int left = in[i * 2], right = in[i * 2 + 1];
                int16_t *dst = pcm + n * o->channels;
                if (o->channels == 1) {
                    dst[0] = (int16_t)((left + right) / 2);
                    continue;
                }
                dst[0] = (int16_t)left;
                dst[1] = (int16_t)right;
                if (o->channels >= 6) {
                    dst[2] = (int16_t)((left + right) / 2);
                    dst[3] = (int16_t)((left + right) / 2);
                    dst[4] = (int16_t)((left - right) / 2);
                    dst[5] = (int16_t)(right / 2);
                }
                if (o->channels == 8) {
                    dst[6] = (int16_t)(left / 2);
                    dst[7] = (int16_t)((right - left) / 2);
                }
            }
            IMFMediaBuffer_Unlock(buf);
        }
        SAFE_RELEASE(buf);
        SAFE_RELEASE(sample);
    }
    SAFE_RELEASE(r);
    *frames = n;
    return pcm;
}

// Frames of an existing video as NV12, scaled to the requested size.
static IMFSourceReader *open_input(Options *o)
{
    IMFAttributes *attrs = NULL;
    IMFSourceReader *r = NULL;
    MFCreateAttributes(&attrs, 1);
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    HRESULT hr = MFCreateSourceReaderFromURL(o->input, attrs, &r);
    SAFE_RELEASE(attrs);
    if (FAILED(hr)) {
        rt_log("cannot open %ls: 0x%08lx", o->input, (unsigned long)hr);
        return NULL;
    }
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    IMFMediaType *native = NULL;
    UINT64 size = 0, rate = 0;
    if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native))) {
        IMFMediaType_GetUINT64(native, &MF_MT_FRAME_SIZE, &size);
        IMFMediaType_GetUINT64(native, &MF_MT_FRAME_RATE, &rate);
        SAFE_RELEASE(native);
    }
    if (!o->size_set && size) {
        o->width = (int)(size >> 32) & ~15;
        o->height = (int)(uint32_t)size & ~15;
    }
    if (rate && (uint32_t)rate)
        o->fps = (int)(((rate >> 32) + (uint32_t)rate / 2) / (uint32_t)rate);
    IMFMediaType *t = NULL;
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, ((UINT64)o->width << 32) | (UINT32)o->height);
    hr = IMFSourceReader_SetCurrentMediaType(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, t);
    SAFE_RELEASE(t);
    if (FAILED(hr)) {
        rt_log("cannot decode %ls to NV12 %dx%d: 0x%08lx", o->input, o->width, o->height, (unsigned long)hr);
        SAFE_RELEASE(r);
    }
    return r;
}

// Next input frame into nv12 (tightly packed); false at the end.
static bool read_input(IMFSourceReader *r, const Options *o, uint8_t *nv12)
{
    for (;;) {
        DWORD flags = 0;
        IMFSample *sample = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(r, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, NULL,
                                                &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
            return false;
        if (!sample)
            continue;
        IMFMediaBuffer *buf = NULL;
        bool ok = false;
        if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf))) {
            IMF2DBuffer *b2 = NULL;
            BYTE *src = NULL;
            LONG pitch = o->width;
            bool locked2d = SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMF2DBuffer, (void **)&b2))
                         && SUCCEEDED(IMF2DBuffer_Lock2D(b2, &src, &pitch));
            DWORD len = 0;
            if (locked2d || SUCCEEDED(IMFMediaBuffer_Lock(buf, &src, NULL, &len))) {
                // Chroma follows the luma rows; with a 2D buffer the luma height may be padded.
                const BYTE *uv = src + (size_t)pitch * o->height;
                if (locked2d) {
                    DWORD total = 0;
                    IMFMediaBuffer_GetCurrentLength(buf, &total);
                    size_t rows = pitch ? total / (size_t)pitch : 0;
                    if (rows >= (size_t)o->height * 3 / 2)
                        uv = src + (size_t)pitch * (rows - (size_t)o->height / 2);
                }
                for (int y = 0; y < o->height; y++)
                    memcpy(nv12 + (size_t)y * o->width, src + (size_t)y * pitch, (size_t)o->width);
                for (int y = 0; y < o->height / 2; y++)
                    memcpy(nv12 + (size_t)o->width * o->height + (size_t)y * o->width, uv + (size_t)y * pitch,
                           (size_t)o->width);
                if (locked2d)
                    IMF2DBuffer_Unlock2D(b2);
                else
                    IMFMediaBuffer_Unlock(buf);
                ok = true;
            }
            SAFE_RELEASE(b2);
            SAFE_RELEASE(buf);
        }
        SAFE_RELEASE(sample);
        return ok;
    }
}

static int run(Options *o)
{
    IMFSourceReader *reader = NULL;
    if (o->input && !(reader = open_input(o)))
        return 1;
    IMFAttributes *attrs = NULL;
    IMFSinkWriter *w = NULL;
    MFCreateAttributes(&attrs, 2);
    IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, !o->sw_encoder);
    IMFAttributes_SetGUID(attrs, &MF_TRANSCODE_CONTAINERTYPE, o->flac ? &MFTranscodeContainerType_FLAC
                          : o->wma ? &MFTranscodeContainerType_ASF
                          : o->mpg ? &MFTranscodeContainerType_MPEG2
                          : o->fragmented ? &MFTranscodeContainerType_FMPEG4 : &MFTranscodeContainerType_MPEG4);
    HRESULT hr = MFCreateSinkWriterFromURL(o->path, NULL, attrs, &w);
    SAFE_RELEASE(attrs);
    if (FAILED(hr)) {
        rt_log("cannot create %ls: 0x%08lx", o->path, (unsigned long)hr);
        return 1;
    }

    DWORD vs = 0, as = 0;
    if (o->video && FAILED(hr = add_video_stream(w, o, &vs))) {
        rt_log("video stream setup failed: 0x%08lx", (unsigned long)hr);
        return 1;
    }
    if (o->audio && FAILED(hr = add_audio_stream(w, o, &as))) {
        rt_log("audio stream setup failed: 0x%08lx", (unsigned long)hr);
        return 1;
    }
    if (FAILED(hr = IMFSinkWriter_BeginWriting(w))) {
        rt_log("BeginWriting failed: 0x%08lx", (unsigned long)hr);
        return 1;
    }

    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = o->width;
    bi.bmiHeader.biHeight = -o->height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    uint32_t *bgra = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bgra, NULL, 0);
    SelectObject(dc, bmp);
    size_t nv12_size = (size_t)o->width * o->height * 3 / 2;
    uint8_t *nv12 = rt_alloc(nv12_size), *field2 = o->interlaced ? rt_alloc(nv12_size) : NULL;
    uint16_t *p010 = o->main10 ? rt_alloc(nv12_size * 2) : NULL;
    int16_t *pcm = rt_alloc((size_t)(o->rate / 10 + 1) * (size_t)o->channels * sizeof(int16_t));
    int64_t audio_pos = 0, total_audio = (int64_t)o->seconds * o->rate;
    int16_t *source_pcm = NULL;
    uint8_t *wide = o->bits == 24 ? rt_alloc((size_t)(o->rate / 10 + 1) * (size_t)o->channels * 3) : NULL;
    uint32_t noise = 0x12345678;
    if (o->audio && o->audio_input && !(source_pcm = load_audio(o, &total_audio)))
        hr = E_FAIL;

    int frames = o->seconds * o->fps;
    for (int n = 0; n < frames && SUCCEEDED(hr); n++) {
        int64_t t0 = (int64_t)n * HNS_PER_SEC / o->fps, t1 = (int64_t)(n + 1) * HNS_PER_SEC / o->fps;
        if (o->video) {
            if (reader) {
                if (!read_input(reader, o, nv12))
                    break;
            } else {
                render_frame(dc, bgra, nv12, o, n, 0);
                if (o->interlaced && field2) { // the second field's lines (luma and chroma rows) from its own time
                    render_frame(dc, bgra, field2, o, n, 1);
                    int w = o->width, h = o->height, second = o->bottom_first ? 0 : 1;
                    for (int y = second; y < h; y += 2)
                        memcpy(nv12 + (size_t)y * w, field2 + (size_t)y * w, (size_t)w);
                    for (int y = second; y < h / 2; y += 2)
                        memcpy(nv12 + (size_t)w * h + (size_t)y * w, field2 + (size_t)w * h + (size_t)y * w, (size_t)w);
                }
            }
            if (p010) { // 10 bits in the top of 16: the 8-bit sample, then a dither pattern that moves
                size_t luma = (size_t)o->width * o->height;
                for (size_t i = 0; i < nv12_size; i++) {
                    size_t x = (i < luma ? i : i - luma) % (size_t)o->width, y = (i < luma ? i : i - luma) / (size_t)o->width;
                    uint32_t dither = (uint32_t)(x * 7 + y * 13 + (size_t)n * 3) & 3;
                    p010[i] = (uint16_t)(((uint32_t)nv12[i] << 2 | dither) << 6);
                }
                hr = write_buffer(w, vs, p010, (DWORD)(nv12_size * 2), t0, t1 - t0);
            } else {
                hr = write_buffer(w, vs, nv12, (DWORD)nv12_size, t0, t1 - t0);
            }
        }
        // Audio in step with the video, in chunks of up to 100 ms.
        int64_t audio_end = RT_MIN(total_audio, (int64_t)(n + 1) * o->rate / o->fps);
        while (o->audio && SUCCEEDED(hr) && audio_pos < audio_end) {
            int count = (int)RT_MIN(audio_end - audio_pos, o->rate / 10);
            const int16_t *src = pcm;
            if (source_pcm)
                src = source_pcm + audio_pos * o->channels;
            else
                render_audio(o, pcm, audio_pos, count);
            DWORD bytes = (DWORD)(count * o->channels * 2);
            if (wide) { // 24-bit: the 16-bit samples with random low bits
                // (WMA Lossless: one, as Windows' ASF writer drops packets past the type's bit rate, which eight
                // random bits in six channels exceed)
                for (int k = 0; k < count * o->channels; k++) {
                    noise = noise * 1664525u + 1013904223u;
                    int32_t v = src[k] * 256 + (int32_t)(noise >> (o->wmall ? 31 : 24));
                    wide[3 * k] = (uint8_t)v;
                    wide[3 * k + 1] = (uint8_t)(v >> 8);
                    wide[3 * k + 2] = (uint8_t)(v >> 16);
                }
                bytes = (DWORD)(count * o->channels * 3);
            }
            hr = write_buffer(w, as, wide ? (const void *)wide : (const void *)src, bytes, audio_pos * HNS_PER_SEC / o->rate,
                              (int64_t)count * HNS_PER_SEC / o->rate);
            audio_pos += count;
        }
    }
    if (SUCCEEDED(hr))
        hr = IMFSinkWriter_Finalize(w);
    rt_log("%ls: %s (0x%08lx)", o->path, SUCCEEDED(hr) ? "done" : "FAILED", (unsigned long)hr);

    rt_free(source_pcm);
    rt_free(wide);
    rt_free(pcm);
    rt_free(nv12);
    rt_free(field2);
    rt_free(p010);
    DeleteObject(bmp);
    DeleteDC(dc);
    SAFE_RELEASE(w);
    SAFE_RELEASE(reader);
    return SUCCEEDED(hr) ? 0 : 1;
}

static int parse_int(const wchar_t *s)
{
    int v = 0;
    while (*s >= L'0' && *s <= L'9')
        v = v * 10 + (*s++ - L'0');
    return v;
}

static bool eq(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

void mk_entry(void)
{
    rt_init();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Options o = { .seconds = 12, .fps = 30, .width = 1280, .height = 720, .audio = true, .video = true,
                  .bframes = -1, .refs = -1, .gop = -1, .slices = -1, .qp = -1,
                  .rate = 48000, .channels = 2, .kbps = 192, .bits = 16 };
    for (int i = 1; i < argc; i++) {
        if (eq(argv[i], L"--input") && i + 1 < argc) {
            o.input = argv[++i];
            o.audio = false;
        } else if (eq(argv[i], L"--profile") && i + 1 < argc) {
            const wchar_t *v = argv[++i];
            o.profile = eq(v, L"base") ? eAVEncH264VProfile_Base : eq(v, L"main") ? eAVEncH264VProfile_Main
                                                                                    : eAVEncH264VProfile_High;
        } else if (eq(argv[i], L"--bframes") && i + 1 < argc)
            o.bframes = parse_int(argv[++i]);
        else if (eq(argv[i], L"--refs") && i + 1 < argc)
            o.refs = parse_int(argv[++i]);
        else if (eq(argv[i], L"--gop") && i + 1 < argc)
            o.gop = parse_int(argv[++i]);
        else if (eq(argv[i], L"--slices") && i + 1 < argc)
            o.slices = parse_int(argv[++i]);
        else if (eq(argv[i], L"--qp") && i + 1 < argc)
            o.qp = parse_int(argv[++i]);
        else if (eq(argv[i], L"--cavlc"))
            o.cavlc = true;
        else if (eq(argv[i], L"--cabac"))
            o.cabac = true;
        else if (eq(argv[i], L"--sw-encoder"))
            o.sw_encoder = true;
        else if (eq(argv[i], L"--interlaced"))
            o.interlaced = true;
        else if (eq(argv[i], L"--bottom-first"))
            o.bottom_first = true;
        else if (eq(argv[i], L"--audio-input") && i + 1 < argc)
            o.audio_input = argv[++i];
        else if (eq(argv[i], L"--rate") && i + 1 < argc)
            o.rate = parse_int(argv[++i]);
        else if (eq(argv[i], L"--channels") && i + 1 < argc)
            o.channels = parse_int(argv[++i]);
        else if (eq(argv[i], L"--kbps") && i + 1 < argc)
            o.kbps = parse_int(argv[++i]);
        else if (eq(argv[i], L"--he-aac"))
            o.he_aac = true;
        else if (eq(argv[i], L"--flac"))
            o.flac = true;
        else if (eq(argv[i], L"--ac3"))
            o.ac3 = true;
        else if (eq(argv[i], L"--wma"))
            o.wma = true;
        else if (eq(argv[i], L"--wmapro"))
            o.wma = o.wmapro = true;
        else if (eq(argv[i], L"--lbr"))
            o.lbr = true;
        else if (eq(argv[i], L"--wmalossless"))
            o.wma = o.wmall = true;
        else if (eq(argv[i], L"--wmavoice"))
            o.wma = o.wmavoice = true;
        else if (eq(argv[i], L"--hevc"))
            o.hevc = true;
        else if (eq(argv[i], L"--main10"))
            o.hevc = o.main10 = true;
        else if (eq(argv[i], L"--wmv"))
            o.wma = o.wmv = true;
        else if (eq(argv[i], L"--wvc1"))
            o.wma = o.wmv = o.wvc1 = true;
        else if (eq(argv[i], L"--wmv8"))
            o.wma = o.wmv = o.wmv8 = true;
        else if (eq(argv[i], L"--wmv7"))
            o.wma = o.wmv = o.wmv7 = true;
        else if (eq(argv[i], L"--mpg"))
            o.mpg = true;
        else if (eq(argv[i], L"--fragmented"))
            o.fragmented = true;
        else if (eq(argv[i], L"--bits") && i + 1 < argc)
            o.bits = parse_int(argv[++i]);
        else if (eq(argv[i], L"--seconds") && i + 1 < argc)
            o.seconds = parse_int(argv[++i]);
        else if (eq(argv[i], L"--fps") && i + 1 < argc)
            o.fps = parse_int(argv[++i]);
        else if (eq(argv[i], L"--size") && i + 1 < argc) {
            const wchar_t *s = argv[++i];
            o.width = parse_int(s);
            while (*s && *s != L'x')
                s++;
            if (*s)
                o.height = parse_int(s + 1);
            o.size_set = true;
        } else if (eq(argv[i], L"--no-audio"))
            o.audio = false;
        else if (eq(argv[i], L"--no-video"))
            o.video = false;
        else
            o.path = argv[i];
    }
    if (o.audio_input)
        o.audio = true;
    if (o.flac || (o.wma && !o.wmv)) {
        o.video = false;
        o.audio = true;
    }
    int rc = 1;
    if (!o.path || o.seconds <= 0 || o.fps <= 0 || o.width < 16 || o.height < 16 || (!o.audio && !o.video)
        || o.rate < 8000 || (o.channels != 1 && o.channels != 2 && o.channels != 6 && !(o.channels == 8 && o.wmapro))
        || o.kbps <= 0 || (o.bits != 16 && o.bits != 24) || (o.bits == 24 && !o.flac && !o.wmapro && !o.wmall)
        || (o.ac3 && o.channels != 2) || (o.wmavoice && o.channels != 1)) {
        rt_log("usage: mktestvid OUT.mp4 [--seconds N] [--fps N] [--size WxH] [--no-audio] [--no-video] "
               "[--input FILE] [--profile base|main|high] [--bframes N] [--refs N] [--gop N] [--slices N] [--cavlc|--cabac] "
               "[--qp N] [--sw-encoder] [--audio-input FILE] [--rate N] [--channels 1|2|6|8] [--kbps N] [--he-aac] "
               "[--flac [--bits 16|24]] [--ac3] [--wma] [--wmapro [--bits 16|24] [--lbr]] [--wmalossless [--bits 16|24]] "
               "[--wmavoice] [--hevc [--main10]] [--mpg] [--wmv] [--wvc1] [--wmv8] [--wmv7] [--fragmented]");
    } else {
        o.width &= ~1;
        o.height &= ~1;
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
        if (SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
            rc = run(&o);
            MFShutdown();
        }
        CoUninitialize();
    }
    LocalFree(argv);
    ExitProcess((UINT)rc);
}
