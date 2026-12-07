// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// asf.h - Advanced Systems Format files (.wma, .wmv, .asf): one track's
// media objects with their presentation times (for demux.c).
#pragma once
#include "demux.h"

typedef struct Asf Asf;

// 1: an ASF file with a track of that kind (the index'th, or with -1 the
// first), described in *t (codec 0 if it isn't one of ours); 0: not ASF;
// -1: one we can't read (err says why).
int asf_open(Asf **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void asf_close(Asf *a);
bool asf_read(Asf *a, DemuxPacket *p);
bool asf_seek(Asf *a, int64_t pts);
