// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// zip.h - the files in a zip (PKWARE's APPNOTE, with its 64-bit sizes): stored or deflated, which is what 3MF allows.
#pragma once
#include "rt.h"
#include "model.h"

typedef struct ZipFile {
    const char *name; // with '/' between folders, no '/' before it; not NUL-terminated
    size_t name_len;
    int method;       // 0 stored, 8 deflated
    uint64_t packed, size, at; // its bytes in the zip, its own size, where its local header is
} ZipFile;

typedef struct Zip {
    const uint8_t *d;
    size_t size;
    ZipFile *files;
    size_t nfiles;
    NameMap names; // whatever their case
} Zip;

// Reads the list at its end; d has to stay. False if it's no zip.
bool zip_open(Zip *z, const uint8_t *d, size_t size);
void zip_close(Zip *z);
// The number of the file with this name (a '/' before it or not); -1: there's none
int zip_find(const Zip *z, const char *name, size_t n);
// A file's contents, rt_alloc'd; NULL if it's damaged, packed some other way or over max bytes
uint8_t *zip_read(const Zip *z, int file, size_t max, size_t *size);
