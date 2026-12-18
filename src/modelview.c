// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelview.c - a 3D model or drawing in the window. See modelview.h.
//
// A thread reads the file (model.c) and makes the vertex and index buffers (Direct3D 11's device may be called from
// any thread), so the window stays alive however long that takes. The window's thread then draws it into a multisampled
// target of its own with a depth buffer, which renderer_draw_image puts on screen under the controls.
//
// The camera turns round an upright axis (yaw) and tilts (pitch), so the model never leans. Depth is reversed (1 near,
// 0 infinitely far) in 32-bit floats, which keeps precision at any distance with no far plane to choose.
#include "modelview_in.h"
#include "shells.h"
#include <d3dcompiler.h>

#define CHUNK_VERTICES 3000000        // a buffer's most: 96 MB (Direct3D 11 promises 128)
#define CHUNK_INDICES 24000000
#define CHUNK_LINES 3000000
#define CORNER_YAW (35 * RT_PI / 180)
#define CORNER_PITCH (28 * RT_PI / 180)

static const char shader_src[] =
    "cbuffer View : register(b0) {\n"
    "    float4 m0, m1, m2, m3;  // a vertex to clip space, rows\n"
    "    float4 right, up, back; // the view's axes; back.w: 1 perspective, 0 orthographic\n"
    "    float4 eye;             // where it's seen from\n"
    "    float4 upright;         // the model's up\n"
    "    float4 size;            // the target's width and height, half a line's width, how far lines come forward\n"
    "    float4 plain, edge, wire; // colours: of vertices and lines that have none, of the mesh over the shading\n"
    "    float4 top, bottom;     // the background's\n"
    "    float4 pick;            // the pixel looked at: its centre, then the scale, in clip space (0 0 1 1: all of it)\n"
    "    float4 cut;             // cut open: dot(cut.xyz, a place) + cut.w is 0 or more on the side that's kept\n"
    "    float4 cap0, cap1, cap2; // the cut's plane, as far as the model goes: a corner and two sides. cap0.w: the ShellKind\n"
    "                            // counted (vs_count); cap1.w: how far the hatching's lines are apart, in pixels\n"
    "};\n"
    "Texture2D t0 : register(t0);\n"
    "SamplerState s0 : register(s0);\n"
    "struct VI { float3 p : POSITION; float4 n : NORMAL; float4 c : COLOR; float2 uv : TEXCOORD; };\n"
    "struct V { float4 pos : SV_Position; float3 p : TEXCOORD0; float4 n : TEXCOORD1; float4 c : COLOR; float2 uv : TEXCOORD2;\n"
    "           float keep : SV_ClipDistance0; };\n"
    "float4 project(float3 p) { float4 q = float4(p, 1); return float4(dot(m0, q), dot(m1, q), dot(m2, q), dot(m3, q)); }\n"
    "float4 aim(float4 q) { q.xy = (q.xy - pick.xy * q.w) * pick.zw; return q; }\n"
    "float kept(float3 p) { return dot(cut.xyz, p) + cut.w; }\n"
    "float deep(float3 p) { return dot(back.xyz, p) + up.w; } // how far from the target's plane, towards the eye\n"
    "float4 forward(float4 q, float by) { q.z += back.w > 0 ? q.z * by : by * 0.1; return q; }\n"
    "V vs_mesh(VI i) {\n"
    "    V o;\n"
    "    o.pos = project(i.p);\n"
    "    o.p = i.p;\n"
    "    o.n = i.n;\n"
    "    o.c = any(i.c) ? i.c : plain;\n"
    "    o.uv = i.uv;\n"
    "    o.keep = kept(i.p);\n"
    "    return o;\n"
    "}\n"
    "V vs_wire(VI i) { V o = vs_mesh(i); o.pos = forward(o.pos, size.w); return o; }\n"
    "float3 lin(float3 c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }\n"
    "float3 enc(float3 c) { c = saturate(c); return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055; }\n"
    "// Light from over the viewer's left shoulder, a weaker one from the right, the sky above and the ground below;\n"
    "// a little shine. A face seen from behind is lit as if its normal pointed here.\n"
    "float4 light(V i, float4 c) {\n"
    "    if (i.n.w < 0) return c;\n"
    "    float3 v = back.w > 0 ? normalize(eye.xyz - i.p) : back.xyz;\n"
    "    float3 n = normalize(i.n.xyz);\n"
    "    if (dot(n, v) < 0) n = -n;\n"
    "    float3 l = normalize(-0.45 * right.xyz + 0.65 * up.xyz + 0.80 * back.xyz);\n"
    "    float3 f = normalize(0.85 * right.xyz + 0.10 * up.xyz + 0.45 * back.xyz);\n"
    "    float sky = 0.5 + 0.5 * dot(n, upright.xyz);\n"
    "    float d = lerp(0.14, 0.30, sky) + 0.74 * saturate(dot(n, l)) + 0.14 * saturate(dot(n, f));\n"
    "    float s = 0.10 * pow(saturate(dot(n, normalize(l + v))), 40);\n"
    "    return float4(enc(lin(c.rgb) * d + s), c.a);\n"
    "}\n"
    "float4 over(float4 c) { return float4(c.rgb * c.a, c.a); }\n"
    "float4 ps_mesh(V i) : SV_Target { return over(light(i, i.c)); }\n"
    "float4 ps_textured(V i) : SV_Target {\n"
    "    float4 t = t0.Sample(s0, i.uv);\n"
    "    clip(t.a - 0.004);\n"
    "    return over(light(i, float4(t.rgb / max(t.a, 0.004) * i.c.rgb, t.a * i.c.a)));\n"
    "}\n"
    "float4 ps_wire(V i) : SV_Target { return wire.a > 0 ? over(wire) : float4(i.c.rgb, 1); }\n"
    "// A line from a to b: a quad round it, as wide as size.z says and that much longer at each end, so that lines join up.\n"
    "// s: which of its corners; k: something at a and at b\n"
    "float4 ribbon(float4 a, float4 b, float2 s, inout float2 k) {\n"
    "    float near = max(m2.w, 1e-20);\n"
    "    if (back.w > 0) { // the part behind the eye cut off\n"
    "        if (a.w < near && b.w < near) return float4(0, 0, -1, 1);\n"
    "        if (a.w < near) { float t = (near - a.w) / (b.w - a.w); a = lerp(a, b, t); k.x = lerp(k.x, k.y, t); }\n"
    "        else if (b.w < near) { float t = (near - b.w) / (a.w - b.w); b = lerp(b, a, t); k.y = lerp(k.y, k.x, t); }\n"
    "    }\n"
    "    float2 sa = a.xy / a.w * size.xy, sb = b.xy / b.w * size.xy, d = sb - sa;\n"
    "    float len = length(d);\n"
    "    d = len > 1e-4 ? d / len : float2(1, 0);\n"
    "    float4 q = s.x > 0 ? b : a;\n"
    "    q.xy += (d * s.x + float2(-d.y, d.x) * s.y) * size.z * 2 / size.xy * q.w;\n"
    "    return forward(q, size.w);\n"
    "}\n"
    "float2 corner(uint id) { return float2(id & 1 ? 1 : -1, id & 2 ? 1 : -1); }\n"
    "struct LI { float3 a : POSITION0; float3 b : POSITION1; float4 c : COLOR; uint id : SV_VertexID; };\n"
    "struct L { float4 pos : SV_Position; float4 c : COLOR; float keep : SV_ClipDistance0; };\n"
    "L vs_line(LI i) {\n"
    "    L o;\n"
    "    float2 s = corner(i.id), k = float2(kept(i.a), kept(i.b));\n"
    "    o.c = any(i.c) ? i.c : edge;\n"
    "    o.pos = ribbon(project(i.a), project(i.b), s, k);\n"
    "    o.keep = s.x > 0 ? k.y : k.x;\n"
    "    return o;\n"
    "}\n"
    "float4 ps_line(L i) : SV_Target { return float4(i.c.rgb, 1); }\n"
    "// A face that's measured, or may be: over the model, the model showing through (modelshapes.c)\n"
    "L vs_shape(float3 p : POSITION) {\n"
    "    L o;\n"
    "    o.pos = forward(project(p), size.w * 0.5), o.c = wire, o.keep = kept(p);\n"
    "    return o;\n"
    "}\n"
    "float4 ps_shape(L i) : SV_Target { return over(i.c); }\n"
    "L vs_back(uint id : SV_VertexID) {\n"
    "    L o;\n"
    "    float2 t = float2(id & 1, id >> 1);\n"
    "    o.pos = float4(t * 2 - 1, 0, 1);\n"
    "    o.c = lerp(bottom, top, t.y);\n"
    "    o.keep = 1;\n"
    "    return o;\n"
    "}\n"
    "// How far from the target's plane, towards the eye, what's at one pixel lies: the model drawn one pixel small\n"
    "struct P { float4 pos : SV_Position; float z : TEXCOORD0; float keep : SV_ClipDistance0; };\n"
    "P vs_pick(VI i) {\n"
    "    P o;\n"
    "    o.pos = aim(project(i.p));\n"
    "    o.z = deep(i.p);\n"
    "    o.keep = kept(i.p);\n"
    "    return o;\n"
    "}\n"
    "float4 ps_pick(P i) : SV_Target { return i.z; }\n"
    "//\n"
    "// Cut open (modelcut.c). vs_count, with no pixel shader, counts the solids' faces at each pixel in the stencil buffer.\n"
    "struct C { float4 pos : SV_Position; float keep : SV_ClipDistance0; };\n"
    "C vs_count(float3 p : POSITION, uint4 shell : SHELL) {\n"
    "    C o;\n"
    "    o.pos = aim(project(p));\n"
    "    o.keep = shell.w == (uint)cap0.w ? kept(p) : -1;\n"
    "    return o;\n"
    "}\n"
    "// vs_mesh with the colour of the solid it's part of\n"
    "struct W { V v; nointerpolation float3 paint : COLOR1; };\n"
    "W vs_solid(VI i, uint4 shell : SHELL) { W o; o.v = vs_mesh(i); o.paint = shell.rgb / 255.0; return o; }\n"
    "// What's at a pixel, for modelmeasure.c: a triangle's corners (a.w 1), a line's ends (2), those of the cut's outline (3)\n"
    "// or its plane (4), and how deep it is. c.w: at which of a triangle's corners it's part of something round (1, 2, 4);\n"
    "// 1 for a piece of the outline that is\n"
    "struct G { float4 pos : SV_Position; float z : TEXCOORD0; nointerpolation float4 a : TEXCOORD1;\n"
    "           nointerpolation float3 b : TEXCOORD2; nointerpolation float4 c : TEXCOORD3; float keep : SV_ClipDistance0; };\n"
    "struct T { float4 a : SV_Target0; float4 b : SV_Target1; float4 c : SV_Target2; };\n"
    "T ps_probe(G i) { T o; o.a = i.a; o.b = float4(i.b, i.z); o.c = i.c; return o; }\n"
    "struct S { float3 p : TEXCOORD0; float keep : TEXCOORD1; float3 n : TEXCOORD2; };\n"
    "S vs_raw(VI i) { S o; o.p = i.p; o.keep = kept(i.p); o.n = i.n.xyz; return o; }\n"
    "// At which corners a triangle is shaded as if it were round\n"
    "bool3 is_round(triangle S i[3]) {\n"
    "    float3 n = normalize(cross(i[1].p - i[0].p, i[2].p - i[0].p) + 1e-30);\n"
    "    return float3(abs(dot(i[0].n, n)), abs(dot(i[1].n, n)), abs(dot(i[2].n, n))) < 0.99995;\n"
    "}\n"
    "[maxvertexcount(3)] void gs_face(triangle S i[3], inout TriangleStream<G> t) {\n"
    "    G o;\n"
    "    o.a = float4(i[0].p, 1), o.b = i[1].p, o.c = float4(i[2].p, dot(is_round(i), float3(1, 2, 4)));\n"
    "    [unroll] for (int k = 0; k < 3; k++) {\n"
    "        o.pos = aim(project(i[k].p)), o.z = deep(i[k].p), o.keep = i[k].keep;\n"
    "        t.Append(o);\n"
    "    }\n"
    "}\n"
    "// Where a triangle goes through the plane, as a line\n"
    "[maxvertexcount(4)] void gs_cut(triangle S i[3], inout TriangleStream<G> t) {\n"
    "    bool3 on = float3(i[0].keep, i[1].keep, i[2].keep) >= 0;\n"
    "    if (all(on) || !any(on)) return;\n"
    "    int k = on.y == on.z ? 0 : on.x == on.z ? 1 : 2; // the corner alone on its side\n"
    "    S p = i[k], q = i[k == 2 ? 0 : k + 1], r = i[k == 0 ? 2 : k - 1];\n"
    "    float3 a = lerp(p.p, q.p, p.keep / (p.keep - q.keep)), b = lerp(p.p, r.p, p.keep / (p.keep - r.keep));\n"
    "    float4 pa = project(a), pb = project(b);\n"
    "    G o;\n"
    "    o.a = float4(a, 3), o.b = b, o.c = float4(b, any(is_round(i))), o.keep = 1;\n"
    "    [unroll] for (uint n = 0; n < 4; n++) {\n"
    "        float2 z = float2(deep(a), deep(b)), s = corner(n);\n"
    "        o.pos = aim(ribbon(pa, pb, s, z));\n"
    "        o.z = s.x > 0 ? z.y : z.x;\n"
    "        t.Append(o);\n"
    "    }\n"
    "}\n"
    "G vs_edge(LI i) {\n"
    "    G o;\n"
    "    float2 s = corner(i.id), k = float2(kept(i.a), kept(i.b)), z = float2(deep(i.a), deep(i.b));\n"
    "    float4 a = project(i.a), b = project(i.b);\n"
    "    o.pos = aim(ribbon(a, b, s, k));\n"
    "    ribbon(a, b, s, z);\n"
    "    o.z = s.x > 0 ? z.y : z.x, o.keep = s.x > 0 ? k.y : k.x;\n"
    "    o.a = float4(i.a, 2), o.b = i.b, o.c = float4(i.b, 0);\n"
    "    return o;\n"
    "}\n"
    "G vs_cap(uint id : SV_VertexID) {\n"
    "    G o;\n"
    "    float3 p = cap0.xyz + cap1.xyz * (id & 1) + cap2.xyz * (id >> 1);\n"
    "    o.pos = aim(project(p)), o.z = deep(p), o.keep = 1;\n"
    "    o.a = float4(0, 0, 0, 4), o.b = o.c = 0;\n"
    "    return o;\n"
    "}\n"
    "// A cut face, in the colour of the solid whose far side is seen there, hatched as in a technical drawing\n"
    "float4 ps_cap(W i) : SV_Target {\n"
    "    float3 c = lin(i.paint);\n"
    "    float grey = dot(c, float3(0.21, 0.72, 0.07));\n"
    "    float off = abs(frac((i.v.pos.x + i.v.pos.y) / cap1.w) - 0.5) * cap1.w * 0.707; // pixels from a line's middle\n"
    "    float3 ink = grey > 0.08 ? c * 0.45 : c + 0.10;\n"
    "    return float4(enc(lerp(ink, c * 0.92, smoothstep(0.35, 1.25, off / (size.z * 1.3)))), 1);\n"
    "}\n"
    "float4 ps_outline(G i) : SV_Target { return float4(edge.rgb, 1); }\n";

