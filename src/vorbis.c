// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// vorbis.c - the Vorbis I decoder. See vorbis.h. Section numbers refer to
// the Vorbis I specification; where it leaves room (damaged streams, floor
// values out of range), this does what libvorbis, the reference decoder,
// does.
#include "vorbis.h"
#include "vorbis_tables.h"
#include "mdct.h"

#define FAST_BITS 10

// ---------------------------------------------------------------------------
// Bits (2): least significant bit first. Reading past the end of the packet
// sets `eop` and yields zeros.

typedef struct Bits {
    const uint8_t *p;
    size_t len;   // bytes
    uint64_t pos; // bits
    bool eop;
} Bits;

static void bits_init(Bits *b, const uint8_t *p, size_t len)
{
    b->p = p;
    b->len = len;
    b->pos = 0;
    b->eop = false;
}

// The next n <= 32 bits without taking them; zeros past the end.
static uint32_t peek(const Bits *b, int n)
{
    size_t byte = (size_t)(b->pos >> 3);
    uint64_t v = 0;
    for (size_t i = 0; i < 5 && byte + i < b->len; i++)
        v |= (uint64_t)b->p[byte + i] << (8 * i);
    return (uint32_t)((v >> (b->pos & 7)) & ((1ull << n) - 1));
}

static uint32_t get(Bits *b, int n)
{
    if (n == 0)
        return 0;
    if (b->pos + (uint64_t)n > (uint64_t)b->len * 8) {
        b->pos = (uint64_t)b->len * 8;
        b->eop = true;
        return 0;
    }
    uint32_t v = peek(b, n);
    b->pos += (uint64_t)n;
    return v;
}

static int ilog(uint32_t x) // 9.2.1
{
    return x ? 32 - __builtin_clz(x) : 0;
}

// 9.2.2, with the exponent clamped as libvorbis does.
static float float32_unpack(uint32_t x)
{
    double mant = (double)(x & 0x1fffff);
    if (x & 0x80000000u)
        mant = -mant;
    int e = RT_CLAMP((int)((x & 0x7fe00000u) >> 21) - 788, -63, 63);
    return (float)rt_ldexp(mant, e);
}

// ---------------------------------------------------------------------------
// Setup structures

typedef struct Codebook {
    int dims, entries;
    int single;                      // the entry of a book with one codeword, else -1
    int32_t fast[1 << FAST_BITS];    // by the next FAST_BITS bits: entry << 5 | length of a short codeword, else -1
    int32_t (*tree)[2];              // every codeword, a bit at a time: node > 0, -(entry + 1), or 0 for none
    float *values;                   // entries x dims (lookup types 1 and 2), else NULL
} Codebook;

typedef struct Floor {
    int type;
    // type 0
    int order, rate, bark_size, amp_bits, amp_offset, nbooks;
    uint8_t books[16];
    int *bark_map[2]; // for each block size: n/2 entries, then -1
    // type 1
    int partitions, mult, values;
    uint8_t part_class[31];
    uint8_t class_dim[16], class_subs[16], class_master[16];
    int16_t class_books[16][8];
    uint16_t x[65];
    uint8_t sorted[65];     // positions in ascending order of x
    uint8_t low[65], high[65]; // neighbours (9.2.4, 9.2.5)
} Floor;

typedef struct Residue {
    int type, classes, classbook, partvals;
    uint32_t begin, end, psize;
    int16_t books[64][8]; // by class and pass, -1 for none
} Residue;

typedef struct Mapping {
    int submaps, steps;
    uint8_t *mag, *ang; // coupling steps
    uint8_t *mux;       // submap of each channel
    uint8_t sub_floor[16], sub_residue[16];
} Mapping;

struct VorbisDecoder {
    int channels;
    uint32_t rate;
    int bs[2];
    int ncodebooks, nfloors, nresidues, nmappings, nmodes, mode_bits;
    Codebook *books;
    Floor *floors;
    Residue *residues;
    Mapping *maps;
    bool mode_long[64];
    uint8_t mode_map[64];
    // synthesis
    Mdct mdct[2];
    float *slope[2];  // rising half of each block size's window
    float **spec;     // per channel: the spectrum, bs[1]/2
    float **tail;     // per channel: the previous block's windowed right half
    int prev_n;       // the previous block's size, 0 when there is none
    float *time;
    // per packet
    int *floor_y;     // channels x 65 floor 1 values
    float *floor0_coeff;
    uint32_t *floor0_amp;
    bool *floor_used, *nonzero, *skip;
    float **bundle;
    uint8_t *cls;
    size_t cls_size;
    uint32_t *entries_tmp;
    uint8_t position[256]; // WAVE position of each Vorbis channel
};

// ---------------------------------------------------------------------------
// Codebooks (3)

// The greatest v with v^dims <= entries (9.2.3).
static uint32_t lookup1_values(uint32_t entries, int dims)
{
    uint32_t v = 1;
    for (;;) {
        uint64_t p = 1;
        for (int i = 0; i < dims && p <= entries; i++)
            p *= v + 1;
        if (p > entries)
            return v;
        v++;
    }
}

