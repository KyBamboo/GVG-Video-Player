// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgstyle.c - what Direct2D passes over in an SVG, put the way it takes it. See svg.h.
// Its style sheets (its <style> elements, CSS): what they say goes into the style attribute of each element it's for.
// Selectors of one part are followed: an element's name or *, .class and #id, together or alone, in lists; what's told
// apart by its place among others (a b, a > b), its state or its attributes isn't, nor are @ rules but those of fonts.
// Its links as SVG 2 writes them, href alone: Direct2D knows SVG 1.1's xlink:href only, so they become that.
// Elements it knows nothing of, and draws nothing in: a <symbol> becomes an <svg> in <defs>, which a <use> shows just the
// same; an <a> becomes a <g>; so does a <switch>, with all in it but what it's to show in <defs>.
// Its text: a <text> and what's in it become <g>s too, with the letters' outlines in them (svgtext.c), from the fonts
// packed in its style sheets (svgface.c) if it has any; such sheets, which can be long, aren't there for Direct2D.
#include "svg.h"
#include "svgface.h"
#include "svgtext.h"

#define MAX_RULES 4096
#define MAX_PARTS 4
#define MAX_DEPTH 1024 // (Direct2D takes about 250)

typedef struct Rule {
    const char *type; // the element's name; type_len 0: any
    size_t type_len;
    struct {
        const char *s;
        size_t n;
        bool id; // else a class
    } part[MAX_PARTS];
    int parts;
    uint32_t weight; // the more particular wins, then the later
    const char *decl;
    size_t decl_len;
} Rule;

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

static bool name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'
           || (c & 0x80);
}

static bool same(const char *a, size_t an, const char *b, size_t bn)
{
    return an == bn && !memcmp(a, b, an);
}

static bool has(const char *s, size_t n, const char *what)
{
    size_t k = rt_strlen(what);
    for (size_t i = 0; i + k <= n; i++)
        if (!memcmp(s + i, what, k))
            return true;
    return false;
}

static void trim(const char **s, size_t *n)
{
    while (*n && space(**s))
        ++*s, --*n;
    while (*n && space((*s)[*n - 1]))
        --*n;
}

// The text of every <style>, without its comments (CSS's, and the marks of XML's and of CDATA)
static bool gather(const char *text, size_t size, SvgBuf *css)
{
    Xml x;
    xml_start(&x, text, size);
    while (xml_next(&x)) {
        if (!xml_is(&x, "style") || !x.opens || x.closes)
            continue;
        const char *p = x.p;
        while (p < x.end) {
            size_t left = (size_t)(x.end - p);
            if (left >= 7 && !memcmp(p, "</style", 7))
                break;
            if (left >= 9 && !memcmp(p, "<![CDATA[", 9)) {
                p += 9;
            } else if (left >= 4 && !memcmp(p, "<!--", 4)) {
                p += 4;
            } else if (left >= 3 && (!memcmp(p, "]]>", 3) || !memcmp(p, "-->", 3))) {
                p += 3;
            } else if (left >= 2 && p[0] == '/' && p[1] == '*') {
                for (p += 2; p < x.end && !(p[0] == '*' && p + 1 < x.end && p[1] == '/'); p++)
                    ;
                p = RT_MIN(p + 2, x.end);
                svgbuf_put(css, " ", 1);
            } else {
                const char *q = p + 1; // (as much as has nothing of that in it)
                while (q < x.end && *q != '<' && *q != ']' && *q != '-' && *q != '/')
                    q++;
                svgbuf_put(css, p, (size_t)(q - p));
                p = q;
            }
        }
        x.p = p;
        svgbuf_put(css, "\n", 1);
    }
    return css->n && !css->failed;
}

static bool selector(const char *s, size_t n, Rule *r)
{
    trim(&s, &n);
    memset(r, 0, sizeof(*r));
    size_t i = 0;
    if (i < n && s[i] == '*') {
        i++;
    } else {
        r->type = s;
        while (i < n && name_char(s[i]))
            i++;
        r->type_len = i;
        r->weight = i ? 1 : 0;
    }
    while (i < n) {
        bool id = s[i] == '#';
        if ((!id && s[i] != '.') || r->parts == MAX_PARTS)
            return false;
        size_t from = ++i;
        while (i < n && name_char(s[i]))
            i++;
        if (i == from)
            return false;
        r->part[r->parts].s = s + from, r->part[r->parts].n = i - from, r->part[r->parts].id = id;
        r->parts++;
        r->weight += id ? 10000 : 100;
    }
    return n > 0;
}

