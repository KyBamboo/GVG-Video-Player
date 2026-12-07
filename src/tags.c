// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// tags.c - audio file tags and cover pictures. See tags.h.
#include "tags.h"

#define MAX_TAG_BYTES (64u << 20) // the most we read for one tag structure
#define MAX_PICTURE (32u << 20)

// ---------------------------------------------------------------------------
// File access

typedef struct File {
    HANDLE h;
    uint64_t size;
} File;

static bool read_at(File *f, uint64_t off, void *buf, size_t n)
{
    if (off > f->size || n > f->size - off)
        return false;
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(f->h, li, NULL, FILE_BEGIN))
        return false;
    uint8_t *p = buf;
    while (n) {
        DWORD want = n > (1u << 30) ? (1u << 30) : (DWORD)n, got = 0;
        if (!ReadFile(f->h, p, want, &got, NULL) || !got)
            return false;
        p += got;
        n -= got;
    }
    return true;
}

// `n` bytes at `off` in a new buffer (one spare zero byte), or NULL.
static uint8_t *read_alloc(File *f, uint64_t off, uint64_t n)
{
    if (n > MAX_TAG_BYTES)
        return NULL;
    uint8_t *b = rt_alloc((size_t)n + 1);
    if (!read_at(f, off, b, (size_t)n)) {
        rt_free(b);
        return NULL;
    }
    return b;
}

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | be24(p + 1); }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t syncsafe(const uint8_t *p) { return (uint32_t)(p[0] & 0x7f) << 21 | (p[1] & 0x7f) << 14 | (p[2] & 0x7f) << 7 | (p[3] & 0x7f); }

static bool ascii_ieq(const uint8_t *a, size_t n, const char *b)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = a[i], d = (uint8_t)b[i];
        if (!d)
            return false;
        if (c >= 'a' && c <= 'z')
            c -= 32;
        if (d >= 'a' && d <= 'z')
            d -= 32;
        if (c != d)
            return false;
    }
    return b[n] == 0;
}

// ---------------------------------------------------------------------------
// Text

typedef enum TextEnc {
    TXT_LATIN1,
    TXT_UTF16,   // with a byte order mark (little-endian without one)
    TXT_UTF16BE,
    TXT_UTF8,
    TXT_AUTO,    // UTF-8 if it is valid UTF-8, else Latin-1 (RIFF INFO, ID3v1)
} TextEnc;

static bool valid_utf8(const uint8_t *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        uint8_t c = s[i];
        int more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
        if (more < 0 || i + (size_t)more >= n + (more ? 0 : 1))
            return false;
        for (int k = 1; k <= more; k++)
            if ((s[i + k] & 0xc0) != 0x80)
                return false;
        i += (size_t)more + 1;
    }
    return true;
}

// Decodes text into dst (NUL-terminated, cut at the first NUL or at cap),
// with leading and trailing spaces trimmed.
static void decode_text(wchar_t *dst, size_t cap, const uint8_t *s, size_t n, TextEnc enc)
{
    size_t o = 0;
    if (enc == TXT_AUTO)
        enc = valid_utf8(s, n) ? TXT_UTF8 : TXT_LATIN1;
    bool be = enc == TXT_UTF16BE;
    if (enc == TXT_UTF16 && n >= 2) {
        if (s[0] == 0xfe && s[1] == 0xff) {
            be = true;
            s += 2;
            n -= 2;
        } else if (s[0] == 0xff && s[1] == 0xfe) {
            s += 2;
            n -= 2;
        }
    }
    for (size_t i = 0; i < n && o + 1 < cap;) {
        uint32_t c;
        if (enc == TXT_LATIN1) {
            c = s[i++];
        } else if (enc == TXT_UTF8) {
            c = s[i++];
            int more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 0;
            if (more)
                c &= 0x3f >> more;
            for (int k = 0; k < more && i < n; k++)
                c = c << 6 | (s[i++] & 0x3f);
            if (c > 0xffff && o + 2 < cap) { // a surrogate pair
                c -= 0x10000;
                dst[o++] = (wchar_t)(0xd800 | c >> 10);
                c = 0xdc00 | (c & 0x3ff);
            } else if (c > 0xffff) {
                break;
            }
        } else {
            if (i + 1 >= n)
                break;
            c = be ? (uint32_t)s[i] << 8 | s[i + 1] : (uint32_t)s[i + 1] << 8 | s[i];
            i += 2;
        }
        if (!c)
            break;
        dst[o++] = (wchar_t)c;
    }
    dst[o] = 0;
    while (o && (dst[o - 1] == ' ' || dst[o - 1] == '\t' || dst[o - 1] == '\r' || dst[o - 1] == '\n'))
        dst[--o] = 0;
    size_t lead = 0;
    while (dst[lead] == ' ')
        lead++;
    if (lead)
        memmove(dst, dst + lead, (o - lead + 1) * sizeof(wchar_t));
}

// Fills a field that is still empty (the first value found wins).
static void set_text(wchar_t *field, const uint8_t *s, size_t n, TextEnc enc)
{
    if (!field[0])
        decode_text(field, 200, s, n, enc);
}

// Keeps the best picture: the front cover over any other.
static void set_picture(Tags *t, const uint8_t *data, size_t n, int pic_type)
{
    int rank = pic_type == 3 ? 0 : pic_type == 0 ? 1 : 2;
    if (!n || n > MAX_PICTURE || (t->picture && rank >= t->picture_rank))
        return;
    rt_free(t->picture);
    t->picture = rt_alloc(n);
    memcpy(t->picture, data, n);
    t->picture_size = n;
    t->picture_rank = rank;
}

// ---------------------------------------------------------------------------
// ID3

