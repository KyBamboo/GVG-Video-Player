// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// step.c - STEP files (ISO 10303-21 text; AP203, AP214 and AP242): solids and shells by their trimmed faces, put
// together into assemblies, with their colours and units.
//
// The file is a list of numbered items that point to each other: #12=NAME(values). They're found and sorted by kind
// first; values are read when they're needed. What to show starts from the representations (a part's shape, or an
// assembly's) that aren't placed in another: each draws its own solids, then the representations placed in it.
// step_geom.c knows the curves and surfaces, step_face.c fills the faces.
#include "step.h"

#define MAX_DEPTH 64       // assemblies in assemblies
#define MAX_PLACED 1000000 // parts placed in all
#define CHORD 0.0003       // how far triangles may be off a curved surface, of their solid's size

static const struct {
    const char *name;
    uint8_t type;
} kinds[] = {
    { "SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "ADVANCED_BREP_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "FACETED_BREP_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "MANIFOLD_SURFACE_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "GEOMETRICALLY_BOUNDED_SURFACE_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "GEOMETRICALLY_BOUNDED_WIREFRAME_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "TESSELLATED_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "CSG_SHAPE_REPRESENTATION", S_REPRESENTATION },
    { "SHAPE_REPRESENTATION_RELATIONSHIP", S_REP_RELATION },
    { "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION", S_REP_RELATION_PLACED },
    { "MAPPED_ITEM", S_MAPPED_ITEM },
    { "STYLED_ITEM", S_STYLED_ITEM },
    { "OVER_RIDING_STYLED_ITEM", S_STYLED_ITEM },
    { "CONTEXT_DEPENDENT_SHAPE_REPRESENTATION", S_CDSR },
    { "SHAPE_DEFINITION_REPRESENTATION", S_SDR },
    { "INVISIBILITY", S_INVISIBILITY },
    { "NEXT_ASSEMBLY_USAGE_OCCURRENCE", S_NAUO },
    { "MANIFOLD_SOLID_BREP", S_SOLID },
    { "FACETED_BREP", S_SOLID },
    { "BREP_WITH_VOIDS", S_SOLID_VOIDS },
    { "SHELL_BASED_SURFACE_MODEL", S_SHELL_MODEL },
    { "FACE_BASED_SURFACE_MODEL", S_FACE_MODEL },
    { "GEOMETRIC_CURVE_SET", S_CURVE_SET },
    { "GEOMETRIC_SET", S_CURVE_SET },
    { "CLOSED_SHELL", S_SHELL },
    { "OPEN_SHELL", S_SHELL },
    { "CONNECTED_FACE_SET", S_SHELL },
    { "ORIENTED_CLOSED_SHELL", S_ORIENTED_SHELL },
    { "ORIENTED_OPEN_SHELL", S_ORIENTED_SHELL },
    { "ADVANCED_FACE", S_FACE },
    { "FACE_SURFACE", S_FACE },
    { "FACE", S_PLAIN_FACE },
    { "ORIENTED_FACE", S_ORIENTED_FACE },
    { "EDGE_LOOP", S_EDGE_LOOP },
    { "POLY_LOOP", S_POLY_LOOP },
    { "VERTEX_LOOP", S_VERTEX_LOOP },
    { "EDGE_CURVE", S_EDGE_CURVE },
    { "CARTESIAN_POINT", S_POINT },
    { "VERTEX_POINT", S_VERTEX },
    { "TESSELLATED_SOLID", S_TESS_SOLID },
    { "TESSELLATED_SHELL", S_TESS_SOLID },
    { "TRIANGULATED_FACE", S_TESS_FACE },
    { "COMPLEX_TRIANGULATED_FACE", S_TESS_FACE_STRIPS },
    { "TRIANGULATED_SURFACE_SET", S_TESS_SET },
    { "COMPLEX_TRIANGULATED_SURFACE_SET", S_TESS_SET_STRIPS },
    { "LINE", S_LINE },
    { "CIRCLE", S_CIRCLE },
    { "ELLIPSE", S_ELLIPSE },
    { "PARABOLA", S_PARABOLA },
    { "HYPERBOLA", S_HYPERBOLA },
    { "B_SPLINE_CURVE_WITH_KNOTS", S_SPLINE_CURVE },
    { "UNIFORM_CURVE", S_EVEN_CURVE },
    { "QUASI_UNIFORM_CURVE", S_QUASI_CURVE },
    { "BEZIER_CURVE", S_BEZIER_CURVE },
    { "POLYLINE", S_POLYLINE },
    { "TRIMMED_CURVE", S_TRIMMED_CURVE },
    { "COMPOSITE_CURVE", S_COMPOSITE_CURVE },
    { "SURFACE_CURVE", S_SURFACE_CURVE },
    { "SEAM_CURVE", S_SURFACE_CURVE },
    { "INTERSECTION_CURVE", S_SURFACE_CURVE },
    { "BOUNDED_SURFACE_CURVE", S_SURFACE_CURVE },
    { "OFFSET_CURVE_3D", S_OFFSET_CURVE },
    { "PLANE", S_PLANE },
    { "CYLINDRICAL_SURFACE", S_CYLINDER },
    { "CONICAL_SURFACE", S_CONE },
    { "SPHERICAL_SURFACE", S_SPHERE },
    { "TOROIDAL_SURFACE", S_TORUS },
    { "DEGENERATE_TOROIDAL_SURFACE", S_TORUS },
    { "SURFACE_OF_LINEAR_EXTRUSION", S_EXTRUSION },
    { "SURFACE_OF_REVOLUTION", S_REVOLUTION },
    { "B_SPLINE_SURFACE_WITH_KNOTS", S_SPLINE_SURFACE },
    { "UNIFORM_SURFACE", S_EVEN_SURFACE },
    { "QUASI_UNIFORM_SURFACE", S_QUASI_SURFACE },
    { "BEZIER_SURFACE", S_BEZIER_SURFACE },
    { "RECTANGULAR_TRIMMED_SURFACE", S_TRIMMED_SURFACE },
    { "CURVE_BOUNDED_SURFACE", S_BOUNDED_SURFACE },
    { "OFFSET_SURFACE", S_OFFSET_SURFACE },
    { "COLOUR_RGB", S_RGB },
    { "DRAUGHTING_PRE_DEFINED_COLOUR", S_NAMED_COLOR },
    { "PRE_DEFINED_COLOUR", S_NAMED_COLOR },
    { "SURFACE_STYLE_TRANSPARENT", S_TRANSPARENT },
};

bool step_no_memory(Step *s)
{
    return model_fail(s->m, "not enough memory for this model");
}

// ---------------------------------------------------------------------------
// Values

// Past spaces, line ends and comments
static void blank(StepCursor *c)
{
    while (c->p < c->end) {
        if ((uint8_t)*c->p <= ' ') {
            c->p++;
        } else if (*c->p == '/' && c->p + 1 < c->end && c->p[1] == '*') {
            c->p += 2;
            while (c->p < c->end && !(*c->p == '*' && c->p + 1 < c->end && c->p[1] == '/'))
                c->p++;
            c->p = c->p + 2 < c->end ? c->p + 2 : c->end;
        } else {
            break;
        }
    }
}

static void string(StepCursor *c) // at its first quote; a quote inside is two
{
    for (c->p++; c->p < c->end; c->p++)
        if (*c->p == '\'') {
            if (c->p + 1 < c->end && c->p[1] == '\'')
                c->p++;
            else
                break;
        }
    if (c->p < c->end)
        c->p++;
}

// On from inside a value to the next (past the comma), or to the list's ')'
static void finish(StepCursor *c)
{
    int depth = 0;
    while (c->p < c->end) {
        char x = *c->p;
        if (x == '\'') {
            string(c);
            continue;
        }
        if (x == '/') {
            const char *before = c->p;
            blank(c);
            if (c->p != before)
                continue;
        }
        if (x == ';' || (x == ')' && !depth))
            return;
        if (x == ',' && !depth) {
            c->p++;
            return;
        }
        depth += (x == '(') - (x == ')');
        c->p++;
    }
}

void step_skip(StepCursor *c)
{
    finish(c);
}

bool step_more(StepCursor *c)
{
    blank(c);
    return c->p < c->end && *c->p != ')' && *c->p != ';';
}

bool step_open(StepCursor *c)
{
    blank(c);
    if (c->p < c->end && *c->p == '(') {
        c->p++;
        return true;
    }
    finish(c);
    return false;
}

void step_close(StepCursor *c)
{
    while (step_more(c))
        finish(c);
    if (c->p < c->end && *c->p == ')')
        c->p++;
    finish(c);
}

bool step_ref(const Step *s, StepCursor *c, uint32_t *item)
{
    blank(c);
    *item = STEP_NONE;
    bool ok = c->p < c->end && *c->p == '#';
    if (ok) {
        uint64_t id = 0;
        for (c->p++; c->p < c->end && *c->p >= '0' && *c->p <= '9' && id < UINT32_MAX; c->p++)
            id = id * 10 + (uint64_t)(*c->p - '0');
        if (id < UINT32_MAX)
            *item = step_find(s, (uint32_t)id);
    }
    finish(c);
    return ok;
}

// Into a value with its kind before it: LENGTH_MEASURE(25.4)
static void into_kind(StepCursor *c)
{
    blank(c);
    const char *p = c->p;
    while (p < c->end && ((*p >= 'A' && *p <= 'Z') || *p == '_' || (p > c->p && *p >= '0' && *p <= '9')))
        p++;
    if (p == c->p)
        return;
    StepCursor in = { p, c->end };
    blank(&in);
    if (in.p < in.end && *in.p == '(')
        c->p = in.p + 1;
}

bool step_real(StepCursor *c, double *v)
{
    StepCursor in = *c;
    into_kind(&in);
    blank(&in);
    bool ok = text_double(&in.p, in.end, v) && *v > -1e100 && *v < 1e100;
    finish(c);
    return ok;
}

bool step_int(StepCursor *c, int64_t *v)
{
    StepCursor in = *c;
    into_kind(&in);
    blank(&in);
    bool ok = text_int(&in.p, in.end, v);
    finish(c);
    return ok;
}

bool step_name(StepCursor *c, const char **s, size_t *n)
{
    blank(c);
    bool ok = c->p < c->end && (*c->p == '.' || *c->p == '\'');
    if (ok) {
        char quote = *c->p;
        *s = c->p + 1;
        if (quote == '\'') {
            string(c);
            *n = c->p > *s ? (size_t)(c->p - *s - 1) : 0;
        } else {
            const char *p = c->p + 1;
            while (p < c->end && *p != '.' && *p != ',' && *p != ')')
                p++;
            *n = (size_t)(p - *s);
        }
    }
    finish(c);
    return ok;
}

bool step_yes(StepCursor *c, bool other)
{
    const char *w;
    size_t n;
    if (!step_name(c, &w, &n) || n != 1)
        return other;
    return *w == 'T' ? true : *w == 'F' ? false : other;
}

bool step_is(const StepItem *i, const char *name)
{
    return text_is(i->name, i->name_len, name);
}

bool step_values(const Step *s, uint32_t item, const char *part, StepCursor *c)
{
    if (item == STEP_NONE)
        return false;
    const StepItem *i = &s->items[item];
    c->p = i->args + 1;
    c->end = s->end;
    if (i->name_len)
        return !part || step_is(i, part);
    while (part && step_more(c)) { // each NAME(values), nothing between
        const char *name = c->p;
        while (c->p < c->end && *c->p != '(' && *c->p != ')' && (uint8_t)*c->p > ' ')
            c->p++;
        size_t n = (size_t)(c->p - name);
        blank(c);
        if (c->p >= c->end || *c->p != '(')
            return false;
        c->p++;
        if (text_is(name, n, part))
            return true;
        while (step_more(c))
            finish(c);
        if (c->p < c->end && *c->p == ')')
            c->p++;
    }
    return false;
}

bool step_value(const Step *s, uint32_t item, int n, StepCursor *c)
{
    if (!step_values(s, item, NULL, c))
        return false;
    while (n-- > 0)
        finish(c);
    return step_more(c);
}

// The next item an item's values point to, in its lists too (*lists: how many it's inside of; 0 at first)
static bool next_ref(const Step *s, StepCursor *c, int *lists, uint32_t *item)
{
    for (;;) {
        blank(c);
        if (c->p >= c->end || *c->p == ';')
            return false;
        if (*c->p == '(') {
            c->p++, ++*lists;
        } else if (*c->p == ')') {
            if (!(*lists)--)
                return false;
            c->p++;
            blank(c);
            if (c->p < c->end && *c->p == ',')
                c->p++;
        } else if (step_ref(s, c, item)) {
            return true;
        }
    }
}

// ---------------------------------------------------------------------------
// The items

static size_t slot_of(const Step *s, uint32_t id)
{
    size_t at = (id * 0x9E3779B1u) & (s->slots - 1);
    while (s->table[at] && s->items[s->table[at] - 1].id != id)
        at = (at + 1) & (s->slots - 1);
    return at;
}

uint32_t step_find(const Step *s, uint32_t id)
{
    uint32_t i = s->table[slot_of(s, id)];
    return i ? i - 1 : STEP_NONE;
}

static bool name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (c >= 'a' && c <= 'z');
}

