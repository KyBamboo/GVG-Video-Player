// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// exr.c - OpenEXR pictures, from OpenEXR's File Layout (2.0) and Technical Introduction: the magic number and version
// field, the header's attributes (channels, compression, dataWindow, displayWindow, lineOrder, tiles,
// chromaticities; in a multi-part file the first part's), the offset table, and scan line blocks or tiles (the
// first resolution level) of HALF, FLOAT and UINT samples, channels in alphabetical order, subsampled channels on
// the rows their sampling gives. Only uncompressed files (NO_COMPRESSION, what SMPTE ST 2065-4's ACES files are):
// the layout document leaves its compression methods to the library's source code, so they aren't published.
// Channels: R, G, B, A (those of no layer, else the first layer's), or Y alone (grey), or Y, RY and BY (luminance and
// chroma: R = Y (RY + 1), B = Y (BY + 1), G from Y with the primaries' weights; chroma from its nearest sample).
// The display window is shown, the data window placed in it (transparent black where there's no data), in high
// dynamic range through PQ, the chromaticities taken to BT.709's.
#include "exr.h"

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p)
{
    return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

static float lef32(const uint8_t *p)
{
    uint32_t u = le32(p);
    float f;
    memcpy(&f, &u, 4);
    return f == f ? f : 0.0f;
}

static float from_half(uint16_t h)
{
    int s = h >> 15, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0)
        v = (float)rt_ldexp(m, -24);
    else if (e == 31)
        v = m ? 0.0f : 131008.0f; // (infinity: above any display; NaN: nothing)
    else
        v = (float)rt_ldexp(m + 1024, e - 25);
    return s ? -v : v;
}

bool exr_is(const uint8_t *data, size_t size)
{
    return size >= 8 && data[0] == 0x76 && data[1] == 0x2f && data[2] == 0x31 && data[3] == 0x01;
}

typedef struct Channel {
    char name[64];
    int type; // 0 UINT, 1 HALF, 2 FLOAT
    int xs, ys;
} Channel;

typedef struct Header {
    Channel ch[64];
    int nch;
    int compression;
    int32_t dw[4], vw[4]; // data and display windows: x min, y min, x max, y max
    uint32_t tile_w, tile_h;
    bool tiled, has_dw, has_vw;
    double prim[8];
    bool deep;
} Header;

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// One header (attributes to a null byte) from *pos; false if it's broken
static bool header(const uint8_t *d, size_t size, size_t *pos, Header *h)
{
    size_t p = *pos;
    for (;;) {
        if (p >= size)
            return false;
        if (!d[p]) { // the end of the header
            *pos = p + 1;
            return true;
        }
        const char *name = (const char *)d + p;
        while (p < size && d[p])
            p++;
        p++;
        const char *type = (const char *)d + p;
        while (p < size && d[p])
            p++;
        p++;
        if (p + 4 > size)
            return false;
        uint32_t n = le32(d + p);
        p += 4;
        if (n > size - p)
            return false;
        const uint8_t *v = d + p;
        if (same(name, "channels") && same(type, "chlist")) {
            size_t q = 0;
            while (q < n && v[q] && h->nch < 64) {
                Channel *c = &h->ch[h->nch];
                size_t k = 0;
                while (q < n && v[q]) {
                    if (k + 1 < sizeof(c->name))
                        c->name[k++] = (char)v[q];
                    q++;
                }
                c->name[k] = 0;
                q++;
                if (q + 16 > n)
                    return false;
                c->type = (int)le32(v + q), c->xs = (int)le32(v + q + 8), c->ys = (int)le32(v + q + 12);
                if (c->type < 0 || c->type > 2 || c->xs < 1 || c->ys < 1)
                    return false;
                q += 16;
                h->nch++;
            }
        } else if (same(name, "compression") && n >= 1) {
            h->compression = v[0];
        } else if (same(name, "dataWindow") && n >= 16) {
            for (int k = 0; k < 4; k++)
                h->dw[k] = (int32_t)le32(v + 4 * k);
            h->has_dw = true;
        } else if (same(name, "displayWindow") && n >= 16) {
            for (int k = 0; k < 4; k++)
                h->vw[k] = (int32_t)le32(v + 4 * k);
            h->has_vw = true;
        } else if (same(name, "tiles") && n >= 9) {
            h->tile_w = le32(v), h->tile_h = le32(v + 4);
        } else if (same(name, "chromaticities") && n >= 32) {
            for (int k = 0; k < 8; k++)
                h->prim[k] = lef32(v + 4 * k);
        } else if (same(name, "type") && n >= 4) {
            uint32_t len = le32(v);
            if (len <= n - 4 && len >= 4 && !memcmp(v + 4, "deep", 4))
                h->deep = true;
            if (len <= n - 4 && len == 10 && !memcmp(v + 4, "tiledimage", 10))
                h->tiled = true;
        }
        p += n;
    }
}

