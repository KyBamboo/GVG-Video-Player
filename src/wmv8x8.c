// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// wmv8x8.c - WMV 8's X8 key frames (see wmv8x8.h). Every table, rule and constant here was measured by building
// frames and reading what Windows' decoder made of them (tools/wmv8probe, README "X8"), then checked to the pixel
// against it on random frames; nothing of Microsoft's decoder was looked into, and no other decoder's source.
//
// The layers, as found: 8x8 luma blocks in raster order, each 2x2 group's chroma pair after its last one. Each block
// predicts from its decoded neighbours' edge pixels: flat neighbourhoods give a solid value, textured ones one of
// twelve spatial predictions chosen by an orientation code read when the edge's range is large (else implied); a DC
// code (final or AC-follows) and AC codes with a scan chosen by the prediction; a DC beside a directional prediction
// adds fixed AC terms; frame bit 0 turns on a quantisation matrix; quantiser 13 up has its own code tables, and below
// 6 every DC and AC level carries one bit more; with the stream's loop switch each block's edges are filtered as soon
// as it is decoded, so later blocks predict from that.
#include "wmv8x8.h"
#include "wmv8x8_tables.h"

// ---------------------------------------------------------------------------
// Code trees, built once

enum { TR_DC = 0, TR_AC = TR_DC + 16, TR_ORL = TR_AC + 32, TR_ORH = TR_ORL + 4, TR_COUNT = TR_ORH + 2 };

typedef struct X8Tree {
    int16_t (*node)[2]; // children: > 0 a node, < 0 -(symbol + 1), 0 none
} X8Tree;

static X8Tree trees[TR_COUNT];
static bool trees_ok;

static bool build(X8Tree *t, const X8Code *codes, int n)
{
    t->node = rt_alloc((size_t)(n + 1) * sizeof(t->node[0]));
    if (!t->node)
        return false;
    int next = 1;
    for (int sym = 0; sym < n; sym++) {
        int node = 0;
        for (int i = codes[sym].len - 1; i >= 0; i--) {
            int bit = (int)((codes[sym].code >> i) & 1);
            if (i == 0) {
                t->node[node][bit] = (int16_t)(-sym - 1);
            } else {
                if (t->node[node][bit] < 0)
                    return false;
                if (!t->node[node][bit]) {
                    if (next > n)
                        return false;
                    t->node[node][bit] = (int16_t)next++;
                }
                node = t->node[node][bit];
            }
        }
    }
    return true;
}

static BOOL CALLBACK init_trees(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    bool ok = true;
    for (int t = 0; t < 16 && ok; t++)
        ok = build(&trees[TR_DC + t], x8_dc_class + x8_dc_start[t], x8_dc_start[t + 1] - x8_dc_start[t]);
    for (int t = 0; t < 32 && ok; t++)
        ok = build(&trees[TR_AC + t], x8_ac[t >> 3][t & 7], 343);
    for (int t = 0; t < 4 && ok; t++)
        ok = build(&trees[TR_ORL + t], x8_orient_lq[t], 12);
    for (int t = 0; t < 2 && ok; t++)
        ok = build(&trees[TR_ORH + t], x8_orient_hq[t], 12);
    trees_ok = ok;
    return TRUE;
}

static INIT_ONCE trees_once = INIT_ONCE_STATIC_INIT;

