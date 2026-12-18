// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgfont.c - fonts, lines of text and outlines from DirectWrite. See svgfont.h.
//
// DirectWrite's interfaces are C++ ones, and the Windows SDK has no C declarations of them: the methods used here are
// called through their vtables, as in svg.c, at the places both MinGW's and Microsoft's declarations give them (of two
// with one name, the one declared later comes first in a vtable: IDWriteFontSet's GetMatchingFonts). It's loaded when
// there's text to draw, which is only ever in the process that draws an SVG.
//
// A font packed in the drawing becomes a collection of its own with one font in it, under a name nothing else has, which
// is what's asked for: so it's CSS's rules that choose it (svgface.c), not DirectWrite's, and it's as heavy and slanted as
// those have it. DirectWrite unpacks WOFF and WOFF2. With any of them in a text's list, each character goes to the first
// font of that list that has it: such fonts often have only what's written in them.
#include "svgfont.h"
#include "svgface.h"
#include "xml.h"
#include <unknwn.h>

enum {
    VT_FACTORY_COLLECTION = 3, VT_FACTORY_FORMAT = 15, VT_FACTORY_TYPOGRAPHY = 16, VT_FACTORY_LAYOUT = 18,
    VT_FACTORY_REGISTER = 13, VT_FACTORY_UNREGISTER = 14, VT_FACTORY2_COLOURS = 28, VT_FACTORY3_REFERENCE = 33,
    VT_FACTORY3_SET = 35, VT_FACTORY3_BUILDER = 36, VT_FACTORY3_FROM_SET = 37, VT_FACTORY5_LOADER = 44,
    VT_FACTORY5_UNPACK = 47, VT_FACTORY6_REFERENCE = 48, VT_FACTORY6_RESOURCE = 49,
    VT_LOADER_FILE = 4, VT_FILE_ANALYZE = 5, VT_STREAM_READ = 3, VT_STREAM_DONE = 4, VT_STREAM_SIZE = 5,
    VT_RESOURCE_AXES = 5, VT_RESOURCE_USUAL = 6, VT_RESOURCE_RANGES = 7, VT_RESOURCE_KIND = 8,
    VT_BUILDER_ADD = 3, VT_BUILDER_SET = 6,
    VT_COLLECTION_FAMILY = 4, VT_COLLECTION_FIND = 5, VT_COLLECTION_FONT = 6,
    VT_FAMILY_NAMES = 6, VT_FAMILY_MATCH = 7, VT_NAMES_STRING = 8,
    VT_FONT_FAMILY = 3, VT_FONT_WEIGHT = 4, VT_FONT_STRETCH = 5, VT_FONT_STYLE = 6, VT_FONT_METRICS = 11, VT_FONT_HAS = 12,
    VT_SET_COUNT = 3, VT_SET_REFERENCE = 4, VT_SET_MATCHING = 12, VT_REFERENCE_FACE = 3,
    VT_FACE_MADE_UP = 6, VT_FACE_METRICS = 8, VT_FACE_OUTLINE = 14, VT_FACE1_ADVANCES = 23, VT_FACE5_AXES = 53,
    VT_FACE5_VALUES = 54, VT_FACE5_RESOURCE = 56, VT_RESOURCE_FACE = 13, VT_TYPOGRAPHY_ADD = 3,
    VT_FORMAT_ALIGN = 3, VT_FORMAT_WRAP = 5, VT_FORMAT_DIRECTION = 6,
    VT_LAYOUT_FONTS = 30, VT_LAYOUT_FAMILY = 31, VT_LAYOUT_WEIGHT = 32, VT_LAYOUT_STYLE = 33, VT_LAYOUT_STRETCH = 34, VT_LAYOUT_SIZE = 35,
    VT_LAYOUT_TYPOGRAPHY = 40, VT_LAYOUT_DRAW = 58,
    VT_COLOURS_NEXT = 3, VT_COLOURS_RUN = 4,
};
#define MAX_FONT (256u << 20)
#define VT(obj, index, type) ((type)((*(void ***)(obj))[index]))
#define COM(...) HRESULT(STDMETHODCALLTYPE *)(IUnknown *, ##__VA_ARGS__)

static const GUID iid_dwrite = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
static const GUID iid_dwrite2 = { 0x0439fc60, 0xca44, 0x4994, { 0x8d, 0xee, 0x3a, 0x9a, 0xf7, 0xb7, 0x32, 0xec } };
static const GUID iid_dwrite3 = { 0x9a1b41c3, 0xd3bb, 0x466a, { 0x87, 0xfc, 0xfe, 0x67, 0x55, 0x6a, 0x3b, 0x65 } };
static const GUID iid_dwrite5 = { 0x958db99a, 0xbe2a, 0x4f09, { 0xaf, 0x7d, 0x65, 0x18, 0x98, 0x03, 0xd1, 0xd3 } };
static const GUID iid_dwrite6 = { 0xf3744d80, 0x21f7, 0x42eb, { 0xb3, 0x5d, 0x99, 0x5b, 0xc7, 0x2f, 0xc2, 0x23 } };
static const GUID iid_face5 = { 0x98eff3a5, 0xb667, 0x479a, { 0xb1, 0x45, 0xe2, 0xfa, 0x5b, 0x9f, 0xdc, 0x29 } };

typedef struct Offset {
    float advance, ascender;
} Offset;
typedef struct GlyphRun { // DWRITE_GLYPH_RUN
    IUnknown *face;
    float size;
    UINT32 count;
    const UINT16 *glyphs;
    const float *advances;
    const Offset *offsets;
    BOOL sideways;
    UINT32 bidi_level;
} GlyphRun;
typedef struct RunText { // DWRITE_GLYPH_RUN_DESCRIPTION
    const wchar_t *locale, *string;
    UINT32 length;
    const UINT16 *clusters;
    UINT32 position;
} RunText;
typedef struct ColourRun { // DWRITE_COLOR_GLYPH_RUN
    GlyphRun run;
    const RunText *text;
    float x, y;
    float rgba[4];
    UINT16 palette;
} ColourRun;
typedef struct Metrics { // DWRITE_FONT_METRICS
    UINT16 em, ascent, descent;
    INT16 gap;
    UINT16 cap_height, x_height, lines[4];
} Metrics;
typedef struct Range {
    UINT32 from, count;
} Range;

typedef struct Found { // what a list of families comes to
    SvgFont font; // (first) the one the line is laid out by, and that all of it's in if there's nothing below
    const char *asked;
    size_t asked_n;
    int weight, stretch, style;
    SvgFace **face; // packed ones, each with its characters; NULL: it's one that's installed
    int faces;
    struct Found *rest; // what the families after it come to; NULL: there are none
    struct Found *next;
} Found;

#define TAG(a, b, c, d) ((UINT32)(a) | (UINT32)(b) << 8 | (UINT32)(c) << 16 | (UINT32)(d) << 24)
#define MAX_AXES 64
typedef struct Axis { // DWRITE_FONT_AXIS_VALUE
    UINT32 tag;
    float v;
} Axis;
typedef struct AxisRange { // DWRITE_FONT_AXIS_RANGE
    UINT32 tag;
    float least, most;
} AxisRange;

typedef struct Cut { // a packed font as some text asks for it
    SvgFont font; // (its font NULL: it can't be had)
    int weight, stretch;
    bool slanted;
    float size; // of its letters, if it has shapes of their own for small and large ones; else 0
    struct Cut *next;
} Cut;
typedef struct Opened { // a packed font
    IUnknown *file;     // NULL: there's none, or
    wchar_t local[128]; // it's this one of those installed
    int weight; // as it says itself
    bool slanted;
    Axis usual[MAX_AXES]; // what can be told it, if it's a variable font
    AxisRange range[MAX_AXES];
    int axes;
    bool sized; // one of them is the size of the letters
    Cut *cut;
    struct Opened *next;
} Opened;

static struct {
    bool tried;
    IUnknown *factory, *factory2, *factory3, *factory5, *factory6, *loader, *collection, *set, *no_ligatures;
    wchar_t locale[LOCALE_NAME_MAX_LENGTH];
    Found *found;
    Opened *opened;
    IUnknown *made_up, *plain; // the last face that plain_face was asked for, and what it gave
    int cuts; // (what the next one's name comes from)
    int deep; // in a list of families
} dw;

static void let_go(IUnknown **p)
{
    if (*p)
        IUnknown_Release(*p);
    *p = NULL;
}

