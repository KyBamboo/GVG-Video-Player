// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// stl.c - STL files: triangles and nothing else, in binary (an 80-byte header, a count, 50 bytes a triangle) or as
// text ("solid", "facet normal", "outer loop", three "vertex" lines). The normals in the file are passed over: many
// programs write them wrong or as zeros, and the corners' order says the same.
//
// Binary files may have "solid" at the start of their header, so the size decides: a file exactly as long as its count
// says is binary. Colours, which STL doesn't have, are read as the two programs that added them wrote them: VisCAM and
// SolidView (bit 15 of a triangle's last two bytes: 5 bits each of red, green and blue from the top), and Materialise
// Magics ("COLOR=" and four bytes in the header; bit 15 clear: the triangle's own, 5 bits each of blue, green, red).
#include "model.h"

// The same place given twice gets the same vertex back: most corners of a mesh are shared by six triangles
typedef struct Weld {
    uint32_t *table; // a vertex + 1; 0 empty
    size_t slots;    // a power of two
} Weld;

static size_t weld_slot(const Weld *w, const ModelVertex *v, const float p[3], uint32_t rgba)
{
    uint32_t k[3];
    memcpy(k, p, sizeof(k));
    uint64_t h = (k[0] * 0x9E3779B97F4A7C15ull) ^ (k[1] * 0xC2B2AE3D27D4EB4Full) ^ (k[2] * 0x165667B19E3779F9ull) ^ rgba;
    size_t s = (size_t)(h ^ (h >> 29)) & (w->slots - 1);
    while (w->table[s] && (memcmp(v[w->table[s] - 1].p, p, sizeof(k)) || v[w->table[s] - 1].rgba != rgba))
        s = (s + 1) & (w->slots - 1);
    return s;
}

static uint32_t weld_vertex(Model *m, Weld *w, V3 at, uint32_t rgba)
{
    uint32_t i = model_vertex(m, at, NULL, rgba, NULL);
    if (i == MODEL_NONE)
        return i;
    if (w->slots < m->nv * 2) { // fuller than half: twice the table
        Weld bigger = { NULL, w->slots ? w->slots * 2 : 1024 };
        bigger.table = rt_alloc(bigger.slots * sizeof(uint32_t));
        if (!bigger.table) {
            model_fail(m, "not enough memory for this model");
            return MODEL_NONE;
        }
        for (uint32_t k = 0; k < i; k++)
            bigger.table[weld_slot(&bigger, m->v, m->v[k].p, m->v[k].rgba)] = k + 1;
        rt_free(w->table);
        *w = bigger;
    }
    ModelVertex *v = &m->v[i];
    for (int c = 0; c < 3; c++)
        v->p[c] += 0.0f; // (-0 and 0 are one place)
    size_t s = weld_slot(w, m->v, v->p, rgba);
    if (w->table[s]) { // there already: the new one isn't needed
        m->nv--;
        return w->table[s] - 1;
    }
    w->table[s] = i + 1;
    return i;
}

static uint32_t u32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static double f32(const uint8_t *p)
{
    float f;
    memcpy(&f, p, 4);
    return f;
}

static bool load_binary(Model *m, const uint8_t *d, size_t size)
{
    size_t said = u32(d + 80), n = RT_MIN(said, (size - 84) / 50);
    bool magics = false;
    uint32_t base = 0;
    for (int i = 0; i + 10 <= 80; i++)
        if (!memcmp(d + i, "COLOR=", 6)) {
            magics = true;
            base = model_rgba(d[i + 6] / 255.0, d[i + 7] / 255.0, d[i + 8] / 255.0, 1);
            break;
        }
    bool coloured = magics;
    Weld w = { 0 };
    for (size_t t = 0; t < n && !m->failed; t++) {
        if (!(t & 0x3fff)) {
            if (model_cancelled(m))
                break;
            model_progress(m, t, n);
        }
        const uint8_t *p = d + 84 + 50 * t + 12; // (past its normal)
        uint32_t a = p[36] | p[37] << 8, rgba = base;
        double hi = ((a >> 10) & 31) / 31.0, mid = ((a >> 5) & 31) / 31.0, lo = (a & 31) / 31.0;
        if (magics && !(a & 0x8000))
            rgba = model_rgba(lo, mid, hi, 1);
        else if (!magics && (a & 0x8000)) {
            rgba = model_rgba(hi, mid, lo, 1);
            coloured = true;
        }
        uint32_t v[3];
        for (int k = 0; k < 3; k++, p += 12)
            v[k] = weld_vertex(m, &w, v3(f32(p), f32(p + 4), f32(p + 8)), rgba);
        model_triangle(m, v[0], v[1], v[2]);
    }
    rt_free(w.table);
    rt_snprintf(m->format, sizeof(m->format), "STL (binary%s)", coloured ? ", colour" : "");
    if (!m->failed && n < said)
        rt_snprintf(m->note, sizeof(m->note), "cut short: %zu of %zu triangles", n, said);
    return !m->failed;
}

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

