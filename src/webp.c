// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// webp.c - WebP decoding. See webp.h.
//
// The RIFF container: "RIFF", the size, "WEBP", then chunks (a FourCC, a little-endian size, the data, padded to
// even). A simple file holds one 'VP8 ' (a VP8 key frame) or 'VP8L' chunk; an extended one starts with 'VP8X' (flags,
// the canvas size), then for a still an optional 'ALPH' (the alpha plane of a lossy picture) and the picture, or for
// an animation 'ANIM' (background colour, loop count) and 'ANMF' frames, each with its place (in units of 2), size,
// duration, blending and disposal flags and its own ALPH / VP8 / VP8L chunks. ICCP, EXIF, XMP and unknown chunks are
// passed over.
//
// Lossy pictures are BT.601 YCbCr at limited range, 4:2:0, the chroma interpolated up between the nearest samples.
//
// VP8L (section 3): a 5-byte header (0x2F, width - 1 and height - 1 in 14 bits each, whether alpha is used, a
// version), then transforms (each at most once, undone last first): predictor (a sub-image naming one of 14
// predictors for each block, the picture holding residuals), colour (a sub-image of multipliers for red from green,
// blue from green and blue from red), subtract-green, and colour indexing (a palette, with up to 8 indices packed
// into a pixel's green, making the picture narrower for what follows). The pixels are then coded with prefix
// (Huffman) codes, five to a group: green, or a length prefix (LZ77: a backward reference, its distance a sixth
// code's symbol, the first 120 distances standing for nearby 2D offsets), or a colour cache index (recently seen
// colours, by a multiplicative hash); red; blue; alpha; distance. The main picture may choose a group per block from
// an entropy sub-image. Codes are read bit by bit from each byte's lowest bit; a code's own bits come first bit first,
// as in DEFLATE.
#include "webp.h"
#include "vp8.h"

#define MAX_PIXELS (1u << 26)

typedef struct WFrame {
    uint32_t x, y, w, h;
    int duration;
    bool blend, dispose;
    const uint8_t *vp8, *vp8l, *alph;
    uint32_t vp8_size, vp8l_size, alph_size;
} WFrame;

struct WebP {
    const uint8_t *d;
    size_t n;
    uint32_t w, h;
    WFrame *f;
    int count;
    int next;
    bool damaged;
    uint8_t *canvas, *out; // RGBA
    Vp8Decoder *vp8;
};

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le24(const uint8_t *p) { return le16(p) | (uint32_t)p[2] << 16; }
static uint32_t le32(const uint8_t *p) { return le24(p) | (uint32_t)p[3] << 24; }

uint32_t webp_width(const WebP *w) { return w->w; }
uint32_t webp_height(const WebP *w) { return w->h; }
int webp_frames(const WebP *w) { return w->count; }
bool webp_damaged(const WebP *w) { return w->damaged; }
bool webp_lossless(const WebP *w) { return w->count && w->f[0].vp8l; }

const uint8_t *webp_icc(const WebP *w, size_t *size)
{
    const uint8_t *p = w->d + 12, *end = w->d + RT_MIN(w->n, (size_t)le32(w->d + 4) + 8);
    while (end - p >= 8) {
        uint32_t n = le32(p + 4);
        if (n > (size_t)(end - p - 8))
            break;
        if (!memcmp(p, "ICCP", 4) && n >= 132) {
            *size = n;
            return p + 8;
        }
        p += 8 + n + (n & 1);
    }
    return NULL;
}
bool webp_frame_lossless(const WebP *w, int i) { return w->f[i].vp8l != NULL; }

// ---------------------------------------------------------------------------
// VP8L

typedef struct Bits {
    const uint8_t *d;
    size_t n, pos;
    uint64_t buf;
    int cnt;
    bool unused; // (kept for the layout of the initializers)
} Bits;

// Whether more bits were taken than the data holds (looking ahead past its end is no harm)
static bool overrun(const Bits *b)
{
    return b->pos * 8 - (size_t)b->cnt > b->n * 8;
}

static inline uint32_t rb(Bits *b, int count)
{
    while (b->cnt < count) {
        uint64_t v = 0;
        if (b->pos < b->n)
            v = b->d[b->pos];
        b->pos++;
        b->buf |= v << b->cnt;
        b->cnt += 8;
    }
    uint32_t r = (uint32_t)(b->buf & ((1ull << count) - 1));
    b->buf >>= count;
    b->cnt -= count;
    return r;
}

#define FAST 9

typedef struct Huff {
    uint32_t fast[1 << FAST]; // length << 16 | symbol (length 0: a longer code)
    int32_t maxcode[17], firstcode[17], firstsym[17];
    uint16_t *syms;
    int single; // >= 0: the code's one symbol, which takes no bits
} Huff;

static int reverse(int v, int bits)
{
    int r = 0;
    for (int i = 0; i < bits; i++, v >>= 1)
        r = r << 1 | (v & 1);
    return r;
}

