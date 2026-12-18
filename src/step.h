// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// step.h - what the STEP reader's files share: step.c (the file, its parts and how they're put together, colours,
// units), step_geom.c (curves and surfaces) and step_face.c (trimmed faces into triangles).
#pragma once
#include "model.h"
#include "nurbs.h"

// ---------------------------------------------------------------------------
// The file: #12=NAME(values); each one found by its number, its values read when they're wanted

typedef enum StepType {
    S_OTHER, S_COMPLEX, // (complex: several names, each with values: #12=(A(...)B(...)))
    S_REPRESENTATION,   // any kind of shape representation
    S_REP_RELATION, S_REP_RELATION_PLACED, S_MAPPED_ITEM, S_STYLED_ITEM, S_CDSR, S_SDR, S_INVISIBILITY, S_NAUO,
    S_SOLID, S_SOLID_VOIDS, S_SHELL_MODEL, S_FACE_MODEL, S_CURVE_SET,
    S_SHELL, S_ORIENTED_SHELL, S_FACE, S_PLAIN_FACE, S_ORIENTED_FACE,
    S_EDGE_LOOP, S_POLY_LOOP, S_VERTEX_LOOP, S_EDGE_CURVE, S_POINT, S_VERTEX,
    S_TESS_SOLID, S_TESS_FACE, S_TESS_FACE_STRIPS, S_TESS_SET, S_TESS_SET_STRIPS,
    S_LINE, S_CIRCLE, S_ELLIPSE, S_PARABOLA, S_HYPERBOLA, S_SPLINE_CURVE, S_EVEN_CURVE, S_QUASI_CURVE, S_BEZIER_CURVE,
    S_POLYLINE, S_TRIMMED_CURVE, S_COMPOSITE_CURVE, S_SURFACE_CURVE, S_OFFSET_CURVE,
    S_PLANE, S_CYLINDER, S_CONE, S_SPHERE, S_TORUS, S_EXTRUSION, S_REVOLUTION, S_SPLINE_SURFACE, S_EVEN_SURFACE,
    S_QUASI_SURFACE, S_BEZIER_SURFACE, S_TRIMMED_SURFACE, S_BOUNDED_SURFACE, S_OFFSET_SURFACE,
    S_RGB, S_NAMED_COLOR, S_TRANSPARENT,
} StepType;

typedef struct StepItem {
    const char *name, *args; // args: at its '('
    uint32_t id;
    uint16_t name_len;
    uint8_t type;
} StepItem;

typedef struct StepCursor { // a place among an item's values
    const char *p, *end;
} StepCursor;

#define STEP_NONE UINT32_MAX // (items are known by their place in the list)

typedef struct StepEdge { // an edge's points, from its first vertex to its second
    size_t from, n;
    uint32_t item;
    uint32_t drawn;       // the last solid it was drawn for, + 1
    uint32_t seen, seam;  // the last face it was met in, and met twice in
} StepEdge;

typedef struct StepCorner {
    V3 p, n;
    uint32_t rgba; // 0: its solid's
} StepCorner;

typedef struct StepMesh { // a solid, shell or the like, in its own place
    StepCorner *v;
    uint32_t *t;
    V3 *lines;     // in pairs
    size_t nv, nt, nlines, cv, ct, clines;
} StepMesh;

typedef struct Step {
    Model *m;
    const char *text, *end;
    StepItem *items;
    size_t nitems, citems;
    uint32_t *table; // an item by its number: a hash table of places in the list, + 1
    size_t slots;
    uint32_t *made;  // by item: its StepEdge or StepMesh, + 1
    uint32_t *color; // by item: what it's styled with (0: nothing)
    uint32_t *stamp; // by item: the last solid measured that it was met in, + 1
    uint8_t *flags;  // by item: STEP_HIDDEN...
    int8_t *uses;    // by item, an edge: faces that go along it, less those that go back
    StepEdge *edges;
    V3 *points;      // the edges'
    StepMesh *meshes;
    size_t nedges, cedges, npoints, cpoints, nmeshes, cmeshes;
    double angle;    // the file's angles to radians
    double size, chord, same; // of the solid being made: its size, how far a chord may lie off a curve, what counts as
                              // one place
    NameMap left_out;         // kinds of surface not handled
    size_t faces, faces_done, faces_bad;
    size_t nfaces, faces_seen; // in the file; looked at so far
    struct StepFaceWork *work; // step_face.c's
} Step;
#define STEP_HIDDEN 1
#define STEP_TURNED 2 // a placing whose first representation is the assembly, not the part
#define STEP_FINE 4   // an edge of a free-form face: wants points along it even where it's straight

