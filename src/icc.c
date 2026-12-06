// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// icc.c - colour management. See icc.h.
//
// An ICC profile (ICC.1:2022 7, 9, 10): a 128-byte header (size, version, class, colour space, PCS), a tag table (a
// count, then signature, offset and size each), the tags. A matrix/TRC profile's rXYZ, gXYZ and bXYZ (XYZType: three
// s15Fixed16 values) are its primaries' PCS values, D50-adapted, and rTRC, gTRC and bTRC its curves (curveType: a
// count, then nothing (identity), a u8Fixed8 gamma or a table of u16; parametricCurveType: a function type 0-4 and
// its parameters g, a, b, c, d, e, f): linear = curve(device), PCS = matrix * linear. A grey profile's kTRC gives
// the PCS's Y, its X and Z the D50 white's. A LUT profile's A2B0 (the perceptual intent) is lut8Type ('mft1': input
// tables of 256 bytes, a CLUT of the same grid points every way, output tables), lut16Type ('mft2': tables of
// u16 of their own lengths) or lutAtoBType ('mAB ': A curves, CLUT with its own grid points per input and 1 or 2
// byte precision, M curves, a 3x3 matrix and offsets, B curves, each optional but B, in that order). The CLUT's
// first input varies least rapidly. Its outputs encode the PCS: XYZ as u1Fixed15 (0..65535 is 0..1.99997); Lab as
// lut8 and lutAtoB have it (L 0..100, a and b -128..127 over the whole range) or as version 2's 16-bit encoding
// lut16 keeps (0xFF00 is L 100, a and b 0x8000 is 0). Lab goes to XYZ with the D50 white (0.9642, 1, 0.8249).
//
// To the display: PCS XYZ, the inverse of its primaries' matrix, its curves inverted. Out of gamut is clipped.
// Pictures described by primaries and transfer (H.273), by sRGB or by gamma and chromaticities get a matrix from
// their primaries and white (adapted to D50 by the Bradford transform, ICC.1 Annex E) and their transfer function.
// PQ (SMPTE ST 2084) and HLG (BT.2100, its OOTF at a 1000 cd/m2 peak) light is scaled so 203 cd/m2 (BT.2408's
// reference white) is 1.0, taken to the display's primaries, and tone-mapped per channel: unchanged up to 0.75,
// rolled off above (an extended Reinhard curve from there to the peak) so the peak reaches 1.0; our choice.
//
// Wide colour: where Windows manages the display's colour (advanced colour: HDR, or Auto Color Management), it takes
// scRGB (linear light in BT.709's primaries, 1.0 being 80 cd/m2, values beyond 0..1 for colours outside sRGB and
// light above it), so pictures that say what their colours are go to it so, unclipped: 1.0 is SDR white (the renderer
// scales it to Windows' SDR white level), HDR light tone-mapped as above but onto the display's headroom (its peak
// luminance over SDR white) instead of 1.0, with the knee at 0.75 of it. They're kept with sRGB's curve on them
// (extended: mirrored below 0, carried on above 1), so they're scaled, filtered and blended as 8-bit ones are.
//
// Speed: matrix/TRC and described pictures go through a table per input channel, the 3x3 matrix and a 65536-entry
// table per output channel; grey LUT profiles through a table of every value; RGB and CMYK LUT profiles pixel by
// pixel, exactly (their CLUTs interpolated multilinearly), on as many threads as there are processors.
#include "icc.h"
#include "image.h"
#include "gainmap.h"
#include <dxgi1_6.h>

#define D50X 0.9642f
#define D50Z 0.8249f

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static float s15(const uint8_t *p) { return (float)(int32_t)be32(p) / 65536.0f; }
#define SIG(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static float powf_(float x, float y) { return x <= 0 ? 0 : (float)rt_pow(x, y); }

// ---------------------------------------------------------------------------
// Curves

typedef struct Curve {
    int kind;             // 0 identity, 1 gamma, 2 table, 3 parametric
    int ptype;
    float p[7];           // gamma; or g, a, b, c, d, e, f
    const uint8_t *table; // big-endian u16
    uint32_t n;
} Curve;

static float curve_eval_raw(const Curve *c, float x);

static float curve_eval(const Curve *c, float x) // (its output clipped to 0..1, as a curve's domain and range are)
{
    return clamp01(curve_eval_raw(c, x));
}

static float curve_eval_raw(const Curve *c, float x)
{
    x = clamp01(x);
    switch (c->kind) {
    case 0:
        return x;
    case 1:
        return powf_(x, c->p[0]);
    case 2: {
        float pos = x * (float)(c->n - 1);
        uint32_t i = (uint32_t)pos;
        if (i >= c->n - 1)
            return (float)be16(c->table + 2 * (c->n - 1)) / 65535.0f;
        float f = pos - (float)i, a = (float)be16(c->table + 2 * i), b = (float)be16(c->table + 2 * i + 2);
        return (a + (b - a) * f) / 65535.0f;
    }
    default: {
        const float *p = c->p;
        float g = p[0], a = p[1], b = p[2], cc = p[3], d = p[4], e = p[5], f = p[6];
        switch (c->ptype) {
        case 0: return powf_(x, g);
        case 1: return a != 0 && x >= -b / a ? powf_(a * x + b, g) : 0;
        case 2: return a != 0 && x >= -b / a ? powf_(a * x + b, g) + cc : cc;
        case 3: return x >= d ? powf_(a * x + b, g) : cc * x;
        default: return x >= d ? powf_(a * x + b, g) + e : cc * x + f;
        }
    }
    }
}