static bool build_huffman(Codebook *cb, const uint8_t *len)
{
    // Codewords (3.2.1): each used entry in order takes the lowest free one of
    // its length. The markers track the next free codeword of each length,
    // as libvorbis's _make_words does.
    uint32_t marker[33] = { 0 }, *code = rt_alloc((size_t)cb->entries * sizeof(uint32_t));
    int used = 0, last = -1;
    size_t total_bits = 0;
    if (!code)
        return false;
    for (int i = 0; i < cb->entries; i++) {
        int l = len[i];
        if (!l)
            continue;
        uint32_t entry = marker[l];
        if (l < 32 && (entry >> l)) { // overpopulated
            rt_free(code);
            return false;
        }
        code[i] = entry;
        used++;
        last = i;
        total_bits += (size_t)l;
        for (int j = l; j > 0; j--) { // step past this node
            if (marker[j] & 1) {
                marker[j] = j == 1 ? marker[1] + 1 : marker[j - 1] << 1;
                break;
            }
            marker[j]++;
        }
        for (int j = l + 1; j < 33; j++) { // longer codes can't grow below this leaf
            if ((marker[j] >> 1) != entry)
                break;
            entry = marker[j];
            marker[j] = marker[j - 1] << 1;
        }
    }

    for (int i = 0; i < 1 << FAST_BITS; i++)
        cb->fast[i] = -1;
    cb->single = used == 1 ? last : -1;
    if (used <= 1) {
        rt_free(code);
        return true;
    }
    cb->tree = rt_alloc((total_bits + 1) * sizeof(*cb->tree));
    if (!cb->tree) {
        rt_free(code);
        return false;
    }
    memset(cb->tree, 0, (total_bits + 1) * sizeof(*cb->tree));
    int nodes = 1;
    for (int i = 0; i < cb->entries; i++) {
        int l = len[i];
        if (!l)
            continue;
        uint32_t c = code[i];
        if (l <= FAST_BITS) { // the bits arrive first-bit-lowest: index by the reversed codeword
            uint32_t rev = 0;
            for (int k = 0; k < l; k++)
                rev |= ((c >> k) & 1) << (l - 1 - k);
            for (uint32_t x = rev; x < 1u << FAST_BITS; x += 1u << l)
                cb->fast[x] = i << 5 | l;
        }
        int node = 0;
        for (int k = 0; k < l; k++) {
            int bit = (c >> (l - 1 - k)) & 1;
            int32_t *slot = &cb->tree[node][bit];
            if (k == l - 1) {
                *slot = -(i + 1);
            } else {
                if (*slot < 0)
                    break; // can't happen for a prefix-free assignment
                if (*slot == 0)
                    *slot = nodes++;
                node = *slot;
            }
        }
    }
    rt_free(code);
    return true;
}

static bool read_codebook(Bits *b, Codebook *cb)
{
    if (get(b, 24) != 0x564342)
        return false;
    cb->dims = (int)get(b, 16);
    cb->entries = (int)get(b, 24);
    if (b->eop || !cb->dims || !cb->entries || ilog((uint32_t)cb->dims) + ilog((uint32_t)cb->entries) > 24)
        return false;
    uint8_t *len = rt_alloc((size_t)cb->entries);
    if (!len)
        return false;
    if (!get(b, 1)) { // lengths one by one, maybe sparse
        bool sparse = get(b, 1);
        for (int i = 0; i < cb->entries; i++)
            len[i] = !sparse || get(b, 1) ? (uint8_t)(get(b, 5) + 1) : 0;
    } else { // ordered: counts of each length
        int cur = 0, l = (int)get(b, 5) + 1;
        while (cur < cb->entries && !b->eop) {
            int num = (int)get(b, ilog((uint32_t)(cb->entries - cur)));
            if (cur + num > cb->entries || l > 32) {
                rt_free(len);
                return false;
            }
            memset(len + cur, l, (size_t)num);
            cur += num;
            l++;
        }
    }
    bool ok = !b->eop && build_huffman(cb, len);

    // Vector lookup (3.2.1): values from a lattice (1) or listed (2)
    int type = ok ? (int)get(b, 4) : 0;
    if (type == 1 || type == 2) {
        float min = float32_unpack(get(b, 32)), delta = float32_unpack(get(b, 32));
        int value_bits = (int)get(b, 4) + 1;
        bool sequence = get(b, 1);
        uint32_t nvals = type == 1 ? lookup1_values((uint32_t)cb->entries, cb->dims)
                                   : (uint32_t)cb->entries * (uint32_t)cb->dims;
        uint32_t *mult = rt_alloc((size_t)nvals * sizeof(uint32_t));
        cb->values = rt_alloc((size_t)cb->entries * (size_t)cb->dims * sizeof(float));
        ok = mult && cb->values;
        for (uint32_t i = 0; ok && i < nvals; i++)
            mult[i] = get(b, value_bits);
        ok = ok && !b->eop;
        for (int e = 0; ok && e < cb->entries; e++) {
            float last = 0;
            uint64_t div = 1;
            for (int k = 0; k < cb->dims; k++) {
                uint64_t off = type == 1 ? ((uint64_t)e / div) % nvals : (uint64_t)e * (uint64_t)cb->dims + (uint64_t)k;
                float v = (float)mult[off] * delta + min + last;
                if (sequence)
                    last = v;
                cb->values[(size_t)e * (size_t)cb->dims + (size_t)k] = v;
                div *= nvals;
            }
        }
        rt_free(mult);
    } else if (type != 0) {
        ok = false;
    }
    rt_free(len);
    return ok && !b->eop;
}

