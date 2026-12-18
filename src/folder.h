// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// folder.h - the files beside the one open, for the previous and next arrows: the media files of its folder in the
// order Explorer lists them by name (numbers by their value, case ignored), hidden and system files left out.
#pragma once
#include "rt.h"

// Whether a file of this name is one GVG opens, by its extension: those the Open dialog lists, but .ifo (a DVD's
// title sets: GVG plays the DVD as a whole). Pictures and 3D models included.
bool folder_is_media(const wchar_t *name);
// Whether it's a picture, by its extension (shown, not played)
bool folder_is_picture(const wchar_t *name);
// Whether it's a 3D model or a drawing (modelview.h), by its extension
bool folder_is_model(const wchar_t *name);
// Whether it's a camera's raw file (a picture Windows' Raw Image Extension renders), by its extension
bool folder_is_raw(const wchar_t *name);

// The media files just before and just after `path` in its folder, as full paths (rt_alloc'd), or NULL where there
// is none. Either pointer may be NULL to leave that one out.
void folder_neighbours(const wchar_t *path, wchar_t **prev, wchar_t **next);
