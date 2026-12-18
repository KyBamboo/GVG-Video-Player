// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svggeom.c - an SVG's numbers. See svggeom.h.
#include "svggeom.h"

void svgbuf_put(SvgBuf *b, const char *s, size_t n)
{
    if (b->failed || n > SVGBUF_MOST - b->n) {
        b->failed = true;
        return;
    }
    if (b->n + n > b->cap) {
        size_t cap = RT_MAX(b->cap * 2, b->n + n + 4096);
        char *d = rt_realloc(b->d, cap);
        if (!d) {
            b->failed = true;
            return;
        }
        b->d = d, b->cap = cap;
    }
    memcpy(b->d + b->n, s, n);
    b->n += n;
}

void svgbuf_puts(SvgBuf *b, const char *s)
{
    svgbuf_put(b, s, rt_strlen(s));
}

void svgbuf_number(SvgBuf *b, double v)
{
    char t[40];
    int k = 0, e = 0;
    if (v < 0)
        t[k++] = '-', v = -v;
    if (!(v > 1e-30)) {
        svgbuf_put(b, "0", 1);
        return;
    }
    v = RT_MIN(v, 1e30);
    while (v >= 1e9)
        v /= 10, e++;
    while (v < 1e8)
        v *= 10, e--;
    uint32_t u = (uint32_t)(v + 0.5);
    while (u % 10 == 0)
        u /= 10, e++;
    char d[12];
    int n = 0;
    for (; u; u /= 10)
        d[n++] = (char)('0' + u % 10);
    if (e > 0 || n + e < -4) { // u x 10^e, as such
        while (n)
            t[k++] = d[--n];
        t[k++] = 'e';
        if (e < 0)
            t[k++] = '-', e = -e;
        if (e >= 10)
            t[k++] = (char)('0' + e / 10);
        t[k++] = (char)('0' + e % 10);
    } else {
        if (n + e <= 0) {
            t[k++] = '0', t[k++] = '.';
            for (int i = n + e; i < 0; i++)
                t[k++] = '0';
        }
        while (n) {
            t[k++] = d[--n];
            if (n && n == -e)
                t[k++] = '.';
        }
    }
    svgbuf_put(b, t, (size_t)k);
}

void svgbuf_matrix(SvgBuf *b, const double m[6])
{
    svgbuf_puts(b, "matrix(");
    for (int k = 0; k < 6; k++) {
        if (k)
            svgbuf_put(b, " ", 1);
        svgbuf_number(b, m[k]);
    }
    svgbuf_put(b, ")", 1);
}

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

bool str_is(const char *s, size_t n, const char *what)
{
    size_t i = 0;
    for (; i < n; i++)
        if (!what[i] || (s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]) != what[i])
            return false;
    return !what[i];
}

bool str_starts(const char *s, size_t n, const char *what)
{
    size_t k = rt_strlen(what);
    return n >= k && str_is(s, k, what);
}

void str_trim(const char **s, size_t *n)
{
    while (*n && space(**s))
        ++*s, --*n;
    while (*n && space((*s)[*n - 1]))
        --*n;
}

bool svg_separator(char c)
{
    return space(c) || c == ',';
}

bool svg_number(const char **at, const char *end, double *v)
{
    const char *p = *at;
    bool minus = p < end && *p == '-', any = false;
    double x = 0, part = 1;
    if (p < end && (*p == '-' || *p == '+'))
        p++;
    for (; p < end && *p >= '0' && *p <= '9'; p++)
        x = x * 10 + (*p - '0'), any = true;
    if (p < end && *p == '.')
        for (p++; p < end && *p >= '0' && *p <= '9'; p++)
            any = true, part /= 10, x += (*p - '0') * part;
    if (!any)
        return false;
    if (p < end && (*p == 'e' || *p == 'E')) {
        const char *e = p + 1;
        bool less = e < end && *e == '-';
        if (e < end && (*e == '-' || *e == '+'))
            e++;
        if (e < end && *e >= '0' && *e <= '9') {
            int power = 0;
            for (; e < end && *e >= '0' && *e <= '9'; e++)
                power = power < 60 ? power * 10 + (*e - '0') : power;
            x *= rt_pow(10, RT_MIN(power, 60) * (less ? -1 : 1));
            p = e;
        }
    }
    if (!(x < 1e12)) // (nothing's drawn out there)
        x = 1e12;
    *v = minus ? -x : x;
    *at = p;
    return true;
}

