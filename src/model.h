// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// model.h - 3D models and drawings (STL, OBJ, 3MF, FBX, DXF, STEP) read into triangles and lines for modelview.c.
//
// model_load reads a file on whatever thread it's called on; each format's reader (stl.c, obj.c, threemf.c, fbx.c,
// dxf.c, step.c) adds vertices, triangles and lines with the functions here, and model_finish gives vertices without
// normals theirs. Readers ask model_cancelled often, so that closing a huge file doesn't wait for it.
#pragma once
#include "rt.h"
#include "image.h"
#include "vec3.h"
#include "cdt.h"

typedef struct ModelVertex {
    float p[3];    // from Model.origin, in the file's units
    int16_t n[4];  // its normal (SNORM); n[3]: 0 none yet (model_finish works one out), MODEL_LIT, MODEL_UNLIT
    uint32_t rgba; // sRGB, red in the low byte, straight alpha; 0: the viewer's own colour
    float uv[2];   // into its group's picture, (0, 0) the top left
} ModelVertex;
#define MODEL_LIT 32767
#define MODEL_UNLIT -32767

typedef struct ModelLine {
    float a[3], b[3];
    uint32_t rgba; // 0: the viewer's own colour (an edge)
} ModelLine;

// A line of a drawing that's drawn in dashes: from a to b, by the `count` lines from `first` on
typedef struct ModelDashed {
    float a[3], b[3];
    uint32_t first, count;
} ModelDashed;

// Triangles drawn together: those from index `first` on
typedef struct ModelGroup {
    uint32_t first, count;
    int texture; // -1: none
    bool clear;  // see-through (some vertex's alpha below 255)
} ModelGroup;

typedef struct ModelTexture {
    Image image;
    bool clear; // some of it is see-through
} ModelTexture;

// What the loader and the window share while it loads
typedef struct ModelJob {
    volatile LONG cancel;   // set: give up
    volatile LONG permille; // how far it has got
} ModelJob;

typedef struct Model {
    char format[64];  // "STL (binary)"
    char unit[16];    // "mm"; empty where the file doesn't say
    char note[160];   // what couldn't be shown; empty for nothing
    bool y_up;        // else Z is up
    bool flat;        // a drawing in the XY plane: shown face-on
    bool edges;       // its lines are a solid's edges (drawn over shaded faces)

    ModelVertex *v;
    uint32_t *idx;    // three to a triangle
    ModelLine *lines;
    ModelDashed *dashed; // in the order of their lines
    ModelGroup *groups;
    ModelTexture *textures;
    size_t nv, nidx, nlines, ndashed;
    int ngroups, ntextures;
    V3 origin;        // what every position has had taken off it (so far-off places keep their precision)
    V3 lo, hi;        // its bounding box, in the file's own coordinates
    size_t objects;   // what a drawing counts by (DXF's entities); 0: its triangles or lines
    size_t skipped;   // triangles and lines left out: corners that aren't numbers

    // while loading
    ModelJob *job;
    const wchar_t *path;
    char err[160];
    bool failed;      // out of memory or over a limit: nothing more is added (why in err)
    bool have_origin;
    size_t cv, cidx, clines, cdashed, cgroups, ctextures, texture_bytes;
} Model;

// Reads the file (by its extension; what's in it decides the rest). False with why in m->err.
bool model_load(const wchar_t *path, Model *m, ModelJob *job);
// The same of a file already read (rt_alloc'd, size above 0; freed here): path is its name, its extension at least.
// beside: the files it names (materials, pictures) are looked for in path's folder
bool model_load_data(const wchar_t *path, uint8_t *d, size_t size, bool beside, Model *m, ModelJob *job);
void model_free(Model *m);
// Which vertices are at the same place: at[v] the first of them (m->nv of them). False: no memory; given up: unfinished
bool model_same_places(Model *m, uint32_t *at);