// The next symbol of a tree, or -1 if the bits are no codeword.
static int vlc(Bits *b, int tree)
{
    const int16_t (*node)[2] = (const int16_t (*)[2])trees[tree].node;
    int n = 0;
    for (int i = 0; i < 32; i++) {
        int v = node[n][bits_u1(b)];
        if (v < 0)
            return -v - 1;
        if (!v || b->overrun)
            return -1;
        n = v;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// State

struct X8State {
    int mbw, mbh, bw, bh;
    uint8_t *count;  // per luma block: the AC codes it read
    uint8_t *pclass; // per luma block: 1 its prediction was 1 (horizontal), 2 if 2 (vertical), else 0
    // this frame
    Bits *b;
    int q, m_chroma;
    bool hq, lowq, qm, loop;
    int dc_table[3], ac_table[4], orient_table;
    uint8_t *pl[3];
    int st[3];
};

X8State *wmv8_x8_create(int mbw, int mbh)
{
    InitOnceExecuteOnce(&trees_once, init_trees, NULL, NULL);
    if (!trees_ok)
        return NULL;
    X8State *s = rt_alloc(sizeof(*s));
    if (!s)
        return NULL;
    s->mbw = mbw;
    s->mbh = mbh;
    s->bw = 2 * mbw;
    s->bh = 2 * mbh;
    s->count = rt_alloc((size_t)s->bw * s->bh);
    s->pclass = rt_alloc((size_t)s->bw * s->bh);
    if (!s->count || !s->pclass) {
        wmv8_x8_destroy(s);
        return NULL;
    }
    return s;
}

void wmv8_x8_destroy(X8State *s)
{
    if (!s)
        return;
    rt_free(s->count);
    rt_free(s->pclass);
    rt_free(s);
}

static inline uint8_t clip8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// A table chosen by 3 bits at a mode's first use in the frame.
static int table3(X8State *s, int *store)
{
    if (*store < 0)
        *store = (int)bits_u(s->b, 3);
    return *store;
}

// ---------------------------------------------------------------------------
// Prediction context: the pixels around a block, missing ones filled as measured

typedef struct Edge {
    int L[8], L6[8]; // the column to the left and the one before it
    int T[16], T6[16]; // the row above (the top-right block's included) and the one above that
    int C;           // the corner
} Edge;

// False for the plane's first block (nothing to predict from: flat 128).
static bool edges(const X8State *s, int p, int by, int bx, int nbw, Edge *e)
{
    const uint8_t *P = s->pl[p];
    int st = s->st[p];
    int y0 = by * 8, x0 = bx * 8;
    bool have_l = bx > 0, have_t = by > 0;
    if (!have_l && !have_t)
        return false;
    if (have_t) {
        const uint8_t *r1 = P + (size_t)(y0 - 1) * st + x0, *r2 = P + (size_t)(y0 - 2) * st + x0;
        bool right = bx + 1 < nbw; // the top-right block exists; else the last pixel above repeated
        for (int i = 0; i < 16; i++) {
            e->T[i] = r1[i < 8 || right ? i : 7];
            e->T6[i] = r2[i < 8 || right ? i : 7];
        }
    }
    if (have_l) {
        for (int i = 0; i < 8; i++) {
            e->L[i] = P[(size_t)(y0 + i) * st + x0 - 1];
            e->L6[i] = P[(size_t)(y0 + i) * st + x0 - 2];
        }
    }
    if (!have_t) { // top row: everything above is the left column's mean
        int sum = 0;
        for (int i = 0; i < 8; i++)
            sum += e->L[i];
        int m = (sum + 4) >> 3;
        for (int i = 0; i < 16; i++)
            e->T[i] = e->T6[i] = m;
        e->C = m;
    } else if (!have_l) { // left column: everything to the left is the mean of the first 8 above
        int sum = 0;
        for (int i = 0; i < 8; i++)
            sum += e->T[i];
        int m = (sum + 4) >> 3;
        for (int i = 0; i < 8; i++)
            e->L[i] = e->L6[i] = m;
        e->C = m;
    } else {
        e->C = P[(size_t)(y0 - 1) * st + x0 - 1];
    }
    return true;
}

static int range_of(const int *a, int n, const int *b, int nb)
{
    int lo = 255, hi = 0;
    for (int i = 0; i < n; i++) {
        lo = RT_MIN(lo, a[i]);
        hi = RT_MAX(hi, a[i]);
    }
    for (int i = 0; i < nb; i++) {
        lo = RT_MIN(lo, b[i]);
        hi = RT_MAX(hi, b[i]);
    }
    return hi - lo;
}

// A flat neighbourhood's solid value: 19 pixels (left column, corner, first 10 above).
static int flat_value(const Edge *e)
{
    int sum = e->C;
    for (int i = 0; i < 8; i++)
        sum += e->L[i];
    for (int i = 0; i < 10; i++)
        sum += e->T[i];
    return ((sum + 9) * 6899) >> 17;
}

// The corner edge: d = 0 the corner, d > 0 the row above's d - 1, d < 0 the left column's -d - 1.
static inline int tl(const Edge *e, int d)
{
    return d == 0 ? e->C : d > 0 ? e->T[d - 1] : e->L[-d - 1];
}

// The smooth prediction's decayed sums along an edge (the top's with T[8..11] for its right columns).
static void smooth_sums(const int *v, bool top, int out[8])
{
    int s0[8] = { 0 }, s1[8] = { 0 };
    for (int i = 0; i < 12; i++) {
        int lo = 0, hi = 7;
        if (i >= 8) {
            if (!top)
                break;
            lo = i < 10 ? 5 : 7;
        }
        int a = v[i] << 4;
        for (int j = lo; j <= hi; j++) {
            int d = i > j ? i - j : j - i;
            if (d & 1)
                s1[j] += a >> (d >> 1);
            else
                s0[j] += a >> (d >> 1);
        }
    }
    for (int j = 0; j < 8; j++)
        out[j] = s0[j] + ((s1[j] * 181 + 128) >> 8);
}

static void predict(const Edge *e, int k, int out[64])
{
    if (k == 0) {
        int ts[8], ls[8];
        smooth_sums(e->T, true, ts);
        smooth_sums(e->L, false, ls);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                out[y * 8 + x] = (ts[x] * x8_smooth[y * 8 + x][0] + ls[y] * x8_smooth[y * 8 + x][1] + 32768) >> 16;
        return;
    }
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            int v, i;
            switch (k) {
            case 1: v = (e->L[y] + e->L6[y] + 1) >> 1; break;
            case 2: v = (e->T[x] + e->T6[x] + 1) >> 1; break;
            case 3: v = ((8 - x) * e->L[y] + x * e->T[x] + 4) >> 3; break;
            case 4: v = ((8 - y) * e->T[x] + y * e->L[y] + 4) >> 3; break;
            case 5: v = tl(e, x - y); break;
            case 6: v = e->T[RT_MIN(x + y + 1, 15)]; break;
            case 7: v = e->L[RT_MIN(x + y + 1, 7)]; break;
            case 8: v = e->T[RT_MIN(x + 2 * y + 2, 15)]; break;
            case 9: v = e->T[RT_MIN(x + ((y + 1) >> 1), 15)]; break;
            case 10:
                i = x - ((y + 1) >> 1);
                v = i >= 0 ? e->T[i] : i == -1 && y - 2 * x - 2 < 0 ? e->C : e->L[y - 2 * x - 2];
                break;
            default: // 11
                v = x >= 2 * y + 1 ? (tl(e, x - 2 * y - 1) + tl(e, x - 2 * y) + 1) >> 1 : tl(e, (x >> 1) - y);
                break;
            }
            out[y * 8 + x] = v;
        }
    }
}