static bool start(void)
{
    if (dw.tried)
        return dw.collection != NULL;
    dw.tried = true;
    HMODULE m = LoadLibraryExW(L"dwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    typedef HRESULT(WINAPI * Create)(int, const GUID *, IUnknown **);
    Create create = m ? (Create)(void *)GetProcAddress(m, "DWriteCreateFactory") : NULL;
    if (!create || FAILED(create(0, &iid_dwrite, &dw.factory)))
        return false;
    if (FAILED(VT(dw.factory, VT_FACTORY_COLLECTION, COM(IUnknown **, BOOL))(dw.factory, &dw.collection, FALSE)))
        dw.collection = NULL;
    if (FAILED(IUnknown_QueryInterface(dw.factory, &iid_dwrite2, (void **)&dw.factory2)))
        dw.factory2 = NULL;
    if (FAILED(IUnknown_QueryInterface(dw.factory, &iid_dwrite3, (void **)&dw.factory3)))
        dw.factory3 = NULL;
    if (FAILED(IUnknown_QueryInterface(dw.factory, &iid_dwrite5, (void **)&dw.factory5)))
        dw.factory5 = NULL;
    if (FAILED(IUnknown_QueryInterface(dw.factory, &iid_dwrite6, (void **)&dw.factory6)))
        dw.factory6 = NULL;
    if (FAILED(VT(dw.factory, VT_FACTORY_TYPOGRAPHY, COM(IUnknown **))(dw.factory, &dw.no_ligatures)))
        dw.no_ligatures = NULL;
    // (with any told, kerning has to be as well)
    static const char tags[] = "kernligacligcalt";
    for (int k = 0; dw.no_ligatures && k < 4; k++) {
        struct Feature {
            UINT32 tag, on;
        } f = { 0, k == 0 };
        memcpy(&f.tag, tags + 4 * k, 4);
        VT(dw.no_ligatures, VT_TYPOGRAPHY_ADD, COM(struct Feature))(dw.no_ligatures, f);
    }
    if (!GetUserDefaultLocaleName(dw.locale, ARRAY_COUNT(dw.locale)))
        memcpy(dw.locale, L"en-US", sizeof(L"en-US"));
    return dw.collection != NULL;
}

void svgfont_end(void)
{
    let_go(&dw.made_up);
    let_go(&dw.plain);
    while (dw.found) {
        Found *f = dw.found;
        dw.found = f->next;
        let_go((IUnknown **)&f->font.font);
        let_go((IUnknown **)&f->font.fonts);
        rt_free(f->face);
        rt_free(f);
    }
    while (dw.opened) {
        Opened *o = dw.opened;
        dw.opened = o->next;
        while (o->cut) {
            Cut *c = o->cut;
            o->cut = c->next;
            let_go((IUnknown **)&c->font.font);
            let_go((IUnknown **)&c->font.fonts);
            rt_free(c);
        }
        let_go(&o->file);
        rt_free(o);
    }
    if (dw.loader)
        VT(dw.factory, VT_FACTORY_UNREGISTER, COM(IUnknown *))(dw.factory, dw.loader);
    let_go(&dw.loader);
    let_go(&dw.factory6);
    let_go(&dw.factory5);
    let_go(&dw.no_ligatures);
    let_go(&dw.set);
    let_go(&dw.collection);
    let_go(&dw.factory3);
    let_go(&dw.factory2);
    let_go(&dw.factory);
    dw.tried = false;
}

// Fonts

static bool by_name(const wchar_t *name, SvgFont *f)
{
    UINT32 index;
    BOOL there = FALSE;
    if (FAILED(VT(dw.collection, VT_COLLECTION_FIND, COM(const wchar_t *, UINT32 *, BOOL *))(dw.collection, name, &index,
                                                                                              &there)) || !there)
        return false;
    lstrcpynW(f->family, name, ARRAY_COUNT(f->family));
    return true;
}

// One by another of its names: a family as older programs list them ("Segoe UI Semibold" is a weight of "Segoe UI"), a
// font's own name ("Arial Bold") or its PostScript one ("Arial-BoldMT"), as drawing programs write them. families: the
// first of these too
static bool by_other_name(const wchar_t *name, bool families, SvgFont *f)
{
    struct Property {
        int id;
        const wchar_t *value, *locale;
    } p = { 0, name, NULL };
    static const int ids[3] = { 5, 6, 4 }; // DWRITE_FONT_PROPERTY_ID_WIN32_FAMILY_NAME, _POSTSCRIPT_NAME, _FULL_NAME
    if (!dw.factory3)
        return false;
    if (!dw.set && FAILED(VT(dw.factory3, VT_FACTORY3_SET, COM(IUnknown **))(dw.factory3, &dw.set))) {
        let_go(&dw.factory3);
        return false;
    }
    int best = -1, asked = f->weight;
    for (int k = families ? 0 : 1; best < 0 && k < 3; k++) {
        IUnknown *some = NULL;
        p.id = ids[k];
        if (FAILED(VT(dw.set, VT_SET_MATCHING, COM(const struct Property *, UINT32, IUnknown **))(dw.set, &p, 1, &some)))
            continue;
        UINT32 n = VT(some, VT_SET_COUNT, UINT32(STDMETHODCALLTYPE *)(IUnknown *))(some);
        for (UINT32 i = 0; i < n && i < 32; i++) {
            IUnknown *reference = NULL, *face = NULL, *font = NULL, *family = NULL, *names = NULL;
            if (SUCCEEDED(VT(some, VT_SET_REFERENCE, COM(UINT32, IUnknown **))(some, i, &reference))
                && SUCCEEDED(VT(reference, VT_REFERENCE_FACE, COM(IUnknown **))(reference, &face))
                && SUCCEEDED(VT(dw.collection, VT_COLLECTION_FONT, COM(IUnknown *, IUnknown **))(dw.collection, face, &font))
                && SUCCEEDED(VT(font, VT_FONT_FAMILY, COM(IUnknown **))(font, &family))
                && SUCCEEDED(VT(family, VT_FAMILY_NAMES, COM(IUnknown **))(family, &names))) {
                int weight = VT(font, VT_FONT_WEIGHT, int(STDMETHODCALLTYPE *)(IUnknown *))(font);
                int stretch = VT(font, VT_FONT_STRETCH, int(STDMETHODCALLTYPE *)(IUnknown *))(font);
                int style = VT(font, VT_FONT_STYLE, int(STDMETHODCALLTYPE *)(IUnknown *))(font);
                int off = (weight > asked ? weight - asked : asked - weight) + (f->style && !style ? 1000 : 0)
                        + (k == 0 && !f->style && style ? 1000 : 0);
                wchar_t called[ARRAY_COUNT(f->family)];
                if ((best < 0 || off < best)
                    && SUCCEEDED(VT(names, VT_NAMES_STRING, COM(UINT32, wchar_t *, UINT32))(names, 0, called,
                                                                                            ARRAY_COUNT(called)))) {
                    best = off;
                    memcpy(f->family, called, sizeof(called));
                    f->weight = asked >= 600 && weight < asked ? asked : weight;
                    f->stretch = stretch;
                    f->style = style ? style : f->style;
                }
            }
            let_go(&names);
            let_go(&family);
            let_go(&font);
            let_go(&face);
            let_go(&reference);
        }
        let_go(&some);
    }
    return best >= 0;
}

static bool same_name(const wchar_t *a, const char *b)
{
    for (;; a++, b++) {
        wchar_t c = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        if (c != (wchar_t)(uint8_t)*b)
            return false;
        if (!c)
            return true;
    }
}

static bool name_has(const wchar_t *a, const char *b)
{
    for (; *a; a++) {
        size_t i = 0;
        while (b[i] && (a[i] | 32) == b[i])
            i++;
        if (!b[i])
            return true;
    }
    return false;
}

// CSS's names for kinds of fonts, and others' names with the font here that has their widths or comes closest
static const wchar_t *stands_for(const wchar_t *name)
{
    static const struct {
        const char *name;
        const wchar_t *font;
    } list[] = {
        { "sans-serif", L"Arial" }, { "serif", L"Times New Roman" }, { "monospace", L"Consolas" },
        { "cursive", L"Comic Sans MS" }, { "fantasy", L"Impact" }, { "math", L"Cambria Math" },
        { "emoji", L"Segoe UI Emoji" }, { "system-ui", L"Segoe UI" }, { "ui-sans-serif", L"Segoe UI" },
        { "ui-serif", L"Times New Roman" }, { "ui-monospace", L"Consolas" }, { "ui-rounded", L"Segoe UI" },
        { "-apple-system", L"Segoe UI" }, { "blinkmacsystemfont", L"Segoe UI" }, { "sans", L"Arial" },
        { "helvetica", L"Arial" }, { "helvetica neue", L"Arial" }, { "liberation sans", L"Arial" },
        { "nimbus sans", L"Arial" }, { "nimbus sans l", L"Arial" }, { "arimo", L"Arial" }, { "freesans", L"Arial" },
        { "times", L"Times New Roman" }, { "liberation serif", L"Times New Roman" },
        { "nimbus roman", L"Times New Roman" }, { "nimbus roman no9 l", L"Times New Roman" },
        { "tinos", L"Times New Roman" }, { "freeserif", L"Times New Roman" }, { "courier", L"Courier New" },
        { "liberation mono", L"Courier New" }, { "nimbus mono l", L"Courier New" }, { "cousine", L"Courier New" },
        { "freemono", L"Courier New" }, { "dejavu sans", L"Verdana" }, { "bitstream vera sans", L"Verdana" },
        { "dejavu sans mono", L"Consolas" }, { "bitstream vera sans mono", L"Consolas" }, { "menlo", L"Consolas" },
        { "monaco", L"Consolas" }, { "carlito", L"Calibri" }, { "caladea", L"Cambria" },
    };
    for (size_t i = 0; i < ARRAY_COUNT(list); i++)
        if (same_name(name, list[i].name))
            return list[i].font;
    return NULL;
}

// The next name of a list, without its quotes; false at the end
static bool next_name(const char *s, size_t n, size_t *i, wchar_t out[128], bool *quoted)
{
    static const struct {
        const char *s;
        size_t n;
        char c;
    } written[] = { { "&quot;", 6, '"' }, { "&#34;", 5, '"' }, { "&apos;", 6, '\'' }, { "&#39;", 5, '\'' } };
    char name[384];
    while (*i < n) {
        size_t k = 0;
        char quote = 0;
        *quoted = false;
        for (; *i < n && (quote || s[*i] != ','); ++*i) {
            char c = s[*i];
            for (size_t w = 0; c == '&' && w < ARRAY_COUNT(written); w++)
                if (n - *i >= written[w].n && !memcmp(s + *i, written[w].s, written[w].n))
                    c = written[w].c, *i += written[w].n - 1;
            if (quote ? c == quote : c == '"' || c == '\'')
                quote = quote ? 0 : c, *quoted = true;
            else if (k + 1 < sizeof(name)
                     && !((c == ' ' || c == '\t' || c == '\r' || c == '\n') && (!k || name[k - 1] == ' ')))
                name[k++] = c == '\t' || c == '\r' || c == '\n' ? ' ' : c;
        }
        ++*i;
        while (k && name[k - 1] == ' ')
            k--;
        name[k] = 0;
        if (k && rt_utf8_to_wide(name, out, 128) > 0)
            return true;
    }
    return false;
}

static bool installed(const wchar_t *name, SvgFont *f)
{
    const wchar_t *other = stands_for(name);
    return by_name(name, f) || (other && by_name(other, f)) || by_other_name(name, true, f);
}

static void choose(const char *families, size_t n, SvgFont *f)
{
    wchar_t name[128];
    bool quoted;
    for (size_t i = 0; next_name(families, n, &i, name, &quoted);)
        if (installed(name, f))
            return;
    const wchar_t *kind = L"Times New Roman"; // (browsers' own choice; but its name may tell what it's like)
    for (size_t i = 0; next_name(families, n, &i, name, &quoted);) {
        if (name_has(name, "mono") || name_has(name, "code")) {
            kind = L"Consolas";
            break;
        }
        if (name_has(name, "sans") || name_has(name, "gothic") || name_has(name, "grotes")) {
            kind = L"Arial";
            break;
        }
    }
    if (!by_name(kind, f) && !by_name(L"Segoe UI", f))
        lstrcpynW(f->family, kind, ARRAY_COUNT(f->family));
}

static void measure(SvgFont *f)
{
    IUnknown *fonts = f->fonts ? f->fonts : dw.collection;
    Metrics m = { .em = 1000, .ascent = 900, .descent = 200 };
    UINT32 index;
    BOOL there = FALSE;
    IUnknown *family = NULL, *font = NULL;
    if (SUCCEEDED(VT(fonts, VT_COLLECTION_FIND, COM(const wchar_t *, UINT32 *, BOOL *))(fonts, f->family, &index, &there))
        && there && SUCCEEDED(VT(fonts, VT_COLLECTION_FAMILY, COM(UINT32, IUnknown **))(fonts, index, &family))
        && SUCCEEDED(VT(family, VT_FAMILY_MATCH, COM(int, int, int, IUnknown **))(family, f->weight, f->stretch, f->style,
                                                                                  &font))) {
        VT(font, VT_FONT_METRICS, void(STDMETHODCALLTYPE *)(IUnknown *, Metrics *))(font, &m);
        f->font = font;
    }
    let_go(&family);
    float em = m.em ? (float)m.em : 1000;
    f->ascent = m.ascent / em, f->descent = m.descent / em;
    f->x_height = m.x_height ? m.x_height / em : 0.5f;
    f->adjust = 1;
}

// Packed fonts

// WOFF and WOFF2 taken back to the font they're of, rt_alloc'd; NULL: it's neither, or broken
static uint8_t *unpack(const uint8_t *d, size_t n, size_t *size)
{
    int kind = n > 4 && !memcmp(d, "wOFF", 4) ? 1 : n > 4 && !memcmp(d, "wOF2", 4) ? 2 : 0; // DWRITE_CONTAINER_TYPE
    IUnknown *stream = NULL;
    UINT64 much = 0;
    const void *p = NULL;
    void *context = NULL;
    uint8_t *out = NULL;
    if (!kind || !dw.factory5
        || FAILED(VT(dw.factory5, VT_FACTORY5_UNPACK, COM(int, const void *, UINT32, IUnknown **))(dw.factory5, kind, d,
                                                                                                  (UINT32)n, &stream)))
        return NULL;
    if (SUCCEEDED(VT(stream, VT_STREAM_SIZE, COM(UINT64 *))(stream, &much)) && much && much <= MAX_FONT
        && SUCCEEDED(VT(stream, VT_STREAM_READ, COM(const void **, UINT64, UINT64, void **))(stream, &p, 0, much, &context))) {
        if ((out = rt_alloc((size_t)much)))
            memcpy(out, p, (size_t)much);
        VT(stream, VT_STREAM_DONE, void(STDMETHODCALLTYPE *)(IUnknown *, void *))(stream, context);
    }
    let_go(&stream);
    *size = (size_t)much;
    return out;
}

static uint32_t be(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n--)
        v = v << 8 | *p++;
    return v;
}