static int parse(const char *s, size_t n, Rule *rules)
{
    int count = 0;
    size_t i = 0;
    while (i < n && count < MAX_RULES) {
        size_t from = i;
        while (i < n && s[i] != '{' && !(s[i] == ';' && s[from] == '@'))
            i++;
        if (i < n && s[i] == '{') {
            size_t open = i;
            int deep = 0;
            for (; i < n; i++) {
                deep += s[i] == '{' ? 1 : s[i] == '}' ? -1 : 0;
                if (!deep)
                    break;
            }
            for (size_t a = from; s[from] != '@' && a < open;) { // each of its selectors
                size_t b = a;
                while (b < open && s[b] != ',')
                    b++;
                Rule r;
                if (count < MAX_RULES && selector(s + a, b - a, &r)) {
                    r.decl = s + open + 1, r.decl_len = i - open - 1;
                    int k = count++;
                    for (; k && rules[k - 1].weight > r.weight; k--)
                        rules[k] = rules[k - 1];
                    rules[k] = r;
                }
                a = b + 1;
            }
        }
        i++;
        while (i < n && space(s[i]))
            i++;
    }
    return count;
}

bool svg_decl_next(const char *s, size_t n, size_t *i, SvgDecl *d)
{
    while (*i < n) {
        size_t from = *i;
        int deep = 0;
        char quote = 0;
        for (; *i < n && (quote || deep > 0 || s[*i] != ';'); ++*i) {
            char c = s[*i];
            if (c == '&') { // (&quot; and the like: that ';' is its own)
                size_t k = *i + 1;
                while (k < n && k < *i + 10 && (s[k] == '#' || (name_char(s[k]) && s[k] != '-')))
                    k++;
                *i = k < n && s[k] == ';' ? k : *i;
            } else if (quote) {
                quote = c == quote ? 0 : quote;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else {
                deep += c == '(' ? 1 : c == ')' ? -1 : 0;
            }
        }
        size_t left = *i - from;
        ++*i;
        *d = (SvgDecl) { .name = s + from };
        while (d->name_n < left && d->name[d->name_n] != ':')
            d->name_n++;
        if (d->name_n == left)
            continue;
        d->v = d->name + d->name_n + 1;
        d->v_n = left - d->name_n - 1;
        for (size_t k = 0; k < d->v_n; k++)
            if (d->v[k] == '!')
                d->v_n = k, d->important = true;
        trim(&d->name, &d->name_n);
        trim(&d->v, &d->v_n);
        if (d->name_n && d->v_n)
            return true;
    }
    return false;
}

// decl's declarations, those marked !important or the others, as an attribute's value takes them. Left out: what Direct2D
// would choke on and take the whole property's default for (variables, which it doesn't know)
static void declarations(SvgBuf *to, const char *s, size_t n, bool important)
{
    SvgDecl d;
    for (size_t i = 0; svg_decl_next(s, n, &i, &d);) {
        bool url = d.v_n > 4 && !memcmp(d.v, "url(", 4); // (its quotes are ones Direct2D doesn't take)
        if (d.important != important || has(d.v, d.v_n, "&") || has(d.v, d.v_n, "<") || has(d.v, d.v_n, "var(")
            || has(d.name, d.name_n, "&") || has(d.name, d.name_n, "<") || has(d.name, d.name_n, "\"")
            || (!url && (has(d.v, d.v_n, "\"") || has(d.v, d.v_n, "'"))))
            continue;
        svgbuf_put(to, d.name, d.name_n);
        svgbuf_put(to, ":", 1);
        for (size_t k = 0; k < d.v_n; k++)
            if (d.v[k] != '"' && d.v[k] != '\'')
                svgbuf_put(to, d.v + k, 1);
        svgbuf_put(to, ";", 1);
    }
}

static bool matches(const Rule *r, const Xml *x, const char *classes, size_t classes_n, const char *id, size_t id_n)
{
    if (r->type_len && !same(r->type, r->type_len, x->name, x->name_len))
        return false;
    for (int k = 0; k < r->parts; k++) {
        if (r->part[k].id) {
            if (!same(r->part[k].s, r->part[k].n, id, id_n))
                return false;
            continue;
        }
        bool found = false;
        for (size_t i = 0; !found && i < classes_n;) {
            while (i < classes_n && space(classes[i]))
                i++;
            size_t from = i;
            while (i < classes_n && !space(classes[i]))
                i++;
            found = i > from && same(r->part[k].s, r->part[k].n, classes + from, i - from);
        }
        if (!found)
            return false;
    }
    return true;
}

typedef struct Rules {
    const Rule *rule; // the one that counts least first
    int count;
    bool sizes; // what's drawn may have to know how large all of a text is
} Rules;

// What x's text has to know, from its attributes, the rules for it and its own style (an SvgStyleOf)
static void style_of(const void *of, const Xml *x, const SvgStyle *parent, SvgStyle *s)
{
    const Rules *rules = of;
    const char *v[3];
    size_t n[3];
    static const char *const names[3] = { "class", "id", "style" };
    for (int k = 0; k < 3; k++)
        xml_attr(x, names[k], &v[k], &n[k]);
    SvgProps p = { 0 };
    svg_props_attributes(&p, x);
    for (int important = 0; important < 2; important++) {
        for (int k = 0; k < rules->count; k++)
            if (matches(&rules->rule[k], x, v[0], n[0], v[1], n[1]))
                svg_props_style(&p, rules->rule[k].decl, rules->rule[k].decl_len, important);
        if (n[2])
            svg_props_style(&p, v[2], n[2], important);
    }
    svg_style(s, parent, x, &p);
    s->paint |= rules->sizes;
}

// The drawing as it's rewritten: what there is of the new one, and how far into the old one that goes
typedef struct Rewrite {
    SvgBuf out;
    const char *done;
    bool changed;
} Rewrite;

static void upto(Rewrite *w, const char *p) // (the old one as it is, as far as p)
{
    if (p > w->done) {
        svgbuf_put(&w->out, w->done, (size_t)(p - w->done));
        w->done = p;
    }
}

static void add(Rewrite *w, const char *s)
{
    svgbuf_put(&w->out, s, rt_strlen(s));
    w->changed = true;
}

// x's name made another
static void rename_tag(Rewrite *w, const Xml *x, const char *name)
{
    upto(w, x->name);
    add(w, name);
    w->done = x->name + x->name_len;
}

// <defs> before x, or </defs> after it. Without x's prefix, which x itself may be the one to declare: the root has none
// either (svg_is), so it's SVG's
static void add_defs(Rewrite *w, const Xml *x, bool end)
{
    const char *p = x->name;
    while (*p != '<')
        p--;
    upto(w, end ? x->p : p);
    add(w, end ? "</defs>" : "<defs>");
}

// Whether a <switch> takes x: it isn't for another language or for programs with extensions, and it's no foreignObject,
// which nothing here draws
static bool switch_takes(const Xml *x, const char *language)
{
    const char *v;
    size_t n;
    if (xml_is(x, "foreignObject") || (xml_attr(x, "requiredExtensions", &v, &n) && n))
        return false;
    if (!xml_attr(x, "systemLanguage", &v, &n))
        return true;
    for (size_t i = 0; i < n; i++) { // a list: one that's the same as far as its first '-' will do
        while (i < n && (space(v[i]) || v[i] == ','))
            i++;
        size_t k = 0;
        for (; i < n && v[i] != ',' && v[i] != '-' && !space(v[i]); i++, k++)
            if ((v[i] | 0x20) != language[k])
                break;
        if (k && !language[k] && (i == n || v[i] == ',' || v[i] == '-' || space(v[i])))
            return true;
        while (i < n && v[i] != ',')
            i++;
    }
    return false;
}

// The user's, "en" of "en-US", in small letters
static void user_language(char out[16])
{
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = L"";
    LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name, ARRAY_COUNT(name), 0);
    int n = 0;
    for (; n < 15 && name[n] && name[n] != L'-'; n++)
        out[n] = (char)(name[n] | 0x20);
    out[n] = 0;
}

