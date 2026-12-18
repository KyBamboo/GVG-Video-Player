// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svggeom.h - an SVG's numbers: lengths, transforms, view boxes and paths, as its attributes write them; and a buffer to
// write some in.
#pragma once
#include "xml.h"

// Characters written one after another: so many and no more (a little on a great many elements could grow without end)
#define SVGBUF_MOST ((size_t)512 << 20)
typedef struct SvgBuf {
    char *d;
    size_t n, cap;
    bool failed;
} SvgBuf;
void svgbuf_put(SvgBuf *b, const char *s, size_t n);
void svgbuf_puts(SvgBuf *b, const char *s);
void svgbuf_number(SvgBuf *b, double v);          // with nine digits that count
void svgbuf_matrix(SvgBuf *b, const double m[6]); // matrix(...)

typedef struct SvgStr {
    const char *s; // (not NUL-terminated; NULL: there's none)
    size_t n;
} SvgStr;

// what in small letters
bool str_is(const char *s, size_t n, const char *what);
bool str_starts(const char *s, size_t n, const char *what);
void str_trim(const char **s, size_t *n);
bool svg_separator(char c); // between two numbers

// Each reads from *at on and leaves it after what it read; false: there's none
bool svg_number(const char **at, const char *end, double *v);
// A length in any of CSS's units; em, root: the sizes of letters here and of the root's; whole: what a percentage is of
bool svg_length(const char **at, const char *end, double em, double root, double whole, double *v);

// Matrices as SVG writes them: x' = m0 x + m2 y + m4, y' = m1 x + m3 y + m5
void svg_multiply(double out[6], const double a[6], const double b[6]); // b first, then a (out may be either)
bool svg_invert(double out[6], const double m[6]);                      // false: nothing would take it back
void svg_transform(double m[6], const char *s, size_t n);               // a transform attribute, before what m does

bool svg_viewbox(const Xml *x, double box[4]);
// From a view box to w x h, as preserveAspectRatio has it
void svg_fit(double m[6], const double box[4], double w, double h, const char *ratio, size_t ratio_n);

// A path's data, a piece at a time, as far as it makes sense. Quadratic curves come as cubic ones, arcs with a radius of
// nothing as lines
enum { SVG_MOVE, SVG_LINE, SVG_CURVE, SVG_ARC, SVG_CLOSE };
typedef struct SvgPiece {
    int kind;
    double x0, y0, x, y; // from, to
    double h[4];         // SVG_CURVE: its handles
    double cx, cy, rx, ry, turn, from, to; // SVG_ARC: its centre, and the angles it goes between
} SvgPiece;
typedef struct SvgPath {
    const char *p, *end;
    double x, y, sx, sy, hx, hy; // where it is; where the part started; the last curve's handle
    char now, before;
} SvgPath;
bool svg_path_next(SvgPath *r, SvgPiece *s); // (r: {0} with p and end)
