// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// gainmap.c - gain-mapped HDR photos (Ultra HDR JPEG). See gainmap.h.
//
// Finding the gain map: the primary JPEG's end (its markers, then its entropy-coded data to EOI), then the directory
// in its XMP (Container:Directory, each Container:Item's Item:Semantic, Item:Length and Item:Padding): "summing the
// length of the primary image encoding, the Item:Length values of the preceding secondary media item resources,
// and all preceding Item:Padding values". Without a directory, the Multi-Picture Format APP2 ("MPF\0", a TIFF-style
// header and the MP Index IFD whose MP Entry tag 0xB002 lists each image's attributes, size and offset, offsets
// from the MP header's start, the primary's 0): the entry typed as a gain map (0x050000), else the second. The
// gain map JPEG is checked to start with SOI there either way.
//
// The XMP is read as text: the prefixes bound to the namespaces (xmlns:prefix="uri"), each field as an attribute
// (prefix:Name="value"), an element (<prefix:Name>value</prefix:Name>) or an ordered array of one or three values
// (<rdf:Seq><rdf:li>value</rdf:li>...).
#include "gainmap.h"
#include "jpeg.h"

#define NS_HDRGM "http://ns.adobe.com/hdr-gain-map/1.0/"
#define NS_CONTAINER "http://ns.google.com/photos/1.0/container/"
#define NS_ITEM "http://ns.google.com/photos/1.0/container/item/"

void gainmap_free(GainMap *gm)
{
    rt_free(gm->pixels);
    memset(gm, 0, sizeof(*gm));
}

// ---------------------------------------------------------------------------
// JPEG markers

// The JPEG at d: its length to EOI (0 if it doesn't hold together), its XMP and MPF APP segments' bodies
typedef struct Segs {
    const uint8_t *xmp;
    size_t xmp_len;
    const uint8_t *mpf; // from the MP header (after "MPF\0")
    size_t mpf_len;
} Segs;

