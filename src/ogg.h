// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// ogg.h - Ogg container reader (RFC 3533): pages, packets and granule
// positions of one logical stream, read from a file through a sliding
// buffer, with the page CRC checked and resynchronisation over damage.
#pragma once
#include "rt.h"

// A link of a chained file (RFC 3533 4): logical streams that begin together, after those of the link before have
// all ended. Most files are one link.
#define OGG_MAX_LINKS 512
#define OGG_LINK_STREAMS 8
typedef struct OggLink {
    uint64_t start, end; // file offsets: its first page (the beginning-of-stream pages), and the next link's first
    int streams;
    uint32_t serial[OGG_LINK_STREAMS];
    uint8_t head[OGG_LINK_STREAMS][8]; // the first bytes of each stream's first packet (its identification header)
} OggLink;

typedef struct OggReader {
    HANDLE file;
    uint64_t size;
    uint64_t limit;   // the end of the link being read: pages from here on aren't read (0: none)
    uint32_t serial;  // the logical stream being read
    bool have_serial; // false: take the first stream seen
    // file bytes [buf_at, buf_at + len) of buf; the next page at buf_at + pos
    uint8_t *buf;
    size_t cap, len, pos;
    uint64_t buf_at;
    // the current page: its segment table and body
    uint8_t segments[255];
    int seg_count, seg_next;
    const uint8_t *body; // into buf, valid until the next page is read
    size_t body_len, body_off;
    int64_t page_granule;
    bool page_continued, page_bos;
    uint64_t page_offset;
    uint32_t page_seq;
    bool seq_known, lost; // lost: pages went missing before the current one
    uint8_t *packet;      // assembled packet
    size_t packet_len, packet_cap;
} OggReader;

bool ogg_open(OggReader *r, const wchar_t *path);
void ogg_close(OggReader *r);

// Choose the logical stream whose identification header (the first packet,
// on its beginning-of-stream page) starts with `magic`, and read from the
// start of the file. False if there is none.
bool ogg_select_stream(OggReader *r, const void *magic, size_t len);

// The next complete packet of the stream. *granule is the page's granule
// position when the packet is the last one to end on its page, else -1.
// *discontinuity is set when pages were lost or damaged before it. The
// data stays valid until the next call. False at the end of the file.
bool ogg_next_packet(OggReader *r, const uint8_t **data, size_t *size, int64_t *granule, bool *discontinuity);

// Find the first page of the stream at or after `offset` on which a packet
// ends; *granule receives its granule position. Reading continues with the
// packet after the last one ending there, which starts at that position.
bool ogg_seek_page(OggReader *r, uint64_t offset, int64_t *granule, uint64_t *page_offset);

// Granule position of the last page of the stream that a packet ends on (before the limit), or -1.
int64_t ogg_last_granule(OggReader *r);

// The file's links, in order, as many as fit (a bisection on the streams' serial numbers finds where each ends).
// Reading starts again from the start of the file. Returns how many (0: no stream at all).
int ogg_find_links(OggReader *r, OggLink *links, int max);

// Choose the stream of a link whose identification header starts with `magic` (up to 8 bytes), and read from the
// link's start up to its end. False if it has none.
bool ogg_select_link(OggReader *r, const OggLink *link, const void *magic, size_t len);
