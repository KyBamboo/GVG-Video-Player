// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// png.c - PNG decoding. See png.h.
//
// The chunks (length, type, data, CRC; the CRCs aren't checked, but an APNG's animation chunks'): IHDR first (size, bit depth, colour type,
// interlace method), PLTE, tRNS, the IDATs whose data together is one zlib stream, IEND. Inflated, the picture is
// rows of filtered bytes, each after a byte naming its filter (none, Sub, Up, Average, Paeth), which predicts each
// byte from the one a pixel to the left (or a byte, below 8 bits a pixel), the one above and the one above that.
// Adam7 interlacing sends seven smaller pictures (passes) of every 8th pixel, then the ones between, each filtered
// on its own. Samples below 8 bits come packed, the leftmost pixel in the top bits; they are scaled to 8 bits
// (v * 255 / (2^depth - 1)). tRNS gives palette entries alpha, or names one grey level or colour (as stored,
// before scaling, its bits above the depth masked off) that is transparent.
#include "png.h"
#include "inflate.h"
#include "icc.h"

#define MAX_PIXELS (1u << 27) // 134 million: 512 MB at 8 bits

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool png_is(const uint8_t *data, size_t size)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    return size >= 8 && !memcmp(data, sig, 8);
}

void png_colour(const uint8_t *data, size_t size, ColourInfo *ci, uint8_t **icc)
{
    memset(ci, 0, sizeof(*ci));
    *icc = NULL;
    for (size_t at = 8; png_is(data, size) && at + 8 <= size;) {
        uint32_t len = be32(data + at);
        const uint8_t *type = data + at + 4, *d = data + at + 8;
        if (len > size - at - 8 || !memcmp(type, "IDAT", 4) || !memcmp(type, "IEND", 4))
            break;
        if (!memcmp(type, "cICP", 4) && len >= 4 && !d[2]) { // (matrix 0: RGB, as PNG's must be)
            ci->cicp_primaries = d[0] ? d[0] : 2;
            ci->cicp_transfer = d[1] ? d[1] : 2;
        } else if (!memcmp(type, "iCCP", 4) && !*icc) { // a name of 1-79 bytes, 0, method 0, zlib data
            uint32_t k = 0;
            while (k < len && k < 80 && d[k])
                k++;
            if (k + 2 < len && !d[k + 1]) {
                size_t cap = 0, got = 0;
                uint8_t *out = NULL;
                inflate_data(d + k + 2, len - k - 2, true, &out, &cap, &got, (size_t)1 << 24);
                if (got >= 132) {
                    *icc = out;
                    ci->icc = out, ci->icc_size = got;
                } else {
                    rt_free(out);
                }
            }
        } else if (!memcmp(type, "sRGB", 4) && len >= 1) {
            ci->srgb = true;
        } else if (!memcmp(type, "gAMA", 4) && len >= 4 && be32(d)) {
            ci->gamma = be32(d) / 100000.0;
        } else if (!memcmp(type, "cHRM", 4) && len >= 32) {
            double *dst[4] = { ci->white, ci->red, ci->green, ci->blue };
            for (int i = 0; i < 4; i++)
                dst[i][0] = be32(d + 8 * i) / 100000.0, dst[i][1] = be32(d + 8 * i + 4) / 100000.0;
            ci->chrm = ci->white[1] > 0 && ci->red[1] > 0 && ci->green[1] > 0 && ci->blue[1] > 0;
        }
        at += 12 + (size_t)len;
    }
}

void png_free(PngImage *im)
{
    rt_free(im->pixels);
    memset(im, 0, sizeof(*im));
}

typedef struct Png {
    uint32_t w, h;
    int depth, type, channels;
    bool interlaced;
    uint8_t pal[256][4]; // RGBA
    int pal_count;
    bool trns_key;       // grey or colour types: tRNS names a transparent value
    uint16_t key[3];     // grey, or R G B
    bool have_ihdr, have_plte;
    void *dst;           // where put_row writes: RGBA of 8 bits (16 at depth 16), dst_w pixels a row
    uint32_t dst_w;
} Png;

static const uint8_t adam7[7][4] = { // x0, y0, dx, dy
    { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 },
};

static size_t row_bytes(const Png *p, uint32_t pixels)
{
    return ((size_t)pixels * (size_t)(p->channels * p->depth) + 7) / 8;
}

