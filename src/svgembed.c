// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgembed.c - data: addresses (RFC 2397, as the URL and Fetch standards read them), and SVGs that are pictures in
// others. See svgembed.h.
// How large such a drawing is laid out is as Edge has it: one with a viewBox for all of its picture's place, which its own
// preserveAspectRatio fits it into (the <image>'s counts only if it's "none"); one without is stretched over the place from
// the size it says it has.
#include "svgembed.h"

static int digit(char c) // of sixteen
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

static bool blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static int sixth(char c) // a base64 digit's value
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
           : c == '+' ? 62 : c == '/' ? 63 : -1;
}

// In its own place; false: it's something else
static bool from_base64(char *d, size_t *size)
{
    size_t n = 0, out = 0;
    for (size_t i = 0; i < *size; i++)
        if (!blank(d[i]))
            d[n++] = d[i];
    for (int k = 0, whole = !(n & 3); k < 2 && whole && n && d[n - 1] == '='; k++)
        n--;
    if ((n & 3) == 1)
        return false;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        int s = sixth(d[i]);
        if (s < 0)
            return false;
        v = v << 6 | (uint32_t)s;
        if (i & 3)
            d[out++] = (char)(v >> (6 - 2 * (i & 3)));
    }
    *size = out;
    return true;
}

static bool take_type(SvgStr address, char type[48], const char **after) // (after: what comes next, past the type)
{
    const char *p = address.s, *end = p + address.n;
    while (p < end && (uint8_t)*p <= ' ')
        p++;
    if (!str_starts(p, (size_t)(end - p), "data:"))
        return false;
    p += 5;
    size_t n = 0;
    for (; p < end && *p != ';' && *p != ','; p++)
        if (n < 47 && !blank(*p))
            type[n++] = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
    type[n] = 0;
    *after = p;
    return p < end;
}

bool svg_data_is_svg(SvgStr address)
{
    char type[48];
    const char *p;
    return address.n && take_type(address, type, &p) && str_is(type, rt_strlen(type), "image/svg+xml");
}

uint8_t *svg_data(SvgStr address, size_t *size, char type[48])
{
    *size = 0;
    const char *p;
    if (!address.n || !take_type(address, type, &p))
        return NULL;
    size_t left = (size_t)(address.s + address.n - p), cap = left + 8;
    char *d = rt_alloc(cap);
    if (!d)
        return NULL;
    size_t n = xml_plain(p, left, d, cap), i = 0;
    while (i < n && d[i] != ',')
        i++;
    size_t head = i;
    while (head && blank(d[head - 1]))
        head--;
    bool base64 = head >= 7 && str_is(d + head - 6, 6, "base64");
    if (base64) { // (";base64" last of what it says, maybe with spaces)
        for (head -= 6; head && blank(d[head - 1]); head--)
            ;
        base64 = head && d[head - 1] == ';';
    }
    bool ok = i++ < n;
    size_t end = n, out = 0;
    while (end > i && (uint8_t)d[end - 1] <= ' ')
        end--;
    for (; i < end && d[i] != '#'; i++) { // (from there on it's about which part of it)
        if (d[i] == '%' && i + 2 < end && digit(d[i + 1]) >= 0 && digit(d[i + 2]) >= 0)
            d[out++] = (char)(digit(d[i + 1]) << 4 | digit(d[i + 2])), i += 2;
        else if (d[i] != '\t' && d[i] != '\n' && d[i] != '\r')
            d[out++] = d[i];
    }
    if (!ok || (base64 && !from_base64(d, &out)) || !out) {
        rt_free(d);
        return NULL;
    }
    d[out] = 0;
    *size = out;
    return (uint8_t *)d;
}

static double own_size(const Xml *x, const char *name, bool *none) // (none: it says 0, and then has no size at all)
{
    SvgStr s;
    double v;
    if (!xml_attr(x, name, &s.s, &s.n))
        return 0;
    str_trim(&s.s, &s.n);
    const char *p = s.s, *end = p + s.n;
    if (!s.n || end[-1] == '%' || !svg_length(&p, end, 16, 16, 0, &v) || v < 0)
        return 0;
    *none |= v == 0;
    return v;
}

