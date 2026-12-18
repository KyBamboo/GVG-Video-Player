// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// fbx_tree.c - FBX's records, from both kinds of file. See fbx.h.
//
// Binary: "Kaydara FBX Binary  ", 00 1a 00, the version, then records: where the record ends in the file, how many
// values it has and how many bytes they take (each 4 bytes, or 8 from version 7.5 on), its name's length (1) and name,
// the values, and up to its end the records inside it, after the last of them an empty one of all zeros. A value is a
// letter for its type and the value; arrays have their length, whether they're deflated (zlib) and the packed size.
//
// Text: "Name: value, value { records }" with ';' before comments. A list goes on in the next line after a comma, or
// where the next line begins with one. Version 7 writes an array as "*3 { a: 1,2,3 }".
//
// Both are read without recursion, and only where each record is: its values are gone through when they're wanted.
#include "fbx.h"
#include "inflate.h"

#define MAX_NODES ((size_t)40000000)
#define MAX_DEPTH 100                 // records in records: deeper ones are passed over
#define MAX_NUMBERS 300000000         // in one array

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64(const uint8_t *p)
{
    return u32(p) | (uint64_t)u32(p + 4) << 32;
}

typedef struct Open { // a record whose inside is being read
    const uint8_t *end; // (binary)
    uint32_t node, last; // the last one found in it
} Open;

static uint32_t add_node(FbxTree *t, Open *in)
{
    if (t->count >= MAX_NODES) {
        model_fail(t->m, "too many parts (over %d million)", (int)(MAX_NODES / 1000000));
        return 0;
    }
    if (!model_room((void **)&t->n, &t->cap, t->count + 1, sizeof(t->n[0]))) {
        model_fail(t->m, "not enough memory for this model");
        return 0;
    }
    uint32_t i = (uint32_t)t->count++;
    memset(&t->n[i], 0, sizeof(t->n[i]));
    if (in->last)
        t->n[in->last].next = i;
    else
        t->n[in->node].child = i;
    in->last = i;
    return i;
}

static void read_binary(FbxTree *t)
{
    bool wide = t->version >= 7500;
    size_t head = wide ? 25 : 13, size = (size_t)(t->end - t->d);
    Open open[MAX_DEPTH];
    int depth = 0;
    open[0] = (Open){ t->end, FBX_ROOT, 0 };
    const uint8_t *p = t->d + 27;
    for (size_t turns = 0; !t->m->failed; turns++) {
        if (!(turns & 0xffff) && model_cancelled(t->m))
            return;
        Open *in = &open[depth];
        bool more = (size_t)(in->end - p) >= head;
        uint64_t end = !more ? 0 : wide ? u64(p) : u32(p);
        if (!end) { // the last one in here, or there's no room for one
            t->damaged |= !more && p != in->end;
            if (!depth)
                break;
            p = in->end;
            depth--;
            continue;
        }
        uint64_t nv = wide ? u64(p + 8) : u32(p + 4), len = wide ? u64(p + 16) : u32(p + 8);
        size_t name_len = p[head - 1], at = (size_t)(p - t->d), stop = (size_t)(in->end - t->d);
        if (end > stop) { // (a file cut short: as far as it goes)
            t->damaged = true;
            end = end > size ? stop : 0;
        }
        if (end < at + head + name_len) { // nothing to be made of it, nor of what comes after it in here
            t->damaged = true;
            if (!depth)
                break;
            p = in->end;
            depth--;
            continue;
        }
        uint32_t i = add_node(t, in);
        if (!i)
            return;
        FbxNode *n = &t->n[i];
        n->name = (const char *)p + head;
        n->name_len = (uint32_t)name_len;
        n->v = p + head + name_len;
        if (len > end - (at + head + name_len)) {
            t->damaged = true;
            len = end - (at + head + name_len);
        }
        n->v_end = n->v + len;
        n->nv = (uint32_t)RT_MIN(nv, (uint64_t)UINT32_MAX);
        p = n->v_end;
        const uint8_t *e = t->d + end;
        if (p < e && depth + 1 < MAX_DEPTH)
            open[++depth] = (Open){ e, i, 0 };
        else
            p = e;
    }
}

// Past blanks, line ends and comments; whether a line ended among them
static bool blanks(const uint8_t **p, const uint8_t *end)
{
    const uint8_t *s = *p;
    bool line = false;
    for (; s < end; s++) {
        if (*s == '\n' || *s == '\r') {
            line = true;
        } else if (*s == ';') {
            while (s + 1 < end && s[1] != '\n' && s[1] != '\r')
                s++;
        } else if (*s != ' ' && *s != '\t') {
            break;
        }
    }
    *p = s;
    return line;
}

