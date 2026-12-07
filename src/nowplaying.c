// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// nowplaying.c - the screen for audio-only files. See nowplaying.h.
#include "nowplaying.h"
#include "tags.h"
#include "image.h"

#define ART_MAX_PX 1024 // covers are decoded at most this big
#define BACKDROP_PX 48  // the blurred backdrop's size (it is stretched over the window)
#define BLUR_RADIUS 5

// GVG's own blue and violet (the icon's), for files without a colourful cover.
static const float default_accent[2][3] = { { 0.24f, 0.55f, 1.0f }, { 0.48f, 0.30f, 0.95f } };

static float snap(float v)
{
    return (float)(int)(v + 0.5f);
}

static void copy_text(wchar_t *dst, const wchar_t *src)
{
    size_t n = RT_MIN(rt_wcslen(src), (size_t)199);
    memcpy(dst, src, n * sizeof(wchar_t));
    dst[n] = 0;
}

// The file name without its extension: the title when the tags have none.
static void title_from_name(wchar_t *dst, const wchar_t *path)
{
    copy_text(dst, rt_path_filename(path));
    wchar_t *dot = NULL;
    for (wchar_t *c = dst; *c; c++)
        if (*c == '.')
            dot = c;
    if (dot && dot != dst)
        *dot = 0;
}

