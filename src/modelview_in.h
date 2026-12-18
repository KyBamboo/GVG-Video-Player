// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelview_in.h - the inside of a ModelView, for the files that make it up: modelview.c (loading, the camera, drawing),
// modelcut.c (the model cut open), modelmeasure.c (what's under the mouse, and measuring) and modelshapes.c (measuring faces).
#pragma once
#include "modelview.h"
#include "model.h"
#include "forms.h"

#define TAN_HALF_FOV 0.30 // 33 degrees from top to bottom
#define MEASURE_MOST 8000000 // triangles and lines: with more, what's under the mouse isn't shown before a click (it draws
                             // them all once more), and faces can't be measured (it takes a copy of them all)

typedef struct ViewParams {
    float m[4][4];
    float right[4], up[4], back[4], eye[4], upright[4], size[4], plain[4], edge[4], wire[4], top[4], bottom[4], pick[4];
    float cut[4], cap0[4], cap1[4], cap2[4];
} ViewParams;

typedef struct Chunk {
    ID3D11Buffer *vb, *ib;
    ID3D11Buffer *shells; // for each vertex, the part it's of (model_shells), once the thread knows
    uint32_t *from;      // till then, which of the model's vertices each one is
    size_t nv;
} Chunk;

typedef struct DrawPart {
    int chunk;
    UINT first, count;
    int texture;
    bool clear;
} DrawPart;

typedef struct LineChunk {
    ID3D11Buffer *vb;
    UINT count;
} LineChunk;

// A face or an edge, and what it is
typedef struct ShapeMark {
    Form form;       // FORM_NONE: there's nothing. Which way it faces: towards the eye
    V3 p;            // where the mouse was on it, in the file's coordinates
    bool cut;        // the cut's own face
    uint32_t a, b;   // an edge: between which two of the places
    uint32_t stamp;  // a face: forms.stamp, while it's the last one asked about
    uint32_t id[2];  // which one it is: the same for the same face or edge, wherever it's clicked
    ID3D11Buffer *faces, *lines; // it, to be drawn over the model
    UINT nfaces, nlines;
} ShapeMark;

struct ModelView {
    // the thread's, until it sets `done`
    HANDLE thread;
    HWND hwnd;
    UINT msg;
    wchar_t *path;
    uint8_t *data; // the file, if it was given in memory
    size_t size;
    ID3D11Device *device;
    ModelJob job;
    Model model;
    volatile LONG done;
    bool loaded;
    size_t triangles, lines;
    bool unlit_only; // nothing in it takes light (a drawing's fills)
    // After `done`, while the model is on show already, the thread finds out which parts of it are solids (shells.h):
    volatile LONG solids_known;
    bool has_kind[3]; // which kinds there are, by then
    volatile LONG forms_known; // and then the faces and edges are there to be asked about (forms.h); -1: they won't be
    Forms forms;
    Chunk *chunks;
    DrawPart *parts;
    LineChunk *line_chunks;
    size_t nchunks, nparts, nline_chunks, cchunks, cparts, cline_chunks;
    ID3D11VertexShader *vs_mesh, *vs_wire, *vs_line, *vs_back, *vs_pick;
    ID3D11PixelShader *ps_mesh, *ps_textured, *ps_wire, *ps_line, *ps_pick;
    ID3D11InputLayout *mesh_layout, *line_layout;
    ID3D11Buffer *cb;
    ID3D11SamplerState *sampler;
    ID3D11BlendState *blend;
    ID3D11DepthStencilState *depth_on, *depth_read, *depth_off;
    ID3D11RasterizerState *solid, *solid_front, *solid_back, *wires;

    // the window's
    bool taken; // the thread is done and its work taken up
    ImageSprite *textures;
    uint32_t width, height; // the targets'
    int samples;
    ID3D11Texture2D *color, *depth;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    bool stencil;     // the depth buffer has one, to cut it open
    ImageSprite shown; // the finished picture
    ID3D11Texture2D *pick_tex, *pick_depth, *pick_read;
    ID3D11RenderTargetView *pick_rtv;
    ID3D11DepthStencilView *pick_dsv;

    // the camera
    double yaw, pitch;
    V3 target;     // the point looked at, from the middle of the box
    double half;   // half the height seen there, in the model's units
    double radius; // from the middle of the box to its corners
    V3 middle;
    V3 pivot;      // what it turns round (from the middle)
    double bar;    // how much of the height the bar at the bottom takes
    bool ortho, y_up, flat, fitted; // fitted: not moved since it was all in sight
    bool picture; // for modelview_picture: no bar at the bottom, and nothing behind a model; and only this part of
    double part_x, part_y, part; // what the camera sees, enlarged to fill it: its middle and half its size (of -1 to 1)
    uint32_t fit_w, fit_h; // the window it was last fitted to
    ModelLook look;
    int64_t picked_at;
    int picked_x, picked_y;
    TextSprite labels[3];

    // cut open (modelcut.c)
    struct {
        bool on;
        int axis;       // across X, Y or Z (0 to 2), the file's
        bool below;     // what's below the plane is kept, else what's above it
        double at;      // where: 0 the model's lowest place along the axis, 1 its highest
        bool made, failed; // its shaders are there, or can't be had
        ID3D11VertexShader *vs_raw, *vs_solid, *vs_count, *vs_cap;
        ID3D11GeometryShader *gs_cut;
        ID3D11PixelShader *ps_cap, *ps_outline;
        ID3D11InputLayout *solid_layout, *count_layout;
        ID3D11DepthStencilState *count[2], *fill, *shut; // (count: for SHELL_SOLID, for SHELL_UNEVEN)
    } cut;

