// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgfilter.c - an SVG's filters. See svgfilter.h.
// A filter's worked out in pixels of its own: its element's units, as large as they come to on the screen but upright;
// where they're turned or slanted there, what comes of it is turned with them. Each primitive's picture is made only as
// far as it's needed: the last one's as far as it's seen, those it takes in as far as it takes them, and so on back; it's
// let go once nothing more takes it in. Pictures are kept as browsers keep them, 8 bits a channel and premultiplied, in
// sRGB or linearRGB: each primitive works in the space color-interpolation-filters says, but what only moves pixels about
// leaves them in the space they came in, and a flood or a colour matrix keeps its picture in the space of those that take
// it in, so that neither loses anything on the way (as in Edge). A filter's area and its primitives' are whole pixels,
// rounded out. Should they come to more than can be kept, the pixels are made coarser.
// Where a filter's wrong, or the spec leaves it open, what's done is what Edge does (tried as a black box): if it links to
// nothing, or to something that isn't a filter, there's no filter; if it has no primitives, or a convolution's kernel
// isn't as large as it says, or its area's empty or a fraction of nothing, the element isn't drawn. An input that isn't
// there (yet) is the one before; BackgroundImage, FillPaint and StrokePaint are SourceGraphic, BackgroundAlpha
// SourceAlpha. A blur or a morphology of nothing or less does nothing. CSS's functions work in the colour space of what
// they're given, and a flood's or an image's is sRGB whatever's asked; a filter's href is passed over. A displacement's
// scale in the box's units is a fraction of its width, both ways. A light's surfaceScale is in pixels; a specular light
// with no specularConstant is black, and a spot light's specularExponent goes from 1 to 128. A convolution's bias is
// added to premultiplied colours. Turbulence starts its gradients as SVG 1.1 did, and stitches to tiles from 0, 0.
// Two of Edge's ways aren't followed, being bugs: when an feTile is the last primitive, it isn't cut to the filter's
// area, and in sRGB with SourceGraphic in, the filter does nothing; with any primitive after it, all's as the spec says.
#include "svgfilter.h"

#define PRIMS_MOST 4096  // in all of an element's filters
#define KEPT_MOST 48e6   // pixels kept at once (4 bytes each), as far as can be told: past it, they're made coarser
#define KERNEL_MOST 4096 // cells of a convolution's kernel
#define OCTAVES_MOST 10  // of turbulence: each after these comes to less than a step of 8 bits
#define FAR_PX (1 << 29)    // pixels as far as they go

enum { FE_BLEND, FE_MATRIX, FE_TRANSFER, FE_COMPOSITE, FE_CONVOLVE, FE_DIFFUSE, FE_DISPLACE, FE_SHADOW, FE_FLOOD, FE_BLUR,
       FE_IMAGE, FE_MERGE, FE_MORPH, FE_OFFSET, FE_SPECULAR, FE_TILE, FE_TURBULENCE, FE_KINDS };
static const char *const kinds[FE_KINDS] = { "feBlend", "feColorMatrix", "feComponentTransfer", "feComposite",
                                             "feConvolveMatrix", "feDiffuseLighting", "feDisplacementMap", "feDropShadow",
                                             "feFlood", "feGaussianBlur", "feImage", "feMerge", "feMorphology",
                                             "feOffset", "feSpecularLighting", "feTile", "feTurbulence" };

enum { C_B, C_G, C_R, C_A }; // a pixel's channels, in the order they're kept

typedef struct Img {
    uint8_t *p; // r's pixels, premultiplied BGRA; NULL: all clear
    int r[4];   // left, top, right, bottom
} Img;

typedef struct In {
    int from;   // a primitive, or -1: what's filtered
    bool alpha; // its alpha alone
} In;

typedef struct Prim {
    uint8_t kind, mode;
    bool linear;      // it works in linearRGB
    bool as_given;    // (a CSS function: in whichever space it's given)
    bool made_linear; // which its picture was made in
    int8_t keep;      // which it's best kept in (-1: not known yet)
    int node;         // its element (-1: a CSS function's)
    int in, ins;      // its inputs: F's in[] from `in` on, so many
    SvgStr result;
    double area[4];   // x, y, width and height in the element's units
    int sub[4];       // that in pixels, as far as its filter's area goes
    int need[4];      // what of it is needed
    int edges[4];     // where what it takes in ends (a convolution's, a tile's)
    int last;         // the last primitive to take it in (-1: none)
    int readers;      // how many still to take it in
    double k[12];     // its numbers
    double c[4];      // its colour: red, green, blue and alpha, from 0 to 1, in sRGB and not premultiplied
    void *more;       // a convolution's kernel (doubles), a colour matrix (20 doubles), a transfer's tables (4 x 256)
    Img out[2];       // its picture, in sRGB and in linearRGB, as far as either's been asked for
} Prim;

typedef struct F {
    SvgTree *t;
    SvgFilterDraw *d;
    SvgBox box;          // the element's
    SvgView root, view;  // the root's viewport; that of the filter being read
    SvgStr colour;
    double s[6];         // the element's units to the filter's pixels
    Prim *p;
    int n, cap;
    In *in;
    int n_in, cap_in;
    int first;           // the filter being read: its first primitive
    In source;           // what it's given
    int region[4];       // its area in pixels
    double area[4];      // and in units
    bool fractions;      // its primitives' numbers are fractions of the box
    int src_need[4], src_last, src_readers;
    Img src[2];
    bool failed;
    float lin[4096], srgb[4096]; // straight values, in 4095ths, into the other space
} F;

// Rectangles of pixels

static bool none(const int r[4])
{
    return !(r[0] < r[2] && r[1] < r[3]);
}

static void meet(int r[4], const int b[4])
{
    r[0] = RT_MAX(r[0], b[0]), r[1] = RT_MAX(r[1], b[1]), r[2] = RT_MIN(r[2], b[2]), r[3] = RT_MIN(r[3], b[3]);
}

static void join(int r[4], const int b[4])
{
    if (none(b))
        return;
    if (none(r)) {
        memcpy(r, b, 4 * sizeof(int));
        return;
    }
    r[0] = RT_MIN(r[0], b[0]), r[1] = RT_MIN(r[1], b[1]), r[2] = RT_MAX(r[2], b[2]), r[3] = RT_MAX(r[3], b[3]);
}

static int whole(double v, bool up) // v as a whole number, down or up, as far as pixels go
{
    v = RT_CLAMP(v, (double)-FAR_PX, (double)FAR_PX);
    int i = (int)v;
    return up ? i + (v > i) : i - (v < i);
}

// r grown by so much each way (left, top, right, bottom), rounded out
static void grown(int out[4], const int r[4], double l, double t, double right, double b)
{
    if (none(r)) {
        memset(out, 0, 4 * sizeof(int));
        return;
    }
    int o[4] = { whole(r[0] - l, false), whole(r[1] - t, false), whole(r[2] + right, true), whole(r[3] + b, true) };
    memcpy(out, o, sizeof(o));
}

static double count(const int r[4])
{
    return none(r) ? 0 : (double)(r[2] - r[0]) * (double)(r[3] - r[1]);
}

static double below(double v) // the whole number at or under it
{
    double i = (double)(int64_t)RT_CLAMP(v, -1e15, 1e15);
    return i - (v < i);
}

// Pictures

static bool make(Img *m, const int r[4]) // all clear; false: there's no room
{
    m->p = NULL;
    memset(m->r, 0, sizeof(m->r));
    if (none(r))
        return true;
    memcpy(m->r, r, sizeof(m->r));
    m->p = rt_alloc((size_t)(r[2] - r[0]) * (size_t)(r[3] - r[1]) * 4);
    return m->p != NULL;
}

static void let_go(Img *m)
{
    rt_free(m->p);
    *m = (Img) { 0 };
}

static uint8_t *row(const Img *m, int y)
{
    return m->p + (size_t)(y - m->r[1]) * (size_t)(m->r[2] - m->r[0]) * 4;
}

// Its pixels x0 to x1 of row y, clear where it has none
static void fetch(const Img *m, int x0, int x1, int y, uint8_t *to)
{
    memset(to, 0, (size_t)(x1 - x0) * 4);
    if (!m->p || y < m->r[1] || y >= m->r[3])
        return;
    int a = RT_MAX(x0, m->r[0]), b = RT_MIN(x1, m->r[2]);
    if (a < b)
        memcpy(to + (size_t)(a - x0) * 4, row(m, y) + (size_t)(a - m->r[0]) * 4, (size_t)(b - a) * 4);
}

static const uint8_t *pixel(const Img *m, int x, int y)
{
    static const uint8_t clear[4];
    return m->p && x >= m->r[0] && x < m->r[2] && y >= m->r[1] && y < m->r[3] ? row(m, y) + (size_t)(x - m->r[0]) * 4
                                                                              : clear;
}

static uint32_t times(uint32_t a, uint32_t b) // (of 255)
{
    uint32_t v = a * b + 128;
    return (v + (v >> 8)) >> 8;
}

static uint8_t byte(double v) // 0 to 1, as 0 to 255
{
    return (uint8_t)(v > 0 ? v < 1 ? v * 255 + 0.5 : 255 : 0);
}

static bool late(F *f, int y) // (every so many rows)
{
    if (!(y & 15) && !f->failed && f->d->late(f->d))
        f->failed = true;
    return f->failed;
}

// Colour spaces

static double into(double v, bool linear) // a straight value from sRGB into linearRGB, or back
{
    if (linear)
        return v <= 0.04045 ? v / 12.92 : rt_pow((v + 0.055) / 1.055, 2.4);
    return v <= 0.0031308 ? v * 12.92 : 1.055 * rt_pow(v, 1 / 2.4) - 0.055;
}

static void tables(F *f)
{
    for (int i = 0; i < 4096; i++)
        f->lin[i] = (float)into(i / 4095.0, true), f->srgb[i] = (float)into(i / 4095.0, false);
}

static float look_up(const float *t, double v) // a straight value (0 to 1) into the other space, between the table's
{
    v = RT_CLAMP(v, 0.0, 1.0) * 4095;
    int j = (int)v;
    return j >= 4095 ? t[4095] : t[j] + (float)(v - j) * (t[j + 1] - t[j]);
}

static bool convert(F *f, Img *to, const Img *from, bool linear)
{
    if (!make(to, from->r))
        return false;
    const float *t = linear ? f->lin : f->srgb;
    const uint8_t *s = from->p;
    uint8_t *d = to->p;
    for (size_t i = 0, n = (size_t)count(from->r); i < n; i++, s += 4, d += 4) {
        uint32_t a = s[3];
        if (!a)
            continue;
        d[3] = (uint8_t)a;
        double over = 1.0 / a;
        for (int k = 0; k < 3; k++)
            d[k] = (uint8_t)(look_up(t, s[k] * over) * (float)a + 0.5f);
    }
    return true;
}

static void premultiplied(const double c[4], bool linear, uint8_t px[4]) // a colour as a pixel in that space
{
    static const int at[3] = { C_R, C_G, C_B };
    double a = RT_CLAMP(c[3], 0.0, 1.0);
    for (int k = 0; k < 3; k++)
        px[at[k]] = byte((linear ? into(RT_CLAMP(c[k], 0.0, 1.0), true) : c[k]) * a);
    px[C_A] = byte(a);
}

static void flood(const Prim *p, Img *o, bool linear);

// An input, in the space asked for; tmp: for its alpha alone (to be let go)
static const Img *input(F *f, In in, bool linear, Img *tmp)
{
    Img *pair = in.from < 0 ? f->src : f->p[in.from].out;
    int made = in.from < 0 ? 0 : f->p[in.from].made_linear;
    Img *have = &pair[made];
    if (in.alpha) {
        if (!make(tmp, have->r)) {
            f->failed = true;
            return tmp;
        }
        for (size_t i = 0, n = (size_t)count(have->r) * 4; i < n; i += 4)
            tmp->p[i + 3] = have->p[i + 3];
        return tmp;
    }
    if (made == linear || !have->p)
        return have;
    if (!pair[linear].p) {
        const Prim *q = in.from >= 0 ? &f->p[in.from] : NULL;
        if (q && q->kind == FE_FLOOD) { // (made again: its own colour, not one turned and turned back)
            if (make(&pair[linear], have->r))
                flood(q, &pair[linear], linear);
            else
                f->failed = true;
        } else if (!convert(f, &pair[linear], have, linear)) {
            f->failed = true;
        }
    }
    return &pair[linear];
}

// Colours, as CSS writes them

