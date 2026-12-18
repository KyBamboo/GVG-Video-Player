// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// forms.h - what the faces and edges of a 3D model are: flat, straight or round, and how big, worked out from its
// triangles and lines alone; and how far apart two of them are, or at what angle. For measuring (modelshapes.c).
#pragma once
#include "model.h"

typedef enum FormKind {
    FORM_NONE,
    FORM_FLAT,
    FORM_EDGE,     // a straight one
    FORM_CIRCLE,   // a round one, all the way or an arc of it
    FORM_CYLINDER, // a hole's wall, a peg, a rounded edge
    FORM_CONE,
    FORM_BALL,
    FORM_ROUNDING, // a rounded edge that goes round in a circle itself (a piece of a ring)
    FORM_CURVED,   // a piece of a surface that's curved some other way
} FormKind;

// Places are from the model's origin
typedef struct Form {
    FormKind kind;
    V3 at;         // a place on it: a face's middle, an edge's; or its centre
    V3 dir;        // unit length: which way a face faces, an edge goes, the axis of something round
    V3 ends[2];    // an edge's; where the axis of a cylinder or cone comes in and goes out
    double r;      // the radius; a cone's where it's widest; a rounding's own
    double size;   // a flat face's area (below 0: not known), an edge's length, how long a cylinder or cone is (a
                   // cylinder's below 0: not known), how far a rounding's middle is from the axis it goes round
    double angle;  // a cone's, from side to side (radians)
    double arc;    // how much of the way round there is of it (radians, 2 pi: all)
    bool hollow;   // seen from inside: a hole (by which way its triangles face)
} Form;

// What it's worked out from: a copy of the model's triangles and lines, corners at the same place being one
typedef struct Forms {
    float (*p)[3];  // the places
    uint32_t *tri;  // three of them each
    uint32_t *line; // two each
    uint32_t np, ntri, nline;
    float (*dash)[2][3]; // the dashes that make up some of the lines,
    uint32_t *dash_of;   // and which of those each belongs to
    uint32_t ndash;
    bool edges;     // the lines are all the edges there are
    double size;    // half the way across the model
    double grain;   // how far a place may be from where it was meant to be: the numbers' rounding
    double slack;   // how far from a face or an edge it may be and still be on it
    // for each place, which triangles and lines have it: made by the first question
    uint32_t *tri_from, *tri_of, *line_from, *line_of;
    uint32_t *seen, stamp; // for each triangle: when it was last looked at
    // What the last answer is made of: triangles, or the places an edge goes through
    uint32_t *tris, *path;
    size_t ntris, ctris, npath, cpath;
    double area; // of the triangles, if it's round
    bool closed; // the path ends where it starts
    bool whole;  // there's no more of it than that (a limit)
} Forms;

#define FORMS_NONE UINT32_MAX

bool forms_make(Forms *f, Model *m); // (by the loading thread) false: no memory, or given up
void forms_free(Forms *f);

uint32_t forms_place(const Forms *f, const float p[3]);                        // FORMS_NONE: there's no such place
uint32_t forms_triangle(Forms *f, uint32_t a, uint32_t b, uint32_t c);          // the one with these corners
// The places an edge or a line goes between that's drawn from one to the other; false: there's none
bool forms_line(const Forms *f, const float from[3], const float to[3], uint32_t *a, uint32_t *b);

// What the face with this triangle is; FORM_NONE: no memory
Form form_of_face(Forms *f, uint32_t tri);
// What the edge is that goes from a to b; FORM_NONE: it's curved, but not round
Form form_of_edge(Forms *f, uint32_t a, uint32_t b);
// Whether the edge from a to b is one of the model's, not only where two pieces of something curved meet or a line along
// something round; if not, *beside is a triangle at it. (It may ask form_of_face)
bool forms_is_edge(Forms *f, uint32_t a, uint32_t b, uint32_t *beside);
// Whether a triangle is in the last form_of_face's answer
bool forms_answered(const Forms *f, uint32_t tri);

// From one to the other: what's round counts as its axis, a circle and a ball as their centres
typedef struct FormGap {
    double distance; // below 0: they aren't parallel, and meet somewhere
    double angle;    // radians, the side they face each other; below 0: they're parallel, or it doesn't apply
    V3 from, to;     // between which places the distance is
} FormGap;

FormGap form_gap(const Form *a, const Form *b);

// gvg --model-forms FILE: every face and edge of it, one a line (tests/forms_check.py)
int forms_main(const wchar_t *path, uint32_t most); // gvg --model-forms: all of them, or (most above 0) that many faces
