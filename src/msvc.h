// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// msvc.h - what GCC gives GVG Player that Microsoft's C compiler spells otherwise. Force-included (/FI) by the
// Visual Studio projects (msvc\gvg.props); GCC never sees it.
//
// GCC's attributes carry nothing the program needs under MSVC (alignment is C11's _Alignas in the code itself;
// always_inline, target, format, unused, noinline, may_alias and the like are hints or checks), so they go.
// The builtins become MSVC's intrinsics. GCC's vector types and inline assembly have no MSVC spelling: the few
// places with them say so where they are (rt.c, av1\x86_itx.c, av1\cpu.c, vp9_block.c).
#pragma once
#ifdef _MSC_VER

#include <intrin.h>

// x86-64 always has SSE2, and the SIMD paths are chosen by GCC's name for it (MSVC defines no such macro)
#if defined(_M_X64) && !defined(__SSE2__)
#define __SSE2__ 1
#endif

#define __attribute__(x)

static __forceinline int msvc_clz(unsigned x)
{
    unsigned long i;
    _BitScanReverse(&i, x);
    return 31 - (int)i;
}

static __forceinline int msvc_ctz(unsigned x)
{
    unsigned long i;
    _BitScanForward(&i, x);
    return (int)i;
}

static __forceinline int msvc_clzll(unsigned long long x)
{
    unsigned long i;
    _BitScanReverse64(&i, x);
    return 63 - (int)i;
}

static __forceinline int msvc_ctzll(unsigned long long x)
{
    unsigned long i;
    _BitScanForward64(&i, x);
    return (int)i;
}

static __forceinline int msvc_abs(int x) { return x < 0 ? -x : x; }
static __forceinline long long msvc_llabs(long long x) { return x < 0 ? -x : x; }

#define __builtin_clz msvc_clz
#define __builtin_ctz msvc_ctz
#define __builtin_clzll msvc_clzll
#define __builtin_ctzll msvc_ctzll
#define __builtin_popcount __popcnt
#define __builtin_bswap16 _byteswap_ushort
#define __builtin_bswap32 _byteswap_ulong
#define __builtin_bswap64 _byteswap_uint64
#define __builtin_abs msvc_abs
#define __builtin_llabs msvc_llabs
#define __builtin_expect(x, y) (x)
#define __builtin_unreachable() __assume(0)
#define __builtin_trap() __fastfail(7)
#define __builtin_ia32_rdtsc __rdtsc
#define __builtin_va_list va_list

// GCC's atomic builtins as the code uses them: acquire loads and release stores of 32-bit progress counters. On
// x86-64 an aligned 32-bit access is atomic and the hardware keeps loads and stores in order; what's left is the
// compiler's ordering, which volatile accesses (MSVC's /volatile:ms, its x86-64 default) and the barrier give.
#define __ATOMIC_RELAXED 0
#define __ATOMIC_ACQUIRE 2
#define __ATOMIC_RELEASE 3
#define __ATOMIC_SEQ_CST 5

static __forceinline long msvc_load_acquire(const volatile long *p)
{
    long v = *p;
    _ReadWriteBarrier();
    return v;
}

static __forceinline void msvc_store_release(volatile long *p, long v)
{
    _ReadWriteBarrier();
    *p = v;
}

#define __atomic_load_n(p, order) msvc_load_acquire((const volatile long *)(p))
#define __atomic_store_n(p, v, order) msvc_store_release((volatile long *)(p), (long)(v))

#endif
