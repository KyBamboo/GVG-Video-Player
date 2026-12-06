// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// image.c - picture decoding and effects. See image.h.
#include "image.h"
#include "png.h"
#include "jpeg.h"
#include "gif.h"
#include "webp.h"
#include "heif.h"
#include "bmp.h"
#include "tiff.h"
#include "icc.h"
#include "gainmap.h"
#include "folder.h"
#include "pnm.h"
#include "qoi.h"
#include "tga.h"
#include "radiance.h"
#include "dds.h"
#include "psd.h"
#include "exr.h"
#include "svg.h"
#include <wincodec.h>

bool image_decode(const uint8_t *data, size_t size, uint32_t max_dim, Image *out)
{
    memset(out, 0, sizeof(*out));
    if (!size || size > 0xffffffffu)
        return false;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *conv = NULL;
    IWICBitmapSource *source = NULL;
    UINT w = 0, h = 0;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                  (void **)&factory);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (SUCCEEDED(hr))
        hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                        WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr))
        hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameDecode_GetSize(frame, &w, &h);
    if (SUCCEEDED(hr) && (!w || !h))
        hr = E_FAIL;
    if (SUCCEEDED(hr)) {
        out->full_width = w;
        out->full_height = h;
        IWICMetadataQueryReader *q = NULL; // how to turn it, whatever format holds it
        if (SUCCEEDED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &q))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(q, L"System.Photo.Orientation", &v)) &&
                v.vt == VT_UI2 && v.uiVal >= 1 && v.uiVal <= 8)
                out->orientation = v.uiVal;
            PropVariantClear(&v);
            IWICMetadataQueryReader_Release(q);
        }
        source = (IWICBitmapSource *)frame;
        IWICBitmapSource_AddRef(source);
        if (w > max_dim || h > max_dim) { // scale down, keeping the shape
            UINT sw = w >= h ? max_dim : (UINT)((uint64_t)w * max_dim / h);
            UINT sh = w >= h ? (UINT)((uint64_t)h * max_dim / w) : max_dim;
            sw = RT_MAX(sw, 1u);
            sh = RT_MAX(sh, 1u);
            hr = IWICImagingFactory_CreateBitmapScaler(factory, &scaler);
            if (SUCCEEDED(hr))
                hr = IWICBitmapScaler_Initialize(scaler, source, sw, sh, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) {
                IWICBitmapSource_Release(source);
                source = (IWICBitmapSource *)scaler;
                IWICBitmapSource_AddRef(source);
                w = sw;
                h = sh;
            }
        }
    }
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateFormatConverter(factory, &conv);
    if (SUCCEEDED(hr))
        hr = IWICFormatConverter_Initialize(conv, source, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL,
                                            0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) {
        out->pixels = rt_alloc((size_t)w * h * 4);
        hr = IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * h * 4, (BYTE *)out->pixels);
        out->width = w;
        out->height = h;
    }
    SAFE_RELEASE(source);
    SAFE_RELEASE(conv);
    SAFE_RELEASE(scaler);
    SAFE_RELEASE(frame);
    SAFE_RELEASE(decoder);
    SAFE_RELEASE(stream);
    SAFE_RELEASE(factory);
    if (FAILED(hr)) {
        image_free(out);
        return false;
    }
    return true;
}

void image_free(Image *im)
{
    rt_free(im->pixels);
    rt_free(im->wide);
    memset(im, 0, sizeof(*im));
}

bool image_wide_to_pixels(Image *im)
{
    if (!im->wide)
        return im->pixels != NULL;
    size_t n = (size_t)im->width * im->height;
    uint32_t *px = rt_alloc(n * 4);
    if (!px)
        return false;
    for (size_t i = 0; i < n; i++) { // (sRGB-encoded already, premultiplied: clipped to 0..alpha)
        const uint16_t *s = im->wide + 4 * i;
        float a = colour_from_half(s[3]);
        a = RT_CLAMP(a, 0.0f, 1.0f);
        uint32_t v = (uint32_t)(a * 255.0f + 0.5f) << 24;
        for (int c = 0; c < 3; c++) {
            float e = colour_from_half(s[c]);
            e = RT_CLAMP(e, 0.0f, a);
            v |= (uint32_t)(e * 255.0f + 0.5f) << (16 - 8 * c);
        }
        px[i] = v;
    }
    rt_free(im->wide);
    im->wide = NULL;
    im->pixels = px;
    return true;
}

uint8_t *image_read_file(const wchar_t *path, size_t max, size_t *size)
{
    *size = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    LARGE_INTEGER n;
    uint8_t *data = NULL;
    if (GetFileSizeEx(f, &n) && n.QuadPart > 0 && (uint64_t)n.QuadPart <= max) {
        data = rt_alloc((size_t)n.QuadPart);
        size_t got = 0;
        while (data && got < (size_t)n.QuadPart) {
            DWORD part = 0, want = (DWORD)RT_MIN((size_t)n.QuadPart - got, (size_t)1 << 30);
            if (!ReadFile(f, data + got, want, &part, NULL) || !part)
                break;
            got += part;
        }
        if (data && got == (size_t)n.QuadPart) {
            *size = got;
        } else {
            rt_free(data);
            data = NULL;
        }
    }
    CloseHandle(f);
    return data;
}

// The decoder's name for a format, as Windows calls it ("PNG Decoder" -> "PNG")
static void wic_format(IWICBitmapDecoder *decoder, char *out, size_t cap)
{
    IWICBitmapDecoderInfo *info = NULL;
    wchar_t name[64] = { 0 };
    UINT got = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetDecoderInfo(decoder, &info))) {
        IWICBitmapDecoderInfo_GetFriendlyName(info, ARRAY_COUNT(name), name, &got);
        IWICBitmapDecoderInfo_Release(info);
    }
    size_t n = rt_wcslen(name);
    if (n > 8 && !memcmp(name + n - 8, L" Decoder", 16))
        name[n - 8] = 0;
    rt_snprintf(out, cap, "%ls", name[0] ? name : L"picture");
}