// ---------------------------------------------------------------------------
// Loading: on the thread

static HRESULT compile(const char *entry, const char *profile, ID3DBlob **out)
{
    ID3DBlob *errors = NULL;
    HRESULT hr = D3DCompile(shader_src, sizeof(shader_src) - 1, "model", NULL, NULL, entry, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
    if (FAILED(hr) && errors)
        rt_log("model: shader %s: %s", entry, (const char *)ID3D10Blob_GetBufferPointer(errors));
    SAFE_RELEASE(errors);
    return hr;
}

bool mv_vertex_shader(ModelView *v, const char *entry, ID3D11VertexShader **out, const D3D11_INPUT_ELEMENT_DESC *in, UINT n,
                      ID3D11InputLayout **layout)
{
    ID3DBlob *b = NULL;
    HRESULT hr = compile(entry, "vs_4_0", &b);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateVertexShader(v->device, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, out);
    if (SUCCEEDED(hr) && layout)
        hr = ID3D11Device_CreateInputLayout(v->device, in, n, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), layout);
    SAFE_RELEASE(b);
    return SUCCEEDED(hr);
}

bool mv_geometry_shader(ModelView *v, const char *entry, ID3D11GeometryShader **out)
{
    ID3DBlob *b = NULL;
    HRESULT hr = compile(entry, "gs_4_0", &b);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateGeometryShader(v->device, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, out);
    SAFE_RELEASE(b);
    return SUCCEEDED(hr);
}

bool mv_pixel_shader(ModelView *v, const char *entry, ID3D11PixelShader **out)
{
    ID3DBlob *b = NULL;
    HRESULT hr = compile(entry, "ps_4_0", &b);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreatePixelShader(v->device, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, out);
    SAFE_RELEASE(b);
    return SUCCEEDED(hr);
}

