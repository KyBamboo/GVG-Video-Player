// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// audio_out.c - WASAPI shared-mode output. See audio_out.h.
#include "rt.h"
#include <initguid.h> // MinGW's import libs lack the WASAPI GUIDs; emit them here
#include "audio_out.h"
#include <mmdeviceapi.h>
#include <audiopolicy.h>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

#define BUFFER_DURATION (500 * HNS_PER_MS)

static int64_t outage_start, outage_end;

void audio_out_simulate_outage(int64_t start, int64_t end)
{
    outage_start = start;
    outage_end = end;
}

static bool in_outage(void)
{
    int64_t now = rt_now_hns();
    return now >= outage_start && now < outage_end;
}

// Is the endpoint a monitor's speakers (HDMI/DisplayPort)?
static bool device_is_display(IMMDevice *device)
{
    IPropertyStore *props = NULL;
    PROPVARIANT v;
    PropVariantInit(&v);
    bool display = false;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &props)) &&
        SUCCEEDED(IPropertyStore_GetValue(props, &PKEY_AudioEndpoint_FormFactor, &v)) && v.vt == VT_UI4)
        display = v.ulVal == DigitalAudioDisplayDevice;
    PropVariantClear(&v);
    SAFE_RELEASE(props);
    return display;
}

bool audio_out_open(AudioOut *o, const WAVEFORMATEX *wfx, char *err, size_t errcap)
{
    memset(o, 0, sizeof(*o));
    if (in_outage()) {
        rt_strcpy(err, errcap, "No audio output device (simulated)");
        return false;
    }
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator,
                                  (void **)&enumerator);
    if (SUCCEEDED(hr))
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device);
    if (SUCCEEDED(hr))
        hr = IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&o->client);
    if (SUCCEEDED(hr))
        o->on_display = device_is_display(device);
    SAFE_RELEASE(device);
    SAFE_RELEASE(enumerator);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "No audio output device (0x%08lx)", (unsigned long)hr);
        audio_out_close(o);
        return false;
    }

    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    hr = IAudioClient_Initialize(o->client, AUDCLNT_SHAREMODE_SHARED, flags, BUFFER_DURATION, 0, wfx, NULL);
    if (FAILED(hr)) {
        // A sleeping display's speakers stay listed but fail here (E_HANDLE).
        rt_snprintf(err, errcap, hr == AUDCLNT_E_UNSUPPORTED_FORMAT ? "Audio device rejected the format (0x%08lx)"
                                                                     : "Audio device unavailable (0x%08lx)",
                    (unsigned long)hr);
        audio_out_close(o);
        return false;
    }

    o->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    IAudioClient_SetEventHandle(o->client, o->event);
    IAudioClient_GetBufferSize(o->client, &o->buffer_frames);
    hr = IAudioClient_GetService(o->client, &IID_IAudioRenderClient, (void **)&o->render);
    if (SUCCEEDED(hr))
        hr = IAudioClient_GetService(o->client, &IID_IAudioClock, (void **)&o->clock);
    if (SUCCEEDED(hr))
        hr = IAudioClock_GetFrequency(o->clock, &o->clock_freq);
    if (FAILED(hr) || !o->clock_freq) {
        rt_snprintf(err, errcap, "Audio device setup failed (0x%08lx)", (unsigned long)hr);
        audio_out_close(o);
        return false;
    }
    IAudioClient_GetService(o->client, &IID_ISimpleAudioVolume, (void **)&o->volume);
    o->frame_bytes = wfx->nBlockAlign;
    rt_log("audio: WASAPI buffer %u frames", (unsigned)o->buffer_frames);
    return true;
}

void audio_out_close(AudioOut *o)
{
    if (o->client)
        IAudioClient_Stop(o->client);
    SAFE_RELEASE(o->volume);
    SAFE_RELEASE(o->clock);
    SAFE_RELEASE(o->render);
    SAFE_RELEASE(o->client);
    if (o->event)
        CloseHandle(o->event);
    memset(o, 0, sizeof(*o));
}

int32_t audio_out_writable(AudioOut *o)
{
    UINT32 padding = 0;
    if (in_outage() || FAILED(IAudioClient_GetCurrentPadding(o->client, &padding)))
        return -1;
    return (int32_t)(o->buffer_frames - padding);
}

uint32_t audio_out_queued(AudioOut *o)
{
    UINT32 padding = 0;
    IAudioClient_GetCurrentPadding(o->client, &padding);
    return padding;
}

bool audio_out_write(AudioOut *o, const void *data, uint32_t frames)
{
    BYTE *dst = NULL;
    if (FAILED(IAudioRenderClient_GetBuffer(o->render, frames, &dst)))
        return false;
    memcpy(dst, data, (size_t)frames * o->frame_bytes);
    return SUCCEEDED(IAudioRenderClient_ReleaseBuffer(o->render, frames, 0));
}

void audio_out_start(AudioOut *o)
{
    IAudioClient_Start(o->client);
}

void audio_out_stop(AudioOut *o)
{
    IAudioClient_Stop(o->client);
}

void audio_out_reset(AudioOut *o)
{
    IAudioClient_Stop(o->client);
    IAudioClient_Reset(o->client);
}

bool audio_out_position(AudioOut *o, int64_t *played, int64_t *qpc_time)
{
    UINT64 pos = 0, qpc = 0;
    if (FAILED(IAudioClock_GetPosition(o->clock, &pos, &qpc)))
        return false;
    *played = rt_muldiv64((int64_t)pos, HNS_PER_SEC, (int64_t)o->clock_freq);
    *qpc_time = (int64_t)qpc;
    return true;
}

void audio_out_set_volume(AudioOut *o, float volume, bool mute)
{
    if (!o->volume)
        return;
    ISimpleAudioVolume_SetMasterVolume(o->volume, volume, NULL);
    ISimpleAudioVolume_SetMute(o->volume, mute, NULL);
}