// A curve at p (n bytes there); its size (rounded to 4), 0 if it isn't one
static size_t curve_parse(Curve *c, const uint8_t *p, size_t n)
{
    memset(c, 0, sizeof(*c));
    if (n < 12)
        return 0;
    uint32_t type = be32(p);
    if (type == SIG('c', 'u', 'r', 'v')) {
        uint32_t count = be32(p + 8);
        if (count > (n - 12) / 2)
            return 0;
        if (count == 0) {
            c->kind = 0;
        } else if (count == 1) {
            c->kind = 1;
            c->p[0] = (float)be16(p + 12) / 256.0f;
        } else {
            c->kind = 2;
            c->table = p + 12;
            c->n = count;
        }
        return (12 + 2 * (size_t)count + 3) & ~(size_t)3;
    }
    if (type == SIG('p', 'a', 'r', 'a')) {
        static const int params[5] = { 1, 3, 4, 5, 7 };
        int t = (int)be16(p + 8);
        if (t > 4 || n < 12 + 4 * (size_t)params[t])
            return 0;
        c->kind = 3;
        c->ptype = t;
        for (int i = 0; i < params[t]; i++)
            c->p[i] = s15(p + 12 + 4 * i);
        return 12 + 4 * (size_t)params[t];
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Profiles

typedef struct Lut {
    int kind;          // 1 lut8, 2 lut16, 3 lutAtoB
    int in, out;
    int grid[16];
    int clut_bytes;    // 1 or 2; 0: no CLUT
    const uint8_t *clut;
    const uint8_t *in_tab, *out_tab; // lut8/lut16: tables
    uint32_t in_n, out_n;            // their entries
    Curve a[16], m[3], b[3];
    bool has_a, has_m, has_matrix;
    float matrix[12];
} Lut;

typedef struct Profile {
    uint32_t space, pcs, cls;
    int channels;
    bool matrix_trc, grey, lut;
    Curve trc[3];       // matrix/TRC (grey: trc[0])
    float m[3][3];      // linear RGB to PCS XYZ: columns the colorants
    Lut a2b;
    bool lab_pcs;
    int lab_encoding;   // 1 lut8/lutAtoB, 2 lut16's version 2 encoding
} Profile;

static const uint8_t *find_tag(const uint8_t *icc, size_t n, uint32_t sig, size_t *size)
{
    if (n < 132)
        return NULL;
    uint32_t count = be32(icc + 128);
    for (uint32_t i = 0; i < count && 132 + 12 * (size_t)(i + 1) <= n; i++) {
        const uint8_t *e = icc + 132 + 12 * (size_t)i;
        if (be32(e) != sig)
            continue;
        uint32_t off = be32(e + 4), len = be32(e + 8);
        if (off > n || len > n - off || len < 8)
            return NULL;
        *size = len;
        return icc + off;
    }
    return NULL;
}

static bool xyz_tag(const uint8_t *icc, size_t n, uint32_t sig, float out[3])
{
    size_t len;
    const uint8_t *t = find_tag(icc, n, sig, &len);
    if (!t || len < 20 || be32(t) != SIG('X', 'Y', 'Z', ' '))
        return false;
    for (int i = 0; i < 3; i++)
        out[i] = s15(t + 8 + 4 * i);
    return true;
}

static bool curve_tag(const uint8_t *icc, size_t n, uint32_t sig, Curve *c)
{
    size_t len;
    const uint8_t *t = find_tag(icc, n, sig, &len);
    return t && curve_parse(c, t, len);
}

static bool lut_parse(Lut *l, const uint8_t *t, size_t len, int in_channels)
{
    memset(l, 0, sizeof(*l));
    if (len < 32)
        return false;
    uint32_t type = be32(t);
    l->in = t[8], l->out = t[9];
    if (l->in != in_channels || l->out != 3)
        return false;
    if (type == SIG('m', 'f', 't', '1') || type == SIG('m', 'f', 't', '2')) {
        bool eight = type == SIG('m', 'f', 't', '1');
        l->kind = eight ? 1 : 2;
        int g = t[10];
        if (g < 2)
            return false;
        for (int i = 0; i < l->in; i++)
            l->grid[i] = g;
        size_t at = 48;
        if (eight) {
            l->in_n = l->out_n = 256;
        } else {
            if (len < 52)
                return false;
            l->in_n = be16(t + 48), l->out_n = be16(t + 50);
            at = 52;
            if (l->in_n < 2 || l->out_n < 2)
                return false;
        }
        size_t bytes = eight ? 1 : 2, points = 1;
        for (int i = 0; i < l->in; i++)
            points *= (size_t)g;
        size_t need = at + bytes * ((size_t)l->in * l->in_n + points * (size_t)l->out + (size_t)l->out * l->out_n);
        if (need > len)
            return false;
        l->in_tab = t + at;
        l->clut = l->in_tab + bytes * (size_t)l->in * l->in_n;
        l->clut_bytes = (int)bytes;
        l->out_tab = l->clut + bytes * points * (size_t)l->out;
        return true;
    }
    if (type != SIG('m', 'A', 'B', ' '))
        return false;
    l->kind = 3;
    uint32_t ob = be32(t + 12), om = be32(t + 16), oM = be32(t + 20), oc = be32(t + 24), oa = be32(t + 28);
    if (!ob || ob >= len)
        return false;
    for (int i = 0, at = 0; i < 3; i++) { // B curves
        size_t s = curve_parse(&l->b[i], t + ob + at, len - ob - (size_t)at);
        if (!s)
            return false;
        at += (int)s;
    }
    if (oM && om) {
        if (oM >= len || om + 48 > len)
            return false;
        for (int i = 0, at = 0; i < 3; i++) {
            size_t s = curve_parse(&l->m[i], t + oM + at, len - oM - (size_t)at);
            if (!s)
                return false;
            at += (int)s;
        }
        for (int i = 0; i < 12; i++)
            l->matrix[i] = s15(t + om + 4 * i);
        l->has_m = l->has_matrix = true;
    }
    if (oa && oc) {
        if (oa >= len || oc + 20 > len)
            return false;
        for (int i = 0, at = 0; i < l->in; i++) {
            size_t s = curve_parse(&l->a[i], t + oa + at, len - oa - (size_t)at);
            if (!s)
                return false;
            at += (int)s;
        }
        size_t points = 1;
        for (int i = 0; i < l->in; i++) {
            l->grid[i] = t[oc + i];
            if (l->grid[i] < 2)
                return false;
            points *= (size_t)l->grid[i];
        }
        l->clut_bytes = t[oc + 16];
        if ((l->clut_bytes != 1 && l->clut_bytes != 2) || oc + 20 + points * 3 * (size_t)l->clut_bytes > len)
            return false;
        l->clut = t + oc + 20;
        l->has_a = true;
    } else if (l->in != 3) {
        return false; // (without a CLUT it can only be 3 in, 3 out)
    }
    return true;
}

static bool profile_parse(Profile *pr, const uint8_t *icc, size_t n, char *why, size_t whycap)
{
    memset(pr, 0, sizeof(*pr));
    if (n < 132 || be32(icc + 36) != SIG('a', 'c', 's', 'p') || be32(icc) > n + 4096) {
        rt_strcpy(why, whycap, "not an ICC profile");
        return false;
    }
    pr->cls = be32(icc + 12);
    pr->space = be32(icc + 16);
    pr->pcs = be32(icc + 20);
    if (pr->cls == SIG('l', 'i', 'n', 'k') || pr->cls == SIG('a', 'b', 's', 't') || pr->cls == SIG('n', 'm', 'c', 'l')) {
        rt_strcpy(why, whycap, "a device link, abstract or named colour profile");
        return false;
    }
    if (pr->pcs != SIG('X', 'Y', 'Z', ' ') && pr->pcs != SIG('L', 'a', 'b', ' ')) {
        rt_strcpy(why, whycap, "an unknown PCS");
        return false;
    }
    pr->lab_pcs = pr->pcs == SIG('L', 'a', 'b', ' ');
    pr->channels = pr->space == SIG('R', 'G', 'B', ' ') ? 3 : pr->space == SIG('G', 'R', 'A', 'Y') ? 1
                 : pr->space == SIG('C', 'M', 'Y', 'K') ? 4 : 0;
    if (!pr->channels) {
        rt_strcpy(why, whycap, "a colour space other than RGB, grey or CMYK");
        return false;
    }
    size_t len;
    const uint8_t *a2b = find_tag(icc, n, SIG('A', '2', 'B', '0'), &len);
    if (a2b && lut_parse(&pr->a2b, a2b, len, pr->channels)) {
        pr->lut = true;
        pr->lab_encoding = pr->a2b.kind == 2 ? 2 : 1;
        return true;
    }
    if (pr->channels == 3 && !pr->lab_pcs) {
        float r[3], g[3], b[3];
        if (xyz_tag(icc, n, SIG('r', 'X', 'Y', 'Z'), r) && xyz_tag(icc, n, SIG('g', 'X', 'Y', 'Z'), g)
            && xyz_tag(icc, n, SIG('b', 'X', 'Y', 'Z'), b) && curve_tag(icc, n, SIG('r', 'T', 'R', 'C'), &pr->trc[0])
            && curve_tag(icc, n, SIG('g', 'T', 'R', 'C'), &pr->trc[1])
            && curve_tag(icc, n, SIG('b', 'T', 'R', 'C'), &pr->trc[2])) {
            for (int i = 0; i < 3; i++)
                pr->m[i][0] = r[i], pr->m[i][1] = g[i], pr->m[i][2] = b[i];
            pr->matrix_trc = true;
            return true;
        }
    }
    if (pr->channels == 1 && curve_tag(icc, n, SIG('k', 'T', 'R', 'C'), &pr->trc[0])) {
        pr->grey = true;
        return true;
    }
    rt_strcpy(why, whycap, "a profile without the tags we use (A2B0, a matrix and curves, or kTRC)");
    return false;
}

// A table of entries values (lut8: bytes, lut16: u16) at x
static float table_eval(const uint8_t *t, uint32_t entries, int bytes, float x)
{
    float pos = clamp01(x) * (float)(entries - 1);
    uint32_t i = (uint32_t)pos;
    if (i >= entries - 1)
        i = entries - 2;
    float f = pos - (float)i;
    float a = bytes == 1 ? t[i] / 255.0f : (float)be16(t + 2 * i) / 65535.0f;
    float b = bytes == 1 ? t[i + 1] / 255.0f : (float)be16(t + 2 * i + 2) / 65535.0f;
    return a + (b - a) * f;
}

static void clut_eval(const Lut *l, const float *in, float *out)
{
    int n = l->in;
    int base[16];
    float frac[16];
    size_t stride[16];
    stride[n - 1] = 3;
    for (int d = n - 2; d >= 0; d--)
        stride[d] = stride[d + 1] * (size_t)l->grid[d + 1];
    for (int d = 0; d < n; d++) {
        float pos = clamp01(in[d]) * (float)(l->grid[d] - 1);
        int b = (int)pos;
        if (b >= l->grid[d] - 1)
            b = l->grid[d] - 2;
        base[d] = b;
        frac[d] = pos - (float)b;
    }
    out[0] = out[1] = out[2] = 0;
    for (int corner = 0; corner < 1 << n; corner++) {
        float w = 1;
        size_t at = 0;
        for (int d = 0; d < n; d++) {
            int bit = corner >> (n - 1 - d) & 1;
            w *= bit ? frac[d] : 1 - frac[d];
            at += (size_t)(base[d] + bit) * stride[d];
        }
        if (w == 0)
            continue;
        for (int k = 0; k < 3; k++) {
            float v = l->clut_bytes == 1 ? l->clut[at + (size_t)k] / 255.0f
                                         : (float)be16(l->clut + 2 * (at + (size_t)k)) / 65535.0f;
            out[k] += w * v;
        }
    }
}

static float lab_f_inv(float t)
{
    return t > 6.0f / 29.0f ? t * t * t : 3.0f * (6.0f / 29.0f) * (6.0f / 29.0f) * (t - 4.0f / 29.0f);
}

// Device values (0..1) to PCS XYZ (D50)
static void profile_to_pcs(const Profile *pr, const float *in, float xyz[3])
{
    if (pr->matrix_trc) {
        float lin[3];
        for (int c = 0; c < 3; c++)
            lin[c] = curve_eval(&pr->trc[c], in[c]);
        for (int i = 0; i < 3; i++)
            xyz[i] = pr->m[i][0] * lin[0] + pr->m[i][1] * lin[1] + pr->m[i][2] * lin[2];
        return;
    }
    if (pr->grey) {
        float y = curve_eval(&pr->trc[0], in[0]);
        xyz[0] = y * D50X, xyz[1] = y, xyz[2] = y * D50Z;
        return;
    }
    const Lut *l = &pr->a2b;
    float v[16], o[3];
    for (int i = 0; i < l->in; i++)
        v[i] = clamp01(in[i]);
    if (l->kind != 3) {
        int bytes = l->kind == 1 ? 1 : 2;
        for (int i = 0; i < l->in; i++)
            v[i] = table_eval(l->in_tab + (size_t)bytes * (size_t)i * l->in_n, l->in_n, bytes, v[i]);
        clut_eval(l, v, o);
        for (int k = 0; k < 3; k++)
            o[k] = table_eval(l->out_tab + (size_t)bytes * (size_t)k * l->out_n, l->out_n, bytes, o[k]);
    } else {
        if (l->has_a) {
            for (int i = 0; i < l->in; i++)
                v[i] = curve_eval(&l->a[i], v[i]);
            clut_eval(l, v, o);
        } else {
            o[0] = v[0], o[1] = v[1], o[2] = v[2];
        }
        if (l->has_m) {
            float t[3];
            for (int k = 0; k < 3; k++)
                t[k] = curve_eval(&l->m[k], o[k]);
            for (int k = 0; k < 3; k++)
                o[k] = l->matrix[3 * k] * t[0] + l->matrix[3 * k + 1] * t[1] + l->matrix[3 * k + 2] * t[2] + l->matrix[9 + k];
        }
        for (int k = 0; k < 3; k++)
            o[k] = curve_eval(&l->b[k], o[k]);
    }
    if (pr->lab_pcs) {
        float s = pr->lab_encoding == 2 ? 65535.0f / 65280.0f : 1.0f;
        float L = o[0] * s * 100.0f, a = o[1] * s * 255.0f - 128.0f, b = o[2] * s * 255.0f - 128.0f;
        float fy = (L + 16.0f) / 116.0f;
        xyz[0] = D50X * lab_f_inv(fy + a / 500.0f);
        xyz[1] = lab_f_inv(fy);
        xyz[2] = D50Z * lab_f_inv(fy - b / 200.0f);
    } else {
        for (int k = 0; k < 3; k++)
            xyz[k] = o[k] * (65535.0f / 32768.0f);
    }
}

// ---------------------------------------------------------------------------
// Matrices

static void mat_mul(const float a[3][3], const float b[3][3], float out[3][3])
{
    float t[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
    memcpy(out, t, sizeof(t));
}

static bool mat_inv(const float m[3][3], float out[3][3])
{
    double a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0], h = m[2][1],
           i = m[2][2];
    double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (det > -1e-12 && det < 1e-12)
        return false;
    double r[3][3] = { { e * i - f * h, c * h - b * i, b * f - c * e },
                       { f * g - d * i, a * i - c * g, c * d - a * f },
                       { d * h - e * g, b * g - a * h, a * e - b * d } };
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 3; x++)
            out[y][x] = (float)(r[y][x] / det);
    return true;
}

// The matrix from linear RGB with these primaries and white to D50 XYZ (Bradford-adapted)
static bool primaries_matrix(const double rgbw[8], float out[3][3])
{
    float p[3][3], inv[3][3];
    for (int c = 0; c < 3; c++) { // columns: each primary's XYZ with Y 1
        double x = rgbw[2 * c], y = rgbw[2 * c + 1];
        if (y <= 0)
            return false;
        p[0][c] = (float)(x / y), p[1][c] = 1.0f, p[2][c] = (float)((1 - x - y) / y);
    }
    double wx = rgbw[6], wy = rgbw[7];
    if (wy <= 0 || !mat_inv(p, inv))
        return false;
    float W[3] = { (float)(wx / wy), 1.0f, (float)((1 - wx - wy) / wy) }, S[3];
    for (int i = 0; i < 3; i++)
        S[i] = inv[i][0] * W[0] + inv[i][1] * W[1] + inv[i][2] * W[2];
    for (int i = 0; i < 3; i++)
        for (int c = 0; c < 3; c++)
            p[i][c] *= S[c];
    // Bradford from the white to D50
    static const float B[3][3] = { { 0.8951f, 0.2664f, -0.1614f }, { -0.7502f, 1.7135f, 0.0367f }, { 0.0389f, -0.0685f, 1.0296f } };
    float Binv[3][3], cone_w[3], cone_d[3], D[3][3] = { { 0 } }, A[3][3];
    mat_inv(B, Binv);
    const float d50[3] = { D50X, 1.0f, D50Z };
    for (int i = 0; i < 3; i++) {
        cone_w[i] = B[i][0] * W[0] + B[i][1] * W[1] + B[i][2] * W[2];
        cone_d[i] = B[i][0] * d50[0] + B[i][1] * d50[1] + B[i][2] * d50[2];
        D[i][i] = cone_d[i] / cone_w[i];
    }
    mat_mul(Binv, D, A);
    mat_mul(A, B, A);
    mat_mul(A, p, out);
    return true;
}

static const double SRGB_PRIMARIES[8] = { 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290 };

// ---------------------------------------------------------------------------
// Transfer functions of described pictures (H.273's, sRGB's, gammas)

enum { TF_SRGB, TF_GAMMA, TF_709, TF_240, TF_LINEAR, TF_PQ, TF_HLG };

static float tf_eval(int tf, float g, float v)
{
    v = clamp01(v);
    switch (tf) {
    case TF_GAMMA: return powf_(v, g);
    case TF_709: return v < 0.081f ? v / 4.5f : powf_((v + 0.099f) / 1.099f, 1.0f / 0.45f);
    case TF_240: return v < 0.0913f ? v / 4.0f : powf_((v + 0.1115f) / 1.1115f, 1.0f / 0.45f);
    case TF_LINEAR: return v;
    case TF_PQ: { // ST 2084's EOTF, as multiples of 203 cd/m2
        const float m1 = 2610.0f / 16384.0f, m2 = 2523.0f / 4096.0f * 128.0f;
        const float c1 = 3424.0f / 4096.0f, c2 = 2413.0f / 4096.0f * 32.0f, c3 = 2392.0f / 4096.0f * 32.0f;
        float e = powf_(v, 1.0f / m2), num = e - c1;
        return num <= 0 ? 0 : powf_(num / (c2 - c3 * e), 1.0f / m1) * (10000.0f / 203.0f);
    }
    case TF_HLG: { // BT.2100's inverse OETF: scene light 0..1 (its OOTF comes later, per pixel)
        const float a = 0.17883277f, b = 0.28466892f, c = 0.55991073f;
        return v <= 0.5f ? v * v / 3.0f : ((float)rt_exp2((v - c) / a / 0.69314718f) + b) / 12.0f;
    }
    default: return v <= 0.04045f ? v / 12.92f : powf_((v + 0.055f) / 1.055f, 2.4f);
    }
}

static float srgb_encode(float l)
{
    l = clamp01(l);
    return l <= 0.0031308f ? l * 12.92f : 1.055f * powf_(l, 1.0f / 2.4f) - 0.055f;
}

// Our tone curve for PQ and HLG: 1.0 is the reference white, peak the brightest, top the brightest the display shows
// (1.0 for an SDR display's white; for wide colour, its headroom)
static float tone(float x, float peak, float top)
{
    const float k = 0.75f * top;
    if (x <= k || peak <= top)
        return x;
    float t = (x - k) / (top - k), T = (peak - k) / (top - k);
    return k + (top - k) * t * (1 + t / (T * T)) / (1 + t);
}

uint16_t colour_half(float f)
{
    union { float f; uint32_t u; } v = { f };
    uint32_t sign = (v.u >> 16) & 0x8000u, a = v.u & 0x7fffffffu;
    if (a >= 0x477ff000u) // 65520 and above (and infinity) would round to infinity: half's largest; NaN 0
        return (uint16_t)(a > 0x7f800000u ? 0 : sign | 0x7bffu);
    if (a < 0x38800000u) { // below half's smallest normal, 2^-14: a denormal (in 2^-24s), rounded to even
        if (a < 0x33000000u)
            return (uint16_t)sign;
        uint32_t m = (a & 0x7fffffu) | 0x800000u, shift = 126u - (a >> 23);
        uint32_t h = m >> shift, rem = m & ((1u << shift) - 1), halfway = 1u << (shift - 1);
        if (rem > halfway || (rem == halfway && (h & 1)))
            h++;
        return (uint16_t)(sign | h);
    }
    uint32_t h = (a - 0x38000000u) >> 13, rem = a & 0x1fffu; // the exponent rebiased (127 to 15)
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1)))
        h++;
    return (uint16_t)(sign | h);
}

