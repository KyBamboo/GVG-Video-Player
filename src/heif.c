// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// heif.c - HEIF still pictures. See heif.h.
//
// The file is ISOBMFF boxes (size, type, payload; size 1: a 64-bit size follows, 0: to the end). 'ftyp' names the
// brands; 'meta' (a full box) holds the items: 'hdlr' ('pict'), 'pitm' (the primary item), 'iinf' ('infe' entries:
// each item's ID, type and whether it's hidden), 'iloc' (where each item's data is: extents in the file, or in the
// 'idat' box, from a base offset), 'iref' (references by type: 'dimg' from a derived image to its inputs, 'auxl' from
// an auxiliary image to its master, 'thmb', 'cdsc'), and 'iprp' (an 'ipco' list of properties and 'ipma', which of
// them each item has, by index from 1, in the order they apply).
//
// Coded items: 'hvc1' (its hvcC property, the data NAL units of an IRAP picture) and 'av01' (av1C: four bytes, then
// configOBUs holding the sequence header; the data a temporal unit's OBUs). Derived: 'grid' (version, flags (bit 0: 32-bit
// sizes), rows - 1, columns - 1, the output size; its 'dimg' inputs are the tiles, row by row, all one size, the
// picture cropped to the output size) and 'iden' (its one input as it is, with transformations of its own).
// Transformative properties apply in their listed order: 'clap' (a crop centred on the picture, its size and offset
// as fractions), 'irot' (a quarter turn anticlockwise, times angle) and 'imir' (axis 0: about a vertical axis, so
// as the 2017 edition's Amendment 2 puts it: 0 exchanges top and bottom, 1 left and right). An auxiliary item whose 'auxC' says alpha
// gives the master's alpha from its luma (before the master's transformations). 'colr' of type 'nclx' gives the
// matrix and range; without it the bitstream's (the SPS's VUI, the AV1 sequence header), and unspecified, BT.601.
#include "heif.h"
#include "hevc_still.h"
#include <errno.h> // EAGAIN, for AV1_ERR()
#include "av1/api.h"

bool heif_chroma_cosited;

#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define MAX_ITEMS 4096
#define MAX_PIXELS (1u << 27)

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
static uint64_t be_n(const uint8_t *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 8 | p[i];
    return v;
}

typedef struct Box {
    uint32_t type;
    const uint8_t *d; // payload
    size_t n;
} Box;

// The next box in [*p, end); false at the end (or a broken box)
static bool next_box(const uint8_t **p, const uint8_t *end, Box *b)
{
    const uint8_t *q = *p;
    if (end - q < 8)
        return false;
    uint64_t size = be32(q);
    b->type = be32(q + 4);
    size_t head = 8;
    if (size == 1) {
        if (end - q < 16)
            return false;
        size = be_n(q + 8, 8);
        head = 16;
    } else if (size == 0) {
        size = (uint64_t)(end - q);
    }
    if (size < head || size > (uint64_t)(end - q))
        return false;
    b->d = q + head;
    b->n = (size_t)size - head;
    *p = q + size;
    return true;
}

typedef struct Extent {
    uint64_t off, len;
} Extent;

typedef struct Item {
    uint32_t id, type;
    bool hidden;
    int method; // 0 file, 1 idat
    uint64_t base;
    Extent *ext;
    int n_ext;
    uint16_t prop[32]; // property indices (from 1), in order
    int n_prop;
} Item;

typedef struct Ref {
    uint32_t type, from;
    uint32_t *to;
    int n;
} Ref;

typedef struct Heif {
    const uint8_t *d;
    size_t n;
    Item *items;
    int n_items;
    Box *props; // ipco's children, [0] for index 1
    int n_props;
    Ref *refs;
    int n_refs;
    const uint8_t *idat;
    size_t idat_size;
    uint32_t primary;
} Heif;

bool heif_is(const uint8_t *data, size_t size)
{
    if (size < 16 || memcmp(data + 4, "ftyp", 4))
        return false;
    size_t n = RT_MIN((size_t)be32(data), size);
    static const char brands[][5] = { "heic", "heix", "heim", "heis", "mif1", "msf1", "avif", "avis", "miaf",
                                      "hevc", "hevx", "hevm", "hevs" };
    for (size_t p = 8; p + 4 <= n; p += 4) {
        if (p == 12)
            continue; // (the minor version)
        for (size_t k = 0; k < RT_COUNTOF(brands); k++)
            if (!memcmp(data + p, brands[k], 4))
                return true;
    }
    return false;
}

static Item *item(Heif *h, uint32_t id)
{
    for (int i = 0; i < h->n_items; i++)
        if (h->items[i].id == id)
            return &h->items[i];
    return NULL;
}

// The item's property of a type (its first), or NULL
static const Box *prop(const Heif *h, const Item *it, uint32_t type)
{
    for (int i = 0; i < it->n_prop; i++) {
        int k = it->prop[i] - 1;
        if (k >= 0 && k < h->n_props && h->props[k].type == type)
            return &h->props[k];
    }
    return NULL;
}

// The item's colr of a kind ("nclx", or an ICC profile's "prof"/"rICC"), or NULL
static const Box *colr(const Heif *h, const Item *it, bool icc)
{
    for (int i = 0; i < it->n_prop; i++) {
        int k = it->prop[i] - 1;
        if (k < 0 || k >= h->n_props || h->props[k].type != FOURCC('c', 'o', 'l', 'r') || h->props[k].n < 4)
            continue;
        const uint8_t *d = h->props[k].d;
        if (icc ? !memcmp(d, "prof", 4) || !memcmp(d, "rICC", 4) : !memcmp(d, "nclx", 4))
            return &h->props[k];
    }
    return NULL;
}