// Halved (2 x 2 averages, premultiplied) until it fits max_dim x max_dim
static bool fit(Image *im, uint32_t max_dim)
{
    while (im->width > max_dim || im->height > max_dim) {
        uint32_t w = RT_MAX(im->width / 2, 1u), h = RT_MAX(im->height / 2, 1u);
        if (im->wide) { // (each 2 x 2 averaged, as 8-bit pixels are)
            uint16_t *px = rt_alloc((size_t)w * h * 8);
            if (!px)
                return false;
            for (uint32_t y = 0; y < h; y++) {
                const uint16_t *r0 = im->wide + (size_t)RT_MIN(2 * y, im->height - 1) * im->width * 4;
                const uint16_t *r1 = im->wide + (size_t)RT_MIN(2 * y + 1, im->height - 1) * im->width * 4;
                for (uint32_t x = 0; x < w; x++) {
                    uint32_t x0 = RT_MIN(2 * x, im->width - 1) * 4, x1 = RT_MIN(2 * x + 1, im->width - 1) * 4;
                    for (int c = 0; c < 4; c++)
                        px[((size_t)y * w + x) * 4 + c] = colour_half((colour_from_half(r0[x0 + c]) + colour_from_half(r0[x1 + c]) +
                                                                       colour_from_half(r1[x0 + c]) + colour_from_half(r1[x1 + c])) * 0.25f);
                }
            }
            rt_free(im->wide);
            im->wide = px;
            im->width = w;
            im->height = h;
            continue;
        }
        uint32_t *px = rt_alloc((size_t)w * h * 4);
        if (!px)
            return false;
        for (uint32_t y = 0; y < h; y++) {
            const uint32_t *r0 = im->pixels + (size_t)RT_MIN(2 * y, im->height - 1) * im->width;
            const uint32_t *r1 = im->pixels + (size_t)RT_MIN(2 * y + 1, im->height - 1) * im->width;
            for (uint32_t x = 0; x < w; x++) {
                uint32_t x0 = RT_MIN(2 * x, im->width - 1), x1 = RT_MIN(2 * x + 1, im->width - 1), v = 0;
                for (int c = 0; c < 32; c += 8) {
                    uint32_t s = (r0[x0] >> c & 255) + (r0[x1] >> c & 255) + (r1[x0] >> c & 255) + (r1[x1] >> c & 255);
                    v |= (s + 2) / 4 << c;
                }
                px[(size_t)y * w + x] = v;
            }
        }
        rt_free(im->pixels);
        im->pixels = px;
        im->width = w;
        im->height = h;
    }
    return true;
}

// Turned and flipped upright as Exif's orientation says (2 mirrored, 3 turned half round, 4 upside down mirrored,
// 5 mirrored along the diagonal, 6 to be turned a quarter clockwise, 7 the other diagonal, 8 a quarter anticlockwise)
static bool orient(Image *im)
{
    int o = im->orientation;
    uint32_t w = im->width, h = im->height;
    bool swap = o >= 5;
    uint32_t ow = swap ? h : w, oh = swap ? w : h;
    uint64_t *pw = im->wide ? rt_alloc((size_t)ow * oh * 8) : NULL; // (a wide colour pixel: 8 bytes)
    uint32_t *px = im->wide ? NULL : rt_alloc((size_t)ow * oh * 4);
    if (!px && !pw)
        return false;
    for (uint32_t y = 0; y < oh; y++)
        for (uint32_t x = 0; x < ow; x++) {
            uint32_t sx, sy; // where the shown pixel (x, y) is stored
            switch (o) {
            case 2: sx = w - 1 - x, sy = y; break;
            case 3: sx = w - 1 - x, sy = h - 1 - y; break;
            case 4: sx = x, sy = h - 1 - y; break;
            case 5: sx = y, sy = x; break;
            case 6: sx = y, sy = h - 1 - x; break;
            case 7: sx = w - 1 - y, sy = h - 1 - x; break;
            default: sx = w - 1 - y, sy = x; break; // 8
            }
            if (pw)
                pw[(size_t)y * ow + x] = ((const uint64_t *)im->wide)[(size_t)sy * w + sx];
            else
                px[(size_t)y * ow + x] = im->pixels[(size_t)sy * w + sx];
        }
    if (pw) {
        rt_free(im->wide);
        im->wide = (uint16_t *)pw;
    } else {
        rt_free(im->pixels);
        im->pixels = px;
    }
    im->width = ow;
    im->height = oh;
    if (swap) {
        uint32_t t = im->full_width;
        im->full_width = im->full_height;
        im->full_height = t;
    }
    return true;
}

// RGBA (8 or 16 bits, straight alpha: our decoders') as premultiplied BGRA
static bool from_rgba(const void *pixels, int depth, uint32_t w, uint32_t h, Image *out)
{
    size_t n = (size_t)w * h;
    out->pixels = rt_alloc(n * 4);
    if (!out->pixels)
        return false;
    out->width = out->full_width = w;
    out->height = out->full_height = h;
    for (size_t i = 0; i < n; i++) {
        unsigned r, g, b, a;
        if (depth == 16) {
            const uint16_t *s = (const uint16_t *)pixels + i * 4;
            r = (s[0] * 255u + 32767) / 65535, g = (s[1] * 255u + 32767) / 65535, b = (s[2] * 255u + 32767) / 65535;
            a = (s[3] * 255u + 32767) / 65535;
        } else {
            const uint8_t *s = (const uint8_t *)pixels + i * 4;
            r = s[0], g = s[1], b = s[2], a = s[3];
        }
        if (a != 255)
            r = (r * a + 127) / 255, g = (g * a + 127) / 255, b = (b * a + 127) / 255;
        out->pixels[i] = a << 24 | r << 16 | g << 8 | b;
    }
    return true;
}

