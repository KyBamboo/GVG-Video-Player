// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tags.h - title, artist, album and cover picture of an audio file.
//
// Our own readers for the tag formats of the files we play: ID3v2.2-2.4 and
// ID3v1 (MP3, also ID3 in front of other files and inside WAV), FLAC
// metadata blocks, Ogg Opus/Vorbis/FLAC comments, MP4 iTunes items,
// Matroska tags and attachments, and RIFF INFO lists. A file without a
// picture of its own gets the folder's cover.jpg/folder.jpg and the like.
#pragma once
#include "rt.h"

typedef struct Tags {
    wchar_t title[200];
    wchar_t artist[200];
    wchar_t album[200];
    uint8_t *picture; // the encoded image (JPEG, PNG...) as stored, or NULL
    size_t picture_size;
    bool picture_from_folder;
    char source[24]; // the tag format, for the log: "ID3v2.3", "FLAC", "MP4"...

    // Reader state
    wchar_t album_artist[200];
    int picture_rank; // lower is better: the front cover wins
} Tags;

// Fills `t` (zeroed first). Returns whether anything at all was found.
bool tags_read(const wchar_t *path, Tags *t);
void tags_free(Tags *t);
