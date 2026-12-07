// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// demux.h - one track of a container file, read packet by packet.
//
// Containers: MP4/MOV (mp4.c), Matroska/WebM (mkv.c), MPEG program and
// transport streams and DVD-Video folders' titles (mpegsys.c, dvd.c), ASF (asf.c), AVI (avi.c), FLV (flv.c), IVF, and raw video
// streams: HEVC (Annex B: .hevc, .h265,
// conformance .bit) and MPEG-1/2 (.m1v, .m2v). Opening picks the
// file's first (Matroska: default) track of the kind asked for, or the one
// asked for by its place among them, and describes it in container-neutral
// terms: a codec code, the decoder configuration in one layout per codec,
// timing, and picture or sound properties, with a list of every track of
// the kind. Packets come in decode order with presentation timestamps.
#pragma once
#include "rt.h"
#include "mp4.h"

typedef enum DemuxKind {
    DEMUX_VIDEO,
    DEMUX_AUDIO,
    DEMUX_SUBTITLE,  // Matroska, MP4 and MPEG streams (DVD's, Blu-ray's)
    DEMUX_AUX_VIDEO, // MP4 (HEIF image sequences): auxiliary video tracks ('auxv': alpha planes, depth maps)
} DemuxKind;

// Codecs our decoders take, with the layout of DemuxTrack.config:
#define DEMUX_H264 MP4_FOURCC('a', 'v', 'c', '1') // AVCDecoderConfigurationRecord (avcC)
#define DEMUX_HEVC MP4_FOURCC('h', 'v', 'c', '1') // HEVCDecoderConfigurationRecord (hvcC)
#define DEMUX_VP8 MP4_FOURCC('V', 'P', '8', '0')  // none: packets are whole frames
#define DEMUX_VP9 MP4_FOURCC('v', 'p', '0', '9')  // none: packets are whole frames or superframes
#define DEMUX_AV1 MP4_FOURCC('a', 'v', '0', '1')  // AV1CodecConfigurationRecord (av1C) or none: packets are temporal units
#define DEMUX_AAC MP4_FOURCC('m', 'p', '4', 'a')  // AudioSpecificConfig
#define DEMUX_MP3 MP4_FOURCC('.', 'm', 'p', '3')  // none: packets are whole MPEG audio frames
#define DEMUX_OPUS MP4_FOURCC('O', 'p', 'u', 's') // OpusHead (RFC 7845 5.1)
#define DEMUX_VORBIS MP4_FOURCC('v', 'o', 'r', 'b') // the three headers, Xiph-laced as in Matroska
#define DEMUX_FLAC MP4_FOURCC('f', 'L', 'a', 'C') // "fLaC" and the metadata blocks, STREAMINFO first
#define DEMUX_AC3 MP4_FOURCC('a', 'c', '-', '3')  // none: packets are AC-3 or E-AC-3 syncframes (access units)
#define DEMUX_MPEG2V MP4_FOURCC('m', 'p', '2', 'v') // the sequence header, or none: packets are MPEG-1/2 video pictures with the headers before them
#define DEMUX_DTS MP4_FOURCC('d', 't', 's', 'c')  // none: packets are DTS core frames
#define DEMUX_PCM MP4_FOURCC('p', 'c', 'm', ' ')  // a PcmFormat (pcm.h): packets are whole blocks of samples
#define DEMUX_WMA MP4_FOURCC('W', 'M', 'A', '2')  // the WAVEFORMATEX and its codec data: packets are whole superframes (ASF media objects)

