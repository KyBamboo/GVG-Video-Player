// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelmeasure.c - what's under the mouse on a 3D model, and the distance between two such points. See modelview.h. (Whole
// faces and edges: modelshapes.c.)
//
// The model's triangles are only on the graphics card by the time it's shown, so it is asked: a little picture is drawn of
// the pixels round the mouse in which each pixel holds the corners of the triangle (or the ends of the line) seen there,
// and how deep it is. From those the point is worked out in double precision. A corner near the mouse is taken before an
// edge, an edge before the surface, so that clicking roughly at a corner gives the corner itself.
#include "modelview_in.h"

#define PROBE_MOST 24 // pixels to each side of the middle one
#define PROBE_ACROSS (2 * PROBE_MOST + 1)
#define PROBE_CELLS (PROBE_ACROSS * PROBE_ACROSS)
#define MOST_NEAR 128 // triangles and lines looked at that meet in one place
#define MOST_TRIED 256
#define SMOOTH_COS 0.985 // ten degrees: less of a turn is something round, cut into pieces

typedef enum CellKind {
    CELL_EMPTY,
    CELL_TRIANGLE,
    CELL_LINE,
    CELL_OUTLINE, // the cut's
    CELL_CUT,     // its plane, inside a solid
} CellKind;

struct Probe {
    int r, n;                   // how far it reaches from the middle, and how many pixels across
    float a[PROBE_CELLS][4];    // a corner, the kind
    float b[PROBE_CELLS][4];    // another, the depth
    float c[PROBE_CELLS][4];    // the third
};

static double magnitude(double x)
{
    return x < 0 ? -x : x;
}

// ---------------------------------------------------------------------------
// Asking the graphics card

static bool ready(ModelView *v)
{
    if (v->measure.made || v->measure.failed)
        return v->measure.made;
    v->measure.probe = rt_alloc(sizeof(struct Probe));
    bool ok = v->measure.probe && mv_cut_ready(v) && mv_vertex_shader(v, "vs_edge", &v->measure.vs_edge, NULL, 0, NULL)
           && mv_geometry_shader(v, "gs_face", &v->measure.gs_face) && mv_pixel_shader(v, "ps_probe", &v->measure.ps_probe);
    for (int k = 0; ok && k < 3; k++)
        ok = mv_make_target(v, PROBE_ACROSS, PROBE_ACROSS, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET,
                            &v->measure.tex[k])
          && SUCCEEDED(ID3D11Device_CreateRenderTargetView(v->device, (ID3D11Resource *)v->measure.tex[k], NULL,
                                                           &v->measure.rtv[k]));
    ok = ok && mv_make_target(v, PROBE_ACROSS, PROBE_ACROSS, 1, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, D3D11_BIND_DEPTH_STENCIL,
                              &v->measure.depth)
      && SUCCEEDED(ID3D11Device_CreateDepthStencilView(v->device, (ID3D11Resource *)v->measure.depth, NULL, &v->measure.dsv));
    D3D11_TEXTURE2D_DESC td = { 0 };
    td.Width = PROBE_ACROSS;
    td.Height = PROBE_ACROSS * 3;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ok = ok && SUCCEEDED(ID3D11Device_CreateTexture2D(v->device, &td, NULL, &v->measure.read));
    D3D11_BUFFER_DESC bd = { 0 };
    bd.ByteWidth = sizeof(ModelLine);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateBuffer(v->device, &bd, NULL, &v->measure.lines));
    if (!ok)
        rt_log("model: the graphics card can't measure");
    v->measure.made = ok;
    v->measure.failed = !ok;
    return ok;
}

