// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// bmp.c - BMP, ICO and CUR decoding. See bmp.h.
//
// A BMP file: "BM", the file's size, 4 reserved bytes, bfOffBits (where the pixels start), then the DIB: a header
// whose first field is its size, a colour table, the pixels. BITMAPCOREHEADER (12 bytes: 16-bit width and height,
// planes, bits per pixel; RGBTRIPLE colours) or BITMAPINFOHEADER (40: signed width and height (negative: rows top
// down), planes, bits per pixel, compression, the image's size, resolution, colours used, colours important), which
// V2 (52) and V3 (56) extend with the red, green, blue (and alpha) masks, V4 (108) with a colour space (its type,
// the primaries' CIEXYZ endpoints in 2.30 fixed point, and gammas in 16.16) and V5 (124) with an intent and an
// embedded or linked profile (its offset from the header's start, and size). OS/2's 64-byte header is
// BITMAPINFOHEADER's first 40 bytes and more of its own (its compression 3 is Huffman, 4 RLE24: refused).
// The colour table: biClrUsed entries (0: all 2^bpp), RGBQUADs (blue, green, red, 0). With BI_BITFIELDS (3) or
// BI_ALPHABITFIELDS (6) and the 40-byte header, the masks come between the header and the colour table.
// Pixels: rows bottom-up (unless the height is negative), each padded to 4 bytes; 1-8 bits index the colour table
// (an index past it is opaque black), 16 bits are 5-5-5 (or the masks'), 24 bits blue, green, red, 32 bits
// blue, green, red and one more (or the masks'). A channel of n bits becomes 8 as round(v * 255 / (2^n - 1)). For 32
// bits without masks the fourth byte is alpha if any pixel's isn't 0, else unused (as browsers do: our choice).
// BI_RLE8 (1) and BI_RLE4 (2): pairs of a count and a value: a run of that many pixels of the value (RLE4: its two
// nibbles in turn); a count 0 is an escape: 0 the end of a line, 1 the end of the bitmap, 2 a delta (right, up), 3+ an
// absolute run of that many pixels, padded to a 16-bit boundary. Pixels the runs never set are transparent (our
// choice, as browsers'). BI_JPEG (4) and BI_PNG (5) hold a JPEG or PNG picture.
//
// ICO and CUR: a 6-byte directory head (0, type 1 icon or 2 cursor, the count), 16-byte entries (width, height (0:
// 256), colours, 0, planes or the hotspot, bits or the hotspot, the size and offset of the image). An image is a PNG
// file or a DIB with a 40-byte header whose height is twice the picture's: the picture, then a 1-bit AND mask
// (set: transparent) of the same size, used unless the picture is 32-bit with alpha of its own.
#include "bmp.h"
#include "png.h"
#include "jpeg.h"

#define MAX_PIXELS (1u << 27)

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

bool bmp_is(const uint8_t *data, size_t size)
{
    return size >= 18 && data[0] == 'B' && data[1] == 'M';
}

bool ico_is(const uint8_t *data, size_t size)
{
    if (size < 22 || le16(data) || (le16(data + 2) != 1 && le16(data + 2) != 2) || !le16(data + 4))
        return false;
    uint32_t len = le32(data + 14), off = le32(data + 18);
    return off >= 6 + 16 * le16(data + 4) && off < size && len >= 12;
}

void bmp_free(BmpImage *im)
{
    rt_free(im->pixels);
    memset(im, 0, sizeof(*im));
}

static bool fail(char *err, size_t errcap, const char *why)
{
    rt_strcpy(err, errcap, why);
    return false;
}

typedef struct Field {
    uint32_t mask;
    int shift;
    uint64_t max; // 2^bits - 1, 0 for no mask
} Field;

static Field field(uint32_t mask)
{
    Field f = { mask, 0, 0 };
    if (!mask)
        return f;
    while (!(mask >> f.shift & 1))
        f.shift++;
    int bits = 0;
    while (f.shift + bits < 32 && mask >> (f.shift + bits) & 1)
        bits++;
    f.max = ((uint64_t)1 << bits) - 1;
    return f;
}

static uint8_t field_get(const Field *f, uint32_t v)
{
    if (!f->max)
        return 0;
    uint64_t x = (uint64_t)((v & f->mask) >> f->shift) & f->max;
    return (uint8_t)((x * 255 + f->max / 2) / f->max);
}