static bool make_states(ModelView *v)
{
    static const D3D11_INPUT_ELEMENT_DESC mesh[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    static const D3D11_INPUT_ELEMENT_DESC line[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "POSITION", 1, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };
    bool ok = mv_vertex_shader(v, "vs_mesh", &v->vs_mesh, mesh, ARRAY_COUNT(mesh), &v->mesh_layout)
           && mv_vertex_shader(v, "vs_wire", &v->vs_wire, NULL, 0, NULL)
           && mv_vertex_shader(v, "vs_pick", &v->vs_pick, NULL, 0, NULL)
           && mv_vertex_shader(v, "vs_back", &v->vs_back, NULL, 0, NULL)
           && mv_vertex_shader(v, "vs_line", &v->vs_line, line, ARRAY_COUNT(line), &v->line_layout)
           && mv_pixel_shader(v, "ps_mesh", &v->ps_mesh) && mv_pixel_shader(v, "ps_textured", &v->ps_textured)
           && mv_pixel_shader(v, "ps_wire", &v->ps_wire) && mv_pixel_shader(v, "ps_line", &v->ps_line)
           && mv_pixel_shader(v, "ps_pick", &v->ps_pick);
    if (!ok)
        return false;

    D3D11_BUFFER_DESC bd = { 0 };
    bd.ByteWidth = sizeof(ViewParams);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT hr = ID3D11Device_CreateBuffer(v->device, &bd, NULL, &v->cb);

    D3D11_SAMPLER_DESC sd = { 0 };
    sd.Filter = D3D11_FILTER_ANISOTROPIC;
    sd.MaxAnisotropy = 8;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateSamplerState(v->device, &sd, &v->sampler);

    D3D11_BLEND_DESC bld = { 0 };
    bld.RenderTarget[0].BlendEnable = TRUE;
    bld.RenderTarget[0].SrcBlend = bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; // (premultiplied)
    bld.RenderTarget[0].DestBlend = bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp = bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateBlendState(v->device, &bld, &v->blend);

    D3D11_DEPTH_STENCIL_DESC dd = { 0 };
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL; // (reversed: nearer is greater)
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateDepthStencilState(v->device, &dd, &v->depth_on);
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateDepthStencilState(v->device, &dd, &v->depth_read);
    dd.DepthEnable = FALSE;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateDepthStencilState(v->device, &dd, &v->depth_off);

    D3D11_RASTERIZER_DESC rd = { 0 };
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE; // (many files' triangles face either way)
    rd.FrontCounterClockwise = TRUE;
    rd.DepthClipEnable = TRUE;
    rd.MultisampleEnable = TRUE;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRasterizerState(v->device, &rd, &v->solid);
    rd.CullMode = D3D11_CULL_BACK;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRasterizerState(v->device, &rd, &v->solid_front);
    rd.CullMode = D3D11_CULL_FRONT;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRasterizerState(v->device, &rd, &v->solid_back);
    rd.CullMode = D3D11_CULL_NONE;
    rd.FillMode = D3D11_FILL_WIREFRAME;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRasterizerState(v->device, &rd, &v->wires);
    return SUCCEEDED(hr);
}

static ID3D11Buffer *make_buffer(ModelView *v, const void *data, size_t size, UINT bind)
{
    D3D11_BUFFER_DESC bd = { 0 };
    bd.ByteWidth = (UINT)size;
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA init = { data, 0, 0 };
    ID3D11Buffer *b = NULL;
    HRESULT hr = ID3D11Device_CreateBuffer(v->device, &bd, &init, &b);
    if (FAILED(hr))
        rt_log("model: no buffer of %zu bytes (0x%08lx)", size, (unsigned long)hr);
    return SUCCEEDED(hr) ? b : NULL;
}

// The triangles as buffers of at most CHUNK_VERTICES vertices each (most models: one), the groups as parts of them
static bool make_chunks(ModelView *v)
{
    Model *m = &v->model;
    uint32_t *local = rt_alloc(m->nv * sizeof(uint32_t)); // a vertex's place in the chunk being made...
    uint32_t *stamp = rt_alloc(m->nv * sizeof(uint32_t)); // ...if this is that chunk's number (from 1)
    ModelVertex *cv = NULL;
    uint32_t *ci = NULL, *from = NULL;
    size_t ccv = 0, cci = 0, cfrom = 0, nv = 0, ni = 0;
    bool ok = local && stamp, remember = v->hwnd && !m->flat; // (for find_solids)
    int g = 0;
    uint32_t gi = 0; // how far into group g
    while (ok && g < m->ngroups && !model_cancelled(m)) {
        const ModelGroup *gr = &m->groups[g];
        if (gi >= gr->count) {
            g++, gi = 0;
            continue;
        }
        ok = model_room((void **)&v->parts, &v->cparts, v->nparts + 1, sizeof(v->parts[0]));
        if (!ok)
            break;
        DrawPart *part = &v->parts[v->nparts++];
        part->chunk = (int)v->nchunks;
        part->first = (UINT)ni;
        part->texture = gr->texture;
        part->clear = gr->clear;
        uint32_t this_chunk = (uint32_t)v->nchunks + 1;
        while (ok && gi < gr->count && nv + 3 <= CHUNK_VERTICES && ni + 3 <= CHUNK_INDICES) {
            for (int k = 0; ok && k < 3; k++) {
                uint32_t i = m->idx[gr->first + gi + (uint32_t)k];
                if (stamp[i] != this_chunk) {
                    stamp[i] = this_chunk;
                    local[i] = (uint32_t)nv;
                    ok = model_room((void **)&cv, &ccv, nv + 1, sizeof(cv[0]))
                      && (!remember || model_room((void **)&from, &cfrom, nv + 1, sizeof(from[0])));
                    if (ok && remember)
                        from[nv] = i;
                    if (ok)
                        cv[nv++] = m->v[i];
                }
                if (ok && (ok = model_room((void **)&ci, &cci, ni + 1, sizeof(ci[0]))))
                    ci[ni++] = local[i];
            }
            gi += 3;
        }
        part->count = (UINT)ni - part->first;
        bool last = g == m->ngroups - 1 && gi >= gr->count;
        if (ok && (last || nv + 3 > CHUNK_VERTICES || ni + 3 > CHUNK_INDICES)) { // full, or the end
            ok = model_room((void **)&v->chunks, &v->cchunks, v->nchunks + 1, sizeof(v->chunks[0]));
            if (ok) {
                Chunk *c = &v->chunks[v->nchunks++];
                c->vb = make_buffer(v, cv, nv * sizeof(cv[0]), D3D11_BIND_VERTEX_BUFFER);
                c->ib = c->vb ? make_buffer(v, ci, ni * sizeof(ci[0]), D3D11_BIND_INDEX_BUFFER) : NULL;
                ok = c->ib != NULL;
                c->from = from, c->nv = nv;
                from = NULL, cfrom = 0;
            }
            nv = ni = 0;
        }
    }
    rt_free(local);
    rt_free(stamp);
    rt_free(cv);
    rt_free(ci);
    rt_free(from);
    for (size_t i = 0; ok && i < m->nlines && !model_cancelled(m); i += CHUNK_LINES) {
        size_t n = RT_MIN(m->nlines - i, (size_t)CHUNK_LINES);
        ok = model_room((void **)&v->line_chunks, &v->cline_chunks, v->nline_chunks + 1, sizeof(v->line_chunks[0]));
        if (ok) {
            LineChunk *c = &v->line_chunks[v->nline_chunks++];
            c->count = (UINT)n;
            c->vb = make_buffer(v, m->lines + i, n * sizeof(m->lines[0]), D3D11_BIND_VERTEX_BUFFER);
            ok = c->vb != NULL;
        }
    }
    return ok || model_fail(m, "not enough graphics memory for this model");
}

static void free_arrays(Model *m)
{
    rt_free(m->v), rt_free(m->idx), rt_free(m->lines), rt_free(m->dashed);
    m->v = NULL, m->idx = NULL, m->lines = NULL, m->dashed = NULL;
    m->nv = m->nidx = m->nlines = m->ndashed = m->cv = m->cidx = m->clines = m->cdashed = 0;
}

// Which of the model's parts are solids, told to the graphics card: the model is on show meanwhile, and only cutting it
// open needs to know
static void find_solids(ModelView *v)
{
    Model *m = &v->model;
    int64_t t0 = rt_now_hns();
    size_t found[3] = { 0 }, most = 0;
    uint32_t *of = rt_alloc(m->nv * sizeof(uint32_t));
    bool ok = of && model_shells(m, of, found);
    for (size_t i = 0; i < v->nchunks; i++)
        most = RT_MAX(most, v->chunks[i].nv);
    uint32_t *mine = ok && found[SHELL_SOLID] + found[SHELL_UNEVEN] ? rt_alloc(most * sizeof(uint32_t)) : NULL;
    for (size_t i = 0; mine && i < v->nchunks; i++) {
        Chunk *c = &v->chunks[i];
        for (size_t k = 0; k < c->nv; k++)
            mine[k] = of[c->from[k]];
        c->shells = ok ? make_buffer(v, mine, c->nv * sizeof(uint32_t), D3D11_BIND_VERTEX_BUFFER) : NULL;
        ok = c->shells != NULL;
    }
    for (int k = 0; k < 3; k++)
        v->has_kind[k] = ok && found[k];
    if (ok)
        rt_log("model: %zu of its triangles make solids, %zu more uneven ones, %zu are open surfaces; %.1f ms to tell",
               found[SHELL_SOLID], found[SHELL_UNEVEN], found[SHELL_OPEN], (double)(rt_now_hns() - t0) / HNS_PER_MS);
    for (size_t i = 0; i < v->nchunks; i++) {
        rt_free(v->chunks[i].from);
        v->chunks[i].from = NULL;
    }
    rt_free(of);
    rt_free(mine);
}

static DWORD WINAPI load_thread(void *arg)
{
    ModelView *v = arg;
    Model *m = &v->model;
    CoInitializeEx(NULL, COINIT_MULTITHREADED); // (Windows' picture decoders, for textures)
    int64_t t0 = rt_now_hns();
    bool ok = v->data ? model_load_data(v->path, v->data, v->size, false, m, &v->job) : model_load(v->path, m, &v->job);
    v->data = NULL;
    int64_t t1 = rt_now_hns();
    if (ok) {
        v->triangles = m->nidx / 3;
        v->lines = m->nlines;
        v->unlit_only = true;
        for (size_t i = 0; i < m->nv && v->unlit_only; i++)
            v->unlit_only = m->v[i].n[3] < 0;
        m->job = &v->job;
        ok = make_states(v) || model_fail(m, "the graphics card can't show models");
        ok = ok && make_chunks(v) && !model_cancelled(m);
    }
    if (ok)
        rt_log("model: %s, %zu triangles, %zu lines, %d textures; %.1f ms to read, %.1f ms for the graphics card",
               m->format, v->triangles, v->lines, m->ntextures, (double)(t1 - t0) / HNS_PER_MS,
               (double)(rt_now_hns() - t1) / HNS_PER_MS);
    // (the graphics card has them now)
    bool solids = ok && v->hwnd && !m->flat && v->triangles, more = ok && v->hwnd;
    if (!more)
        free_arrays(m);
    v->loaded = ok;
    CoUninitialize();
    InterlockedExchange(&v->done, 1); // (before the message: it may be read before this thread has ended)
    if (v->hwnd)
        PostMessageW(v->hwnd, v->msg, 0, 0);
    if (solids) { // (from here on only what the window doesn't look at: the arrays, the chunks' kinds)
        find_solids(v);
        InterlockedExchange(&v->solids_known, 1);
        PostMessageW(v->hwnd, v->msg, 0, 0); // (one that's cut open already: drawn again)
    }
    if (more) {
        t0 = rt_now_hns();
        bool made = v->triangles + v->lines < MEASURE_MOST && forms_make(&v->forms, m);
        if (made)
            rt_log("model: %u places to measure at; %.1f ms to join them", v->forms.np, (double)(rt_now_hns() - t0) / HNS_PER_MS);
        free_arrays(m);
        InterlockedExchange(&v->forms_known, made ? 1 : -1);
        PostMessageW(v->hwnd, v->msg, 0, 0);
    }
    return 0;
}

static ModelView *open_view(Renderer *r, HWND hwnd, UINT msg, const wchar_t *path, uint8_t *data, size_t size)
{
    ModelView *v = rt_alloc(sizeof(*v));
    if (!v) {
        rt_free(data);
        return NULL;
    }
    v->hwnd = hwnd;
    v->msg = msg;
    v->data = data;
    v->size = size;
    v->path = rt_wcsdup(path);
    v->device = r->device;
    // (8 MB of stack: solids nest, and their readers with them)
    v->thread = v->path ? CreateThread(NULL, (SIZE_T)8 << 20, load_thread, v, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (!v->thread) {
        rt_free(v->data);
        rt_free(v->path);
        rt_free(v);
        return NULL;
    }
    return v;
}

ModelView *modelview_open(Renderer *r, HWND hwnd, UINT msg, const wchar_t *path)
{
    return open_view(r, hwnd, msg, path, NULL, 0);
}

ModelView *modelview_open_data(Renderer *r, const wchar_t *name, uint8_t *data, size_t size)
{
    return open_view(r, NULL, 0, name, data, size);
}

bool modelview_wait(ModelView *v, DWORD ms)
{
    return WaitForSingleObject(v->thread, ms) == WAIT_OBJECT_0;
}

static void release_targets(ModelView *v)
{
    SAFE_RELEASE(v->rtv);
    SAFE_RELEASE(v->dsv);
    SAFE_RELEASE(v->color);
    SAFE_RELEASE(v->depth);
    image_sprite_free(&v->shown);
    v->width = v->height = 0;
}

void modelview_close(ModelView *v)
{
    if (!v)
        return;
    v->job.cancel = 1;
    WaitForSingleObject(v->thread, INFINITE);
    CloseHandle(v->thread);
    release_targets(v);
    for (size_t i = 0; i < v->nchunks; i++) {
        SAFE_RELEASE(v->chunks[i].vb);
        SAFE_RELEASE(v->chunks[i].ib);
        SAFE_RELEASE(v->chunks[i].shells);
        rt_free(v->chunks[i].from);
    }
    for (size_t i = 0; i < v->nline_chunks; i++)
        SAFE_RELEASE(v->line_chunks[i].vb);
    for (int i = 0; v->textures && i < v->model.ntextures; i++)
        image_sprite_free(&v->textures[i]);
    for (int i = 0; i < 3; i++)
        text_sprite_free(&v->labels[i]);
    rt_free(v->textures);
    rt_free(v->chunks);
    rt_free(v->parts);
    rt_free(v->line_chunks);
    mv_cut_free(v);
    mv_measure_free(v);
    mv_shapes_free(v);
    forms_free(&v->forms);
    SAFE_RELEASE(v->vs_mesh);
    SAFE_RELEASE(v->vs_wire);
    SAFE_RELEASE(v->vs_line);
    SAFE_RELEASE(v->vs_back);
    SAFE_RELEASE(v->vs_pick);
    SAFE_RELEASE(v->ps_mesh);
    SAFE_RELEASE(v->ps_textured);
    SAFE_RELEASE(v->ps_wire);
    SAFE_RELEASE(v->ps_line);
    SAFE_RELEASE(v->ps_pick);
    SAFE_RELEASE(v->mesh_layout);
    SAFE_RELEASE(v->line_layout);
    SAFE_RELEASE(v->cb);
    SAFE_RELEASE(v->sampler);
    SAFE_RELEASE(v->blend);
    SAFE_RELEASE(v->depth_on);
    SAFE_RELEASE(v->depth_read);
    SAFE_RELEASE(v->depth_off);
    SAFE_RELEASE(v->solid);
    SAFE_RELEASE(v->solid_front);
    SAFE_RELEASE(v->solid_back);
    SAFE_RELEASE(v->wires);
    SAFE_RELEASE(v->pick_rtv);
    SAFE_RELEASE(v->pick_dsv);
    SAFE_RELEASE(v->pick_tex);
    SAFE_RELEASE(v->pick_depth);
    SAFE_RELEASE(v->pick_read);
    model_free(&v->model);
    rt_free(v->path);
    rt_free(v);
}

// ---------------------------------------------------------------------------
// What it is

// Whether it's loaded; the first time it is, the camera set up and the textures given to the graphics card
ModelState modelview_state(ModelView *v, Renderer *r)
{
    if (!v->taken) {
        if (!InterlockedCompareExchange(&v->done, 0, 0))
            return MODEL_LOADING;
        v->taken = true;
        Model *m = &v->model;
        if (v->loaded) {
            v->middle = v3_scale(v3_add(m->lo, m->hi), 0.5);
            v->radius = v3_dist(m->hi, m->lo) / 2;
            if (!(v->radius > 0))
                v->radius = 1; // (a single point)
            v->y_up = m->y_up;
            v->flat = v->ortho = m->flat;
            modelview_fit(v);
            if (m->ntextures)
                v->textures = rt_alloc((size_t)m->ntextures * sizeof(v->textures[0]));
            for (int i = 0; v->textures && i < m->ntextures; i++) {
                Image *im = &m->textures[i].image;
                renderer_image_set(r, &v->textures[i], im->pixels, im->width, im->height);
                image_free(im);
            }
        }
    }
    return v->loaded ? MODEL_READY : MODEL_FAILED;
}

int modelview_percent(const ModelView *v)
{
    return (int)(v->job.permille / 10);
}

const char *modelview_error(const ModelView *v)
{
    return v->model.err[0] ? v->model.err : "can't be opened";
}

const char *modelview_note(const ModelView *v)
{
    return v->model.note;
}

bool modelview_flat(const ModelView *v)
{
    return v->flat;
}

// "1,234,567"
static void put_count(char *buf, size_t cap, size_t n)
{
    char digits[24];
    rt_snprintf(digits, sizeof(digits), "%zu", n);
    size_t len = rt_strlen(digits), at = 0;
    for (size_t i = 0; i < len && at + 2 < cap; i++) {
        if (i && (len - i) % 3 == 0)
            buf[at++] = ',';
        buf[at++] = digits[i];
    }
    buf[at] = 0;
}

// A length to four figures or so, no zeros after its last
static void put_length(char *buf, size_t cap, double x)
{
    int places = x >= 1000 ? 0 : x >= 100 ? 1 : x >= 1 ? 2 : x >= 0.01 ? 4 : 6;
    rt_snprintf(buf, cap, "%.*f", places, x);
    size_t n = rt_strlen(buf);
    if (places) {
        while (n && buf[n - 1] == '0')
            n--;
        if (n && buf[n - 1] == '.')
            n--;
        buf[n] = 0;
    }
}

void modelview_info(const ModelView *v, char *buf, size_t cap)
{
    const Model *m = &v->model;
    char count[32], x[32], y[32], z[32];
    bool drawing = m->flat || !v->triangles;
    put_count(count, sizeof(count), m->objects ? m->objects : drawing ? v->lines : v->triangles);
    size_t n = m->objects ? m->objects : drawing ? v->lines : v->triangles;
    const char *what = m->objects ? "object" : drawing ? "line" : "triangle";
    put_length(x, sizeof(x), m->hi.x - m->lo.x);
    put_length(y, sizeof(y), m->hi.y - m->lo.y);
    put_length(z, sizeof(z), m->hi.z - m->lo.z);
    if (m->flat)
        rt_snprintf(buf, cap, "%s   %s %s%s   %s \xc3\x97 %s%s%s", m->format, count, what, n == 1 ? "" : "s", x, y,
                    m->unit[0] ? " " : "", m->unit);
    else
        rt_snprintf(buf, cap, "%s   %s %s%s   %s \xc3\x97 %s \xc3\x97 %s%s%s", m->format, count, what, n == 1 ? "" : "s", x,
                    y, z, m->unit[0] ? " " : "", m->unit);
}

// ---------------------------------------------------------------------------
// The camera

// The view's axes in the model's space: to the right, up, and back towards the eye
void mv_axes(const ModelView *v, V3 *right, V3 *up, V3 *back)
{
    V3 U = v->y_up ? v3(0, 1, 0) : v3(0, 0, 1), O = v->y_up ? v3(0, 0, 1) : v3(0, -1, 0), R = v3(1, 0, 0);
    double cy = rt_cos(v->yaw), sy = rt_sin(v->yaw), cp = rt_cos(v->pitch), sp = rt_sin(v->pitch);
    V3 out = v3_add(v3_scale(O, cy), v3_scale(R, sy)); // level, towards the eye
    *right = v3_sub(v3_scale(R, cy), v3_scale(O, sy));
    *back = v3_add(v3_scale(out, cp), v3_scale(U, sp));
    *up = v3_cross(*back, *right);
}

double mv_aspect(const ModelView *v)
{
    return v->width && v->height ? (double)v->width / v->height : 16.0 / 9.0;
}

// All of it in sight from where it's looked at, with a little room round it and in the middle of what the bar at the
// bottom leaves free: the box's corners as they'd be seen, the view moved and scaled to them a few times over
static void fit_now(ModelView *v)
{
    V3 right, up, back, h = v3_scale(v3_sub(v->model.hi, v->model.lo), 0.5);
    mv_axes(v, &right, &up, &back);
    double a = mv_aspect(v), free_h = 1 - v->bar;
    v->target = v3(0, 0, 0);
    v->half = v->radius * (v->ortho ? 1 : 1.2);
    for (int round = 0; round < 8; round++) {
        double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
        for (int i = 0; i < 8; i++) {
            V3 c = v3_sub(v3(i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z), v->target);
            double x = v3_dot(c, right) / (v->half * a), y = v3_dot(c, up) / v->half;
            if (!v->ortho) { // (nearer is bigger; never so near that it's past the eye)
                double w = 1 - v3_dot(c, back) * TAN_HALF_FOV / v->half;
                w = RT_MAX(w, 0.05);
                x /= w, y /= w;
            }
            x0 = RT_MIN(x0, x), x1 = RT_MAX(x1, x), y0 = RT_MIN(y0, y), y1 = RT_MAX(y1, y);
        }
        double grow = RT_MAX((x1 - x0) / 2, (y1 - y0) / 2 / free_h) * 1.08;
        v->target = v3_mad(v3_mad(v->target, right, (x0 + x1) / 2 * a * v->half), up,
                           ((y0 + y1) / 2 - v->bar * grow) * v->half);
        v->half = RT_MAX(v->half * RT_CLAMP(grow, 0.02, 50.0), v->radius * 1e-3);
    }
    v->fitted = true;
}

void modelview_fit(ModelView *v)
{
    v->flat = v->model.flat;
    v->yaw = v->flat ? 0 : CORNER_YAW;
    v->pitch = v->flat ? RT_PI / 2 : CORNER_PITCH;
    v->pivot = v3(0, 0, 0);
    fit_now(v);
}

void modelview_side(ModelView *v, ModelSide side)
{
    static const double yaw[MODEL_SIDES] = { 0, RT_PI, -RT_PI / 2, RT_PI / 2, 0, 0, CORNER_YAW };
    static const double pitch[MODEL_SIDES] = { 0, 0, 0, 0, RT_PI / 2, -RT_PI / 2, CORNER_PITCH };
    v->flat = v->model.flat && side == MODEL_SIDE_TOP;
    v->yaw = yaw[side];
    v->pitch = pitch[side];
    fit_now(v);
}

void modelview_set_look(ModelView *v, ModelLook look)
{
    v->look = look;
}

ModelLook modelview_look(const ModelView *v)
{
    return v->look;
}

void modelview_set_ortho(ModelView *v, bool on)
{
    v->ortho = on;
    if (v->fitted)
        fit_now(v);
}

bool modelview_ortho(const ModelView *v)
{
    return v->ortho;
}

void modelview_set_y_up(ModelView *v, bool on)
{
    v->y_up = on;
    v->flat = false;
    fit_now(v);
}

bool modelview_y_up(const ModelView *v)
{
    return v->y_up;
}

static void set4(float f[4], V3 a, double w)
{
    f[0] = (float)a.x, f[1] = (float)a.y, f[2] = (float)a.z, f[3] = (float)w;
}

static void set_rgba(float f[4], float r, float g, float b, float a)
{
    f[0] = r, f[1] = g, f[2] = b, f[3] = a;
}

// Lines, all or nearly all of it: they're light, on a dark background
static bool is_drawing(const ModelView *v)
{
    return v->model.flat || !v->triangles;
}

ViewParams mv_params(const ModelView *v, float dpi)
{
    ViewParams p;
    memset(&p, 0, sizeof(p));
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    // from where vertices are counted (Model.origin) to the point looked at
    V3 off = v3_sub(v3_sub(v->model.origin, v->middle), v->target);
    double a = mv_aspect(v), dist = v->half / TAN_HALF_FOV;
    double ox = v3_dot(right, off), oy = v3_dot(up, off), oz = v3_dot(back, off);
    if (v->ortho) {
        double deep = v->radius + v3_len(v->target) + v->radius * 0.01;
        set4(p.m[0], v3_scale(right, 1 / (v->half * a)), ox / (v->half * a));
        set4(p.m[1], v3_scale(up, 1 / v->half), oy / v->half);
        set4(p.m[2], v3_scale(back, 0.5 / deep), 0.5 + 0.5 * oz / deep);
        set4(p.m[3], v3(0, 0, 0), 1);
    } else {
        set4(p.m[0], v3_scale(right, 1 / (TAN_HALF_FOV * a)), ox / (TAN_HALF_FOV * a));
        set4(p.m[1], v3_scale(up, 1 / TAN_HALF_FOV), oy / TAN_HALF_FOV);
        set4(p.m[2], v3(0, 0, 0), dist * 0.002); // (clip z: the near plane's distance; over w, 1 there)
        set4(p.m[3], v3_scale(back, -1), dist - oz);
    }
    if (v->picture) {
        for (int i = 0; i < 4; i++) {
            p.m[0][i] = (float)((p.m[0][i] - v->part_x * p.m[3][i]) / v->part);
            p.m[1][i] = (float)((p.m[1][i] - v->part_y * p.m[3][i]) / v->part);
        }
    }
    set4(p.right, right, 0);
    set4(p.up, up, oz); // (w: for the shaders' deep)
    set4(p.back, back, v->ortho ? 0 : 1);
    set4(p.eye, v3_sub(v3_scale(back, dist), off), 1);
    set4(p.upright, v->y_up ? v3(0, 1, 0) : v3(0, 0, 1), 0);
    p.size[0] = (float)v->width, p.size[1] = (float)v->height;
    bool drawing = is_drawing(v);
    p.size[2] = (drawing ? 0.75f : 0.65f) * RT_MAX(dpi, 1.0f);
    p.size[3] = drawing ? 0 : 0.0006f;
    p.pick[2] = p.pick[3] = 1;
    mv_cut_params(v, &p);
    set_rgba(p.plain, 0.70f, 0.74f, 0.80f, 1);
    if (v->look == MODEL_LOOK_WIRES || !v->triangles)
        set_rgba(p.edge, 0.78f, 0.84f, 0.92f, 1);
    else
        set_rgba(p.edge, 0.05f, 0.055f, 0.07f, 1);
    if (v->look == MODEL_LOOK_MESH)
        set_rgba(p.wire, 0.02f, 0.03f, 0.05f, 0.55f);
    else if (v->look == MODEL_LOOK_WIRES && v->model.edges) // (faint, under the edges: what's round has few of those)
        set_rgba(p.wire, 0.50f, 0.58f, 0.70f, 0.20f);
    if (v->model.flat) {
        set_rgba(p.top, 0.085f, 0.092f, 0.108f, 1);
        set_rgba(p.bottom, 0.085f, 0.092f, 0.108f, 1);
    } else {
        set_rgba(p.top, 0.205f, 0.225f, 0.260f, 1);
        set_rgba(p.bottom, 0.070f, 0.075f, 0.088f, 1);
    }
    return p;
}

void modelview_pan(ModelView *v, int dx, int dy)
{
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    double px = 2 * v->half / RT_MAX(v->height, 1u);
    v->target = v3_mad(v3_mad(v->target, right, -dx * px), up, dy * px);
    double far_off = v3_len(v->target), most = v->radius * 4;
    if (far_off > most) // (never so far that it can't be found again)
        v->target = v3_scale(v->target, most / far_off);
    v->fitted = false;
}

void modelview_orbit(ModelView *v, int dx, int dy)
{
    V3 right, up, back, d = v3_sub(v->target, v->pivot);
    mv_axes(v, &right, &up, &back);
    double a = v3_dot(d, right), b = v3_dot(d, up), c = v3_dot(d, back); // the pivot stays where it is on screen
    double turn = RT_PI / RT_MAX((double)RT_MIN(v->width, v->height), 200.0); // half a turn across the window
    v->yaw -= dx * turn;
    v->pitch += dy * turn;
    v->pitch = RT_CLAMP(v->pitch, -RT_PI / 2, RT_PI / 2);
    if (v->yaw > 2 * RT_PI)
        v->yaw -= 2 * RT_PI;
    if (v->yaw < -2 * RT_PI)
        v->yaw += 2 * RT_PI;
    mv_axes(v, &right, &up, &back);
    v->target = v3_mad(v3_mad(v3_mad(v->pivot, right, a), up, b), back, c);
    v->flat = v->fitted = false;
}

// ---------------------------------------------------------------------------
// Drawing

bool mv_set_params(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p)
{
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)v->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
        return false;
    memcpy(map.pData, p, sizeof(*p));
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)v->cb, 0);
    return true;
}

