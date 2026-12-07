// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// audio_out.h - WASAPI shared-mode output.
//
// The stream is opened in the decoder's own format; Windows converts sample
// rate and channel layout to the device mix format (AUTOCONVERTPCM). The
// WASAPI buffer is large (500 ms) and doubles as our audio queue: pause,
// volume and flush all act on the device immediately regardless of how much
// is buffered.
#pragma once
#include "rt.h"
#include <mmreg.h>
#include <audioclient.h>

typedef struct AudioOut {
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    ISimpleAudioVolume *volume;
    HANDLE event; // signalled every device period
    uint32_t buffer_frames;
    uint32_t frame_bytes;
    uint64_t clock_freq;
    bool on_display; // a monitor's speakers (HDMI/DisplayPort): silent while the display sleeps
} AudioOut;

// Opens the default output device. Fails while there is none, and also while
// a display's speakers are asleep with it.
bool audio_out_open(AudioOut *o, const WAVEFORMATEX *wfx, char *err, size_t errcap);
void audio_out_close(AudioOut *o);

// Frames that can be written now, or -1 if the device is gone.
int32_t audio_out_writable(AudioOut *o);
// Frames written but not yet played.
uint32_t audio_out_queued(AudioOut *o);
bool audio_out_write(AudioOut *o, const void *data, uint32_t frames);

void audio_out_start(AudioOut *o);
void audio_out_stop(AudioOut *o);
// Stop and discard everything buffered; the position restarts at 0.
void audio_out_reset(AudioOut *o);

// Time played since the last reset and the QPC time it was sampled at,
// both in 100 ns units.
bool audio_out_position(AudioOut *o, int64_t *played, int64_t *qpc_time);
void audio_out_set_volume(AudioOut *o, float volume, bool mute);

// For tests: from QPC time `start` to `end` (100 ns units) act as if the
// device were gone: opening fails and open streams report it lost.
void audio_out_simulate_outage(int64_t start, int64_t end);
