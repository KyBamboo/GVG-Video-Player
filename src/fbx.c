// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// fbx.c - what an FBX file's records (fbx_tree.c) mean: meshes, where they are, and what they look like, as the file
// was saved (no animation, no bending by bones).
//
// "Objects" holds the things in the file: models (places, each in another one), geometry, materials, textures and
// videos (the pictures' files). "Connections" says what belongs to what: a geometry to the models that show it, a
// material to a model (a mesh counts its model's materials from 0), a texture to one property of a material. In version
// 7 things are known by a number and a mesh is a geometry of its own; in version 6 by their names, and a mesh's points
// are in its model's record.
//
// Where a model is, by Autodesk's help ("Computing transformation matrices"): the move, the rotation offset and pivot,
// the rotation before, its own and the one after the other way round, the pivot back, then the same for scaling; the
// geometry's own placement comes last and isn't passed on. Pre- and post-rotation and the order of the axes only count
// where RotationActive is set.
#include "fbx.h"

#define MAX_PICTURE ((size_t)256 << 20)
#define MAX_MODELS 2000000
#define MAX_WORK ((uint64_t)600000000) // corners and points gone through in all, over every place a mesh is in
#define MAX_HELD ((size_t)1 << 30)     // of meshes kept for the next place they're in
#define MAX_UV 8

typedef enum Kind { K_MODEL, K_GEOMETRY, K_MATERIAL, K_TEXTURE, K_LAYERED, K_VIDEO, K_COUNT } Kind;

static const char *const kind_names[K_COUNT] = { "Model", "Geometry", "Material", "Texture", "LayeredTexture", "Video" };

typedef struct Object {
    uint32_t node;
    uint32_t nth;         // which it is of its kind
    Kind kind;
    uint32_t first, last; // what belongs to it: links, + 1
    int64_t id;
    const char *key;      // what connections call it: the eight bytes of id, or a name
    size_t key_len;
} Object;

typedef struct Link {
    uint32_t from, next; // the object; the next link to the same thing, + 1
    const char *slot;    // the property it's for, if it's for one
    size_t slot_len;
} Link;

typedef struct Place { // a model
    uint32_t object, parent; // parent: a model, + 1
    uint32_t mesh;           // its own one (version 6), + 1
    uint8_t state;           // 0, 1: being worked out, 2: done
    bool hidden, passed_on;  // passed_on: what's in a hidden one is hidden too
    bool far_one;            // there's a better one of it to show (levels of detail)
    int inherit;             // how its parent's scaling reaches it
    V3 scale;
    Xform local, turn;       // in its parent; only how it's turned
    Xform world, world_turn;
    Xform own;               // its mesh in it
} Place;

typedef enum By { BY_NONE, BY_CORNER, BY_POINT, BY_FACE, BY_ALL } By;

typedef struct Layer { // something given for a mesh's corners, points or faces
    By by;
    bool read, direct;
    double *v;   // `size` numbers each
    size_t n;    // how many of them
    int32_t *at; // where not direct: which of them
    size_t nat;
} Layer;

typedef struct Mesh {
    uint32_t node;
    bool read, colored;
    double *p;       // three to a point
    int32_t *corner; // the points round each face, the last one as -1 - it
    size_t np, ncorner, bytes;
    Layer normal, color, material, picture;
    uint32_t uv_node[MAX_UV];
    Layer uv[MAX_UV];
    int nuv;
} Mesh;

typedef struct Picture { // a texture: a picture, and how it's laid on
    int texture[2];      // the model's, its alpha kept or not; -1: none; -2: not looked for yet
    bool read;
    double scale[2], shift[2];
    const char *uv;      // which of a mesh's sets of picture coordinates
    size_t uv_len;
} Picture;

typedef struct Look { // a material
    bool read, colored, see_through; // see_through: how see-through it is comes from a picture
    double c[3], alpha;
    uint32_t picture;    // a texture, + 1
} Look;

typedef struct Made { // a vertex made: its normal's place in the list, the next one at the same point (+ 1)
    int32_t normal;
    uint32_t next;
} Made;

typedef struct Loader {
    Model *m;
    FbxTree t;
    Object *o;
    Link *links;
    size_t no, nlinks, clinks;
    uint32_t n[K_COUNT];
    uint32_t templates[K_COUNT]; // where each kind's properties are when it doesn't say
    NameMap keys, files[2];
    Place *places;
    Mesh *meshes;
    Look *looks;
    Picture *pictures;
    int (*videos)[2];            // like Picture.texture
    uint32_t *texture_objects;   // by nth
    size_t nmeshes, held;
    Xform root;                  // the file's axes and unit to ours

    uint32_t *materials, *textures; // the model's now
    size_t nmaterials, ntextures, cmaterials, ctextures;
    uint32_t *first, *face;
    V3 *face_at;
    Made *made;
    size_t cfirst, cface, cface_at, cmade;
    Cdt cdt;
    uint64_t work;
    size_t hidden, curves;
    char curve_kinds[64];
    bool lost_picture;
} Loader;

static bool no_memory(Loader *l)
{
    return model_fail(l->m, "not enough memory for this model");
}

