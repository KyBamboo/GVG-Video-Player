// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// obj.c - Wavefront OBJ: a text file of places (v), picture coordinates (vt), normals (vn) and the faces and lines made
// of them (f, l), each naming its corners by number: from 1 up, or from -1 back through those given so far. Colours and
// pictures are in a file beside it (mtllib), which faces take by name (usemtl). Some programs put a colour after each
// place instead; those are read too.
#include "model.h"

#define MAX_MTL ((size_t)64 << 20)
#define MAX_PICTURE ((size_t)256 << 20)

typedef struct Place {
    V3 p;
    uint32_t rgba;  // 0: none given
    uint32_t first; // the first vertex made here, + 1 (0: none)
} Place;

typedef struct Made { // a vertex made: what it was made of, and the next one at the same place
    int32_t vt, vn;
    uint32_t material, next;
} Made;

typedef struct Material {
    double kd[3], d;
    bool colored;       // it has a Kd or a map_Kd
    const char *map;    // its picture's file name, as written
    size_t map_len;
    int texture;        // (looked up when first used) -1: none; -2: not yet
} Material;

typedef struct Library { // a .mtl file's text: names point into it
    uint8_t *d;
} Library;

typedef struct Obj {
    Model *m;
    Place *v;
    float (*vt)[2];
    V3 *vn;
    Made *made;
    Material *mat;
    Library *lib;
    size_t nv, nvt, nvn, nmat, nlib, cv, cvt, cvn, cmade, cmat, clib;
    NameMap names, pictures;
    uint32_t now; // the material faces have now, + 1 (0: none)
    uint32_t *face;
    V3 *face_at;
    size_t cface, cface_at;
    Cdt cdt;
    bool curves;
} Obj;

static bool no_memory(Obj *o)
{
    return model_fail(o->m, "not enough memory for this model");
}

// The line from *p, *p moved to the next one; spaces round it taken off
static void next_line(const char **p, const char *end, const char **s, const char **e)
{
    const char *a = *p, *b = a;
    while (b < end && *b != '\n' && *b != '\r')
        b++;
    *p = b < end ? b + 1 : b;
    while (a < b && (*a == ' ' || *a == '\t'))
        a++;
    while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
        b--;
    *s = a, *e = b;
}

// The word at *s, *s moved past it and the spaces after
static size_t word(const char **s, const char *e, const char **w)
{
    const char *p = *s;
    *w = p;
    while (p < e && *p != ' ' && *p != '\t')
        p++;
    size_t n = (size_t)(p - *w);
    text_spaces(&p, e);
    *s = p;
    return n;
}

// ---------------------------------------------------------------------------
// Materials

static bool is_number(const char *w, size_t n)
{
    const char *p = w;
    double d;
    return text_double(&p, w + n, &d) && p == w + n;
}

static void read_materials(Obj *o, const char *p, const char *end)
{
    Material *mat = NULL;
    while (p < end && !o->m->failed) {
        const char *s, *e, *w;
        next_line(&p, end, &s, &e);
        size_t n = word(&s, e, &w);
        double c[3];
        if (text_is(w, n, "newmtl")) {
            if (!model_room((void **)&o->mat, &o->cmat, o->nmat + 1, sizeof(o->mat[0]))
                || !names_set(&o->names, s, (size_t)(e - s), (uint32_t)o->nmat)) {
                no_memory(o);
                return;
            }
            mat = &o->mat[o->nmat++];
            memset(mat, 0, sizeof(*mat));
            mat->kd[0] = mat->kd[1] = mat->kd[2] = 0.8;
            mat->d = 1;
            mat->texture = -2;
        } else if (!mat) {
            continue;
        } else if (text_is(w, n, "Kd")) {
            if (text_double(&s, e, &c[0])) {
                c[1] = c[2] = c[0]; // (one number: a grey)
                if (text_double(&s, e, &c[1]))
                    text_double(&s, e, &c[2]);
                memcpy(mat->kd, c, sizeof(c));
                mat->colored = true;
            }
        } else if (text_is(w, n, "d")) {
            const char *opt = s;
            if (word(&opt, e, &w) == 5 && text_is(w, 5, "-halo"))
                s = opt;
            if (text_double(&s, e, &c[0]))
                mat->d = c[0];
        } else if (text_is(w, n, "Tr")) { // (the same the other way round)
            if (text_double(&s, e, &c[0]))
                mat->d = 1 - c[0];
        } else if (text_is(w, n, "map_Kd")) {
            while (s < e && *s == '-') { // options, each with its numbers or "on" or "off"
                word(&s, e, &w);
                for (;;) {
                    const char *after = s;
                    size_t k = word(&after, e, &w);
                    if (!k || after >= e || (!is_number(w, k) && !text_is(w, k, "on") && !text_is(w, k, "off")))
                        break;
                    s = after;
                }
            }
            mat->map = s;
            mat->map_len = (size_t)(e - s);
            mat->colored |= s < e;
        }
    }
}

