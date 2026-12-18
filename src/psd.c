// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// psd.c - Photoshop documents (PSD, and PSB, version 2), from Adobe's Photoshop File Formats Specification (November
// 2019): the file header, the colour mode data (indexed colour's table), the image resources (1039 the ICC profile,
// 1047 indexed colour's transparent index, 1057 whether the merged image is real), the layer and mask information
// only as far as its layer count (negative: the first alpha channel is the merged image's transparency; in 16 and
// 32-bit documents in an 'Lr16' or 'Lr32' block), and the image data section: the merged (composite) image, planar,
// raw, PackBits (RLE: a byte count per row and channel, two bytes, four in PSB) or ZIP without prediction (ZIP with
// prediction, whose predictor the specification doesn't give, is refused). Bitmap (1 bit, 1 black), grey, indexed,
// RGB, CMYK (stored with 255 as no ink), Lab, multichannel and duotone (their first channel as grey, as the
// specification suggests for duotone); 8 and 16 bits, and 32-bit floats (linear: shown in HDR through PQ).
#include "psd.h"
#include "inflate.h"

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p)
{
    return (uint64_t)be32(p) << 32 | be32(p + 4);
}

bool psd_is(const uint8_t *data, size_t size)
{
    return size >= 26 && !memcmp(data, "8BPS", 4) && (be16(data + 4) == 1 || be16(data + 4) == 2);
}

static double srgb_enc(double v)
{
    if (v <= 0)
        return 0;
    if (v >= 1)
        return 1;
    return v <= 0.0031308 ? 12.92 * v : 1.055 * rt_pow(v, 1 / 2.4) - 0.055;
}

// CIELab (D50) to sRGB, each 0..1 (as tiff.c's)
static void lab_to_srgb(double L, double a, double b, double out[3])
{
    double fy = (L + 16) / 116, f[3] = { fy + a / 500, fy, fy - b / 200 }, w[3] = { 0.9642, 1.0, 0.8249 }, xyz[3];
    for (int i = 0; i < 3; i++)
        xyz[i] = w[i] * (f[i] > 6.0 / 29 ? f[i] * f[i] * f[i] : 3 * (6.0 / 29) * (6.0 / 29) * (f[i] - 4.0 / 29));
    static const double m[3][3] = { { 3.1338561, -1.6168667, -0.4906146 },
                                    { -0.9787684, 1.9161415, 0.0334540 },
                                    { 0.0719453, -0.2289914, 1.4052427 } }; // D50 XYZ to linear sRGB (Bradford)
    for (int i = 0; i < 3; i++)
        out[i] = srgb_enc(m[i][0] * xyz[0] + m[i][1] * xyz[1] + m[i][2] * xyz[2]);
}

// PackBits: a row of want bytes from src (n bytes); false if it runs short
static bool unpack(const uint8_t *src, size_t n, uint8_t *dst, size_t want)
{
    size_t i = 0, o = 0;
    while (o < want && i < n) {
        int c = (int8_t)src[i++];
        if (c >= 0) {
            size_t k = (size_t)c + 1;
            if (i + k > n || o + k > want)
                return false;
            memcpy(dst + o, src + i, k);
            i += k, o += k;
        } else if (c != -128) {
            size_t k = (size_t)(1 - c);
            if (i >= n || o + k > want)
                return false;
            memset(dst + o, src[i++], k);
            o += k;
        }
    }
    return o == want;
}

static bool layer_key(const uint8_t *k, const char *a)
{
    return !memcmp(k, a, 4);
}