static const char colour_names[] =
    "aliceblue f0f8ff antiquewhite faebd7 aqua 00ffff aquamarine 7fffd4 azure f0ffff beige f5f5dc bisque ffe4c4 black 000000 "
    "blanchedalmond ffebcd blue 0000ff blueviolet 8a2be2 brown a52a2a burlywood deb887 cadetblue 5f9ea0 chartreuse 7fff00 "
    "chocolate d2691e coral ff7f50 cornflowerblue 6495ed cornsilk fff8dc crimson dc143c cyan 00ffff darkblue 00008b "
    "darkcyan 008b8b darkgoldenrod b8860b darkgray a9a9a9 darkgreen 006400 darkgrey a9a9a9 darkkhaki bdb76b "
    "darkmagenta 8b008b darkolivegreen 556b2f darkorange ff8c00 darkorchid 9932cc darkred 8b0000 darksalmon e9967a "
    "darkseagreen 8fbc8f darkslateblue 483d8b darkslategray 2f4f4f darkslategrey 2f4f4f darkturquoise 00ced1 "
    "darkviolet 9400d3 deeppink ff1493 deepskyblue 00bfff dimgray 696969 dimgrey 696969 dodgerblue 1e90ff "
    "firebrick b22222 floralwhite fffaf0 forestgreen 228b22 fuchsia ff00ff gainsboro dcdcdc ghostwhite f8f8ff gold ffd700 "
    "goldenrod daa520 gray 808080 green 008000 greenyellow adff2f grey 808080 honeydew f0fff0 hotpink ff69b4 "
    "indianred cd5c5c indigo 4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lavenderblush fff0f5 lawngreen 7cfc00 "
    "lemonchiffon fffacd lightblue add8e6 lightcoral f08080 lightcyan e0ffff lightgoldenrodyellow fafad2 "
    "lightgray d3d3d3 lightgreen 90ee90 lightgrey d3d3d3 lightpink ffb6c1 lightsalmon ffa07a lightseagreen 20b2aa "
    "lightskyblue 87cefa lightslategray 778899 lightslategrey 778899 lightsteelblue b0c4de lightyellow ffffe0 "
    "lime 00ff00 limegreen 32cd32 linen faf0e6 magenta ff00ff maroon 800000 mediumaquamarine 66cdaa mediumblue 0000cd "
    "mediumorchid ba55d3 mediumpurple 9370db mediumseagreen 3cb371 mediumslateblue 7b68ee mediumspringgreen 00fa9a "
    "mediumturquoise 48d1cc mediumvioletred c71585 midnightblue 191970 mintcream f5fffa mistyrose ffe4e1 "
    "moccasin ffe4b5 navajowhite ffdead navy 000080 oldlace fdf5e6 olive 808000 olivedrab 6b8e23 orange ffa500 "
    "orangered ff4500 orchid da70d6 palegoldenrod eee8aa palegreen 98fb98 paleturquoise afeeee palevioletred db7093 "
    "papayawhip ffefd5 peachpuff ffdab9 peru cd853f pink ffc0cb plum dda0dd powderblue b0e0e6 purple 800080 "
    "rebeccapurple 663399 red ff0000 rosybrown bc8f8f royalblue 4169e1 saddlebrown 8b4513 salmon fa8072 "
    "sandybrown f4a460 seagreen 2e8b57 seashell fff5ee sienna a0522d silver c0c0c0 skyblue 87ceeb slateblue 6a5acd "
    "slategray 708090 slategrey 708090 snow fffafa springgreen 00ff7f steelblue 4682b4 tan d2b48c teal 008080 "
    "thistle d8bfd8 tomato ff6347 turquoise 40e0d0 violet ee82ee wheat f5deb3 white ffffff whitesmoke f5f5f5 "
    "yellow ffff00 yellowgreen 9acd32 ";

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

static bool angle(const char **p, const char *end, double *v) // in degrees; false: there's none
{
    if (!svg_number(p, end, v))
        return false;
    const char *u = *p;
    while (*p < end && (**p | 32) >= 'a' && (**p | 32) <= 'z')
        ++*p;
    size_t n = (size_t)(*p - u);
    *v *= str_is(u, n, "rad") ? 180 / RT_PI : str_is(u, n, "grad") ? 0.9 : str_is(u, n, "turn") ? 360 : 1;
    return true;
}

static double hue_part(double m1, double m2, double h)
{
    h -= below(h);
    return h * 6 < 1 ? m1 + (m2 - m1) * h * 6 : h * 2 < 1 ? m2 : h * 3 < 2 ? m1 + (m2 - m1) * (2 / 3.0 - h) * 6 : m1;
}

// rgb(), rgba(), hsl() and hsla(): their numbers, after the name's '('
static bool colour_function(const char *name, size_t name_n, const char *s, const char *end, double c[4])
{
    bool hsl = str_is(name, name_n, "hsl") || str_is(name, name_n, "hsla");
    if (!hsl && !str_is(name, name_n, "rgb") && !str_is(name, name_n, "rgba"))
        return false;
    double v[4] = { 0, 0, 0, 1 };
    bool percent[4] = { 0 };
    int n = 0;
    for (; n < 4; n++) {
        while (s < end && (svg_separator(*s) || *s == '/'))
            s++;
        if (s >= end || !(hsl && !n ? angle(&s, end, &v[n]) : svg_number(&s, end, &v[n])))
            break;
        if ((percent[n] = s < end && *s == '%'))
            s++;
    }
    while (s < end && svg_separator(*s))
        s++;
    if (n < 3 || s < end)
        return false;
    c[3] = RT_CLAMP(percent[3] ? v[3] / 100 : v[3], 0.0, 1.0);
    if (!hsl) {
        for (int k = 0; k < 3; k++)
            c[k] = RT_CLAMP(percent[k] ? v[k] / 100 : v[k] / 255, 0.0, 1.0);
        return true;
    }
    double h = v[0] / 360, sat = RT_CLAMP(v[1] / 100, 0.0, 1.0), l = RT_CLAMP(v[2] / 100, 0.0, 1.0);
    double m2 = l <= 0.5 ? l * (sat + 1) : l + sat - l * sat, m1 = l * 2 - m2;
    c[0] = hue_part(m1, m2, h + 1 / 3.0), c[1] = hue_part(m1, m2, h), c[2] = hue_part(m1, m2, h - 1 / 3.0);
    return true;
}

// A colour: red, green, blue and alpha from 0 to 1; current: what currentColor is. false: it isn't one
static bool colour_of(SvgStr v, SvgStr current, double c[4], int deep)
{
    const char *s = v.s;
    size_t n = v.n;
    str_trim(&s, &n);
    c[0] = c[1] = c[2] = 0, c[3] = 1;
    if (!n)
        return false;
    if (str_is(s, n, "currentcolor")) {
        if (deep < 2 && colour_of(current, (SvgStr) { NULL, 0 }, c, deep + 1))
            return true;
        c[0] = c[1] = c[2] = 0, c[3] = 1;
        return true;
    }
    if (str_is(s, n, "transparent")) {
        c[3] = 0;
        return true;
    }
    if (*s == '#') {
        int d[8], k = 0;
        for (size_t i = 1; i < n; i++)
            if (k == 8 || (d[k++] = hex(s[i])) < 0)
                return false;
        if (k != 3 && k != 4 && k != 6 && k != 8)
            return false;
        for (int i = 0; i < 4; i++)
            if (k <= 4)
                c[i] = i < k ? d[i] * 17 / 255.0 : 1;
            else
                c[i] = 2 * i < k ? (d[2 * i] * 16 + d[2 * i + 1]) / 255.0 : 1;
        return true;
    }
    for (size_t i = 0; i < n; i++)
        if (s[i] == '(')
            return s[n - 1] == ')' && colour_function(s, i, s + i + 1, s + n - 1, c);
    for (const char *p = colour_names; *p;) {
        const char *name = p;
        while (*p != ' ')
            p++;
        size_t k = (size_t)(p - name), i = 0;
        for (; i < n && i < k && (s[i] | 32) == name[i]; i++)
            ;
        if (i == n && i == k) {
            for (int j = 0; j < 3; j++)
                c[j] = (hex(p[1 + 2 * j]) * 16 + hex(p[2 + 2 * j])) / 255.0;
            return true;
        }
        p += 8;
    }
    return false;
}

// Reading a filter

static bool named(const SvgTree *t, int node, const char *name)
{
    const SvgNode *n = &t->node[node];
    Xml x = { .name = n->name, .name_len = n->name_n, .attrs = n->attrs, .attrs_end = n->attrs_end, .opens = true };
    return xml_is(&x, name);
}

static SvgStr attr(const F *f, int node, const char *name) // n 0: there's none
{
    SvgStr v;
    svg_attr(f->t, node, name, &v);
    str_trim(&v.s, &v.n);
    return v;
}

static bool is(SvgStr v, const char *what) // (as it's written)
{
    return v.n == rt_strlen(what) && !memcmp(v.s, what, v.n);
}

// Numbers, spaces or commas between them: how many there are (those after `most` aren't kept). -1: something else is there
static int numbers(SvgStr v, double *out, int most)
{
    const char *p = v.s, *end = v.s + v.n;
    for (int n = 0;; n++) {
        while (p < end && svg_separator(*p))
            p++;
        double x;
        if (p >= end)
            return n;
        if (!svg_number(&p, end, &x))
            return -1;
        if (n < most)
            out[n] = x;
    }
}

static double number(const F *f, int node, const char *name, double otherwise)
{
    double v;
    return numbers(attr(f, node, name), &v, 1) == 1 ? v : otherwise;
}

// One number or two (the second as the first if there's none); false: there's neither, or something else (v as it was)
static bool pair(const F *f, int node, const char *name, double v[2])
{
    double got[2];
    int n = numbers(attr(f, node, name), got, 2);
    if (n != 1 && n != 2)
        return false;
    v[0] = got[0], v[1] = n == 2 ? got[1] : got[0];
    return true;
}

// A primitive's length across and down, as pixels; a place as pixels
static double across(const F *f, double v)
{
    return v * (f->fractions ? f->box.x1 - f->box.x0 : 1) * f->s[0];
}

static double down(const F *f, double v)
{
    return v * (f->fractions ? f->box.y1 - f->box.y0 : 1) * f->s[3];
}

static double at_x(const F *f, double v)
{
    return f->s[0] * (f->fractions ? f->box.x0 + v * (f->box.x1 - f->box.x0) : v) + f->s[4];
}

static double at_y(const F *f, double v)
{
    return f->s[3] * (f->fractions ? f->box.y0 + v * (f->box.y1 - f->box.y0) : v) + f->s[5];
}

static double at_z(const F *f, double v)
{
    double w = f->box.x1 - f->box.x0, h = f->box.y1 - f->box.y0;
    return v * (f->fractions ? rt_sqrt((w * w + h * h) / 2) : 1) * rt_sqrt(f->s[0] * f->s[3]);
}

// x, y, width and height, rounded out (or in: a tile's, as Edge has it)
static void to_pixels(const F *f, const double a[4], bool in, int r[4])
{
    double e = in ? -1e-4 : 1e-4;
    memset(r, 0, 4 * sizeof(int));
    if (!(a[2] > 0 && a[3] > 0))
        return;
    r[0] = whole(f->s[0] * a[0] + f->s[4] + e, in), r[1] = whole(f->s[3] * a[1] + f->s[5] + e, in);
    r[2] = whole(f->s[0] * (a[0] + a[2]) + f->s[4] - e, !in);
    r[3] = whole(f->s[3] * (a[1] + a[3]) + f->s[5] - e, !in);
}

// x, y, width and height as an element gives them, as fractions of the box or lengths; what it doesn't give stays
static void area_of(const F *f, int node, bool fractions, double a[4])
{
    static const char *const names[4] = { "x", "y", "width", "height" };
    static const SvgView one = { 1, 1 };
    double size[2] = { f->box.x1 - f->box.x0, f->box.y1 - f->box.y0 }, start[2] = { f->box.x0, f->box.y0 };
    for (int k = 0; k < 4; k++) {
        SvgStr v;
        if (!svg_attr(f->t, node, names[k], &v))
            continue;
        const SvgView *of = fractions ? &one : &f->view;
        double x = k & 1 ? svg_down(of, v, 1e300) : svg_across(of, v, 1e300);
        if (x == 1e300)
            continue;
        a[k] = !fractions ? x : k < 2 ? start[k] + x * size[k] : x * size[k & 1];
    }
}

static Prim *push(F *f)
{
    if (f->n == f->cap) {
        int cap = f->cap * 2 + 16;
        Prim *p = cap <= PRIMS_MOST ? rt_realloc(f->p, (size_t)cap * sizeof(Prim)) : NULL;
        if (!p) {
            f->failed = true;
            return NULL;
        }
        f->p = p, f->cap = cap;
    }
    Prim *p = &f->p[f->n++];
    memset(p, 0, sizeof(*p));
    p->last = -1;
    return p;
}