// The items a reference of this type from `from` names, in order
static const Ref *ref_from(const Heif *h, uint32_t type, uint32_t from)
{
    for (int i = 0; i < h->n_refs; i++)
        if (h->refs[i].type == type && h->refs[i].from == from)
            return &h->refs[i];
    return NULL;
}

static void parse_iinf(Heif *h, const uint8_t *d, size_t n)
{
    if (n < 4)
        return;
    int version = d[0];
    size_t p = version ? 8 : 6;
    const uint8_t *q = d + p, *end = d + n;
    Box b;
    while (next_box(&q, end, &b) && h->n_items < MAX_ITEMS) {
        if (b.type != FOURCC('i', 'n', 'f', 'e') || b.n < 4)
            continue;
        int v = b.d[0];
        if (v < 2)
            continue;
        Item it = { 0 };
        size_t at = 4;
        if (v == 2) {
            if (b.n < at + 8)
                continue;
            it.id = be16(b.d + at);
            at += 2;
        } else {
            if (b.n < at + 10)
                continue;
            it.id = be32(b.d + at);
            at += 4;
        }
        at += 2; // protection index
        it.type = be32(b.d + at);
        it.hidden = (b.d[3] & 1) != 0;
        Item *existing = item(h, it.id);
        if (existing) {
            existing->type = it.type;
            existing->hidden = it.hidden;
        } else {
            h->items[h->n_items++] = it;
        }
    }
}

static void parse_iloc(Heif *h, const uint8_t *d, size_t n)
{
    if (n < 8)
        return;
    int version = d[0];
    int off_size = d[4] >> 4, len_size = d[4] & 15, base_size = d[5] >> 4, idx_size = version ? d[5] & 15 : 0;
    size_t p = 6;
    uint32_t count;
    if (version < 2) {
        count = be16(d + p);
        p += 2;
    } else {
        if (n < p + 4)
            return;
        count = be32(d + p);
        p += 4;
    }
    for (uint32_t i = 0; i < count; i++) {
        size_t need = (version < 2 ? 2 : 4) + (version ? 2 : 0) + 2 + (size_t)base_size + 2;
        if (p + need > n)
            return;
        uint32_t id = version < 2 ? be16(d + p) : be32(d + p);
        p += version < 2 ? 2 : 4;
        int method = 0;
        if (version) {
            method = d[p + 1] & 15;
            p += 2;
        }
        p += 2; // data reference index
        uint64_t base = be_n(d + p, base_size);
        p += (size_t)base_size;
        int ext = (int)be16(d + p);
        p += 2;
        Item *it = item(h, id);
        if (!it && h->n_items < MAX_ITEMS) {
            it = &h->items[h->n_items++];
            memset(it, 0, sizeof(*it));
            it->id = id;
        }
        Extent *e = it ? rt_alloc((size_t)RT_MAX(ext, 1) * sizeof(Extent)) : NULL;
        for (int k = 0; k < ext; k++) {
            if (p + (size_t)idx_size + (size_t)off_size + (size_t)len_size > n) {
                rt_free(e);
                return;
            }
            p += (size_t)idx_size;
            uint64_t off = be_n(d + p, off_size), len = be_n(d + p + off_size, len_size);
            p += (size_t)off_size + (size_t)len_size;
            if (e)
                e[k].off = off, e[k].len = len;
        }
        if (it) {
            rt_free(it->ext);
            it->ext = e;
            it->n_ext = ext;
            it->method = method;
            it->base = base;
        }
    }
}

static void parse_iref(Heif *h, const uint8_t *d, size_t n)
{
    if (n < 4)
        return;
    int wide = d[0] ? 4 : 2;
    const uint8_t *q = d + 4, *end = d + n;
    Box b;
    while (next_box(&q, end, &b)) {
        if (b.n < (size_t)wide + 2)
            continue;
        Ref r = { b.type, wide == 4 ? be32(b.d) : be16(b.d), NULL, 0 };
        int count = (int)be16(b.d + wide);
        if (b.n < (size_t)wide + 2 + (size_t)count * (size_t)wide)
            continue;
        r.to = rt_alloc((size_t)RT_MAX(count, 1) * 4);
        if (!r.to)
            continue;
        for (int i = 0; i < count; i++) {
            const uint8_t *e = b.d + wide + 2 + (size_t)i * (size_t)wide;
            r.to[i] = wide == 4 ? be32(e) : be16(e);
        }
        r.n = count;
        Ref *more = rt_realloc(h->refs, (size_t)(h->n_refs + 1) * sizeof(Ref));
        if (!more) {
            rt_free(r.to);
            continue;
        }
        h->refs = more;
        h->refs[h->n_refs++] = r;
    }
}

static void parse_iprp(Heif *h, const uint8_t *d, size_t n)
{
    const uint8_t *q = d, *end = d + n;
    Box b;
    while (next_box(&q, end, &b)) {
        if (b.type == FOURCC('i', 'p', 'c', 'o')) {
            const uint8_t *r = b.d, *rend = b.d + b.n;
            Box pb;
            while (next_box(&r, rend, &pb)) {
                Box *more = rt_realloc(h->props, (size_t)(h->n_props + 1) * sizeof(Box));
                if (!more)
                    return;
                h->props = more;
                h->props[h->n_props++] = pb;
            }
        } else if (b.type == FOURCC('i', 'p', 'm', 'a') && b.n >= 8) {
            int version = b.d[0], flags = b.d[3];
            uint32_t count = be32(b.d + 4);
            size_t p = 8;
            for (uint32_t i = 0; i < count; i++) {
                if (p + (version ? 4 : 2) + 1 > b.n)
                    return;
                uint32_t id = version ? be32(b.d + p) : be16(b.d + p);
                p += version ? 4 : 2;
                int assoc = b.d[p++];
                Item *it = item(h, id);
                for (int k = 0; k < assoc; k++) {
                    if (p + ((flags & 1) ? 2 : 1) > b.n)
                        return;
                    uint16_t idx = (flags & 1) ? (uint16_t)(be16(b.d + p) & 0x7fff) : (uint16_t)(b.d[p] & 0x7f);
                    p += (flags & 1) ? 2 : 1;
                    if (it && it->n_prop < 32 && idx)
                        it->prop[it->n_prop++] = idx;
                }
            }
        }
    }
}