// Past one value: text in quotes, or whatever runs up to the next blank, comma, brace or quote
static const uint8_t *past_value(const uint8_t *p, const uint8_t *end)
{
    if (p < end && *p == '"') {
        p++;
        while (p < end && *p != '"')
            p++;
        return p < end ? p + 1 : p;
    }
    while (p < end && *p != ',' && *p != '{' && *p != '}' && *p != '"' && *p > ' ')
        p++;
    return p;
}

// Past a record's values, which start at p
static const uint8_t *past_values(const uint8_t *p, const uint8_t *end)
{
    const uint8_t *last = p;
    bool comma = false;
    for (;;) {
        bool line = blanks(&p, end);
        if (p >= end || *p == '{' || *p == '}' || (line && !comma && *p != ','))
            return last;
        comma = *p == ',';
        const uint8_t *q = comma ? p + 1 : past_value(p, end);
        if (q == p) // (a control character: passed over)
            q++;
        last = p = q;
    }
}

static void read_text(FbxTree *t)
{
    Open open[MAX_DEPTH];
    int depth = 0;
    size_t deeper = 0; // braces open past MAX_DEPTH, or where there's no record for them
    open[0] = (Open){ NULL, FBX_ROOT, 0 };
    const uint8_t *p = t->d, *end = t->end;
    for (size_t turns = 0; !t->m->failed; turns++) {
        if (!(turns & 0x3fff)) {
            if (model_cancelled(t->m))
                return;
            model_progress(t->m, (size_t)(p - t->d), (size_t)(end - t->d) * 2);
        }
        blanks(&p, end);
        if (p >= end)
            break;
        if (*p == '}') {
            p++;
            if (deeper)
                deeper--;
            else if (depth)
                depth--;
            continue;
        }
        if (*p == '{') {
            p++;
            deeper++;
            continue;
        }
        const uint8_t *q = p;
        while (q < end && *q != ':' && *q != '"' && *q != ',' && *q != '{' && *q != '}' && *q != '\n' && *q != '\r' && *q != ';')
            q++;
        if (q >= end || *q != ':' || q == p || q - p > 255) { // not a record: whatever it is, past it
            if (q == p)
                q = past_value(p, end);
            p = q > p ? q : p + 1;
            continue;
        }
        uint32_t i = add_node(t, &open[depth]);
        if (!i)
            return;
        FbxNode *n = &t->n[i];
        n->name = (const char *)p;
        n->name_len = (uint32_t)(q - p);
        n->v = q + 1;
        n->v_end = p = past_values(q + 1, end);
        blanks(&p, end);
        if (p < end && *p == '{') {
            p++;
            if (!deeper && depth + 1 < MAX_DEPTH)
                open[++depth] = (Open){ NULL, i, 0 };
            else
                deeper++;
        }
    }
    t->damaged |= depth > 0;
}

// What version a text file is: its header says, or the comment it begins with
static int text_version(const FbxTree *t)
{
    uint32_t i = fbx_child(t, fbx_child(t, FBX_ROOT, "FBXHeaderExtension", 0), "FBXVersion", 0);
    FbxValues it = fbx_values(t, i);
    FbxValue v;
    if (i && fbx_next(&it, &v) && v.kind == FBX_INT && v.i > 0 && v.i < 100000)
        return (int)v.i;
    const char *p = (const char *)t->d, *end = (const char *)t->end;
    int64_t a, b, c;
    if (end - p < 12 || memcmp(p, "; FBX ", 6))
        return 0;
    p += 6;
    if (!text_int(&p, end, &a) || p >= end || *p++ != '.' || !text_int(&p, end, &b) || p >= end || *p++ != '.'
        || !text_int(&p, end, &c) || a < 1 || a > 20 || b < 0 || b > 9)
        return 0;
    return (int)(a * 1000 + b * 100);
}

bool fbx_tree(FbxTree *t, Model *m, const uint8_t *d, size_t size)
{
    static const char magic[] = "Kaydara FBX Binary  ";
    memset(t, 0, sizeof(*t));
    t->m = m;
    t->d = d;
    t->end = d + size;
    if (!model_room((void **)&t->n, &t->cap, 1024, sizeof(t->n[0])))
        return model_fail(m, "not enough memory for this model");
    memset(t->n, 0, 2 * sizeof(t->n[0]));
    t->count = 2;
    t->binary = size >= sizeof(magic) - 1 && !memcmp(d, magic, sizeof(magic) - 1);
    if (t->binary) {
        if (size >= 27) {
            t->version = (int)RT_MIN(u32(d + 23), 100000u);
            read_binary(t);
        }
        if (!t->n[FBX_ROOT].child)
            model_fail(m, "this FBX file is cut short or damaged");
    } else {
        if (size >= 3 && d[0] == 0xef && d[1] == 0xbb && d[2] == 0xbf)
            t->d += 3;
        read_text(t);
        t->version = text_version(t);
        if (!fbx_child(t, FBX_ROOT, "Objects", 0) && !fbx_child(t, FBX_ROOT, "FBXHeaderExtension", 0))
            model_fail(m, "not an FBX file");
    }
    return !m->failed && !model_cancelled(m);
}

