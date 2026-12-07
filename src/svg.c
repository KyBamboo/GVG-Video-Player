// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svg.c - SVG drawings (and .svgz, gzip-compressed), drawn by Windows' Direct2D (its SVG documents, Windows 10 1703
// and later) into a bitmap: at the drawing's own size (the root element's width and height, in any of SVG's units,
// else its viewBox's, else 300 x 150), scaled up to 1024 pixels on its longer side if smaller (vectors stay sharp
// when the viewer enlarges them) and down to 4096 if larger. Direct2D draws a static subset of SVG: no text, script
// or animation.
//
// Direct2D's interfaces are C++ ones (MinGW's C declarations stop short of ID2D1DeviceContext5, the one with SVG
// documents, and the Windows SDK's give no C ones): the methods used here are called through their vtables, at the
// places both sets of declarations give them (ID2D1Factory: IUnknown 3, then CreateWicBitmapRenderTarget 13;
// ID2D1RenderTarget: IUnknown 3, ID2D1Resource 1, then SetTransform 30, Clear 47, BeginDraw 48, EndDraw 49 of its 53;
// ID2D1DeviceContext 35 more, 1: 3, 2: 11, 3: 2, 4: 7, then ID2D1DeviceContext5's CreateSvgDocument 115 and
// DrawSvgDocument 116).
#include "svg.h"
#include "inflate.h"
#include <shlwapi.h> // (SHCreateMemStream; before d2d1.h, which upsets it)
#include <d2d1.h>
#include <wincodec.h>

enum { VT_CREATE_WIC_TARGET = 13, VT_SET_TRANSFORM = 30, VT_CLEAR = 47, VT_BEGIN_DRAW = 48, VT_END_DRAW = 49,
       VT_CREATE_SVG_DOCUMENT = 115, VT_DRAW_SVG_DOCUMENT = 116 };

#define VT(obj, index, type) ((type)((*(void ***)(obj))[index]))

static const GUID iid_factory = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };
static const GUID iid_dc5 = { 0x7836d248, 0x68cc, 0x4df6, { 0xb9, 0xe8, 0xde, 0x99, 0x1b, 0xf6, 0x2e, 0xb7 } };
static const GUID clsid_wic = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID iid_wic = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
static const GUID fmt_pbgra = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10 } };

static bool space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// where an "<svg" element starts in the first n bytes (after a byte order mark, an XML declaration, comments...)
static const uint8_t *find_svg(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i + 5 <= n; i++)
        if (p[i] == '<' && p[i + 1] == 's' && p[i + 2] == 'v' && p[i + 3] == 'g'
            && (space(p[i + 4]) || p[i + 4] == '>' || p[i + 4] == '/'))
            return p + i;
    return NULL;
}

bool svg_is(const uint8_t *data, size_t size)
{
    if (size >= 3 && data[0] == 0x1f && data[1] == 0x8b && data[2] == 8)
        return true; // (gzip: an .svgz, it's seen once it's inflated)
    size_t i = 0;
    if (size >= 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf)
        i = 3;
    while (i < size && space(data[i]))
        i++;
    return i < size && data[i] == '<' && find_svg(data + i, RT_MIN(size - i, (size_t)8192)) != NULL;
}

// gzip (RFC 1952) around DEFLATE: the inflated data, or NULL
static uint8_t *gunzip(const uint8_t *d, size_t n, size_t *len)
{
    if (n < 18 || d[0] != 0x1f || d[1] != 0x8b || d[2] != 8)
        return NULL;
    int flags = d[3];
    size_t p = 10;
    if (flags & 4) { // FEXTRA
        if (p + 2 > n)
            return NULL;
        p += 2 + (size_t)(d[p] | d[p + 1] << 8);
    }
    for (int k = 0; k < 2; k++) // FNAME, FCOMMENT
        if (flags & (8 << k)) {
            while (p < n && d[p])
                p++;
            p++;
        }
    if (flags & 2) // FHCRC
        p += 2;
    if (p >= n)
        return NULL;
    uint8_t *out = NULL;
    size_t cap = 0;
    *len = 0;
    if (!inflate_data(d + p, n - p, false, &out, &cap, len, (size_t)64 << 20) && !*len) {
        rt_free(out);
        return NULL;
    }
    return out;
}