uint32_t step_find(const Step *s, uint32_t id);
bool step_no_memory(Step *s);
bool step_is(const StepItem *i, const char *name);
// An item's values from the first one on; `part`: those of one of a complex item's names (NULL: a simple item's).
// False if it hasn't that name.
bool step_values(const Step *s, uint32_t item, const char *part, StepCursor *c);
// The same, past the first n values
bool step_value(const Step *s, uint32_t item, int n, StepCursor *c);
// Each takes the value at the cursor and the comma after it; false (and it's passed over) if it's something else
bool step_ref(const Step *s, StepCursor *c, uint32_t *item); // STEP_NONE if what it names isn't there
bool step_real(StepCursor *c, double *v);
bool step_int(StepCursor *c, int64_t *v);
bool step_yes(StepCursor *c, bool other); // .T. or .F.; `other` for anything else
bool step_name(StepCursor *c, const char **s, size_t *n); // .NAME. or 'text'
void step_skip(StepCursor *c);
bool step_open(StepCursor *c);  // into a list
bool step_more(StepCursor *c);  // whether the list has another value
void step_close(StepCursor *c); // out of it, past what's left

// ---------------------------------------------------------------------------
// Curves and surfaces (step_geom.c)

typedef enum CurveKind { C_LINE, C_CIRCLE, C_ELLIPSE, C_PARABOLA, C_HYPERBOLA, C_SPLINE, C_POINTS } CurveKind;

typedef struct StepCurve {
    CurveKind kind;
    Xform at;        // conics: in their x, y plane; a line: from o along x (as long as its vector)
    double a, b;     // radii; a parabola's focal distance
    NurbsCurve n;    // C_SPLINE; C_POINTS: its points, the parameter counting them
    double from, to; // its range (a line's, a parabola's, a hyperbola's: without end)
    bool closed, endless;
    bool backwards;  // a trimmed curve that runs against the one it's of
} StepCurve;

typedef enum SurfaceKind { F_PLANE, F_CYLINDER, F_CONE, F_SPHERE, F_TORUS, F_SPLINE, F_EXTRUSION, F_REVOLUTION } SurfaceKind;

typedef struct StepPole { // a whole side of the (u, v) plane that's one point: a sphere's poles, a cone's apex
    int held;        // which of u (0) and v (1) it's at
    double at;
    bool high;       // the surface lies below it
    V3 p;
} StepPole;

typedef struct StepSurface {
    SurfaceKind kind;
    Xform at;
    double r, big;   // radii
    double slope;    // a cone's: its angle's tangent
    NurbsSurface n;
    StepCurve c;     // what's extruded (along at.z, as long as that is) or turned (round at.z)
    double offset;   // off the surface, along its normal
    bool flipped;    // its normal is the other way to the one its (u, v) makes
    double lo[2], hi[2];  // its range (wide where it has no end)
    double period[2];     // 0: not periodic
    bool endless[2];
    StepPole poles[4];
    int npoles;
    double enough;   // how near a point it has to come for that to be the place meant
    V3 *grid;        // places on it, to start looking for others from
    int gu, gv;
} StepSurface;

bool step_point(const Step *s, uint32_t item, V3 *p); // CARTESIAN_POINT, or the point of a VERTEX_POINT
bool step_placement(const Step *s, uint32_t item, Xform *m); // AXIS2_PLACEMENT_3D and the like
bool step_curve(Step *s, uint32_t item, StepCurve *c, int depth);
void step_curve_free(StepCurve *c);
V3 step_curve_point(const StepCurve *c, double t, V3 *d);
// How much of a turn one straight piece may stand for, on a circle of radius r
double step_turn(const Step *s, double r);
// The nearest place on it to p; how far off in *away
double step_curve_nearest(const StepCurve *c, V3 p, double *away);
// Points along it from `from` up to `to`, both of them too, close enough for s->chord: joined to s->points
bool step_curve_points(Step *s, const StepCurve *c, double from, double to);
// The same of a curve by itself (a trimmed or bounded one); false if it has no ends
bool step_curve_whole(Step *s, uint32_t item);

// Loads a surface; false, its name noted in s->left_out, if it's of a kind not handled
bool step_surface(Step *s, uint32_t item, StepSurface *f, int depth);
void step_surface_free(StepSurface *f);
void step_surface_point(const StepSurface *f, double u, double v, V3 *p, V3 *n);
// The place on it nearest p; near: where one close by was (or NULL). How far off it is.
double step_surface_uv(const StepSurface *f, V3 p, const double *near_uv, double uv[2]);
// How far a unit of u and of v go at a place
void step_surface_scale(const StepSurface *f, double u, double v, double scale[2]);

// ---------------------------------------------------------------------------
// step_face.c

// The edge's points, made the first time they're asked for; NULL: none
StepEdge *step_edge(Step *s, uint32_t item);
// A face's triangles added to the mesh; turned: the shell it's in is inside out
bool step_face(Step *s, StepMesh *mesh, uint32_t item, bool turned, uint32_t rgba, uint32_t solid);
bool step_mesh_room(Step *s, StepMesh *m, size_t nv, size_t nt, size_t nlines);
void step_face_free(Step *s);