float colour_from_half(uint16_t h)
{
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16, e = (h >> 10) & 31, m = h & 0x3ffu;
    union { uint32_t u; float f; } v;
    if (e == 31)
        v.u = sign | 0x7f800000u | m << 13;
    else if (e)
        v.u = sign | (e + 112) << 23 | m << 13;
    else { // denormal: m * 2^-24
        v.f = (float)m * (1.0f / 16777216.0f);
        v.u |= sign;
    }
    return v.f;
}

// ---------------------------------------------------------------------------
// The display

static struct {
    bool srgb;           // sRGB (no profile, or one close enough)
    Profile pr;
    uint8_t *icc;
    float to_rgb[3][3];  // D50 XYZ to its linear RGB
    uint8_t *enc;        // 3 x 65536: linear (0..1 in 65536 steps) to 8-bit values
    float *encf;         // 3 x 4096: linear to 0..1 (for grids)
    bool advanced;       // Windows manages its colour (advanced colour): it takes scRGB
    bool hdr;
    float sdr_white;     // advanced: SDR white's scRGB value (Windows' SDR white level over 80 cd/m2)
    float headroom;      // advanced: the brightest it shows, in SDR whites (1 unless HDR)
    bool forced;         // (colour_force_wide)
    bool no_wide;        // the renderer can't show wide colour (colour_allow_wide)
} disp = { .srgb = true, .sdr_white = 1, .headroom = 1 };

