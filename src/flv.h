// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// flv.h - Flash Video files (.flv), for demux.c: Adobe's FLV format (Video File Format Specification 10.1) and
// the Enhanced RTMP additions (Veovera's E-RTMP: HEVC, AV1, VP9 and VP8 by FourCC).
#pragma once
#include "demux.h"

typedef struct Flv Flv;

// 1: an FLV file with a track of that kind (FLV holds at most one of each: index 0 or -1), described in *t (codec 0
// if it isn't one of ours); 0: not FLV; -1: one we can't read (err says why).
int flv_open(Flv **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void flv_close(Flv *v);
bool flv_read(Flv *v, DemuxPacket *p);
bool flv_seek(Flv *v, int64_t pts);