bool mv_make_target(ModelView *v, uint32_t w, uint32_t h, int samples, DXGI_FORMAT format, UINT bind, ID3D11Texture2D **tex)
{
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = (UINT)samples;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bind;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(v->device, &td, NULL, tex));
}

static bool ensure_targets(ModelView *v, uint32_t w, uint32_t h)
{
    bool stencil = v->cut.on && mv_cut_ready(v);
    if (v->rtv && v->width == w && v->height == h && v->stencil == stencil)
        return true;
    release_targets(v);
    v->stencil = stencil;
    DXGI_FORMAT depth = stencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT;
    for (int s = v->model.flat ? 8 : 4; s >= 1; s /= 2) { // (a drawing's thin lines: more of them)
        UINT q = 0, qd = 0;
        if (s > 1 && (FAILED(ID3D11Device_CheckMultisampleQualityLevels(v->device, DXGI_FORMAT_B8G8R8A8_UNORM, (UINT)s, &q))
                      || FAILED(ID3D11Device_CheckMultisampleQualityLevels(v->device, depth, (UINT)s, &qd))
                      || !q || !qd))
            continue;
        if (mv_make_target(v, w, h, s, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET, &v->color)
            && mv_make_target(v, w, h, s, depth, D3D11_BIND_DEPTH_STENCIL, &v->depth)
            && SUCCEEDED(ID3D11Device_CreateRenderTargetView(v->device, (ID3D11Resource *)v->color, NULL, &v->rtv))
            && SUCCEEDED(ID3D11Device_CreateDepthStencilView(v->device, (ID3D11Resource *)v->depth, NULL, &v->dsv))
            && mv_make_target(v, w, h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, &v->shown.tex)
            && SUCCEEDED(ID3D11Device_CreateShaderResourceView(v->device, (ID3D11Resource *)v->shown.tex, NULL, &v->shown.srv))) {
            if (v->samples != s)
                rt_log("model: drawn at %ux%u, %d samples a pixel", w, h, s);
            v->samples = s;
            v->width = v->shown.width = w;
            v->height = v->shown.height = h;
            return true;
        }
        release_targets(v);
    }
    if (!stencil)
        return false;
    rt_log("model: no stencil buffer: cut open without its faces filled in");
    v->cut.failed = true;
    return ensure_targets(v, w, h);
}

