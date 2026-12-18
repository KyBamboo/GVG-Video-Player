// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dxf.h - what dxf.c (a drawing's structure, lines, curves, fills and meshes) and dxf_text.c (its text) share.
#pragma once
#include "model.h"
#include "glyphs.h"

// A DXF file is a list of these: a number saying what the value is, and the value
typedef struct DxfTag {
    int32_t code;
    uint32_t n; // a text's length
    union {
        const char *s;
        double d;
        int64_t i;
    };
} DxfTag;

typedef struct DxfEntity {
    const char *name;
    size_t name_len;
    const DxfTag *t, *end; // its own tags
    const DxfTag *next;    // what comes after it
} DxfEntity;

typedef struct DxfLayer {
    uint32_t rgba;
    int ltype; // -1: continuous
    bool off, frozen;
} DxfLayer;

#define DXF_MAX_DASHES 12
typedef struct DxfLtype { // lengths: above 0 a dash, below a gap, 0 a dot
    double e[DXF_MAX_DASHES], len;
    int n;
} DxfLtype;

typedef struct DxfStyle {
    wchar_t font[64];
    double width, oblique, height; // oblique in radians; height 0: the text's own
    bool bold, italic;
    int made; // its font in Glyphs, + 1 (0: not looked up yet)
} DxfStyle;

typedef struct DxfBlock {
    V3 base;
    const DxfTag *t, *end; // its entities
    bool open;             // being drawn now: not again inside itself
} DxfBlock;

// Where and how the entities of a block are drawn
typedef struct DxfPlace {
    Xform at;
    uint32_t rgba, layer_rgba; // for colours "by block", and for layer "0"
    int ltype, layer_ltype;
    bool layer_off;
    int depth;
} DxfPlace;

typedef struct Dxf {
    Model *m;
    DxfTag *tags;
    size_t ntags, ctags;
    UINT code_page;
    bool utf8;
    double ltscale, arrow;
    DxfLayer *layers;
    DxfLtype *ltypes;
    DxfStyle *styles;
    DxfBlock *blocks;
    size_t nlayers, clayers, nltypes, cltypes, nstyles, cstyles, nblocks, cblocks;
    NameMap layer_names, ltype_names, style_names, block_names, left_out;
    V3 *path;          // the line being made...
    double (*wide)[2]; // ...how wide each piece is at its start and its end...
    size_t npath, cpath, cwide;
    V3 *drawn;         // ...and where it is
    size_t cdrawn;
    double (*ring)[2]; // a hatch's outlines, and where each begins
    uint32_t *rings;
    uint8_t *ring_kind;
    size_t nring, cring, nrings, crings, cring_kind;
    uint32_t *ids;
    size_t cids;
    Cdt cdt;
    Glyphs glyphs;
    wchar_t face[64];  // the last font a text asked for by name, and its number in Glyphs, + 1
    bool face_bold, face_italic;
    int face_made;
    uint64_t done;     // entities drawn, blocks in blocks and all
    bool solids;       // something in it has faces
} Dxf;

// An entity's value by its number: the first there is, or `other`
double dxf_number(const DxfEntity *e, int code, double other);
int64_t dxf_int(const DxfEntity *e, int code, int64_t other);
const DxfTag *dxf_find(const DxfEntity *e, int code); // NULL: none
// The point at `code`, `code` + 10, `code` + 20
V3 dxf_point(const DxfEntity *e, int code, V3 other);
// The placement of an entity drawn in a plane of its own, by its normal (210): AutoCAD's "arbitrary axis"
Xform dxf_plane(const DxfEntity *e);
bool dxf_no_memory(Dxf *d);
// A colour by its number (1 to 255), and one given as red, green and blue
uint32_t dxf_indexed(int c);
uint32_t dxf_true_color(uint32_t rgb);
// A filled shape of n corners (convex) in the plane of `at`
void dxf_fill(Dxf *d, const Xform *at, const double (*p)[2], int n, double z, uint32_t rgba);

// dxf_text.c: TEXT, ATTRIB; MTEXT; the text of a MULTILEADER
void dxf_text(Dxf *d, const DxfEntity *e, const DxfPlace *at, uint32_t rgba);
void dxf_mtext(Dxf *d, const DxfEntity *e, const DxfPlace *at, uint32_t rgba);
// Formatted text in a plane: its attachment point at the plane's origin; attach 1 (top left) to 9 (bottom right)
void dxf_formatted(Dxf *d, const Xform *at, const char *s, size_t n, int style, double height, double width, int attach,
                   double spacing, uint32_t rgba, uint32_t by_layer);
