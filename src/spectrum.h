// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// spectrum.h - spectrum analyser for the audio visualiser.
//
// An FFT of a Hann-windowed block of samples (~85 ms), summed into bands
// spaced evenly in pitch (log frequency) from 30 Hz to 16 kHz. Equal energy
// per band shows as equal height, so pink noise is flat and music looks
// balanced. Bars rise fast and fall slowly; peak caps hold, then drop.
#pragma once
#include "rt.h"

#define SPECTRUM_MAX_BANDS 128
#define SPECTRUM_MAX_FFT 8192

typedef struct Spectrum {
    int bands;
    float level[SPECTRUM_MAX_BANDS]; // shown heights, 0..1
    float peak[SPECTRUM_MAX_BANDS];  // peak caps, 0..1
    float bass;                      // the low end's level, 0..1 (for effects)

    // Analysis state
    float peak_hold[SPECTRUM_MAX_BANDS], peak_speed[SPECTRUM_MAX_BANDS];
    uint32_t rate;
    int fft_n;
    float edge[SPECTRUM_MAX_BANDS + 1]; // band edges in FFT bins
    float window[SPECTRUM_MAX_FFT];
    float cos_t[SPECTRUM_MAX_FFT / 2], sin_t[SPECTRUM_MAX_FFT / 2];
    float re[SPECTRUM_MAX_FFT], im[SPECTRUM_MAX_FFT];
} Spectrum;

// The block size to analyse at this sample rate (a power of two).
int spectrum_fft_size(uint32_t rate);

// Analyses n = spectrum_fft_size(rate) samples (or n == 0: silence) into
// `bands` bands and moves the shown levels on by dt seconds.
void spectrum_update(Spectrum *s, const float *samples, int n, uint32_t rate, int bands, float dt);