// The pixels up to r away from (x, y) into v->measure.probe
static bool probe(ModelView *v, Renderer *r, int x, int y, int reach, float dpi)
{
    if (!v->width || !v->height || !ready(v))
        return false;
    struct Probe *o = v->measure.probe;
    o->r = RT_CLAMP(reach, 0, PROBE_MOST);
    o->n = 2 * o->r + 1;
    ID3D11DeviceContext *c = r->ctx;
    ViewParams p = mv_params(v, dpi);
    p.pick[0] = ((float)x + 0.5f) / (float)v->width * 2 - 1;
    p.pick[1] = 1 - ((float)y + 0.5f) / (float)v->height * 2;
    p.pick[2] = (float)v->width / (float)o->n, p.pick[3] = (float)v->height / (float)o->n;
    if (!mv_set_params(v, c, &p))
        return false;
    static const float nothing[4] = { 0, 0, 0, 0 };
    D3D11_VIEWPORT vp = { 0, 0, (float)o->n, (float)o->n, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(c, 3, v->measure.rtv, v->measure.dsv);
    for (int k = 0; k < 3; k++)
        ID3D11DeviceContext_ClearRenderTargetView(c, v->measure.rtv[k], nothing);
    ID3D11DeviceContext_ClearDepthStencilView(c, v->measure.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0, 0);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetState(c, v->solid);
    ID3D11DeviceContext_OMSetBlendState(c, NULL, NULL, 0xffffffff);
    ID3D11DepthStencilState *depth = v->model.flat ? v->depth_off : v->depth_on; // (a drawing: what's painted last)
    ID3D11DeviceContext_OMSetDepthStencilState(c, depth, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_GSSetConstantBuffers(c, 0, 1, &v->cb);
    ID3D11DeviceContext_PSSetConstantBuffers(c, 0, 1, &v->cb);
    if (v->nparts) {
        mv_use_mesh(v, c, v->cut.vs_raw);
        ID3D11DeviceContext_GSSetShader(c, v->measure.gs_face, NULL, 0);
        ID3D11DeviceContext_PSSetShader(c, v->measure.ps_probe, NULL, 0);
        mv_draw_parts(v, c, false, false);
        mv_draw_parts(v, c, true, false);
        ID3D11DeviceContext_GSSetShader(c, NULL, NULL, 0);
        if (v->cut.on && v->look != MODEL_LOOK_WIRES)
            mv_cut_fill(v, c, &p, v->measure.ps_probe);
        ID3D11DeviceContext_OMSetDepthStencilState(c, depth, 0);
    }
    ID3D11DeviceContext_PSSetShader(c, v->measure.ps_probe, NULL, 0);
    for (size_t i = 0; i < v->nline_chunks; i++) {
        UINT stride = sizeof(ModelLine), offset = 0;
        ID3D11DeviceContext_IASetInputLayout(c, v->line_layout);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(c, v->measure.vs_edge, NULL, 0);
        ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1, &v->line_chunks[i].vb, &stride, &offset);
        ID3D11DeviceContext_DrawInstanced(c, 4, v->line_chunks[i].count, 0, 0);
    }
    if (v->cut.on && v->nparts)
        mv_cut_outline(v, c, v->measure.ps_probe);
    ID3D11DeviceContext_OMSetDepthStencilState(c, NULL, 0);
    ID3D11DeviceContext_OMSetRenderTargets(c, 0, NULL, NULL);
    for (UINT k = 0; k < 3; k++)
        ID3D11DeviceContext_CopySubresourceRegion(c, (ID3D11Resource *)v->measure.read, 0, 0, k * PROBE_ACROSS, 0,
                                                  (ID3D11Resource *)v->measure.tex[k], 0, NULL);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)v->measure.read, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    float(*to[3])[4] = { o->a, o->b, o->c };
    for (int k = 0; k < 3; k++)
        for (int row = 0; row < o->n; row++)
            memcpy(to[k][row * o->n], (const uint8_t *)map.pData + (size_t)(k * PROBE_ACROSS + row) * map.RowPitch,
                   (size_t)o->n * sizeof(to[0][0]));
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)v->measure.read, 0);
    return true;
}

// The cell so far from the middle; -1 outside
static int cell(const struct Probe *o, int dx, int dy)
{
    return dx < -o->r || dx > o->r || dy < -o->r || dy > o->r ? -1 : (dy + o->r) * o->n + dx + o->r;
}

static CellKind kind_of(const struct Probe *o, int i)
{
    return (CellKind)(int)(o->a[i][3] + 0.5f);
}

bool mv_depth_at(ModelView *v, Renderer *r, int x, int y, double *z)
{
    if (!probe(v, r, x, y, 0, 1) || kind_of(v->measure.probe, 0) == CELL_EMPTY)
        return false;
    *z = v->measure.probe->b[0][3];
    return true;
}

// ---------------------------------------------------------------------------
// The view, in the file's coordinates and double precision

typedef struct View {
    V3 right, up, back, at; // at: the point looked at
    double half, across, dist; // half the height and width seen there, how far off the eye is
    double w, h;
    bool ortho;
} View;

static View view_of(const ModelView *v)
{
    View o;
    mv_axes(v, &o.right, &o.up, &o.back);
    o.at = v3_add(v->middle, v->target);
    o.half = v->half, o.across = v->half * mv_aspect(v), o.dist = v->half / TAN_HALF_FOV;
    o.w = v->width, o.h = v->height;
    o.ortho = v->ortho;
    return o;
}

// Where a place is in the window (pixels; (0.5, 0.5) the first one's middle), and how much smaller it looks than at the
// point looked at; false behind the eye
static bool on_screen(const View *o, V3 p, double s[2], double *w)
{
    V3 d = v3_sub(p, o->at);
    *w = o->ortho ? 1 : 1 - v3_dot(d, o->back) / o->dist;
    if (!(*w > 0.004))
        return false;
    s[0] = (v3_dot(d, o->right) / (o->across * *w) + 1) / 2 * o->w;
    s[1] = (1 - v3_dot(d, o->up) / (o->half * *w)) / 2 * o->h;
    return true;
}

// The line of sight through a pixel: from + dir * t, dir towards the eye
static void sight(const View *o, double sx, double sy, V3 *from, V3 *dir)
{
    double nx = sx / o->w * 2 - 1, ny = 1 - sy / o->h * 2;
    *from = v3_mad(v3_mad(o->at, o->right, nx * o->across), o->up, ny * o->half);
    *dir = o->ortho ? o->back : v3_unit_or(v3_sub(v3_mad(o->at, o->back, o->dist), *from), o->back);
}

