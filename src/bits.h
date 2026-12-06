// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// bits.h - MSB-first bit reader for H.26x syntax (u(n), ue(v), se(v)).
//
// Works on RBSP data: use bits_unescape() first to strip the emulation
// prevention bytes (00 00 03 -> 00 00) that NAL units carry. Reading past
// the end returns zeros and sets `overrun`, so parsers check it once at the
// end instead of after every field.
#pragma once
#include "rt.h"

typedef struct Bits {
    const uint8_t *data;
    size_t size; // bytes
    size_t pos;  // bits
    bool overrun;
} Bits;

static inline void bits_init(Bits *b, const uint8_t *data, size_t size)
{
    b->data = data;
    b->size = size;
    b->pos = 0;
    b->overrun = false;
}

static inline uint32_t bits_u1(Bits *b)
{
    if (b->pos >= b->size * 8) {
        b->overrun = true;
        return 0;
    }
    uint32_t v = (b->data[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
    b->pos++;
    return v;
}

static inline uint32_t bits_u(Bits *b, int n) // n <= 32
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v = (v << 1) | bits_u1(b);
    return v;
}

static inline void bits_skip(Bits *b, size_t n)
{
    b->pos += n;
    if (b->pos > b->size * 8) {
        b->pos = b->size * 8;
        b->overrun = true;
    }
}

// Exp-Golomb, unsigned. Values beyond 32 bits are treated as corrupt.
static inline uint32_t bits_ue(Bits *b)
{
    int zeros = 0;
    while (!bits_u1(b)) {
        if (++zeros > 31 || b->overrun) {
            b->overrun = true;
            return 0;
        }
    }
    return ((1u << zeros) - 1) + bits_u(b, zeros);
}

static inline int32_t bits_se(Bits *b)
{
    uint32_t k = bits_ue(b);
    return (k & 1) ? (int32_t)((k + 1) >> 1) : -(int32_t)(k >> 1);
}

// The next n bits (n <= 24) without consuming them; zeros past the end.
static inline uint32_t bits_peek(const Bits *b, int n)
{
    size_t byte = b->pos >> 3;
    uint32_t v = 0;
    if (byte + 4 <= b->size) {
        const uint8_t *p = b->data + byte;
        v = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    } else {
        for (int k = 0; k < 4; k++)
            v = v << 8 | (byte + (size_t)k < b->size ? b->data[byte + (size_t)k] : 0);
    }
    return (v << (b->pos & 7)) >> (32 - n);
}

static inline size_t bits_left(const Bits *b)
{
    return b->size * 8 - b->pos;
}

// Copy `size` bytes of a NAL unit into `out`, dropping emulation prevention
// bytes. Returns the RBSP size. `out` must hold `size` bytes.
static inline size_t bits_unescape(const uint8_t *src, size_t size, uint8_t *out)
{
    size_t n = 0;
    int zeros = 0;
    for (size_t i = 0; i < size; i++) {
        uint8_t c = src[i];
        if (zeros >= 2 && c == 3) {
            zeros = 0;
            continue;
        }
        zeros = c == 0 ? zeros + 1 : 0;
        out[n++] = c;
    }
    return n;
}
