// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media.h - decoder backend interface.
//
// A backend turns a file into decoded video frames and PCM audio chunks. The
// player opens one VideoSource and one AudioSource per file and drives each
// from its own thread, so a backend only has to be safe for that pattern:
// read/seek/close from the owning thread, release from any thread.
//
// Backends, tried in this order:
//   media_hevc.c  ours: MP4/Matroska demuxers + HEVC parser, pixels by the GPU or our software decoder
//   media_h264.c  ours: the same for H.264
//   media_vp9.c   ours: demuxers + VP9 frame headers, pixels by the GPU or our software decoder
//   media_vp8.c   ours: Matroska/WebM demuxer + VP8 software decoder
//   media_av1.c   ours: MP4/Matroska/IVF demuxers + AV1 software decoder (src/av1, from dav1d)
//   media_mpeg4.c ours: AVI/MP4/Matroska demuxers + MPEG-4 Part 2 software decoder (DivX, Xvid)
//   media_theora.c ours: Ogg reader + Theora software decoder
//   media_pcm.c   ours: WAV, AIFF and AU files (audio)
//   media_track.c ours: MP4/Matroska/MPEG/ASF demuxers + AAC, MP3, Opus, Vorbis, FLAC, AC-3/E-AC-3, WMA, PCM decoders (audio)
//   media_mp3.c   ours: MP3 file scanner + Layer III decoder (audio)
//   media_flac.c  ours: FLAC file reader + FLAC decoder (audio)
//   media_ogg.c   ours: Ogg reader + Opus and Vorbis decoders (audio)
//   media_ac3.c   ours: AC-3/E-AC-3 file scanner + decoder (audio)
//   media_mf.c    Windows Media Foundation (formats Windows knows)
#pragma once
#include "rt.h"
#include "demux.h"
#include <d3d11.h>
#include <mmreg.h>

typedef enum PixelFormat {
    PIXFMT_NONE,
    PIXFMT_NV12, // 8-bit 4:2:0, Y plane then interleaved UV plane
    PIXFMT_P010, // 10-bit NV12 in 16-bit words
    PIXFMT_BGRA, // 8-bit packed RGB
} PixelFormat;

typedef enum ColorMatrix {
    COLOR_BT601,
    COLOR_BT709,
    COLOR_BT2020,
} ColorMatrix;

typedef struct VideoFormat {
    PixelFormat pixfmt;
    uint32_t width, height;                  // size of the decoded surface
    uint32_t crop_x, crop_y, crop_w, crop_h; // visible part of it
    uint32_t par_num, par_den;               // pixel aspect ratio
    ColorMatrix matrix;
    bool full_range;
    uint8_t primaries, transfer; // H.273's colour primaries and transfer characteristics: the bitstream's, else the
                                 // container's (0: neither says; 2: unspecified)
    uint16_t peak;     // HDR: the content's brightest (MaxCLL), else its mastering display's peak, cd/m2 (0: not said)
    uint16_t rotation; // degrees to turn the picture clockwise for display: 0, 90, 180 or 270
    uint8_t depth[2];  // P010: the bit depths of luma and chroma in the top bits (0: 10)
    uint8_t interlaced; // fields woven, for the renderer to deinterlace (NV12): 0 no, 1 the top field first, 2 the bottom
} VideoFormat;

typedef struct VideoFrame {
    int64_t pts;      // 100 ns units
    int64_t duration; // 100 ns units, 0 if unknown
    VideoFormat format;

    // A frame lives either on the GPU or in system memory.
    ID3D11Texture2D *texture; // GPU: a slice of a (possibly array) texture
    UINT subresource;
    const uint8_t *plane[2];  // CPU: plane pointers and signed pitches
    int32_t pitch[2];

    // Where the picture above is 4:2:0 made from a decoder's 4:2:2 or 4:4:4 (software H.264 and HEVC; AV1 under
    // gvg --compare --yuv), that decoder's own planes, for gvg --compare --yuv: Y, Cb, Cr (4:2:2: half width, full
    // height; 4:4:4: full size; G, B, R for RGB streams), samples of full_bps bytes at their own depths (2: the
    // value in the low bits); NULL otherwise
    // A picture track's frames (media_open_picture_track) have them whatever their format.
    const uint8_t *full[3];
    int32_t full_pitch[3]; // bytes
    uint8_t full_bps;
    uint8_t full_chroma;   // chroma_format_idc: 2 or 3 (picture tracks: 0 to 3)
    uint8_t full_bits;     // their luma's bit depth

    void *priv[4]; // backend-private
} VideoFrame;

typedef struct AudioChunk {
    int64_t pts; // 100 ns units
    const uint8_t *data;
    uint32_t size; // bytes
    void *priv[2];
} AudioChunk;

typedef enum MediaStatus {
    MEDIA_OK,
    MEDIA_EOF,
    MEDIA_NO_STREAM,   // file has no stream of this kind
    MEDIA_UNSUPPORTED, // stream exists but nothing can decode it
    MEDIA_ERROR,
} MediaStatus;

