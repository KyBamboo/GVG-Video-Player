// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// subs.h - subtitles: a subtitle file's or track's events, as ASS text or as pictures.
//
// Files: SRT, ASS and SSA, WebVTT; VobSub (.idx with its .sub) and PGS (.sup) pictures. Tracks of a media file
// (demux.h's DEMUX_SUBTITLE codecs) are read on a thread of their own around
// where playback is, so a track inside a long file never has to be read
// through first. Every text event becomes ASS dialogue text: SRT's and WebVTT's
// tags and timed text's styles turn into override blocks, and such formats
// get a style of our own (SubScript.plain). Picture subtitles (DVD's, VobSub's,
// Blu-ray's PGS; picsub.h) become events with a picture on their canvas, each
// ending where the next begins when the stream doesn't say.
#pragma once
#include "rt.h"
#include "picsub.h"

typedef struct SubStyle {
    char name[64];
    wchar_t font[64];
    float size;              // script pixels: the font's cell height, as VSFilter takes it
    uint32_t color[4];       // primary, secondary, outline, back: 0xAABBGGRR as ASS writes it (AA 00: opaque)
    int weight;              // 400 regular, 700 bold, or as given
    bool italic, underline, strike;
    float scale_x, scale_y;  // percent
    float spacing;           // script pixels between letters
    int border_style;        // 1: outline and shadow; 3: an opaque box
    float outline, shadow;   // script pixels
    int align;               // as the number pad: 1-3 bottom, 4-6 middle, 7-9 top
    int margin_l, margin_r, margin_v;
} SubStyle;

typedef struct SubEvent {
    int64_t start, end;      // 100 ns
    int layer;
    int style;               // in the script's styles
    int margin_l, margin_r, margin_v; // 0: the style's
    int order;               // the file's order (Matroska's ReadOrder)
    wchar_t *text;           // ASS text: override blocks {...}, \N, \n, \h; NULL for a picture
    SubImage *image;         // a picture subtitle's, on a canvas of canvas_w x canvas_h
    int canvas_w, canvas_h;
    bool open_end;           // its end not known: it lasts until the next picture (end: a bound)
    bool forced;             // shown even with subtitles off on a DVD (a forced start)
} SubEvent;

typedef struct SubScript {
    int play_x, play_y;      // PlayResX, PlayResY (both set: defaults filled in)
    int wrap_style;          // 0 smart, 1 at the end of a line, 2 none, 3 smart with the lower line wider
    bool scaled_border;      // ScaledBorderAndShadow
    bool plain;              // SRT, WebVTT, timed text: no script of their own, our style
    bool pictures;           // picture subtitles: the events' pictures, no text
    SubStyle *styles;        // at least one
    int nstyles;
} SubScript;

typedef struct Subs Subs;

// A subtitle file. NULL with a reason if it can't be read.
Subs *subs_open_file(const wchar_t *path, char *err, size_t errcap);
// The index'th subtitle track of a media file.
Subs *subs_open_track(const wchar_t *path, int index, char *err, size_t errcap);
void subs_close(Subs *s);

// Where playback is (a track reads on around it). Cheap: call it every frame.
void subs_set_position(Subs *s, int64_t pos);

// The events showing at pos, in the order to draw them (layer, then the
// file's order); how many. The pointers stay valid until subs_close.
int subs_active(Subs *s, int64_t pos, const SubEvent **out, int cap);
const SubScript *subs_script(const Subs *s);
const char *subs_format(const Subs *s); // "SRT", "ASS", "WebVTT", "Timed Text", "VobSub", "PGS"
int subs_count(Subs *s);                 // events read so far

// Subtitle files beside a media file: its name with .srt, .ass, .ssa, .vtt,
// .idx (VobSub, with its .sub) or .sup (PGS), or with more between
// ("Film.en.srt"); the exact name first.
int subs_find_files(const wchar_t *media, wchar_t (*out)[MAX_PATH], int cap);