// The attributes of x, an element that opens: what the rules say into its style, and a link with its prefix
static void attributes(Rewrite *w, const Xml *x, const Rules *rules)
{
    const Rule *rule = rules->rule;
    int count = rules->count;
    enum { STYLE, LINK, OLD_LINK, CHANGES };
    struct {
        const char *from, *to, *with; // a stretch of the tag, with what goes in its place (from NULL: none)
    } change[CHANGES] = { { 0 } };
    const char *v[3] = { "", "", "" }; // class, id, style
    size_t n[3] = { 0 };
    bool declared = false; // (the prefix xlink, by the element itself: elsewhere it may be so or not)
    XmlAttr a = { 0 };
    while (xml_attr_next(x, &a)) {
        static const char *const names[3] = { "class", "id", "style" };
        const char *end = RT_MIN(a.v + a.n + 1, x->attrs_end);
        bool prefixed = a.name[-1] == ':';
        for (int k = 0; k < 3; k++)
            if (!prefixed && same(a.name, a.name_len, names[k], rt_strlen(names[k]))) {
                v[k] = a.v, n[k] = a.n;
                if (k == 2)
                    change[STYLE].from = a.name, change[STYLE].to = end, change[STYLE].with = "";
            }
        size_t before = (size_t)(a.name - x->attrs);
        if (same(a.name, a.name_len, "href", 4)) {
            if (!prefixed)
                change[LINK].from = a.name, change[LINK].to = a.name + 4;
            else if (before > 6 && !memcmp(a.name - 6, "xlink:", 6) && space(a.name[-7]))
                change[OLD_LINK].from = a.name - 6, change[OLD_LINK].to = end, change[OLD_LINK].with = "";
        } else if (same(a.name, a.name_len, "xlink", 5) && before > 6 && !memcmp(a.name - 6, "xmlns:", 6)) {
            declared = true;
        }
    }
    if (change[LINK].from && (xml_is(x, "use") || xml_is(x, "image") || xml_is(x, "linearGradient")
                              || xml_is(x, "radialGradient")))
        change[LINK].with = declared ? "xlink:href" : "xmlns:xlink=\"http://www.w3.org/1999/xlink\" xlink:href";
    else // (the plain one counts if it has both)
        change[LINK].from = change[OLD_LINK].from = NULL;
    bool symbol = xml_is(x, "symbol"), any = symbol; // (a symbol hidden itself is drawn all the same where it's used)
    for (int k = 0; !any && k < count; k++)
        any = matches(&rule[k], x, v[0], n[0], v[1], n[1]);
    if (any) {
        upto(w, x->attrs);
        add(w, " style=\"");
        for (int important = 0; important < 2; important++) {
            for (int k = 0; k < count; k++)
                if (matches(&rule[k], x, v[0], n[0], v[1], n[1]))
                    declarations(&w->out, rule[k].decl, rule[k].decl_len, important);
            for (size_t i = 0; !important && i < n[2]; i++) // its own style last (but for what's !important)
                if (v[2][i] == '"')
                    add(w, "&quot;");
                else
                    svgbuf_put(&w->out, v[2] + i, 1);
            if (!important && n[2])
                add(w, ";");
        }
        add(w, symbol ? "display:inline\" " : "\" ");
    } else {
        change[STYLE].from = NULL;
    }
    for (;;) { // the changes in the order they come
        int next = -1;
        for (int k = 0; k < CHANGES; k++)
            if (change[k].from && (next < 0 || change[k].from < change[next].from))
                next = k;
        if (next < 0)
            break;
        upto(w, change[next].from);
        add(w, change[next].with);
        w->done = change[next].to;
        change[next].from = NULL;
    }
}