static bool parse(Heif *h, const uint8_t *data, size_t size, char *err, size_t errcap)
{
    h->d = data;
    h->n = size;
    h->items = rt_alloc(MAX_ITEMS * sizeof(Item));
    if (!h->items)
        return false;
    const uint8_t *p = data, *end = data + size;
    Box b;
    bool meta = false;
    while (next_box(&p, end, &b)) {
        if (b.type != FOURCC('m', 'e', 't', 'a') || b.n < 4)
            continue;
        meta = true;
        const uint8_t *q = b.d + 4, *mend = b.d + b.n;
        Box c;
        // iinf first (item types), then the rest, whatever their order in the file
        while (next_box(&q, mend, &c))
            if (c.type == FOURCC('i', 'i', 'n', 'f'))
                parse_iinf(h, c.d, c.n);
        q = b.d + 4;
        while (next_box(&q, mend, &c)) {
            if (c.type == FOURCC('p', 'i', 't', 'm') && c.n >= 6)
                h->primary = c.d[0] ? be32(c.d + 4) : be16(c.d + 4);
            else if (c.type == FOURCC('i', 'l', 'o', 'c'))
                parse_iloc(h, c.d, c.n);
            else if (c.type == FOURCC('i', 'r', 'e', 'f'))
                parse_iref(h, c.d, c.n);
            else if (c.type == FOURCC('i', 'p', 'r', 'p'))
                parse_iprp(h, c.d, c.n);
            else if (c.type == FOURCC('i', 'd', 'a', 't'))
                h->idat = c.d, h->idat_size = c.n;
        }
        break;
    }
    if (!meta) {
        rt_strcpy(err, errcap, "no meta box");
        return false;
    }
    if (!item(h, h->primary)) {
        rt_strcpy(err, errcap, "no primary item");
        return false;
    }
    return true;
}

// An item's data, its extents put together (rt_alloc'd); NULL if they're out of range
static uint8_t *item_data(const Heif *h, const Item *it, size_t *size)
{
    const uint8_t *src = it->method == 1 ? h->idat : h->d;
    size_t src_n = it->method == 1 ? h->idat_size : h->n;
    if (!src || it->method > 1 || !it->n_ext)
        return NULL;
    size_t total = 0;
    for (int i = 0; i < it->n_ext; i++) {
        uint64_t off = it->base + it->ext[i].off, len = it->ext[i].len ? it->ext[i].len : src_n - RT_MIN(off, (uint64_t)src_n);
        if (off > src_n || len > src_n - off)
            return NULL;
        total += (size_t)len;
    }
    uint8_t *out = rt_alloc(total ? total : 1);
    size_t at = 0;
    for (int i = 0; out && i < it->n_ext; i++) {
        uint64_t off = it->base + it->ext[i].off, len = it->ext[i].len ? it->ext[i].len : src_n - off;
        memcpy(out + at, src + off, (size_t)len);
        at += (size_t)len;
    }
    *size = total;
    return out;
}

// ---------------------------------------------------------------------------
// Coded pictures into RGBA

typedef HeifPlanes Planes;

static inline int sample(const Planes *p, int c, int x, int y)
{
    if (p->bits > 8)
        return ((const uint16_t *)p->plane[c])[(ptrdiff_t)y * p->stride[c] + x];
    return ((const uint8_t *)p->plane[c])[(ptrdiff_t)y * p->stride[c] + x];
}

// Chroma at pixel (x, y): interpolated between the nearest samples, sited in the middle (or horizontally on the left)
static int chroma_at(const Planes *p, int c, int x, int y, int sx, int sy, int cw, int ch)
{
    // position in chroma samples, times 4: x: (x + 0.5) / 2 - 0.5 sited in the middle, x / 2 on the left. Where the
    // bitstream says (AV1's chroma_sample_position: unknown in the middle, as libavif and the JPEG and PNG pictures
    // AVIFs come from have it; vertical on the left; colocated at the top left), so; else 4:2:0's on the left (as HEVC
    // video sites it) and 4:2:2's in the middle: each nearer what Windows' decoder gives
    bool left = sy ? !heif_chroma_cosited : heif_chroma_cosited, at_top = false;
    if (p->chroma_pos)
        left = p->chroma_pos >= 2, at_top = p->chroma_pos == 3;
    int px4 = sx ? (left ? 2 * x : 2 * x - 1) : 4 * x, py4 = sy ? (at_top ? 2 * y : 2 * y - 1) : 4 * y;
    int x0 = px4 >= 0 ? px4 / 4 : -1, y0 = py4 >= 0 ? py4 / 4 : -1;
    int fx = px4 - 4 * x0, fy = py4 - 4 * y0; // weights of the next sample, out of 4
    int xa = RT_CLAMP(x0, 0, cw - 1), xb = RT_CLAMP(x0 + 1, 0, cw - 1);
    int ya = RT_CLAMP(y0, 0, ch - 1), yb = RT_CLAMP(y0 + 1, 0, ch - 1);
    int top = sample(p, c, xa, ya) * (4 - fx) + sample(p, c, xb, ya) * fx;
    int bot = sample(p, c, xa, yb) * (4 - fx) + sample(p, c, xb, yb) * fx;
    return (top * (4 - fy) + bot * fy + 8) >> 4;
}

