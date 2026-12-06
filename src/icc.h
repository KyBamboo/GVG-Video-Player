// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// icc.h - colour management for pictures: their colours as the display shows them.
//
// A picture says what its colours are with an ICC profile (ICC.1:2022, and version 2 profiles), with ITU-T H.273's
// colour primaries and transfer characteristics (PNG's cICP, HEIF's colr nclx, a bitstream's own description),
// as sRGB, or with a gamma and chromaticities (PNG's gAMA and cHRM, BMP's calibrated colour space). Its pixels are
// taken to the PCS (D50 XYZ) and from there to the display's colour space: the display's profile where it is a
// matrix/TRC RGB one, else sRGB; where Windows manages colour itself (HDR or Auto Color Management on), scRGB,
// unclipped (wide colour: colour_convert_wide).
// Profiles: RGB matrix/TRC, grey TRC, and LUT-based ones (lut8, lut16, lutAtoB, with Lab or XYZ PCS) for RGB,
// grey and CMYK, through their perceptual A2B0. PQ and HLG pictures (HDR) are tone-mapped onto the display's range.
#pragma once
#include "rt.h"

typedef struct ColourInfo {
    const uint8_t *icc;     // an embedded ICC profile (not owned)
    size_t icc_size;
    int cicp_primaries;     // H.273's ColourPrimaries, 0 if not given (2: unspecified)
    int cicp_transfer;      // TransferCharacteristics, 0 if not given
    bool srgb;              // said to be sRGB (PNG's sRGB, BMP's LCS_sRGB)
    double gamma;           // PNG's gAMA (the encoding exponent: 1/2.2 is 0.45455), 0 if not given
    bool chrm;              // chromaticities given (PNG's cHRM, BMP's calibrated endpoints)
    double white[2], red[2], green[2], blue[2];
    double gamma_rgb[3];    // BMP's calibrated gammas (decoding exponents), 0 if not given
    const struct GainMap *gain; // an HDR gain map (gainmap.h; not owned): applied as much as the display's
                                // headroom calls for (none on an SDR display), in the picture's own linear light
} ColourInfo;

// The display's profile (an ICC profile's bytes, copied), or NULL for sRGB. False (and sRGB used) if it isn't one
// that can be used (a matrix/TRC RGB display profile), with why.
bool colour_set_display(const uint8_t *icc, size_t n, char *why, size_t whycap);
// The display's colour space for the monitor the window is on: its profile from Windows, sRGB where it has none,
// and wide colour (scRGB) where Windows manages colour itself (advanced colour: HDR or Auto Color Management). Logs
// what it chose; true if that changed.
bool colour_use_window_display(HWND hwnd);
bool colour_display_is_srgb(void);

// Wide colour: whether pictures go to the display as scRGB (colour_convert_wide), with SDR white's scRGB value
// (Windows' SDR white level: 1.0 is 80 cd/m2) and the headroom (the brightest the display shows, in SDR whites; 1
// unless it's in HDR)
bool colour_display_wide(float *sdr_white, float *headroom);
// For tests: as if the display were an advanced-colour one (sdr_white > 0; HDR if headroom > 1), or not (0)
void colour_force_wide(float sdr_white, float headroom);
// Whether the renderer can show wide colour (it can't: pictures go as for an sRGB display)
void colour_allow_wide(bool allow);

// Video: the matrix taking linear light in H.273 colour primaries `code` to BT.709's (sRGB's, scRGB's); false where
// they're BT.709's or as good as (601's and 240's, which video has always been shown as)
bool colour_primaries_to_709(int code, float out[3][3]);

// Half floats (IEEE 754 binary16, rounded to nearest even; beyond its range, its largest)
uint16_t colour_half(float f);
float colour_from_half(uint16_t h);

// The picture's pixels as the display shows them: w x h of RGBA (depth 8 or 16, straight alpha; with cmyk, C, M,
// Y, K bytes, 0 no ink) into out (RGBA of 8 bits, the alpha kept). Returns 1 if it converted them, 0 if they needed
// nothing (out then has them as they are: 16 bits rounded to 8, CMYK taken naively to RGB), -1 if the description
// couldn't be used (as 0, with why).
int colour_convert(const ColourInfo *ci, const void *pixels, int depth, bool cmyk, uint32_t w, uint32_t h,
                   uint8_t *out, char *why, size_t whycap);
// The same for wide colour: into out, RGBA of half floats, light in BT.709's primaries (scRGB's) with 1.0 SDR white,
// unclipped (outside 0..1 where the colour is outside sRGB; HDR light tone-mapped onto the headroom), with sRGB's
// curve on it extended (mirrored below 0, carried on above 1), straight alpha. Returns 1 if it converted them, 0 if
// they're sRGB (or say nothing), -1 if the description couldn't be used: out is then untouched (and 8 bits do).
int colour_convert_wide(const ColourInfo *ci, const void *pixels, int depth, bool cmyk, uint32_t w, uint32_t h,
                        uint16_t *out, char *why, size_t whycap);

// A profile's description ('desc': textDescriptionType or multiLocalizedUnicodeType), "?" if none
void icc_description(const uint8_t *icc, size_t n, char *out, size_t cap);

// For tests (gvg --icc): a profile's PCS values (D50 XYZ, the PCS white's Y 1) for count inputs of its channels
// (0..1 each), and the display's (sRGB's, 0..1, before quantizing). False if the profile can't be used.
bool icc_eval(const uint8_t *icc, size_t n, const float *in, int count, float *xyz, float *rgb, int *channels);
