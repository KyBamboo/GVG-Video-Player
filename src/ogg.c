// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ogg.c - Ogg container reader. See ogg.h. Section numbers refer to RFC 3533.
#include "ogg.h"

#define READ_CHUNK (256 * 1024)
#define MAX_PAGE (27 + 255 + 255 * 255)

// CRC-32 of a page (6): polynomial 0x04c11db7, MSB first, from 0, computed
// with the CRC field itself zero.
static uint32_t crc_table[256];

static BOOL CALLBACK init_crc(PINIT_ONCE once, void *param, void **ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++)
            c = c & 0x80000000u ? (c << 1) ^ 0x04c11db7u : c << 1;
        crc_table[i] = c;
    }
    return TRUE;
}

static INIT_ONCE crc_once = INIT_ONCE_STATIC_INIT;

static uint32_t page_crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++)
        c = (c << 8) ^ crc_table[(c >> 24) ^ (i >= 22 && i < 26 ? 0 : p[i])];
    return c;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool read_at(HANDLE file, uint64_t offset, void *buf, uint32_t size)
{
    OVERLAPPED ov = { 0 };
    ov.Offset = (DWORD)offset;
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    return ReadFile(file, buf, size, &got, &ov) && got == size;
}

// At least `need` bytes from the read position, unless the file ends first.
static void fill(OggReader *r, size_t need)
{
    if (r->len - r->pos >= need || r->buf_at + r->len >= r->size)
        return;
    memmove(r->buf, r->buf + r->pos, r->len - r->pos);
    r->buf_at += r->pos;
    r->len -= r->pos;
    r->pos = 0;
    uint32_t want = (uint32_t)RT_MIN((uint64_t)(r->cap - r->len), r->size - (r->buf_at + r->len));
    if (!read_at(r->file, r->buf_at + r->len, r->buf + r->len, want))
        r->size = r->buf_at + r->len; // unreadable: treat as the end
    else
        r->len += want;
}

static void jump(OggReader *r, uint64_t offset)
{
    r->buf_at = offset;
    r->len = r->pos = 0;
}

typedef struct RawPage {
    uint32_t serial, seq;
    uint8_t flags; // 1 continued, 2 beginning of stream, 4 end of stream
    int64_t granule;
    uint64_t offset;
    size_t len, header; // the whole page, its header with the segment table
    const uint8_t *p;   // into buf, until the next fill
} RawPage;

// The next intact page from the read position, of any stream; bytes skipped over to find it set r->lost
static bool next_page(OggReader *r, RawPage *pg)
{
    for (;;) {
        fill(r, MAX_PAGE);
        size_t avail = r->len - r->pos;
        if (avail < 27)
            return false;
        const uint8_t *p = r->buf + r->pos;
        if (p[0] != 'O' || p[1] != 'g' || p[2] != 'g' || p[3] != 'S' || p[4] != 0) {
            r->pos++; // not at a page: search for the capture pattern
            r->lost = true;
            continue;
        }
        int nseg = p[26];
        size_t header = 27 + (size_t)nseg, body = 0;
        if (avail < header) {
            r->pos++;
            r->lost = true;
            continue;
        }
        for (int i = 0; i < nseg; i++)
            body += p[27 + i];
        if (avail < header + body || page_crc(p, header + body) != le32(p + 22)) {
            r->pos++; // cut off or damaged
            r->lost = true;
            continue;
        }
        pg->serial = le32(p + 14);
        pg->seq = le32(p + 18);
        pg->flags = p[5];
        pg->granule = (int64_t)((uint64_t)le32(p + 6) | (uint64_t)le32(p + 10) << 32);
        pg->offset = r->buf_at + r->pos;
        pg->len = header + body;
        pg->header = header;
        pg->p = p;
        r->pos += header + body;
        return true;
    }
}