// a length attribute in pixels (SVG's units: px, pt, pc, mm, cm, in, em, ex); 0 if absent, a percentage or broken
static double length(const char *v)
{
    double x = 0, scale = 1;
    bool digits = false;
    while (*v == ' ')
        v++;
    while (*v >= '0' && *v <= '9')
        x = x * 10 + (*v++ - '0'), digits = true;
    if (*v == '.') {
        v++;
        while (*v >= '0' && *v <= '9')
            x = x * 10 + (*v++ - '0'), scale *= 10, digits = true;
    }
    if (!digits)
        return 0;
    x /= scale;
    while (*v == ' ')
        v++;
    if (*v == '%')
        return 0;
    if (v[0] == 'p' && v[1] == 't')
        x *= 96.0 / 72;
    else if (v[0] == 'p' && v[1] == 'c')
        x *= 16;
    else if (v[0] == 'm' && v[1] == 'm')
        x *= 96 / 25.4;
    else if (v[0] == 'c' && v[1] == 'm')
        x *= 96 / 2.54;
    else if (v[0] == 'i' && v[1] == 'n')
        x *= 96;
    else if (v[0] == 'e' && v[1] == 'm')
        x *= 16;
    else if (v[0] == 'e' && v[1] == 'x')
        x *= 8;
    return x;
}

// the root element's attribute name="..." (or '...') into out
static bool attribute(const uint8_t *tag, const uint8_t *end, const char *name, char *out, size_t cap)
{
    size_t nl = rt_strlen(name);
    for (const uint8_t *p = tag; p + nl + 2 < end && *p != '>'; p++) {
        if (!space(p[-1]) || memcmp(p, name, nl))
            continue;
        const uint8_t *q = p + nl;
        while (q < end && space(*q))
            q++;
        if (q >= end || *q != '=')
            continue;
        q++;
        while (q < end && space(*q))
            q++;
        if (q >= end || (*q != '"' && *q != '\''))
            continue;
        uint8_t quote = *q++;
        size_t k = 0;
        while (q < end && *q != quote && k + 1 < cap)
            out[k++] = (char)*q++;
        out[k] = 0;
        return true;
    }
    return false;
}

static void intrinsic(const uint8_t *xml, size_t n, double *w, double *h)
{
    *w = *h = 0;
    const uint8_t *tag = find_svg(xml, n);
    if (!tag)
        return;
    const uint8_t *end = xml + n;
    char v[96];
    if (attribute(tag + 4, end, "width", v, sizeof(v)))
        *w = length(v);
    if (attribute(tag + 4, end, "height", v, sizeof(v)))
        *h = length(v);
    double vb[4] = { 0, 0, 0, 0 };
    if (attribute(tag + 4, end, "viewBox", v, sizeof(v))) {
        const char *s = v;
        for (int k = 0; k < 4; k++) {
            while (*s == ' ' || *s == ',')
                s++;
            bool neg = *s == '-';
            if (neg || *s == '+')
                s++;
            vb[k] = length(s);
            if (neg)
                vb[k] = -vb[k];
            while (*s && *s != ' ' && *s != ',')
                s++;
        }
    }
    if (*w <= 0 && *h <= 0 && vb[2] > 0 && vb[3] > 0)
        *w = vb[2], *h = vb[3];
    else if (*w <= 0 && *h > 0 && vb[2] > 0 && vb[3] > 0)
        *w = *h * vb[2] / vb[3];
    else if (*h <= 0 && *w > 0 && vb[2] > 0 && vb[3] > 0)
        *h = *w * vb[3] / vb[2];
    if (*w <= 0)
        *w = 300;
    if (*h <= 0)
        *h = 150;
}