// Undoes ID3 unsynchronisation (FF 00 -> FF) in place; returns the new size.
static size_t unsync(uint8_t *p, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        p[o++] = p[i];
        if (p[i] == 0xff && i + 1 < n && p[i + 1] == 0)
            i++;
    }
    return o;
}

// Length of an encoded string up to and including its terminator.
static size_t id3_strlen(const uint8_t *s, size_t n, int enc)
{
    if (enc == 1 || enc == 2) {
        for (size_t i = 0; i + 1 < n; i += 2)
            if (!s[i] && !s[i + 1])
                return i + 2;
        return n;
    }
    for (size_t i = 0; i < n; i++)
        if (!s[i])
            return i + 1;
    return n;
}

static TextEnc id3_enc(int enc)
{
    return enc == 1 ? TXT_UTF16 : enc == 2 ? TXT_UTF16BE : enc == 3 ? TXT_UTF8 : TXT_LATIN1;
}

static void id3_frame(Tags *t, int ver, const uint8_t *id, const uint8_t *d, size_t n)
{
    if (!n)
        return;
    bool v2 = ver == 2;
    if (id[0] == 'T') {
        wchar_t *field = NULL;
        if (!memcmp(id, v2 ? "TT2" : "TIT2", v2 ? 3 : 4))
            field = t->title;
        else if (!memcmp(id, v2 ? "TP1" : "TPE1", v2 ? 3 : 4))
            field = t->artist;
        else if (!memcmp(id, v2 ? "TP2" : "TPE2", v2 ? 3 : 4))
            field = t->album_artist;
        else if (!memcmp(id, v2 ? "TAL" : "TALB", v2 ? 3 : 4))
            field = t->album;
        if (field)
            set_text(field, d + 1, n - 1, id3_enc(d[0]));
        return;
    }
    if (v2 ? !memcmp(id, "PIC", 3) : !memcmp(id, "APIC", 4)) {
        int enc = d[0];
        size_t p = 1;
        if (v2)
            p += 3; // image format, e.g. "JPG"
        else
            p += id3_strlen(d + p, n - p, 0); // MIME type
        if (p >= n)
            return;
        int pic_type = d[p++];
        p += id3_strlen(d + p, n - p, enc); // description
        if (p < n)
            set_picture(t, d + p, n - p, pic_type);
    }
}

static bool id3_frame_id_ok(const uint8_t *p, int len)
{
    for (int i = 0; i < len; i++)
        if (!((p[i] >= 'A' && p[i] <= 'Z') || (p[i] >= '0' && p[i] <= '9')))
            return false;
    return true;
}

// `b` holds a whole ID3v2 tag, header included.
static void id3v2_parse(Tags *t, uint8_t *b, size_t n)
{
    int ver = b[3];
    uint8_t flags = b[5];
    if (ver < 2 || ver > 4 || n < 10)
        return;
    rt_snprintf(t->source, sizeof(t->source), "ID3v2.%d", ver);
    size_t len = RT_MIN((size_t)syncsafe(b + 6), n - 10);
    uint8_t *p = b + 10;
    if (ver <= 3 && (flags & 0x80)) // the whole tag is unsynchronised
        len = unsync(p, len);
    size_t pos = 0;
    if (flags & 0x40) { // extended header
        if (len < 4)
            return;
        pos = ver == 3 ? 4 + be32(p) : ver == 4 ? syncsafe(p) : len;
    }
    int idlen = ver == 2 ? 3 : 4, hdr = ver == 2 ? 6 : 10;
    while (pos + (size_t)hdr <= len && id3_frame_id_ok(p + pos, idlen)) {
        const uint8_t *h = p + pos;
        size_t size = ver == 2 ? be24(h + 3) : ver == 3 ? be32(h + 4) : syncsafe(h + 4);
        if (ver == 4 && ((h[4] | h[5] | h[6] | h[7]) & 0x80)) // some writers use plain sizes in v2.4
            size = be32(h + 4);
        else if (ver == 4 && size >= 0x80) { // ambiguous: keep the reading after which a frame follows
            size_t plain = be32(h + 4), next = pos + hdr + size, next_plain = pos + hdr + plain;
            bool ok = next >= len || p[next] == 0 || (next + 4 <= len && id3_frame_id_ok(p + next, 4));
            bool ok_plain = next_plain >= len || p[next_plain] == 0
                         || (next_plain + 4 <= len && id3_frame_id_ok(p + next_plain, 4));
            if (!ok && ok_plain)
                size = plain;
        }
        if (size > len - pos - hdr)
            break;
        uint8_t *d = p + pos + hdr;
        size_t dn = size;
        uint32_t ff = ver == 2 ? 0 : be16(h + 8);
        bool skip = false;
        if (ver == 3) {
            skip = ff & 0x00c0; // compressed or encrypted
            if (ff & 0x0020 && dn)
                d++, dn--;      // group id
        } else if (ver == 4) {
            skip = ff & 0x000c;
            if (ff & 0x0040 && dn)
                d++, dn--;
            if (ff & 0x0001 && dn >= 4)
                d += 4, dn -= 4; // data length indicator
            if (ff & 0x0002 || flags & 0x80)
                dn = unsync(d, dn);
        }
        if (!skip)
            id3_frame(t, ver, h, d, dn);
        pos += hdr + size;
    }
}

static void id3v1_parse(File *f, Tags *t)
{
    uint8_t b[128];
    if (f->size < 128 || !read_at(f, f->size - 128, b, 128) || memcmp(b, "TAG", 3))
        return;
    set_text(t->title, b + 3, 30, TXT_AUTO);
    set_text(t->artist, b + 33, 30, TXT_AUTO);
    set_text(t->album, b + 63, 30, TXT_AUTO);
    if (!t->source[0])
        rt_strcpy(t->source, sizeof(t->source), "ID3v1");
}