static const char *const comp_names[] = { "none", "RLE", "ZIPS", "ZIP", "PIZ", "PXR24", "B44", "B44A", "DWAA", "DWAB",
                                          "HTJ2K256", "HTJ2K32" };

bool exr_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!exr_is(data, size)) {
        rt_strcpy(err, errcap, "not an OpenEXR picture");
        return false;
    }
    uint32_t version = le32(data + 4);
    bool multipart = version & 0x1000;
    Header *h = rt_alloc(sizeof(Header));
    if (!h) {
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    memset(h, 0, sizeof(*h));
    static const double bt709[8] = { 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290 };
    memcpy(h->prim, bt709, sizeof(bt709));
    h->tiled = (version & 0x200) != 0;
    h->deep = (version & 0x800) && !multipart;
    size_t pos = 8;
    bool ok = header(data, size, &pos, h);
    int parts = 1;
    if (ok && multipart) { // the other parts' headers, to the empty one
        Header *other = rt_alloc(sizeof(Header));
        while (ok && other && pos < size && data[pos]) {
            memset(other, 0, sizeof(*other));
            ok = header(data, size, &pos, other);
            parts++;
        }
        rt_free(other);
        pos++; // (the empty header)
    }
    if (!ok || !h->has_dw || !h->nch) {
        rt_free(h);
        rt_strcpy(err, errcap, "its header is broken");
        return false;
    }
    if (h->deep) {
        rt_free(h);
        rt_strcpy(err, errcap, "it holds deep data (samples at several depths), not a picture");
        return false;
    }
    if (h->compression != 0) {
        rt_snprintf(err, errcap, "its compression (%s) is described only in OpenEXR's source code, not published",
                    h->compression >= 0 && h->compression < (int)ARRAY_COUNT(comp_names) ? comp_names[h->compression]
                                                                                         : "unknown");
        rt_free(h);
        return false;
    }
    if (!h->has_vw)
        memcpy(h->vw, h->dw, sizeof(h->vw));
    int64_t dw_w = (int64_t)h->dw[2] - h->dw[0] + 1, dw_h = (int64_t)h->dw[3] - h->dw[1] + 1;
    int64_t vw_w = (int64_t)h->vw[2] - h->vw[0] + 1, vw_h = (int64_t)h->vw[3] - h->vw[1] + 1;
    if (dw_w < 1 || dw_h < 1 || vw_w < 1 || vw_h < 1 || dw_w > 65535 || dw_h > 65535 || vw_w > 65535 || vw_h > 65535
        || !raster_fits((uint32_t)dw_w, (uint32_t)dw_h) || (h->tiled && (!h->tile_w || !h->tile_h))) {
        rt_free(h);
        rt_strcpy(err, errcap, "its windows or tiles are out of range");
        return false;
    }
    // the channels shown: R, G, B, A (of no layer, else the first layer's), or Y (with RY and BY)
    int ir = -1, ig = -1, ib = -1, ia = -1, iy = -1, iry = -1, iby = -1;
    char layer[64] = "";
    bool plain = false;
    for (int k = 0; k < h->nch; k++) {
        const char *n = h->ch[k].name;
        bool has_dot = false;
        for (const char *q = n; *q; q++)
            has_dot |= *q == '.';
        if (!has_dot && (same(n, "R") || same(n, "G") || same(n, "B") || same(n, "Y")))
            plain = true;
    }
    for (int k = 0; k < h->nch; k++) {
        const char *n = h->ch[k].name, *base = n;
        for (const char *q = n; *q; q++)
            if (*q == '.')
                base = q + 1;
        if (plain ? base != n : 0)
            continue;
        if (!plain) { // the first layer that has colour channels
            size_t len = (size_t)(base - n);
            if (!layer[0] && len && len < sizeof(layer) && (same(base, "R") || same(base, "G") || same(base, "B")
                                                            || same(base, "Y"))) {
                memcpy(layer, n, len);
                layer[len] = 0;
            }
            if (!layer[0] || rt_strlen(layer) != (size_t)(base - n) || memcmp(n, layer, (size_t)(base - n)))
                continue;
        }
        if (same(base, "R")) ir = k;
        else if (same(base, "G")) ig = k;
        else if (same(base, "B")) ib = k;
        else if (same(base, "A")) ia = k;
        else if (same(base, "Y")) iy = k;
        else if (same(base, "RY")) iry = k;
        else if (same(base, "BY")) iby = k;
    }
    bool lumchroma = iy >= 0 && iry >= 0 && iby >= 0 && ir < 0;
    if (ir < 0 && ig < 0 && ib < 0 && iy < 0) {
        rt_free(h);
        rt_strcpy(err, errcap, "it has no colour channels (R, G, B or Y)");
        return false;
    }
    if (!raster_alloc(out, (uint32_t)vw_w, (uint32_t)vw_h, 16)) {
        rt_free(h);
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    float *lin = rt_alloc((size_t)dw_w * dw_h * 4 * sizeof(float)); // the data window: R, G, B, A (or Y, RY, BY, A)
    if (!lin) {
        raster_free(out);
        rt_free(h);
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    for (size_t i = 0; i < (size_t)dw_w * dw_h; i++)
        lin[4 * i] = lin[4 * i + 1] = lin[4 * i + 2] = 0, lin[4 * i + 3] = 1;
    // the offset table: to where the first chunk starts (its offsets are all past it)
    size_t table = pos, entries = 0, first = size;
    for (size_t p = table; p + 8 <= size && p < first; p += 8, entries++) {
        uint64_t o = le64(data + p);
        if (o >= size || o < table)
            break;
        if (o < first)
            first = (size_t)o;
    }
    int sample_bytes[64];
    for (int k = 0; k < h->nch; k++)
        sample_bytes[k] = h->ch[k].type == 1 ? 2 : 4;
    bool damaged = false;
    uint32_t rows_done = 0;
    for (size_t e = 0; e < entries; e++) {
        size_t p = (size_t)le64(data + table + 8 * e);
        if (multipart) {
            if (p + 4 > size || le32(data + p) != 0)
                continue; // (another part's chunk)
            p += 4;
        }
        int64_t x0 = h->dw[0], y0, cw = dw_w, chh;
        if (h->tiled) {
            if (p + 20 > size)
                continue;
            int32_t tx = (int32_t)le32(data + p), ty = (int32_t)le32(data + p + 4);
            if (le32(data + p + 8) || le32(data + p + 12))
                continue; // (another resolution level)
            p += 16;
            x0 = h->dw[0] + (int64_t)tx * h->tile_w, y0 = h->dw[1] + (int64_t)ty * h->tile_h;
            cw = RT_MIN((int64_t)h->tile_w, h->dw[2] - x0 + 1), chh = RT_MIN((int64_t)h->tile_h, h->dw[3] - y0 + 1);
        } else {
            if (p + 8 > size)
                continue;
            y0 = (int32_t)le32(data + p);
            p += 4;
            chh = 1;
        }
        if (cw < 1 || chh < 1 || y0 < h->dw[1] || x0 < h->dw[0])
            continue;
        uint32_t len = le32(data + p);
        p += 4;
        if (len > size - p) {
            damaged = true;
            continue;
        }
        const uint8_t *q = data + p, *qe = q + len;
        for (int64_t y = y0; y < y0 + chh; y++)
            for (int k = 0; k < h->nch; k++) { // (alphabetical, as stored)
                const Channel *c = &h->ch[k];
                if (y % c->ys)
                    continue;
                int64_t n = 0;
                for (int64_t x = x0; x < x0 + cw; x++)
                    n += (x % c->xs) == 0;
                if (q + n * sample_bytes[k] > qe) {
                    damaged = true;
                    goto chunk_done;
                }
                int slot = k == ir || k == iy ? 0 : k == ig || k == iry ? 1 : k == ib || k == iby ? 2 : k == ia ? 3 : -1;
                if (lumchroma && k == iry)
                    slot = 1;
                for (int64_t x = x0; x < x0 + cw; x++) {
                    if (x % c->xs)
                        continue;
                    float v = c->type == 1 ? from_half((uint16_t)(q[0] | q[1] << 8))
                            : c->type == 2 ? lef32(q) : (float)le32(q);
                    q += sample_bytes[k];
                    if (slot < 0)
                        continue;
                    // a subsampled sample stands for the pixels of its cell (nearest)
                    for (int64_t yy = y; yy < y + c->ys && yy <= h->dw[3]; yy++)
                        for (int64_t xx = x; xx < x + c->xs && xx <= h->dw[2]; xx++)
                            lin[(((size_t)(yy - h->dw[1])) * (size_t)dw_w + (size_t)(xx - h->dw[0])) * 4 + slot] = v;
                }
            }
        rows_done++;
    chunk_done:;
    }
    // to BT.709, then PQ, in the display window
    double m[3][3], wl[3];
    if (!raster_to_709(h->prim, false, m))
        raster_to_709(bt709, false, m);
    raster_luma_weights(h->prim, wl);
    uint16_t *o = out->pixels;
    for (int64_t y = h->dw[1]; y <= h->dw[3]; y++) {
        if (y < h->vw[1] || y > h->vw[3])
            continue;
        for (int64_t x = h->dw[0]; x <= h->dw[2]; x++) {
            if (x < h->vw[0] || x > h->vw[2])
                continue;
            const float *s = lin + ((size_t)(y - h->dw[1]) * (size_t)dw_w + (size_t)(x - h->dw[0])) * 4;
            double rgb[3];
            if (lumchroma) {
                double Y = s[0], R = Y * (s[1] + 1), B = Y * (s[2] + 1);
                rgb[0] = R, rgb[2] = B, rgb[1] = wl[1] > 0 ? (Y - R * wl[0] - B * wl[2]) / wl[1] : Y;
            } else if (iy >= 0 && ir < 0 && ig < 0 && ib < 0) {
                rgb[0] = rgb[1] = rgb[2] = s[0];
            } else {
                rgb[0] = s[0], rgb[1] = s[1], rgb[2] = s[2];
            }
            uint16_t *d = o + ((size_t)(y - h->vw[1]) * (size_t)vw_w + (size_t)(x - h->vw[0])) * 4;
            for (int c = 0; c < 3; c++)
                d[c] = raster_pq((float)(m[c][0] * rgb[0] + m[c][1] * rgb[1] + m[c][2] * rgb[2]));
            float a = ia >= 0 ? s[3] : 1;
            d[3] = (uint16_t)(a <= 0 ? 0 : a >= 1 ? 65535 : a * 65535 + 0.5f);
        }
    }
    rt_free(lin);
    raster_set_pq(out);
    out->alpha = ia >= 0;
    out->damaged = damaged || (!h->tiled && rows_done < (uint32_t)dw_h);
    rt_snprintf(out->what, sizeof(out->what), "OpenEXR (%s%s%s%s)", h->tiled ? "tiled" : "scan lines",
                lumchroma ? ", luminance/chroma" : iy >= 0 && ir < 0 ? ", luminance" : "",
                parts > 1 ? ", first of several parts" : "", layer[0] ? ", a layer" : "");
    rt_free(h);
    return true;
}