static uint32_t bgra(float r, float g, float b)
{
    uint32_t R = (uint32_t)(RT_CLAMP(r, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t G = (uint32_t)(RT_CLAMP(g, 0.0f, 1.0f) * 255.0f + 0.5f);
    uint32_t B = (uint32_t)(RT_CLAMP(b, 0.0f, 1.0f) * 255.0f + 0.5f);
    return 0xff000000u | R << 16 | G << 8 | B;
}

// Without a cover: deep navy to violet, with a blue glow up and to the left.
static void default_backdrop(Image *im)
{
    uint32_t n = BACKDROP_PX;
    im->width = im->height = n;
    im->pixels = rt_alloc((size_t)n * n * 4);
    for (uint32_t y = 0; y < n; y++)
        for (uint32_t x = 0; x < n; x++) {
            float u = (float)x / (float)(n - 1), v = (float)y / (float)(n - 1), t = (u + v) * 0.5f;
            float dx = u - 0.3f, dy = v - 0.35f;
            float glow = (float)rt_exp2(-(dx * dx + dy * dy) * 9.0);
            im->pixels[y * n + x] = bgra(0.05f + 0.12f * t + 0.08f * glow, 0.06f + 0.01f * t + 0.20f * glow,
                                         0.16f + 0.10f * t + 0.42f * glow);
        }
}

// Black, see-through in the middle: a little darker at the top (under the
// title strip) and much darker toward the bottom (bars and controls).
static void make_shade(Image *im)
{
    memset(im, 0, sizeof(*im)); // (all of it: image_free frees what's there)
    im->width = 1;
    im->height = 64;
    im->pixels = rt_alloc(64 * 4);
    for (int y = 0; y < 64; y++) {
        float v = (float)y / 63.0f, a = 0;
        if (v < 0.25f)
            a = 0.35f * (1.0f - v / 0.25f);
        else if (v > 0.45f) {
            float k = (v - 0.45f) / 0.55f;
            a = 0.8f * k * (float)rt_sqrt(k);
        }
        im->pixels[y] = (uint32_t)(a * 255.0f + 0.5f) << 24; // premultiplied black
    }
}

void nowplaying_open(NowPlaying *np, Renderer *r, const wchar_t *path)
{
    nowplaying_close(np);
    memset(&np->spec, 0, sizeof(np->spec));
    np->open = true;
    np->last_draw = 0;
    np->rate = 0;
    memcpy(np->accent, default_accent, sizeof(np->accent));

    Tags tags;
    bool found = tags_read(path, &tags);
    copy_text(np->title, tags.title);
    copy_text(np->artist, tags.artist);
    copy_text(np->album, tags.album);
    if (!np->title[0])
        title_from_name(np->title, path);

    Image img = { 0 }, backdrop = { 0 };
    char picture[48] = "none";
    if (tags.picture) {
        if (image_decode(tags.picture, tags.picture_size, ART_MAX_PX, &img)) {
            rt_snprintf(picture, sizeof(picture), "%s, %ux%u", tags.picture_from_folder ? "from the folder" : "embedded",
                        img.width, img.height);
            np->has_art = renderer_image_set(r, &np->art, img.pixels, img.width, img.height);
            np->art_aspect = (float)img.width / (float)img.height;
            image_blurred(&img, BACKDROP_PX, BLUR_RADIUS, &backdrop);
            float rgb[3], h, s, v;
            if (image_accent(&backdrop, rgb)) { // the bars go from the cover's colour to a neighbouring hue
                rgb_to_hsv(rgb[0], rgb[1], rgb[2], &h, &s, &v);
                memcpy(np->accent[0], rgb, sizeof(rgb));
                hsv_to_rgb(h + 0.11f, s, v, np->accent[1]);
            }
        } else {
            rt_strcpy(picture, sizeof(picture), "not decodable");
        }
    }
    if (!backdrop.pixels)
        default_backdrop(&backdrop);
    renderer_image_set(r, &np->backdrop, backdrop.pixels, backdrop.width, backdrop.height);
    Image shade = { 0 };
    make_shade(&shade);
    renderer_image_set(r, &np->shade, shade.pixels, shade.width, shade.height);
    image_free(&shade);
    image_free(&backdrop);
    image_free(&img);

    // What was found, not what it says: the log stays free of names.
    rt_log("tags: %s: title %s, artist %s, album %s, picture %s", found && tags.source[0] ? tags.source : "none",
           tags.title[0] ? "yes" : "no", tags.artist[0] ? "yes" : "no", tags.album[0] ? "yes" : "no", picture);
    tags_free(&tags);
}

void nowplaying_close(NowPlaying *np)
{
    image_sprite_free(&np->art);
    image_sprite_free(&np->backdrop);
    image_sprite_free(&np->shade);
    text_sprite_free(&np->t_title);
    text_sprite_free(&np->t_artist);
    text_sprite_free(&np->t_album);
    text_sprite_free(&np->t_warning);
    text_sprite_free(&np->t_note);
    np->open = false;
    np->has_art = false;
}

static void draw_text_line(Renderer *r, const TextSprite *t, float x, float y, float right_edge, bool centred,
                           const float rgb[3], float alpha)
{
    if (!t->width)
        return;
    float tx = centred ? snap((right_edge - (float)t->width) * 0.5f) : x;
    renderer_draw_text_rgb(r, t, tx, y, rgb[0], rgb[1], rgb[2], alpha);
}

void nowplaying_draw(NowPlaying *np, Renderer *r, Player *p, const PlayerStatus *st, float scale)
{
#define S(v) ((float)(v) * scale)
    float W = (float)r->width, H = (float)r->height;
    if (!np->open || W < 1 || H < 1)
        return;
    int64_t now = rt_now_hns();
    float dt = np->last_draw ? (float)(now - np->last_draw) / (float)HNS_PER_SEC : 0.0f;
    dt = RT_CLAMP(dt, 0.0f, 0.1f);
    np->last_draw = now;

    // Layout: the bars just above the control bar, cover and text above them.
    // Big windows (fullscreen) zoom it all a little, up to about 1.7x.
    float fit = RT_MIN(W / S(960), H / S(540));
    float zoom = 1.0f + (RT_CLAMP(fit, 1.0f, 2.2f) - 1.0f) * 0.6f;
    float margin = snap(S(32) * zoom);
    float spec_h = snap(RT_CLAMP(H * 0.22f, S(36), S(190) * zoom));
    float spec_base = snap(H - S(92));
    float spec_top = spec_base - spec_h;
    float top = S(60), avail = RT_MAX(spec_top - S(28) - top, 0.0f);
    int bars = (int)((W - 2 * margin) / (S(11) * zoom));
    bars = RT_CLAMP(bars, 12, 96);

    // Analyse what is being heard.
    int n = spectrum_fft_size(np->rate ? np->rate : 48000);
    uint32_t rate = 0;
    int got = player_audio_window(p, np->samples, n, &rate);
    if (rate && rate != np->rate) { // the block size follows the rate from the next frame
        np->rate = rate;
        got = 0;
    }
    spectrum_update(&np->spec, np->samples, got ? n : 0, rate, bars, dt);

    // Backdrop, cut to the window's shape, darkened.
    float src[4] = { 0, 0, 1, 1 };
    if (W > H) {
        src[1] = 0.5f - 0.5f * H / W;
        src[3] = 0.5f + 0.5f * H / W;
    } else {
        src[0] = 0.5f - 0.5f * W / H;
        src[2] = 0.5f + 0.5f * W / H;
    }
    renderer_draw_image(r, &np->backdrop, 0, 0, W, H, src, 0, 1.0f);
    renderer_fill_rect(r, 0, 0, W, H, 0, 0, 0, np->has_art ? 0.45f : 0.1f);
    renderer_draw_image(r, &np->shade, 0, 0, W, H, NULL, 0, 1.0f);

    // Cover and text: side by side when there is room, else stacked.
    float title_px = S(30) * zoom, artist_px = S(19) * zoom, album_px = S(16) * zoom, gap = S(32) * zoom;
    float art = RT_MIN(avail, RT_MIN(W * 0.36f, S(420) * zoom));
    float text_max = W - 2 * margin - art - gap;
    bool side = art >= S(96) && text_max >= S(240);
    if (!side) {
        title_px = S(24) * zoom;
        text_max = W - 2 * margin;
        float text_h = (title_px + artist_px + album_px) * 1.4f + S(12);
        art = RT_MIN(avail - text_h - S(20), RT_MIN(W - 2 * margin, S(360) * zoom));
        if (art < S(64))
            art = 0; // no room for it
    }
    art = snap(art);
    int max_w = (int)RT_MIN(text_max, S(640) * zoom);
    renderer_text_set_fit(r, &np->t_title, np->title, (int)title_px, true, max_w);
    renderer_text_set_fit(r, &np->t_artist, np->artist, (int)artist_px, false, max_w);
    renderer_text_set_fit(r, &np->t_album, np->album, (int)album_px, false, max_w);
    wchar_t warning[160] = { 0 }; // e.g. no sound
    if (st->warning[0])
        rt_utf8_to_wide(st->warning, warning, ARRAY_COUNT(warning));
    renderer_text_set_fit(r, &np->t_warning, warning, (int)(S(15) * zoom), false, max_w);
    const TextSprite *lines[4] = { &np->t_title, &np->t_artist, &np->t_album, &np->t_warning };
    float gaps[4] = { 0, S(4) * zoom, S(2) * zoom, S(10) * zoom };
    float text_h = 0, text_w = 0;
    for (int i = 0; i < 4; i++)
        if (lines[i]->width) {
            text_h += (text_h > 0 ? gaps[i] : 0) + (float)lines[i]->height;
            text_w = RT_MAX(text_w, (float)lines[i]->width);
        }

    float ax, ay, text_x, text_y;
    if (side) {
        float block = art + gap + text_w;
        ax = snap((W - block) * 0.5f);
        ay = snap(top + (avail - art) * 0.5f);
        text_x = ax + art + gap;
        text_y = snap(ay + (art - text_h) * 0.5f);
    } else {
        float total = art + (art > 0 ? S(20) : 0) + text_h;
        ax = snap((W - art) * 0.5f);
        ay = snap(top + RT_MAX(avail - total, 0.0f) * 0.5f);
        text_x = 0;
        text_y = ay + art + (art > 0 ? S(20) : 0);
    }

    if (art > 0) {
        // The cover keeps its shape inside the art square.
        float aw = art, ah = art;
        if (np->has_art && np->art_aspect > 1)
            ah = snap(art / np->art_aspect);
        else if (np->has_art && np->art_aspect < 1)
            aw = snap(art * np->art_aspect);
        float cx = ax + art * 0.5f, cy = ay + art * 0.5f, x = snap(cx - aw * 0.5f), y = snap(cy - ah * 0.5f);
        float glow = art * 0.8f, radius = S(10) * zoom;
        const float *c = np->accent[0];
        renderer_fill_rounded(r, cx - glow, cy - glow, 2 * glow, 2 * glow, glow, glow * 0.9f, c[0], c[1], c[2],
                              0.10f + 0.30f * np->spec.bass); // breathes with the bass
        renderer_fill_rounded(r, x, y + S(10) * zoom, aw, ah, radius, S(26) * zoom, 0, 0, 0, 0.6f);
        if (np->has_art) {
            renderer_draw_image(r, &np->art, x, y, aw, ah, NULL, radius, 1.0f);
        } else {
            renderer_draw_image(r, &np->backdrop, x, y, aw, ah, NULL, radius, 1.0f);
            renderer_fill_rounded(r, x, y, aw, ah, radius, 0, c[0], c[1], c[2], 0.12f);
            renderer_icon_set(r, &np->t_note, 0xE8D6, (int)(art * 0.38f)); // a music note
            renderer_draw_text(r, &np->t_note, snap(cx - (float)np->t_note.width * 0.5f),
                               snap(cy - (float)np->t_note.height * 0.5f), 0.9f);
        }
    }

    static const float white[3] = { 1, 1, 1 }, soft[3] = { 0.9f, 0.92f, 0.96f }, amber[3] = { 1.0f, 0.78f, 0.35f };
    const float *colors[4] = { white, soft, soft, amber };
    float alphas[4] = { 1.0f, 0.88f, 0.6f, 1.0f };
    float y = text_y;
    for (int i = 0; i < 4; i++) {
        if (!lines[i]->width)
            continue;
        if (y > text_y)
            y += gaps[i];
        draw_text_line(r, lines[i], text_x, y, W, !side, colors[i], alphas[i]);
        y += (float)lines[i]->height;
    }

    // The bars, their reflection and peak caps, from bass (left) to treble.
    float pitch = (W - 2 * margin) / (float)bars, bw = RT_MAX(snap(pitch * 0.58f), 2.0f);
    for (int i = 0; i < bars; i++) {
        float t = bars > 1 ? (float)i / (float)(bars - 1) : 0.0f, c[3];
        for (int k = 0; k < 3; k++)
            c[k] = np->accent[0][k] + (np->accent[1][k] - np->accent[0][k]) * t;
        float x = snap(margin + pitch * (float)i + (pitch - bw) * 0.5f);
        float h = RT_MAX(bw, snap(np->spec.level[i] * spec_h));
        renderer_fill_rounded(r, x, spec_base - h, bw, h, bw * 0.5f, 0, c[0], c[1], c[2], 0.95f);
        renderer_fill_rounded(r, x, spec_base + S(3), bw, snap(h * 0.3f), bw * 0.5f, 0, c[0], c[1], c[2], 0.15f);
        if (np->spec.peak[i] > np->spec.level[i] + 0.02f)
            renderer_fill_rounded(r, x, snap(spec_base - np->spec.peak[i] * spec_h - S(6)), bw, RT_MAX(snap(S(3)), 2.0f),
                                  bw * 0.5f, 0, 1, 1, 1, 0.8f);
    }
#undef S
}