// One more thing that isn't as it was meant to be
static void add_note(Loader *l, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
static void add_note(Loader *l, const char *fmt, ...)
{
    char *note = l->m->note;
    size_t cap = sizeof(l->m->note), n = rt_strlen(note);
    if (n)
        rt_strcpy(note + n, cap - n, "; ");
    n = rt_strlen(note);
    va_list ap;
    va_start(ap, fmt);
    rt_vsnprintf(note + n, cap - n, fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------------------
// Properties: "P: name, type, label, flags, values", or before version 7 "Property: name, type, flags, values"

typedef struct Want {
    const char *name;
    double *v; // n numbers...
    int n;
    const char **s; // ...or a text
    size_t *s_len;
    bool got;
} Want;

static void read_properties(Loader *l, uint32_t node, Want *want, int nwant)
{
    const FbxTree *t = &l->t;
    uint32_t list = fbx_child(t, node, "Properties70", 0);
    if (!list)
        list = fbx_child(t, node, "Properties60", 0);
    for (uint32_t i = t->n[list].child; i; i = t->n[i].next) {
        FbxValues it = fbx_values(t, i);
        FbxValue v;
        if (!fbx_next(&it, &v) || v.kind != FBX_TEXT)
            continue;
        Want *w = want;
        while (w < want + nwant && (v.n != rt_strlen(w->name) || memcmp(v.s, w->name, v.n)))
            w++;
        if (w == want + nwant)
            continue;
        for (int skip = fbx_named(t, i, "P") ? 3 : 2; skip; skip--)
            if (!fbx_next(&it, &v))
                break;
        if (w->s) {
            if (fbx_next(&it, &v) && v.kind == FBX_TEXT) {
                *w->s = v.s;
                *w->s_len = v.n;
                w->got = true;
            }
            continue;
        }
        double x[3];
        int n = 0;
        while (n < w->n && fbx_next(&it, &v) && (v.kind == FBX_INT || v.kind == FBX_REAL) && v.d > -1e30 && v.d < 1e30)
            x[n++] = v.d;
        if (n == w->n) {
            memcpy(w->v, x, (size_t)n * sizeof(x[0]));
            w->got = true;
        }
    }
}

// An object's properties over what its kind has when it doesn't say; `got` is for its own
static void object_properties(Loader *l, const Object *o, Want *want, int nwant)
{
    read_properties(l, l->templates[o->kind], want, nwant);
    for (int i = 0; i < nwant; i++)
        want[i].got = false;
    read_properties(l, o->node, want, nwant);
}

static void find_templates(Loader *l)
{
    const FbxTree *t = &l->t;
    uint32_t list = fbx_child(t, FBX_ROOT, "Definitions", 0);
    for (uint32_t i = 0; (i = fbx_child(t, list, "ObjectType", i)) != 0;) {
        size_t n;
        const char *s = fbx_text(t, i, &n);
        for (int k = 0; s && k < K_COUNT; k++)
            if (n == rt_strlen(kind_names[k]) && !memcmp(s, kind_names[k], n))
                l->templates[k] = fbx_child(t, i, "PropertyTemplate", 0);
    }
}

// ---------------------------------------------------------------------------
// Objects and connections

static uint32_t find_object(const Loader *l, const FbxValue *v)
{
    if (v->kind == FBX_INT)
        return names_find(&l->keys, (const char *)&v->i, sizeof(v->i));
    return v->kind == FBX_TEXT && v->n ? names_find(&l->keys, v->s, v->n) : NAME_NONE;
}

static void read_objects(Loader *l)
{
    const FbxTree *t = &l->t;
    for (int pass = 0; pass < 2; pass++) {
        size_t n = 0;
        uint32_t of[K_COUNT] = { 0 };
        for (uint32_t list = t->n[FBX_ROOT].child; list; list = t->n[list].next) {
            if (!fbx_named(t, list, "Objects"))
                continue;
            for (uint32_t i = t->n[list].child; i; i = t->n[i].next) {
                int k = 0;
                while (k < K_COUNT && !fbx_named(t, i, kind_names[k]))
                    k++;
                if (k == K_COUNT)
                    continue;
                if (pass) {
                    Object *o = &l->o[n];
                    o->node = i;
                    o->kind = (Kind)k;
                    o->nth = of[k];
                    FbxValues it = fbx_values(t, i);
                    FbxValue v;
                    if (fbx_next(&it, &v)) {
                        o->id = v.i;
                        o->key = v.kind == FBX_INT ? (const char *)&o->id : v.kind == FBX_TEXT ? v.s : NULL;
                        o->key_len = v.kind == FBX_INT ? sizeof(o->id) : v.kind == FBX_TEXT ? v.n : 0;
                    }
                    if (o->key_len && !names_set(&l->keys, o->key, o->key_len, (uint32_t)n)) {
                        no_memory(l);
                        return;
                    }
                }
                of[k]++;
                n++;
            }
        }
        if (pass)
            break;
        l->no = n;
        memcpy(l->n, of, sizeof(of));
        if (l->n[K_MODEL] > MAX_MODELS) {
            model_fail(l->m, "too many objects (over %d million)", MAX_MODELS / 1000000);
            return;
        }
        l->o = rt_alloc((n + 1) * sizeof(l->o[0]));
        l->places = rt_alloc(((size_t)of[K_MODEL] + 1) * sizeof(l->places[0]));
        l->meshes = rt_alloc(((size_t)of[K_GEOMETRY] + of[K_MODEL] + 1) * sizeof(l->meshes[0]));
        l->looks = rt_alloc(((size_t)of[K_MATERIAL] + 1) * sizeof(l->looks[0]));
        l->pictures = rt_alloc(((size_t)of[K_TEXTURE] + 1) * sizeof(l->pictures[0]));
        l->texture_objects = rt_alloc(((size_t)of[K_TEXTURE] + 1) * sizeof(uint32_t));
        l->videos = rt_alloc(((size_t)of[K_VIDEO] + 1) * sizeof(l->videos[0]));
        if (!l->o || !l->places || !l->meshes || !l->looks || !l->pictures || !l->texture_objects || !l->videos) {
            no_memory(l);
            return;
        }
    }
    l->nmeshes = l->n[K_GEOMETRY];
    for (uint32_t i = 0; i < l->no; i++) {
        const Object *o = &l->o[i];
        if (o->kind == K_MODEL)
            l->places[o->nth].object = i;
        else if (o->kind == K_GEOMETRY)
            l->meshes[o->nth].node = o->node;
        else if (o->kind == K_TEXTURE)
            l->texture_objects[o->nth] = i, l->pictures[o->nth].texture[0] = l->pictures[o->nth].texture[1] = -2;
        else if (o->kind == K_VIDEO)
            l->videos[o->nth][0] = l->videos[o->nth][1] = -2;
        if (o->kind == K_MODEL && fbx_child(t, o->node, "Vertices", 0)) {
            l->meshes[l->nmeshes].node = o->node;
            l->places[o->nth].mesh = (uint32_t)++l->nmeshes;
        }
    }
}

static void read_links(Loader *l)
{
    const FbxTree *t = &l->t;
    for (uint32_t list = t->n[FBX_ROOT].child; list; list = t->n[list].next) {
        if (!fbx_named(t, list, "Connections"))
            continue;
        for (uint32_t i = t->n[list].child; i && !l->m->failed; i = t->n[i].next) {
            if (!fbx_named(t, i, "C") && !fbx_named(t, i, "Connect"))
                continue;
            FbxValues it = fbx_values(t, i);
            FbxValue how, from, to, slot;
            if (!fbx_next(&it, &how) || how.kind != FBX_TEXT || how.n != 2 || how.s[0] != 'O' || !fbx_next(&it, &from)
                || !fbx_next(&it, &to))
                continue;
            uint32_t a = find_object(l, &from), b = find_object(l, &to);
            if (a == NAME_NONE || b == NAME_NONE || a == b)
                continue;
            if (l->nlinks >= UINT32_MAX - 1
                || !model_room((void **)&l->links, &l->clinks, l->nlinks + 1, sizeof(l->links[0]))) {
                no_memory(l);
                return;
            }
            Link *k = &l->links[l->nlinks++];
            memset(k, 0, sizeof(*k));
            k->from = a;
            if (fbx_next(&it, &slot) && slot.kind == FBX_TEXT) {
                k->slot = slot.s;
                k->slot_len = slot.n;
            }
            Object *o = &l->o[b];
            if (o->last)
                l->links[o->last - 1].next = (uint32_t)l->nlinks;
            else
                o->first = (uint32_t)l->nlinks;
            o->last = (uint32_t)l->nlinks;
            if (l->o[a].kind == K_MODEL && o->kind == K_MODEL && !l->places[l->o[a].nth].parent)
                l->places[l->o[a].nth].parent = o->nth + 1;
        }
    }
}

// The first thing of a kind that belongs to o, after link `at` (0: the first of all); 0: none, else its link, + 1
static uint32_t belongs(const Loader *l, const Object *o, Kind kind, uint32_t at)
{
    for (at = at ? l->links[at - 1].next : o->first; at; at = l->links[at - 1].next)
        if (l->o[l->links[at - 1].from].kind == kind)
            return at;
    return 0;
}

// ---------------------------------------------------------------------------
// Placements

static Xform moved(V3 by)
{
    Xform x = xform_identity();
    x.o = by;
    return x;
}

static Xform scaled(V3 by)
{
    Xform x = xform_identity();
    x.x.x = by.x, x.y.y = by.y, x.z.z = by.z;
    return x;
}

// Turned round the three axes by these degrees, in the order FBX numbers: XYZ (x first), XZY, YZX, YXZ, ZXY, ZYX
static Xform turned(V3 by, int order)
{
    static const uint8_t axes[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 2, 0 }, { 1, 0, 2 }, { 2, 0, 1 }, { 2, 1, 0 } };
    double deg[3] = { by.x, by.y, by.z };
    Xform all = xform_identity();
    for (int i = 0; i < 3; i++) {
        int axis = axes[order >= 0 && order < 6 ? order : 0][i];
        double d = deg[axis];
        d = d > -1e15 && d < 1e15 ? d - 360.0 * (double)(int64_t)(d / 360) : 0;
        if (d == 0)
            continue;
        double c = rt_cos(d * RT_PI / 180), s = rt_sin(d * RT_PI / 180);
        Xform one = xform_identity();
        if (axis == 0)
            one.y = v3(0, c, s), one.z = v3(0, -s, c);
        else if (axis == 1)
            one.x = v3(c, 0, -s), one.z = v3(s, 0, c);
        else
            one.x = v3(c, s, 0), one.y = v3(-s, c, 0);
        all = xform_mul(&one, &all);
    }
    return all;
}

static Xform product(const Xform *x, int n)
{
    Xform all = x[0];
    for (int i = 1; i < n; i++)
        all = xform_mul(&all, &x[i]);
    return all;
}

static V3 minus(V3 a)
{
    return v3(-a.x, -a.y, -a.z);
}

static void read_place(Loader *l, Place *p)
{
    const Object *o = &l->o[p->object];
    V3 none = { 0, 0, 0 }, one = { 1, 1, 1 };
    V3 move = none, rotation = none, scale = one, rotation_offset = none, rotation_pivot = none, before = none, after = none;
    V3 scaling_offset = none, scaling_pivot = none, own_move = none, own_turn = none, own_scale = one;
    double order = 0, active = 0, limits_only = 0, inherit = 0, visibility = 1, show = 1, passed_on = 1;
    Want want[] = {
        { "Lcl Translation", &move.x, 3 }, { "Lcl Rotation", &rotation.x, 3 }, { "Lcl Scaling", &scale.x, 3 },
        { "RotationOffset", &rotation_offset.x, 3 }, { "RotationPivot", &rotation_pivot.x, 3 },
        { "PreRotation", &before.x, 3 }, { "PostRotation", &after.x, 3 },
        { "ScalingOffset", &scaling_offset.x, 3 }, { "ScalingPivot", &scaling_pivot.x, 3 },
        { "GeometricTranslation", &own_move.x, 3 }, { "GeometricRotation", &own_turn.x, 3 },
        { "GeometricScaling", &own_scale.x, 3 }, { "RotationOrder", &order, 1 }, { "RotationActive", &active, 1 },
        { "RotationSpaceForLimitOnly", &limits_only, 1 }, { "InheritType", &inherit, 1 },
        { "Visibility", &visibility, 1 }, { "Show", &show, 1 }, { "Visibility Inheritance", &passed_on, 1 },
    };
    object_properties(l, o, want, ARRAY_COUNT(want));
    if (active == 0)
        before = after = none, order = 0;
    Xform rest = turned(before, 0), by = turned(rotation, limits_only != 0 ? 0 : (int)RT_CLAMP(order, 0, 6));
    Xform end = turned(after, 0);
    end = xform_rigid_inverse(&end);
    Xform turns[] = { rest, by, end };
    p->turn = product(turns, 3);
    Xform all[] = { moved(move), moved(rotation_offset), moved(rotation_pivot), p->turn, moved(minus(rotation_pivot)),
                    moved(scaling_offset), moved(scaling_pivot), scaled(scale), moved(minus(scaling_pivot)) };
    p->local = product(all, ARRAY_COUNT(all));
    Xform own[] = { moved(own_move), turned(own_turn, 0), scaled(own_scale) };
    p->own = product(own, 3);
    p->scale = scale;
    p->inherit = (int)RT_CLAMP(inherit, 0, 2);
    p->hidden = !(visibility > 0) || show == 0;
    p->passed_on = passed_on != 0;
}

// In the file's space, its parent (NULL: none) being there already
static void place_in(Place *p, const Place *parent)
{
    if (!parent) {
        p->world = p->local;
        p->world_turn = p->turn;
        return;
    }
    p->far_one |= parent->far_one;
    p->hidden |= parent->hidden && p->passed_on;
    p->world_turn = xform_mul(&parent->world_turn, &p->turn);
    p->world = xform_mul(&parent->world, &p->local);
    if (p->inherit == 1) // scaled in its parent as anything would be
        return;
    // Else its parent's scaling comes after its own turn, in its own space: all of it, or (2) all but the parent's own
    Xform back = xform_rigid_inverse(&parent->world_turn), above = parent->world;
    above.o = v3(0, 0, 0);
    above = xform_mul(&back, &above);
    if (p->inherit == 2) {
        V3 s = parent->scale;
        Xform undo = scaled(v3(s.x != 0 ? 1 / s.x : 1, s.y != 0 ? 1 / s.y : 1, s.z != 0 ? 1 / s.z : 1));
        above = xform_mul(&above, &undo);
    }
    Xform all[] = { p->world_turn, above, scaled(p->scale) };
    V3 at = p->world.o;
    p->world = product(all, 3);
    p->world.o = at;
}

static void place_all(Loader *l)
{
    uint32_t n = l->n[K_MODEL], *up = rt_alloc(((size_t)n + 1) * sizeof(uint32_t));
    if (!up) {
        no_memory(l);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!(i & 0xff) && model_cancelled(l->m))
            break;
        read_place(l, &l->places[i]);
        // Levels of detail: the first is the finest
        const Object *o = &l->o[l->places[i].object];
        size_t len = 0;
        FbxValues it = fbx_values(&l->t, o->node);
        FbxValue v, last = { 0 };
        while (fbx_next(&it, &v) && v.kind <= FBX_TEXT && ++len < 4)
            last = v;
        if (last.kind != FBX_TEXT || !text_is(last.s, last.n, "LodGroup"))
            continue;
        uint32_t k = belongs(l, o, K_MODEL, 0);
        while (k && (k = belongs(l, o, K_MODEL, k)) != 0)
            l->places[l->o[l->links[k - 1].from].nth].far_one = true;
    }
    for (uint32_t i = 0; i < n; i++) {
        size_t waiting = 0;
        uint32_t k = i + 1;
        while (k && l->places[k - 1].state == 0) { // up to one that's done, or the top
            l->places[k - 1].state = 1;
            up[waiting++] = k - 1;
            k = l->places[k - 1].parent;
        }
        if (k && l->places[k - 1].state == 1) // (it's in itself: cut there)
            k = 0;
        while (waiting) {
            Place *p = &l->places[up[--waiting]];
            place_in(p, k ? &l->places[k - 1] : NULL);
            p->state = 2;
            k = up[waiting] + 1;
        }
    }
    rt_free(up);
}

// The file's axes and unit. Y or Z up in a right-handed space is shown as it is; anything else is turned to Y up.
static void read_settings(Loader *l)
{
    const FbxTree *t = &l->t;
    Model *m = l->m;
    uint32_t node = fbx_child(t, FBX_ROOT, "GlobalSettings", 0);
    if (!node) // (version 6)
        node = fbx_child(t, fbx_child(t, FBX_ROOT, "Objects", 0), "GlobalSettings", 0);
    double up = 1, up_sign = 1, front = 2, front_sign = 1, right = 0, right_sign = 1, cm = 1;
    Want want[] = {
        { "UpAxis", &up, 1 }, { "UpAxisSign", &up_sign, 1 }, { "FrontAxis", &front, 1 }, { "FrontAxisSign", &front_sign, 1 },
        { "CoordAxis", &right, 1 }, { "CoordAxisSign", &right_sign, 1 }, { "UnitScaleFactor", &cm, 1 },
    };
    read_properties(l, node, want, ARRAY_COUNT(want));
    l->root = xform_identity();
    m->y_up = true;
    int u = (int)RT_CLAMP(up, -1, 3), f = (int)RT_CLAMP(front, -1, 3), r = (int)RT_CLAMP(right, -1, 3);
    if (u >= 0 && u < 3 && f >= 0 && f < 3 && r >= 0 && r < 3 && u != f && f != r && r != u) {
        V3 axis[3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } }; // where each of the file's goes
        axis[r].x = right_sign < 0 ? -1 : 1;
        axis[u].y = up_sign < 0 ? -1 : 1;
        axis[f].z = front_sign < 0 ? -1 : 1;
        Xform to = { axis[0], axis[1], axis[2], { 0, 0, 0 } };
        if (xform_det(&to) < 0 || up_sign < 0 || u == 0)
            l->root = to;
        else
            m->y_up = u == 1;
    }
    static const struct { double cm; const char *name; } units[] = { { 0.1, "mm" }, { 1, "cm" }, { 10, "dm" }, { 100, "m" },
        { 100000, "km" }, { 2.54, "in" }, { 30.48, "ft" }, { 91.44, "yd" } };
    for (size_t i = 0; i < ARRAY_COUNT(units); i++)
        if (cm > units[i].cm * 0.99999 && cm < units[i].cm * 1.00001)
            rt_strcpy(m->unit, sizeof(m->unit), units[i].name);
    if (!m->unit[0]) { // some other: in centimetres
        rt_strcpy(m->unit, sizeof(m->unit), "cm");
        if (cm > 1e-9 && cm < 1e9)
            l->root.x = v3_scale(l->root.x, cm), l->root.y = v3_scale(l->root.y, cm), l->root.z = v3_scale(l->root.z, cm);
    }
}