// ---------------------------------------------------------------------------
// FLAC pictures and Vorbis comments (FLAC, Ogg)

static void flac_picture(Tags *t, const uint8_t *b, size_t n)
{
    if (n < 8)
        return;
    int pic_type = (int)be32(b);
    size_t p = 4, mime = be32(b + p);
    if (mime > n - p - 4)
        return;
    bool url = mime == 3 && !memcmp(b + p + 4, "-->", 3);
    p += 4 + mime;
    if (p + 4 > n)
        return;
    size_t desc = be32(b + p);
    if (desc > n - p - 4)
        return;
    p += 4 + desc + 16; // width, height, depth, colours
    if (p + 4 > n)
        return;
    size_t len = be32(b + p);
    p += 4;
    if (!url && len <= n - p)
        set_picture(t, b + p, len, pic_type);
}

// Decodes base64 in place; returns the decoded size.
static size_t base64_decode(uint8_t *s, size_t n)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0)
            continue; // padding, line breaks
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            s[o++] = (uint8_t)(acc >> bits);
        }
    }
    return o;
}

// A Vorbis comment block: vendor string, then "KEY=value" entries.
static void vorbis_comments(Tags *t, uint8_t *b, size_t n)
{
    if (n < 8)
        return;
    size_t p = 4 + (size_t)le32(b);
    if (p > n - 4)
        return;
    uint32_t count = le32(b + p);
    p += 4;
    for (uint32_t i = 0; i < count && p + 4 <= n; i++) {
        size_t len = le32(b + p);
        p += 4;
        if (len > n - p)
            break;
        uint8_t *e = b + p, *eq = NULL;
        p += len;
        for (size_t k = 0; k < len && !eq; k++)
            if (e[k] == '=')
                eq = e + k;
        if (!eq)
            continue;
        size_t klen = (size_t)(eq - e), vlen = len - klen - 1;
        uint8_t *v = eq + 1;
        if (ascii_ieq(e, klen, "TITLE"))
            set_text(t->title, v, vlen, TXT_UTF8);
        else if (ascii_ieq(e, klen, "ARTIST"))
            set_text(t->artist, v, vlen, TXT_UTF8);
        else if (ascii_ieq(e, klen, "ALBUM"))
            set_text(t->album, v, vlen, TXT_UTF8);
        else if (ascii_ieq(e, klen, "ALBUMARTIST") || ascii_ieq(e, klen, "ALBUM ARTIST"))
            set_text(t->album_artist, v, vlen, TXT_UTF8);
        else if (ascii_ieq(e, klen, "METADATA_BLOCK_PICTURE"))
            flac_picture(t, v, base64_decode(v, vlen));
        else if (ascii_ieq(e, klen, "COVERART")) // older: the bare image
            set_picture(t, v, base64_decode(v, vlen), 0);
    }
}

static void flac_parse(File *f, uint64_t off, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "FLAC");
    off += 4;
    for (int i = 0; i < 128; i++) {
        uint8_t h[4];
        if (!read_at(f, off, h, 4))
            return;
        int type = h[0] & 0x7f;
        uint32_t len = be24(h + 1);
        if (type == 4 || type == 6) {
            uint8_t *b = read_alloc(f, off + 4, len);
            if (b) {
                if (type == 4)
                    vorbis_comments(t, b, len);
                else
                    flac_picture(t, b, len);
                rt_free(b);
            }
        }
        off += 4 + (uint64_t)len;
        if (h[0] & 0x80) // last block
            return;
    }
}

// ---------------------------------------------------------------------------
// Ogg: the comment packet of the first Opus, Vorbis or FLAC stream

typedef struct Buf {
    uint8_t *data;
    size_t size, cap;
} Buf;

static bool buf_add(Buf *b, const uint8_t *p, size_t n)
{
    if (b->size + n > MAX_TAG_BYTES)
        return false;
    if (b->size + n > b->cap) {
        b->cap = RT_MAX(b->cap * 2, b->size + n + 4096);
        b->data = rt_realloc(b->data, b->cap);
    }
    memcpy(b->data + b->size, p, n);
    b->size += n;
    return true;
}

typedef enum OggCodec { OGG_UNKNOWN, OGG_OPUS, OGG_VORBIS, OGG_FLAC } OggCodec;

