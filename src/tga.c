// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tga.c - Truevision TGA, from its File Format Specification (version 2.0, technical manual 2.2): the 18-byte
// header, the image ID, the colour map (15, 16, 24 or 32-bit entries, from a first entry index), and the image
// types 1 (colour-mapped), 2 (true-colour), 3 (black and white: grey) and their run-length forms 9, 10 and 11
// (packets of up to 128 pixels, a run or raw, that may cross rows); 8 and 16-bit indices, 15, 16, 24 and 32-bit
// pixels (5 bits a component and an attribute bit at 15 and 16; blue, green, red, attribute at 24 and 32), 8 and
// 16-bit grey (the second byte an attribute); the descriptor's origin bits (4 right to left, 5 top to bottom).
// Alpha: the extension area's Attributes Type (version 2.0's footer points at it) says what the attribute bits
// are: 3 alpha, 4 premultiplied alpha, 0-2 not alpha; without one, the descriptor's attribute bits count, but bits
// that are zero everywhere (writers that leave them so) are taken as opaque.
#include "tga.h"

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// Version 2.0's footer: the extension area's offset (0 if none), or -1 if the file has no footer
static int64_t footer(const uint8_t *data, size_t size)
{
    if (size < 18 + 26 || memcmp(data + size - 18, "TRUEVISION-XFILE.", 18))
        return -1;
    return le32(data + size - 26);
}

bool tga_is(const uint8_t *data, size_t size)
{
    if (size < 18)
        return false;
    int cmap = data[1], type = data[2], depth = data[16], desc = data[17];
    int base = type & ~8;
    if (cmap > 1 || (type != 1 && type != 2 && type != 3 && type != 9 && type != 10 && type != 11))
        return false;
    if (!le16(data + 12) || !le16(data + 14) || (desc & 0xc0))
        return false;
    if (base == 1 && (cmap != 1 || (depth != 8 && depth != 16)))
        return false;
    if (base == 2 && depth != 15 && depth != 16 && depth != 24 && depth != 32)
        return false;
    if (base == 3 && depth != 8 && depth != 16)
        return false;
    int esize = data[7];
    if (cmap && esize != 15 && esize != 16 && esize != 24 && esize != 32)
        return false;
    return true;
}

// A 15/16, 24 or 32-bit colour as RGBA (the attribute as alpha, 0 or 255 at 16 bits)
static void colour(const uint8_t *p, int bits, uint8_t out[4])
{
    if (bits <= 16) {
        uint16_t v = le16(p);
        int r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
        out[0] = (uint8_t)(r << 3 | r >> 2), out[1] = (uint8_t)(g << 3 | g >> 2), out[2] = (uint8_t)(b << 3 | b >> 2);
        out[3] = v & 0x8000 ? 255 : 0;
    } else {
        out[0] = p[2], out[1] = p[1], out[2] = p[0];
        out[3] = bits == 32 ? p[3] : 255;
    }
}

typedef struct Source {
    const uint8_t *data;
    size_t size, pos;
    int base, depth, esize;
    uint32_t first, count;
    const uint8_t (*map)[4];
} Source;

// The next stored pixel as RGBA; false at the end of the data
static bool fetch(Source *s, uint8_t out[4])
{
    int pbytes = (s->depth + 7) / 8;
    if (s->pos + (size_t)pbytes > s->size)
        return false;
    const uint8_t *p = s->data + s->pos;
    s->pos += (size_t)pbytes;
    if (s->base == 1) {
        uint32_t idx = s->depth == 16 ? le16(p) : p[0];
        if (idx >= s->first && idx - s->first < s->count)
            memcpy(out, s->map[idx - s->first], 4);
        else
            out[0] = out[1] = out[2] = 0, out[3] = 255;
    } else if (s->base == 2) {
        colour(p, s->depth, out);
    } else {
        out[0] = out[1] = out[2] = p[0];
        out[3] = s->depth == 16 ? p[1] : 255;
    }
    return true;
}

