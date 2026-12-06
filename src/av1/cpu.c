// SPDX-License-Identifier: BSD-2-Clause
// GVG Player: AV1 decoder, from dav1d 1.5.4 src/cpu.c (BSD 2-Clause, notice below).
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
#include "config.h"


#include <stdint.h>

#include "../rt.h"
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif

#include "cpu.h"
#include "log.h"

#ifdef __APPLE__


#endif
#if HAVE_UNISTD_H

#endif

#if HAVE_PTHREAD_GETAFFINITY_NP

#if HAVE_PTHREAD_NP_H

#endif
#if defined(__FreeBSD__)
#define cpu_set_t cpuset_t
#endif
#endif

#if HAVE_GETAUXVAL || HAVE_ELF_AUX_INFO

#endif

unsigned av1_cpu_flags = 0U;
unsigned av1_cpu_flags_mask = ~0U;

COLD void av1_init_cpu(void) {
#if defined(__x86_64__) || defined(_M_X64) // GVG Player: for our SIMD (x86_*.c)
    unsigned a, b, c, d, flags = 0;
#ifdef _MSC_VER // (MSVC's intrinsics: the registers as an array, XCR0 by _xgetbv)
    int r[4];
#define __cpuid(leaf, a, b, c, d) (__cpuid(r, leaf), a = r[0], b = r[1], c = r[2], d = r[3])
#define __cpuid_count(leaf, sub, a, b, c, d) (__cpuidex(r, leaf, sub), a = r[0], b = r[1], c = r[2], d = r[3])
#endif
    __cpuid(0, a, b, c, d);
    const unsigned max_leaf = a;
    __cpuid(1, a, b, c, d);
    if (d & (1 << 26)) flags |= AV1_X86_CPU_FLAG_SSE2;
    if (c & (1 << 9)) flags |= AV1_X86_CPU_FLAG_SSSE3;
    if (c & (1 << 19)) flags |= AV1_X86_CPU_FLAG_SSE41;
    // AVX2 also needs the OS to save the YMM registers (OSXSAVE, XCR0 bits 1-2)
    if ((c & (1 << 27)) && (c & (1 << 28)) && max_leaf >= 7) {
#ifdef _MSC_VER
        unsigned xcr0 = (unsigned)_xgetbv(0);
#else
        unsigned xcr0, xcr0_hi;
        __asm__("xgetbv" : "=a"(xcr0), "=d"(xcr0_hi) : "c"(0));
#endif
        __cpuid_count(7, 0, a, b, c, d);
        if ((xcr0 & 6) == 6 && (b & (1 << 5))) flags |= AV1_X86_CPU_FLAG_AVX2;
    }
    av1_cpu_flags = flags;
#endif
#if HAVE_ASM && !__has_feature(memory_sanitizer)
// memory sanitizer is inherently incompatible with asm
#if ARCH_AARCH64 || ARCH_ARM
    av1_cpu_flags = av1_get_cpu_flags_arm();
#elif ARCH_LOONGARCH
    av1_cpu_flags = av1_get_cpu_flags_loongarch();
#elif ARCH_PPC64LE
    av1_cpu_flags = av1_get_cpu_flags_ppc();
#elif ARCH_RISCV
    av1_cpu_flags = av1_get_cpu_flags_riscv();
#elif ARCH_X86
    av1_cpu_flags = av1_get_cpu_flags_x86();
#endif
#endif
}

COLD void av1_set_cpu_flags_mask(const unsigned mask) {
    av1_cpu_flags_mask = mask;
}

COLD int av1_num_logical_processors(Av1Context *const c) {
#ifdef _WIN32
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
    GROUP_AFFINITY affinity;
    if (GetThreadGroupAffinity(GetCurrentThread(), &affinity)) {
        int num_processors = 1;
        while (affinity.Mask &= affinity.Mask - 1)
            num_processors++;
        return num_processors;
    }
#else
    SYSTEM_INFO system_info;
    GetNativeSystemInfo(&system_info);
    return system_info.dwNumberOfProcessors;
#endif
#elif HAVE_PTHREAD_GETAFFINITY_NP && defined(CPU_COUNT)
    cpu_set_t affinity;
    if (!pthread_getaffinity_np(pthread_self(), sizeof(affinity), &affinity))
        return CPU_COUNT(&affinity);
#elif defined(__APPLE__)
    int num_processors;
    size_t length = sizeof(num_processors);
    if (!sysctlbyname("hw.logicalcpu", &num_processors, &length, NULL, 0))
        return num_processors;
#elif defined(_SC_NPROCESSORS_ONLN)
    return (int)sysconf(_SC_NPROCESSORS_ONLN);
#endif
    if (c)
        av1_log(c, "Unable to detect thread count, defaulting to single-threaded mode\n");
    return 1;
}
