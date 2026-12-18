// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// folder.c - the files beside the one open. See folder.h.
#include "folder.h"
#include <shlwapi.h> // StrCmpLogicalW: Explorer's own name order

// The Open dialog's (main.c), without the dot: video and sound
static const wchar_t *const media_exts[] = {
    L"mp4", L"m4v", L"mkv", L"webm", L"mov", L"avi", L"wmv", L"asf", L"ts", L"m2ts", L"mts", L"m2t", L"mpg", L"mpeg",
    L"vob", L"m1v", L"m2v", L"264", L"h264", L"hevc", L"265", L"3gp", L"flv", L"ogv", L"mp3", L"mp2", L"m4a", L"aac",
    L"flac", L"wav", L"w64", L"aif", L"aiff", L"aifc", L"au", L"snd", L"wma", L"ogg", L"opus",
    // the same containers under other names (each is told by what's in it): 3GPP2 and Flash's MP4, DivX's AVI,
    // JVC's camcorder transport streams, MPEG program streams, Matroska 3D, and the audio-only Matroska, WebM, Ogg
    // and MP4 (audiobooks)
    L"3g2", L"f4v", L"divx", L"tod", L"m2p", L"mk3d", L"mka", L"weba", L"oga", L"m4b",
    // raw DV (DIF frames one after another), MXF, and raw VC-3 (coding units one after another)
    L"dv", L"dif", L"mxf", L"dnxhd", L"dnxhr",
};

// Pictures: ours (PNG, JPEG, GIF, WebP, HEIF/AVIF, BMP/ICO, TIFF, DDS...) where we have one, SVG by Direct2D, else
// the Windows Imaging Component's (JPEG XR; JPEG XL and cameras' raw files with Microsoft's extensions for them)
static const wchar_t *const picture_exts[] = {
    L"png", L"jpg", L"jpeg", L"jpe", L"jfif", L"gif", L"bmp", L"dib", L"tif", L"tiff", L"ico", L"webp", L"heic",
    L"heif", L"avif", L"jxr", L"wdp", L"jxl", L"cur", L"dds", L"pbm", L"pgm", L"ppm", L"pnm", L"pam", L"qoi", L"tga",
    L"hdr", L"pic", L"psd", L"psb", L"exr", L"svg", L"svgz",
};

// Cameras' raw files: Windows' Raw Image Extension renders them. Most are TIFF inside, whose first page is only a
// preview, so they go to Windows without trying our TIFF decoder.
static const wchar_t *const raw_exts[] = {
    L"dng", L"cr2", L"cr3", L"crw", L"nef", L"nrw", L"arw", L"srf", L"sr2", L"orf", L"rw2", L"raf", L"pef",
    L"srw", L"x3f", L"3fr", L"iiq", L"rwl", L"erf", L"kdc", L"dcr", L"mrw", L"mos",
};

// 3D models and drawings (model.c)
static const wchar_t *const model_exts[] = { L"stl", L"obj", L"3mf", L"fbx", L"dxf", L"step", L"stp" };

static bool same(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// The name's extension, lower case, in ext[8]; false if it has none (or a longer one)
static bool extension(const wchar_t *name, wchar_t ext[8])
{
    const wchar_t *dot = NULL;
    for (const wchar_t *p = name; *p; p++)
        if (*p == L'.')
            dot = p;
        else if (*p == L'\\' || *p == L'/')
            dot = NULL;
    if (!dot)
        return false;
    size_t n = 0;
    for (const wchar_t *p = dot + 1; *p; p++) {
        if (n == 7)
            return false;
        ext[n++] = *p >= L'A' && *p <= L'Z' ? (wchar_t)(*p + 32) : *p;
    }
    ext[n] = 0;
    return true;
}

bool folder_is_raw(const wchar_t *name)
{
    wchar_t ext[8];
    if (!extension(name, ext))
        return false;
    for (size_t i = 0; i < ARRAY_COUNT(raw_exts); i++)
        if (same(ext, raw_exts[i]))
            return true;
    return false;
}

bool folder_is_model(const wchar_t *name)
{
    wchar_t ext[8];
    if (!extension(name, ext))
        return false;
    for (size_t i = 0; i < ARRAY_COUNT(model_exts); i++)
        if (same(ext, model_exts[i]))
            return true;
    return false;
}

bool folder_is_picture(const wchar_t *name)
{
    wchar_t ext[8];
    if (!extension(name, ext))
        return false;
    for (size_t i = 0; i < ARRAY_COUNT(picture_exts); i++)
        if (same(ext, picture_exts[i]))
            return true;
    return folder_is_raw(name);
}

bool folder_is_media(const wchar_t *name)
{
    wchar_t ext[8];
    if (!extension(name, ext))
        return false;
    for (size_t i = 0; i < ARRAY_COUNT(media_exts); i++)
        if (same(ext, media_exts[i]))
            return true;
    return folder_is_picture(name) || folder_is_model(name);
}

// Explorer's order; names it calls equal ("a01", "a1") by case-insensitive and then exact ordinal order, so that
// every name has its one place
static int name_cmp(const wchar_t *a, const wchar_t *b)
{
    int c = StrCmpLogicalW(a, b);
    if (!c)
        c = CompareStringOrdinal(a, -1, b, -1, TRUE) - CSTR_EQUAL;
    if (!c)
        c = CompareStringOrdinal(a, -1, b, -1, FALSE) - CSTR_EQUAL;
    return c;
}

static wchar_t *join(const wchar_t *dir, size_t dirlen, const wchar_t *name)
{
    size_t n = rt_wcslen(name);
    wchar_t *p = rt_alloc((dirlen + n + 1) * sizeof(wchar_t));
    if (p) {
        memcpy(p, dir, dirlen * sizeof(wchar_t));
        memcpy(p + dirlen, name, (n + 1) * sizeof(wchar_t));
    }
    return p;
}

void folder_neighbours(const wchar_t *path, wchar_t **prev, wchar_t **next)
{
    if (prev)
        *prev = NULL;
    if (next)
        *next = NULL;
    wchar_t full[MAX_PATH * 4];
    DWORD len = GetFullPathNameW(path, ARRAY_COUNT(full) - 2, full, NULL);
    if (!len || len >= ARRAY_COUNT(full) - 2)
        return;
    size_t dirlen = len;
    while (dirlen && full[dirlen - 1] != L'\\' && full[dirlen - 1] != L'/')
        dirlen--;
    if (!dirlen || dirlen == len)
        return; // no folder, or a folder itself (a DVD's)
    wchar_t name[MAX_PATH * 4];
    memcpy(name, full + dirlen, (len - dirlen + 1) * sizeof(wchar_t));
    full[dirlen] = L'*';
    full[dirlen + 1] = 0;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(full, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
        return;
    wchar_t before[MAX_PATH] = { 0 }, after[MAX_PATH] = { 0 };
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            continue;
        if (!folder_is_media(fd.cFileName))
            continue;
        int c = name_cmp(fd.cFileName, name);
        if (c < 0 && (!before[0] || name_cmp(fd.cFileName, before) > 0))
            memcpy(before, fd.cFileName, sizeof(before));
        else if (c > 0 && (!after[0] || name_cmp(fd.cFileName, after) < 0))
            memcpy(after, fd.cFileName, sizeof(after));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (prev && before[0])
        *prev = join(full, dirlen, before);
    if (next && after[0])
        *next = join(full, dirlen, after);
}