static inline unsigned px_index(const uint8_t *row, uint32_t x, int bpp)
{
    switch (bpp) {
    case 1: return row[x >> 3] >> (7 - (x & 7)) & 1;
    case 2: return row[x >> 2] >> (6 - 2 * (x & 3)) & 3;
    case 4: return row[x >> 1] >> (4 - 4 * (x & 1)) & 15;
    default: return row[x];
    }
}

// FXPT2DOT30 XYZ endpoints to chromaticities (the white: their sum)
static void endpoints(const uint8_t *e, ColourInfo *ci)
{
    double xyz[3][3], w[3] = { 0, 0, 0 };
    for (int c = 0; c < 3; c++)
        for (int k = 0; k < 3; k++) {
            xyz[c][k] = (double)le32(e + 12 * c + 4 * k) / (double)(1u << 30);
            w[k] += xyz[c][k];
        }
    double *dst[3] = { ci->red, ci->green, ci->blue };
    for (int c = 0; c < 3; c++) {
        double s = xyz[c][0] + xyz[c][1] + xyz[c][2];
        if (s <= 0)
            return;
        dst[c][0] = xyz[c][0] / s, dst[c][1] = xyz[c][1] / s;
    }
    double s = w[0] + w[1] + w[2];
    ci->white[0] = w[0] / s, ci->white[1] = w[1] / s;
    ci->chrm = true;
}

