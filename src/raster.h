// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// raster.h - what the simpler picture decoders give back (netpbm, QOI, TGA, Radiance, DDS, PSD, OpenEXR): RGBA rows
// at 8 or 16 bits a sample, and what their colours are. High dynamic range pictures (Radiance's, OpenEXR's, DDS's and
// 32-bit Photoshop's floats) come as 16-bit PQ (SMPTE ST 2084, BT.709 primaries) with 1.0 as 203 cd/m2, BT.2408's reference white, so that
// the colour code shows their highlights on an HDR display and tone-maps them on an SDR one.
#pragma once
#include "rt.h"
#include "icc.h"

typedef struct RasterImage {
    uint32_t width, height;
    void *pixels;      // RGBA, straight alpha, top-down rows; uint8_t (depth 8) or uint16_t (depth 16) samples
    int depth;         // 8 or 16
    bool alpha;        // has alpha of its own
    bool cmyk;         // the four samples are CMYK ink (0 none; 8 bits only), alpha in alpha_plane
    uint8_t *alpha_plane; // CMYK's alpha (8 bits a pixel), NULL if none
    bool damaged;      // cut short or broken: what there is (the rest transparent black)
    ColourInfo colour; // what the colours are (an embedded profile points into the file's data)
    char what[64];     // the format and its kind, for the picture's information ("PPM (16-bit)", "TGA (RLE)"...)
} RasterImage;

// Whether a picture of that size is one to decode (at most 2^27 pixels, 65535 a side)
bool raster_fits(uint32_t width, uint32_t height);
// Pixels for a width x height picture at depth 8 or 16, zeroed (transparent black); false if it is too big.
bool raster_alloc(RasterImage *im, uint32_t width, uint32_t height, int depth);
void raster_free(RasterImage *im);

// The picture by whichever of these decoders takes it (SVG's too, but not in the thumbnail DLL: thumbs.c): 1 decoded (name:
// the decoder's), 0 none does, -1 the one that should refused it (why in err)
int raster_decode(const uint8_t *data, size_t size, RasterImage *out, const char **name, char *err, size_t errcap);

// A linear light value (1.0 the reference white) as 16-bit PQ, and the colour description that goes with it.
uint16_t raster_pq(float linear);
void raster_set_pq(RasterImage *im);

// Linear RGB in primaries c (red, green, blue and white as CIE x, y), or CIE XYZ under the equal-energy white (xyz:
// Radiance's XYZE, Y in lumens, 179 to the RGB unit), to BT.709's linear RGB, the white mapped to D65 (Bradford).
// False if the primaries don't make a colour space.
bool raster_to_709(const double c[8], bool xyz, double out[3][3]);
// Luminance's weights for linear RGB in primaries c: Y = R w[0] + G w[1] + B w[2] (BT.709's if c makes no space)
void raster_luma_weights(const double c[8], double w[3]);
