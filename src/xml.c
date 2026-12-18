// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// xml.c - a small XML reader. See xml.h.
#include "xml.h"

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool starts(const char *p, const char *end, const char *with)
{
    while (*with && p < end && *p == *with)
        p++, with++;
    return !*with;
}

// Past the next `what`, or the end
static const char *past(const char *p, const char *end, const char *what)
{
    for (; p < end; p++)
        if (*p == *what && starts(p, end, what))
            return p + rt_strlen(what);
    return end;
}

void xml_start(Xml *x, const char *text, size_t size)
{
    memset(x, 0, sizeof(*x));
    x->start = x->p = text;
    x->end = text + size;
}

bool xml_next(Xml *x)
{
    const char *p = x->p, *end = x->end;
    for (;;) {
        while (p < end && *p != '<')
            p++;
        if (p >= end)
            break;
        if (starts(p, end, "<!--")) {
            p = past(p + 4, end, "-->");
        } else if (starts(p, end, "<![CDATA[")) {
            p = past(p + 9, end, "]]>");
        } else if (p + 1 < end && p[1] == '?') {
            p = past(p + 2, end, "?>");
        } else if (p + 1 < end && p[1] == '!') { // a document type, perhaps with more in [ ]
            int deep = 0;
            for (; p < end; p++) {
                deep += *p == '[' ? 1 : *p == ']' ? -1 : 0;
                if (*p == '>' && deep <= 0)
                    break;
            }
        } else {
            p++;
            x->opens = !(p < end && *p == '/');
            x->closes = !x->opens;
            p += x->closes;
            x->name = p;
            while (p < end && !is_space(*p) && *p != '>' && *p != '/') {
                if (*p == ':')
                    x->name = p + 1;
                p++;
            }
            x->name_len = (size_t)(p - x->name);
            x->attrs = p;
            char quote = 0;
            for (; p < end && (quote || *p != '>'); p++) // ('>' may be in a value)
                if (quote ? *p == quote : *p == '"' || *p == '\'')
                    quote = quote ? 0 : *p;
            if (p >= end)
                break; // (cut short in the middle of it)
            x->attrs_end = p;
            if (x->opens && p > x->attrs && p[-1] == '/')
                x->closes = true, x->attrs_end--;
            x->p = p + 1;
            return true;
        }
    }
    x->p = end;
    return false;
}

bool xml_is(const Xml *x, const char *name)
{
    size_t i = 0;
    for (; i < x->name_len; i++)
        if (x->name[i] != name[i]) // (name[]'s NUL stops it)
            return false;
    return !name[i];
}

bool xml_attr_next(const Xml *x, XmlAttr *a)
{
    const char *p = a->at ? a->at : x->attrs, *end = x->attrs_end;
    while (p < end && (is_space(*p) || *p == '/'))
        p++;
    a->name = p;
    while (p < end && *p != '=' && !is_space(*p)) {
        if (*p == ':')
            a->name = p + 1;
        p++;
    }
    a->name_len = (size_t)(p - a->name);
    while (p < end && is_space(*p))
        p++;
    if (p >= end || *p != '=')
        return false;
    p++;
    while (p < end && is_space(*p))
        p++;
    if (p >= end || (*p != '"' && *p != '\''))
        return false;
    char quote = *p++;
    a->v = p;
    while (p < end && *p != quote)
        p++;
    a->n = (size_t)(p - a->v);
    a->at = p < end ? p + 1 : p;
    return true;
}

bool xml_attr(const Xml *x, const char *name, const char **v, size_t *n)
{
    XmlAttr a = { 0 };
    size_t len = rt_strlen(name);
    while (xml_attr_next(x, &a))
        if (a.name_len == len && !memcmp(a.name, name, len)) {
            *v = a.v, *n = a.n;
            return true;
        }
    *v = NULL, *n = 0;
    return false;
}

size_t xml_plain(const char *v, size_t n, char *out, size_t cap)
{
    static const struct { const char *s; char c; } known[] = {
        { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' },
    };
    size_t o = 0;
    for (size_t i = 0; i < n && o + 5 < cap;) {
        size_t used = 0;
        if (v[i] == '&') {
            for (int k = 0; k < 5 && !used; k++)
                if (starts(v + i, v + n, known[k].s)) {
                    out[o++] = known[k].c;
                    used = rt_strlen(known[k].s);
                }
            if (!used && i + 3 < n && v[i + 1] == '#') { // a character by its number
                bool hex = v[i + 2] == 'x' || v[i + 2] == 'X';
                uint32_t c = 0;
                size_t k = i + 2 + hex;
                for (; k < n && v[k] != ';' && c < 0x110000; k++) {
                    int d = v[k] >= '0' && v[k] <= '9' ? v[k] - '0' : (v[k] | 32) >= 'a' && (v[k] | 32) <= 'f' ? (v[k] | 32) - 'a' + 10 : 99;
                    if (d >= (hex ? 16 : 10))
                        break;
                    c = c * (hex ? 16 : 10) + (uint32_t)d;
                }
                if (k < n && v[k] == ';' && c && c < 0x110000) {
                    if (c < 0x80) {
                        out[o++] = (char)c;
                    } else if (c < 0x800) {
                        out[o++] = (char)(0xc0 | c >> 6), out[o++] = (char)(0x80 | (c & 63));
                    } else if (c < 0x10000) {
                        out[o++] = (char)(0xe0 | c >> 12), out[o++] = (char)(0x80 | (c >> 6 & 63)), out[o++] = (char)(0x80 | (c & 63));
                    } else {
                        out[o++] = (char)(0xf0 | c >> 18), out[o++] = (char)(0x80 | (c >> 12 & 63));
                        out[o++] = (char)(0x80 | (c >> 6 & 63)), out[o++] = (char)(0x80 | (c & 63));
                    }
                    used = k + 1 - i;
                }
            }
        }
        if (!used) {
            out[o++] = v[i];
            used = 1;
        }
        i += used;
    }
    if (cap)
        out[o] = 0;
    return o;
}
