// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// threemf.c - 3MF, the 3D Manufacturing Format (its Core Specification 1.3): a zip of XML. A model part holds objects,
// each a mesh or put together from other objects (components), and a build: which objects, and where. Of the
// extensions, colours and pictures (Materials and Properties) and objects kept in parts of their own (Production, as
// several slicers write) are read; beam lattices show as lines.
#include "model.h"
#include "zip.h"
#include "xml.h"

#define MAX_PART ((size_t)3 << 30)
#define MAX_PICTURE ((size_t)256 << 20)
#define MAX_PARTS 10000
#define MAX_DEPTH 32         // objects in objects
#define MAX_PLACED 2000000   // objects placed in all

typedef struct Entry { // one property: a colour, or a place in its group's picture
    uint32_t rgba;
    float uv[2];
} Entry;

typedef struct Props { // a group of them
    uint32_t first, count;
    int texture; // -1: none
    bool picture;
} Props;

typedef struct Tri {
    uint32_t v[3];
    uint32_t props;  // its group, + 1; 0: the object's own
    uint32_t p[3];   // which of it for each corner
} Tri;

typedef struct Part3 Part3;

typedef struct Component {
    const char *id, *path; // (path: n 0: this part)
    size_t id_len, path_len;
    Xform at;
} Component;

typedef struct Object3 {
    size_t v, nv, t, nt, c, nc, b, nb; // its vertices, triangles, components and beams in the part's lists
    uint32_t props, pindex;            // what triangles without their own have (a group + 1)
    bool other;                        // type "other": not for printing (slicers' modifier shapes)
    bool used;                         // a component of something
} Object3;

struct Part3 {
    uint8_t *text;
    size_t size;
    bool bad;
    V3 *v;
    Tri *t;
    Component *c, *items; // (items: the build)
    uint32_t (*b)[2];
    Object3 *o;
    Props *props;
    Entry *e;
    size_t nv, nt, nc, nitems, nb, no, nprops, ne;
    size_t cv, ct, cc, citems, cb, co, cprops, ce;
    NameMap objects, prop_ids, pictures; // by their ids, as written; pictures: texture2d's, to the model's textures + 1
};

typedef struct Loader {
    Model *m;
    Zip zip;
    Part3 **parts; // by their file's number in the zip
    size_t nparts;
    NameMap picture_files; // a picture's file to the model's texture + 1
    uint32_t *first;       // a placed object's vertices made so far: for each of its own, the first, + 1
    struct Made3 { uint64_t key; uint32_t next; } *made;
    size_t cfirst, cmade, placed;
    bool with_other, beams, slices, volumes;
} Loader;

static bool no_memory(Loader *l)
{
    return model_fail(l->m, "not enough memory for this model");
}

// ---------------------------------------------------------------------------
// Reading a part

static uint32_t hex_color(const char *s, size_t n)
{
    uint32_t v = 0;
    if ((n != 7 && n != 9) || s[0] != '#')
        return 0;
    for (size_t i = 1; i < n; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return 0;
        v = v << 4 | (uint32_t)d;
    }
    if (n == 7)
        v = v << 8 | 0xff;
    if (!(v & 0xff)) // (wholly clear: taken as a mistake, or there'd be nothing to see)
        v |= 0xff;
    return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24;
}

static Xform placement(const Xml *x)
{
    const char *s;
    size_t n;
    Xform t = xform_identity();
    double a[12];
    if (!xml_attr(x, "transform", &s, &n))
        return t;
    const char *e = s + n;
    for (int i = 0; i < 12; i++)
        if (!text_double(&s, e, &a[i]))
            return t;
    t.x = v3(a[0], a[1], a[2]), t.y = v3(a[3], a[4], a[5]), t.z = v3(a[6], a[7], a[8]), t.o = v3(a[9], a[10], a[11]);
    return t;
}

static uint32_t small_number(const char *s, size_t n)
{
    int64_t v;
    return text_int(&s, s + n, &v) && v >= 0 && v < 0xfffffff0 ? (uint32_t)v : MODEL_NONE;
}

