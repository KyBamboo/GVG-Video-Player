// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgpicture.c - pixels put into an SVG. See svgpicture.h.
// Direct2D takes pictures only as data in the drawing itself, and its time grows with the square of how long that is:
// so they go in as tiles, those with nothing in them left out, and packed as far as what repeats right next to it or
// right above it makes that easy (fixed Huffman codes: DEFLATE, RFC 1951; PNG's format is its specification's).
#include "svgpicture.h"

#define TILE 256
#define ROW (1 + TILE * 4)

typedef struct Packer {
    uint8_t raw[ROW * TILE];
    uint8_t out[ROW * TILE * 9 / 8 + 1024];
    size_t n;
    uint32_t bits;
    int held;
    uint32_t crc[256];
    uint16_t code[288]; // each symbol's, as it goes into the bits
    uint8_t length[288];
} Packer;

static void put_bits(Packer *p, uint32_t v, int n) // (the lowest first)
{
    p->bits |= v << p->held;
    for (p->held += n; p->held >= 8; p->held -= 8, p->bits >>= 8)
        p->out[p->n++] = (uint8_t)p->bits;
}

static uint32_t turned(uint32_t v, int n) // (codes go in with their highest bit first)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++)
        r |= (v >> i & 1) << (n - 1 - i);
    return r;
}

static void make_tables(Packer *p)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
        p->crc[i] = c;
    }
    for (uint32_t v = 0; v < 288; v++) {
        uint32_t code = v < 144 ? 0x30 + v : v < 256 ? 0x190 + v - 144 : v < 280 ? v - 256 : 0xc0 + v - 280;
        p->length[v] = v < 144 || v >= 280 ? 8 : v < 256 ? 9 : 7;
        p->code[v] = (uint16_t)turned(code, p->length[v]);
    }
}

static void put_symbol(Packer *p, int v)
{
    put_bits(p, p->code[v], p->length[v]);
}

// The same as what's that far back, for so long (3 to 258)
static void put_match(Packer *p, int length, int back)
{
    if (length == 258) {
        put_symbol(p, 285);
    } else if (length < 11) {
        put_symbol(p, 254 + length);
    } else { // (four codes for each number of bits more)
        int v = length - 3, more = 1;
        while (v >> (more + 3))
            more++;
        put_symbol(p, 257 + 4 * more + (v >> more));
        put_bits(p, (uint32_t)v & ((1u << more) - 1), more);
    }
    int d = back - 1;
    if (d < 4) {
        put_bits(p, turned((uint32_t)d, 5), 5);
    } else { // (two)
        int more = 1;
        while (d >> (more + 2))
            more++;
        put_bits(p, turned((uint32_t)(2 * more + (d >> more)), 5), 5);
        put_bits(p, (uint32_t)d & ((1u << more) - 1), more);
    }
}

static int alike(const uint8_t *p, int back, int left)
{
    int n = 0, most = RT_MIN(left, 258);
    for (uint64_t a, b; n + 8 <= most; n += 8) {
        memcpy(&a, p + n, 8), memcpy(&b, p + n - back, 8);
        if (a != b)
            break;
    }
    while (n < most && p[n] == p[n - back])
        n++;
    return n;
}

static void put_u32(Packer *p, uint32_t v)
{
    for (int k = 24; k >= 0; k -= 8)
        p->out[p->n++] = (uint8_t)(v >> k);
}

static void start_chunk(Packer *p, const char *name)
{
    put_u32(p, 0); // (its size, once that's known)
    memcpy(p->out + p->n, name, 4);
    p->n += 4;
}

static void end_chunk(Packer *p, size_t from)
{
    size_t end = p->n, size = end - from - 8;
    uint32_t crc = 0xffffffffu;
    for (size_t i = from + 4; i < end; i++)
        crc = p->crc[(crc ^ p->out[i]) & 255] ^ crc >> 8;
    p->n = from;
    put_u32(p, (uint32_t)size);
    p->n = end;
    put_u32(p, ~crc);
}

