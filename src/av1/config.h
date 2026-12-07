// SPDX-License-Identifier: BSD-2-Clause
// Part of the AV1 decoder ported from dav1d 1.5.4, under dav1d's licence: see NOTICE.
// config.h - build configuration of the AV1 decoder (src/av1, ported from
// dav1d 1.5.4): portable C only, no assembly, no C runtime. Every file of the
// port includes this first, so it also supplies what dav1d takes from the C
// library: assert, abs, error codes and the heap (through rt.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

#define ARCH_AARCH64 0
#define ARCH_ARM 0
#define ARCH_LOONGARCH 0
#define ARCH_LOONGARCH64 0
#define ARCH_PPC64LE 0
#define ARCH_RISCV 0
#define ARCH_X86 0
#define ARCH_X86_32 0
#define ARCH_X86_64 0
#define CONFIG_8BPC 1
#define CONFIG_16BPC 1
#define CONFIG_LOG 1
#define HAVE_ASM 0
#define TRIM_DSP_FUNCTIONS 0
#define ENDIANNESS_BIG 0

// dav1d leaves variables unset on paths that never read them; GCC can't
// always tell
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"

// C library stand-ins
#define NDEBUG 1
#define assert(x) ((void)0)
#define printf(...) ((void)0) // dav1d's debug traces, compiled out
#define abs(x) __builtin_abs(x)
#define llabs(x) __builtin_llabs(x)
#define abort() __builtin_trap() // only in impossible switch defaults
#ifndef EPERM // the POSIX error codes (dav1d's AV1_ERR() negates them because EPERM > 0)
#define EPERM 1
#define ENOENT 2
#define EAGAIN 11
#define ENOMEM 12
#define EINVAL 22
#define ERANGE 34
#endif
#ifndef ENOPROTOOPT
#define ENOPROTOOPT 92
#endif

// rt.c (declared here so that only the files which need Win32, thread.h and
// cpu.c, include rt.h and windows.h)
void *rt_alloc(size_t size); // zeroed
void *rt_realloc(void *p, size_t size);
void rt_free(void *p);
void rt_log(const char *fmt, ...) __attribute__((format(gnu_printf, 1, 2)));
int rt_vsnprintf(char *buf, size_t cap, const char *fmt, __builtin_va_list ap);