// orientation symbol -> prediction, by the row the neighbours choose
static const uint8_t rows[3][12] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
    { 1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10 },
    { 2, 0, 1, 4, 3, 10, 9, 6, 5, 7, 8, 11 },
};

// the scan of each prediction: A 0, B 1, C 2
static const uint8_t scan_of[12] = { 0, 1, 2, 2, 1, 0, 0, 0, 1, 2, 2, 1 };

// ---------------------------------------------------------------------------
// Residual

// The DC's AC terms by prediction type (x8_accomp*.py): (c D + 2^15) >> 16 added at raster place p.
typedef struct Term {
    uint8_t p;
    int16_t c;
} Term;

static const Term row_terms[] = { { 1, -6269 }, { 3, -708 }, { 5, -172 }, { 7, -73 } };
static const Term col_terms[] = { { 8, -6269 }, { 24, -708 }, { 40, -172 }, { 56, -73 } };
static const Term both_terms[] = {
    { 1, -3811 }, { 8, -3811 }, { 9, 1084 }, { 3, -506 }, { 24, -506 }, { 2, -487 }, { 16, -487 }, { 5, -173 },
    { 40, -173 }, { 4, -135 }, { 32, -135 }, { 10, 135 }, { 17, 135 }, { 11, 135 }, { 25, 135 }, { 6, -61 },
    { 48, -61 }, { 13, 61 }, { 41, 61 }, { 7, -42 }, { 56, -42 }, { 12, 42 }, { 33, 42 }, { 36, 42 },
};