static bool wide_on(void)
{
    return disp.advanced && !disp.no_wide;
}

// Where HDR light is tone-mapped to, in reference whites
static float tone_top(bool wide)
{
    return wide ? RT_MAX(disp.headroom, 1.0f) : 1.0f;
}

static float display_encode_f(int c, float lin)
{
    lin = clamp01(lin);
    if (disp.srgb)
        return srgb_encode(lin);
    // the curve inverted: bisection (curves are monotonic)
    const Curve *cv = &disp.pr.trc[c];
    float lo = 0, hi = 1;
    for (int i = 0; i < 24; i++) {
        float mid = (lo + hi) / 2;
        if (curve_eval(cv, mid) < lin)
            lo = mid;
        else
            hi = mid;
    }
    return (lo + hi) / 2;
}

static bool build_display(void)
{
    float m[3][3];
    if (disp.srgb) {
        if (!primaries_matrix(SRGB_PRIMARIES, m))
            return false;
    } else {
        memcpy(m, disp.pr.m, sizeof(m));
    }
    if (!mat_inv(m, disp.to_rgb))
        return false;
    if (!disp.enc)
        disp.enc = rt_alloc(3 * 65536);
    if (!disp.encf)
        disp.encf = rt_alloc(3 * 4096 * sizeof(float));
    if (!disp.enc || !disp.encf)
        return false;
    for (int c = 0; c < 3; c++) {
        if (c && disp.srgb) {
            memcpy(disp.enc + 65536 * c, disp.enc, 65536);
            continue;
        }
        // bisection for each of 65536 is slow for table curves: walk the encoded value up instead
        if (disp.srgb) {
            for (int i = 0; i < 65536; i++)
                disp.enc[65536 * c + i] = (uint8_t)(srgb_encode((float)i / 65535.0f) * 255.0f + 0.5f);
        } else {
            // the linear value where each 8-bit step's middle falls; between them, that step
            int at = 0;
            for (int v = 0; v < 256; v++) {
                float edge = v == 255 ? 2.0f : curve_eval(&disp.pr.trc[c], ((float)v + 0.5f) / 255.0f);
                while (at < 65536 && (float)at / 65535.0f < edge)
                    disp.enc[65536 * c + at++] = (uint8_t)v;
            }
            while (at < 65536)
                disp.enc[65536 * c + at++] = 255;
        }
    }
    for (int c = 0; c < 3; c++)
        for (int i = 0; i < 4096; i++)
            disp.encf[4096 * c + i] = display_encode_f(c, (float)i / 4095.0f);
    return true;
}

bool colour_display_is_srgb(void)
{
    return disp.srgb;
}

// Whether a matrix/TRC profile is sRGB, near enough not to matter
static bool near_srgb(const Profile *p)
{
    float m[3][3];
    primaries_matrix(SRGB_PRIMARIES, m);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            if (p->m[i][j] - m[i][j] > 0.002f || m[i][j] - p->m[i][j] > 0.002f)
                return false;
    for (int c = 0; c < 3; c++)
        for (int v = 0; v <= 255; v += 5) {
            float d = curve_eval(&p->trc[c], v / 255.0f) - tf_eval(TF_SRGB, 0, v / 255.0f);
            if (d > 0.002f || d < -0.002f)
                return false;
        }
    return true;
}

bool colour_set_display(const uint8_t *icc, size_t n, char *why, size_t whycap)
{
    rt_free(disp.icc);
    disp.icc = NULL;
    disp.srgb = true;
    bool ok = true;
    if (icc && n) {
        disp.icc = rt_alloc(n);
        if (disp.icc) {
            memcpy(disp.icc, icc, n);
            if (!profile_parse(&disp.pr, disp.icc, n, why, whycap) || !disp.pr.matrix_trc) {
                if (disp.pr.lut || disp.pr.grey)
                    rt_strcpy(why, whycap, "not a matrix/TRC RGB profile");
                ok = false;
            } else if (!near_srgb(&disp.pr)) {
                disp.srgb = false;
            }
        }
    }
    if (!build_display()) {
        disp.srgb = true;
        build_display();
        ok = false;
    }
    return ok;
}

// What Windows does with the monitor's colour: advanced colour (HDR, or Auto Color Management), its SDR white level
// (scRGB), its peak luminance (cd/m2, 0 if it doesn't say)
typedef struct DisplayState {
    bool advanced, hdr;
    float sdr_white, max_nits;
} DisplayState;

// DXGI's word on it (a factory made now: one made before a change says what was): false if it has none
static bool display_luminance(HMONITOR mon, DisplayState *st)
{
    IDXGIFactory1 *f = NULL;
    bool found = false;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f)))
        return false;
    IDXGIAdapter1 *ad = NULL;
    for (UINT a = 0; IDXGIFactory1_EnumAdapters1(f, a, &ad) == S_OK; a++) {
        IDXGIOutput *out = NULL;
        for (UINT o = 0; IDXGIAdapter1_EnumOutputs(ad, o, &out) == S_OK; o++) {
            DXGI_OUTPUT_DESC d;
            IDXGIOutput6 *o6 = NULL;
            if (SUCCEEDED(IDXGIOutput_GetDesc(out, &d)) && d.Monitor == mon &&
                SUCCEEDED(IDXGIOutput_QueryInterface(out, &IID_IDXGIOutput6, (void **)&o6))) {
                DXGI_OUTPUT_DESC1 d1;
                if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d1))) {
                    st->max_nits = d1.MaxLuminance;
                    st->hdr = d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                    found = true;
                }
                IDXGIOutput6_Release(o6);
            }
            IDXGIOutput_Release(out);
        }
        IDXGIAdapter1_Release(ad);
    }
    IDXGIFactory1_Release(f);
    return found;
}