static bool huff_build(Huff *h, const uint8_t *len, int n)
{
    memset(h, 0, sizeof(*h));
    int count[16] = { 0 }, used = 0, last = 0;
    for (int i = 0; i < n; i++)
        if (len[i]) {
            count[len[i]]++;
            used++;
            last = i;
        }
    h->single = -1;
    if (used <= 1) { // one symbol (or none: symbol 0): no bits
        h->single = used ? last : 0;
        return true;
    }
    h->syms = rt_alloc((size_t)used * sizeof(uint16_t));
    if (!h->syms)
        return false;
    int code = 0, k = 0, next[16];
    for (int l = 1; l < 16; l++) {
        next[l] = code;
        h->firstcode[l] = code;
        h->firstsym[l] = k;
        code += count[l];
        if (code > (1 << l))
            return false; // over-subscribed
        h->maxcode[l] = code;
        code <<= 1;
        k += count[l];
    }
    int pos[16];
    for (int l = 1; l < 16; l++)
        pos[l] = h->firstsym[l];
    for (int i = 0; i < n; i++) {
        int l = len[i];
        if (!l)
            continue;
        h->syms[pos[l]++] = (uint16_t)i;
        if (l <= FAST)
            for (int j = reverse(next[l], l); j < (1 << FAST); j += 1 << l)
                h->fast[j] = (uint32_t)l << 16 | (uint32_t)i;
        next[l]++;
    }
    return true;
}

static void huff_free(Huff *h)
{
    rt_free(h->syms);
    h->syms = NULL;
}

static inline int decode(Bits *b, const Huff *h)
{
    if (h->single >= 0)
        return h->single;
    while (b->cnt < 16) { // (topped up without taking any)
        uint64_t v = b->pos < b->n ? b->d[b->pos] : 0;
        b->pos++;
        b->buf |= v << b->cnt;
        b->cnt += 8;
    }
    uint32_t f = h->fast[b->buf & ((1u << FAST) - 1)];
    if (f >> 16) {
        int l = (int)(f >> 16);
        b->buf >>= l;
        b->cnt -= l;
        return (int)(f & 0xffff);
    }
    int code = 0;
    for (int l = 1; l <= 15; l++) {
        code = code << 1 | (int)(b->buf >> (l - 1) & 1);
        if (code < h->maxcode[l] && code >= h->firstcode[l]) {
            b->buf >>= l;
            b->cnt -= l;
            return h->syms[h->firstsym[l] + code - h->firstcode[l]];
        }
    }
    return -1;
}

typedef struct Vp8l {
    Bits b;
    bool bad;
} Vp8l;

