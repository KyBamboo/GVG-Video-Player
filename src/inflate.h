// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// inflate.h - DEFLATE (RFC 1951) in a zlib wrapper (RFC 1950) or bare: what Matroska's zlib-compressed tracks hold.
#pragma once
#include "rt.h"

// Data inflated into *out (grown with rt_realloc; *cap its size, kept between calls), its length in *len, at most
// max bytes. zlib: a zlib header (and Adler-32 after; not checked) around the data, else bare DEFLATE. False if
// it's damaged or longer than max (*len then what came out before the damage, as far as that can be told).
bool inflate_data(const uint8_t *in, size_t n, bool zlib, uint8_t **out, size_t *cap, size_t *len, size_t max);