// Move to the next intact page of our stream (the first stream seen, if none is chosen yet) before the limit;
// pages skipped over mark the stream as lost.
static bool read_page(OggReader *r)
{
    RawPage pg;
    for (;;) {
        if (!next_page(r, &pg))
            return false;
        if (r->limit && pg.offset >= r->limit) { // the link being read ends here
            jump(r, pg.offset);
            return false;
        }
        if (!r->have_serial) {
            r->serial = pg.serial;
            r->have_serial = true;
        }
        if (pg.serial != r->serial) // another logical stream
            continue;
        if (r->seq_known && pg.seq != r->page_seq + 1)
            r->lost = true;
        r->seq_known = true;
        r->page_seq = pg.seq;
        r->page_offset = pg.offset;
        r->page_continued = pg.flags & 1;
        r->page_bos = pg.flags & 2;
        r->page_granule = pg.granule;
        r->seg_count = pg.p[26];
        memcpy(r->segments, pg.p + 27, (size_t)r->seg_count);
        r->seg_next = 0;
        r->body = pg.p + pg.header;
        r->body_len = pg.len - pg.header;
        r->body_off = 0;
        return true;
    }
}

bool ogg_open(OggReader *r, const wchar_t *path)
{
    memset(r, 0, sizeof(*r));
    InitOnceExecuteOnce(&crc_once, init_crc, NULL, NULL);
    r->file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                          FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (r->file == INVALID_HANDLE_VALUE) {
        r->file = NULL;
        return false;
    }
    LARGE_INTEGER size;
    uint8_t head[5];
    if (!GetFileSizeEx(r->file, &size) || !read_at(r->file, 0, head, 5) || memcmp(head, "OggS", 5)) {
        ogg_close(r);
        return false;
    }
    r->size = (uint64_t)size.QuadPart;
    r->cap = READ_CHUNK + MAX_PAGE;
    if (!(r->buf = rt_alloc(r->cap))) {
        ogg_close(r);
        return false;
    }
    return true;
}

void ogg_close(OggReader *r)
{
    if (r->file)
        CloseHandle(r->file);
    rt_free(r->buf);
    rt_free(r->packet);
    memset(r, 0, sizeof(*r));
}

static void restart(OggReader *r)
{
    jump(r, 0);
    r->seg_count = r->seg_next = 0;
    r->packet_len = 0;
    r->seq_known = false;
    r->lost = false;
}

bool ogg_select_stream(OggReader *r, const void *magic, size_t len)
{
    // The beginning-of-stream pages of all streams come first (4).
    restart(r);
    for (int i = 0; i < 256; i++) {
        r->have_serial = false;
        if (!read_page(r) || !r->page_bos)
            break;
        if (r->seg_count && r->body_len >= len && !memcmp(r->body, magic, len)) {
            restart(r);
            r->have_serial = true; // the serial of this page
            return true;
        }
    }
    restart(r);
    r->have_serial = false;
    return false;
}

static bool append(OggReader *r, const uint8_t *p, size_t n)
{
    if (r->packet_len + n > r->packet_cap) {
        size_t cap = (r->packet_len + n) * 2;
        uint8_t *bigger = rt_realloc(r->packet, cap);
        if (!bigger)
            return false;
        r->packet = bigger;
        r->packet_cap = cap;
    }
    memcpy(r->packet + r->packet_len, p, n);
    r->packet_len += n;
    return true;
}

bool ogg_next_packet(OggReader *r, const uint8_t **data, size_t *size, int64_t *granule, bool *discontinuity)
{
    bool skip = false; // dropping the tail of a packet whose start was lost
    *discontinuity = false;
    r->packet_len = 0;
    for (;;) {
        if (r->seg_next >= r->seg_count) {
            if (!read_page(r))
                return false;
            if (r->lost) {
                r->lost = false;
                *discontinuity = true;
                r->packet_len = 0;
                skip = r->page_continued;
            } else if (r->packet_len && !r->page_continued) {
                *discontinuity = true; // a packet that never finished
                r->packet_len = 0;
            } else if (!r->packet_len && r->page_continued && !skip) {
                skip = true; // after a seek: the page opens with the end of an earlier packet
            }
            continue;
        }
        int seg = r->segments[r->seg_next++];
        if (!skip && !append(r, r->body + r->body_off, (size_t)seg))
            return false;
        r->body_off += (size_t)seg;
        if (seg == 255)
            continue;
        if (skip) {
            skip = false;
            continue;
        }
        // The page's granule position belongs to the last packet that ends on it.
        bool last = true;
        for (int i = r->seg_next; i < r->seg_count; i++)
            if (r->segments[i] < 255)
                last = false;
        *granule = last ? r->page_granule : -1;
        *data = r->packet;
        *size = r->packet_len;
        return true;
    }
}