static void display_state(HMONITOR mon, DisplayState *st)
{
    memset(st, 0, sizeof(*st));
    st->sdr_white = 1;
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, (MONITORINFO *)&mi))
        return;
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS || !np)
        return;
    DISPLAYCONFIG_PATH_INFO *paths = rt_alloc(np * sizeof(*paths));
    DISPLAYCONFIG_MODE_INFO *modes = rt_alloc((nm ? nm : 1) * sizeof(*modes));
    bool on = false, hdr = false;
    if (paths && modes && QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < np; i++) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME src;
            memset(&src, 0, sizeof(src));
            src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            src.header.size = sizeof(src);
            src.header.adapterId = paths[i].sourceInfo.adapterId;
            src.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS)
                continue;
            bool same = true;
            for (int k = 0; k < 32 && (src.viewGdiDeviceName[k] || mi.szDevice[k]); k++)
                if (src.viewGdiDeviceName[k] != mi.szDevice[k])
                    same = false;
            if (!same)
                continue;
            struct { // DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO
                DISPLAYCONFIG_DEVICE_INFO_HEADER header;
                UINT32 value; // bit 0 supported, 1 enabled, 2 wide colour enforced (Auto Color Management)
                UINT32 encoding, bits;
            } info;
            memset(&info, 0, sizeof(info));
            info.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)9; // DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO
            info.header.size = sizeof(info);
            info.header.adapterId = paths[i].targetInfo.adapterId;
            info.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS || !(info.value & 6))
                continue;
            on = true;
            hdr = (info.value & 2) && !(info.value & 4); // (enabled, not just wide colour)
            struct { // DISPLAYCONFIG_SDR_WHITE_LEVEL
                DISPLAYCONFIG_DEVICE_INFO_HEADER header;
                ULONG level; // SDR white in 80 cd/m2 / 1000
            } white;
            memset(&white, 0, sizeof(white));
            white.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)11; // DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL
            white.header.size = sizeof(white);
            white.header.adapterId = paths[i].targetInfo.adapterId;
            white.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.level >= 250 && white.level <= 20000)
                st->sdr_white = (float)white.level / 1000.0f;
        }
    }
    rt_free(paths);
    rt_free(modes);
    st->advanced = on;
    if (on && !display_luminance(mon, st)) // (DXGI's colour space says HDR more surely, where it can say)
        st->hdr = hdr;
}

bool colour_display_wide(float *sdr_white, float *headroom)
{
    if (sdr_white)
        *sdr_white = disp.sdr_white;
    if (headroom)
        *headroom = disp.headroom;
    return wide_on();
}

void colour_force_wide(float sdr_white, float headroom)
{
    disp.forced = true;
    disp.advanced = sdr_white > 0;
    disp.hdr = headroom > 1;
    disp.sdr_white = sdr_white > 0 ? sdr_white : 1;
    disp.headroom = headroom > 1 ? headroom : 1;
    char why[96];
    colour_set_display(NULL, 0, why, sizeof(why));
}

void colour_allow_wide(bool allow)
{
    disp.no_wide = !allow;
}

bool colour_use_window_display(HWND hwnd)
{
    static wchar_t last[MAX_PATH + 1];
    static int last_state = -1;
    static float last_white, last_room;
    if (disp.forced)
        return false;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    DisplayState st;
    display_state(mon, &st);
    bool adv = st.advanced;
    float room = 1;
    if (adv && st.hdr) // its peak over SDR white (a display that doesn't say: 1000 cd/m2)
        room = RT_MAX((st.max_nits > 0 ? st.max_nits : 1000.0f) / (st.sdr_white * 80.0f), 1.0f);
    wchar_t path[MAX_PATH + 1] = L"";
    if (!adv) {
        HDC dc = GetDC(hwnd);
        DWORD n = MAX_PATH;
        if (!dc || !GetICMProfileW(dc, &n, path))
            path[0] = 0;
        if (dc)
            ReleaseDC(hwnd, dc);
    }
    int state = adv ? 1 + st.hdr : 0;
    bool same = state == last_state && st.sdr_white == last_white && room == last_room;
    for (int i = 0; same && (i == 0 || path[i - 1]) && i <= MAX_PATH; i++)
        same = path[i] == last[i];
    if (same)
        return false;
    last_state = state;
    last_white = st.sdr_white;
    last_room = room;
    memcpy(last, path, sizeof(last));
    disp.advanced = adv;
    disp.hdr = adv && st.hdr;
    disp.sdr_white = adv ? st.sdr_white : 1;
    disp.headroom = room;
    char why[96] = "";
    if (adv) {
        colour_set_display(NULL, 0, why, sizeof(why));
        if (st.hdr)
            rt_log("colour: the display is in HDR: pictures go to it in scRGB, SDR white %.0f cd/m2, peak %.0f "
                   "cd/m2%s (headroom %.2f)", st.sdr_white * 80, st.max_nits > 0 ? st.max_nits : 1000.0f,
                   st.max_nits > 0 ? "" : " (taken: it doesn't say)", room);
        else
            rt_log("colour: Windows manages this display's colour (Auto Color Management): pictures go to it in "
                   "scRGB");
        return true;
    }
    size_t size = 0;
    uint8_t *icc = path[0] ? image_read_file(path, 1 << 22, &size) : NULL;
    bool ok = colour_set_display(icc, size, why, sizeof(why));
    rt_free(icc);
    if (!path[0])
        rt_log("colour: the display has no profile: sRGB");
    else if (!ok)
        rt_log("colour: the display's profile %ls won't do (%s): sRGB", rt_path_filename(path), why);
    else
        rt_log("colour: the display's profile is %ls%s", rt_path_filename(path), disp.srgb ? " (sRGB)" : "");
    return true;
}

// ---------------------------------------------------------------------------
// Sources

typedef struct Source {
    int kind;            // 0 profile, 1 described (primaries and transfer)
    Profile pr;
    float m[3][3];       // described: linear to D50 XYZ
    int tf[3];
    float g[3];
    bool hdr, hlg;
    float peak;
    float ys[3];         // HLG: the luminance weights of its primaries
    float top;           // HDR: tone-mapped to this (tone_top)
} Source;

// The source's device values to linear light in the display's RGB (before its curves)
static void source_to_display(const Source *s, const float *in, float out[3])
{
    float xyz[3];
    if (s->kind == 0) {
        profile_to_pcs(&s->pr, in, xyz);
    } else {
        float lin[3];
        for (int c = 0; c < 3; c++)
            lin[c] = tf_eval(s->tf[c], s->g[c], in[c]);
        if (s->hlg) { // the OOTF: display light = 1000 cd/m2 * Ys^0.2 * scene light, in 203s
            float ys = s->ys[0] * lin[0] + s->ys[1] * lin[1] + s->ys[2] * lin[2];
            float k = (1000.0f / 203.0f) * powf_(ys, 0.2f);
            for (int c = 0; c < 3; c++)
                lin[c] *= k;
        }
        for (int i = 0; i < 3; i++)
            xyz[i] = s->m[i][0] * lin[0] + s->m[i][1] * lin[1] + s->m[i][2] * lin[2];
    }
    for (int i = 0; i < 3; i++)
        out[i] = disp.to_rgb[i][0] * xyz[0] + disp.to_rgb[i][1] * xyz[1] + disp.to_rgb[i][2] * xyz[2];
    if (s->hdr)
        for (int i = 0; i < 3; i++)
            out[i] = tone(out[i], s->peak, s->top);
}

static bool cicp_primaries(int code, double rgbw[8])
{
    static const struct { int code; double v[8]; } table[] = {
        { 1, { 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290 } },
        { 4, { 0.67, 0.33, 0.21, 0.71, 0.14, 0.08, 0.310, 0.316 } },
        { 5, { 0.64, 0.33, 0.29, 0.60, 0.15, 0.06, 0.3127, 0.3290 } },
        { 6, { 0.630, 0.340, 0.310, 0.595, 0.155, 0.070, 0.3127, 0.3290 } },
        { 7, { 0.630, 0.340, 0.310, 0.595, 0.155, 0.070, 0.3127, 0.3290 } },
        { 8, { 0.681, 0.319, 0.243, 0.692, 0.145, 0.049, 0.310, 0.316 } },
        { 9, { 0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290 } },
        { 11, { 0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351 } },
        { 12, { 0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290 } },
        { 22, { 0.630, 0.340, 0.295, 0.605, 0.155, 0.077, 0.3127, 0.3290 } },
    };
    for (size_t i = 0; i < RT_COUNTOF(table); i++)
        if (table[i].code == code) {
            memcpy(rgbw, table[i].v, sizeof(table[i].v));
            return true;
        }
    memcpy(rgbw, SRGB_PRIMARIES, sizeof(SRGB_PRIMARIES)); // (unspecified and the rest: BT.709's)
    return false;
}

