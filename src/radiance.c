// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// radiance.c - Radiance pictures (.hdr, .pic), from Radiance File Formats (Greg Ward Larson, "Picture File
// Format"): the information header ("#?RADIANCE", lines of commands and variables, an empty line), the resolution
// string (one of eight orders: "-Y N +X M" the usual), then scanlines, flat, old run-length encoded (a pixel of
// mantissas 1, 1, 1 repeating the one before its exponent times, higher bytes in the repeats after it) or new
// run-length encoded (2, 2 and the length, then each of the four components as runs (excess 128) and literals).
// Each pixel is three 8-bit mantissas and a shared exponent: (m + 0.5) * 2^(e - 136), 0 if e is 0. FORMAT says RGB
// ("32-bit_rle_rgbe", in the PRIMARIES given, else Radiance's own: 0.640 0.330, 0.290 0.600, 0.150 0.060, white
// 0.333 0.333) or XYZ ("32-bit_rle_xyze", Y in lumens: 179 times the RGB units). The values are shown as stored
// (EXPOSURE and COLORCORR, which were applied to make them so, are left in), 1.0 as the reference white, the
// primaries taken to BT.709's with the white mapped to its white (Bradford).
#include "radiance.h"

bool radiance_is(const uint8_t *data, size_t size)
{
    return (size >= 10 && !memcmp(data, "#?RADIANCE", 10)) || (size >= 6 && !memcmp(data, "#?RGBE", 6));
}

// ------------------------------------------------------------------------------------------------- scanlines

typedef struct Src {
    const uint8_t *p, *end;
    uint8_t last[4]; // the pixel before (old run-length encoding repeats it, even across scanlines)
} Src;

static bool scanline(Src *s, uint32_t m, uint8_t *out)
{
    const uint8_t *p = s->p;
    if (m >= 8 && m <= 0x7fff && s->end - p >= 4 && p[0] == 2 && p[1] == 2 && !(p[2] & 0x80)
        && (uint32_t)(p[2] << 8 | p[3]) == m) { // new run-length encoding: each component in turn
        p += 4;
        for (int c = 0; c < 4; c++) {
            uint32_t x = 0;
            while (x < m) {
                if (p >= s->end)
                    return false;
                uint32_t code = *p++;
                if (code > 128) {
                    code -= 128;
                    if (p >= s->end || code > m - x)
                        return false;
                    uint8_t v = *p++;
                    for (; code; code--, x++)
                        out[4 * x + c] = v;
                } else {
                    if (!code || code > m - x || (size_t)(s->end - p) < code)
                        return false;
                    for (; code; code--, x++)
                        out[4 * x + c] = *p++;
                }
            }
        }
        memcpy(s->last, out + 4 * (m - 1), 4);
        s->p = p;
        return true;
    }
    uint32_t x = 0;
    int shift = 0;
    while (x < m) { // flat, or old run-length encoding
        if (s->end - p < 4)
            return false;
        if (p[0] == 1 && p[1] == 1 && p[2] == 1) {
            uint64_t count = (uint64_t)p[3] << shift;
            p += 4;
            shift += 8;
            if (count > m - x)
                return false;
            for (; count; count--, x++)
                memcpy(out + 4 * x, s->last, 4);
            continue;
        }
        memcpy(out + 4 * x, p, 4);
        memcpy(s->last, p, 4);
        p += 4, x++;
        shift = 0;
    }
    s->p = p;
    return true;
}

// ------------------------------------------------------------------------------------------------------ file

static bool starts(const uint8_t *p, const uint8_t *e, const char *s)
{
    for (; *s; s++, p++)
        if (p >= e || *p != (uint8_t)*s)
            return false;
    return true;
}

// a number in a header value (C's syntax, no locale)
static double num(const uint8_t **pp, const uint8_t *e, bool *ok)
{
    const uint8_t *p = *pp;
    while (p < e && (*p == ' ' || *p == '\t'))
        p++;
    bool neg = false;
    if (p < e && (*p == '-' || *p == '+'))
        neg = *p++ == '-';
    double v = 0, scale = 1;
    bool digits = false;
    while (p < e && *p >= '0' && *p <= '9')
        v = v * 10 + (*p++ - '0'), digits = true;
    if (p < e && *p == '.') {
        p++;
        while (p < e && *p >= '0' && *p <= '9')
            v = v * 10 + (*p++ - '0'), scale *= 10, digits = true;
    }
    int ex = 0;
    if (digits && p < e && (*p == 'e' || *p == 'E')) {
        const uint8_t *q = p + 1;
        bool eneg = false;
        if (q < e && (*q == '-' || *q == '+'))
            eneg = *q++ == '-';
        if (q < e && *q >= '0' && *q <= '9') {
            while (q < e && *q >= '0' && *q <= '9')
                ex = ex * 10 + (*q++ - '0');
            if (eneg)
                ex = -ex;
            p = q;
        }
    }
    *pp = p;
    if (!digits)
        *ok = false;
    double r = v / scale;
    while (ex > 0)
        r *= 10, ex--;
    while (ex < 0)
        r /= 10, ex++;
    return neg ? -r : r;
}

