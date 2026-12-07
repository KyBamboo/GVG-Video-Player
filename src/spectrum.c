// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// spectrum.c - spectrum analyser. See spectrum.h.
#include "spectrum.h"

#define LOW_HZ 30.0
#define HIGH_HZ 16000.0
#define FLOOR_DB -64.0f // shown as an empty bar
#define CEIL_DB -10.0f  // shown as a full bar
#define TILT_DB 1.5f    // per octave above 1 kHz (and less below): music's highs carry less energy
#define ATTACK 30.0f    // how fast bars rise (1/s)
#define RELEASE 1.4f    // how fast they fall (full heights per second)
#define PEAK_HOLD 0.35f // seconds a peak cap waits before it drops
#define PEAK_GRAVITY 2.5f

int spectrum_fft_size(uint32_t rate)
{
    int n = 256;
    while (n < SPECTRUM_MAX_FFT && (uint32_t)n * 12 < rate) // about 1/12 s
        n *= 2;
    return n;
}

// log2 to about 0.005: plenty for decibels on screen.
static float fast_log2(float x)
{
    union {
        float f;
        uint32_t i;
    } u = { x };
    float e = (float)((int)(u.i >> 23 & 0xff) - 128); // the polynomial adds the 1 back
    u.i = (u.i & 0x007fffff) | 0x3f800000;           // the mantissa, in [1, 2)
    return e + (-0.34484843f * u.f + 2.02466578f) * u.f - 0.67487759f;
}

static void setup(Spectrum *s, int n, uint32_t rate, int bands)
{
    if (s->fft_n != n) {
        for (int i = 0; i < n; i++)
            s->window[i] = (float)(0.5 - 0.5 * rt_cos(2 * RT_PI * i / n));
        for (int k = 0; k < n / 2; k++) {
            s->cos_t[k] = (float)rt_cos(2 * RT_PI * k / n);
            s->sin_t[k] = (float)rt_sin(2 * RT_PI * k / n);
        }
    }
    if (s->fft_n != n || s->rate != rate || s->bands != bands) {
        double high = RT_MIN(HIGH_HZ, rate * 0.48), octaves = fast_log2((float)(high / LOW_HZ));
        for (int i = 0; i <= bands; i++)
            s->edge[i] = (float)(LOW_HZ * rt_exp2(octaves * i / bands) * n / rate);
        if (s->bands != bands) {
            memset(s->level, 0, sizeof(s->level));
            memset(s->peak, 0, sizeof(s->peak));
            memset(s->peak_hold, 0, sizeof(s->peak_hold));
            memset(s->peak_speed, 0, sizeof(s->peak_speed));
        }
    }
    s->fft_n = n;
    s->rate = rate;
    s->bands = bands;
}

static void fft(Spectrum *s, int n)
{
    float *re = s->re, *im = s->im;
    for (int i = 1, j = 0; i < n; i++) { // bit-reversed order
        int bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1, step = n / len;
        for (int i = 0; i < n; i += len)
            for (int k = 0; k < half; k++) {
                float wr = s->cos_t[k * step], wi = -s->sin_t[k * step];
                int a = i + k, b = a + half;
                float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
    }
}

// The power at a fractional bin, between bin centres.
static float power_at(const float *pw, int bins, float k)
{
    int i = (int)k;
    if (i >= bins - 1)
        return pw[bins - 1];
    float f = k - (float)i;
    return pw[i] + (pw[i + 1] - pw[i]) * f;
}

void spectrum_update(Spectrum *s, const float *samples, int n, uint32_t rate, int bands, float dt)
{
    bands = RT_CLAMP(bands, 1, SPECTRUM_MAX_BANDS);
    float target[SPECTRUM_MAX_BANDS] = { 0 };
    if (n >= 256 && n <= SPECTRUM_MAX_FFT && rate) {
        setup(s, n, rate, bands);
        for (int i = 0; i < n; i++) {
            s->re[i] = samples[i] * s->window[i];
            s->im[i] = 0;
        }
        fft(s, n);
        // Power per bin, scaled so a full-scale sine sums to 1 over its bins
        // (one side of a Hann-windowed spectrum holds A^2 * 3n^2/32).
        int bins = n / 2;
        float norm = 32.0f / (3.0f * (float)n * (float)n);
        float *pw = s->re; // reuse: re[k] no longer needed once squared
        for (int k = 0; k < bins; k++)
            pw[k] = (s->re[k] * s->re[k] + s->im[k] * s->im[k]) * norm;
        for (int b = 0; b < bands; b++) {
            float e0 = s->edge[b], e1 = s->edge[b + 1], energy = 0;
            if (e1 - e0 < 1.0f) { // narrower than a bin: interpolate
                energy = power_at(pw, bins, (e0 + e1) * 0.5f) * (e1 - e0);
            } else {
                for (int k = (int)(e0 + 0.5f); k <= (int)(e1 + 0.5f) && k < bins; k++) {
                    float lo = RT_MAX(e0, (float)k - 0.5f), hi = RT_MIN(e1, (float)k + 0.5f);
                    if (hi > lo)
                        energy += pw[k] * (hi - lo);
                }
            }
            float centre_hz = (e0 + e1) * 0.5f * (float)rate / (float)n;
            float db = 3.0103f * fast_log2(energy + 1e-12f) + TILT_DB * fast_log2(centre_hz / 1000.0f);
            float v = (db - FLOOR_DB) / (CEIL_DB - FLOOR_DB);
            target[b] = RT_CLAMP(v, 0.0f, 1.0f);
        }
    } else {
        s->bands = bands;
    }

    // Move the shown levels: quick up, steady down; peaks hold, then fall.
    float rise = RT_MIN(1.0f, dt * ATTACK), bass = 0;
    int bass_bands = RT_MAX(1, bands / 8);
    for (int b = 0; b < bands; b++) {
        float l = s->level[b];
        if (target[b] > l)
            l += (target[b] - l) * rise;
        else
            l = RT_MAX(target[b], l - dt * RELEASE);
        s->level[b] = l;
        if (l >= s->peak[b]) {
            s->peak[b] = l;
            s->peak_hold[b] = PEAK_HOLD;
            s->peak_speed[b] = 0;
        } else if ((s->peak_hold[b] -= dt) < 0) {
            s->peak_speed[b] += PEAK_GRAVITY * dt;
            s->peak[b] = RT_MAX(l, s->peak[b] - s->peak_speed[b] * dt);
        }
        if (b < bass_bands)
            bass += l;
    }
    s->bass = bass / (float)bass_bands;
}
