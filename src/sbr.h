// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// sbr.h - Spectral Band Replication, the bandwidth extension of HE-AAC
// (ISO/IEC 14496-3 subpart 4, 4.6.18), for src/aac.c.
//
// One SbrElement per single channel or channel pair element: sbr_parse()
// reads the element's sbr_extension_data() from the fill element after it,
// sbr_apply() turns the element's core output (1024 samples per channel at
// the core rate) into SBR_FRAME samples at twice the rate (or, downsampled,
// 1024 at the core rate: 4.6.18.8's 32-band synthesis). A frame without
// SBR data, or before the first SBR header, goes through the QMF banks alone,
// with nothing above the core.
#pragma once
#include "rt.h"
#include "bits.h"

#define SBR_FRAME 2048

typedef struct SbrElement SbrElement;

// rate: twice the core rate; channels: 1 or 2; ps: a single channel element
// puts out two channels, with parametric stereo (HE-AAC v2); downsampled:
// the output stays at the core rate (the band up to its Nyquist frequency
// rebuilt), where the configuration's extension rate is the core's. NULL if
// the rate isn't supported.
SbrElement *sbr_create(int rate, int channels, bool ps, bool downsampled);
void sbr_destroy(SbrElement *e);
void sbr_reset(SbrElement *e); // after a seek: forget all but the last header

// Reads sbr_extension_data() (`bits` long from b's position; crc: the
// payload is EXT_SBR_DATA_CRC) for the next sbr_apply(), and leaves b after
// it. False if it is invalid; that frame then has no SBR.
bool sbr_parse(SbrElement *e, Bits *b, size_t bits, bool crc);

// Whether the element carried parametric stereo data (HE-AAC v2).
bool sbr_saw_ps(const SbrElement *e);

// One frame: core[c] holds channel c's 1024 core samples (16-bit scale);
// SBR_FRAME samples (downsampled, 1024) go to out[c][n * stride], times
// scale (with parametric stereo, left to out[0] and right to out[1]).
void sbr_apply(SbrElement *e, const float *const *core, float *const *out, int stride, float scale);