static void unfilter(uint8_t *row, const uint8_t *prev, size_t n, size_t bpp, int type)
{
    switch (type) {
    case 1: // Sub
        for (size_t i = bpp; i < n; i++)
            row[i] = (uint8_t)(row[i] + row[i - bpp]);
        break;
    case 2: // Up
        if (prev)
            for (size_t i = 0; i < n; i++)
                row[i] = (uint8_t)(row[i] + prev[i]);
        break;
    case 3: // Average
        for (size_t i = 0; i < n; i++) {
            int a = i >= bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0;
            row[i] = (uint8_t)(row[i] + ((a + b) >> 1));
        }
        break;
    case 4: // Paeth
        for (size_t i = 0; i < n; i++) {
            int a = i >= bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0, c = i >= bpp && prev ? prev[i - bpp] : 0;
            int pa = b - c, pb = a - c, pc = a + b - 2 * c; // |p - a|, |p - b|, |p - c| for p = a + b - c
            pa = pa < 0 ? -pa : pa;
            pb = pb < 0 ? -pb : pb;
            pc = pc < 0 ? -pc : pc;
            row[i] = (uint8_t)(row[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
        }
        break;
    }
}

// Sample i of a row of samples of `depth` bits
static inline unsigned sample(const uint8_t *row, size_t i, int depth)
{
    switch (depth) {
    case 1: return row[i >> 3] >> (7 - (i & 7)) & 1;
    case 2: return row[i >> 2] >> (6 - 2 * (i & 3)) & 3;
    case 4: return row[i >> 1] >> (4 - 4 * (i & 1)) & 15;
    case 8: return row[i];
    default: return (unsigned)row[2 * i] << 8 | row[2 * i + 1];
    }
}

// An unfiltered row of n pixels into the picture from (x0, y), every dx'th pixel
static void put_row(const Png *p, const uint8_t *row, uint32_t n, uint32_t x0, uint32_t y, uint32_t dx)
{
    int c = p->channels, d = p->depth;
    if (d == 16) {
        uint16_t *o = (uint16_t *)p->dst + ((size_t)y * p->dst_w + x0) * 4;
        for (uint32_t i = 0; i < n; i++, o += 4 * dx) {
            unsigned v[4];
            for (int k = 0; k < c; k++)
                v[k] = sample(row, (size_t)i * c + k, 16);
            switch (p->type) {
            case 0: // grey
                o[0] = o[1] = o[2] = (uint16_t)v[0];
                o[3] = p->trns_key && v[0] == p->key[0] ? 0 : 0xffff;
                break;
            case 2: // RGB
                o[0] = (uint16_t)v[0], o[1] = (uint16_t)v[1], o[2] = (uint16_t)v[2];
                o[3] = p->trns_key && v[0] == p->key[0] && v[1] == p->key[1] && v[2] == p->key[2] ? 0 : 0xffff;
                break;
            case 4: // grey and alpha
                o[0] = o[1] = o[2] = (uint16_t)v[0];
                o[3] = (uint16_t)v[1];
                break;
            default: // RGBA
                for (int k = 0; k < 4; k++)
                    o[k] = (uint16_t)v[k];
                break;
            }
        }
        return;
    }
    static const uint8_t scale[9] = { 0, 255, 85, 0, 17, 0, 0, 0, 1 }; // 1, 2, 4 and 8 bits to 8
    uint8_t *o = (uint8_t *)p->dst + ((size_t)y * p->dst_w + x0) * 4;
    for (uint32_t i = 0; i < n; i++, o += 4 * dx) {
        unsigned v[4];
        for (int k = 0; k < c; k++)
            v[k] = sample(row, (size_t)i * c + k, d);
        switch (p->type) {
        case 0:
            o[0] = o[1] = o[2] = (uint8_t)(v[0] * scale[d]);
            o[3] = p->trns_key && v[0] == p->key[0] ? 0 : 255;
            break;
        case 2:
            o[0] = (uint8_t)v[0], o[1] = (uint8_t)v[1], o[2] = (uint8_t)v[2];
            o[3] = p->trns_key && v[0] == p->key[0] && v[1] == p->key[1] && v[2] == p->key[2] ? 0 : 255;
            break;
        case 3: { // palette: an index past its end is opaque black
            static const uint8_t none[4] = { 0, 0, 0, 255 };
            const uint8_t *e = (int)v[0] < p->pal_count ? p->pal[v[0]] : none;
            memcpy(o, e, 4);
            break;
        }
        case 4:
            o[0] = o[1] = o[2] = (uint8_t)v[0];
            o[3] = (uint8_t)v[1];
            break;
        default:
            o[0] = (uint8_t)v[0], o[1] = (uint8_t)v[1], o[2] = (uint8_t)v[2], o[3] = (uint8_t)v[3];
            break;
        }
    }
}

static bool fail(char *err, size_t errcap, const char *why)
{
    rt_strcpy(err, errcap, why);
    return false;
}

// The chunks that describe the picture (IHDR, PLTE, tRNS): 1 if it was one, 0 if not, -1 if it is broken (why in err)
static int header_chunk(Png *p, const uint8_t *type, const uint8_t *d, uint32_t len, char *err, size_t errcap)
{
    if (!memcmp(type, "IHDR", 4)) {
        if (p->have_ihdr || len < 13)
            return fail(err, errcap, "a broken IHDR") - 1;
        p->w = be32(d);
        p->h = be32(d + 4);
        p->depth = d[8];
        p->type = d[9];
        p->interlaced = d[12] == 1;
        static const uint8_t channels[7] = { 1, 0, 3, 1, 2, 0, 4 };
        p->channels = p->type <= 6 ? channels[p->type] : 0;
        int dd = p->depth;
        bool depth_ok = p->type == 0   ? dd == 1 || dd == 2 || dd == 4 || dd == 8 || dd == 16
                        : p->type == 3 ? dd == 1 || dd == 2 || dd == 4 || dd == 8
                                       : dd == 8 || dd == 16;
        if (!p->channels || !depth_ok || d[10] || d[11] || d[12] > 1)
            return fail(err, errcap, "an unknown colour type, bit depth or method") - 1;
        if (!p->w || !p->h || p->w > 0x7fffffffu || p->h > 0x7fffffffu || (uint64_t)p->w * p->h > MAX_PIXELS)
            return fail(err, errcap, "too big a picture") - 1;
        p->have_ihdr = true;
        return 1;
    }
    if (!p->have_ihdr)
        return fail(err, errcap, "no IHDR first") - 1;
    if (!memcmp(type, "PLTE", 4)) {
        p->pal_count = (int)RT_MIN(len / 3, 256u);
        for (int i = 0; i < p->pal_count; i++) {
            p->pal[i][0] = d[3 * i], p->pal[i][1] = d[3 * i + 1], p->pal[i][2] = d[3 * i + 2];
            p->pal[i][3] = 255;
        }
        p->have_plte = true;
        return 1;
    }
    if (!memcmp(type, "tRNS", 4)) {
        if (p->type == 3) {
            for (uint32_t i = 0; i < len && i < 256; i++)
                p->pal[i][3] = d[i];
        } else if ((p->type == 0 && len >= 2) || (p->type == 2 && len >= 6)) {
            // below 16 bits, "decoders must mask the other bits to 0 before the value is used" (11.3.1.1)
            unsigned mask = p->depth == 16 ? 0xffff : (1u << p->depth) - 1;
            for (int k = 0; k < (p->type == 0 ? 1 : 3); k++)
                p->key[k] = (uint16_t)((d[2 * k] << 8 | d[2 * k + 1]) & mask);
            p->trns_key = true;
        }
        return 1;
    }
    return 0;
}

// What a w x h picture's inflated data comes to: each pass's rows, each with its filter byte
static size_t pixel_bytes(const Png *p, uint32_t w, uint32_t h)
{
    size_t total = 0;
    for (int pass = 0; pass < (p->interlaced ? 7 : 1); pass++) {
        const uint8_t *a = p->interlaced ? adam7[pass] : (const uint8_t[4]){ 0, 0, 1, 1 };
        uint32_t pw = w > a[0] ? (w - a[0] + a[2] - 1) / a[2] : 0;
        uint32_t ph = h > a[1] ? (h - a[1] + a[3] - 1) / a[3] : 0;
        if (pw && ph)
            total += (size_t)ph * (1 + row_bytes(p, pw));
    }
    return total;
}

// The zlib stream z of a w x h picture (the image, or an APNG frame) into p->dst, which is w pixels wide (rows the
// data doesn't reach left as they are). False if out of memory; *damaged if the data is cut short or broken.
static bool decode_pixels(Png *p, const uint8_t *z, size_t zn, uint32_t w, uint32_t h, bool *damaged)
{
    p->dst_w = w;
    size_t total = pixel_bytes(p, w, h), raw_cap = total, raw_len = 0;
    uint8_t *raw = rt_alloc(total);
    if (!raw)
        return false;
    if (!inflate_data(z, zn, true, &raw, &raw_cap, &raw_len, total) || raw_len < total)
        *damaged = true; // (or more data than the picture holds: the picture is all there)
    // each pass's rows, unfiltered in place against the row before (none above a pass's first)
    size_t at = 0;
    for (int pass = 0; pass < (p->interlaced ? 7 : 1); pass++) {
        const uint8_t *a = p->interlaced ? adam7[pass] : (const uint8_t[4]){ 0, 0, 1, 1 };
        uint32_t pw = w > a[0] ? (w - a[0] + a[2] - 1) / a[2] : 0;
        uint32_t ph = h > a[1] ? (h - a[1] + a[3] - 1) / a[3] : 0;
        if (!pw || !ph)
            continue;
        size_t n = row_bytes(p, pw), bpp = (size_t)RT_MAX(1, p->channels * p->depth / 8);
        const uint8_t *prev = NULL;
        for (uint32_t r = 0; r < ph; r++, at += 1 + n) {
            if (at + 1 + n > raw_len) {
                pass = 7; // the rest is missing
                break;
            }
            uint8_t *row = raw + at + 1;
            if (raw[at] > 4) { // an unknown filter: the picture is broken from here
                *damaged = true;
                pass = 7;
                break;
            }
            unfilter(row, prev, n, bpp, raw[at]);
            put_row(p, row, pw, a[0], a[1] + r * a[3], a[2]);
            prev = row;
        }
    }
    rt_free(raw);
    return true;
}

// Appends len bytes to a growing buffer; false if out of memory
static bool append(uint8_t **buf, size_t *n, size_t *cap, const uint8_t *d, size_t len)
{
    if (*n + len > *cap) {
        size_t c = RT_MAX(*cap * 2, *n + len);
        uint8_t *bigger = rt_realloc(*buf, c ? c : 1);
        if (!bigger)
            return false;
        *buf = bigger;
        *cap = c;
    }
    if (len)
        memcpy(*buf + *n, d, len);
    *n += len;
    return true;
}

bool png_decode(const uint8_t *data, size_t size, PngImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (errcap)
        err[0] = 0;
    if (!png_is(data, size))
        return fail(err, errcap, "not a PNG");
    Png *p = rt_alloc(sizeof(*p));
    if (!p)
        return fail(err, errcap, "out of memory");
    uint8_t *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;
    bool ok = true;
    for (size_t at = 8; at + 8 <= size;) {
        uint32_t len = be32(data + at);
        const uint8_t *type = data + at + 4, *d = data + at + 8;
        if (len > size - at - 8) { // cut short: what there is of it
            len = (uint32_t)(size - at - 8);
            out->damaged = true;
        }
        int h = header_chunk(p, type, d, len, err, errcap);
        if (h < 0) {
            ok = false;
            break;
        }
        if (!h && !memcmp(type, "IDAT", 4)) {
            if (!append(&idat, &idat_len, &idat_cap, d, len)) {
                ok = fail(err, errcap, "out of memory");
                break;
            }
        } else if (!h && !memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + (size_t)len;
    }
    if (ok && !p->have_ihdr)
        ok = fail(err, errcap, "no IHDR");
    if (ok && p->type == 3 && !p->have_plte)
        ok = fail(err, errcap, "a palette picture without its palette");
    if (ok && !idat_len)
        ok = fail(err, errcap, "no picture data");
    if (ok) {
        out->width = p->w;
        out->height = p->h;
        out->depth = p->depth == 16 ? 16 : 8;
        out->bit_depth = p->depth;
        out->color_type = p->type;
        out->interlaced = p->interlaced;
        out->pixels = p->dst = rt_alloc((size_t)p->w * p->h * 4 * (size_t)(out->depth / 8));
        if (!out->pixels || !decode_pixels(p, idat, idat_len, p->w, p->h, &out->damaged))
            ok = fail(err, errcap, "out of memory");
    }
    rt_free(idat);
    rt_free(p);
    if (!ok)
        png_free(out);
    return ok;
}

// The CRC of a chunk's type and data (5.5: CRC-32, the polynomial reflected, a nibble at a time)
static uint32_t chunk_crc(const uint8_t *type_and_data, size_t n)
{
    static const uint32_t tab[16] = { 0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
                                      0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
                                      0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= type_and_data[i];
        c = c >> 4 ^ tab[c & 15];
        c = c >> 4 ^ tab[c & 15];
    }
    return ~c;
}

// ---------------------------------------------------------------------------
// APNG (the PNG specification's third edition, 4.9 and 11.3.6): acTL (the number of frames and plays) before the
// first IDAT; for each frame an fcTL (its size and place, delay, dispose_op and blend_op) and its data: the IDAT's
// when the first fcTL comes before it (the default image is then the first frame; otherwise it isn't part of the
// animation), else the fdAT chunks after it (a sequence number, then a piece of a zlib stream of the frame's pixels,
// as IDAT's are of the picture's). fcTL and fdAT number their chunks from 0 in one sequence. Each play starts with
// the output buffer transparent black; a frame replaces its region (blend_op 0, source) or goes over it (1, over);
// after its delay the region is left (dispose_op 0), cleared to transparent black (1) or put back as it was before
// the frame (2; a first frame's 2 counts as 1). Any error in the animation (13.1: "decoders should discard all
// subsequent frames, stop the animation, and revert to displaying the static image") leaves the default image: so
// that it shows before the animation starts, the animation's chunks have their CRCs checked and every frame's data
// is inflated once when the file is opened.

typedef struct ApngFrame {
    uint32_t x, y, w, h;
    int delay_ms;
    uint8_t dispose, blend;
    size_t z_at, z_len; // its zlib stream, in PngAnim.z
} ApngFrame;

struct PngAnim {
    Png p;
    ApngFrame *f;
    int count, plays;
    uint8_t *z;      // the frames' zlib streams, one after another
    uint8_t *canvas; // the output buffer: RGBA, straight alpha
    uint8_t *saved;  // what a frame with dispose_op 2 drew over, at its place (canvas-sized)
    void *pixels;    // a frame decoded (8 or 16-bit RGBA, its own size)
    int next;        // the frame to render next (count: a play has ended)
    bool damaged;
};

uint32_t png_anim_width(const PngAnim *a) { return a->p.w; }
uint32_t png_anim_height(const PngAnim *a) { return a->p.h; }
int png_anim_frames(const PngAnim *a) { return a->count; }
int png_anim_plays(const PngAnim *a) { return a->plays; }
bool png_anim_damaged(const PngAnim *a) { return a->damaged; }

void png_anim_close(PngAnim *a)
{
    if (!a)
        return;
    rt_free(a->f);
    rt_free(a->z);
    rt_free(a->canvas);
    rt_free(a->saved);
    rt_free(a->pixels);
    rt_free(a);
}

static PngAnim *anim_fail(PngAnim *a, uint8_t *z, char *err, size_t errcap, const char *why)
{
    if (why != err)
        rt_strcpy(err, errcap, why);
    if (a)
        a->z = z;
    png_anim_close(a);
    return NULL;
}

PngAnim *png_anim_open(const uint8_t *data, size_t size, char *err, size_t errcap)
{
    if (errcap)
        err[0] = 0;
    if (!png_is(data, size))
        return anim_fail(NULL, NULL, err, errcap, "not a PNG");
    PngAnim *a = rt_alloc(sizeof(*a));
    if (!a)
        return anim_fail(NULL, NULL, err, errcap, "out of memory");
    Png *p = &a->p;
    uint8_t *z = NULL;
    size_t zn = 0, zcap = 0;
    int declared = -1, cap = 0;
    uint32_t seq = 0;         // the sequence number the next fcTL or fdAT must have
    bool seen_idat = false, after_idat = false, ended = false, data_for_last = true, default_frame = false;
    ApngFrame *cur = NULL;    // the frame whose data comes next
    for (size_t at = 8; at + 8 <= size;) {
        uint32_t len = be32(data + at);
        const uint8_t *type = data + at + 4, *d = data + at + 8;
        if (size - at < 12 || len > size - at - 12)
            break; // cut short (no IEND: an error)
        bool animation = !memcmp(type, "acTL", 4) || !memcmp(type, "fcTL", 4) || !memcmp(type, "fdAT", 4);
        if (animation && chunk_crc(type, 4 + (size_t)len) != be32(d + len))
            return anim_fail(a, z, err, errcap, "an APNG chunk's CRC is wrong");
        int h = seen_idat ? 0 : header_chunk(p, type, d, len, err, errcap);
        if (h < 0)
            return anim_fail(a, z, err, errcap, err);
        if (h) { // (IHDR, PLTE, tRNS: the frames' too)
        } else if (!memcmp(type, "acTL", 4)) {
            if (declared < 0 && !seen_idat && len >= 8) {
                declared = (int)RT_MIN(be32(d), 1u << 20);
                a->plays = (int)RT_MIN(be32(d + 4), 1u << 30);
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (declared < 0)
                return anim_fail(a, z, err, errcap, "not animated"); // (acTL must come before IDAT)
            if (after_idat)
                return anim_fail(a, z, err, errcap, "IDAT chunks apart");
            seen_idat = true;
            if (cur && a->count == 1) { // the default image is the first frame
                if (!append(&z, &zn, &zcap, d, len))
                    return anim_fail(a, z, err, errcap, "out of memory");
                cur->z_len += len;
                data_for_last = true;
            }
        } else if (declared < 0) {
            // (not an APNG, as far as this goes)
        } else if (!memcmp(type, "fcTL", 4)) {
            if (len < 26 || be32(d) != seq++)
                return anim_fail(a, z, err, errcap, len < 26 ? "a broken fcTL" : "APNG chunks out of sequence");
            if (!data_for_last)
                return anim_fail(a, z, err, errcap, "a frame without data");
            if (a->count == cap) {
                cap = cap ? cap * 2 : 16;
                ApngFrame *more = rt_realloc(a->f, (size_t)cap * sizeof(ApngFrame));
                if (!more)
                    return anim_fail(a, z, err, errcap, "out of memory");
                a->f = more;
            }
            if (!p->have_ihdr)
                return anim_fail(a, z, err, errcap, "no IHDR first");
            cur = &a->f[a->count++];
            memset(cur, 0, sizeof(*cur));
            cur->w = be32(d + 4), cur->h = be32(d + 8), cur->x = be32(d + 12), cur->y = be32(d + 16);
            unsigned num = (unsigned)d[20] << 8 | d[21], den = (unsigned)d[22] << 8 | d[23];
            cur->delay_ms = (int)(den ? (num * 1000u + den / 2) / den : num * 10u);
            cur->dispose = d[24], cur->blend = d[25];
            cur->z_at = zn;
            if (!cur->w || !cur->h || cur->x > p->w || cur->w > p->w - cur->x || cur->y > p->h || cur->h > p->h - cur->y)
                return anim_fail(a, z, err, errcap, "a frame outside the picture");
            if (cur->dispose > 2 || cur->blend > 1)
                return anim_fail(a, z, err, errcap, "an unknown dispose_op or blend_op");
            if (!seen_idat && (cur->x || cur->y || cur->w != p->w || cur->h != p->h))
                return anim_fail(a, z, err, errcap, "a default image frame not the picture's size");
            default_frame |= !seen_idat;
            data_for_last = false;
            if (seen_idat)
                after_idat = true;
        } else if (!memcmp(type, "fdAT", 4)) {
            if (len < 4 || be32(d) != seq++)
                return anim_fail(a, z, err, errcap, len < 4 ? "a broken fdAT" : "APNG chunks out of sequence");
            if (!cur || !seen_idat || (default_frame && a->count == 1))
                return anim_fail(a, z, err, errcap, "frame data out of place");
            if (!append(&z, &zn, &zcap, d + 4, len - 4))
                return anim_fail(a, z, err, errcap, "out of memory");
            cur->z_len += len - 4;
            data_for_last = true;
        } else if (!memcmp(type, "IEND", 4)) {
            ended = true;
            break;
        }
        if (seen_idat && memcmp(type, "IDAT", 4))
            after_idat = true;
        at += 12 + (size_t)len;
    }
    if (declared < 0)
        return anim_fail(a, z, err, errcap, "not animated");
    if (!p->have_ihdr || (p->type == 3 && !p->have_plte))
        return anim_fail(a, z, err, errcap, "no IHDR or palette");
    if (!ended)
        return anim_fail(a, z, err, errcap, "cut short");
    if (!data_for_last)
        return anim_fail(a, z, err, errcap, "a frame without data");
    if (!a->count)
        return anim_fail(a, z, err, errcap, "an APNG without frames");
    if (a->count != declared)
        return anim_fail(a, z, err, errcap, "num_frames isn't the number of frames");
    for (int i = 0; i < a->count; i++) { // every frame's data all there
        const ApngFrame *f = &a->f[i];
        // (a byte more than the frame needs: a stream that holds more is whole, one that breaks off isn't)
        size_t total = pixel_bytes(p, f->w, f->h), cap = total + 1, got = 0;
        uint8_t *raw = rt_alloc(cap);
        if (!raw)
            return anim_fail(a, z, err, errcap, "out of memory");
        bool whole = inflate_data(z + f->z_at, f->z_len, true, &raw, &cap, &got, total + 1);
        rt_free(raw);
        if (got < total || (!whole && got == total))
            return anim_fail(a, z, err, errcap, "a frame's data is cut short or broken");
    }
    if (a->f[0].dispose == 2)
        a->f[0].dispose = 1;
    for (int i = 0; i < a->count; i++)
        if (a->f[i].delay_ms <= 10) // (as browsers show them)
            a->f[i].delay_ms = 100;
    a->z = z;
    size_t px = (size_t)p->w * p->h;
    a->canvas = rt_alloc(px * 4);
    a->saved = rt_alloc(px * 4);
    a->pixels = rt_alloc(px * 4 * (p->depth == 16 ? 2 : 1));
    if (!a->canvas || !a->saved || !a->pixels)
        return anim_fail(a, NULL, err, errcap, "out of memory");
    return a;
}

static void region_copy(uint8_t *to, const uint8_t *from, uint32_t stride, const ApngFrame *f)
{
    for (uint32_t r = 0; r < f->h; r++) {
        size_t o = ((size_t)(f->y + r) * stride + f->x) * 4;
        memcpy(to + o, from + o, (size_t)f->w * 4);
    }
}

const uint8_t *png_anim_next(PngAnim *a, int *delay_ms)
{
    Png *p = &a->p;
    if (a->next == a->count)
        a->next = 0;
    if (!a->next) { // a play starts with the output buffer transparent black
        memset(a->canvas, 0, (size_t)p->w * p->h * 4);
    } else { // the frame before goes as its dispose_op says
        const ApngFrame *b = &a->f[a->next - 1];
        if (b->dispose == 1)
            for (uint32_t r = 0; r < b->h; r++)
                memset(a->canvas + ((size_t)(b->y + r) * p->w + b->x) * 4, 0, (size_t)b->w * 4);
        else if (b->dispose == 2)
            region_copy(a->canvas, a->saved, p->w, b);
    }
    const ApngFrame *f = &a->f[a->next++];
    if (f->dispose == 2)
        region_copy(a->saved, a->canvas, p->w, f);
    size_t n = (size_t)f->w * f->h;
    bool sixteen = p->depth == 16;
    memset(a->pixels, 0, n * 4 * (sixteen ? 2 : 1)); // (what damaged data doesn't reach: transparent black)
    p->dst = a->pixels;
    bool damaged = false;
    decode_pixels(p, a->z + f->z_at, f->z_len, f->w, f->h, &damaged);
    a->damaged |= damaged;
    for (uint32_t r = 0; r < f->h; r++) {
        uint8_t *o = a->canvas + ((size_t)(f->y + r) * p->w + f->x) * 4;
        for (uint32_t x = 0; x < f->w; x++, o += 4) {
            uint8_t s[4];
            size_t i = ((size_t)r * f->w + x) * 4;
            if (sixteen)
                for (int c = 0; c < 4; c++)
                    s[c] = (uint8_t)((((const uint16_t *)a->pixels)[i + c] * 255u + 32767) / 65535);
            else
                memcpy(s, (const uint8_t *)a->pixels + i, 4);
            unsigned sa = s[3];
            if (!f->blend || sa == 255) {
                memcpy(o, s, 4);
            } else if (sa) { // over, straight alpha: the source's weight sa, the destination's da (1 - sa)
                unsigned dw = o[3] * (255 - sa), all = sa * 255 + dw; // (out of 255 * 255)
                for (int c = 0; c < 3; c++)
                    o[c] = (uint8_t)((s[c] * sa * 255 + o[c] * dw + all / 2) / all);
                o[3] = (uint8_t)((all + 127) / 255);
            }
        }
    }
    *delay_ms = f->delay_ms;
    return a->canvas;
}