static void add_component(Loader *l, Component **list, size_t *n, size_t *cap, const Xml *x)
{
    if (!model_room((void **)list, cap, *n + 1, sizeof(Component))) {
        no_memory(l);
        return;
    }
    Component *c = &(*list)[*n];
    memset(c, 0, sizeof(*c));
    if (!xml_attr(x, "objectid", &c->id, &c->id_len))
        return;
    xml_attr(x, "path", &c->path, &c->path_len);
    c->at = placement(x);
    ++*n;
}

static Props *add_props(Loader *l, Part3 *p, const Xml *x)
{
    const char *id;
    size_t n;
    if (!xml_attr(x, "id", &id, &n))
        return NULL;
    if (!model_room((void **)&p->props, &p->cprops, p->nprops + 1, sizeof(Props))
        || !names_set(&p->prop_ids, id, n, (uint32_t)p->nprops)) {
        no_memory(l);
        return NULL;
    }
    Props *g = &p->props[p->nprops++];
    g->first = (uint32_t)p->ne;
    g->count = 0;
    g->texture = -1;
    g->picture = false;
    return g;
}

static void add_entry(Loader *l, Part3 *p, Props *g, Entry e)
{
    if (!g)
        return;
    if (p->ne >= MODEL_NONE || !model_room((void **)&p->e, &p->ce, p->ne + 1, sizeof(Entry))) {
        no_memory(l);
        return;
    }
    p->e[p->ne++] = e;
    g->count++;
}

static const Props *find_props(const Part3 *p, const char *id, size_t n)
{
    uint32_t i = names_find(&p->prop_ids, id, n);
    return i == NAME_NONE ? NULL : &p->props[i];
}

// The picture in a file of the zip, as a texture of the model (-1: none)
static int picture(Loader *l, const char *path, size_t n)
{
    char plain[1024];
    n = xml_plain(path, n, plain, sizeof(plain));
    int file = zip_find(&l->zip, plain, n);
    if (file < 0)
        return -1;
    const ZipFile *f = &l->zip.files[file];
    uint32_t known = names_find(&l->picture_files, f->name, f->name_len);
    if (known != NAME_NONE)
        return (int)known - 1;
    size_t size;
    uint8_t *d = zip_read(&l->zip, file, MAX_PICTURE, &size);
    int t = d ? model_texture(l->m, d, size, false) : -1;
    rt_free(d);
    if (!names_set(&l->picture_files, f->name, f->name_len, (uint32_t)(t + 1)))
        no_memory(l);
    return t;
}

// The colours that a list of amounts of some materials come to (the amounts made to add up to 1)
static uint32_t mixed(const Part3 *p, const Props *of, const uint32_t *which, int nwhich, const char *s, size_t n)
{
    const char *e = s + n;
    double sum = 0, c[4] = { 0 }, a;
    for (int i = 0; i < nwhich && text_double(&s, e, &a); i++) {
        if (!of || which[i] >= of->count || !(a > 0) || a > 1e9)
            continue;
        uint32_t rgba = p->e[of->first + which[i]].rgba;
        for (int k = 0; k < 4; k++)
            c[k] += a * (rgba >> (8 * k) & 255) / 255.0;
        sum += a;
    }
    return sum > 0 ? model_rgba(c[0] / sum, c[1] / sum, c[2] / sum, c[3] / sum) : 0;
}

static uint32_t over(uint32_t under, uint32_t top)
{
    if (!under || !top)
        return top ? top : under;
    double a = (top >> 24) / 255.0, c[3];
    for (int k = 0; k < 3; k++)
        c[k] = ((top >> (8 * k) & 255) * a + (under >> (8 * k) & 255) * (1 - a)) / 255;
    return model_rgba(c[0], c[1], c[2], a + (under >> 24) / 255.0 * (1 - a));
}

#define MAX_LIST 64

typedef struct Parsing { // what the tags so far leave open
    Object3 *object;     // in an object
    Props *props;        // in a group of properties
    bool in_build;
    const Props *mix;    // compositematerials: the materials mixed...
    uint32_t which[MAX_LIST]; // ...and which of them
    int nwhich;
    uint32_t layers[8];  // multiproperties: its groups (+ 1)
    int nlayers;
    const char *pid;     // the last triangle's group: the next one's is mostly the same
    size_t pid_len;
    uint32_t pid_is;
} Parsing;