void fbx_tree_free(FbxTree *t)
{
    rt_free(t->n);
    rt_free(t->buf);
    t->n = NULL;
    t->buf = NULL;
}

bool fbx_named(const FbxTree *t, uint32_t node, const char *name)
{
    const FbxNode *n = &t->n[node];
    size_t len = rt_strlen(name);
    return n->name_len == len && !memcmp(n->name, name, len);
}

uint32_t fbx_child(const FbxTree *t, uint32_t node, const char *name, uint32_t after)
{
    for (uint32_t i = after ? t->n[after].next : t->n[node].child; i; i = t->n[i].next)
        if (fbx_named(t, i, name))
            return i;
    return 0;
}

// ---------------------------------------------------------------------------
// Values

FbxValues fbx_values(const FbxTree *t, uint32_t node)
{
    const FbxNode *n = &t->n[node];
    FbxValues it = { n->v, n->v_end, t->binary ? n->nv : UINT32_MAX, t->binary };
    return it;
}

static size_t element(char of)
{
    return of == 'd' || of == 'l' ? 8 : of == 'f' || of == 'i' ? 4 : 1;
}

static bool next_binary(FbxValues *it, FbxValue *v)
{
    const uint8_t *p = it->p;
    size_t left = (size_t)(it->end - p);
    if (!it->left || !left)
        return false;
    it->left--;
    it->p = it->end; // (the last, if it turns out not to fit)
    char type = (char)*p++;
    left--;
    size_t size = 0;
    float f;
    switch (type) {
    case 'C': case 'B': case 'Z':
        size = 1;
        if (left >= size)
            v->i = (int8_t)p[0];
        break;
    case 'Y':
        size = 2;
        if (left >= size)
            v->i = (int16_t)(p[0] | p[1] << 8);
        break;
    case 'I':
        size = 4;
        if (left >= size)
            v->i = (int32_t)u32(p);
        break;
    case 'L':
        size = 8;
        if (left >= size)
            v->i = (int64_t)u64(p);
        break;
    case 'F':
        size = 4;
        if (left >= size) {
            uint32_t bits = u32(p);
            memcpy(&f, &bits, 4);
            v->d = f;
        }
        break;
    case 'D':
        size = 8;
        if (left >= size) {
            uint64_t bits = u64(p);
            memcpy(&v->d, &bits, 8);
        }
        break;
    case 'S': case 'R':
        if (left < 4 || u32(p) > left - 4)
            return false;
        v->kind = type == 'S' ? FBX_TEXT : FBX_BYTES;
        v->s = (const char *)p + 4;
        v->n = u32(p);
        it->p = p + 4 + v->n;
        return true;
    case 'd': case 'f': case 'i': case 'l': case 'b': case 'c':
        if (left < 12)
            return false;
        v->kind = FBX_ARRAY;
        v->of = type;
        v->count = u32(p);
        v->deflated = u32(p + 4) != 0;
        v->s = (const char *)p + 12;
        if (v->deflated) {
            v->n = u32(p + 8);
        } else {
            uint64_t bytes = (uint64_t)v->count * element(type);
            if (bytes > left - 12)
                return false;
            v->n = (size_t)bytes;
        }
        if (v->n > left - 12)
            return false;
        it->p = (const uint8_t *)v->s + v->n;
        return true;
    default:
        return false; // (how long it is can't be known)
    }
    if (left < size)
        return false;
    v->kind = type == 'F' || type == 'D' ? FBX_REAL : FBX_INT;
    if (v->kind == FBX_INT)
        v->d = (double)v->i;
    it->p = p + size;
    return true;
}

static bool next_text(FbxValues *it, FbxValue *v)
{
    const uint8_t *p = it->p, *end = it->end;
    for (;;) {
        blanks(&p, end);
        if (p >= end) {
            it->p = end;
            return false;
        }
        if (*p > ' ' && *p != ',' && *p != '{' && *p != '}')
            break;
        p++;
    }
    const uint8_t *e = past_value(p, end);
    it->p = e;
    if (*p == '"') {
        v->kind = FBX_TEXT;
        v->s = (const char *)p + 1;
        v->n = (size_t)(e - p) - 1;
        v->n -= v->n && e[-1] == '"';
        return true;
    }
    const uint8_t *q = p;
    bool minus = *q == '-';
    q += *q == '-' || *q == '+';
    uint64_t n = 0;
    const uint8_t *digits = q;
    while (q < e && *q >= '0' && *q <= '9')
        n = n * 10 + (uint64_t)(*q++ - '0');
    if (q == e && q > digits && q - digits < 20) { // whole (all 64 bits of it: an object's number may use them)
        v->kind = FBX_INT;
        v->i = (int64_t)(minus ? 0 - n : n);
        v->d = minus ? -(double)n : (double)n;
        return true;
    }
    const char *s = (const char *)p;
    if (text_double(&s, (const char *)e, &v->d) && s == (const char *)e) {
        v->kind = FBX_REAL;
        return true;
    }
    v->kind = FBX_WORD;
    v->s = (const char *)p;
    v->n = (size_t)(e - p);
    return true;
}