static bool is(const XmlAttr *a, const char *name)
{
    size_t n = rt_strlen(name);
    return a->name_len == n && !memcmp(a->name, name, n) && a->name[-1] != ':';
}

// The first tag, if it's an <svg>'s: a prefixed one is (it has a namespace then), another only if it says so itself
static bool root_of(const char *text, size_t size, Xml *x)
{
    xml_start(x, text, size);
    if (!xml_next(x) || !x->opens || x->closes || !xml_is(x, "svg"))
        return false;
    XmlAttr a = { 0 };
    bool it = x->name[-1] == ':';
    while (!it && xml_attr_next(x, &a))
        it = is(&a, "xmlns") && str_is(a.v, a.n, "http://www.w3.org/2000/svg");
    return it;
}

bool svg_embedded(SvgStr address, SvgEmbedded *e)
{
    char type[48];
    memset(e, 0, sizeof(*e));
    e->text = (char *)svg_data(address, &e->size, type);
    Xml x;
    bool ok = e->text && root_of(e->text, e->size, &x), none = false;
    if (ok) {
        e->w = own_size(&x, "width", &none), e->h = own_size(&x, "height", &none);
        if (none)
            e->w = e->h = 0;
        e->box[2] = e->box[3] = -1;
        e->has_box = svg_viewbox(&x, e->box);
        ok = e->box[2] != 0 && e->box[3] != 0; // (of no size: nothing's drawn)
    }
    if (!ok) {
        rt_free(e->text);
        memset(e, 0, sizeof(*e));
    }
    return ok;
}

void svg_embedded_size(const SvgEmbedded *e, double w, double h, double size[2])
{
    double ratio = e->w > 0 && e->h > 0 ? e->w / e->h : e->has_box ? e->box[2] / e->box[3] : 0;
    size[0] = e->w, size[1] = e->h;
    if (e->w > 0 && e->h > 0)
        return;
    if (!(ratio > 0)) // (nothing's said of it)
        size[0] = e->w > 0 ? e->w : w, size[1] = e->h > 0 ? e->h : h;
    else if (e->w > 0)
        size[1] = e->w / ratio;
    else if (e->h > 0)
        size[0] = e->h * ratio;
    else // as large as it goes in
        size[0] = RT_MIN(w, h * ratio), size[1] = RT_MIN(h, w / ratio);
}

char *svg_embedded_text(const SvgEmbedded *e, double w, double h, bool stretched, double *view_w, double *view_h, size_t *size)
{
    double own[2] = { w, h };
    if (stretched)
        svg_embedded_size(e, w, h, own);
    else if (!e->has_box)
        own[0] = e->w > 0 ? e->w : w, own[1] = e->h > 0 ? e->h : h;
    *view_w = own[0], *view_h = own[1];
    *size = 0;
    Xml x;
    if (!root_of(e->text, e->size, &x))
        return NULL;
    SvgBuf b = { 0 };
    XmlAttr a = { 0 };
    bool named = false;
    svgbuf_put(&b, e->text, (size_t)(x.attrs - e->text));
    svgbuf_puts(&b, " width=\"");
    svgbuf_number(&b, own[0]);
    svgbuf_puts(&b, "\" height=\"");
    svgbuf_number(&b, own[1]);
    svgbuf_puts(&b, "\" overflow=\"visible\""); // (what shows of it is for its picture's place to say)
    const char *done = x.attrs;
    while (xml_attr_next(&x, &a)) {
        named |= is(&a, "xmlns");
        if (!is(&a, "width") && !is(&a, "height") && !is(&a, "overflow"))
            continue;
        svgbuf_put(&b, done, (size_t)(a.name - done));
        done = RT_MIN(a.v + a.n + 1, x.attrs_end);
    }
    if (!named) // (its names have a prefix; those that svgeffect.c and svgstyle.c put in don't)
        svgbuf_puts(&b, " xmlns=\"http://www.w3.org/2000/svg\"");
    svgbuf_puts(&b, " ");
    svgbuf_put(&b, done, (size_t)(e->text + e->size - done));
    if (b.failed) {
        rt_free(b.d);
        return NULL;
    }
    *size = b.n;
    return b.d;
}
