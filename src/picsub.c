// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// picsub.c - picture subtitles: DVD subpicture units and Blu-ray presentation graphics. See picsub.h.
//
// DVD subpicture unit (big-endian): its size (2), where its first display control sequence is (2), the picture's
// run-length codes, then the sequences: a delay (2: 1024 ticks of 90 kHz each) and where the next is (2; its own
// place: the last), then commands until 0xFF: 0x00 forced start, 0x01 start, 0x02 stop, 0x03 the four colours'
// palette entries and 0x04 their contrasts (2 bytes: emphasis 2, emphasis 1, pattern, background, a nibble each),
// 0x05 the area (x1, x2, y1, y2: 12 bits each, inclusive), 0x06 where the top and bottom fields' codes start (2+2),
// 0x07 contrast changes (their length (2), passed over). The codes are nibbles, each line of a field to its end:
// 1-3 nibbles 01xx..11xx (runs 1-3), 0001xxxx-0011xxxx (4-15), 000001xxxxxx.. (16-63), 0000 0001-1111 xxxx xx
// (64-255), and 0000 0000 0000 00cc: to the end of the line; the two low bits are the colour; a line ends on a byte.
//
// PGS segment: its type (1), length (2), body. 0x16 presentation composition: the video's width and height (2+2),
// frame rate (1), composition number (2), state (1: 0x80 an epoch starts), palette update (1: 0x80), palette (1),
// objects (1), each: object (2), window (1), flags (1: 0x80 cropped, 0x40 forced), x, y (2+2), when cropped its
// rectangle (x, y, w, h: 2 each). 0x17 windows (passed over). 0x14 palette: its id (1), version (1), then 5 bytes
// an entry: index, Y, Cr, Cb, alpha. 0x15 object: its id (2), version (1), sequence (1: 0x80 first, 0x40 last),
// when first the data's length (3, with the size) and width and height (2+2), then run-length codes: a byte
// other than 0 is a pixel; 0 then 0: the line ends; 00LLLLLL a run of colour 0, 01LLLLLL LLLLLLLL a longer one,
// 10LLLLLL CCCCCCCC a run of colour C, 11LLLLLL LLLLLLLL CCCCCCCC a longer one. 0x80 ends the display set.
#include "picsub.h"

#define MAX_SIDE 4096

void subimage_free(SubImage *img)
{
    rt_free(img->pixels);
    memset(img, 0, sizeof(*img));
}

static int clamp8(int v)
{
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

uint32_t picsub_rgb(int y, int cb, int cr, bool bt709)
{
    int c = (y - 16) * 298, d = cb - 128, e = cr - 128, r, g, b; // 1.164 * 256
    if (bt709) {
        r = (c + 459 * e + 128) >> 8;
        g = (c - 55 * d - 136 * e + 128) >> 8;
        b = (c + 541 * d + 128) >> 8;
    } else {
        r = (c + 409 * e + 128) >> 8;
        g = (c - 100 * d - 208 * e + 128) >> 8;
        b = (c + 516 * d + 128) >> 8;
    }
    return (uint32_t)clamp8(r) << 16 | (uint32_t)clamp8(g) << 8 | (uint32_t)clamp8(b);
}

static uint32_t premul(uint32_t rgb, int a)
{
    uint32_t r = (rgb >> 16 & 255) * (uint32_t)a / 255, g = (rgb >> 8 & 255) * (uint32_t)a / 255, b = (rgb & 255) * (uint32_t)a / 255;
    return (uint32_t)a << 24 | r << 16 | g << 8 | b;
}

// The picture (w x h at x, y) without its clear edges into img; false if nothing in it shows. Takes px.
static bool finish(SubImage *img, uint32_t *px, int x, int y, int w, int h)
{
    int x0 = w, x1 = -1, y0 = h, y1 = -1;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if (px[(size_t)j * w + i] >> 24) {
                x0 = RT_MIN(x0, i), x1 = RT_MAX(x1, i);
                y0 = RT_MIN(y0, j), y1 = RT_MAX(y1, j);
            }
    if (x1 < 0) {
        rt_free(px);
        return false;
    }
    int cw = x1 - x0 + 1, ch = y1 - y0 + 1;
    if (cw != w || ch != h) {
        for (int j = 0; j < ch; j++)
            memmove(px + (size_t)j * cw, px + (size_t)(j + y0) * w + x0, (size_t)cw * 4);
    }
    img->x = x + x0;
    img->y = y + y0;
    img->w = cw;
    img->h = ch;
    img->pixels = px;
    uint32_t hash = 2166136261u;
    int head[4] = { img->x, img->y, cw, ch };
    for (int i = 0; i < 4; i++)
        hash = (hash ^ (uint32_t)head[i]) * 16777619u;
    for (size_t i = 0, n = (size_t)cw * ch; i < n; i++)
        hash = (hash ^ px[i]) * 16777619u;
    img->hash = hash;
    return true;
}

// ---------------------------------------------------------------------------
// DVD subpicture units

static bool word_ci(const char *p, const char *e, const char *w)
{
    for (; *w; p++, w++)
        if (p >= e || (*p | 32) != *w)
            return false;
    return true;
}

static const char *skip_blank(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == ','))
        p++;
    return p;
}