// Whether a picture's colours need converting for the display (else they go to it as they are)
static bool needs_colour(const ColourInfo *ci, bool cmyk)
{
    return cmyk || !colour_display_is_srgb() || ci->icc || ci->cicp_primaries || ci->cicp_transfer || ci->gamma
        || ci->chrm || ci->gamma_rgb[0] || ci->gain;
}

// What a description is, for the log
static void describe(const ColourInfo *ci, bool cmyk, char *out, size_t cap)
{
    if (ci->cicp_primaries || ci->cicp_transfer) {
        rt_snprintf(out, cap, "primaries %d, transfer %d (H.273)", ci->cicp_primaries, ci->cicp_transfer);
    } else if (ci->icc) {
        char name[64];
        icc_description(ci->icc, ci->icc_size, name, sizeof(name));
        rt_snprintf(out, cap, "its ICC profile \"%s\"", name);
    } else if (ci->srgb) {
        rt_strcpy(out, cap, "sRGB");
    } else if (ci->gamma || ci->chrm || ci->gamma_rgb[0]) {
        rt_snprintf(out, cap, "its %s%s", ci->gamma || ci->gamma_rgb[0] ? "gamma" : "",
                    ci->chrm ? (ci->gamma || ci->gamma_rgb[0] ? " and chromaticities" : "chromaticities") : "");
    } else {
        rt_strcpy(out, cap, cmyk ? "CMYK without a profile" : "nothing (sRGB)");
    }
}

// The pixels (RGBA of 8 or 16 bits, or CMYK with its alpha apart, if any) as the display shows them, into out
// (premultiplied BGRA)
static bool show(const ColourInfo *ci, const void *px, int depth, bool cmyk, const uint8_t *alpha, uint32_t w, uint32_t h,
                 Image *out, bool log)
{
    if (!needs_colour(ci, cmyk))
        return from_rgba(px, depth, w, h, out);
    char why[96], what[128];
    uint16_t *wide = colour_display_wide(NULL, NULL) ? rt_alloc((size_t)w * h * 8) : NULL;
    if (wide && colour_convert_wide(ci, px, depth, cmyk, w, h, wide, why, sizeof(why)) > 0) {
        size_t n = (size_t)w * h;
        for (size_t i = 0; i < n; i++) { // premultiplied (CMYK's alpha from its own plane)
            uint16_t *p = wide + 4 * i;
            if (alpha)
                p[3] = colour_half(alpha[i] / 255.0f);
            float a = colour_from_half(p[3]);
            if (a < 1)
                for (int c = 0; c < 3; c++)
                    p[c] = colour_half(colour_from_half(p[c]) * a);
        }
        if (log) {
            float white, room;
            colour_display_wide(&white, &room);
            describe(ci, cmyk, what, sizeof(what));
            rt_log("image: colour managed: %s to the display in wide colour (scRGB; headroom %.2f)", what, room);
            if (ci->gain)
                rt_log("image: its HDR gain map applied at weight %.2f (full at a display boost of %.2f)",
                       gainmap_weight(ci->gain, room), rt_exp2(ci->gain->cap_max));
        }
        memset(out, 0, sizeof(*out));
        out->wide = wide;
        out->width = out->full_width = w;
        out->height = out->full_height = h;
        return true;
    }
    rt_free(wide); // (sRGB, or a description that won't do: as for an sRGB display)
    uint8_t *m = rt_alloc((size_t)w * h * 4);
    if (!m)
        return false;
    int r = colour_convert(ci, px, depth, cmyk, w, h, m, why, sizeof(why));
    for (size_t i = 0; alpha && i < (size_t)w * h; i++)
        m[4 * i + 3] = alpha[i];
    if (log) {
        describe(ci, cmyk, what, sizeof(what));
        if (r < 0)
            rt_log("image: its colours (%s) can't be managed (%s): shown as they are", what, why);
        else if (r > 0)
            rt_log("image: colour managed: %s to the display%s", what, colour_display_is_srgb() ? " (sRGB)" : "");
    }
    bool ok = from_rgba(m, 8, w, h, out);
    rt_free(m);
    return ok;
}

bool image_anim_next(ImageAnim *a, Image *frame, int *delay_ms)
{
    if (a->done || (a->limit && a->shown >= a->limit)) { // come to rest on its last frame
        a->done = true;
        return false;
    }
    const uint8_t *rgba = NULL;
    uint32_t w = 0, h = 0;
    if (a->gif)
        rgba = gif_next(a->gif, delay_ms), w = gif_width(a->gif), h = gif_height(a->gif);
    else if (a->webp)
        rgba = webp_next(a->webp, delay_ms), w = webp_width(a->webp), h = webp_height(a->webp);
    else if (a->png)
        rgba = png_anim_next(a->png, delay_ms), w = png_anim_width(a->png), h = png_anim_height(a->png);
    else if (a->seq)
        rgba = heif_seq_next(a->seq, delay_ms), w = heif_seq_width(a->seq), h = heif_seq_height(a->seq);
    Image next;
    memset(&next, 0, sizeof(next));
    if (!rgba || !show(&a->colour, rgba, 8, false, NULL, w, h, &next, false)) {
        a->done = true;
        return false;
    }
    a->shown++;
    image_free(frame);
    *frame = next;
    return true;
}

void image_anim_free(ImageAnim *a)
{
    gif_close(a->gif);
    webp_close(a->webp);
    png_anim_close(a->png);
    heif_seq_close(a->seq);
    rt_free(a->data);
    rt_free(a->icc);
    memset(a, 0, sizeof(*a));
}

