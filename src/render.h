// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// render.h - Direct3D 11 presentation: video frames, OSD rectangles and text.
//
// Decoded frames are copied into one texture we own (so decoder surfaces go
// back to the decoder immediately) and converted YUV -> RGB in a pixel shader
// with the stream's own color matrix and range. Text is rasterised with GDI
// into a coverage mask and drawn as a tinted quad.
#pragma once
#include "rt.h"
#include "media.h"
#include <d3d11.h>
#include <dxgi1_3.h>

typedef struct TextSprite {
    wchar_t text[1040]; // (room for a long path)
    int px;
    bool bold;
    bool icon;         // a glyph of Windows' icon font
    int max_width;     // cut with an ellipsis beyond this (0: never), or wrapped at it
    int max_lines;     // wrapped onto up to this many lines (0: one line)
    int width, height; // pixels
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} TextSprite;

// A picture on the GPU, with mipmaps so it scales down smoothly.
typedef struct ImageSprite {
    uint32_t width, height;
    bool wide;   // wide colour: half floats (renderer_image_set_wide)
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} ImageSprite;

typedef struct Renderer {
    HWND hwnd;
    ID3D11Device *device;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain2 *swapchain;
    HANDLE waitable; // signalled when a new frame may be rendered
    ID3D11RenderTargetView *rtv;
    uint32_t width, height;

    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps_yuv, *ps_rgb, *ps_solid, *ps_mask, *ps_triangle, *ps_ellipse, *ps_rrect, *ps_image,
        *ps_checks;
    // Wide colour (renderer_set_wide): the swap chain is scRGB (half floats, linear, BT.709's primaries). Everything
    // is drawn as before but into enc_tex (half floats, sRGB-encoded, so blending is as it was), whose values may go
    // beyond 0..1 (wide-gamut and HDR pictures); renderer_end takes it to linear light at sdr_white (ps_scrgb).
    bool wide, wide_failed;
    float sdr_white;
    ID3D11PixelShader *ps_scrgb;
    ID3D11Texture2D *enc_tex;
    ID3D11RenderTargetView *enc_rtv;
    ID3D11ShaderResourceView *enc_srv;
    ID3D11Buffer *cb;
    ID3D11SamplerState *sampler;
    ID3D11BlendState *blend;
    ID3D11RasterizerState *raster;

    // Our copy of the frame on screen. CPU frames go through a small ring of
    // staging textures so writing one never waits for the GPU to finish
    // copying the previous one.
    ID3D11Texture2D *frame_tex, *frame_staging[3];
    uint32_t staging_next;
    ID3D11ShaderResourceView *frame_srv[2];
    // Interlaced frames: deinterlaced into deint_tex (luma; chroma at half size), the frame before kept in
    // prev_tex for telling still parts; video_srv: what the picture is drawn from
    ID3D11PixelShader *ps_deint;
    ID3D11Texture2D *deint_tex[2], *prev_tex;
    ID3D11RenderTargetView *deint_rtv[2];
    ID3D11ShaderResourceView *deint_srv[2], *prev_srv[2];
    bool have_prev;
    ID3D11ShaderResourceView *video_srv[2];
    DXGI_FORMAT frame_dxgi;
    uint32_t tex_w, tex_h;
    VideoFormat frame_fmt;
    bool has_frame;
    float matrix[3][4];
    // HDR and wide-gamut video (ps_yuv_hdr): video_tf 0 as SDR video has always gone out (ps_yuv), 1 PQ, 2 HLG, 3 SDR
    // in other primaries than BT.709's; video_gamut takes them to BT.709's; video_peak its brightest (reference
    // whites); headroom the display's (renderer_set_headroom)
    ID3D11PixelShader *ps_yuv_hdr;
    int video_tf;
    float video_gamut[3][3];
    float video_peak, headroom;

    HDC text_dc;
} Renderer;

bool renderer_init(Renderer *r, HWND hwnd, char *err, size_t errcap);
void renderer_shutdown(Renderer *r);
void renderer_resize(Renderer *r, uint32_t width, uint32_t height);