// How heavy a font says it is, and whether slanted (its OS/2 table)
static void own_style(const uint8_t *d, size_t n, Opened *o)
{
    o->weight = 400;
    size_t at = n >= 16 && !memcmp(d, "ttcf", 4) ? be(d + 12, 4) : 0;
    size_t tables = at + 12 <= n ? be(d + at + 4, 2) : 0;
    for (size_t i = 0; i < tables && at + 28 + 16 * i <= n; i++) {
        const uint8_t *t = d + at + 12 + 16 * i;
        size_t from = be(t + 8, 4);
        if (memcmp(t, "OS/2", 4) || from > n || n - from < 64)
            continue;
        int v = (int)be(d + from + 4, 2);
        o->weight = v >= 1 && v <= 1000 ? v : 400;
        o->slanted = (d[from + 63] & 1) || (d[from + 62] & 2); // ITALIC, OBLIQUE
    }
}

// What can be told a variable font
static void axes_of(Opened *o)
{
    IUnknown *resource = NULL;
    if (!dw.factory6
        || FAILED(VT(dw.factory6, VT_FACTORY6_RESOURCE, COM(IUnknown *, UINT32, IUnknown **))(dw.factory6, o->file, 0,
                                                                                             &resource)))
        return;
    UINT32 n = VT(resource, VT_RESOURCE_AXES, UINT32(STDMETHODCALLTYPE *)(IUnknown *))(resource);
    if (n <= MAX_AXES && SUCCEEDED(VT(resource, VT_RESOURCE_USUAL, COM(Axis *, UINT32))(resource, o->usual, n))
        && SUCCEEDED(VT(resource, VT_RESOURCE_RANGES, COM(AxisRange *, UINT32))(resource, o->range, n)))
        for (UINT32 i = 0; i < n; i++) {
            if (!(VT(resource, VT_RESOURCE_KIND, int(STDMETHODCALLTYPE *)(IUnknown *, UINT32))(resource, i) & 1))
                o->range[i].least = o->range[i].most = o->usual[i].v; // (not DWRITE_FONT_AXIS_ATTRIBUTES_VARIABLE: it's
            if (o->range[i].most > o->range[i].least) {               // only said of other fonts of the family)
                o->axes = (int)n;
                o->sized |= o->range[i].tag == TAG('o', 'p', 's', 'z');
            }
        }
    let_go(&resource);
}

