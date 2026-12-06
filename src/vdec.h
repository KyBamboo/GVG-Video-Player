// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vdec.h - pieces shared by our native video backends (media_hevc.c,
// media_h264.c): a pool of reference-counted decode surfaces, and GPU
// decoding through the D3D11 video API (DXVA).
#pragma once
#include "rt.h"
#include <d3d11.h>
#include <d3d10.h> // ID3D10Multithread

#define VDEC_MAX_SURFACES 48

// A surface is referenced by the decoded picture buffer, the output queue,
// frames handed to the player and pictures being decoded; it is reused when
// its count drops to 0. Surfaces are GPU texture array slices or software
// frames, whichever the backend uses.
typedef struct SurfacePool {
    volatile LONG refs[VDEC_MAX_SURFACES];
    int count;
    HANDLE freed; // signalled whenever a count drops to 0
} SurfacePool;

bool pool_init(SurfacePool *p);
void pool_close(SurfacePool *p);
void pool_ref(SurfacePool *p, int i);
void pool_unref(SurfacePool *p, int i);
int pool_acquire(SurfacePool *p); // count 1, or -1 after waiting too long
int pool_free_count(const SurfacePool *p); // surfaces pool_acquire would take right away

// GPU decoding
typedef struct GpuDecoder {
    ID3D11Device *device;
    ID3D10Multithread *mt; // the render thread shares the immediate context
    ID3D11VideoDevice *vdev;
    ID3D11VideoContext *vctx;
    ID3D11VideoDecoder *decoder;
    ID3D11Texture2D *surfaces; // texture array, one slice per surface
    ID3D11VideoDecoderOutputView *views[VDEC_MAX_SURFACES];
    GUID profile;
    DXGI_FORMAT format;
} GpuDecoder;

// Get the video interfaces of `device`; false if it can't decode video.
bool gpu_open(GpuDecoder *g, ID3D11Device *device);
// Create the decoder and `surfaces` output surfaces for a profile, with a
// config whose ConfigBitstreamRaw is one of `raw` (in order of preference).
// `codec` names the format in error messages.
bool gpu_create(GpuDecoder *g, const char *codec, const GUID *profile, DXGI_FORMAT format, UINT width, UINT height,
                const UINT *raw, int raw_count, int surfaces, UINT *raw_chosen, char *err, size_t errcap);
void gpu_destroy(GpuDecoder *g); // decoder and surfaces
void gpu_close(GpuDecoder *g);   // everything

typedef struct GpuBuffer {
    D3D11_VIDEO_DECODER_BUFFER_TYPE type;
    const void *data;
    UINT size;
} GpuBuffer;

// Decode one picture into `surface` from the given buffers.
HRESULT gpu_submit(GpuDecoder *g, int surface, const GpuBuffer *buffers, int count);
