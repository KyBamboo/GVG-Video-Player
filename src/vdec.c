// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vdec.c - surface pool and D3D11 video decoding for the native backends.
#include "vdec.h"

// ---------------------------------------------------------------------------
// Surface pool

bool pool_init(SurfacePool *p)
{
    memset(p, 0, sizeof(*p));
    p->freed = CreateEventW(NULL, FALSE, FALSE, NULL);
    return p->freed != NULL;
}

void pool_close(SurfacePool *p)
{
    if (p->freed)
        CloseHandle(p->freed);
    p->freed = NULL;
}

void pool_ref(SurfacePool *p, int i)
{
    InterlockedIncrement(&p->refs[i]);
}

void pool_unref(SurfacePool *p, int i)
{
    if (InterlockedDecrement(&p->refs[i]) == 0)
        SetEvent(p->freed);
}

int pool_acquire(SurfacePool *p)
{
    for (int tries = 0; tries < 500; tries++) { // frames come back as the player shows them
        for (int i = 0; i < p->count; i++)
            if (InterlockedCompareExchange(&p->refs[i], 1, 0) == 0)
                return i;
        WaitForSingleObject(p->freed, 10);
    }
    rt_log("vdec: no free decode surface");
    return -1;
}

int pool_free_count(const SurfacePool *p)
{
    int n = 0;
    for (int i = 0; i < p->count; i++)
        n += p->refs[i] == 0;
    return n;
}

// ---------------------------------------------------------------------------
// D3D11 video decoding

bool gpu_open(GpuDecoder *g, ID3D11Device *device)
{
    g->device = device;
    ID3D11Device_AddRef(device);
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Device_GetImmediateContext(device, &ctx);
    HRESULT hr = ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&g->vdev);
    if (SUCCEEDED(hr))
        hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&g->vctx);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_QueryInterface(device, &IID_ID3D10Multithread, (void **)&g->mt);
    SAFE_RELEASE(ctx);
    return SUCCEEDED(hr);
}

void gpu_destroy(GpuDecoder *g)
{
    for (int i = 0; i < VDEC_MAX_SURFACES; i++)
        SAFE_RELEASE(g->views[i]);
    SAFE_RELEASE(g->surfaces);
    SAFE_RELEASE(g->decoder);
}

void gpu_close(GpuDecoder *g)
{
    gpu_destroy(g);
    SAFE_RELEASE(g->vctx);
    SAFE_RELEASE(g->vdev);
    SAFE_RELEASE(g->mt);
    SAFE_RELEASE(g->device);
}

