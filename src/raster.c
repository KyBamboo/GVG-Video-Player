// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// raster.c - see raster.h.
#include "raster.h"
#include "pnm.h"
#include "qoi.h"
#include "tga.h"
#include "radiance.h"
#include "dds.h"
#include "psd.h"
#include "exr.h"
#ifdef GVG_THUMBS
#include "thumbs.h"
#else
#include "svg.h"
#endif

int raster_decode(const uint8_t *data, size_t size, RasterImage *out, const char **name, char *err, size_t errcap)
{
    // those with signatures first, TGA (which has none) last
    static const struct {
        bool (*is)(const uint8_t *, size_t);
        bool (*decode)(const uint8_t *, size_t, RasterImage *, char *, size_t);
        const char *name;
    } fmts[] = {
        { pnm_is, pnm_decode, "GVG netpbm" },
        { qoi_is, qoi_decode, "GVG QOI" },
        { radiance_is, radiance_decode, "GVG Radiance" },
        { dds_is, dds_decode, "GVG DDS" },
        { psd_is, psd_decode, "GVG PSD" },
        { exr_is, exr_decode, "GVG OpenEXR" },
#ifndef GVG_THUMBS
        { svg_is, svg_decode, "Direct2D" },
#endif
        { tga_is, tga_decode, "GVG TGA" },
    };
    for (size_t k = 0; k < ARRAY_COUNT(fmts); k++)
        if (fmts[k].is(data, size)) {
            *name = fmts[k].name;
            return fmts[k].decode(data, size, out, err, errcap) ? 1 : -1;
        }
    return 0;
}

bool raster_fits(uint32_t width, uint32_t height)
{
    if (!width || !height || width > 65535 || height > 65535 || (uint64_t)width * height > ((uint64_t)1 << 27))
        return false;
#ifdef GVG_THUMBS
    if ((uint64_t)width * height > (uint64_t)1 << 24)
        thumbs_one_at_a_time();
#endif
    return true;
}

bool raster_alloc(RasterImage *im, uint32_t width, uint32_t height, int depth)
{
    if (!raster_fits(width, height))
        return false;
    size_t n = (size_t)width * height * 4 * (size_t)(depth / 8);
    if (!(im->pixels = rt_alloc(n)))
        return false;
    memset(im->pixels, 0, n);
    im->width = width, im->height = height, im->depth = depth;
    return true;
}

void raster_free(RasterImage *im)
{
    if (im) {
        rt_free(im->pixels);
        rt_free(im->alpha_plane);
        im->pixels = NULL, im->alpha_plane = NULL;
    }
}

// ST 2084's inverse EOTF: L the light as a fraction of 10000 cd/m2
uint16_t raster_pq(float linear)
{
    if (!(linear > 0)) // (NaN too)
        return 0;
    double l = linear * (203.0 / 10000.0);
    if (l > 1)
        l = 1;
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32,
                 c3 = 2392.0 / 4096 * 32;
    double p = rt_pow(l, m1);
    double v = rt_pow((c1 + c2 * p) / (1 + c3 * p), m2);
    return (uint16_t)(v * 65535 + 0.5);
}

void raster_set_pq(RasterImage *im)
{
    im->colour.cicp_primaries = 1; // BT.709
    im->colour.cicp_transfer = 16; // PQ
}

// ---------------------------------------------------------------------------------------------------- colour


typedef double M3[3][3];

static void mul(const M3 a, const M3 b, M3 out)
{
    M3 t;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            t[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
    memcpy(out, t, sizeof(t));
}

static bool inverse(const M3 m, M3 out)
{
    double d = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
             + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    if (d > -1e-12 && d < 1e-12)
        return false;
    out[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / d;
    out[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / d;
    out[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / d;
    out[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / d;
    out[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / d;
    out[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / d;
    out[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / d;
    out[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / d;
    out[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / d;
    return true;
}

// RGB -> XYZ for primaries and white given as chromaticities (x, y each)
static bool rgb_to_xyz(const double c[8], M3 out)
{
    M3 p;
    for (int k = 0; k < 3; k++) {
        double x = c[2 * k], y = c[2 * k + 1];
        if (y <= 0)
            return false;
        p[0][k] = x / y, p[1][k] = 1, p[2][k] = (1 - x - y) / y;
    }
    double wx = c[6], wy = c[7];
    if (wy <= 0)
        return false;
    double W[3] = { wx / wy, 1, (1 - wx - wy) / wy };
    M3 inv;
    if (!inverse(p, inv))
        return false;
    for (int k = 0; k < 3; k++) {
        double s = inv[k][0] * W[0] + inv[k][1] * W[1] + inv[k][2] * W[2];
        for (int i = 0; i < 3; i++)
            out[i][k] = p[i][k] * s;
    }
    return true;
}

// XYZ under white (x, y) to XYZ under D65 (Bradford)
static void adapt(double wx, double wy, M3 out)
{
    static const M3 B = { { 0.8951, 0.2664, -0.1614 }, { -0.7502, 1.7135, 0.0367 }, { 0.0389, -0.0685, 1.0296 } };
    M3 Bi;
    inverse(B, Bi);
    double src[3] = { wx / wy, 1, (1 - wx - wy) / wy }, dst[3] = { 0.3127 / 0.3290, 1, (1 - 0.3127 - 0.3290) / 0.3290 };
    double s[3], d[3];
    for (int i = 0; i < 3; i++) {
        s[i] = B[i][0] * src[0] + B[i][1] * src[1] + B[i][2] * src[2];
        d[i] = B[i][0] * dst[0] + B[i][1] * dst[1] + B[i][2] * dst[2];
    }
    M3 D = { { d[0] / s[0], 0, 0 }, { 0, d[1] / s[1], 0 }, { 0, 0, d[2] / s[2] } };
    mul(Bi, D, out);
    mul(out, B, out);
}

bool raster_to_709(const double c[8], bool xyz, double out[3][3])
{
    static const double bt709[8] = { 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290 };
    M3 m709, inv709, A;
    rgb_to_xyz(bt709, m709);
    inverse(m709, inv709);
    if (xyz) {
        adapt(1.0 / 3, 1.0 / 3, A);
        mul(inv709, A, out);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                out[i][j] /= 179.0; // (Y in lumens: 179 per watt of the RGB format)
        return true;
    }
    M3 m;
    if (!rgb_to_xyz(c, m))
        return false;
    adapt(c[6], c[7], A);
    mul(A, m, m);
    mul(inv709, m, out);
    return true;
}

void raster_luma_weights(const double c[8], double w[3])
{
    M3 m;
    static const double bt709[8] = { 0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290 };
    if (!rgb_to_xyz(c, m))
        rgb_to_xyz(bt709, m);
    w[0] = m[1][0], w[1] = m[1][1], w[2] = m[1][2];
}