static void vertex_tag(Loader *l, Part3 *p, const Xml *x)
{
    double c[3] = { 0 };
    XmlAttr a = { 0 };
    while (xml_attr_next(x, &a)) {
        const char *s = a.v;
        if (a.name_len == 1 && *a.name >= 'x' && *a.name <= 'z' && !text_double(&s, a.v + a.n, &c[*a.name - 'x']))
            c[0] = 1e300; // (not a number: it's left out, with what's made of it)
    }
    if (!model_room((void **)&p->v, &p->cv, p->nv + 1, sizeof(V3)))
        no_memory(l);
    else
        p->v[p->nv++] = v3(c[0], c[1], c[2]);
}

static void triangle_tag(Loader *l, Part3 *p, const Xml *x, Parsing *at)
{
    Tri t = { { MODEL_NONE, MODEL_NONE, MODEL_NONE }, 0, { MODEL_NONE, MODEL_NONE, MODEL_NONE } };
    XmlAttr a = { 0 };
    while (xml_attr_next(x, &a)) {
        if (a.name_len == 2 && (a.name[0] == 'v' || a.name[0] == 'p') && a.name[1] >= '1' && a.name[1] <= '3') {
            (a.name[0] == 'v' ? t.v : t.p)[a.name[1] - '1'] = small_number(a.v, a.n);
        } else if (a.name_len == 3 && !memcmp(a.name, "pid", 3)) {
            if (a.n != at->pid_len || memcmp(a.v, at->pid, a.n)) {
                uint32_t i = names_find(&p->prop_ids, a.v, a.n);
                at->pid = a.v, at->pid_len = a.n, at->pid_is = i == NAME_NONE ? 0 : i + 1;
            }
            t.props = at->pid_is;
        }
    }
    if (t.p[1] == MODEL_NONE)
        t.p[1] = t.p[0];
    if (t.p[2] == MODEL_NONE)
        t.p[2] = t.p[0];
    if (!model_room((void **)&p->t, &p->ct, p->nt + 1, sizeof(Tri)))
        no_memory(l);
    else
        p->t[p->nt++] = t;
}