static const uint8_t code_length_order[19] = { 17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

// A prefix code of alphabet n
static bool read_code(Vp8l *v, Huff *h, int n)
{
    Bits *b = &v->b;
    uint8_t *len = rt_alloc((size_t)n);
    if (!len)
        return false;
    bool ok = true;
    if (rb(b, 1)) { // simple: one or two symbols
        int count = (int)rb(b, 1) + 1;
        int s0 = (int)rb(b, rb(b, 1) ? 8 : 1);
        if (s0 < n)
            len[s0] = 1;
        else
            ok = false;
        if (count == 2) {
            int s1 = (int)rb(b, 8);
            if (s1 < n)
                len[s1] = 1;
            else
                ok = false;
        }
    } else { // normal: the code length code, then the lengths
        uint8_t cl[19] = { 0 };
        int num = 4 + (int)rb(b, 4);
        for (int i = 0; i < num; i++)
            cl[code_length_order[i]] = (uint8_t)rb(b, 3);
        Huff lh;
        ok = huff_build(&lh, cl, 19);
        int max_symbol = n;
        if (ok && rb(b, 1)) {
            int nbits = 2 + 2 * (int)rb(b, 3);
            max_symbol = 2 + (int)rb(b, nbits);
            if (max_symbol > n)
                ok = false;
        }
        int prev = 8;
        for (int i = 0; ok && i < n;) {
            if (max_symbol-- <= 0)
                break;
            int c = decode(b, &lh);
            if (c < 0) {
                ok = false;
            } else if (c < 16) {
                len[i++] = (uint8_t)c;
                if (c)
                    prev = c;
            } else {
                int rep = c == 16 ? 3 + (int)rb(b, 2) : c == 17 ? 3 + (int)rb(b, 3) : 11 + (int)rb(b, 7);
                int val = c == 16 ? prev : 0;
                if (i + rep > n)
                    ok = false;
                while (ok && rep--)
                    len[i++] = (uint8_t)val;
            }
        }
        huff_free(&lh);
    }
    ok = ok && huff_build(h, len, n);
    rt_free(len);
    return ok;
}

static uint32_t lz_value(Bits *b, int prefix)
{
    if (prefix < 4)
        return (uint32_t)prefix + 1;
    int extra = (prefix - 2) >> 1;
    uint32_t offset = (uint32_t)(2 + (prefix & 1)) << extra;
    return offset + rb(b, extra) + 1;
}

static const int8_t dist_map[120][2] = {
    { 0, 1 },  { 1, 0 },  { 1, 1 },  { -1, 1 }, { 0, 2 },  { 2, 0 },  { 1, 2 },  { -1, 2 }, { 2, 1 },  { -2, 1 },
    { 2, 2 },  { -2, 2 }, { 0, 3 },  { 3, 0 },  { 1, 3 },  { -1, 3 }, { 3, 1 },  { -3, 1 }, { 2, 3 },  { -2, 3 },
    { 3, 2 },  { -3, 2 }, { 0, 4 },  { 4, 0 },  { 1, 4 },  { -1, 4 }, { 4, 1 },  { -4, 1 }, { 3, 3 },  { -3, 3 },
    { 2, 4 },  { -2, 4 }, { 4, 2 },  { -4, 2 }, { 0, 5 },  { 3, 4 },  { -3, 4 }, { 4, 3 },  { -4, 3 }, { 5, 0 },
    { 1, 5 },  { -1, 5 }, { 5, 1 },  { -5, 1 }, { 2, 5 },  { -2, 5 }, { 5, 2 },  { -5, 2 }, { 4, 4 },  { -4, 4 },
    { 3, 5 },  { -3, 5 }, { 5, 3 },  { -5, 3 }, { 0, 6 },  { 6, 0 },  { 1, 6 },  { -1, 6 }, { 6, 1 },  { -6, 1 },
    { 2, 6 },  { -2, 6 }, { 6, 2 },  { -6, 2 }, { 4, 5 },  { -4, 5 }, { 5, 4 },  { -5, 4 }, { 3, 6 },  { -3, 6 },
    { 6, 3 },  { -6, 3 }, { 0, 7 },  { 7, 0 },  { 1, 7 },  { -1, 7 }, { 5, 5 },  { -5, 5 }, { 7, 1 },  { -7, 1 },
    { 4, 6 },  { -4, 6 }, { 6, 4 },  { -6, 4 }, { 2, 7 },  { -2, 7 }, { 7, 2 },  { -7, 2 }, { 3, 7 },  { -3, 7 },
    { 7, 3 },  { -7, 3 }, { 5, 6 },  { -5, 6 }, { 6, 5 },  { -6, 5 }, { 8, 0 },  { 4, 7 },  { -4, 7 }, { 7, 4 },
    { -7, 4 }, { 8, 1 },  { 8, 2 },  { 6, 6 },  { -6, 6 }, { 8, 3 },  { 5, 7 },  { -5, 7 }, { 7, 5 },  { -7, 5 },
    { 8, 4 },  { 6, 7 },  { -6, 7 }, { 7, 6 },  { -7, 6 }, { 8, 5 },  { 7, 7 },  { -7, 7 }, { 8, 6 },  { 8, 7 },
};

static uint32_t *decode_image(Vp8l *v, uint32_t w, uint32_t h, bool main);

// An entropy-coded image of w x h (with meta prefix codes when main): ARGB pixels
static uint32_t *decode_image(Vp8l *v, uint32_t w, uint32_t h, bool main)
{
    Bits *b = &v->b;
    if (!w || !h || (uint64_t)w * h > MAX_PIXELS) {
        v->bad = true;
        return NULL;
    }
    int cache_bits = 0;
    if (rb(b, 1)) {
        cache_bits = (int)rb(b, 4);
        if (cache_bits < 1 || cache_bits > 11) {
            v->bad = true;
            return NULL;
        }
    }
    uint32_t *entropy = NULL, ew = 0;
    int pbits = 0, groups = 1;
    if (main && rb(b, 1)) {
        pbits = (int)rb(b, 3) + 2;
        ew = (w + (1u << pbits) - 1) >> pbits;
        uint32_t eh = (h + (1u << pbits) - 1) >> pbits;
        entropy = decode_image(v, ew, eh, false);
        if (!entropy)
            return NULL;
        for (size_t i = 0; i < (size_t)ew * eh; i++) {
            int g = (int)(entropy[i] >> 8 & 0xffff);
            groups = RT_MAX(groups, g + 1);
        }
    }
    int cache_size = cache_bits ? 1 << cache_bits : 0;
    Huff *codes = rt_alloc((size_t)groups * 5 * sizeof(Huff));
    uint32_t *cache = cache_size ? rt_alloc((size_t)cache_size * 4) : NULL;
    uint32_t *px = rt_alloc((size_t)w * h * 4);
    bool ok = codes && px && (!cache_size || cache);
    static const int sizes[5] = { 256 + 24, 256, 256, 256, 40 };
    for (int g = 0; ok && g < groups; g++)
        for (int k = 0; ok && k < 5; k++)
            ok = read_code(v, &codes[g * 5 + k], sizes[k] + (k ? 0 : cache_size));
    size_t total = (size_t)w * h, pos = 0;
    uint32_t x = 0, y = 0;
    while (ok && pos < total) {
        const Huff *c = codes;
        if (entropy)
            c = codes + 5 * (entropy[(y >> pbits) * ew + (x >> pbits)] >> 8 & 0xffff);
        int s = decode(b, &c[0]);
        if (s < 0) {
            ok = false;
        } else if (s < 256) {
            int r = decode(b, &c[1]), bl = decode(b, &c[2]), a = decode(b, &c[3]);
            if (r < 0 || bl < 0 || a < 0) {
                ok = false;
                break;
            }
            uint32_t argb = (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)s << 8 | (uint32_t)bl;
            px[pos++] = argb;
            if (cache)
                cache[(0x1e35a7bdu * argb) >> (32 - cache_bits)] = argb;
            if (++x == w)
                x = 0, y++;
        } else if (s < 256 + 24) {
            uint32_t len = lz_value(b, s - 256);
            int ds = decode(b, &c[4]);
            if (ds < 0) {
                ok = false;
                break;
            }
            uint32_t code = lz_value(b, ds);
            int64_t dist;
            if (code > 120) {
                dist = (int64_t)code - 120;
            } else {
                dist = dist_map[code - 1][0] + (int64_t)dist_map[code - 1][1] * w;
                if (dist < 1)
                    dist = 1;
            }
            if ((size_t)dist > pos) {
                ok = false;
                break;
            }
            for (uint32_t i = 0; i < len && pos < total; i++) {
                uint32_t argb = px[pos - (size_t)dist];
                px[pos++] = argb;
                if (cache)
                    cache[(0x1e35a7bdu * argb) >> (32 - cache_bits)] = argb;
                if (++x == w)
                    x = 0, y++;
            }
        } else {
            int idx = s - 280;
            if (idx >= cache_size) {
                ok = false;
                break;
            }
            px[pos++] = cache[idx];
            if (++x == w)
                x = 0, y++;
        }
        if (overrun(b))
            ok = false;
    }
    for (int g = 0; codes && g < groups * 5; g++)
        huff_free(&codes[g]);
    rt_free(codes);
    rt_free(cache);
    rt_free(entropy);
    if (!ok) {
        v->bad = true;
        if (px && pos) // what decoded before the damage, the rest transparent black
            return px;
        rt_free(px);
        return NULL;
    }
    return px;
}

typedef struct Transform {
    int type, bits;
    uint32_t xsize; // the width the transform's output has
    uint32_t *data;
    int size;       // the colour table's
} Transform;

static uint8_t avg2(uint8_t a, uint8_t b) { return (uint8_t)((a + b) / 2); }

static uint32_t average2(uint32_t a, uint32_t b)
{
    uint32_t r = 0;
    for (int c = 0; c < 32; c += 8)
        r |= (uint32_t)avg2((uint8_t)(a >> c), (uint8_t)(b >> c)) << c;
    return r;
}

static int clamp255(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static uint32_t predict(int mode, uint32_t L, uint32_t T, uint32_t TR, uint32_t TL)
{
    switch (mode) {
    case 1: return L;
    case 2: return T;
    case 3: return TR;
    case 4: return TL;
    case 5: return average2(average2(L, TR), T);
    case 6: return average2(L, TL);
    case 7: return average2(L, T);
    case 8: return average2(TL, T);
    case 9: return average2(T, TR);
    case 10: return average2(average2(L, TL), average2(T, TR));
    case 11: { // Select: whichever of left and top is nearer the gradient's estimate
        int pl = 0, pt = 0;
        for (int c = 0; c < 32; c += 8) {
            int l = (int)(L >> c & 255), t = (int)(T >> c & 255), tl = (int)(TL >> c & 255), p = l + t - tl;
            pl += p > l ? p - l : l - p;
            pt += p > t ? p - t : t - p;
        }
        return pl < pt ? L : T;
    }
    case 12: {
        uint32_t r = 0;
        for (int c = 0; c < 32; c += 8)
            r |= (uint32_t)clamp255((int)(L >> c & 255) + (int)(T >> c & 255) - (int)(TL >> c & 255)) << c;
        return r;
    }
    case 13: {
        uint32_t a = average2(L, T), r = 0;
        for (int c = 0; c < 32; c += 8) {
            int x = (int)(a >> c & 255), y = (int)(TL >> c & 255);
            r |= (uint32_t)clamp255(x + (x - y) / 2) << c;
        }
        return r;
    }
    default: return 0xff000000u; // 0 (and the unused 14, 15)
    }
}

static uint32_t add_pixels(uint32_t a, uint32_t b)
{
    uint32_t ag = (a & 0xff00ff00u) + (b & 0xff00ff00u), rb_ = (a & 0x00ff00ffu) + (b & 0x00ff00ffu);
    return (ag & 0xff00ff00u) | (rb_ & 0x00ff00ffu);
}

// Undo one transform: px (of the transform's input width) into the transform's output (returned; px freed if replaced)
static uint32_t *undo(const Transform *t, uint32_t *px, uint32_t in_w, uint32_t h)
{
    uint32_t w = t->xsize;
    if (t->type == 0) { // predictor
        uint32_t bw = (w + (1u << t->bits) - 1) >> t->bits;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint32_t *p = &px[(size_t)y * w + x], pred;
                if (!y)
                    pred = x ? p[-1] : 0xff000000u;
                else if (!x)
                    pred = p[-(ptrdiff_t)w];
                else // (TR at the right edge: the row's first pixel, which is where memory has it)
                    pred = predict((int)(t->data[(y >> t->bits) * bw + (x >> t->bits)] >> 8 & 15), p[-1],
                                   p[-(ptrdiff_t)w], p[-(ptrdiff_t)w + 1], p[-(ptrdiff_t)w - 1]);
                *p = add_pixels(*p, pred);
            }
        return px;
    }
    if (t->type == 1) { // colour
        uint32_t bw = (w + (1u << t->bits) - 1) >> t->bits;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint32_t cte = t->data[(y >> t->bits) * bw + (x >> t->bits)], *p = &px[(size_t)y * w + x];
                int8_t g2r = (int8_t)(cte & 255), g2b = (int8_t)(cte >> 8 & 255), r2b = (int8_t)(cte >> 16 & 255);
                int8_t g = (int8_t)(*p >> 8 & 255);
                int r = (int)(*p >> 16 & 255), b = (int)(*p & 255);
                r += (g2r * g) >> 5;
                b += (g2b * g) >> 5;
                b += (r2b * (int8_t)(r & 255)) >> 5;
                *p = (*p & 0xff00ff00u) | (uint32_t)(r & 255) << 16 | (uint32_t)(b & 255);
            }
        return px;
    }
    if (t->type == 2) { // subtract green
        for (size_t i = 0; i < (size_t)w * h; i++) {
            uint32_t g = px[i] >> 8 & 255;
            uint32_t r = ((px[i] >> 16) + g) & 255, b = (px[i] + g) & 255;
            px[i] = (px[i] & 0xff00ff00u) | r << 16 | b;
        }
        return px;
    }
    // colour indexing: the indices (packed in green, in_w wide) through the table, w wide
    uint32_t *out = rt_alloc((size_t)w * h * 4);
    if (!out)
        return px;
    int per = 1 << t->bits, bits_per = 8 >> t->bits;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t g = px[(size_t)y * in_w + (x >> t->bits)] >> 8 & 255;
            uint32_t idx = per > 1 ? g >> (bits_per * (int)(x & (uint32_t)(per - 1))) & ((1u << bits_per) - 1) : g;
            out[(size_t)y * w + x] = (int)idx < t->size ? t->data[idx] : 0;
        }
    rt_free(px);
    return out;
}