static void ogg_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "Ogg");
    uint64_t off = 0;
    uint32_t serial = 0;
    bool have_stream = false;
    int packets = 0;
    OggCodec codec = OGG_UNKNOWN;
    Buf pkt = { 0 };
    uint8_t *body = rt_alloc(255 * 255);
    while (packets < 2 && off < MAX_TAG_BYTES) {
        uint8_t h[27 + 255];
        if (!read_at(f, off, h, 27) || memcmp(h, "OggS", 4) || !read_at(f, off + 27, h + 27, h[26]))
            break;
        int nseg = h[26];
        size_t size = 0;
        for (int i = 0; i < nseg; i++)
            size += h[27 + i];
        uint32_t ser = le32(h + 14);
        if (!have_stream && (h[5] & 2)) { // a stream begins: try it
            serial = ser;
            have_stream = true;
            packets = 0;
            pkt.size = 0;
        }
        if (have_stream && ser == serial) {
            if (!read_at(f, off + 27 + nseg, body, size))
                break;
            size_t p = 0;
            for (int i = 0; i < nseg && packets < 2; i++) {
                uint8_t lace = h[27 + i];
                if (!buf_add(&pkt, body + p, lace))
                    goto done;
                p += lace;
                if (lace == 255)
                    continue; // the packet goes on
                if (packets == 0) {
                    codec = pkt.size >= 8 && !memcmp(pkt.data, "OpusHead", 8)       ? OGG_OPUS
                          : pkt.size >= 7 && !memcmp(pkt.data, "\x01vorbis", 7) ? OGG_VORBIS
                          : pkt.size >= 5 && !memcmp(pkt.data, "\x7f" "FLAC", 5)  ? OGG_FLAC
                                                                                  : OGG_UNKNOWN;
                    if (codec == OGG_UNKNOWN) { // e.g. a Skeleton stream: wait for the next one
                        have_stream = false;
                        break;
                    }
                } else if (codec == OGG_OPUS && pkt.size >= 8 && !memcmp(pkt.data, "OpusTags", 8)) {
                    vorbis_comments(t, pkt.data + 8, pkt.size - 8);
                } else if (codec == OGG_VORBIS && pkt.size >= 7 && !memcmp(pkt.data, "\x03vorbis", 7)) {
                    vorbis_comments(t, pkt.data + 7, pkt.size - 7);
                } else if (codec == OGG_FLAC && pkt.size >= 4 && (pkt.data[0] & 0x7f) == 4) {
                    vorbis_comments(t, pkt.data + 4, pkt.size - 4);
                }
                packets++;
                pkt.size = 0;
            }
        }
        off += 27 + (uint64_t)nseg + size;
    }
done:
    rt_free(pkt.data);
    rt_free(body);
}

// ---------------------------------------------------------------------------
// MP4: moov/udta/meta/ilst

// Finds the next child box of `type` in [b, b + n) from *pos on; returns its
// payload and moves *pos past it.
static const uint8_t *mp4_next(const uint8_t *b, size_t n, size_t *pos, const char *type, size_t *out_n)
{
    for (size_t p = *pos; p + 8 <= n;) {
        size_t size = be32(b + p), hdr = 8;
        if (size == 1 && p + 16 <= n) {
            uint64_t big = be64(b + p + 8);
            size = big > n - p ? 0 : (size_t)big;
            hdr = 16;
        } else if (size == 0) {
            size = n - p;
        }
        if (size < hdr || size > n - p)
            return NULL;
        if (!memcmp(b + p + 4, type, 4)) {
            *out_n = size - hdr;
            *pos = p + size;
            return b + p + hdr;
        }
        p += size;
    }
    return NULL;
}

static const uint8_t *mp4_child(const uint8_t *b, size_t n, const char *type, size_t *out_n)
{
    size_t pos = 0;
    return mp4_next(b, n, &pos, type, out_n);
}

static void mp4_ilst(Tags *t, const uint8_t *b, size_t n)
{
    for (size_t p = 0; p + 8 <= n;) {
        size_t size = be32(b + p);
        if (size < 8 || size > n - p)
            return;
        const uint8_t *item = b + p + 4, *body = b + p + 8;
        size_t bn = size - 8;
        p += size;
        wchar_t *field = !memcmp(item, "\xa9nam", 4) ? t->title
                       : !memcmp(item, "\xa9" "ART", 4) ? t->artist
                       : !memcmp(item, "\xa9" "alb", 4) ? t->album
                       : !memcmp(item, "aART", 4)     ? t->album_artist
                                                      : NULL;
        bool cover = !memcmp(item, "covr", 4);
        if (!field && !cover)
            continue;
        // Each value is a 'data' box: type (1 UTF-8, 2 UTF-16, 13 JPEG, 14 PNG...), locale, value.
        for (size_t q = 0; q + 16 <= bn;) {
            size_t ds = be32(body + q);
            if (ds < 16 || ds > bn - q)
                break;
            if (!memcmp(body + q + 4, "data", 4)) {
                uint32_t type = be32(body + q + 8) & 0xffffff;
                const uint8_t *v = body + q + 16;
                size_t vn = ds - 16;
                if (field)
                    set_text(field, v, vn, type == 2 ? TXT_UTF16BE : TXT_UTF8);
                else
                    set_picture(t, v, vn, 3);
                break;
            }
            q += ds;
        }
    }
}

static void mp4_meta(Tags *t, const uint8_t *b, size_t n)
{
    // 'meta' is a full box (4 bytes of version and flags), except in some
    // QuickTime files where its children follow at once.
    if (n >= 12 && memcmp(b + 4, "hdlr", 4) && memcmp(b + 4, "ilst", 4)) {
        b += 4;
        n -= 4;
    }
    size_t in;
    const uint8_t *ilst = mp4_child(b, n, "ilst", &in);
    if (ilst)
        mp4_ilst(t, ilst, in);
}

static void mp4_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "MP4");
    for (uint64_t off = 0; off + 8 <= f->size;) {
        uint8_t h[16];
        if (!read_at(f, off, h, 8))
            return;
        uint64_t size = be32(h), hdr = 8;
        if (size == 1) {
            if (!read_at(f, off + 8, h + 8, 8))
                return;
            size = be64(h + 8);
            hdr = 16;
        } else if (size == 0) {
            size = f->size - off;
        }
        if (size < hdr)
            return;
        if (!memcmp(h + 4, "moov", 4)) {
            uint8_t *moov = read_alloc(f, off + hdr, size - hdr);
            if (!moov)
                return;
            // Every udta/meta (files can carry several), and a meta right in moov.
            size_t mn = (size_t)(size - hdr), un, xn, upos = 0, mpos;
            const uint8_t *udta, *meta;
            while ((udta = mp4_next(moov, mn, &upos, "udta", &un)))
                for (mpos = 0; (meta = mp4_next(udta, un, &mpos, "meta", &xn));)
                    mp4_meta(t, meta, xn);
            for (mpos = 0; (meta = mp4_next(moov, mn, &mpos, "meta", &xn));)
                mp4_meta(t, meta, xn);
            rt_free(moov);
            return;
        }
        off += size;
    }
}