static void add_in(F *f, In in)
{
    if (f->n_in == f->cap_in) {
        int cap = f->cap_in * 2 + 16;
        In *more = cap <= 16 * PRIMS_MOST ? rt_realloc(f->in, (size_t)cap * sizeof(In)) : NULL;
        if (!more) {
            f->failed = true;
            return;
        }
        f->in = more, f->cap_in = cap;
    }
    f->in[f->n_in++] = in;
}

// What an in or in2 names, before the primitive it's of is added
static In named_in(const F *f, SvgStr v)
{
    In before = f->n > f->first ? (In) { f->n - 1, false } : f->source;
    if (!v.n)
        return before;
    if (is(v, "SourceGraphic") || is(v, "BackgroundImage") || is(v, "FillPaint") || is(v, "StrokePaint"))
        return f->source;
    if (is(v, "SourceAlpha") || is(v, "BackgroundAlpha"))
        return (In) { f->source.from, true };
    for (int i = f->n - 1; i >= f->first; i--)
        if (f->p[i].result.n == v.n && !memcmp(f->p[i].result.s, v.s, v.n))
            return (In) { i, false };
    return before;
}

static int which_of(SvgStr v, const char *const *names, int n, int otherwise)
{
    for (int k = 0; k < n; k++)
        if (is(v, names[k]))
            return k;
    return otherwise;
}

static void identity(double m[20])
{
    memset(m, 0, 20 * sizeof(double));
    m[0] = m[6] = m[12] = m[18] = 1;
}

// A colour matrix's first three rows, from three times three numbers
static void rows(double m[20], const double v[9])
{
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            m[r * 5 + c] = v[r * 3 + c];
}

static void saturate(double m[20], double s)
{
    const double v[9] = { 0.213 + 0.787 * s, 0.715 - 0.715 * s, 0.072 - 0.072 * s,
                          0.213 - 0.213 * s, 0.715 + 0.285 * s, 0.072 - 0.072 * s,
                          0.213 - 0.213 * s, 0.715 - 0.715 * s, 0.072 + 0.928 * s };
    rows(m, v);
}

static void hue_rotate(double m[20], double degrees)
{
    double c = rt_cos(degrees * RT_PI / 180), s = rt_sin(degrees * RT_PI / 180);
    const double v[9] = { 0.213 + c * 0.787 - s * 0.213, 0.715 - c * 0.715 - s * 0.715, 0.072 - c * 0.072 + s * 0.928,
                          0.213 - c * 0.213 + s * 0.143, 0.715 + c * 0.285 + s * 0.140, 0.072 - c * 0.072 - s * 0.283,
                          0.213 - c * 0.213 - s * 0.787, 0.715 - c * 0.715 + s * 0.715, 0.072 + c * 0.928 + s * 0.072 };
    rows(m, v);
}

enum { TF_IDENTITY, TF_TABLE, TF_DISCRETE, TF_LINEAR, TF_GAMMA };

// A transfer function as a table of straight values; k: slope, intercept, amplitude, exponent, offset
static void transfer_table(uint8_t t[256], int type, const double *v, int n, const double k[5])
{
    for (int i = 0; i < 256; i++) {
        double c = i / 255.0, o = c;
        if (type == TF_TABLE && n == 1) {
            o = v[0];
        } else if (type == TF_TABLE && n > 1) {
            int at = (int)(c * (n - 1));
            o = at >= n - 1 ? v[n - 1] : v[at] + (c - (double)at / (n - 1)) * (n - 1) * (v[at + 1] - v[at]);
        } else if (type == TF_DISCRETE && n > 0) {
            o = v[RT_MIN((int)(c * n), n - 1)];
        } else if (type == TF_LINEAR) {
            o = k[0] * c + k[1];
        } else if (type == TF_GAMMA) {
            o = k[2] * (c > 0 ? rt_pow(c, k[3]) : k[3] == 0) + k[4];
        }
        t[i] = byte(o);
    }
}

static uint8_t *identity_tables(void)
{
    uint8_t *t = rt_alloc(4 * 256);
    for (int i = 0; t && i < 4 * 256; i++)
        t[i] = (uint8_t)i;
    return t;
}

static bool transfer_of(F *f, Prim *p)
{
    static const char *const funcs[4] = { "feFuncB", "feFuncG", "feFuncR", "feFuncA" }; // (as pixels have them)
    static const char *const types[5] = { "identity", "table", "discrete", "linear", "gamma" };
    static const char *const names[5] = { "slope", "intercept", "amplitude", "exponent", "offset" };
    static const double usual[5] = { 1, 0, 1, 1, 0 };
    uint8_t *t = p->more = identity_tables();
    if (!t)
        return f->failed = true, false;
    for (int i = f->t->node[p->node].child; i >= 0; i = f->t->node[i].next) {
        int c = 0;
        while (c < 4 && !named(f->t, i, funcs[c]))
            c++;
        if (c == 4)
            continue;
        double k[5], v[256];
        for (int j = 0; j < 5; j++)
            k[j] = number(f, i, names[j], usual[j]);
        int n = numbers(attr(f, i, "tableValues"), v, 256);
        transfer_table(t + c * 256, which_of(attr(f, i, "type"), types, 5, TF_IDENTITY), v, RT_CLAMP(n, 0, 256), k);
    }
    return true;
}

static bool matrix_of(F *f, Prim *p)
{
    static const char *const types[4] = { "matrix", "saturate", "hueRotate", "luminanceToAlpha" };
    double *m = p->more = rt_alloc(20 * sizeof(double)), v[20];
    if (!m)
        return f->failed = true, false;
    identity(m);
    SvgStr type = attr(f, p->node, "type");
    int kind = type.n ? which_of(type, types, 4, -1) : 0, n = numbers(attr(f, p->node, "values"), v, 20);
    if (kind == 0 && n == 20)
        memcpy(m, v, sizeof(v));
    else if (kind == 1)
        saturate(m, n == 1 ? v[0] : 1);
    else if (kind == 2)
        hue_rotate(m, n == 1 ? v[0] : 0);
    else if (kind == 3)
        memset(m, 0, 20 * sizeof(double)), m[15] = 0.2125, m[16] = 0.7154, m[17] = 0.0721;
    return true;
}

static bool convolve_of(F *f, Prim *p)
{
    double o[2] = { 3, 3 };
    if (attr(f, p->node, "order").n && !pair(f, p->node, "order", o))
        return false;
    int ox = (int)RT_CLAMP(o[0], -1.0, 1e6), oy = (int)RT_CLAMP(o[1], -1.0, 1e6);
    if (ox < 1 || oy < 1 || ox * oy > KERNEL_MOST)
        return false;
    double *k = p->more = rt_alloc((size_t)(ox * oy) * sizeof(double)), sum = 0;
    if (!k)
        return f->failed = true, false;
    if (numbers(attr(f, p->node, "kernelMatrix"), k, ox * oy) != ox * oy)
        return false;
    for (int i = 0; i < ox * oy; i++)
        sum += k[i];
    double divisor = number(f, p->node, "divisor", 0);
    int tx = (int)RT_CLAMP(number(f, p->node, "targetX", ox / 2), -1.0, 1e6);
    int ty = (int)RT_CLAMP(number(f, p->node, "targetY", oy / 2), -1.0, 1e6);
    if (tx < 0 || tx >= ox || ty < 0 || ty >= oy)
        return false;
    SvgStr edge = attr(f, p->node, "edgeMode");
    p->mode = is(edge, "wrap") ? 1 : is(edge, "none") ? 2 : 0;
    p->k[0] = ox, p->k[1] = oy, p->k[2] = tx, p->k[3] = ty;
    p->k[4] = divisor != 0 ? divisor : sum != 0 ? sum : 1;
    p->k[5] = number(f, p->node, "bias", 0);
    p->k[6] = is(attr(f, p->node, "preserveAlpha"), "true");
    return true;
}

enum { LIGHT_NONE, LIGHT_DISTANT, LIGHT_POINT, LIGHT_SPOT };

static void lighting_of(F *f, Prim *p, const SvgLook *look)
{
    const SvgTree *t = f->t;
    int node = p->node;
    p->k[0] = number(f, node, "surfaceScale", 1) * rt_sqrt(f->s[0] * f->s[3]); // (heights in pixels, as lights are)
    p->k[1] = RT_MAX(number(f, node, p->kind == FE_DIFFUSE ? "diffuseConstant" : "specularConstant", 1), 0.0);
    p->k[2] = RT_CLAMP(number(f, node, "specularExponent", 1), 1.0, 128.0);
    if (!colour_of(look->v[P_LIGHTING], look->v[P_COLOR], p->c, 0))
        p->c[0] = p->c[1] = p->c[2] = p->c[3] = 1;
    for (int i = t->node[node].child; i >= 0; i = t->node[i].next) {
        if (named(t, i, "feDistantLight")) {
            double az = number(f, i, "azimuth", 0) * RT_PI / 180, el = number(f, i, "elevation", 0) * RT_PI / 180;
            p->mode = LIGHT_DISTANT;
            p->k[3] = rt_cos(az) * rt_cos(el), p->k[4] = rt_sin(az) * rt_cos(el), p->k[5] = rt_sin(el);
            return;
        }
        bool spot = named(t, i, "feSpotLight");
        if (!spot && !named(t, i, "fePointLight"))
            continue;
        p->mode = spot ? LIGHT_SPOT : LIGHT_POINT;
        p->k[3] = at_x(f, number(f, i, "x", 0)), p->k[4] = at_y(f, number(f, i, "y", 0)), p->k[5] = at_z(f, number(f, i, "z", 0));
        if (spot) {
            double s[3] = { at_x(f, number(f, i, "pointsAtX", 0)) - p->k[3], at_y(f, number(f, i, "pointsAtY", 0)) - p->k[4],
                            at_z(f, number(f, i, "pointsAtZ", 0)) - p->k[5] };
            double l = rt_sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
            for (int k = 0; k < 3; k++)
                p->k[6 + k] = l > 0 ? s[k] / l : 0;
            p->k[9] = RT_CLAMP(number(f, i, "specularExponent", 1), 1.0, 128.0); // (as Edge has it)
            double cone = number(f, i, "limitingConeAngle", 1e300);
            p->k[11] = cone != 1e300;
            p->k[10] = p->k[11] ? rt_cos(RT_MIN(cone < 0 ? -cone : cone, 180.0) * RT_PI / 180) : -1;
        }
        return;
    }
}

// Its numbers; false: they're wrong, and the element isn't drawn
static bool settle(F *f, Prim *p, const SvgLook *look)
{
    static const char *const modes[16] = { "normal", "multiply", "screen", "darken", "lighten", "overlay", "color-dodge",
                                           "color-burn", "hard-light", "soft-light", "difference", "exclusion", "hue",
                                           "saturation", "color", "luminosity" };
    static const char *const operators[7] = { "over", "in", "out", "atop", "xor", "arithmetic", "lighter" };
    static const char *const channels[4] = { "B", "G", "R", "A" };
    int node = p->node;
    double v[2] = { 0, 0 };
    switch (p->kind) {
    case FE_BLEND:
        p->mode = (uint8_t)which_of(attr(f, node, "mode"), modes, 16, 0);
        return true;
    case FE_MATRIX:
        return matrix_of(f, p);
    case FE_TRANSFER:
        return transfer_of(f, p);
    case FE_COMPOSITE:
        p->mode = (uint8_t)which_of(attr(f, node, "operator"), operators, 7, 0);
        for (int k = 0; k < 4; k++)
            p->k[k] = number(f, node, (const char *[]) { "k1", "k2", "k3", "k4" }[k], 0);
        return true;
    case FE_CONVOLVE:
        return convolve_of(f, p);
    case FE_DIFFUSE:
    case FE_SPECULAR:
        lighting_of(f, p, look);
        return true;
    case FE_DISPLACE:
        p->k[0] = across(f, number(f, node, "scale", 0)); // (a fraction of the box's width, either way, as in Edge)
        p->k[1] = p->k[0] / f->s[0] * f->s[3];
        p->mode = (uint8_t)(which_of(attr(f, node, "xChannelSelector"), channels, 4, C_A)
                            | which_of(attr(f, node, "yChannelSelector"), channels, 4, C_A) << 2);
        return true;
    case FE_SHADOW:
    case FE_FLOOD:
        if (!colour_of(look->v[P_FLOOD], look->v[P_COLOR], p->c, 0))
            p->c[0] = p->c[1] = p->c[2] = 0, p->c[3] = 1;
        p->c[3] *= svg_opacity(look, P_FLOOD_OPACITY);
        if (p->kind == FE_FLOOD)
            return true;
        v[0] = v[1] = 2;
        pair(f, node, "stdDeviation", v);
        p->k[0] = across(f, number(f, node, "dx", 2)), p->k[1] = down(f, number(f, node, "dy", 2));
        p->k[2] = across(f, RT_MAX(v[0], 0.0)), p->k[3] = down(f, RT_MAX(v[1], 0.0));
        return true;
    case FE_BLUR:
        pair(f, node, "stdDeviation", v);
        p->k[0] = across(f, RT_MAX(v[0], 0.0)), p->k[1] = down(f, RT_MAX(v[1], 0.0));
        return true;
    case FE_MORPH:
        pair(f, node, "radius", v);
        p->mode = is(attr(f, node, "operator"), "dilate");
        p->k[0] = (int)(RT_MIN(across(f, RT_MAX(v[0], 0.0)), 1e6) + 0.5), p->k[1] = (int)(RT_MIN(down(f, RT_MAX(v[1], 0.0)), 1e6) + 0.5);
        return true;
    case FE_OFFSET:
        p->k[0] = across(f, number(f, node, "dx", 0)), p->k[1] = down(f, number(f, node, "dy", 0));
        return true;
    case FE_TURBULENCE:
        pair(f, node, "baseFrequency", v);
        p->k[0] = v[0], p->k[1] = v[1];
        p->k[2] = RT_CLAMP(number(f, node, "numOctaves", 1), 0.0, 1e6);
        p->k[3] = RT_CLAMP(number(f, node, "seed", 0), -2e9, 2e9);
        p->mode = is(attr(f, node, "stitchTiles"), "stitch") | is(attr(f, node, "type"), "fractalNoise") << 1;
        return true;
    default:
        return true;
    }
}