// The triangles of the parts that are (clear) or aren't see-through
void mv_draw_parts(ModelView *v, ID3D11DeviceContext *c, bool clear, bool textured)
{
    int bound = -1, texture = -2;
    for (size_t i = 0; i < v->nparts; i++) {
        const DrawPart *p = &v->parts[i];
        if (p->clear != clear || !p->count)
            continue;
        if (p->chunk != bound) {
            ID3D11Buffer *vb[2] = { v->chunks[p->chunk].vb, v->chunks[p->chunk].shells };
            UINT stride[2] = { sizeof(ModelVertex), sizeof(uint32_t) }, offset[2] = { 0, 0 };
            ID3D11DeviceContext_IASetVertexBuffers(c, 0, vb[1] && v->cut.on ? 2 : 1, vb, stride, offset);
            ID3D11DeviceContext_IASetIndexBuffer(c, v->chunks[p->chunk].ib, DXGI_FORMAT_R32_UINT, 0);
            bound = p->chunk;
        }
        int t = v->textures && p->texture >= 0 && v->textures[p->texture].srv ? p->texture : -1;
        if (textured && t != texture) {
            ID3D11DeviceContext_PSSetShader(c, t >= 0 ? v->ps_textured : v->ps_mesh, NULL, 0);
            if (t >= 0)
                ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &v->textures[t].srv);
            texture = t;
        }
        ID3D11DeviceContext_DrawIndexed(c, p->count, p->first, 0);
    }
}