static V3 place(const ModelView *v, const float f[3])
{
    return v3_add(v3(f[0], f[1], f[2]), v->model.origin);
}

// How far inside the cut a place is (0 or more: it's there)
static bool is_kept(const ViewParams *p, const float f[3], double slack)
{
    return (double)p->cut[0] * f[0] + (double)p->cut[1] * f[1] + (double)p->cut[2] * f[2] + p->cut[3] >= -slack;
}

// ---------------------------------------------------------------------------
// What a click would take

typedef struct Look {
    const ModelView *v;
    const struct Probe *o;
    View view;
    ViewParams p;
    double mx, my;  // the mouse, in window pixels
    int x, y;       // its pixel
    double pixel;   // a pixel's size at the point looked at
    float dpi;
} Look;

// The plane of the triangle in a cell: its normal and a place in it; false if there's none there
static bool plane_of(const Look *k, int i, V3 *n, V3 *at)
{
    if (i < 0 || kind_of(k->o, i) != CELL_TRIANGLE)
        return false;
    V3 a = place(k->v, k->o->a[i]), b = place(k->v, k->o->b[i]), c = place(k->v, k->o->c[i]);
    V3 cross = v3_cross(v3_sub(b, a), v3_sub(c, a));
    if (!(v3_len(cross) > 0))
        return false;
    *n = v3_unit_or(cross, v3(0, 0, 1));
    *at = a;
    return true;
}

static int cell_at(const Look *k, double sx, double sy)
{
    double dx = sx - k->x, dy = sy - k->y;
    if (magnitude(dx) > 100 || magnitude(dy) > 100)
        return -1;
    return cell(k->o, (int)(dx + 128) - 128, (int)(dy + 128) - 128); // (rounded down)
}

// Whether nothing lies in front of a place at (sx, sy)
static bool in_sight(const Look *k, V3 p, double sx, double sy, double w)
{
    double z = v3_dot(v3_sub(p, k->view.at), k->view.back), slack = 3 * k->pixel * w + k->v->radius * 1e-5;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int i = cell_at(k, sx + dx, sy + dy);
            if (i >= 0 && kind_of(k->o, i) != CELL_EMPTY && k->o->b[i][3] - z <= slack)
                return true;
        }
    return false;
}

// Whether the surface turns, or ends, at a place that's seen at (sx, sy), across the direction (ex, ey) there: by what's
// seen on either side of it
static bool is_break(const Look *k, V3 p, double sx, double sy, double ex, double ey, double w)
{
    V3 n[2], at[2], hit[2];
    for (int side = 0; side < 2; side++) {
        double by = (side ? 2.6 : -2.6) * k->dpi, x = sx - ey * by, y = sy + ex * by;
        int i = cell_at(k, x, y);
        if (i < 0)
            return false;
        if (!plane_of(k, i, &n[side], &at[side]))
            return kind_of(k->o, i) == CELL_EMPTY; // (lines are caught on themselves)
        V3 from, dir;
        sight(&k->view, x, y, &from, &dir);
        double steep = v3_dot(dir, n[side]);
        hit[side] = magnitude(steep) > 1e-9 ? v3_mad(from, dir, v3_dot(v3_sub(at[side], from), n[side]) / steep) : p;
    }
    double turn = v3_len(v3_cross(n[0], n[1]));
    if (magnitude(v3_dot(n[0], n[1])) < SMOOTH_COS)
        return true;
    for (int side = 0; side < 2; side++) // something else, further off or nearer (more than the surface curves away)
        if (magnitude(v3_dot(v3_sub(p, at[side]), n[side]))
            > 2 * k->pixel * w + k->v->radius * 1e-6 + turn * v3_dist(hit[side], p))
            return true;
    return false;
}

static V3 local(const float f[3])
{
    return v3(f[0], f[1], f[2]);
}

// The triangle on the other side of the edge between a and b (third: this one's other corner), if it's seen near s in the
// window: its normal
static bool beside(const Look *k, const double s[2], V3 a, V3 b, V3 third, V3 *n)
{
    double same = k->v->radius * 1e-5;
    int reach = (int)(4 * k->dpi), last = -1;
    for (int dy = -reach; dy <= reach; dy++)
        for (int dx = -reach; dx <= reach; dx++) {
            int i = cell_at(k, s[0] + dx, s[1] + dy), both = 0;
            if (i < 0 || kind_of(k->o, i) != CELL_TRIANGLE
                || (last >= 0 && !memcmp(k->o->a[last], k->o->a[i], 12) && !memcmp(k->o->b[last], k->o->b[i], 12)))
                continue;
            last = i;
            V3 c[3] = { local(k->o->a[i]), local(k->o->b[i]), local(k->o->c[i]) }, other = third, on;
            for (int j = 0; j < 3; j++) {
                if (v3_dist(c[j], a) < same || v3_dist(c[j], b) < same)
                    both++;
                else
                    other = c[j];
            }
            if (both == 2 && v3_dist(other, third) >= same && plane_of(k, i, n, &on))
                return true;
        }
    return false;
}