// ---------------------------------------------------------------------------
// Pictures and materials

static uint8_t *base64(const FbxTree *t, uint32_t node, size_t *size)
{
    uint8_t *out = NULL;
    size_t n = 0, cap = 0;
    FbxValues it = fbx_values(t, node);
    FbxValue v;
    while (fbx_next(&it, &v)) { // (long ones are in several pieces)
        if (v.kind != FBX_TEXT || v.n > MAX_PICTURE || n > MAX_PICTURE)
            continue;
        if (!model_room((void **)&out, &cap, n + v.n, 1))
            break;
        uint32_t bits = 0;
        int have = 0;
        for (size_t i = 0; i < v.n; i++) {
            char c = v.s[i];
            int x = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                  : c == '+' ? 62 : c == '/' ? 63 : -1;
            if (x < 0)
                continue;
            bits = bits << 6 | (uint32_t)x;
            if ((have += 6) >= 8)
                out[n++] = (uint8_t)(bits >> (have -= 8));
        }
    }
    *size = n;
    return out;
}

// A picture kept in the file itself
static int video_picture(Loader *l, const Object *o, int solid)
{
    int *known = &l->videos[o->nth][solid];
    if (*known != -2)
        return *known;
    *known = -1;
    uint32_t node = fbx_child(&l->t, o->node, "Content", 0);
    if (!l->t.binary) {
        size_t size;
        uint8_t *d = base64(&l->t, node, &size);
        if (d)
            *known = model_texture(l->m, d, size, solid);
        rt_free(d);
        return *known;
    }
    FbxValues it = fbx_values(&l->t, node);
    FbxValue v;
    if (fbx_next(&it, &v) && (v.kind == FBX_BYTES || v.kind == FBX_TEXT) && v.n <= MAX_PICTURE)
        *known = model_texture(l->m, (const uint8_t *)v.s, v.n, solid);
    return *known;
}

