// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/cpu.h (BSD 2-Clause, notice below).
/*
 * Copyright © 2018-2022, VideoLAN and dav1d authors
 * Copyright © 2018-2022, Two Orioles, LLC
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

#ifndef AV1_SRC_CPU_H
#define AV1_SRC_CPU_H

#include "config.h"

#include "attributes.h"

#include "common_pub.h"
#include "api.h"

#if ARCH_AARCH64 || ARCH_ARM
#include "arm/cpu.h"
#elif ARCH_LOONGARCH
#include "loongarch/cpu.h"
#elif ARCH_PPC64LE
#include "ppc/cpu.h"
#elif ARCH_RISCV
#include "riscv/cpu.h"
#elif ARCH_X86
#include "x86/cpu.h"
#endif

// GVG Player: what our x86 SIMD (x86_*.c) needs, as dav1d's x86/cpu.h
enum CpuFlags {
    AV1_X86_CPU_FLAG_SSE2  = 1 << 0,
    AV1_X86_CPU_FLAG_SSSE3 = 1 << 1,
    AV1_X86_CPU_FLAG_SSE41 = 1 << 2,
    AV1_X86_CPU_FLAG_AVX2  = 1 << 3,
};

EXTERN unsigned av1_cpu_flags;
EXTERN unsigned av1_cpu_flags_mask;

void av1_init_cpu(void);
AV1_API void av1_set_cpu_flags_mask(unsigned mask);
int av1_num_logical_processors(Av1Context *c);

static ALWAYS_INLINE unsigned av1_get_default_cpu_flags(void) {
    unsigned flags = 0;

#if ARCH_AARCH64 || ARCH_ARM
#if defined(__ARM_NEON) || defined(__APPLE__) || defined(_WIN32) || ARCH_AARCH64
    flags |= AV1_ARM_CPU_FLAG_NEON;
#endif
#ifdef __ARM_FEATURE_DOTPROD
    flags |= AV1_ARM_CPU_FLAG_DOTPROD;
#endif
#ifdef __ARM_FEATURE_MATMUL_INT8
    flags |= AV1_ARM_CPU_FLAG_I8MM;
#endif
#if ARCH_AARCH64
#ifdef __ARM_FEATURE_SVE
    flags |= AV1_ARM_CPU_FLAG_SVE;
#endif
#ifdef __ARM_FEATURE_SVE2
    flags |= AV1_ARM_CPU_FLAG_SVE2;
#endif
#endif /* ARCH_AARCH64 */
#elif ARCH_PPC64LE
#if defined(__VSX__)
    flags |= AV1_PPC_CPU_FLAG_VSX;
#endif
#if defined(__POWER9_VECTOR__)
    flags |= AV1_PPC_CPU_FLAG_PWR9;
#endif
#elif ARCH_RISCV
#if defined(__riscv_v)
    flags |= AV1_RISCV_CPU_FLAG_V;
#endif
#elif ARCH_X86
#if defined(__AVX512F__) && defined(__AVX512CD__) && \
    defined(__AVX512BW__) && defined(__AVX512DQ__) && \
    defined(__AVX512VL__) && defined(__AVX512VNNI__) && \
    defined(__AVX512IFMA__) && defined(__AVX512VBMI__) && \
    defined(__AVX512VBMI2__) && defined(__AVX512VPOPCNTDQ__) && \
    defined(__AVX512BITALG__) && defined(__GFNI__) && \
    defined(__VAES__) && defined(__VPCLMULQDQ__)
    flags |= AV1_X86_CPU_FLAG_AVX512ICL |
             AV1_X86_CPU_FLAG_AVX2 |
             AV1_X86_CPU_FLAG_SSE41 |
             AV1_X86_CPU_FLAG_SSSE3 |
             AV1_X86_CPU_FLAG_SSE2;
#elif defined(__AVX2__)
    flags |= AV1_X86_CPU_FLAG_AVX2 |
             AV1_X86_CPU_FLAG_SSE41 |
             AV1_X86_CPU_FLAG_SSSE3 |
             AV1_X86_CPU_FLAG_SSE2;
#elif defined(__SSE4_1__) || defined(__AVX__)
    flags |= AV1_X86_CPU_FLAG_SSE41 |
             AV1_X86_CPU_FLAG_SSSE3 |
             AV1_X86_CPU_FLAG_SSE2;
#elif defined(__SSSE3__)
    flags |= AV1_X86_CPU_FLAG_SSSE3 |
             AV1_X86_CPU_FLAG_SSE2;
#elif ARCH_X86_64 || defined(__SSE2__) || \
      (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    flags |= AV1_X86_CPU_FLAG_SSE2;
#endif
#endif

    return flags;
}

static ALWAYS_INLINE unsigned av1_get_cpu_flags(void) {
    unsigned flags = av1_cpu_flags & av1_cpu_flags_mask;

#if TRIM_DSP_FUNCTIONS
/* Since this function is inlined, unconditionally setting a flag here will
 * enable dead code elimination in the calling function. */
    flags |= av1_get_default_cpu_flags();
#endif

    return flags;
}

#endif /* AV1_SRC_CPU_H */
