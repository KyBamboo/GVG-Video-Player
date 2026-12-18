// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelcut.c - a 3D model cut open: what's on one side of a plane isn't drawn, and the solids it goes through are filled
// in. See modelview.h.
//
// The graphics card does it all, so that the plane can be moved through a big model as smoothly as the model turns. Every
// vertex shader says how far its place is inside the plane, and Direct3D leaves out what's outside. What's left of a solid
// is open where it was cut, and its inside shows. To fill it in, the stencil buffer counts the faces along each pixel's
// line of sight from the plane on: up for one seen from behind, down for one seen from the front. Where that doesn't come
// to 0, the line leaves more solids than it enters, so it was in one at the plane: that pixel is cut face. (The eye has to
// be on the side that's gone: from the other, what's left of the solid is in front of its cut face anyway.) Where some of
// a solid's faces are the wrong way round, only whether their number is odd says something: that has a bit of its own.
//
// Both are counted in one go, after the one clearing of the whole buffer at the start. Clearing only the stencil half way,
// to count the second kind after the first, made an AMD card miss a block of 8 x 8 pixels about once in a thousand times.
//
// Only parts of the model that close are counted (shells.c). An open surface has no inside: cut, it's a line.
#include "modelview_in.h"
#include "shells.h"

static double axis_of(V3 a, int axis)
{
    return axis == 0 ? a.x : axis == 1 ? a.y : a.z;
}

// Where the plane is along its axis, in the file's coordinates. (Never quite at the model's ends: a face there would lie
// in it.)
static double cut_place(const ModelView *v)
{
    double lo = axis_of(v->model.lo, v->cut.axis), hi = axis_of(v->model.hi, v->cut.axis);
    return lo + RT_CLAMP(v->cut.at, 1e-5, 1 - 1e-5) * (hi - lo);
}

void mv_cut_params(const ModelView *v, ViewParams *p)
{
    p->cut[0] = p->cut[1] = p->cut[2] = 0, p->cut[3] = 1; // (everything's kept)
    if (!v->cut.on)
        return;
    const Model *m = &v->model;
    int axis = v->cut.axis;
    double at = cut_place(v) - axis_of(m->origin, axis), sign = v->cut.below ? -1 : 1;
    p->cut[axis] = (float)sign;
    p->cut[3] = (float)(-sign * at);
    // the plane as far as the model goes, and a little more
    V3 size = v3_sub(m->hi, m->lo), more = v3_scale(size, 0.01), lo = v3_sub(v3_sub(m->lo, more), m->origin);
    int s = (axis + 1) % 3, t = (axis + 2) % 3;
    double place[3] = { lo.x, lo.y, lo.z };
    place[axis] = at;
    for (int k = 0; k < 3; k++)
        p->cap0[k] = (float)place[k];
    p->cap1[s] = (float)(axis_of(size, s) * 1.02);
    p->cap2[t] = (float)(axis_of(size, t) * 1.02);
    p->cap1[3] = p->size[2] * 14;
}

#define COUNTED 0x7f // the solids' faces, in the stencil
#define ODD 0x80     // the uneven ones'

static bool depth_state(ModelView *v, D3D11_COMPARISON_FUNC depth, bool write, D3D11_COMPARISON_FUNC stencil, UINT8 mask,
                        D3D11_STENCIL_OP front, D3D11_STENCIL_OP behind, ID3D11DepthStencilState **out)
{
    D3D11_DEPTH_STENCIL_DESC d = { 0 };
    d.DepthEnable = TRUE;
    d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = depth;
    d.StencilEnable = TRUE;
    d.StencilReadMask = 0xff;
    d.StencilWriteMask = mask;
    d.FrontFace.StencilFailOp = d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
    d.FrontFace.StencilFunc = stencil;
    d.BackFace = d.FrontFace;
    d.FrontFace.StencilPassOp = front;
    d.BackFace.StencilPassOp = behind;
    return SUCCEEDED(ID3D11Device_CreateDepthStencilState(v->device, &d, out));
}