static void compensate(int32_t c[64], int pred)
{
    const Term *t;
    int n;
    if (pred == 1 || pred == 3 || pred == 7) {
        t = row_terms;
        n = 4;
    } else if (pred == 2 || pred == 4 || pred == 9) {
        t = col_terms;
        n = 4;
    } else if (pred == 6 || pred == 8) {
        return;
    } else {
        t = both_terms;
        n = (int)(sizeof(both_terms) / sizeof(both_terms[0]));
    }
    int32_t D = c[0];
    for (int i = 0; i < n; i++)
        c[t[i].p] += (t[i].c * D + 32768) >> 16;
}

// AC codes until a last one: places 1..63 and signed levels; the number of codes, or -1 if damaged.
static int ac_codes(X8State *s, int mode, int est, uint8_t place[64], int level[64])
{
    int pos = 0, n = 0;
    for (;;) {
        n++;
        if (mode == 2 && n >= est)
            mode = 3;
        int t = table3(s, &s->ac_table[mode]);
        int set = (s->hq ? 2 : 0) + (mode <= 1);
        int sym = vlc(s->b, TR_AC + set * 8 + t);
        if (sym < 0)
            return -1;
        const X8Code *c = &x8_ac[set][t][sym];
        int lv, run, last;
        if (c->a == 4) {
            return -1; // (a code no stream can use)
        } else if (c->a >= 2) {
            lv = (int)bits_u(s->b, c->a == 2 ? 4 : 7) + 1;
            run = (int)bits_u(s->b, 6);
            last = (int)bits_u1(s->b);
        } else {
            lv = c->c;
            run = c->b;
            last = c->a;
        }
        if (s->lowq) // below q 6 a bit more before the sign: 2 L - 1 or 2 L
            lv = 2 * lv - 1 + (int)bits_u1(s->b);
        bool neg = bits_u1(s->b);
        pos += run + 1;
        if (pos > 63 || n > 63 || s->b->overrun)
            return -1;
        place[n - 1] = (uint8_t)pos;
        level[n - 1] = neg ? -lv : lv;
        if (last)
            return n;
    }
}

static bool dc_code(X8State *s, int mode, bool *final, int *lv)
{
    int t = table3(s, &s->dc_table[mode]) + (s->hq ? 8 : 0);
    int k = vlc(s->b, TR_DC + t);
    if (k < 0)
        return false;
    const X8Code *c = &x8_dc_class[x8_dc_start[t] + k];
    *final = !c->a;
    int v = c->c;
    if (c->b) {
        v += (int)bits_u(s->b, c->b - 1);
        if (bits_u1(s->b))
            v = -v;
    }
    if (s->lowq) { // below q 6 a bit X more after the sign: sign (2 |L| - X); level 0 stays 0
        int x = (int)bits_u1(s->b);
        if (v)
            v = v < 0 ? -(2 * -v - x) : 2 * v - x;
    }
    *lv = v;
    return !s->b->overrun;
}

static inline int16_t w16(int32_t v)
{
    return (int16_t)(uint16_t)(uint32_t)v;
}