bool ogg_seek_page(OggReader *r, uint64_t offset, int64_t *granule, uint64_t *page_offset)
{
    jump(r, offset);
    r->seg_count = r->seg_next = 0;
    r->packet_len = 0;
    r->seq_known = false;
    r->lost = false;
    // the first page with a packet ending on it (granule -1 means none does)
    for (;;) {
        if (!read_page(r))
            return false;
        if (r->page_granule != -1)
            break;
    }
    r->lost = false;
    *granule = r->page_granule;
    *page_offset = r->page_offset;
    // Packets ending on this page end by its granule position: continue with
    // the first one after them, which starts exactly there.
    int last = 0;
    size_t off = 0;
    for (int i = 0; i < r->seg_count; i++) {
        off += r->segments[i];
        if (r->segments[i] < 255) {
            last = i + 1;
            r->body_off = off;
        }
    }
    r->seg_next = last;
    return true;
}

// The last intact page before `end` (of stream `serial`, or of any with any): searched backwards a window at a time
static bool last_page(OggReader *r, uint64_t end, uint64_t floor, bool any, uint32_t serial, RawPage *out)
{
    size_t win = 2 * MAX_PAGE;
    uint8_t *p = rt_alloc(win + MAX_PAGE);
    if (!p)
        return false;
    bool found = false;
    uint64_t hi = end;
    while (!found && hi > floor) {
        uint64_t lo = hi - floor > win ? hi - win : floor;
        size_t n = (size_t)RT_MIN(end - lo, (uint64_t)(win + MAX_PAGE)); // (a page may run on past hi)
        if (!read_at(r->file, lo, p, (uint32_t)n))
            break;
        for (size_t i = 0; i < (size_t)(hi - lo) && i + 27 <= n; i++) {
            if (p[i] != 'O' || p[i + 1] != 'g' || p[i + 2] != 'g' || p[i + 3] != 'S' || p[i + 4] != 0)
                continue;
            if (!any && le32(p + i + 14) != serial)
                continue;
            size_t header = 27 + p[i + 26], body = 0;
            if (i + header > n)
                continue;
            for (size_t k = 0; k < p[i + 26]; k++)
                body += p[i + 27 + k];
            if (i + header + body > n || lo + i + header + body > end || page_crc(p + i, header + body) != le32(p + i + 22))
                continue;
            out->serial = le32(p + i + 14);
            out->seq = le32(p + i + 18);
            out->flags = p[i + 5];
            out->granule = (int64_t)((uint64_t)le32(p + i + 6) | (uint64_t)le32(p + i + 10) << 32);
            out->offset = lo + i;
            out->len = header + body;
            out->header = header;
            out->p = NULL;
            found = true; // (and on: a later one in the window wins)
        }
        hi = lo;
        win = RT_MIN(win * 2, (size_t)(4u << 20) - MAX_PAGE);
        if (!found) {
            uint8_t *bigger = rt_realloc(p, win + MAX_PAGE);
            if (!bigger)
                break;
            p = bigger;
        }
    }
    rt_free(p);
    return found;
}

int64_t ogg_last_granule(OggReader *r)
{
    // the last page of the stream that a packet ends on, before the end of the link being read
    uint64_t end = r->limit ? r->limit : r->size;
    RawPage pg;
    while (last_page(r, end, 0, false, r->serial, &pg)) {
        if (pg.granule != -1)
            return pg.granule;
        end = pg.offset;
    }
    return -1;
}