static void property_tag(Loader *l, Part3 *p, const Xml *x, Parsing *at)
{
    const char *s;
    size_t n;
    Entry e = { 0, { 0, 0 } };
    if (xml_is(x, "basematerials") || xml_is(x, "colorgroup")) {
        at->props = add_props(l, p, x);
    } else if (xml_is(x, "base")) {
        xml_attr(x, "displaycolor", &s, &n);
        e.rgba = hex_color(s, n);
        add_entry(l, p, at->props, e);
    } else if (xml_is(x, "color")) {
        xml_attr(x, "color", &s, &n);
        e.rgba = hex_color(s, n);
        add_entry(l, p, at->props, e);
    } else if (xml_is(x, "texture2d")) {
        const char *id;
        size_t id_len;
        if (xml_attr(x, "id", &id, &id_len) && xml_attr(x, "path", &s, &n)
            && !names_set(&p->pictures, id, id_len, (uint32_t)(picture(l, s, n) + 1)))
            no_memory(l);
    } else if (xml_is(x, "texture2dgroup")) {
        at->props = add_props(l, p, x);
        if (at->props && xml_attr(x, "texid", &s, &n)) {
            uint32_t t = names_find(&p->pictures, s, n);
            at->props->texture = t == NAME_NONE ? -1 : (int)t - 1;
            at->props->picture = true;
        }
    } else if (xml_is(x, "tex2coord")) {
        double u = 0, v = 0;
        if (xml_attr(x, "u", &s, &n))
            text_double(&s, s + n, &u);
        if (xml_attr(x, "v", &s, &n))
            text_double(&s, s + n, &v);
        e.rgba = at->props && at->props->texture >= 0 ? 0xffffffff : 0;
        e.uv[0] = (float)RT_CLAMP(u, -1e6, 1e6);
        e.uv[1] = (float)(1 - RT_CLAMP(v, -1e6, 1e6)); // (its pictures start at the bottom)
        add_entry(l, p, at->props, e);
    } else if (xml_is(x, "compositematerials")) {
        at->props = add_props(l, p, x);
        xml_attr(x, "matid", &s, &n);
        at->mix = n ? find_props(p, s, n) : NULL;
        at->nwhich = 0;
        xml_attr(x, "matindices", &s, &n);
        int64_t i;
        for (const char *end = s + n; at->nwhich < MAX_LIST && n && text_int(&s, end, &i);)
            at->which[at->nwhich++] = i >= 0 && i < 0xfffffff0 ? (uint32_t)i : MODEL_NONE;
    } else if (xml_is(x, "composite")) {
        xml_attr(x, "values", &s, &n);
        e.rgba = n ? mixed(p, at->mix, at->which, at->nwhich, s, n) : 0;
        add_entry(l, p, at->props, e);
    } else if (xml_is(x, "multiproperties")) {
        at->props = add_props(l, p, x);
        at->nlayers = 0;
        xml_attr(x, "pids", &s, &n);
        const char *end = s + n;
        while (n && s < end && at->nlayers < 8) {
            while (s < end && *s == ' ')
                s++;
            const char *w = s;
            while (s < end && *s != ' ')
                s++;
            uint32_t i = s > w ? names_find(&p->prop_ids, w, (size_t)(s - w)) : NAME_NONE;
            if (s > w)
                at->layers[at->nlayers++] = i == NAME_NONE ? 0 : i + 1;
            if (i != NAME_NONE && at->props && p->props[i].texture >= 0 && at->props->texture < 0)
                at->props->texture = p->props[i].texture;
        }
    } else if (xml_is(x, "multi")) { // one of each layer, each over the last; of pictures the first one
        xml_attr(x, "pindices", &s, &n);
        const char *end = s + n;
        bool placed = false;
        for (int i = 0; i < at->nlayers; i++) {
            int64_t k = 0;
            if (n && !text_int(&s, end, &k))
                k = 0;
            const Props *g = at->layers[i] ? &p->props[at->layers[i] - 1] : NULL;
            if (!g || k < 0 || k >= g->count)
                continue;
            Entry of = p->e[g->first + k];
            if (g->texture >= 0 && !placed) {
                e.uv[0] = of.uv[0], e.uv[1] = of.uv[1];
                placed = true;
            }
            if (g->texture < 0)
                e.rgba = over(e.rgba, of.rgba);
        }
        if (placed)
            e.rgba = 0xffffffff;
        add_entry(l, p, at->props, e);
    }
}

static void object_tag(Loader *l, Part3 *p, const Xml *x, Parsing *at)
{
    const char *s;
    size_t n;
    at->object = NULL;
    if (!xml_attr(x, "id", &s, &n))
        return;
    if (!model_room((void **)&p->o, &p->co, p->no + 1, sizeof(Object3)) || !names_set(&p->objects, s, n, (uint32_t)p->no)) {
        no_memory(l);
        return;
    }
    Object3 *o = at->object = &p->o[p->no++];
    memset(o, 0, sizeof(*o));
    o->v = p->nv, o->t = p->nt, o->c = p->nc, o->b = p->nb;
    if (xml_attr(x, "pid", &s, &n)) {
        uint32_t i = names_find(&p->prop_ids, s, n);
        o->props = i == NAME_NONE ? 0 : i + 1;
    }
    if (xml_attr(x, "pindex", &s, &n))
        o->pindex = small_number(s, n);
    o->other = xml_attr(x, "type", &s, &n) && n == 5 && !memcmp(s, "other", 5);
}