bool svg_length(const char **at, const char *end, double em, double root, double whole, double *v)
{
    static const struct {
        char unit[4];
        double px;
    } units[] = { { "px", 1 }, { "pt", 96.0 / 72 }, { "pc", 16 }, { "mm", 96 / 25.4 }, { "cm", 96 / 2.54 }, { "in", 96 },
                  { "q", 96 / 101.6 } };
    if (!svg_number(at, end, v))
        return false;
    const char *p = *at;
    if (p < end && *p == '%') {
        *v *= whole / 100;
        *at = p + 1;
        return true;
    }
    while (p < end && ((*p | 32) >= 'a' && (*p | 32) <= 'z'))
        p++;
    size_t n = (size_t)(p - *at);
    if (str_is(*at, n, "em"))
        *v *= em;
    else if (str_is(*at, n, "rem"))
        *v *= root;
    else if (str_is(*at, n, "ex") || str_is(*at, n, "ch"))
        *v *= em / 2;
    for (size_t k = 0; k < ARRAY_COUNT(units); k++)
        if (str_is(*at, n, units[k].unit))
            *v *= units[k].px;
    *at = p;
    return true;
}

void svg_multiply(double out[6], const double a[6], const double b[6])
{
    double o[6] = { a[0] * b[0] + a[2] * b[1], a[1] * b[0] + a[3] * b[1], a[0] * b[2] + a[2] * b[3],
                    a[1] * b[2] + a[3] * b[3], a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5] };
    memcpy(out, o, sizeof(o));
}

bool svg_invert(double out[6], const double m[6])
{
    double det = m[0] * m[3] - m[1] * m[2], large = 0;
    for (int k = 0; k < 4; k++)
        large = RT_MAX(large, m[k] < 0 ? -m[k] : m[k]);
    if (!((det < 0 ? -det : det) > large * large * 1e-12))
        return false;
    double o[6] = { m[3] / det, -m[1] / det, -m[2] / det, m[0] / det, (m[2] * m[5] - m[3] * m[4]) / det,
                    (m[1] * m[4] - m[0] * m[5]) / det };
    memcpy(out, o, sizeof(o));
    return true;
}

void svg_transform(double m[6], const char *s, size_t n)
{
    const char *p = s, *end = s + n;
    while (p < end) {
        while (p < end && svg_separator(*p))
            p++;
        const char *name = p;
        while (p < end && *p != '(')
            p++;
        if (p == end)
            return;
        size_t name_n = (size_t)(p++ - name);
        double v[6] = { 0 }, a[6] = { 1, 0, 0, 1, 0, 0 };
        int got = 0;
        for (; got < 6; got++) {
            while (p < end && svg_separator(*p))
                p++;
            if (!svg_number(&p, end, &v[got]))
                break;
        }
        while (p < end && *p++ != ')')
            ;
        str_trim(&name, &name_n);
        double r = v[0] * RT_PI / 180, c = rt_cos(r), sn = rt_sin(r);
        if (str_is(name, name_n, "matrix") && got == 6)
            memcpy(a, v, sizeof(a));
        else if (str_is(name, name_n, "translate"))
            a[4] = v[0], a[5] = v[1];
        else if (str_is(name, name_n, "scale"))
            a[0] = v[0], a[3] = got > 1 ? v[1] : v[0];
        else if (str_is(name, name_n, "rotate")) {
            a[0] = c, a[1] = sn, a[2] = -sn, a[3] = c;
            a[4] = v[1] - c * v[1] + sn * v[2], a[5] = v[2] - sn * v[1] - c * v[2];
        } else if (str_is(name, name_n, "skewx"))
            a[2] = c != 0 ? sn / c : 0;
        else if (str_is(name, name_n, "skewy"))
            a[1] = c != 0 ? sn / c : 0;
        svg_multiply(m, m, a);
    }
}

bool svg_viewbox(const Xml *x, double box[4])
{
    const char *p, *end;
    size_t n;
    if (!xml_attr(x, "viewBox", &p, &n))
        return false;
    end = p + n;
    for (int k = 0; k < 4; k++) {
        while (p < end && svg_separator(*p))
            p++;
        if (!svg_number(&p, end, &box[k]))
            return false;
    }
    return box[2] > 0 && box[3] > 0;
}

static bool holds(const char *s, size_t n, const char *what)
{
    for (; n; s++, n--)
        if (str_starts(s, n, what))
            return true;
    return false;
}

void svg_fit(double m[6], const double box[4], double w, double h, const char *ratio, size_t n)
{
    double sx = w / box[2], sy = h / box[3];
    if (!holds(ratio, n, "none"))
        sx = sy = holds(ratio, n, "slice") ? RT_MAX(sx, sy) : RT_MIN(sx, sy);
    double ax = holds(ratio, n, "xmin") ? 0 : holds(ratio, n, "xmax") ? 1 : 0.5;
    double ay = holds(ratio, n, "ymin") ? 0 : holds(ratio, n, "ymax") ? 1 : 0.5;
    m[0] = sx, m[1] = m[2] = 0, m[3] = sy;
    m[4] = (w - box[2] * sx) * ax - box[0] * sx, m[5] = (h - box[3] * sy) * ay - box[1] * sy;
}