// An image-stream (transforms, then the main entropy-coded picture) of w x h: ARGB, the transforms undone
static uint32_t *image_stream(Vp8l *v, uint32_t w, uint32_t h)
{
    Transform t[4];
    int nt = 0;
    bool seen[4] = { 0 };
    uint32_t xsize = w;
    while (!v->bad && rb(&v->b, 1)) {
        int type = (int)rb(&v->b, 2);
        if (seen[type] || nt == 4) {
            v->bad = true;
            break;
        }
        seen[type] = true;
        Transform *tr = &t[nt++];
        memset(tr, 0, sizeof(*tr));
        tr->type = type;
        tr->xsize = xsize;
        if (type == 0 || type == 1) {
            tr->bits = (int)rb(&v->b, 3) + 2;
            uint32_t bw = (xsize + (1u << tr->bits) - 1) >> tr->bits, bh = (h + (1u << tr->bits) - 1) >> tr->bits;
            tr->data = decode_image(v, bw, bh, false);
        } else if (type == 3) {
            tr->size = (int)rb(&v->b, 8) + 1;
            tr->data = decode_image(v, (uint32_t)tr->size, 1, false);
            for (int i = 1; tr->data && i < tr->size; i++) // delta-coded, each channel on its own
                tr->data[i] = add_pixels(tr->data[i], tr->data[i - 1]);
            tr->bits = tr->size <= 2 ? 3 : tr->size <= 4 ? 2 : tr->size <= 16 ? 1 : 0;
            xsize = (xsize + (1u << tr->bits) - 1) >> tr->bits;
        }
        if (type != 2 && !tr->data)
            v->bad = true;
    }
    uint32_t *px = v->bad ? NULL : decode_image(v, xsize, h, true);
    for (int i = nt - 1; px && i >= 0; i--) {
        uint32_t in_w = t[i].type == 3 ? (t[i].xsize + (1u << t[i].bits) - 1) >> t[i].bits : t[i].xsize;
        px = undo(&t[i], px, in_w, h);
    }
    for (int i = 0; i < nt; i++)
        rt_free(t[i].data);
    return px;
}