static void parse(Loader *l, Part3 *p, bool root)
{
    Xml x;
    xml_start(&x, (const char *)p->text, p->size);
    Parsing at;
    memset(&at, 0, sizeof(at));
    at.pid = "";
    bool any = false;
    for (size_t tags = 0; !l->m->failed && xml_next(&x); tags++) {
        if (!(tags & 0x3fff)) {
            if (model_cancelled(l->m))
                return;
            if (root || p->size > 1 << 20)
                model_progress(l->m, (size_t)(x.p - x.start), p->size * 5 / 4); // (the rest: putting it all in place)
        }
        if (x.opens) {
            if (at.object && xml_is(&x, "vertex")) {
                vertex_tag(l, p, &x);
            } else if (at.object && xml_is(&x, "triangle")) {
                triangle_tag(l, p, &x, &at);
            } else if (at.object && xml_is(&x, "component")) {
                add_component(l, &p->c, &p->nc, &p->cc, &x);
            } else if (at.object && xml_is(&x, "beam")) {
                const char *s;
                size_t n;
                if (!model_room((void **)&p->b, &p->cb, p->nb + 1, sizeof(p->b[0]))) {
                    no_memory(l);
                } else {
                    xml_attr(&x, "v1", &s, &n);
                    p->b[p->nb][0] = n ? small_number(s, n) : MODEL_NONE;
                    xml_attr(&x, "v2", &s, &n);
                    p->b[p->nb++][1] = n ? small_number(s, n) : MODEL_NONE;
                }
            } else if (xml_is(&x, "object")) {
                object_tag(l, p, &x, &at);
            } else if (at.in_build && xml_is(&x, "item")) {
                add_component(l, &p->items, &p->nitems, &p->citems, &x);
            } else if (xml_is(&x, "build")) {
                at.in_build = true;
            } else if (xml_is(&x, "model")) {
                any = true;
                const char *s;
                size_t n;
                static const char *const units[6][2] = { { "micron", "\xc2\xb5m" }, { "millimeter", "mm" },
                    { "centimeter", "cm" }, { "inch", "in" }, { "foot", "ft" }, { "meter", "m" } };
                if (root) {
                    rt_strcpy(l->m->unit, sizeof(l->m->unit), "mm"); // (what it is where the file doesn't say)
                    xml_attr(&x, "unit", &s, &n);
                    for (int i = 0; i < 6; i++)
                        if (text_is(s, n, units[i][0]))
                            rt_strcpy(l->m->unit, sizeof(l->m->unit), units[i][1]);
                }
            } else if (xml_is(&x, "slicestack")) {
                l->slices = true;
            } else if (xml_is(&x, "implicitfunction") || xml_is(&x, "levelset") || xml_is(&x, "functionfromimage3d")) {
                l->volumes = true;
            } else if (!at.object) {
                property_tag(l, p, &x, &at);
            }
        }
        if (x.closes) {
            if (at.object && xml_is(&x, "object")) {
                Object3 *o = at.object;
                o->nv = p->nv - o->v, o->nt = p->nt - o->t, o->nc = p->nc - o->c, o->nb = p->nb - o->b;
                at.object = NULL;
            } else if (xml_is(&x, "build")) {
                at.in_build = false;
            }
        }
    }
    if (at.object) { // (cut short inside it)
        Object3 *o = at.object;
        o->nv = p->nv - o->v, o->nt = p->nt - o->t, o->nc = p->nc - o->c, o->nb = p->nb - o->b;
    }
    p->bad = !any;
}

static Part3 *part(Loader *l, int file, bool root)
{
    if (file < 0 || l->m->failed)
        return NULL;
    if (l->parts[file])
        return l->parts[file];
    if (l->nparts >= MAX_PARTS)
        return NULL;
    Part3 *p = rt_alloc(sizeof(*p));
    if (!p) {
        no_memory(l);
        return NULL;
    }
    l->parts[file] = p;
    l->nparts++;
    p->text = zip_read(&l->zip, file, MAX_PART, &p->size);
    if (p->text && p->size >= 2 && (p->text[0] == 0xff || p->text[0] == 0xfe)) { // (UTF-16)
        size_t n;
        char *t = text_to_utf8(p->text, p->size, CP_UTF8, &n);
        rt_free(p->text);
        p->text = (uint8_t *)t;
        p->size = n;
    }
    if (p->text)
        parse(l, p, root);
    else
        p->bad = true;
    return p;
}

