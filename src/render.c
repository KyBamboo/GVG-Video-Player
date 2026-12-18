// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// render.c - Direct3D 11 presentation. See render.h.
#include "render.h"
#include "icc.h" // (half floats)
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <d3d10.h> // ID3D10Multithread
#include <wincodec.h>

static const char shader_src[] =
    "cbuffer Params : register(b0) {\n"
    "    float4 dst;   // x0 y0 x1 y1 in clip space\n"
    "    float4 src;   // u0 v0 u1 v1\n"
    "    float4 m0, m1, m2; // YUV -> RGB rows\n"
    "    float4 color; // premultiplied\n"
    "    float4 rot;   // x: quarter turns clockwise of the texture on the quad\n"
    "    float4 g0, g1, g2; // video colour (ps_yuv_hdr): its primaries to BT.709's, rows\n"
    "    float4 hdr;   // x: 1 PQ, 2 HLG, 3 SDR (BT.1886) in other primaries; y: peak, z: the top it's tone-mapped to\n"
    "                  // (in reference whites); w: 1 wide colour out (sRGB's curve, extended), 0 SDR (clipped)\n"
    "};\n"
    "Texture2D t0 : register(t0);\n"
    "Texture2D t1 : register(t1);\n"
    "SamplerState s0 : register(s0);\n"
    "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; float2 q : TEXCOORD1; };\n"
    "V vs_main(uint id : SV_VertexID) {\n"
    "    float2 t = float2(id & 1, id >> 1);\n"
    "    V o;\n"
    "    o.pos = float4(lerp(dst.x, dst.z, t.x), lerp(dst.y, dst.w, t.y), 0, 1);\n"
    "    // Turning the picture clockwise: which texture corner lands on quad corner t.\n"
    "    float2 s = t;\n"
    "    if (rot.x == 1) s = float2(t.y, 1 - t.x);\n"
    "    else if (rot.x == 2) s = 1 - t;\n"
    "    else if (rot.x == 3) s = float2(1 - t.y, t.x);\n"
    "    o.uv = lerp(src.xy, src.zw, s);\n"
    "    o.q = t;\n"
    "    return o;\n"
    "}\n"
    "float4 ps_yuv(V i) : SV_Target {\n"
    "    float4 yuv = float4(t0.Sample(s0, i.uv).r, t1.Sample(s0, i.uv).rg, 1);\n"
    "    return float4(saturate(float3(dot(m0, yuv), dot(m1, yuv), dot(m2, yuv))), 1);\n"
    "}\n"
    "// HDR and wide-gamut video. PQ (ST 2084's EOTF) and HLG (BT.2100's inverse OETF, its OOTF at 1000 cd/m2) as\n"
    "// multiples of 203 cd/m2 (BT.2408's reference white); SDR as BT.1886's gamma 2.4. To BT.709's primaries, HDR\n"
    "// tone-mapped per channel as pictures are (icc.c: unchanged to 0.75 of the top, rolled off from there so the\n"
    "// peak reaches it), then for the display: SDR (sRGB's curve; SDR video's own, 1/2.4, as it has always gone\n"
    "// out) clipped, or for wide colour the same unclipped.\n"
    "float3 pq_eotf(float3 e) {\n"
    "    float3 p = pow(max(e, 0), 1 / 78.84375);\n"
    "    return pow(max(p - 0.8359375, 0) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125) * (10000.0 / 203.0);\n"
    "}\n"
    "float3 hlg_inv(float3 e) { return e <= 0.5 ? e * e / 3 : (exp((e - 0.55991073) / 0.17883277) + 0.28466892) / 12; }\n"
    "float3 tone3(float3 x, float peak, float top) {\n"
    "    float k = 0.75 * top;\n"
    "    if (peak <= top) return x;\n"
    "    float3 t = (x - k) / (top - k);\n"
    "    float T = (peak - k) / (top - k);\n"
    "    return x <= k ? x : k + (top - k) * t * (1 + t / (T * T)) / (1 + t);\n"
    "}\n"
    "float3 srgb_enc(float3 l) { float3 a = abs(l); return sign(l) * (a <= 0.0031308 ? a * 12.92 : 1.055 * pow(a, 1 / 2.4) - 0.055); }\n"
    "float4 ps_yuv_hdr(V i) : SV_Target {\n"
    "    float4 yuv = float4(t0.Sample(s0, i.uv).r, t1.Sample(s0, i.uv).rg, 1);\n"
    "    float3 e = saturate(float3(dot(m0, yuv), dot(m1, yuv), dot(m2, yuv))), l;\n"
    "    if (hdr.x == 1) l = pq_eotf(e);\n"
    "    else if (hdr.x == 2) {\n"
    "        l = hlg_inv(e);\n"
    "        l *= (1000.0 / 203.0) * pow(max(dot(l, float3(0.2627, 0.6780, 0.0593)), 1e-9), 0.2);\n"
    "    } else l = pow(e, 2.4);\n"
    "    l = float3(dot(g0.xyz, l), dot(g1.xyz, l), dot(g2.xyz, l));\n"
    "    if (hdr.x == 3) {\n"
    "        float3 a = hdr.w > 0 ? abs(l) : saturate(l);\n"
    "        return float4(sign(l) * pow(a, 1 / 2.4), 1);\n"
    "    }\n"
    "    l = clamp(tone3(l, hdr.y, hdr.z), -hdr.z, hdr.z); // (light past the peak it says it has: within the top)\n"
    "    return float4(srgb_enc(hdr.w > 0 ? l : saturate(l)), 1);\n"
    "}\n"
    "float4 ps_rgb(V i) : SV_Target { return float4(t0.Sample(s0, i.uv).rgb, 1); }\n"
    "float4 ps_solid(V i) : SV_Target { return color; }\n"
    "float4 ps_mask(V i) : SV_Target { return color * t0.Sample(s0, i.uv).r; }\n"
    "// Shapes filling the quad; d > 0 inside, antialiased over one pixel.\n"
    "float4 ps_triangle(V i) : SV_Target {\n"
    "    float d = min(i.uv.y - 0.5 * i.uv.x, 1.0 - 0.5 * i.uv.x - i.uv.y);\n"
    "    return color * saturate(d / fwidth(d) + 0.5);\n"
    "}\n"
    "float4 ps_ellipse(V i) : SV_Target {\n"
    "    float d = 1.0 - length(i.uv * 2.0 - 1.0);\n"
    "    return color * saturate(d / fwidth(d) + 0.5);\n"
    "}\n"
    "// A rounded rectangle centred in the quad: rot.y corner radius, rot.zw its\n"
    "// size, m0.x edge softness, m0.yz the quad's size (pixels). Coverage 0..1.\n"
    "float rrect(float2 q) {\n"
    "    float2 d = abs(q - 0.5) * m0.yz - (rot.zw * 0.5 - rot.y);\n"
    "    float dist = length(max(d, 0)) + min(max(d.x, d.y), 0) - rot.y;\n"
    "    return saturate(0.5 - dist / max(m0.x, 1));\n"
    "}\n"
    "float4 ps_rrect(V i) : SV_Target { return color * rrect(i.q); }\n"
    "float4 ps_image(V i) : SV_Target { return t0.Sample(s0, i.uv) * color.a * rrect(i.q); }\n"
    "// A checkerboard: m0.xy its two greys, m1.xy its top left (window pixels), m1.z the squares' size\n"
    "float4 ps_checks(V i) : SV_Target {\n"
    "    float2 c = floor((i.pos.xy - m1.xy) / m1.z);\n"
    "    return float4((frac((c.x + c.y) * 0.5) < 0.25 ? m0.x : m0.y).xxx, 1);\n"
    "}\n"
    "// Wide colour: the frame drawn (t0: half floats, sRGB-encoded, beyond 0..1 where it goes) as scRGB, linear with\n"
    "// SDR white at m0.x. sRGB's curve, extended: mirrored below 0, carried on above 1.\n"
    "float3 srgb_dec(float3 e) { float3 a = abs(e); return sign(e) * (a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4)); }\n"
    "float4 ps_scrgb(V i) : SV_Target { return float4(srgb_dec(t0.Load(int3(i.pos.xy, 0)).rgb) * m0.x, 1); }\n"
    "// Deinterlacing a plane (t0; t1 the frame before), sample by sample: the lines of the field shown second\n"
    "// (rot.x: 1 the odd ones) are kept where they lie between the lines around them (within m0.y), or where\n"
    "// all three match the frame before (within m0.z; rot.y: there is one), else they become their average.\n"
    "// rot.z: the plane's height.\n"
    "float4 ps_deint(V i) : SV_Target {\n"
    "    int2 p = int2(i.pos.xy);\n"
    "    float4 c = t0.Load(int3(p, 0));\n"
    "    if ((p.y & 1) != (int)rot.x) return c;\n"
    "    int h = (int)rot.z, ya = p.y > 0 ? p.y - 1 : p.y + 1, yb = p.y + 1 < h ? p.y + 1 : p.y - 1;\n"
    "    float4 a = t0.Load(int3(p.x, ya, 0)), b = t0.Load(int3(p.x, yb, 0));\n"
    "    bool4 keep = c >= min(a, b) - m0.y && c <= max(a, b) + m0.y;\n"
    "    if (rot.y > 0) {\n"
    "        float4 pa = t1.Load(int3(p.x, ya, 0)), pc = t1.Load(int3(p, 0)), pb = t1.Load(int3(p.x, yb, 0));\n"
    "        keep = keep || (abs(c - pc) <= m0.z && abs(a - pa) <= m0.z && abs(b - pb) <= m0.z);\n"
    "    }\n"
    "    return keep ? c : (a + b) * 0.5;\n"
    "}\n";