// ---------------------------------------------------------------------------
// Frames

static bool vp8l_frame(WebP *wp, const uint8_t *d, uint32_t n, uint32_t w, uint32_t h, uint8_t *rgba)
{
    if (n < 5 || d[0] != 0x2f)
        return false;
    uint32_t bits = le32(d + 1);
    uint32_t iw = (bits & 0x3fff) + 1, ih = (bits >> 14 & 0x3fff) + 1;
    if (iw != w || ih != h || (bits >> 29) != 0)
        return false;
    Vp8l v = { { d + 5, n - 5, 0, 0, 0, false }, false };
    uint32_t *px = image_stream(&v, w, h);
    if (!px)
        return false;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint32_t p = px[i];
        rgba[4 * i] = (uint8_t)(p >> 16), rgba[4 * i + 1] = (uint8_t)(p >> 8), rgba[4 * i + 2] = (uint8_t)p;
        rgba[4 * i + 3] = (uint8_t)(p >> 24);
    }
    rt_free(px);
    wp->damaged |= v.bad;
    return true;
}

// An ALPH chunk into the alpha of rgba
static void alpha_plane(WebP *wp, const uint8_t *d, uint32_t n, uint32_t w, uint32_t h, uint8_t *rgba)
{
    if (!n)
        return;
    int comp = d[0] & 3, filter = d[0] >> 2 & 3;
    size_t count = (size_t)w * h;
    uint8_t *a = rt_alloc(count);
    if (!a)
        return;
    if (comp == 0) {
        memcpy(a, d + 1, RT_MIN(count, (size_t)n - 1));
        if (n - 1 < count)
            wp->damaged = true;
    } else if (comp == 1) {
        Vp8l v = { { d + 1, n - 1, 0, 0, 0, false }, false };
        uint32_t *px = image_stream(&v, w, h);
        for (size_t i = 0; px && i < count; i++)
            a[i] = (uint8_t)(px[i] >> 8);
        rt_free(px);
        wp->damaged |= v.bad || !px;
    } else {
        memset(a, 255, count);
        filter = 0;
    }
    for (uint32_t y = 0; filter && y < h; y++) // undo the filter: each value plus its predictor
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = a + (size_t)y * w + x;
            int pred;
            if (!x && !y)
                pred = 0;
            else if (!y)
                pred = p[-1];
            else if (!x)
                pred = p[-(ptrdiff_t)w];
            else if (filter == 1)
                pred = p[-1];
            else if (filter == 2)
                pred = p[-(ptrdiff_t)w];
            else
                pred = clamp255(p[-1] + p[-(ptrdiff_t)w] - p[-(ptrdiff_t)w - 1]);
            *p = (uint8_t)(*p + pred);
        }
    for (size_t i = 0; i < count; i++)
        rgba[4 * i + 3] = a[i];
    rt_free(a);
}