void renderer_upload_frame(Renderer *r, const VideoFrame *f);
void renderer_clear_frame(Renderer *r);
// Whether the video showing is HDR or wide-gamut: worth wide colour (renderer_set_wide) on a display that takes it
bool renderer_video_wants_wide(const Renderer *r);
// The display's headroom (its peak over SDR white; 1 for SDR), which HDR video is tone-mapped onto in wide colour
void renderer_set_headroom(Renderer *r, float headroom);

// Frame drawing: begin, any number of draws, end (presents).
void renderer_begin(Renderer *r);
void renderer_draw_video(Renderer *r);
// Where renderer_draw_video puts the picture, in window pixels; false while
// there is none. frame_h: the picture's own height (cropped, turned).
bool renderer_video_rect(const Renderer *r, float *x, float *y, float *w, float *h, int *frame_h);
typedef enum Shape {
    SHAPE_RECT,
    SHAPE_TRIANGLE, // pointing right, filling the rect
    SHAPE_ELLIPSE,  // inscribed in the rect
} Shape;

void renderer_fill_shape(Renderer *r, Shape shape, float x, float y, float w, float h, float red, float green,
                         float blue, float alpha);
void renderer_fill_rect(Renderer *r, float x, float y, float w, float h, float red, float green, float blue, float alpha);
// A rectangle with rounded corners; `softness` > 0 blurs its edge over that
// many pixels (for shadows and glows), drawing beyond the rectangle as needed.
void renderer_fill_rounded(Renderer *r, float x, float y, float w, float h, float radius, float softness, float red,
                           float green, float blue, float alpha);

// A checkerboard of two greys, its squares `size` pixels, the first of them (the grey `a`) at the rectangle's top left
void renderer_fill_checks(Renderer *r, float x, float y, float w, float h, float size, float a, float b);

// `pixels`: premultiplied BGRA, top-down rows. Replaces what `img` held.
bool renderer_image_set(Renderer *r, ImageSprite *img, const uint32_t *pixels, uint32_t width, uint32_t height);
// The same for wide colour: premultiplied RGBA of half floats, sRGB-encoded beyond 0..1 (Image.wide: 1.0 SDR white).
// It shows as such while the renderer is wide (else clipped to sRGB).
bool renderer_image_set_wide(Renderer *r, ImageSprite *img, const uint16_t *rgba, uint32_t width, uint32_t height);
// Wide colour on (an scRGB swap chain: for the advanced-colour display it's on, SDR white at sdr_white) or off (8-bit
// sRGB, as for video). Returns whether it's on; false for good once the swap chain couldn't be made so.
bool renderer_set_wide(Renderer *r, bool on, float sdr_white);
// Draws the part `src` (u0 v0 u1 v1; NULL for all of it) into the rectangle,
// with rounded corners of `radius` pixels.
void renderer_draw_image(Renderer *r, const ImageSprite *img, float x, float y, float w, float h, const float *src,
                         float radius, float alpha);
void image_sprite_free(ImageSprite *img);

void renderer_text_set(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold);
// The same, cut with an ellipsis to at most max_width pixels.
void renderer_text_set_fit(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold, int max_width);
// Wrapped onto lines of at most max_width pixels (broken after a \, / or space where it can be, else anywhere), up
// to max_lines of them (the last cut with an ellipsis if there's more)
void renderer_text_set_wrapped(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold, int max_width,
                               int max_lines);
void renderer_draw_text(Renderer *r, const TextSprite *t, float x, float y, float alpha);
void renderer_draw_text_rgb(Renderer *r, const TextSprite *t, float x, float y, float red, float green, float blue,
                            float alpha);
// An icon: one glyph of Windows' icon font (Segoe MDL2 Assets), px tall.
void renderer_icon_set(Renderer *r, TextSprite *t, wchar_t glyph, int px);
// Presents the frame; if capture_path is set, first saves it as a PNG and
// returns whether that worked.
bool renderer_end(Renderer *r, const wchar_t *capture_path);

void text_sprite_free(TextSprite *t);