// ---------------------------------------------------------------------------
// Matroska: Info/Title, Tags, Attachments

#define MKV_SEGMENT 0x18538067u
#define MKV_SEEKHEAD 0x114D9B74u
#define MKV_INFO 0x1549A966u
#define MKV_TAGS 0x1254C367u
#define MKV_ATTACHMENTS 0x1941A469u
#define MKV_CLUSTER 0x1F43B675u

// One element of a buffer: its ID, size and data.
static bool ebml_next(const uint8_t *b, size_t n, size_t *pos, uint32_t *id, const uint8_t **data, size_t *size)
{
    size_t p = *pos;
    if (p >= n)
        return false;
    int len = 1;
    while (len <= 4 && !(b[p] & (0x100 >> len)))
        len++;
    if (len > 4 || p + (size_t)len > n)
        return false;
    uint32_t v = 0;
    for (int i = 0; i < len; i++)
        v = v << 8 | b[p + i];
    p += (size_t)len;
    if (p >= n)
        return false;
    int slen = 1;
    while (slen <= 8 && !(b[p] & (0x100 >> slen)))
        slen++;
    if (slen > 8 || p + (size_t)slen > n)
        return false;
    uint64_t s = b[p] & (0xff >> slen);
    for (int i = 1; i < slen; i++)
        s = s << 8 | b[p + i];
    p += (size_t)slen;
    if (s > n - p)
        s = n - p; // unknown or overlong size: whatever is left
    *id = v;
    *data = b + p;
    *size = (size_t)s;
    *pos = p + (size_t)s;
    return true;
}

static uint64_t ebml_uint(const uint8_t *d, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && i < 8; i++)
        v = v << 8 | d[i];
    return v;
}

static void mkv_tags(Tags *t, const uint8_t *b, size_t n)
{
    size_t p = 0, tp, sp, size, ts, ss;
    uint32_t id, tid, sid;
    const uint8_t *d, *td, *sd;
    while (ebml_next(b, n, &p, &id, &d, &size)) {
        if (id != 0x7373) // Tag
            continue;
        uint64_t target = 50; // the default target: an album
        for (tp = 0; ebml_next(d, size, &tp, &tid, &td, &ts);)
            if (tid == 0x63C0) // Targets
                for (sp = 0; ebml_next(td, ts, &sp, &sid, &sd, &ss);)
                    if (sid == 0x68CA)
                        target = ebml_uint(sd, ss);
        for (tp = 0; ebml_next(d, size, &tp, &tid, &td, &ts);) {
            if (tid != 0x67C8) // SimpleTag
                continue;
            const uint8_t *name = NULL, *value = NULL;
            size_t name_n = 0, value_n = 0;
            for (sp = 0; ebml_next(td, ts, &sp, &sid, &sd, &ss);) {
                if (sid == 0x45A3)
                    name = sd, name_n = ss;
                else if (sid == 0x4487)
                    value = sd, value_n = ss;
            }
            if (!name || !value)
                continue;
            bool album_level = target >= 50;
            if (ascii_ieq(name, name_n, "TITLE"))
                set_text(album_level ? t->album : t->title, value, value_n, TXT_UTF8);
            else if (ascii_ieq(name, name_n, "ARTIST"))
                set_text(album_level ? t->album_artist : t->artist, value, value_n, TXT_UTF8);
            else if (ascii_ieq(name, name_n, "ALBUM"))
                set_text(t->album, value, value_n, TXT_UTF8);
        }
    }
}

static void mkv_attachments(Tags *t, const uint8_t *b, size_t n)
{
    size_t p = 0, fp, size, fs;
    uint32_t id, fid;
    const uint8_t *d, *fd;
    while (ebml_next(b, n, &p, &id, &d, &size)) {
        if (id != 0x61A7) // AttachedFile
            continue;
        const uint8_t *name = NULL, *mime = NULL, *data = NULL;
        size_t name_n = 0, mime_n = 0, data_n = 0;
        for (fp = 0; ebml_next(d, size, &fp, &fid, &fd, &fs);) {
            if (fid == 0x466E)
                name = fd, name_n = fs;
            else if (fid == 0x4660)
                mime = fd, mime_n = fs;
            else if (fid == 0x465C)
                data = fd, data_n = fs;
        }
        if (!data || !mime || mime_n < 6 || memcmp(mime, "image/", 6))
            continue;
        bool cover = name && name_n >= 5 && ascii_ieq(name, 5, "COVER");
        set_picture(t, data, data_n, cover ? 3 : 0);
    }
}

// Reads one top-level element's header at `off`.
static bool mkv_header(File *f, uint64_t off, uint32_t *id, uint64_t *data_off, uint64_t *size, bool *unknown)
{
    uint8_t h[12];
    size_t avail = (size_t)RT_MIN((uint64_t)sizeof(h), f->size - RT_MIN(off, f->size));
    if (avail < 2 || !read_at(f, off, h, avail))
        return false;
    size_t p = 0;
    uint32_t i;
    const uint8_t *d;
    size_t s;
    // ebml_next clamps the size to the buffer, so decode the size field here.
    if (!ebml_next(h, avail, &p, &i, &d, &s))
        return false;
    size_t idlen = 1;
    while (idlen <= 4 && !(h[0] & (0x100 >> idlen)))
        idlen++;
    int slen = 1;
    while (slen <= 8 && !(h[idlen] & (0x100 >> slen)))
        slen++;
    uint64_t v = h[idlen] & (0xff >> slen);
    bool all_ones = v == (uint64_t)(0xff >> slen);
    for (int k = 1; k < slen; k++) {
        v = v << 8 | h[idlen + (size_t)k];
        all_ones = all_ones && h[idlen + (size_t)k] == 0xff;
    }
    *id = i;
    *data_off = off + idlen + (size_t)slen;
    *unknown = all_ones;
    *size = all_ones ? f->size - *data_off : v;
    return true;
}