// A lossy frame: BT.601 limited range, chroma interpolated between the nearest samples (sited in the middle)
static bool vp8_frame(WebP *wp, const uint8_t *d, uint32_t n, uint32_t w, uint32_t h, uint8_t *rgba)
{
    if (!wp->vp8 && !(wp->vp8 = vp8_create()))
        return false;
    vp8_reset(wp->vp8);
    Vp8Image im;
    if (vp8_decode(wp->vp8, d, n, &im) != VP8_SHOWN || im.width != (int)w || im.height != (int)h)
        return false;
    int cw = (im.width + 1) / 2, ch = (im.height + 1) / 2;
    for (uint32_t y = 0; y < h; y++) {
        // chroma rows: the pixel row's position in chroma, (y - 0.5) / 2: the two nearest rows, weights 3:1
        int y0 = y ? ((int)y - 1) / 2 : 0, y1 = RT_MIN((int)(y + 1) / 2, ch - 1);
        int wy1 = y == 0 ? 0 : (y & 1) ? 1 : 3; // (out of 4, for row y1)
        if (y == 0)
            y1 = 0;
        const uint8_t *Y = im.plane[0] + (size_t)y * im.stride[0];
        for (uint32_t x = 0; x < w; x++) {
            int x0 = x ? ((int)x - 1) / 2 : 0, x1 = RT_MIN((int)(x + 1) / 2, cw - 1);
            int wx1 = x == 0 ? 0 : (x & 1) ? 1 : 3;
            if (x == 0)
                x1 = 0;
            int c[2];
            for (int k = 0; k < 2; k++) {
                const uint8_t *r0 = im.plane[1 + k] + (size_t)y0 * im.stride[1 + k];
                const uint8_t *r1 = im.plane[1 + k] + (size_t)y1 * im.stride[1 + k];
                int top = r0[x0] * (4 - wx1) + r0[x1] * wx1, bottom = r1[x0] * (4 - wx1) + r1[x1] * wx1;
                c[k] = (top * (4 - wy1) + bottom * wy1 + 8) >> 4;
            }
            float yy = 1.164f * (float)(Y[x] - 16), u = (float)(c[0] - 128), v = (float)(c[1] - 128);
            float r = yy + 1.596f * v, g = yy - 0.391f * u - 0.813f * v, b = yy + 2.018f * u;
            uint8_t *o = rgba + ((size_t)y * w + x) * 4;
            o[0] = (uint8_t)clamp255((int)(r + 0.5f + (r < 0 ? -1.0f : 0.0f)));
            o[1] = (uint8_t)clamp255((int)(g + 0.5f + (g < 0 ? -1.0f : 0.0f)));
            o[2] = (uint8_t)clamp255((int)(b + 0.5f + (b < 0 ? -1.0f : 0.0f)));
            o[3] = 255;
        }
    }
    return true;
}