static bool file_of(const uint8_t *d, size_t n, Opened *o)
{
    if (!dw.loader) {
        if (!dw.factory5 || FAILED(VT(dw.factory5, VT_FACTORY5_LOADER, COM(IUnknown **))(dw.factory5, &dw.loader)))
            return false;
        VT(dw.factory, VT_FACTORY_REGISTER, COM(IUnknown *))(dw.factory, dw.loader);
    }
    if (n > MAX_FONT)
        return false;
    uint8_t *plain = unpack(d, n, &n);
    if (plain)
        d = plain;
    BOOL fine = FALSE;
    int file_kind, face_kind;
    UINT32 faces = 0;
    if (FAILED(VT(dw.loader, VT_LOADER_FILE, COM(IUnknown *, const void *, UINT32, IUnknown *, IUnknown **))(
            dw.loader, dw.factory, d, (UINT32)n, NULL, &o->file))) { // (which takes a copy)
        o->file = NULL;
    } else if (FAILED(VT(o->file, VT_FILE_ANALYZE, COM(BOOL *, int *, int *, UINT32 *))(o->file, &fine, &file_kind,
                                                                                       &face_kind, &faces))
               || !fine || !faces) {
        let_go(&o->file);
    } else {
        own_style(d, n, o);
        axes_of(o);
    }
    rt_free(plain);
    return o->file != NULL;
}

// The first of the places a rule takes its font from that has one
static Opened *open_face(SvgFace *f)
{
    if (f->opened)
        return f->opened;
    Opened *o = rt_alloc(sizeof(*o));
    if (!o)
        return NULL;
    f->opened = o, o->next = dw.opened, dw.opened = o;
    SvgFaceSource s;
    for (size_t at = 0; !o->file && !o->local[0] && svgface_source(f, &at, &s);) {
        SvgFont font = { .weight = 400, .stretch = 5 };
        if (s.data)
            file_of(s.data, s.size, o);
        else if (by_other_name(s.local, false, &font))
            memcpy(o->local, s.local, sizeof(o->local));
        rt_free(s.data);
    }
    return o;
}

static float within(float v, const AxisRange *r)
{
    return v < r->least ? r->least : v > r->most ? r->most : v;
}

// A file's font as it's asked for, in a collection of its own
static void make_cut(const SvgFace *f, const Opened *o, Cut *c)
{
    static const float percent[9] = { 50, 62.5f, 75, 87.5f, 100, 112.5f, 125, 150, 200 };
    float weight = (float)(f->any_weight ? o->weight : RT_CLAMP(c->weight, f->weight[0], f->weight[1]));
    bool slanted = o->slanted || (!f->any_slant && f->slant[1] >= FACE_ITALIC);
    Axis axis[MAX_AXES];
    for (int i = 0; i < o->axes; i++) {
        const AxisRange *r = &o->range[i];
        axis[i] = o->usual[i];
        if (r->most <= r->least)
            continue;
        if (r->tag == TAG('w', 'g', 'h', 't')) {
            axis[i].v = weight = within(f->any_weight ? (float)c->weight : weight, r);
        } else if (r->tag == TAG('w', 'd', 't', 'h')) {
            int stretch = f->any_stretch ? c->stretch : RT_CLAMP(c->stretch, f->stretch[0], f->stretch[1]);
            axis[i].v = within(percent[RT_CLAMP(stretch, 1, 9) - 1], r);
        } else if (r->tag == TAG('o', 'p', 's', 'z')) {
            axis[i].v = c->size;
        } else if (c->slanted && (r->tag == TAG('i', 't', 'a', 'l') || r->tag == TAG('s', 'l', 'n', 't'))) {
            axis[i].v = within(r->tag == TAG('i', 't', 'a', 'l') ? 1 : -14, r); // (degrees, below 0 to the right)
            slanted = true;
        }
    }
    IUnknown *reference = NULL, *builder = NULL, *set = NULL;
    HRESULT hr;
    if (o->axes)
        hr = VT(dw.factory6, VT_FACTORY6_REFERENCE, COM(IUnknown *, UINT32, int, const Axis *, UINT32, IUnknown **))(
            dw.factory6, o->file, 0, 0, axis, (UINT32)o->axes, &reference);
    else
        hr = VT(dw.factory3, VT_FACTORY3_REFERENCE, COM(IUnknown *, UINT32, int, IUnknown **))(dw.factory3, o->file, 0, 0,
                                                                                              &reference);
    wchar_t *name = c->font.family;
    memcpy(name, L"gvg-00000000", sizeof(L"gvg-00000000"));
    for (int v = ++dw.cuts, k = 11; v && k >= 4; v /= 10)
        name[k--] = (wchar_t)(L'0' + v % 10);
    // Whatever it is, DirectWrite's told it's a plain one; if one that's bold or slanted is asked for all the same, it makes
    // that of it
    if (!o->axes) // (either will do: that it's bold, or that it's said to be)
        weight = RT_MAX(weight, (float)o->weight);
    c->font.weight = c->weight >= 600 && weight < 600 ? 700 : 400, c->font.style = c->slanted && !slanted ? 2 : 0;
    c->font.stretch = 5;
    const struct Property { // DWRITE_FONT_PROPERTY: all of its names, then its weight, stretch and style
        int id;
        const wchar_t *value, *locale;
    } says[] = { { 1, name, L"en-us" }, { 2, name, L"en-us" }, { 3, L"Regular", L"en-us" }, { 4, name, L"en-us" },
                 { 5, name, L"en-us" }, { 6, name, L"" }, { 10, L"400", L"" }, { 11, L"5", L"" }, { 12, L"0", L"" } };
    if (SUCCEEDED(hr))
        hr = VT(dw.factory3, VT_FACTORY3_BUILDER, COM(IUnknown **))(dw.factory3, &builder);
    if (SUCCEEDED(hr))
        hr = VT(builder, VT_BUILDER_ADD, COM(IUnknown *, const struct Property *, UINT32))(builder, reference, says,
                                                                                          ARRAY_COUNT(says));
    if (SUCCEEDED(hr))
        hr = VT(builder, VT_BUILDER_SET, COM(IUnknown **))(builder, &set);
    if (SUCCEEDED(hr))
        VT(dw.factory3, VT_FACTORY3_FROM_SET, COM(IUnknown *, IUnknown **))(dw.factory3, set, (IUnknown **)&c->font.fonts);
    let_go(&set);
    let_go(&builder);
    let_go(&reference);
}

// A packed font for text like that; NULL: it can't be had
static const SvgFont *cut_for(SvgFace *f, int weight, int stretch, bool slanted, float size)
{
    Opened *o = dw.factory3 ? open_face(f) : NULL;
    if (!o || (!o->file && !o->local[0]))
        return NULL;
    for (int i = 0; i < o->axes && o->sized; i++) // (to the half, and no more than it has: so there are only so many)
        if (o->range[i].tag == TAG('o', 'p', 's', 'z'))
            size = within((float)(int)(RT_MIN(size * f->size, 10000) * 2 + 0.5f) / 2, &o->range[i]);
    size = o->sized ? size : 0;
    for (Cut *c = o->cut; c; c = c->next)
        if (c->weight == weight && c->stretch == stretch && c->slanted == slanted && c->size == size)
            return c->font.font ? &c->font : NULL;
    Cut *c = rt_alloc(sizeof(*c));
    if (!c)
        return NULL;
    *c = (Cut) { .weight = weight, .stretch = stretch, .slanted = slanted, .size = size, .next = o->cut };
    o->cut = c;
    if (o->file) {
        make_cut(f, o, c);
    } else {
        c->font.weight = weight, c->font.stretch = stretch, c->font.style = slanted ? 2 : 0;
        by_other_name(o->local, false, &c->font);
    }
    if (!o->file || c->font.fonts)
        measure(&c->font);
    c->font.adjust = f->size;
    c->font.ascent = (f->ascent >= 0 ? f->ascent : c->font.ascent) * f->size;
    c->font.descent = (f->descent >= 0 ? f->descent : c->font.descent) * f->size;
    c->font.x_height *= f->size;
    return c->font.font ? &c->font : NULL;
}

static Found *find(const char *families, size_t n, int weight, int stretch, int style);

