// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// fbx.h - an FBX file as a tree of records, each a name, some values and perhaps more records (fbx_tree.c), for the
// reader of what they mean (fbx.c).
//
// Autodesk publishes no specification of the file itself. The binary layout here follows public descriptions of it
// (https://docs.fileformat.com/3d/fbx/ and the format guide of xeokit's documentation), the text one is what the same
// records look like written out, and what placements, units, axes and layers mean follows Autodesk's own FBX help pages.
#pragma once
#include "model.h"

typedef struct FbxNode {
    const char *name;         // not NUL-terminated
    const uint8_t *v, *v_end; // its values, as they are in the file
    uint32_t name_len;
    uint32_t nv;              // how many (binary files only)
    uint32_t child, next;     // its first record inside, the next one beside it; 0: none
} FbxNode;

#define FBX_ROOT 1

typedef struct FbxTree {
    Model *m;
    const uint8_t *d, *end;
    FbxNode *n; // n[0]: none (nothing in it); n[FBX_ROOT]: the file itself
    size_t count, cap;
    int version;  // 7400 is 7.4; 0: it doesn't say
    bool binary;
    bool damaged; // some of it is missing or makes no sense: the rest is there
    uint8_t *buf; // an array inflated
    size_t cbuf;
} FbxTree;

// Reads every record of the file; d has to stay. False if it's no FBX file (or the load failed).
bool fbx_tree(FbxTree *t, Model *m, const uint8_t *d, size_t size);
void fbx_tree_free(FbxTree *t);

// The first record called `name` in `node` (after the one given, or 0 for the first of all); 0: there's none
uint32_t fbx_child(const FbxTree *t, uint32_t node, const char *name, uint32_t after);
bool fbx_named(const FbxTree *t, uint32_t node, const char *name);

typedef enum FbxKind { FBX_INT, FBX_REAL, FBX_TEXT, FBX_BYTES, FBX_ARRAY, FBX_WORD } FbxKind;

typedef struct FbxValue {
    FbxKind kind;
    int64_t i;       // FBX_INT
    double d;        // FBX_INT and FBX_REAL
    const char *s;   // the others: text (of a text file: without its quotes), bytes, an array as it's packed
    size_t n;
    char of;         // FBX_ARRAY: what it's of: d, f, i, l, b
    uint32_t count;
    bool deflated;
} FbxValue;

typedef struct FbxValues {
    const uint8_t *p, *end;
    uint32_t left;
    bool binary;
} FbxValues;

// A record's values one at a time
FbxValues fbx_values(const FbxTree *t, uint32_t node);
bool fbx_next(FbxValues *it, FbxValue *v);

// All of a record's numbers, however they're written (an array, or one after another), rt_alloc'd in *out; none: NULL.
// What isn't a number comes as 1e300 or INT32_MAX, so that the numbers after it keep their places.
void fbx_reals(FbxTree *t, uint32_t node, double **out, size_t *n);
void fbx_ints(FbxTree *t, uint32_t node, int32_t **out, size_t *n);

// A record's first text; NULL if it has none
const char *fbx_text(const FbxTree *t, uint32_t node, size_t *n);
