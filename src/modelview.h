// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// modelview.h - a 3D model or drawing (model.h) in the window: loaded on a thread of its own, drawn with Direct3D,
// turned, moved and zoomed with the mouse.
#pragma once
#include "rt.h"
#include "render.h"
#include "vec3.h"

typedef struct ModelView ModelView;

typedef enum ModelState {
    MODEL_LOADING,
    MODEL_READY,
    MODEL_FAILED,
} ModelState;

typedef enum ModelSide {
    MODEL_SIDE_FRONT,
    MODEL_SIDE_BACK,
    MODEL_SIDE_LEFT,
    MODEL_SIDE_RIGHT,
    MODEL_SIDE_TOP,
    MODEL_SIDE_BOTTOM,
    MODEL_SIDE_CORNER, // from a corner, all three sides in sight
    MODEL_SIDES,
} ModelSide;

typedef enum ModelPointKind {
    MODEL_POINT_NONE,
    MODEL_POINT_FACE,   // somewhere on a surface
    MODEL_POINT_EDGE,   // on an edge, a line or a cut's outline
    MODEL_POINT_CORNER, // where one of those ends
} ModelPointKind;

typedef struct ModelPoint {
    ModelPointKind kind;
    V3 p; // in the file's coordinates
} ModelPoint;

typedef enum ModelLook {
    MODEL_LOOK_SHADED,
    MODEL_LOOK_MESH,  // shaded, its triangles' edges over it
    MODEL_LOOK_WIRES,
    MODEL_LOOKS,
} ModelLook;

// Starts loading the file; `msg` is posted to hwnd when it's done (the view may be closed by then: look at what's
// open, not at the message). NULL if there's no memory for a thread.
ModelView *modelview_open(Renderer *r, HWND hwnd, UINT msg, const wchar_t *path);
void modelview_close(ModelView *v); // (gives up loading first)

// For a thumbnail (thumbs.c), with no window: loads a file already in memory (rt_alloc'd, size above 0; it's the view's
// from here on, even if NULL is returned). name: "x.stl", for its extension. r: its device and context are all that's used
ModelView *modelview_open_data(Renderer *r, const wchar_t *name, uint8_t *data, size_t size);
bool modelview_wait(ModelView *v, DWORD ms); // until it has loaded or failed; false if it's still at it after ms

typedef struct ModelPicture {
    uint32_t *pixels; // BGRA, its colours times their alpha, rows from the top (rt_alloc'd)
    uint32_t width, height;
    bool clear; // there's nothing (alpha 0) round the model; else all of it is solid
} ModelPicture;

// A picture of the whole of it (MODEL_READY), as it's first shown: `size` pixels on its longer side. A model has nothing
// behind it; a drawing, whose lines are light, has its dark background and its own shape.
bool modelview_picture(ModelView *v, Renderer *r, uint32_t size, ModelPicture *out);
// A thin grey line round what's very dark or very light in a picture with nothing behind it, which would be lost on a dark
// or a white window (*px replaced); false if there's no memory for it
bool modelview_outline(uint32_t **px, uint32_t w, uint32_t h);

ModelState modelview_state(ModelView *v, Renderer *r);
int modelview_percent(const ModelView *v);      // while it loads
const char *modelview_error(const ModelView *v); // why it failed
const char *modelview_note(const ModelView *v);  // what couldn't be shown; "" for nothing
bool modelview_flat(const ModelView *v);         // a drawing, shown face-on: dragging moves it
// "STL (binary)   12 triangles   20 x 20 x 10 mm"
void modelview_info(const ModelView *v, char *buf, size_t cap);

// Draws the model into a picture of its own (before renderer_begin), and that picture into the window's frame
void modelview_render(ModelView *v, Renderer *r, float dpi);
void modelview_draw(ModelView *v, Renderer *r, float dpi);

// The mouse: pressed at x, y to turn it (what's there becomes the point it turns round), then dragged by dx, dy
void modelview_grab(ModelView *v, Renderer *r, int x, int y);
void modelview_orbit(ModelView *v, int dx, int dy);
void modelview_pan(ModelView *v, int dx, int dy);
void modelview_zoom(ModelView *v, Renderer *r, double factor, int x, int y); // what's at x, y stays there

void modelview_fit(ModelView *v);   // all of it in sight, as first shown
void modelview_side(ModelView *v, ModelSide side);
void modelview_set_look(ModelView *v, ModelLook look);
ModelLook modelview_look(const ModelView *v);
void modelview_set_ortho(ModelView *v, bool on);
bool modelview_ortho(const ModelView *v);
void modelview_set_y_up(ModelView *v, bool on);
bool modelview_y_up(const ModelView *v);

// ---------------------------------------------------------------------------
// Cut open (modelcut.c): what's on one side of a plane across one of the file's axes (0 X, 1 Y, 2 Z) is left out, and
// solids are filled in where it goes through them

bool modelview_can_cut(const ModelView *v); // (a flat drawing can't be)
void modelview_cut(ModelView *v, int axis); // across this one, the side towards the eye left out; -1: whole again
void modelview_cut_flip(ModelView *v);      // the other side left out
int modelview_cut_axis(const ModelView *v); // -1: it isn't cut
int modelview_facing(const ModelView *v);   // the axis it's most seen along
double modelview_cut_at(const ModelView *v); // where: 0 the model's lowest place along the axis, 1 its highest
void modelview_cut_move(ModelView *v, double at);
void modelview_cut_text(const ModelView *v, char *buf, size_t cap); // "12.5 mm", that place in the file's coordinates

// ---------------------------------------------------------------------------
// Measuring: the distance between two points on the model (modelmeasure.c); or how big a face, an edge or a hole is, and
// how far apart two of them are or at what angle (modelshapes.c)

typedef enum MeasureMode {
    MEASURE_OFF,
    MEASURE_POINTS,
    MEASURE_SHAPES,
    MEASURE_MODES,
} MeasureMode;

void modelview_measure(ModelView *v, MeasureMode mode); // (what was clicked is gone)
MeasureMode modelview_measuring(const ModelView *v);
// What a click at (x, y) would take: the nearest corner or edge a few pixels round it, else the surface there. It's kept
// for modelview_draw_hover. x below 0: nothing
void modelview_measure_hover(ModelView *v, Renderer *r, int x, int y, float dpi);
void modelview_draw_hover(ModelView *v, Renderer *r, float dpi);
bool modelview_measure_click(ModelView *v, Renderer *r, int x, int y, float dpi); // takes it; false: there's nothing
bool modelview_measure_undo(ModelView *v); // the last thing clicked given up; false: there was none
// What to do next, or "42.5 mm      X 10   Y 0   Z 41.307", or what a face or an edge is and how big
void modelview_measure_text(const ModelView *v, char *buf, size_t cap);