// The place on the line from a to b that's nearest the mouse as it's seen; how far that is, in pixels
static double nearest_on(const Look *k, V3 a, V3 b, V3 *out, double s[2], double e[2], double *w)
{
    double sa[2], sb[2], wa, wb;
    if (!on_screen(&k->view, a, sa, &wa) || !on_screen(&k->view, b, sb, &wb))
        return 1e30;
    double dx = sb[0] - sa[0], dy = sb[1] - sa[1], len2 = dx * dx + dy * dy;
    double t = len2 > 1e-12 ? ((k->mx - sa[0]) * dx + (k->my - sa[1]) * dy) / len2 : 0;
    t = RT_CLAMP(t, 0.0, 1.0);
    s[0] = sa[0] + dx * t, s[1] = sa[1] + dy * t;
    double len = rt_sqrt(len2);
    e[0] = len > 1e-6 ? dx / len : 1, e[1] = len > 1e-6 ? dy / len : 0;
    double real = t * wa / ((1 - t) * wb + t * wa); // (halfway on screen isn't halfway along it, in perspective)
    *out = v3_lerp(a, b, real);
    *w = wa + (wb - wa) * real;
    double ox = s[0] - k->mx, oy = s[1] - k->my;
    return rt_sqrt(ox * ox + oy * oy);
}

// Whether the surface turns at the edge from q, seen at s, to e of the triangle with that normal. round: the triangle is
// part of something round at q, whose outline as it's seen isn't an edge of it
static bool is_turn(const Look *k, const double s[2], V3 q, V3 e, V3 third, V3 n, bool round)
{
    V3 n2;
    if (beside(k, s, q, e, third, &n2))
        return magnitude(v3_dot(n, n2)) < SMOOTH_COS;
    V3 p = v3_add(q, k->v->model.origin), far_end = v3_add(e, k->v->model.origin);
    double s0[2], s1[2], w0, w1;
    if (round || !on_screen(&k->view, p, s0, &w0))
        return false;
    for (int m = 0; !on_screen(&k->view, far_end, s1, &w1); m++) { // (behind the eye: some of the way there)
        if (m == 30)
            return false;
        far_end = v3_lerp(p, far_end, 0.5);
    }
    double dx = s1[0] - s0[0], dy = s1[1] - s0[1], len = rt_sqrt(dx * dx + dy * dy);
    if (len < 1)
        return false;
    double t = RT_MIN(4 * k->dpi / len, 0.5), real = t * w0 / ((1 - t) * w1 + t * w0);
    return is_break(k, v3_lerp(p, far_end, real), s0[0] + dx * t, s0[1] + dy * t, dx / len, dy / len, w0 + (w1 - w0) * real);
}

// Whether an edge from s in the window is long enough to be seen as one (a fine mesh's rough surface is all edges)
static bool is_long(const Look *k, const double s[2], V3 e)
{
    double to[2], w;
    if (!on_screen(&k->view, v3_add(e, k->v->model.origin), to, &w))
        return true;
    double dx = to[0] - s[0], dy = to[1] - s[1], least = 6 * k->dpi;
    return dx * dx + dy * dy >= least * least;
}

