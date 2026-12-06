// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// subs.c - subtitle files and tracks, as ASS events. See subs.h.
//
// Text: a file's bytes are UTF-8 or UTF-16 by their byte order mark, else
// UTF-8 when they are valid as that, else the system's ANSI code page (old
// SRT files). Formats:
//   SRT     a number, "00:00:01,000 --> 00:00:04,000", text lines, a blank
//           line; <b> <i> <u> <s> <font color face> become override blocks,
//           and {\an8}-style blocks some files carry stay as they are.
//   ASS/SSA [Script Info] (PlayResX/Y, WrapStyle, ScaledBorderAndShadow),
//           [V4+ Styles] or SSA's [V4 Styles] and [Events], each read by its
//           Format line. SSA's alignments (1-3, +4 top, +8 middle) are
//           turned into ASS's number-pad ones.
//   WebVTT  "WEBVTT", cues of an optional name, "00:01.000 --> 00:04.000"
//           with settings (a line near the top puts the cue at the top),
//           text with <b> <i> <u> (other tags dropped) and entities.
//   Matroska's S_TEXT/UTF8 (SRT's text), S_TEXT/ASS and SSA (the header in
//           CodecPrivate, each Block an event's fields from ReadOrder on,
//           its times the Block's), S_TEXT/WEBVTT (a cue's text).
//   MP4's   tx3g (3GPP TS 26.245: a 16-bit length, the text, then boxes;
//           styl's runs of bold, italic, underline and colour), wvtt
//           (ISO/IEC 14496-30: vttc boxes with payl text and sttg settings).
//   Pictures: DVD subpicture units (tracks of DVD-Video, MPEG program streams
//           and Matroska's S_VOBSUB, the .idx's setup in CodecPrivate; VobSub
//           files: the .idx's size, palette, delays and a language's
//           timestamps with where each unit is in the .sub, a program stream)
//           and PGS segments (Matroska's S_HDMV/PGS, transport streams, .sup
//           files: "PG", its times (4+4) and a segment, again and again).
#include "subs.h"
#include "demux.h"

#define PREROLL (10 * HNS_PER_SEC) // a track is read from this long before where playback goes to
#define AHEAD (20 * HNS_PER_SEC)   // and this far ahead of it
#define NO_DURATION (4 * HNS_PER_SEC) // a Matroska text Block that doesn't say how long it lasts
#define MAX_FILE (64u << 20)
#define OPEN_LEN (30 * HNS_PER_SEC) // the longest a picture whose end isn't known lasts
#define MAX_STYLES 512

struct Subs {
    SRWLOCK lock;
    SubScript script;
    SubEvent **ev; // sorted by start, then order
    int n, cap;
    int64_t max_len; // the longest event
    char format[16];
    int next_order;
    // Matroska's ASS packets: their fields
    int nfields;
    uint8_t fields[24];
    // pictures
    SpuSetup spu;
    Pgs *pgs;
    // a track
    Demux *dmx;
    uint32_t codec;
    HANDLE thread, wake;
    volatile LONG quit;
    volatile LONGLONG pos, signalled;
};

// ---------------------------------------------------------------------------
// Text

typedef struct WBuf {
    wchar_t *p;
    int n, cap;
} WBuf;

static bool wb_grow(WBuf *b, int more)
{
    if (b->n + more + 1 <= b->cap)
        return true;
    int cap = (b->n + more + 1) * 2 + 64;
    wchar_t *q = rt_realloc(b->p, (size_t)cap * sizeof(wchar_t));
    if (!q)
        return false;
    b->p = q;
    b->cap = cap;
    return true;
}

static void wb_putn(WBuf *b, const wchar_t *s, int n)
{
    if (n <= 0 || !wb_grow(b, n))
        return;
    memcpy(b->p + b->n, s, (size_t)n * sizeof(wchar_t));
    b->n += n;
    b->p[b->n] = 0;
}

static void wb_put(WBuf *b, const wchar_t *s)
{
    wb_putn(b, s, (int)rt_wcslen(s));
}

static void wb_putc(WBuf *b, wchar_t c)
{
    wb_putn(b, &c, 1);
}

static void wb_printf(WBuf *b, const char *fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
static void wb_printf(WBuf *b, const char *fmt, ...)
{
    char buf[256];
    wchar_t w[256];
    va_list ap;
    va_start(ap, fmt);
    rt_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    rt_utf8_to_wide(buf, w, (int)RT_COUNTOF(w));
    wb_put(b, w);
}

static wchar_t lower(wchar_t c)
{
    return c >= 'A' && c <= 'Z' ? (wchar_t)(c + 32) : c;
}

static int strcmp_ci_ascii(const char *a, const char *b)
{
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b))
        a++, b++;
    return (int)lower((unsigned char)*a) - (int)lower((unsigned char)*b);
}

static int wcscmp_simple(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (int)*a - (int)*b;
}

// Whether s (n characters) starts with the ASCII word w, ignoring case.
static bool starts_ci(const wchar_t *s, int n, const char *w)
{
    int i = 0;
    for (; w[i]; i++)
        if (i >= n || lower(s[i]) != lower((unsigned char)w[i]))
            return false;
    return true;
}

static bool eq_ci(const wchar_t *s, int n, const char *w)
{
    return (int)rt_strlen(w) == n && starts_ci(s, n, w);
}

static bool is_space(wchar_t c)
{
    return c == ' ' || c == '\t' || c == 0xfeff;
}

static void trim(const wchar_t **s, int *n)
{
    while (*n > 0 && is_space(**s))
        (*s)++, (*n)--;
    while (*n > 0 && (is_space((*s)[*n - 1]) || (*s)[*n - 1] == '\r'))
        (*n)--;
}

// Bytes to text: by the byte order mark, else UTF-8 if valid, else the ANSI code page.
static wchar_t *decode_text(const uint8_t *d, uint32_t n, int *len)
{
    wchar_t *w = NULL;
    int m = 0;
    if (n >= 2 && ((d[0] == 0xff && d[1] == 0xfe) || (d[0] == 0xfe && d[1] == 0xff))) {
        bool be = d[0] == 0xfe;
        m = (int)((n - 2) / 2);
        if (!(w = rt_alloc(((size_t)m + 1) * sizeof(wchar_t))))
            return NULL;
        for (int i = 0; i < m; i++)
            w[i] = be ? (wchar_t)(d[2 + 2 * i] << 8 | d[3 + 2 * i]) : (wchar_t)(d[2 + 2 * i] | d[3 + 2 * i] << 8);
    } else {
        if (n >= 3 && d[0] == 0xef && d[1] == 0xbb && d[2] == 0xbf)
            d += 3, n -= 3;
        UINT cp = CP_UTF8;
        m = n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)d, (int)n, NULL, 0) : 0;
        if (n && !m) {
            cp = CP_ACP;
            m = MultiByteToWideChar(CP_ACP, 0, (const char *)d, (int)n, NULL, 0);
        }
        if (!(w = rt_alloc(((size_t)m + 1) * sizeof(wchar_t))))
            return NULL;
        if (m)
            MultiByteToWideChar(cp, 0, (const char *)d, (int)n, w, m);
    }
    w[m] = 0;
    *len = m;
    return w;
}

// The next line of [*at, n): its start and length (without the line break).
static bool next_line(const wchar_t *t, int n, int *at, const wchar_t **line, int *len)
{
    if (*at >= n)
        return false;
    int a = *at, b = a;
    while (b < n && t[b] != '\n' && t[b] != '\r')
        b++;
    *line = t + a;
    *len = b - a;
    if (b < n && t[b] == '\r')
        b++;
    if (b < n && t[b] == '\n')
        b++;
    *at = b;
    return true;
}

static int64_t parse_int(const wchar_t **s, const wchar_t *end, bool *any)
{
    int64_t v = 0;
    *any = false;
    while (*s < end && **s >= '0' && **s <= '9') {
        v = v * 10 + (**s - '0');
        (*s)++;
        *any = true;
    }
    return v;
}