// A DIB: its header at d (n bytes to the buffer's end), its pixels at bits (NULL: after its colour table), up to end.
// icon: an icon's image (its height doubled, then the AND mask).
static bool dib_decode(const uint8_t *d, size_t n, const uint8_t *bits, const uint8_t *end, bool icon, BmpImage *out,
                       char *err, size_t errcap)
{
    if (n < 16)
        return fail(err, errcap, "a header cut short");
    uint32_t hs = le32(d);
    // (OS/2's header may be cut anywhere from 16 to 64 bytes; one longer than V5's is V5 and more)
    bool core = hs == 12, os2 = hs >= 16 && hs <= 64 && hs != 40 && hs != 52 && hs != 56;
    if (hs < 12 || hs > n || (hs > 64 && hs != 108 && hs < 124) || (hs < 16 && !core))
        return fail(err, errcap, hs > n ? "a header cut short" : "an unknown header");
    int64_t w, h;
    int bpp;
    uint32_t comp = 0, used = 0, size_image = 0;
    if (core) {
        w = le16(d + 4), h = le16(d + 6), bpp = (int)le16(d + 10);
    } else {
        w = (int32_t)le32(d + 4), h = (int32_t)le32(d + 8), bpp = (int)le16(d + 14);
        comp = hs >= 20 ? le32(d + 16) : 0;
        size_image = hs >= 24 ? le32(d + 20) : 0;
        used = hs >= 36 ? le32(d + 32) : 0;
    }
    if (os2 && (comp == 3 || comp == 4))
        return fail(err, errcap, "OS/2's Huffman or RLE24 compression");
    bool top_down = h < 0;
    if (h < 0)
        h = -h;
    if (icon)
        h /= 2;
    if (w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h > MAX_PIXELS)
        return fail(err, errcap, w <= 0 || h <= 0 ? "no width or height" : "too big a picture");
    if (comp > 6 || (comp == 1 && bpp != 8) || (comp == 2 && bpp != 4) || ((comp == 3 || comp == 6) && bpp != 16 && bpp != 32))
        return fail(err, errcap, "an unknown compression for its depth");
    if (comp < 4 || comp == 6) {
        if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
            return fail(err, errcap, "an unknown bit depth");
    }
    out->width = (uint32_t)w, out->height = (uint32_t)h;
    out->bpp = bpp, out->compression = (int)comp;
    // masks
    uint32_t m[4] = { 0, 0, 0, 0 };
    size_t table = hs;
    bool masks = comp == 3 || comp == 6;
    if (masks) {
        int count = comp == 6 ? 4 : 3;
        if (hs >= 52) {
            for (int i = 0; i < 3; i++)
                m[i] = le32(d + 40 + 4 * i);
            if (hs >= 56)
                m[3] = le32(d + 52);
        } else {
            if (n < hs + 4u * (size_t)count)
                return fail(err, errcap, "masks cut short");
            for (int i = 0; i < count; i++)
                m[i] = le32(d + hs + 4 * i);
            table += 4u * (size_t)count;
        }
        if (comp == 3 && hs < 56)
            m[3] = 0;
        if (!m[0] && !m[1] && !m[2])
            return fail(err, errcap, "bitfields without masks");
        for (int i = 0; i < 4; i++) { // "the bits set in each mask must be contiguous"
            uint32_t v = m[i];
            while (v && !(v & 1))
                v >>= 1;
            if (v & (v + 1))
                return fail(err, errcap, "a mask that isn't contiguous");
        }
    } else if (bpp == 16) {
        m[0] = 0x7c00, m[1] = 0x03e0, m[2] = 0x001f;
    } else if (bpp == 32) {
        m[0] = 0xff0000, m[1] = 0xff00, m[2] = 0xff, m[3] = 0xff000000u;
    }
    // the colour table
    uint8_t pal[256][4];
    int pal_n = 0;
    if (bpp <= 8 && comp != 4 && comp != 5) {
        size_t entry = core ? 3 : 4, max = used && used < 256 ? used : (size_t)1 << bpp;
        const uint8_t *t = d + table, *limit = bits && bits > t && bits < end ? bits : end;
        if (used > 256 && !bits)
            max = 256;
        for (size_t i = 0; i < max && t + entry * (i + 1) <= limit; i++) {
            pal[i][0] = t[entry * i + 2], pal[i][1] = t[entry * i + 1], pal[i][2] = t[entry * i], pal[i][3] = 255;
            pal_n = (int)i + 1;
        }
        if (!bits) // (an icon: its pixels follow the table, all of it there or not)
            table += entry * (used && used < 256 ? used : (size_t)1 << bpp);
    } else if (!bits && used) {
        table += 4u * RT_MIN(used, 256u);
    }
    if (!bits)
        bits = d + table;
    if (bits >= end)
        return fail(err, errcap, "no pixel data");
    // V4 and V5: the colour space
    if (hs >= 108) {
        uint32_t cs = le32(d + 56);
        if (cs == 0x73524742u || cs == 0x57696e20u) { // 'sRGB', 'Win '
            out->colour.srgb = true;
        } else if (cs == 0) { // LCS_CALIBRATED_RGB
            endpoints(d + 60, &out->colour);
            for (int c = 0; c < 3; c++)
                out->colour.gamma_rgb[c] = (double)le32(d + 96 + 4 * c) / 65536.0;
            if (!out->colour.gamma_rgb[0] || !out->colour.gamma_rgb[1] || !out->colour.gamma_rgb[2])
                out->colour.gamma_rgb[0] = out->colour.gamma_rgb[1] = out->colour.gamma_rgb[2] = 0;
        } else if (cs == 0x4d424544u && hs >= 124) { // 'MBED': at its offset from the header's start
            uint32_t off = le32(d + 112), len = le32(d + 116);
            if (off <= n && len <= n - off && len >= 132)
                out->colour.icc = d + off, out->colour.icc_size = len;
        } // ('LINK': a file elsewhere: not opened)
    }
    size_t npx = (size_t)w * (size_t)h;
    out->pixels = rt_alloc(npx * 4);
    if (!out->pixels)
        return fail(err, errcap, "out of memory");
    uint8_t *px = out->pixels;
    size_t avail = (size_t)(end - bits);

    if (comp == 4 || comp == 5) { // a JPEG or PNG inside
        size_t len = size_image && size_image <= avail ? size_image : avail;
        char why[96];
        if (comp == 4) {
            JpegImage j;
            if (!jpeg_decode(bits, len, &j, why, sizeof(why)) || j.cmyk)
                return fail(err, errcap, "its JPEG won't decode");
            memcpy(px, j.pixels, RT_MIN(npx, (size_t)j.width * j.height) * 4);
            out->damaged = j.damaged || j.width != (uint32_t)w || j.height != (uint32_t)h;
            jpeg_free(&j);
        } else {
            PngImage p;
            if (!png_decode(bits, len, &p, why, sizeof(why)))
                return fail(err, errcap, "its PNG won't decode");
            size_t m8 = RT_MIN(npx, (size_t)p.width * p.height);
            for (size_t i = 0; i < m8 * 4; i++)
                px[i] = p.depth == 16 ? (uint8_t)((((const uint16_t *)p.pixels)[i] * 255u + 32767) / 65535)
                                      : ((const uint8_t *)p.pixels)[i];
            out->damaged = p.damaged || p.width != (uint32_t)w || p.height != (uint32_t)h;
            png_free(&p);
        }
        return true;
    }

    if (comp == 1 || comp == 2) { // RLE
        const uint8_t *p = bits;
        int64_t x = 0, y = 0;
        bool ended = false;
        while (p + 2 <= end && y < h) {
            unsigned count = p[0], v = p[1];
            p += 2;
            if (count) {
                for (unsigned i = 0; i < count; i++, x++) {
                    unsigned idx = comp == 1 ? v : (i & 1 ? v & 15 : v >> 4);
                    if (x < w) {
                        uint8_t *o = px + 4 * ((size_t)(top_down ? y : h - 1 - y) * (size_t)w + (size_t)x);
                        static const uint8_t black[4] = { 0, 0, 0, 255 };
                        memcpy(o, (int)idx < pal_n ? pal[idx] : black, 4);
                    }
                }
            } else if (v == 0) {
                x = 0, y++;
            } else if (v == 1) {
                ended = true;
                break;
            } else if (v == 2) {
                if (p + 2 > end)
                    break;
                x += p[0], y += p[1];
                p += 2;
            } else {
                size_t bytes = comp == 1 ? v : (v + 1) / 2;
                if (p + bytes > end)
                    bytes = (size_t)(end - p);
                for (unsigned i = 0; i < v; i++, x++) {
                    size_t b = comp == 1 ? i : i / 2;
                    if (b >= bytes)
                        break;
                    unsigned idx = comp == 1 ? p[b] : (i & 1 ? p[b] & 15 : p[b] >> 4);
                    if (x < w) {
                        uint8_t *o = px + 4 * ((size_t)(top_down ? y : h - 1 - y) * (size_t)w + (size_t)x);
                        static const uint8_t black[4] = { 0, 0, 0, 255 };
                        memcpy(o, (int)idx < pal_n ? pal[idx] : black, 4);
                    }
                }
                p += (bytes + 1) & ~(size_t)1; // (padded to 16 bits)
            }
        }
        out->damaged = !ended && y < h;
        out->alpha = true; // (pixels it never set are transparent)
        return true;
    }

    size_t stride = (((size_t)w * (size_t)bpp + 31) / 32) * 4;
    Field f[4] = { field(m[0]), field(m[1]), field(m[2]), field(m[3]) };
    bool any_alpha = false, alpha_used = masks ? m[3] != 0 : bpp == 32;
    for (int64_t r = 0; r < h; r++) {
        if (avail <= stride * (size_t)r) {
            out->damaged = true;
            break;
        }
        const uint8_t *row = bits + stride * (size_t)r;
        size_t left = avail - stride * (size_t)r; // (a row cut short: the pixels whose bits are all there)
        int64_t xmax = left >= stride ? w : (int64_t)RT_MIN((uint64_t)w, (uint64_t)(left * 8 / (size_t)bpp));
        out->damaged |= xmax < w;
        uint8_t *o = px + 4 * (size_t)(top_down ? r : h - 1 - r) * (size_t)w;
        for (int64_t x = 0; x < xmax; x++, o += 4) {
            if (bpp <= 8) {
                unsigned idx = px_index(row, (uint32_t)x, bpp);
                static const uint8_t black[4] = { 0, 0, 0, 255 };
                memcpy(o, (int)idx < pal_n ? pal[idx] : black, 4);
            } else if (bpp == 24) {
                o[0] = row[3 * x + 2], o[1] = row[3 * x + 1], o[2] = row[3 * x], o[3] = 255;
            } else {
                uint32_t v = bpp == 16 ? le16(row + 2 * x) : le32(row + 4 * x);
                o[0] = field_get(&f[0], v), o[1] = field_get(&f[1], v), o[2] = field_get(&f[2], v);
                o[3] = alpha_used ? field_get(&f[3], v) : 255;
                any_alpha |= alpha_used && o[3] != 0;
            }
        }
    }
    if (bpp == 32 && !masks && !any_alpha) // 32 bits with the fourth byte all 0: not alpha
        for (size_t i = 0; i < npx; i++)
            px[4 * i + 3] = 255;
    out->alpha = alpha_used && (masks || any_alpha);
    if (icon) { // the AND mask after the picture: set bits transparent (where the picture has no alpha of its own)
        const uint8_t *mask = bits + stride * (size_t)h;
        size_t mstride = (((size_t)w + 31) / 32) * 4;
        if (!out->alpha && mask >= bits && (size_t)(end - mask) >= mstride * (size_t)h) {
            for (int64_t r = 0; r < h; r++) {
                const uint8_t *row = mask + mstride * (size_t)r;
                uint8_t *o = px + 4 * (size_t)(top_down ? r : h - 1 - r) * (size_t)w;
                for (int64_t x = 0; x < w; x++)
                    if (row[x >> 3] >> (7 - (x & 7)) & 1)
                        memset(o + 4 * x, 0, 4);
            }
            out->alpha = true;
        }
    }
    return true;
}

