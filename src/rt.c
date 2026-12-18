// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// rt.c - CRT replacement. See rt.h.
#include "rt.h"

// ---------------------------------------------------------------------------
// Compiler support. GCC emits calls to these even with no CRT linked:
// memcpy/memset/memmove/memcmp for struct copies and zero-initialisation, and
// ___chkstk_ms to touch each page of a stack frame larger than 4 KiB.

// rep movsb/stosb are fast for large blocks but take tens of cycles to start,
// so smaller sizes move 16 bytes at a time (SSE2, part of x86-64), the last
// piece overlapping the one before. Every load of a piece comes before its
// store and the last piece is loaded first, so memmove can use this to copy
// forwards (dst below src) too.
#ifdef _MSC_VER
// Microsoft's compiler: the same routines with its intrinsics (it has no vector types or inline assembly of GCC's
// kind). #pragma function lets them be defined here although it knows them as intrinsics; _fltused is what it
// references wherever floating point is used; its stack probe, __chkstk, is in chkstk_msvc.asm.
#include <emmintrin.h>
#pragma function(memcpy, memset, memcmp, memmove)
int _fltused = 0x9875;
typedef uint64_t rt_u64u; // (x86-64 loads and stores these anywhere; MSVC assumes no strict aliasing)
typedef uint32_t rt_u32u;
typedef __m128i rt_v16u;
#define LOAD16(p) _mm_loadu_si128((const __m128i *)(p))
#define STORE16(p, v) _mm_storeu_si128((__m128i *)(p), (v))
#define SPLAT16(x) _mm_set1_epi64x((long long)(x))
#else
typedef uint64_t __attribute__((may_alias, aligned(1))) rt_u64u;
typedef uint32_t __attribute__((may_alias, aligned(1))) rt_u32u;
typedef long long __attribute__((vector_size(16), may_alias, aligned(1))) rt_v16u;
#define LOAD16(p) (*(const rt_v16u *)(p))
#define STORE16(p, v) (*(rt_v16u *)(p) = (v))
#define SPLAT16(x) ((rt_v16u){ (long long)(x), (long long)(x) })
#endif

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (n <= 16) {
        if (n >= 8) {
            uint64_t a = *(const rt_u64u *)s, b = *(const rt_u64u *)(s + n - 8);
            *(rt_u64u *)d = a;
            *(rt_u64u *)(d + n - 8) = b;
        } else if (n >= 4) {
            uint32_t a = *(const rt_u32u *)s, b = *(const rt_u32u *)(s + n - 4);
            *(rt_u32u *)d = a;
            *(rt_u32u *)(d + n - 4) = b;
        } else if (n) {
            unsigned char a = s[0], b = s[n >> 1], c = s[n - 1];
            d[0] = a;
            d[n >> 1] = b;
            d[n - 1] = c;
        }
        return dst;
    }
    if (n <= 32) {
        rt_v16u a = LOAD16(s), b = LOAD16(s + n - 16);
        STORE16(d, a);
        STORE16(d + n - 16, b);
        return dst;
    }
    if (n < 2048) {
        rt_v16u last = LOAD16(s + n - 16);
        for (size_t i = 0; i < n - 16; i += 16)
            STORE16(d + i, LOAD16(s + i));
        STORE16(d + n - 16, last);
        return dst;
    }
#ifdef _MSC_VER
    __movsb(d, s, n);
#else
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
#endif
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    if (n < 2048) {
        unsigned char *d = dst;
        uint64_t v8 = 0x0101010101010101ull * (unsigned char)c;
        if (n < 16) {
            if (n >= 8) {
                *(rt_u64u *)d = v8;
                *(rt_u64u *)(d + n - 8) = v8;
            } else if (n >= 4) {
                *(rt_u32u *)d = (uint32_t)v8;
                *(rt_u32u *)(d + n - 4) = (uint32_t)v8;
            } else if (n) {
                d[0] = d[n >> 1] = d[n - 1] = (unsigned char)c;
            }
            return dst;
        }
        rt_v16u v = SPLAT16(v8);
        for (size_t i = 0; i < n - 16; i += 16)
            STORE16(d + i, v);
        STORE16(d + n - 16, v);
        return dst;
    }