// A still picture as one of our decoders gives it
typedef struct Still {
    const void *pixels; // RGBA (straight alpha) of depth bits, or CMYK ink
    int depth;
    bool cmyk;
    const uint8_t *alpha; // CMYK's alpha, if any
    uint32_t w, h;
    int orientation;
    int page, pages; // a multi-page picture's (TIFF): which this is, how many
    ColourInfo colour;
    char format[64];
    const char *decoder;
    // what it lives in
    PngImage png;
    JpegImage jpeg;
    HeifImage heif;
    BmpImage bmp;
    TiffImage tiff;
    Gif *gif;
    WebP *webp;
    RasterImage raster; // (netpbm, QOI, TGA, Radiance...)
    uint8_t *icc; // a profile of its own (PNG's, inflated)
    GainMap gain; // an HDR gain map (Ultra HDR JPEG), colour.gain pointing at it
} Still;

static void still_free(Still *s)
{
    gainmap_free(&s->gain);
    png_free(&s->png);
    jpeg_free(&s->jpeg);
    heif_free(&s->heif);
    bmp_free(&s->bmp);
    tiff_free(&s->tiff);
    raster_free(&s->raster);
    gif_close(s->gif);
    webp_close(s->webp);
    rt_free(s->icc);
    memset(s, 0, sizeof(*s));
}

// The picture (its page `page`, if it has pages) by one of our decoders: 1 decoded, 0 none of ours takes it, -1 ours
// refused it (why says why)
static int decode_still(const uint8_t *data, size_t size, int page, Still *s, char *why, size_t whycap)
{
    memset(s, 0, sizeof(*s));
    s->depth = 8;
    s->orientation = 1;
    s->pages = 1;
    if (png_is(data, size)) {
        if (!png_decode(data, size, &s->png, why, whycap))
            return -1;
        if (s->png.damaged)
            rt_log("image: the PNG is damaged or cut short; showing what there is");
        s->pixels = s->png.pixels, s->depth = s->png.depth, s->w = s->png.width, s->h = s->png.height;
        png_colour(data, size, &s->colour, &s->icc);
        rt_strcpy(s->format, sizeof(s->format), "PNG");
        s->decoder = "GVG PNG";
    } else if (jpeg_is(data, size)) {
        if (!jpeg_decode(data, size, &s->jpeg, why, whycap))
            return -1;
        if (s->jpeg.damaged)
            rt_log("image: the JPEG is damaged or cut short; showing what there is");
        s->pixels = s->jpeg.pixels, s->w = s->jpeg.width, s->h = s->jpeg.height, s->cmyk = s->jpeg.cmyk;
        s->orientation = s->jpeg.orientation;
        s->colour.icc = s->jpeg.icc, s->colour.icc_size = s->jpeg.icc_size;
        char gwhy[96];
        int g = s->jpeg.cmyk ? 0 : gainmap_jpeg(data, size, &s->gain, gwhy, sizeof(gwhy));
        if (g > 0) {
            s->colour.gain = &s->gain;
            rt_log("image: an HDR gain map (Ultra HDR): %d channel%s, %ux%u, content boost %.2f-%.2f, full at a "
                   "display boost of %.2f", s->gain.channels, s->gain.channels > 1 ? "s" : "", s->gain.width,
                   s->gain.height, rt_exp2(s->gain.min[0]), rt_exp2(s->gain.max[0]), rt_exp2(s->gain.cap_max));
        } else if (g < 0) {
            rt_log("image: its HDR gain map is left out: %s", gwhy);
        }
        rt_snprintf(s->format, sizeof(s->format), "JPEG%s%s%s", s->jpeg.progressive ? " (progressive)" : "",
                    s->jpeg.cmyk ? " (CMYK)" : "", g > 0 ? " (HDR)" : "");
        s->decoder = "GVG JPEG";
    } else if (size >= 6 && !memcmp(data, "GIF8", 4)) {
        if (!(s->gif = gif_open(data, size, why, whycap)))
            return -1;
        int delay;
        s->pixels = gif_next(s->gif, &delay), s->w = gif_width(s->gif), s->h = gif_height(s->gif);
        if (gif_damaged(s->gif))
            rt_log("image: the GIF is damaged or cut short; showing what there is");
        rt_strcpy(s->format, sizeof(s->format), "GIF");
        s->decoder = "GVG GIF";
    } else if (size >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) {
        int delay;
        if (!(s->webp = webp_open(data, size, why, whycap)) || !(s->pixels = webp_next(s->webp, &delay))) {
            if (s->webp)
                rt_strcpy(why, whycap, "a frame it can't decode");
            return -1;
        }
        if (webp_damaged(s->webp))
            rt_log("image: the WebP is damaged or cut short; showing what there is");
        s->w = webp_width(s->webp), s->h = webp_height(s->webp);
        s->colour.icc = webp_icc(s->webp, &s->colour.icc_size);
        rt_strcpy(s->format, sizeof(s->format), webp_lossless(s->webp) ? "WebP (lossless)" : "WebP");
        s->decoder = "GVG WebP";
    } else if (heif_is(data, size)) {
        HeifImage *hi = &s->heif;
        if (!heif_decode(data, size, hi, why, whycap))
            return -1;
        if (hi->damaged)
            rt_log("image: some of the HEIF's tiles didn't decode");
        s->pixels = hi->pixels, s->w = hi->width, s->h = hi->height;
        s->colour.icc = hi->icc, s->colour.icc_size = hi->icc_size;
        if (!hi->icc) {
            s->colour.cicp_primaries = hi->primaries;
            s->colour.cicp_transfer = hi->transfer;
        }
        const char *kind = hi->codec[0] == 'A' ? "AVIF" : "HEIC";
        if (hi->bit_depth > 8)
            rt_snprintf(s->format, sizeof(s->format), "%s (%d-bit)", kind, hi->bit_depth);
        else
            rt_strcpy(s->format, sizeof(s->format), kind);
        rt_log("image: HEIF, %s, %d tile%s%s", hi->codec, hi->tiles, hi->tiles == 1 ? "" : "s", hi->alpha ? ", alpha" : "");
        s->decoder = "GVG HEIF";
    } else if (bmp_is(data, size) || ico_is(data, size)) {
        BmpImage *b = &s->bmp;
        if (!(bmp_is(data, size) ? bmp_decode(data, size, b, why, whycap) : ico_decode(data, size, b, why, whycap)))
            return -1;
        if (b->damaged)
            rt_log("image: the %s is damaged or cut short; showing what there is", b->what);
        s->pixels = b->pixels, s->w = b->width, s->h = b->height, s->colour = b->colour;
        if (b->entries)
            rt_snprintf(s->format, sizeof(s->format), "%s (%d-bit, %d of %d)", b->what, b->bpp, b->entry + 1, b->entries);
        else
            rt_snprintf(s->format, sizeof(s->format), "BMP (%d-bit%s)", b->bpp,
                        b->compression == 1 || b->compression == 2 ? ", RLE" : "");
        s->decoder = "GVG BMP";
    } else if (tiff_is(data, size)) {
        TiffImage *t = &s->tiff;
        bool ok = tiff_decode_page(data, size, page, t, why, whycap);
        s->page = t->page, s->pages = RT_MAX(t->pages, 1);
        if (!ok)
            return -1;
        if (t->damaged)
            rt_log("image: the TIFF is damaged or cut short; showing what there is");
        s->pixels = t->pixels, s->depth = t->depth, s->w = t->width, s->h = t->height, s->cmyk = t->cmyk;
        s->alpha = t->alpha;
        s->orientation = t->orientation;
        s->colour.icc = t->icc, s->colour.icc_size = t->icc_size;
        static const char *const comp[] = { "", "", "CCITT", "Group 3", "Group 4", "LZW", "", "JPEG", "Deflate" };
        const char *c = t->compression >= 0 && t->compression <= 8 ? comp[t->compression]
                      : t->compression == 32946 ? "Deflate" : t->compression == 32773 ? "PackBits" : "";
        rt_snprintf(s->format, sizeof(s->format), "TIFF%s%s%s%s", c[0] ? " (" : "", c, c[0] ? ")" : "",
                    t->cmyk ? " CMYK" : "");
        if (t->pages > 1)
            rt_log("image: TIFF page %d of %d (IFD %d)", t->page + 1, t->pages, t->ifd);
        s->decoder = "GVG TIFF";
    } else {
        // the simpler formats (raster.h): those with signatures first, TGA (which has none) last
        static const struct {
            bool (*is)(const uint8_t *, size_t);
            bool (*decode)(const uint8_t *, size_t, RasterImage *, char *, size_t);
            const char *name;
        } fmts[] = {
            { pnm_is, pnm_decode, "GVG netpbm" },
            { qoi_is, qoi_decode, "GVG QOI" },
            { radiance_is, radiance_decode, "GVG Radiance" },
            { dds_is, dds_decode, "GVG DDS" },
            { psd_is, psd_decode, "GVG PSD" },
            { exr_is, exr_decode, "GVG OpenEXR" },
            { svg_is, svg_decode, "Direct2D" },
            { tga_is, tga_decode, "GVG TGA" },
        };
        size_t k = 0;
        while (k < ARRAY_COUNT(fmts) && !fmts[k].is(data, size))
            k++;
        if (k == ARRAY_COUNT(fmts))
            return 0;
        RasterImage *r = &s->raster;
        if (!fmts[k].decode(data, size, r, why, whycap))
            return -1;
        if (r->damaged)
            rt_log("image: the %s is damaged or cut short; showing what there is", r->what);
        s->pixels = r->pixels, s->depth = r->depth, s->w = r->width, s->h = r->height, s->colour = r->colour;
        s->cmyk = r->cmyk, s->alpha = r->alpha_plane;
        rt_strcpy(s->format, sizeof(s->format), r->what);
        s->decoder = fmts[k].name;
    }
    return 1;
}