// A <text> that's being rewritten
typedef struct Now {
    SvgText *text; // NULL: none is
    int tag, element; // the next ones
    const char *after; // just after the last tag
} Now;

static void add_part(Rewrite *w, const SvgText *t, SvgPart p)
{
    if (p.n)
        svgbuf_put(&w->out, t->out.d + p.from, p.n);
    w->changed = true;
}

// A <text> in a <clipPath>, which takes no <g>: one <path> with all its outlines, and none of what's in it
static void one_path(Rewrite *w, Xml *x, const SvgText *t, const Rules *rules)
{
    rename_tag(w, x, "path");
    attributes(w, x, rules);
    upto(w, x->attrs_end);
    add(w, " clip-rule=\"nonzero\" d=\"");
    add_part(w, t, (SvgPart) { .n = t->out.n });
    add(w, "\"/>");
    w->done = x->p = t->end;
}

uint8_t *svg_for_direct2d(const uint8_t *xml, size_t size, size_t *out_size)
{
    const char *text = (const char *)xml;
    SvgBuf css = { 0 };
    Rule *rule = has(text, size, "<style") ? rt_alloc(sizeof(Rule) * MAX_RULES) : NULL;
    Rules rules = { rule, rule && gather(text, size, &css) ? parse(css.d, css.n, rule) : 0 };
    bool has_text = has(text, size, "<text") || has(text, size, ":text"), packed = css.n && has(css.d, css.n, "@font-face");
    if (packed && has_text)
        svgface_gather(css.d, css.n);
    rules.sizes = has_text && (has(text, size, "mask") || has(text, size, "pattern") || has(text, size, "clipPathUnits"));
    SvgStyle *styles = has_text ? rt_alloc(sizeof(SvgStyle) * (MAX_DEPTH + 1)) : NULL; // of each element that's open
    enum { SWITCH = 1, TAKEN = 2, HIDDEN = 4, CLIP = 8, TEXT = 16 };
    uint8_t open[MAX_DEPTH]; // for each element that's open: whether it's a <switch>, one that has what it shows, what
    int element[MAX_DEPTH];  // another doesn't show, a <clipPath>, or of a <text>; and which one of that text's it is
    int depth = 0;
    Now now = { 0 };
    char language[16];
    user_language(language);
    Rewrite w = { .done = text };
    Xml x;
    xml_start(&x, text, size);
    while (!w.out.failed && depth < MAX_DEPTH && xml_next(&x)) {
        bool symbol = xml_is(&x, "symbol"), choice = xml_is(&x, "switch"), clip = xml_is(&x, "clipPath");
        bool hidden = false, letters = false; // (letters: it's an element of a <text>, whose letters show)
        uint8_t *in = depth ? &open[depth - 1] : NULL;
        if (now.text) { // its letters, in the place of the characters before this tag
            SvgPart p = now.text->between[now.tag++];
            if (!p.keep) {
                const char *tag = x.name;
                while (*tag != '<')
                    tag--;
                upto(&w, now.after);
                add_part(&w, now.text, p);
                w.done = tag;
            }
            now.after = x.p;
        }
        if (x.opens) {
            if (in && (*in & SWITCH) && !symbol && !xml_is(&x, "defs") && !xml_is(&x, "title") && !xml_is(&x, "desc")
                && !xml_is(&x, "metadata") && !xml_is(&x, "style")) {
                hidden = (*in & TAKEN) || !switch_takes(&x, language);
                if (!hidden)
                    *in |= TAKEN;
            }
            if (in && (*in & TEXT)) {
                int kind = svgtext_kind(&x);
                letters = kind == SVGTEXT_SHOWS;
                hidden = kind == SVGTEXT_ALIEN;
            }
            if (hidden || symbol) // (in <defs>, so that what's in it can still be used)
                add_defs(&w, &x, false);
            if (styles)
                style_of(&rules, &x, depth ? &styles[depth - 1] : NULL, &styles[depth]);
            if (styles && !now.text && !x.closes && xml_is(&x, "text") && w.out.n < SVGTEXT_MOST) {
                SvgText *t = svgtext_make(&x, &styles[depth], in && (*in & CLIP), style_of, &rules);
                if (t && in && (*in & CLIP)) {
                    one_path(&w, &x, t, &rules);
                    svgtext_free(t);
                    if (hidden)
                        add_defs(&w, &x, true);
                    continue;
                }
                now = (Now) { .text = t, .after = x.p };
                letters = t != NULL;
            }
            if (!x.closes) {
                open[depth] = (uint8_t)((choice ? SWITCH : 0) | (hidden ? HIDDEN : 0) | (clip ? CLIP : 0)
                                        | (letters ? TEXT : 0));
                element[depth++] = now.element;
            }
        } else if (depth) {
            uint8_t was = open[--depth];
            hidden = was & HIDDEN, letters = was & TEXT;
            if (letters)
                add_part(&w, now.text, svgtext_after(now.text, element[depth]));
        }
        if (symbol)
            rename_tag(&w, &x, "svg");
        else if (choice || letters || xml_is(&x, "a"))
            rename_tag(&w, &x, "g");
        if (x.opens)
            attributes(&w, &x, &rules);
        if (packed && !now.text && x.opens && !x.closes && xml_is(&x, "style")) { // (what it says is in css)
            const char *p = x.p;
            while (x.end - p >= 7 && memcmp(p, "</style", 7))
                p++;
            if (x.end - p >= 7) {
                upto(&w, x.p);
                w.done = x.p = p, w.changed = true;
            }
        }
        if (now.text && x.opens) {
            SvgPart p = letters && !x.closes ? svgtext_before(now.text, now.element) : (SvgPart) { 0 };
            if (p.n) {
                upto(&w, x.p);
                add_part(&w, now.text, p);
            }
            now.element++;
        }
        if (x.closes && (hidden || symbol))
            add_defs(&w, &x, true);
        if (now.text && x.p == now.text->end) {
            svgtext_free(now.text);
            now.text = NULL;
        }
    }
    svgtext_free(now.text);
    if (has_text)
        svgfont_end();
    svgface_end();
    upto(&w, text + size);
    rt_free(styles);
    rt_free(css.d);
    rt_free(rule);
    if (!w.changed || w.out.failed || depth == MAX_DEPTH) {
        rt_free(w.out.d);
        return NULL;
    }
    *out_size = w.out.n;
    return (uint8_t *)w.out.d;
}