static void mkv_element(File *f, Tags *t, uint32_t id, uint64_t off, uint64_t size)
{
    uint8_t *b = read_alloc(f, off, size);
    if (!b)
        return;
    size_t p = 0, s;
    uint32_t cid;
    const uint8_t *d;
    if (id == MKV_INFO) {
        while (ebml_next(b, (size_t)size, &p, &cid, &d, &s))
            if (cid == 0x7BA9) // Title: a fallback for the track title
                set_text(t->title, d, s, TXT_UTF8);
    } else if (id == MKV_TAGS) {
        mkv_tags(t, b, (size_t)size);
    } else if (id == MKV_ATTACHMENTS) {
        mkv_attachments(t, b, (size_t)size);
    }
    rt_free(b);
}

static void mkv_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "Matroska");
    uint32_t id;
    uint64_t data, size, off = 0;
    bool unknown;
    if (!mkv_header(f, 0, &id, &data, &size, &unknown)) // the EBML header
        return;
    off = data + size;
    if (!mkv_header(f, off, &id, &data, &size, &unknown) || id != MKV_SEGMENT)
        return;
    uint64_t seg = data, seg_end = unknown ? f->size : RT_MIN(f->size, data + size);
    uint64_t seek[3] = { 0 }; // Tags, Attachments, Info found through the SeekHead
    bool done[3] = { false };
    static const uint32_t wanted[3] = { MKV_TAGS, MKV_ATTACHMENTS, MKV_INFO };
    for (off = seg; off < seg_end;) {
        if (!mkv_header(f, off, &id, &data, &size, &unknown) || id == MKV_CLUSTER || unknown)
            break; // the media data: whatever else there is lies behind it
        for (int k = 0; k < 3; k++)
            if (id == wanted[k]) {
                mkv_element(f, t, id, data, size);
                done[k] = true;
            }
        if (id == MKV_SEEKHEAD && size < (1u << 20)) {
            uint8_t *b = read_alloc(f, data, size);
            size_t p = 0, s, sp, ss;
            uint32_t cid, sid;
            const uint8_t *d, *sd;
            while (b && ebml_next(b, (size_t)size, &p, &cid, &d, &s)) {
                uint32_t target = 0;
                uint64_t pos = 0;
                for (sp = 0; cid == 0x4DBB && ebml_next(d, s, &sp, &sid, &sd, &ss);) {
                    if (sid == 0x53AB)
                        target = (uint32_t)ebml_uint(sd, ss);
                    else if (sid == 0x53AC)
                        pos = ebml_uint(sd, ss);
                }
                for (int k = 0; k < 3; k++)
                    if (target == wanted[k] && !seek[k])
                        seek[k] = seg + pos;
            }
            rt_free(b);
        }
        off = data + size;
    }
    for (int k = 0; k < 3; k++)
        if (!done[k] && seek[k] && mkv_header(f, seek[k], &id, &data, &size, &unknown) && id == wanted[k] && !unknown)
            mkv_element(f, t, id, data, size);
}

// ---------------------------------------------------------------------------
// RIFF WAVE: LIST/INFO and an "id3 " chunk

static void riff_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "RIFF");
    for (uint64_t off = 12; off + 8 <= f->size;) {
        uint8_t h[12];
        if (!read_at(f, off, h, 8))
            return;
        uint64_t size = le32(h + 4);
        bool info = !memcmp(h, "LIST", 4) && size >= 4 && read_at(f, off + 8, h + 8, 4) && !memcmp(h + 8, "INFO", 4);
        bool id3 = !memcmp(h, "id3 ", 4) || !memcmp(h, "ID3 ", 4);
        if (info || id3) {
            uint8_t *b = read_alloc(f, off + 8, size);
            if (b && id3 && size >= 10 && !memcmp(b, "ID3", 3)) {
                id3v2_parse(t, b, (size_t)size);
            } else if (b && info) {
                for (size_t p = 4; p + 8 <= size;) {
                    size_t n = le32(b + p + 4);
                    if (n > size - p - 8)
                        break;
                    const uint8_t *v = b + p + 8;
                    if (!memcmp(b + p, "INAM", 4))
                        set_text(t->title, v, n, TXT_AUTO);
                    else if (!memcmp(b + p, "IART", 4))
                        set_text(t->artist, v, n, TXT_AUTO);
                    else if (!memcmp(b + p, "IPRD", 4))
                        set_text(t->album, v, n, TXT_AUTO);
                    p += 8 + n + (n & 1);
                }
            }
            rt_free(b);
        }
        off += 8 + size + (size & 1);
    }
}

// ---------------------------------------------------------------------------
// AIFF and AIFC: big-endian chunks, an "ID3 " chunk or the format's own NAME and AUTH

static void aiff_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "AIFF");
    for (uint64_t off = 12; off + 8 <= f->size;) {
        uint8_t h[8];
        if (!read_at(f, off, h, 8))
            return;
        uint64_t size = be32(h + 4);
        bool id3 = !memcmp(h, "ID3 ", 4), name = !memcmp(h, "NAME", 4), auth = !memcmp(h, "AUTH", 4);
        if (id3 || name || auth) {
            uint8_t *b = read_alloc(f, off + 8, size);
            if (b && id3 && size >= 10 && !memcmp(b, "ID3", 3))
                id3v2_parse(t, b, (size_t)size);
            else if (b && name && !t->title[0])
                set_text(t->title, b, (size_t)size, TXT_AUTO);
            else if (b && auth && !t->artist[0])
                set_text(t->artist, b, (size_t)size, TXT_AUTO);
            rt_free(b);
        }
        off += 8 + size + (size & 1);
    }
}