bool image_decode_ours(const uint8_t *data, size_t size, int page, int mode, uint8_t **pixels, uint32_t *w, uint32_t *h,
                       int *depth, char *format, size_t fcap, char *err, size_t errcap)
{
    bool colour = mode == 1;
    Still s;
    *pixels = NULL;
    int r = decode_still(data, size, page, &s, err, errcap);
    if (r <= 0) {
        if (!r)
            rt_strcpy(err, errcap, "none of ours takes it");
        still_free(&s);
        return false;
    }
    size_t n = (size_t)s.w * s.h;
    if (mode == 3) { // wide colour where it's that, else as mode 1
        uint16_t *wide = rt_alloc(n * 8);
        char why[96];
        if (wide && colour_convert_wide(&s.colour, s.pixels, s.depth, s.cmyk, s.w, s.h, wide, why, sizeof(why)) > 0) {
            for (size_t i = 0; s.alpha && i < n; i++)
                wide[4 * i + 3] = colour_half(s.alpha[i] / 255.0f);
            *pixels = (uint8_t *)wide;
            *depth = -16;
            *w = s.w, *h = s.h;
            rt_strcpy(format, fcap, s.format);
            still_free(&s);
            return true;
        }
        rt_free(wide);
        colour = true;
    }
    bool raw = (!colour && !s.cmyk) || (mode == 2 && s.cmyk);
    *depth = raw ? s.depth : 8;
    *pixels = rt_alloc(n * 4 * (size_t)(*depth / 8));
    if (*pixels && raw) {
        memcpy(*pixels, s.pixels, n * 4 * (size_t)(*depth / 8));
    } else if (*pixels) {
        char why[96];
        ColourInfo none = { 0 };
        colour_convert(colour ? &s.colour : &none, s.pixels, s.depth, s.cmyk, s.w, s.h, *pixels, why, sizeof(why));
        for (size_t i = 0; s.alpha && i < n; i++)
            (*pixels)[4 * i + 3] = s.alpha[i];
    }
    *w = s.w, *h = s.h;
    rt_strcpy(format, fcap, s.format);
    still_free(&s);
    return *pixels != NULL;
}