bool fbx_next(FbxValues *it, FbxValue *v)
{
    memset(v, 0, sizeof(*v));
    return it->p < it->end && (it->binary ? next_binary(it, v) : next_text(it, v));
}

const char *fbx_text(const FbxTree *t, uint32_t node, size_t *n)
{
    FbxValues it = fbx_values(t, node);
    FbxValue v;
    *n = 0;
    while (node && fbx_next(&it, &v))
        if (v.kind == FBX_TEXT) {
            *n = v.n;
            return v.s;
        }
    return NULL;
}

static int32_t to_int(double d)
{
    return d > -2147483648.0 && d < 2147483647.0 ? (int32_t)d : INT32_MAX; // (NaN too)
}

typedef struct Numbers { // a growing list of one kind or the other
    void *v;
    size_t n, cap;
    bool ints;
} Numbers;

static bool put(FbxTree *t, Numbers *to, double d, int64_t i, bool whole)
{
    if (to->n == to->cap && !model_room(&to->v, &to->cap, to->n + 1, to->ints ? 4 : 8))
        return model_fail(t->m, "not enough memory for this model");
    if (to->ints)
        ((int32_t *)to->v)[to->n++] = !whole ? to_int(d) : i >= INT32_MIN && i <= INT32_MAX ? (int32_t)i : INT32_MAX;
    else
        ((double *)to->v)[to->n++] = d;
    return true;
}

static void put_array(FbxTree *t, Numbers *to, const FbxValue *v)
{
    size_t each = element(v->of), n = v->count;
    const uint8_t *d = (const uint8_t *)v->s;
    if (!n)
        return;
    if (v->deflated) {
        size_t len = 0;
        if (n > MAX_NUMBERS || !inflate_data(d, v->n, true, &t->buf, &t->cbuf, &len, n * each)) {
            t->damaged = true;
            return;
        }
        d = t->buf;
        if (len / each < n) {
            t->damaged = true;
            n = len / each;
        }
    }
    if (!n)
        return;
    if (!model_room(&to->v, &to->cap, to->n + n, to->ints ? 4 : 8)) {
        model_fail(t->m, "not enough memory for this model");
        return;
    }
    for (size_t i = 0; i < n; i++, d += each) {
        double x;
        int64_t k = 0;
        bool whole = true;
        if (v->of == 'd') {
            uint64_t bits = u64(d);
            memcpy(&x, &bits, 8);
            whole = false;
        } else if (v->of == 'f') {
            float f;
            uint32_t bits = u32(d);
            memcpy(&f, &bits, 4);
            x = f;
            whole = false;
        } else {
            k = v->of == 'i' ? (int32_t)u32(d) : v->of == 'l' ? (int64_t)u64(d) : d[0];
            x = (double)k;
        }
        if (!put(t, to, x, k, whole))
            return;
    }
}

static void numbers(FbxTree *t, uint32_t node, Numbers *to)
{
    uint32_t a = t->binary || !node ? 0 : fbx_child(t, node, "a", 0);
    FbxValues it = fbx_values(t, a ? a : node);
    FbxValue v;
    for (size_t i = 0; node && !t->m->failed && fbx_next(&it, &v); i++) {
        if (!(i & 0xffff) && model_cancelled(t->m))
            return;
        if (v.kind == FBX_ARRAY)
            put_array(t, to, &v);
        else if (v.kind == FBX_INT || v.kind == FBX_REAL)
            put(t, to, v.d, v.i, v.kind == FBX_INT);
        else if (v.kind != FBX_WORD || v.s[0] != '*')
            put(t, to, 1e300, 0, false);
    }
}

void fbx_reals(FbxTree *t, uint32_t node, double **out, size_t *n)
{
    Numbers to = { NULL, 0, 0, false };
    numbers(t, node, &to);
    *out = to.v;
    *n = to.n;
}

void fbx_ints(FbxTree *t, uint32_t node, int32_t **out, size_t *n)
{
    Numbers to = { NULL, 0, 0, true };
    numbers(t, node, &to);
    *out = to.v;
    *n = to.n;
}