// [h:]mm:ss[.,]fff or h:mm:ss.cc; false if it isn't a time.
static bool parse_time(const wchar_t **s, const wchar_t *end, int64_t *out)
{
    while (*s < end && is_space(**s))
        (*s)++;
    int64_t part[3];
    int np = 0;
    bool any;
    for (;;) {
        int64_t v = parse_int(s, end, &any);
        if (!any || np == 3)
            return false;
        part[np++] = v;
        if (*s < end && **s == ':')
            (*s)++;
        else
            break;
    }
    if (np < 2)
        return false;
    int64_t t = 0;
    for (int i = 0; i < np; i++)
        t = t * 60 + part[i];
    t *= HNS_PER_SEC;
    if (*s < end && (**s == '.' || **s == ',')) {
        (*s)++;
        int64_t scale = HNS_PER_SEC / 10;
        while (*s < end && **s >= '0' && **s <= '9') {
            t += (**s - '0') * scale;
            scale /= 10;
            (*s)++;
        }
    }
    *out = t;
    return true;
}

// A colour as ASS writes it: &HAABBGGRR& (hex), or as SSA may, in decimal.
static uint32_t parse_color(const wchar_t *s, int n)
{
    trim(&s, &n);
    bool hex = false;
    if (n && *s == '&')
        s++, n--;
    if (n && (*s == 'H' || *s == 'h'))
        s++, n--, hex = true;
    uint32_t v = 0;
    bool neg = !hex && n && *s == '-';
    if (neg)
        s++, n--;
    for (; n > 0; s++, n--) {
        wchar_t c = *s;
        int d = c >= '0' && c <= '9' ? c - '0' : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10 : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            break;
        v = v * (hex ? 16 : 10) + (uint32_t)d;
    }
    return neg ? (uint32_t)-(int32_t)v : v;
}

static double parse_num(const wchar_t *s, int n)
{
    trim(&s, &n);
    bool neg = n && *s == '-';
    if (n && (*s == '-' || *s == '+'))
        s++, n--;
    double v = 0, scale = 0;
    for (; n > 0; s++, n--) {
        if (*s >= '0' && *s <= '9') {
            if (scale) {
                v += (*s - '0') * scale;
                scale /= 10;
            } else {
                v = v * 10 + (*s - '0');
            }
        } else if (*s == '.' && !scale) {
            scale = 0.1;
        } else {
            break;
        }
    }
    return neg ? -v : v;
}

// ---------------------------------------------------------------------------
// Events

static void set_default_style(SubStyle *st)
{
    memset(st, 0, sizeof(*st));
    rt_strcpy(st->name, sizeof(st->name), "Default");
    memcpy(st->font, L"Arial", sizeof(L"Arial"));
    st->size = 20;
    st->color[0] = 0x00ffffff;
    st->color[1] = 0x0000ffff;
    st->color[2] = 0x00000000;
    st->color[3] = 0x80000000;
    st->weight = 400;
    st->scale_x = st->scale_y = 100;
    st->border_style = 1;
    st->outline = 2;
    st->shadow = 2;
    st->align = 2;
    st->margin_l = st->margin_r = st->margin_v = 10;
}

// SRT, WebVTT and timed text: our look, on a 720-line canvas (the width
// follows the picture's shape when drawn).
static void plain_script(Subs *s)
{
    SubScript *sc = &s->script;
    sc->plain = true;
    sc->play_x = 1280;
    sc->play_y = 720;
    sc->scaled_border = true;
    sc->wrap_style = 0;
    sc->styles = rt_alloc(sizeof(SubStyle));
    sc->nstyles = sc->styles ? 1 : 0;
    if (sc->styles) {
        SubStyle *st = sc->styles;
        set_default_style(st);
        memcpy(st->font, L"Segoe UI", sizeof(L"Segoe UI"));
        st->size = 46;
        st->weight = 600;
        st->outline = 2.4f;
        st->shadow = 1.2f;
        st->color[3] = 0x60000000;
        st->margin_l = st->margin_r = 60;
        st->margin_v = 34;
    }
}

static int find_style(const SubScript *sc, const wchar_t *name, int n)
{
    trim(&name, &n);
    while (n && *name == '*') // VSFilter's leading asterisks
        name++, n--;
    char u[64];
    int k = WideCharToMultiByte(CP_UTF8, 0, name, n, u, (int)sizeof(u) - 1, NULL, NULL);
    u[RT_MAX(k, 0)] = 0;
    for (int i = 0; i < sc->nstyles; i++)
        if (!strcmp_ci_ascii(sc->styles[i].name, u))
            return i;
    return 0;
}

// Adds an event in order; false if it is one the track had already given.
static void free_event_data(SubEvent *e)
{
    rt_free(e->text);
    if (e->image) {
        subimage_free(e->image);
        rt_free(e->image);
    }
}

static bool add_event(Subs *s, SubEvent *e)
{
    if (e->end <= e->start || (!e->text && !e->image)) {
        free_event_data(e);
        return false;
    }
    AcquireSRWLockExclusive(&s->lock);
    int lo = 0, hi = s->n; // the first after it
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        const SubEvent *m = s->ev[mid];
        if (m->start < e->start || (m->start == e->start && m->order <= e->order))
            lo = mid + 1;
        else
            hi = mid;
    }
    for (int i = lo - 1; i >= 0 && s->ev[i]->start == e->start; i--) {
        const SubEvent *m = s->ev[i];
        bool same = e->image ? m->image && m->image->hash == e->image->hash // (read again after a seek)
                  : !m->image && m->order == e->order && m->end == e->end;
        if (same || (!e->image && !m->image && m->end == e->end && m->layer == e->layer && m->style == e->style &&
                     !wcscmp_simple(m->text, e->text))) {
            ReleaseSRWLockExclusive(&s->lock);
            free_event_data(e);
            return false;
        }
    }
    SubEvent *copy = NULL;
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 256;
        SubEvent **bigger = rt_realloc(s->ev, (size_t)cap * sizeof(*bigger));
        if (bigger) {
            s->ev = bigger;
            s->cap = cap;
        }
    }
    if (s->n < s->cap && (copy = rt_alloc(sizeof(*copy)))) {
        *copy = *e;
        memmove(s->ev + lo + 1, s->ev + lo, (size_t)(s->n - lo) * sizeof(*s->ev));
        s->ev[lo] = copy;
        s->n++;
        s->max_len = RT_MAX(s->max_len, e->end - e->start);
    }
    if (copy && copy->image && lo + 1 < s->n && s->ev[lo + 1]->image && s->ev[lo + 1]->start < copy->end)
        copy->end = s->ev[lo + 1]->start; // (the next picture read before it: it takes over)
    ReleaseSRWLockExclusive(&s->lock);
    if (!copy)
        free_event_data(e);
    return copy != NULL;
}

// Picture streams show one picture at a time: those showing at t end there.
static void cut_pictures(Subs *s, int64_t t)
{
    AcquireSRWLockExclusive(&s->lock);
    for (int i = s->n - 1; i >= 0 && s->ev[i]->start >= t - s->max_len; i--) {
        SubEvent *e = s->ev[i];
        if (e->image && e->start < t && e->end > t)
            e->end = t;
    }
    ReleaseSRWLockExclusive(&s->lock);
}

static void add_picture(Subs *s, SubImage *img, int64_t start, int64_t end, int canvas_w, int canvas_h, bool forced)
{
    SubImage *keep = rt_alloc(sizeof(*keep));
    if (!keep) {
        subimage_free(img);
        return;
    }
    *keep = *img;
    cut_pictures(s, start);
    SubEvent e = { 0 };
    e.start = start;
    e.end = end > start ? end : start + OPEN_LEN;
    e.open_end = end <= start;
    e.order = s->next_order++;
    e.image = keep;
    e.canvas_w = canvas_w;
    e.canvas_h = canvas_h;
    e.forced = forced;
    add_event(s, &e);
}