// The source the description gives, by precedence: H.273's codes, the ICC profile, sRGB, gamma and chromaticities.
// 0 if it's sRGB (or says nothing), 1 if it's a source, -1 if it's one we can't use.
static int source_from(const ColourInfo *ci, int channels, Source *s, char *why, size_t whycap)
{
    memset(s, 0, sizeof(*s));
    bool cicp = ci->cicp_primaries || ci->cicp_transfer;
    if (!cicp && ci->icc && ci->icc_size) {
        if (!profile_parse(&s->pr, ci->icc, ci->icc_size, why, whycap))
            return -1;
        if (s->pr.channels != (channels == 4 ? 4 : s->pr.channels == 1 ? 1 : 3)) {
            rt_strcpy(why, whycap, "a profile of another colour space than the picture's");
            return -1;
        }
        if (s->pr.matrix_trc && near_srgb(&s->pr))
            return 0;
        s->kind = 0;
        return 1;
    }
    if (channels == 4)
        return 0; // (CMYK without a profile: taken naively)
    if (!cicp && (ci->srgb || (!ci->gamma && !ci->chrm && !ci->gamma_rgb[0])))
        return 0;
    s->kind = 1;
    double rgbw[8];
    if (cicp) {
        cicp_primaries(ci->cicp_primaries, rgbw);
        int t = ci->cicp_transfer, tf = TF_SRGB;
        float g = 0;
        switch (t) {
        case 1: case 6: case 14: case 15: tf = TF_709; break;
        case 4: tf = TF_GAMMA, g = 2.2f; break;
        case 5: tf = TF_GAMMA, g = 2.8f; break;
        case 7: tf = TF_240; break;
        case 8: tf = TF_LINEAR; break;
        case 16: tf = TF_PQ; break;
        case 18: tf = TF_HLG; break;
        default: tf = TF_SRGB; break; // 13, unspecified and the rest
        }
        for (int c = 0; c < 3; c++)
            s->tf[c] = tf, s->g[c] = g;
        s->hdr = tf == TF_PQ || tf == TF_HLG;
        s->hlg = tf == TF_HLG;
        s->peak = tf == TF_PQ ? 10000.0f / 203.0f : 1000.0f / 203.0f;
        if (ci->cicp_primaries == 10) { // XYZ itself
            float id[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
            memcpy(s->m, id, sizeof(id));
        } else if (!primaries_matrix(rgbw, s->m)) {
            rt_strcpy(why, whycap, "broken primaries");
            return -1;
        }
        if ((ci->cicp_primaries == 1 || ci->cicp_primaries == 2 || !ci->cicp_primaries) && tf == TF_SRGB)
            return 0; // (sRGB)
    } else {
        if (ci->chrm) {
            double v[8] = { ci->red[0], ci->red[1], ci->green[0], ci->green[1], ci->blue[0], ci->blue[1],
                            ci->white[0], ci->white[1] };
            memcpy(rgbw, v, sizeof(v));
        } else {
            memcpy(rgbw, SRGB_PRIMARIES, sizeof(rgbw));
        }
        if (!primaries_matrix(rgbw, s->m)) {
            rt_strcpy(why, whycap, "broken chromaticities");
            return -1;
        }
        // (PNG's gAMA of 1/2.2, 45455, is the one the specification gives for sRGB pictures (its Table 17), and
        // they're what carry it: sRGB's own curve then, as browsers show them, not a pure power)
        bool srgb_gamma = !ci->gamma_rgb[0] && ci->gamma > 0.4540 && ci->gamma < 0.4551;
        for (int c = 0; c < 3; c++) {
            double g = ci->gamma_rgb[0] ? ci->gamma_rgb[c] : ci->gamma && !srgb_gamma ? 1.0 / ci->gamma : 0;
            s->tf[c] = g > 0 ? TF_GAMMA : TF_SRGB;
            s->g[c] = (float)g;
        }
    }
    if (!s->hdr && s->tf[0] == TF_SRGB && s->tf[1] == TF_SRGB && s->tf[2] == TF_SRGB) { // sRGB, near enough?
        float m[3][3];
        primaries_matrix(SRGB_PRIMARIES, m);
        bool same = true;
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                same &= s->m[i][j] - m[i][j] < 0.002f && m[i][j] - s->m[i][j] < 0.002f;
        if (same)
            return 0;
    }
    if (s->hlg) { // its luminance weights: BT.2020's (BT.2100), else the Y row of its matrix
        float sum = s->m[1][0] + s->m[1][1] + s->m[1][2];
        for (int c = 0; c < 3; c++)
            s->ys[c] = sum > 0 ? s->m[1][c] / sum : 1.0f / 3;
        if (ci->cicp_primaries == 9)
            s->ys[0] = 0.2627f, s->ys[1] = 0.6780f, s->ys[2] = 0.0593f;
    }
    return 1;
}

// ---------------------------------------------------------------------------
// Converting pixels

static uint8_t to8(const void *px, int depth, size_t i)
{
    return depth == 16 ? (uint8_t)((((const uint16_t *)px)[i] * 255u + 32767) / 65535) : ((const uint8_t *)px)[i];
}

static void plain_copy(const void *px, int depth, bool cmyk, size_t n, uint8_t *out)
{
    for (size_t i = 0; i < n; i++) {
        if (cmyk) {
            const uint8_t *p = (const uint8_t *)px + 4 * i;
            unsigned k = 255u - p[3];
            for (int c = 0; c < 3; c++)
                out[4 * i + c] = (uint8_t)(((255u - p[c]) * k + 127) / 255);
            out[4 * i + 3] = 255;
        } else {
            for (int c = 0; c < 4; c++)
                out[4 * i + c] = to8(px, depth, 4 * i + (size_t)c);
        }
    }
}

// Display linear (0..1) to 8 bits
static inline uint8_t enc8(int c, float v)
{
    int i = v <= 0 ? 0 : v >= 1 ? 65535 : (int)(v * 65535.0f + 0.5f);
    return disp.enc[65536 * c + i];
}

typedef struct Job {
    const Source *s;
    const void *px;
    int depth;
    bool cmyk, grey;
    uint32_t w, h;
    uint8_t *out;        // 8-bit RGBA, or
    uint16_t *outh;      // wide colour: RGBA of half floats (linear, unclipped)
    float *lin[3];       // matrix path: per input value, per channel (256 or 65536)
    float m[3][3];       // matrix path: source linear to display linear
    float *grid;         // grid path
    int g;               // its points a side
    const GainMap *gm;   // an HDR gain map to apply, NULL if none
    float gw;            // its weight
    float *gf;           // its factors: per channel, GF_N by map value in sixteenths
    int *gx0, *gy0;      // each column's and row's map samples: the first of the two
    float *gfx, *gfy;    // and the second's weight
} Job;

#define GF_N (255 * 16 + 2)

// The gain map on pixel (x, y)'s linear colour l: (l + offset_sdr) * factor - offset_hdr, its value sampled
// bilinearly (pixel centres aligned)
static inline void apply_gain(const Job *j, uint32_t x, uint32_t y, float l[3])
{
    const GainMap *g = j->gm;
    int x0 = j->gx0[x], y0 = j->gy0[y];
    int x1 = x0 + 1 < (int)g->width ? x0 + 1 : x0, y1 = y0 + 1 < (int)g->height ? y0 + 1 : y0;
    float wx = j->gfx[x], wy = j->gfy[y];
    const uint8_t *r0 = g->pixels + (size_t)y0 * g->width * 4, *r1 = g->pixels + (size_t)y1 * g->width * 4;
    for (int c = 0; c < 3; c++) {
        int k = g->channels == 3 ? c : 0;
        float top = r0[4 * x0 + k] + (r0[4 * x1 + k] - r0[4 * x0 + k]) * wx;
        float bottom = r1[4 * x0 + k] + (r1[4 * x1 + k] - r1[4 * x0 + k]) * wx;
        float t = (top + (bottom - top) * wy) * 16.0f, factor;
        int i = (int)t;
        i = i < 0 ? 0 : i > GF_N - 2 ? GF_N - 2 : i;
        const float *f = j->gf + (size_t)c * GF_N;
        if (i < 32 && t > 0 && g->gamma[c] != 1) // (near 0 a gamma's curve is too steep for the table: exactly)
            factor = gainmap_factor(g, c, t / 16.0f, j->gw);
        else
            factor = f[i] + (t - (float)i) * (f[i + 1] - f[i]);
        l[c] = (l[c] + g->offset_sdr[c]) * factor - g->offset_hdr[c];
    }
}

static void free_gain(Job *j)
{
    rt_free(j->gf);
    rt_free(j->gx0);
    rt_free(j->gy0);
    rt_free(j->gfx);
    rt_free(j->gfy);
}

// Where each column (n of them) samples a map m wide: the first sample and the second's weight
static void gain_axis(uint32_t n, uint32_t m, int *at, float *frac)
{
    for (uint32_t i = 0; i < n; i++) {
        float p = ((float)i + 0.5f) * (float)m / (float)n - 0.5f;
        p = p < 0 ? 0 : p > (float)(m - 1) ? (float)(m - 1) : p;
        at[i] = (int)p;
        frac[i] = p - (float)at[i];
    }
}

// The alpha of pixel i, as 0..1
static float alpha_of(const Job *j, size_t i)
{
    if (j->cmyk)
        return 1;
    return j->depth == 16 ? ((const uint16_t *)j->px)[4 * i + 3] / 65535.0f : ((const uint8_t *)j->px)[4 * i + 3] / 255.0f;
}

// sRGB's curve extended (mirrored below 0, carried on above 1), by a table of 0..1 in 65536 steps, interpolated
static float *ext_lut;

static bool ext_ready(void)
{
    if (!ext_lut && (ext_lut = rt_alloc(65538 * sizeof(float))) != NULL) {
        for (int i = 0; i <= 65536; i++) {
            double l = i / 65536.0;
            ext_lut[i] = (float)(l <= 0.0031308 ? l * 12.92 : 1.055 * rt_pow(l, 1 / 2.4) - 0.055);
        }
        ext_lut[65537] = ext_lut[65536];
    }
    return ext_lut != NULL;
}

static inline float srgb_ext(float l)
{
    float a = l < 0 ? -l : l, e;
    if (a <= 1) {
        float x = a * 65536.0f;
        int k = (int)x;
        e = ext_lut[k] + (x - (float)k) * (ext_lut[k + 1] - ext_lut[k]);
    } else {
        e = 1.055f * (float)rt_pow(a, 1 / 2.4) - 0.055f;
    }
    return l < 0 ? -e : e;
}

// Pixel i's display-linear colour d into the output
static inline void put(Job *j, size_t i, const float d[3])
{
    if (j->outh) {
        uint16_t *o = j->outh + 4 * i;
        o[0] = colour_half(srgb_ext(d[0])), o[1] = colour_half(srgb_ext(d[1])), o[2] = colour_half(srgb_ext(d[2]));
        o[3] = colour_half(alpha_of(j, i));
    } else {
        uint8_t *o = j->out + 4 * i;
        o[0] = enc8(0, d[0]), o[1] = enc8(1, d[1]), o[2] = enc8(2, d[2]);
        o[3] = j->cmyk ? 255 : to8(j->px, j->depth, 4 * i + 3);
    }
}

// The pixels of rows y0..y1 by the matrix path: linear by table, the matrix, tone (HDR), encode
static void rows_matrix(Job *j, uint32_t y0, uint32_t y1)
{
    const Source *s = j->s;
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = 0; x < j->w; x++) {
            size_t i = (size_t)y * j->w + x;
            unsigned v[3];
            for (int c = 0; c < 3; c++)
                v[c] = j->depth == 16 ? ((const uint16_t *)j->px)[4 * i + (size_t)c] : ((const uint8_t *)j->px)[4 * i + (size_t)c];
            float l[3] = { j->lin[0][v[0]], j->lin[1][v[1]], j->lin[2][v[2]] };
            if (j->gm) // (in the picture's own linear light, before its primaries go to the display's)
                apply_gain(j, x, y, l);
            if (s->hlg) {
                float ys = s->ys[0] * l[0] + s->ys[1] * l[1] + s->ys[2] * l[2];
                float k = (1000.0f / 203.0f) * powf_(ys, 0.2f);
                l[0] *= k, l[1] *= k, l[2] *= k;
            }
            float d[3];
            for (int c = 0; c < 3; c++) {
                d[c] = j->m[c][0] * l[0] + j->m[c][1] * l[1] + j->m[c][2] * l[2];
                if (s->hdr)
                    d[c] = tone(d[c], s->peak, s->top);
            }
            put(j, i, d);
        }
}

