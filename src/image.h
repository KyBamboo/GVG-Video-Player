// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// image.h - pictures for the screen: decoding with our own decoders (PNG, JPEG,
// GIF, WebP, HEIF, TIFF...) or the Windows Imaging Component, and a few small effects.
#pragma once
#include "rt.h"
#include "icc.h"

typedef struct Image {
    uint32_t width, height;
    uint32_t *pixels; // premultiplied BGRA, top-down rows; or
    uint16_t *wide;   // wide colour (colour_display_wide): premultiplied RGBA of half floats, colour_convert_wide's
    uint32_t full_width, full_height; // the picture's own size, before any scaling down
    int orientation;                  // Exif's (1-8; 0 or 1 as stored): image_decode reports it, image_load_file applies it
    int page, pages;                  // image_load_file: a picture with pages (TIFF): which this is (0 the first), how
                                      // many (set even when the page won't decode; 0 or 1: one)
} Image;

// Decodes an encoded picture, scaled down to fit max_dim x max_dim.
bool image_decode(const uint8_t *data, size_t size, uint32_t max_dim, Image *out);
void image_free(Image *im);
// A wide colour picture's pixels as 8-bit ones (sRGB, clipped), for a renderer that can't show it so
bool image_wide_to_pixels(Image *im);

// An animated picture's frames (GIF, WebP, APNG, HEIF image sequences), for the picture viewer
typedef struct ImageAnim {
    struct Gif *gif; // (one of these)
    struct WebP *webp;
    struct PngAnim *png;
    struct HeifSeq *seq;
    uint8_t *data; // the file, which the decoder reads from
    int frames;
    int first_delay; // ms the first frame shows
    int limit;       // frames it shows in all (0: forever), coming to rest on the last of them
    int shown;       // frames shown so far
    bool done;       // played as many times as it says
    ColourInfo colour; // what its frames' colours are (taken to the display's)
    uint8_t *icc;      // a profile of its own (an APNG's, inflated)
} ImageAnim;

// A picture file for the picture viewer: GVG's own decoder where it has one (all but SVG, JPEG XR, JPEG XL and
// raw files; SVG by Direct2D), else the Windows Imaging Component; turned upright as its Exif orientation says, and halved until it fits max_dim x max_dim.
// format: what it is ("PNG", "JPEG", ...); decoder: who decoded it. An animation (anim not NULL) comes with its
// first frame in out and the rest to come from image_anim_next. A picture with pages (TIFF): page `page` (0 the
// first; past the last, the first). False with why in err.
bool image_load_file(const wchar_t *path, uint32_t max_dim, int page, Image *out, char *format, size_t fcap,
                     const char **decoder, char *err, size_t errcap, ImageAnim *anim);
// Whether image_load_file may take seconds over it: an SVG, going by how the file starts. (svgproc_stop cuts it short.)
bool image_may_be_slow(const wchar_t *path);
// The animation's next frame into frame (its pixels replaced), and how long it shows; false (done set) once it has
// played as many times as it says, or if a frame wouldn't decode
bool image_anim_next(ImageAnim *a, Image *frame, int *delay_ms);
void image_anim_free(ImageAnim *a);

// For tests (gvg --decode): a still picture (its page `page`, for one with pages) as our decoder gives it, unturned:
// mode 0 RGBA of depth 8 or 16 bits as stored (CMYK taken naively to RGB), 1 as the display shows it (8 bits), 2
// CMYK's ink as decoded (C, M, Y, K), 3 wide colour (depth -16: colour_convert_wide's half floats) where it's that,
// else as 1. rt_alloc'd; false (why in err) if none of ours takes it.
bool image_decode_ours(const uint8_t *data, size_t size, int page, int mode, uint8_t **pixels, uint32_t *w, uint32_t *h,
                       int *depth, char *format, size_t fcap, char *err, size_t errcap);

// The whole file (rt_alloc'd), NULL if it can't be read or is over max bytes
uint8_t *image_read_file(const wchar_t *path, size_t max, size_t *size);

// The Windows Imaging Component's decoding of a picture's first frame as 16-bit RGBA, straight alpha, unscaled
// (gvg --compare-image). native: the pixel format it decodes to, by name.
bool image_decode_wic_rgba64(const uint8_t *data, size_t size, uint16_t **pixels, uint32_t *w, uint32_t *h,
                             char *native, size_t ncap);
// The same for frame index (a GIF's: at its own size, not composed), with how many frames there are in *frames
bool image_decode_wic_frame(const uint8_t *data, size_t size, int index, uint16_t **pixels, uint32_t *w, uint32_t *h,
                            char *native, size_t ncap, int *frames);

// A size x size copy of the middle square of `src`, blurred: a backdrop.
void image_blurred(const Image *src, uint32_t size, int radius, Image *out);

// What a picture needs behind it: nothing if it's solid; if it's see-through, a light ground or a dark one, whichever
// what's on it can be seen better against (a dark drawing needs a light one; light if it's all the same)
typedef enum ImageGround {
    GROUND_NONE,  // solid
    GROUND_EMPTY, // see-through all over: nothing on it to go by
    GROUND_LIGHT,
    GROUND_DARK,
} ImageGround;

// The greys of the two grounds' checks (sRGB, 0..1)
extern const float ground_greys[2][2]; // light, dark

ImageGround image_ground(const Image *im);

// The picture's most vivid colour, brightened to stand out on a dark
// background (0..1 RGB). Returns false for a picture without colour.
bool image_accent(const Image *im, float rgb[3]);

// Colour conversions, all components 0..1 (hue wraps around).
void rgb_to_hsv(float r, float g, float b, float *h, float *s, float *v);
void hsv_to_rgb(float h, float s, float v, float rgb[3]);