bool image_load_file(const wchar_t *path, uint32_t max_dim, int page, Image *out, char *format, size_t fcap,
                     const char **decoder, char *err, size_t errcap, ImageAnim *anim)
{
    memset(out, 0, sizeof(*out));
    out->pages = 1;
    if (anim)
        memset(anim, 0, sizeof(*anim));
    format[0] = 0;
    *decoder = "";
    size_t size;
    uint8_t *data = image_read_file(path, (size_t)1 << 30, &size);
    if (!data) {
        rt_strcpy(err, errcap, "can't read the file");
        return false;
    }
    bool ok = false, done = false;
    char why[96] = "";
    int delay = 100;
    // animations
    ColourInfo ci = { 0 };
    uint8_t *icc = NULL;
    PngAnim *pa = png_is(data, size) ? png_anim_open(data, size, why, sizeof(why)) : NULL;
    if (!pa && why[0] && memcmp(why, "not animated", 12) && memcmp(why, "not a PNG", 9))
        rt_log("image: the APNG's animation is broken (%s): showing its default image", why);
    const uint8_t *first = pa ? png_anim_next(pa, &delay) : NULL;
    Gif *g = !pa && size >= 6 && !memcmp(data, "GIF8", 4) ? gif_open(data, size, why, sizeof(why)) : NULL;
    WebP *wp = !pa && size >= 12 && !memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)
             ? webp_open(data, size, why, sizeof(why)) : NULL;
    HeifSeq *sq = NULL;
    if (g && gif_frames(g) < 2)
        gif_close(g), g = NULL;
    if (wp && webp_frames(wp) < 2)
        webp_close(wp), wp = NULL;
    if (!pa && !g && !wp && heif_is(data, size) && heif_shows_sequence(data, size)) {
        sq = heif_seq_open(path, why, sizeof(why));
        if (!sq)
            rt_log("image: our HEIF reader doesn't take its image sequence (%s): its still, if it has one", why);
    }
    uint32_t w = 0, h = 0;
    int frames = 0;
    if (first) { // an APNG: its first frame (which may not be the default image)
        png_colour(data, size, &ci, &icc);
        w = png_anim_width(pa), h = png_anim_height(pa), frames = png_anim_frames(pa);
        if (png_anim_damaged(pa))
            rt_log("image: the APNG is damaged or cut short; showing what there is");
        rt_snprintf(format, fcap, frames > 1 ? "APNG (%d frames)" : "APNG", frames);
        *decoder = "GVG PNG";
    } else if (g) {
        first = gif_next(g, &delay), w = gif_width(g), h = gif_height(g), frames = gif_frames(g);
        if (gif_damaged(g))
            rt_log("image: the GIF is damaged or cut short; showing what there is");
        rt_snprintf(format, fcap, "GIF (%d frames)", frames);
        *decoder = "GVG GIF";
    } else if (wp && (first = webp_next(wp, &delay)) != NULL) {
        w = webp_width(wp), h = webp_height(wp), frames = webp_frames(wp);
        ci.icc = webp_icc(wp, &ci.icc_size);
        if (webp_damaged(wp))
            rt_log("image: the WebP is damaged or cut short; showing what there is");
        rt_snprintf(format, fcap, "WebP (%d frames)", frames);
        *decoder = "GVG WebP";
    } else if (sq && (first = heif_seq_next(sq, &delay)) != NULL) {
        w = heif_seq_width(sq), h = heif_seq_height(sq), frames = heif_seq_frames(sq);
        heif_seq_colour(sq, &ci.cicp_primaries, &ci.cicp_transfer);
        int bits = heif_seq_bit_depth(sq);
        const char *kind = heif_seq_codec(sq)[0] == 'A' ? "AVIF" : "HEIC";
        if (bits > 8)
            rt_snprintf(format, fcap, "%s (%d frames, %d-bit)", kind, frames, bits);
        else
            rt_snprintf(format, fcap, "%s (%d frames)", kind, frames);
        rt_log("image: HEIF image sequence, %s, %d frames%s", heif_seq_codec(sq), frames, heif_seq_alpha(sq) ? ", alpha" : "");
        *decoder = "GVG HEIF";
    } else if (sq) {
        rt_log("image: the HEIF image sequence's first frame won't decode: its still, if it has one");
    }
    if (first) {
        done = true;
        ok = show(&ci, first, 8, false, NULL, w, h, out, true);
        if (!ok)
            rt_strcpy(err, errcap, "out of memory");
        if (ok && frames > 1 && anim && w <= max_dim && h <= max_dim) {
            anim->png = pa, anim->gif = g, anim->webp = wp, anim->seq = sq;
            pa = NULL, g = NULL, wp = NULL, sq = NULL;
            anim->data = data; // (what the decoders read from)
            data = NULL;
            anim->frames = frames;
            anim->first_delay = delay;
            anim->limit = anim->png ? png_anim_plays(anim->png) * frames : anim->seq ? heif_seq_limit(anim->seq) : 0;
            anim->shown = 1;
            anim->colour = ci;
            anim->icc = icc;
            icc = NULL;
        }
    }
    png_anim_close(pa);
    gif_close(g);
    webp_close(wp);
    heif_seq_close(sq);
    rt_free(icc);
    // stills (a camera's raw file straight to Windows: inside most of them is a TIFF whose pages are previews)
    bool raw = folder_is_raw(path);
    if (raw && !done)
        rt_log("image: a camera's raw file: Windows' Raw Image Extension renders it");
    if (!done && !raw) {
        Still s;
        int r = decode_still(data, size, page, &s, why, sizeof(why));
        if (r > 0) {
            ok = show(&s.colour, s.pixels, s.depth, s.cmyk, s.alpha, s.w, s.h, out, true);
            out->orientation = s.orientation;
            rt_strcpy(format, fcap, s.format);
            *decoder = s.decoder;
            done = true;
            if (!ok)
                rt_strcpy(err, errcap, "out of memory");
        } else if (r < 0 && s.page > 0) { // (a later page: Windows' decoding would be its first)
            rt_snprintf(err, errcap, "page %d won't decode (%s)", s.page + 1, why);
            done = true;
        } else if (r < 0) {
            rt_log("image: our decoder doesn't take it (%s): Windows' decodes it", why);
        }
        out->page = s.page, out->pages = s.pages;
        still_free(&s);
    }
    if (!done) {
        // Windows: its own decoders and any it has been given (JPEG XR, JPEG XL...)
        IWICImagingFactory *factory = NULL;
        IWICStream *stream = NULL;
        IWICBitmapDecoder *dec = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                       (void **)&factory))
            && SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream))
            && SUCCEEDED(IWICStream_InitializeFromMemory(stream, data, (DWORD)size))
            && SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL,
                                                                    WICDecodeMetadataCacheOnDemand, &dec)))
            wic_format(dec, format, fcap);
        SAFE_RELEASE(dec);
        SAFE_RELEASE(stream);
        SAFE_RELEASE(factory);
        ok = image_decode(data, size, max_dim, out);
        if (!ok)
            rt_strcpy(err, errcap, raw && !format[0] ? "a camera's raw file: it needs Windows' Raw Image Extension "
                                                       "(Microsoft Store)"
                                   : format[0] ? "Windows can't decode it" : "not a picture Windows knows");
        *decoder = "Windows Imaging Component";
    }
    rt_free(data);
    if (ok && out->orientation > 1 && !orient(out)) {
        image_free(out);
        rt_strcpy(err, errcap, "out of memory");
        ok = false;
    }
    if (ok && !fit(out, max_dim)) {
        image_free(out);
        rt_strcpy(err, errcap, "out of memory");
        ok = false;
    }
    return ok;
}

