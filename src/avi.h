// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// avi.h - AVI files, with OpenDML's extensions past 1 GB (for demux.c).
#pragma once
#include "demux.h"

typedef struct Avi Avi;

// 1: an AVI file with a track of that kind (the index'th, or with -1 the
// first), described in *t (codec 0 if it isn't one of ours); 0: not AVI;
// -1: one we can't read (err says why).
int avi_open(Avi **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void avi_close(Avi *a);
bool avi_read(Avi *a, DemuxPacket *p);
bool avi_seek(Avi *a, int64_t pts);