// An entry number, or -1 at the end of the packet or on a codeword no entry has.
static int decode(const Codebook *cb, Bits *b)
{
    if (cb->single >= 0) { // one codeword: it takes one bit, whatever its value
        get(b, 1);
        return b->eop ? -1 : cb->single;
    }
    if (!cb->tree)
        return -1;
    int32_t f = cb->fast[peek(b, FAST_BITS)];
    if (f >= 0 && b->pos + (uint64_t)(f & 31) <= (uint64_t)b->len * 8) {
        b->pos += (uint64_t)(f & 31);
        return f >> 5;
    }
    int node = 0;
    for (;;) {
        int bit = (int)get(b, 1);
        if (b->eop)
            return -1;
        int32_t next = cb->tree[node][bit];
        if (next <= 0)
            return next < 0 ? -next - 1 : -1;
        node = next;
    }
}

// ---------------------------------------------------------------------------
// Floors (6, 7)

static bool read_floor(VorbisDecoder *d, Bits *b, Floor *f)
{
    f->type = (int)get(b, 16);
    if (f->type == 0) {
        f->order = (int)get(b, 8);
        f->rate = (int)get(b, 16);
        f->bark_size = (int)get(b, 16);
        f->amp_bits = (int)get(b, 6);
        f->amp_offset = (int)get(b, 8);
        f->nbooks = (int)get(b, 4) + 1;
        for (int i = 0; i < f->nbooks; i++) {
            f->books[i] = (uint8_t)get(b, 8);
            if (f->books[i] >= d->ncodebooks)
                return false;
        }
        return !b->eop && f->order > 0 && f->rate > 0 && f->bark_size > 0;
    }
    if (f->type != 1)
        return false;

    f->partitions = (int)get(b, 5);
    int max_class = -1;
    for (int i = 0; i < f->partitions; i++) {
        f->part_class[i] = (uint8_t)get(b, 4);
        max_class = RT_MAX(max_class, f->part_class[i]);
    }
    for (int i = 0; i <= max_class; i++) {
        f->class_dim[i] = (uint8_t)(get(b, 3) + 1);
        f->class_subs[i] = (uint8_t)get(b, 2);
        if (f->class_subs[i]) {
            f->class_master[i] = (uint8_t)get(b, 8);
            if (f->class_master[i] >= d->ncodebooks)
                return false;
        }
        for (int j = 0; j < 1 << f->class_subs[i]; j++) {
            f->class_books[i][j] = (int16_t)((int)get(b, 8) - 1);
            if (f->class_books[i][j] >= d->ncodebooks)
                return false;
        }
    }
    f->mult = (int)get(b, 2) + 1;
    int rangebits = (int)get(b, 4);
    f->x[0] = 0;
    f->x[1] = (uint16_t)(1 << rangebits);
    f->values = 2;
    for (int i = 0; i < f->partitions; i++) {
        for (int j = 0; j < f->class_dim[f->part_class[i]]; j++) {
            if (f->values >= 65)
                return false;
            f->x[f->values++] = (uint16_t)get(b, rangebits);
        }
    }
    if (b->eop)
        return false;

    // Sorted order and neighbours; the positions must differ
    for (int i = 0; i < f->values; i++)
        f->sorted[i] = (uint8_t)i;
    for (int i = 1; i < f->values; i++) {
        uint8_t v = f->sorted[i];
        int j = i - 1;
        for (; j >= 0 && f->x[f->sorted[j]] > f->x[v]; j--)
            f->sorted[j + 1] = f->sorted[j];
        f->sorted[j + 1] = v;
    }
    for (int i = 1; i < f->values; i++)
        if (f->x[f->sorted[i]] == f->x[f->sorted[i - 1]])
            return false;
    for (int i = 2; i < f->values; i++) {
        int lo = 0, hi = 1;
        for (int j = 0; j < i; j++) {
            if (f->x[j] < f->x[i] && f->x[j] > f->x[lo])
                lo = j;
            if (f->x[j] > f->x[i] && f->x[j] < f->x[hi])
                hi = j;
        }
        f->low[i] = (uint8_t)lo;
        f->high[i] = (uint8_t)hi;
    }
    return true;
}

static double bark(double x)
{
    return 13.1 * rt_atan(0.00074 * x) + 2.24 * rt_atan(0.0000000185 * x * x) + 0.0001 * x;
}

static bool floor0_maps(VorbisDecoder *d, Floor *f)
{
    for (int k = 0; k < 2; k++) {
        int n = d->bs[k] / 2;
        f->bark_map[k] = rt_alloc((size_t)(n + 1) * sizeof(int));
        if (!f->bark_map[k])
            return false;
        double scale = f->bark_size / bark(0.5 * f->rate);
        for (int i = 0; i < n; i++) {
            int v = (int)(bark((double)f->rate * i / (2.0 * n)) * scale);
            f->bark_map[k][i] = RT_MIN(v, f->bark_size - 1);
        }
        f->bark_map[k][n] = -1;
    }
    return true;
}

// Floor 0 of one channel: its amplitude and line spectral pairs (6.2.2).
static bool floor0_decode(const VorbisDecoder *d, const Floor *f, Bits *b, float *coeff, uint32_t *amp)
{
    uint32_t a = get(b, f->amp_bits);
    if (!a || b->eop)
        return false;
    int book = (int)get(b, ilog((uint32_t)f->nbooks));
    if (b->eop || book >= f->nbooks)
        return false;
    const Codebook *cb = &d->books[f->books[book]];
    if (!cb->values)
        return false;
    float last = 0;
    for (int k = 0; k < f->order;) {
        int e = decode(cb, b);
        if (e < 0)
            return false;
        const float *v = &cb->values[(size_t)e * (size_t)cb->dims];
        for (int j = 0; j < cb->dims && k < f->order; j++)
            coeff[k++] = v[j] + last;
        last = coeff[k - 1];
    }
    *amp = a;
    return true;
}