static int read_dec(const char **p, const char *e)
{
    bool neg = *p < e && **p == '-';
    if (neg)
        (*p)++;
    int v = 0;
    while (*p < e && **p >= '0' && **p <= '9' && v < 100000)
        v = v * 10 + (*(*p)++ - '0');
    return neg ? -v : v;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

void spu_setup_parse(SpuSetup *s, const char *text, size_t n)
{
    const char *p = text, *end = text + n;
    while (p < end) {
        const char *line = p;
        while (p < end && *p != '\n' && *p != '\r')
            p++;
        const char *le = p;
        while (p < end && (*p == '\n' || *p == '\r'))
            p++;
        const char *q = skip_blank(line, le);
        if (word_ci(q, le, "size:")) {
            q = skip_blank(q + 5, le);
            int w = read_dec(&q, le);
            if (q < le && (*q | 32) == 'x')
                q++;
            int h = read_dec(&q, le);
            if (w > 0 && h > 0 && w <= MAX_SIDE && h <= MAX_SIDE)
                s->width = w, s->height = h;
        } else if (word_ci(q, le, "org:")) {
            q = skip_blank(q + 4, le);
            s->org_x = read_dec(&q, le);
            q = skip_blank(q, le);
            s->org_y = read_dec(&q, le);
        } else if (word_ci(q, le, "palette:")) {
            q = q + 8;
            int k = 0;
            while (k < 16) {
                q = skip_blank(q, le);
                uint32_t v = 0;
                int digits = 0;
                for (int d; q < le && (d = hex_digit(*q)) >= 0 && digits < 8; q++, digits++)
                    v = v << 4 | (uint32_t)d;
                if (!digits)
                    break;
                s->palette[k++] = v & 0xffffff;
            }
            s->have_palette = k == 16;
        }
    }
}

typedef struct Nibbles {
    const uint8_t *d;
    uint32_t pos, end; // in nibbles
} Nibbles;

static int nibble(Nibbles *r)
{
    if (r->pos >= r->end)
        return -1;
    uint8_t b = r->d[r->pos >> 1];
    return (r->pos++ & 1) ? b & 15 : b >> 4;
}

// One field's lines (every other, from `first`) of colours 0-3
static void spu_field(Nibbles *r, uint8_t *idx, int w, int h, int first)
{
    for (int y = first; y < h; y += 2) {
        uint8_t *row = idx + (size_t)y * w;
        for (int x = 0; x < w;) {
            int v = nibble(r);
            for (int k = 0; v >= 0 && k < 3 && v < (4 << (2 * k)); k++) { // under 0x4, 0x10, 0x40: a nibble more
                int more = nibble(r);
                v = more < 0 ? -1 : v << 4 | more;
            }
            if (v < 0)
                return;
            int run = v >> 2;
            if (!run || run > w - x)
                run = w - x;
            memset(row + x, v & 3, (size_t)run);
            x += run;
        }
        r->pos = (r->pos + 1) & ~1u;
    }
}

bool spu_decode(const SpuSetup *s, const uint8_t *d, uint32_t n, SubImage *img, int64_t *start, int64_t *stop,
                bool *forced)
{
    memset(img, 0, sizeof(*img));
    *start = 0;
    *stop = -1;
    *forced = false;
    if (n < 4)
        return false;
    uint32_t size = RT_MIN((uint32_t)(d[0] << 8 | d[1]), n);
    uint32_t at = (uint32_t)(d[2] << 8 | d[3]);
    int colors = -1, contrast = -1, x1 = -1, x2 = -1, y1 = -1, y2 = -1;
    uint32_t off[2] = { 0, 0 };
    bool started = false, have_off = false;
    for (int seq = 0; seq < 64 && at + 4 <= size; seq++) {
        int64_t when = rt_muldiv64((int64_t)(d[at] << 8 | d[at + 1]) * 1024, HNS_PER_SEC, 90000);
        uint32_t next = (uint32_t)(d[at + 2] << 8 | d[at + 3]), p = at + 4;
        bool done = false;
        while (p < size && !done) {
            switch (d[p++]) {
            case 0x00:
                *forced = true;
                // fall through
            case 0x01:
                if (!started)
                    *start = when, started = true;
                break;
            case 0x02:
                if (*stop < 0)
                    *stop = when;
                break;
            case 0x03:
                if (p + 2 > size)
                    return false;
                colors = d[p] << 8 | d[p + 1];
                p += 2;
                break;
            case 0x04:
                if (p + 2 > size)
                    return false;
                contrast = d[p] << 8 | d[p + 1];
                p += 2;
                break;
            case 0x05:
                if (p + 6 > size)
                    return false;
                x1 = d[p] << 4 | d[p + 1] >> 4;
                x2 = (d[p + 1] & 15) << 8 | d[p + 2];
                y1 = d[p + 3] << 4 | d[p + 4] >> 4;
                y2 = (d[p + 4] & 15) << 8 | d[p + 5];
                p += 6;
                break;
            case 0x06:
                if (p + 4 > size)
                    return false;
                off[0] = (uint32_t)(d[p] << 8 | d[p + 1]);
                off[1] = (uint32_t)(d[p + 2] << 8 | d[p + 3]);
                have_off = true;
                p += 4;
                break;
            case 0x07: { // contrast changes within the area: passed over
                if (p + 2 > size)
                    return false;
                uint32_t len = (uint32_t)(d[p] << 8 | d[p + 1]);
                p += RT_MAX(len, 2u);
                break;
            }
            case 0xff:
                done = true;
                break;
            default:
                done = true; // unknown: the sequence can't be read further
                break;
            }
        }
        if (next <= at || next >= size)
            break;
        at = next;
    }
    if (*stop >= 0 && *stop <= *start)
        *stop = -1;
    if (x1 < 0 || x2 < x1 || y2 < y1 || !have_off || colors < 0 || x2 - x1 >= MAX_SIDE || y2 - y1 >= MAX_SIDE)
        return false;
    int w = x2 - x1 + 1, h = y2 - y1 + 1;
    uint8_t *idx = rt_alloc((size_t)w * h);
    uint32_t *px = idx ? rt_alloc((size_t)w * h * 4) : NULL;
    if (!px) {
        rt_free(idx);
        return false;
    }
    for (int f = 0; f < 2; f++) {
        Nibbles r = { d, off[f] * 2, size * 2 };
        if (off[f] < size)
            spu_field(&r, idx, w, h, f);
    }
    // the four colours: 0 background, 1 pattern, 2 emphasis 1, 3 emphasis 2
    static const uint32_t role[4] = { 0x000000, 0xffffff, 0x000000, 0x808080 }; // with no palette
    int pal_of[4] = { colors & 15, colors >> 4 & 15, colors >> 8 & 15, colors >> 12 & 15 };
    if (contrast < 0)
        contrast = 0xfff0; // all opaque but the background
    uint32_t col[4];
    for (int i = 0; i < 4; i++) {
        int a = (contrast >> (4 * i) & 15) * 17;
        col[i] = premul(s->have_palette ? s->palette[pal_of[i]] : role[i], a);
    }
    for (size_t i = 0, k = (size_t)w * h; i < k; i++)
        px[i] = col[idx[i] & 3];
    rt_free(idx);
    return finish(img, px, x1 + s->org_x, y1 + s->org_y, w, h);
}

// ---------------------------------------------------------------------------
// PGS

#define PGS_OBJECTS 64
#define PGS_COMPOSED 16

typedef struct PgsObject {
    int id;           // -1: free
    int w, h;
    uint8_t *rle;
    uint32_t len, cap, want;
    uint8_t *bitmap;  // w * h palette indices, once whole
} PgsObject;

typedef struct PgsComp {
    int object;
    bool cropped;
    int x, y, cx, cy, cw, ch;
} PgsComp;

struct Pgs {
    uint8_t pal[8][256][4]; // Y, Cr, Cb, alpha
    PgsObject obj[PGS_OBJECTS];
    // the display set being read
    bool have_pcs;
    int vw, vh, palette, ncomp;
    int64_t pts;
    PgsComp comp[PGS_COMPOSED];
};

static void pgs_clear(Pgs *p)
{
    memset(p->pal, 0, sizeof(p->pal));
    for (int i = 0; i < PGS_OBJECTS; i++) {
        rt_free(p->obj[i].rle);
        rt_free(p->obj[i].bitmap);
        memset(&p->obj[i], 0, sizeof(p->obj[i]));
        p->obj[i].id = -1;
    }
}

Pgs *pgs_create(void)
{
    Pgs *p = rt_alloc(sizeof(*p));
    if (p)
        pgs_clear(p);
    return p;
}

void pgs_destroy(Pgs *p)
{
    if (!p)
        return;
    pgs_clear(p);
    rt_free(p);
}

void pgs_reset(Pgs *p)
{
    pgs_clear(p);
    p->have_pcs = false;
}

static PgsObject *pgs_object(Pgs *p, int id, bool make)
{
    PgsObject *free_slot = NULL;
    for (int i = 0; i < PGS_OBJECTS; i++) {
        if (p->obj[i].id == id)
            return &p->obj[i];
        if (p->obj[i].id < 0 && !free_slot)
            free_slot = &p->obj[i];
    }
    if (make && free_slot)
        free_slot->id = id;
    return make ? free_slot : NULL;
}

// The object's run-length codes into its bitmap
static void pgs_decode(PgsObject *o)
{
    rt_free(o->bitmap);
    o->bitmap = NULL;
    if (o->w <= 0 || o->h <= 0 || o->w > MAX_SIDE || o->h > MAX_SIDE || !(o->bitmap = rt_alloc((size_t)o->w * o->h)))
        return;
    const uint8_t *d = o->rle, *e = o->rle + o->len;
    int x = 0, y = 0;
    while (d < e && y < o->h) {
        int c = *d++, run = 1;
        if (!c) {
            if (d >= e)
                break;
            int b = *d++;
            if (!b) { // the line ends
                x = 0;
                y++;
                continue;
            }
            run = b & 0x3f;
            if (b & 0x40) {
                if (d >= e)
                    break;
                run = run << 8 | *d++;
            }
            if (b & 0x80) {
                if (d >= e)
                    break;
                c = *d++;
            }
        }
        if (x + run > o->w)
            run = o->w - x;
        if (run > 0)
            memset(o->bitmap + (size_t)y * o->w + x, c, (size_t)run);
        x += RT_MAX(run, 0);
    }
}

static int be16(const uint8_t *d)
{
    return d[0] << 8 | d[1];
}

// The display set's objects into one picture
static bool pgs_compose(Pgs *p, SubImage *img)
{
    int x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
    PgsComp use[PGS_COMPOSED];
    PgsObject *objs[PGS_COMPOSED];
    int n = 0;
    for (int i = 0; i < p->ncomp; i++) {
        PgsComp c = p->comp[i];
        PgsObject *o = pgs_object(p, c.object, false);
        if (!o || !o->bitmap)
            continue;
        if (!c.cropped)
            c.cx = c.cy = 0, c.cw = o->w, c.ch = o->h;
        c.cx = RT_CLAMP(c.cx, 0, o->w);
        c.cy = RT_CLAMP(c.cy, 0, o->h);
        c.cw = RT_MIN(c.cw, o->w - c.cx);
        c.ch = RT_MIN(c.ch, o->h - c.cy);
        if (c.cw <= 0 || c.ch <= 0)
            continue;
        x0 = RT_MIN(x0, c.x), y0 = RT_MIN(y0, c.y);
        x1 = RT_MAX(x1, c.x + c.cw), y1 = RT_MAX(y1, c.y + c.ch);
        use[n] = c;
        objs[n++] = o;
    }
    if (!n || x1 - x0 > MAX_SIDE || y1 - y0 > MAX_SIDE)
        return false;
    int w = x1 - x0, h = y1 - y0;
    uint32_t *px = rt_alloc((size_t)w * h * 4), col[256];
    if (!px)
        return false;
    bool bt709 = p->vh > 576;
    for (int i = 0; i < 256; i++) {
        const uint8_t *e = p->pal[p->palette & 7][i];
        col[i] = e[3] ? premul(picsub_rgb(e[0], e[2], e[1], bt709), e[3]) : 0;
    }
    for (int k = 0; k < n; k++) {
        const PgsComp *c = &use[k];
        for (int j = 0; j < c->ch; j++) {
            const uint8_t *s = objs[k]->bitmap + (size_t)(c->cy + j) * objs[k]->w + c->cx;
            uint32_t *o = px + (size_t)(c->y - y0 + j) * w + (c->x - x0);
            for (int i = 0; i < c->cw; i++)
                if (col[s[i]] >> 24)
                    o[i] = col[s[i]];
        }
    }
    return finish(img, px, x0, y0, w, h);
}

int pgs_segment(Pgs *p, int type, const uint8_t *d, uint32_t n, int64_t pts, SubImage *img, int *canvas_w,
                int *canvas_h, int64_t *when)
{
    memset(img, 0, sizeof(*img));
    switch (type) {
    case 0x16: { // presentation composition
        if (n < 11)
            return PGS_NOTHING;
        if (d[7] & 0x80) // an epoch starts: what came before is gone
            pgs_clear(p);
        p->vw = be16(d);
        p->vh = be16(d + 2);
        p->palette = d[9];
        p->ncomp = 0;
        p->pts = pts;
        p->have_pcs = true;
        uint32_t at = 11;
        for (int i = 0; i < d[10] && at + 8 <= n && p->ncomp < PGS_COMPOSED; i++) {
            PgsComp *c = &p->comp[p->ncomp++];
            memset(c, 0, sizeof(*c));
            c->object = be16(d + at);
            c->cropped = (d[at + 3] & 0x80) != 0;
            c->x = be16(d + at + 4);
            c->y = be16(d + at + 6);
            at += 8;
            if (c->cropped) {
                if (at + 8 > n) {
                    p->ncomp--;
                    break;
                }
                c->cx = be16(d + at), c->cy = be16(d + at + 2), c->cw = be16(d + at + 4), c->ch = be16(d + at + 6);
                at += 8;
            }
        }
        return PGS_NOTHING;
    }
    case 0x14: // palette
        if (n >= 2)
            for (uint32_t at = 2; at + 5 <= n; at += 5)
                memcpy(p->pal[d[0] & 7][d[at]], d + at + 1, 4);
        return PGS_NOTHING;
    case 0x15: { // object
        if (n < 4)
            return PGS_NOTHING;
        PgsObject *o = pgs_object(p, be16(d), true);
        if (!o)
            return PGS_NOTHING;
        uint32_t at = 4;
        if (d[3] & 0x80) { // the first piece
            if (n < 11)
                return PGS_NOTHING;
            uint32_t len = (uint32_t)d[4] << 16 | (uint32_t)d[5] << 8 | d[6];
            o->w = be16(d + 7);
            o->h = be16(d + 9);
            o->want = len > 4 ? len - 4 : 0;
            o->len = 0;
            rt_free(o->bitmap);
            o->bitmap = NULL;
            at = 11;
        }
        uint32_t more = n - at;
        if (o->len + more > o->cap) {
            uint32_t cap = RT_MAX(o->len + more, RT_MIN(o->want, 16u << 20));
            uint8_t *bigger = rt_realloc(o->rle, cap);
            if (!bigger)
                return PGS_NOTHING;
            o->rle = bigger;
            o->cap = cap;
        }
        memcpy(o->rle + o->len, d + at, more);
        o->len += more;
        if ((d[3] & 0x40) || (o->want && o->len >= o->want))
            pgs_decode(o);
        return PGS_NOTHING;
    }
    case 0x80: { // the display set ends
        if (!p->have_pcs)
            return PGS_NOTHING;
        p->have_pcs = false;
        *when = p->pts;
        *canvas_w = p->vw;
        *canvas_h = p->vh;
        return p->ncomp && pgs_compose(p, img) ? PGS_SHOW : PGS_CLEAR;
    }
    default:
        return PGS_NOTHING;
    }
}