// pred + the transform of c into the block at out (stride st). A block with AC goes through MPEG-2's reference
// transform with the row pass's results kept in 16 bits; the DC alone takes none (x8_fuzz at q 22 and 31).
static void reconstruct(const int pred[64], int32_t c[64], uint8_t *out, int st)
{
    bool ac = false;
    for (int i = 1; i < 64 && !ac; i++)
        ac = c[i] != 0;
    if (!ac) {
        int d = (c[0] + 4) >> 3;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                out[(size_t)y * st + x] = clip8(pred[y * 8 + x] + d);
        return;
    }
    for (int y = 0; y < 8; y++) {
        wmv8_idct_row(c + 8 * y);
        for (int x = 0; x < 8; x++)
            c[8 * y + x] = w16(c[8 * y + x]);
    }
    for (int x = 0; x < 8; x++)
        wmv8_idct_col(c + x, 8);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            out[(size_t)y * st + x] = clip8(pred[y * 8 + x] + c[8 * y + x]);
}

// ---------------------------------------------------------------------------
// Loop filter, one edge: p[0..9] across it (p[4] | p[5]), `step` apart (x8lf.py)

static void filter_edge(uint8_t *px, ptrdiff_t step, int q)
{
    int p[10];
    for (int i = 0; i < 10; i++)
        p[i] = px[(i - 5) * step];
    int thr = (q + 10) >> 3, cnt = 0;
    for (int i = 0; i < 9; i++)
        cnt += (p[i] > p[i + 1] ? p[i] - p[i + 1] : p[i + 1] - p[i]) <= thr;
    int lo = 255, hi = 0;
    for (int i = 1; i <= 8; i++) {
        lo = RT_MIN(lo, p[i]);
        hi = RT_MAX(hi, p[i]);
    }
    if (cnt >= 6 && hi - lo < 2 * q) { // flat: v3..v6 toward the line from v2 to v7
        for (int k = 3; k <= 6; k++)
            px[(k - 5) * step] = (uint8_t)((3 * p[k] + (7 - k) * p[2] + (k - 2) * p[7] + 4) >> 3);
        return;
    }
    // WMV 8's own filter (MPEG-4 Part 2 Annex F, default mode) on v4, v5
    int a0 = (2 * p[3] - 5 * p[4] + 5 * p[5] - 2 * p[6] + 4) >> 3;
    if ((a0 < 0 ? -a0 : a0) >= q)
        return;
    int a1 = (2 * p[1] - 5 * p[2] + 5 * p[3] - 2 * p[4] + 4) >> 3;
    int a2 = (2 * p[5] - 5 * p[6] + 5 * p[7] - 2 * p[8] + 4) >> 3;
    int m = RT_MIN(a0 < 0 ? -a0 : a0, RT_MIN(a1 < 0 ? -a1 : a1, a2 < 0 ? -a2 : a2));
    int a0p = a0 > 0 ? m : a0 < 0 ? -m : 0;
    int d = 5 * (a0p - a0) / 8;
    int lim = (p[4] - p[5]) / 2;
    d = RT_MAX(RT_MIN(0, lim), RT_MIN(d, RT_MAX(0, lim)));
    px[-step] = (uint8_t)(p[4] - d);
    px[0] = (uint8_t)(p[5] + d);
}

// Right after a block: the edge above it, then the one to its left, each unless the block has no residual and a
// prediction that carries on across that edge (0 or 2 above, 0 or 1 to the left).
static void deblock(X8State *s, int p, int by, int bx, bool zero, int pred)
{
    uint8_t *o = s->pl[p] + (size_t)by * 8 * s->st[p] + bx * 8;
    int st = s->st[p];
    if (by && !(zero && (pred == 0 || pred == 2)))
        for (int x = 0; x < 8; x++)
            filter_edge(o + x, st, s->q);
    if (bx && !(zero && (pred == 0 || pred == 1)))
        for (int y = 0; y < 8; y++)
            filter_edge(o + (size_t)y * st, 1, s->q);
}