// The LSP filter's response on the Bark-mapped frequencies, applied to the spectrum (6.2.3).
static void floor0_apply(const Floor *f, const int *map, int n, uint32_t amp, const float *coeff, float *spec)
{
    double c[256];
    for (int j = 0; j < f->order; j++)
        c[j] = rt_cos(coeff[j]);
    double scale = (double)amp * f->amp_offset / (double)((1ull << f->amp_bits) - 1);
    for (int i = 0; i < n;) {
        int k = map[i];
        double cw = rt_cos(RT_PI * k / f->bark_size), p, q;
        if (f->order & 1) {
            p = 1 - cw * cw;
            q = 0.25;
            for (int j = 0; j < (f->order - 1) / 2; j++)
                p *= 4 * (c[2 * j + 1] - cw) * (c[2 * j + 1] - cw);
            for (int j = 0; j <= (f->order - 1) / 2; j++)
                q *= 4 * (c[2 * j] - cw) * (c[2 * j] - cw);
        } else {
            p = (1 - cw) / 2;
            q = (1 + cw) / 2;
            for (int j = 0; j < f->order / 2; j++) {
                p *= 4 * (c[2 * j + 1] - cw) * (c[2 * j + 1] - cw);
                q *= 4 * (c[2 * j] - cw) * (c[2 * j] - cw);
            }
        }
        double e = p + q > 1e-30 ? 0.11512925 * (scale / rt_sqrt(p + q) - f->amp_offset) : 20;
        float v = (float)rt_exp2(RT_MIN(e, 20.0) * 1.4426950408889634);
        do
            spec[i++] *= v;
        while (i < n && map[i] == k);
    }
}

static int render_point(int x0, int y0, int x1, int y1, int x) // 9.2.6
{
    int dy = y1 - y0, adx = x1 - x0, ady = dy < 0 ? -dy : dy, off = ady * (x - x0) / adx;
    return dy < 0 ? y0 - off : y0 + off;
}

// Floor 1 of one channel (7.2.3) and its amplitude synthesis (7.2.4 step 1).
// A value flagged 0x8000 is not used as a line end in step 2.
static bool floor1_decode(const VorbisDecoder *d, const Floor *f, Bits *b, int *y)
{
    static const int ranges[4] = { 256, 128, 86, 64 };
    if (!get(b, 1))
        return false;
    int range = ranges[f->mult - 1], rbits = ilog((uint32_t)range - 1);
    y[0] = (int)get(b, rbits);
    y[1] = (int)get(b, rbits);
    for (int i = 0, off = 2; i < f->partitions; i++) {
        int cls = f->part_class[i], cdim = f->class_dim[cls], cbits = f->class_subs[cls], cval = 0;
        if (cbits) {
            cval = decode(&d->books[f->class_master[cls]], b);
            if (cval < 0)
                return false;
        }
        for (int j = 0; j < cdim; j++) {
            int book = f->class_books[cls][cval & ((1 << cbits) - 1)];
            cval >>= cbits;
            y[off + j] = 0;
            if (book >= 0 && (y[off + j] = decode(&d->books[book], b)) < 0)
                return false;
        }
        off += cdim;
    }
    if (b->eop)
        return false;

    for (int i = 2; i < f->values; i++) {
        int lo = f->low[i], hi = f->high[i];
        int predicted = render_point(f->x[lo], y[lo] & 0x7fff, f->x[hi], y[hi] & 0x7fff, f->x[i]);
        int hiroom = range - predicted, loroom = predicted, room = (hiroom < loroom ? hiroom : loroom) * 2;
        int val = y[i];
        if (val) {
            if (val >= room)
                val = hiroom > loroom ? val - loroom : -1 - (val - hiroom);
            else
                val = val & 1 ? -((val + 1) >> 1) : val >> 1;
            y[i] = (val + predicted) & 0x7fff;
            y[lo] &= 0x7fff;
            y[hi] &= 0x7fff;
        } else {
            y[i] = predicted | 0x8000;
        }
    }
    return true;
}

static void render_line(int n, int x0, int x1, int y0, int y1, float *d) // 9.2.7, multiplying
{
    int dy = y1 - y0, adx = x1 - x0, ady = dy < 0 ? -dy : dy, base = dy / adx, sy = dy < 0 ? base - 1 : base + 1;
    int x = x0, y = y0, err = 0;
    ady -= (base < 0 ? -base : base) * adx;
    if (n > x1)
        n = x1;
    if (x < n)
        d[x] *= floor1_inverse_db[y];
    while (++x < n) {
        err += ady;
        if (err >= adx) {
            err -= adx;
            y += sy;
        } else {
            y += base;
        }
        d[x] *= floor1_inverse_db[y];
    }
}

// The piecewise line curve (7.2.4 step 2), applied to the spectrum.
static void floor1_apply(const Floor *f, const int *y, float *spec, int n)
{
    int lx = 0, hx = 0, ly = RT_CLAMP(y[0] * f->mult, 0, 255);
    for (int j = 1; j < f->values; j++) {
        int i = f->sorted[j];
        if (y[i] & 0x8000)
            continue;
        hx = f->x[i];
        int hy = RT_CLAMP(y[i] * f->mult, 0, 255);
        render_line(n, lx, hx, ly, hy, spec);
        lx = hx;
        ly = hy;
    }
    for (int j = hx; j < n; j++)
        spec[j] *= floor1_inverse_db[ly];
}

// ---------------------------------------------------------------------------
// Residues (8)