// The first intact page at or after off, of any stream, read on its own (small reads: for bisecting); pg->p is
// left NULL
static bool probe_page(OggReader *r, uint64_t off, RawPage *pg)
{
    for (size_t want = 16384;; want = 2 * MAX_PAGE) {
        if (off >= r->size)
            return false;
        size_t n = (size_t)RT_MIN((uint64_t)want, r->size - off);
        uint8_t *p = rt_alloc(n);
        if (!p || n < 27 || !read_at(r->file, off, p, (uint32_t)n)) {
            rt_free(p);
            return false;
        }
        bool cut = false; // a page that may run past what was read
        for (size_t i = 0; i + 27 <= n; i++) {
            if (p[i] != 'O' || p[i + 1] != 'g' || p[i + 2] != 'g' || p[i + 3] != 'S' || p[i + 4] != 0)
                continue;
            size_t header = 27 + p[i + 26], body = 0;
            if (i + header > n) {
                cut = true;
                break;
            }
            for (size_t k = 0; k < p[i + 26]; k++)
                body += p[i + 27 + k];
            if (i + header + body > n) {
                cut = true;
                break;
            }
            if (page_crc(p + i, header + body) != le32(p + i + 22))
                continue;
            pg->serial = le32(p + i + 14);
            pg->seq = le32(p + i + 18);
            pg->flags = p[i + 5];
            pg->granule = (int64_t)((uint64_t)le32(p + i + 6) | (uint64_t)le32(p + i + 10) << 32);
            pg->offset = off + i;
            pg->len = header + body;
            pg->header = header;
            pg->p = NULL;
            rt_free(p);
            return true;
        }
        rt_free(p);
        if (!cut || want == 2 * MAX_PAGE || n < want)
            return false;
    }
}

static bool in_link(const OggLink *l, uint32_t serial)
{
    for (int i = 0; i < l->streams; i++)
        if (l->serial[i] == serial)
            return true;
    return false;
}

int ogg_find_links(OggReader *r, OggLink *links, int max)
{
    uint64_t limit = r->limit;
    r->limit = 0;
    int n = 0;
    uint64_t start = 0;
    RawPage pg, last;
    bool have_last = last_page(r, r->size, 0, true, 0, &last);
    while (n < max) {
        OggLink *l = &links[n];
        memset(l, 0, sizeof(*l));
        l->start = start;
        // its beginning-of-stream pages, one after another (4)
        uint64_t off = start;
        jump(r, start);
        while (next_page(r, &pg)) {
            if (l->streams && !(pg.flags & 2))
                break;
            if (!in_link(l, pg.serial) && l->streams < OGG_LINK_STREAMS) {
                l->serial[l->streams] = pg.serial;
                if (pg.len > pg.header)
                    memcpy(l->head[l->streams], pg.p + pg.header, RT_MIN(pg.len - pg.header, (size_t)8));
                l->streams++;
            }
            off = pg.offset + pg.len;
            if (!(pg.flags & 2))
                break; // (a damaged start: a link of the stream found there)
        }
        if (!l->streams)
            break;
        n++;
        l->end = r->size;
        if (!have_last || in_link(l, last.serial) || n == max)
            break; // the file's last page is this link's: the usual file, one link
        // the first page of a stream not in it: links' pages never interleave, so bisect, then walk
        uint64_t lo = off, hi = last.offset;
        while (hi - lo > 65536) {
            uint64_t mid = lo + (hi - lo) / 2;
            if (!probe_page(r, mid, &pg) || pg.offset >= hi)
                hi = mid;
            else if (in_link(l, pg.serial))
                lo = pg.offset + pg.len;
            else
                hi = pg.offset;
        }
        uint64_t end = last.offset;
        jump(r, lo);
        while (next_page(r, &pg) && pg.offset <= last.offset)
            if (!in_link(l, pg.serial)) {
                end = pg.offset;
                break;
            }
        l->end = end;
        start = end;
    }
    r->limit = limit;
    restart(r);
    return n;
}

bool ogg_select_link(OggReader *r, const OggLink *link, const void *magic, size_t len)
{
    for (int i = 0; i < link->streams; i++)
        if (len <= 8 && !memcmp(link->head[i], magic, len)) {
            r->serial = link->serial[i];
            r->have_serial = true;
            r->limit = link->end < r->size ? link->end : 0;
            jump(r, link->start);
            r->seg_count = r->seg_next = 0;
            r->packet_len = 0;
            r->seq_known = false;
            r->lost = false;
            return true;
        }
    return false;
}
