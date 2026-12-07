// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// nowplaying.h - the screen for audio-only files.
//
// The cover picture (embedded, or the folder's) with a soft shadow, title,
// artist and album from the tags, and a spectrum visualiser of what is being
// heard, over a blurred, darkened copy of the cover filling the window. The
// bars take their colours from the cover. Without a cover: a gradient tile
// with a music note, in GVG's own blue and violet.
#pragma once
#include "rt.h"
#include "render.h"
#include "player.h"
#include "spectrum.h"

typedef struct NowPlaying {
    bool open;
    wchar_t title[200], artist[200], album[200];
    bool has_art;
    float art_aspect; // width / height
    float accent[2][3]; // the bars' colours, low to high frequencies
    ImageSprite art, backdrop, shade;
    TextSprite t_title, t_artist, t_album, t_warning, t_note;
    Spectrum spec;
    float samples[SPECTRUM_MAX_FFT];
    uint32_t rate;
    int64_t last_draw;
} NowPlaying;

// Reads the file's tags and picture and builds the textures.
void nowplaying_open(NowPlaying *np, Renderer *r, const wchar_t *path);
void nowplaying_close(NowPlaying *np);
// Draws the whole screen (under the OSD). `scale` is the DPI scale.
void nowplaying_draw(NowPlaying *np, Renderer *r, Player *p, const PlayerStatus *st, float scale);