bool radiance_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!radiance_is(data, size)) {
        rt_strcpy(err, errcap, "not a Radiance picture");
        return false;
    }
    const uint8_t *p = data, *end = data + size;
    double prim[8] = { 0.640, 0.330, 0.290, 0.600, 0.150, 0.060, 0.333, 0.333 };
    bool xyz = false, given_prim = false;
    // the information header: lines to an empty one
    while (p < end && *p != '\n')
        p++; // ("#?RADIANCE")
    for (;;) {
        if (p >= end) {
            rt_strcpy(err, errcap, "its header has no end");
            return false;
        }
        p++; // (the newline)
        const uint8_t *line = p;
        while (p < end && *p != '\n')
            p++;
        if (p == line || (p - line == 1 && *line == '\r'))
            break; // the empty line
        if (starts(line, p, "FORMAT=")) {
            if (starts(line + 7, p, "32-bit_rle_xyze"))
                xyz = true;
            else if (!starts(line + 7, p, "32-bit_rle_rgbe")) {
                rt_strcpy(err, errcap, "its FORMAT is neither 32-bit_rle_rgbe nor 32-bit_rle_xyze");
                return false;
            }
        } else if (starts(line, p, "PRIMARIES=")) {
            const uint8_t *q = line + 10;
            bool ok = true;
            double c[8];
            for (int i = 0; i < 8; i++)
                c[i] = num(&q, p, &ok);
            if (ok)
                memcpy(prim, c, sizeof(c)), given_prim = true;
        }
    }
    p++;
    // the resolution string: the major axis (slower in the file), then the minor
    char sign[2], axis[2];
    uint32_t len[2];
    for (int k = 0; k < 2; k++) {
        while (p < end && *p == ' ')
            p++;
        if (end - p < 3 || (p[0] != '-' && p[0] != '+') || (p[1] != 'X' && p[1] != 'Y')) {
            rt_strcpy(err, errcap, "its resolution string is broken");
            return false;
        }
        sign[k] = (char)p[0], axis[k] = (char)p[1];
        p += 2;
        bool ok = true;
        double v = num(&p, end, &ok);
        if (!ok || v < 1 || v > 65535) {
            rt_strcpy(err, errcap, "its resolution string is broken");
            return false;
        }
        len[k] = (uint32_t)v;
    }
    if (axis[0] == axis[1]) {
        rt_strcpy(err, errcap, "its resolution string is broken");
        return false;
    }
    while (p < end && *p != '\n')
        p++;
    if (p < end)
        p++;
    uint32_t w = axis[0] == 'X' ? len[0] : len[1], h = axis[0] == 'Y' ? len[0] : len[1];
    double m[3][3];
    if (!raster_to_709(prim, xyz, m)) {
        rt_strcpy(err, errcap, "its PRIMARIES don't make a colour space");
        return false;
    }
    uint8_t *line = rt_alloc((size_t)len[1] * 4);
    if (!line || !raster_alloc(out, w, h, 16)) {
        rt_free(line);
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    raster_set_pq(out);
    uint16_t *o = out->pixels;
    for (size_t i = 0; i < (size_t)w * h; i++)
        o[4 * i + 3] = 65535;
    Src s = { p, end, { 0, 0, 0, 0 } };
    uint32_t done = 0;
    for (uint32_t i = 0; i < len[0]; i++) {
        if (!scanline(&s, len[1], line))
            break;
        for (uint32_t j = 0; j < len[1]; j++) {
            uint32_t c1 = sign[0] == '+' ? i : len[0] - 1 - i, c2 = sign[1] == '+' ? j : len[1] - 1 - j;
            uint32_t x = axis[0] == 'X' ? c1 : c2, y = axis[0] == 'Y' ? c1 : c2; // (y upward)
            const uint8_t *q = line + 4 * j;
            double v[3] = { 0, 0, 0 };
            if (q[3]) {
                double f = rt_ldexp(1.0, q[3] - 136);
                for (int c = 0; c < 3; c++)
                    v[c] = (q[c] + 0.5) * f;
            }
            uint16_t *d = o + ((size_t)(h - 1 - y) * w + x) * 4;
            for (int c = 0; c < 3; c++)
                d[c] = raster_pq((float)(m[c][0] * v[0] + m[c][1] * v[1] + m[c][2] * v[2]));
        }
        done++;
    }
    rt_free(line);
    out->damaged = done < len[0];
    rt_snprintf(out->what, sizeof(out->what), "Radiance HDR (%s%s)", xyz ? "XYZE" : "RGBE",
                given_prim ? ", primaries given" : "");
    return true;
}