bool image_decode_wic_rgba64(const uint8_t *data, size_t size, uint16_t **pixels, uint32_t *w, uint32_t *h,
                             char *native, size_t ncap)
{
    int frames;
    return image_decode_wic_frame(data, size, 0, pixels, w, h, native, ncap, &frames);
}

bool image_decode_wic_frame(const uint8_t *data, size_t size, int index, uint16_t **pixels, uint32_t *w, uint32_t *h,
                            char *native, size_t ncap, int *frames)
{
    *frames = 0;
    *pixels = NULL;
    *w = *h = 0;
    native[0] = 0;
    if (!size || size > 0xffffffffu)
        return false;
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    IWICComponentInfo *info = NULL;
    UINT fw = 0, fh = 0;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                  (void **)&factory);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (SUCCEEDED(hr))
        hr = IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)size);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateDecoderFromStream(factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand,
                                                        &decoder);
    UINT count = 0;
    if (SUCCEEDED(hr) && SUCCEEDED(IWICBitmapDecoder_GetFrameCount(decoder, &count)))
        *frames = (int)count;
    if (SUCCEEDED(hr))
        hr = IWICBitmapDecoder_GetFrame(decoder, (UINT)index, &frame);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameDecode_GetSize(frame, &fw, &fh);
    WICPixelFormatGUID pf = { 0 };
    if (SUCCEEDED(hr)) {
        wchar_t name[64] = { 0 };
        UINT got = 0;
        if (SUCCEEDED(IWICBitmapFrameDecode_GetPixelFormat(frame, &pf))
            && SUCCEEDED(IWICImagingFactory_CreateComponentInfo(factory, &pf, &info)))
            IWICComponentInfo_GetFriendlyName(info, ARRAY_COUNT(name), name, &got);
        rt_snprintf(native, ncap, "%ls", name);
        hr = IWICImagingFactory_CreateFormatConverter(factory, &conv);
    }
    // 16-bit grey as decoded: Windows' converter to 64bppRGBA moves a fifth of the values by 1
    bool grey16 = IsEqualGUID(&pf, &GUID_WICPixelFormat16bppGray);
    if (SUCCEEDED(hr) && !grey16)
        hr = IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat64bppRGBA,
                                            WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr) && (uint64_t)fw * fh * 8 > 0xffffffffu)
        hr = E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        *pixels = rt_alloc((size_t)fw * fh * 8);
        if (!*pixels)
            hr = E_OUTOFMEMORY;
        else if (!grey16)
            hr = IWICFormatConverter_CopyPixels(conv, NULL, fw * 8, fw * fh * 8, (BYTE *)*pixels);
        else {
            uint16_t *p = *pixels; // the grey values into the last quarter, then spread out from the front
            hr = IWICBitmapFrameDecode_CopyPixels(frame, NULL, fw * 2, fw * fh * 2, (BYTE *)(p + (size_t)fw * fh * 3));
            for (size_t i = 0; SUCCEEDED(hr) && i < (size_t)fw * fh; i++) {
                uint16_t v = p[(size_t)fw * fh * 3 + i];
                p[4 * i] = p[4 * i + 1] = p[4 * i + 2] = v;
                p[4 * i + 3] = 0xffff;
            }
            rt_strcpy(native + rt_strlen(native), ncap - rt_strlen(native), ", as decoded");
        }
    }
    SAFE_RELEASE(info);
    SAFE_RELEASE(conv);
    SAFE_RELEASE(frame);
    SAFE_RELEASE(decoder);
    SAFE_RELEASE(stream);
    SAFE_RELEASE(factory);
    if (FAILED(hr)) {
        rt_free(*pixels);
        *pixels = NULL;
        return false;
    }
    *w = fw;
    *h = fh;
    return true;
}