// A picture beside the file: by its name as written (often a path on somebody else's computer), then with fewer and
// fewer of its folders
static int file_picture(Loader *l, const char *name, size_t n, int solid)
{
    if (!n || n > 1000)
        return -1;
    uint32_t known = names_find(&l->files[solid], name, n);
    if (known != NAME_NONE)
        return (int)known - 1;
    size_t from = n, size;
    for (int folders = 0; from && (folders += name[from - 1] == '/' || name[from - 1] == '\\') < 5;)
        from--;
    uint8_t *d = model_read_beside(l->m, name, n, MAX_PICTURE, &size);
    for (; !d && from < n; from++)
        if (from && (name[from - 1] == '/' || name[from - 1] == '\\'))
            d = model_read_beside(l->m, name + from, n - from, MAX_PICTURE, &size);
    int t = d ? model_texture(l->m, d, size, solid) : -1;
    rt_free(d);
    if (!names_set(&l->files[solid], name, n, (uint32_t)(t + 1)))
        no_memory(l);
    return t;
}

// A texture's picture (the model's number for it, -1: none), and how it's laid on
static int picture(Loader *l, uint32_t nth, bool see_through)
{
    Picture *p = &l->pictures[nth];
    const FbxTree *t = &l->t;
    const Object *o = &l->o[l->texture_objects[nth]];
    if (!p->read) {
        p->read = true;
        p->scale[0] = p->scale[1] = 1;
        double scale[3] = { 1, 1, 1 }, shift[3] = { 0, 0, 0 };
        Want want[] = { { "Scaling", scale, 3 }, { "Translation", shift, 3 }, { "UVSet", NULL, 0, &p->uv, &p->uv_len } };
        object_properties(l, o, want, ARRAY_COUNT(want));
        for (int k = 0; k < 2; k++) {
            uint32_t node = fbx_child(t, o->node, k ? "ModelUVTranslation" : "ModelUVScaling", 0);
            double *to = k ? shift : scale, x[2];
            FbxValues it = fbx_values(t, node);
            FbxValue v;
            int n = 0;
            while (n < 2 && fbx_next(&it, &v) && (v.kind == FBX_INT || v.kind == FBX_REAL))
                x[n++] = v.d;
            if (!want[k].got && n == 2)
                to[0] = x[0], to[1] = x[1];
        }
        for (int k = 0; k < 2; k++) {
            p->scale[k] = scale[k] > -1e6 && scale[k] < 1e6 && scale[k] != 0 ? scale[k] : 1;
            p->shift[k] = shift[k] > -1e6 && shift[k] < 1e6 ? shift[k] : 0;
        }
    }
    int solid = !see_through, *known = &p->texture[solid];
    if (*known != -2)
        return *known;
    *known = -1;
    const char *name = NULL;
    size_t n = 0;
    uint32_t at = belongs(l, o, K_VIDEO, 0);
    const Object *video = at ? &l->o[l->links[at - 1].from] : NULL;
    if (!video) { // (version 6 may only name it)
        FbxValue media = { .kind = FBX_TEXT };
        media.s = fbx_text(t, fbx_child(t, o->node, "Media", 0), &media.n);
        uint32_t i = media.s ? find_object(l, &media) : NAME_NONE;
        video = i != NAME_NONE && l->o[i].kind == K_VIDEO ? &l->o[i] : NULL;
    }
    if (video)
        *known = video_picture(l, video, solid);
    static const char *const names[] = { "RelativeFilename", "FileName", "Filename" };
    for (int k = 0; k < 6 && *known < 0; k++) {
        const Object *of = k < 3 ? o : video;
        size_t len;
        const char *s = of ? fbx_text(t, fbx_child(t, of->node, names[k % 3], 0), &len) : NULL;
        if (!s || !len)
            continue;
        if (!name)
            name = s, n = len;
        *known = file_picture(l, s, len, solid);
    }
    if (*known < 0 && !l->lost_picture) {
        size_t from = n;
        while (from && name[from - 1] != '/' && name[from - 1] != '\\')
            from--;
        l->lost_picture = true;
        if (n > from)
            add_note(l, "picture not found: %.*s", (int)RT_MIN(n - from, (size_t)60), name + from);
        else
            add_note(l, "a picture is missing");
    }
    return *known;
}