void mv_draw_lines(ModelView *v, ID3D11DeviceContext *c)
{
    ID3D11DeviceContext_IASetInputLayout(c, v->line_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(c, v->vs_line, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, v->ps_line, NULL, 0);
    ID3D11DeviceContext_RSSetState(c, v->solid);
    for (size_t i = 0; i < v->nline_chunks; i++) {
        UINT stride = sizeof(ModelLine), offset = 0;
        ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1, &v->line_chunks[i].vb, &stride, &offset);
        ID3D11DeviceContext_DrawInstanced(c, 4, v->line_chunks[i].count, 0, 0);
    }
}

void mv_use_mesh(ModelView *v, ID3D11DeviceContext *c, ID3D11VertexShader *vs)
{
    ID3D11DeviceContext_IASetInputLayout(c, v->mesh_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
}

void modelview_render(ModelView *v, Renderer *r, float dpi)
{
    if (!v->taken || !v->loaded || !r->width || !r->height)
        return;
    if (!ensure_targets(v, r->width, r->height)) {
        rt_log("model: no target to draw into at %ux%u", r->width, r->height);
        return;
    }
    double bar = v->picture ? 0 : 56 * dpi / v->height;
    if (v->fitted && (v->width != v->fit_w || v->height != v->fit_h)) { // the window has another shape now
        v->bar = RT_MIN(bar, 0.4);
        v->fit_w = v->width, v->fit_h = v->height;
        fit_now(v);
    }
    ID3D11DeviceContext *c = r->ctx;
    ViewParams p = mv_params(v, dpi);
    if (!mv_set_params(v, c, &p))
        return;
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &none);
    D3D11_VIEWPORT vp = { 0, 0, (float)v->width, (float)v->height, 0, 1 };
    static const float nothing[4] = { 0, 0, 0, 0 };
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &v->rtv, v->dsv);
    ID3D11DeviceContext_ClearRenderTargetView(c, v->rtv, nothing);
    ID3D11DeviceContext_ClearDepthStencilView(c, v->dsv, D3D11_CLEAR_DEPTH | (v->stencil ? D3D11_CLEAR_STENCIL : 0), 0, 0);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetState(c, v->solid);
    ID3D11DeviceContext_OMSetBlendState(c, v->blend, NULL, 0xffffffff);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_GSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_PSSetSamplers(c, 0, 1, &v->sampler);

    ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_off, 0);
    if (!v->picture || is_drawing(v)) { // the background
        ID3D11DeviceContext_IASetInputLayout(c, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(c, v->vs_back, NULL, 0);
        ID3D11DeviceContext_PSSetShader(c, v->ps_line, NULL, 0);
        ID3D11DeviceContext_Draw(c, 4, 0);
    }

    // A drawing is painted in its file's order; a model by depth
    bool wires = v->look == MODEL_LOOK_WIRES && !v->unlit_only;
    if (!v->model.flat)
        ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_on, 0);
    if (v->nparts && !wires) {
        if (v->cut.on && v->stencil && mv_cut_parts(v, c, &p)) {
            mv_cut_fill(v, c, &p, NULL);
            ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_on, 0);
        } else {
            mv_use_mesh(v, c, v->vs_mesh);
            mv_draw_parts(v, c, false, true);
        }
    }
    if (v->nparts && (wires || (v->look == MODEL_LOOK_MESH && !v->unlit_only))) {
        if (wires && v->model.edges)
            ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_read, 0);
        mv_use_mesh(v, c, v->vs_wire);
        ID3D11DeviceContext_PSSetShader(c, v->ps_wire, NULL, 0);
        ID3D11DeviceContext_RSSetState(c, v->wires);
        mv_draw_parts(v, c, false, false);
        if (wires)
            mv_draw_parts(v, c, true, false);
        ID3D11DeviceContext_RSSetState(c, v->solid);
        if (!v->model.flat)
            ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_on, 0);
    }
    if (v->nline_chunks)
        mv_draw_lines(v, c);
    if (v->nparts && !wires) { // see-through parts last, their far sides first
        mv_use_mesh(v, c, v->vs_mesh);
        if (!v->model.flat)
            ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_read, 0);
        ID3D11DeviceContext_RSSetState(c, v->solid_back);
        mv_draw_parts(v, c, true, true);
        ID3D11DeviceContext_RSSetState(c, v->solid_front);
        mv_draw_parts(v, c, true, true);
    }
    if (v->cut.on && v->nparts && mv_cut_ready(v)) {
        ID3D11DeviceContext_RSSetState(c, v->solid);
        ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_on, 0);
        mv_cut_outline(v, c, v->cut.ps_outline);
    }
    if (v->measure.mode != MEASURE_OFF)
        mv_measure_lines(v, c, &p, dpi);

    if (v->samples > 1)
        ID3D11DeviceContext_ResolveSubresource(c, (ID3D11Resource *)v->shown.tex, 0, (ID3D11Resource *)v->color, 0,
                                               DXGI_FORMAT_B8G8R8A8_UNORM);
    else
        ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)v->shown.tex, (ID3D11Resource *)v->color);
    ID3D11DeviceContext_OMSetDepthStencilState(c, NULL, 0); // (renderer_begin sets the rest)
}