// A DVD subpicture unit at time pts
static void add_spu(Subs *s, const uint8_t *d, uint32_t n, int64_t pts)
{
    SubImage img;
    int64_t start, stop;
    bool forced;
    if (!spu_decode(&s->spu, d, n, &img, &start, &stop, &forced)) {
        if (n >= 4) // a unit that only takes the picture away
            cut_pictures(s, pts + start);
        return;
    }
    int cw = s->spu.width, ch = s->spu.height;
    if (cw <= 0 || ch <= 0) // not said: DVD's frame, PAL's when the picture reaches below NTSC's
        cw = 720, ch = img.y + img.h > 480 ? 576 : 480;
    add_picture(s, &img, pts + start, stop >= 0 ? pts + stop : 0, cw, ch, forced);
}

// PGS segments (type, length, body; one after another) at time pts
static void add_pgs(Subs *s, const uint8_t *d, uint32_t n, int64_t pts)
{
    for (uint32_t at = 0; at + 3 <= n;) {
        uint32_t len = (uint32_t)(d[at + 1] << 8 | d[at + 2]);
        if (len > n - at - 3)
            break;
        SubImage img;
        int cw = 0, ch = 0;
        int64_t when = pts;
        int r = pgs_segment(s->pgs, d[at], d + at + 3, len, pts, &img, &cw, &ch, &when);
        if (r == PGS_SHOW)
            add_picture(s, &img, when, 0, cw > 0 ? cw : 1920, ch > 0 ? ch : 1080, false);
        else if (r == PGS_CLEAR)
            cut_pictures(s, when);
        at += 3 + len;
    }
}

// ---------------------------------------------------------------------------
// SRT and WebVTT text into ASS text

static void put_bgr(WBuf *o, const char *tag, uint32_t rgb)
{
    wb_printf(o, "{\\%s&H%02X%02X%02X&}", tag, (unsigned)(rgb & 255), (unsigned)(rgb >> 8 & 255), (unsigned)(rgb >> 16 & 255));
}

// A colour as HTML may give it: #rrggbb, #rgb or a few names. -1 if not one.
static int64_t html_color(const wchar_t *s, int n)
{
    trim(&s, &n);
    if (n && (*s == '"' || *s == '\''))
        s++, n--;
    while (n && (s[n - 1] == '"' || s[n - 1] == '\''))
        n--;
    static const struct { const char *name; uint32_t rgb; } names[] = {
        { "white", 0xffffff }, { "black", 0x000000 }, { "red", 0xff0000 }, { "green", 0x008000 }, { "lime", 0x00ff00 },
        { "blue", 0x0000ff }, { "yellow", 0xffff00 }, { "cyan", 0x00ffff }, { "aqua", 0x00ffff }, { "magenta", 0xff00ff },
        { "fuchsia", 0xff00ff }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xc0c0c0 }, { "orange", 0xffa500 },
    };
    for (size_t i = 0; i < RT_COUNTOF(names); i++)
        if (eq_ci(s, n, names[i].name))
            return names[i].rgb;
    if (n && *s == '#')
        s++, n--;
    if (n != 6 && n != 3)
        return -1;
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        wchar_t c = lower(s[i]);
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0)
            return -1;
        v = v << 4 | (uint32_t)d;
        if (n == 3)
            v = v << 4 | (uint32_t)d;
    }
    return v;
}

// An attribute's value inside a tag's text: name=value or name="value"
static bool tag_attr(const wchar_t *t, int n, const char *name, const wchar_t **v, int *vn)
{
    int len = (int)rt_strlen(name);
    for (int i = 0; i + len < n; i++) {
        if (!starts_ci(t + i, n - i, name) || (i && !is_space(t[i - 1])))
            continue;
        int j = i + len;
        while (j < n && is_space(t[j]))
            j++;
        if (j >= n || t[j] != '=')
            continue;
        j++;
        while (j < n && is_space(t[j]))
            j++;
        int a = j;
        if (j < n && (t[j] == '"' || t[j] == '\'')) {
            wchar_t q = t[j++];
            a = j;
            while (j < n && t[j] != q)
                j++;
        } else {
            while (j < n && !is_space(t[j]))
                j++;
        }
        *v = t + a;
        *vn = j - a;
        return true;
    }
    return false;
}

