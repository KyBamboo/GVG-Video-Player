// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// thumbpic.c - a picture file's thumbnail: decoded as the player does it, its colours as an sRGB display shows them, and
// shrunk by averaging. See thumbpic.h.
#include "thumbpic.h"
#include "raster.h"
#include "image.h"

#define STRIP ((uint32_t)1 << 22) // pixels whose colours are converted at a time: a large picture's needn't all be in memory

// The colour code's tables for the display (sRGB), made once: thumbnails are made several at a time
static void set_up_colour(void)
{
    static SRWLOCK lock = SRWLOCK_INIT;
    static bool done;
    char why[96];
    AcquireSRWLockExclusive(&lock);
    if (!done)
        done = colour_set_display(NULL, 0, why, sizeof(why));
    ReleaseSRWLockExclusive(&lock);
}

// A row's pixels (RGBA, straight alpha) averaged into tw of them (times their alpha): each adds to the one or two it
// lies over, by how much of it does
static void shrink_row(const uint8_t *s, uint32_t w, uint32_t tw, float *to)
{
    memset(to, 0, (size_t)tw * 4 * sizeof(float));
    uint32_t at = 0, room = w; // the pixel being filled, and how much it still takes (a source pixel is tw wide, one of these w)
    for (uint32_t x = 0; x < w; x++, s += 4) {
        float a = s[3] / 255.0f, v[4] = { s[0] * a, s[1] * a, s[2] * a, s[3] };
        uint32_t left = tw;
        while (left) {
            uint32_t n = RT_MIN(left, room);
            for (int c = 0; c < 4; c++)
                to[4 * at + c] += v[c] * (float)n;
            left -= n, room -= n;
            if (!room)
                at++, room = w;
        }
    }
}

static bool shrink(const RasterImage *r, uint32_t max, ModelPicture *out)
{
    uint32_t w = r->width, h = r->height, longer = RT_MAX(w, h), tw = w, th = h;
    if (longer > max) {
        tw = RT_MAX((uint32_t)(((uint64_t)w * max + longer / 2) / longer), 1u);
        th = RT_MAX((uint32_t)(((uint64_t)h * max + longer / 2) / longer), 1u);
    }
    uint32_t rows = RT_CLAMP(STRIP / w, 1u, h);
    uint8_t *strip = rt_alloc((size_t)w * rows * 4);
    float *line = rt_alloc((size_t)tw * 4 * sizeof(float)), *sum = rt_alloc((size_t)tw * 4 * sizeof(float));
    out->pixels = rt_alloc((size_t)tw * th * 4);
    out->width = tw, out->height = th;
    bool ok = strip && line && sum && out->pixels;
    if (ok)
        memset(sum, 0, (size_t)tw * 4 * sizeof(float));
    uint32_t at = 0, room = h; // (as shrink_row's)
    float whole = 1.0f / ((float)w * (float)h);
    char why[96];
    for (uint32_t y = 0; ok && y < h; y++) {
        if (y % rows == 0) {
            uint32_t n = RT_MIN(rows, h - y);
            colour_convert(&r->colour, (const uint8_t *)r->pixels + (size_t)y * w * 4 * (size_t)(r->depth / 8), r->depth,
                           r->cmyk, w, n, strip, why, sizeof(why));
            for (size_t i = 0; r->alpha_plane && i < (size_t)w * n; i++)
                strip[4 * i + 3] = r->alpha_plane[(size_t)y * w + i];
        }
        shrink_row(strip + (size_t)(y % rows) * w * 4, w, tw, line);
        uint32_t left = th;
        while (left) {
            uint32_t n = RT_MIN(left, room);
            for (uint32_t i = 0; i < tw * 4; i++)
                sum[i] += line[i] * (float)n;
            left -= n, room -= n;
            if (!room) { // a row of it done
                uint8_t *to = (uint8_t *)(out->pixels + (size_t)at * tw);
                for (uint32_t i = 0; i < tw; i++)
                    for (int c = 0; c < 4; c++) {
                        float v = sum[4 * i + (c < 3 ? 2 - c : 3)] * whole + 0.5f; // (BGRA)
                        to[4 * i + c] = (uint8_t)RT_MIN(v, 255.0f);
                    }
                memset(sum, 0, (size_t)tw * 4 * sizeof(float));
                at++, room = h;
            }
        }
    }
    rt_free(strip);
    rt_free(line);
    rt_free(sum);
    return ok;
}

// An SVG is often one dark or one light shape with nothing behind it, which would be lost on a dark or on a white window:
// white behind the dark, dark behind the light. (A thin line round their edges, as models have, does for the others: many
// an icon has both, a light border round a dark shape.)
static bool stand_out(ModelPicture *p)
{
    size_t n = (size_t)p->width * p->height;
    double all = 0, dark = 0, light = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *s = (const uint8_t *)&p->pixels[i];
        double grey = s[3] ? (0.07 * s[0] + 0.72 * s[1] + 0.21 * s[2]) / s[3] : 0;
        all += s[3];
        dark += grey < 0.35 ? s[3] : 0;
        light += grey > 0.8 ? s[3] : 0;
    }
    if (!(dark > all * 0.6 && light < all * 0.1) && !(light > all * 0.6 && dark < all * 0.1))
        return modelview_outline(&p->pixels, p->width, p->height);
    static const uint8_t card[2][3] = { { 255, 255, 255 }, { 28, 23, 22 } }; // (the second a drawing's background, modelview.c's)
    const uint8_t *behind = card[light > dark];
    for (size_t i = 0; i < n; i++) {
        uint8_t *s = (uint8_t *)&p->pixels[i];
        for (int c = 0; c < 3; c++)
            s[c] = (uint8_t)(s[c] + (behind[c] * (255 - s[3]) + 127) / 255);
        s[3] = 255;
    }
    p->clear = false;
    return true;
}

bool thumb_picture(const uint8_t *data, size_t size, uint32_t max, ModelPicture *out)
{
    memset(out, 0, sizeof(*out));
    RasterImage r = { 0 };
    const char *decoder = "";
    char err[160];
    bool ok = false, drawing = false;
    if (raster_decode(data, size, &r, &decoder, err, sizeof(err)) > 0) {
        set_up_colour();
        ok = shrink(&r, max, out);
        drawing = !memcmp(r.what, "SVG", 3);
    } else { // (a JPEG called .tga, say)
        Image im;
        ok = image_decode(data, size, max, &im);
        out->pixels = im.pixels, out->width = im.width, out->height = im.height;
    }
    raster_free(&r);
    bool seen = false;
    for (size_t i = 0; ok && i < (size_t)out->width * out->height; i++) {
        uint32_t a = out->pixels[i] >> 24;
        seen |= a != 0;
        out->clear |= a != 255;
    }
    ok = ok && seen && (!drawing || !out->clear || stand_out(out));
    if (!ok) {
        rt_free(out->pixels);
        memset(out, 0, sizeof(*out));
    }
    return ok;
}
