// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// gif.c - GIF decoding. See gif.h.
//
// The header ("GIF87a" or "GIF89a"), the logical screen descriptor (the screen's size, whether a global colour
// table follows and its size, 2^(n+1) entries), then blocks: 0x21 extensions (0xF9, the Graphic Control Extension:
// the disposal method, whether there is a transparent colour, the delay in hundredths of a second and that colour's
// index; it applies to the next image), 0x2C images (where on the screen, the size, a local colour table, interlacing,
// then the LZW minimum code size and the data in sub-blocks of up to 255 bytes), 0x3B the end.
//
// LZW: codes are read least significant bit first, starting at min + 1 bits; the clear code (2^min) empties the
// table, the next one (2^min + 1) ends the data; each code after the first adds the string before it plus the first
// byte of its own (of the one before, when it's the code being added) to the table, whose codes grow a bit wider
// whenever the table reaches a power of two, up to 12 bits; a full table stays as it is until a clear code.
// Interlaced images send every 8th row from 0, every 8th from 4, every 4th from 2, then every 2nd from 1.
//
// Frames are drawn onto the screen in order, transparent pixels leaving what is there; the screen starts
// transparent. Afterwards a frame's disposal method 2 clears its rectangle (to transparent, as browsers do, not to
// the background colour) and 3 puts back what was there before it.
#include "gif.h"

typedef struct GifFrame {
    size_t desc; // the image descriptor's place (its 0x2C)
    int disposal, delay_cs, transparent; // transparent: -1 for none
} GifFrame;

struct Gif {
    const uint8_t *d;
    size_t n;
    uint32_t w, h;
    uint8_t gct[256][3];
    int gct_size; // 0: none
    GifFrame *f;
    int count;
    int next;
    uint8_t *canvas, *saved, *out; // RGBA, w x h
    bool damaged;
};

static uint32_t le16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

// Past a run of sub-blocks (each a length and that many bytes, a 0 length ending them)
static size_t skip_blocks(const Gif *g, size_t p)
{
    while (p < g->n && g->d[p])
        p += 1u + g->d[p];
    return p + 1;
}

uint32_t gif_width(const Gif *g) { return g->w; }
uint32_t gif_height(const Gif *g) { return g->h; }
int gif_frames(const Gif *g) { return g->count; }
bool gif_damaged(const Gif *g) { return g->damaged; }

void gif_close(Gif *g)
{
    if (!g)
        return;
    rt_free(g->f);
    rt_free(g->canvas);
    rt_free(g->saved);
    rt_free(g->out);
    rt_free(g);
}

Gif *gif_open(const uint8_t *data, size_t size, char *err, size_t errcap)
{
    if (size < 13 || memcmp(data, "GIF8", 4) || (data[4] != '7' && data[4] != '9') || data[5] != 'a') {
        rt_strcpy(err, errcap, "not a GIF");
        return NULL;
    }
    Gif *g = rt_alloc(sizeof(*g));
    if (!g)
        return NULL;
    g->d = data;
    g->n = size;
    g->w = le16(data + 6);
    g->h = le16(data + 8);
    size_t p = 13;
    if (data[10] & 0x80) {
        g->gct_size = 2 << (data[10] & 7);
        if (p + 3u * (size_t)g->gct_size > size)
            g->gct_size = (int)((size - p) / 3);
        memcpy(g->gct, data + p, 3u * (size_t)g->gct_size);
        p += 3u * (size_t)(2 << (data[10] & 7));
    }
    int disposal = 0, delay = 0, transparent = -1, cap = 0;
    while (p < size) {
        uint8_t b = data[p];
        if (b == 0x3b)
            break;
        if (b == 0x21) {
            if (p + 2 > size)
                break;
            if (data[p + 1] == 0xf9 && p + 7 < size && data[p + 2] >= 4) {
                disposal = data[p + 3] >> 2 & 7;
                delay = (int)le16(data + p + 4);
                transparent = data[p + 3] & 1 ? data[p + 6] : -1;
            }
            p = skip_blocks(g, p + 2);
            continue;
        }
        if (b != 0x2c || p + 10 > size) {
            g->damaged = true; // something else: the frames so far
            break;
        }
        if (g->count == cap) {
            cap = cap ? cap * 2 : 16;
            GifFrame *f = rt_realloc(g->f, (size_t)cap * sizeof(GifFrame));
            if (!f)
                break;
            g->f = f;
        }
        GifFrame *f = &g->f[g->count++];
        f->desc = p;
        f->disposal = disposal;
        f->delay_cs = delay;
        f->transparent = transparent;
        disposal = delay = 0;
        transparent = -1;
        uint8_t packed = data[p + 9];
        p += 10;
        if (packed & 0x80)
            p += 3u * (size_t)(2 << (packed & 7));
        p = skip_blocks(g, p + 1); // (the minimum code size, then the data)
    }
    if (!g->count || !g->w || !g->h || (uint64_t)g->w * g->h > (1u << 26)) {
        rt_strcpy(err, errcap, !g->count ? "no picture in it" : "a broken or too big screen");
        gif_close(g);
        return NULL;
    }
    size_t px = (size_t)g->w * g->h * 4;
    g->canvas = rt_alloc(px);
    g->saved = rt_alloc(px);
    g->out = rt_alloc(px);
    if (!g->canvas || !g->saved || !g->out) {
        rt_strcpy(err, errcap, "out of memory");
        gif_close(g);
        return NULL;
    }
    return g;
}