static bool in_srgb(SvgStr v) // color-interpolation-filters: sRGB, or auto (which Edge takes as sRGB)
{
    return v.n && (str_is(v.s, v.n, "srgb") || str_is(v.s, v.n, "auto"));
}

static bool add_prim(F *f, int node, int kind)
{
    SvgTree *t = f->t;
    int from = f->n_in;
    if (kind == FE_MERGE) {
        for (int i = t->node[node].child; i >= 0; i = t->node[i].next)
            if (named(t, i, "feMergeNode"))
                add_in(f, named_in(f, attr(f, i, "in")));
    } else if (kind != FE_FLOOD && kind != FE_IMAGE && kind != FE_TURBULENCE) {
        add_in(f, named_in(f, attr(f, node, "in")));
        if (kind == FE_BLEND || kind == FE_COMPOSITE || kind == FE_DISPLACE)
            add_in(f, named_in(f, attr(f, node, "in2")));
    }
    double a[4];
    bool standard = kind == FE_TILE || f->n_in == from;
    SvgBox all = { 0 };
    for (int i = from; i < f->n_in && !standard; i++) {
        In in = f->in[i];
        standard = in.from < f->first;
        if (!standard) {
            const double *b = f->p[in.from].area;
            SvgBox one = { b[0], b[1], b[0] + b[2], b[1] + b[3], true };
            svg_box_map(&all, &one, (const double[6]) { 1, 0, 0, 1, 0, 0 });
        }
    }
    if (standard)
        memcpy(a, f->area, sizeof(a));
    else
        a[0] = all.x0, a[1] = all.y0, a[2] = all.x1 - all.x0, a[3] = all.y1 - all.y0;
    area_of(f, node, f->fractions, a);
    In first_in = f->n_in > from ? f->in[from] : (In) { -1, false };
    Prim *p = push(f);
    if (!p || f->failed)
        return false;
    p->kind = (uint8_t)kind, p->node = node, p->in = from, p->ins = f->n_in - from;
    p->result = attr(f, node, "result");
    memcpy(p->area, a, sizeof(a));
    to_pixels(f, a, false, p->sub);
    meet(p->sub, f->region);
    memcpy(p->edges, first_in.from >= f->first ? f->p[first_in.from].sub : f->region, sizeof(p->edges));
    if (kind == FE_TILE && first_in.from >= f->first) {
        to_pixels(f, f->p[first_in.from].area, true, p->edges);
        meet(p->edges, f->p[first_in.from].sub);
    }
    SvgLook look;
    svg_look_at(t, node, &look);
    // (a flood's colour and an image are sRGB, and so is what's made of them alone, as Edge has it, whichever space is
    // asked for: that shows in a CSS function after it, which works in the space it's given)
    p->linear = kind != FE_FLOOD && kind != FE_IMAGE && !in_srgb(look.v[P_FILTER_MIXING]);
    return settle(f, p, &look);
}

// The filter `node`, given `source`: its primitives added; false: the element isn't drawn
static bool add_filter(F *f, int node, In source)
{
    SvgTree *t = f->t;
    f->view = f->root;
    svg_view_at(t, node, &f->view);
    bool user = is(attr(f, node, "filterUnits"), "userSpaceOnUse");
    f->fractions = is(attr(f, node, "primitiveUnits"), "objectBoundingBox");
    double w = f->box.x1 - f->box.x0, h = f->box.y1 - f->box.y0;
    if ((!user || f->fractions) && !(f->box.any && w > 0 && h > 0)) // (a fraction of nothing)
        return false;
    double a[4] = { -0.1 * f->view.w, -0.1 * f->view.h, 1.2 * f->view.w, 1.2 * f->view.h };
    if (!user)
        a[0] = f->box.x0 - 0.1 * w, a[1] = f->box.y0 - 0.1 * h, a[2] = 1.2 * w, a[3] = 1.2 * h;
    area_of(f, node, !user, a);
    if (!(a[2] > 0 && a[3] > 0))
        return false;
    memcpy(f->area, a, sizeof(a));
    to_pixels(f, a, false, f->region);
    f->first = f->n, f->source = source;
    for (int i = t->node[node].child; i >= 0 && !f->failed; i = t->node[i].next)
        for (int k = 0; k < FE_KINDS; k++)
            if (named(t, i, kinds[k])) {
                if (!add_prim(f, i, k))
                    return false;
                break;
            }
    return f->n > f->first && !f->failed;
}

// CSS's functions

// An amount: a number or a percentage, not less than nothing; none at all: `otherwise`
static bool amount(const char *s, const char *end, double otherwise, double *v)
{
    *v = otherwise;
    if (s == end)
        return true;
    if (!svg_number(&s, end, v))
        return false;
    if (s < end && *s == '%')
        *v /= 100, s++;
    return s == end && *v >= 0;
}

static bool css_length(const char *s, const char *end, double *v)
{
    return svg_length(&s, end, 16, 16, 0, v) && s == end;
}

// drop-shadow(): a colour, perhaps, and two or three lengths
static bool shadow_of(F *f, Prim *p, const char *s, const char *end)
{
    double l[3] = { 0, 0, 0 };
    int lengths = 0;
    bool coloured = false;
    while (s < end) {
        while (s < end && svg_separator(*s))
            s++;
        const char *word = s;
        for (int deep = 0; s < end && (deep || !svg_separator(*s)); s++)
            deep += *s == '(' ? 1 : *s == ')' ? -1 : 0;
        if (word == s)
            break;
        if ((*word >= '0' && *word <= '9') || *word == '-' || *word == '+' || *word == '.') {
            if (lengths == 3 || !css_length(word, s, &l[lengths]))
                return false;
            lengths++;
        } else if (coloured || !colour_of((SvgStr) { word, (size_t)(s - word) }, f->colour, p->c, 0)) {
            return false;
        } else {
            coloured = true;
        }
    }
    if (lengths < 2 || l[2] < 0)
        return false;
    if (!coloured && !colour_of(f->colour, (SvgStr) { NULL, 0 }, p->c, 0))
        p->c[0] = p->c[1] = p->c[2] = 0, p->c[3] = 1;
    p->kind = FE_SHADOW;
    p->k[0] = l[0] * f->s[0], p->k[1] = l[1] * f->s[3], p->k[2] = l[2] * f->s[0], p->k[3] = l[2] * f->s[3];
    return true;
}

// A CSS filter function, given `source`; false: it isn't one as CSS writes it
static bool add_function(F *f, const char *name, size_t name_n, const char *s, const char *end, In source)
{
    enum { BLUR, BRIGHTNESS, CONTRAST, DROP_SHADOW, GRAYSCALE, HUE_ROTATE, INVERT, OPACITY, SATURATE, SEPIA, FUNCTIONS };
    static const char *const names[FUNCTIONS] = { "blur", "brightness", "contrast", "drop-shadow", "grayscale",
                                                  "hue-rotate", "invert", "opacity", "saturate", "sepia" };
    int kind = 0;
    while (kind < FUNCTIONS && !str_is(name, name_n, names[kind]))
        kind++;
    size_t n = (size_t)(end - s);
    str_trim(&s, &n);
    end = s + n;
    double a = 0;
    if (kind == FUNCTIONS)
        return false;
    if (kind == BLUR ? n && (!css_length(s, end, &a) || a < 0)
                     : kind == HUE_ROTATE ? n && (!angle(&s, end, &a) || s != end)
                                          : kind != DROP_SHADOW && !amount(s, end, 1, &a))
        return false;
    Prim *p = push(f);
    if (!p)
        return false;
    add_in(f, source);
    p->in = f->n_in - 1, p->ins = 1, p->node = -1, p->as_given = true;
    p->sub[0] = p->sub[1] = -FAR_PX, p->sub[2] = p->sub[3] = FAR_PX;
    if (kind == DROP_SHADOW)
        return shadow_of(f, p, s, end);
    if (kind == BLUR) {
        p->kind = FE_BLUR, p->k[0] = a * f->s[0], p->k[1] = a * f->s[3];
        return true;
    }
    if (kind == GRAYSCALE || kind == INVERT || kind == OPACITY || kind == SEPIA)
        a = RT_MIN(a, 1.0);
    double *m = p->more = rt_alloc(20 * sizeof(double)), g = 1 - a;
    if (!m)
        return f->failed = true, false;
    identity(m);
    if (kind == BRIGHTNESS || kind == CONTRAST || kind == INVERT) { // (each colour by itself, along a straight line)
        for (int r = 0; r < 3; r++)
            m[r * 5 + r] = kind == INVERT ? 1 - 2 * a : a, m[r * 5 + 4] = kind == INVERT ? a : kind == CONTRAST ? 0.5 - 0.5 * a : 0;
    } else if (kind == OPACITY) {
        m[18] = a;
    } else if (kind == SATURATE) {
        saturate(m, a);
    } else if (kind == HUE_ROTATE) {
        hue_rotate(m, a);
    } else if (kind == GRAYSCALE) {
        const double v[9] = { 0.2126 + 0.7874 * g, 0.7152 - 0.7152 * g, 0.0722 - 0.0722 * g,
                              0.2126 - 0.2126 * g, 0.7152 + 0.2848 * g, 0.0722 - 0.0722 * g,
                              0.2126 - 0.2126 * g, 0.7152 - 0.7152 * g, 0.0722 + 0.9278 * g };
        rows(m, v);
    } else {
        const double v[9] = { 0.393 + 0.607 * g, 0.769 - 0.769 * g, 0.189 - 0.189 * g,
                              0.349 - 0.349 * g, 0.686 + 0.314 * g, 0.168 - 0.168 * g,
                              0.272 - 0.272 * g, 0.534 - 0.534 * g, 0.131 + 0.869 * g };
        rows(m, v);
    }
    p->kind = FE_MATRIX;
    return true;
}

// The filter property: its filters and functions, one after another
static int read(F *f, SvgStr v)
{
    const char *s = v.s, *end = v.s + v.n;
    In source = { -1, false };
    for (bool any = false;; any = true) {
        while (s < end && svg_separator(*s))
            s++;
        if (s >= end)
            return any ? SVG_FILTERED : SVG_UNFILTERED;
        const char *name = s;
        while (s < end && *s != '(' && !svg_separator(*s))
            s++;
        if (s >= end || *s != '(')
            return SVG_UNFILTERED;
        size_t name_n = (size_t)(s - name);
        const char *args = ++s;
        int deep = 1;
        while (s < end && deep)
            deep += *s == '(' ? 1 : *s == ')' ? -1 : 0, s++;
        if (deep)
            return SVG_UNFILTERED;
        if (str_is(name, name_n, "url")) {
            int node = svg_by_url(f->t, (SvgStr) { name, (size_t)(s - name) }, NULL);
            if (node < 0 || f->t->node[node].kind != EL_FILTER)
                return SVG_UNFILTERED;
            if (!add_filter(f, node, source))
                return f->failed ? SVG_FILTER_FAILED : SVG_FILTER_HIDES;
        } else if (!add_function(f, name, name_n, args, s - 1, source)) {
            return f->failed ? SVG_FILTER_FAILED : SVG_UNFILTERED;
        }
        if (f->failed)
            return SVG_FILTER_FAILED;
        source = (In) { f->n - 1, false };
    }
}

