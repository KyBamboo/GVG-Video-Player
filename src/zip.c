// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// zip.c - reading zip files. See zip.h.
#include "zip.h"
#include "inflate.h"

#define MAX_FILES 100000

static uint32_t u16(const uint8_t *p)
{
    return (uint32_t)(p[0] | p[1] << 8);
}

static uint32_t u32(const uint8_t *p)
{
    return u16(p) | u16(p + 2) << 16;
}

static uint64_t u64(const uint8_t *p)
{
    return u32(p) | (uint64_t)u32(p + 4) << 32;
}

bool zip_open(Zip *z, const uint8_t *d, size_t size)
{
    memset(z, 0, sizeof(*z));
    z->d = d;
    z->size = size;
    z->names.any_case = true;
    // The end record, the last thing in the file but for a comment of up to 65535 bytes
    if (size < 22)
        return false;
    size_t end = size - 22, stop = size > 65557 ? size - 65557 : 0;
    for (;; end--) { // (a comment may look like one: the list has to be where it says)
        if (u32(d + end) == 0x06054b50 && u16(d + end + 20) <= size - 22 - end) {
            uint64_t list = u32(d + end + 16);
            if (list == 0xffffffff || (list <= size - 4 && u32(d + list) == 0x02014b50))
                break;
        }
        if (end == stop)
            return false;
    }
    uint64_t n = u16(d + end + 10), at = u32(d + end + 16);
    if (end >= 20 && u32(d + end - 20) == 0x07064b50) { // the 64-bit one, by the locator before it
        uint64_t e = u64(d + end - 20 + 8);
        if (e <= size && size - e >= 56 && u32(d + e) == 0x06064b50) {
            n = u64(d + e + 32);
            at = u64(d + e + 48);
        }
    }
    if (n > MAX_FILES || at > size)
        return false;
    z->files = rt_alloc((size_t)(n ? n : 1) * sizeof(z->files[0]));
    if (!z->files)
        return false;
    const uint8_t *p = d + at, *stop_at = d + size;
    for (uint64_t i = 0; i < n && stop_at - p >= 46 && u32(p) == 0x02014b50; i++) {
        size_t name = u16(p + 28), extra = u16(p + 30), comment = u16(p + 32);
        if ((size_t)(stop_at - p) < 46 + name + extra + comment)
            break;
        ZipFile f = { (const char *)p + 46, name, (int)u16(p + 10), u32(p + 20), u32(p + 24), u32(p + 42) };
        if (u16(p + 8) & 1)
            f.method = -1; // (encrypted)
        const uint8_t *x = p + 46 + name, *xe = x + extra;
        while (xe - x >= 4) { // what didn't fit in 32 bits, in this order
            size_t len = u16(x + 2);
            const uint8_t *v = x + 4, *ve = v + RT_MIN(len, (size_t)(xe - v));
            if (u16(x) == 1) {
                uint64_t *field[3] = { &f.size, &f.packed, &f.at };
                for (int k = 0; k < 3; k++)
                    if (*field[k] == 0xffffffff && ve - v >= 8) {
                        *field[k] = u64(v);
                        v += 8;
                    }
            }
            x = ve;
        }
        while (f.name_len && (*f.name == '/' || *f.name == '\\'))
            f.name++, f.name_len--;
        z->files[z->nfiles] = f;
        if (!names_set(&z->names, f.name, f.name_len, (uint32_t)z->nfiles))
            return false;
        z->nfiles++;
        p += 46 + name + extra + comment;
    }
    return z->nfiles > 0;
}

void zip_close(Zip *z)
{
    rt_free(z->files);
    names_free(&z->names);
    memset(z, 0, sizeof(*z));
}

int zip_find(const Zip *z, const char *name, size_t n)
{
    while (n && *name == '/')
        name++, n--;
    uint32_t i = names_find(&z->names, name, n);
    return i == NAME_NONE ? -1 : (int)i;
}

uint8_t *zip_read(const Zip *z, int file, size_t max, size_t *size)
{
    *size = 0;
    if (file < 0 || (size_t)file >= z->nfiles)
        return NULL;
    const ZipFile *f = &z->files[file];
    if (f->at > z->size || z->size - f->at < 30 || u32(z->d + f->at) != 0x04034b50 || f->size > max)
        return NULL;
    uint64_t at = f->at + 30 + u16(z->d + f->at + 26) + u16(z->d + f->at + 28);
    if (at > z->size || f->packed > z->size - at)
        return NULL;
    uint8_t *out = NULL;
    if (f->method == 0) {
        out = rt_alloc((size_t)f->packed + 1);
        if (out)
            memcpy(out, z->d + at, *size = (size_t)f->packed);
    } else if (f->method == 8) {
        size_t cap = 0;
        // (no larger than it says: a small zip that swells without end stops there)
        if (!inflate_data(z->d + at, (size_t)f->packed, false, &out, &cap, size, (size_t)f->size + 64)) {
            rt_free(out);
            *size = 0;
            return NULL;
        }
    }
    return out;
}
