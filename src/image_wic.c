// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// image_wic.c - a picture decoded by the Windows Imaging Component, and a file read whole. See image.h. (Apart from
// image.c so that the thumbnail DLL, thumbs.c, can do without our own decoders.)
#include "image.h"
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