static bool ends_with(const char *s, size_t n, const char *end)
{
    size_t e = rt_strlen(end);
    return n >= e && text_is(s + n - e, e, end);
}

static const Look *material(Loader *l, const Object *o)
{
    Look *k = &l->looks[o->nth];
    if (k->read)
        return k;
    k->read = true;
    double diffuse[3], old[3], base[3] = { 0 }, factor = 1, clear[3] = { 0 }, clear_by = 0, opacity = 1;
    diffuse[0] = old[0] = -1;
    clear[0] = -1;
    Want want[] = {
        { "DiffuseColor", diffuse, 3 }, { "Diffuse", old, 3 }, { "DiffuseFactor", &factor, 1 },
        { "TransparentColor", clear, 3 }, { "TransparencyFactor", &clear_by, 1 }, { "Opacity", &opacity, 1 },
        { "Maya|baseColor", base, 3 }, { "3dsMax|Parameters|base_color", base, 3 },
    };
    object_properties(l, o, want, ARRAY_COUNT(want));
    const double *c = want[6].got || want[7].got ? base : want[0].got || old[0] < 0 || !want[1].got ? diffuse : old;
    k->colored = c == base || c[0] >= 0;
    for (int i = 0; i < 3; i++)
        k->c[i] = c == base ? c[i] : c[i] * factor;
    // How solid it is: some say so, else it's how much light of each colour goes through
    k->alpha = want[5].got ? opacity : 1 - clear_by * (clear[0] < 0 ? 1 : (clear[0] + clear[1] + clear[2]) / 3);
    if (!(k->alpha > 0.001)) // (nothing to see at all: many programs write that for solid ones)
        k->alpha = 1;
    k->alpha = RT_MIN(k->alpha, 1);
    for (uint32_t at = o->first; at; at = l->links[at - 1].next) {
        const Link *link = &l->links[at - 1];
        const Object *from = &l->o[link->from];
        k->see_through |= ends_with(link->slot, link->slot_len, "TransparentColor")
                       || ends_with(link->slot, link->slot_len, "TransparencyFactor") || text_is(link->slot, link->slot_len, "Opacity");
        bool colour = !link->slot_len || text_is(link->slot, link->slot_len, "DiffuseColor")
                   || ends_with(link->slot, link->slot_len, "baseColor") || ends_with(link->slot, link->slot_len, "base_color_map")
                   || ends_with(link->slot, link->slot_len, "TEX_color_map");
        if (!colour || k->picture)
            continue;
        if (from->kind == K_LAYERED) { // (several pictures over each other: the first)
            uint32_t in = belongs(l, from, K_TEXTURE, 0);
            from = in ? &l->o[l->links[in - 1].from] : from;
        }
        if (from->kind == K_TEXTURE)
            k->picture = from->nth + 1;
    }
    return k;
}