// Frame i decoded on its own: RGBA (rt_alloc'd)
static uint8_t *decode_frame(WebP *wp, int i)
{
    const WFrame *f = &wp->f[i];
    uint8_t *rgba = rt_alloc((size_t)f->w * f->h * 4);
    if (!rgba)
        return NULL;
    bool ok;
    if (f->vp8l) {
        ok = vp8l_frame(wp, f->vp8l, f->vp8l_size, f->w, f->h, rgba);
    } else {
        ok = vp8_frame(wp, f->vp8, f->vp8_size, f->w, f->h, rgba);
        if (ok && f->alph)
            alpha_plane(wp, f->alph, f->alph_size, f->w, f->h, rgba);
    }
    if (!ok) {
        wp->damaged = true;
        rt_free(rgba);
        return NULL;
    }
    return rgba;
}

bool webp_frame_yuv(WebP *wp, int i, uint8_t **out, size_t *len)
{
    *out = NULL;
    *len = 0;
    const WFrame *f = &wp->f[i];
    if (!f->vp8 || (!wp->vp8 && !(wp->vp8 = vp8_create())))
        return false;
    vp8_reset(wp->vp8);
    Vp8Image im;
    if (vp8_decode(wp->vp8, f->vp8, f->vp8_size, &im) != VP8_SHOWN)
        return false;
    size_t w = (size_t)im.width, h = (size_t)im.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    uint8_t *o = rt_alloc(8 + w * h + 2 * cw * ch);
    if (!o)
        return false;
    uint32_t head[2] = { (uint32_t)w, (uint32_t)h };
    memcpy(o, head, 8);
    size_t at = 8;
    for (int k = 0; k < 3; k++) {
        size_t pw = k ? cw : w, ph = k ? ch : h;
        for (size_t y = 0; y < ph; y++, at += pw)
            memcpy(o + at, im.plane[k] + y * (size_t)im.stride[k], pw);
    }
    *out = o;
    *len = at;
    return true;
}

uint8_t *webp_frame_alone(WebP *wp, int i, uint32_t *x, uint32_t *y, uint32_t *fw, uint32_t *fh)
{
    *x = wp->f[i].x, *y = wp->f[i].y, *fw = wp->f[i].w, *fh = wp->f[i].h;
    return decode_frame(wp, i);
}

const uint8_t *webp_next(WebP *wp, int *delay_ms)
{
    size_t px = (size_t)wp->w * wp->h * 4;
    if (wp->next == 0)
        memset(wp->canvas, 0, px);
    else if (wp->f[wp->next - 1].dispose) { // the frame before cleared (to transparent, as browsers do)
        const WFrame *p = &wp->f[wp->next - 1];
        for (uint32_t y = p->y; y < p->y + p->h && y < wp->h; y++)
            if (p->x < wp->w)
                memset(wp->canvas + ((size_t)y * wp->w + p->x) * 4, 0, (size_t)RT_MIN(p->w, wp->w - p->x) * 4);
    }
    const WFrame *f = &wp->f[wp->next];
    uint8_t *rgba = decode_frame(wp, wp->next);
    if (!rgba && wp->count == 1)
        return NULL;
    for (uint32_t y = 0; rgba && y < f->h && f->y + y < wp->h; y++)
        for (uint32_t x = 0; x < f->w && f->x + x < wp->w; x++) {
            const uint8_t *s = rgba + ((size_t)y * f->w + x) * 4;
            uint8_t *d = wp->canvas + ((size_t)(f->y + y) * wp->w + f->x + x) * 4;
            if (!f->blend || s[3] == 255 || !d[3]) {
                memcpy(d, s, 4);
                continue;
            }
            // alpha-blending, straight alpha: A = sA + dA (1 - sA), RGB weighted by each's share
            uint32_t sa = s[3], da = d[3], dw = da * (255 - sa); // dst's weight, x 255
            uint32_t ba = sa * 255 + dw;                         // blended alpha, x 255
            if (!ba) {
                memset(d, 0, 4);
                continue;
            }
            for (int c = 0; c < 3; c++)
                d[c] = (uint8_t)((s[c] * sa * 255 + d[c] * dw + ba / 2) / ba);
            d[3] = (uint8_t)((ba + 127) / 255);
        }
    rt_free(rgba);
    memcpy(wp->out, wp->canvas, px);
    *delay_ms = f->duration <= 10 ? 100 : f->duration;
    wp->next = (wp->next + 1) % wp->count;
    return wp->out;
}

// ---------------------------------------------------------------------------
// The container

void webp_close(WebP *wp)
{
    if (!wp)
        return;
    vp8_destroy(wp->vp8);
    rt_free(wp->f);
    rt_free(wp->canvas);
    rt_free(wp->out);
    rt_free(wp);
}