// Whether a triangle's or a line's end at s in the window is a corner of the model: where its creases and lines end or
// turn, or a tip. Not just anywhere that triangles meet, which says nothing in a flat area or on something round
static bool is_corner(const Look *k, const float at[3], const double s[2])
{
    V3 q = local(at), ways[2], first = v3(0, 0, 0);
    double same = k->v->radius * 1e-5;
    int cells[MOST_NEAR], ncells = 0, n = 0, reach = (int)(4 * k->dpi);
    bool tip = false, hidden = false, some = false;
    for (int dy = -reach; dy <= reach; dy++)
        for (int dx = -reach; dx <= reach; dx++) {
            int i = cell_at(k, s[0] + dx, s[1] + dy);
            CellKind kind = i < 0 ? CELL_EMPTY : kind_of(k->o, i);
            if (kind == CELL_EMPTY || kind == CELL_CUT || ncells == MOST_NEAR)
                continue;
            int corners = kind == CELL_TRIANGLE ? 3 : 2;
            const float *c[3] = { k->o->a[i], k->o->b[i], k->o->c[i] };
            bool here = false;
            for (int j = 0; j < corners; j++)
                here |= v3_dist(local(c[j]), q) < same;
            for (int m = 0; here && m < ncells; m++)
                here = kind_of(k->o, cells[m]) != kind || memcmp(k->o->a[cells[m]], c[0], 12)
                    || memcmp(k->o->b[cells[m]], c[1], 12)
                    || (corners == 3 && memcmp(k->o->c[cells[m]], c[2], 12));
            if (here)
                cells[ncells++] = i;
        }
    for (int m = 0; m < ncells; m++) {
        int i = cells[m], corners = kind_of(k->o, i) == CELL_TRIANGLE ? 3 : 2;
        const float *c[3] = { k->o->a[i], k->o->b[i], k->o->c[i] };
        V3 normal = first, on;
        if (corners == 3) {
            if (!plane_of(k, i, &normal, &on))
                continue;
            if (v3_len(first) == 0)
                first = normal;
            tip |= v3_dot(first, normal) < 0.87; // (30 degrees)
        }
        int at_q = 0;
        for (int j = 0; j < corners; j++)
            at_q |= v3_dist(local(c[j]), q) < same ? 1 << j : 0;
        for (int j = 0; j < corners; j++) {
            V3 e = local(c[j]), way = v3_unit_or(v3_sub(e, q), v3(0, 0, 0)), third = e;
            if (v3_dist(e, q) < same || (corners == 3 && !is_long(k, s, e)))
                continue;
            some = true;
            bool known = false;
            for (int w = 0; w < n; w++)
                known |= v3_dot(ways[w], way) > SMOOTH_COS;
            for (int w = 0; w < corners; w++)
                if (w != j && v3_dist(local(c[w]), q) >= same)
                    third = local(c[w]);
            bool round = corners == 3 && (int)(k->o->c[i][3] + 0.5f) & at_q;
            if (known || (corners == 3 && !is_turn(k, s, q, e, third, normal, round)))
                continue;
            hidden = corners == 2 && k->o->c[i][3] > 0.5f; // (if that's the only piece seen of something round's outline)
            if (n == 2) // three of them
                return true;
            ways[n++] = way;
        }
    }
    return n == 2 ? v3_dot(ways[0], ways[1]) > -SMOOTH_COS : n == 1 ? !hidden : tip && some;
}

static bool look_at(Look *k, ModelView *v, Renderer *r, int x, int y, float dpi)
{
    if (x < 0 || y < 0 || x >= (int)v->width || y >= (int)v->height || !probe(v, r, x, y, (int)(13 * dpi + 1), dpi))
        return false;
    Look o = { v, v->measure.probe, view_of(v), mv_params(v, dpi), x + 0.5, y + 0.5, x, y, 2 * v->half / v->height, dpi };
    *k = o;
    return true;
}

// The edge or line nearest the mouse, if one is within a few pixels: the place on it, and its ends
static bool find_edge(const Look *k, bool whole, V3 *place_on, float ends[2][3])
{
    const ModelView *v = k->v;
    const struct Probe *o = k->o;
    double nearest = RT_MIN(5 * k->dpi, o->r - 2.6 * k->dpi), slack = v->radius * 1e-6;
    bool found = false;
    for (int i = 0; i < o->n * o->n; i++) {
        CellKind kind = kind_of(o, i);
        if (kind == CELL_EMPTY || kind == CELL_CUT || (whole && (kind == CELL_OUTLINE || (kind == CELL_TRIANGLE && v->model.edges))))
            continue;
        const float *at[3] = { o->a[i], o->b[i], o->c[i] };
        for (int j = 0; j < (kind == CELL_TRIANGLE ? 3 : 1); j++) {
            V3 a = place(v, at[j]), b = place(v, at[(j + 1) % 3]), p = a;
            double s[2] = { 0, 0 }, dir[2] = { 1, 0 }, w = 1, far_off = nearest_on(k, a, b, &p, s, dir, &w);
            if (!(far_off < nearest))
                continue;
            V3 rel = v3_sub(p, v->model.origin);
            float f[3] = { (float)rel.x, (float)rel.y, (float)rel.z };
            if (!is_kept(&k->p, f, slack) || !in_sight(k, p, s[0], s[1], w))
                continue;
            V3 n, n2, on;
            if (kind == CELL_TRIANGLE
                && !(beside(k, s, local(at[j]), local(at[(j + 1) % 3]), local(at[(j + 2) % 3]), &n2) && plane_of(k, i, &n, &on)
                         ? magnitude(v3_dot(n, n2)) < SMOOTH_COS
                         : is_break(k, p, s[0], s[1], dir[0], dir[1], w)))
                continue;
            nearest = far_off;
            found = true;
            *place_on = p;
            if (ends)
                memcpy(ends[0], at[j], 12), memcpy(ends[1], at[(j + 1) % 3], 12);
        }
    }
    return found;
}

// Where the line of sight meets what's in the middle (in a flat drawing: its plane, wherever the mouse is)
static bool find_place(const Look *k, V3 *out)
{
    const ModelView *v = k->v;
    int middle = cell(k->o, 0, 0);
    CellKind kind = kind_of(k->o, middle);
    V3 from, dir, n = v3(0, 0, 1), on = v->middle;
    sight(&k->view, k->mx, k->my, &from, &dir);
    if (kind == CELL_CUT) {
        n = v3(k->p.cut[0], k->p.cut[1], k->p.cut[2]);
        on = v3_add(v3_scale(n, -k->p.cut[3]), v->model.origin);
    } else if (!plane_of(k, middle, &n, &on) && !v->model.flat) {
        return false;
    }
    double steep = v3_dot(dir, n);
    if (magnitude(steep) < 1e-9)
        return false;
    *out = v3_mad(from, dir, v3_dot(v3_sub(on, from), n) / steep);
    return true;
}