bool gpu_create(GpuDecoder *g, const char *codec, const GUID *profile, DXGI_FORMAT format, UINT width, UINT height,
                const UINT *raw, int raw_count, int surfaces, UINT *raw_chosen, char *err, size_t errcap)
{
    gpu_destroy(g);
    if (!g->vdev) {
        rt_snprintf(err, errcap, "No GPU video decoding");
        return false;
    }
    g->profile = *profile;
    g->format = format;
    bool have_profile = false;
    UINT count = ID3D11VideoDevice_GetVideoDecoderProfileCount(g->vdev);
    for (UINT i = 0; i < count && !have_profile; i++) {
        GUID id;
        if (SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(g->vdev, i, &id)))
            have_profile = IsEqualGUID(&id, profile);
    }
    BOOL format_ok = FALSE;
    if (have_profile)
        ID3D11VideoDevice_CheckVideoDecoderFormat(g->vdev, profile, format, &format_ok);
    if (!format_ok) {
        rt_snprintf(err, errcap, "The GPU has no %s decoder", codec);
        return false;
    }

    D3D11_VIDEO_DECODER_DESC desc = { *profile, width, height, format };
    UINT configs = 0;
    ID3D11VideoDevice_GetVideoDecoderConfigCount(g->vdev, &desc, &configs);
    D3D11_VIDEO_DECODER_CONFIG cfg, best;
    int best_rank = raw_count;
    for (UINT i = 0; i < configs; i++) {
        if (FAILED(ID3D11VideoDevice_GetVideoDecoderConfig(g->vdev, &desc, i, &cfg)))
            continue;
        for (int k = 0; k < best_rank; k++) {
            if (cfg.ConfigBitstreamRaw == raw[k]) {
                best = cfg;
                best_rank = k;
                break;
            }
        }
    }
    HRESULT hr = best_rank < raw_count ? ID3D11VideoDevice_CreateVideoDecoder(g->vdev, &desc, &best, &g->decoder)
                                       : E_FAIL;
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Cannot create the GPU %s decoder (0x%08lx)", codec, (unsigned long)hr);
        return false;
    }
    if (raw_chosen)
        *raw_chosen = best.ConfigBitstreamRaw;

    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = (width + 127) & ~127u; // some drivers need 128-aligned decode surfaces
    td.Height = (height + 127) & ~127u;
    td.MipLevels = 1;
    td.ArraySize = (UINT)surfaces;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DECODER;
    hr = ID3D11Device_CreateTexture2D(g->device, &td, NULL, &g->surfaces);
    for (int i = 0; i < surfaces && SUCCEEDED(hr); i++) {
        D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC vd = { 0 };
        vd.DecodeProfile = *profile;
        vd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
        vd.Texture2D.ArraySlice = (UINT)i;
        hr = ID3D11VideoDevice_CreateVideoDecoderOutputView(g->vdev, (ID3D11Resource *)g->surfaces, &vd, &g->views[i]);
    }
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Cannot allocate decode surfaces (0x%08lx)", (unsigned long)hr);
        gpu_destroy(g);
        return false;
    }
    return true;
}

static HRESULT put_buffer(GpuDecoder *g, const GpuBuffer *b, D3D11_VIDEO_DECODER_BUFFER_DESC *desc)
{
    void *ptr = NULL;
    UINT cap = 0;
    HRESULT hr = ID3D11VideoContext_GetDecoderBuffer(g->vctx, g->decoder, b->type, &cap, &ptr);
    if (FAILED(hr))
        return hr;
    if (b->size > cap) {
        ID3D11VideoContext_ReleaseDecoderBuffer(g->vctx, g->decoder, b->type);
        rt_log("vdec: buffer type %d too small (%u < %u)", (int)b->type, cap, b->size);
        return E_OUTOFMEMORY;
    }
    memcpy(ptr, b->data, b->size);
    ID3D11VideoContext_ReleaseDecoderBuffer(g->vctx, g->decoder, b->type);
    memset(desc, 0, sizeof(*desc));
    desc->BufferType = b->type;
    desc->DataSize = b->size;
    return S_OK;
}

// BeginFrame..EndFrame runs under the device lock so the render thread's
// calls on the shared immediate context can't interleave.
HRESULT gpu_submit(GpuDecoder *g, int surface, const GpuBuffer *buffers, int count)
{
    HRESULT hr;
    for (int tries = 0;; tries++) {
        ID3D10Multithread_Enter(g->mt);
        hr = ID3D11VideoContext_DecoderBeginFrame(g->vctx, g->decoder, g->views[surface], 0, NULL);
        if (hr != E_PENDING || tries > 200)
            break;
        ID3D10Multithread_Leave(g->mt);
        Sleep(1); // the GPU is still busy with earlier pictures
    }
    if (FAILED(hr)) {
        ID3D10Multithread_Leave(g->mt);
        return hr;
    }
    D3D11_VIDEO_DECODER_BUFFER_DESC desc[8];
    for (int i = 0; i < count && i < 8 && SUCCEEDED(hr); i++)
        hr = put_buffer(g, &buffers[i], &desc[i]);
    if (SUCCEEDED(hr))
        hr = ID3D11VideoContext_SubmitDecoderBuffers(g->vctx, g->decoder, (UINT)count, desc);
    HRESULT end = ID3D11VideoContext_DecoderEndFrame(g->vctx, g->decoder);
    ID3D10Multithread_Leave(g->mt);
    return FAILED(hr) ? hr : end;
}