// ---------------------------------------------------------------------------
// Meshes

static void free_layer(Layer *a)
{
    rt_free(a->v);
    rt_free(a->at);
    memset(a, 0, sizeof(*a));
}

static void free_mesh(Loader *l, Mesh *g)
{
    rt_free(g->p);
    rt_free(g->corner);
    g->p = NULL, g->corner = NULL;
    free_layer(&g->normal);
    free_layer(&g->color);
    free_layer(&g->material);
    free_layer(&g->picture);
    for (int i = 0; i < MAX_UV; i++)
        free_layer(&g->uv[i]);
    g->nuv = 0;
    g->read = false;
    l->held -= g->bytes;
    g->bytes = 0;
}

// values NULL: only numbers for things kept elsewhere, under the name in `index`
static void read_layer(Loader *l, Mesh *g, uint32_t node, const char *values, const char *index, int size, Layer *a)
{
    FbxTree *t = &l->t;
    size_t n;
    a->read = true;
    const char *s = fbx_text(t, fbx_child(t, node, "MappingInformationType", 0), &n);
    a->by = !s ? BY_NONE : text_is(s, n, "ByPolygonVertex") ? BY_CORNER
          : text_is(s, n, "ByVertice") || text_is(s, n, "ByVertex") || text_is(s, n, "ByControlPoint") ? BY_POINT
          : text_is(s, n, "ByPolygon") ? BY_FACE : text_is(s, n, "AllSame") ? BY_ALL : BY_NONE;
    if (a->by == BY_NONE)
        return;
    s = fbx_text(t, fbx_child(t, node, "ReferenceInformationType", 0), &n);
    uint32_t at = fbx_child(t, node, index, 0);
    a->direct = values && (!at || (s && text_is(s, n, "Direct")));
    if (values) {
        fbx_reals(t, fbx_child(t, node, values, 0), &a->v, &a->n);
        g->bytes += a->n * sizeof(double);
        a->n /= (size_t)size;
        if (!a->n) { // (it only says that there are some)
            a->by = BY_NONE;
            return;
        }
    }
    if (!a->direct)
        fbx_ints(t, at, &a->at, &a->nat);
    g->bytes += a->nat * sizeof(int32_t);
}

static Mesh *read_mesh(Loader *l, size_t i)
{
    Mesh *g = &l->meshes[i];
    FbxTree *t = &l->t;
    if (g->read)
        return g;
    if (l->held > MAX_HELD)
        for (size_t k = 0; k < l->nmeshes; k++)
            if (l->meshes[k].read)
                free_mesh(l, &l->meshes[k]);
    g->read = true;
    fbx_reals(t, fbx_child(t, g->node, "Vertices", 0), &g->p, &g->np);
    fbx_ints(t, fbx_child(t, g->node, "PolygonVertexIndex", 0), &g->corner, &g->ncorner);
    g->bytes = g->np * sizeof(double) + g->ncorner * sizeof(int32_t);
    g->np /= 3;
    read_layer(l, g, fbx_child(t, g->node, "LayerElementNormal", 0), "Normals", "NormalsIndex", 3, &g->normal);
    read_layer(l, g, fbx_child(t, g->node, "LayerElementColor", 0), "Colors", "ColorIndex", 4, &g->color);
    read_layer(l, g, fbx_child(t, g->node, "LayerElementMaterial", 0), NULL, "Materials", 1, &g->material);
    read_layer(l, g, fbx_child(t, g->node, "LayerElementTexture", 0), NULL, "TextureId", 1, &g->picture);
    for (uint32_t k = 0; g->nuv < MAX_UV && (k = fbx_child(t, g->node, "LayerElementUV", k)) != 0;)
        g->uv_node[g->nuv++] = k;
    g->colored = false; // (all white: not a colour anybody gave it)
    for (size_t k = 0; !g->colored && k < g->color.n; k++)
        for (int c = 0; c < 3; c++)
            g->colored |= g->color.v[4 * k + c] < 0.999;
    l->held += g->bytes;
    l->work += g->bytes / 8;
    return g;
}

// The set of picture coordinates a texture asks for by name, or the first
static const Layer *picture_places(Loader *l, Mesh *g, const Picture *p)
{
    if (!g->nuv)
        return NULL;
    int use = 0;
    for (int i = g->nuv - 1; p->uv_len && i >= 0; i--) {
        size_t n;
        const char *s = fbx_text(&l->t, fbx_child(&l->t, g->uv_node[i], "Name", 0), &n);
        if (s && n == p->uv_len && !memcmp(s, p->uv, n))
            use = i;
    }
    Layer *a = &g->uv[use];
    if (!a->read) {
        size_t before = g->bytes;
        read_layer(l, g, g->uv_node[use], "UV", "UVIndex", 2, a);
        l->held += g->bytes - before;
    }
    return a->by != BY_NONE ? a : NULL;
}

// Which of a layer's values is for this corner (its place in the list of them), point and face; -1: none
static int64_t of_layer(const Layer *a, size_t corner, size_t point, size_t face)
{
    size_t i = a->by == BY_CORNER ? corner : a->by == BY_POINT ? point : a->by == BY_FACE ? face : 0;
    if (a->by == BY_NONE)
        return -1;
    if (!a->direct) {
        if (i >= a->nat || a->at[i] < 0)
            return -1;
        i = (size_t)a->at[i];
    }
    return !a->v || i < a->n ? (int64_t)i : -1;
}

static bool same_normal(const Layer *a, int64_t i, int64_t k)
{
    return i == k || (i >= 0 && k >= 0 && !memcmp(a->v + 3 * i, a->v + 3 * k, 3 * sizeof(double)));
}