#ifdef _MSC_VER
    __stosb(dst, (unsigned char)c, n);
#else
    void *d = dst;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
#endif
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d <= s || d >= s + n)
        return memcpy(dst, src, n);
    // Overlapping with dst after src: copy backwards.
#ifdef _MSC_VER
    // (16 bytes at a time from the end: each piece is read before it's written, and what a piece writes is above
    // what the pieces below it read; the last few bytes through a buffer, by memcpy, never back into here)
    size_t i = n;
    while (i >= 16) {
        i -= 16;
        STORE16(d + i, LOAD16(s + i));
    }
    if (i) {
        unsigned char t[16];
        memcpy(t, s, i);
        memcpy(d, t, i);
    }
#else
    d += n - 1;
    s += n - 1;
    __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
#endif
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return x[i] - y[i];
    return 0;
}

// Same algorithm as libgcc: probe every 4 KiB page between the current stack
// pointer and the new frame so the guard page grows the stack in order.
// In: rax = frame size. Preserves all registers. (MSVC: chkstk_msvc.asm.)
#ifndef _MSC_VER
__asm__(
    ".text\n"
    ".globl ___chkstk_ms\n"
    "___chkstk_ms:\n"
    "    pushq %rcx\n"
    "    pushq %rax\n"
    "    cmpq  $0x1000, %rax\n"
    "    leaq  24(%rsp), %rcx\n"
    "    jb    2f\n"
    "1:  subq  $0x1000, %rcx\n"
    "    orq   $0, (%rcx)\n"
    "    subq  $0x1000, %rax\n"
    "    cmpq  $0x1000, %rax\n"
    "    ja    1b\n"
    "2:  subq  %rax, %rcx\n"
    "    orq   $0, (%rcx)\n"
    "    popq  %rax\n"
    "    popq  %rcx\n"
    "    ret\n");
#endif

// ---------------------------------------------------------------------------
// Heap

void *rt_alloc(size_t size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

void *rt_realloc(void *p, size_t size)
{
    if (!p)
        return rt_alloc(size);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, size ? size : 1);
}

void rt_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

wchar_t *rt_wcsdup(const wchar_t *s)
{
    size_t n = rt_wcslen(s) + 1;
    wchar_t *d = rt_alloc(n * sizeof(wchar_t));
    if (d)
        memcpy(d, s, n * sizeof(wchar_t));
    return d;
}

// ---------------------------------------------------------------------------
// Strings

size_t rt_strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return (size_t)(p - s);
}

size_t rt_wcslen(const wchar_t *s)
{
    const wchar_t *p = s;
    while (*p)
        p++;
    return (size_t)(p - s);
}