static ModelPoint look(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    ModelPoint found = { MODEL_POINT_NONE, { 0, 0, 0 } };
    Look k;
    if (!look_at(&k, v, r, x, y, dpi))
        return found;
    const struct Probe *o = k.o;
    double near_corner = RT_MIN(8 * dpi, o->r - 2.6 * dpi), slack = v->radius * 1e-6;
    float tried[MOST_TRIED][3]; // and no corners
    int ntried = 0;
    for (int i = 0; i < o->n * o->n; i++) {
        CellKind kind = kind_of(o, i);
        if (kind == CELL_EMPTY || kind == CELL_CUT)
            continue;
        const float *at[3] = { o->a[i], o->b[i], o->c[i] };
        int corners = kind == CELL_TRIANGLE ? 3 : 2;
        for (int j = 0; j < corners; j++) {
            double s[2], w;
            V3 p = place(v, at[j]);
            if ((kind != CELL_OUTLINE && !is_kept(&k.p, at[j], slack)) || !on_screen(&k.view, p, s, &w))
                continue;
            double ox = s[0] - k.mx, oy = s[1] - k.my, far_off = rt_sqrt(ox * ox + oy * oy);
            if (!(far_off < near_corner) || !in_sight(&k, p, s[0], s[1], w))
                continue;
            bool known = false;
            for (int m = 0; m < ntried; m++)
                known |= !memcmp(tried[m], at[j], 12);
            if (known)
                continue;
            if (!is_corner(&k, at[j], s)) {
                memcpy(tried[RT_MIN(ntried, MOST_TRIED - 1)], at[j], 12);
                ntried = RT_MIN(ntried + 1, MOST_TRIED);
                continue;
            }
            near_corner = far_off;
            found.kind = MODEL_POINT_CORNER, found.p = p;
        }
    }
    if (found.kind == MODEL_POINT_NONE && find_edge(&k, false, &found.p, NULL))
        found.kind = MODEL_POINT_EDGE;
    if (found.kind == MODEL_POINT_NONE && find_place(&k, &found.p))
        found.kind = MODEL_POINT_FACE;
    return found;
}

bool mv_pick(ModelView *v, Renderer *r, int x, int y, float dpi, ModelPick *out)
{
    Look k;
    memset(out, 0, sizeof(*out));
    if (!look_at(&k, v, r, x, y, dpi))
        return false;
    int i = cell(k.o, 0, 0);
    CellKind kind = kind_of(k.o, i);
    out->corners = kind == CELL_TRIANGLE ? 3 : kind == CELL_LINE ? 2 : kind == CELL_CUT ? 4 : 0;
    memcpy(out->c[0], k.o->a[i], 12), memcpy(out->c[1], k.o->b[i], 12), memcpy(out->c[2], k.o->c[i], 12);
    if (!find_place(&k, &out->p) && out->corners != 2)
        out->corners = 0;
    out->edge = find_edge(&k, true, &out->at, out->e);
    return out->corners || out->edge;
}

bool mv_on_screen(const ModelView *v, V3 p, double s[2])
{
    View o = view_of(v);
    double w;
    return on_screen(&o, p, s, &w);
}

V3 mv_to_eye(const ModelView *v, V3 p)
{
    View o = view_of(v);
    return o.ortho ? o.back : v3_unit_or(v3_sub(v3_mad(o.at, o.back, o.dist), p), o.back);
}

// ---------------------------------------------------------------------------
// Measuring

void modelview_measure(ModelView *v, MeasureMode mode)
{
    v->measure.mode = mode;
    v->measure.n = 0;
    v->measure.hover.kind = MODEL_POINT_NONE;
    mv_shapes_clear(v);
}

MeasureMode modelview_measuring(const ModelView *v)
{
    return v->measure.mode;
}

void modelview_measure_hover(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    v->measure.hover.kind = MODEL_POINT_NONE;
    if (v->triangles + v->lines >= MEASURE_MOST)
        return;
    if (v->measure.mode == MEASURE_POINTS && x >= 0)
        v->measure.hover = look(v, r, x, y, dpi);
    else if (v->measure.mode == MEASURE_SHAPES)
        mv_shapes_hover(v, r, x, y, dpi);
}