// ---------------------------------------------------------------------------
// ASF (WMA): Content Description, Extended Content Description and the
// Metadata Library inside the Header Extension (where pictures over 64 KB go)

static const uint8_t asf_header_guid[16] = { 0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                             0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C };
static const uint8_t asf_content_guid[16] = { 0x33, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                              0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C };
static const uint8_t asf_ext_content_guid[16] = { 0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11,
                                                  0x97, 0xF0, 0x00, 0xA0, 0xC9, 0x5E, 0xA8, 0x50 };
static const uint8_t asf_header_ext_guid[16] = { 0xB5, 0x03, 0xBF, 0x5F, 0x2E, 0xA9, 0xCF, 0x11,
                                                 0x8E, 0xE3, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65 };
static const uint8_t asf_metadata_lib_guid[16] = { 0x94, 0x1C, 0x23, 0x44, 0x98, 0x94, 0xD1, 0x49,
                                                   0xA1, 0x41, 0x1D, 0x13, 0x4E, 0x45, 0x70, 0x54 };

// Does a UTF-16LE attribute name equal the ASCII `want` (ignoring case)?
static bool asf_name_is(const uint8_t *name, size_t n, const char *want)
{
    size_t chars = n / 2;
    while (chars && !name[2 * (chars - 1)] && !name[2 * (chars - 1) + 1])
        chars--; // the terminator
    uint8_t ascii[64];
    if (chars > sizeof(ascii))
        return false;
    for (size_t i = 0; i < chars; i++) {
        if (name[2 * i + 1])
            return false;
        ascii[i] = name[2 * i];
    }
    return ascii_ieq(ascii, chars, want);
}

// One attribute: type 0 is a UTF-16LE string, 1 bytes.
static void asf_attribute(Tags *t, const uint8_t *name, size_t name_n, uint32_t type, const uint8_t *v, size_t vn)
{
    if (type == 0) {
        if (asf_name_is(name, name_n, "WM/AlbumTitle"))
            set_text(t->album, v, vn, TXT_UTF16);
        else if (asf_name_is(name, name_n, "WM/AlbumArtist"))
            set_text(t->album_artist, v, vn, TXT_UTF16);
        else if (asf_name_is(name, name_n, "Author"))
            set_text(t->artist, v, vn, TXT_UTF16);
        else if (asf_name_is(name, name_n, "Title"))
            set_text(t->title, v, vn, TXT_UTF16);
    } else if (type == 1 && asf_name_is(name, name_n, "WM/Picture") && vn >= 5) {
        // WM_PICTURE: type, data size, MIME type and description (UTF-16, terminated), data.
        int pic_type = v[0];
        size_t len = le32(v + 1), p = 5;
        p += id3_strlen(v + p, vn - p, 1);
        p += id3_strlen(v + p, vn - p, 1);
        if (p <= vn && len <= vn - p)
            set_picture(t, v + p, len, pic_type);
    }
}

static void asf_parse(File *f, Tags *t)
{
    rt_strcpy(t->source, sizeof(t->source), "ASF");
    uint8_t h[30];
    if (!read_at(f, 0, h, 30))
        return;
    uint64_t size = (uint64_t)le32(h + 16) | (uint64_t)le32(h + 20) << 32;
    if (size < 30 || size > MAX_TAG_BYTES)
        return;
    uint8_t *b = read_alloc(f, 0, size);
    if (!b)
        return;
    size_t n = (size_t)size;
    // Objects: GUID, 64-bit size, data. The Header Extension holds more of them.
    size_t starts[2] = { 30, 0 }, ends[2] = { n, 0 };
    for (int level = 0; level < 2 && ends[level]; level++) {
        for (size_t p = starts[level]; p + 24 <= ends[level];) {
            uint64_t os = (uint64_t)le32(b + p + 16) | (uint64_t)le32(b + p + 20) << 32;
            if (os < 24 || os > ends[level] - p)
                break;
            const uint8_t *g = b + p, *d = b + p + 24;
            size_t dn = (size_t)os - 24;
            if (!memcmp(g, asf_content_guid, 16) && dn >= 10) {
                size_t lens[5], q = 10;
                for (int i = 0; i < 5; i++)
                    lens[i] = le16(d + 2 * i);
                if (lens[0] <= dn - q)
                    set_text(t->title, d + q, lens[0], TXT_UTF16);
                q += lens[0];
                if (q <= dn && lens[1] <= dn - q)
                    set_text(t->artist, d + q, lens[1], TXT_UTF16);
            } else if (!memcmp(g, asf_ext_content_guid, 16) && dn >= 2) {
                uint32_t count = le16(d);
                size_t q = 2;
                for (uint32_t i = 0; i < count && q + 2 <= dn; i++) {
                    size_t name_n = le16(d + q);
                    if (q + 2 + name_n + 4 > dn)
                        break;
                    const uint8_t *name = d + q + 2;
                    uint32_t type = le16(d + q + 2 + name_n);
                    size_t vn = le16(d + q + 4 + name_n);
                    q += 6 + name_n;
                    if (vn > dn - q)
                        break;
                    asf_attribute(t, name, name_n, type, d + q, vn);
                    q += vn;
                }
            } else if (!memcmp(g, asf_metadata_lib_guid, 16) && dn >= 2) {
                uint32_t count = le16(d);
                size_t q = 2;
                for (uint32_t i = 0; i < count && q + 12 <= dn; i++) {
                    size_t name_n = le16(d + q + 4), vn = le32(d + q + 8);
                    uint32_t type = le16(d + q + 6);
                    q += 12;
                    if (name_n > dn - q || vn > dn - q - name_n)
                        break;
                    asf_attribute(t, d + q, name_n, type, d + q + name_n, vn);
                    q += name_n + vn;
                }
            } else if (!memcmp(g, asf_header_ext_guid, 16) && level == 0 && dn >= 22) {
                starts[1] = p + 24 + 22; // reserved GUID and number, data size, then objects
                ends[1] = RT_MIN(p + 24 + 22 + (size_t)le32(d + 18), p + (size_t)os);
            }
            p += (size_t)os;
        }
    }
    rt_free(b);
}