bool stl_load(Model *m, const uint8_t *d, size_t size);
bool obj_load(Model *m, const uint8_t *d, size_t size);
bool threemf_load(Model *m, const uint8_t *d, size_t size);
bool fbx_load(Model *m, const uint8_t *d, size_t size);
bool dxf_load(Model *m, const uint8_t *d, size_t size);
bool step_load(Model *m, const uint8_t *d, size_t size);

// ---------------------------------------------------------------------------
// For the readers

bool model_cancelled(const Model *m);
void model_progress(Model *m, size_t done, size_t total);
// Fails the load, saying why (the first reason stays). Always false.
bool model_fail(Model *m, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));

// Room for `need` elements of `size` bytes in *p (*cap of them now), grown by half again; new ones are zero
bool model_room(void **p, size_t *cap, size_t need, size_t size);

#define MODEL_NONE UINT32_MAX
// A vertex, its index returned (MODEL_NONE once the load has failed, or for a corner that isn't a number). n: a normal,
// or NULL for model_finish to work out. uv may be NULL.
uint32_t model_vertex(Model *m, V3 p, const V3 *n, uint32_t rgba, const float *uv);
// The same, drawn in its own colour without light (filled areas of drawings)
uint32_t model_vertex_unlit(Model *m, V3 p, uint32_t rgba);
// A triangle of them, counter-clockwise from outside (left out if a corner is MODEL_NONE)
void model_triangle(Model *m, uint32_t a, uint32_t b, uint32_t c);
void model_line(Model *m, V3 a, V3 b, uint32_t rgba);
// The lines from `first` on are the dashes of one from a to b
void model_dashed(Model *m, V3 a, V3 b, size_t first);
// The triangles from here on have this picture (-1: none) and are see-through or not
void model_group(Model *m, int texture, bool clear);
// Adds a picture (PNG, JPEG...; its pixels taken from an encoded file), its index returned; -1 if it won't decode.
// solid: its alpha, if it has any, isn't how see-through it is: left out
int model_texture(Model *m, const uint8_t *data, size_t size, bool solid);

// A polygon of n vertices already added, whose places (in whatever units) are at: in triangles, whatever its shape. c:
// kept between calls (zeroed at first, cdt_free after the last)
void model_polygon(Model *m, Cdt *c, const uint32_t *v, const V3 *at, size_t n);

// Colour 0..1 to a vertex's
uint32_t model_rgba(double r, double g, double b, double a);

// A file beside the model's, `name` as written in it (folders in it followed, and tried without them): rt_alloc'd
uint8_t *model_read_beside(const Model *m, const char *name, size_t len, size_t max, size_t *size);

// ---------------------------------------------------------------------------
// Names to numbers (materials, layers, files in a zip). The names aren't copied: what they're in has to stay.

typedef struct NameEntry {
    const char *s;
    size_t n;
    uint32_t hash, value;
} NameEntry;

typedef struct NameMap {
    NameEntry *e;
    size_t slots, count;
    bool any_case; // set before the first: "Wall" is "WALL"
} NameMap;

#define NAME_NONE UINT32_MAX
uint32_t names_find(const NameMap *map, const char *s, size_t n); // NAME_NONE: isn't there
bool names_set(NameMap *map, const char *s, size_t n, uint32_t value); // (in place of one it had); false: no memory
void names_free(NameMap *map);

// ---------------------------------------------------------------------------
// Text

// A number at *p (spaces before it passed over), *p left after it; false (with *p where it was) if there's none
bool text_double(const char **p, const char *end, double *v);
bool text_int(const char **p, const char *end, int64_t *v);
void text_spaces(const char **p, const char *end); // past spaces and tabs
// Whether the n characters at s are `word`, whatever their case
bool text_is(const char *s, size_t n, const char *word);

// Text as UTF-8 (rt_alloc'd, NUL after it) from a file in UTF-8, UTF-16 (by its byte order mark) or the Windows code
// page `cp`; *size its length
char *text_to_utf8(const uint8_t *d, size_t size, UINT cp, size_t *out_size);