static uint8_t to8(float v)
{
    v = v * 255.0f + 0.5f;
    return (uint8_t)(v <= 0 ? 0 : v >= 255 ? 255 : (int)v);
}

#define planes_to_rgba heif_planes_to_rgba
void heif_planes_to_rgba(const HeifPlanes *p, uint8_t *rgba, uint32_t ow, uint32_t oh, uint32_t dx, uint32_t dy)
{
    float kr = 0.299f, kb = 0.114f; // BT.601: 5, 6, and unspecified
    switch (p->matrix) {
    case 1: kr = 0.2126f, kb = 0.0722f; break;
    case 7: kr = 0.212f, kb = 0.087f; break;
    case 9:
    case 10: kr = 0.2627f, kb = 0.0593f; break;
    }
    float kg = 1.0f - kr - kb;
    float maxv = (float)((1 << p->bits) - 1), s = (float)(1 << (p->bits - 8));
    int sx = p->chroma == 1 || p->chroma == 2, sy = p->chroma == 1;
    int cw = (p->w + sx) >> sx, ch = (p->h + sy) >> sy;
    for (int y = 0; y < p->h && dy + (uint32_t)y < oh; y++)
        for (int x = 0; x < p->w && dx + (uint32_t)x < ow; x++) {
            uint8_t *o = rgba + (((size_t)(dy + (uint32_t)y)) * ow + dx + (uint32_t)x) * 4;
            float Y = (float)sample(p, 0, x, y);
            float yn = p->full_range ? Y / maxv : (Y - 16 * s) / (219 * s);
            if (!p->chroma) {
                o[0] = o[1] = o[2] = to8(yn);
                o[3] = 255;
                continue;
            }
            float cb = (float)chroma_at(p, 1, x, y, sx, sy, cw, ch), cr = (float)chroma_at(p, 2, x, y, sx, sy, cw, ch);
            if (p->matrix == 0) { // identity: G, B, R
                float g = p->full_range ? Y / maxv : yn, b = p->full_range ? cb / maxv : (cb - 16 * s) / (219 * s);
                float r = p->full_range ? cr / maxv : (cr - 16 * s) / (219 * s);
                o[0] = to8(r), o[1] = to8(g), o[2] = to8(b), o[3] = 255;
                continue;
            }
            float half = (float)(1 << (p->bits - 1));
            float u = p->full_range ? (cb - half) / maxv : (cb - half) / (224 * s);
            float v = p->full_range ? (cr - half) / maxv : (cr - half) / (224 * s);
            float r = yn + 2 * (1 - kr) * v, b = yn + 2 * (1 - kb) * u, g = (yn - kr * r - kb * b) / kg;
            o[0] = to8(r), o[1] = to8(g), o[2] = to8(b), o[3] = 255;
        }
}

// The decoded picture inside its conformance window
static void planes_from_hevc(const HevcStill *st, Planes *p)
{
    const HevcSwFrame *f = st->frame;
    uint32_t l = st->crop_left, t = st->crop_top;
    p->w = f->width - (int)(l + st->crop_right), p->h = f->height - (int)(t + st->crop_bottom);
    if (p->w <= 0 || p->h <= 0)
        p->w = f->width, p->h = f->height, l = t = 0;
    p->bits = f->bit_depth[0];
    p->chroma = f->chroma;
    int bps = f->bps;
    for (int c = 0; c < 3; c++) {
        int sx = c ? f->sx : 0, sy = c ? f->sy : 0;
        p->plane[c] = (const uint8_t *)f->plane[c] + ((size_t)(t >> sy) * (size_t)f->stride[c] + (l >> sx)) * (size_t)bps;
        p->stride[c] = f->stride[c];
    }
    p->matrix = f->rgb ? 0 : st->matrix_coeffs;
    p->full_range = st->full_range;
    p->primaries = st->colour_primaries;
    p->transfer = st->transfer;
}

// An AV1 item's operating point (its 'a1op': one byte, 0 without one) and layer (its 'lsel': a u16, 0xFFFF or none:
// the operating point's highest, -1)
static void av1_layering(const Heif *h, const Item *it, int *op, int *layer)
{
    const Box *a = prop(h, it, FOURCC('a', '1', 'o', 'p')), *l = prop(h, it, FOURCC('l', 's', 'e', 'l'));
    *op = a && a->n >= 1 ? a->d[0] : 0;
    *layer = l && l->n >= 2 && be16(l->d) != 0xffff ? (int)be16(l->d) : -1;
}