// ---------------------------------------------------------------------------
// Blocks

// Everything after the prediction: DC, AC, the block's pixels.
static bool residual(X8State *s, int p, int by, int bx, const int pred[64], bool flat, bool corner, int pred_no, int dc_mode,
                     int ac_mode, int est, int m, bool qm, int *codes, bool *zero)
{
    bool final;
    int lv;
    if (!dc_code(s, dc_mode, &final, &lv))
        return false;
    uint8_t *out = s->pl[p] + (size_t)by * 8 * s->st[p] + bx * 8;
    int st = s->st[p];
    *codes = 0;
    *zero = !flat && final && lv == 0;
    if (final && flat && lv >= -1 && lv <= 1) { // levels -1..1 in a flat neighbourhood: a quantised solid value
        int P = pred[0];
        int v = clip8(((lv + ((P * (65536 / m) + 4096) >> 13)) * m + 4) >> 3);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                out[(size_t)y * st + x] = (uint8_t)v;
        return true;
    }
    int32_t c[64] = { 0 };
    c[0] = m * lv;
    if ((lv >= 2 || lv <= -2) && !corner)
        compensate(c, pred_no);
    if (!final) {
        uint8_t place[64];
        int level[64];
        int n = ac_codes(s, ac_mode, est, place, level);
        if (n < 0)
            return false;
        *codes = n;
        const uint8_t *scan = x8_scan[scan_of[pred_no]];
        for (int i = 0; i < n; i++) {
            int a = level[i] < 0 ? -level[i] : level[i];
            int32_t v = 2 * s->q * a + ((s->q - 1) | 1);
            if (level[i] < 0)
                v = -v;
            if (qm)
                v = (v * x8_qm[place[i]]) >> 8;
            c[scan[place[i]]] += v;
        }
    }
    reconstruct(pred, c, out, st);
    return true;
}

static bool luma(X8State *s, int by, int bx)
{
    int bw = s->bw;
    int est;
    if (!by && !bx)
        est = 16;
    else if (!by)
        est = s->count[bx - 1];
    else if (!bx)
        est = s->count[(by - 1) * bw];
    else {
        est = RT_MIN(s->count[by * bw + bx - 1], s->count[(by - 1) * bw + bx]);
        if (bx & by)
            est = RT_MIN(est, s->count[(by - 1) * bw + bx - 1]);
    }
    Edge e;
    int pred[64];
    int raw = 0, pred_no = 0;
    bool flat, corner = !edges(s, 0, by, bx, bw, &e);
    if (corner) {
        flat = true;
        for (int i = 0; i < 64; i++)
            pred[i] = 128;
    } else {
        int rg = !by ? range_of(e.L, 8, NULL, 0) : !bx ? range_of(e.T, 8, NULL, 0) : range_of(e.L, 8, e.T, 8);
        flat = rg < 3;
        if (flat) {
            int v = flat_value(&e);
            for (int i = 0; i < 64; i++)
                pred[i] = v;
            if (rg >= 2 * s->q) { // (q 1 only) a flat block that reads a code: its symbol is its prediction type
                if (s->orient_table < 0)
                    s->orient_table = (int)bits_u(s->b, 2);
                raw = vlc(s->b, TR_ORL + s->orient_table);
                if (raw < 0)
                    return false;
                raw = pred_no = x8_orient_lq[s->orient_table][raw].a;
            }
        } else {
            int row;
            if (!by)
                row = 1;
            else if (!bx)
                row = 2;
            else {
                int a = s->pclass[(by - 1) * bw + bx], b = s->pclass[by * bw + bx - 1], c = s->pclass[(by - 1) * bw + bx - 1];
                row = b == 1 ? 1 : a == 2 ? 2 : a == 1 && b == 2 ? (s->hq ? 1 : c == 0 ? 0 : c == 1 ? 2 : 1) : 0;
            }
            if (rg >= 2 * s->q) {
                if (s->orient_table < 0)
                    s->orient_table = (int)bits_u(s->b, s->hq ? 1 : 2);
                raw = vlc(s->b, (s->hq ? TR_ORH : TR_ORL) + s->orient_table);
                if (raw < 0)
                    return false;
                raw = (s->hq ? x8_orient_hq : x8_orient_lq)[s->orient_table][raw].a;
                pred_no = rows[row][raw];
            } else {
                pred_no = !(by && bx) || rg < s->q ? 0 : row == 1 ? 3 : row == 2 ? 4 : 0;
            }
            predict(&e, pred_no, pred);
        }
    }
    int codes;
    bool zero;
    if (!residual(s, 0, by, bx, pred, flat, corner, pred_no, est == 0 ? 0 : 1, raw > 4 ? 0 : est > 1 ? 2 : 3, est, s->q,
                  s->qm && raw >= 3, &codes, &zero))
        return false;
    s->count[by * bw + bx] = (uint8_t)codes;
    s->pclass[by * bw + bx] = (uint8_t)(pred_no == 1 ? 1 : pred_no == 2 ? 2 : 0);
    if (s->loop)
        deblock(s, 0, by, bx, zero, pred_no);
    return true;
}