// LUT profiles: each pixel through the profile exactly (its CLUT interpolated multilinearly, as the profile's grid
// has it); a grey profile's by a table of every value (in j->grid: 3 bytes each, or 3 floats for wide colour)
static void rows_grid(Job *j, uint32_t y0, uint32_t y1)
{
    for (uint32_t y = y0; y < y1; y++)
        for (uint32_t x = 0; x < j->w; x++) {
            size_t i = (size_t)y * j->w + x;
            if (j->grey) {
                unsigned v = j->depth == 16 ? ((const uint16_t *)j->px)[4 * i] : ((const uint8_t *)j->px)[4 * i];
                if (j->outh || j->gm) { // (a gain map: in the display's linear light, the profile having none)
                    float d[3] = { j->grid[3 * (size_t)v], j->grid[3 * (size_t)v + 1], j->grid[3 * (size_t)v + 2] };
                    if (j->gm)
                        apply_gain(j, x, y, d);
                    put(j, i, d);
                } else {
                    const uint8_t *t = (const uint8_t *)j->grid + 3 * (size_t)v;
                    uint8_t *out = j->out + 4 * i;
                    out[0] = t[0], out[1] = t[1], out[2] = t[2];
                    out[3] = to8(j->px, j->depth, 4 * i + 3);
                }
            } else {
                float in[4], d[3];
                for (int c = 0; c < 4; c++)
                    in[c] = j->depth == 16 ? ((const uint16_t *)j->px)[4 * i + (size_t)c] / 65535.0f
                                           : ((const uint8_t *)j->px)[4 * i + (size_t)c] / 255.0f;
                source_to_display(j->s, in, d);
                if (j->gm)
                    apply_gain(j, x, y, d);
                put(j, i, d);
            }
        }
}

typedef struct Part {
    Job *j;
    uint32_t y0, y1;
    bool grid;
} Part;

static DWORD WINAPI part_thread(void *arg)
{
    Part *p = arg;
    if (p->grid)
        rows_grid(p->j, p->y0, p->y1);
    else
        rows_matrix(p->j, p->y0, p->y1);
    return 0;
}

// The rows, on as many threads as there are processors (up to 16)
static void run_rows(Job *j, bool grid)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)RT_MIN(RT_MAX(si.dwNumberOfProcessors, 1u), 16u);
    if ((uint64_t)j->w * j->h < 200000)
        n = 1;
    Part parts[16];
    HANDLE th[16];
    for (int t = 0; t < n; t++) {
        parts[t] = (Part){ j, (uint32_t)((uint64_t)j->h * t / n), (uint32_t)((uint64_t)j->h * (t + 1) / n), grid };
        th[t] = t ? CreateThread(NULL, 0, part_thread, &parts[t], 0, NULL) : NULL;
        if (t && !th[t])
            part_thread(&parts[t]); // (no thread: here)
    }
    part_thread(&parts[0]);
    for (int t = 1; t < n; t++)
        if (th[t]) {
            WaitForSingleObject(th[t], INFINITE);
            CloseHandle(th[t]);
        }
}