typedef struct VideoSource VideoSource;
typedef struct VideoSourceVtbl {
    MediaStatus (*read)(VideoSource *s, VideoFrame *out);
    void (*release)(VideoSource *s, VideoFrame *frame);
    bool (*seek)(VideoSource *s, int64_t pts);
    void (*close)(VideoSource *s);
} VideoSourceVtbl;

struct VideoSource {
    const VideoSourceVtbl *vt;
    const char *backend;
    char codec[32];
    int64_t duration;
    double fps;
    uint32_t display_width, display_height; // visible size with aspect ratio and rotation applied
    bool hardware; // frames are decoded on the GPU
};

typedef struct AudioSource AudioSource;
typedef struct AudioSourceVtbl {
    MediaStatus (*read)(AudioSource *s, AudioChunk *out);
    void (*release)(AudioSource *s, AudioChunk *chunk);
    bool (*seek)(AudioSource *s, int64_t pts);
    void (*close)(AudioSource *s);
} AudioSourceVtbl;

struct AudioSource {
    const AudioSourceVtbl *vt;
    const char *backend;
    char codec[32];
    int64_t duration;
    const WAVEFORMATEX *format; // PCM or float, interleaved
    int track;                  // which of the file's audio tracks (media_audio_tracks' order), 0 if it has one
};

// Threads for software decoding: 0 means one per processor (--threads).
extern int media_decode_threads;

// Interlaced pictures of our own decoders are deinterlaced (not for
// --compare, which wants the decoder's own pictures; --no-deinterlace).
extern bool media_deinterlace;

// Must be called once per process before opening anything.
bool media_startup(void);
void media_shutdown(void);

// `device` receives GPU frames; pass NULL (or allow_hw = false) for CPU frames.
// On failure `err` receives a human-readable reason.
MediaStatus media_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw,
                             VideoSource **out, char *err, size_t errcap);
// Where the file's video track has a crop or a pixel shape the container gives (QuickTime's clean aperture and
// 'pasp', Matroska's PixelCrop and DisplayWidth/DisplayHeight), *src wrapped so that its frames show only that part,
// in that shape (media_open_video does this for our own decoders).
void media_container_crop(const wchar_t *path, VideoSource **src);
MediaStatus media_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
// The track'th audio track of the file (as media_audio_tracks lists them); -1: the default one.
MediaStatus media_open_audio_track(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap);
// Only our own audio decoders (for --compare): the track'th audio track, -1 the default one.
MediaStatus media_open_native_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap);
// The picture viewer's image sequences (HEIF's, AVIF's): the index'th track of the kind (DEMUX_VIDEO, which takes
// HEIF's 'pict' tracks, or DEMUX_AUX_VIDEO; -1: the first) of HEVC or AV1, decoded in software, each frame with the
// decoder's own planes in VideoFrame.full whatever its format.
MediaStatus media_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                     size_t errcap);
MediaStatus hevc_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                    size_t errcap);
MediaStatus av1_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                   size_t errcap);

// The file's audio tracks, from our demuxers, else as Media Foundation sees
// them; 0 if it can't tell (a file of one stream, such as an MP3).
int media_audio_tracks(const wchar_t *path, DemuxTrackInfo *out, int cap);

// Backend entry points (media.c tries them in order).
MediaStatus hevc_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap);
MediaStatus h264_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap);
MediaStatus vp9_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap);
MediaStatus vp8_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap);
MediaStatus mpeg2_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap);
MediaStatus vc1_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap);
MediaStatus mpeg4_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap);
MediaStatus wmv8_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap);
MediaStatus h263_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                            size_t errcap);
MediaStatus mjpeg_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                             size_t errcap);
MediaStatus theora_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                              size_t errcap);
MediaStatus dv_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                          size_t errcap);
MediaStatus vc3_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap);
MediaStatus prores_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                              size_t errcap);
extern bool vc1_native_interlace; // (gvg --compare sets it; interlaced VC-1 is ours now)
extern bool vc1_mf_interlace;     // interlaced VC-1 sequences to Media Foundation instead (--mf-interlaced-vc1)
MediaStatus av1_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw, VideoSource **out, char *err,
                           size_t errcap);
MediaStatus mf_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw,
                          VideoSource **out, char *err, size_t errcap);
extern bool mf_video_p010;           // Media Foundation's video as P010 where it can (gvg --compare --ref mf)
extern bool mf_video_no_postprocess; // without the decoder's own post-filter (gvg --compare --ref mf)
MediaStatus pcm_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
MediaStatus track_open_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap);
MediaStatus mp3_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
MediaStatus ac3_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
MediaStatus flac_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
MediaStatus ogg_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap);
MediaStatus mf_open_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap);
int mf_audio_tracks(const wchar_t *path, DemuxTrackInfo *out, int cap);
