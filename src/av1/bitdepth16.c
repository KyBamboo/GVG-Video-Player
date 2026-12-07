// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// bitdepth16.c - the AV1 decoder's pixel code at 16 bits per sample (dav1d's
// *_tmpl.c files, built once per bit depth).
#define BITDEPTH 16
#include "cdef_apply_tmpl.c"
#include "cdef_tmpl.c"
#include "fg_apply_tmpl.c"
#include "filmgrain_tmpl.c"
#include "ipred_prepare_tmpl.c"
#include "ipred_tmpl.c"
#include "itx_tmpl.c"
#include "lf_apply_tmpl.c"
#include "loopfilter_tmpl.c"
#include "looprestoration_tmpl.c"
#include "lr_apply_tmpl.c"
#include "mc_tmpl.c"
#include "recon_tmpl.c"