// An AV1 item's picture: of operating point op (its a1op), the layer (its lsel; -1: the operating point's highest)
static bool decode_av1(const uint8_t *cfg, size_t cfg_size, const uint8_t *d, size_t n, int op, int layer,
                       Av1Picture *pic, char *err, size_t errcap)
{
    Av1Settings set;
    av1_default_settings(&set);
    set.n_threads = 0;
    set.max_frame_delay = 1;
    set.operating_point = op >= 0 && op < 32 ? op : 0;
    set.all_layers = layer >= 0; // (a given layer: every layer out, that one kept)
    Av1Context *ctx = NULL;
    if (av1_open(&ctx, &set) < 0) {
        rt_strcpy(err, errcap, "the AV1 decoder wouldn't start");
        return false;
    }
    // the sequence header from the av1C first, when the item's data doesn't have one
    bool has_seq = false;
    for (size_t p = 0; p < n;) {
        int type = d[p] >> 3 & 15, ext = d[p] >> 2 & 1, has_size = d[p] >> 1 & 1;
        size_t q = p + 1 + (size_t)ext, len = n - q;
        if (has_size) {
            len = 0;
            for (int s = 0; s < 8 && q < n; s++) {
                len |= (size_t)(d[q] & 127) << (7 * s);
                if (!(d[q++] & 128))
                    break;
            }
        }
        if (type == 1)
            has_seq = true;
        if (q > n || len > n - q)
            break;
        p = q + len;
    }
    size_t pre = !has_seq && cfg_size > 4 ? cfg_size - 4 : 0;
    Av1Data data = { 0 };
    uint8_t *buf = av1_data_create(&data, pre + n);
    bool ok = buf != NULL;
    if (ok) {
        memcpy(buf, cfg + 4, pre);
        memcpy(buf + pre, d, n);
        int r = av1_send_data(ctx, &data);
        ok = r == 0 || r == AV1_ERR(EAGAIN); // (it has kept some for later)
        memset(pic, 0, sizeof(*pic));
        bool have = false;
        for (int i = 0; i < 64 && ok && !have; i++) {
            Av1Picture p = { 0 };
            r = av1_get_picture(ctx, &p);
            if (r == 0) {
                if (layer < 0 || (p.frame_hdr && (int)p.frame_hdr->spatial_id == layer))
                    *pic = p, have = true;
                else
                    av1_picture_unref(&p);
                continue;
            }
            if (data.sz)
                av1_send_data(ctx, &data);
        }
        ok = ok && have;
        if (data.sz)
            av1_data_unref(&data);
    }
    av1_close(&ctx);
    if (!ok)
        rt_strcpy(err, errcap, "the AV1 picture wouldn't decode");
    return ok;
}

static void planes_from_av1(const Av1Picture *pic, Planes *p)
{
    p->w = pic->p.w, p->h = pic->p.h;
    p->bits = pic->p.bpc;
    p->chroma = pic->p.layout == AV1_PIXEL_LAYOUT_I400 ? 0 : pic->p.layout == AV1_PIXEL_LAYOUT_I420 ? 1
              : pic->p.layout == AV1_PIXEL_LAYOUT_I422 ? 2 : 3;
    int bps = p->bits > 8 ? 2 : 1;
    p->plane[0] = pic->data[0], p->stride[0] = pic->stride[0] / bps;
    p->plane[1] = pic->data[1], p->plane[2] = pic->data[2];
    p->stride[1] = p->stride[2] = pic->stride[1] / bps;
    p->matrix = pic->seq_hdr ? (int)pic->seq_hdr->mtrx : 2;
    p->full_range = pic->seq_hdr && pic->seq_hdr->color_range;
    p->primaries = pic->seq_hdr ? (int)pic->seq_hdr->pri : 2;
    p->transfer = pic->seq_hdr ? (int)pic->seq_hdr->trc : 2;
    p->chroma_pos = heif_av1_chroma_pos(pic->seq_hdr ? (int)pic->seq_hdr->chr : 0);
}

int heif_av1_chroma_pos(int chr)
{
    return chr == AV1_CHR_VERTICAL ? 2 : chr == AV1_CHR_COLOCATED ? 3 : 1;
}

// The item's colr nclx over the bitstream's own description
static void colour(const Heif *h, const Item *it, Planes *p)
{
    const Box *c = colr(h, it, false);
    if (c && c->n >= 11) {
        p->primaries = (int)be16(c->d + 4);
        p->transfer = (int)be16(c->d + 6);
        p->matrix = (int)be16(c->d + 8);
        p->full_range = (c->d[10] & 0x80) != 0;
    }
    if (p->matrix == 2 || p->matrix == 3 || p->matrix > 14)
        p->matrix = 6;
}

// What the item's colr says of its colours, over what's known (an ICC profile; else nclx's primaries and transfer)
static void colour_info(const Heif *h, const Item *it, HeifImage *info)
{
    const Box *icc = colr(h, it, true), *nclx = colr(h, it, false);
    if (icc && icc->n > 4 + 132) {
        info->icc = icc->d + 4;
        info->icc_size = icc->n - 4;
    }
    if (nclx && nclx->n >= 11) {
        info->primaries = (int)be16(nclx->d + 4);
        info->transfer = (int)be16(nclx->d + 6);
    }
}

typedef struct Picture {
    uint32_t w, h;
    uint8_t *rgba;
} Picture;

static bool decode_item(Heif *h, const Item *it, Picture *out, HeifImage *info, int depth, char *err, size_t errcap);