    // measuring, and what's under the mouse (modelmeasure.c)
    struct {
        MeasureMode mode;
        int n;          // points taken
        ModelPoint at[2], hover;
        bool made, failed;
        ID3D11VertexShader *vs_edge;
        ID3D11GeometryShader *gs_face;
        ID3D11PixelShader *ps_probe;
        ID3D11Texture2D *tex[3], *depth, *read;
        ID3D11RenderTargetView *rtv[3];
        ID3D11DepthStencilView *dsv;
        struct Probe *probe;
        ID3D11Buffer *lines;
        TextSprite label;
    } measure;

    // the faces and edges measured (modelshapes.c)
    struct {
        int n;
        ShapeMark at[2], hover;
        uint32_t a, b, beside; // the last pair of places asked about, whether there's an edge between them
        bool is_edge;
        bool made, failed;
        ID3D11VertexShader *vs;
        ID3D11PixelShader *ps;
        ID3D11InputLayout *layout;
    } shapes;
};

// ---------------------------------------------------------------------------
// modelview.c

bool mv_vertex_shader(ModelView *v, const char *entry, ID3D11VertexShader **out, const D3D11_INPUT_ELEMENT_DESC *in, UINT n,
                      ID3D11InputLayout **layout);
bool mv_geometry_shader(ModelView *v, const char *entry, ID3D11GeometryShader **out);
bool mv_pixel_shader(ModelView *v, const char *entry, ID3D11PixelShader **out);
void mv_axes(const ModelView *v, V3 *right, V3 *up, V3 *back);
double mv_aspect(const ModelView *v);
ViewParams mv_params(const ModelView *v, float dpi);
bool mv_set_params(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p);
bool mv_make_target(ModelView *v, uint32_t w, uint32_t h, int samples, DXGI_FORMAT format, UINT bind, ID3D11Texture2D **tex);
void mv_use_mesh(ModelView *v, ID3D11DeviceContext *c, ID3D11VertexShader *vs);
void mv_draw_parts(ModelView *v, ID3D11DeviceContext *c, bool clear, bool textured); // (a chunk's shells: as vertex buffer 1)
void mv_draw_lines(ModelView *v, ID3D11DeviceContext *c);

// ---------------------------------------------------------------------------
// modelcut.c

void mv_cut_params(const ModelView *v, ViewParams *p);
bool mv_cut_ready(ModelView *v); // its shaders, made the first time
// The cut's faces filled in, where the eye is on their side (the solids' insides), into targets with a stencil; pass: the
// pixel shader for them, or NULL for their colours as seen. The model's opaque triangles have been drawn just before.
void mv_cut_fill(ModelView *v, ID3D11DeviceContext *c, ViewParams *p, ID3D11PixelShader *pass);
// The opaque triangles, as mv_draw_parts draws them, where mv_cut_fill comes after: false if they're not to be filled in
bool mv_cut_parts(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p);
// The cut's outline, a line where the plane goes through the triangles
void mv_cut_outline(ModelView *v, ID3D11DeviceContext *c, ID3D11PixelShader *ps);
void mv_cut_free(ModelView *v);

// ---------------------------------------------------------------------------
// modelmeasure.c

// How far what's at pixel (x, y) lies in front of the target's plane, towards the eye (for a model that's cut open)
bool mv_depth_at(ModelView *v, Renderer *r, int x, int y, double *z);
void mv_measure_lines(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p, float dpi);
void mv_measure_draw(ModelView *v, Renderer *r, float dpi);
void mv_measure_free(ModelView *v);

// For modelshapes.c:
#define MEASURE_TAKEN 0xff30a8ffu // (red in the low byte) what was clicked and the measured line: orange
#define MEASURE_HOVER 0xffffb84du // what the mouse is at: blue
typedef struct ModelPick {
    int corners;    // what's there: 3 a triangle, 2 a line, 4 the cut's own face, 0 nothing
    float c[3][3];  // its corners, from the model's origin
    V3 p;           // the place there (not with a line or nothing, but in a flat drawing)
    bool edge;      // there's an edge or a line near:
    float e[2][3];  // its ends,
    V3 at;          // the place on it
} ModelPick;
bool mv_pick(ModelView *v, Renderer *r, int x, int y, float dpi, ModelPick *out);
bool mv_on_screen(const ModelView *v, V3 p, double s[2]);
V3 mv_to_eye(const ModelView *v, V3 p); // the way from a place to the eye
void mv_draw_mark(ModelView *v, Renderer *r, V3 p, bool square, float size, uint32_t rgb);
void mv_draw_label(ModelView *v, Renderer *r, const char *text, V3 a, V3 b, float dpi); // beside the line from a to b
void mv_draw_line(ModelView *v, ID3D11DeviceContext *c, const ViewParams *was, V3 a, V3 b, uint32_t rgb, float dpi);
int mv_places(double x);                                          // how many places to say a length with, of one this long
void mv_put_number(char *buf, size_t cap, double x, int places); // (no zeros after its last figure)

// ---------------------------------------------------------------------------
// modelshapes.c

void mv_shapes_clear(ModelView *v);
void mv_shapes_hover(ModelView *v, Renderer *r, int x, int y, float dpi);
bool mv_shapes_click(ModelView *v, Renderer *r, int x, int y, float dpi);
bool mv_shapes_undo(ModelView *v);
void mv_shapes_text(const ModelView *v, char *buf, size_t cap);
void mv_shapes_paint(ModelView *v, ID3D11DeviceContext *c, const ViewParams *p, float dpi); // in the model's picture
void mv_shapes_draw(ModelView *v, Renderer *r, float dpi);                                  // over it
void mv_shapes_free(ModelView *v);