static void part_free(Part3 *p)
{
    if (!p)
        return;
    rt_free(p->text);
    rt_free(p->v);
    rt_free(p->t);
    rt_free(p->c);
    rt_free(p->items);
    rt_free(p->b);
    rt_free(p->o);
    rt_free(p->props);
    rt_free(p->e);
    names_free(&p->objects);
    names_free(&p->prop_ids);
    names_free(&p->pictures);
    rt_free(p);
}

// ---------------------------------------------------------------------------
// Putting objects in place

// An object's corner v with property `entry` of the part (MODEL_NONE: none): the vertex for it
static uint32_t corner(Loader *l, const Part3 *p, const Object3 *o, uint32_t v, uint32_t entry, const Xform *at)
{
    if (v >= o->nv)
        return MODEL_NONE;
    uint32_t i = l->first[v];
    for (int n = 0; i && n < 64; n++) {
        if (l->made[i - 1].key == entry)
            return i - 1;
        i = l->made[i - 1].next;
    }
    const Entry *e = entry == MODEL_NONE ? NULL : &p->e[entry];
    i = model_vertex(l->m, xform_point(at, p->v[o->v + v]), NULL, e ? e->rgba : 0, e ? e->uv : NULL);
    if (i == MODEL_NONE)
        return i;
    if (!model_room((void **)&l->made, &l->cmade, (size_t)i + 1, sizeof(l->made[0]))) {
        no_memory(l);
        return MODEL_NONE;
    }
    l->made[i].key = entry;
    l->made[i].next = l->first[v];
    l->first[v] = i + 1;
    return i;
}

static void place_mesh(Loader *l, const Part3 *p, const Object3 *o, const Xform *at)
{
    if (!o->nv)
        return;
    if (!model_room((void **)&l->first, &l->cfirst, o->nv, sizeof(l->first[0]))) {
        no_memory(l);
        return;
    }
    memset(l->first, 0, o->nv * sizeof(l->first[0]));
    bool mirrored = xform_det(at) < 0;
    for (size_t i = 0; i < o->nt && !l->m->failed; i++) {
        if (!(i & 0x3fff) && model_cancelled(l->m))
            return;
        const Tri *t = &p->t[o->t + i];
        uint32_t group = t->props ? t->props : o->props, v[3], e[3];
        const Props *g = group ? &p->props[group - 1] : NULL;
        bool clear = false;
        for (int k = 0; k < 3; k++) {
            uint32_t n = t->props && t->p[k] != MODEL_NONE ? t->p[k] : o->pindex;
            e[k] = g && n < g->count ? g->first + n : MODEL_NONE;
            clear |= e[k] != MODEL_NONE && p->e[e[k]].rgba && p->e[e[k]].rgba >> 24 != 255;
        }
        int texture = g ? g->texture : -1;
        model_group(l->m, texture, clear || (texture >= 0 && l->m->textures[texture].clear));
        for (int k = 0; k < 3; k++)
            v[k] = corner(l, p, o, t->v[k], e[k], at);
        model_triangle(l->m, v[0], v[mirrored ? 2 : 1], v[mirrored ? 1 : 2]);
    }
    for (size_t i = 0; i < o->nb && !l->m->failed; i++) {
        const uint32_t *b = p->b[o->b + i];
        if (b[0] >= o->nv || b[1] >= o->nv)
            continue;
        model_line(l->m, xform_point(at, p->v[o->v + b[0]]), xform_point(at, p->v[o->v + b[1]]), 0);
        l->beams = true;
    }
}

static void place(Loader *l, int file, const Component *c, const Xform *outer, int depth)
{
    if (c->path_len) {
        char plain[1024];
        size_t n = xml_plain(c->path, c->path_len, plain, sizeof(plain));
        file = zip_find(&l->zip, plain, n);
    }
    Part3 *p = part(l, file, false);
    if (!p || p->bad || depth > MAX_DEPTH || model_cancelled(l->m) || l->m->failed) {
        l->m->skipped += !p || p->bad;
        return;
    }
    if (++l->placed > MAX_PLACED) {
        model_fail(l->m, "too many objects (over %d million)", MAX_PLACED / 1000000);
        return;
    }
    uint32_t i = names_find(&p->objects, c->id, c->id_len);
    if (i == NAME_NONE) {
        l->m->skipped++;
        return;
    }
    const Object3 *o = &p->o[i];
    if (o->other && !l->with_other)
        return;
    Xform at = outer ? xform_mul(outer, &c->at) : c->at;
    place_mesh(l, p, o, &at);
    for (size_t k = 0; k < o->nc && !l->m->failed; k++)
        place(l, file, &p->c[o->c + k], &at, depth + 1);
}