void rt_strcpy(char *dst, size_t cap, const char *src)
{
    if (!cap)
        return;
    size_t i = 0;
    for (; i + 1 < cap && src[i]; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

const wchar_t *rt_path_filename(const wchar_t *path)
{
    const wchar_t *name = path;
    for (const wchar_t *p = path; *p; p++)
        if (*p == L'\\' || *p == L'/' || *p == L':')
            name = p + 1;
    return name;
}

int rt_utf8_to_wide(const char *s, wchar_t *out, int cap)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    if (n <= 0 && cap > 0) {
        out[0] = 0;
        return 0;
    }
    return n - 1;
}

// ---------------------------------------------------------------------------
// Formatting

typedef struct Out {
    char *p;
    char *end; // one before the terminator slot
} Out;

static void out_char(Out *o, char c)
{
    if (o->p < o->end)
        *o->p++ = c;
}

static void out_padded(Out *o, const char *s, int len, int width, bool left, char pad)
{
    int fill = width > len ? width - len : 0;
    if (!left) {
        // Keep a leading minus sign in front of zero padding.
        if (pad == '0' && len > 0 && s[0] == '-') {
            out_char(o, '-');
            s++;
            len--;
        }
        while (fill-- > 0)
            out_char(o, pad);
    }
    for (int i = 0; i < len; i++)
        out_char(o, s[i]);
    if (left)
        while (fill-- > 0)
            out_char(o, ' ');
}

static int format_uint(char *tmp, uint64_t v, unsigned base, bool upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char rev[24];
    int n = 0;
    do {
        rev[n++] = digits[v % base];
        v /= base;
    } while (v);
    for (int i = 0; i < n; i++)
        tmp[i] = rev[n - 1 - i];
    return n;
}

static int format_double(char *tmp, double v, int prec)
{
    int n = 0;
    if (v != v)
        return (tmp[0] = 'n', tmp[1] = 'a', tmp[2] = 'n', 3);
    if (v < 0) {
        tmp[n++] = '-';
        v = -v;
    }
    if (prec > 9)
        prec = 9;
    uint64_t scale = 1;
    for (int i = 0; i < prec; i++)
        scale *= 10;
    if (v > 1.8e19 / (double)scale)
        return n + (tmp[n] = 'b', tmp[n + 1] = 'i', tmp[n + 2] = 'g', 3);
    uint64_t fixed = (uint64_t)(v * (double)scale + 0.5);
    n += format_uint(tmp + n, fixed / scale, 10, false);
    if (prec > 0) {
        tmp[n++] = '.';
        uint64_t frac = fixed % scale;
        for (int i = prec - 1; i >= 0; i--) {
            tmp[n + i] = (char)('0' + frac % 10);
            frac /= 10;
        }
        n += prec;
    }
    return n;
}

int rt_vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap)
{
    if (!cap)
        return 0;
    Out o = { buf, buf + cap - 1 };

    while (*fmt) {
        char c = *fmt++;
        if (c != '%') {
            out_char(&o, c);
            continue;
        }

        bool left = false;
        char pad = ' ';
        for (;; fmt++) {
            if (*fmt == '-')
                left = true;
            else if (*fmt == '0')
                pad = '0';
            else
                break;
        }
        int width = 0, prec = -1;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        }
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
            }
        }
        int size = 0; // 0 int, 1 long, 2 long long, 3 size_t
        if (*fmt == 'l') {
            fmt++;
            size = 1;
            if (*fmt == 'l') {
                fmt++;
                size = 2;
            }
        } else if (*fmt == 'z') {
            fmt++;
            size = 3;
        } else if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h')
                fmt++;
        }
        if (left)
            pad = ' ';

        char tmp[64];
        int len = 0;
        char conv = *fmt ? *fmt++ : 0;
        switch (conv) {
        case 'd':
        case 'i': {
            int64_t v = size == 2 ? va_arg(ap, long long)
                      : size == 3 ? (int64_t)va_arg(ap, ptrdiff_t)
                      : size == 1 ? va_arg(ap, long)
                                  : va_arg(ap, int);
            uint64_t u = (uint64_t)v;
            if (v < 0) {
                tmp[len++] = '-';
                u = 0 - u;
            }
            len += format_uint(tmp + len, u, 10, false);
            out_padded(&o, tmp, len, width, left, pad);
        } break;
        case 'u':
        case 'x':
        case 'X': {
            uint64_t v = size == 2 ? va_arg(ap, unsigned long long)
                       : size == 3 ? (uint64_t)va_arg(ap, size_t)
                       : size == 1 ? va_arg(ap, unsigned long)
                                   : va_arg(ap, unsigned int);
            len = format_uint(tmp, v, conv == 'u' ? 10 : 16, conv == 'X');
            out_padded(&o, tmp, len, width, left, pad);
        } break;
        case 'p': {
            tmp[0] = '0';
            tmp[1] = 'x';
            len = 2 + format_uint(tmp + 2, (uintptr_t)va_arg(ap, void *), 16, false);
            out_padded(&o, tmp, len, width, left, pad);
        } break;
        case 'c':
            tmp[0] = (char)va_arg(ap, int);
            out_padded(&o, tmp, 1, width, left, ' ');
            break;
        case 'f':
            len = format_double(tmp, va_arg(ap, double), prec < 0 ? 6 : prec);
            out_padded(&o, tmp, len, width, left, pad);
            break;
        case 's':
            if (size == 1) {
                const wchar_t *w = va_arg(ap, const wchar_t *);
                if (!w)
                    w = L"(null)";
                int avail = (int)(o.end - o.p);
                int wlen = prec >= 0 ? 0 : (int)rt_wcslen(w);
                while (wlen < prec && w[wlen]) // (it needn't end: no more than `prec` of it is looked at)
                    wlen++;
                if (avail > 0 && wlen > 0) {
                    int n = WideCharToMultiByte(CP_UTF8, 0, w, wlen, o.p, avail, NULL, NULL);
                    if (n > 0)
                        o.p += n;
                }
            } else {
                const char *s = va_arg(ap, const char *);
                if (!s)
                    s = "(null)";
                int slen = prec >= 0 ? 0 : (int)rt_strlen(s);
                while (slen < prec && s[slen])
                    slen++;
                out_padded(&o, s, slen, width, left, ' ');
            }
            break;
        case '%':
            out_char(&o, '%');
            break;
        default:
            out_char(&o, '%');
            if (conv)
                out_char(&o, conv);
            break;
        }
    }
    *o.p = 0;
    return (int)(o.p - buf);
}

