// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dsp16.c - the AV1 decoder's 10/12-bit DSP functions for av1simdtest.dll
// (the same _tmpl.c files src\av1\bitdepth16.c builds into the player).
#define BITDEPTH 16
#include "../../src/av1/itx_tmpl.c"
#include "../../src/av1/cdef_tmpl.c"
#include "../../src/av1/mc_tmpl.c"
#include "../../src/av1/loopfilter_tmpl.c"
#include "../../src/av1/looprestoration_tmpl.c"
#include "../../src/av1/ipred_tmpl.c"
#include "../../src/av1/filmgrain_tmpl.c"