typedef struct Params {
    float dst[4];
    float src[4];
    float m[3][4];
    float color[4];
    float rot[4];
    float g[3][4];
    float hdr[4];
} Params;

// ---------------------------------------------------------------------------
// Setup

static HRESULT compile(const char *entry, const char *profile, ID3DBlob **out)
{
    ID3DBlob *errors = NULL;
    HRESULT hr = D3DCompile(shader_src, sizeof(shader_src) - 1, "gvg", NULL, NULL, entry, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
    if (FAILED(hr) && errors)
        rt_log("render: shader %s: %s", entry, (const char *)ID3D10Blob_GetBufferPointer(errors));
    SAFE_RELEASE(errors);
    return hr;
}

static HRESULT create_ps(Renderer *r, const char *entry, ID3D11PixelShader **out)
{
    ID3DBlob *blob = NULL;
    HRESULT hr = compile(entry, "ps_4_0", &blob);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(r->device, ID3D10Blob_GetBufferPointer(blob),
                                            ID3D10Blob_GetBufferSize(blob), NULL, out);
    SAFE_RELEASE(blob);
    return hr;
}

static bool create_rtv(Renderer *r)
{
    ID3D11Texture2D *bb = NULL;
    if (FAILED(IDXGISwapChain2_GetBuffer(r->swapchain, 0, &IID_ID3D11Texture2D, (void **)&bb)))
        return false;
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(bb, &d);
    r->width = d.Width;
    r->height = d.Height;
    HRESULT hr = ID3D11Device_CreateRenderTargetView(r->device, (ID3D11Resource *)bb, NULL, &r->rtv);
    ID3D11Texture2D_Release(bb);
    return SUCCEEDED(hr);
}

static HRESULT create_device(Renderer *r)
{
    static const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
    };
    static const struct { D3D_DRIVER_TYPE type; UINT flags; } tries[] = {
        { D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT },
        { D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_BGRA_SUPPORT },
        { D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_BGRA_SUPPORT },
    };
    HRESULT hr = E_FAIL;
    for (size_t i = 0; i < ARRAY_COUNT(tries); i++) {
        D3D_FEATURE_LEVEL got;
        hr = D3D11CreateDevice(NULL, tries[i].type, NULL, tries[i].flags, levels, ARRAY_COUNT(levels),
                               D3D11_SDK_VERSION, &r->device, &got, &r->ctx);
        if (SUCCEEDED(hr)) {
            rt_log("render: D3D11 %s device, feature level %x%s", i < 2 ? "hardware" : "WARP", (unsigned)got,
                   (tries[i].flags & D3D11_CREATE_DEVICE_VIDEO_SUPPORT) ? ", video" : "");
            break;
        }
    }
    if (FAILED(hr))
        return hr;

    // Media Foundation decodes on this device from its own threads.
    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(r->device, &IID_ID3D10Multithread, (void **)&mt))) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
    return S_OK;
}

static HRESULT create_swapchain(Renderer *r)
{
    IDXGIDevice1 *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *sc = NULL;
    HRESULT hr = ID3D11Device_QueryInterface(r->device, &IID_IDXGIDevice1, (void **)&dxgi_device);
    if (SUCCEEDED(hr))
        hr = IDXGIDevice1_GetAdapter(dxgi_device, &adapter);
    if (SUCCEEDED(hr))
        hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    if (SUCCEEDED(hr)) {
        DXGI_SWAP_CHAIN_DESC1 d = { 0 };
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 2;
        d.Scaling = DXGI_SCALING_STRETCH;
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)r->device, r->hwnd, &d, NULL, NULL, &sc);
        if (FAILED(hr)) { // pre-Windows 10
            d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)r->device, r->hwnd, &d, NULL, NULL, &sc);
        }
    }
    if (SUCCEEDED(hr))
        hr = IDXGISwapChain1_QueryInterface(sc, &IID_IDXGISwapChain2, (void **)&r->swapchain);
    if (SUCCEEDED(hr)) {
        IDXGISwapChain2_SetMaximumFrameLatency(r->swapchain, 1);
        r->waitable = IDXGISwapChain2_GetFrameLatencyWaitableObject(r->swapchain);
        IDXGIFactory2_MakeWindowAssociation(factory, r->hwnd, DXGI_MWA_NO_ALT_ENTER);
    }
    SAFE_RELEASE(sc);
    SAFE_RELEASE(factory);
    SAFE_RELEASE(adapter);
    SAFE_RELEASE(dxgi_device);
    return hr;
}

