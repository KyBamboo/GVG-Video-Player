// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// glyphs.h - letters as triangles, from the fonts Windows has: the text of drawings.
#pragma once
#include "rt.h"
#include "cdt.h"

typedef struct Glyph {
    uint32_t font, ch;       // whose and what: the key it's found by (ch + 1; 0: an empty place)
    uint32_t v, nv, t, nt;   // its corners and triangles in Glyphs.v and .t
    float advance;           // to the next letter
} Glyph;

typedef struct GlyphFont {
    wchar_t face[LF_FACESIZE];
    bool bold, italic;
    HFONT handle;
    double scale; // its units to a capital letter's height
} GlyphFont;

typedef struct Glyphs {
    HDC dc;
    GlyphFont *fonts;
    Glyph *g;        // a hash table
    float (*v)[2];   // in heights of a capital letter, from the start of the base line, y up
    uint32_t (*t)[3]; // numbers in .v
    size_t nfonts, cfonts, slots, count, nv, cv, nt, ct;
    Cdt cdt;
} Glyphs;

// A font by its family's name ("Arial") or its file's ("arialbd.ttf", "txt.shx"); one Windows hasn't: something like
// it. Its number.
int glyphs_font(Glyphs *s, const wchar_t *name, bool bold, bool italic);
// A letter, or NULL if there's no memory for it. Those a font hasn't come from another that has.
const Glyph *glyphs_get(Glyphs *s, int font, uint32_t ch);
void glyphs_free(Glyphs *s);
