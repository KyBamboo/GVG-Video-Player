// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// gainmap.h - gain-mapped HDR photos: an SDR picture and, beside it, a map of how much brighter each part of it is
// in an HDR rendition, for displays with room above SDR white to show it.
//
// Google's Ultra HDR Image Format (v1.1, https://developer.android.com/media/platform/hdr-image-format), whose
// metadata is Adobe's hdrgm XMP (http://ns.adobe.com/hdr-gain-map/1.0/): the primary JPEG (its XMP saying
// hdrgm:Version="1.0", with a GContainer directory of its items), the gain map JPEG after it, located by the
// directory's Item:Length and Item:Padding (or by the Multi-Picture Format APP2's entries), carrying in its own XMP
// GainMapMin and GainMapMax (log2 of the content boost the map's 0 and 1 stand for), Gamma, OffsetSDR and OffsetHDR
// (one value, or one per channel), HDRCapacityMin and HDRCapacityMax (log2 of the display boost from which the map
// starts to apply and at which it applies fully) and BaseRenditionIsHDR. Metadata the spec calls invalid (a
// required field missing, a value out of its range) means the gain map is ignored and the SDR picture shows.
//
// Not here: ISO 21496-1's binary metadata (JPEG APP2, and AVIF and HEIC 'tmap' items) and Apple's own HEIC gain
// maps: ISO 21496-1 isn't public, and Apple doesn't document the MakerNote its headroom is in.
#pragma once
#include "rt.h"

typedef struct GainMap {
    uint8_t *pixels;        // the map as decoded, RGBA (one channel: R = G = B), its colour profile ignored
    uint32_t width, height;
    int channels;           // 1 (the same for R, G and B) or 3
    float min[3], max[3];   // log2 content boost at map values 0 and 1
    float gamma[3];
    float offset_sdr[3], offset_hdr[3];
    float cap_min, cap_max; // log2 display boost
    bool base_is_hdr;
} GainMap;

// The JPEG's gain map: 1 found (decoded into gm), 0 none, -1 one there but to be ignored (why says why)
int gainmap_jpeg(const uint8_t *data, size_t size, GainMap *gm, char *why, size_t whycap);
void gainmap_free(GainMap *gm);

// How much of the map applies on a display whose HDR white is `headroom` times its SDR white (1: SDR): 0 none (the
// SDR picture), 1 all of it (the spec's weight factor)
float gainmap_weight(const GainMap *gm, float headroom);

// The spec's arithmetic, for each channel: the factor the map value v (0..255, as sampled) multiplies by, with
// weight w; the map's effect is then (sdr + offset_sdr) * factor - offset_hdr
float gainmap_factor(const GainMap *gm, int c, float v, float w);
