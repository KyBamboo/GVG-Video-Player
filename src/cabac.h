// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// cabac.h - the CABAC arithmetic decoder shared by the H.264 (9.3.3.2) and
// HEVC (9.3.4.3) software decoders; both standards use the same engine,
// probability states and tables.
//
// `value` keeps 7 extra fraction bits below the 9-bit codIOffset;
// bits_needed counts up to the next byte load. The standard's bitstream
// position is therefore p * 8 + bits_needed + 1 bits, which rounds up to p
// bytes: where PCM samples or the next substream start after a terminating bin.
#pragma once
#include "rt.h"

typedef struct CtxModel {
    uint8_t state, mps;
} CtxModel;

typedef struct Cabac {
    const uint8_t *p, *end;
    uint32_t range, value;
    int bits_needed;
} Cabac;

// rangeTabLps, transIdxLps (H.264 Tables 9-44/9-45, HEVC Tables 9-52/9-53).
static const uint8_t cabac_lps_table[64][4] = {
    { 128, 176, 208, 240 }, { 128, 167, 197, 227 }, { 128, 158, 187, 216 }, { 123, 150, 178, 205 },
    { 116, 142, 169, 195 }, { 111, 135, 160, 185 }, { 105, 128, 152, 175 }, { 100, 122, 144, 166 },
    { 95, 116, 137, 158 },  { 90, 110, 130, 150 },  { 85, 104, 123, 142 },  { 81, 99, 117, 135 },
    { 77, 94, 111, 128 },   { 73, 89, 105, 122 },   { 69, 85, 100, 116 },   { 66, 80, 95, 110 },
    { 62, 76, 90, 104 },    { 59, 72, 86, 99 },     { 56, 69, 81, 94 },     { 53, 65, 77, 89 },
    { 51, 62, 73, 85 },     { 48, 59, 69, 80 },     { 46, 56, 66, 76 },     { 43, 53, 63, 72 },
    { 41, 50, 59, 69 },     { 39, 48, 56, 65 },     { 37, 45, 54, 62 },     { 35, 43, 51, 59 },
    { 33, 41, 48, 56 },     { 32, 39, 46, 53 },     { 30, 37, 43, 50 },     { 29, 35, 41, 48 },
    { 27, 33, 39, 45 },     { 26, 31, 37, 43 },     { 24, 30, 35, 41 },     { 23, 28, 33, 39 },
    { 22, 27, 32, 37 },     { 21, 26, 30, 35 },     { 20, 24, 29, 33 },     { 19, 23, 27, 31 },
    { 18, 22, 26, 30 },     { 17, 21, 25, 28 },     { 16, 20, 23, 27 },     { 15, 19, 22, 25 },
    { 14, 18, 21, 24 },     { 14, 17, 20, 23 },     { 13, 16, 19, 22 },     { 12, 15, 18, 21 },
    { 12, 14, 17, 20 },     { 11, 14, 16, 19 },     { 11, 13, 15, 18 },     { 10, 12, 15, 17 },
    { 10, 12, 14, 16 },     { 9, 11, 13, 15 },      { 9, 11, 12, 14 },      { 8, 10, 12, 14 },
    { 8, 9, 11, 13 },       { 7, 9, 11, 12 },       { 7, 9, 10, 12 },       { 7, 8, 10, 11 },
    { 6, 8, 9, 11 },        { 6, 7, 9, 10 },        { 6, 7, 8, 9 },         { 2, 2, 2, 2 },
};

static const uint8_t cabac_trans_lps[64] = {
    0,  0,  1,  2,  2,  4,  4,  5,  6,  7,  8,  9,  9,  11, 11, 12, 13, 13, 15, 15, 16, 16,
    18, 18, 19, 19, 21, 21, 22, 22, 23, 24, 24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30,
    31, 32, 32, 33, 33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

static const uint8_t cabac_renorm_table[32] = {
    6, 5, 4, 4, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};

static inline void cabac_start(Cabac *c, const uint8_t *p, const uint8_t *end)
{
    c->p = p;
    c->end = end;
    c->range = 510;
    c->bits_needed = 8;
    c->value = 0;
    if (c->p < c->end) {
        c->value = (uint32_t)*c->p++ << 8;
        c->bits_needed -= 8;
        if (c->p < c->end) {
            c->value |= *c->p++;
            c->bits_needed -= 8;
        }
    }
}

// Context variable initialisation from (m, n) and the slice QP.
static inline void cabac_init_context(CtxModel *m, int mm, int nn, int qp)
{
    int pre = RT_CLAMP(((mm * RT_CLAMP(qp, 0, 51)) >> 4) + nn, 1, 126);
    m->mps = pre > 63;
    m->state = (uint8_t)(pre > 63 ? pre - 64 : 63 - pre);
}

static inline __attribute__((always_inline)) int cabac_bin(Cabac *c, CtxModel *m)
{
    uint32_t lps = cabac_lps_table[m->state][(c->range >> 6) - 4];
    c->range -= lps;
    uint32_t scaled = c->range << 7;
    int bin;
    if (c->value < scaled) { // most probable symbol
        bin = m->mps;
        if (m->state < 62)
            m->state++;
        if (scaled < (256 << 7)) {
            c->range = scaled >> 6;
            c->value <<= 1;
            if (++c->bits_needed == 0) {
                c->bits_needed = -8;
                if (c->p < c->end)
                    c->value |= *c->p++;
            }
        }
    } else { // least probable symbol
        int shift = cabac_renorm_table[lps >> 3];
        c->value = (c->value - scaled) << shift;
        c->range = lps << shift;
        bin = !m->mps;
        if (m->state == 0)
            m->mps = (uint8_t)!m->mps;
        m->state = cabac_trans_lps[m->state];
        c->bits_needed += shift;
        if (c->bits_needed >= 0) {
            if (c->p < c->end)
                c->value |= (uint32_t)*c->p++ << c->bits_needed;
            c->bits_needed -= 8;
        }
    }
    return bin;
}

static inline __attribute__((always_inline)) int cabac_bypass(Cabac *c)
{
    c->value <<= 1;
    if (++c->bits_needed >= 0) {
        c->bits_needed = -8;
        if (c->p < c->end)
            c->value |= *c->p++;
    }
    uint32_t scaled = c->range << 7;
    if (c->value >= scaled) {
        c->value -= scaled;
        return 1;
    }
    return 0;
}

// A bin decoded before termination (end_of_slice_flag, I_PCM, pcm_flag...).
// After a 1, the next data starts byte-aligned at c->p.
static inline int cabac_terminate(Cabac *c)
{
    c->range -= 2;
    uint32_t scaled = c->range << 7;
    if (c->value >= scaled)
        return 1;
    if (scaled < (256 << 7)) {
        c->range = scaled >> 6;
        c->value <<= 1;
        if (++c->bits_needed == 0) {
            c->bits_needed = -8;
            if (c->p < c->end)
                c->value |= *c->p++;
        }
    }
    return 0;
}
