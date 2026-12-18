// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// shells.h - which parts of a 3D model are solids: their triangles close round something, so that what's inside can be
// filled in where the model is cut open (modelcut.c).
#pragma once
#include "model.h"

typedef enum ShellKind {
    SHELL_OPEN,   // a surface with an edge to it, or triangles that don't hold together
    SHELL_SOLID,  // closed, its triangles all facing out (or all in)
    SHELL_UNEVEN, // closed, but some of its triangles face the other way
} ShellKind;

#define SHELL_COLOURLESS 0xccbdb3u // (red in the low byte) for one with no colour of its own: the viewer's grey

// For each vertex, of the part it belongs to (those joined by a corner at the same place are one; see-through triangles
// don't count): its colour, the one most of its surface has (red in the low byte), and its ShellKind in the top byte.
// of: m->nv of them. found: how many triangles are in parts of each kind. False if there's no memory for it or the load
// was given up (m->job).
bool model_shells(Model *m, uint32_t *of, size_t found[3]);
