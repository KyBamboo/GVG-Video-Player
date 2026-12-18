// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// rt.h - the tiny runtime that replaces the C runtime.
//
// GVG Player links no CRT (no msvcrt, no ucrt, no libgcc). Everything the
// compiler or our code would normally pull from the CRT lives here instead:
// memory functions, heap allocation, string formatting, logging and the
// stack-probe helper. Only Win32 system DLLs are imported.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h> // prototypes only; the definitions are in rt.c

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))
// These evaluate their arguments more than once: pass plain values.
#define RT_MIN(a, b) ((a) < (b) ? (a) : (b))
#define RT_MAX(a, b) ((a) > (b) ? (a) : (b))
#define RT_CLAMP(x, lo, hi) RT_MIN(RT_MAX((x), (lo)), (hi))
#define RT_COUNTOF(a) (sizeof(a) / sizeof((a)[0]))

#define SAFE_RELEASE(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

// All media timestamps are in 100 ns units, the Media Foundation convention.
#define HNS_PER_SEC 10000000LL
#define HNS_PER_MS 10000LL

// Heap. rt_alloc returns zeroed memory.
void *rt_alloc(size_t size);
void *rt_realloc(void *p, size_t size);
void rt_free(void *p);
wchar_t *rt_wcsdup(const wchar_t *s);

// Strings.
size_t rt_strlen(const char *s);
size_t rt_wcslen(const wchar_t *s);
void rt_strcpy(char *dst, size_t cap, const char *src);
const wchar_t *rt_path_filename(const wchar_t *path);

// printf-style formatting into a UTF-8 buffer. Always NUL-terminates and
// returns the number of bytes written. Supports %d %i %u %x %X %c %s %ls %p
// %f %% with the l/ll/z modifiers, width, precision, '-' and '0' flags.
// %ls takes a wide string and writes it as UTF-8.
int rt_vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
int rt_snprintf(char *buf, size_t cap, const char *fmt, ...) __attribute__((format(gnu_printf, 3, 4)));
int rt_utf8_to_wide(const char *s, wchar_t *out, int cap);

// Call first thing in the entry point; log timestamps are relative to it.
void rt_init(void);

// Log a line to the debugger and to stderr (when it is redirected).
void rt_log(const char *fmt, ...) __attribute__((format(gnu_printf, 1, 2)));

// Monotonic clock (QueryPerformanceCounter) in 100 ns units.
int64_t rt_now_hns(void);

// Scale a 64-bit value by num/den without overflowing the intermediate.
int64_t rt_muldiv64(int64_t value, int64_t num, int64_t den);

// Math without <math.h>, in double precision (for building tables).
#define RT_PI 3.14159265358979323846
double rt_sqrt(double x);
double rt_sin(double x);
double rt_cos(double x);
double rt_ldexp(double x, int e); // x * 2^e
double rt_cbrt(double x);          // cube root, 0 for x <= 0
double rt_exp2(double x);
double rt_log2(double x);           // x > 0
double rt_pow(double x, double y);  // x > 0 (0 otherwise)
double rt_atan(double x);
double rt_atan2(double y, double x); // -pi..pi; 0 for (0, 0)
double rt_asin(double x);            // (x clamped to -1..1)
double rt_acos(double x);

// Format a time in 100 ns units as "m:ss" or "h:mm:ss".
void rt_format_time(char *buf, size_t cap, int64_t hns, bool force_hours);
