// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mdct.h - the inverse MDCT of one power-of-two block size (Vorbis, WMA): a
// DCT-IV of n/2 coefficients through an n/4-point complex FFT, unfolded to n
// samples: y[k] = sum X[j] cos(2 pi / n (k + 1/2 + n/4)(j + 1/2)), unscaled
// and unwindowed.
#pragma once
#include "rt.h"

typedef struct Mdct {
    int n;
    float *pc, *ps, *qc, *qs; // DCT-IV pre- and post-twiddles, n/4 each
    float *fc, *fs;           // FFT twiddles, n/8 each
    uint16_t *rev;            // FFT bit reversal, n/4
    float *re, *im, *u;       // scratch: n/4, n/4, n/2
} Mdct;

bool mdct_init(Mdct *t, int n); // n >= 16
void mdct_free(Mdct *t);
void mdct_inverse(Mdct *t, const float *spec, float *out); // n/2 coefficients in, n samples out