// Into out (8 bits) or outh (wide colour; written only if it returns 1)
static int convert(const ColourInfo *ci, const void *pixels, int depth, bool cmyk, uint32_t w, uint32_t h,
                   uint8_t *out, uint16_t *outh, char *why, size_t whycap)
{
    if (whycap)
        why[0] = 0;
    size_t n = (size_t)w * h;
    if (!disp.enc)
        colour_set_display(NULL, 0, why, whycap);
    Source *s = rt_alloc(sizeof(*s));
    if (!s) {
        if (out)
            plain_copy(pixels, depth, cmyk, n, out);
        return -1;
    }
    // grey pictures (R = G = B) with a grey profile: channel 0
    int r = source_from(ci, cmyk ? 4 : 3, s, why, whycap);
    // An HDR gain map, as much of it as the display has room for (wide colour: its headroom; else SDR's 1); at no
    // weight, the SDR picture as it is
    // (8 bits for a display in wide colour, the wide conversion having had nothing to do: its headroom too)
    const GainMap *gm = ci->gain && ci->gain->pixels && !cmyk ? ci->gain : NULL;
    float gw = gm ? gainmap_weight(gm, outh || wide_on() ? tone_top(true) : 1.0f) : 0;
    if (gw <= 0)
        gm = NULL;
    if (r <= 0 && !(r == 0 && !cmyk && ((!disp.srgb && out) || gm))) {
        if (out)
            plain_copy(pixels, depth, cmyk, n, out);
        rt_free(s);
        return r < 0 ? -1 : 0;
    }
    if (r == 0) { // sRGB pixels for a display that isn't sRGB, or with a gain map
        s->kind = 1;
        primaries_matrix(SRGB_PRIMARIES, s->m);
        for (int c = 0; c < 3; c++)
            s->tf[c] = TF_SRGB;
    }
    s->top = tone_top(outh != NULL);
    Job j = { .s = s, .px = pixels, .depth = depth, .cmyk = cmyk, .w = w, .h = h, .out = out, .outh = outh };
    if (gm) { // its factor tables, and where each column and row samples it
        j.gf = rt_alloc((size_t)3 * GF_N * sizeof(float));
        j.gx0 = rt_alloc((size_t)w * sizeof(int));
        j.gy0 = rt_alloc((size_t)h * sizeof(int));
        j.gfx = rt_alloc((size_t)w * sizeof(float));
        j.gfy = rt_alloc((size_t)h * sizeof(float));
        if (j.gf && j.gx0 && j.gy0 && j.gfx && j.gfy) {
            for (int c = 0; c < 3; c++)
                for (int i = 0; i < GF_N; i++)
                    j.gf[(size_t)c * GF_N + i] = gainmap_factor(gm, c, RT_MIN((float)i / 16.0f, 255.0f), gw);
            gain_axis(w, gm->width, j.gx0, j.gfx);
            gain_axis(h, gm->height, j.gy0, j.gfy);
            j.gm = gm;
            j.gw = gw;
        }
    }
    bool matrix = s->kind == 1 || s->pr.matrix_trc;
    int ok = 1;
    if (matrix) {
        int entries = depth == 16 ? 65536 : 256;
        float *mem = rt_alloc(3 * (size_t)entries * sizeof(float));
        if (!mem) {
            if (out)
                plain_copy(pixels, depth, cmyk, n, out);
            rt_free(s);
            free_gain(&j);
            return -1;
        }
        for (int c = 0; c < 3; c++) {
            j.lin[c] = mem + (size_t)c * entries;
            for (int v = 0; v < entries; v++) {
                float x = (float)v / (float)(entries - 1);
                j.lin[c][v] = s->kind == 1 ? tf_eval(s->tf[c], s->g[c], x) : curve_eval(&s->pr.trc[c], x);
            }
        }
        float src[3][3];
        memcpy(src, s->kind == 1 ? s->m : s->pr.m, sizeof(src));
        mat_mul(disp.to_rgb, src, j.m);
        run_rows(&j, false);
        rt_free(mem);
    } else {
        j.grey = s->pr.channels == 1;
        if (j.grey) { // every value's display colour
            int entries = depth == 16 ? 65536 : 256;
            bool floats = outh || j.gm;
            uint8_t *t = rt_alloc(3 * (size_t)entries * (floats ? sizeof(float) : 1));
            if (!t) {
                if (out)
                    plain_copy(pixels, depth, cmyk, n, out);
                rt_free(s);
                free_gain(&j);
                return -1;
            }
            for (int v = 0; v < entries; v++) {
                float in[4] = { (float)v / (float)(entries - 1), 0, 0, 0 }, d[3];
                source_to_display(s, in, d);
                for (int c = 0; c < 3; c++) {
                    if (floats)
                        ((float *)t)[3 * v + c] = d[c];
                    else
                        t[3 * v + c] = enc8(c, d[c]);
                }
            }
            j.grid = (float *)t;
        }
        run_rows(&j, true);
        rt_free(j.grid);
    }
    rt_free(s);
    free_gain(&j);
    return ok;
}

int colour_convert(const ColourInfo *ci, const void *pixels, int depth, bool cmyk, uint32_t w, uint32_t h,
                   uint8_t *out, char *why, size_t whycap)
{
    return convert(ci, pixels, depth, cmyk, w, h, out, NULL, why, whycap);
}

int colour_convert_wide(const ColourInfo *ci, const void *pixels, int depth, bool cmyk, uint32_t w, uint32_t h,
                        uint16_t *out, char *why, size_t whycap)
{
    if (disp.enc && !disp.srgb) { // (wide colour's display is scRGB, sRGB's primaries: not one with a profile)
        rt_strcpy(why, whycap, "the display has a profile of its own");
        return -1;
    }
    if (!ext_ready()) {
        rt_strcpy(why, whycap, "out of memory");
        return -1;
    }
    return convert(ci, pixels, depth, cmyk, w, h, NULL, out, why, whycap);
}

void icc_description(const uint8_t *icc, size_t n, char *out, size_t cap)
{
    rt_strcpy(out, cap, "?");
    size_t len;
    const uint8_t *t = find_tag(icc, n, SIG('d', 'e', 's', 'c'), &len);
    if (!t || len < 12 || cap < 2)
        return;
    size_t k = 0;
    if (be32(t) == SIG('d', 'e', 's', 'c')) { // ASCII: a count (with its 0), then the text
        uint32_t count = be32(t + 8);
        for (size_t i = 0; i < count && 12 + i < len && t[12 + i] && k + 1 < cap; i++)
            out[k++] = (char)(t[12 + i] >= 32 && t[12 + i] < 127 ? t[12 + i] : '?');
    } else if (be32(t) == SIG('m', 'l', 'u', 'c') && len >= 28) { // the first record's UTF-16BE
        uint32_t chars = be32(t + 20) / 2, off = be32(t + 24);
        for (uint32_t i = 0; i < chars && off + 2 * (size_t)i + 2 <= len && k + 1 < cap; i++) {
            uint32_t c = be16(t + off + 2 * i);
            out[k++] = (char)(c >= 32 && c < 127 ? c : '?');
        }
    }
    if (k)
        out[k] = 0;
}

bool icc_eval(const uint8_t *icc, size_t n, const float *in, int count, float *xyz, float *rgb, int *channels)
{
    Profile *pr = rt_alloc(sizeof(*pr));
    char why[96];
    if (!pr || !profile_parse(pr, icc, n, why, sizeof(why))) {
        rt_free(pr);
        return false;
    }
    if (!disp.enc)
        colour_set_display(NULL, 0, why, sizeof(why));
    *channels = pr->channels;
    for (int i = 0; i < count; i++) {
        float v[4] = { 0 };
        for (int c = 0; c < pr->channels; c++)
            v[c] = in[i * pr->channels + c];
        profile_to_pcs(pr, v, xyz + 3 * i);
        for (int c = 0; c < 3; c++) {
            const float *p = xyz + 3 * i;
            float lin = disp.to_rgb[c][0] * p[0] + disp.to_rgb[c][1] * p[1] + disp.to_rgb[c][2] * p[2];
            rgb[3 * i + c] = display_encode_f(c, lin);
        }
    }
    rt_free(pr);
    return true;
}

bool colour_primaries_to_709(int code, float out[3][3])
{
    if (code != 4 && code != 8 && code != 9 && code != 11 && code != 12 && code != 22)
        return false; // (BT.709's, and BT.601's and SMPTE 240's, which video has always shown as BT.709's)
    double rgbw[8];
    float src[3][3], dst[3][3], inv[3][3];
    cicp_primaries(code, rgbw);
    if (!primaries_matrix(rgbw, src) || !primaries_matrix(SRGB_PRIMARIES, dst) || !mat_inv(dst, inv))
        return false;
    mat_mul(inv, src, out); // (both by way of D50: a white of their own adapted, as Bradford has it)
    return true;
}
