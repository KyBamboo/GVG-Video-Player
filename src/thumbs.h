// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// thumbs.h - what the thumbnail DLL (thumbs.c) and its registration (assoc.c) agree on.
//
// Windows hands a thumbnail handler a file's contents but not its name, so each model format has a class of its own, which
// says what it is. Their IDs differ in the last digit alone. The picture formats, which say it themselves, have one
// between them, but for SVG.
#pragma once
#include "rt.h"

#define THUMBS_CLASS_ROOT L"{3D7C506A-5E61-4BE3-8C3D-76CAD01282B" // then the format's digit and L"}"
#define THUMBS_HANDLER L"{E357FCCD-A995-4576-B01F-234630154E96}"  // what Windows looks for under <ext>\ShellEx
#define THUMBS_RESOURCE L"THUMBS"                                 // the DLL inside gvg.exe (res\gvg.rc)
#define THUMBS_DLL L"gvg-thumbnails.dll"                          // and its name beside gvg.exe once registered

#define THUMBS_PLAYER L"Player"                                   // a class's value: the gvg.exe that registered it
#define THUMBS_MS 15000                                           // what takes longer than this keeps its icon

#define THUMBS_PICTURE L'6'
#define THUMBS_SVG L'7'

typedef struct ThumbKind {
    const wchar_t *ext;
    wchar_t digit;
} ThumbKind;

static const ThumbKind thumb_kinds[] = {
    { L".stl", L'0' }, { L".obj", L'1' },  { L".3mf", L'2' }, { L".fbx", L'3' },
    { L".dxf", L'4' }, { L".step", L'5' }, { L".stp", L'5' },
    // pictures Windows has no thumbnails for (of DDS, only for three kinds)
    { L".qoi", THUMBS_PICTURE }, { L".tga", THUMBS_PICTURE }, { L".psd", THUMBS_PICTURE }, { L".psb", THUMBS_PICTURE },
    { L".exr", THUMBS_PICTURE }, { L".hdr", THUMBS_PICTURE }, { L".pic", THUMBS_PICTURE }, { L".dds", THUMBS_PICTURE },
    { L".pbm", THUMBS_PICTURE }, { L".pgm", THUMBS_PICTURE }, { L".ppm", THUMBS_PICTURE }, { L".pnm", THUMBS_PICTURE },
    { L".pam", THUMBS_PICTURE }, { L".svg", THUMBS_SVG },     { L".svgz", THUMBS_SVG },
};

// (the DLL) From here until its thumbnail is done this thread has large files to itself: called before a picture that takes
// much memory is decoded
void thumbs_one_at_a_time(void);