// The packed fonts of a name that this text is for: the one that has the space is what the line is laid out by, if there's
// one; false: none can be had
static bool packed(const wchar_t *name, Found *f)
{
    const SvgFont *got = NULL;
    f->faces = svgface_match(name, f->weight, f->stretch, f->style != 0, &f->face);
    for (int k = 0; k < f->faces && !got; k++)
        got = svgface_for(f->face[k], ' ') ? cut_for(f->face[k], f->weight, f->stretch, f->style != 0, 16) : NULL;
    bool first = got != NULL;
    for (int k = 0; k < f->faces && !got; k++)
        got = cut_for(f->face[k], f->weight, f->stretch, f->style != 0, 16);
    if (!got) {
        rt_free(f->face);
        f->face = NULL, f->faces = 0;
        return false;
    }
    f->font = first || !f->rest ? *got : f->rest->font;
    if (f->font.font)
        IUnknown_AddRef((IUnknown *)f->font.font);
    if (f->font.fonts)
        IUnknown_AddRef((IUnknown *)f->font.fonts);
    return true;
}

// As choose, with a name's packed fonts before those installed; what comes after the one that's found is kept too
static void choose_any(const char *families, size_t n, Found *f)
{
    static const char *const kinds[] = { "sans-serif", "serif", "monospace", "cursive", "fantasy", "system-ui", "math" };
    wchar_t name[128];
    bool quoted;
    for (size_t i = 0, k = 0; k < 32 && next_name(families, n, &i, name, &quoted); k++) {
        bool kind = false; // (one of CSS's own names)
        for (size_t j = 0; j < ARRAY_COUNT(kinds) && !quoted; j++)
            kind |= same_name(name, kinds[j]);
        if (++dw.deep < 32)
            f->rest = find(families + RT_MIN(i, n), n - RT_MIN(i, n), f->weight, f->stretch, f->style);
        dw.deep--;
        if (!kind && packed(name, f))
            return;
        if (installed(name, &f->font)) {
            measure(&f->font);
            return;
        }
    }
    f->rest = NULL;
    choose(families, n, &f->font);
    measure(&f->font);
}

static Found *find(const char *families, size_t n, int weight, int stretch, int style)
{
    for (Found *f = dw.found; f; f = f->next)
        if (f->weight == weight && f->stretch == stretch && f->style == style && f->asked_n == n
            && !memcmp(f->asked, families, n))
            return f;
    Found *f = rt_alloc(sizeof(*f) + n + 1);
    if (!f)
        return NULL;
    memcpy(f + 1, families, n);
    f->asked = (const char *)(f + 1), f->asked_n = n;
    f->weight = weight, f->stretch = stretch, f->style = style;
    f->font.weight = weight, f->font.stretch = stretch, f->font.style = style;
    if (svgface_any()) {
        choose_any(families, n, f);
    } else {
        choose(families, n, &f->font);
        measure(&f->font);
    }
    f->next = dw.found;
    dw.found = f;
    return f;
}

const SvgFont *svgfont_find(const char *families, size_t n, int weight, int stretch, int style)
{
    Found *f = start() ? find(families, n, weight, stretch, style) : NULL;
    return f ? &f->font : NULL;
}

// Lines

typedef struct Glyph {
    UINT16 id;
    float advance;
    Offset offset;
} Glyph;
typedef struct Run {
    IUnknown *face;
    float size, em; // (em: the font's own units in one)
    bool rtl, coloured, bold, slanted; // (those two: they're to be made of a font that isn't)
    float left, width; // (as DirectWrite put them, for their order)
    int cluster, clusters, number; // (number: which it was, as they came)
} Run;
struct SvgLine {
    const struct RendererVtbl *vt; // IDWriteTextRenderer: the layout draws itself into this
    int from, chars; // of the text: the stretch that's being drawn
    float scale;     // from the layout's sizes to the drawing's
    float wide;      // of what there is so far
    Run *run;
    SvgCluster *cluster, *in_order;
    Glyph *glyph;
    int runs, clusters, glyphs, run_cap, cluster_cap, glyph_cap;
    bool failed;
};

static bool room(void **p, int *cap, int want, size_t each)
{
    if (want <= *cap)
        return true;
    int to = *cap > 1 << 28 ? want : RT_MAX(*cap * 2, want + 64);
    void *q = rt_realloc(*p, (size_t)to * each);
    if (!q)
        return false;
    *p = q, *cap = to;
    return true;
}

static HRESULT STDMETHODCALLTYPE r_query(SvgLine *l, const GUID *iid, void **out)
{
    static const GUID known[3] = {
        { 0xef8a8135, 0x5cc6, 0x45fe, { 0x88, 0x25, 0xc5, 0xa0, 0x72, 0x4e, 0xb8, 0x19 } }, // IDWriteTextRenderer
        { 0xeaf3a2da, 0xecf4, 0x4d24, { 0xb6, 0x44, 0xb3, 0x4f, 0x68, 0x42, 0x02, 0x4b } }, // IDWritePixelSnapping
        { 0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } }, // IUnknown
    };
    for (int k = 0; k < 3; k++)
        if (!memcmp(iid, &known[k], sizeof(GUID))) {
            *out = l;
            return S_OK;
        }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE r_ref(SvgLine *l)
{
    return 1; // (it lives as long as the line)
}