// One box-blur pass along rows (stride 1) or columns (stride = size) of
// size x size float pixels, 4 channels, edges clamped.
static void box_pass(const float *src, float *dst, int size, int radius, bool columns)
{
    float norm = 1.0f / (float)(2 * radius + 1);
    for (int line = 0; line < size; line++) {
        for (int c = 0; c < 4; c++) {
            float sum = 0;
            for (int k = -radius; k <= radius; k++) {
                int i = RT_CLAMP(k, 0, size - 1);
                sum += src[(columns ? i * size + line : line * size + i) * 4 + c];
            }
            for (int i = 0; i < size; i++) {
                dst[(columns ? i * size + line : line * size + i) * 4 + c] = sum * norm;
                int add = RT_MIN(i + radius + 1, size - 1), sub = RT_MAX(i - radius, 0);
                sum += src[(columns ? add * size + line : line * size + add) * 4 + c]
                     - src[(columns ? sub * size + line : line * size + sub) * 4 + c];
            }
        }
    }
}

void image_blurred(const Image *src, uint32_t size, int radius, Image *out)
{
    memset(out, 0, sizeof(*out));
    if (!src->pixels || !size)
        return;
    // Average the middle square down to size x size.
    uint32_t side = RT_MIN(src->width, src->height);
    uint32_t x0 = (src->width - side) / 2, y0 = (src->height - side) / 2;
    float *a = rt_alloc((size_t)size * size * 4 * sizeof(float));
    float *b = rt_alloc((size_t)size * size * 4 * sizeof(float));
    for (uint32_t y = 0; y < size; y++) {
        uint32_t sy0 = y0 + y * side / size, sy1 = RT_MAX(y0 + (y + 1) * side / size, sy0 + 1);
        for (uint32_t x = 0; x < size; x++) {
            uint32_t sx0 = x0 + x * side / size, sx1 = RT_MAX(x0 + (x + 1) * side / size, sx0 + 1);
            float acc[4] = { 0 };
            for (uint32_t sy = sy0; sy < sy1; sy++)
                for (uint32_t sx = sx0; sx < sx1; sx++) {
                    uint32_t p = src->pixels[(size_t)sy * src->width + sx];
                    for (int c = 0; c < 4; c++)
                        acc[c] += (float)(p >> (8 * c) & 0xff);
                }
            float n = (float)((sy1 - sy0) * (sx1 - sx0));
            for (int c = 0; c < 4; c++)
                a[(y * size + x) * 4 + c] = acc[c] / n;
        }
    }
    // Three box passes each way come close to a Gaussian.
    for (int i = 0; i < 3; i++) {
        box_pass(a, b, (int)size, radius, false);
        box_pass(b, a, (int)size, radius, true);
    }
    out->width = out->height = size;
    out->pixels = rt_alloc((size_t)size * size * 4);
    for (size_t i = 0; i < (size_t)size * size; i++) {
        uint32_t p = 0;
        for (int c = 0; c < 4; c++) {
            float v = a[i * 4 + c] + 0.5f;
            p |= (uint32_t)RT_CLAMP(v, 0.0f, 255.0f) << (8 * c);
        }
        out->pixels[i] = p;
    }
    rt_free(a);
    rt_free(b);
}

void rgb_to_hsv(float r, float g, float b, float *h, float *s, float *v)
{
    float mx = RT_MAX(r, RT_MAX(g, b)), mn = RT_MIN(r, RT_MIN(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 0 ? d / mx : 0;
    if (d <= 0)
        *h = 0;
    else if (mx == r)
        *h = (g - b) / d + (g < b ? 6.0f : 0.0f);
    else if (mx == g)
        *h = (b - r) / d + 2.0f;
    else
        *h = (r - g) / d + 4.0f;
    *h /= 6.0f;
}

void hsv_to_rgb(float h, float s, float v, float rgb[3])
{
    h = (h - (float)(int)h) * 6.0f;
    int i = (int)h;
    float f = h - (float)i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    float c[6][3] = { { v, t, p }, { q, v, p }, { p, v, t }, { p, q, v }, { t, p, v }, { v, p, q } };
    for (int k = 0; k < 3; k++)
        rgb[k] = c[i % 6][k];
}

bool image_accent(const Image *im, float rgb[3])
{
    // Sum the colours weighted by how vivid they are: saturation and value.
    float sum[3] = { 0 }, total = 0;
    size_t n = (size_t)im->width * im->height, step = RT_MAX(n / 4096, (size_t)1);
    for (size_t i = 0; i < n; i += step) {
        uint32_t p = im->pixels[i];
        float b = (float)(p & 0xff) / 255.0f, g = (float)(p >> 8 & 0xff) / 255.0f, r = (float)(p >> 16 & 0xff) / 255.0f;
        float h, s, v;
        rgb_to_hsv(r, g, b, &h, &s, &v);
        float w = s * s * v;
        sum[0] += r * w;
        sum[1] += g * w;
        sum[2] += b * w;
        total += w;
    }
    if (total < (float)(n / step) * 0.01f)
        return false; // black and white, or nearly
    float h, s, v;
    rgb_to_hsv(sum[0] / total, sum[1] / total, sum[2] / total, &h, &s, &v);
    hsv_to_rgb(h, RT_CLAMP(s * 1.3f, 0.45f, 0.85f), 1.0f, rgb);
    return true;
}