static bool read_residue(VorbisDecoder *d, Bits *b, Residue *r)
{
    r->type = (int)get(b, 16);
    if (r->type > 2)
        return false;
    r->begin = get(b, 24);
    r->end = get(b, 24);
    r->psize = get(b, 24) + 1;
    r->classes = (int)get(b, 6) + 1;
    r->classbook = (int)get(b, 8);
    if (r->classbook >= d->ncodebooks)
        return false;
    uint8_t cascade[64];
    for (int i = 0; i < r->classes; i++) {
        int low = (int)get(b, 3), high = get(b, 1) ? (int)get(b, 5) : 0;
        cascade[i] = (uint8_t)(high * 8 + low);
    }
    for (int i = 0; i < r->classes; i++) {
        for (int j = 0; j < 8; j++) {
            r->books[i][j] = -1;
            if (cascade[i] & (1 << j)) {
                int book = (int)get(b, 8);
                if (book >= d->ncodebooks || !d->books[book].values)
                    return false;
                r->books[i][j] = (int16_t)book;
            }
        }
    }
    // The classbook's vectors of class numbers must fit its entries (as libvorbis checks)
    const Codebook *cb = &d->books[r->classbook];
    r->partvals = 1;
    for (int k = 0; k < cb->dims; k++) {
        r->partvals *= r->classes;
        if (r->partvals > cb->entries)
            return false;
    }
    return !b->eop;
}

// Add one partition to vector v at `off` (formats 0 and 1, 8.6.3, 8.6.4);
// false at the end of the packet.
static bool decode_partition(VorbisDecoder *d, const Codebook *cb, int type, Bits *b, float *v, uint32_t psize)
{
    int dims = cb->dims;
    if (type == 0) { // interleaved by the dimension; all codewords first, as libvorbis does
        uint32_t step = psize / (uint32_t)dims;
        for (uint32_t i = 0; i < step; i++) {
            int e = decode(cb, b);
            if (e < 0)
                return false;
            d->entries_tmp[i] = (uint32_t)e;
        }
        for (uint32_t i = 0; i < step; i++) {
            const float *t = &cb->values[(size_t)d->entries_tmp[i] * (size_t)dims];
            for (int j = 0; j < dims; j++)
                v[i + (uint32_t)j * step] += t[j];
        }
        return true;
    }
    for (uint32_t i = 0; i < psize;) {
        int e = decode(cb, b);
        if (e < 0)
            return false;
        const float *t = &cb->values[(size_t)e * (size_t)dims];
        for (int j = 0; j < dims && i < psize; j++)
            v[i++] += t[j];
    }
    return true;
}