static HRESULT STDMETHODCALLTYPE r_snapping(SvgLine *l, void *context, BOOL *disabled)
{
    *disabled = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE r_transform(SvgLine *l, void *context, float m[6])
{
    static const float as_it_is[6] = { 1, 0, 0, 1, 0, 0 };
    memcpy(m, as_it_is, sizeof(as_it_is));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE r_scale(SvgLine *l, void *context, float *pixels)
{
    *pixels = 1;
    return S_OK;
}

// A face that DirectWrite made bold or slanted out of one that isn't, as it was before: browsers do that in another way
// (svgfont_draw), with letters as far from one another as they were. NULL: it's as its font has it, or can't be had
static IUnknown *plain_face(IUnknown *face)
{
    if (dw.made_up == face)
        return dw.plain;
    let_go(&dw.made_up);
    let_go(&dw.plain);
    IUnknown *face5 = NULL, *resource = NULL;
    if (SUCCEEDED(IUnknown_QueryInterface(face, &iid_face5, (void **)&face5))) {
        Axis axis[MAX_AXES];
        UINT32 n = VT(face5, VT_FACE5_AXES, UINT32(STDMETHODCALLTYPE *)(IUnknown *))(face5);
        if (n <= MAX_AXES && SUCCEEDED(VT(face5, VT_FACE5_VALUES, COM(Axis *, UINT32))(face5, axis, n))
            && SUCCEEDED(VT(face5, VT_FACE5_RESOURCE, COM(IUnknown **))(face5, &resource))
            && FAILED(VT(resource, VT_RESOURCE_FACE, COM(int, const Axis *, UINT32, IUnknown **))(resource, 0, axis, n,
                                                                                                  &dw.plain)))
            dw.plain = NULL;
    }
    let_go(&resource);
    let_go(&face5);
    IUnknown_AddRef(face);
    dw.made_up = face;
    return dw.plain;
}

static HRESULT STDMETHODCALLTYPE r_glyphs(SvgLine *l, void *context, float x, float y, int measuring, const GlyphRun *g,
                                          const RunText *t, IUnknown *effect)
{
    if (!t || !t->clusters || !g->face || !g->count || !t->length || t->position > (UINT32)l->chars
        || t->length > (UINT32)l->chars - t->position)
        return S_OK;
    if (!room((void **)&l->run, &l->run_cap, l->runs + 1, sizeof(Run))
        || !room((void **)&l->cluster, &l->cluster_cap, l->clusters + (int)t->length, sizeof(SvgCluster))
        || !room((void **)&l->glyph, &l->glyph_cap, l->glyphs + (int)g->count, sizeof(Glyph))) {
        l->failed = true;
        return E_OUTOFMEMORY;
    }
    Metrics m = { 0 };
    VT(g->face, VT_FACE_METRICS, void(STDMETHODCALLTYPE *)(IUnknown *, Metrics *))(g->face, &m);
    Run *r = &l->run[l->runs];
    memset(r, 0, sizeof(*r));
    int made_up = VT(g->face, VT_FACE_MADE_UP, int(STDMETHODCALLTYPE *)(IUnknown *))(g->face); // DWRITE_FONT_SIMULATIONS
    IUnknown *plain = made_up ? plain_face(g->face) : NULL;
    r->face = plain ? plain : g->face;
    r->bold = plain && (made_up & 1), r->slanted = plain && (made_up & 2);
    IUnknown_AddRef(r->face);
    r->size = g->size * l->scale, r->em = m.em ? m.em : 1000;
    r->rtl = g->bidi_level & 1;
    r->cluster = l->clusters, r->number = l->runs;
    IUnknown *colours = NULL;
    if (dw.factory2
        && SUCCEEDED(VT(dw.factory2, VT_FACTORY2_COLOURS,
                        COM(float, float, const GlyphRun *, const RunText *, int, const float *, UINT32, IUnknown **))(
            dw.factory2, 0, 0, g, NULL, measuring, NULL, 0, &colours)))
        r->coloured = true;
    let_go(&colours);
    float width = 0;
    for (UINT32 i = 0; i < g->count; i++) {
        Glyph *to = &l->glyph[l->glyphs + (int)i];
        to->id = g->glyphs[i];
        to->advance = g->advances ? g->advances[i] * l->scale : 0;
        to->offset.advance = g->offsets ? g->offsets[i].advance * l->scale : 0;
        to->offset.ascender = g->offsets ? g->offsets[i].ascender * l->scale : 0;
        width += to->advance;
        INT32 was = 0, is = 0;
        if (r->bold && SUCCEEDED(VT(plain, VT_FACE1_ADVANCES, COM(UINT32, const UINT16 *, INT32 *, BOOL))(plain, 1, &to->id,
                                                                                                          &was, FALSE))
            && SUCCEEDED(VT(g->face, VT_FACE1_ADVANCES, COM(UINT32, const UINT16 *, INT32 *, BOOL))(g->face, 1, &to->id,
                                                                                                    &is, FALSE)))
            to->advance -= (float)(is - was) / r->em * r->size;
    }
    r->left = x * l->scale - (r->rtl ? width : 0), r->width = width;
    for (UINT32 i = 0; i < t->length;) { // (characters in the order they're written, and so are the glyphs)
        UINT32 j = i + 1, from = t->clusters[i];
        while (j < t->length && t->clusters[j] == from)
            j++;
        UINT32 to = j < t->length ? t->clusters[j] : g->count;
        if (from > g->count || to < from || to > g->count)
            break; // (never so)
        SvgCluster *c = &l->cluster[l->clusters++];
        c->from = l->from + (int)(t->position + i), c->chars = (int)(j - i);
        c->rtl = r->rtl, c->run = l->runs;
        c->glyph = l->glyphs + (int)from, c->glyphs = (int)(to - from);
        c->width = 0;
        for (UINT32 k = from; k < to; k++)
            c->width += l->glyph[l->glyphs + (int)k].advance;
        i = j;
    }
    r->clusters = l->clusters - r->cluster;
    l->glyphs += (int)g->count;
    l->runs++;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE r_stroke(SvgLine *l, void *context, float x, float y, const void *line, IUnknown *effect)
{
    return S_OK; // (svgtext.c draws lines under and through)
}

static HRESULT STDMETHODCALLTYPE r_object(SvgLine *l, void *context, float x, float y, IUnknown *object, BOOL sideways,
                                          BOOL rtl, IUnknown *effect)
{
    return S_OK;
}

static const struct RendererVtbl {
    HRESULT(STDMETHODCALLTYPE *query)(SvgLine *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *add_ref)(SvgLine *);
    ULONG(STDMETHODCALLTYPE *release)(SvgLine *);
    HRESULT(STDMETHODCALLTYPE *snapping)(SvgLine *, void *, BOOL *);
    HRESULT(STDMETHODCALLTYPE *transform)(SvgLine *, void *, float *);
    HRESULT(STDMETHODCALLTYPE *scale)(SvgLine *, void *, float *);
    HRESULT(STDMETHODCALLTYPE *glyphs)(SvgLine *, void *, float, float, int, const GlyphRun *, const RunText *, IUnknown *);
    HRESULT(STDMETHODCALLTYPE *underline)(SvgLine *, void *, float, float, const void *, IUnknown *);
    HRESULT(STDMETHODCALLTYPE *strike)(SvgLine *, void *, float, float, const void *, IUnknown *);
    HRESULT(STDMETHODCALLTYPE *object)(SvgLine *, void *, float, float, IUnknown *, BOOL, BOOL, IUnknown *);
} renderer = { r_query, r_ref, r_ref, r_snapping, r_transform, r_scale, r_glyphs, r_stroke, r_stroke, r_object };

static bool font_has(const SvgFont *f, UINT32 c)
{
    BOOL there = FALSE;
    return f && f->font && SUCCEEDED(VT(f->font, VT_FONT_HAS, COM(UINT32, BOOL *))(f->font, c, &there)) && there;
}

// Whether a character goes with the one before it: an accent, or one that only says how that's drawn
static bool accent(UINT32 c)
{
    return (c >= 0x300 && c < 0x370) || (c >= 0x1ab0 && c < 0x1b00) || (c >= 0x1dc0 && c < 0x1e00)
           || (c >= 0x20d0 && c < 0x2100) || (c >= 0xfe20 && c < 0xfe30);
}
static bool silent(UINT32 c)
{
    return (c >= 0x200c && c < 0x2010) || (c >= 0xfe00 && c < 0xfe10) || (c >= 0xe0100 && c < 0xe01f0);
}

// How many of the text's characters at s are one of Unicode's, *c
static int letter(const wchar_t *s, int n, UINT32 *c)
{
    bool two = n > 1 && (s[0] & 0xfc00) == 0xd800 && (s[1] & 0xfc00) == 0xdc00;
    *c = two ? 0x10000 + ((UINT32)(s[0] & 0x3ff) << 10 | (s[1] & 0x3ff)) : s[0];
    return two ? 2 : 1;
}

// Whether a font has a letter, s, with its accents, n characters: all of that, some of it with the letter, or none
enum { HAS_NONE, HAS_LETTER, HAS_ALL };
static int has_of(const SvgFont *f, const SvgFace *face, const wchar_t *s, int n)
{
    int has = HAS_ALL;
    UINT32 c;
    for (int i = 0, k; i < n; i += k) {
        k = letter(s + i, n - i, &c);
        if ((i && silent(c)) || ((!face || svgface_for(face, c)) && font_has(f, c)))
            continue;
        if (!i)
            return HAS_NONE;
        has = HAS_LETTER;
    }
    return has;
}

// The font a letter is in with its accents, n characters, of those its text's families come to: the first that has them
// all, or else the first that has the letter, at that size; or the last of all
static const SvgFont *font_with(const Found *f, const wchar_t *s, int n, float size)
{
    const SvgFont *some = NULL, *first = &f->font;
    UINT32 c;
    letter(s, n, &c);
    for (; f->rest || f->faces; f = f->rest) {
        for (int k = 0; k < f->faces; k++) {
            if (!svgface_for(f->face[k], c))
                continue;
            const SvgFont *got = cut_for(f->face[k], f->weight, f->stretch, f->style != 0, size);
            int has = has_of(got, f->face[k], s, n);
            if (has == HAS_ALL)
                return got;
            some = some || !has ? some : got;
        }
        if (!f->faces) {
            int has = has_of(&f->font, NULL, s, n);
            if (has == HAS_ALL)
                return &f->font;
            some = some || !has ? some : &f->font;
        }
        if (!f->rest)
            break;
    }
    return some ? some : c >= 0xe000 && c < 0xf900 ? first : &f->font; // (no other font's is what's meant by one for own use)
}

// The layout's characters from a to b put in a font
static HRESULT put_in(IUnknown *layout, const SvgFont *f, float size, int a, int b)
{
    Range r = { (UINT32)a, (UINT32)(b - a) };
    HRESULT hr = S_OK;
    if (f->fonts)
        hr = VT(layout, VT_LAYOUT_FONTS, COM(IUnknown *, Range))(layout, f->fonts, r);
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_FAMILY, COM(const wchar_t *, Range))(layout, f->family, r);
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_WEIGHT, COM(int, Range))(layout, f->weight, r);
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_STYLE, COM(int, Range))(layout, f->style, r);
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_STRETCH, COM(int, Range))(layout, f->stretch, r);
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_SIZE, COM(float, Range))(layout, RT_MAX(size * f->adjust, 0.001f), r);
    return hr;
}

// Whether a character is one that's a small picture in colours only if U+FE0F after it says so, and a plain sign else
// (Unicode's Emoji_Presentation is for those that always are one): DirectWrite takes the emoji font for them all
static bool plain_sign(const wchar_t *s, int i)
{
    static const wchar_t pictures[][2] = {
        { 0x231a, 0x231b }, { 0x23e9, 0x23ec }, { 0x23f0, 0x23f0 }, { 0x23f3, 0x23f3 }, { 0x25fd, 0x25fe },
        { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267f, 0x267f }, { 0x2693, 0x2693 }, { 0x26a1, 0x26a1 },
        { 0x26aa, 0x26ab }, { 0x26bd, 0x26be }, { 0x26c4, 0x26c5 }, { 0x26ce, 0x26ce }, { 0x26d4, 0x26d4 },
        { 0x26ea, 0x26ea }, { 0x26f2, 0x26f3 }, { 0x26f5, 0x26f5 }, { 0x26fa, 0x26fa }, { 0x26fd, 0x26fd },
        { 0x2705, 0x2705 }, { 0x270a, 0x270b }, { 0x2728, 0x2728 }, { 0x274c, 0x274c }, { 0x274e, 0x274e },
        { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27b0, 0x27b0 }, { 0x27bf, 0x27bf },
        { 0x2b1b, 0x2b1c }, { 0x2b50, 0x2b50 }, { 0x2b55, 0x2b55 },
    };
    if (s[i] < 0x2100 || s[i] > 0x2bff)
        return false;
    for (size_t k = 0; k < ARRAY_COUNT(pictures); k++)
        if (s[i] >= pictures[k][0] && s[i] <= pictures[k][1])
            return false;
    return true;
}

