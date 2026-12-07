// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// mp4.h - ISO base media file (MP4/MOV) demuxer.
//
// Reads the moov box, expands each track's sample tables (stts, ctts, stsc,
// stsz, stco, stss) into one flat array, and reads samples by index with
// positional file reads. A fragmented file's samples (moof: tfhd, tfdt, trun,
// with mvex/trex's defaults) are added to the same array at open.
#pragma once
#include "rt.h"
#include "pcm.h"

#define MP4_FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

typedef struct Mp4Sample {
    uint64_t offset;
    uint32_t size;
    bool sync;
    int64_t pts; // presentation time in 100 ns units, edit list applied
} Mp4Sample;

typedef struct Mp4Track {
    uint32_t id;
    uint32_t tkhd_flags; // 1: enabled
    char lang[4];        // mdhd's, "" if none or 'und'
    uint32_t handler; // 'vide', 'soun', ...
    uint32_t codec;   // sample entry type: 'hvc1', 'avc1', 'mp4a', ...
    uint32_t timescale;
    int64_t duration; // 100 ns units
    uint16_t width, height;
    uint8_t *config; // decoder configuration box's body (hvcC, avcC, esds, dOps, dfLa; vttC), or tx3g's sample entry
    uint32_t config_size;
    uint16_t colr_primaries, colr_transfer, colr_matrix; // from 'colr' nclx, 0 if absent
    uint16_t max_cll, mastering_max; // HDR: 'clli''s MaxCLL, 'mdcv''s peak (cd/m2), 0 if absent
    uint16_t rotation; // from the 'tkhd' matrix: degrees to turn the picture clockwise for display
    bool colr_full_range;
    bool has_clap;
    uint32_t pasp[2]; // 'pasp': the pixel aspect ratio (horizontal, vertical spacing), 0 if absent
    int32_t clap[8]; // 'clap': the clean aperture's width, height and its centre's horizontal and vertical offsets,
                     // each a fraction (numerator, denominator)
    // HEIF image sequences (ISO/IEC 23008-12 7): an auxiliary track's ('auxv') 'auxl' reference to the track it
    // belongs to, and its 'auxi' type (the alpha URN...); a 'prem' reference (premultiplied colour); the edit
    // list's repeat flag
    uint32_t auxl, prem;
    char aux_type[64];
    bool repeat;
    int64_t tkhd_duration, edit_duration; // the movie's timescale (tkhd's -1: indefinite); the edits' together
    uint32_t movie_timescale;
    struct Mp4Edit { int64_t seg_hns, media_hns; } *edits; // its edit list (media_hns -1: an empty edit), 100 ns
    int edit_count;
    int64_t media_start_hns, delay_hns; // what the samples' pts have had applied: pts = cts - start + delay
    uint16_t channels; // from the audio sample entry
    uint32_t sample_rate;
    // uncompressed audio: its sample size, and what QuickTime's 'lpcm', its 'enda' box
    // and ISO's 'pcmC' add to that
    uint16_t sample_bits;
    uint32_t lpcm_flags, lpcm_frame_bytes;
    uint32_t qt_packet_samples, qt_packet_bytes; // QuickTime's version 1 sound description: samples a packet, bytes a frame (all channels' packets)
    bool little_endian;
    bool have_pcmc;
    Mp4Sample *samples; // decode order
    uint32_t sample_count;
} Mp4Track;

typedef struct Mp4File {
    HANDLE file;
    uint64_t size;
    Mp4Track *tracks;
    int track_count;
} Mp4File;

// Returns false with a reason if the file isn't a (supported) MP4.
bool mp4_open(Mp4File *m, const wchar_t *path, char *err, size_t errcap);
void mp4_close(Mp4File *m);

// First track with this handler type, or NULL. Any of the text handlers
// ('text', 'sbtl', 'subt') finds them all; 'vide' finds HEIF's 'pict' tracks too.
Mp4Track *mp4_find_track(Mp4File *m, uint32_t handler);
// The same, the n'th such track (from 0).
Mp4Track *mp4_nth_track(Mp4File *m, uint32_t handler, int n);
bool mp4_is_text(uint32_t handler);

// Read a whole sample into *buf, growing it as needed.
bool mp4_read_sample(Mp4File *m, const Mp4Track *t, uint32_t index, uint8_t **buf, uint32_t *cap);

// The layout of a track of uncompressed audio; false if it isn't one. Its
// samples are then whole chunks, or pieces of them, rather than single frames.
bool mp4_pcm_format(const Mp4Track *t, PcmFormat *f);

// Index of the last sync sample whose presentation time is <= pts.
uint32_t mp4_sync_sample_before(const Mp4Track *t, int64_t pts);