#define DEMUX_WMV3 MP4_FOURCC('W', 'M', 'V', '3') // the sequence header (the BITMAPINFOHEADER's extra bytes): packets are frames
#define DEMUX_WVC1 MP4_FOURCC('W', 'V', 'C', '1') // the sequence header and entry point behind start codes: packets are frames
#define DEMUX_WMV1 MP4_FOURCC('W', 'M', 'V', '1') // WMV 7: none needed: packets are frames
#define DEMUX_WMV2 MP4_FOURCC('W', 'M', 'V', '2') // WMV 8: its 4 bytes of settings (the BITMAPINFOHEADER's extra bytes): packets are frames
#define DEMUX_MPEG4V MP4_FOURCC('M', 'P', '4', 'V') // MPEG-4 Part 2 (DivX, Xvid): the headers (VOS, VOL) or none: packets are VOPs (DivX packs two) with any headers before them
#define DEMUX_MJPEG MP4_FOURCC('M', 'J', 'P', 'G')  // Motion JPEG: none: packets are whole JPEG pictures (two, one a field, when interlaced)
#define DEMUX_MP43 MP4_FOURCC('M', 'P', '4', '3')   // Microsoft MPEG-4 v3 (DivX 3): none: packets are frames
#define DEMUX_MP42 MP4_FOURCC('M', 'P', '4', '2')   // Microsoft MPEG-4 v2: none: packets are frames
#define DEMUX_MPG4 MP4_FOURCC('M', 'P', 'G', '4')   // Microsoft MPEG-4 v1: none: packets are frames
#define DEMUX_DV MP4_FOURCC('d', 'v', 's', 'd')     // DV at 25 Mb/s (and DVCPRO): none: packets are whole DIF frames
#define DEMUX_DVAUDIO MP4_FOURCC('d', 'v', 'c', 'a') // DV's sound: none: packets are whole DIF frames (raw DV's and type-1 AVI's, the video's own; QuickTime's sound track's)
#define DEMUX_H263 MP4_FOURCC('H', '2', '6', '3')   // H.263: none: packets are pictures
#define DEMUX_FLV1 MP4_FOURCC('F', 'L', 'V', '1')   // Sorenson H.263 (Flash Video's codec 2): none: packets are pictures
#define DEMUX_VC3 MP4_FOURCC('A', 'V', 'd', 'n')    // VC-3 (Avid DNxHD, DNxHR): none: packets are frames (a coding unit, or two: a field each)
#define DEMUX_PRORES MP4_FOURCC('a', 'p', 'c', 'n') // Apple ProRes: none: packets are frames, from frame_size and 'icpf' on (Matroska's V_PRORES: from the frame header on)

// Subtitles: packets are whole events, with their durations.
#define DEMUX_SRT MP4_FOURCC('S', 'R', 'T', ' ')  // none: UTF-8 text with SRT's tags (Matroska's S_TEXT/UTF8)
#define DEMUX_ASS MP4_FOURCC('A', 'S', 'S', ' ')  // the script's header (Script Info, Styles, the Events' Format): packets are an event's fields from ReadOrder on, as Matroska keeps them
#define DEMUX_VTT MP4_FOURCC('V', 'T', 'T', ' ')  // none: a WebVTT cue's text (Matroska's S_TEXT/WEBVTT)
#define DEMUX_WVTT MP4_FOURCC('w', 'v', 't', 't') // none: ISO/IEC 14496-30 samples, vttc boxes (vtte: nothing shown)
#define DEMUX_TX3G MP4_FOURCC('t', 'x', '3', 'g') // the sample entry's body: packets are 3GPP timed text samples (TS 26.245)
#define DEMUX_VOBSUB MP4_FOURCC('V', 'S', 'U', 'B') // VobSub .idx lines (size, palette) or none: packets are whole DVD subpicture units
#define DEMUX_PGS MP4_FOURCC('P', 'G', 'S', ' ')  // none: packets are whole PGS segments (type, length, body), one or more
#define DEMUX_NO_PTS INT64_MIN

// One of the file's tracks of a kind, as the container describes it.
#define DEMUX_MAX_TRACKS 32
typedef struct DemuxTrackInfo {
    uint32_t codec;      // as DemuxTrack's (0: not one we read)
    char codec_name[40]; // the container's name for it
    char lang[16];       // ISO 639-2 or BCP 47, "" if not said
    char name[96];       // its title, UTF-8, "" if none
    bool is_default;     // Matroska's FlagDefault, MP4's enabled flag
    bool forced;         // Matroska's FlagForced
    int channels;        // audio, 0 if not known
    uint32_t sample_rate;
} DemuxTrackInfo;

// What the container says to show of a track's pictures: QuickTime's and ISO/IEC 14496-12's clean aperture ('clap': a
// width, a height and the offsets of its centre from the picture's, each a fraction, numerator then denominator), or
// Matroska's PixelCrop (pixels to leave out at the left, top, right and bottom of the track's width x height); and
// their shape: QuickTime's and ISO/IEC 14496-12's pixel aspect ratio ('pasp'), or Matroska's DisplayWidth and
// DisplayHeight (in DisplayUnit 0 to 3: pixels, centimetres, inches, or an aspect ratio), the shape of the part
// shown. Either is over the bitstream's own, as FFmpeg takes them.
typedef struct DemuxAperture {
    bool clap;
    int32_t fractions[8];
    uint16_t pixel_crop[4];
    uint16_t width, height; // the track's
    uint32_t pasp[2];       // horizontal, vertical spacing; 0: not given
    uint32_t display[2];    // width, height; 0: not given
} DemuxAperture;

