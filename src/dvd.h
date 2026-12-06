// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dvd.h - DVD-Video's navigation files (VIDEO_TS.IFO and the title sets' VTS_nn_0.IFO): a title's cells in its
// VOB files, its chapters and its audio streams, for mpegsys.c to read the title as one program stream.
//
// A DVD-Video folder (VIDEO_TS, or the folder or disc holding it) has the video manager's VIDEO_TS.IFO, which lists
// the titles and the title set each is in, and per title set VTS_nn_0.IFO with its program chains (PGCs: cells in
// playing order, grouped in programs, the chapters) and the attributes of its audio and subpicture streams. The
// title set's video objects are VTS_nn_1.VOB to VTS_nn_9.VOB, one sector space of 2048-byte sectors that the cells
// address. Encrypted discs (CSS) aren't read here.
#pragma once
#include "rt.h"

#define DVD_SECTOR 2048
#define DVD_MAX_VOB 9
#define DVD_MAX_CHAPTERS 256

typedef struct DvdCell {
    uint32_t first, last; // sectors of the title set's VOBs, the first and the last (inclusive)
    int64_t duration;     // 100 ns, as the cell's playback time says
    bool restart;         // its clock starts again (an STC discontinuity)
    bool interleaved;     // its sectors hold other cells' interleaved units too (seamless branching: not followed)
} DvdCell;

enum { DVD_AC3, DVD_MPEG, DVD_LPCM, DVD_DTS };

typedef struct DvdAudio {
    int coding;   // DVD_AC3, ...
    int stream;   // the stream number n it is sent in: AC-3 0x80 + n, DTS 0x88 + n and LPCM 0xa0 + n in private
                  // stream 1, MPEG audio stream 0xc0 + n
    int channels; // 0 if not said
    char lang[3]; // ISO 639-1, "" if not said
    int extension; // 2 for the visually impaired, 3 and 4 director's comments, else 0 or 1
} DvdAudio;

typedef struct DvdTitle {
    int title, titles; // which (from 1) of the disc's titles
    int vts;           // its title set
    wchar_t vob[DVD_MAX_VOB][MAX_PATH];
    uint64_t vob_sectors[DVD_MAX_VOB];
    int nvob;
    DvdCell *cell;
    int ncells;
    int64_t duration; // 100 ns: the cells' playback times
    int nchapters;
    int64_t chapter[DVD_MAX_CHAPTERS]; // where each starts, 100 ns
    int naudio;
    DvdAudio audio[8];
    int nsub;            // the subpicture streams the title's chain lets show
    char sub_lang[32][3];
    int sub_stream[32];  // the stream each is sent in: private stream 1's sub-stream 0x20 + it
    int sub_ext[32];     // its kind: 9 forced, 13-15 director's comments, 5-7 captions, ...
    uint32_t palette[16]; // the subpictures' colours (0xRRGGBB), the chain's
    bool pal;            // 625 lines (576), else 525 (480)
    bool wide;           // 16:9
    bool angles; // a title with more than one angle (the first is played)
} DvdTitle;

// A DVD-Video folder, a disc or folder holding one, or one of its IFO (or BUP) files.
bool dvd_is_path(const wchar_t *path);
// The title (from 1; 0: the longest, of the title set when the path names a VTS_nn_0.IFO). False (err says why) if
// it can't be read.
bool dvd_open(const wchar_t *path, int title, DvdTitle *t, char *err, size_t errcap);
void dvd_close(DvdTitle *t);

typedef struct DvdTitleInfo {
    int64_t duration; // 100 ns, -1 if the title can't be read
    int chapters;
} DvdTitleInfo;
// The disc's titles in dvd_open's numbering (as many as fit in cap): the number of them, 0 if it isn't a DVD.
int dvd_titles(const wchar_t *path, DvdTitleInfo *out, int cap);
// A name to show for it: the folder holding VIDEO_TS (or holding the IFO files when it's named otherwise), or a
// drive's volume label.
void dvd_name(const wchar_t *path, wchar_t *out, size_t cap);
// The title later opens pick when asked for none (0: the longest).
void dvd_set_title(int title);
int dvd_chosen_title(void);