// Blurs

typedef struct Boxes { // three boxes, each so many pixels to the left and right
    int l[3], r[3];
} Boxes;

static Boxes boxes(double s)
{
    Boxes b;
    int d = (int)(RT_MIN(s, 1e6) * 3 * rt_sqrt(2 * RT_PI) / 4 + 0.5);
    for (int k = 0; k < 3; k++)
        b.l[k] = b.r[k] = (d - 1) / 2;
    if (!(d & 1)) // (two boxes off the middle by half a pixel, each way, and one a pixel larger)
        b.l[0] = d / 2, b.r[0] = d / 2 - 1, b.l[1] = d / 2 - 1, b.r[1] = d / 2, b.l[2] = b.r[2] = d / 2;
    return b;
}

static int reach_of(double s) // how far a blur of deviation s takes in, each way
{
    if (!(s > 0))
        return 0;
    if (s < 2)
        return (int)(3 * s) + 1;
    Boxes b = boxes(s);
    return RT_MAX(b.l[0] + b.l[1] + b.l[2], b.r[0] + b.r[1] + b.r[2]);
}

static int kernel(double s, float k[16]) // a Gaussian's weights, from its middle out: its radius
{
    int r = RT_MIN((int)(3 * s) + 1, 15);
    double w[16], sum = 0;
    for (int i = 0; i <= r; i++)
        w[i] = rt_exp2(-i * i / (2 * s * s) * 1.4426950408889634), sum += i ? 2 * w[i] : w[i];
    for (int i = 0; i <= r; i++)
        k[i] = (float)(w[i] / sum);
    return r;
}

// A line of n pixels (four channels each, as whole numbers) through a box, l to the left and r to the right, from in to out
static void box(const int *in, int *out, int n, int l, int r)
{
    int d = l + r + 1;
    for (int c = 0; c < 4; c++) {
        int sum = 0;
        for (int j = 0; j <= r && j < n; j++)
            sum += in[j * 4 + c];
        for (int i = 0; i < n; i++) {
            out[i * 4 + c] = (sum + d / 2) / d;
            if (i + r + 1 < n)
                sum += in[(i + r + 1) * 4 + c];
            if (i - l >= 0)
                sum -= in[(i - l) * 4 + c];
        }
    }
}

static void blur_line(int *v, int *w, int n, double s, const float *k, int radius) // in v; w as large
{
    if (s < 2) {
        for (int i = 0; i < n; i++)
            for (int c = 0; c < 4; c++) {
                float sum = 0;
                for (int j = RT_MAX(-radius, -i); j <= radius && i + j < n; j++)
                    sum += (float)v[(i + j) * 4 + c] * k[j < 0 ? -j : j];
                w[i * 4 + c] = RT_MIN((int)(sum + 0.5f), 255);
            }
    } else {
        Boxes b = boxes(s);
        box(v, w, n, b.l[0], b.r[0]);
        box(w, v, n, b.l[1], b.r[1]);
        box(v, w, n, b.l[2], b.r[2]);
    }
    memcpy(v, w, (size_t)n * 4 * sizeof(int));
}

#define BLOCK 16 // columns at a time

static void blur(F *f, const Img *in, Img *o, double sx, double sy)
{
    int rx = reach_of(sx), ry = reach_of(sy), w = o->r[2] - o->r[0], h = o->r[3] - o->r[1], tall = h + 2 * ry;
    size_t wide = (size_t)(w + 2 * rx), longest = RT_MAX(wide, (size_t)tall);
    int *v = rt_alloc(RT_MAX(wide, (size_t)tall * BLOCK) * 4 * sizeof(int)), *t = rt_alloc(longest * 4 * sizeof(int));
    uint8_t *line = rt_alloc(wide * 4), *mid = rt_alloc((size_t)w * (size_t)tall * 4);
    float kx[16], ky[16];
    int gx = sx > 0 && sx < 2 ? kernel(sx, kx) : 0, gy = sy > 0 && sy < 2 ? kernel(sy, ky) : 0;
    if (!v || !t || !line || !mid)
        f->failed = true;
    for (int y = 0; y < tall && !late(f, y); y++) {
        uint8_t *to = mid + (size_t)y * (size_t)w * 4;
        fetch(in, o->r[0] - rx, o->r[2] + rx, o->r[1] - ry + y, line);
        if (!(sx > 0)) {
            memcpy(to, line, (size_t)w * 4);
            continue;
        }
        for (int i = 0; i < (w + 2 * rx) * 4; i++)
            v[i] = line[i];
        blur_line(v, t, w + 2 * rx, sx, kx, gx);
        for (int i = 0; i < w * 4; i++)
            to[i] = (uint8_t)v[rx * 4 + i];
    }
    for (int x0 = 0; x0 < w && !late(f, 0); x0 += BLOCK) {
        int cols = RT_MIN(BLOCK, w - x0);
        for (int y = 0; y < tall; y++) {
            const uint8_t *s = mid + ((size_t)y * (size_t)w + (size_t)x0) * 4;
            for (int c = 0; c < cols; c++)
                for (int k = 0; k < 4; k++)
                    v[((size_t)c * (size_t)tall + (size_t)y) * 4 + k] = s[c * 4 + k];
        }
        for (int c = 0; c < cols; c++) {
            int *col = v + (size_t)c * (size_t)tall * 4;
            if (sy > 0)
                blur_line(col, t, tall, sy, ky, gy);
            for (int y = 0; y < h; y++) {
                uint8_t *d = row(o, o->r[1] + y) + (size_t)(x0 + c) * 4;
                for (int k = 0; k < 4; k++)
                    d[k] = (uint8_t)col[(y + ry) * 4 + k];
            }
        }
    }
    rt_free(v);
    rt_free(t);
    rt_free(line);
    rt_free(mid);
}

// Erosion and dilation, over a line of n pixels in place: the least or most within r each way (nothing beyond). g and h
// have room for n + 2r
static void spread(uint8_t *v, int n, int r, bool most, uint8_t *g, uint8_t *h)
{
    int k = 2 * r + 1, all = n + 2 * r;
    for (int c = 0; c < 4; c++) {
        for (int j = 0; j < all; j++) { // (van Herk's: from the start of each k and from its end)
            uint8_t x = j >= r && j < n + r ? v[(j - r) * 4 + c] : 0;
            g[j] = j % k == 0 ? x : most ? RT_MAX(g[j - 1], x) : RT_MIN(g[j - 1], x);
        }
        for (int j = all - 1; j >= 0; j--) {
            uint8_t x = j >= r && j < n + r ? v[(j - r) * 4 + c] : 0;
            h[j] = j % k == k - 1 || j == all - 1 ? x : most ? RT_MAX(h[j + 1], x) : RT_MIN(h[j + 1], x);
        }
        for (int i = 0; i < n; i++)
            v[i * 4 + c] = most ? RT_MAX(h[i], g[i + 2 * r]) : RT_MIN(h[i], g[i + 2 * r]);
    }
}

static void morph(F *f, const Img *in, Img *o, int rx, int ry, bool most)
{
    int w = o->r[2] - o->r[0], h = o->r[3] - o->r[1], tall = h + 2 * ry;
    size_t wide = (size_t)(w + 2 * rx), longest = RT_MAX(wide, (size_t)tall) + 2 * (size_t)RT_MAX(rx, ry);
    uint8_t *line = rt_alloc(RT_MAX(wide, (size_t)tall * BLOCK) * 4), *g = rt_alloc(longest), *k = rt_alloc(longest);
    uint8_t *mid = rt_alloc((size_t)w * (size_t)tall * 4);
    if (!line || !g || !k || !mid)
        f->failed = true;
    for (int y = 0; y < tall && !late(f, y); y++) {
        fetch(in, o->r[0] - rx, o->r[2] + rx, o->r[1] - ry + y, line);
        if (rx)
            spread(line, w + 2 * rx, rx, most, g, k);
        memcpy(mid + (size_t)y * (size_t)w * 4, line + (size_t)rx * 4, (size_t)w * 4);
    }
    for (int x0 = 0; x0 < w && !late(f, 0); x0 += BLOCK) {
        int cols = RT_MIN(BLOCK, w - x0);
        for (int y = 0; y < tall; y++)
            for (int c = 0; c < cols; c++)
                memcpy(line + ((size_t)c * (size_t)tall + (size_t)y) * 4, mid + ((size_t)y * (size_t)w + (size_t)(x0 + c)) * 4, 4);
        for (int c = 0; c < cols; c++) {
            uint8_t *col = line + (size_t)c * (size_t)tall * 4;
            if (ry)
                spread(col, tall, ry, most, g, k);
            for (int y = 0; y < h; y++)
                memcpy(row(o, o->r[1] + y) + (size_t)(x0 + c) * 4, col + (size_t)(y + ry) * 4, 4);
        }
    }
    rt_free(line);
    rt_free(g);
    rt_free(k);
    rt_free(mid);
}

// What's needed

// What of its input `which` a primitive takes in, for what of it is needed
static void takes(const Prim *p, int which, int r[4])
{
    const int *n = p->need, *e = p->edges;
    double x = p->k[0], y = p->k[1];
    switch (p->kind) {
    case FE_BLUR:
        grown(r, n, reach_of(x), reach_of(y), reach_of(x), reach_of(y));
        return;
    case FE_OFFSET:
        grown(r, n, x + 1, y + 1, 1 - x, 1 - y);
        return;
    case FE_SHADOW: {
        int bx = reach_of(p->k[2]) + 1, by = reach_of(p->k[3]) + 1, moved[4];
        grown(moved, n, x + bx, y + by, bx - x, by - y);
        memcpy(r, n, 4 * sizeof(int));
        join(r, moved);
        return;
    }
    case FE_MORPH:
        grown(r, n, x, y, x, y);
        return;
    case FE_DIFFUSE:
    case FE_SPECULAR:
        grown(r, n, 1, 1, 1, 1);
        return;
    case FE_DISPLACE:
        if (!which) {
            double ax = (x < 0 ? -x : x) / 2 + 1, ay = (y < 0 ? -y : y) / 2 + 1;
            grown(r, n, ax, ay, ax, ay);
            return;
        }
        break;
    case FE_TILE:
        memcpy(r, e, 4 * sizeof(int));
        return;
    case FE_CONVOLVE: {
        int ox = (int)p->k[0], oy = (int)p->k[1], tx = (int)p->k[2], ty = (int)p->k[3];
        if (p->mode == 1) { // (wrapped round: all of it)
            memcpy(r, e, 4 * sizeof(int));
            return;
        }
        grown(r, n, tx, ty, ox - 1 - tx, oy - 1 - ty);
        if (!p->mode && !none(e) && !none(r)) // (beyond its edges is its edges)
            r[0] = RT_CLAMP(r[0], e[0], e[2] - 1), r[2] = RT_CLAMP(r[2], e[0] + 1, e[2]),
            r[1] = RT_CLAMP(r[1], e[1], e[3] - 1), r[3] = RT_CLAMP(r[3], e[1] + 1, e[3]);
        return;
    }
    default:
        break;
    }
    memcpy(r, n, 4 * sizeof(int));
}

// What of each primitive's needed, the last's being what's seen
static void needs(F *f, const int seen[4])
{
    memset(f->src_need, 0, sizeof(f->src_need));
    f->src_last = -1, f->src_readers = 0;
    for (int i = 0; i < f->n; i++)
        memset(f->p[i].need, 0, sizeof(f->p[i].need)), f->p[i].last = -1, f->p[i].readers = 0;
    if (f->n)
        memcpy(f->p[f->n - 1].need, seen, 4 * sizeof(int));
    for (int i = f->n - 1; i >= 0; i--) {
        Prim *p = &f->p[i];
        meet(p->need, p->sub);
        for (int k = 0; k < p->ins && !none(p->need); k++) {
            In in = f->in[p->in + k];
            int r[4];
            takes(p, k, r);
            if (in.from < 0) {
                join(f->src_need, r);
                f->src_readers++, f->src_last = RT_MAX(f->src_last, i);
            } else {
                Prim *q = &f->p[in.from];
                join(q->need, r);
                q->readers++, q->last = RT_MAX(q->last, i);
            }
        }
    }
}