bool psd_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!psd_is(data, size)) {
        rt_strcpy(err, errcap, "not a Photoshop document");
        return false;
    }
    bool psb = be16(data + 4) == 2;
    uint32_t channels = be16(data + 12), h = be32(data + 14), w = be32(data + 18), depth = be16(data + 22),
             mode = be16(data + 24);
    if (!channels || channels > 56 || (depth != 1 && depth != 8 && depth != 16 && depth != 32)
        || (mode != 0 && mode != 1 && mode != 2 && mode != 3 && mode != 4 && mode != 7 && mode != 8 && mode != 9)) {
        rt_strcpy(err, errcap, "its header is out of range");
        return false;
    }
    size_t pos = 26;
    // colour mode data: indexed colour's table (256 reds, greens, blues)
    if (pos + 4 > size)
        goto short_file;
    uint32_t cmlen = be32(data + pos);
    const uint8_t *table = mode == 2 && cmlen >= 768 && pos + 4 + 768 <= size ? data + pos + 4 : NULL;
    pos += 4 + (size_t)cmlen;
    // image resources
    if (pos + 4 > size)
        goto short_file;
    uint32_t rlen = be32(data + pos);
    size_t rp = pos + 4, rend = pos + 4 + (size_t)rlen;
    if (rend > size)
        goto short_file;
    int transparent = -1;
    bool real_merged = true;
    while (rp + 12 <= rend && !memcmp(data + rp, "8BIM", 4)) {
        uint16_t id = be16(data + rp + 4);
        size_t np = rp + 6, nlen = data[np];
        np += (nlen + 2) & ~(size_t)1; // (the Pascal name, its length byte included, padded to an even size)
        if (np + 4 > rend)
            break;
        uint32_t dlen = be32(data + np);
        const uint8_t *d = data + np + 4;
        if (np + 4 + dlen > rend)
            break;
        if (id == 1039 && dlen)
            out->colour.icc = d, out->colour.icc_size = dlen;
        else if (id == 1047 && dlen >= 2)
            transparent = be16(d);
        else if (id == 1057 && dlen >= 5)
            real_merged = d[4] != 0;
        rp = np + 4 + ((dlen + 1) & ~1u);
    }
    pos = rend;
    // layer and mask information: whether the first alpha channel is the merged image's transparency
    int lsize = psb ? 8 : 4;
    if (pos + (size_t)lsize > size)
        goto short_file;
    uint64_t llen = psb ? be64(data + pos) : be32(data + pos);
    size_t lp = pos + (size_t)lsize, lend = lp + (size_t)llen;
    if (llen > size || lend > size)
        goto short_file;
    bool merged_alpha = false;
    if (llen >= (uint64_t)lsize) {
        uint64_t ilen = psb ? be64(data + lp) : be32(data + lp);
        if (ilen >= 2 && lp + (size_t)lsize + 2 <= lend) {
            merged_alpha = (int16_t)be16(data + lp + lsize) < 0;
        } else if (lp + (size_t)lsize + ilen + 4 <= lend) { // 16 and 32-bit: the layers in a tagged block
            size_t tp = lp + (size_t)lsize + (size_t)ilen;
            tp += 4 + be32(data + tp); // (the global layer mask info)
            while (tp + 12 <= lend && (!memcmp(data + tp, "8BIM", 4) || !memcmp(data + tp, "8B64", 4))) {
                const uint8_t *key = data + tp + 4;
                bool long_len = psb && (layer_key(key, "LMsk") || layer_key(key, "Lr16") || layer_key(key, "Lr32")
                                        || layer_key(key, "Layr") || layer_key(key, "Mt16") || layer_key(key, "Mt32")
                                        || layer_key(key, "Mtrn") || layer_key(key, "Alph") || layer_key(key, "FMsk")
                                        || layer_key(key, "lnk2") || layer_key(key, "FEid") || layer_key(key, "FXid")
                                        || layer_key(key, "PxSD"));
                size_t hl = 8 + (long_len ? 8 : 4);
                if (tp + hl > lend)
                    break;
                uint64_t blen = long_len ? be64(data + tp + 8) : be32(data + tp + 8);
                if ((layer_key(key, "Lr16") || layer_key(key, "Lr32") || layer_key(key, "Layr")) && blen >= 2
                    && tp + hl + 2 <= lend) {
                    merged_alpha = (int16_t)be16(data + tp + hl) < 0;
                    break;
                }
                if (blen > lend - tp - hl)
                    break;
                tp += hl + (size_t)blen;
            }
        }
    }
    pos = lend;
    // the merged image
    if (pos + 2 > size)
        goto short_file;
    uint32_t comp = be16(data + pos);
    pos += 2;
    uint32_t colour_ch = mode == 3 || mode == 9 ? 3 : mode == 4 ? 4 : 1;
    if (channels < colour_ch) {
        rt_snprintf(err, errcap, "its %u channels are too few for its colour mode", channels);
        return false;
    }
    bool alpha = merged_alpha && channels > colour_ch;
    uint32_t used = colour_ch + (alpha ? 1 : 0);
    size_t rb = ((size_t)w * depth + 7) / 8; // bytes a row
    if (!raster_fits(w, h)) {
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    uint8_t *planes = rt_alloc(rb * h * used);
    if (!planes) {
        rt_strcpy(err, errcap, "out of memory");
        return false;
    }
    memset(planes, 0, rb * h * used);
    bool damaged = false;
    if (comp == 0) {
        for (uint32_t c = 0; c < used; c++) {
            size_t off = pos + (size_t)c * rb * h;
            if (off + rb * h > size) {
                damaged = true;
                if (off < size)
                    memcpy(planes + (size_t)c * rb * h, data + off, size - off);
                break;
            }
            memcpy(planes + (size_t)c * rb * h, data + off, rb * h);
        }
    } else if (comp == 1) {
        int cs = psb ? 4 : 2;
        size_t counts = pos, rows = (size_t)channels * h;
        size_t p = counts + rows * (size_t)cs;
        if (p > size) {
            damaged = true;
        } else {
            for (size_t r = 0; r < rows; r++) {
                size_t n = cs == 4 ? be32(data + counts + r * 4) : be16(data + counts + r * 2);
                size_t c = r / h;
                if (c < used && (p + n > size || !unpack(data + p, n, planes + c * rb * h + (r % h) * rb, rb))) {
                    damaged = true;
                    break;
                }
                p += n;
            }
        }
    } else if (comp == 2) {
        uint8_t *z = NULL;
        size_t zcap = 0, zlen = 0;
        // (no further than the channels used: it stops at most a stored block short of its limit)
        inflate_data(data + pos, size - pos, true, &z, &zcap, &zlen, rb * h * used + 65536);
        size_t take = zlen < rb * h * used ? zlen : rb * h * used;
        if (z)
            memcpy(planes, z, take);
        damaged = zlen < rb * h * used;
        rt_free(z);
    } else {
        rt_free(planes);
        rt_snprintf(err, errcap, comp == 3 ? "its merged image is ZIP with prediction, whose predictor isn't published"
                                           : "its merged image's compression (%u) isn't one there is", comp);
        return false;
    }
    // to RGBA (or CMYK ink)
    bool hdr = depth == 32, deep = depth == 16 && mode != 4;
    if (!raster_alloc(out, w, h, hdr || deep ? 16 : 8)) {
        rt_free(planes);
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    if (mode == 4) {
        out->cmyk = true;
        if (alpha && !(out->alpha_plane = rt_alloc((size_t)w * h))) {
            rt_free(planes);
            raster_free(out);
            rt_strcpy(err, errcap, "out of memory");
            return false;
        }
    }
    uint8_t *o8 = out->pixels;
    uint16_t *o16 = out->pixels;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            double s[5]; // the used channels' samples, 0..1 (32-bit: as stored)
            for (uint32_t c = 0; c < used; c++) {
                const uint8_t *row = planes + (size_t)c * rb * h + (size_t)y * rb;
                if (depth == 1)
                    s[c] = (row[x >> 3] >> (7 - (x & 7))) & 1 ? 0.0 : 1.0; // (1 is black)
                else if (depth == 8)
                    s[c] = row[x] / 255.0;
                else if (depth == 16)
                    s[c] = be16(row + 2 * x) / 65535.0;
                else {
                    uint32_t u = be32(row + 4 * x);
                    float f;
                    memcpy(&f, &u, 4);
                    s[c] = f == f ? f : 0;
                }
            }
            size_t i = ((size_t)y * w + x) * 4;
            double a = alpha ? s[colour_ch] : 1, rgb[3];
            if (mode == 4) { // CMYK: ink, 0 none (the file's 255)
                for (int c = 0; c < 4; c++) {
                    double ink = 1 - s[c];
                    o8[i + c] = (uint8_t)(ink <= 0 ? 0 : ink >= 1 ? 255 : ink * 255 + 0.5);
                }
                if (out->alpha_plane)
                    out->alpha_plane[i / 4] = (uint8_t)(a <= 0 ? 0 : a >= 1 ? 255 : a * 255 + 0.5);
                continue;
            }
            if (mode == 2) { // indexed: the table (the transparent index, if one is given, see-through)
                int idx = depth == 8 ? (int)(s[0] * 255 + 0.5) : 0;
                for (int c = 0; c < 3; c++)
                    rgb[c] = table ? table[c * 256 + idx] / 255.0 : idx / 255.0;
                if (idx == transparent)
                    a = 0;
            } else if (mode == 3) {
                rgb[0] = s[0], rgb[1] = s[1], rgb[2] = s[2];
            } else if (mode == 9) { // Lab: L 0..100, a and b -128..127 (16-bit: 32768 the zero, 256 a step)
                double L = s[0] * 100, A = depth == 16 ? (s[1] * 65535 - 32768) / 256 : s[1] * 255 - 128,
                       B = depth == 16 ? (s[2] * 65535 - 32768) / 256 : s[2] * 255 - 128;
                lab_to_srgb(L, A, B, rgb);
            } else { // bitmap, grey, multichannel, duotone: the first channel as grey
                rgb[0] = rgb[1] = rgb[2] = s[0];
            }
            if (hdr) {
                for (int c = 0; c < 3; c++)
                    o16[i + (size_t)c] = raster_pq((float)rgb[c]);
                o16[i + 3] = (uint16_t)(a <= 0 ? 0 : a >= 1 ? 65535 : a * 65535 + 0.5);
            } else if (deep) {
                for (int c = 0; c < 3; c++)
                    o16[i + (size_t)c] = (uint16_t)(rgb[c] <= 0 ? 0 : rgb[c] >= 1 ? 65535 : rgb[c] * 65535 + 0.5);
                o16[i + 3] = (uint16_t)(a <= 0 ? 0 : a >= 1 ? 65535 : a * 65535 + 0.5);
            } else {
                for (int c = 0; c < 3; c++)
                    o8[i + (size_t)c] = (uint8_t)(rgb[c] <= 0 ? 0 : rgb[c] >= 1 ? 255 : rgb[c] * 255 + 0.5);
                o8[i + 3] = (uint8_t)(a <= 0 ? 0 : a >= 1 ? 255 : a * 255 + 0.5);
            }
        }
    rt_free(planes);
    if (hdr) {
        raster_set_pq(out);
        out->colour.icc = NULL, out->colour.icc_size = 0; // (32-bit: linear light, shown through PQ)
    }
    if (mode == 9)
        out->colour.icc = NULL, out->colour.icc_size = 0; // (Lab is its own colour space)
    out->alpha = alpha || transparent >= 0;
    out->damaged = damaged;
    static const char *const modes[] = { "bitmap", "grey", "indexed", "RGB", "CMYK", "", "", "multichannel", "duotone",
                                         "Lab" };
    rt_snprintf(out->what, sizeof(out->what), "%s (%s, %u-bit%s%s%s)", psb ? "PSB" : "PSD", modes[mode], depth,
                comp == 1 ? ", RLE" : comp == 2 ? ", ZIP" : "", alpha ? ", alpha" : "",
                real_merged ? "" : ", no real merged image");
    if (!real_merged)
        rt_log("image: the document was saved without its merged image (Maximize Compatibility off): what it holds "
               "in its place is shown");
    return true;
short_file:
    rt_strcpy(err, errcap, "it's cut short before its image data");
    return false;
}