// Frame i's colour indices (rt_alloc'd, fw x fh, rows in order), its rectangle and colour table; NULL if broken
static uint8_t *decode_indices(Gif *g, int i, uint32_t *fx, uint32_t *fy, uint32_t *fw, uint32_t *fh,
                               const uint8_t (**pal)[3], int *pal_size)
{
    const uint8_t *d = g->d;
    size_t p = g->f[i].desc;
    *fx = le16(d + p + 1);
    *fy = le16(d + p + 3);
    *fw = le16(d + p + 5);
    *fh = le16(d + p + 7);
    uint8_t packed = d[p + 9];
    p += 10;
    *pal = g->gct;
    *pal_size = g->gct_size;
    if (packed & 0x80) {
        int n = 2 << (packed & 7);
        *pal = (const uint8_t(*)[3])(d + p);
        *pal_size = p + 3u * (size_t)n <= g->n ? n : 0;
        p += 3u * (size_t)n;
    }
    size_t count = (size_t)*fw * *fh;
    if (!count || p >= g->n)
        return NULL;
    uint8_t *idx = rt_alloc(count);
    if (!idx)
        return NULL;
    int min = d[p++];
    if (min < 1 || min > 11) {
        g->damaged = true;
        return idx;
    }
    // the sub-blocks' data together
    size_t total = 0;
    for (size_t q = p; q < g->n && d[q]; q += 1u + d[q])
        total += d[q];
    uint8_t *lzw = rt_alloc(total + 4);
    if (!lzw)
        return idx;
    size_t at = 0;
    for (size_t q = p; q < g->n && d[q]; q += 1u + d[q]) {
        size_t k = RT_MIN((size_t)d[q], g->n - q - 1);
        memcpy(lzw + at, d + q + 1, k);
        at += k;
    }
    static uint16_t prefix[4096], length[4096]; // (one decoder at a time: the UI thread)
    static uint8_t suffix[4096], first[4096];
    int clear = 1 << min, eoi = clear + 1, next = clear + 2, size = min + 1, prev = -1;
    for (int c = 0; c < clear; c++)
        suffix[c] = first[c] = (uint8_t)c, length[c] = 1, prefix[c] = 0xffff;
    uint8_t *rows = rt_alloc(count); // in the order sent
    size_t o = 0, bitpos = 0, bits_total = at * 8;
    bool ended = false;
    while (rows && o < count) {
        if (bitpos + (size_t)size > bits_total)
            break;
        uint32_t v = (uint32_t)lzw[bitpos >> 3] | (uint32_t)lzw[(bitpos >> 3) + 1] << 8 |
                     (uint32_t)lzw[(bitpos >> 3) + 2] << 16;
        int code = (int)(v >> (bitpos & 7) & ((1u << size) - 1));
        bitpos += (size_t)size;
        if (code == clear) {
            next = clear + 2;
            size = min + 1;
            prev = -1;
            continue;
        }
        if (code == eoi) {
            ended = true;
            break;
        }
        int out_code = code;
        if (prev < 0) {
            if (code >= clear)
                break; // (no string to make one from)
        } else if (code < next) {
            if (next < 4096) {
                prefix[next] = (uint16_t)prev, suffix[next] = first[code];
                first[next] = first[prev], length[next] = (uint16_t)(length[prev] + 1);
                next++;
            }
        } else if (code == next && next < 4096) { // the string before and its own first byte
            prefix[next] = (uint16_t)prev, suffix[next] = first[prev];
            first[next] = first[prev], length[next] = (uint16_t)(length[prev] + 1);
            next++;
        } else {
            break; // a code not in the table: broken
        }
        // the code's string, written from its end back
        size_t len = length[out_code], room = RT_MIN(len, count - o);
        int k = out_code;
        for (size_t s = len; s-- > 0; k = prefix[k])
            if (s < room)
                rows[o + s] = suffix[k];
        o += room;
        prev = code;
        if (next == (1 << size) && size < 12)
            size++;
    }
    if (o < count || !ended)
        g->damaged |= o < count; // (a missing end code alone is common and harmless)
    rt_free(lzw);
    if (!rows)
        return idx;
    if (packed & 0x40) { // interlaced: the rows into their places
        static const uint8_t start[4] = { 0, 4, 2, 1 }, step[4] = { 8, 8, 4, 2 };
        size_t r = 0;
        for (int pass = 0; pass < 4; pass++)
            for (uint32_t y = start[pass]; y < *fh; y += step[pass], r++)
                memcpy(idx + (size_t)y * *fw, rows + r * *fw, *fw);
    } else {
        memcpy(idx, rows, count);
    }
    rt_free(rows);
    return idx;
}

