// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ps.h - Parametric stereo, the stereo of HE-AAC v2 (ISO/IEC 14496-3,
// 8.6.4), for src/sbr.c: a single channel element's QMF signal becomes a
// left and a right one, steered by the stereo parameters its SBR data
// carries (inter-channel intensity and coherence, in 10, 20 or 34 bands).
#pragma once
#include "rt.h"
#include "bits.h"

typedef struct Ps Ps;
typedef float PsCplx[2];

Ps *ps_create(void);
void ps_destroy(Ps *p);
void ps_reset(Ps *p);

// ps_data() from b, at most `bits` long. Returns the bits it took, or -1 if
// it is invalid (the frame then keeps the last parameters).
int ps_parse(Ps *p, Bits *b, int bits);

// One frame. x: the mono QMF signal, 38 slots of 64 subbands (slots 32-37
// needed only in the lowest five, for the hybrid filters' lookahead); l and r
// get 32 slots each.
void ps_apply(Ps *p, const PsCplx (*x)[64], PsCplx (*l)[64], PsCplx (*r)[64]);