// The vertex for a point with this normal, colour and place in the picture: one made before, or a new one
static uint32_t vertex(Loader *l, const Mesh *g, const Xform *at, bool mirrored, size_t point, int64_t normal, uint32_t rgba,
                       const float uv[2])
{
    uint32_t i = l->first[point];
    for (int n = 0; i && n < 64; n++) {
        const ModelVertex *v = &l->m->v[i - 1];
        if (v->rgba == rgba && v->uv[0] == uv[0] && v->uv[1] == uv[1] && same_normal(&g->normal, l->made[i - 1].normal, normal))
            return i - 1;
        i = l->made[i - 1].next;
    }
    V3 n = { 0, 0, 0 };
    if (normal >= 0) {
        n = v3(g->normal.v[3 * normal], g->normal.v[3 * normal + 1], g->normal.v[3 * normal + 2]);
        n = xform_normal(at, v3_unit_or(n, v3(0, 0, 0)));
        n = mirrored ? minus(n) : n;
    }
    V3 p = xform_point(at, v3(g->p[3 * point], g->p[3 * point + 1], g->p[3 * point + 2]));
    i = model_vertex(l->m, p, normal >= 0 ? &n : NULL, rgba, uv);
    if (i == MODEL_NONE)
        return i;
    if (!model_room((void **)&l->made, &l->cmade, (size_t)i + 1, sizeof(l->made[0]))) {
        no_memory(l);
        return MODEL_NONE;
    }
    Made made = { (int32_t)normal, l->first[point] };
    l->made[i] = made;
    l->first[point] = i + 1;
    return i;
}

typedef struct Style { // what one face looks like
    uint32_t rgba;
    double alpha;
    int texture;
    const Picture *picture;
    const Layer *uv;
    bool clear;
} Style;

static Style face_style(Loader *l, Mesh *g, size_t face, size_t corner)
{
    Style s = { 0, 1, -1, NULL, NULL, false };
    int64_t k = g->material.by == BY_NONE ? 0 : of_layer(&g->material, corner, 0, face);
    const Look *look = k >= 0 && k < (int64_t)l->nmaterials ? material(l, &l->o[l->materials[k]]) : NULL;
    uint32_t nth = look ? look->picture : 0;
    if (!nth && l->ntextures) { // (version 6: pictures may belong to the model)
        k = g->picture.by == BY_NONE ? 0 : of_layer(&g->picture, corner, 0, face);
        nth = k >= 0 && k < (int64_t)l->ntextures ? l->textures[k] + 1 : 0;
    }
    if (nth) {
        s.texture = picture(l, nth - 1, look && look->see_through);
        s.picture = &l->pictures[nth - 1];
        s.uv = s.texture >= 0 ? picture_places(l, g, s.picture) : NULL;
    }
    if (look)
        s.alpha = look->alpha;
    if (s.texture >= 0)
        s.rgba = model_rgba(1, 1, 1, s.alpha);
    else if (look && look->colored)
        s.rgba = model_rgba(look->c[0], look->c[1], look->c[2], s.alpha);
    else if (s.alpha < 1)
        s.rgba = model_rgba(0.8, 0.8, 0.8, s.alpha);
    s.clear = s.alpha < 0.999 || (s.texture >= 0 && l->m->textures[s.texture].clear);
    return s;
}

// What belongs to a model, in order: the materials and textures its meshes count from 0
static void list_of(Loader *l, const Object *o, Kind kind, uint32_t **list, size_t *n, size_t *cap)
{
    *n = 0;
    for (uint32_t at = 0; o && (at = belongs(l, o, kind, at)) != 0;) {
        if (!model_room((void **)list, cap, *n + 1, sizeof(uint32_t))) {
            no_memory(l);
            return;
        }
        uint32_t i = l->links[at - 1].from;
        (*list)[(*n)++] = kind == K_TEXTURE ? l->o[i].nth : i;
    }
}

static void draw_mesh(Loader *l, size_t which, const Object *model, const Xform *at)
{
    Model *m = l->m;
    Mesh *g = read_mesh(l, which);
    l->work += g->np + g->ncorner;
    if (l->work > MAX_WORK) {
        model_fail(m, "too many objects for GVG to show");
        return;
    }
    if (m->failed || !g->np || !g->ncorner)
        return;
    if (!model_room((void **)&l->first, &l->cfirst, g->np, sizeof(l->first[0]))) {
        no_memory(l);
        return;
    }
    memset(l->first, 0, g->np * sizeof(l->first[0]));
    list_of(l, model, K_MATERIAL, &l->materials, &l->nmaterials, &l->cmaterials);
    list_of(l, model, K_TEXTURE, &l->textures, &l->ntextures, &l->ctextures);
    bool mirrored = xform_det(at) < 0;
    size_t face = 0;
    for (size_t from = 0, end; from < g->ncorner && !m->failed; from = end, face++) {
        if (!(face & 0x3fff) && model_cancelled(m))
            return;
        bool bad = false;
        for (end = from; end < g->ncorner; end++) {
            int32_t i = g->corner[end];
            bad |= (size_t)(i < 0 ? -1 - i : i) >= g->np;
            if (i < 0)
                break;
        }
        bad |= end == g->ncorner; // (the last one isn't finished)
        end += end < g->ncorner;
        size_t n = end - from;
        if (bad) {
            m->skipped++;
            continue;
        }
        if (!model_room((void **)&l->face, &l->cface, n, sizeof(l->face[0]))
            || !model_room((void **)&l->face_at, &l->cface_at, n, sizeof(l->face_at[0]))) {
            no_memory(l);
            return;
        }
        if (n == 2) { // an edge by itself
            int32_t a = g->corner[from], b = -1 - g->corner[from + 1];
            model_line(m, xform_point(at, v3(g->p[3 * a], g->p[3 * a + 1], g->p[3 * a + 2])),
                       xform_point(at, v3(g->p[3 * b], g->p[3 * b + 1], g->p[3 * b + 2])), 0);
        }
        if (n < 3)
            continue;
        Style s = face_style(l, g, face, from);
        for (size_t k = 0; k < n; k++) {
            size_t corner = from + k, to = mirrored ? n - 1 - k : k;
            int32_t i = g->corner[corner];
            size_t point = (size_t)(i < 0 ? -1 - i : i);
            float uv[2] = { 0, 0 };
            int64_t v = s.uv ? of_layer(s.uv, corner, point, face) : -1;
            if (v >= 0) { // (its pictures start at the bottom)
                double x = s.uv->v[2 * v] * s.picture->scale[0] + s.picture->shift[0];
                double y = s.uv->v[2 * v + 1] * s.picture->scale[1] + s.picture->shift[1];
                uv[0] = (float)RT_CLAMP(x, -1e6, 1e6);
                uv[1] = (float)(1 - RT_CLAMP(y, -1e6, 1e6));
            }
            uint32_t rgba = s.rgba;
            v = g->colored && s.texture < 0 ? of_layer(&g->color, corner, point, face) : -1;
            if (v >= 0)
                rgba = model_rgba(g->color.v[4 * v], g->color.v[4 * v + 1], g->color.v[4 * v + 2], s.alpha);
            v = of_layer(&g->normal, corner, point, face);
            l->face[to] = vertex(l, g, at, mirrored, point, v <= INT32_MAX ? v : -1, rgba, uv);
            l->face_at[to] = v3(g->p[3 * point], g->p[3 * point + 1], g->p[3 * point + 2]);
        }
        model_group(m, s.texture, s.clear);
        model_polygon(m, &l->cdt, l->face, l->face_at, n);
    }
}

