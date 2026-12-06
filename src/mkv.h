// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mkv.h - Matroska and WebM reader (RFC 9559), the demux.h backend for
// .mkv, .mka and .webm files.
#pragma once
#include "demux.h"

typedef struct MkvFile MkvFile;

// 1: opened, with the track described in *t (the index'th of the kind, or
// with -1 the default one). 0: not a Matroska file. -1: a Matroska file we
// can't read, or without such a track (`err` says why).
int mkv_open(MkvFile **out, const wchar_t *path, DemuxKind kind, int index, DemuxTrack *t, char *err, size_t errcap);
void mkv_close(MkvFile *m);

const char *mkv_doctype(const MkvFile *m); // "matroska" or "webm"
bool mkv_read(MkvFile *m, DemuxPacket *p);
bool mkv_seek(MkvFile *m, int64_t pts);

#define MKV_MAX_CHAPTERS 256
// The chapters' starts (100 ns, in order, as many as fit in cap): the number, 0 if none.
int mkv_chapters(const MkvFile *m, int64_t *out, int cap);