bool mv_cut_ready(ModelView *v)
{
    if (v->cut.made || v->cut.failed)
        return v->cut.made;
    static const D3D11_INPUT_ELEMENT_DESC in[] = { // (the first two are all vs_count reads)
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "SHELL", 0, DXGI_FORMAT_R8G8B8A8_UINT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    bool ok = mv_vertex_shader(v, "vs_raw", &v->cut.vs_raw, NULL, 0, NULL)
           && mv_vertex_shader(v, "vs_solid", &v->cut.vs_solid, in, ARRAY_COUNT(in), &v->cut.solid_layout)
           && mv_vertex_shader(v, "vs_count", &v->cut.vs_count, in, 2, &v->cut.count_layout)
           && mv_vertex_shader(v, "vs_cap", &v->cut.vs_cap, NULL, 0, NULL)
           && mv_geometry_shader(v, "gs_cut", &v->cut.gs_cut)
           && mv_pixel_shader(v, "ps_cap", &v->cut.ps_cap) && mv_pixel_shader(v, "ps_outline", &v->cut.ps_outline)
           && depth_state(v, D3D11_COMPARISON_ALWAYS, false, D3D11_COMPARISON_ALWAYS, COUNTED, D3D11_STENCIL_OP_DECR,
                          D3D11_STENCIL_OP_INCR, &v->cut.count[0]) // (round from 0 to 127 and back)
           && depth_state(v, D3D11_COMPARISON_ALWAYS, false, D3D11_COMPARISON_ALWAYS, ODD, D3D11_STENCIL_OP_INVERT,
                          D3D11_STENCIL_OP_INVERT, &v->cut.count[1])
           && depth_state(v, D3D11_COMPARISON_EQUAL, false, D3D11_COMPARISON_NOT_EQUAL, 0, D3D11_STENCIL_OP_KEEP,
                          D3D11_STENCIL_OP_KEEP, &v->cut.fill)
           && depth_state(v, D3D11_COMPARISON_GREATER_EQUAL, true, D3D11_COMPARISON_NOT_EQUAL, 0, D3D11_STENCIL_OP_KEEP,
                          D3D11_STENCIL_OP_KEEP, &v->cut.shut);
    if (!ok)
        rt_log("model: no shaders to cut it open with");
    v->cut.made = ok;
    v->cut.failed = !ok;
    return ok;
}

// Whether the eye is on the side that's left out
static bool eye_outside(const ViewParams *p)
{
    const float *e = p->back[3] > 0 ? p->eye : p->back; // (orthographic: as far off as you like)
    return p->cut[0] * e[0] + p->cut[1] * e[1] + p->cut[2] * e[2] + (p->back[3] > 0 ? p->cut[3] : 0) < 0;
}

static bool to_fill(ModelView *v, const ViewParams *p)
{
    return InterlockedCompareExchange(&v->solids_known, 0, 0) && (v->has_kind[SHELL_SOLID] || v->has_kind[SHELL_UNEVEN])
        && eye_outside(p) && mv_cut_ready(v);
}

static void use_solids(ID3D11DeviceContext *c, ID3D11InputLayout *layout, ID3D11VertexShader *vs)
{
    ID3D11DeviceContext_IASetInputLayout(c, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(c, vs, NULL, 0);
}

bool mv_cut_parts(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p)
{
    if (!to_fill(v, p))
        return false;
    use_solids(c, v->cut.solid_layout, v->cut.vs_solid);
    mv_draw_parts(v, c, false, true);
    return true;
}

void mv_cut_fill(ModelView *v, ID3D11DeviceContext *c, ViewParams *p, ID3D11PixelShader *pass)
{
    if (!to_fill(v, p))
        return;
    ID3D11DeviceContext_RSSetState(c, v->solid);
    for (int k = 0; k < 2; k++) {
        ShellKind kind = k ? SHELL_UNEVEN : SHELL_SOLID;
        if (!v->has_kind[kind])
            continue;
        p->cap0[3] = (float)kind;
        if (!mv_set_params(v, c, p))
            return;
        ID3D11DeviceContext_OMSetDepthStencilState(c, v->cut.count[k], 0);
        use_solids(c, v->cut.count_layout, v->cut.vs_count);
        ID3D11DeviceContext_PSSetShader(c, NULL, NULL, 0);
        mv_draw_parts(v, c, false, false);
    }
    // what's seen there is the solid's far side: the same triangles again (by the same vertex shader, so that their
    // depths are the same to the last bit), as cut faces
    if (!pass) {
        ID3D11DeviceContext_OMSetDepthStencilState(c, v->cut.fill, 0);
        use_solids(c, v->cut.solid_layout, v->cut.vs_solid);
        ID3D11DeviceContext_PSSetShader(c, v->cut.ps_cap, NULL, 0);
        mv_draw_parts(v, c, false, false);
    }
    // and the plane itself into the depth buffer, so that they're in front of what they hide
    ID3D11DeviceContext_OMSetDepthStencilState(c, v->cut.shut, 0);
    ID3D11DeviceContext_IASetInputLayout(c, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(c, v->cut.vs_cap, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, pass, NULL, 0);
    ID3D11DeviceContext_Draw(c, 4, 0);
}

void mv_cut_outline(ModelView *v, ID3D11DeviceContext *c, ID3D11PixelShader *ps)
{
    if (!mv_cut_ready(v))
        return;
    mv_use_mesh(v, c, v->cut.vs_raw);
    ID3D11DeviceContext_GSSetShader(c, v->cut.gs_cut, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, ps, NULL, 0);
    mv_draw_parts(v, c, false, false);
    mv_draw_parts(v, c, true, false);
    ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
}

void mv_cut_free(ModelView *v)
{
    SAFE_RELEASE(v->cut.vs_raw);
    SAFE_RELEASE(v->cut.vs_solid);
    SAFE_RELEASE(v->cut.vs_count);
    SAFE_RELEASE(v->cut.vs_cap);
    SAFE_RELEASE(v->cut.gs_cut);
    SAFE_RELEASE(v->cut.ps_cap);
    SAFE_RELEASE(v->cut.ps_outline);
    SAFE_RELEASE(v->cut.solid_layout);
    SAFE_RELEASE(v->cut.count_layout);
    SAFE_RELEASE(v->cut.count[0]);
    SAFE_RELEASE(v->cut.count[1]);
    SAFE_RELEASE(v->cut.fill);
    SAFE_RELEASE(v->cut.shut);
}

// ---------------------------------------------------------------------------
// Where it's cut

bool modelview_can_cut(const ModelView *v)
{
    return !v->model.flat;
}

void modelview_cut(ModelView *v, int axis)
{
    v->cut.on = axis >= 0 && axis < 3 && modelview_can_cut(v);
    if (!v->cut.on)
        return;
    if (axis != v->cut.axis || !(v->cut.at > 0)) // (again across the same axis: where it was)
        v->cut.at = 0.5;
    v->cut.axis = axis;
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    v->cut.below = axis_of(back, axis) > 0;
}

void modelview_cut_flip(ModelView *v)
{
    v->cut.below = !v->cut.below;
}

int modelview_cut_axis(const ModelView *v)
{
    return v->cut.on ? v->cut.axis : -1;
}

int modelview_facing(const ModelView *v)
{
    V3 right, up, back;
    mv_axes(v, &right, &up, &back);
    double x = back.x * back.x, y = back.y * back.y, z = back.z * back.z;
    return x > y && x > z ? 0 : y > z ? 1 : 2;
}

double modelview_cut_at(const ModelView *v)
{
    return v->cut.at;
}

void modelview_cut_move(ModelView *v, double at)
{
    v->cut.at = RT_CLAMP(at, 0.0, 1.0);
}

void modelview_cut_text(const ModelView *v, char *buf, size_t cap)
{
    const Model *m = &v->model;
    double lo = axis_of(m->lo, v->cut.axis), hi = axis_of(m->hi, v->cut.axis), size = hi - lo;
    int places = size >= 1000 ? 0 : size >= 100 ? 1 : size >= 1 ? 2 : size >= 0.01 ? 4 : 6; // (a hundredth of it or less)
    rt_snprintf(buf, cap, "%.*f%s%s", places, lo + v->cut.at * size, m->unit[0] ? " " : "", m->unit);
}
