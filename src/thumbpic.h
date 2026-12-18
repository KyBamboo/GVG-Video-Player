// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// thumbpic.h - a picture file's thumbnail, for the DLL (thumbs.c) and, for SVG, for the gvg.exe that draws it (svgproc.c).
#pragma once
#include "rt.h"
#include "modelview.h" // (ModelPicture)

// The picture (one of raster.h's formats, else one Windows decodes) shrunk to fit max x max; a smaller one as it is. False
// if it won't decode or there's nothing to see in it.
bool thumb_picture(const uint8_t *data, size_t size, uint32_t max, ModelPicture *out);