bool bmp_decode(const uint8_t *data, size_t size, BmpImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!bmp_is(data, size))
        return fail(err, errcap, "not a BMP");
    rt_strcpy(out->what, sizeof(out->what), "BMP");
    uint32_t off = le32(data + 10); // (0: the pixels follow the colour table)
    const uint8_t *end = data + size;
    bool ok = dib_decode(data + 14, size - 14, !off ? NULL : off >= 14 && off <= size ? data + off : end, end, false, out,
                         err, errcap);
    if (!ok)
        bmp_free(out);
    return ok;
}

bool ico_decode(const uint8_t *data, size_t size, BmpImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!ico_is(data, size))
        return fail(err, errcap, "not an icon");
    int count = (int)le16(data + 4), best = -1;
    uint64_t best_area = 0;
    int best_bpp = 0;
    for (int i = 0; i < count && 6 + 16 * (size_t)(i + 1) <= size; i++) {
        const uint8_t *e = data + 6 + 16 * i;
        uint32_t len = le32(e + 8), off = le32(e + 12);
        if (off >= size || len > size - off || len < 12)
            continue;
        const uint8_t *img = data + off;
        uint64_t area;
        int bpp;
        if (png_is(img, len) && len >= 33) { // its IHDR
            uint32_t w = (uint32_t)img[16] << 24 | (uint32_t)img[17] << 16 | (uint32_t)img[18] << 8 | img[19];
            uint32_t h = (uint32_t)img[20] << 24 | (uint32_t)img[21] << 16 | (uint32_t)img[22] << 8 | img[23];
            static const uint8_t ch[7] = { 1, 0, 3, 1, 2, 0, 4 };
            area = (uint64_t)w * h;
            bpp = img[24] * (img[25] <= 6 ? ch[img[25]] : 1);
        } else {
            int32_t w = (int32_t)le32(img + 4), h = (int32_t)le32(img + 8);
            area = w > 0 && h != 0 ? (uint64_t)w * (uint64_t)((h < 0 ? -(int64_t)h : h) / 2) : 0;
            bpp = le32(img) >= 16 ? (int)le16(img + 14) : 0;
        }
        if (area > best_area || (area == best_area && bpp > best_bpp))
            best = i, best_area = area, best_bpp = bpp;
    }
    if (best < 0)
        return fail(err, errcap, "no image in it");
    const uint8_t *e = data + 6 + 16 * best;
    uint32_t len = le32(e + 8), off = le32(e + 12);
    const uint8_t *img = data + off;
    bool ok;
    if (png_is(img, len)) {
        PngImage p;
        ok = png_decode(img, len, &p, err, errcap);
        if (ok) {
            size_t n = (size_t)p.width * p.height;
            out->pixels = rt_alloc(n * 4);
            for (size_t i = 0; out->pixels && i < n * 4; i++)
                out->pixels[i] = p.depth == 16 ? (uint8_t)((((const uint16_t *)p.pixels)[i] * 255u + 32767) / 65535)
                                               : ((const uint8_t *)p.pixels)[i];
            out->width = p.width, out->height = p.height;
            out->bpp = p.bit_depth * 4, out->damaged = p.damaged, out->alpha = true;
            ok = out->pixels != NULL;
            png_free(&p);
        }
    } else {
        ok = dib_decode(img, len, NULL, img + len, true, out, err, errcap);
    }
    rt_strcpy(out->what, sizeof(out->what), le16(data + 2) == 2 ? "CUR" : "ICO");
    out->entries = count;
    out->entry = best;
    if (!ok)
        bmp_free(out);
    return ok;
}