// ---------------------------------------------------------------------------
// The folder's picture

static bool load_picture_file(Tags *t, const wchar_t *path)
{
    File f = { 0 };
    f.h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
    if (f.h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER size;
    bool ok = GetFileSizeEx(f.h, &size) && size.QuadPart > 0 && size.QuadPart <= MAX_PICTURE;
    if (ok) {
        f.size = (uint64_t)size.QuadPart;
        uint8_t *b = read_alloc(&f, 0, f.size);
        ok = b != NULL;
        if (ok) {
            t->picture = b;
            t->picture_size = (size_t)f.size;
            t->picture_from_folder = true;
        }
    }
    CloseHandle(f.h);
    return ok;
}

static void folder_picture(Tags *t, const wchar_t *path)
{
    static const wchar_t *const names[] = {
        L"cover.jpg", L"cover.jpeg", L"cover.png", L"folder.jpg", L"folder.jpeg", L"folder.png",
        L"front.jpg", L"front.jpeg", L"front.png", L"album.jpg", L"album.png", L"albumart.jpg", L"albumart.png",
        L"AlbumArt_*_Large.jpg", L"AlbumArtSmall.jpg", // left by Windows Media Player
    };
    wchar_t dir[MAX_PATH * 2];
    size_t dlen = (size_t)(rt_path_filename(path) - path);
    if (dlen + 32 >= ARRAY_COUNT(dir))
        return;
    memcpy(dir, path, dlen * sizeof(wchar_t));
    for (size_t i = 0; i < ARRAY_COUNT(names); i++) {
        size_t nlen = rt_wcslen(names[i]);
        memcpy(dir + dlen, names[i], (nlen + 1) * sizeof(wchar_t));
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(dir, &fd); // case-insensitive, and expands the wildcard
        if (h == INVALID_HANDLE_VALUE)
            continue;
        FindClose(h);
        size_t flen = rt_wcslen(fd.cFileName);
        if (dlen + flen + 1 > ARRAY_COUNT(dir))
            continue;
        memcpy(dir + dlen, fd.cFileName, (flen + 1) * sizeof(wchar_t));
        if (load_picture_file(t, dir))
            return;
    }
}

// ---------------------------------------------------------------------------

bool tags_read(const wchar_t *path, Tags *t)
{
    memset(t, 0, sizeof(*t));
    File f = { 0 };
    f.h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
    if (f.h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER fsize;
    if (GetFileSizeEx(f.h, &fsize))
        f.size = (uint64_t)fsize.QuadPart;

    uint8_t head[12] = { 0 };
    uint64_t start = 0;
    read_at(&f, 0, head, RT_MIN((uint64_t)sizeof(head), f.size));
    if (!memcmp(head, "ID3", 3) && f.size >= 10) { // ID3v2 in front (MP3, sometimes FLAC or AAC)
        uint8_t h[10];
        read_at(&f, 0, h, 10);
        uint64_t size = 10 + (uint64_t)syncsafe(h + 6) + (h[5] & 0x10 ? 10 : 0);
        uint8_t *b = read_alloc(&f, 0, RT_MIN(size, f.size));
        if (b)
            id3v2_parse(t, b, (size_t)RT_MIN(size, f.size));
        rt_free(b);
        start = size;
        memset(head, 0, sizeof(head));
        read_at(&f, start, head, (size_t)RT_MIN((uint64_t)sizeof(head), f.size - RT_MIN(start, f.size)));
    }
    if (!memcmp(head, "fLaC", 4))
        flac_parse(&f, start, t);
    else if (!memcmp(head, "OggS", 4))
        ogg_parse(&f, t);
    else if (!memcmp(head + 4, "ftyp", 4) || !memcmp(head + 4, "moov", 4))
        mp4_parse(&f, t);
    else if (!memcmp(head, "\x1a\x45\xdf\xa3", 4))
        mkv_parse(&f, t);
    else if (!memcmp(head, "RIFF", 4) && !memcmp(head + 8, "WAVE", 4))
        riff_parse(&f, t);
    else if (!memcmp(head, "FORM", 4) && (!memcmp(head + 8, "AIFF", 4) || !memcmp(head + 8, "AIFC", 4)))
        aiff_parse(&f, t);
    else if (!memcmp(head, asf_header_guid, 12)) // only 12 bytes read at an ID3 offset; enough
        asf_parse(&f, t);
    id3v1_parse(&f, t); // an ID3v1 tag at the end fills what is still missing (MP3, also RIFF MP3s)
    CloseHandle(f.h);

    if (!t->artist[0] && t->album_artist[0])
        memcpy(t->artist, t->album_artist, sizeof(t->artist));
    if (!t->picture)
        folder_picture(t, path);
    return t->title[0] || t->artist[0] || t->album[0] || t->picture;
}

void tags_free(Tags *t)
{
    rt_free(t->picture);
    memset(t, 0, sizeof(*t));
}
