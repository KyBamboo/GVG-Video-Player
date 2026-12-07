// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// pnm.c - netpbm's pictures, from its format pages (pbm, pgm, ppm, pam): PBM (P1 plain, P4 raw: 1 is black), PGM
// (P2, P5), PPM (P3, P6), maxval up to 65535 (two bytes a sample, most significant first, above 255), and PAM
// (P7: BLACKANDWHITE, GRAYSCALE, RGB and their _ALPHA forms, other tuple types by their depth). A file of several
// images shows its first. The pages give PPM's and PGM's samples as BT.709's nonlinear values; files are nearly all
// sRGB in practice (the variation the page itself names), so they are shown as sRGB.
#include "pnm.h"

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static bool space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

typedef struct Reader {
    const uint8_t *p, *end;
} Reader;

// Whitespace and comments ("#" to the end of the line) before a header token
static void skip(Reader *r)
{
    while (r->p < r->end) {
        if (space(*r->p))
            r->p++;
        else if (*r->p == '#')
            while (r->p < r->end && *r->p != '\n' && *r->p != '\r')
                r->p++;
        else
            break;
    }
}

static bool number(Reader *r, uint32_t *out)
{
    skip(r);
    if (r->p >= r->end || *r->p < '0' || *r->p > '9')
        return false;
    uint64_t v = 0;
    while (r->p < r->end && *r->p >= '0' && *r->p <= '9') {
        v = v * 10 + (uint64_t)(*r->p++ - '0');
        if (v > 0xffffffffu)
            return false;
    }
    *out = (uint32_t)v;
    return true;
}

bool pnm_is(const uint8_t *data, size_t size)
{
    return size >= 3 && data[0] == 'P' && data[1] >= '1' && data[1] <= '7' && (space(data[2]) || data[2] == '#');
}

// PAM's header: its tokens, line by line, to ENDHDR
static bool pam_header(Reader *r, uint32_t *w, uint32_t *h, uint32_t *depth, uint32_t *maxval, char *type, size_t cap,
                       char *err, size_t errcap)
{
    *w = *h = *depth = *maxval = 0;
    type[0] = 0;
    size_t tn = 0;
    for (;;) {
        while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\r' || *r->p == '\n'))
            r->p++;
        if (r->p >= r->end) {
            rt_strcpy(err, errcap, "the PAM header has no ENDHDR");
            return false;
        }
        const uint8_t *line = r->p;
        while (r->p < r->end && *r->p != '\n')
            r->p++;
        const uint8_t *le = r->p;
        if (r->p < r->end)
            r->p++;
        if (*line == '#')
            continue;
        const uint8_t *t = line;
        while (t < le && !space(*t))
            t++;
        size_t n = (size_t)(t - line);
        Reader v = { t, le };
        if (n == 6 && !memcmp(line, "ENDHDR", 6)) {
            break;
        } else if (n == 5 && !memcmp(line, "WIDTH", 5)) {
            if (!number(&v, w))
                break;
        } else if (n == 6 && !memcmp(line, "HEIGHT", 6)) {
            if (!number(&v, h))
                break;
        } else if (n == 5 && !memcmp(line, "DEPTH", 5)) {
            if (!number(&v, depth))
                break;
        } else if (n == 6 && !memcmp(line, "MAXVAL", 6)) {
            if (!number(&v, maxval))
                break;
        } else if (n == 8 && !memcmp(line, "TUPLTYPE", 8)) { // the rest of the line, the lines joined by a blank
            while (t < le && space(*t))
                t++;
            const uint8_t *e = le;
            while (e > t && space(e[-1]))
                e--;
            if (tn && tn + 1 < cap)
                type[tn++] = ' ';
            while (t < e && tn + 1 < cap)
                type[tn++] = (char)*t++;
            type[tn] = 0;
        }
    }
    if (!*w || !*h || !*depth || !*maxval || *maxval > 65535) {
        rt_strcpy(err, errcap, "the PAM header lacks a width, height, depth or maxval (or one is out of range)");
        return false;
    }
    return true;
}