// The runs from left to right, as drawn (by halves, merged)
static void sort_runs(Run *r, Run *other, int n)
{
    if (n < 2)
        return;
    int half = n / 2;
    sort_runs(r, other, half);
    sort_runs(r + half, other, n - half);
    memcpy(other, r, (size_t)half * sizeof(Run));
    for (int a = 0, b = half, to = 0; a < half;)
        r[to++] = b < n && r[b].left < other[a].left ? r[b++] : other[a++];
}

// One stretch of a line's text, right of what there is of it already (left of it in text that's right to left)
static HRESULT add_piece(SvgLine *l, const wchar_t *text, int from, int to, const SvgRun *run, const SvgRun *runs_end,
                         bool rtl, bool ligatures)
{
    IUnknown *format = NULL, *layout = NULL;
    int first = l->runs;
    HRESULT hr = VT(dw.factory, VT_FACTORY_FORMAT,
                    COM(const wchar_t *, IUnknown *, int, int, int, float, const wchar_t *, IUnknown **))(
        dw.factory, run->font->family, dw.collection, 400, 0, 5, 64, dw.locale, &format);
    if (SUCCEEDED(hr)) {
        VT(format, VT_FORMAT_WRAP, COM(int))(format, 1); // DWRITE_WORD_WRAPPING_NO_WRAP
        if (rtl) { // (and the line's left edge at 0 all the same)
            VT(format, VT_FORMAT_DIRECTION, COM(int))(format, 1);
            VT(format, VT_FORMAT_ALIGN, COM(int))(format, 1);
        }
        hr = VT(dw.factory, VT_FACTORY_LAYOUT, COM(const wchar_t *, UINT32, IUnknown *, float, float, IUnknown **))(
            dw.factory, text + from, (UINT32)(to - from), format, 1e6f, 1e4f, &layout);
    }
    for (; SUCCEEDED(hr) && run < runs_end && run->from < to; run++) {
        int a = RT_MAX(run->from, from), b = RT_MIN(run->to, to);
        const SvgFont *f = run->font;
        const Found *list = (const Found *)f;
        bool several = list->rest || list->faces;
        if (a >= b)
            continue;
        if (!several)
            hr = put_in(layout, f, run->size / l->scale, a - from, b - from);
        for (int c = a, end = a; several && SUCCEEDED(hr) && c < b; c = end) { // as many as go to one of them
            const SvgFont *one = NULL;
            while (end < b) {
                UINT32 u;
                int n = letter(text + end, b - end, &u);
                for (int k = 0; end + n < b && (k = letter(text + end + n, b - end - n, &u), accent(u) || silent(u)); n += k)
                    ;
                const SvgFont *its = font_with(list, text + end, n, run->size);
                if (one && its != one)
                    break;
                one = its, end += n;
            }
            hr = put_in(layout, one, run->size / l->scale, c - from, end - from);
        }
        for (int c = a; SUCCEEDED(hr) && c < b; c++) {
            bool picture = c + 1 < b && text[c + 1] == 0xfe0f; // (and what's put round it: a key's edge)
            Range some = { (UINT32)(c - from), !picture ? 1 : c + 2 < b && text[c + 2] == 0x20e3 ? 3 : 2 };
            if (!picture && (!plain_sign(text, c) || font_has(several ? font_with(list, text + c, 1, run->size) : f, text[c])))
                continue;
            const SvgFont *other = picture ? svgfont_find("Segoe UI Emoji", 14, f->weight, 5, 0)
                                           : svgfont_find("Segoe UI Symbol", 15, f->weight, 5, 0);
            if (font_has(other, text[c])) {
                if (several)
                    VT(layout, VT_LAYOUT_FONTS, COM(IUnknown *, Range))(layout, other->fonts ? other->fonts : dw.collection, some);
                hr = VT(layout, VT_LAYOUT_FAMILY, COM(const wchar_t *, Range))(layout, other->family, some);
            }
        }
    }
    if (SUCCEEDED(hr) && !ligatures && dw.no_ligatures) {
        Range all = { 0, (UINT32)(to - from) };
        VT(layout, VT_LAYOUT_TYPOGRAPHY, COM(IUnknown *, Range))(layout, dw.no_ligatures, all);
    }
    l->from = from, l->chars = to - from;
    if (SUCCEEDED(hr))
        hr = VT(layout, VT_LAYOUT_DRAW, COM(void *, SvgLine *, float, float))(layout, NULL, l, 0, 0);
    let_go(&layout);
    let_go(&format);
    float width = 0, least = 0;
    for (int i = first; i < l->runs; i++) {
        width += l->run[i].width;
        least = i == first ? l->run[i].left : RT_MIN(least, l->run[i].left);
    }
    for (int i = first; i < l->runs; i++)
        l->run[i].left += (rtl ? -l->wide - width : l->wide) - least;
    l->wide += width;
    return hr;
}

SvgLine *svgfont_line(const wchar_t *text, int n, const SvgRun *runs, int count, const int *pieces, int piece_count,
                      bool rtl, bool ligatures)
{
    SvgLine *l = start() && count ? rt_alloc(sizeof(*l)) : NULL;
    if (!l)
        return NULL;
    float most = 0;
    for (int i = 0; i < count; i++)
        most = RT_MAX(most, runs[i].size);
    l->vt = &renderer;
    l->scale = most > 0 ? most / 64 : 1; // (sizes far from text's usual ones it may not take)
    HRESULT hr = S_OK;
    const SvgRun *run = runs;
    for (int i = 0; SUCCEEDED(hr) && !l->failed && i < piece_count; i++) {
        while (run + 1 < runs + count && run->to <= pieces[i])
            run++;
        hr = add_piece(l, text, pieces[i], i + 1 < piece_count ? pieces[i + 1] : n, run, runs + count, rtl, ligatures);
    }
    Run *other = rt_alloc(((size_t)l->runs + 1) * sizeof(Run));
    l->in_order = rt_alloc(((size_t)l->clusters + 1) * sizeof(SvgCluster));
    if (FAILED(hr) || l->failed || !other || !l->in_order) {
        rt_free(other);
        svgfont_line_free(l);
        return NULL;
    }
    sort_runs(l->run, other, l->runs);
    int to = 0;
    for (int i = 0; i < l->runs; i++) { // the clusters likewise, with the run each is in now
        const Run *r = &l->run[i];
        for (int k = 0; k < r->clusters; k++) {
            l->in_order[to] = l->cluster[r->cluster + (r->rtl ? r->clusters - 1 - k : k)];
            l->in_order[to++].run = i;
        }
    }
    rt_free(other);
    return l;
}

const SvgCluster *svgfont_clusters(const SvgLine *l, int *n)
{
    *n = l->clusters;
    return l->in_order;
}

void svgfont_line_free(SvgLine *l)
{
    if (!l)
        return;
    for (int i = 0; i < l->runs; i++)
        let_go(&l->run[i].face);
    rt_free(l->run);
    rt_free(l->cluster);
    rt_free(l->in_order);
    rt_free(l->glyph);
    rt_free(l);
}

// Outlines

typedef struct Sink { // ID2D1SimplifiedGeometrySink
    const struct SinkVtbl *vt;
    SvgPen *pen;
    float x, y, scale, slant; // (slant: how far it goes to the right for each one up)
} Sink;