// The finished picture's pixels (rt_alloc'd)
static uint32_t *read_shown(ModelView *v, Renderer *r)
{
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = v->width;
    td.Height = v->height;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *copy = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11Device_CreateTexture2D(v->device, &td, NULL, &copy)))
        return NULL;
    ID3D11DeviceContext_CopyResource(r->ctx, (ID3D11Resource *)copy, (ID3D11Resource *)v->shown.tex);
    uint32_t *px = NULL;
    if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &map))) {
        px = rt_alloc((size_t)v->width * v->height * 4);
        for (uint32_t y = 0; px && y < v->height; y++)
            memcpy(px + (size_t)y * v->width, (const uint8_t *)map.pData + (size_t)y * map.RowPitch, (size_t)v->width * 4);
        ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)copy, 0);
    }
    SAFE_RELEASE(copy);
    return px;
}

// The part of the view that what px (the picture of it, nothing behind it) shows just fits; false if it does already, or
// shows nothing. (The camera stays where it is: moved closer, what's near would grow more than what's far.)
static bool fit_seen(ModelView *v, const uint32_t *px)
{
    uint32_t x0 = v->width, x1 = 0, y0 = v->height, y1 = 0;
    for (uint32_t y = 0; y < v->height; y++)
        for (uint32_t x = 0; x < v->width; x++)
            if (px[(size_t)y * v->width + x] >> 24) {
                x0 = RT_MIN(x0, x), x1 = RT_MAX(x1, x + 1);
                y0 = RT_MIN(y0, y), y1 = RT_MAX(y1, y + 1);
            }
    if (x1 <= x0)
        return false;
    double w = v->width, h = v->height, grow = RT_MAX((x1 - x0) / w, (y1 - y0) / h) * 1.04;
    double dx = (x0 + x1) / w - 1, dy = 1 - (y0 + y1) / h; // its middle, from the picture's (-1 to 1)
    if (grow > 0.97 && grow <= 1 && dx > -0.02 && dx < 0.02 && dy > -0.02 && dy < 0.02)
        return false;
    v->part_x = dx, v->part_y = dy, v->part = grow;
    return true;
}

