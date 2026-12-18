// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgproc.h - an SVG drawn by a gvg.exe of its own. Direct2D can be kept busy for hours by a few lines of SVG (copies of
// copies, clips within clips, hair-fine dashes) and has no way to be stopped, but a process has: it gets SVGPROC_MS and so
// much memory, and can be told to stop before.
#pragma once
#include "rt.h"

#define SVGPROC_ARG L"--draw-svg"
#define SVGPROC_MS 15000 // what takes longer than this isn't shown

typedef enum SvgProcResult {
    SVGPROC_DRAWN,
    SVGPROC_REFUSED,    // it can't be drawn: why in text
    SVGPROC_TOO_LONG,   // or it took too much memory
    SVGPROC_STOPPED,    // svgproc_stop
    SVGPROC_NO_PROCESS, // the gvg.exe couldn't be run
} SvgProcResult;

typedef struct SvgProc {
    const uint8_t *pixels; // a drawing: RGBA, straight alpha; a thumbnail: BGRA times its alpha. Rows from the top
    uint32_t width, height;
    bool clear;       // a thumbnail with see-through parts
    const char *text; // what it is (RasterImage's what), or why it was refused
    void *share, *memory; // (svgproc_free's)
} SvgProc;

// data drawn by exe (a gvg.exe of this same version): max 0, the whole of it as svg_draw does; else a thumbnail that fits
// max x max (at most 4096). Waits until it's done. svgproc_free whatever the result.
SvgProcResult svgproc_draw(const wchar_t *exe, const uint8_t *data, size_t size, uint32_t max, SvgProc *out);
void svgproc_free(SvgProc *p);

// True: the drawing going on, and any that's begun before it's false again, ends at once (SVGPROC_STOPPED), whichever
// thread waits for it. To be called with false once before the first that should be stoppable.
void svgproc_stop(bool stop);

int svgproc_main(int argc, wchar_t **argv); // gvg --draw-svg: that process's part
