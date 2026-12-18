// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgtree.h - an SVG's elements as a tree, for svgeffect.c: which is in which, which a link means, what they say of how
// they're drawn, and how large they are. The text it's made of stays where it is.
#pragma once
#include "svgembed.h"
#include "svgtext.h"

enum { // the elements that count
    EL_OTHER, EL_MASK, EL_PATTERN, EL_MARKER, EL_CLIP, EL_GRADIENT, EL_FILTER,
    EL_GROUP, EL_SVG, EL_USE, EL_IMAGE, // from here on they're drawn where they are
    EL_PATH, EL_LINE, EL_POLYLINE, EL_POLYGON, EL_RECT, EL_CIRCLE, EL_ELLIPSE,
    EL_LETTERS // (a <path> of svgtext.c's: markers don't go on it)
};

typedef struct SvgNode {
    const char *from, *to;               // all of it
    const char *inner, *inner_end;       // what's in it: after its first tag, before its last (the same: nothing is)
    const char *name, *attrs, *attrs_end;
    uint32_t name_n;
    int parent, child, next;             // -1: none
    int seen;
    uint8_t kind;
    bool below; // it, or something in it, is for svgeffect.c to see to
    bool busy;  // it's being drawn: not to be again for itself
    bool filtering; // its filter's being worked out: what's in it is drawn without
} SvgNode;

// What an element says of how it's drawn
enum {
    P_FILL, P_FILL_OPACITY, P_FILL_RULE, P_STROKE, P_STROKE_WIDTH, P_STROKE_OPACITY, P_CAP, P_JOIN, P_MITER, P_DASHES,
    P_DASH_OFFSET, P_CLIP_RULE, P_COLOR, P_VISIBILITY, P_MIXING, P_START, P_MID, P_END, P_FILTER_MIXING,
    P_HANDED_DOWN, // (those before this are, to what's in it)
    P_OPACITY = P_HANDED_DOWN, P_CLIP, P_MASK, P_MASK_TYPE, P_DISPLAY, P_OVERFLOW, P_VECTOR, P_MARKER, P_FILTER, P_FLOOD,
    P_FLOOD_OPACITY, P_LIGHTING, PROPS
};
typedef struct SvgLook {
    SvgStr v[PROPS]; // (s NULL: nothing's said)
} SvgLook;
extern const char *const svg_prop_names[PROPS];
extern const char *const svg_prop_first[P_HANDED_DOWN]; // what they are where nothing says
int svg_prop(const char *name, size_t n);               // -1: none of them

typedef struct SvgPicture { // an <image> with a drawing in it
    int node;
    bool ok; // it can be drawn
    SvgEmbedded e;
    struct SvgPicture *next;
} SvgPicture;

typedef struct SvgTree {
    const char *text;
    size_t size;
    SvgNode *node; // the root first, each before what's in it
    int count;
    int *ids; // (a hash table)
    uint32_t id_mask;
    int work; // how often an element has been looked at: they can be used more often than there's time for
    int deep; // how far into one another they've been followed just now
    SvgPicture *pictures; // (those that have been looked at)
} SvgTree;
#define SVG_WORK_MOST (1 << 22)
#define SVG_DEEP_MOST 400

bool svg_tree(SvgTree *t, const char *text, size_t size); // false: it has no root, or it's too much
void svg_tree_free(SvgTree *t);
int svg_by_id(const SvgTree *t, const char *id, size_t n);       // -1: none
int svg_by_link(const SvgTree *t, int node);                     // what its href means
int svg_by_url(const SvgTree *t, SvgStr v, SvgStr *instead);     // what url(#...) means; instead: what comes after it
bool svg_attr(const SvgTree *t, int node, const char *name, SvgStr *v); // false: it has none (and v's n is 0)

// from: what's handed down to it (NULL: nothing)
void svg_look(const SvgTree *t, int node, const SvgLook *from, SvgLook *look);
void svg_look_at(const SvgTree *t, int node, SvgLook *look); // with all that's handed down to it where it is
double svg_opacity(const SvgLook *look, int which);          // P_OPACITY or the like: 0 to 1
const SvgEmbedded *svg_picture(SvgTree *t, int node);        // the drawing an <image> or <feImage> shows; NULL: it's none

typedef struct SvgView { // what percentages are of
    double w, h;
} SvgView;
double svg_across(const SvgView *v, SvgStr s, double otherwise);
double svg_down(const SvgView *v, SvgStr s, double otherwise);
double svg_along(const SvgView *v, SvgStr s, double otherwise); // (neither way)
// Into an <svg> from where it is; size: the width and height its <use> gives it (or {0})
void svg_enter(const SvgTree *t, int node, const SvgView *from, const SvgStr size[2], double m[6], SvgView *to);
void svg_view_at(const SvgTree *t, int node, SvgView *v); // where it is; v: the root's before
void svg_own_transform(const SvgTree *t, int node, double m[6]); // its transform attribute, before what m does

typedef struct SvgBox {
    double x0, y0, x1, y1;
    bool any;
} SvgBox;
void svg_box_map(SvgBox *b, const SvgBox *add, const double m[6]); // made to hold add too, as m puts it
// How large it is, in its own units: its shapes, without their strokes
void svg_box(SvgTree *t, int node, const SvgView *view, const SvgStr size[2], SvgBox *b);

// An <image>'s place: x, y, width and height. false: it has none (of one that's not a drawing, its own size isn't known)
bool svg_picture_place(SvgTree *t, int node, const SvgView *view, double r[4]);

// Where markers go on a line or path, and which way they point there
typedef struct SvgVertex {
    double x, y, turn;
} SvgVertex;
SvgVertex *svg_vertices(const SvgTree *t, int node, const SvgView *view, int *count); // rt_alloc'd; NULL: none
