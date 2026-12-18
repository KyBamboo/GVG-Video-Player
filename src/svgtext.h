// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgtext.h - an SVG's text as outlines, which Direct2D draws (it has no text of its own): for svgstyle.c, which puts
// them in the place of each <text>'s characters.
#pragma once
#include "svgfont.h"
#include "svggeom.h"
#include "xml.h"

#define SVGTEXT_MARK "gvg-text" // (an attribute of the <path>s that letters become)
#define SVGTEXT_MOST (SVGBUF_MOST / 2) // what a <text> comes to; and after that much none is made any more

// One declaration of a style, "name: value;", from *i on; false at the end
typedef struct SvgDecl {
    const char *name, *v; // (as written: with &quot; and the like)
    size_t name_n, v_n;
    bool important;
} SvgDecl;
bool svg_decl_next(const char *s, size_t n, size_t *i, SvgDecl *d);
int svg_stretch(const char *s, size_t n, int now); // font-stretch as 1 to 9; now: what it is if it's none

// What text has to know of the elements around it. First what one says itself: the last to be told of each counts
enum {
    SVG_FAMILY, SVG_SIZE, SVG_WEIGHT, SVG_SLANT, SVG_STRETCH, SVG_LETTER, SVG_WORD, SVG_ANCHOR, SVG_DIRECTION, SVG_SPACE,
    SVG_MODE, SVG_CASE, SVG_DOMINANT, SVG_ALIGNMENT, SVG_SHIFT, SVG_LINES, SVG_DISPLAY, SVG_ORDER, SVG_FILL, SVG_STROKE,
    SVG_PROPS
};
typedef struct SvgProps {
    struct {
        const char *s; // NULL: nothing
        size_t n;
    } v[SVG_PROPS];
} SvgProps;
void svg_props_attributes(SvgProps *p, const Xml *x); // those that are attributes of x
void svg_props_style(SvgProps *p, const char *s, size_t n, bool important); // a style's, the !important or the others

// Then what that makes, with what it has from the element it's in
typedef struct SvgStyle {
    const char *family; // (as written)
    size_t family_n;
    float size, root_size, letter, word;
    float view_w, view_h; // what a percentage is of
    int weight, stretch, slant;
    uint8_t anchor; // 0 start, 1 middle, 2 end
    uint8_t to_case; // 0 as it is, 1 capitals, 2 small letters, 3 a capital at the start of each word
    uint8_t dominant;
    uint8_t paint; // 1: the fill is a gradient or the like, 2: the stroke is, 4: there is a stroke
    bool rtl, down, keep_space, outline_first; // (down: lines that run from top to bottom)
    // not passed on:
    uint8_t alignment, lines; // (lines: 1 under, 2 over, 4 through)
    float shift;
    bool hidden;
} SvgStyle;
// parent NULL: x is the root
void svg_style(SvgStyle *s, const SvgStyle *parent, const Xml *x, const SvgProps *p);
typedef void SvgStyleOf(const void *rules, const Xml *x, const SvgStyle *parent, SvgStyle *s);

typedef struct SvgPart {
    size_t from, n; // of SvgText's out
    bool keep;      // (it isn't text that shows: to be left as it is)
} SvgPart;
typedef struct SvgText {
    SvgBuf out;
    SvgPart *between; // what goes in the place of what's between two tags, one for each tag from the first after <text>
    struct SvgElement *element; // <text> and the elements in it, in order
    int tags, elements;
    const char *end; // just after </text>
} SvgText;
// x: a <text> that opens and doesn't close. clip: a path's data only, all in out. NULL: no text can be made of it
SvgText *svgtext_make(const Xml *x, const SvgStyle *style, bool clip, SvgStyleOf *of, const void *rules);
void svgtext_free(SvgText *t);
// Paths that come before all that's in an element, and after it
SvgPart svgtext_before(const SvgText *t, int element);
SvgPart svgtext_after(const SvgText *t, int element);

// What an element in a <text> is: one with text to show, one to leave as it is (<title>), or one that mustn't show
enum { SVGTEXT_SHOWS, SVGTEXT_SILENT, SVGTEXT_ALIEN };
int svgtext_kind(const Xml *x);