// (from its ends to its centre as in the SVG specification's notes on arcs)
static void arc(SvgPiece *s, double rx, double ry, double turn, bool large, bool sweep)
{
    double c = rt_cos(turn), sn = rt_sin(turn);
    rx = rx < 0 ? -rx : rx, ry = ry < 0 ? -ry : ry;
    s->kind = SVG_LINE;
    if (!(rx > 0) || !(ry > 0) || (s->x0 == s->x && s->y0 == s->y))
        return;
    double dx = (s->x0 - s->x) / 2, dy = (s->y0 - s->y) / 2, px = c * dx + sn * dy, py = c * dy - sn * dx;
    double off = px * px / (rx * rx) + py * py / (ry * ry), k = 0;
    if (off > 1)
        rx *= rt_sqrt(off), ry *= rt_sqrt(off);
    else if (off > 0)
        k = rt_sqrt((1 - off) / off) * (large == sweep ? -1 : 1);
    double cx = k * rx * py / ry, cy = -k * ry * px / rx;
    double from = rt_atan2((py - cy) / ry, (px - cx) / rx), to = rt_atan2((-py - cy) / ry, (-px - cx) / rx);
    if (sweep && to < from)
        to += 2 * RT_PI;
    else if (!sweep && to > from)
        to -= 2 * RT_PI;
    s->kind = SVG_ARC, s->rx = rx, s->ry = ry, s->turn = turn, s->from = from, s->to = to;
    s->cx = c * cx - sn * cy + (s->x0 + s->x) / 2, s->cy = sn * cx + c * cy + (s->y0 + s->y) / 2;
}

bool svg_path_next(SvgPath *r, SvgPiece *s)
{
    const char *p = r->p, *end = r->end;
    while (p < end && svg_separator(*p))
        p++;
    if (p < end && (*p | 32) >= 'a' && (*p | 32) <= 'z')
        r->now = *p++;
    else if (p >= end || !r->now || (r->now | 32) == 'z')
        return false;
    char now = r->now, kind = now | 32;
    int want = kind == 'c' ? 6 : kind == 's' || kind == 'q' ? 4 : kind == 'a' ? 7 : kind == 'h' || kind == 'v' ? 1
               : kind == 'm' || kind == 'l' || kind == 't' ? 2 : kind == 'z' ? 0 : -1;
    double v[7] = { 0 };
    if (want < 0)
        return false;
    for (int k = 0; k < want; k++) {
        while (p < end && svg_separator(*p))
            p++;
        if (kind == 'a' && (k == 3 || k == 4)) { // (flags may stand with nothing between)
            if (p >= end || (*p != '0' && *p != '1'))
                return false;
            v[k] = *p++ - '0';
        } else if (!svg_number(&p, end, &v[k])) {
            return false;
        }
    }
    r->p = p;
    double ox = now >= 'a' ? r->x : 0, oy = now >= 'a' ? r->y : 0;
    if (kind == 'h')
        v[0] += ox, v[1] = r->y;
    else if (kind == 'v')
        v[1] = v[0] + oy, v[0] = r->x;
    else
        for (int k = kind == 'a' ? 5 : 0; k < want; k++)
            v[k] += (k - (kind == 'a')) % 2 ? oy : ox;
    bool after_cubic = r->before == 'c' || r->before == 's', after_quad = r->before == 'q' || r->before == 't';
    *s = (SvgPiece) { .kind = SVG_LINE, .x0 = r->x, .y0 = r->y, .x = v[0], .y = v[1] };
    if (kind == 'm') {
        s->kind = SVG_MOVE;
        r->sx = v[0], r->sy = v[1];
        r->now = now == 'm' ? 'l' : 'L';
    } else if (kind == 'z') {
        s->kind = SVG_CLOSE, s->x = r->sx, s->y = r->sy;
    } else if (kind == 'a') {
        s->x = v[5], s->y = v[6];
        arc(s, v[0], v[1], v[2] * RT_PI / 180, v[3] > 0, v[4] > 0);
    } else if (kind == 'c' || kind == 's') {
        s->kind = SVG_CURVE, s->x = v[want - 2], s->y = v[want - 1];
        s->h[0] = kind == 'c' ? v[0] : after_cubic ? 2 * r->x - r->hx : r->x;
        s->h[1] = kind == 'c' ? v[1] : after_cubic ? 2 * r->y - r->hy : r->y;
        s->h[2] = r->hx = v[want - 4], s->h[3] = r->hy = v[want - 3];
    } else if (kind == 'q' || kind == 't') {
        r->hx = kind == 'q' ? v[0] : after_quad ? 2 * r->x - r->hx : r->x;
        r->hy = kind == 'q' ? v[1] : after_quad ? 2 * r->y - r->hy : r->y;
        s->kind = SVG_CURVE, s->x = v[want - 2], s->y = v[want - 1];
        s->h[0] = r->x + (r->hx - r->x) * 2 / 3, s->h[1] = r->y + (r->hy - r->y) * 2 / 3;
        s->h[2] = s->x + (r->hx - s->x) * 2 / 3, s->h[3] = s->y + (r->hy - s->y) * 2 / 3;
    }
    r->x = s->x, r->y = s->y, r->before = kind;
    return true;
}