// Decode `ch` vectors of n values with residue r (8.6.2); vectors marked
// `skip` stay zero (format 2 decodes all of them unless all are skipped).
static void decode_residue(VorbisDecoder *d, const Residue *r, Bits *b, float **v, const bool *skip, int ch, int n)
{
    const Codebook *classbook = &d->books[r->classbook];
    int cpw = classbook->dims;
    if (r->type == 2) {
        bool any = false;
        for (int j = 0; j < ch; j++)
            any |= !skip[j];
        if (!any)
            return;
    }
    uint32_t size = (uint32_t)n * (r->type == 2 ? (uint32_t)ch : 1);
    uint32_t begin = RT_MIN(r->begin, size), end = RT_MIN(r->end, size);
    if (end <= begin)
        return;
    uint32_t parts = (end - begin) / r->psize;
    int vectors = r->type == 2 ? 1 : ch;
    size_t stride = (size_t)parts + (size_t)cpw;
    if (!parts || stride * (size_t)vectors > d->cls_size)
        return;

    for (int pass = 0; pass < 8; pass++) {
        for (uint32_t p = 0; p < parts;) {
            if (pass == 0) { // class numbers of the next cpw partitions, one codeword per vector
                for (int j = 0; j < vectors; j++) {
                    if (r->type != 2 && skip[j])
                        continue;
                    int temp = decode(classbook, b);
                    if (temp < 0 || temp >= r->partvals)
                        return;
                    for (int i = cpw - 1; i >= 0; i--) {
                        d->cls[(size_t)j * stride + p + (size_t)i] = (uint8_t)(temp % r->classes);
                        temp /= r->classes;
                    }
                }
            }
            for (int i = 0; i < cpw && p < parts; i++, p++) {
                for (int j = 0; j < vectors; j++) {
                    if (r->type != 2 && skip[j])
                        continue;
                    int book = r->books[d->cls[(size_t)j * stride + p]][pass];
                    if (book < 0)
                        continue;
                    const Codebook *cb = &d->books[book];
                    uint32_t off = begin + p * r->psize;
                    if (r->type != 2) {
                        if (!decode_partition(d, cb, r->type, b, v[j] + off, r->psize))
                            return;
                        continue;
                    }
                    // Format 2: one vector with the channels interleaved (8.6.5)
                    for (uint32_t k = 0; k < r->psize;) {
                        int e = decode(cb, b);
                        if (e < 0)
                            return;
                        const float *t = &cb->values[(size_t)e * (size_t)cb->dims];
                        for (int m = 0; m < cb->dims && k < r->psize; m++, k++) {
                            uint32_t f = off + k;
                            v[f % (uint32_t)ch][f / (uint32_t)ch] += t[m];
                        }
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Setup (4.2)

void vorbis_destroy(VorbisDecoder *d)
{
    if (!d)
        return;
    for (int i = 0; d->books && i < d->ncodebooks; i++) {
        rt_free(d->books[i].tree);
        rt_free(d->books[i].values);
    }
    for (int i = 0; d->floors && i < d->nfloors; i++) {
        rt_free(d->floors[i].bark_map[0]);
        rt_free(d->floors[i].bark_map[1]);
    }
    for (int i = 0; d->maps && i < d->nmappings; i++) {
        rt_free(d->maps[i].mag);
        rt_free(d->maps[i].mux);
    }
    for (int i = 0; i < 2; i++) {
        mdct_free(&d->mdct[i]);
        rt_free(d->slope[i]);
    }
    if (d->spec)
        rt_free(d->spec[0]);
    rt_free(d->spec);
    rt_free(d->books);
    rt_free(d->floors);
    rt_free(d->residues);
    rt_free(d->maps);
    rt_free(d->time);
    rt_free(d->floor_y);
    rt_free(d->floor0_coeff);
    rt_free(d->floor0_amp);
    rt_free(d->floor_used);
    rt_free(d->bundle);
    rt_free(d->cls);
    rt_free(d->entries_tmp);
    rt_free(d);
}

static bool read_setup(VorbisDecoder *d, Bits *b, char *err, size_t errcap)
{
    d->ncodebooks = (int)get(b, 8) + 1;
    d->books = rt_alloc((size_t)d->ncodebooks * sizeof(Codebook));
    if (!d->books)
        return false;
    memset(d->books, 0, (size_t)d->ncodebooks * sizeof(Codebook));
    for (int i = 0; i < d->ncodebooks; i++) {
        if (!read_codebook(b, &d->books[i])) {
            rt_snprintf(err, errcap, "bad Vorbis codebook %d", i);
            return false;
        }
    }
    int times = (int)get(b, 6) + 1;
    for (int i = 0; i < times; i++)
        if (get(b, 16))
            return false;

    d->nfloors = (int)get(b, 6) + 1;
    d->floors = rt_alloc((size_t)d->nfloors * sizeof(Floor));
    if (!d->floors)
        return false;
    memset(d->floors, 0, (size_t)d->nfloors * sizeof(Floor));
    for (int i = 0; i < d->nfloors; i++) {
        if (!read_floor(d, b, &d->floors[i]) || (d->floors[i].type == 0 && !floor0_maps(d, &d->floors[i]))) {
            rt_snprintf(err, errcap, "bad Vorbis floor %d", i);
            return false;
        }
    }

    d->nresidues = (int)get(b, 6) + 1;
    d->residues = rt_alloc((size_t)d->nresidues * sizeof(Residue));
    if (!d->residues)
        return false;
    for (int i = 0; i < d->nresidues; i++) {
        if (!read_residue(d, b, &d->residues[i])) {
            rt_snprintf(err, errcap, "bad Vorbis residue %d", i);
            return false;
        }
    }

    d->nmappings = (int)get(b, 6) + 1;
    d->maps = rt_alloc((size_t)d->nmappings * sizeof(Mapping));
    if (!d->maps)
        return false;
    memset(d->maps, 0, (size_t)d->nmappings * sizeof(Mapping));
    int chbits = ilog((uint32_t)d->channels - 1);
    for (int i = 0; i < d->nmappings; i++) {
        Mapping *m = &d->maps[i];
        if (get(b, 16) != 0)
            return false;
        m->submaps = get(b, 1) ? (int)get(b, 4) + 1 : 1;
        m->steps = get(b, 1) ? (int)get(b, 8) + 1 : 0;
        m->mag = rt_alloc((size_t)m->steps * 2 + 1);
        m->mux = rt_alloc((size_t)d->channels);
        if (!m->mag || !m->mux)
            return false;
        m->ang = m->mag + m->steps;
        for (int j = 0; j < m->steps; j++) {
            m->mag[j] = (uint8_t)get(b, chbits);
            m->ang[j] = (uint8_t)get(b, chbits);
            if (m->mag[j] == m->ang[j] || m->mag[j] >= d->channels || m->ang[j] >= d->channels)
                return false;
        }
        if (get(b, 2))
            return false;
        for (int c = 0; c < d->channels; c++) {
            m->mux[c] = (uint8_t)(m->submaps > 1 ? get(b, 4) : 0);
            if (m->mux[c] >= m->submaps)
                return false;
        }
        for (int s = 0; s < m->submaps; s++) {
            get(b, 8);
            m->sub_floor[s] = (uint8_t)get(b, 8);
            m->sub_residue[s] = (uint8_t)get(b, 8);
            if (m->sub_floor[s] >= d->nfloors || m->sub_residue[s] >= d->nresidues)
                return false;
        }
    }

    d->nmodes = (int)get(b, 6) + 1;
    for (int i = 0; i < d->nmodes; i++) {
        d->mode_long[i] = get(b, 1);
        if (get(b, 16) || get(b, 16))
            return false;
        d->mode_map[i] = (uint8_t)get(b, 8);
        if (d->mode_map[i] >= d->nmappings)
            return false;
    }
    d->mode_bits = ilog((uint32_t)d->nmodes - 1);
    return get(b, 1) == 1 && !b->eop;
}

// For each WAVE position (speaker mask order), the Vorbis channel (4.3.9).
static const uint8_t wave_order[9][8] = {
    { 0 }, { 0 }, { 0, 1 }, { 0, 2, 1 }, { 0, 1, 2, 3 }, { 0, 2, 1, 3, 4 }, { 0, 2, 1, 5, 3, 4 },
    { 0, 2, 1, 6, 5, 3, 4 }, { 0, 2, 1, 7, 5, 6, 3, 4 },
};

uint32_t vorbis_channel_mask(int channels)
{
    static const uint32_t masks[9] = { 0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3f, 0x70f, 0x63f };
    return channels >= 1 && channels <= 8 ? masks[channels] : 0;
}

VorbisDecoder *vorbis_create(const uint8_t *ident, size_t ident_len, const uint8_t *setup, size_t setup_len,
                             char *err, size_t errcap)
{
    if (errcap)
        err[0] = 0;
    // Identification header (4.2.2)
    if (ident_len < 30 || ident[0] != 1 || memcmp(ident + 1, "vorbis", 6) || setup_len < 8 || setup[0] != 5
        || memcmp(setup + 1, "vorbis", 6)) {
        rt_snprintf(err, errcap, "not Vorbis headers");
        return NULL;
    }
    Bits b;
    bits_init(&b, ident + 7, ident_len - 7);
    uint32_t version = get(&b, 32);
    int channels = (int)get(&b, 8);
    uint32_t rate = get(&b, 32);
    get(&b, 32);
    get(&b, 32);
    get(&b, 32);
    int e0 = (int)get(&b, 4), e1 = (int)get(&b, 4);
    if (version || !channels || !rate || e0 < 6 || e1 > 13 || e0 > e1 || get(&b, 1) != 1 || b.eop) {
        rt_snprintf(err, errcap, "unsupported Vorbis stream");
        return NULL;
    }
    VorbisDecoder *d = rt_alloc(sizeof(*d));
    if (!d)
        return NULL;
    memset(d, 0, sizeof(*d));
    d->channels = channels;
    d->rate = rate;
    d->bs[0] = 1 << e0;
    d->bs[1] = 1 << e1;
    for (int c = 0; c < channels; c++)
        d->position[channels <= 8 ? wave_order[channels][c] : c] = (uint8_t)c;

    bits_init(&b, setup + 7, setup_len - 7);
    if (!read_setup(d, &b, err, errcap)) {
        if (errcap && !err[0])
            rt_snprintf(err, errcap, "damaged Vorbis setup header");
        vorbis_destroy(d);
        return NULL;
    }

    // Synthesis tables and buffers
    int half = d->bs[1] / 2;
    size_t cls_size = 0;
    for (int i = 0; i < d->nresidues; i++) {
        const Residue *r = &d->residues[i];
        uint32_t size = (uint32_t)half * (r->type == 2 ? (uint32_t)channels : 1);
        uint32_t begin = RT_MIN(r->begin, size), end = RT_MIN(r->end, size);
        size_t parts = end > begin ? (end - begin) / r->psize : 0;
        size_t need = (parts + (size_t)d->books[r->classbook].dims) * (r->type == 2 ? 1 : (size_t)channels);
        cls_size = RT_MAX(cls_size, need);
    }
    d->cls_size = cls_size;
    d->spec = rt_alloc((size_t)channels * 2 * sizeof(float *));
    d->bundle = rt_alloc((size_t)channels * sizeof(float *));
    d->time = rt_alloc((size_t)d->bs[1] * sizeof(float));
    d->floor_y = rt_alloc((size_t)channels * 65 * sizeof(int));
    d->floor0_coeff = rt_alloc((size_t)channels * 256 * sizeof(float));
    d->floor0_amp = rt_alloc((size_t)channels * sizeof(uint32_t));
    d->floor_used = rt_alloc((size_t)channels * 3);
    d->cls = rt_alloc(cls_size + 1);
    d->entries_tmp = rt_alloc((size_t)half * sizeof(uint32_t));
    bool ok = d->spec && d->bundle && d->time && d->floor_y && d->floor0_coeff && d->floor0_amp && d->floor_used
           && d->cls && d->entries_tmp;
    if (ok) {
        d->spec[0] = rt_alloc((size_t)channels * 2 * (size_t)half * sizeof(float));
        ok = d->spec[0] != NULL;
    }
    if (ok) {
        d->tail = d->spec + channels;
        for (int c = 0; c < channels; c++) {
            d->spec[c] = d->spec[0] + (size_t)c * (size_t)half;
            d->tail[c] = d->spec[0] + (size_t)(channels + c) * (size_t)half;
        }
        d->nonzero = d->floor_used + channels;
        d->skip = d->nonzero + channels;
        for (int k = 0; k < 2 && ok; k++) {
            int n = d->bs[k];
            ok = mdct_init(&d->mdct[k], n) && (d->slope[k] = rt_alloc((size_t)(n / 2) * sizeof(float)));
            for (int i = 0; ok && i < n / 2; i++) {
                double s = rt_sin((i + 0.5) / (n / 2) * RT_PI / 2);
                d->slope[k][i] = (float)rt_sin(RT_PI / 2 * s * s);
            }
        }
    }
    if (!ok) {
        rt_snprintf(err, errcap, "out of memory");
        vorbis_destroy(d);
        return NULL;
    }
    return d;
}

int vorbis_channels(const VorbisDecoder *d)
{
    return d->channels;
}

uint32_t vorbis_rate(const VorbisDecoder *d)
{
    return d->rate;
}

int vorbis_long_block(const VorbisDecoder *d)
{
    return d->bs[1];
}

void vorbis_reset(VorbisDecoder *d)
{
    d->prev_n = 0;
}

// ---------------------------------------------------------------------------
// Audio packets (4.3)

// Packet type, mode and window flags; false if the packet isn't audio.
static bool packet_start(const VorbisDecoder *d, Bits *b, int *mode, bool *prev_long, bool *next_long)
{
    if (get(b, 1) != 0 || b->eop)
        return false;
    *mode = (int)get(b, d->mode_bits);
    if (b->eop || *mode >= d->nmodes)
        return false;
    *prev_long = *next_long = d->mode_long[*mode];
    if (d->mode_long[*mode]) {
        *prev_long = get(b, 1);
        *next_long = get(b, 1);
    }
    return !b->eop;
}

int vorbis_packet_blocksize(const VorbisDecoder *d, const uint8_t *p, size_t n)
{
    Bits b;
    int mode;
    bool prev_long, next_long;
    bits_init(&b, p, n);
    return packet_start(d, &b, &mode, &prev_long, &next_long) ? d->bs[d->mode_long[mode]] : 0;
}

int vorbis_decode(VorbisDecoder *d, const uint8_t *p, size_t len, float *pcm)
{
    Bits b;
    int mode;
    bool prev_long, next_long;
    bits_init(&b, p, len);
    if (!packet_start(d, &b, &mode, &prev_long, &next_long))
        return 0;
    int n = d->bs[d->mode_long[mode]], half = n / 2, ch = d->channels;
    const Mapping *map = &d->maps[d->mode_map[mode]];

    // Floors, in channel order (4.3.2); then channels coupled to a used one are used too (4.3.3)
    for (int c = 0; c < ch; c++) {
        const Floor *f = &d->floors[map->sub_floor[map->mux[c]]];
        memset(d->spec[c], 0, (size_t)half * sizeof(float));
        d->floor_used[c] = f->type == 1 ? floor1_decode(d, f, &b, d->floor_y + c * 65)
                                        : floor0_decode(d, f, &b, d->floor0_coeff + c * 256, &d->floor0_amp[c]);
        d->nonzero[c] = d->floor_used[c];
    }
    for (int i = 0; i < map->steps; i++) {
        if (d->nonzero[map->mag[i]] || d->nonzero[map->ang[i]])
            d->nonzero[map->mag[i]] = d->nonzero[map->ang[i]] = true;
    }

    // Residues, by submap (4.3.4)
    for (int s = 0; s < map->submaps; s++) {
        int count = 0;
        for (int c = 0; c < ch; c++) {
            if (map->mux[c] == s) {
                d->bundle[count] = d->spec[c];
                d->skip[count++] = !d->nonzero[c];
            }
        }
        decode_residue(d, &d->residues[map->sub_residue[s]], &b, d->bundle, d->skip, count, half);
    }

    // Inverse coupling (4.3.5)
    for (int i = map->steps - 1; i >= 0; i--) {
        float *pm = d->spec[map->mag[i]], *pa = d->spec[map->ang[i]];
        for (int j = 0; j < half; j++) {
            float m = pm[j], a = pa[j];
            if (m > 0) {
                if (a > 0) {
                    pa[j] = m - a;
                } else {
                    pa[j] = m;
                    pm[j] = m + a;
                }
            } else {
                if (a > 0) {
                    pa[j] = m + a;
                } else {
                    pa[j] = m;
                    pm[j] = m - a;
                }
            }
        }
    }

    // Floor curves times residues (4.3.6); a channel without a floor stays silent
    for (int c = 0; c < ch; c++) {
        const Floor *f = &d->floors[map->sub_floor[map->mux[c]]];
        if (!d->floor_used[c])
            memset(d->spec[c], 0, (size_t)half * sizeof(float));
        else if (f->type == 1)
            floor1_apply(f, d->floor_y + c * 65, d->spec[c], half);
        else
            floor0_apply(f, f->bark_map[d->mode_long[mode]], half, d->floor0_amp[c], d->floor0_coeff + c * 256,
                         d->spec[c]);
    }

    // Inverse MDCT, window (4.3.1), overlap with the previous block's right half (4.3.8)
    bool is_long = d->mode_long[mode];
    int ln = is_long && prev_long ? d->bs[1] : d->bs[0], rn = is_long && next_long ? d->bs[1] : d->bs[0];
    if (!is_long)
        ln = rn = n;
    int left_begin = n / 4 - ln / 4, left_end = left_begin + ln / 2;
    int right_begin = 3 * n / 4 - rn / 4, right_end = right_begin + rn / 2;
    const float *lslope = d->slope[ln == d->bs[1]], *rslope = d->slope[rn == d->bs[1]];
    int pn = d->prev_n, out = pn ? pn / 4 + n / 4 : 0, shift = n / 4 - pn / 4;
    float *t = d->time;
    for (int c = 0; c < ch; c++) {
        mdct_inverse(&d->mdct[is_long], d->spec[c], t);
        for (int i = 0; i < left_begin; i++)
            t[i] = 0;
        for (int i = left_begin; i < left_end; i++)
            t[i] *= lslope[i - left_begin];
        for (int i = right_begin; i < right_end; i++)
            t[i] *= rslope[rn / 2 - 1 - (i - right_begin)];
        for (int i = right_end; i < n; i++)
            t[i] = 0;

        int pos = d->position[c];
        const float *tail = d->tail[c];
        for (int i = 0; i < out; i++) {
            int j = i + shift;
            float v = (i < pn / 2 ? tail[i] : 0) + (j >= 0 ? t[j] : 0);
            pcm[(size_t)i * (size_t)ch + (size_t)pos] = v;
        }
        memcpy(d->tail[c], t + half, (size_t)half * sizeof(float));
    }
    d->prev_n = n;
    return out;
}