static void read_library(Obj *o, const char *name, size_t n, bool *found)
{
    size_t size;
    uint8_t *raw = o->nlib < 256 ? model_read_beside(o->m, name, n, MAX_MTL, &size) : NULL;
    if (!raw)
        return;
    *found = true;
    if (!model_room((void **)&o->lib, &o->clib, o->nlib + 1, sizeof(o->lib[0]))) {
        rt_free(raw);
        no_memory(o);
        return;
    }
    o->lib[o->nlib++].d = raw;
    read_materials(o, (const char *)raw, (const char *)raw + size);
}

static int picture(Obj *o, const Material *mat)
{
    uint32_t known = names_find(&o->pictures, mat->map, mat->map_len);
    if (known != NAME_NONE)
        return (int)known - 1;
    size_t size;
    uint8_t *d = model_read_beside(o->m, mat->map, mat->map_len, MAX_PICTURE, &size);
    int t = d ? model_texture(o->m, d, size, false) : -1;
    rt_free(d);
    if (t < 0 && !o->m->note[0])
        rt_snprintf(o->m->note, sizeof(o->m->note), "picture not found: %.*s", (int)RT_MIN(mat->map_len, (size_t)100), mat->map);
    if (!names_set(&o->pictures, mat->map, mat->map_len, (uint32_t)(t + 1)))
        no_memory(o);
    return t;
}

// Faces from here on have the material `now`: their picture and whether they're see-through
static void use_material(Obj *o)
{
    Material *mat = o->now ? &o->mat[o->now - 1] : NULL;
    if (mat && mat->texture == -2)
        mat->texture = mat->map_len ? picture(o, mat) : -1;
    bool clear = mat && mat->d < 0.999 && mat->d > 0;
    if (mat && mat->texture >= 0)
        clear |= o->m->textures[mat->texture].clear;
    model_group(o->m, mat ? mat->texture : -1, clear);
}

static uint32_t material_color(const Obj *o)
{
    const Material *mat = o->now ? &o->mat[o->now - 1] : NULL;
    if (!mat || !mat->colored)
        return 0;
    double a = mat->d > 0 ? mat->d : 1; // (all clear: a mistake some programs make with Tr)
    return mat->texture >= 0 ? model_rgba(1, 1, 1, a) : model_rgba(mat->kd[0], mat->kd[1], mat->kd[2], a);
}

// ---------------------------------------------------------------------------
// Faces and lines

// The number at *s of one of `count` things: its index, -1 for none there or out of range
static int64_t reference(const char **s, const char *e, size_t count)
{
    int64_t i;
    if (*s >= e || **s == ' ' || **s == '\t' || !text_int(s, e, &i)) // ("1//": nothing there, not the next corner's)
        return -1;
    i = i < 0 ? (int64_t)count + i : i - 1;
    return i >= 0 && i < (int64_t)count ? i : -1;
}