// The next word, or false at the end
static bool next_word(const char **p, const char *end, const char **word, size_t *n)
{
    const char *s = *p;
    while (s < end && is_space(*s))
        s++;
    *word = s;
    while (s < end && !is_space(*s))
        s++;
    *p = s;
    return (*n = (size_t)(s - *word)) != 0;
}

static bool load_text(Model *m, const uint8_t *d, size_t size)
{
    const char *p = (const char *)d, *end = p + size, *word;
    size_t n;
    Weld w = { 0 };
    uint32_t v[3] = { 0 };
    int corners = 0, words = 0;
    while (!m->failed && next_word(&p, end, &word, &n)) {
        if (!(++words & 0xffff)) {
            if (model_cancelled(m))
                break;
            model_progress(m, (size_t)(p - (const char *)d), size);
        }
        if (text_is(word, n, "vertex")) {
            double c[3];
            bool ok = true;
            for (int k = 0; k < 3 && ok; k++) {
                while (p < end && is_space(*p))
                    p++;
                ok = text_double(&p, end, &c[k]);
            }
            uint32_t i = ok ? weld_vertex(m, &w, v3(c[0], c[1], c[2]), 0) : MODEL_NONE;
            if (corners < 3)
                v[corners] = i;
            else { // (a face of more corners than three, which some programs write: as a fan)
                model_triangle(m, v[0], v[2], i);
                v[2] = i;
            }
            if (++corners == 3)
                model_triangle(m, v[0], v[1], v[2]);
        } else if (text_is(word, n, "facet") || text_is(word, n, "endfacet") || text_is(word, n, "outer")
                   || text_is(word, n, "endloop")) {
            corners = 0;
        } else if (text_is(word, n, "solid") || text_is(word, n, "endsolid")) { // (the rest of the line is a name)
            while (p < end && *p != '\n')
                p++;
        }
    }
    rt_free(w.table);
    rt_strcpy(m->format, sizeof(m->format), "STL (text)");
    return !m->failed;
}

static bool has_word(const uint8_t *d, size_t n, const char *word)
{
    size_t len = rt_strlen(word);
    for (size_t i = 0; i + len <= n; i++)
        if (text_is((const char *)d + i, len, word))
            return true;
    return false;
}

bool stl_load(Model *m, const uint8_t *d, size_t size)
{
    size_t start = 0;
    while (start < size && is_space((char)d[start]))
        start++;
    bool solid = size - start >= 5 && text_is((const char *)d + start, 5, "solid");
    bool exact = size >= 84 && (uint64_t)u32(d + 80) * 50 + 84 == size;
    // Text unless the size says binary; a file that says "solid" and whose size says neither is text if it goes on
    // like it (a binary one cut short, or with more after its triangles, doesn't)
    if (solid && !exact && (has_word(d, RT_MIN(size, (size_t)4096), "facet") || size < 84))
        return load_text(m, d, size) && (m->nidx || model_fail(m, "there are no triangles in it"));
    if (size < 84)
        return model_fail(m, "not an STL file");
    if (!exact && (size - 84) / 50 == 0)
        return model_fail(m, "not an STL file");
    // (what isn't STL at all rarely has a believable count: one past the file's size by far says so)
    if (!exact && u32(d + 80) / 4 > (size - 84) / 50)
        return model_fail(m, "not an STL file, or one cut very short");
    return load_binary(m, d, size);
}
