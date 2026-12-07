// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mpegsys.h - MPEG program streams (ISO/IEC 11172-1 and 13818-1: .mpg,
// .mpeg, .vob) and transport streams (13818-1: .ts, .m2ts, .mts): one
// track's elementary stream, cut into whole pictures or audio frames
// carrying their PES timestamps (for demux.c).
#pragma once
#include "demux.h"

typedef struct MpegSys MpegSys;

// 1: a program or transport stream with a track of that kind (the index'th
// of those we read, or with -1 the first), described in *t; 0: neither; -1:
// one we can't read (err says why).
int mpegsys_open(MpegSys **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void mpegsys_close(MpegSys *m);
const char *mpegsys_container(const MpegSys *m); // "MPEG-PS" or "MPEG-TS"
bool mpegsys_read(MpegSys *m, DemuxPacket *p);
bool mpegsys_seek(MpegSys *m, int64_t pts);