// SRT's text (or WebVTT's, vtt: its entities too, and its other tags dropped).
static void html_to_ass(const wchar_t *s, int n, bool vtt, WBuf *o)
{
    int fonts = 0;
    for (int i = 0; i < n; i++) {
        wchar_t c = s[i];
        if (c == '\r')
            continue;
        if (c == '\n') {
            while (o->n && o->p[o->n - 1] == ' ')
                o->n--;
            wb_put(o, L"\\N");
            continue;
        }
        if (c == '<') {
            int j = i + 1;
            while (j < n && s[j] != '>' && s[j] != '\n')
                j++;
            if (j < n && s[j] == '>') {
                const wchar_t *t = s + i + 1;
                int tn = j - i - 1;
                bool close = tn && t[0] == '/';
                const wchar_t *name = t + close;
                int nn = 0;
                while (nn < tn - close && !is_space(name[nn]) && name[nn] != '.')
                    nn++;
                if (eq_ci(name, nn, "b") || eq_ci(name, nn, "strong"))
                    wb_put(o, close ? L"{\\b0}" : L"{\\b1}");
                else if (eq_ci(name, nn, "i") || eq_ci(name, nn, "em"))
                    wb_put(o, close ? L"{\\i0}" : L"{\\i1}");
                else if (eq_ci(name, nn, "u"))
                    wb_put(o, close ? L"{\\u0}" : L"{\\u1}");
                else if (eq_ci(name, nn, "s"))
                    wb_put(o, close ? L"{\\s0}" : L"{\\s1}");
                else if (eq_ci(name, nn, "font") && !vtt) {
                    if (close) {
                        if (fonts > 0) {
                            fonts--;
                            wb_put(o, L"{\\c\\fn}");
                        }
                    } else {
                        const wchar_t *v;
                        int vn;
                        fonts++;
                        if (tag_attr(t, tn, "color", &v, &vn)) {
                            int64_t rgb = html_color(v, vn);
                            if (rgb >= 0)
                                put_bgr(o, "c", (uint32_t)rgb);
                        }
                        if (tag_attr(t, tn, "face", &v, &vn) && vn > 0 && vn < 60) {
                            wb_put(o, L"{\\fn");
                            wb_putn(o, v, vn);
                            wb_putc(o, '}');
                        }
                    }
                }
                // anything else (WebVTT's <c>, <v>, <lang>, <ruby>, timestamps) adds nothing
                i = j;
                continue;
            }
        }
        if (vtt && c == '&') {
            static const struct { const char *name; wchar_t c; } ents[] = {
                { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&nbsp;", 0xa0 }, { "&lrm;", 0x200e }, { "&rlm;", 0x200f },
                { "&quot;", '"' }, { "&apos;", '\'' },
            };
            bool done = false;
            for (size_t k = 0; k < RT_COUNTOF(ents) && !done; k++)
                if (starts_ci(s + i, n - i, ents[k].name)) {
                    if (ents[k].c == 0xa0)
                        wb_put(o, L"\\h");
                    else
                        wb_putc(o, ents[k].c);
                    i += (int)rt_strlen(ents[k].name) - 1;
                    done = true;
                }
            if (done)
                continue;
        }
        wb_putc(o, c);
    }
    while (o->n >= 2 && o->p[o->n - 2] == '\\' && o->p[o->n - 1] == 'N') // trailing line breaks
        o->n -= 2;
    if (o->p)
        o->p[o->n] = 0;
}

static wchar_t *text_event(const wchar_t *s, int n, bool vtt, const wchar_t *prefix)
{
    WBuf o = { 0 };
    if (prefix)
        wb_put(&o, prefix);
    html_to_ass(s, n, vtt, &o);
    if (!o.p)
        wb_grow(&o, 1);
    return o.p;
}

// ---------------------------------------------------------------------------
// SRT files

static bool has_arrow(const wchar_t *s, int n)
{
    for (int i = 0; i + 2 < n; i++)
        if (s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>')
            return true;
    return false;
}

static bool all_digits(const wchar_t *s, int n)
{
    trim(&s, &n);
    if (!n)
        return false;
    for (int i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9')
            return false;
    return true;
}

// "start --> end" and what follows it (WebVTT's settings)
static bool parse_timing(const wchar_t *s, int n, int64_t *a, int64_t *b, const wchar_t **rest, int *rest_n)
{
    const wchar_t *p = s, *end = s + n;
    if (!parse_time(&p, end, a))
        return false;
    while (p < end && (is_space(*p) || *p == '-'))
        p++;
    if (p >= end || *p != '>')
        return false;
    p++;
    if (!parse_time(&p, end, b))
        return false;
    if (rest) {
        *rest = p;
        *rest_n = (int)(end - p);
    }
    return true;
}

// WebVTT's settings: a line in the top half puts the cue at the top.
static const wchar_t *vtt_settings(const wchar_t *s, int n)
{
    for (int i = 0; i + 5 < n; i++) {
        if (!starts_ci(s + i, n - i, "line:") || (i && !is_space(s[i - 1])))
            continue;
        const wchar_t *v = s + i + 5;
        int vn = 0;
        while (i + 5 + vn < n && !is_space(v[vn]) && v[vn] != ',')
            vn++;
        double x = parse_num(v, vn);
        bool pct = vn && v[vn - 1] == '%';
        if ((pct && x < 50) || (!pct && x >= 0 && x < 8 && !(vn && v[0] == '-')))
            return L"{\\an8}";
        return NULL;
    }
    return NULL;
}

static void parse_srt(Subs *s, const wchar_t *t, int n)
{
    plain_script(s);
    rt_strcpy(s->format, sizeof(s->format), "SRT");
    int at = 0, len;
    const wchar_t *line;
    while (next_line(t, n, &at, &line, &len)) {
        int64_t a, b;
        if (!has_arrow(line, len) || !parse_timing(line, len, &a, &b, NULL, NULL))
            continue;
        WBuf text = { 0 };
        int save = at;
        bool first = true;
        while (next_line(t, n, &at, &line, &len)) {
            const wchar_t *l = line;
            int ln = len;
            trim(&l, &ln);
            if (!ln)
                break;
            if (all_digits(l, ln)) { // the next entry's number, after no blank line?
                int peek = at, pl;
                const wchar_t *pline;
                if (next_line(t, n, &peek, &pline, &pl) && has_arrow(pline, pl)) {
                    at = save;
                    break;
                }
            }
            if (has_arrow(l, ln) && parse_timing(l, ln, &(int64_t){ 0 }, &(int64_t){ 0 }, NULL, NULL)) {
                at = save; // the next entry's times
                break;
            }
            if (!first)
                wb_putc(&text, '\n');
            wb_putn(&text, line, len);
            first = false;
            save = at;
        }
        SubEvent e = { a, b, 0, 0, 0, 0, 0, s->next_order++, NULL };
        e.text = text_event(text.p ? text.p : L"", text.n, false, NULL);
        rt_free(text.p);
        add_event(s, &e);
    }
}

static void parse_vtt(Subs *s, const wchar_t *t, int n)
{
    plain_script(s);
    rt_strcpy(s->format, sizeof(s->format), "WebVTT");
    int at = 0, len;
    const wchar_t *line;
    next_line(t, n, &at, &line, &len); // WEBVTT
    while (next_line(t, n, &at, &line, &len)) {
        int64_t a, b;
        const wchar_t *rest;
        int rest_n;
        if (starts_ci(line, len, "NOTE") || starts_ci(line, len, "STYLE") || starts_ci(line, len, "REGION")) {
            while (next_line(t, n, &at, &line, &len) && len) // the block
                ;
            continue;
        }
        if (!has_arrow(line, len) || !parse_timing(line, len, &a, &b, &rest, &rest_n))
            continue; // a cue's name, or something else
        WBuf text = { 0 };
        bool first = true;
        while (next_line(t, n, &at, &line, &len)) {
            const wchar_t *l = line;
            int ln = len;
            trim(&l, &ln);
            if (!ln)
                break;
            if (!first)
                wb_putc(&text, '\n');
            wb_putn(&text, line, len);
            first = false;
        }
        SubEvent e = { a, b, 0, 0, 0, 0, 0, s->next_order++, NULL };
        e.text = text_event(text.p ? text.p : L"", text.n, true, vtt_settings(rest, rest_n));
        rt_free(text.p);
        add_event(s, &e);
    }
}

// ---------------------------------------------------------------------------
// ASS and SSA

enum { S_NAME = 1, S_FONT, S_SIZE, S_C1, S_C2, S_C3, S_C4, S_BOLD, S_ITALIC, S_UNDERLINE, S_STRIKE, S_SCALEX, S_SCALEY,
       S_SPACING, S_ANGLE, S_BORDERSTYLE, S_OUTLINE, S_SHADOW, S_ALIGN, S_ML, S_MR, S_MV, S_ENCODING, S_ALPHA };
enum { E_LAYER = 1, E_START, E_END, E_STYLE, E_NAME, E_ML, E_MR, E_MV, E_EFFECT, E_TEXT, E_ORDER };

static int style_field(const wchar_t *s, int n)
{
    static const struct { const char *name; int f; } names[] = {
        { "name", S_NAME }, { "fontname", S_FONT }, { "fontsize", S_SIZE }, { "primarycolour", S_C1 },
        { "secondarycolour", S_C2 }, { "outlinecolour", S_C3 }, { "tertiarycolour", S_C3 }, { "backcolour", S_C4 },
        { "bold", S_BOLD }, { "italic", S_ITALIC }, { "underline", S_UNDERLINE }, { "strikeout", S_STRIKE },
        { "scalex", S_SCALEX }, { "scaley", S_SCALEY }, { "spacing", S_SPACING }, { "angle", S_ANGLE },
        { "borderstyle", S_BORDERSTYLE }, { "outline", S_OUTLINE }, { "shadow", S_SHADOW }, { "alignment", S_ALIGN },
        { "marginl", S_ML }, { "marginr", S_MR }, { "marginv", S_MV }, { "encoding", S_ENCODING }, { "alphalevel", S_ALPHA },
    };
    trim(&s, &n);
    for (size_t i = 0; i < RT_COUNTOF(names); i++)
        if (eq_ci(s, n, names[i].name))
            return names[i].f;
    return 0;
}

static int event_field(const wchar_t *s, int n)
{
    static const struct { const char *name; int f; } names[] = {
        { "layer", E_LAYER }, { "marked", 0 }, { "start", E_START }, { "end", E_END }, { "style", E_STYLE }, { "name", E_NAME },
        { "actor", E_NAME }, { "marginl", E_ML }, { "marginr", E_MR }, { "marginv", E_MV }, { "effect", E_EFFECT },
        { "text", E_TEXT }, { "readorder", E_ORDER },
    };
    trim(&s, &n);
    for (size_t i = 0; i < RT_COUNTOF(names); i++)
        if (eq_ci(s, n, names[i].name))
            return names[i].f;
    return 0;
}

// A Format line's names, as field codes.
static int parse_format(const wchar_t *s, int n, uint8_t *out, int cap, int (*field)(const wchar_t *, int))
{
    int count = 0, a = 0;
    for (int i = 0; i <= n && count < cap; i++)
        if (i == n || s[i] == ',') {
            out[count++] = (uint8_t)field(s + a, i - a);
            a = i + 1;
        }
    return count;
}

// The fields of a line after its "Kind:": the last takes the rest of the line.
static int split_fields(const wchar_t *s, int n, int count, const wchar_t **f, int *fn)
{
    int k = 0, a = 0;
    for (int i = 0; i < n && k < count - 1; i++)
        if (s[i] == ',') {
            f[k] = s + a;
            fn[k++] = i - a;
            a = i + 1;
        }
    f[k] = s + a;
    fn[k++] = n - a;
    return k;
}

static int ssa_align(int a)
{
    int h = (a & 3) ? (a & 3) : 2;
    return a & 4 ? 6 + h : a & 8 ? 3 + h : h;
}

typedef struct AssParse {
    int section; // 1 script info, 2 styles, 3 events
    bool ssa;
    uint8_t sfmt[32], efmt[32];
    int nsfmt, nefmt;
} AssParse;

static void add_style(Subs *s, const AssParse *ap, const wchar_t *l, int n)
{
    SubScript *sc = &s->script;
    if (sc->nstyles >= MAX_STYLES)
        return;
    static const uint8_t ass_default[] = { S_NAME, S_FONT, S_SIZE, S_C1, S_C2, S_C3, S_C4, S_BOLD, S_ITALIC, S_UNDERLINE,
                                           S_STRIKE, S_SCALEX, S_SCALEY, S_SPACING, S_ANGLE, S_BORDERSTYLE, S_OUTLINE,
                                           S_SHADOW, S_ALIGN, S_ML, S_MR, S_MV, S_ENCODING };
    static const uint8_t ssa_default[] = { S_NAME, S_FONT, S_SIZE, S_C1, S_C2, S_C3, S_C4, S_BOLD, S_ITALIC, S_BORDERSTYLE,
                                           S_OUTLINE, S_SHADOW, S_ALIGN, S_ML, S_MR, S_MV, S_ALPHA, S_ENCODING };
    const uint8_t *fmt = ap->nsfmt ? ap->sfmt : ap->ssa ? ssa_default : ass_default;
    int nf = ap->nsfmt ? ap->nsfmt : ap->ssa ? (int)sizeof(ssa_default) : (int)sizeof(ass_default);
    const wchar_t *f[32];
    int fn[32];
    int k = split_fields(l, n, nf, f, fn);
    SubStyle st;
    set_default_style(&st);
    for (int i = 0; i < k; i++) {
        const wchar_t *v = f[i];
        int vn = fn[i];
        trim(&v, &vn);
        double x = parse_num(v, vn);
        switch (fmt[i]) {
        case S_NAME: {
            int m = WideCharToMultiByte(CP_UTF8, 0, v, vn, st.name, (int)sizeof(st.name) - 1, NULL, NULL);
            st.name[RT_MAX(m, 0)] = 0;
        } break;
        case S_FONT:
            if (vn && vn < 63) {
                memcpy(st.font, v, (size_t)vn * sizeof(wchar_t));
                st.font[vn] = 0;
                if (st.font[0] == '@') // vertical fonts: drawn as the plain one
                    memmove(st.font, st.font + 1, (size_t)vn * sizeof(wchar_t));
            }
            break;
        case S_SIZE: st.size = (float)x; break;
        case S_C1: st.color[0] = parse_color(v, vn); break;
        case S_C2: st.color[1] = parse_color(v, vn); break;
        case S_C3: st.color[2] = parse_color(v, vn); break;
        case S_C4: st.color[3] = parse_color(v, vn); break;
        case S_BOLD: st.weight = x == 0 ? 400 : x == 1 || x == -1 ? 700 : (int)x; break;
        case S_ITALIC: st.italic = x != 0; break;
        case S_UNDERLINE: st.underline = x != 0; break;
        case S_STRIKE: st.strike = x != 0; break;
        case S_SCALEX: st.scale_x = (float)x; break;
        case S_SCALEY: st.scale_y = (float)x; break;
        case S_SPACING: st.spacing = (float)x; break;
        case S_BORDERSTYLE: st.border_style = (int)x; break;
        case S_OUTLINE: st.outline = (float)x; break;
        case S_SHADOW: st.shadow = (float)x; break;
        case S_ALIGN: st.align = ap->ssa ? ssa_align((int)x) : RT_CLAMP((int)x, 1, 9); break;
        case S_ML: st.margin_l = (int)x; break;
        case S_MR: st.margin_r = (int)x; break;
        case S_MV: st.margin_v = (int)x; break;
        }
    }
    if (st.size <= 0)
        st.size = 18;
    SubStyle *bigger = rt_realloc(sc->styles, (size_t)(sc->nstyles + 1) * sizeof(SubStyle));
    if (!bigger)
        return;
    sc->styles = bigger;
    sc->styles[sc->nstyles++] = st;
}

// An event's fields as fmt names them; start and end may come from the packet.
static void add_ass_event(Subs *s, const uint8_t *fmt, int nf, const wchar_t *l, int n, int64_t start, int64_t end)
{
    const wchar_t *f[32];
    int fn[32];
    int k = split_fields(l, n, nf, f, fn);
    SubEvent e = { start, end, 0, 0, 0, 0, 0, -1, NULL };
    for (int i = 0; i < k; i++) {
        const wchar_t *v = f[i], *p = f[i];
        int vn = fn[i];
        switch (fmt[i]) {
        case E_LAYER: e.layer = (int)parse_num(v, vn); break;
        case E_START: parse_time(&p, v + vn, &e.start); break;
        case E_END: parse_time(&p, v + vn, &e.end); break;
        case E_STYLE: e.style = find_style(&s->script, v, vn); break;
        case E_ML: e.margin_l = (int)parse_num(v, vn); break;
        case E_MR: e.margin_r = (int)parse_num(v, vn); break;
        case E_MV: e.margin_v = (int)parse_num(v, vn); break;
        case E_ORDER: e.order = (int)parse_num(v, vn); break;
        case E_TEXT:
            if ((e.text = rt_alloc(((size_t)vn + 1) * sizeof(wchar_t))))
                memcpy(e.text, v, (size_t)vn * sizeof(wchar_t));
            break;
        }
    }
    if (e.order < 0)
        e.order = s->next_order++;
    add_event(s, &e);
}

static void ass_line(Subs *s, AssParse *ap, const wchar_t *l, int n)
{
    SubScript *sc = &s->script;
    trim(&l, &n);
    if (!n || *l == ';')
        return;
    if (*l == '[') {
        ap->section = starts_ci(l, n, "[script info]") ? 1 : starts_ci(l, n, "[v4+ styles]") ? 2
                    : starts_ci(l, n, "[v4 styles]") ? (ap->ssa = true, 2) : starts_ci(l, n, "[events]") ? 3 : 0;
        return;
    }
    int colon = 0;
    while (colon < n && l[colon] != ':')
        colon++;
    if (colon == n)
        return;
    const wchar_t *v = l + colon + 1;
    int vn = n - colon - 1;
    if (ap->section == 1) {
        if (starts_ci(l, colon, "playresx"))
            sc->play_x = (int)parse_num(v, vn);
        else if (starts_ci(l, colon, "playresy"))
            sc->play_y = (int)parse_num(v, vn);
        else if (starts_ci(l, colon, "wrapstyle"))
            sc->wrap_style = RT_CLAMP((int)parse_num(v, vn), 0, 3);
        else if (starts_ci(l, colon, "scaledborderandshadow")) {
            trim(&v, &vn);
            sc->scaled_border = starts_ci(v, vn, "yes") || (vn && *v == '1');
        } else if (starts_ci(l, colon, "scripttype")) {
            trim(&v, &vn);
            if (eq_ci(v, vn, "v4.00"))
                ap->ssa = true;
        }
    } else if (ap->section == 2) {
        if (eq_ci(l, colon, "format"))
            ap->nsfmt = parse_format(v, vn, ap->sfmt, 32, style_field);
        else if (eq_ci(l, colon, "style"))
            add_style(s, ap, v, vn);
    } else if (ap->section == 3) {
        if (eq_ci(l, colon, "format")) {
            ap->nefmt = parse_format(v, vn, ap->efmt, 32, event_field);
        } else if (eq_ci(l, colon, "dialogue")) {
            static const uint8_t def[] = { E_LAYER, E_START, E_END, E_STYLE, E_NAME, E_ML, E_MR, E_MV, E_EFFECT, E_TEXT };
            add_ass_event(s, ap->nefmt ? ap->efmt : def, ap->nefmt ? ap->nefmt : (int)sizeof(def), v, vn, 0, 0);
        }
    }
}

static void finish_script(SubScript *sc)
{
    if (!sc->nstyles && (sc->styles = rt_alloc(sizeof(SubStyle)))) {
        set_default_style(sc->styles);
        sc->nstyles = 1;
    }
    // The defaults VSFilter takes for what isn't given
    if (!sc->play_x && !sc->play_y) {
        sc->play_x = 384;
        sc->play_y = 288;
    } else if (!sc->play_x) {
        sc->play_x = sc->play_y == 1024 ? 1280 : sc->play_y * 4 / 3;
    } else if (!sc->play_y) {
        sc->play_y = sc->play_x == 1280 ? 1024 : sc->play_x * 3 / 4;
    }
}

static void parse_ass(Subs *s, const wchar_t *t, int n, AssParse *ap)
{
    rt_strcpy(s->format, sizeof(s->format), "ASS");
    int at = 0, len;
    const wchar_t *line;
    while (next_line(t, n, &at, &line, &len))
        ass_line(s, ap, line, len);
    if (ap->ssa)
        rt_strcpy(s->format, sizeof(s->format), "SSA");
    finish_script(&s->script);
}

// ---------------------------------------------------------------------------
// Track packets

static uint32_t be16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// 3GPP timed text: its text, and styl's runs put in as override blocks.
static wchar_t *tx3g_text(const uint8_t *d, uint32_t n)
{
    if (n < 2)
        return NULL;
    uint32_t len = be16(d);
    if (!len || 2 + len > n)
        return NULL;
    int wn = 0;
    wchar_t *w = decode_text(d + 2, len, &wn);
    if (!w)
        return NULL;
    // the runs, by character
    typedef struct Run { uint32_t a, b; uint8_t face; uint32_t rgba; } Run;
    Run runs[64];
    int nr = 0;
    for (uint32_t at = 2 + len; at + 8 <= n;) {
        uint32_t size = be32(d + at), type = be32(d + at + 4);
        if (size < 8 || size > n - at)
            break;
        if (type == MP4_FOURCC('s', 't', 'y', 'l') && size >= 10) {
            uint32_t count = be16(d + at + 8);
            for (uint32_t i = 0; i < count && nr < 64 && 10 + 12 * (i + 1) <= size; i++) {
                const uint8_t *r = d + at + 10 + 12 * i;
                runs[nr++] = (Run){ be16(r), be16(r + 2), r[6], be32(r + 8) };
            }
        }
        at += size;
    }
    WBuf o = { 0 };
    for (int i = 0; i <= wn; i++) {
        for (int k = 0; k < nr; k++) {
            if (runs[k].b == (uint32_t)i && runs[k].b > runs[k].a)
                wb_put(&o, L"{\\r}");
            if (runs[k].a == (uint32_t)i && runs[k].b > runs[k].a) {
                uint32_t c = runs[k].rgba;
                wb_printf(&o, "{\\b%d\\i%d\\u%d}", runs[k].face & 1, runs[k].face >> 1 & 1, runs[k].face >> 2 & 1);
                if ((c >> 8) != 0xffffff)
                    put_bgr(&o, "c", c >> 8);
            }
        }
        if (i == wn)
            break;
        if (w[i] == '\r')
            continue;
        if (w[i] == '\n' || w[i] == 0x2028)
            wb_put(&o, L"\\N");
        else
            wb_putc(&o, w[i]);
    }
    rt_free(w);
    return o.p;
}

static void add_text(Subs *s, int64_t start, int64_t end, wchar_t *text)
{
    SubEvent e = { start, end, 0, 0, 0, 0, 0, s->next_order++, text };
    add_event(s, &e);
}

static void add_packet(Subs *s, const DemuxPacket *p)
{
    if (p->pts == DEMUX_NO_PTS || !p->size)
        return;
    if (s->codec == DEMUX_VOBSUB) {
        add_spu(s, p->data, p->size, p->pts);
        return;
    }
    if (s->codec == DEMUX_PGS) {
        add_pgs(s, p->data, p->size, p->pts);
        return;
    }
    int64_t start = p->pts, end = p->pts + (p->duration > 0 ? p->duration : NO_DURATION);
    int wn = 0;
    if (s->codec == DEMUX_TX3G) {
        wchar_t *t = tx3g_text(p->data, p->size);
        if (t)
            add_text(s, start, end, t);
        return;
    }
    if (s->codec == DEMUX_WVTT) { // vttc boxes: payl, the text; sttg, its settings
        for (uint32_t at = 0; at + 8 <= p->size;) {
            uint32_t size = be32(p->data + at), type = be32(p->data + at + 4);
            if (size < 8 || size > p->size - at)
                break;
            if (type == MP4_FOURCC('v', 't', 't', 'c')) {
                const uint8_t *pay = NULL, *set = NULL;
                uint32_t pay_n = 0, set_n = 0;
                for (uint32_t b = at + 8; b + 8 <= at + size;) {
                    uint32_t bs = be32(p->data + b), bt = be32(p->data + b + 4);
                    if (bs < 8 || bs > at + size - b)
                        break;
                    if (bt == MP4_FOURCC('p', 'a', 'y', 'l'))
                        pay = p->data + b + 8, pay_n = bs - 8;
                    else if (bt == MP4_FOURCC('s', 't', 't', 'g'))
                        set = p->data + b + 8, set_n = bs - 8;
                    b += bs;
                }
                wchar_t *w = pay ? decode_text(pay, pay_n, &wn) : NULL;
                int sn = 0;
                wchar_t *sw = set ? decode_text(set, set_n, &sn) : NULL;
                if (w)
                    add_text(s, start, end, text_event(w, wn, true, sw ? vtt_settings(sw, sn) : NULL));
                rt_free(w);
                rt_free(sw);
            }
            at += size;
        }
        return;
    }
    wchar_t *w = decode_text(p->data, p->size, &wn);
    if (!w)
        return;
    if (s->codec == DEMUX_ASS) {
        add_ass_event(s, s->fields, s->nfields, w, wn, start, end);
    } else {
        add_text(s, start, end, text_event(w, wn, s->codec == DEMUX_VTT, NULL));
    }
    rt_free(w);
}

// Reads the track on around where playback is.
static DWORD WINAPI track_main(void *arg)
{
    Subs *s = arg;
    int64_t from = 0, to = 0; // read already, without a gap
    bool started = false, eof = false;
    while (!s->quit) {
        int64_t pos = InterlockedCompareExchange64(&s->pos, 0, 0);
        // Back before what was read, or on past it (not past the track's end: nothing more is there)
        if (!started || pos < from || (!eof && pos > to + 2 * HNS_PER_SEC)) {
            int64_t target = RT_MAX(pos - PREROLL, 0);
            if (s->pgs) // (an epoch is read again from its start)
                pgs_reset(s->pgs);
            if (!demux_seek(s->dmx, target)) {
                eof = true;
            } else {
                eof = false;
            }
            from = to = target;
            started = true;
        }
        if (!eof && to < pos + AHEAD) {
            DemuxPacket p;
            if (!demux_read(s->dmx, &p)) {
                eof = true;
                continue;
            }
            add_packet(s, &p);
            if (p.pts != DEMUX_NO_PTS && p.pts > to)
                to = p.pts;
            continue;
        }
        WaitForSingleObject(s->wake, 250);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Opening

static Subs *subs_new(void)
{
    Subs *s = rt_alloc(sizeof(*s));
    if (s)
        InitializeSRWLock(&s->lock);
    return s;
}

static bool ext_is(const wchar_t *path, const char *ext)
{
    size_t n = rt_wcslen(path), k = rt_strlen(ext);
    return n >= k && eq_ci(path + n - k, (int)k, ext);
}

static void picture_script(Subs *s)
{
    plain_script(s);
    s->script.plain = false;
    s->script.pictures = true;
}

// A whole file, at most MAX_FILE; NULL if it can't be read
static uint8_t *read_file(const wchar_t *path, uint32_t *len)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    LARGE_INTEGER size;
    DWORD got = 0;
    uint8_t *d = NULL;
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart <= MAX_FILE && (d = rt_alloc((size_t)size.QuadPart + 1)) &&
              ReadFile(f, d, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart;
    CloseHandle(f);
    if (!ok) {
        rt_free(d);
        return NULL;
    }
    *len = got;
    return d;
}

// The subpicture unit for stream `sub` (0x20 + n) whose first packet is at pos in a VobSub .sub (a program stream):
// its packets' payloads put together into buf; its length (0 if none)
static uint32_t vobsub_unit(const uint8_t *d, uint32_t n, uint32_t pos, int sub, uint8_t *buf, uint32_t cap)
{
    uint32_t got = 0, want = 0;
    for (int packets = 0; pos + 6 <= n && packets < 1024; packets++) {
        if (d[pos] || d[pos + 1] || d[pos + 2] != 1)
            break;
        int id = d[pos + 3];
        if (id == 0xba) { // a pack header: MPEG-2's or MPEG-1's
            pos += pos + 14 <= n && (d[pos + 4] >> 6) == 1 ? 14 + (d[pos + 13] & 7) : 12;
            continue;
        }
        if (id == 0xb9)
            break;
        uint32_t len = (uint32_t)(d[pos + 4] << 8 | d[pos + 5]), end = pos + 6 + len;
        if (end > n)
            break;
        if (id == 0xbd && pos + 9 <= end && (d[pos + 6] >> 6) == 2) {
            uint32_t at = pos + 9 + d[pos + 8];
            if (at < end && d[at] == sub) {
                uint32_t k = RT_MIN(end - at - 1, cap - got);
                memcpy(buf + got, d + at + 1, k);
                got += k;
                if (!want && got >= 2)
                    want = (uint32_t)(buf[0] << 8 | buf[1]);
                if (want && got >= want)
                    return want;
                if (got == cap)
                    break;
            }
        }
        pos = end;
    }
    return want && got >= want ? want : 0;
}

static int hex_value(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

static int64_t idx_time(const char **p, const char *e)
{
    // [-]hh:mm:ss:ms
    bool neg = *p < e && **p == '-';
    if (neg)
        (*p)++;
    int64_t v[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < 4; i++) {
        while (*p < e && **p >= '0' && **p <= '9')
            v[i] = v[i] * 10 + (*(*p)++ - '0');
        if (*p < e && **p == ':')
            (*p)++;
    }
    int64_t t = ((v[0] * 60 + v[1]) * 60 + v[2]) * HNS_PER_SEC + v[3] * HNS_PER_MS;
    return neg ? -t : t;
}

static bool line_starts(const char *p, const char *e, const char *w)
{
    for (; *w; p++, w++)
        if (p >= e || (*p | 32) != *w)
            return false;
    return true;
}

// VobSub (.idx and .sub: the first language with units) or PGS (.sup)
static Subs *open_picture_file(const wchar_t *path, char *err, size_t errcap)
{
    wchar_t other[MAX_PATH];
    size_t n = rt_wcslen(path);
    if (n < 4 || n >= MAX_PATH) {
        rt_strcpy(err, errcap, "can't open the file");
        return NULL;
    }
    Subs *s = subs_new();
    if (!s) {
        rt_strcpy(err, errcap, "out of memory");
        return NULL;
    }
    picture_script(s);
    uint32_t len = 0;
    if (ext_is(path, ".sup")) { // PGS: "PG", PTS, DTS, a segment
        uint8_t *d = read_file(path, &len);
        if (!d || !(s->pgs = pgs_create())) {
            rt_free(d);
            subs_close(s);
            rt_strcpy(err, errcap, "can't read the file");
            return NULL;
        }
        rt_strcpy(s->format, sizeof(s->format), "PGS");
        for (uint32_t at = 0; at + 13 <= len && d[at] == 'P' && d[at + 1] == 'G';) {
            uint32_t seg = (uint32_t)(d[at + 11] << 8 | d[at + 12]);
            if (seg > len - at - 13)
                break;
            int64_t pts = rt_muldiv64((int64_t)((uint32_t)d[at + 2] << 24 | (uint32_t)d[at + 3] << 16 | (uint32_t)d[at + 4] << 8 | d[at + 5]),
                                      HNS_PER_SEC, 90000);
            add_pgs(s, d + at + 10, 3 + seg, pts);
            at += 13 + seg;
        }
        rt_free(d);
    } else { // VobSub: the .idx says where in the .sub
        memcpy(other, path, (n + 1) * sizeof(wchar_t));
        memcpy(other + n - 4, ext_is(path, ".idx") ? L".sub" : L".idx", 5 * sizeof(wchar_t));
        const wchar_t *idx_path = ext_is(path, ".idx") ? path : other, *sub_path = ext_is(path, ".idx") ? other : path;
        uint32_t ilen = 0;
        char *idx = (char *)read_file(idx_path, &ilen);
        uint8_t *d = idx ? read_file(sub_path, &len) : NULL;
        uint8_t *unit = d ? rt_alloc(65536) : NULL;
        if (!unit || len < 4 || d[0] || d[1] || d[2] != 1 || d[3] != 0xba) {
            rt_free(idx);
            rt_free(d);
            rt_free(unit);
            subs_close(s);
            rt_strcpy(err, errcap, idx ? "not VobSub: the .sub isn't a program stream" : "VobSub: no .idx beside it");
            return NULL;
        }
        rt_strcpy(s->format, sizeof(s->format), "VobSub");
        spu_setup_parse(&s->spu, idx, ilen);
        const char *p = idx, *end = idx + ilen;
        int lang = -1, chosen = -1;
        int64_t delay = 0;
        while (p < end) {
            const char *l = p;
            while (p < end && *p != '\n' && *p != '\r')
                p++;
            const char *le = p;
            while (p < end && (*p == '\n' || *p == '\r'))
                p++;
            if (line_starts(l, le, "id:")) { // "id: en, index: 0"
                const char *q = l;
                while (q < le && !line_starts(q, le, "index:"))
                    q++;
                lang = -1;
                if (q < le) {
                    q += 6;
                    while (q < le && *q == ' ')
                        q++;
                    lang = 0;
                    while (q < le && *q >= '0' && *q <= '9')
                        lang = lang * 10 + (*q++ - '0');
                }
                delay = 0;
            } else if (line_starts(l, le, "delay:")) {
                const char *q = l + 6;
                while (q < le && *q == ' ')
                    q++;
                delay += idx_time(&q, le);
            } else if (line_starts(l, le, "timestamp:") && lang >= 0 && lang < 32 && (chosen < 0 || chosen == lang)) {
                const char *q = l + 10;
                while (q < le && *q == ' ')
                    q++;
                int64_t t = idx_time(&q, le) + delay;
                while (q < le && !line_starts(q, le, "filepos:"))
                    q++;
                if (q >= le)
                    continue;
                q += 8;
                while (q < le && *q == ' ')
                    q++;
                uint64_t pos = 0;
                for (int dg; q < le && (dg = hex_value(*q)) >= 0; q++)
                    pos = pos << 4 | (uint64_t)dg;
                uint32_t u = pos < len ? vobsub_unit(d, len, (uint32_t)pos, 0x20 + lang, unit, 65536) : 0;
                if (u) {
                    chosen = lang;
                    add_spu(s, unit, u, t);
                }
            }
        }
        rt_free(idx);
        rt_free(d);
        rt_free(unit);
    }
    if (!s->n) {
        subs_close(s);
        rt_strcpy(err, errcap, "no subtitles in the file");
        return NULL;
    }
    rt_log("subs: %s file, %d pictures", s->format, s->n);
    return s;
}

Subs *subs_open_file(const wchar_t *path, char *err, size_t errcap)
{
    if (ext_is(path, ".idx") || ext_is(path, ".sub") || ext_is(path, ".sup")) {
        Subs *s = open_picture_file(path, err, errcap);
        if (s || !ext_is(path, ".sub")) // (a .sub without its .idx may be MicroDVD's text)
            return s;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        rt_strcpy(err, errcap, "can't open the file");
        return NULL;
    }
    LARGE_INTEGER size;
    DWORD got = 0;
    uint8_t *d = NULL;
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart <= MAX_FILE && (d = rt_alloc((size_t)size.QuadPart + 1))
           && ReadFile(f, d, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart;
    CloseHandle(f);
    int n = 0;
    wchar_t *t = ok ? decode_text(d, got, &n) : NULL;
    rt_free(d);
    Subs *s = t ? subs_new() : NULL;
    if (!s) {
        rt_free(t);
        rt_strcpy(err, errcap, ok ? "out of memory" : "can't read the file");
        return NULL;
    }
    // By what it holds, then by its name
    const wchar_t *head = t;
    int hn = n;
    trim(&head, &hn);
    bool ass = false, vtt = starts_ci(head, hn, "WEBVTT");
    for (int at = 0, len, k = 0; k < 64 && !ass && !vtt;k++) {
        const wchar_t *line;
        if (!next_line(t, n, &at, &line, &len))
            break;
        trim(&line, &len);
        ass = starts_ci(line, len, "[script info]") || starts_ci(line, len, "[v4");
    }
    if (ass) {
        AssParse ap = { 0 };
        parse_ass(s, t, n, &ap);
    } else if (vtt) {
        parse_vtt(s, t, n);
    } else {
        parse_srt(s, t, n);
    }
    rt_free(t);
    if (!s->n) {
        rt_strcpy(err, errcap, "no subtitles in the file");
        subs_close(s);
        return NULL;
    }
    rt_log("subs: %s file, %d events, %d styles, PlayRes %dx%d", s->format, s->n, s->script.nstyles, s->script.play_x,
           s->script.play_y);
    return s;
}

Subs *subs_open_track(const wchar_t *path, int index, char *err, size_t errcap)
{
    Demux *d;
    if (!demux_open_track(&d, path, DEMUX_SUBTITLE, index, err, errcap))
        return NULL;
    const DemuxTrack *t = demux_track(d);
    uint32_t codec = t->codec;
    if (!codec) {
        rt_snprintf(err, errcap, "%s subtitles aren't read yet", t->codec_name);
        demux_close(d);
        return NULL;
    }
    Subs *s = subs_new();
    if (!s) {
        demux_close(d);
        rt_strcpy(err, errcap, "out of memory");
        return NULL;
    }
    s->dmx = d;
    s->codec = codec;
    if (codec == DEMUX_ASS) {
        AssParse ap = { 0 };
        int n = 0;
        wchar_t *h = t->config ? decode_text(t->config, t->config_size, &n) : NULL;
        parse_ass(s, h ? h : L"", n, &ap);
        rt_free(h);
        // Blocks: ReadOrder, then the Format's fields other than Start and End
        static const uint8_t def[] = { E_LAYER, E_START, E_END, E_STYLE, E_NAME, E_ML, E_MR, E_MV, E_EFFECT, E_TEXT };
        const uint8_t *fmt = ap.nefmt ? ap.efmt : def;
        int nf = ap.nefmt ? ap.nefmt : (int)sizeof(def);
        s->fields[s->nfields++] = E_ORDER;
        for (int i = 0; i < nf && s->nfields < (int)sizeof(s->fields); i++)
            if (fmt[i] != E_START && fmt[i] != E_END)
                s->fields[s->nfields++] = fmt[i];
    } else if (codec == DEMUX_VOBSUB || codec == DEMUX_PGS) {
        picture_script(s);
        if (codec == DEMUX_VOBSUB && t->config)
            spu_setup_parse(&s->spu, (const char *)t->config, t->config_size);
        if (codec == DEMUX_PGS && !(s->pgs = pgs_create())) {
            subs_close(s);
            rt_strcpy(err, errcap, "out of memory");
            return NULL;
        }
        rt_strcpy(s->format, sizeof(s->format), codec == DEMUX_PGS ? "PGS" : "VobSub");
    } else {
        plain_script(s);
        rt_strcpy(s->format, sizeof(s->format), codec == DEMUX_SRT ? "SRT" : codec == DEMUX_TX3G ? "Timed Text" : "WebVTT");
    }
    s->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->thread = CreateThread(NULL, 0, track_main, s, 0, NULL);
    if (!s->wake || !s->thread) {
        subs_close(s);
        rt_strcpy(err, errcap, "can't start reading the track");
        return NULL;
    }
    SetThreadPriority(s->thread, THREAD_PRIORITY_BELOW_NORMAL);
    if (s->script.pictures)
        rt_log("subs: track %d, %s in %s, pictures%s", t->index + 1, s->format, demux_container(d),
               s->spu.have_palette ? ", the stream's palette" : codec == DEMUX_VOBSUB ? ", no palette: plain colours" : "");
    else
        rt_log("subs: track %d, %s in %s, %d styles, PlayRes %dx%d", t->index + 1, s->format, demux_container(d),
               s->script.nstyles, s->script.play_x, s->script.play_y);
    return s;
}

void subs_close(Subs *s)
{
    if (!s)
        return;
    if (s->thread) {
        InterlockedExchange(&s->quit, 1);
        SetEvent(s->wake);
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
    }
    if (s->wake)
        CloseHandle(s->wake);
    demux_close(s->dmx);
    pgs_destroy(s->pgs);
    for (int i = 0; i < s->n; i++) {
        free_event_data(s->ev[i]);
        rt_free(s->ev[i]);
    }
    rt_free(s->ev);
    rt_free(s->script.styles);
    rt_free(s);
}

void subs_set_position(Subs *s, int64_t pos)
{
    InterlockedExchange64(&s->pos, pos);
    int64_t last = InterlockedCompareExchange64(&s->signalled, 0, 0);
    if (s->wake && (pos < last || pos > last + HNS_PER_SEC)) {
        InterlockedExchange64(&s->signalled, pos);
        SetEvent(s->wake);
    }
}

int subs_active(Subs *s, int64_t pos, const SubEvent **out, int cap)
{
    int k = 0;
    AcquireSRWLockShared(&s->lock);
    int lo = 0, hi = s->n; // the first that starts after pos
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (s->ev[mid]->start <= pos)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (int i = lo - 1; i >= 0 && s->ev[i]->start >= pos - s->max_len && k < cap; i--)
        if (s->ev[i]->end > pos)
            out[k++] = s->ev[i];
    ReleaseSRWLockShared(&s->lock);
    // drawing order: layer, then the file's order
    for (int i = 1; i < k; i++)
        for (int j = i; j > 0; j--) {
            const SubEvent *a = out[j - 1], *b = out[j];
            if (a->layer < b->layer || (a->layer == b->layer && a->order <= b->order))
                break;
            out[j - 1] = b;
            out[j] = a;
        }
    return k;
}

const SubScript *subs_script(const Subs *s)
{
    return &s->script;
}

const char *subs_format(const Subs *s)
{
    return s->format;
}

int subs_count(Subs *s)
{
    AcquireSRWLockShared(&s->lock);
    int n = s->n;
    ReleaseSRWLockShared(&s->lock);
    return n;
}

int subs_find_files(const wchar_t *media, wchar_t (*out)[MAX_PATH], int cap)
{
    size_t len = rt_wcslen(media);
    const wchar_t *name = rt_path_filename(media);
    size_t dir = (size_t)(name - media), base = rt_wcslen(name);
    for (size_t i = base; i > 0; i--)
        if (name[i - 1] == '.') {
            base = i - 1;
            break;
        }
    if (len + 8 >= MAX_PATH)
        return 0;
    wchar_t pattern[MAX_PATH];
    memcpy(pattern, media, (dir + base) * sizeof(wchar_t));
    memcpy(pattern + dir + base, L".*", 3 * sizeof(wchar_t));
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int n = 0;
    do {
        size_t fl = rt_wcslen(fd.cFileName);
        if (fl < 4 || fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY || dir + fl >= MAX_PATH)
            continue;
        const wchar_t *ext = fd.cFileName + fl - 4;
        if (!eq_ci(ext, 4, ".srt") && !eq_ci(ext, 4, ".ass") && !eq_ci(ext, 4, ".ssa") && !eq_ci(ext, 4, ".vtt") &&
            !eq_ci(ext, 4, ".idx") && !eq_ci(ext, 4, ".sup"))
            continue;
        if (n == cap)
            break;
        memcpy(out[n], media, dir * sizeof(wchar_t));
        memcpy(out[n] + dir, fd.cFileName, (fl + 1) * sizeof(wchar_t));
        // the exact name ("Film.srt") first
        if (fl == base + 4 && n) {
            wchar_t tmp[MAX_PATH];
            memcpy(tmp, out[n], sizeof(tmp));
            memmove(out[1], out[0], (size_t)n * sizeof(out[0]));
            memcpy(out[0], tmp, sizeof(tmp));
        }
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