static void pack(Packer *p, int w, int h)
{
    static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    memcpy(p->out, signature, 8);
    p->n = 8;
    size_t at = p->n;
    start_chunk(p, "IHDR");
    put_u32(p, (uint32_t)w);
    put_u32(p, (uint32_t)h);
    p->out[p->n++] = 8, p->out[p->n++] = 6; // (RGBA)
    for (int k = 0; k < 3; k++)
        p->out[p->n++] = 0;
    end_chunk(p, at);
    at = p->n;
    start_chunk(p, "IDAT");
    p->out[p->n++] = 0x78, p->out[p->n++] = 0x01;
    p->bits = 0, p->held = 0;
    put_bits(p, 3, 3); // (the last block, and one with fixed codes)
    int row = 1 + w * 4, size = row * h;
    uint32_t a = 1, b = 0;
    for (int i = 0; i < size;) {
        int above = i >= row ? alike(p->raw + i, row, size - i) : 0, before = i >= 4 ? alike(p->raw + i, 4, size - i) : 0;
        int n = RT_MAX(above, before);
        if (n >= 3)
            put_match(p, n, above >= before ? row : 4);
        else
            n = 1, put_symbol(p, p->raw[i]);
        i += n;
    }
    for (int i = 0; i < size;) {
        for (int end = RT_MIN(i + 4096, size); i < end; i++) // (as many as b has room for)
            a += p->raw[i], b += a;
        a %= 65521, b %= 65521;
    }
    put_symbol(p, 256);
    put_bits(p, 0, 7); // (what's left of a byte)
    put_u32(p, b << 16 | a);
    end_chunk(p, at);
    at = p->n;
    start_chunk(p, "IEND");
    end_chunk(p, at);
}

static void put_base64(SvgBuf *to, const uint8_t *d, size_t n)
{
    static const char digit[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char t[1024];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        t[k++] = digit[v >> 18], t[k++] = digit[v >> 12 & 63];
        t[k++] = i + 1 < n ? digit[v >> 6 & 63] : '=', t[k++] = i + 2 < n ? digit[v & 63] : '=';
        if (k == sizeof(t)) {
            svgbuf_put(to, t, k);
            k = 0;
        }
    }
    svgbuf_put(to, t, k);
}

// A tile's pixels as a PNG has them; false: there's nothing in it
static bool take(Packer *p, const uint8_t *bgra, size_t stride, int w, int h)
{
    bool any = false;
    uint8_t *o = p->raw;
    for (int y = 0; y < h; y++, bgra += stride) {
        *o++ = 0; // (no filter)
        for (const uint8_t *s = bgra, *end = s + w * 4; s < end; s += 4, o += 4) {
            uint32_t a = s[3];
            any |= a != 0;
            for (int k = 0; k < 3 && a == 255; k++)
                o[k] = s[2 - k];
            for (int k = 0; k < 3 && a < 255; k++) {
                uint32_t v = a ? (s[2 - k] * 255u + a / 2) / a : 0;
                o[k] = (uint8_t)RT_MIN(v, 255);
            }
            o[3] = (uint8_t)a;
        }
    }
    return any;
}

size_t svg_put_picture(SvgBuf *to, const uint8_t *bgra, int w, int h, int x, int y, const double back[6])
{
    Packer *p = rt_alloc(sizeof(Packer));
    if (!p) {
        to->failed = true;
        return 0;
    }
    size_t put = 0;
    make_tables(p);
    svgbuf_puts(to, "<g xmlns:xlink=\"http://www.w3.org/1999/xlink\" visibility=\"visible\" transform=\"");
    svgbuf_matrix(to, back);
    svgbuf_puts(to, "\">");
    for (int ty = 0; ty < h && !to->failed; ty += TILE)
        for (int tx = 0; tx < w; tx += TILE) {
            int tw = RT_MIN(w - tx, TILE), th = RT_MIN(h - ty, TILE);
            if (!take(p, bgra + ((size_t)ty * (size_t)w + (size_t)tx) * 4, (size_t)w * 4, tw, th))
                continue;
            char t[160];
            rt_snprintf(t, sizeof(t), "<image x=\"%d\" y=\"%d\" width=\"%d\" height=\"%d\" xlink:href=\"data:image/png;base64,",
                        x + tx, y + ty, tw, th);
            svgbuf_puts(to, t);
            pack(p, tw, th);
            put_base64(to, p->out, p->n);
            svgbuf_puts(to, "\"/>");
            put += (size_t)tw * (size_t)th;
        }
    svgbuf_puts(to, "</g>");
    rt_free(p);
    return put;
}