static bool chroma(X8State *s, int p, int cy, int cx)
{
    Edge e;
    int pred[64];
    int m = s->m_chroma, pred_no = 0;
    bool flat, corner = !edges(s, p, cy, cx, s->mbw, &e);
    if (corner) {
        flat = true;
        for (int i = 0; i < 64; i++)
            pred[i] = 128;
    } else {
        int rg;
        if (!cy) {
            rg = range_of(e.L, 8, NULL, 0);
            pred_no = rg >= m ? 1 : 0;
        } else if (!cx) {
            rg = range_of(e.T, 8, NULL, 0);
            pred_no = rg >= m ? 2 : 0;
        } else {
            rg = range_of(e.L, 8, e.T, 8);
            pred_no = rg >= m ? s->pclass[2 * cy * s->bw + 2 * cx] : 0; // the macroblock's top-left luma block's class
        }
        flat = rg < 3;
        if (flat) {
            pred_no = 0;
            int v = flat_value(&e);
            for (int i = 0; i < 64; i++)
                pred[i] = v;
        } else {
            predict(&e, pred_no, pred);
        }
    }
    int codes;
    bool zero;
    if (!residual(s, p, cy, cx, pred, flat, corner, pred_no, 2, 1, 64, m, s->qm, &codes, &zero))
        return false;
    if (s->loop)
        deblock(s, p, cy, cx, zero, pred_no);
    return true;
}

bool wmv8_x8_decode(X8State *s, Bits *b, uint8_t *const plane[3], const int stride[3], int q, bool loop)
{
    for (int p = 0; p < 3; p++) {
        s->pl[p] = plane[p];
        s->st[p] = stride[p];
        int w = p ? s->mbw * 8 : s->mbw * 16, h = p ? s->mbh * 8 : s->mbh * 16;
        for (int y = 0; y < h; y++)
            memset(plane[p] + (size_t)y * stride[p], 128, (size_t)w);
    }
    if (q < 1)
        return false;
    s->b = b;
    s->q = q;
    s->hq = q >= 13;
    s->lowq = q < 6;
    s->m_chroma = q + ((q + 3) >> 3);
    s->loop = loop;
    s->qm = bits_u1(b);
    for (int i = 0; i < 3; i++)
        s->dc_table[i] = -1;
    for (int i = 0; i < 4; i++)
        s->ac_table[i] = -1;
    s->orient_table = -1;
    for (int by = 0; by < s->bh; by++) {
        for (int bx = 0; bx < s->bw; bx++) {
            if (!luma(s, by, bx))
                return false;
            if (bx & by & 1)
                if (!chroma(s, 1, by >> 1, bx >> 1) || !chroma(s, 2, by >> 1, bx >> 1))
                    return false;
        }
    }
    return !b->overrun;
}