static int type_of(const NameMap *names, const char *name, size_t n)
{
    uint32_t t = names_find(names, name, n);
    return t == NAME_NONE ? S_OTHER : (int)t;
}

// What a complex item is, by the first of its names that says
static int complex_type(const NameMap *names, StepCursor c)
{
    int type = S_COMPLEX;
    while (step_more(&c)) {
        const char *name = c.p;
        while (c.p < c.end && name_char(*c.p))
            c.p++;
        int t = type_of(names, name, (size_t)(c.p - name));
        if (t == S_REP_RELATION_PLACED || (t != S_OTHER && type == S_COMPLEX))
            type = t;
        blank(&c);
        if (c.p >= c.end || *c.p != '(')
            break;
        c.p++;
        while (step_more(&c))
            finish(&c);
        if (c.p < c.end && *c.p == ')')
            c.p++;
    }
    return type;
}

static bool read_items(Step *s)
{
    Model *m = s->m;
    NameMap names = { 0 };
    bool ok = true;
    for (size_t i = 0; i < ARRAY_COUNT(kinds); i++)
        ok &= names_set(&names, kinds[i].name, rt_strlen(kinds[i].name), kinds[i].type);
    StepCursor c = { s->text, s->end };
    size_t count = 0;
    while (ok) {
        blank(&c);
        if (c.p >= c.end)
            break;
        if (*c.p != '#') { // the header, DATA;, ENDSEC;
            while (c.p < c.end && *c.p != ';') {
                if (*c.p == '\'') {
                    string(&c);
                } else if (*c.p == '/') {
                    const char *before = c.p;
                    blank(&c);
                    c.p += c.p == before;
                } else {
                    c.p++;
                }
            }
            c.p += c.p < c.end;
            continue;
        }
        uint64_t id = 0;
        for (c.p++; c.p < c.end && *c.p >= '0' && *c.p <= '9'; c.p++)
            id = RT_MIN(id * 10 + (uint64_t)(*c.p - '0'), UINT32_MAX);
        blank(&c);
        StepItem i = { NULL, NULL, (uint32_t)id, 0, S_OTHER };
        if (c.p < c.end && *c.p == '=') {
            c.p++;
            blank(&c);
            i.name = c.p;
            while (c.p < c.end && name_char(*c.p) && c.p - i.name < 200)
                c.p++;
            i.name_len = (uint16_t)(c.p - i.name);
            blank(&c);
            i.args = c.p;
        }
        bool good = i.args && i.args < c.end && *i.args == '(' && id < UINT32_MAX;
        if (good) {
            StepCursor in = { i.args + 1, s->end };
            i.type = (uint8_t)(i.name_len ? type_of(&names, i.name, i.name_len) : complex_type(&names, in));
            if (s->nitems >= 200000000 || !model_room((void **)&s->items, &s->citems, s->nitems + 1, sizeof(i))) {
                ok = step_no_memory(s);
                break;
            }
            s->items[s->nitems++] = i;
        }
        while (c.p < c.end && *c.p != ';') { // to its end
            if (*c.p == '\'') {
                string(&c);
            } else if (*c.p == '/') {
                const char *before = c.p;
                blank(&c);
                c.p += c.p == before;
            } else {
                c.p++;
            }
        }
        c.p += c.p < c.end;
        if (!(++count & 4095)) {
            model_progress(m, (size_t)(c.p - s->text) / 4, (size_t)(s->end - s->text));
            ok = !model_cancelled(m);
        }
    }
    names_free(&names);
    if (!ok)
        return false;
    if (!s->nitems)
        return model_fail(m, "there's nothing in this STEP file");
    for (s->slots = 64; s->slots < s->nitems * 2;)
        s->slots *= 2;
    s->table = rt_alloc(s->slots * sizeof(uint32_t));
    s->made = rt_alloc(s->nitems * sizeof(uint32_t));
    s->color = rt_alloc(s->nitems * sizeof(uint32_t));
    s->stamp = rt_alloc(s->nitems * sizeof(uint32_t));
    s->flags = rt_alloc(s->nitems);
    s->uses = rt_alloc(s->nitems);
    if (!s->uses || !s->table || !s->made || !s->color || !s->stamp || !s->flags)
        return step_no_memory(s);
    for (size_t i = 0; i < s->nitems; i++) {
        size_t at = slot_of(s, s->items[i].id);
        if (!s->table[at]) // (the first of two with one number)
            s->table[at] = (uint32_t)i + 1;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Units

typedef struct Units {
    double length, angle; // to metres, to radians; 0: not said
} Units;

static double si_prefix(const char *w, size_t n)
{
    static const struct {
        const char *name;
        double by;
    } prefixes[] = { { "MILLI", 1e-3 }, { "CENTI", 1e-2 }, { "DECI", 1e-1 }, { "MICRO", 1e-6 }, { "NANO", 1e-9 },
                     { "KILO", 1e3 },   { "HECTO", 1e2 },  { "DECA", 10 },   { "MEGA", 1e6 },   { "PICO", 1e-12 } };
    for (size_t i = 0; i < ARRAY_COUNT(prefixes); i++)
        if (text_is(w, n, prefixes[i].name))
            return prefixes[i].by;
    return 1;
}

static void read_unit(const Step *s, uint32_t item, Units *u, int depth)
{
    StepCursor c;
    const char *w = "";
    size_t n = 0;
    if (item == STEP_NONE || depth > 4)
        return;
    if (step_values(s, item, "SI_UNIT", &c)) {
        double by = 1;
        if (s->items[item].name_len)
            step_skip(&c); // (a simple one has its dimensions first)
        if (step_name(&c, &w, &n))
            by = si_prefix(w, n);
        if (!step_name(&c, &w, &n))
            return;
        if (text_is(w, n, "METRE"))
            u->length = by;
        else if (text_is(w, n, "RADIAN"))
            u->angle = by;
        return;
    }
    uint32_t measure, base;
    double v;
    if (!step_values(s, item, "CONVERSION_BASED_UNIT", &c))
        return;
    step_skip(&c);
    if (!step_ref(s, &c, &measure) || !step_values(s, measure, NULL, &c) || !step_real(&c, &v) || !step_ref(s, &c, &base)
        || !(v > 0))
        return;
    Units b = { 0, 0 };
    read_unit(s, base, &b, depth + 1);
    if (b.length > 0)
        u->length = b.length * v;
    else if (b.angle > 0)
        u->angle = b.angle * v;
}

static Units units_of(const Step *s, uint32_t representation)
{
    Units u = { 0, 0 };
    StepCursor c;
    uint32_t context, unit;
    if (step_value(s, representation, 2, &c) && step_ref(s, &c, &context)
        && step_values(s, context, "GLOBAL_UNIT_ASSIGNED_CONTEXT", &c) && step_open(&c))
        while (step_more(&c))
            if (step_ref(s, &c, &unit))
                read_unit(s, unit, &u, 0);
    return u;
}

static void name_unit(Model *m, double metres)
{
    static const struct {
        double is;
        const char *name;
    } names[] = { { 1e-3, "mm" },  { 1e-2, "cm" },   { 1, "m" },       { 0.0254, "in" },
                  { 0.3048, "ft" }, { 0.9144, "yd" }, { 1e-6, "\xC2\xB5m" }, { 1e3, "km" } };
    for (size_t i = 0; i < ARRAY_COUNT(names); i++)
        if (metres > names[i].is * 0.99999 && metres < names[i].is * 1.00001)
            rt_snprintf(m->unit, sizeof(m->unit), "%s", names[i].name);
}

// ---------------------------------------------------------------------------
// Colours

typedef struct Style {
    uint32_t rgba;
    double alpha;
    int looked; // items looked at
} Style;

// The colour somewhere below a style: through its surface's side, fill area and so on
static void find_color(const Step *s, uint32_t item, Style *t, int depth)
{
    StepCursor c;
    if (item == STEP_NONE || depth > 8 || ++t->looked > 200 || !step_values(s, item, NULL, &c))
        return;
    const StepItem *i = &s->items[item];
    if (i->type == S_RGB) {
        double v[3];
        step_skip(&c);
        if (!t->rgba && step_real(&c, &v[0]) && step_real(&c, &v[1]) && step_real(&c, &v[2]))
            t->rgba = model_rgba(v[0], v[1], v[2], 1);
        return;
    }
    if (i->type == S_NAMED_COLOR) {
        static const char *const names[] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };
        const char *w;
        size_t n;
        if (!t->rgba && step_name(&c, &w, &n))
            for (int k = 0; k < 8; k++)
                if (text_is(w, n, names[k]))
                    t->rgba = model_rgba(k & 1, k >> 1 & 1, k >> 2, 1);
        return;
    }
    if (i->type == S_TRANSPARENT) {
        double v;
        if (step_real(&c, &v))
            t->alpha = 1 - RT_CLAMP(v, 0, 1);
        return;
    }
    if (step_is(i, "CURVE_STYLE") || step_is(i, "POINT_STYLE") || step_is(i, "TEXT_STYLE"))
        return; // (its edges' and its points')
    uint32_t below;
    int lists = 0;
    while (next_ref(s, &c, &lists, &below))
        find_color(s, below, t, depth + 1);
}

static void read_colors(Step *s)
{
    for (int round = 0; round < 2; round++) // (those that override others come after them)
        for (size_t i = 0; i < s->nitems; i++) {
            StepCursor c;
            uint32_t style, item;
            if (s->items[i].type != S_STYLED_ITEM || step_is(&s->items[i], "OVER_RIDING_STYLED_ITEM") != (round == 1)
                || !step_value(s, (uint32_t)i, 1, &c) || !step_open(&c))
                continue;
            Style t = { 0, 1, 0 };
            while (step_more(&c))
                if (step_ref(s, &c, &style))
                    find_color(s, style, &t, 0);
            step_close(&c);
            if (!step_ref(s, &c, &item) || item == STEP_NONE || !t.rgba)
                continue;
            uint32_t alpha = (uint32_t)(t.alpha * 255 + 0.5);
            s->color[item] = (t.rgba & 0xFFFFFF) | RT_MAX(alpha, 1) << 24; // (nothing can't be seen at all)
        }
}

static void read_hidden(Step *s)
{
    for (size_t i = 0; i < s->nitems; i++) {
        StepCursor c, d;
        uint32_t item, below;
        if (s->items[i].type != S_INVISIBILITY || !step_values(s, (uint32_t)i, NULL, &c) || !step_open(&c))
            continue;
        while (step_more(&c)) {
            if (!step_ref(s, &c, &item) || item == STEP_NONE)
                continue;
            if (s->items[item].type == S_STYLED_ITEM) {
                if (step_value(s, item, 2, &d) && step_ref(s, &d, &below) && below != STEP_NONE)
                    s->flags[below] |= STEP_HIDDEN;
            } else if (step_is(&s->items[item], "PRESENTATION_LAYER_ASSIGNMENT")) {
                if (step_value(s, item, 2, &d) && step_open(&d))
                    while (step_more(&d))
                        if (step_ref(s, &d, &below) && below != STEP_NONE) {
                            if (s->items[below].type == S_STYLED_ITEM) {
                                StepCursor e;
                                if (!step_value(s, below, 2, &e) || !step_ref(s, &e, &below) || below == STEP_NONE)
                                    continue;
                            }
                            s->flags[below] |= STEP_HIDDEN;
                        }
            } else {
                s->flags[item] |= STEP_HIDDEN;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Solids

typedef struct Extent {
    V3 lo, hi;
    bool any;
} Extent;

static void grow(Extent *e, V3 p)
{
    if (!e->any)
        e->lo = e->hi = p;
    e->any = true;
    e->lo = v3(RT_MIN(e->lo.x, p.x), RT_MIN(e->lo.y, p.y), RT_MIN(e->lo.z, p.z));
    e->hi = v3(RT_MAX(e->hi.x, p.x), RT_MAX(e->hi.y, p.y), RT_MAX(e->hi.z, p.z));
}

// How big a solid is, from its vertices and the edges that close on themselves: what's under an item, each once
static void extent(Step *s, uint32_t item, uint32_t stamp, Extent *e, int depth)
{
    if (item == STEP_NONE || depth > 12 || s->stamp[item] == stamp)
        return;
    s->stamp[item] = stamp;
    const StepItem *i = &s->items[item];
    StepCursor c;
    V3 p;
    if (i->type == S_POINT || i->type == S_VERTEX) {
        if (step_point(s, item, &p))
            grow(e, p);
        return;
    }
    if (i->type == S_EDGE_CURVE) {
        uint32_t v[2], curve;
        if (!step_value(s, item, 1, &c) || !step_ref(s, &c, &v[0]) || !step_ref(s, &c, &v[1]))
            return;
        extent(s, v[0], stamp, e, depth + 1);
        extent(s, v[1], stamp, e, depth + 1);
        StepCurve k;
        if (v[0] == v[1] && step_ref(s, &c, &curve) && step_curve(s, curve, &k, 0)) {
            for (int j = 0; j < 8 && !k.endless; j++)
                grow(e, step_curve_point(&k, k.from + (k.to - k.from) * j / 8, NULL));
            step_curve_free(&k);
        }
        return;
    }
    bool face = i->type == S_FACE, solid = i->type >= S_SOLID && i->type <= S_VERTEX_LOOP && i->type != S_CURVE_SET;
    if (!solid && !step_is(i, "FACE_BOUND") && !step_is(i, "FACE_OUTER_BOUND") && !step_is(i, "ORIENTED_EDGE"))
        return;
    if (!step_values(s, item, NULL, &c))
        return;
    uint32_t below, surface;
    int lists = 0;
    while (next_ref(s, &c, &lists, &below))
        extent(s, below, stamp, e, depth + 1);
    if (!face || !step_value(s, item, 2, &c) || !step_ref(s, &c, &surface) || surface == STEP_NONE)
        return;
    // A whole sphere or the like may have no edges at all
    int type = s->items[surface].type;
    if (type != S_SPHERE && type != S_TORUS && (type < S_SPLINE_SURFACE || type > S_BEZIER_SURFACE))
        return;
    StepCursor bounds;
    uint32_t bound, loop;
    if (step_value(s, item, 1, &bounds) && step_open(&bounds))
        while (step_more(&bounds))
            if (step_ref(s, &bounds, &bound) && step_value(s, bound, 1, &c) && step_ref(s, &c, &loop) && loop != STEP_NONE
                && s->items[loop].type != S_VERTEX_LOOP)
                return;
    StepSurface f;
    if (!step_surface(s, surface, &f, 0))
        return;
    if (f.kind == F_SPLINE) {
        for (int k = 0; k < f.gu * f.gv; k++)
            grow(e, f.grid[k]);
    } else {
        double r = f.r + f.big;
        grow(e, v3_add(f.at.o, v3(r, r, r)));
        grow(e, v3_add(f.at.o, v3(-r, -r, -r)));
    }
    step_surface_free(&f);
}

// Goes through every face's edges: which way they're gone along, and which are a free-form face's
static void mark_edges(Step *s)
{
    for (size_t i = 0; i < s->nitems; i++) {
        StepCursor c, d, e;
        uint32_t surface, bound, loop, edge;
        int64_t degree[2];
        if (s->items[i].type != S_FACE || !step_value(s, (uint32_t)i, 2, &c) || !step_ref(s, &c, &surface) || surface == STEP_NONE)
            continue;
        bool fine = s->items[surface].type >= S_SPLINE_SURFACE && s->items[surface].type <= S_BEZIER_SURFACE
                 && (s->items[surface].name_len ? step_value(s, surface, 1, &d) : step_values(s, surface, "B_SPLINE_SURFACE", &d))
                 && step_int(&d, &degree[0]) && step_int(&d, &degree[1])
                 && degree[0] > 1 && degree[1] > 1; // (else it's straight one way, and its straight edges go that way)
        if (!step_value(s, (uint32_t)i, 1, &c) || !step_open(&c))
            continue;
        while (step_more(&c)) {
            if (!step_ref(s, &c, &bound) || !step_value(s, bound, 1, &d) || !step_ref(s, &d, &loop) || loop == STEP_NONE
                || s->items[loop].type != S_EDGE_LOOP)
                continue;
            bool along = step_yes(&d, true);
            if (!step_value(s, loop, 1, &d) || !step_open(&d))
                continue;
            while (step_more(&d)) {
                if (!step_ref(s, &d, &edge) || !step_value(s, edge, 3, &e) || !step_ref(s, &e, &edge) || edge == STEP_NONE)
                    continue;
                bool forward = step_yes(&e, true) == along;
                s->uses[edge] = (int8_t)RT_CLAMP(s->uses[edge] + (forward ? 1 : -1), -100, 100);
                if (fine)
                    s->flags[edge] |= STEP_FINE;
            }
        }
    }
}

static bool shell(Step *s, StepMesh *mesh, uint32_t item, bool turned, uint32_t rgba, uint32_t solid)
{
    StepCursor c;
    for (int deep = 0; item != STEP_NONE && s->items[item].type == S_ORIENTED_SHELL && deep < 8; deep++) {
        if (!step_value(s, item, 2, &c) || !step_ref(s, &c, &item))
            return true;
        turned ^= !step_yes(&c, true);
    }
    if (item == STEP_NONE || s->items[item].type != S_SHELL || (s->flags[item] & STEP_HIDDEN))
        return true;
    if (s->color[item])
        rgba = s->color[item];
    if (!step_value(s, item, 1, &c) || !step_open(&c))
        return true;
    while (step_more(&c)) {
        uint32_t face;
        if (!step_ref(s, &c, &face) || face == STEP_NONE || (s->flags[face] & STEP_HIDDEN))
            continue;
        if (!step_face(s, mesh, face, turned, rgba, solid) || model_cancelled(s->m))
            return false;
        if (!(++s->faces_seen & 63))
            model_progress(s->m, s->nfaces / 3 + s->faces_seen, s->nfaces / 3 * 4 + 1);
    }
    return true;
}

// Lists of points as files with triangles have them: ((x,y,z),...)
static bool coordinates(Step *s, uint32_t item, V3 **p, size_t *n)
{
    StepCursor c;
    size_t cap = 0;
    *p = NULL, *n = 0;
    if (item == STEP_NONE || !step_is(&s->items[item], "COORDINATES_LIST") || !step_value(s, item, 2, &c) || !step_open(&c))
        return false;
    while (step_more(&c)) {
        double v[3] = { 0, 0, 0 };
        if (!step_open(&c))
            return false;
        for (int i = 0; i < 3 && step_more(&c); i++)
            step_real(&c, &v[i]);
        step_close(&c);
        if (!model_room((void **)p, &cap, *n + 1, sizeof(V3)))
            return step_no_memory(s);
        (*p)[(*n)++] = v3(v[0], v[1], v[2]);
    }
    return *n > 0;
}

typedef struct Tess {
    V3 *p, *normals;
    uint32_t *index, *corner; // which point a face's nth is; what it became in the mesh, + 1
    size_t np, nn, ni, nc;
    uint32_t rgba;
} Tess;

static uint32_t tess_corner(Step *s, StepMesh *mesh, Tess *t, int64_t i)
{
    if (i < 1 || (uint64_t)i > t->nc)
        return MODEL_NONE;
    if (t->corner[i - 1])
        return t->corner[i - 1] - 1;
    size_t at = t->ni ? ((size_t)i <= t->ni ? t->index[i - 1] : 0) : (size_t)i;
    if (at < 1 || at > t->np || !step_mesh_room(s, mesh, 1, 0, 0))
        return MODEL_NONE;
    StepCorner c = { t->p[at - 1], v3(0, 0, 0), t->rgba };
    if (t->nn == 1)
        c.n = t->normals[0];
    else if ((size_t)i <= t->nn)
        c.n = t->normals[i - 1];
    mesh->v[mesh->nv++] = c;
    t->corner[i - 1] = (uint32_t)mesh->nv;
    return (uint32_t)mesh->nv - 1;
}

static void tess_triangle(Step *s, StepMesh *mesh, uint32_t a, uint32_t b, uint32_t c)
{
    if (a == MODEL_NONE || b == MODEL_NONE || c == MODEL_NONE || a == b || b == c || a == c || !step_mesh_room(s, mesh, 0, 1, 0))
        return;
    uint32_t *t = mesh->t + mesh->nt++ * 3;
    t[0] = a, t[1] = b, t[2] = c;
}

// Faces already in triangles (AP242): lists of three, or strips and fans
static bool tessellated(Step *s, StepMesh *mesh, uint32_t item, uint32_t rgba)
{
    StepCursor c;
    uint32_t points;
    int type = s->items[item].type;
    bool face = type == S_TESS_FACE || type == S_TESS_FACE_STRIPS, strips = type == S_TESS_FACE_STRIPS || type == S_TESS_SET_STRIPS;
    Tess t = { 0 };
    t.rgba = s->color[item] ? s->color[item] : rgba;
    if (!step_value(s, item, 1, &c) || !step_ref(s, &c, &points))
        return true;
    s->faces++;
    if (!coordinates(s, points, &t.p, &t.np)) {
        rt_free(t.p);
        s->faces_bad++;
        return !s->m->failed;
    }
    size_t cap = 0;
    step_skip(&c);
    if (step_open(&c)) {
        while (step_more(&c) && step_open(&c)) {
            double v[3] = { 0, 0, 0 };
            for (int i = 0; i < 3 && step_more(&c); i++)
                step_real(&c, &v[i]);
            step_close(&c);
            if (!model_room((void **)&t.normals, &cap, t.nn + 1, sizeof(V3)))
                break;
            t.normals[t.nn++] = v3(v[0], v[1], v[2]);
        }
        step_close(&c);
    }
    if (face)
        step_skip(&c);
    cap = 0;
    if (step_open(&c)) {
        while (step_more(&c)) {
            int64_t i;
            if (!model_room((void **)&t.index, &cap, t.ni + 1, sizeof(uint32_t)))
                break;
            t.index[t.ni++] = step_int(&c, &i) && i > 0 && i < UINT32_MAX ? (uint32_t)i : 0;
        }
        step_close(&c);
    }
    t.nc = t.ni ? t.ni : t.np;
    t.corner = rt_alloc(t.nc * sizeof(uint32_t));
    size_t before = mesh->nt;
    for (int list = 0; t.corner && list < (strips ? 2 : 1); list++) { // (strips, then fans)
        if (!step_open(&c))
            break;
        while (step_more(&c) && step_open(&c)) {
            uint32_t v[3] = { MODEL_NONE, MODEL_NONE, MODEL_NONE };
            int64_t i;
            for (size_t n = 0; step_more(&c); n++) {
                uint32_t k = step_int(&c, &i) ? tess_corner(s, mesh, &t, i) : MODEL_NONE;
                if (n < 3)
                    v[n] = k;
                if (n == 2) {
                    tess_triangle(s, mesh, v[0], v[1], v[2]);
                } else if (n > 2 && strips) {
                    if (list) {
                        v[1] = v[2], v[2] = k;
                        tess_triangle(s, mesh, v[0], v[1], v[2]);
                    } else {
                        v[0] = v[1], v[1] = v[2], v[2] = k;
                        if (n & 1) // (every other one is the other way round)
                            tess_triangle(s, mesh, v[1], v[0], v[2]);
                        else
                            tess_triangle(s, mesh, v[0], v[1], v[2]);
                    }
                }
            }
            step_close(&c);
        }
        step_close(&c);
    }
    if (mesh->nt > before)
        s->faces_done++;
    else
        s->faces_bad++;
    if (!t.corner)
        step_no_memory(s);
    rt_free(t.p);
    rt_free(t.normals);
    rt_free(t.index);
    rt_free(t.corner);
    return !s->m->failed;
}

static void curve_lines(Step *s, StepMesh *mesh, uint32_t item)
{
    size_t from = s->npoints;
    if (step_curve_whole(s, item) && step_mesh_room(s, mesh, 0, 0, s->npoints - from))
        for (size_t i = from; i + 1 < s->npoints; i++) {
            mesh->lines[mesh->nlines * 2] = s->points[i];
            mesh->lines[mesh->nlines++ * 2 + 1] = s->points[i + 1];
        }
    s->npoints = from;
}

static bool fill_mesh(Step *s, StepMesh *mesh, uint32_t item, uint32_t index)
{
    StepCursor c;
    uint32_t below;
    int type = s->items[item].type;
    Extent e = { 0 };
    extent(s, item, index + 1, &e, 0);
    s->size = e.any ? v3_dist(e.lo, e.hi) : 0;
    if (!(s->size > 1e-9) || !(s->size < 1e15))
        s->size = s->size > 1 ? 1e15 : 1e-9;
    s->chord = s->size * CHORD;
    s->same = s->size * 1e-6;
    switch (type) {
    case S_SOLID:
    case S_SOLID_VOIDS:
        if (!step_value(s, item, 1, &c))
            return true;
        if (step_ref(s, &c, &below) && !shell(s, mesh, below, false, 0, index))
            return false;
        if (type == S_SOLID_VOIDS && step_open(&c))
            while (step_more(&c))
                if (step_ref(s, &c, &below) && !shell(s, mesh, below, false, 0, index))
                    return false;
        return true;
    case S_SHELL_MODEL:
    case S_FACE_MODEL:
        if (step_value(s, item, 1, &c) && step_open(&c))
            while (step_more(&c))
                if (step_ref(s, &c, &below) && !shell(s, mesh, below, false, 0, index))
                    return false;
        return true;
    case S_SHELL:
    case S_ORIENTED_SHELL:
        return shell(s, mesh, item, false, 0, index);
    case S_FACE:
        return step_face(s, mesh, item, false, 0, index);
    case S_CURVE_SET:
        s->size = 0;
        for (int round = 0; round < 2; round++) { // once for how big they are, once for good
            size_t from = mesh->nlines;
            if (!round)
                s->chord = s->same = 1e30;
            if (step_value(s, item, 1, &c) && step_open(&c))
                while (step_more(&c) && !s->m->failed)
                    if (step_ref(s, &c, &below) && below != STEP_NONE && s->items[below].type >= S_LINE && s->items[below].type <= S_OFFSET_CURVE)
                        curve_lines(s, mesh, below);
            Extent g = { 0 };
            for (size_t i = from * 2; i < mesh->nlines * 2; i++)
                grow(&g, mesh->lines[i]);
            if (!round) {
                s->size = g.any ? v3_dist(g.lo, g.hi) : 1;
                s->chord = s->size * CHORD, s->same = s->size * 1e-6;
                mesh->nlines = from;
            }
        }
        return !s->m->failed;
    case S_TESS_SOLID:
        if (step_value(s, item, 1, &c) && step_open(&c))
            while (step_more(&c))
                if (step_ref(s, &c, &below) && below != STEP_NONE && s->items[below].type >= S_TESS_FACE
                    && s->items[below].type <= S_TESS_SET_STRIPS && !tessellated(s, mesh, below, 0))
                    return false;
        return true;
    default:
        return tessellated(s, mesh, item, 0);
    }
}

// The item's mesh, made the first time it's wanted; NULL: it failed
static StepMesh *mesh_of(Step *s, uint32_t item)
{
    if (!s->made[item]) {
        StepMesh mesh = { 0 };
        if (!model_room((void **)&s->meshes, &s->cmeshes, s->nmeshes + 1, sizeof(mesh))) {
            step_no_memory(s);
            return NULL;
        }
        bool ok = fill_mesh(s, &mesh, item, (uint32_t)s->nmeshes);
        s->meshes[s->nmeshes++] = mesh;
        s->made[item] = (uint32_t)s->nmeshes;
        s->npoints = s->nedges = 0;
        if (!ok)
            return NULL;
    }
    return &s->meshes[s->made[item] - 1];
}

// ---------------------------------------------------------------------------
// Putting it together

typedef struct Rep { // a representation; those joined without being placed are one set
    uint32_t item, up, next; // next: in its set
    uint32_t last;           // (a set's first one's: its last)
    uint32_t placed;         // a set's: the first placed in it, + 1
    Units units;
    bool child;              // a set's: placed in another
    bool exact;              // a set's: it has solids or shells, so their triangles aren't needed too
} Rep;

typedef struct Placed {
    uint32_t child, next; // next: + 1
    Xform at;
} Placed;

typedef struct Build {
    Step *s;
    Rep *reps;
    Placed *placed;
    size_t nreps, creps, nplaced, cplaced, drawn;
    double unit; // the model's, in metres
    bool tess;   // triangles are wanted whatever else there is
} Build;

static uint32_t set_of(Build *b, uint32_t r)
{
    while (b->reps[r].up != r)
        r = b->reps[r].up = b->reps[b->reps[r].up].up;
    return r;
}

static uint32_t rep_of(const Build *b, uint32_t item) // STEP_NONE: it isn't one
{
    const Step *s = b->s;
    return item != STEP_NONE && s->items[item].type == S_REPRESENTATION && s->made[item] ? s->made[item] - 1 : STEP_NONE;
}

static Xform scaled(double by)
{
    Xform m = { { by, 0, 0 }, { 0, by, 0 }, { 0, 0, by }, { 0, 0, 0 } };
    return m;
}

// CARTESIAN_TRANSFORMATION_OPERATOR_3D: name, (description), axes 1 and 2, origin, scale, axis 3
static bool operator_of(const Step *s, uint32_t item, Xform *m)
{
    StepCursor c;
    uint32_t at[4] = { STEP_NONE, STEP_NONE, STEP_NONE, STEP_NONE };
    double by = 1;
    V3 d[3];
    bool have[3];
    if (item == STEP_NONE || s->items[item].name_len < 23 || !text_is(s->items[item].name, 23, "CARTESIAN_TRANSFORMATIO")
        || !step_values(s, item, NULL, &c))
        return false;
    step_skip(&c);
    StepCursor look = c;
    blank(&look);
    while (step_more(&look) && *look.p == '\'') { // (names again)
        step_skip(&c);
        look = c;
    }
    step_ref(s, &c, &at[0]), step_ref(s, &c, &at[1]), step_ref(s, &c, &at[2]);
    if (!step_real(&c, &by) || !(by > 0))
        by = 1;
    step_ref(s, &c, &at[3]);
    if (!step_point(s, at[2], &m->o))
        return false;
    for (int i = 0; i < 3; i++) {
        StepCursor e;
        uint32_t dir = at[i == 2 ? 3 : i];
        double v[3] = { 0, 0, 0 };
        have[i] = dir != STEP_NONE && step_value(s, dir, 1, &e) && step_open(&e);
        for (int k = 0; have[i] && k < 3 && step_more(&e); k++)
            step_real(&e, &v[k]);
        d[i] = v3(v[0], v[1], v[2]);
        have[i] &= v3_len(d[i]) > 1e-12;
    }
    V3 x = v3_unit_or(have[0] ? d[0] : v3(1, 0, 0), v3(1, 0, 0)), z = v3_unit_or(have[2] ? d[2] : v3(0, 0, 1), v3(0, 0, 1));
    x = v3_unit_or(v3_mad(x, z, -v3_dot(x, z)), v3_any_normal(z));
    V3 y = v3_cross(z, x);
    if (have[1] && v3_dot(y, d[1]) < 0) // (a mirror)
        y = v3_scale(y, -1);
    m->x = v3_scale(x, by), m->y = v3_scale(y, by), m->z = v3_scale(z, by);
    return true;
}

// Where something is put: `from` in its own coordinates comes to lie on `to`
static bool moved(const Step *s, uint32_t from, uint32_t to, double by, Xform *m)
{
    Xform a, b;
    if (!step_placement(s, from, &a))
        return false;
    if (!operator_of(s, to, &b) && !step_placement(s, to, &b))
        return false;
    a.o = v3_scale(a.o, by);
    Xform back = xform_rigid_inverse(&a), size = scaled(by);
    back = xform_mul(&b, &back);
    *m = xform_mul(&back, &size);
    return true;
}

static bool add_placed(Build *b, uint32_t child, uint32_t parent, const Xform *at)
{
    if (!model_room((void **)&b->placed, &b->cplaced, b->nplaced + 1, sizeof(Placed)))
        return step_no_memory(b->s);
    uint32_t set = set_of(b, parent);
    Placed *p = &b->placed[b->nplaced++];
    p->child = child;
    p->at = *at;
    p->next = b->reps[set].placed;
    b->reps[set].placed = (uint32_t)b->nplaced;
    b->reps[set_of(b, child)].child = true;
    return true;
}

static bool is_exact(int type)
{
    return type >= S_SOLID && type <= S_FACE_MODEL;
}

static bool read_structure(Build *b)
{
    Step *s = b->s;
    StepCursor c;
    for (size_t i = 0; i < s->nitems; i++)
        if (s->items[i].type == S_REPRESENTATION && s->items[i].name_len) {
            if (!model_room((void **)&b->reps, &b->creps, b->nreps + 1, sizeof(Rep)))
                return step_no_memory(s);
            Rep *r = &b->reps[b->nreps];
            r->item = (uint32_t)i;
            r->up = r->last = (uint32_t)b->nreps;
            r->next = STEP_NONE;
            r->units = units_of(s, (uint32_t)i);
            s->made[i] = (uint32_t)++b->nreps;
        }
    // Those that are one and the same shape
    for (size_t i = 0; i < s->nitems; i++) {
        uint32_t a, o;
        if (s->items[i].type != S_REP_RELATION
            || !(s->items[i].name_len ? step_values(s, (uint32_t)i, NULL, &c) : step_values(s, (uint32_t)i, "REPRESENTATION_RELATIONSHIP", &c)))
            continue;
        step_skip(&c), step_skip(&c);
        if (!step_ref(s, &c, &a) || !step_ref(s, &c, &o))
            continue;
        a = rep_of(b, a), o = rep_of(b, o);
        if (a == STEP_NONE || o == STEP_NONE)
            continue;
        a = set_of(b, a), o = set_of(b, o);
        if (a != o) {
            b->reps[o].up = a;
            b->reps[b->reps[a].last].next = o;
            b->reps[a].last = b->reps[o].last;
        }
    }
    for (size_t i = 0; i < b->nreps; i++) {
        uint32_t item;
        Rep *set = &b->reps[set_of(b, (uint32_t)i)];
        if (step_value(s, b->reps[i].item, 1, &c) && step_open(&c))
            while (!set->exact && step_more(&c))
                if (step_ref(s, &c, &item) && item != STEP_NONE)
                    set->exact = is_exact(s->items[item].type);
    }
    // A product's shape, to tell which of two is the part and which the assembly
    for (size_t i = 0; i < s->nitems; i++) {
        uint32_t shape, rep, product;
        if (s->items[i].type == S_SDR && step_values(s, (uint32_t)i, NULL, &c) && step_ref(s, &c, &shape) && step_ref(s, &c, &rep)
            && rep_of(b, rep) != STEP_NONE && step_value(s, shape, 2, &c) && step_ref(s, &c, &product) && product != STEP_NONE
            && s->items[product].type == S_OTHER)
            s->made[product] = rep_of(b, rep) + 1;
    }
    for (size_t i = 0; i < s->nitems; i++) {
        uint32_t relation, shape, use, parent, rep;
        if (s->items[i].type != S_CDSR || !step_values(s, (uint32_t)i, NULL, &c) || !step_ref(s, &c, &relation)
            || !step_ref(s, &c, &shape) || relation == STEP_NONE || s->items[relation].type != S_REP_RELATION_PLACED
            || !step_value(s, shape, 2, &c) || !step_ref(s, &c, &use) || use == STEP_NONE || s->items[use].type != S_NAUO
            || !step_value(s, use, 3, &c) || !step_ref(s, &c, &parent) || parent == STEP_NONE || s->items[parent].type != S_OTHER
            || !s->made[parent] || !step_values(s, relation, "REPRESENTATION_RELATIONSHIP", &c))
            continue;
        step_skip(&c), step_skip(&c);
        if (step_ref(s, &c, &rep) && rep_of(b, rep) != STEP_NONE && set_of(b, rep_of(b, rep)) == set_of(b, s->made[parent] - 1))
            s->flags[relation] |= STEP_TURNED;
    }
    for (size_t i = 0; i < s->nitems; i++) {
        uint32_t child, parent, how, from, to;
        if (s->items[i].type != S_REP_RELATION_PLACED || !step_values(s, (uint32_t)i, "REPRESENTATION_RELATIONSHIP", &c))
            continue;
        step_skip(&c), step_skip(&c);
        if (!step_ref(s, &c, &child) || !step_ref(s, &c, &parent)
            || !step_values(s, (uint32_t)i, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION", &c) || !step_ref(s, &c, &how))
            continue;
        Xform at;
        bool direct = operator_of(s, how, &at); // (else by a place in each)
        from = to = STEP_NONE;
        if (!direct && (!step_value(s, how, 2, &c) || !step_ref(s, &c, &from) || !step_ref(s, &c, &to)))
            continue;
        if (s->flags[i] & STEP_TURNED) {
            uint32_t x = child;
            child = parent, parent = x;
            x = from, from = to, to = x;
        }
        child = rep_of(b, child), parent = rep_of(b, parent);
        if (child == STEP_NONE || parent == STEP_NONE || set_of(b, child) == set_of(b, parent))
            continue;
        double a = b->reps[child].units.length, o = b->reps[parent].units.length;
        if (!direct && !moved(s, from, to, a > 0 && o > 0 ? a / o : 1, &at))
            at = scaled(a > 0 && o > 0 ? a / o : 1);
        if (!add_placed(b, child, parent, &at))
            return false;
    }
    for (size_t i = 0; i < s->nitems; i++) { // what's shown through another's MAPPED_ITEM isn't by itself
        uint32_t map, rep;
        if (s->items[i].type == S_MAPPED_ITEM && step_value(s, (uint32_t)i, 1, &c) && step_ref(s, &c, &map)
            && step_value(s, map, 1, &c) && step_ref(s, &c, &rep) && rep_of(b, rep) != STEP_NONE)
            b->reps[set_of(b, rep_of(b, rep))].child = true;
    }
    return true;
}

static bool show_mesh(Step *s, const StepMesh *mesh, const Xform *at, uint32_t rgba)
{
    Model *m = s->m;
    bool mirrored = xform_det(at) < 0;
    if (mesh->nv) {
        if (m->nv + mesh->nv > UINT32_MAX - 1)
            return model_fail(m, "too many points in this model");
        uint32_t first = (uint32_t)m->nv;
        size_t lost = 0;
        for (size_t i = 0; i < mesh->nv && !m->failed; i++) {
            V3 n = xform_normal(at, mesh->v[i].n);
            if (mirrored) // (turned round for triangles as they are; these turn round too)
                n = v3_scale(n, -1);
            uint32_t v = model_vertex(m, xform_point(at, mesh->v[i].p), &n, mesh->v[i].rgba ? mesh->v[i].rgba : rgba, NULL);
            lost += v == MODEL_NONE;
            if (lost)
                break;
        }
        if (m->failed)
            return false;
        if (lost)
            return model_fail(m, "a part of this model is too far off");
        for (int clear = 0; clear < 2; clear++) {
            bool any = false;
            for (size_t i = 0; i < mesh->nt; i++) {
                const uint32_t *t = mesh->t + i * 3;
                uint32_t color = m->v[first + t[0]].rgba;
                if ((color && color >> 24 < 255) != (clear == 1))
                    continue;
                if (!any)
                    model_group(m, -1, clear == 1);
                any = true;
                model_triangle(m, first + t[0], first + t[mirrored ? 2 : 1], first + t[mirrored ? 1 : 2]);
            }
        }
    }
    for (size_t i = 0; i < mesh->nlines && !m->failed; i++)
        model_line(m, xform_point(at, mesh->lines[i * 2]), xform_point(at, mesh->lines[i * 2 + 1]), mesh->nt ? 0 : rgba);
    if (mesh->nt)
        m->edges = true;
    return !m->failed;
}

static bool show_set(Build *b, uint32_t set, const Xform *at, uint32_t rgba, int depth);

static bool show_item(Build *b, const Rep *set, uint32_t item, double angle, const Xform *at, uint32_t rgba, int depth)
{
    Step *s = b->s;
    StepCursor c;
    if (item == STEP_NONE || (s->flags[item] & STEP_HIDDEN))
        return true;
    int type = s->items[item].type;
    if (s->color[item])
        rgba = s->color[item];
    if (type == S_MAPPED_ITEM) {
        uint32_t map, to, from, rep;
        Xform m;
        if (!step_value(s, item, 1, &c) || !step_ref(s, &c, &map) || !step_ref(s, &c, &to) || map == STEP_NONE
            || !step_values(s, map, NULL, &c) || !step_ref(s, &c, &from) || !step_ref(s, &c, &rep) || rep_of(b, rep) == STEP_NONE)
            return true;
        uint32_t r = set_of(b, rep_of(b, rep));
        double o = b->reps[r].units.length, p = set->units.length;
        if (!moved(s, from, to, o > 0 && p > 0 ? o / p : 1, &m))
            return true;
        m = xform_mul(at, &m);
        return show_set(b, r, &m, rgba, depth + 1);
    }
    bool tess = type >= S_TESS_SOLID && type <= S_TESS_SET_STRIPS;
    if (!is_exact(type) && type != S_CURVE_SET && type != S_SHELL && type != S_ORIENTED_SHELL && type != S_FACE && !tess) {
        const StepItem *i = &s->items[item];
        for (size_t k = 0; k + 5 <= i->name_len; k++) // (solids by what they're made from: CSG_SOLID, EXTRUDED_AREA_SOLID)
            if (text_is(i->name + k, 5, "SOLID")) {
                uint32_t had = names_find(&s->left_out, i->name, i->name_len);
                names_set(&s->left_out, i->name, i->name_len, had == NAME_NONE ? 1 : had + 1);
                break;
            }
        return true;
    }
    if (tess && set->exact)
        return true;
    if (++b->drawn > MAX_PLACED)
        return model_fail(s->m, "too many parts (over %d)", MAX_PLACED);
    s->angle = angle;
    const StepMesh *mesh = mesh_of(s, item);
    return mesh && show_mesh(s, mesh, at, rgba);
}

static bool show_set(Build *b, uint32_t set, const Xform *at, uint32_t rgba, int depth)
{
    Step *s = b->s;
    if (depth > MAX_DEPTH)
        return true; // (an assembly in itself)
    if (model_cancelled(s->m))
        return false;
    if (++b->drawn > MAX_PLACED)
        return model_fail(s->m, "too many parts (over %d)", MAX_PLACED);
    for (uint32_t r = set; r != STEP_NONE; r = b->reps[r].next) {
        StepCursor c;
        uint32_t item, own = s->color[b->reps[r].item];
        if ((s->flags[b->reps[r].item] & STEP_HIDDEN) || !step_value(s, b->reps[r].item, 1, &c) || !step_open(&c))
            continue;
        double angle = b->reps[r].units.angle;
        while (step_more(&c))
            if (step_ref(s, &c, &item) && !show_item(b, &b->reps[set], item, angle > 0 ? angle : 1, at, own ? own : rgba, depth))
                return false;
    }
    for (uint32_t p = b->reps[set].placed; p; p = b->placed[p - 1].next) {
        Xform m = xform_mul(at, &b->placed[p - 1].at);
        if (!show_set(b, set_of(b, b->placed[p - 1].child), &m, rgba, depth + 1))
            return false;
    }
    return true;
}

static bool show_all(Build *b)
{
    Step *s = b->s;
    b->drawn = 0;
    bool any = false;
    for (int round = 0; round < 2 && !any; round++) // (if each is placed in another, all of them)
        for (size_t i = 0; i < b->nreps; i++) {
            if (b->reps[i].up != i || (b->reps[i].child && !round))
                continue;
            double unit = 0;
            for (uint32_t r = (uint32_t)i; r != STEP_NONE && !(unit > 0); r = b->reps[r].next)
                unit = b->reps[r].units.length;
            if (!(b->unit > 0))
                b->unit = unit;
            Xform at = scaled(unit > 0 ? unit / b->unit : 1);
            any = true;
            if (!show_set(b, (uint32_t)i, &at, 0, 0))
                return false;
        }
    if (s->m->nidx || s->m->nlines)
        return true;
    // No representation to go by: every solid there is
    Rep none = { 0 };
    Xform at = xform_identity();
    for (size_t i = 0; i < s->nitems && !b->nreps; i++)
        if (is_exact(s->items[i].type) && !show_item(b, &none, (uint32_t)i, 1, &at, 0, 0))
            return false;
    return true;
}

static void name_schema(Step *s)
{
    Model *m = s->m;
    rt_snprintf(m->format, sizeof(m->format), "STEP");
    StepCursor c = { s->text, s->end };
    for (const char *p = s->text; p + 11 < s->end && p < s->text + 65536; p++)
        if (*p == 'F' && !memcmp(p, "FILE_SCHEMA", 11)) {
            c.p = p + 11;
            break;
        }
    const char *w;
    size_t n;
    if (c.p == s->text || !step_open(&c) || !step_open(&c) || !step_name(&c, &w, &n))
        return;
    static const struct {
        const char *start, *name;
    } known[] = { { "CONFIG_CONTROL_DESIGN", "AP203" }, { "AUTOMOTIVE_DESIGN", "AP214" }, { "AP2", NULL } };
    for (size_t i = 0; i < ARRAY_COUNT(known); i++) {
        size_t k = rt_strlen(known[i].start);
        if (n >= k && text_is(w, k, known[i].start)) {
            if (known[i].name)
                rt_snprintf(m->format, sizeof(m->format), "STEP (%s)", known[i].name);
            else if (n >= 5)
                rt_snprintf(m->format, sizeof(m->format), "STEP (%.5s)", w);
            return;
        }
    }
}

static void note_left_out(Step *s)
{
    Model *m = s->m;
    size_t bad = s->faces - RT_MIN(s->faces_done, s->faces);
    if (!bad && !s->left_out.count)
        return;
    if (bad)
        rt_snprintf(m->note, sizeof(m->note), "%zu of %zu faces not shown", bad, s->faces);
    bool first = true;
    for (size_t i = 0; i < s->left_out.slots; i++) {
        const NameEntry *e = &s->left_out.e[i];
        size_t len = rt_strlen(m->note);
        if (!e->s || len + e->n + 16 > sizeof(m->note))
            continue;
        rt_snprintf(m->note + len, sizeof(m->note) - len, "%s%.*s", !first ? ", " : bad ? " (" : "not shown: ", (int)e->n, e->s);
        first = false;
    }
    size_t len = rt_strlen(m->note);
    if (bad && !first && len + 2 < sizeof(m->note))
        rt_snprintf(m->note + len, sizeof(m->note) - len, ")");
}

bool step_load(Model *m, const uint8_t *d, size_t size)
{
    Step s = { 0 };
    Build b = { 0 };
    size_t start = size >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF ? 3 : 0;
    while (start < size && d[start] <= ' ')
        start++;
    if (size - start < 12 || memcmp(d + start, "ISO-10303-21", 12))
        return model_fail(m, "not a STEP file (they begin with ISO-10303-21)");
    s.m = m;
    s.text = (const char *)d + start;
    s.end = (const char *)d + size;
    s.angle = 1;
    b.s = &s;
    name_schema(&s);
    bool ok = read_items(&s);
    if (ok) {
        read_colors(&s);
        read_hidden(&s);
        mark_edges(&s);
        for (size_t i = 0; i < s.nitems; i++)
            s.nfaces += s.items[i].type == S_FACE || s.items[i].type == S_PLAIN_FACE;
        ok = read_structure(&b) && show_all(&b);
        if (ok && !m->nidx && !m->nlines) { // nothing to be seen but what's said to be hidden: that then
            for (size_t i = 0; i < s.nitems; i++)
                s.flags[i] &= (uint8_t)~STEP_HIDDEN;
            ok = show_all(&b);
        }
        if (ok && !m->nidx && !m->nlines && s.left_out.count) {
            note_left_out(&s);
            ok = model_fail(m, "%s", m->note);
        } else if (ok && !m->nidx && !m->nlines) {
            ok = model_fail(m, "there are no solids or surfaces in this STEP file");
        }
        name_unit(m, b.unit);
        note_left_out(&s);
    }
    step_face_free(&s);
    for (size_t i = 0; i < s.nmeshes; i++) {
        rt_free(s.meshes[i].v);
        rt_free(s.meshes[i].t);
        rt_free(s.meshes[i].lines);
    }
    void *all[] = { s.items, s.table, s.made, s.color, s.stamp, s.flags, s.uses, s.edges, s.points, s.meshes, b.reps, b.placed };
    for (size_t i = 0; i < ARRAY_COUNT(all); i++)
        rt_free(all[i]);
    names_free(&s.left_out);
    return ok;
}