// Coded items (one, or a grid's tiles) into rgba at their places
static bool decode_coded(Heif *h, const Item *const *tiles, int count, int columns, Picture *out, HeifImage *info,
                         char *err, size_t errcap)
{
    uint32_t tw = 0, th = 0;
    bool hevc = tiles[0]->type == FOURCC('h', 'v', 'c', '1');
    size_t *sizes = rt_alloc((size_t)count * sizeof(size_t) * 2);
    uint8_t **datas = rt_alloc((size_t)count * sizeof(uint8_t *));
    const uint8_t **cfg = rt_alloc((size_t)count * sizeof(uint8_t *));
    if (!sizes || !datas || !cfg) {
        rt_free(sizes), rt_free(datas), rt_free(cfg);
        return false;
    }
    size_t *cfg_size = sizes + count;
    for (int i = 0; i < count; i++) {
        const Box *c = prop(h, tiles[i], hevc ? FOURCC('h', 'v', 'c', 'C') : FOURCC('a', 'v', '1', 'C'));
        cfg[i] = c ? c->d : NULL;
        cfg_size[i] = c ? c->n : 0;
        datas[i] = item_data(h, tiles[i], &sizes[i]);
    }
    bool ok = true;
    HevcStill *st = NULL;
    if (hevc) {
        st = rt_alloc((size_t)count * sizeof(HevcStill));
        for (int i = 0; i < count; i++)
            if (!cfg[i] || !datas[i])
                datas[i] = (rt_free(datas[i]), NULL), sizes[i] = 0;
        // (pictures without their hvcC or data come out as failed ones)
        const uint8_t *empty = (const uint8_t *)"";
        for (int i = 0; i < count; i++)
            if (!cfg[i])
                cfg[i] = empty;
        ok = st && hevc_still_decode(count, cfg, cfg_size, (const uint8_t *const *)datas, sizes, st, err, errcap);
    }
    for (int i = 0; ok && i < count; i++) {
        Planes p = { 0 };
        Av1Picture pic = { 0 };
        bool have = false;
        if (hevc && st[i].ok) {
            planes_from_hevc(&st[i], &p);
            have = true;
        } else if (!hevc && datas[i] && cfg[i]) {
            char why[96];
            int op, layer;
            av1_layering(h, tiles[i], &op, &layer);
            have = decode_av1(cfg[i], cfg_size[i], datas[i], sizes[i], op, layer, &pic, why, sizeof(why));
            if (have)
                planes_from_av1(&pic, &p);
            else if (!err[0])
                rt_strcpy(err, errcap, why);
        }
        if (!have) {
            info->damaged = true;
            continue;
        }
        colour(h, tiles[i], &p);
        if (!tw) {
            info->primaries = p.primaries, info->transfer = p.transfer; // (the bitstream's, or its colr's)
            colour_info(h, tiles[i], info);
            tw = (uint32_t)p.w, th = (uint32_t)p.h;
            if (!out->rgba) { // a single picture: its own size (a grid's canvas is made already)
                out->w = tw, out->h = th;
                if ((uint64_t)out->w * out->h > MAX_PIXELS || !(out->rgba = rt_alloc((size_t)out->w * out->h * 4))) {
                    ok = false;
                    break;
                }
            }
            info->bit_depth = p.bits;
        }
        uint32_t dx = (uint32_t)(i % columns) * tw, dy = (uint32_t)(i / columns) * th;
        planes_to_rgba(&p, out->rgba, out->w, out->h, dx, dy);
        if (!hevc)
            av1_picture_unref(&pic);
    }
    for (int i = 0; hevc && st && i < count; i++)
        hevc_still_free(&st[i]);
    rt_free(st);
    for (int i = 0; i < count; i++)
        rt_free(datas[i]);
    rt_free(datas);
    rt_free(cfg);
    rt_free(sizes);
    rt_strcpy(info->codec, sizeof(info->codec), hevc ? "HEVC" : "AV1");
    return ok && out->rgba;
}

// Crop, turn and mirror as the item's transformative properties say, in their order
static bool transform(const Heif *h, const Item *it, Picture *pic)
{
    for (int i = 0; i < it->n_prop; i++) {
        int k = it->prop[i] - 1;
        if (k < 0 || k >= h->n_props)
            continue;
        const Box *b = &h->props[k];
        uint32_t w = pic->w, hh = pic->h, nw = w, nh = hh;
        int64_t x0 = 0, y0 = 0;
        int op = 0; // 1 crop, 2 turn, 3 mirror
        int angle = 0, axis = 0;
        if (b->type == FOURCC('c', 'l', 'a', 'p') && b->n >= 32) {
            // fractions: width, height, horizontal and vertical offsets of the centre (signed)
            int64_t wn = (int32_t)be32(b->d), wd = (int32_t)be32(b->d + 4), hn = (int32_t)be32(b->d + 8),
                    hd = (int32_t)be32(b->d + 12), on = (int32_t)be32(b->d + 16), od = (int32_t)be32(b->d + 20),
                    vn = (int32_t)be32(b->d + 24), vd = (int32_t)be32(b->d + 28);
            if (wd <= 0 || hd <= 0 || od <= 0 || vd <= 0)
                continue;
            int64_t cw = wn / wd, ch = hn / hd;
            // left = (w - 1) / 2 + offset - (cw - 1) / 2, in halves to stay exact
            int64_t left2 = (int64_t)w - 1 + 2 * on / od - (cw - 1), top2 = (int64_t)hh - 1 + 2 * vn / vd - (ch - 1);
            x0 = left2 / 2, y0 = top2 / 2;
            if (cw <= 0 || ch <= 0 || x0 < 0 || y0 < 0 || x0 + cw > (int64_t)w || y0 + ch > (int64_t)hh)
                continue;
            nw = (uint32_t)cw, nh = (uint32_t)ch;
            op = 1;
        } else if (b->type == FOURCC('i', 'r', 'o', 't') && b->n >= 1) {
            angle = b->d[0] & 3;
            if (!angle)
                continue;
            if (angle != 2)
                nw = hh, nh = w;
            op = 2;
        } else if (b->type == FOURCC('i', 'm', 'i', 'r') && b->n >= 1) {
            axis = b->d[0] & 1;
            op = 3;
        }
        if (!op)
            continue;
        uint8_t *px = rt_alloc((size_t)nw * nh * 4);
        if (!px)
            return false;
        const uint32_t *s = (const uint32_t *)pic->rgba;
        uint32_t *o = (uint32_t *)px;
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++) {
                uint32_t sx = x, sy = y;
                if (op == 1)
                    sx = (uint32_t)(x0 + x), sy = (uint32_t)(y0 + y);
                else if (op == 2 && angle == 1) // a quarter anticlockwise: the right edge becomes the top
                    sx = w - 1 - y, sy = x;
                else if (op == 2 && angle == 2)
                    sx = w - 1 - x, sy = hh - 1 - y;
                else if (op == 2) // three quarters anticlockwise: a quarter clockwise
                    sx = y, sy = hh - 1 - x;
                else if (axis == 0) // top and bottom exchanged (23008-12:2017 Amd 2; Exif's orientation 4)
                    sy = hh - 1 - y;
                else // left and right (Exif's 2)
                    sx = w - 1 - x;
                o[(size_t)y * nw + x] = s[(size_t)sy * w + sx];
            }
        rt_free(pic->rgba);
        pic->rgba = px;
        pic->w = nw, pic->h = nh;
    }
    return true;
}