// ---------------------------------------------------------------------------

// Whether something in it moves: a curve whose values aren't all the same
static bool animated(Loader *l)
{
    FbxTree *t = &l->t;
    uint32_t list = fbx_child(t, FBX_ROOT, "Objects", 0);
    bool moves = false;
    int looked = 0;
    for (uint32_t i = 0; !moves && looked < 500 && (i = fbx_child(t, list, "AnimationCurve", i)) != 0; looked++) {
        double *v;
        size_t n;
        fbx_reals(t, fbx_child(t, i, "KeyValueFloat", 0), &v, &n);
        for (size_t k = 1; k < n && !moves; k++)
            moves = v[k] - v[0] > 1e-4 || v[k] - v[0] < -1e-4;
        rt_free(v);
    }
    return moves;
}

// Shapes that aren't meshes (NURBS, curves): what kinds there are
static void find_curves(Loader *l)
{
    const FbxTree *t = &l->t;
    for (uint32_t i = 0; i < l->no; i++) {
        const Object *o = &l->o[i];
        if ((o->kind != K_GEOMETRY && o->kind != K_MODEL) || fbx_child(t, o->node, "Vertices", 0)
            || (o->kind == K_MODEL && !fbx_child(t, o->node, "Points", 0)))
            continue;
        FbxValues it = fbx_values(t, o->node);
        FbxValue v, last = { 0 };
        for (int k = 0; k < 4 && fbx_next(&it, &v); k++)
            if (v.kind == FBX_TEXT)
                last = v;
        if (last.kind != FBX_TEXT || text_is(last.s, last.n, "Shape") || text_is(last.s, last.n, "Mesh")) // (Shape: a
            continue;                                                                   // face's smile, say; not a thing)
        size_t had = rt_strlen(l->curve_kinds);
        bool known = false;
        for (size_t k = 0; k + last.n <= had; k++)
            known |= !memcmp(l->curve_kinds + k, last.s, last.n);
        if (!known && last.n < 24 && had + last.n + 3 < sizeof(l->curve_kinds))
            rt_snprintf(l->curve_kinds + had, sizeof(l->curve_kinds) - had, "%s%.*s", had ? ", " : "", (int)last.n, last.s);
        l->curves++;
    }
}

static void draw_all(Loader *l, bool with_hidden)
{
    Model *m = l->m;
    l->hidden = 0;
    for (uint32_t i = 0; i < l->n[K_MODEL] && !m->failed && !model_cancelled(m); i++) {
        const Place *p = &l->places[i];
        const Object *o = &l->o[p->object];
        uint32_t at = belongs(l, o, K_GEOMETRY, 0);
        if (p->far_one || (!p->mesh && !at))
            continue;
        if (p->hidden && !with_hidden) {
            l->hidden++;
            continue;
        }
        Xform to = xform_mul(&l->root, &p->world);
        to = xform_mul(&to, &p->own);
        if (p->mesh)
            draw_mesh(l, p->mesh - 1, o, &to);
        for (; at && !m->failed; at = belongs(l, o, K_GEOMETRY, at))
            draw_mesh(l, l->o[l->links[at - 1].from].nth, o, &to);
        if (l->t.binary)
            model_progress(m, i, l->n[K_MODEL]);
        else
            model_progress(m, (size_t)l->n[K_MODEL] + i, (size_t)l->n[K_MODEL] * 2);
    }
    for (size_t i = 0; !l->nlinks && i < l->n[K_GEOMETRY] && !m->failed; i++) // (cut off before what belongs where)
        draw_mesh(l, i, NULL, &l->root);
}

bool fbx_load(Model *m, const uint8_t *d, size_t size)
{
    Loader l;
    memset(&l, 0, sizeof(l));
    l.m = m;
    if (fbx_tree(&l.t, m, d, size)) {
        int version = l.t.version;
        if (version)
            rt_snprintf(m->format, sizeof(m->format), "FBX %d.%d (%s)", version / 1000, version / 100 % 10, l.t.binary ? "binary" : "text");
        else
            rt_strcpy(m->format, sizeof(m->format), "FBX");
        if (version && version < 6000)
            model_fail(m, "FBX version %d.%d: only 6 and 7 can be read", version / 1000, version / 100 % 10);
        find_templates(&l);
        read_settings(&l);
        if (!m->failed)
            read_objects(&l);
        if (!m->failed)
            read_links(&l);
        if (!m->failed)
            place_all(&l);
        if (!m->failed)
            draw_all(&l, false);
        if (!m->failed && !m->nidx && !m->nlines && l.hidden) // (all of it hidden: shown after all)
            draw_all(&l, true);
        find_curves(&l);
        if (!m->failed && !model_cancelled(m) && !m->nidx && !m->nlines && !m->skipped) {
            if (l.curves)
                model_fail(m, "there are no meshes in this FBX file, only %s", l.curve_kinds[0] ? l.curve_kinds : "curves");
            else
                model_fail(m, l.t.damaged ? "this FBX file is cut short or damaged" : "there are no meshes in this FBX file");
        }
        if (!m->failed) {
            if (l.t.damaged)
                add_note(&l, "the file is damaged or cut short: this is what could be read");
            else if (m->skipped)
                add_note(&l, "%zu damaged faces left out", m->skipped);
            if (l.curves)
                add_note(&l, "not shown: %s", l.curve_kinds[0] ? l.curve_kinds : "curves");
            if (l.hidden)
                add_note(&l, "%zu hidden object%s not shown", l.hidden, l.hidden == 1 ? "" : "s");
            if (animated(&l))
                add_note(&l, "its animation isn't played");
        }
    }
    for (size_t i = 0; l.meshes && i < l.nmeshes; i++)
        free_mesh(&l, &l.meshes[i]);
    rt_free(l.o);
    rt_free(l.links);
    rt_free(l.places);
    rt_free(l.meshes);
    rt_free(l.looks);
    rt_free(l.pictures);
    rt_free(l.texture_objects);
    rt_free(l.videos);
    rt_free(l.materials);
    rt_free(l.textures);
    rt_free(l.first);
    rt_free(l.face);
    rt_free(l.face_at);
    rt_free(l.made);
    names_free(&l.keys);
    names_free(&l.files[0]);
    names_free(&l.files[1]);
    cdt_free(&l.cdt);
    fbx_tree_free(&l.t);
    return !m->failed;
}