bool pnm_decode(const uint8_t *data, size_t size, RasterImage *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (!pnm_is(data, size)) {
        rt_strcpy(err, errcap, "not a netpbm picture");
        return false;
    }
    int kind = data[1] - '0';
    Reader r = { data + 2, data + size };
    uint32_t w = 0, h = 0, maxval = 1, planes = 1;
    char type[64] = "";
    bool plain = kind <= 3, bits = kind == 1 || kind == 4;
    if (kind == 7) {
        if (!pam_header(&r, &w, &h, &planes, &maxval, type, sizeof(type), err, errcap))
            return false;
    } else {
        if (!number(&r, &w) || !number(&r, &h) || (!bits && !number(&r, &maxval)) || !maxval || maxval > 65535) {
            rt_strcpy(err, errcap, "its header is broken");
            return false;
        }
        planes = kind == 3 || kind == 6 ? 3 : 1;
        if (!plain) { // a single whitespace character, then the raster
            if (r.p >= r.end || !space(*r.p)) {
                rt_strcpy(err, errcap, "its header is broken");
                return false;
            }
            r.p++;
        }
    }
    // what the planes are: grey (0), grey and alpha (1), RGB (2), RGBA (3); black-and-white PAM's 0 is black
    int layout;
    if (kind == 7 && same(type, "BLACKANDWHITE"))
        layout = 0;
    else if (kind == 7 && same(type, "BLACKANDWHITE_ALPHA"))
        layout = 1;
    else if (kind == 7 && same(type, "GRAYSCALE"))
        layout = 0;
    else if (kind == 7 && same(type, "GRAYSCALE_ALPHA"))
        layout = 1;
    else if (kind == 7 && same(type, "RGB"))
        layout = 2;
    else if (kind == 7 && same(type, "RGB_ALPHA"))
        layout = 3;
    else
        layout = planes >= 4 ? 3 : planes == 3 ? 2 : planes == 2 ? 1 : 0;
    uint32_t need = layout == 3 ? 4 : layout == 2 ? 3 : layout == 1 ? 2 : 1;
    if (planes < need) {
        rt_snprintf(err, errcap, "a %s PAM needs %u planes and has %u", type, need, planes);
        return false;
    }
    bool deep = maxval > 255;
    if (!raster_alloc(out, w, h, deep ? 16 : 8)) {
        rt_strcpy(err, errcap, "too big");
        return false;
    }
    out->alpha = layout & 1;
    // samples, row by row
    size_t sbytes = deep ? 2 : 1;
    uint8_t *p8 = out->pixels;
    uint16_t *p16 = out->pixels;
    uint32_t done_rows = 0;
    for (uint32_t y = 0; y < h; y++) {
        if (bits && !plain) { // P4: Width bits packed 8 to a byte, most significant first
            size_t rb = (w + 7) / 8;
            if ((size_t)(r.end - r.p) < rb)
                break;
            for (uint32_t x = 0; x < w; x++) {
                uint8_t v = (r.p[x >> 3] >> (7 - (x & 7))) & 1 ? 0 : 255;
                uint8_t *q = p8 + ((size_t)y * w + x) * 4;
                q[0] = q[1] = q[2] = v, q[3] = 255;
            }
            r.p += rb;
            done_rows++;
            continue;
        }
        bool short_row = false;
        for (uint32_t x = 0; x < w && !short_row; x++) {
            uint32_t s[4] = { 0, 0, 0, maxval };
            for (uint32_t c = 0; c < planes; c++) {
                uint32_t v;
                if (bits) { // P1: '1' or '0' characters, whitespace ignored
                    while (r.p < r.end && space(*r.p))
                        r.p++;
                    if (r.p >= r.end || (*r.p != '0' && *r.p != '1')) {
                        short_row = true;
                        break;
                    }
                    v = *r.p++ == '1' ? 0 : 1; // (1 is black)
                } else if (plain) {
                    if (!number(&r, &v)) {
                        short_row = true;
                        break;
                    }
                    if (v > maxval)
                        v = maxval;
                } else {
                    if ((size_t)(r.end - r.p) < sbytes) {
                        short_row = true;
                        break;
                    }
                    v = deep ? (uint32_t)r.p[0] << 8 | r.p[1] : r.p[0];
                    r.p += sbytes;
                    if (v > maxval)
                        v = maxval;
                }
                if (c < need)
                    s[c] = v;
            }
            if (short_row)
                break;
            uint32_t g0 = s[0], a = layout & 1 ? s[need - 1] : maxval;
            uint32_t rgb[3] = { g0, layout >= 2 ? s[1] : g0, layout >= 2 ? s[2] : g0 };
            size_t i = ((size_t)y * w + x) * 4;
            for (int c = 0; c < 3; c++) {
                uint32_t v = rgb[c];
                if (deep)
                    p16[i + c] = (uint16_t)((v * 65535u + maxval / 2) / maxval);
                else
                    p8[i + c] = (uint8_t)((v * 255u + maxval / 2) / maxval);
            }
            if (deep)
                p16[i + 3] = (uint16_t)((a * 65535u + maxval / 2) / maxval);
            else
                p8[i + 3] = (uint8_t)((a * 255u + maxval / 2) / maxval);
        }
        if (short_row)
            break;
        done_rows++;
    }
    if (done_rows < h)
        out->damaged = true;
    static const char *const names[] = { "", "PBM (plain)", "PGM (plain)", "PPM (plain)", "PBM", "PGM", "PPM", "PAM" };
    if (deep)
        rt_snprintf(out->what, sizeof(out->what), "%s (16-bit)", names[kind]);
    else
        rt_strcpy(out->what, sizeof(out->what), names[kind]);
    if (kind == 7 && type[0])
        rt_snprintf(out->what, sizeof(out->what), "PAM (%s%s)", type, deep ? ", 16-bit" : "");
    return true;
}