bool modelview_measure_click(ModelView *v, Renderer *r, int x, int y, float dpi)
{
    static const char *const kinds[] = { "nothing", "a face", "an edge", "a corner" };
    if (v->measure.mode == MEASURE_SHAPES)
        return mv_shapes_click(v, r, x, y, dpi);
    ModelPoint p = look(v, r, x, y, dpi);
    if (p.kind == MODEL_POINT_NONE) {
        rt_log("model: no point there");
        return false;
    }
    if (v->measure.n == 2) // (the next measurement)
        v->measure.n = 0;
    v->measure.at[v->measure.n++] = p;
    rt_log("model: point %d on %s: %.6f %.6f %.6f", v->measure.n, kinds[p.kind], p.p.x, p.p.y, p.p.z);
    if (v->measure.n == 2)
        rt_log("model: measured %.6f", v3_dist(v->measure.at[0].p, v->measure.at[1].p));
    return true;
}

bool modelview_measure_undo(ModelView *v)
{
    if (v->measure.mode == MEASURE_SHAPES)
        return mv_shapes_undo(v);
    if (!v->measure.n)
        return false;
    v->measure.n--;
    return true;
}

// (to a ten-thousandth of it or so)
int mv_places(double x)
{
    return x >= 1000 ? 1 : x >= 100 ? 2 : x >= 1 ? 3 : x >= 0.01 ? 5 : 7;
}

void mv_put_number(char *buf, size_t cap, double x, int places)
{
    rt_snprintf(buf, cap, "%.*f", places, x);
    size_t n = rt_strlen(buf);
    while (n && buf[n - 1] == '0')
        n--;
    if (n && buf[n - 1] == '.')
        n--;
    buf[n] = 0;
}

// The second point: the one taken, or the one the mouse is at
static const ModelPoint *second(const ModelView *v)
{
    if (v->measure.n == 2)
        return &v->measure.at[1];
    return v->measure.n == 1 && v->measure.hover.kind != MODEL_POINT_NONE ? &v->measure.hover : NULL;
}

void modelview_measure_text(const ModelView *v, char *buf, size_t cap)
{
    if (v->measure.mode == MEASURE_SHAPES) {
        mv_shapes_text(v, buf, cap);
        return;
    }
    const ModelPoint *b = second(v), *a = &v->measure.at[0];
    if (!b) {
        rt_strcpy(buf, cap, v->measure.n ? "Click the second point" : "Click the first point");
        return;
    }
    double len = v3_dist(a->p, b->p);
    int places = mv_places(len);
    char t[4][40];
    mv_put_number(t[0], sizeof(t[0]), len, places);
    mv_put_number(t[1], sizeof(t[1]), magnitude(a->p.x - b->p.x), places);
    mv_put_number(t[2], sizeof(t[2]), magnitude(a->p.y - b->p.y), places);
    mv_put_number(t[3], sizeof(t[3]), magnitude(a->p.z - b->p.z), places);
    const char *space = v->model.unit[0] ? " " : "", *unit = v->model.unit;
    if (v->model.flat)
        rt_snprintf(buf, cap, "%s%s%s      X %s   Y %s", t[0], space, unit, t[1], t[2]);
    else
        rt_snprintf(buf, cap, "%s%s%s      X %s   Y %s   Z %s", t[0], space, unit, t[1], t[2], t[3]);
}

// A line over everything: a dark one, and a bright one in it
void mv_draw_line(ModelView *v, ID3D11DeviceContext *c, const ViewParams *was, V3 a, V3 b, uint32_t rgb, float dpi)
{
    if (!ready(v))
        return;
    V3 pa = v3_sub(a, v->model.origin), pb = v3_sub(b, v->model.origin);
    ViewParams p = *was;
    p.cut[0] = p.cut[1] = p.cut[2] = 0, p.cut[3] = 1;
    p.size[3] = 0;
    for (int pass = 0; pass < 2; pass++) {
        ModelLine line = { { (float)pa.x, (float)pa.y, (float)pa.z }, { (float)pb.x, (float)pb.y, (float)pb.z },
                           pass ? rgb : 0xff101010u };
        p.size[2] = (pass ? 1.0f : 2.2f) * RT_MAX(dpi, 1.0f);
        D3D11_MAPPED_SUBRESOURCE map;
        if (!mv_set_params(v, c, &p)
            || FAILED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)v->measure.lines, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            return;
        memcpy(map.pData, &line, sizeof(line));
        ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)v->measure.lines, 0);
        UINT stride = sizeof(ModelLine), offset = 0;
        ID3D11DeviceContext_IASetInputLayout(c, v->line_layout);
        ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(c, v->vs_line, NULL, 0);
        ID3D11DeviceContext_PSSetShader(c, v->ps_line, NULL, 0);
        ID3D11DeviceContext_RSSetState(c, v->solid);
        ID3D11DeviceContext_OMSetDepthStencilState(c, v->depth_off, 0);
        ID3D11DeviceContext_IASetVertexBuffers(c, 0, 1, &v->measure.lines, &stride, &offset);
        ID3D11DeviceContext_DrawInstanced(c, 4, 1, 0, 0);
    }
}

// The line between the points
void mv_measure_lines(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p, float dpi)
{
    if (v->measure.mode == MEASURE_SHAPES)
        mv_shapes_paint(v, c, p, dpi);
    else if (second(v))
        mv_draw_line(v, c, p, v->measure.at[0].p, second(v)->p, MEASURE_TAKEN, dpi);
}