bool svg_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    size_t xlen = size;
    uint8_t *inflated = NULL;
    const uint8_t *xml = data;
    bool gz = size >= 2 && data[0] == 0x1f && data[1] == 0x8b;
    if (gz) {
        if (!(inflated = gunzip(data, size, &xlen)) || !svg_is(inflated, xlen)) {
            rt_free(inflated);
            rt_strcpy(err, errcap, "a gzip file that isn't an SVG drawing");
            return false;
        }
        xml = inflated;
    }
    double w, h;
    intrinsic(xml, xlen, &w, &h);
    double longer = w > h ? w : h, s = longer < 1024 ? 1024 / longer : longer > 4096 ? 4096 / longer : 1;
    uint32_t pw = (uint32_t)(w * s + 0.5), ph = (uint32_t)(h * s + 0.5);
    if (!pw)
        pw = 1;
    if (!ph)
        ph = 1;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED); // (Direct2D's and WIC's objects are COM's)
    IUnknown *factory = NULL, *rt = NULL; // (ID2D1Factory, ID2D1RenderTarget)
    IWICImagingFactory *wic = NULL;
    IWICBitmap *bmp = NULL;
    IUnknown *dc5 = NULL, *doc = NULL;
    IStream *stream = NULL;
    bool ok = false;
    const char *why = "";
    D2D1_RENDER_TARGET_PROPERTIES props = { D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                            { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED }, 96, 96,
                                            D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT };
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &iid_factory, NULL, (void **)&factory))
        || FAILED(CoCreateInstance(&clsid_wic, NULL, CLSCTX_INPROC_SERVER, &iid_wic, (void **)&wic))
        || FAILED(IWICImagingFactory_CreateBitmap(wic, pw, ph, &fmt_pbgra, WICBitmapCacheOnLoad, &bmp))
        || FAILED(VT(factory, VT_CREATE_WIC_TARGET, HRESULT (STDMETHODCALLTYPE *)(IUnknown *, IWICBitmap *,
                                                                                  const D2D1_RENDER_TARGET_PROPERTIES *,
                                                                                  IUnknown **))(factory, bmp, &props,
                                                                                                 &rt))) {
        why = "Direct2D won't start";
    } else if (FAILED(IUnknown_QueryInterface(rt, &iid_dc5, (void **)&dc5))) {
        why = "this Windows has no SVG renderer (Direct2D's came with Windows 10 1703)";
    } else if (!(stream = SHCreateMemStream(xml, (UINT)xlen))) {
        why = "out of memory";
    } else {
        D2D1_SIZE_F viewport = { (float)w, (float)h };
        if (FAILED(VT(dc5, VT_CREATE_SVG_DOCUMENT, HRESULT (STDMETHODCALLTYPE *)(IUnknown *, IStream *, D2D1_SIZE_F,
                                                                                IUnknown **))(dc5, stream, viewport,
                                                                                              &doc))) {
            why = "Direct2D can't read the drawing (broken, or beyond what it draws)";
        } else {
            D2D1_COLOR_F clear = { 0, 0, 0, 0 };
            float scale[6] = { (float)s, 0, 0, (float)s, 0, 0 };
            D2D1_MATRIX_3X2_F m;
            memcpy(&m, scale, sizeof(m));
            VT(rt, VT_BEGIN_DRAW, void (STDMETHODCALLTYPE *)(IUnknown *))(rt);
            VT(rt, VT_CLEAR, void (STDMETHODCALLTYPE *)(IUnknown *, const D2D1_COLOR_F *))(rt, &clear);
            VT(rt, VT_SET_TRANSFORM, void (STDMETHODCALLTYPE *)(IUnknown *, const D2D1_MATRIX_3X2_F *))(rt, &m);
            VT(dc5, VT_DRAW_SVG_DOCUMENT, void (STDMETHODCALLTYPE *)(IUnknown *, IUnknown *))(dc5, doc);
            if (FAILED(VT(rt, VT_END_DRAW, HRESULT (STDMETHODCALLTYPE *)(IUnknown *, UINT64 *, UINT64 *))(rt, NULL,
                                                                                                          NULL)))
                why = "Direct2D couldn't draw it";
            else if (!raster_alloc(out, pw, ph, 8))
                why = "too big";
            else if (FAILED(IWICBitmap_CopyPixels(bmp, NULL, pw * 4, pw * ph * 4, out->pixels)))
                why = "the drawing couldn't be read back";
            else
                ok = true;
        }
    }
    if (ok) { // premultiplied BGRA to straight RGBA
        uint8_t *p = out->pixels;
        for (size_t i = 0; i < (size_t)pw * ph; i++, p += 4) {
            uint32_t b = p[0], g = p[1], r = p[2], a = p[3];
            if (a && a < 255)
                r = (r * 255 + a / 2) / a, g = (g * 255 + a / 2) / a, b = (b * 255 + a / 2) / a;
            p[0] = (uint8_t)(r > 255 ? 255 : r), p[1] = (uint8_t)(g > 255 ? 255 : g), p[2] = (uint8_t)(b > 255 ? 255 : b);
        }
        out->alpha = true;
        rt_snprintf(out->what, sizeof(out->what), "SVG%s (%.0f x %.0f, drawn at %u x %u)", gz ? "Z" : "", w, h, pw, ph);
    } else {
        raster_free(out);
        rt_strcpy(err, errcap, why);
    }
    SAFE_RELEASE(doc);
    SAFE_RELEASE(stream);
    SAFE_RELEASE(dc5);
    SAFE_RELEASE(rt);
    SAFE_RELEASE(bmp);
    SAFE_RELEASE(wic);
    SAFE_RELEASE(factory);
    if (SUCCEEDED(co))
        CoUninitialize();
    rt_free(inflated);
    return ok;
}