// An item (coded, grid or iden) as RGBA, without its own transformations unless it's an iden's input
static bool decode_item(Heif *h, const Item *it, Picture *out, HeifImage *info, int depth, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (depth > 4) {
        rt_strcpy(err, errcap, "derived images nested too deep");
        return false;
    }
    if (it->type == FOURCC('h', 'v', 'c', '1') || it->type == FOURCC('a', 'v', '0', '1')) {
        info->tiles = 1;
        return decode_coded(h, &it, 1, 1, out, info, err, errcap);
    }
    const Ref *r = ref_from(h, FOURCC('d', 'i', 'm', 'g'), it->id);
    if (it->type == FOURCC('i', 'd', 'e', 'n') && r && r->n == 1) {
        const Item *src = item(h, r->to[0]);
        return src && decode_item(h, src, out, info, depth + 1, err, errcap) && transform(h, src, out);
    }
    if (it->type != FOURCC('g', 'r', 'i', 'd')) {
        char cc[5] = { (char)(it->type >> 24), (char)(it->type >> 16), (char)(it->type >> 8), (char)it->type, 0 };
        rt_snprintf(err, errcap, "a primary item of type %s", cc);
        return false;
    }
    size_t n;
    uint8_t *g = item_data(h, it, &n);
    if (!g || n < 8 || !r) {
        rt_free(g);
        rt_strcpy(err, errcap, "a broken grid");
        return false;
    }
    int rows = g[2] + 1, cols = g[3] + 1, wide = g[1] & 1;
    if (n < 4 + (wide ? 8u : 4u)) {
        rt_free(g);
        rt_strcpy(err, errcap, "a broken grid");
        return false;
    }
    out->w = wide ? be32(g + 4) : be16(g + 4);
    out->h = wide ? be32(g + 8) : be16(g + 6);
    rt_free(g);
    if (r->n < rows * cols || !out->w || !out->h || (uint64_t)out->w * out->h > MAX_PIXELS) {
        rt_strcpy(err, errcap, "a grid without its tiles");
        return false;
    }
    const Item **tiles = rt_alloc((size_t)rows * cols * sizeof(Item *));
    if (!tiles)
        return false;
    bool ok = true;
    for (int i = 0; i < rows * cols && ok; i++) {
        tiles[i] = item(h, r->to[i]);
        ok = tiles[i] && (tiles[i]->type == FOURCC('h', 'v', 'c', '1') || tiles[i]->type == FOURCC('a', 'v', '0', '1')) &&
             tiles[i]->type == tiles[0]->type;
    }
    // the tiles at their places on a canvas of the output size (cropping what lies past it)
    if (!ok) {
        rt_strcpy(err, errcap, "a grid whose tiles aren't coded pictures of one kind");
    } else if (!(out->rgba = rt_alloc((size_t)out->w * out->h * 4))) {
        ok = false;
    } else {
        info->tiles = rows * cols;
        ok = decode_coded(h, tiles, rows * cols, cols, out, info, err, errcap);
    }
    rt_free(tiles);
    return ok;
}

void heif_unpremultiply(uint8_t *rgba, size_t n)
{
    for (size_t i = 0; i < n; i++, rgba += 4) {
        unsigned a = rgba[3];
        for (int c = 0; c < 3 && a < 255; c++)
            rgba[c] = (uint8_t)(a ? RT_MIN((rgba[c] * 255u + a / 2) / a, 255u) : 0);
    }
}

bool heif_shows_sequence(const uint8_t *data, size_t size)
{
    if (!heif_is(data, size))
        return false;
    static const char seq[][5] = { "msf1", "hevc", "hevx", "hevm", "hevs", "avis" };
    bool seq_brand = false, moov = false, primary = false;
    for (size_t k = 0; k < RT_COUNTOF(seq); k++)
        seq_brand |= !memcmp(data + 8, seq[k], 4);
    const uint8_t *p = data, *end = data + size;
    Box b;
    while (next_box(&p, end, &b)) {
        if (b.type == FOURCC('m', 'o', 'o', 'v'))
            moov = true;
        if (b.type == FOURCC('m', 'e', 't', 'a') && b.n >= 4) {
            const uint8_t *q = b.d + 4;
            Box c;
            while (next_box(&q, b.d + b.n, &c))
                primary |= c.type == FOURCC('p', 'i', 't', 'm');
        }
    }
    return moov && (seq_brand || !primary);
}

// Whether the n bytes at s hold the text t
static bool contains(const uint8_t *s, size_t n, const char *t)
{
    size_t k = 0;
    while (t[k])
        k++;
    for (size_t i = 0; i + k <= n; i++)
        if (!memcmp(s + i, t, k))
            return true;
    return false;
}