bool tga_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!tga_is(data, size)) {
        rt_strcpy(err, errcap, "not a TGA picture");
        return false;
    }
    int idlen = data[0], cmap = data[1], type = data[2], base = type & ~8, depth = data[16], desc = data[17];
    bool rle = type & 8;
    uint32_t first = le16(data + 3), count = le16(data + 5), esize = data[7];
    uint32_t w = le16(data + 12), h = le16(data + 14);
    size_t pos = 18 + (size_t)idlen;
    uint8_t (*map)[4] = NULL;
    uint32_t ebytes = (esize + 7) / 8;
    if (cmap) {
        if (pos + (size_t)count * ebytes > size) {
            rt_strcpy(err, errcap, "its colour map is cut short");
            return false;
        }
        if (base == 1) {
            if (!(map = rt_alloc((size_t)(count ? count : 1) * 4))) {
                rt_strcpy(err, errcap, "out of memory");
                return false;
            }
            for (uint32_t i = 0; i < count; i++)
                colour(data + pos + (size_t)i * ebytes, (int)esize, map[i]);
        }
        pos += (size_t)count * ebytes;
    }
    if (!raster_alloc(out, w, h, 8)) {
        rt_free(map);
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    Source s = { data, size, pos, base, depth, (int)esize, first, count, (const uint8_t (*)[4])map };
    uint8_t *o = out->pixels;
    size_t n = (size_t)w * h, i = 0;
    bool right_to_left = desc & 0x10, top_down = desc & 0x20;
    uint8_t px[4];
#define PLACE()                                                                                                        \
    do {                                                                                                               \
        size_t r_ = i / w, c_ = i % w;                                                                                 \
        size_t y_ = top_down ? r_ : h - 1 - r_, x_ = right_to_left ? w - 1 - c_ : c_;                                  \
        memcpy(o + (y_ * w + x_) * 4, px, 4);                                                                          \
        i++;                                                                                                           \
    } while (0)
    while (i < n) {
        size_t k = n - i;
        if (rle) {
            if (s.pos >= size)
                break;
            uint8_t hd = data[s.pos++];
            k = (size_t)(hd & 127) + 1;
            if (hd & 0x80) { // a run: one pixel, repeated
                if (!fetch(&s, px))
                    break;
                for (size_t j = 0; j < k && i < n; j++)
                    PLACE();
                continue;
            }
        }
        size_t j = 0;
        for (; j < k && i < n && fetch(&s, px); j++)
            PLACE();
        if (j < k && i < n)
            break;
    }
#undef PLACE
    rt_free(map);
    out->damaged = i < n;
    // what the attribute bits are
    int64_t ext = footer(data, size);
    int attr = -1; // the extension area's Attributes Type, if there is one
    if (ext > 0 && (uint64_t)ext + 495 <= size && le16(data + ext) >= 495)
        attr = data[ext + 494];
    bool has_bits = (base == 1 && (esize == 16 || esize == 32)) || (base == 2 && (depth == 16 || depth == 32))
                 || (base == 3 && depth == 16);
    int abits = desc & 15;
    bool alpha = attr >= 0 ? attr == 3 || attr == 4 : has_bits && abits > 0;
    if (alpha && attr < 0) { // (a 1.0 file with every attribute zero: opaque)
        bool any = false;
        for (size_t k = 0; k < (size_t)w * h && !any; k++)
            any = o[4 * k + 3] != 0;
        alpha = any;
    }
    if (!alpha) {
        for (size_t k = 0; k < (size_t)w * h; k++)
            o[4 * k + 3] = 255;
    } else if (attr == 4) { // premultiplied
        for (size_t k = 0; k < (size_t)w * h; k++) {
            uint8_t *q = o + 4 * k;
            uint32_t a = q[3];
            if (a && a < 255)
                for (int c = 0; c < 3; c++) {
                    uint32_t v = (q[c] * 255u + a / 2) / a;
                    q[c] = (uint8_t)(v > 255 ? 255 : v);
                }
        }
    }
    out->alpha = alpha;
    static const char *const kinds[] = { "", "colour-mapped", "true-colour", "grey" };
    rt_snprintf(out->what, sizeof(out->what), "TGA (%s%s, %d-bit%s)", kinds[base], rle ? ", RLE" : "", depth,
                alpha ? attr == 4 ? ", premultiplied alpha" : ", alpha" : "");
    return true;
}