bool renderer_init(Renderer *r, HWND hwnd, char *err, size_t errcap)
{
    memset(r, 0, sizeof(*r));
    r->hwnd = hwnd;
    HRESULT hr = create_device(r);
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Direct3D 11 is not available (0x%08lx)", (unsigned long)hr);
        return false;
    }
    hr = create_swapchain(r);
    if (FAILED(hr) || !create_rtv(r)) {
        rt_snprintf(err, errcap, "Cannot create the swap chain (0x%08lx)", (unsigned long)hr);
        return false;
    }

    ID3DBlob *blob = NULL;
    hr = compile("vs_main", "vs_4_0", &blob);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateVertexShader(r->device, ID3D10Blob_GetBufferPointer(blob),
                                             ID3D10Blob_GetBufferSize(blob), NULL, &r->vs);
    SAFE_RELEASE(blob);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_yuv", &r->ps_yuv);
    if (SUCCEEDED(hr) && FAILED(create_ps(r, "ps_deint", &r->ps_deint)))
        r->ps_deint = NULL; // (interlaced frames are then shown woven)
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_rgb", &r->ps_rgb);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_solid", &r->ps_solid);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_mask", &r->ps_mask);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_triangle", &r->ps_triangle);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_ellipse", &r->ps_ellipse);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_rrect", &r->ps_rrect);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_image", &r->ps_image);
    if (SUCCEEDED(hr))
        hr = create_ps(r, "ps_checks", &r->ps_checks);
    if (SUCCEEDED(hr) && FAILED(create_ps(r, "ps_scrgb", &r->ps_scrgb)))
        r->wide_failed = true; // (no wide colour then)
    if (SUCCEEDED(hr) && FAILED(create_ps(r, "ps_yuv_hdr", &r->ps_yuv_hdr)))
        r->ps_yuv_hdr = NULL; // (HDR video then as SDR's)
    r->headroom = 1;
    if (FAILED(hr)) {
        rt_snprintf(err, errcap, "Shader compilation failed (0x%08lx)", (unsigned long)hr);
        return false;
    }

    D3D11_BUFFER_DESC bd = { 0 };
    bd.ByteWidth = sizeof(Params);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(r->device, &bd, NULL, &r->cb);

    D3D11_SAMPLER_DESC sd = { 0 };
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(r->device, &sd, &r->sampler);

    D3D11_BLEND_DESC bld = { 0 };
    bld.RenderTarget[0].BlendEnable = TRUE;
    bld.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(r->device, &bld, &r->blend);

    D3D11_RASTERIZER_DESC rd = { 0 };
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(r->device, &rd, &r->raster);

    r->text_dc = CreateCompatibleDC(NULL);
    return r->cb && r->sampler && r->blend && r->raster;
}

static void release_deint(Renderer *r)
{
    for (int i = 0; i < 2; i++) {
        SAFE_RELEASE(r->deint_srv[i]);
        SAFE_RELEASE(r->deint_rtv[i]);
        SAFE_RELEASE(r->deint_tex[i]);
        SAFE_RELEASE(r->prev_srv[i]);
    }
    SAFE_RELEASE(r->prev_tex);
    r->have_prev = false;
}

static void release_frame_texture(Renderer *r)
{
    release_deint(r);
    SAFE_RELEASE(r->frame_srv[0]);
    SAFE_RELEASE(r->frame_srv[1]);
    for (size_t i = 0; i < ARRAY_COUNT(r->frame_staging); i++)
        SAFE_RELEASE(r->frame_staging[i]);
    SAFE_RELEASE(r->frame_tex);
    r->has_frame = false;
}

static void release_enc_target(Renderer *r)
{
    SAFE_RELEASE(r->enc_srv);
    SAFE_RELEASE(r->enc_rtv);
    SAFE_RELEASE(r->enc_tex);
}

// The frame's half-float target for wide colour, at the swap chain's size
static bool create_enc_target(Renderer *r)
{
    release_enc_target(r);
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = r->width;
    td.Height = r->height;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(ID3D11Device_CreateTexture2D(r->device, &td, NULL, &r->enc_tex)) ||
        FAILED(ID3D11Device_CreateRenderTargetView(r->device, (ID3D11Resource *)r->enc_tex, NULL, &r->enc_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->enc_tex, NULL, &r->enc_srv))) {
        release_enc_target(r);
        return false;
    }
    return true;
}

// The swap chain's buffers as scRGB half floats (wide) or 8-bit sRGB, and their colour space
static HRESULT set_format(Renderer *r, bool wide)
{
    ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 0, NULL, NULL);
    SAFE_RELEASE(r->rtv);
    release_enc_target(r);
    ID3D11DeviceContext_Flush(r->ctx);
    HRESULT hr = IDXGISwapChain2_ResizeBuffers(r->swapchain, 0, r->width, r->height,
                                               wide ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM,
                                               DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    IDXGISwapChain3 *sc3 = NULL;
    if (SUCCEEDED(hr))
        hr = IDXGISwapChain2_QueryInterface(r->swapchain, &IID_IDXGISwapChain3, (void **)&sc3);
    if (SUCCEEDED(hr)) {
        DXGI_COLOR_SPACE_TYPE cs = wide ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        UINT support = 0;
        if (wide && (FAILED(IDXGISwapChain3_CheckColorSpaceSupport(sc3, cs, &support)) ||
                     !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)))
            hr = E_NOTIMPL;
        if (SUCCEEDED(hr))
            hr = IDXGISwapChain3_SetColorSpace1(sc3, cs);
    }
    SAFE_RELEASE(sc3);
    if (!create_rtv(r) && SUCCEEDED(hr))
        hr = E_FAIL;
    if (SUCCEEDED(hr) && wide && !create_enc_target(r))
        hr = E_OUTOFMEMORY;
    return hr;
}

bool renderer_set_wide(Renderer *r, bool on, float sdr_white)
{
    r->sdr_white = sdr_white > 0 ? sdr_white : 1.0f;
    if (r->wide_failed)
        on = false;
    if (on == r->wide || !r->swapchain)
        return r->wide;
    HRESULT hr = set_format(r, on);
    if (FAILED(hr) && on) {
        rt_log("render: no scRGB swap chain (0x%08lx): pictures shown in sRGB", (unsigned long)hr);
        r->wide_failed = true;
        set_format(r, false);
        r->wide = false;
        return false;
    }
    r->wide = on;
    rt_log("render: swap chain %s", on ? "scRGB (half floats), for wide colour" : "8-bit sRGB");
    return on;
}

void renderer_shutdown(Renderer *r)
{
    release_frame_texture(r);
    release_enc_target(r);
    SAFE_RELEASE(r->ps_scrgb);
    SAFE_RELEASE(r->ps_yuv_hdr);
    if (r->text_dc)
        DeleteDC(r->text_dc);
    SAFE_RELEASE(r->raster);
    SAFE_RELEASE(r->blend);
    SAFE_RELEASE(r->sampler);
    SAFE_RELEASE(r->cb);
    SAFE_RELEASE(r->ps_checks);
    SAFE_RELEASE(r->ps_image);
    SAFE_RELEASE(r->ps_rrect);
    SAFE_RELEASE(r->ps_ellipse);
    SAFE_RELEASE(r->ps_triangle);
    SAFE_RELEASE(r->ps_mask);
    SAFE_RELEASE(r->ps_solid);
    SAFE_RELEASE(r->ps_rgb);
    SAFE_RELEASE(r->ps_yuv);
    SAFE_RELEASE(r->ps_deint);
    SAFE_RELEASE(r->vs);
    SAFE_RELEASE(r->rtv);
    if (r->waitable)
        CloseHandle(r->waitable);
    SAFE_RELEASE(r->swapchain);
    SAFE_RELEASE(r->ctx);
    SAFE_RELEASE(r->device);
    memset(r, 0, sizeof(*r));
}