// The part of a w x h picture to show (x, y, width, height); false: all of it. A clean aperture is centred on the
// picture's centre moved by the offsets, its edges rounded down to whole pixels (where FFmpeg puts them too), and
// taken against the picture as decoded (DVCPRO HD's sample entries give the size it's shown at); one that doesn't
// fit in the picture isn't used. PixelCrop: pictures of the track's size.
bool demux_aperture_rect(const DemuxAperture *a, uint32_t w, uint32_t h, uint32_t rect[4]);
// The pixels' shape the container gives (par[0]:par[1], reduced) for a shown part of w x h (a display size: of the
// track's own size after PixelCrop, where it has one); false if it gives none.
bool demux_aperture_par(const DemuxAperture *a, uint32_t w, uint32_t h, uint32_t par[2]);
// Whether the container says anything of the pictures' crop or shape
bool demux_aperture_any(const DemuxAperture *a);

typedef struct DemuxTrack {
    uint32_t codec;         // one of the above, 0 for anything else
    char codec_name[40];    // the container's name for it, for messages
    const uint8_t *config;  // NULL if none
    uint32_t config_size;
    int64_t duration;       // 100 ns units, 0 if unknown
    int64_t frame_duration; // 100 ns units, 0 if unknown
    uint32_t packet_count;  // 0 if unknown
    // An elementary stream: packets carry no timestamps (DEMUX_NO_PTS), so
    // frames are numbered in output order, each frame_duration long; the
    // first packet after opening or seeking carries the time to count from.
    bool no_pts;
    // video
    uint16_t width, height;
    uint16_t rotation; // degrees to turn the picture clockwise for display
    uint16_t crop_top; // coded lines above the picture to show (D-10's VBI lines in MXF), 0 if none
    DemuxAperture aperture; // what the container says to show of the pictures
    uint16_t colr_primaries, colr_transfer, colr_matrix; // ISO/IEC 23091-2 codes, 0 if unknown
    bool colr_full_range;
    uint16_t hdr_peak; // HDR: MaxCLL, else the mastering display's peak luminance (cd/m2), 0 if not given
    bool avc_slice_groups; // a raw H.264 stream with slice groups (FMO) in some PPS, however late it comes
    // audio
    uint32_t sample_rate;
    int channels;
    // every track of the kind in the file, in its order, and which this is
    // (files with one track of a kind, or containers that don't say, list it alone)
    int count, index;
    DemuxTrackInfo list[DEMUX_MAX_TRACKS];
} DemuxTrack;

typedef struct DemuxPacket {
    const uint8_t *data; // valid until the next read or seek
    uint32_t size;
    int64_t pts;         // 100 ns units; DEMUX_NO_PTS: follows on from the packet before
    int64_t duration;    // 100 ns units, 0 if unknown
    int64_t discard_end; // 100 ns of decoded audio to drop from the end (Matroska's DiscardPadding)
    bool sync;           // decoding can start here
    bool discontinuity;  // damaged data before this packet was skipped
} DemuxPacket;

typedef struct Demux Demux;

// False if the file isn't an MP4 or Matroska file, or has no track of that
// kind; `err` then says which.
bool demux_open(Demux **out, const wchar_t *path, DemuxKind kind, char *err, size_t errcap);
// The same for the index'th track of the kind (in DemuxTrack's list); -1:
// the one demux_open picks.
bool demux_open_track(Demux **out, const wchar_t *path, DemuxKind kind, int index, char *err, size_t errcap);
void demux_close(Demux *d);

// A short name for a track's codec, for menus: "AAC", "E-AC-3", "SRT".
void demux_codec_label(const DemuxTrackInfo *t, char *out, size_t cap);

// The file's chapters (a DVD-Video title's, as dvd_chosen_title picks it, or Matroska's): where each starts, 100 ns
// on the tracks' clock, in order, as many as fit in cap. The number, 0 if it has none.
int demux_chapters(const wchar_t *path, int64_t *out, int cap);

const DemuxTrack *demux_track(const Demux *d);
const char *demux_container(const Demux *d); // "MP4", "Matroska", "WebM", "MPEG-PS", "MPEG-TS", "DVD-Video", "ASF", "AVI", "FLV", "MXF", "IVF", or "HEVC", "H.264" or "MPEG video" (raw streams)

// The next packet of the track. False at the end.
bool demux_read(Demux *d, DemuxPacket *p);

// Continue reading at the last sync packet whose timestamp is at or before
// pts (the first one if there is none). Audio packets are all sync packets:
// callers wanting pre-roll ask for an earlier time. False if it failed.
bool demux_seek(Demux *d, int64_t pts);
