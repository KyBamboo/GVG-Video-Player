// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// xml.h - XML taken a tag at a time, in UTF-8: what 3MF needs of it. Names come without their prefix ("color" for
// "m:color"), comments, declarations and document types are passed over, and nothing outside the text is ever fetched.
#pragma once
#include "rt.h"

typedef struct Xml {
    const char *start, *p, *end;
    const char *name; // the tag's, without its prefix
    size_t name_len;
    const char *attrs, *attrs_end;
    bool opens, closes; // <a>: opens; </a>: closes; <a/>: both
} Xml;

void xml_start(Xml *x, const char *text, size_t size);
bool xml_next(Xml *x); // the next tag; false at the end
bool xml_is(const Xml *x, const char *name);

// The tag's attributes one by one: at starts NULL; false after the last
typedef struct XmlAttr {
    const char *at;
    const char *name, *v; // (its name without the prefix; its value as written)
    size_t name_len, n;
} XmlAttr;
bool xml_attr_next(const Xml *x, XmlAttr *a);
// One by its name; false (n 0) if it has none
bool xml_attr(const Xml *x, const char *name, const char **v, size_t *n);
// A value with its &amp; and the like taken back to what they stand for, NUL after it; how long it is
size_t xml_plain(const char *v, size_t n, char *out, size_t cap);