void renderer_resize(Renderer *r, uint32_t width, uint32_t height)
{
    if (!r->swapchain || !width || !height || (width == r->width && height == r->height))
        return;
    ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 0, NULL, NULL);
    SAFE_RELEASE(r->rtv);
    ID3D11DeviceContext_Flush(r->ctx);
    HRESULT hr = IDXGISwapChain2_ResizeBuffers(r->swapchain, 0, width, height, DXGI_FORMAT_UNKNOWN,
                                               DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (FAILED(hr))
        rt_log("render: ResizeBuffers failed 0x%08lx", (unsigned long)hr);
    create_rtv(r);
    if (r->wide && !create_enc_target(r)) {
        rt_log("render: no wide colour target at %ux%u: 8-bit sRGB", r->width, r->height);
        r->wide_failed = true;
        set_format(r, false);
        r->wide = false;
    }
}

// ---------------------------------------------------------------------------
// Video frames

// Rows of the matrix map (Y, Cb, Cr, 1) to R, G, B.
static void compute_matrix(Renderer *r, const VideoFormat *f)
{
    memset(r->matrix, 0, sizeof(r->matrix));
    float kr, kb;
    switch (f->matrix) {
    case COLOR_BT601: kr = 0.299f; kb = 0.114f; break;
    case COLOR_BT2020: kr = 0.2627f; kb = 0.0593f; break;
    default: kr = 0.2126f; kb = 0.0722f; break;
    }
    float kg = 1.0f - kr - kb;
    float ys = 1.0f, cs = 1.0f, y0 = 0.0f, c0 = 128.0f / 255.0f;
    if (!f->full_range) {
        ys = 255.0f / 219.0f;
        cs = 255.0f / 224.0f;
        y0 = 16.0f / 255.0f;
    }
    float rv = cs * 2.0f * (1.0f - kr);
    float gu = cs * 2.0f * kb * (1.0f - kb) / kg;
    float gv = cs * 2.0f * kr * (1.0f - kr) / kg;
    float bu = cs * 2.0f * (1.0f - kb);
    float yo = -ys * y0;
    float (*m)[4] = r->matrix;
    m[0][0] = ys; m[0][1] = 0;   m[0][2] = rv;  m[0][3] = yo - rv * c0;
    m[1][0] = ys; m[1][1] = -gu; m[1][2] = -gv; m[1][3] = yo + (gu + gv) * c0;
    m[2][0] = ys; m[2][1] = bu;  m[2][2] = 0;   m[2][3] = yo - bu * c0;

    // its colours: HDR (PQ, HLG), or SDR in wider primaries than BT.709's; else as SDR video has always gone out
    bool gamut = colour_primaries_to_709(f->primaries, r->video_gamut);
    if (!gamut) {
        static const float id[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        memcpy(r->video_gamut, id, sizeof(id));
    }
    int tf = f->transfer == 16 ? 1 : f->transfer == 18 ? 2 : gamut ? 3 : 0;
    // PQ's peak: the content's own (MaxCLL, or its mastering display's), else 1000 cd/m2 (BT.2408's usual); HLG's is
    // its OOTF's 1000
    float peak = (f->transfer == 16 && f->peak ? (float)f->peak : 1000.0f) / 203.0f;
    if (tf != r->video_tf || (tf && (peak != r->video_peak || memcmp(&r->frame_fmt.primaries, &f->primaries, 2))))
        rt_log("render: video colour: %s%s, peak %.0f cd/m2%s", tf == 1 ? "PQ (HDR)" : tf == 2 ? "HLG (HDR)" : tf == 3 ? "SDR" : "SDR, as it is",
               gamut ? f->primaries == 9 ? ", BT.2020's primaries" : ", wide-gamut primaries" : "", peak * 203.0f,
               tf == 1 ? f->peak ? " (its metadata)" : " (none given)" : tf == 2 ? " (HLG's)" : "");
    r->video_tf = r->ps_yuv_hdr ? tf : 0;
    r->video_peak = peak;
}

bool renderer_video_wants_wide(const Renderer *r)
{
    return r->has_frame && r->video_tf != 0;
}

void renderer_set_headroom(Renderer *r, float headroom)
{
    r->headroom = headroom >= 1 ? headroom : 1;
}

static DXGI_FORMAT dxgi_format_for(PixelFormat p)
{
    switch (p) {
    case PIXFMT_NV12: return DXGI_FORMAT_NV12;
    case PIXFMT_P010: return DXGI_FORMAT_P010;
    case PIXFMT_BGRA: return DXGI_FORMAT_B8G8R8A8_UNORM;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

static bool ensure_frame_texture(Renderer *r, DXGI_FORMAT fmt, uint32_t w, uint32_t h)
{
    bool planar = fmt == DXGI_FORMAT_NV12 || fmt == DXGI_FORMAT_P010;
    if (planar) { // 4:2:0 surfaces need even dimensions
        w = (w + 1) & ~1u;
        h = (h + 1) & ~1u;
    }
    if (r->frame_tex && r->frame_dxgi == fmt && r->tex_w == w && r->tex_h == h)
        return true;
    release_frame_texture(r);

    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = ID3D11Device_CreateTexture2D(r->device, &td, NULL, &r->frame_tex);
    if (FAILED(hr)) {
        rt_log("render: cannot create %ux%u texture (format %d): 0x%08lx", w, h, (int)fmt, (unsigned long)hr);
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC sv = { 0 };
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (planar) {
        bool deep = fmt == DXGI_FORMAT_P010;
        sv.Format = deep ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
        hr = ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->frame_tex, &sv, &r->frame_srv[0]);
        sv.Format = deep ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->frame_tex, &sv, &r->frame_srv[1]);
    } else {
        sv.Format = fmt;
        hr = ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->frame_tex, &sv, &r->frame_srv[0]);
    }
    if (FAILED(hr)) {
        rt_log("render: cannot create frame views: 0x%08lx", (unsigned long)hr);
        release_frame_texture(r);
        return false;
    }
    r->frame_dxgi = fmt;
    r->tex_w = w;
    r->tex_h = h;
    return true;
}

static void upload_cpu_frame(Renderer *r, const VideoFrame *f)
{
    ID3D11Texture2D **slot = &r->frame_staging[r->staging_next];
    r->staging_next = (r->staging_next + 1) % ARRAY_COUNT(r->frame_staging);
    if (!*slot) {
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc(r->frame_tex, &td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateTexture2D(r->device, &td, NULL, slot)))
            return;
    }
    ID3D11Texture2D *staging = *slot;
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_WRITE, 0, &map)))
        return;

    const VideoFormat *fmt = &f->format;
    uint32_t bpp = fmt->pixfmt == PIXFMT_BGRA ? 4 : fmt->pixfmt == PIXFMT_P010 ? 2 : 1;
    uint32_t row = RT_MIN(fmt->width, r->tex_w) * bpp;
    uint32_t rows = RT_MIN(fmt->height, r->tex_h);
    uint8_t *dst = map.pData;
    for (uint32_t y = 0; y < rows; y++)
        memcpy(dst + (size_t)y * map.RowPitch, f->plane[0] + (ptrdiff_t)y * f->pitch[0], row);
    if (f->plane[1]) { // interleaved chroma plane follows the luma plane
        dst += (size_t)map.RowPitch * r->tex_h;
        for (uint32_t y = 0; y < rows / 2; y++)
            memcpy(dst + (size_t)y * map.RowPitch, f->plane[1] + (ptrdiff_t)y * f->pitch[1], row);
    }
    ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)staging, 0);
    ID3D11DeviceContext_CopyResource(r->ctx, (ID3D11Resource *)r->frame_tex, (ID3D11Resource *)staging);
}