static const uint8_t (*colours(const uint8_t (*pal)[3], int *size))[3]
{
    static uint8_t grey[256][3];
    if (*size)
        return pal;
    for (int i = 0; i < 256; i++) // no colour table at all: greys
        grey[i][0] = grey[i][1] = grey[i][2] = (uint8_t)i;
    *size = 256;
    return (const uint8_t(*)[3])grey;
}

const uint8_t *gif_next(Gif *g, int *delay_ms)
{
    size_t px = (size_t)g->w * g->h * 4;
    if (g->next == 0)
        memset(g->canvas, 0, px);
    const GifFrame *f = &g->f[g->next];
    if (f->disposal == 3)
        memcpy(g->saved, g->canvas, px);
    uint32_t fx, fy, fw, fh;
    const uint8_t(*pal)[3];
    int pal_size;
    uint8_t *idx = decode_indices(g, g->next, &fx, &fy, &fw, &fh, &pal, &pal_size);
    if (idx) {
        pal = colours(pal, &pal_size);
        for (uint32_t y = 0; y < fh && fy + y < g->h; y++)
            for (uint32_t x = 0; x < fw && fx + x < g->w; x++) {
                int c = idx[(size_t)y * fw + x];
                if (c == f->transparent)
                    continue;
                uint8_t *o = g->canvas + ((size_t)(fy + y) * g->w + fx + x) * 4;
                if (c < pal_size)
                    o[0] = pal[c][0], o[1] = pal[c][1], o[2] = pal[c][2];
                else // an index past the table: black
                    o[0] = o[1] = o[2] = 0;
                o[3] = 255;
            }
        rt_free(idx);
    }
    memcpy(g->out, g->canvas, px);
    if (f->disposal == 2) {
        for (uint32_t y = fy; y < fy + fh && y < g->h; y++)
            if (fx < g->w)
                memset(g->canvas + ((size_t)y * g->w + fx) * 4, 0, (size_t)RT_MIN(fw, g->w - fx) * 4);
    } else if (f->disposal == 3) {
        memcpy(g->canvas, g->saved, px);
    }
    *delay_ms = f->delay_cs < 2 ? 100 : f->delay_cs * 10;
    g->next = (g->next + 1) % g->count;
    return g->out;
}

uint8_t *gif_frame_alone(Gif *g, int i, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    const uint8_t(*pal)[3];
    int pal_size;
    uint8_t *idx = decode_indices(g, i, x, y, w, h, &pal, &pal_size);
    if (!idx)
        return NULL;
    pal = colours(pal, &pal_size);
    size_t n = (size_t)*w * *h;
    uint8_t *rgba = rt_alloc(n * 4);
    for (size_t k = 0; rgba && k < n; k++) {
        int c = idx[k];
        if (c == g->f[i].transparent)
            continue;
        if (c < pal_size)
            rgba[4 * k] = pal[c][0], rgba[4 * k + 1] = pal[c][1], rgba[4 * k + 2] = pal[c][2];
        rgba[4 * k + 3] = 255;
    }
    rt_free(idx);
    return rgba;
}