// How many pixels are kept at once, at most, as far as can be told (with room for the other space, and for working)
static double peak(const F *f)
{
    double *gone = rt_alloc((size_t)(f->n + 1) * sizeof(double)), live = count(f->src_need) * 1.5, most = live;
    if (!gone)
        return 1e300;
    for (int i = 0; i < f->n; i++)
        if (f->p[i].last >= 0)
            gone[f->p[i].last] += count(f->p[i].need) * 1.5;
    if (f->src_last >= 0)
        gone[f->src_last] += live;
    for (int i = 0; i < f->n; i++) {
        const Prim *p = &f->p[i];
        int r[4];
        takes(p, 0, r);
        double own = count(p->need), in = count(r), working = own / 2; // (what it takes in, as it works: some of it again)
        if (p->kind == FE_BLUR || p->kind == FE_MORPH || (p->kind == FE_CONVOLVE && p->k[6] != 0))
            working = in;
        else if (p->kind == FE_SHADOW)
            working = 3 * in;
        most = RT_MAX(most, live + own * 1.5 + working);
        live += own * 1.5 - gone[i];
    }
    rt_free(gone);
    return most;
}

// Primitives at work

static void copy(F *f, const Img *in, Img *o)
{
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++)
        fetch(in, o->r[0], o->r[2], y, row(o, y));
}

static void shift(F *f, const Img *in, Img *o, double dx, double dy) // by so many pixels, a fraction between two
{
    double fx = below(-dx), fy = below(-dy);
    int ix = (int)RT_CLAMP(fx, (double)-FAR_PX, (double)FAR_PX), iy = (int)RT_CLAMP(fy, (double)-FAR_PX, (double)FAR_PX);
    uint32_t ax = (uint32_t)((-dx - fx) * 256 + 0.5), ay = (uint32_t)((-dy - fy) * 256 + 0.5);
    if (ax >= 256)
        ax = 0, ix++;
    if (ay >= 256)
        ay = 0, iy++;
    int w = o->r[2] - o->r[0];
    uint8_t *a = rt_alloc((size_t)(w + 1) * 4), *b = rt_alloc((size_t)(w + 1) * 4);
    if (!a || !b)
        f->failed = true;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *to = row(o, y);
        fetch(in, o->r[0] + ix, o->r[2] + ix + 1, y + iy, a);
        if (!ax && !ay) {
            memcpy(to, a, (size_t)w * 4);
            continue;
        }
        fetch(in, o->r[0] + ix, o->r[2] + ix + 1, y + iy + 1, b);
        for (int i = 0; i < w * 4; i++)
            to[i] = (uint8_t)(((a[i] * (256 - ax) + a[i + 4] * ax) * (256 - ay) + (b[i] * (256 - ax) + b[i + 4] * ax) * ay
                               + 32768) >> 16);
    }
    rt_free(a);
    rt_free(b);
}

static void flood(const Prim *p, Img *o, bool linear)
{
    uint8_t c[4];
    premultiplied(p->c, linear, c);
    for (size_t i = 0, n = (size_t)count(o->r) * 4; i < n; i += 4)
        memcpy(o->p + i, c, 4);
}

static void merge(F *f, const Prim *p, Img *o, bool linear)
{
    int w = o->r[2] - o->r[0];
    uint8_t *line = rt_alloc((size_t)w * 4);
    if (!line)
        f->failed = true;
    for (int k = 0; k < p->ins && !f->failed; k++) {
        Img tmp = { 0 };
        const Img *m = input(f, f->in[p->in + k], linear, &tmp);
        for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
            uint8_t *d = row(o, y);
            fetch(m, o->r[0], o->r[2], y, line);
            for (int i = 0; i < w * 4; i += 4)
                for (int c = 0; c < 4; c++)
                    d[i + c] = (uint8_t)RT_MIN(line[i + c] + times(d[i + c], 255u - line[i + 3]), 255u);
        }
        let_go(&tmp);
    }
    rt_free(line);
}

enum { OP_OVER, OP_IN, OP_OUT, OP_ATOP, OP_XOR, OP_ARITHMETIC, OP_LIGHTER };

static void composite(F *f, const Prim *p, const Img *a, const Img *b, Img *o)
{
    int w = o->r[2] - o->r[0];
    uint8_t *ra = rt_alloc((size_t)w * 4), *rb = rt_alloc((size_t)w * 4);
    if (!ra || !rb)
        f->failed = true;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        fetch(a, o->r[0], o->r[2], y, ra);
        fetch(b, o->r[0], o->r[2], y, rb);
        for (int i = 0; i < w * 4; i += 4) {
            const uint8_t *s = ra + i, *u = rb + i;
            uint32_t as = s[3], au = u[3];
            if (p->mode == OP_ARITHMETIC) {
                double v[4];
                for (int c = 3; c >= 0; c--) {
                    double x = s[c] / 255.0, z = u[c] / 255.0;
                    v[c] = RT_CLAMP(p->k[0] * x * z + p->k[1] * x + p->k[2] * z + p->k[3], 0.0, 1.0);
                    d[i + c] = byte(c < 3 ? RT_MIN(v[c], v[3]) : v[c]);
                }
                continue;
            }
            for (int c = 0; c < 4; c++) {
                uint32_t x = s[c], z = u[c], v;
                switch (p->mode) {
                case OP_IN: v = times(x, au); break;
                case OP_OUT: v = times(x, 255 - au); break;
                case OP_ATOP: v = times(x, au) + times(z, 255 - as); break;
                case OP_XOR: v = times(x, 255 - au) + times(z, 255 - as); break;
                case OP_LIGHTER: v = x + z; break;
                default: v = x + times(z, 255 - as); break;
                }
                d[i + c] = (uint8_t)RT_MIN(v, 255u);
            }
        }
    }
    rt_free(ra);
    rt_free(rb);
}

// Blending, as Compositing and Blending 1 has it: Cb what's behind (in2), Cs what's over it (in)
enum { BL_NORMAL, BL_MULTIPLY, BL_SCREEN, BL_DARKEN, BL_LIGHTEN, BL_OVERLAY, BL_DODGE, BL_BURN, BL_HARD, BL_SOFT,
       BL_DIFFERENCE, BL_EXCLUSION, BL_HUE, BL_SATURATION, BL_COLOR, BL_LUMINOSITY };

static double blend_one(int mode, double cb, double cs)
{
    switch (mode) {
    case BL_MULTIPLY: return cb * cs;
    case BL_SCREEN: return cb + cs - cb * cs;
    case BL_OVERLAY: return blend_one(BL_HARD, cs, cb);
    case BL_DARKEN: return RT_MIN(cb, cs);
    case BL_LIGHTEN: return RT_MAX(cb, cs);
    case BL_DODGE: return cb <= 0 ? 0 : cs >= 1 ? 1 : RT_MIN(1.0, cb / (1 - cs));
    case BL_BURN: return cb >= 1 ? 1 : cs <= 0 ? 0 : 1 - RT_MIN(1.0, (1 - cb) / cs);
    case BL_HARD: return cs <= 0.5 ? cb * 2 * cs : blend_one(BL_SCREEN, cb, 2 * cs - 1);
    case BL_SOFT: {
        double d = cb <= 0.25 ? ((16 * cb - 12) * cb + 4) * cb : rt_sqrt(cb);
        return cs <= 0.5 ? cb - (1 - 2 * cs) * cb * (1 - cb) : cb + (2 * cs - 1) * (d - cb);
    }
    case BL_DIFFERENCE: return cb > cs ? cb - cs : cs - cb;
    case BL_EXCLUSION: return cb + cs - 2 * cb * cs;
    default: return cs;
    }
}

static double lum(const double c[3]) // (red, green, blue)
{
    return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2];
}

static void set_lum(double c[3], double l)
{
    double d = l - lum(c);
    for (int k = 0; k < 3; k++)
        c[k] += d;
    l = lum(c);
    double n = RT_MIN(RT_MIN(c[0], c[1]), c[2]), x = RT_MAX(RT_MAX(c[0], c[1]), c[2]);
    for (int k = 0; k < 3; k++) {
        if (n < 0 && l - n > 0)
            c[k] = l + (c[k] - l) * l / (l - n);
        if (x > 1 && x - l > 0)
            c[k] = l + (c[k] - l) * (1 - l) / (x - l);
    }
}

static double sat(const double c[3])
{
    return RT_MAX(RT_MAX(c[0], c[1]), c[2]) - RT_MIN(RT_MIN(c[0], c[1]), c[2]);
}

static void set_sat(double c[3], double s)
{
    int hi = c[0] >= c[1] ? (c[0] >= c[2] ? 0 : 2) : (c[1] >= c[2] ? 1 : 2);
    int lo = c[0] < c[1] ? (c[0] < c[2] ? 0 : 2) : (c[1] < c[2] ? 1 : 2);
    if (lo == hi)
        lo = (hi + 1) % 3;
    int mid = 3 - hi - lo;
    if (c[hi] > c[lo]) {
        c[mid] = (c[mid] - c[lo]) * s / (c[hi] - c[lo]);
        c[hi] = s;
    } else {
        c[mid] = c[hi] = 0;
    }
    c[lo] = 0;
}

static void blend(F *f, const Prim *p, const Img *a, const Img *b, Img *o)
{
    static const int at[3] = { C_R, C_G, C_B };
    int w = o->r[2] - o->r[0];
    uint8_t *ra = rt_alloc((size_t)w * 4), *rb = rt_alloc((size_t)w * 4);
    if (!ra || !rb)
        f->failed = true;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        fetch(a, o->r[0], o->r[2], y, ra);
        fetch(b, o->r[0], o->r[2], y, rb);
        for (int i = 0; i < w * 4; i += 4) {
            double as = ra[i + 3] / 255.0, ab = rb[i + 3] / 255.0, cs[3], cb[3], mix[3];
            for (int k = 0; k < 3; k++)
                cs[k] = as > 0 ? ra[i + at[k]] / 255.0 / as : 0, cb[k] = ab > 0 ? rb[i + at[k]] / 255.0 / ab : 0;
            if (p->mode < BL_HUE) {
                for (int k = 0; k < 3; k++)
                    mix[k] = blend_one(p->mode, cb[k], cs[k]);
            } else {
                memcpy(mix, p->mode == BL_SATURATION || p->mode == BL_LUMINOSITY ? cb : cs, sizeof(mix));
                if (p->mode == BL_HUE)
                    set_sat(mix, sat(cb));
                else if (p->mode == BL_SATURATION)
                    set_sat(mix, sat(cs));
                set_lum(mix, lum(p->mode == BL_LUMINOSITY ? cs : cb));
            }
            for (int k = 0; k < 3; k++)
                d[i + at[k]] = byte(ra[i + at[k]] / 255.0 * (1 - ab) + rb[i + at[k]] / 255.0 * (1 - as) + as * ab * mix[k]);
            d[i + 3] = byte(as + ab - as * ab);
        }
    }
    rt_free(ra);
    rt_free(rb);
}

// (a in the space from_linear says, o in the one to_linear says, the matrix in its own: turned in between, unrounded)
static void matrix(F *f, const Prim *p, const Img *a, bool from_linear, Img *o, bool to_linear)
{
    const double *m = p->more;
    const float *into = from_linear == p->linear ? NULL : p->linear ? f->lin : f->srgb;
    const float *out = to_linear == p->linear ? NULL : to_linear ? f->lin : f->srgb;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        fetch(a, o->r[0], o->r[2], y, d);
        for (int i = 0, w = o->r[2] - o->r[0]; i < w * 4; i += 4) {
            double al = d[i + 3] / 255.0, c[4] = { 0, 0, 0, al }, v[4];
            if (al > 0) {
                c[0] = d[i + C_R] / 255.0 / al, c[1] = d[i + C_G] / 255.0 / al, c[2] = d[i + C_B] / 255.0 / al;
                for (int k = 0; into && k < 3; k++)
                    c[k] = look_up(into, c[k]);
            }
            for (int r = 0; r < 4; r++)
                v[r] = RT_CLAMP(m[r * 5] * c[0] + m[r * 5 + 1] * c[1] + m[r * 5 + 2] * c[2] + m[r * 5 + 3] * c[3] + m[r * 5 + 4],
                                0.0, 1.0);
            for (int k = 0; out && k < 3; k++)
                v[k] = look_up(out, v[k]);
            d[i + C_R] = byte(v[0] * v[3]), d[i + C_G] = byte(v[1] * v[3]), d[i + C_B] = byte(v[2] * v[3]);
            d[i + C_A] = byte(v[3]);
        }
    }
}

static void transfer(F *f, const Prim *p, const Img *a, Img *o)
{
    const uint8_t *t = p->more;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        fetch(a, o->r[0], o->r[2], y, d);
        for (int i = 0, w = o->r[2] - o->r[0]; i < w * 4; i += 4) {
            uint32_t al = d[i + 3], to = t[C_A * 256 + al];
            for (int c = 0; c < 3; c++)
                d[i + c] = (uint8_t)times(t[c * 256 + (al ? RT_MIN((d[i + c] * 255u + al / 2) / al, 255u) : 0)], to);
            d[i + 3] = (uint8_t)to;
        }
    }
}