static void draw_quad(Renderer *r, const Params *p, ID3D11PixelShader *ps, ID3D11ShaderResourceView *const *srv, UINT nsrv);

// The deinterlacing targets (an R8 plane and a half-size R8G8 one) and the frame before, for an NV12 frame
static bool ensure_deint(Renderer *r)
{
    if (r->prev_tex)
        return true;
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    HRESULT hr = S_OK;
    for (int i = 0; i < 2 && SUCCEEDED(hr); i++) {
        td.Width = i ? r->tex_w / 2 : r->tex_w;
        td.Height = i ? r->tex_h / 2 : r->tex_h;
        td.Format = i ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        hr = ID3D11Device_CreateTexture2D(r->device, &td, NULL, &r->deint_tex[i]);
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateRenderTargetView(r->device, (ID3D11Resource *)r->deint_tex[i], NULL, &r->deint_rtv[i]);
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->deint_tex[i], NULL, &r->deint_srv[i]);
    }
    if (SUCCEEDED(hr)) {
        td.Width = r->tex_w;
        td.Height = r->tex_h;
        td.Format = DXGI_FORMAT_NV12;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        hr = ID3D11Device_CreateTexture2D(r->device, &td, NULL, &r->prev_tex);
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = { 0 };
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    for (int i = 0; i < 2 && SUCCEEDED(hr); i++) {
        sv.Format = i ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM;
        hr = ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)r->prev_tex, &sv, &r->prev_srv[i]);
    }
    if (FAILED(hr)) {
        rt_log("render: cannot set up deinterlacing: 0x%08lx", (unsigned long)hr);
        release_deint(r);
        return false;
    }
    r->have_prev = false;
    return true;
}

// The frame just uploaded, deinterlaced into deint_tex (each plane at its own size), then kept as the frame before
static bool deinterlace(Renderer *r, int top_first)
{
    if (!r->ps_deint || r->frame_dxgi != DXGI_FORMAT_NV12 || !ensure_deint(r))
        return false;
    ID3D11DeviceContext *c = r->ctx;
    ID3D11RenderTargetView *old_rtv = NULL;
    ID3D11DepthStencilView *old_dsv = NULL;
    D3D11_VIEWPORT old_vp;
    UINT nvp = 1;
    ID3D11DeviceContext_OMGetRenderTargets(c, 1, &old_rtv, &old_dsv);
    ID3D11DeviceContext_RSGetViewports(c, &nvp, &old_vp);
    for (int i = 0; i < 2; i++) {
        D3D11_VIEWPORT vp = { 0, 0, (float)(i ? r->tex_w / 2 : r->tex_w), (float)(i ? r->tex_h / 2 : r->tex_h), 0, 1 };
        ID3D11ShaderResourceView *none[2] = { NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(c, 0, 2, none);
        ID3D11DeviceContext_OMSetRenderTargets(c, 1, &r->deint_rtv[i], NULL);
        ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
        Params p = { 0 };
        p.dst[0] = -1, p.dst[1] = 1, p.dst[2] = 1, p.dst[3] = -1;
        p.rot[0] = top_first ? 1.0f : 0.0f; // the second field's lines
        p.rot[1] = r->have_prev ? 1.0f : 0.0f;
        p.rot[2] = vp.Height;
        p.m[0][1] = 6.0f / 255.0f;  // as media_mpeg2.c's DEINT_SLACK
        p.m[0][2] = 10.0f / 255.0f; // and DEINT_STILL
        ID3D11ShaderResourceView *srv[2] = { r->frame_srv[i], r->prev_srv[i] };
        ID3D11DeviceContext_OMSetBlendState(c, NULL, NULL, 0xffffffff);
        draw_quad(r, &p, r->ps_deint, srv, 2);
    }
    ID3D11ShaderResourceView *none[2] = { NULL, NULL };
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 2, none);
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &old_rtv, old_dsv);
    if (nvp)
        ID3D11DeviceContext_RSSetViewports(c, 1, &old_vp);
    ID3D11DeviceContext_OMSetBlendState(c, r->blend, NULL, 0xffffffff);
    SAFE_RELEASE(old_rtv);
    SAFE_RELEASE(old_dsv);
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)r->prev_tex, (ID3D11Resource *)r->frame_tex);
    r->have_prev = true;
    return true;
}

void renderer_upload_frame(Renderer *r, const VideoFrame *f)
{
    DXGI_FORMAT fmt = dxgi_format_for(f->format.pixfmt);
    D3D11_TEXTURE2D_DESC src_desc = { 0 };
    if (f->texture) {
        ID3D11Texture2D_GetDesc(f->texture, &src_desc);
        fmt = src_desc.Format; // copies need identical formats (e.g. BGRX vs BGRA)
    }
    if (fmt == DXGI_FORMAT_UNKNOWN || !ensure_frame_texture(r, fmt, f->format.width, f->format.height))
        return;

    if (f->texture) {
        D3D11_BOX box = { 0, 0, 0, RT_MIN(r->tex_w, src_desc.Width), RT_MIN(r->tex_h, src_desc.Height), 1 };
        ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->frame_tex, 0, 0, 0, 0,
                                                  (ID3D11Resource *)f->texture, f->subresource, &box);
    } else if (f->plane[0]) {
        upload_cpu_frame(r, f);
    } else {
        return;
    }
    if (!r->has_frame || memcmp(&r->frame_fmt, &f->format, sizeof(VideoFormat)) != 0)
        compute_matrix(r, &f->format);
    r->frame_fmt = f->format;
    r->has_frame = true;
    bool deint = f->format.interlaced && deinterlace(r, f->format.interlaced == 1);
    if (!f->format.interlaced)
        r->have_prev = false; // (a later interlaced frame has no frame before it)
    r->video_srv[0] = deint ? r->deint_srv[0] : r->frame_srv[0];
    r->video_srv[1] = deint ? r->deint_srv[1] : r->frame_srv[1];
}

void renderer_clear_frame(Renderer *r)
{
    r->has_frame = false;
}

// ---------------------------------------------------------------------------
// Drawing

static void set_params(Renderer *r, const Params *p)
{
    D3D11_MAPPED_SUBRESOURCE map;
    if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, p, sizeof(*p));
        ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->cb, 0);
    }
}

// Pixel rectangle -> clip space.
static void pixel_rect(Renderer *r, Params *p, float x, float y, float w, float h)
{
    p->dst[0] = x / (float)r->width * 2.0f - 1.0f;
    p->dst[1] = 1.0f - y / (float)r->height * 2.0f;
    p->dst[2] = (x + w) / (float)r->width * 2.0f - 1.0f;
    p->dst[3] = 1.0f - (y + h) / (float)r->height * 2.0f;
}

static void draw_quad(Renderer *r, const Params *p, ID3D11PixelShader *ps, ID3D11ShaderResourceView *const *srv, UINT nsrv)
{
    set_params(r, p);
    ID3D11DeviceContext_PSSetShader(r->ctx, ps, NULL, 0);
    if (nsrv)
        ID3D11DeviceContext_PSSetShaderResources(r->ctx, 0, nsrv, srv);
    ID3D11DeviceContext_Draw(r->ctx, 4, 0);
}

