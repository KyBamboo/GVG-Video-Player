// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// qoi.c - QOI, from its specification (version 1.0, 2022): a 14-byte header ("qoif", width and height big-endian,
// channels, colour space), then chunks from {0, 0, 0, 255}: QOI_OP_RGB, QOI_OP_RGBA (8-bit tags, checked first),
// QOI_OP_INDEX into the 64 pixels last seen (hashed r * 3 + g * 5 + b * 7 + a * 11), QOI_OP_DIFF (-2..1 each),
// QOI_OP_LUMA (green -32..31, red and blue -8..7 from it), QOI_OP_RUN (1..62), all with wraparound; the end marker
// is seven 0x00 bytes and 0x01. Colour space 1 means every channel linear.
#include "qoi.h"

bool qoi_is(const uint8_t *data, size_t size)
{
    return size >= 14 && !memcmp(data, "qoif", 4);
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool qoi_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!qoi_is(data, size)) {
        rt_strcpy(err, errcap, "not a QOI picture");
        return false;
    }
    uint32_t w = be32(data + 4), h = be32(data + 8);
    int channels = data[12], space = data[13];
    if (!raster_alloc(out, w, h, 8)) {
        rt_strcpy(err, errcap, w && h ? "too big" : "no size");
        return false;
    }
    out->alpha = channels == 4; // (purely informative, the specification says: the chunks may still set alpha)
    if (space == 1)
        out->colour.gamma = 1.0; // linear (gAMA's encoding exponent)
    uint8_t seen[64][4];
    memset(seen, 0, sizeof(seen));
    uint8_t px[4] = { 0, 0, 0, 255 };
    const uint8_t *p = data + 14, *end = data + size;
    uint8_t *o = out->pixels;
    size_t n = (size_t)w * h, i = 0;
    while (i < n) {
        if (p >= end)
            break;
        uint8_t b = *p++;
        int run = 1;
        if (b == 0xfe) { // QOI_OP_RGB
            if (end - p < 3)
                break;
            px[0] = p[0], px[1] = p[1], px[2] = p[2];
            p += 3;
        } else if (b == 0xff) { // QOI_OP_RGBA
            if (end - p < 4)
                break;
            memcpy(px, p, 4);
            p += 4;
        } else if ((b >> 6) == 0) { // QOI_OP_INDEX
            memcpy(px, seen[b & 63], 4);
        } else if ((b >> 6) == 1) { // QOI_OP_DIFF
            px[0] = (uint8_t)(px[0] + ((b >> 4) & 3) - 2);
            px[1] = (uint8_t)(px[1] + ((b >> 2) & 3) - 2);
            px[2] = (uint8_t)(px[2] + (b & 3) - 2);
        } else if ((b >> 6) == 2) { // QOI_OP_LUMA
            if (p >= end)
                break;
            int dg = (b & 63) - 32, rb = *p++;
            px[0] = (uint8_t)(px[0] + dg + ((rb >> 4) - 8));
            px[1] = (uint8_t)(px[1] + dg);
            px[2] = (uint8_t)(px[2] + dg + ((rb & 15) - 8));
        } else { // QOI_OP_RUN
            run = (b & 63) + 1;
        }
        memcpy(seen[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64], px, 4);
        for (; run > 0 && i < n; run--, i++)
            memcpy(o + 4 * i, px, 4);
    }
    if (i < n)
        out->damaged = true;
    if (px[3] != 255 || channels == 4) // (alpha if it says so, or if any pixel has it; checked cheaply at the end)
        out->alpha = true;
    rt_snprintf(out->what, sizeof(out->what), "QOI (%s%s)", channels == 4 ? "RGBA" : "RGB", space == 1 ? ", linear" : "");
    return true;
}
