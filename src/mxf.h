// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mxf.h - MXF files (.mxf), for demux.c: SMPTE ST 377-1 (the file format), ST 379-1 (the generic container) and the
// mappings of what's in them: ST 383 DV (25 and 50 Mb/s, DVCPRO HD; their DIF sound too), ST 386 D-10 (IMX), ST
// 381-1 MPEG (MPEG-2, MPEG-4 Part 2), ST 381-3 H.264, ST 382 sound (Broadcast Wave and AES3 PCM, A-law).
#pragma once
#include "demux.h"

typedef struct Mxf Mxf;

// 1: an MXF file with the index'th track of that kind (-1: the first we decode), described in *t (codec 0 if it isn't
// one of ours), and every track of the kind in t->list; 0: not MXF; -1: one we can't read (err says why).
int mxf_open(Mxf **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void mxf_close(Mxf *m);
bool mxf_read(Mxf *m, DemuxPacket *p);
bool mxf_seek(Mxf *m, int64_t pts);