void renderer_begin(Renderer *r)
{
    ID3D11DeviceContext *c = r->ctx;
    D3D11_VIEWPORT vp = { 0, 0, (float)r->width, (float)r->height, 0, 1 };
    static const float black[4] = { 0, 0, 0, 1 };
    ID3D11RenderTargetView *target = r->wide ? r->enc_rtv : r->rtv; // (wide colour: drawn in sRGB's terms first)
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &target, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(c, target, black);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetState(c, r->raster);
    ID3D11DeviceContext_OMSetBlendState(c, r->blend, NULL, 0xffffffff);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(c, r->vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &r->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &r->cb);
    ID3D11DeviceContext_PSSetSamplers(c, 0, 1, &r->sampler);
}

bool renderer_video_rect(const Renderer *r, float *x, float *y, float *w, float *h, int *frame_h)
{
    if (!r->has_frame || !r->width || !r->height)
        return false;
    const VideoFormat *f = &r->frame_fmt;
    uint32_t cw = f->crop_w ? f->crop_w : f->width, ch = f->crop_h ? f->crop_h : f->height;
    // Fit the display aspect ratio inside the window (letterbox/pillarbox);
    // a picture turned a quarter shows its height across.
    float dar = (float)cw * (float)f->par_num / ((float)ch * (float)f->par_den);
    if (f->rotation == 90 || f->rotation == 270)
        dar = 1.0f / dar;
    *w = (float)r->width;
    *h = *w / dar;
    if (*h > (float)r->height) {
        *h = (float)r->height;
        *w = *h * dar;
    }
    *x = (float)(int)(((float)r->width - *w) * 0.5f);
    *y = (float)(int)(((float)r->height - *h) * 0.5f);
    if (frame_h)
        *frame_h = (int)(f->rotation == 90 || f->rotation == 270 ? cw : ch);
    return true;
}

void renderer_draw_video(Renderer *r)
{
    float x, y, w, h;
    if (!renderer_video_rect(r, &x, &y, &w, &h, NULL))
        return;
    const VideoFormat *f = &r->frame_fmt;
    uint32_t cw = f->crop_w ? f->crop_w : f->width, ch = f->crop_h ? f->crop_h : f->height;

    Params p = { 0 };
    pixel_rect(r, &p, x, y, (float)(int)(w + 0.5f), (float)(int)(h + 0.5f));
    p.src[0] = (float)f->crop_x / (float)r->tex_w;
    p.src[1] = (float)f->crop_y / (float)r->tex_h;
    p.src[2] = (float)(f->crop_x + cw) / (float)r->tex_w;
    p.src[3] = (float)(f->crop_y + ch) / (float)r->tex_h;
    p.rot[0] = (float)(f->rotation / 90);
    memcpy(p.m, r->matrix, sizeof(p.m));
    bool yuv = r->frame_srv[1] != NULL;
    ID3D11PixelShader *ps = yuv ? r->ps_yuv : r->ps_rgb;
    if (yuv && r->video_tf) { // HDR or wide-gamut: to SDR, or (wide colour) onto the display's headroom
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                p.g[i][j] = r->video_gamut[i][j];
        p.hdr[0] = (float)r->video_tf;
        p.hdr[1] = r->video_peak;
        p.hdr[2] = r->wide ? r->headroom : 1.0f;
        p.hdr[3] = r->wide ? 1.0f : 0.0f;
        ps = r->ps_yuv_hdr;
    }
    draw_quad(r, &p, ps, r->video_srv[0] ? r->video_srv : r->frame_srv, yuv ? 2 : 1);
}

void renderer_fill_shape(Renderer *r, Shape shape, float x, float y, float w, float h, float red, float green,
                         float blue, float alpha)
{
    Params p = { 0 };
    pixel_rect(r, &p, x, y, w, h);
    p.src[2] = p.src[3] = 1.0f;
    p.color[0] = red * alpha;
    p.color[1] = green * alpha;
    p.color[2] = blue * alpha;
    p.color[3] = alpha;
    ID3D11PixelShader *ps = shape == SHAPE_TRIANGLE ? r->ps_triangle : shape == SHAPE_ELLIPSE ? r->ps_ellipse : r->ps_solid;
    draw_quad(r, &p, ps, NULL, 0);
}

void renderer_fill_rect(Renderer *r, float x, float y, float w, float h, float red, float green, float blue, float alpha)
{
    renderer_fill_shape(r, SHAPE_RECT, x, y, w, h, red, green, blue, alpha);
}

// The rounded-rectangle parameters of ps_rrect/ps_image; the quad reaches
// `pad` pixels beyond the shape.
static void rounded_params(Renderer *r, Params *p, float x, float y, float w, float h, float radius, float softness,
                           float pad)
{
    pixel_rect(r, p, x - pad, y - pad, w + 2 * pad, h + 2 * pad);
    p->rot[1] = RT_CLAMP(radius, 0.0f, RT_MIN(w, h) * 0.5f);
    p->rot[2] = w;
    p->rot[3] = h;
    p->m[0][0] = softness;
    p->m[0][1] = w + 2 * pad;
    p->m[0][2] = h + 2 * pad;
}

void renderer_fill_rounded(Renderer *r, float x, float y, float w, float h, float radius, float softness, float red,
                           float green, float blue, float alpha)
{
    if (w <= 0 || h <= 0)
        return;
    Params p = { 0 };
    rounded_params(r, &p, x, y, w, h, radius, softness, softness);
    p.src[2] = p.src[3] = 1.0f;
    p.color[0] = red * alpha;
    p.color[1] = green * alpha;
    p.color[2] = blue * alpha;
    p.color[3] = alpha;
    draw_quad(r, &p, r->ps_rrect, NULL, 0);
}

void renderer_fill_checks(Renderer *r, float x, float y, float w, float h, float size, float a, float b)
{
    if (w <= 0 || h <= 0 || size < 1)
        return;
    Params p = { 0 };
    pixel_rect(r, &p, x, y, w, h);
    p.m[0][0] = a;
    p.m[0][1] = b;
    p.m[1][0] = x;
    p.m[1][1] = y;
    p.m[1][2] = size;
    draw_quad(r, &p, r->ps_checks, NULL, 0);
}

// ---------------------------------------------------------------------------
// Images

bool renderer_image_set(Renderer *r, ImageSprite *img, const uint32_t *pixels, uint32_t width, uint32_t height)
{
    image_sprite_free(img);
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = width;
    td.Height = height;
    td.MipLevels = 0; // the whole chain, filled by GenerateMips
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(r->device, &td, NULL, &img->tex)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)img->tex, NULL, &img->srv))) {
        image_sprite_free(img);
        return false;
    }
    ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)img->tex, 0, NULL, pixels, width * 4, 0);
    ID3D11DeviceContext_GenerateMips(r->ctx, img->srv);
    img->width = width;
    img->height = height;
    return true;
}