static int wrap(int v, int from, int n) // v brought into from to from + n, round and round
{
    int k = (v - from) % n;
    return from + (k < 0 ? k + n : k);
}

static void convolve(F *f, const Prim *p, const Img *a, Img *o)
{
    int ox = (int)p->k[0], oy = (int)p->k[1], tx = (int)p->k[2], ty = (int)p->k[3];
    const double *k = p->more, divisor = p->k[4], bias = p->k[5];
    const int *e = p->edges;
    bool keep = p->k[6] != 0;
    if (p->mode != 2 && none(e))
        return;
    Img straight = { 0 };
    const Img *in = a;
    if (keep) { // (the colours, not premultiplied)
        if (!make(&straight, a->r)) {
            f->failed = true;
            return;
        }
        for (size_t i = 0, n = (size_t)count(a->r) * 4; i < n; i += 4) {
            uint32_t al = a->p[i + 3];
            for (int c = 0; c < 3 && al; c++)
                straight.p[i + c] = (uint8_t)RT_MIN((a->p[i + c] * 255u + al / 2) / al, 255u);
            straight.p[i + 3] = (uint8_t)al;
        }
        in = &straight;
    }
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        for (int x = o->r[0]; x < o->r[2]; x++, d += 4) {
            double sum[4] = { 0, 0, 0, 0 };
            for (int i = 0; i < oy; i++) {
                int sy = y - ty + i;
                sy = p->mode == 0 ? RT_CLAMP(sy, e[1], e[3] - 1) : p->mode == 1 ? wrap(sy, e[1], e[3] - e[1]) : sy;
                for (int j = 0; j < ox; j++) {
                    int sx = x - tx + j;
                    sx = p->mode == 0 ? RT_CLAMP(sx, e[0], e[2] - 1) : p->mode == 1 ? wrap(sx, e[0], e[2] - e[0]) : sx;
                    const uint8_t *q = pixel(in, sx, sy);
                    double kv = k[(ox - j - 1) + (oy - i - 1) * ox];
                    for (int c = 0; c < 4; c++)
                        sum[c] += q[c] * kv;
                }
            }
            if (keep) {
                uint32_t al = pixel(a, x, y)[3];
                for (int c = 0; c < 3; c++)
                    d[c] = (uint8_t)times(byte(sum[c] / divisor / 255 + bias), al);
                d[3] = (uint8_t)al;
            } else {
                double al = RT_CLAMP(sum[3] / divisor / 255 + bias, 0.0, 1.0);
                for (int c = 0; c < 3; c++) // (Edge adds the bias as it is, not times alpha as the spec has it)
                    d[c] = byte(RT_MIN(sum[c] / divisor / 255 + bias, al));
                d[3] = byte(al);
            }
        }
    }
    let_go(&straight);
}

static void light(F *f, const Prim *p, const Img *a, Img *o, bool linear)
{
    const int *e = p->sub;
    double ss = p->k[0], kc = p->k[1], power = p->k[2], lc[3];
    for (int k = 0; k < 3; k++)
        lc[k] = into(RT_CLAMP(p->c[k], 0.0, 1.0), linear);
    if (!linear)
        lc[0] = p->c[0], lc[1] = p->c[1], lc[2] = p->c[2];
    if (p->mode == LIGHT_NONE)
        return;
    if (p->kind == FE_SPECULAR && kc <= 0) { // (Edge's: black)
        for (size_t i = 3, n = (size_t)count(o->r) * 4; i < n; i += 4)
            o->p[i] = 255;
        return;
    }
    int w = o->r[2] - o->r[0];
    uint8_t *lines = rt_alloc((size_t)(w + 2) * 4 * 3);
    if (!lines) {
        f->failed = true;
        return;
    }
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        for (int k = 0; k < 3; k++)
            fetch(a, o->r[0] - 1, o->r[2] + 1, y - 1 + k, lines + (size_t)k * (size_t)(w + 2) * 4);
        uint8_t *d = row(o, y);
        bool top = y > e[1], bottom = y < e[3] - 1;
        for (int x = o->r[0]; x < o->r[2]; x++, d += 4) {
            const uint8_t *mid = lines + (size_t)(w + 2) * 4 + (size_t)(x - o->r[0] + 1) * 4;
#define I(dx, dy) (mid[(dy) * (w + 2) * 4 + (dx) * 4 + 3] / 255.0)
            bool left = x > e[0], right = x < e[2] - 1;
            double gx = 0, wx = 0, gy = 0, wy = 0;
            for (int t = -1; t <= 1; t++) { // (Sobel's, with fewer pixels at the edges)
                double weight = t ? 1 : 2;
                if ((t >= 0 || top) && (t <= 0 || bottom))
                    gx += weight * (I((int)right, t) - I(-(int)left, t)), wx += weight;
                if ((t >= 0 || left) && (t <= 0 || right))
                    gy += weight * (I(t, (int)bottom) - I(t, -(int)top)), wy += weight;
            }
            gx = left && right ? gx / wx : left || right ? 2 * gx / wx : 0;
            gy = top && bottom ? gy / wy : top || bottom ? 2 * gy / wy : 0;
            double n[3] = { -ss * gx, -ss * gy, 1 }, l[3], c[3], dot, nl = rt_sqrt(n[0] * n[0] + n[1] * n[1] + 1);
            for (int k = 0; k < 3; k++)
                n[k] /= nl, c[k] = lc[k];
            if (p->mode == LIGHT_DISTANT) {
                l[0] = p->k[3], l[1] = p->k[4], l[2] = p->k[5];
            } else {
                l[0] = p->k[3] - (x + 0.5), l[1] = p->k[4] - (y + 0.5), l[2] = p->k[5] - ss * I(0, 0);
                double ll = rt_sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
                for (int k = 0; k < 3 && ll > 0; k++)
                    l[k] /= ll;
            }
#undef I
            if (p->mode == LIGHT_SPOT) {
                double ls = -(l[0] * p->k[6] + l[1] * p->k[7] + l[2] * p->k[8]), much = 0;
                if (ls > 0 && (!p->k[11] || ls >= p->k[10])) {
                    much = rt_pow(ls, p->k[9]);
                    if (p->k[11] && ls < p->k[10] + 0.016) // (the cone's edge, smoothed)
                        much *= (ls - p->k[10]) / 0.016;
                }
                for (int k = 0; k < 3; k++)
                    c[k] *= much;
            }
            if (p->kind == FE_DIFFUSE) {
                dot = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
                d[C_R] = byte(kc * dot * c[0]), d[C_G] = byte(kc * dot * c[1]), d[C_B] = byte(kc * dot * c[2]);
                d[C_A] = 255;
            } else {
                double hv[3] = { l[0], l[1], l[2] + 1 }, hl = rt_sqrt(hv[0] * hv[0] + hv[1] * hv[1] + hv[2] * hv[2]);
                dot = hl > 0 ? (n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2]) / hl : 0;
                double s = dot > 0 ? kc * (power == 1 ? dot : rt_pow(dot, power)) : 0;
                d[C_R] = byte(s * c[0]), d[C_G] = byte(s * c[1]), d[C_B] = byte(s * c[2]);
                d[C_A] = RT_MAX(RT_MAX(d[C_R], d[C_G]), d[C_B]);
            }
        }
    }
    rt_free(lines);
}

static void displace(F *f, const Prim *p, const Img *a, const Img *map, Img *o)
{
    int xs = p->mode & 3, ys = p->mode >> 2;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        for (int x = o->r[0]; x < o->r[2]; x++, d += 4) {
            const uint8_t *q = pixel(map, x, y);
            double al = q[3], cx = xs == C_A ? al / 255 : al > 0 ? q[xs] / al : 0, cy = ys == C_A ? al / 255 : al > 0 ? q[ys] / al : 0;
            memcpy(d, pixel(a, whole(x + 0.5 + p->k[0] * (cx - 0.5), false), whole(y + 0.5 + p->k[1] * (cy - 0.5), false)), 4);
        }
    }
}

static void tile(F *f, const Prim *p, const Img *a, Img *o)
{
    const int *e = p->edges;
    if (none(e))
        return;
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        int sy = wrap(y, e[1], e[3] - e[1]);
        for (int x = o->r[0]; x < o->r[2]; x++, d += 4)
            memcpy(d, pixel(a, wrap(x, e[0], e[2] - e[0]), sy), 4);
    }
}

// Turbulence, Perlin's, as Filter Effects 1 gives it in C

typedef struct Noise {
    int lattice[256 + 256 + 2];
    double gradient[4][256 + 256 + 2][2];
} Noise;

typedef struct Stitch {
    int width, height, wrap_x, wrap_y;
} Stitch;

static int32_t random_next(int32_t s) // Park and Miller's
{
    int64_t r = 16807 * (int64_t)(s % 127773) - 2836 * (int64_t)(s / 127773);
    return (int32_t)(r <= 0 ? r + 2147483647 : r);
}

static void noise_start(Noise *z, int32_t seed)
{
    if (seed <= 0)
        seed = -(seed % (2147483647 - 1)) + 1;
    int i, j, k;
    for (k = 0; k < 4; k++)
        for (i = 0; i < 256; i++) {
            z->lattice[i] = i;
            double *g = z->gradient[k][i];
            do {
                for (j = 0; j < 2; j++)
                    g[j] = (double)(((seed = random_next(seed)) % 512) - 256) / 256;
            } while (g[0] == 0 && g[1] == 0);
            double s = rt_sqrt(g[0] * g[0] + g[1] * g[1]);
            g[0] /= s, g[1] /= s;
        }
    while (--i) {
        k = z->lattice[i];
        z->lattice[i] = z->lattice[j = (seed = random_next(seed)) % 256];
        z->lattice[j] = k;
    }
    for (i = 0; i < 256 + 2; i++) {
        z->lattice[256 + i] = z->lattice[i];
        for (k = 0; k < 4; k++)
            z->gradient[k][256 + i][0] = z->gradient[k][i][0], z->gradient[k][256 + i][1] = z->gradient[k][i][1];
    }
}

static void noise(const Noise *z, double vx, double vy, const Stitch *st, double out[4]) // the four channels'
{
    double t = vx + 4096;
    t = t > -1e9 && t < 1e9 ? t : 0; // (far out, no int could hold it, nor could a double tell its fraction)
    double rx0 = t - (int)t, rx1 = rx0 - 1;
    int bx0 = (int)t, bx1 = bx0 + 1;
    t = vy + 4096;
    t = t > -1e9 && t < 1e9 ? t : 0;
    double ry0 = t - (int)t, ry1 = ry0 - 1;
    int by0 = (int)t, by1 = by0 + 1;
    if (st) {
        bx0 -= bx0 >= st->wrap_x ? st->width : 0, bx1 -= bx1 >= st->wrap_x ? st->width : 0;
        by0 -= by0 >= st->wrap_y ? st->height : 0, by1 -= by1 >= st->wrap_y ? st->height : 0;
    }
    bx0 &= 255, bx1 &= 255, by0 &= 255, by1 &= 255;
    int i = z->lattice[bx0], j = z->lattice[bx1];
    int b00 = z->lattice[i + by0], b10 = z->lattice[j + by0], b01 = z->lattice[i + by1], b11 = z->lattice[j + by1];
    double sx = rx0 * rx0 * (3 - 2 * rx0), sy = ry0 * ry0 * (3 - 2 * ry0);
    for (int c = 0; c < 4; c++) {
        const double(*g)[2] = z->gradient[c];
        double u = rx0 * g[b00][0] + ry0 * g[b00][1], v = rx1 * g[b10][0] + ry0 * g[b10][1], a = u + sx * (v - u);
        u = rx0 * g[b01][0] + ry1 * g[b01][1], v = rx1 * g[b11][0] + ry1 * g[b11][1];
        double b = u + sx * (v - u);
        out[c] = a + sy * (b - a);
    }
}

