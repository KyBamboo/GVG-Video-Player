// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/lf_apply.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018, VideoLAN and dav1d authors
 * Copyright © 2018, Two Orioles, LLC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
 * ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
 * (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND
 * ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef AV1_SRC_LF_APPLY_H
#define AV1_SRC_LF_APPLY_H

#include <stdint.h>

#include "bitdepth.h"

#include "internal.h"
#include "levels.h"

void bytefn(av1_loopfilter_sbrow_cols)(const Av1FrameContext *f,
                                         pixel *const p[3], Av1Filter *lflvl,
                                         int sby, int start_of_tile_row);
void bytefn(av1_loopfilter_sbrow_rows)(const Av1FrameContext *f,
                                         pixel *const p[3], Av1Filter *lflvl,
                                         int sby);

void bytefn(av1_copy_lpf)(Av1FrameContext *const f,
                            /*const*/ pixel *const src[3], int sby);

#endif /* AV1_SRC_LF_APPLY_H */