bool renderer_image_set_wide(Renderer *r, ImageSprite *img, const uint16_t *rgba, uint32_t width, uint32_t height)
{
    image_sprite_free(img);
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = width;
    td.Height = height;
    td.MipLevels = 0; // (as renderer_image_set's: sRGB-encoded, so scaled as 8-bit pictures are)
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(ID3D11Device_CreateTexture2D(r->device, &td, NULL, &img->tex)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)img->tex, NULL, &img->srv))) {
        image_sprite_free(img);
        return false;
    }
    ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)img->tex, 0, NULL, rgba, width * 8, 0);
    ID3D11DeviceContext_GenerateMips(r->ctx, img->srv);
    img->width = width;
    img->height = height;
    img->wide = true;
    return true;
}

void renderer_draw_image(Renderer *r, const ImageSprite *img, float x, float y, float w, float h, const float *src,
                         float radius, float alpha)
{
    if (!img->srv || w <= 0 || h <= 0)
        return;
    Params p = { 0 };
    rounded_params(r, &p, x, y, w, h, radius, 0, 0);
    if (src)
        memcpy(p.src, src, sizeof(p.src));
    else
        p.src[2] = p.src[3] = 1.0f;
    p.color[3] = alpha;
    draw_quad(r, &p, r->ps_image, &img->srv, 1);
}

void image_sprite_free(ImageSprite *img)
{
    SAFE_RELEASE(img->srv);
    SAFE_RELEASE(img->tex);
    memset(img, 0, sizeof(*img));
}

void renderer_draw_text(Renderer *r, const TextSprite *t, float x, float y, float alpha)
{
    renderer_draw_text_rgb(r, t, x, y, 1, 1, 1, alpha);
}

void renderer_draw_text_rgb(Renderer *r, const TextSprite *t, float x, float y, float red, float green, float blue,
                            float alpha)
{
    if (!t->srv)
        return;
    Params p = { 0 };
    p.src[2] = p.src[3] = 1.0f;
    float shadow = RT_MAX(1.0f, (float)t->px / 14.0f);
    // Drop shadow, then the text itself.
    pixel_rect(r, &p, x + shadow, y + shadow, (float)t->width, (float)t->height);
    p.color[3] = 0.75f * alpha;
    draw_quad(r, &p, r->ps_mask, &t->srv, 1);
    pixel_rect(r, &p, x, y, (float)t->width, (float)t->height);
    p.color[0] = red * alpha; // premultiplied
    p.color[1] = green * alpha;
    p.color[2] = blue * alpha;
    p.color[3] = alpha;
    draw_quad(r, &p, r->ps_mask, &t->srv, 1);
}

// Rasterise with GDI (grayscale antialiasing), keep the coverage as an R8 mask.
#define MAX_TEXT_LINES 16

static void text_set(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold, bool icon, int max_width,
                     int max_lines)
{
    size_t len = rt_wcslen(text);
    if (len >= ARRAY_COUNT(t->text))
        len = ARRAY_COUNT(t->text) - 1;
    max_lines = max_width > 0 ? RT_MIN(max_lines, MAX_TEXT_LINES) : 0;
    if (t->px == px && t->bold == bold && t->icon == icon && t->max_width == max_width && t->max_lines == max_lines &&
        rt_wcslen(t->text) == len && memcmp(t->text, text, len * sizeof(wchar_t)) == 0)
        return;
    SAFE_RELEASE(t->srv);
    SAFE_RELEASE(t->tex);
    memcpy(t->text, text, len * sizeof(wchar_t));
    t->text[len] = 0;
    t->px = px;
    t->bold = bold;
    t->icon = icon;
    t->max_width = max_width;
    t->max_lines = max_lines;
    t->width = t->height = 0;
    if (!len)
        return;

    HFONT font = CreateFontW(-px, 0, 0, 0, icon ? FW_NORMAL : bold ? FW_BOLD : FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH,
                             icon ? L"Segoe MDL2 Assets" : L"Segoe UI");
    HGDIOBJ old_font = SelectObject(r->text_dc, font);
    SIZE size;
    GetTextExtentPoint32W(r->text_dc, t->text, (int)len, &size);
    bool cut = max_width > 0 && size.cx > max_width;
    int w = (cut ? max_width : size.cx) + 2, h = size.cy;
    // Wrapped: the lines, each as much as fits, broken after a \, / or space in its second half where there is one
    size_t starts[MAX_TEXT_LINES], lens[MAX_TEXT_LINES];
    int lines = 0;
    bool more = false;
    if (max_lines > 0) {
        size_t at = 0;
        int widest = 0;
        while (at < len && lines < max_lines) {
            int fit = 0;
            SIZE sz;
            GetTextExtentExPointW(r->text_dc, t->text + at, (int)(len - at), max_width, &fit, NULL, &sz);
            size_t n = fit > 0 ? (size_t)fit : 1;
            if (at + n < len && lines + 1 < max_lines)
                for (size_t k = n; k > n / 2; k--) {
                    wchar_t c = t->text[at + k - 1];
                    if (c == L'\\' || c == L'/' || c == L' ') {
                        n = k;
                        break;
                    }
                }
            starts[lines] = at, lens[lines] = n;
            GetTextExtentPoint32W(r->text_dc, t->text + at, (int)n, &sz);
            widest = RT_MAX(widest, RT_MIN((int)sz.cx, max_width));
            lines++;
            at += n;
        }
        more = at < len;
        if (more) { // (the last line takes the rest, cut with an ellipsis)
            lens[lines - 1] = len - starts[lines - 1];
            widest = max_width;
        }
        w = widest + 2;
        h = size.cy * lines;
    }

    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    uint32_t *bits = NULL;
    HBITMAP bmp = CreateDIBSection(r->text_dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    uint8_t *mask = rt_alloc((size_t)w * h);
    if (bmp && bits && mask) {
        HGDIOBJ old_bmp = SelectObject(r->text_dc, bmp);
        SetTextColor(r->text_dc, RGB(255, 255, 255));
        SetBkMode(r->text_dc, TRANSPARENT);
        if (lines) {
            for (int k = 0; k < lines; k++) {
                RECT rc = { 1, k * size.cy, 1 + max_width, (k + 1) * size.cy };
                DrawTextW(r->text_dc, t->text + starts[k], (int)lens[k], &rc,
                          DT_SINGLELINE | DT_NOPREFIX | (k == lines - 1 && more ? DT_END_ELLIPSIS : 0));
            }
        } else if (cut) {
            RECT rc = { 1, 0, 1 + max_width, h };
            DrawTextW(r->text_dc, t->text, (int)len, &rc, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            TextOutW(r->text_dc, 1, 0, t->text, (int)len);
        }
        GdiFlush();
        for (int i = 0; i < w * h; i++)
            mask[i] = (uint8_t)(bits[i] >> 8); // green channel = coverage
        SelectObject(r->text_dc, old_bmp);

        D3D11_TEXTURE2D_DESC td = { 0 };
        td.Width = (UINT)w;
        td.Height = (UINT)h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = { mask, (UINT)w, 0 };
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(r->device, &td, &init, &t->tex))
            && SUCCEEDED(ID3D11Device_CreateShaderResourceView(r->device, (ID3D11Resource *)t->tex, NULL, &t->srv))) {
            t->width = w;
            t->height = h;
        }
    }
    rt_free(mask);
    if (bmp)
        DeleteObject(bmp);
    SelectObject(r->text_dc, old_font);
    DeleteObject(font);
}

void renderer_text_set(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold)
{
    text_set(r, t, text, px, bold, false, 0, 0);
}