int rt_snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = rt_vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

static int64_t start_time;

void rt_init(void)
{
    start_time = rt_now_hns();
}

void rt_log(const char *fmt, ...)
{
    char buf[2048];
    int64_t ms = (rt_now_hns() - start_time) / HNS_PER_MS;
    int n = rt_snprintf(buf, sizeof(buf), "[%5d.%03d] ", (int)(ms / 1000), (int)(ms % 1000));
    va_list ap;
    va_start(ap, fmt);
    n += rt_vsnprintf(buf + n, sizeof(buf) - 2 - (size_t)n, fmt, ap);
    va_end(ap);
    buf[n++] = '\n';
    buf[n] = 0;
    OutputDebugStringA(buf);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(err, buf, (DWORD)n, &written, NULL);
    }
}

// ---------------------------------------------------------------------------
// Time

int64_t rt_muldiv64(int64_t value, int64_t num, int64_t den)
{
    // Split to keep value * num inside 64 bits for any realistic media time.
    int64_t q = value / den, r = value % den;
    return q * num + r * num / den;
}

int64_t rt_now_hns(void)
{
    static LARGE_INTEGER freq;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return rt_muldiv64(c.QuadPart, HNS_PER_SEC, freq.QuadPart);
}

void rt_format_time(char *buf, size_t cap, int64_t hns, bool force_hours)
{
    if (hns < 0)
        hns = 0;
    int64_t s = hns / HNS_PER_SEC;
    int h = (int)(s / 3600), m = (int)(s / 60 % 60), sec = (int)(s % 60);
    if (h || force_hours)
        rt_snprintf(buf, cap, "%d:%02d:%02d", h, m, sec);
    else
        rt_snprintf(buf, cap, "%d:%02d", m, sec);
}

// ---------------------------------------------------------------------------
// Math

#include <emmintrin.h> // SSE2 intrinsics (no library)

double rt_sqrt(double x)
{
    return _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(x)));
}

// Taylor series on |r| <= pi/4: the first omitted terms are below 1e-16.
static double sin_kernel(double r)
{
    double r2 = r * r;
    return r * (1 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880
               + r2 * (-1.0 / 39916800 + r2 * (1.0 / 6227020800.0 + r2 * (-1.0 / 1307674368000.0))))))));
}

static double cos_kernel(double r)
{
    double r2 = r * r;
    return 1 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320 + r2 * (-1.0 / 3628800
               + r2 * (1.0 / 479001600 + r2 * (-1.0 / 87178291200.0 + r2 * (1.0 / 20922789888000.0))))))));
}

// sin(x + quadrant * pi/2), reducing x to the nearest multiple of pi/2.
static double sin_quadrant(double x, int quadrant)
{
    static const double pio2_hi = 1.5707963267948966, pio2_lo = 6.123233995736766e-17;
    double q = x * (2 / RT_PI);
    int64_t k = (int64_t)(q < 0 ? q - 0.5 : q + 0.5);
    double r = (x - (double)k * pio2_hi) - (double)k * pio2_lo;
    switch ((k + quadrant) & 3) {
    case 0: return sin_kernel(r);
    case 1: return cos_kernel(r);
    case 2: return -sin_kernel(r);
    default: return -cos_kernel(r);
    }
}

