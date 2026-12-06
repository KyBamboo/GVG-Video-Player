// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mdct.c - the inverse MDCT. See mdct.h.
#include "mdct.h"

bool mdct_init(Mdct *t, int n)
{
    int m = n / 2, h = m / 2, bits = 0;
    while ((1 << bits) < h)
        bits++;
    t->n = n;
    t->pc = rt_alloc((size_t)(4 * h + h + 4 * h) * sizeof(float));
    t->rev = rt_alloc((size_t)h * sizeof(uint16_t));
    if (!t->pc || !t->rev) {
        mdct_free(t);
        return false;
    }
    t->ps = t->pc + h;
    t->qc = t->ps + h;
    t->qs = t->qc + h;
    t->fc = t->qs + h;
    t->fs = t->fc + h / 2;
    t->re = t->fc + h;
    t->im = t->re + h;
    t->u = t->im + h;
    for (int k = 0; k < h; k++) {
        double a = -RT_PI * (4 * k + 1) / (4.0 * m), c = -RT_PI * k / m;
        t->pc[k] = (float)rt_cos(a);
        t->ps[k] = (float)rt_sin(a);
        t->qc[k] = (float)rt_cos(c);
        t->qs[k] = (float)rt_sin(c);
    }
    for (int k = 0; k < h / 2; k++) {
        t->fc[k] = (float)rt_cos(2 * RT_PI * k / h);
        t->fs[k] = (float)rt_sin(2 * RT_PI * k / h);
    }
    for (int i = 0; i < h; i++) {
        int r = 0;
        for (int k = 0; k < bits; k++)
            r |= ((i >> k) & 1) << (bits - 1 - k);
        t->rev[i] = (uint16_t)r;
    }
    return true;
}

void mdct_free(Mdct *t)
{
    rt_free(t->pc);
    rt_free(t->rev);
    t->pc = NULL;
    t->rev = NULL;
}

static void fft(const Mdct *t, float *re, float *im) // in-place, radix 2, forward
{
    int n = t->n / 4;
    for (int i = 0; i < n; i++) {
        int j = t->rev[i];
        if (j > i) {
            float x = re[i];
            re[i] = re[j];
            re[j] = x;
            x = im[i];
            im[i] = im[j];
            im[j] = x;
        }
    }
    for (int size = 2; size <= n; size *= 2) {
        int half = size / 2, step = n / size;
        for (int start = 0; start < n; start += size) {
            for (int k = 0; k < half; k++) {
                float wr = t->fc[k * step], wi = -t->fs[k * step];
                int a = start + k, c = a + half;
                float tr = re[c] * wr - im[c] * wi, ti = re[c] * wi + im[c] * wr;
                re[c] = re[a] - tr;
                im[c] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

void mdct_inverse(Mdct *t, const float *spec, float *out)
{
    int m = t->n / 2, h = m / 2, q = m / 2;
    float *re = t->re, *im = t->im, *u = t->u;
    for (int k = 0; k < h; k++) {
        float a = spec[2 * k], b = spec[m - 1 - 2 * k];
        re[k] = a * t->pc[k] - b * t->ps[k];
        im[k] = a * t->ps[k] + b * t->pc[k];
    }
    fft(t, re, im);
    for (int k = 0; k < h; k++) {
        u[2 * k] = re[k] * t->qc[k] - im[k] * t->qs[k];
        u[m - 1 - 2 * k] = -(re[k] * t->qs[k] + im[k] * t->qc[k]);
    }
    for (int j = 0; j < q; j++)
        out[j] = u[j + q];
    for (int j = q; j < 3 * q; j++)
        out[j] = -u[3 * q - 1 - j];
    for (int j = 3 * q; j < 2 * m; j++)
        out[j] = -u[j - 3 * q];
}