// (headers_only: stop at the first SOS, returning its offset)
static size_t jpeg_walk(const uint8_t *d, size_t n, Segs *s, bool headers_only)
{
    memset(s, 0, sizeof(*s));
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return 0;
    size_t i = 2;
    while (i + 2 <= n) {
        if (d[i] != 0xFF) { // (stray bytes between segments)
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xFF) { // fill
            i++;
            continue;
        }
        if (m == 0xD9)
            return i + 2;
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        if (i + 4 > n)
            return 0;
        size_t len = (size_t)d[i + 2] << 8 | d[i + 3];
        if (len < 2 || i + 2 + len > n)
            return 0;
        const uint8_t *body = d + i + 4;
        size_t blen = len - 2;
        if (m == 0xE1 && blen > 29 && !memcmp(body, "http://ns.adobe.com/xap/1.0/\0", 29) && !s->xmp)
            s->xmp = body + 29, s->xmp_len = blen - 29;
        if (m == 0xE2 && blen > 4 && !memcmp(body, "MPF\0", 4) && !s->mpf)
            s->mpf = body + 4, s->mpf_len = blen - 4;
        if (m == 0xDA && headers_only)
            return i;
        i += 2 + len;
        if (m == 0xDA) // entropy-coded data: to the next marker that isn't a stuffed zero or a restart
            while (i + 1 < n && !(d[i] == 0xFF && d[i + 1] != 0 && d[i + 1] != 0xFF && (d[i + 1] < 0xD0 || d[i + 1] > 0xD7)))
                i++;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// XMP as text

static bool is_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// The first occurrence of the n bytes of s in [p, end), NULL if none
static const uint8_t *find(const uint8_t *p, const uint8_t *end, const char *s, size_t n)
{
    for (; p + n <= end; p++)
        if (*p == (uint8_t)s[0] && !memcmp(p, s, n))
            return p;
    return NULL;
}

// The prefix bound to uri (xmlns:prefix="uri"), into out; false if none
static bool prefix_of(const uint8_t *x, const uint8_t *end, const char *uri, char *out, size_t cap)
{
    size_t ulen = rt_strlen(uri);
    for (const uint8_t *p = x; (p = find(p, end, "xmlns:", 6)) != NULL; p += 6) {
        const uint8_t *q = p + 6, *name = q;
        while (q < end && *q != '=' && !is_space(*q))
            q++;
        size_t nlen = (size_t)(q - name);
        while (q < end && (is_space(*q) || *q == '='))
            q++;
        if (q >= end || (*q != '"' && *q != '\''))
            continue;
        uint8_t quote = *q++;
        if ((size_t)(end - q) > ulen && !memcmp(q, uri, ulen) && q[ulen] == quote && nlen && nlen < cap) {
            memcpy(out, name, nlen);
            out[nlen] = 0;
            return true;
        }
    }
    return false;
}

static bool name_char(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
}

// "prefix:name" at p, as a whole name (not the start or end of a longer one)
static bool is_name_at(const uint8_t *x, const uint8_t *p, const uint8_t *end, const char *qname, size_t qlen)
{
    return p + qlen <= end && !memcmp(p, qname, qlen) && (p == x || !name_char(p[-1])) && (p + qlen == end || !name_char(p[qlen]));
}

// A field's text: an attribute's value, or an element's content (up to its end tag); its bounds into *v, *vend
static bool field(const uint8_t *x, const uint8_t *end, const char *prefix, const char *name, const uint8_t **v,
                  const uint8_t **vend)
{
    char q[96];
    rt_snprintf(q, sizeof(q), "%s:%s", prefix, name);
    size_t qlen = rt_strlen(q);
    for (const uint8_t *p = x; (p = find(p, end, q, qlen)) != NULL; p += qlen) {
        if (!is_name_at(x, p, end, q, qlen))
            continue;
        if (p > x && p[-1] == '<') { // an element: its content to </prefix:name>
            const uint8_t *c = p + qlen;
            while (c < end && *c != '>')
                c++;
            if (c >= end || c[-1] == '/')
                continue;
            c++;
            for (const uint8_t *e = c; (e = find(e, end, q, qlen)) != NULL; e += qlen)
                if (e >= c + 2 && e[-1] == '/' && e[-2] == '<') {
                    *v = c, *vend = e - 2;
                    return true;
                }
            continue;
        }
        if (p > x && p[-1] == '/') // (an end tag)
            continue;
        const uint8_t *c = p + qlen;
        while (c < end && is_space(*c))
            c++;
        if (c >= end || *c != '=')
            continue;
        c++;
        while (c < end && is_space(*c))
            c++;
        if (c >= end || (*c != '"' && *c != '\''))
            continue;
        uint8_t quote = *c++;
        const uint8_t *e = c;
        while (e < end && *e != quote)
            e++;
        if (e >= end)
            return false;
        *v = c, *vend = e;
        return true;
    }
    return false;
}

// A real number (XMP's Real: decimal, optional sign, fraction and exponent), the whole of [p, end) bar whitespace
static bool parse_real(const uint8_t *p, const uint8_t *end, float *out)
{
    while (p < end && is_space(*p))
        p++;
    while (end > p && is_space(end[-1]))
        end--;
    double v = 0, scale = 1;
    bool neg = false, digits = false;
    if (p < end && (*p == '-' || *p == '+'))
        neg = *p++ == '-';
    while (p < end && *p >= '0' && *p <= '9')
        v = v * 10 + (*p++ - '0'), digits = true;
    if (p < end && *p == '.') {
        p++;
        while (p < end && *p >= '0' && *p <= '9')
            v += (*p++ - '0') * (scale /= 10), digits = true;
    }
    if (digits && p < end && (*p == 'e' || *p == 'E')) {
        p++;
        bool eneg = false;
        int ex = 0;
        if (p < end && (*p == '-' || *p == '+'))
            eneg = *p++ == '-';
        if (p >= end || *p < '0' || *p > '9')
            return false;
        while (p < end && *p >= '0' && *p <= '9' && ex < 1000)
            ex = ex * 10 + (*p++ - '0');
        v *= rt_pow(10.0, eneg ? -ex : ex);
    }
    if (!digits || p != end)
        return false;
    *out = (float)(neg ? -v : v);
    return true;
}

// A Real field, or an ordered array of them (rdf:Seq of rdf:li): its values (up to max) and how many; 0 if absent,
// -1 if there but not numbers
static int reals(const uint8_t *x, const uint8_t *end, const char *prefix, const char *name, float *out, int max)
{
    const uint8_t *v, *ve;
    if (!field(x, end, prefix, name, &v, &ve))
        return 0;
    if (parse_real(v, ve, &out[0]))
        return 1;
    int n = 0; // an array: each <...:li ...>value</...:li>
    for (const uint8_t *p = v; (p = find(p, ve, ":li", 3)) != NULL; p += 3) {
        if (p[3] != '>' && !is_space(p[3]))
            continue;
        const uint8_t *s = p;
        while (s > v && s[-1] != '<' && name_char(s[-1]))
            s--;
        if (s == v || s[-1] != '<')
            continue; // (an end tag, or not a tag)
        const uint8_t *c = p + 3;
        while (c < ve && *c != '>')
            c++;
        if (c >= ve)
            return -1;
        const uint8_t *e = ++c;
        while (e < ve && *e != '<')
            e++;
        if (n >= max || !parse_real(c, e, &out[n]))
            return -1;
        n++;
    }
    return n ? n : -1;
}

static bool text_is(const uint8_t *v, const uint8_t *ve, const char *s)
{
    while (v < ve && is_space(*v))
        v++;
    while (ve > v && is_space(ve[-1]))
        ve--;
    size_t n = rt_strlen(s);
    if ((size_t)(ve - v) != n)
        return false;
    for (size_t i = 0; i < n; i++) {
        uint8_t a = v[i], b = (uint8_t)s[i];
        if ((a | 0x20) != (b | 0x20))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Locating the gain map

// By the primary's directory: the GainMap item's offset and length (false if it says nothing of one)
static bool from_directory(const uint8_t *x, size_t n, size_t primary_len, size_t *off, size_t *len)
{
    const uint8_t *end = x + n;
    char pc[32], pi[32];
    if (!prefix_of(x, end, NS_CONTAINER, pc, sizeof(pc)) || !prefix_of(x, end, NS_ITEM, pi, sizeof(pi)))
        return false;
    char tag[48];
    rt_snprintf(tag, sizeof(tag), "<%s:Item", pc);
    size_t tlen = rt_strlen(tag);
    uint64_t at = primary_len;
    bool first = true;
    for (const uint8_t *p = x; (p = find(p, end, tag, tlen)) != NULL;) {
        if (p + tlen < end && name_char(p[tlen])) { // (another name that starts so)
            p += tlen;
            continue;
        }
        const uint8_t *next = find(p + tlen, end, tag, tlen);
        const uint8_t *stop = next ? next : end, *v, *ve;
        float length = 0, padding = 0;
        bool gain = field(p, stop, pi, "Semantic", &v, &ve) && text_is(v, ve, "GainMap");
        if (field(p, stop, pi, "Length", &v, &ve) && !parse_real(v, ve, &length))
            return false;
        if (field(p, stop, pi, "Padding", &v, &ve) && !parse_real(v, ve, &padding))
            return false;
        if (length < 0 || padding < 0)
            return false;
        if (gain && !first) {
            *off = (size_t)at, *len = (size_t)length;
            return length > 0;
        }
        if (!first)
            at += (uint64_t)length;
        at += (uint64_t)padding;
        first = false;
        p = stop;
    }
    return false;
}

static uint32_t rd(const uint8_t *p, int n, bool be)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v |= (uint32_t)p[be ? i : n - 1 - i] << (8 * (n - 1 - i));
    return v;
}

// By the Multi-Picture Format's MP Entries: the gain map's offset (in the file) and length
static bool from_mpf(const uint8_t *file, size_t n, const uint8_t *h, size_t hlen, size_t *off, size_t *len)
{
    if (hlen < 8 || !((h[0] == 'I' && h[1] == 'I') || (h[0] == 'M' && h[1] == 'M')))
        return false;
    bool be = h[0] == 'M';
    uint32_t ifd = rd(h + 4, 4, be);
    if (ifd > hlen - 2)
        return false;
    uint32_t count = rd(h + ifd, 2, be);
    for (uint32_t k = 0; k < count && ifd + 2 + 12 * (k + 1) <= hlen; k++) {
        const uint8_t *e = h + ifd + 2 + 12 * k;
        if (rd(e, 2, be) != 0xB002)
            continue;
        uint32_t bytes = rd(e + 4, 4, be), at = rd(e + 8, 4, be);
        if (bytes < 32 || at > hlen || bytes > hlen - at)
            return false;
        size_t entries = bytes / 16, pick = 0;
        for (size_t i = 1; i < entries; i++) // the gain map's (type 0x050000), else the second image
            if ((rd(h + at + 16 * i, 4, be) & 0xFFFFFF) == 0x050000) {
                pick = i;
                break;
            }
        if (!pick)
            pick = 1;
        const uint8_t *me = h + at + 16 * pick;
        size_t size = rd(me + 4, 4, be), o = rd(me + 8, 4, be);
        size_t abs = (size_t)(h - file) + o; // (from the MP header's start)
        if (!size || abs >= n || size > n - abs)
            return false;
        *off = abs, *len = size;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------

static int ignore(char *why, size_t whycap, const char *s)
{
    rt_strcpy(why, whycap, s);
    return -1;
}

// A per-channel field: one value (for all) or three; def where it may be left out (has_def), else it's required
static bool channel_field(const uint8_t *x, const uint8_t *end, const char *prefix, const char *name, bool has_def,
                         float def, float out[3])
{
    float v[3];
    int n = reals(x, end, prefix, name, v, 3);
    if (n == 0 && has_def) {
        out[0] = out[1] = out[2] = def;
        return true;
    }
    if (n == 1) {
        out[0] = out[1] = out[2] = v[0];
        return true;
    }
    if (n == 3) {
        memcpy(out, v, sizeof(v));
        return true;
    }
    return false;
}

// The hdrgm metadata in the XMP [x, end) (a gain map's): -1 (with why) if it's invalid, 0 if there is none
static int metadata(const uint8_t *x, const uint8_t *end, GainMap *gm, char *why, size_t whycap)
{
    char p[32];
    const uint8_t *v, *ve;
    if (!x || !prefix_of(x, end, NS_HDRGM, p, sizeof(p)) || !field(x, end, p, "Version", &v, &ve))
        return 0;
    if (!text_is(v, ve, "1.0"))
        return ignore(why, whycap, "an hdrgm:Version other than 1.0");
    if (!channel_field(x, end, p, "GainMapMin", true, 0, gm->min) || !channel_field(x, end, p, "GainMapMax", false, 0, gm->max))
        return ignore(why, whycap, "GainMapMin or GainMapMax missing or not one or three numbers");
    if (!channel_field(x, end, p, "Gamma", true, 1, gm->gamma))
        return ignore(why, whycap, "a Gamma that isn't one or three numbers");
    if (!channel_field(x, end, p, "OffsetSDR", true, 1.0f / 64, gm->offset_sdr) ||
        !channel_field(x, end, p, "OffsetHDR", true, 1.0f / 64, gm->offset_hdr))
        return ignore(why, whycap, "an OffsetSDR or OffsetHDR that isn't one or three numbers");
    float cmin = 0, cmax = 0;
    int a = reals(x, end, p, "HDRCapacityMin", &cmin, 1), b = reals(x, end, p, "HDRCapacityMax", &cmax, 1);
    if (a < 0 || b != 1)
        return ignore(why, whycap, "HDRCapacityMax missing, or HDRCapacityMin or Max not a number");
    gm->cap_min = cmin, gm->cap_max = cmax;
    gm->base_is_hdr = field(x, end, p, "BaseRenditionIsHDR", &v, &ve) && text_is(v, ve, "True");
    if (field(x, end, p, "BaseRenditionIsHDR", &v, &ve) && !text_is(v, ve, "True") && !text_is(v, ve, "False"))
        return ignore(why, whycap, "a BaseRenditionIsHDR that isn't True or False");
    for (int c = 0; c < 3; c++) {
        if (gm->max[c] < gm->min[c])
            return ignore(why, whycap, "GainMapMax below GainMapMin");
        if (!(gm->gamma[c] > 0))
            return ignore(why, whycap, "a Gamma of 0 or less");
        if (gm->offset_sdr[c] < 0 || gm->offset_hdr[c] < 0)
            return ignore(why, whycap, "a negative OffsetSDR or OffsetHDR");
    }
    if (gm->cap_min < 0 || !(gm->cap_max > gm->cap_min))
        return ignore(why, whycap, "HDRCapacityMin below 0, or HDRCapacityMax not above it");
    return 1;
}

int gainmap_jpeg(const uint8_t *data, size_t size, GainMap *gm, char *why, size_t whycap)
{
    memset(gm, 0, sizeof(*gm));
    why[0] = 0;
    Segs prim;
    if (!jpeg_walk(data, size, &prim, true) || !prim.xmp)
        return 0;
    const uint8_t *px = prim.xmp, *pend = prim.xmp + prim.xmp_len, *v, *ve;
    char p[32];
    if (!prefix_of(px, pend, NS_HDRGM, p, sizeof(p)) || !field(px, pend, p, "Version", &v, &ve))
        return 0; // (not an Ultra HDR picture)
    if (!text_is(v, ve, "1.0")) // ("The XMP packet shall define hdrgm:Version="1.0"")
        return ignore(why, whycap, "the picture's hdrgm:Version isn't 1.0");
    size_t plen = jpeg_walk(data, size, &prim, false);
    if (!plen || plen >= size)
        return ignore(why, whycap, "nothing after the picture: no gain map");
    size_t off = 0, len = 0;
    bool found = from_directory(px, prim.xmp_len, plen, &off, &len) && off < size && len <= size - off && len >= 4 &&
                 data[off] == 0xFF && data[off + 1] == 0xD8;
    if (!found && prim.mpf)
        found = from_mpf(data, size, prim.mpf, prim.mpf_len, &off, &len) && data[off] == 0xFF && data[off + 1] == 0xD8;
    if (!found)
        return ignore(why, whycap, "its gain map isn't where its directory or MPF says");
    Segs sec;
    size_t glen = jpeg_walk(data + off, len, &sec, false);
    if (!glen)
        return ignore(why, whycap, "its gain map isn't a whole JPEG");
    int r = metadata(sec.xmp, sec.xmp + sec.xmp_len, gm, why, whycap);
    if (r == 0) // (the metadata in the primary's XMP instead)
        r = metadata(px, pend, gm, why, whycap);
    if (r == 0)
        return ignore(why, whycap, "no gain map metadata (hdrgm) with the gain map");
    if (r < 0)
        return -1;
    JpegImage im;
    char err[96];
    if (!jpeg_decode(data + off, glen, &im, err, sizeof(err))) {
        rt_snprintf(why, whycap, "its gain map won't decode (%s)", err);
        return -1;
    }
    if (im.components != 1 && im.components != 3) {
        jpeg_free(&im);
        return ignore(why, whycap, "a gain map of neither 1 nor 3 channels");
    }
    gm->pixels = im.pixels; // (taken over)
    gm->width = im.width, gm->height = im.height;
    gm->channels = im.components;
    im.pixels = NULL;
    jpeg_free(&im);
    return 1;
}

float gainmap_weight(const GainMap *gm, float headroom)
{
    float boost = headroom > 1 ? (float)rt_log2(headroom) : 0;
    float w = (boost - gm->cap_min) / (gm->cap_max - gm->cap_min);
    w = RT_CLAMP(w, 0.0f, 1.0f);
    return gm->base_is_hdr ? 1 - w : w;
}

float gainmap_factor(const GainMap *gm, int c, float v, float w)
{
    float r = RT_CLAMP(v / 255.0f, 0.0f, 1.0f);
    float lr = gm->gamma[c] == 1 ? r : r > 0 ? (float)rt_pow(r, 1.0 / gm->gamma[c]) : 0;
    float boost = gm->min[c] * (1 - lr) + gm->max[c] * lr;
    return (float)rt_exp2(boost * w);
}