// A dot at a place, dark round it: a square for a corner
void mv_draw_mark(ModelView *v, Renderer *r, V3 p, bool square, float size, uint32_t rgb)
{
    View o = view_of(v);
    double s[2], w;
    if (!on_screen(&o, p, s, &w) || s[0] < -50 || s[1] < -50 || s[0] > o.w + 50 || s[1] > o.h + 50)
        return;
    Shape shape = square ? SHAPE_RECT : SHAPE_ELLIPSE;
    float x = (float)s[0], y = (float)s[1], rim = size + RT_MAX(size * 0.3f, 2.0f);
    renderer_fill_shape(r, shape, x - rim / 2, y - rim / 2, rim, rim, 0.06f, 0.06f, 0.06f, 1);
    renderer_fill_shape(r, shape, x - size / 2, y - size / 2, size, size, (float)(rgb & 255) / 255, (float)(rgb >> 8 & 255) / 255,
                        (float)(rgb >> 16 & 255) / 255, 1);
}

void mv_measure_draw(ModelView *v, Renderer *r, float dpi)
{
    if (v->measure.mode == MEASURE_SHAPES) {
        mv_shapes_draw(v, r, dpi);
        return;
    }
    for (int i = 0; i < v->measure.n; i++)
        mv_draw_mark(v, r, v->measure.at[i].p, v->measure.at[i].kind == MODEL_POINT_CORNER, 7 * dpi, MEASURE_TAKEN);
    const ModelPoint *b = second(v), *a = &v->measure.at[0];
    if (!b)
        return;
    char number[40], buf[64];
    double len = v3_dist(a->p, b->p);
    mv_put_number(number, sizeof(number), len, mv_places(len));
    rt_snprintf(buf, sizeof(buf), "%s%s%s", number, v->model.unit[0] ? " " : "", v->model.unit);
    mv_draw_label(v, r, buf, a->p, b->p, dpi);
}

// Beside the line's middle (above it rather than below)
void mv_draw_label(ModelView *v, Renderer *r, const char *label, V3 a, V3 b, float dpi)
{
    View o = view_of(v);
    double sa[2], sb[2], w;
    wchar_t text[64];
    if (!on_screen(&o, a, sa, &w) || !on_screen(&o, b, sb, &w))
        return;
    rt_utf8_to_wide(label, text, ARRAY_COUNT(text));
    TextSprite *t = &v->measure.label;
    renderer_text_set(r, t, text, (int)(16 * dpi), true);
    double dx = sb[0] - sa[0], dy = sb[1] - sa[1], on = rt_sqrt(dx * dx + dy * dy);
    double ox = on > 1 ? -dy / on : 0, oy = on > 1 ? dx / on : -1;
    if (oy > 0 || (oy == 0 && ox < 0))
        ox = -ox, oy = -oy;
    double pw = t->width + 16 * dpi, ph = t->height + 8 * dpi, off = 8 * dpi + magnitude(ox) * pw / 2 + magnitude(oy) * ph / 2;
    double x = (sa[0] + sb[0]) / 2 + ox * off - pw / 2, y = (sa[1] + sb[1]) / 2 + oy * off - ph / 2;
    x = RT_CLAMP(x, 4.0, RT_MAX(o.w - pw - 4, 4.0)), y = RT_CLAMP(y, 4.0, RT_MAX(o.h - ph - 4, 4.0));
    float fx = (float)(int)x, fy = (float)(int)y;
    renderer_fill_rounded(r, fx, fy, (float)pw, (float)ph, 6 * dpi, 0, 0.07f, 0.07f, 0.08f, 0.88f);
    renderer_draw_text(r, t, (float)(int)(fx + 8 * dpi), (float)(int)(fy + 4 * dpi), 1);
}

void modelview_draw_hover(ModelView *v, Renderer *r, float dpi)
{
    if (v->measure.mode != MEASURE_POINTS || v->measure.hover.kind == MODEL_POINT_NONE)
        return;
    bool snapped = v->measure.hover.kind != MODEL_POINT_FACE;
    mv_draw_mark(v, r, v->measure.hover.p, v->measure.hover.kind == MODEL_POINT_CORNER, (snapped ? 9 : 5) * dpi, MEASURE_HOVER);
}

void mv_measure_free(ModelView *v)
{
    SAFE_RELEASE(v->measure.vs_edge);
    SAFE_RELEASE(v->measure.gs_face);
    SAFE_RELEASE(v->measure.ps_probe);
    for (int k = 0; k < 3; k++) {
        SAFE_RELEASE(v->measure.rtv[k]);
        SAFE_RELEASE(v->measure.tex[k]);
    }
    SAFE_RELEASE(v->measure.dsv);
    SAFE_RELEASE(v->measure.depth);
    SAFE_RELEASE(v->measure.read);
    SAFE_RELEASE(v->measure.lines);
    text_sprite_free(&v->measure.label);
    rt_free(v->measure.probe);
}