// ---------------------------------------------------------------------------

// Which file in the zip is the model: the package's relationships say
static int root_part(Loader *l)
{
    static const char type[] = "/3dmodel";
    int found = -1, rels = zip_find(&l->zip, "_rels/.rels", 11);
    size_t size, n, k = sizeof(type) - 1;
    char *text = (char *)zip_read(&l->zip, rels, 1 << 24, &size);
    Xml x;
    xml_start(&x, text, size);
    while (text && found < 0 && xml_next(&x)) {
        const char *s;
        if (!x.opens || !xml_is(&x, "Relationship") || !xml_attr(&x, "Type", &s, &n) || n < k || memcmp(s + n - k, type, k))
            continue;
        char plain[1024];
        if (xml_attr(&x, "Target", &s, &n)) {
            n = xml_plain(s, n, plain, sizeof(plain));
            found = zip_find(&l->zip, plain, n);
        }
    }
    rt_free(text);
    for (size_t i = 0; found < 0 && i < l->zip.nfiles; i++) { // (a package without them: by its name)
        const ZipFile *f = &l->zip.files[i];
        if (f->name_len > 6 && text_is(f->name + f->name_len - 6, 6, ".model"))
            found = (int)i;
    }
    return found;
}

bool threemf_load(Model *m, const uint8_t *d, size_t size)
{
    Loader l;
    memset(&l, 0, sizeof(l));
    l.m = m;
    rt_strcpy(m->format, sizeof(m->format), "3MF");
    if (!zip_open(&l.zip, d, size))
        model_fail(m, "not a 3MF file, or one cut short");
    else if (!(l.parts = rt_alloc(l.zip.nfiles * sizeof(l.parts[0]))))
        no_memory(&l);
    int root = m->failed ? -1 : root_part(&l);
    if (root < 0)
        model_fail(m, "there's no model in this 3MF file");
    Part3 *p = part(&l, root, true);
    if (p && p->bad && !m->failed)
        model_fail(m, "this 3MF file's model is damaged or encrypted");
    for (int pass = 0; pass < 2 && p && !m->failed && !m->nidx && !m->nlines; pass++) {
        l.with_other = pass > 0; // (only shapes that aren't for printing: shown after all)
        m->skipped = 0;
        for (size_t i = 0; i < p->nitems; i++)
            place(&l, root, &p->items[i], NULL, 0);
        if (!p->nitems) { // nothing to build: everything that isn't a part of something else
            for (size_t i = 0; i < p->nc; i++) {
                uint32_t k = p->c[i].path_len ? NAME_NONE : names_find(&p->objects, p->c[i].id, p->c[i].id_len);
                if (k != NAME_NONE)
                    p->o[k].used = true;
            }
            for (size_t i = 0; i < p->objects.slots; i++) {
                const NameEntry *e = &p->objects.e[i];
                Component c = { e->s, "", e->n, 0, xform_identity() };
                if (e->s && !p->o[e->value].used)
                    place(&l, root, &c, NULL, 0);
            }
        }
    }
    if (!m->failed && (l.slices || l.volumes || l.beams))
        rt_strcpy(m->note, sizeof(m->note), l.volumes ? "its volumes given as formulas or pictures aren't shown"
                  : l.slices ? "its slices aren't shown" : "beams are shown as lines");
    for (size_t i = 0; l.parts && i < l.zip.nfiles; i++)
        part_free(l.parts[i]);
    rt_free(l.parts);
    rt_free(l.first);
    rt_free(l.made);
    names_free(&l.picture_files);
    zip_close(&l.zip);
    return !m->failed;
}