// The vertex for a corner: one made before of the same three, or a new one
static uint32_t corner(Obj *o, size_t v, int64_t vt, int64_t vn, uint32_t rgba)
{
    Place *at = &o->v[v];
    uint32_t i = at->first;
    for (int n = 0; i && n < 64; n++) { // (most have one to six)
        const Made *k = &o->made[i - 1];
        if (k->vt == vt && k->vn == vn && k->material == o->now)
            return i - 1;
        i = k->next;
    }
    i = model_vertex(o->m, at->p, vn >= 0 ? &o->vn[vn] : NULL, at->rgba ? at->rgba : rgba, vt >= 0 ? o->vt[vt] : NULL);
    if (i == MODEL_NONE)
        return i;
    if (!model_room((void **)&o->made, &o->cmade, (size_t)i + 1, sizeof(o->made[0]))) {
        no_memory(o);
        return MODEL_NONE;
    }
    Made k = { (int32_t)vt, (int32_t)vn, o->now, at->first };
    o->made[i] = k;
    at->first = i + 1;
    return i;
}

static void read_face(Obj *o, const char *s, const char *e)
{
    size_t n = 0;
    uint32_t rgba = material_color(o);
    bool bad = false;
    while (s < e) {
        text_spaces(&s, e);
        if (s >= e || *s == '#')
            break;
        int64_t v = reference(&s, e, o->nv), vt = -1, vn = -1;
        if (s < e && *s == '/') {
            s++;
            if (s < e && *s != '/')
                vt = reference(&s, e, o->nvt);
            if (s < e && *s == '/') {
                s++;
                vn = reference(&s, e, o->nvn);
            }
        }
        while (s < e && *s != ' ' && *s != '\t') // (whatever else is stuck to it)
            s++;
        if (v < 0) {
            bad = true;
            continue;
        }
        if (!model_room((void **)&o->face, &o->cface, n + 1, sizeof(o->face[0]))
            || !model_room((void **)&o->face_at, &o->cface_at, n + 1, sizeof(o->face_at[0]))) {
            no_memory(o);
            return;
        }
        o->face_at[n] = o->v[v].p;
        o->face[n++] = corner(o, (size_t)v, vt, vn, rgba);
    }
    if (bad || n < 3)
        o->m->skipped++;
    else
        model_polygon(o->m, &o->cdt, o->face, o->face_at, n);
}

static void read_polyline(Obj *o, const char *s, const char *e)
{
    int64_t last = -1;
    uint32_t rgba = material_color(o);
    while (s < e) {
        int64_t v = reference(&s, e, o->nv);
        while (s < e && *s != ' ' && *s != '\t')
            s++;
        text_spaces(&s, e);
        if (v >= 0 && last >= 0)
            model_line(o->m, o->v[last].p, o->v[v].p, o->v[v].rgba ? o->v[v].rgba : rgba);
        last = v;
    }
}

static void read_place(Obj *o, const char *s, const char *e)
{
    double x[8];
    int n = 0;
    while (n < 8 && text_double(&s, e, &x[n]))
        n++;
    if (!model_room((void **)&o->v, &o->cv, o->nv + 1, sizeof(o->v[0]))) {
        no_memory(o);
        return;
    }
    Place *v = &o->v[o->nv++]; // (a bad one still counts, or the numbers after it would be off)
    double not_a_number = 1e300;
    v->p = n >= 3 ? v3(x[0], x[1], x[2]) : v3(not_a_number, 0, 0);
    v->rgba = v->first = 0;
    if (n >= 6) { // (x y z r g b, or x y z w r g b)
        const double *c = n == 7 ? x + 4 : x + 3;
        double most = RT_MAX(RT_MAX(c[0], c[1]), c[2]), by = most > 1 ? 1 / 255.0 : 1;
        v->rgba = model_rgba(c[0] * by, c[1] * by, c[2] * by, 1);
    }
}