static bool add_frame(WebP *wp, int *cap, const WFrame *f)
{
    if (wp->count == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        WFrame *nf = rt_realloc(wp->f, (size_t)*cap * sizeof(WFrame));
        if (!nf)
            return false;
        wp->f = nf;
    }
    wp->f[wp->count++] = *f;
    return true;
}

// The picture chunks in [p, end): ALPH, VP8 or VP8L into f; false if none
static bool picture_chunks(const uint8_t *p, const uint8_t *end, WFrame *f)
{
    while (end - p >= 8) {
        uint32_t size = le32(p + 4);
        const uint8_t *d = p + 8;
        if (size > (size_t)(end - d))
            size = (uint32_t)(end - d);
        if (!memcmp(p, "ALPH", 4))
            f->alph = d, f->alph_size = size;
        else if (!memcmp(p, "VP8 ", 4))
            f->vp8 = d, f->vp8_size = size;
        else if (!memcmp(p, "VP8L", 4))
            f->vp8l = d, f->vp8l_size = size;
        p = d + size + (size & 1);
    }
    return f->vp8 || f->vp8l;
}

// The size a VP8 or VP8L picture says it has
static bool picture_size(const WFrame *f, uint32_t *w, uint32_t *h)
{
    if (f->vp8l) {
        if (f->vp8l_size < 5 || f->vp8l[0] != 0x2f)
            return false;
        uint32_t bits = le32(f->vp8l + 1);
        *w = (bits & 0x3fff) + 1, *h = (bits >> 14 & 0x3fff) + 1;
        return true;
    }
    int iw, ih;
    if (!vp8_key_frame_size(f->vp8, f->vp8_size, &iw, &ih))
        return false;
    *w = (uint32_t)iw, *h = (uint32_t)ih;
    return true;
}

WebP *webp_open(const uint8_t *data, size_t size, char *err, size_t errcap)
{
    if (size < 20 || memcmp(data, "RIFF", 4) || memcmp(data + 8, "WEBP", 4)) {
        rt_strcpy(err, errcap, "not a WebP");
        return NULL;
    }
    WebP *wp = rt_alloc(sizeof(*wp));
    if (!wp)
        return NULL;
    wp->d = data;
    wp->n = size;
    size_t riff_end = RT_MIN(size, (size_t)le32(data + 4) + 8);
    const uint8_t *p = data + 12, *end = data + riff_end;
    int cap = 0;
    bool extended = false, animated = false;
    WFrame still = { 0 };
    while (end - p >= 8) {
        uint32_t csize = le32(p + 4);
        const uint8_t *d = p + 8;
        if (csize > (size_t)(end - d)) {
            csize = (uint32_t)(end - d);
            wp->damaged = true;
        }
        if (!memcmp(p, "VP8X", 4) && csize >= 10) {
            extended = true;
            animated = (d[0] & 0x02) != 0;
            wp->w = le24(d + 4) + 1;
            wp->h = le24(d + 7) + 1;
        } else if (!memcmp(p, "ANMF", 4) && csize >= 16) {
            WFrame f = { 0 };
            f.x = le24(d) * 2, f.y = le24(d + 3) * 2;
            f.w = le24(d + 6) + 1, f.h = le24(d + 9) + 1;
            f.duration = (int)le24(d + 12);
            f.blend = !(d[15] & 2), f.dispose = (d[15] & 1) != 0;
            uint32_t pw, ph;
            if (picture_chunks(d + 16, d + csize, &f) && picture_size(&f, &pw, &ph) && pw == f.w && ph == f.h)
                add_frame(wp, &cap, &f);
            else
                wp->damaged = true;
        } else if (!memcmp(p, "ALPH", 4)) {
            still.alph = d, still.alph_size = csize;
        } else if (!memcmp(p, "VP8 ", 4)) {
            still.vp8 = d, still.vp8_size = csize;
        } else if (!memcmp(p, "VP8L", 4)) {
            still.vp8l = d, still.vp8l_size = csize;
        }
        p = d + csize + (csize & 1);
    }
    if (!wp->count && (still.vp8 || still.vp8l)) { // a still (or an animation flag without frames)
        uint32_t pw, ph;
        if (picture_size(&still, &pw, &ph)) {
            if (still.vp8l)
                still.alph = NULL; // (alpha is in the lossless picture itself)
            still.w = pw, still.h = ph;
            if (!extended || !wp->w)
                wp->w = pw, wp->h = ph;
            add_frame(wp, &cap, &still);
        }
    }
    (void)animated;
    if (!wp->count || !wp->w || !wp->h || (uint64_t)wp->w * wp->h > MAX_PIXELS) {
        rt_strcpy(err, errcap, !wp->count ? "no picture in it" : "too big a canvas");
        webp_close(wp);
        return NULL;
    }
    wp->canvas = rt_alloc((size_t)wp->w * wp->h * 4);
    wp->out = rt_alloc((size_t)wp->w * wp->h * 4);
    if (!wp->canvas || !wp->out) {
        rt_strcpy(err, errcap, "out of memory");
        webp_close(wp);
        return NULL;
    }
    return wp;
}