static void turbulence(F *f, const Prim *p, Img *o)
{
    double fx = p->k[0], fy = p->k[1];
    int octaves = (int)RT_MIN(p->k[2], (double)OCTAVES_MOST);
    bool stitch = p->mode & 1, fractal = p->mode & 2;
    Noise *z = fx >= 0 && fy >= 0 ? rt_alloc(sizeof(Noise)) : NULL;
    if (!z)
        return;
    noise_start(z, (int32_t)p->k[3]);
    Stitch st = { 0 };
    const double *a = p->area;
    if (stitch) { // (so many whole tiles of noise to its area; Edge's tile is as large in whole units, at the origin)
        double *freq[2] = { &fx, &fy }, size[2] = { below(RT_MIN(a[2], 1e9)), below(RT_MIN(a[3], 1e9)) };
        for (int k = 0; k < 2; k++) {
            double v = *freq[k], lo = below(size[k] * v) / size[k], hi = -below(-size[k] * v) / size[k];
            if (v != 0 && size[k] >= 1)
                *freq[k] = lo > 0 && v / lo < hi / v ? lo : hi;
        }
        st.width = (int)RT_MIN(size[0] * fx + 0.5, 1e6), st.wrap_x = 4096 + st.width;
        st.height = (int)RT_MIN(size[1] * fy + 0.5, 1e6), st.wrap_y = 4096 + st.height;
    }
    for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
        uint8_t *d = row(o, y);
        for (int x = o->r[0]; x < o->r[2]; x++, d += 4) {
            double vx = (x + 0.5 - f->s[4]) / f->s[0] * fx, vy = (y + 0.5 - f->s[5]) / f->s[3] * fy, sum[4] = { 0, 0, 0, 0 };
            double ratio = 1;
            Stitch now = st;
            for (int n = 0; n < octaves; n++, vx *= 2, vy *= 2, ratio *= 2) {
                double v[4];
                noise(z, vx, vy, stitch ? &now : NULL, v);
                for (int c = 0; c < 4; c++)
                    sum[c] += (fractal || v[c] >= 0 ? v[c] : -v[c]) / ratio;
                now.width *= 2, now.wrap_x = 2 * now.wrap_x - 4096, now.height *= 2, now.wrap_y = 2 * now.wrap_y - 4096;
            }
            for (int c = 0; c < 4; c++)
                sum[c] = RT_CLAMP(fractal ? (sum[c] + 1) / 2 : sum[c], 0.0, 1.0);
            d[C_R] = byte(sum[0] * sum[3]), d[C_G] = byte(sum[1] * sum[3]), d[C_B] = byte(sum[2] * sum[3]);
            d[C_A] = byte(sum[3]);
        }
    }
    rt_free(z);
}

static void image(F *f, const Prim *p, Img *o, bool linear)
{
    uint8_t *px = f->d->draw(f->d, p->node, p->area, f->s, o->r);
    if (!px)
        return; // (nothing shows)
    Img got = { px, { o->r[0], o->r[1], o->r[2], o->r[3] } };
    if (!linear) {
        rt_free(o->p);
        o->p = px;
        return;
    }
    Img in_linear;
    if (convert(f, &in_linear, &got, true)) {
        let_go(o);
        *o = in_linear;
    } else {
        f->failed = true;
    }
    rt_free(px);
}

// The alpha of what's given, blurred and moved, in the shadow's colour; what's given over it
static void shadow(F *f, const Prim *p, const Img *a, Img *o, bool linear)
{
    int at[4];
    grown(at, o->r, p->k[0] + 1, p->k[1] + 1, 1 - p->k[0], 1 - p->k[1]);
    Img alpha = { 0 }, soft = { 0 }, moved = { 0 };
    if (make(&alpha, a->r) && make(&soft, at) && make(&moved, o->r)) {
        for (size_t i = 0, n = (size_t)count(a->r) * 4; i < n; i += 4)
            alpha.p[i + 3] = a->p[i + 3];
        if (p->k[2] > 0 || p->k[3] > 0)
            blur(f, &alpha, &soft, p->k[2], p->k[3]);
        else
            copy(f, &alpha, &soft);
        shift(f, &soft, &moved, p->k[0], p->k[1]);
        uint8_t c[4];
        premultiplied(p->c, linear, c);
        for (int y = o->r[1]; y < o->r[3] && !late(f, y); y++) {
            uint8_t *d = row(o, y), *m = row(&moved, y);
            for (int x = o->r[0]; x < o->r[2]; x++, d += 4, m += 4) {
                const uint8_t *s = pixel(a, x, y);
                for (int k = 0; k < 4; k++)
                    d[k] = (uint8_t)RT_MIN(s[k] + times(times(c[k], m[3]), 255u - s[3]), 255u);
            }
        }
    } else {
        f->failed = true;
    }
    let_go(&alpha);
    let_go(&soft);
    let_go(&moved);
}

// Whether a primitive only moves its input's pixels about, and so leaves them in the space they come in
static bool follows(const Prim *p)
{
    return p->kind == FE_OFFSET || p->kind == FE_TILE || (p->kind == FE_MERGE && p->ins == 1)
        || ((p->kind == FE_BLUR || p->kind == FE_MORPH) && p->k[0] <= 0 && p->k[1] <= 0);
}

// Which space each primitive works in (a CSS function: the one its input was worked in), and which its picture is best
// kept in: the one those that take it in work in, or the screen's, for the last. Then what only moves pixels about, or
// changes their colours by a matrix, loses nothing on the way, as in Edge.
static void spaces(F *f)
{
    for (int i = 0; i < f->n; i++) {
        Prim *p = &f->p[i];
        In first = p->ins ? f->in[p->in] : (In) { -1, false };
        if (p->as_given)
            p->linear = first.from >= 0 && f->p[first.from].linear;
        p->keep = -1;
    }
    f->p[f->n - 1].keep = 0;
    for (int i = f->n - 1; i >= 0; i--) {
        Prim *p = &f->p[i];
        if (p->keep < 0)
            p->keep = p->linear;
        bool wants = follows(p) || p->kind == FE_MATRIX ? p->keep : p->linear; // (a matrix takes either)
        for (int k = 0; k < p->ins; k++) {
            In in = f->in[p->in + k];
            if (in.from >= 0 && !in.alpha && f->p[in.from].keep < 0)
                f->p[in.from].keep = wants;
        }
    }
}

static bool run(F *f, int i)
{
    Prim *p = &f->p[i];
    In first = p->ins ? f->in[p->in] : (In) { -1, false };
    bool given = first.from >= 0 && !first.alpha && f->p[first.from].made_linear; // (the space its input is in)
    bool linear = follows(p) ? given : p->kind == FE_MATRIX || p->kind == FE_FLOOD ? p->keep > 0 : p->linear;
    p->made_linear = linear;
    Img *o = &p->out[linear], ta = { 0 }, tb = { 0 };
    if (none(p->need))
        return true;
    if (!make(o, p->need))
        return false;
    const Img *a = p->ins && p->kind != FE_MERGE ? input(f, first, p->kind == FE_MATRIX ? given : linear, &ta) : NULL;
    const Img *b = p->ins > 1 && p->kind != FE_MERGE ? input(f, f->in[p->in + 1], linear, &tb) : NULL;
    if (!f->failed)
        switch (p->kind) {
        case FE_BLEND: blend(f, p, a, b, o); break;
        case FE_MATRIX: matrix(f, p, a, given, o, linear); break;
        case FE_TRANSFER: transfer(f, p, a, o); break;
        case FE_COMPOSITE: composite(f, p, a, b, o); break;
        case FE_CONVOLVE: convolve(f, p, a, o); break;
        case FE_DIFFUSE:
        case FE_SPECULAR: light(f, p, a, o, linear); break;
        case FE_DISPLACE: displace(f, p, a, b, o); break;
        case FE_SHADOW: shadow(f, p, a, o, linear); break;
        case FE_FLOOD: flood(p, o, linear); break;
        case FE_IMAGE: image(f, p, o, linear); break;
        case FE_MERGE: merge(f, p, o, linear); break;
        case FE_OFFSET: shift(f, a, o, p->k[0], p->k[1]); break;
        case FE_TILE: tile(f, p, a, o); break;
        case FE_TURBULENCE: turbulence(f, p, o); break;
        case FE_BLUR:
            if (p->k[0] > 0 || p->k[1] > 0)
                blur(f, a, o, p->k[0], p->k[1]);
            else
                copy(f, a, o);
            break;
        case FE_MORPH:
            if (p->k[0] > 0 || p->k[1] > 0) { // (a reach past all of the input from all of the output does no more)
                int fx = RT_MAX(o->r[2] - a->r[0], a->r[2] - o->r[0]) + 1, fy = RT_MAX(o->r[3] - a->r[1], a->r[3] - o->r[1]) + 1;
                morph(f, a, o, (int)RT_MIN(p->k[0], RT_MAX(fx, 1)), (int)RT_MIN(p->k[1], RT_MAX(fy, 1)), p->mode);
            }
            else
                copy(f, a, o);
            break;
        }
    let_go(&ta);
    let_go(&tb);
    return !f->failed;
}

static void forget(F *f)
{
    for (int i = 0; i < f->n; i++) {
        rt_free(f->p[i].more);
        let_go(&f->p[i].out[0]);
        let_go(&f->p[i].out[1]);
    }
    let_go(&f->src[0]);
    let_go(&f->src[1]);
    f->n = f->n_in = 0;
    f->failed = false;
}

static bool work(F *f, SvgFiltered *out)
{
    tables(f);
    spaces(f);
    if (f->src_readers && !none(f->src_need)) {
        uint8_t *px = f->d->draw(f->d, -1, NULL, f->s, f->src_need);
        if (!px)
            return false;
        f->src[0].p = px;
        memcpy(f->src[0].r, f->src_need, sizeof(f->src_need));
    }
    for (int i = 0; i < f->n; i++) {
        const Prim *p = &f->p[i];
        if (f->d->late(f->d) || !run(f, i))
            return false;
        for (int k = 0; k < p->ins && !none(p->need); k++) { // (what nothing more takes in is let go)
            int from = f->in[p->in + k].from;
            if (from < 0 && !--f->src_readers)
                let_go(&f->src[0]), let_go(&f->src[1]);
            else if (from >= 0 && !--f->p[from].readers && from != f->n - 1)
                let_go(&f->p[from].out[0]), let_go(&f->p[from].out[1]);
        }
    }
    Img unused = { 0 }, *made = (Img *)input(f, (In) { f->n - 1, false }, false, &unused);
    if (f->failed)
        return false;
    out->pixels = made->p;
    memcpy(out->r, made->r, sizeof(out->r));
    made->p = NULL;
    svg_invert(out->back, f->s);
    return true;
}

// What's seen of the screen's pixels, as the filter's
static void seen_of(const F *f, const double m[6], const int clip[4], int r[4])
{
    double back[6], to[6];
    memset(r, 0, 4 * sizeof(int));
    if (!svg_invert(back, m))
        return;
    svg_multiply(to, f->s, back);
    SvgBox b = { 0 }, c = { clip[0], clip[1], clip[2], clip[3], true };
    svg_box_map(&b, &c, to);
    r[0] = whole(b.x0 + 1e-6, false), r[1] = whole(b.y0 + 1e-6, false), r[2] = whole(b.x1 - 1e-6, true);
    r[3] = whole(b.y1 - 1e-6, true);
}

int svg_filter(SvgTree *t, SvgStr v, SvgStr colour, const SvgBox *box, const SvgView *root, const double m[6],
               const int clip[4], SvgFilterDraw *d, SvgFiltered *out)
{
    memset(out, 0, sizeof(*out));
    str_trim(&v.s, &v.n);
    if (!v.n || str_is(v.s, v.n, "none"))
        return SVG_UNFILTERED;
    double sx = rt_sqrt(m[0] * m[0] + m[1] * m[1]), sy = rt_sqrt(m[2] * m[2] + m[3] * m[3]);
    if (!(sx > 1e-9 && sy > 1e-9 && sx < 1e9 && sy < 1e9))
        return SVG_FILTER_HIDES; // (nothing of it would show)
    F *f = rt_alloc(sizeof(F));
    if (!f)
        return SVG_FILTER_FAILED;
    f->t = t, f->d = d, f->box = *box, f->root = *root, f->colour = colour;
    double s[6] = { sx, 0, 0, sy, 0, 0 };
    if (m[1] == 0 && m[2] == 0 && m[0] > 0 && m[3] > 0) // (upright: the screen's own pixels)
        memcpy(s, m, sizeof(s));
    int result = SVG_FILTER_FAILED;
    for (int round = 0; round < 4; round++) {
        forget(f);
        memcpy(f->s, s, sizeof(s));
        if ((result = read(f, v)) != SVG_FILTERED)
            break;
        int seen[4];
        seen_of(f, m, clip, seen);
        needs(f, seen);
        double kept = peak(f);
        if (kept <= KEPT_MOST)
            break;
        result = SVG_FILTER_FAILED;
        for (int k = 0; k < 6; k++) // (coarser)
            s[k] *= rt_sqrt(KEPT_MOST / kept) * 0.9;
    }
    if (result == SVG_FILTERED && !work(f, out))
        result = SVG_FILTER_FAILED;
    forget(f);
    rt_free(f->p);
    rt_free(f->in);
    rt_free(f);
    return result;
}