static void read_line(Obj *o, const char *s, const char *e)
{
    const char *w;
    size_t n = word(&s, e, &w);
    if (!n || *w == '#')
        return;
    if (n == 1 && (*w == 'v' || *w == 'V')) {
        read_place(o, s, e);
    } else if (n == 2 && text_is(w, n, "vt")) {
        double u = 0, v = 0;
        text_double(&s, e, &u);
        text_double(&s, e, &v);
        if (!model_room((void **)&o->vt, &o->cvt, o->nvt + 1, sizeof(o->vt[0]))) {
            no_memory(o);
            return;
        }
        o->vt[o->nvt][0] = (float)RT_CLAMP(u, -1e6, 1e6);
        o->vt[o->nvt++][1] = (float)(1 - RT_CLAMP(v, -1e6, 1e6)); // (its pictures start at the bottom)
    } else if (n == 2 && text_is(w, n, "vn")) {
        double x[3] = { 0 };
        for (int i = 0; i < 3 && text_double(&s, e, &x[i]); i++)
            ;
        if (!model_room((void **)&o->vn, &o->cvn, o->nvn + 1, sizeof(o->vn[0]))) {
            no_memory(o);
            return;
        }
        o->vn[o->nvn++] = v3(x[0], x[1], x[2]);
    } else if (text_is(w, n, "f") || text_is(w, n, "fo")) { // (fo: from before version 3)
        use_material(o);
        read_face(o, s, e);
    } else if (text_is(w, n, "l")) {
        read_polyline(o, s, e);
    } else if (text_is(w, n, "usemtl")) {
        uint32_t i = names_find(&o->names, s, (size_t)(e - s));
        o->now = i == NAME_NONE ? 0 : i + 1;
    } else if (text_is(w, n, "mtllib")) {
        bool found = false;
        const char *all = s;
        read_library(o, s, (size_t)(e - s), &found); // (one name, spaces and all; else several)
        while (!found && s < e) {
            bool one = false;
            n = word(&s, e, &w);
            if (n != (size_t)(e - all))
                read_library(o, w, n, &one);
        }
    } else if (text_is(w, n, "curv") || text_is(w, n, "surf")) {
        o->curves = true;
    }
}

bool obj_load(Model *m, const uint8_t *d, size_t size)
{
    Obj o;
    memset(&o, 0, sizeof(o));
    o.m = m;
    m->y_up = true;
    rt_strcpy(m->format, sizeof(m->format), "OBJ");
    const char *p = (const char *)d, *end = p + size;
    if (size >= 3 && d[0] == 0xef && d[1] == 0xbb && d[2] == 0xbf)
        p += 3;
    char *joined = NULL;
    size_t cjoined = 0, lines = 0;
    while (p < end && !m->failed) {
        if (!(++lines & 0x3fff)) {
            if (model_cancelled(m))
                break;
            model_progress(m, (size_t)(p - (const char *)d), size);
        }
        const char *s, *e;
        next_line(&p, end, &s, &e);
        if (s < e && e[-1] == '\\') { // goes on in the next line
            size_t n = 0;
            for (;;) {
                bool more = s < e && e[-1] == '\\';
                size_t part = (size_t)(e - s) - more;
                if (!model_room((void **)&joined, &cjoined, n + part + 1, 1)) {
                    no_memory(&o);
                    break;
                }
                memcpy(joined + n, s, part);
                n += part;
                joined[n++] = ' ';
                if (!more || p >= end)
                    break;
                if (p[-1] == '\r' && *p == '\n') // (the line's end was two characters)
                    p++;
                next_line(&p, end, &s, &e);
            }
            s = joined, e = joined + n;
        }
        read_line(&o, s, e);
    }
    if (!m->failed && !o.nv)
        model_fail(m, "not an OBJ file");
    if (o.curves)
        rt_strcpy(m->note, sizeof(m->note), "its curved surfaces aren't shown");
    for (size_t i = 0; i < o.nlib; i++)
        rt_free(o.lib[i].d);
    rt_free(o.lib);
    rt_free(o.v);
    rt_free(o.vt);
    rt_free(o.vn);
    rt_free(o.made);
    rt_free(o.mat);
    rt_free(o.face);
    rt_free(o.face_at);
    rt_free(joined);
    names_free(&o.names);
    names_free(&o.pictures);
    cdt_free(&o.cdt);
    return !m->failed;
}
