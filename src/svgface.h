// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgface.h - the @font-face rules of an SVG's style sheets, for svgfont.c: fonts packed in the drawing, which of them
// some text is for, and the files. For one thread at a time.
#pragma once
#include "svggeom.h"

#define FACE_ITALIC 14 // how far it slants, in degrees, as CSS has it
typedef struct SvgFace {
    wchar_t family[128];
    SvgStr src;
    int weight[2], stretch[2], slant[2]; // what it's for, from and to: stretch 1 to 9, as DirectWrite numbers them;
                                         // slant in degrees, 0 upright
    bool any_weight, any_stretch, any_slant; // the rule doesn't say: it's what the font itself is
    uint32_t (*range)[2];             // the characters it's for; NULL: all
    int ranges;
    float size, ascent, descent;      // size-adjust; ascent-override and descent-override (below 0: the font's own)
    void *opened;                     // (svgfont.c's)
    struct SvgFace *next;             // (the one whose rule came before it)
} SvgFace;

// The rules in a style sheet, without its comments. It has to stay where it is until svgface_end
void svgface_gather(const char *css, size_t n);
void svgface_end(void);
bool svgface_any(void);
// Those of that name that are the best there are for it (slanted: italic or oblique), the last rule's first; how many
// (rt_alloc'd, 0: none has that name)
int svgface_match(const wchar_t *family, int weight, int stretch, bool slanted, SvgFace ***faces);
bool svgface_for(const SvgFace *f, uint32_t character);

// Where a font may come from, one after another from *at on (0 at first); false: there are no more
typedef struct SvgFaceSource {
    uint8_t *data; // a file's, rt_alloc'd; or
    size_t size;
    wchar_t local[128]; // the name of one that's installed
} SvgFaceSource;
bool svgface_source(const SvgFace *f, size_t *at, SvgFaceSource *s);