static HRESULT STDMETHODCALLTYPE s_query(Sink *s, const GUID *iid, void **out)
{
    *out = s;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE s_ref(Sink *s)
{
    return 1;
}

static void STDMETHODCALLTYPE s_set(Sink *s, int mode)
{
}

typedef struct Point {
    float x, y;
} Point;

static void STDMETHODCALLTYPE s_begin(Sink *s, Point p, int filled)
{
    s->pen->move(s->pen, s->x + (p.x - p.y * s->slant) * s->scale, s->y + p.y * s->scale);
}

static void points(Sink *s, const Point *p, UINT32 n, void (*to)(SvgPen *, const float *, int))
{
    float xy[2 * 48];
    while (n) {
        int some = n < 48 ? (int)n : 48; // (whole curves: three points each)
        for (int i = 0; i < some; i++)
            xy[2 * i] = s->x + (p[i].x - p[i].y * s->slant) * s->scale, xy[2 * i + 1] = s->y + p[i].y * s->scale;
        to(s->pen, xy, some);
        p += some, n -= (UINT32)some;
    }
}

static void STDMETHODCALLTYPE s_lines(Sink *s, const Point *p, UINT32 n)
{
    points(s, p, n, s->pen->line);
}

static void STDMETHODCALLTYPE s_curves(Sink *s, const Point *p, UINT32 n)
{
    points(s, p, n * 3, s->pen->curve);
}

static void STDMETHODCALLTYPE s_end(Sink *s, int end)
{
    s->pen->close(s->pen);
}

static HRESULT STDMETHODCALLTYPE s_close(Sink *s)
{
    return S_OK;
}

static const struct SinkVtbl {
    HRESULT(STDMETHODCALLTYPE *query)(Sink *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *add_ref)(Sink *);
    ULONG(STDMETHODCALLTYPE *release)(Sink *);
    void(STDMETHODCALLTYPE *fill_mode)(Sink *, int);
    void(STDMETHODCALLTYPE *segment_flags)(Sink *, int);
    void(STDMETHODCALLTYPE *begin)(Sink *, Point, int);
    void(STDMETHODCALLTYPE *lines)(Sink *, const Point *, UINT32);
    void(STDMETHODCALLTYPE *curves)(Sink *, const Point *, UINT32);
    void(STDMETHODCALLTYPE *end)(Sink *, int);
    HRESULT(STDMETHODCALLTYPE *close)(Sink *);
} sink_vtbl = { s_query, s_ref, s_ref, s_set, s_set, s_begin, s_lines, s_curves, s_end, s_close };

// One glyph, taken at a size of as many pixels as its font has units in an em, at which nothing is rounded
static void outline(IUnknown *face, float em, UINT16 id, Sink *s)
{
    VT(face, VT_FACE_OUTLINE, COM(float, const UINT16 *, const float *, const Offset *, UINT32, BOOL, BOOL, Sink *))(
        face, em, &id, NULL, NULL, 1, FALSE, FALSE, s);
}

static bool in_colours(const Run *r, UINT16 id, Sink *s)
{
    float none = 0;
    GlyphRun g = { .face = r->face, .size = r->em, .count = 1, .glyphs = &id, .advances = &none };
    IUnknown *colours = NULL;
    if (FAILED(VT(dw.factory2, VT_FACTORY2_COLOURS,
                  COM(float, float, const GlyphRun *, const RunText *, int, const float *, UINT32, IUnknown **))(
            dw.factory2, 0, 0, &g, NULL, 0, NULL, 0, &colours)))
        return false;
    BOOL more = FALSE;
    float x = s->x, y = s->y;
    while (SUCCEEDED(VT(colours, VT_COLOURS_NEXT, COM(BOOL *))(colours, &more)) && more) {
        const ColourRun *c = NULL;
        if (FAILED(VT(colours, VT_COLOURS_RUN, COM(const ColourRun **))(colours, &c)))
            break;
        s->pen->colour(s->pen, c->palette == 0xffff ? NULL : c->rgba);
        float at = c->x;
        for (UINT32 i = 0; i < c->run.count; i++) {
            const Offset *o = c->run.offsets ? &c->run.offsets[i] : NULL;
            s->x = x + (at + (o ? o->advance : 0)) * s->scale, s->y = y + (c->y - (o ? o->ascender : 0)) * s->scale;
            outline(c->run.face, r->em, c->run.glyphs[i], s);
            at += c->run.advances ? c->run.advances[i] : 0;
        }
    }
    s->x = x, s->y = y;
    s->pen->colour(s->pen, NULL);
    let_go(&colours);
    return true;
}

// A pen that keeps a glyph, to make it bold
typedef struct Kept {
    SvgPen pen; // (first)
    Point *p;
    uint8_t *kind; // of each point: MOVE, LINE or CURVE
    int n, cap, kind_cap;
    bool failed;
} Kept;
enum { MOVE, LINE, CURVE };

static void keep(SvgPen *pen, const float *xy, int n, uint8_t kind)
{
    Kept *k = (Kept *)pen;
    k->failed |= !room((void **)&k->p, &k->cap, k->n + n, sizeof(Point)) || !room((void **)&k->kind, &k->kind_cap, k->n + n, 1);
    for (int i = 0; i < n && !k->failed; i++)
        k->p[k->n] = (Point) { xy[2 * i], xy[2 * i + 1] }, k->kind[k->n++] = kind;
}

static void keep_move(SvgPen *pen, float x, float y)
{
    keep(pen, (const float[2]) { x, y }, 1, MOVE);
}

static void keep_line(SvgPen *pen, const float *xy, int n)
{
    keep(pen, xy, n, LINE);
}

static void keep_curve(SvgPen *pen, const float *xy, int n)
{
    keep(pen, xy, n, CURVE);
}

static void keep_close(SvgPen *pen)
{
}

// Which way it goes from one point of a closed line of n to the next one that's elsewhere (step -1: from the one before)
static Point way(const Point *p, int n, int i, int step)
{
    for (int k = 1; k < n; k++) {
        const Point *q = &p[(i + (step > 0 ? k : n - k)) % n];
        float x = (q->x - p[i].x) * (float)step, y = (q->y - p[i].y) * (float)step, d = x * x + y * y;
        if (d > 1e-12f) {
            d = (float)rt_sqrt(d);
            return (Point) { x / d, y / d };
        }
    }
    return (Point) { 0, 0 };
}

// What's kept, with its edges that far out: each point goes out from both lines it's between, those of curves' handles too
static void draw_bold(const Kept *k, SvgPen *to, float by)
{
    float area = 0; // (above 0 if it's on the right of its lines, as seen)
    for (int from = 0, end; from < k->n; from = end) {
        for (end = from + 1; end < k->n && k->kind[end] != MOVE; end++)
            area += (k->p[end - 1].x - k->p[from].x) * (k->p[end].y - k->p[from].y)
                    - (k->p[end].x - k->p[from].x) * (k->p[end - 1].y - k->p[from].y);
    }
    by = area < 0 ? -by : by;
    for (int from = 0, end; from < k->n; from = end) {
        float xy[6];
        int got = 0;
        for (end = from + 1; end < k->n && k->kind[end] != MOVE; end++)
            ;
        int n = end - from;
        for (int i = 0; i < n; i++) {
            const Point *p = &k->p[from];
            Point a = way(p, n, i, -1), b = way(p, n, i, 1);
            float turn = RT_MAX(1 + a.x * b.x + a.y * b.y, 0.125f); // (no farther out at a point that's sharp)
            xy[2 * got] = p[i].x + (a.y + b.y) * by / turn, xy[2 * got + 1] = p[i].y - (a.x + b.x) * by / turn;
            got++;
            if (k->kind[from + i] == MOVE)
                to->move(to, xy[0], xy[1]), got = 0;
            else if (k->kind[from + i] == LINE)
                to->line(to, xy, 1), got = 0;
            else if (got == 3)
                to->curve(to, xy, 3), got = 0;
        }
        to->close(to);
    }
}

void svgfont_draw(const SvgLine *l, int cluster, SvgPen *pen, bool plain)
{
    const SvgCluster *c = &l->in_order[cluster];
    const Run *r = &l->run[c->run];
    Sink s = { .vt = &sink_vtbl, .pen = pen, .scale = r->size / r->em, .slant = r->slanted ? 0.25f : 0 };
    float x = c->rtl ? c->width : 0;
    for (int i = 0; i < c->glyphs; i++) {
        const Glyph *g = &l->glyph[c->glyph + i];
        if (c->rtl) // (each to the left of the one before it)
            x -= g->advance;
        s.x = x + (c->rtl ? -g->offset.advance : g->offset.advance), s.y = -g->offset.ascender;
        if (!plain && r->coloured && in_colours(r, g->id, &s)) {
            ;
        } else if (r->bold) {
            Kept k = { .pen = { .move = keep_move, .line = keep_line, .curve = keep_curve, .close = keep_close } };
            s.pen = &k.pen;
            outline(r->face, r->em, g->id, &s);
            s.pen = pen;
            if (!k.failed)
                draw_bold(&k, pen, r->size / 64);
            rt_free(k.p);
            rt_free(k.kind);
        } else {
            outline(r->face, r->em, g->id, &s);
        }
        if (!c->rtl)
            x += g->advance;
    }
}