// (under the picture, a pixel beyond its edge: each pixel takes it from neighbours less see-through than itself, so that
// what's half see-through has it round it and not all over)
bool modelview_outline(uint32_t **px, uint32_t w, uint32_t h)
{
    uint32_t *out = rt_alloc((size_t)w * h * 4);
    if (!out)
        return false;
    memcpy(out, *px, (size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *to = (uint8_t *)&out[(size_t)y * w + x];
            if (to[3] == 255)
                continue;
            double most = 0;
            for (uint32_t j = y ? y - 1 : 0; j <= y + 1 && j < h; j++)
                for (uint32_t i = x ? x - 1 : 0; i <= x + 1 && i < w; i++) {
                    const uint8_t *s = (const uint8_t *)&(*px)[(size_t)j * w + i];
                    if (s[3] <= to[3])
                        continue;
                    double grey = (0.07 * s[0] + 0.72 * s[1] + 0.21 * s[2]) / s[3];
                    double k = grey < 0.3 ? (0.3 - grey) / 0.3 * 0.9 : grey > 0.85 ? (grey - 0.85) / 0.15 * 0.5 : 0;
                    k *= s[3] / 255.0 * (i != x && j != y ? 0.7 : 1) * RT_MIN((s[3] - to[3]) / 64.0, 1.0);
                    most = RT_MAX(most, k);
                }
            double add = most * (255 - to[3]);
            for (int k = 0; k < 4; k++)
                to[k] = (uint8_t)(to[k] + add * (k == 3 ? 1 : 0.55));
        }
    rt_free(*px);
    *px = out;
    return true;
}

bool modelview_picture(ModelView *v, Renderer *r, uint32_t size, ModelPicture *out)
{
    memset(out, 0, sizeof(*out));
    if (!v->taken || !v->loaded || !size || size > 4096)
        return false;
    uint32_t w = size, h = size;
    if (v->model.flat) { // a drawing's own shape, but never a mere strip
        double x = v->model.hi.x - v->model.lo.x, y = v->model.hi.y - v->model.lo.y;
        if (x > y)
            h = (uint32_t)(size * RT_MAX(y / x, 1.0 / 3));
        else if (y > x)
            w = (uint32_t)(size * RT_MAX(x / y, 1.0 / 3));
        w = RT_MAX(w, 1u), h = RT_MAX(h, 1u);
    }
    // Drawn `by` times as large and averaged, so that it's clean however small; its lines a little thinner there
    uint32_t by = RT_CLAMP((511 + size) / size, 1u, 8u);
    float line = (float)(RT_CLAMP(size / 256.0, 0.6, 2.0) * by / 1.3);
    uint32_t was_w = r->width, was_h = r->height;
    bool ok = true, clear = !is_drawing(v);
    uint32_t *big = NULL;
    v->picture = true;
    v->part_x = v->part_y = 0, v->part = 1;
    r->width = w * by, r->height = h * by;
    for (int round = 0;; round++) {
        modelview_render(v, r, line);
        rt_free(big);
        big = v->width == r->width && v->height == r->height ? read_shown(v, r) : NULL; // (other sizes: it wasn't drawn)
        ok = big != NULL;
        // (a model seldom fills its box's corners: once more, closer in to what's seen of it)
        if (!ok || !clear || round || !fit_seen(v, big))
            break;
    }
    v->picture = false;
    r->width = was_w, r->height = was_h;
    uint32_t *px = ok ? rt_alloc((size_t)w * h * 4) : NULL;
    for (uint32_t y = 0; px && y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t sum[4] = { 0 }, n = by * by;
            for (uint32_t j = 0; j < by; j++) {
                const uint8_t *s = (const uint8_t *)(big + (size_t)(y * by + j) * v->width + (size_t)x * by);
                for (uint32_t i = 0; i < by; i++)
                    for (uint32_t k = 0; k < 4; k++)
                        sum[k] += s[4 * i + k];
            }
            uint8_t *to = (uint8_t *)&px[(size_t)y * w + x];
            for (int k = 0; k < 4; k++)
                to[k] = (uint8_t)((sum[k] + n / 2) / n);
        }
    rt_free(big);
    if (px && clear && !modelview_outline(&px, w, h)) {
        rt_free(px);
        px = NULL;
    }
    out->pixels = px, out->width = w, out->height = h, out->clear = clear;
    return px != NULL;
}

// The three axes in the bottom left corner, above the controls: X red, Y green, Z blue
static void draw_axes(ModelView *v, Renderer *r, float dpi)
{
    static const wchar_t *const names[3] = { L"X", L"Y", L"Z" };
    static const float rgb[3][3] = { { 0.95f, 0.36f, 0.33f }, { 0.45f, 0.80f, 0.36f }, { 0.38f, 0.62f, 1.0f } };
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    float size = 30 * dpi, cx = 52 * dpi, cy = (float)r->height - 128 * dpi;
    if (r->height < 320 * dpi || r->width < 320 * dpi)
        return;
    double rx[3] = { right.x, right.y, right.z }, ux[3] = { up.x, up.y, up.z }, bx[3] = { back.x, back.y, back.z };
    int order[3] = { 0, 1, 2 }; // the furthest first
    for (int i = 0; i < 2; i++)
        for (int k = 0; k < 2 - i; k++)
            if (bx[order[k]] > bx[order[k + 1]]) {
                int t = order[k];
                order[k] = order[k + 1], order[k + 1] = t;
            }
    for (int i = 0; i < 3; i++) {
        int a = order[i];
        float x = (float)rx[a] * size, y = -(float)ux[a] * size;
        // a line as a row of dots: the renderer's quads stand upright
        float dot = 2.2f * dpi;
        int n = (int)(size / (dot * 0.4f));
        for (int k = 0; k <= n; k++) {
            float t = (float)k / (float)n;
            renderer_fill_shape(r, SHAPE_ELLIPSE, cx + x * t - dot / 2, cy + y * t - dot / 2, dot, dot, rgb[a][0], rgb[a][1],
                                rgb[a][2], 1);
        }
        renderer_text_set(r, &v->labels[a], names[a], (int)(12 * dpi), true);
        float lx = cx + (float)rx[a] * (size + 11 * dpi), ly = cy - (float)ux[a] * (size + 11 * dpi);
        renderer_draw_text_rgb(r, &v->labels[a], (float)(int)(lx - (float)v->labels[a].width / 2),
                               (float)(int)(ly - (float)v->labels[a].height / 2), rgb[a][0], rgb[a][1], rgb[a][2], 1);
    }
}

void modelview_draw(ModelView *v, Renderer *r, float dpi)
{
    if (!v->taken || !v->loaded || !v->shown.srv)
        return;
    renderer_draw_image(r, &v->shown, 0, 0, (float)r->width, (float)r->height, NULL, 0, 1);
    if (!v->flat)
        draw_axes(v, r, dpi);
    if (v->measure.mode != MEASURE_OFF)
        mv_measure_draw(v, r, dpi);
}

// ---------------------------------------------------------------------------
// What's under the mouse

static bool ensure_pick(ModelView *v)
{
    if (v->pick_read)
        return true;
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = td.Height = td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return mv_make_target(v, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_RENDER_TARGET, &v->pick_tex)
        && mv_make_target(v, 1, 1, 1, DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL, &v->pick_depth)
        && SUCCEEDED(ID3D11Device_CreateRenderTargetView(v->device, (ID3D11Resource *)v->pick_tex, NULL, &v->pick_rtv))
        && SUCCEEDED(ID3D11Device_CreateDepthStencilView(v->device, (ID3D11Resource *)v->pick_depth, NULL, &v->pick_dsv))
        && SUCCEEDED(ID3D11Device_CreateTexture2D(v->device, &td, NULL, &v->pick_read));
}

// How far what's at pixel (x, y) lies in front of the target's plane, towards the eye; false where there's nothing
static bool pick(ModelView *v, Renderer *r, int x, int y, double *z)
{
    if (!v->nparts || !v->width || v->model.flat)
        return false;
    if (v->cut.on) // (its filled-in faces too)
        return mv_depth_at(v, r, x, y, z);
    if (!ensure_pick(v))
        return false;
    ID3D11DeviceContext *c = r->ctx;
    ViewParams p = mv_params(v, 1);
    p.pick[0] = ((float)x + 0.5f) / (float)v->width * 2 - 1;
    p.pick[1] = 1 - ((float)y + 0.5f) / (float)v->height * 2;
    p.pick[2] = (float)v->width, p.pick[3] = (float)v->height;
    if (!mv_set_params(v, c, &p))
        return false;
    static const float nothing[4] = { 1e30f, 1e30f, 1e30f, 1e30f };
    D3D11_VIEWPORT vp = { 0, 0, 1, 1, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &v->pick_rtv, v->pick_dsv);
    ID3D11DeviceContext_ClearRenderTargetView(c, v->pick_rtv, nothing);
    ID3D11DeviceContext_ClearDepthStencilView(c, v->pick_dsv, D3D11_CLEAR_DEPTH, 0, 0);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetState(c, v->solid);
    ID3D11DeviceContext_OMSetBlendState(c, NULL, NULL, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_on, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &v->cb);
    mv_use_mesh(v, c, v->vs_pick);
    ID3D11DeviceContext_PSSetShader(c, v->ps_pick, NULL, 0);
    mv_draw_parts(v, c, false, false);
    mv_draw_parts(v, c, true, false);
    ID3D11DeviceContext_OMSetDepthStencilState(c, NULL, 0);
    ID3D11DeviceContext_OMSetRenderTargets(c, 0, NULL, NULL);
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)v->pick_read, (ID3D11Resource *)v->pick_tex);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)v->pick_read, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    float f;
    memcpy(&f, map.pData, sizeof(f));
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)v->pick_read, 0);
    *z = f;
    return f > -1e29f && f < 1e29f;
}

// The target moved along the line of sight to what's at (x, y), the view staying as it is: zooming then closes in on
// that, not on a point behind it
static void look_at_surface(ModelView *v, Renderer *r, int x, int y)
{
    double z, dist = v->half / TAN_HALF_FOV;
    if (!pick(v, r, x, y, &z) || (!v->ortho && z > dist * 0.999))
        return;
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    v->target = v3_mad(v->target, back, z);
    if (!v->ortho)
        v->half = (dist - z) * TAN_HALF_FOV;
}

void modelview_grab(ModelView *v, Renderer *r, int x, int y)
{
    // The whole of it in sight turns round its middle; closer in, round what was taken hold of
    v->pivot = v3(0, 0, 0);
    if (v->half > v->radius * 0.6)
        return;
    look_at_surface(v, r, x, y);
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    double nx = ((double)x + 0.5) / v->width * 2 - 1, ny = 1 - ((double)y + 0.5) / v->height * 2;
    v->pivot = v3_mad(v3_mad(v->target, right, nx * v->half * mv_aspect(v)), up, ny * v->half);
}

void modelview_zoom(ModelView *v, Renderer *r, double factor, int x, int y)
{
    if (!v->width || !v->height)
        return;
    int64_t now = rt_now_hns();
    if (now - v->picked_at > 400 * HNS_PER_MS || x != v->picked_x || y != v->picked_y) {
        look_at_surface(v, r, x, y); // (once for a run of wheel turns)
        v->picked_x = x, v->picked_y = y;
    }
    v->picked_at = now;
    double to = RT_CLAMP(v->half / factor, v->radius * 2e-6, v->radius * 40);
    double nx = ((double)x + 0.5) / v->width * 2 - 1, ny = 1 - ((double)y + 0.5) / v->height * 2;
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    v->target = v3_mad(v3_mad(v->target, right, nx * mv_aspect(v) * (v->half - to)), up, ny * (v->half - to));
    v->half = to;
    v->fitted = false;
}