double rt_sin(double x)
{
    return sin_quadrant(x, 0);
}

double rt_cos(double x)
{
    return sin_quadrant(x, 1);
}

// Newton's method from above: the iterates fall monotonically to the root.
double rt_cbrt(double x)
{
    if (x <= 0)
        return 0;
    double y = x < 1 ? 1 : x;
    for (int i = 0; i < 100; i++) {
        double next = (2 * y + x / (y * y)) / 3;
        if (next >= y)
            break;
        y = next;
    }
    return y;
}

// atan(x): the angle halved twice (atan x = 2 atan(x / (1 + sqrt(1 + x^2))))
// brings the argument below 0.2, where the series converges fast.
double rt_atan(double x)
{
    if (x < 0)
        return -rt_atan(-x);
    if (x > 1)
        return RT_PI / 2 - rt_atan(1 / x);
    for (int i = 0; i < 2; i++)
        x = x / (1 + rt_sqrt(1 + x * x));
    double x2 = x * x, term = x, sum = 0;
    for (int k = 1; k < 40; k += 2) {
        sum += term / k;
        term = -term * x2;
    }
    return 4 * sum;
}

double rt_atan2(double y, double x)
{
    if (x == 0)
        return y > 0 ? RT_PI / 2 : y < 0 ? -RT_PI / 2 : 0;
    double a = rt_atan(y / x);
    return x > 0 ? a : y < 0 ? a - RT_PI : a + RT_PI;
}

double rt_asin(double x)
{
    x = RT_CLAMP(x, -1.0, 1.0);
    return rt_atan2(x, rt_sqrt((1 - x) * (1 + x)));
}

double rt_acos(double x)
{
    x = RT_CLAMP(x, -1.0, 1.0);
    return rt_atan2(rt_sqrt((1 - x) * (1 + x)), x);
}

// 2^x: the integer part by exponent, the fraction by the series of e^(f ln 2).
double rt_exp2(double x)
{
    if (x > 1023)
        return rt_ldexp(1, 1023) * 2;
    if (x < -1074)
        return 0;
    int n = (int)x;
    if (n > x)
        n--;
    double f = (x - n) * 0.69314718055994530942, term = 1, sum = 1;
    for (int k = 1; k < 24; k++) {
        term *= f / k;
        sum += term;
    }
    return rt_ldexp(sum, n);
}

// log2(x), x > 0: the exponent from the bits, the mantissa m in [1, 2) by
// ln m = 2 atanh((m - 1) / (m + 1)), whose series falls by 1/9 a term.
double rt_log2(double x)
{
    if (x <= 0)
        return -1e300;
    union {
        double d;
        uint64_t u;
    } p;
    p.d = x;
    int e = (int)((p.u >> 52) & 0x7ff);
    if (!e) { // subnormal: scale into the normal range first
        p.d = x * 0x1p64;
        e = (int)((p.u >> 52) & 0x7ff) - 64;
    }
    e -= 1023;
    p.u = (p.u & ~(0x7ffull << 52)) | (1023ull << 52);
    double t = (p.d - 1) / (p.d + 1), t2 = t * t, term = t, sum = 0;
    for (int k = 1; k < 40; k += 2) {
        sum += term / k;
        term *= t2;
    }
    return e + 2 * sum * 1.44269504088896340736;
}

double rt_pow(double x, double y)
{
    return x > 0 ? rt_exp2(y * rt_log2(x)) : 0;
}

double rt_ldexp(double x, int e)
{
    while (e > 1000) {
        x *= 0x1p1000;
        e -= 1000;
    }
    while (e < -1000) {
        x *= 0x1p-1000;
        e += 1000;
    }
    union {
        double d;
        uint64_t u;
    } p;
    p.u = (uint64_t)(1023 + e) << 52;
    return x * p.d;
}
