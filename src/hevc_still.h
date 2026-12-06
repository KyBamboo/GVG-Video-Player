// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// hevc_still.h - HEVC pictures on their own (a HEIF image item: an IRAP picture's NAL units, the parameter sets in its
// hvcC), decoded by the software decoder (hevc_sw.c). Several at once (a grid's tiles) decode on several threads.
#pragma once
#include "hevc_sw.h"

typedef struct HevcStill {
    HevcSwFrame *frame; // planes, bit depths, chroma format (hevc_sw.h)
    uint8_t colour_primaries, transfer, matrix_coeffs; // the SPS's VUI (2: unspecified)
    bool full_range;
    uint32_t crop_left, crop_right, crop_top, crop_bottom; // the conformance window, in luma samples
    bool ok;
} HevcStill;

// Decodes count pictures, each its hvcC (hvcc[i], hvcc_size[i]) and its data (length-prefixed NAL units); out[i]
// each. False if none decoded (err says why); a picture that failed has ok false.
bool hevc_still_decode(int count, const uint8_t *const *hvcc, const size_t *hvcc_size, const uint8_t *const *data,
                       const size_t *size, HevcStill *out, char *err, size_t errcap);
void hevc_still_free(HevcStill *s);

// The colour an hvcC's first SPS describes (its VUI's matrix_coefficients, range, colour primaries and transfer
// characteristics; 2 where unspecified)
bool hevc_config_colour(const uint8_t *hvcc, size_t n, int *matrix, bool *full_range, int *primaries, int *transfer);