void renderer_text_set_fit(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold, int max_width)
{
    text_set(r, t, text, px, bold, false, max_width, 0);
}

void renderer_text_set_wrapped(Renderer *r, TextSprite *t, const wchar_t *text, int px, bool bold, int max_width,
                               int max_lines)
{
    text_set(r, t, text, px, bold, false, max_width, RT_MAX(max_lines, 1));
}

void renderer_icon_set(Renderer *r, TextSprite *t, wchar_t glyph, int px)
{
    const wchar_t text[2] = { glyph, 0 };
    text_set(r, t, text, px, false, true, 0, 0);
}

void text_sprite_free(TextSprite *t)
{
    SAFE_RELEASE(t->srv);
    SAFE_RELEASE(t->tex);
    memset(t, 0, sizeof(*t));
}

// ---------------------------------------------------------------------------
// Present / capture

// Encode 32-bit BGRA pixels as PNG with the Windows Imaging Component.
static HRESULT write_png(const wchar_t *path, const uint8_t *pixels, UINT w, UINT h)
{
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    IPropertyBag2 *props = NULL;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                  (void **)&factory);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateStream(factory, &stream);
    if (SUCCEEDED(hr))
        hr = IWICStream_InitializeFromFilename(stream, path, GENERIC_WRITE);
    if (SUCCEEDED(hr))
        hr = IWICImagingFactory_CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder);
    if (SUCCEEDED(hr))
        hr = IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr))
        hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, &props);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameEncode_Initialize(frame, props);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameEncode_SetSize(frame, w, h);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameEncode_SetPixelFormat(frame, &fmt);
    if (SUCCEEDED(hr) && !IsEqualGUID(&fmt, &GUID_WICPixelFormat32bppBGRA))
        hr = E_FAIL;
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameEncode_WritePixels(frame, h, w * 4, w * h * 4, (BYTE *)pixels);
    if (SUCCEEDED(hr))
        hr = IWICBitmapFrameEncode_Commit(frame);
    if (SUCCEEDED(hr))
        hr = IWICBitmapEncoder_Commit(encoder);
    SAFE_RELEASE(props);
    SAFE_RELEASE(frame);
    SAFE_RELEASE(encoder);
    SAFE_RELEASE(stream);
    SAFE_RELEASE(factory);
    return hr;
}

static bool capture_png(Renderer *r, const wchar_t *path)
{
    ID3D11Texture2D *bb = NULL, *staging = NULL;
    HRESULT hr = IDXGISwapChain2_GetBuffer(r->swapchain, 0, &IID_ID3D11Texture2D, (void **)&bb);
    D3D11_TEXTURE2D_DESC td = { 0 };
    if (SUCCEEDED(hr)) {
        ID3D11Texture2D_GetDesc(bb, &td);
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        td.MiscFlags = 0;
        hr = ID3D11Device_CreateTexture2D(r->device, &td, NULL, &staging);
    }
    uint8_t *pixels = NULL;
    if (SUCCEEDED(hr)) {
        ID3D11DeviceContext_CopyResource(r->ctx, (ID3D11Resource *)staging, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE map;
        hr = ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
        size_t plen = rt_wcslen(path);
        if (SUCCEEDED(hr) && td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && plen > 5 &&
            !memcmp(path + plen - 5, L".half", 5 * sizeof(wchar_t))) {
            // (tests: the scRGB as it is, above SDR white too: u32 width, height, then RGBA half floats)
            HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            uint32_t head[2] = { td.Width, td.Height };
            DWORD put;
            bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, head, sizeof(head), &put, NULL);
            for (UINT y = 0; ok && y < td.Height; y++)
                ok = WriteFile(f, (uint8_t *)map.pData + (size_t)y * map.RowPitch, td.Width * 8, &put, NULL) != 0;
            if (f != INVALID_HANDLE_VALUE)
                CloseHandle(f);
            ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)staging, 0);
            SAFE_RELEASE(staging);
            SAFE_RELEASE(bb);
            rt_log("render: saved %ls (scRGB)", path);
            return ok;
        }
        if (SUCCEEDED(hr)) {
            pixels = rt_alloc((size_t)td.Width * td.Height * 4);
            // scRGB: linear (over SDR white, 0..1 in 65536 steps) to sRGB's 8 bits, clipped
            uint8_t *enc = td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? rt_alloc(65537) : NULL;
            for (int i = 0; enc && i <= 65536; i++) {
                double l = i / 65536.0;
                enc[i] = (uint8_t)((l <= 0.0031308 ? l * 12.92 : 1.055 * rt_pow(l, 1 / 2.4) - 0.055) * 255 + 0.5);
            }
            if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && !enc) {
                rt_free(pixels);
                pixels = NULL;
            }
            for (UINT y = 0; pixels && y < td.Height; y++) {
                uint32_t *dst = (uint32_t *)(pixels + (size_t)y * td.Width * 4);
                const uint8_t *row = (uint8_t *)map.pData + (size_t)y * map.RowPitch;
                if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) { // (as an SDR screen shows it: above white clipped)
                    const uint16_t *src = (const uint16_t *)row;
                    for (UINT x = 0; x < td.Width; x++) {
                        uint32_t v = 0xff000000u;
                        for (int c = 0; c < 3; c++) {
                            float l = colour_from_half(src[4 * x + c]) / r->sdr_white;
                            int k = l <= 0 ? 0 : l >= 1 ? 65536 : (int)(l * 65536.0f + 0.5f);
                            v |= (uint32_t)enc[k] << (16 - 8 * c);
                        }
                        dst[x] = v;
                    }
                } else {
                    const uint32_t *src = (const uint32_t *)row;
                    for (UINT x = 0; x < td.Width; x++)
                        dst[x] = src[x] | 0xff000000u; // opaque
                }
            }
            ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)staging, 0);
            rt_free(enc);
            hr = pixels ? write_png(path, pixels, td.Width, td.Height) : E_OUTOFMEMORY;
        }
    }
    rt_free(pixels);
    SAFE_RELEASE(staging);
    SAFE_RELEASE(bb);
    if (SUCCEEDED(hr))
        rt_log("render: saved %ls", path);
    else
        rt_log("render: screenshot %ls failed (0x%08lx)", path, (unsigned long)hr);
    return SUCCEEDED(hr);
}

bool renderer_end(Renderer *r, const wchar_t *capture_path)
{
    if (r->wide) { // the frame drawn, to scRGB
        ID3D11DeviceContext *c = r->ctx;
        ID3D11DeviceContext_OMSetRenderTargets(c, 1, &r->rtv, NULL);
        ID3D11DeviceContext_OMSetBlendState(c, NULL, NULL, 0xffffffff);
        Params p = { 0 };
        p.dst[0] = -1, p.dst[1] = 1, p.dst[2] = 1, p.dst[3] = -1;
        p.m[0][0] = r->sdr_white;
        draw_quad(r, &p, r->ps_scrgb, &r->enc_srv, 1);
        ID3D11ShaderResourceView *none = NULL;
        ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &none); // (it's the target again next frame)
    }
    bool captured = capture_path && capture_png(r, capture_path);
    HRESULT hr = IDXGISwapChain2_Present(r->swapchain, 1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
        rt_log("render: device lost (0x%08lx)", (unsigned long)ID3D11Device_GetDeviceRemovedReason(r->device));
    return captured;
}
