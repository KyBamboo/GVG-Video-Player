// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgfont.h - what svgtext.c needs of fonts, from Windows' DirectWrite: finding one by its name, installed or packed in
// the drawing (svgface.h), text put on a line (the fonts' own shapes and kerning, right-to-left scripts, other fonts for
// what one lacks) and its outlines.
// For one thread at a time.
#pragma once
#include "rt.h"

typedef struct SvgFont {
    wchar_t family[128];
    int weight, stretch, style; // in DirectWrite's numbers: 1-999, 1-9, 0 upright, 1 oblique, 2 italic
    float ascent, descent, x_height; // in ems from the baseline, all above 0
    void *font, *fonts; // (svgfont.c's: it, and where it's from; NULL: what's installed)
    float adjust;       // how many times as large it's drawn as it's asked for
} SvgFont;

// The first one of a CSS list there is, or one much like it; NULL if DirectWrite isn't to be had
const SvgFont *svgfont_find(const char *families, size_t n, int weight, int stretch, int style);

typedef struct SvgRun { // characters of one font and size
    int from, to;
    const SvgFont *font;
    float size;
} SvgRun;

// What's drawn as one: a letter with its accents, letters joined in one shape
typedef struct SvgCluster {
    int from, chars; // of the text
    float width;
    bool rtl;
    int run, glyph, glyphs; // (svgfont.c's)
} SvgCluster;

typedef struct SvgLine SvgLine;
// runs cover all of the text, in its order. pieces: where each of the stretches that are put in order by themselves
// starts (right-to-left words among others), the first one at 0
SvgLine *svgfont_line(const wchar_t *text, int n, const SvgRun *runs, int count, const int *pieces, int piece_count,
                      bool rtl, bool ligatures);
const SvgCluster *svgfont_clusters(const SvgLine *l, int *n); // from left to right
void svgfont_line_free(SvgLine *l);

// Where outlines go to. x from the cluster's left edge, y from the baseline, down above 0
typedef struct SvgPen SvgPen;
struct SvgPen {
    void (*colour)(SvgPen *pen, const float *rgba); // what comes next: 0 to 1 each; NULL: as the text
    void (*move)(SvgPen *pen, float x, float y);
    void (*line)(SvgPen *pen, const float *xy, int points);
    void (*curve)(SvgPen *pen, const float *xy, int points); // Bezier curves, three points each
    void (*close)(SvgPen *pen);
};
// plain: one that has colours of its own (an emoji) as the text's outlines too
void svgfont_draw(const SvgLine *l, int cluster, SvgPen *pen, bool plain);

void svgfont_end(void); // all the fonts let go