bool heif_decode(const uint8_t *data, size_t size, HeifImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (errcap)
        err[0] = 0;
    Heif *h = rt_alloc(sizeof(*h));
    if (!h)
        return false;
    bool ok = parse(h, data, size, err, errcap);
    Picture pic = { 0 };
    const Item *primary = ok ? item(h, h->primary) : NULL;
    ok = ok && decode_item(h, primary, &pic, out, 0, err, errcap);
    if (ok) { // an alpha plane from an auxiliary image referring to the primary
        for (int i = 0; i < h->n_refs; i++) {
            const Ref *r = &h->refs[i];
            if (r->type != FOURCC('a', 'u', 'x', 'l') || r->n < 1 || r->to[0] != h->primary)
                continue;
            const Item *a = item(h, r->from);
            const Box *c = a ? prop(h, a, FOURCC('a', 'u', 'x', 'C')) : NULL;
            if (!c || c->n < 5 || (!contains(c->d + 4, c->n - 4, "auxid:1") && !contains(c->d + 4, c->n - 4, "alpha")))
                continue;
            Picture ap = { 0 };
            HeifImage ainfo = { 0 };
            char why[96] = "";
            if (decode_item(h, a, &ap, &ainfo, 0, why, sizeof(why)) && ap.w == pic.w && ap.h == pic.h) {
                for (size_t k = 0; k < (size_t)pic.w * pic.h; k++)
                    pic.rgba[4 * k + 3] = ap.rgba[4 * k];
                out->alpha = true;
                // 'prem' (from the master to its alpha): its colours were multiplied by alpha
                for (int k = 0; k < h->n_refs; k++)
                    if (h->refs[k].type == FOURCC('p', 'r', 'e', 'm') && h->refs[k].from == h->primary) {
                        heif_unpremultiply(pic.rgba, (size_t)pic.w * pic.h);
                        break;
                    }
            } else {
                rt_log("heif: an alpha plane that won't do (%s)", why[0] ? why : "another size");
            }
            rt_free(ap.rgba);
            break;
        }
        colour_info(h, primary, out); // (a grid's own colr over its tiles')
        ok = transform(h, primary, &pic);
    }
    if (ok) {
        out->width = pic.w;
        out->height = pic.h;
        out->pixels = pic.rgba;
        pic.rgba = NULL;
    }
    rt_free(pic.rgba);
    for (int i = 0; h->items && i < h->n_items; i++)
        rt_free(h->items[i].ext);
    for (int i = 0; i < h->n_refs; i++)
        rt_free(h->refs[i].to);
    rt_free(h->items);
    rt_free(h->refs);
    rt_free(h->props);
    rt_free(h);
    return ok;
}

bool heif_primary_planes(const uint8_t *data, size_t size, uint8_t **out, size_t *len, char *err, size_t errcap)
{
    *out = NULL;
    *len = 0;
    Heif *h = rt_alloc(sizeof(*h));
    if (!h)
        return false;
    bool ok = parse(h, data, size, err, errcap);
    const Item *it = ok ? item(h, h->primary) : NULL;
    if (it && it->type == FOURCC('g', 'r', 'i', 'd')) {
        const Ref *r = ref_from(h, FOURCC('d', 'i', 'm', 'g'), it->id);
        it = r && r->n ? item(h, r->to[0]) : NULL;
    }
    bool hevc = it && it->type == FOURCC('h', 'v', 'c', '1');
    const Box *c = it ? prop(h, it, hevc ? FOURCC('h', 'v', 'c', 'C') : FOURCC('a', 'v', '1', 'C')) : NULL;
    size_t n = 0;
    uint8_t *d = c ? item_data(h, it, &n) : NULL;
    HevcStill st = { 0 };
    Av1Picture pic = { 0 };
    Planes p = { 0 };
    ok = false;
    if (d && hevc) {
        const uint8_t *cfg = c->d;
        size_t cfg_size = c->n;
        const uint8_t *dd = d;
        if (hevc_still_decode(1, &cfg, &cfg_size, &dd, &n, &st, err, errcap) && st.ok) {
            planes_from_hevc(&st, &p);
            ok = true;
        }
    } else if (d) {
        int op, layer;
        av1_layering(h, it, &op, &layer);
        ok = decode_av1(c->d, c->n, d, n, op, layer, &pic, err, errcap);
        if (ok)
            planes_from_av1(&pic, &p);
    }
    if (ok) {
        colour(h, it, &p);
        int bps = p.bits > 8 ? 2 : 1, sx = p.chroma == 1 || p.chroma == 2, sy = p.chroma == 1;
        int cw = p.chroma ? (p.w + sx) >> sx : 0, ch = p.chroma ? (p.h + sy) >> sy : 0;
        size_t total = 24 + ((size_t)p.w * p.h + 2 * (size_t)cw * ch) * (size_t)bps;
        uint8_t *o = rt_alloc(total);
        if (o) {
            uint32_t head[6] = { (uint32_t)p.w, (uint32_t)p.h, (uint32_t)p.bits, (uint32_t)p.chroma, (uint32_t)p.matrix,
                                 p.full_range };
            memcpy(o, head, 24);
            size_t at = 24;
            for (int k = 0; k < 3; k++) {
                int pw = k ? cw : p.w, ph = k ? ch : p.h;
                for (int y = 0; y < ph; y++) {
                    memcpy(o + at, (const uint8_t *)p.plane[k] + (size_t)y * (size_t)p.stride[k] * (size_t)bps,
                           (size_t)pw * (size_t)bps);
                    at += (size_t)pw * (size_t)bps;
                }
            }
            *out = o;
            *len = total;
        }
        ok = o != NULL;
    } else if (!err[0]) {
        rt_strcpy(err, errcap, "no coded picture to show");
    }
    if (hevc)
        hevc_still_free(&st);
    else if (pic.data[0])
        av1_picture_unref(&pic);
    rt_free(d);
    for (int i = 0; h->items && i < h->n_items; i++)
        rt_free(h->items[i].ext);
    for (int i = 0; i < h->n_refs; i++)
        rt_free(h->refs[i].to);
    rt_free(h->items);
    rt_free(h->refs);
    rt_free(h->props);
    rt_free(h);
    return ok;
}

void heif_free(HeifImage *im)
{
    rt_free(im->pixels);
    memset(im, 0, sizeof(*im));
}
