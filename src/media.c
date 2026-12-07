// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// media.c - picks a decoder backend for a file.
#include "media.h"
#include <mfapi.h>

int media_decode_threads;
bool media_deinterlace = true;

bool media_startup(void)
{
    return SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
}

void media_shutdown(void)
{
    MFShutdown();
}

// The container's crop and pixel shape over another source's frames (the part of each picture demux_aperture_rect
// gives for its size, the shape demux_aperture_par gives), and the display size to match.
typedef struct CropSource {
    VideoSource base;
    VideoSource *in;
    DemuxAperture aperture;
    bool sideways;            // turned a quarter for display
    uint32_t w, h;            // the last picture's size
    bool cropped;             // and whether it has a part to show
    uint32_t rect[4];         // which: x, y, width, height (all of it, if not)
    bool has_par;             // the container's pixel shape for it
    uint32_t par[2];
    bool has_first;           // the first frame, decoded on opening (its size gives the window's), not yet read
    VideoFrame first;
} CropSource;

// The inner source's description, which can change as it decodes (a backend moving between GPU and software), with
// the display size the part shown in the container's pixel shape, or else the same fraction of the inner one as the
// part shown is of the picture
static void crop_sync(CropSource *s)
{
    VideoSource *in = s->in;
    s->base.backend = in->backend;
    memcpy(s->base.codec, in->codec, sizeof(s->base.codec));
    s->base.duration = in->duration;
    s->base.fps = in->fps;
    s->base.hardware = in->hardware;
    s->base.display_width = in->display_width;
    s->base.display_height = in->display_height;
    if (s->has_par) {
        uint32_t dw = (uint32_t)(((uint64_t)s->rect[2] * s->par[0] + s->par[1] / 2) / s->par[1]), dh = s->rect[3];
        s->base.display_width = s->sideways ? dh : dw;
        s->base.display_height = s->sideways ? dw : dh;
    } else if (s->cropped) {
        uint32_t fw = s->sideways ? s->rect[3] : s->rect[2], fh = s->sideways ? s->rect[2] : s->rect[3];
        uint32_t pw = s->sideways ? s->h : s->w, ph = s->sideways ? s->w : s->h;
        s->base.display_width = (uint32_t)(((uint64_t)in->display_width * fw + pw / 2) / pw);
        s->base.display_height = (uint32_t)(((uint64_t)in->display_height * fh + ph / 2) / ph);
    }
}

// The part of a w x h picture to show and its pixels' shape, worked out again for each new size
static void crop_size(CropSource *s, uint32_t w, uint32_t h)
{
    if (w == s->w && h == s->h)
        return;
    s->w = w, s->h = h;
    const DemuxAperture *a = &s->aperture;
    bool crops = a->clap || (a->pixel_crop[0] | a->pixel_crop[1] | a->pixel_crop[2] | a->pixel_crop[3]);
    s->cropped = crops && demux_aperture_rect(a, w, h, s->rect);
    if (s->cropped)
        rt_log("media: the container's crop: %ux%u at %u,%u of %ux%u", s->rect[2], s->rect[3], s->rect[0], s->rect[1], w, h);
    else if (crops)
        rt_log("media: the container's crop doesn't fit %ux%u pictures: all shown", w, h);
    if (!s->cropped)
        s->rect[0] = s->rect[1] = 0, s->rect[2] = w, s->rect[3] = h;
    s->has_par = demux_aperture_par(a, s->rect[2], s->rect[3], s->par);
    if (s->has_par)
        rt_log("media: the container's pixel aspect: %u:%u (%ux%u shown as %ux%u)", s->par[0], s->par[1], s->rect[2],
               s->rect[3], (uint32_t)(((uint64_t)s->rect[2] * s->par[0] + s->par[1] / 2) / s->par[1]), s->rect[3]);
}

static MediaStatus crop_read(VideoSource *vs, VideoFrame *out)
{
    CropSource *s = (CropSource *)vs;
    MediaStatus st = MEDIA_OK;
    if (s->has_first) {
        *out = s->first;
        s->has_first = false;
    } else if ((st = s->in->vt->read(s->in, out)) != MEDIA_OK) {
        return st;
    }
    VideoFormat *f = &out->format;
    crop_size(s, f->crop_w ? f->crop_w : f->width, f->crop_h ? f->crop_h : f->height);
    if (s->cropped) {
        f->crop_x += s->rect[0];
        f->crop_y += s->rect[1];
        f->crop_w = s->rect[2];
        f->crop_h = s->rect[3];
    }
    if (s->has_par)
        f->par_num = s->par[0], f->par_den = s->par[1];
    crop_sync(s);
    return st;
}

static void crop_release(VideoSource *vs, VideoFrame *frame)
{
    CropSource *s = (CropSource *)vs;
    s->in->vt->release(s->in, frame);
}

static void crop_drop_first(CropSource *s)
{
    if (s->has_first)
        s->in->vt->release(s->in, &s->first);
    s->has_first = false;
}

static bool crop_seek(VideoSource *vs, int64_t pts)
{
    CropSource *s = (CropSource *)vs;
    crop_drop_first(s);
    return s->in->vt->seek(s->in, pts);
}

static void crop_close(VideoSource *vs)
{
    CropSource *s = (CropSource *)vs;
    crop_drop_first(s);
    s->in->vt->close(s->in);
    rt_free(s);
}

static const VideoSourceVtbl crop_vtbl = { crop_read, crop_release, crop_seek, crop_close };

void media_container_crop(const wchar_t *path, VideoSource **src)
{
    Demux *d;
    char err[160];
    if (!demux_open(&d, path, DEMUX_VIDEO, err, sizeof(err)))
        return;
    const DemuxTrack *t = demux_track(d);
    const DemuxAperture *a = &t->aperture;
    CropSource *s = demux_aperture_any(a) ? rt_alloc(sizeof(*s)) : NULL;
    if (s) {
        s->in = *src;
        s->base.vt = &crop_vtbl;
        s->aperture = *a;
        s->sideways = t->rotation == 90 || t->rotation == 270;
        if (a->clap)
            rt_log("media: %s's clean aperture: %d/%d x %d/%d, centre moved %d/%d, %d/%d", demux_container(d),
                   a->fractions[0], a->fractions[1], a->fractions[2], a->fractions[3], a->fractions[4], a->fractions[5],
                   a->fractions[6], a->fractions[7]);
        else if (a->pixel_crop[0] | a->pixel_crop[1] | a->pixel_crop[2] | a->pixel_crop[3])
            rt_log("media: %s's PixelCrop: %u, %u, %u, %u", demux_container(d), a->pixel_crop[0], a->pixel_crop[1],
                   a->pixel_crop[2], a->pixel_crop[3]);
        if (a->display[0] && a->display[1])
            rt_log("media: %s's display size: %u x %u", demux_container(d), a->display[0], a->display[1]);
        else if (a->pasp[0] && a->pasp[1])
            rt_log("media: %s's pixel aspect ratio (pasp): %u:%u", demux_container(d), a->pasp[0], a->pasp[1]);
        // The first picture's size, for the window's: on the thread that will read the rest (the player's video
        // thread, compare's); else the track's
        if (s->in->vt->read(s->in, &s->first) == MEDIA_OK) {
            const VideoFormat *f = &s->first.format;
            s->has_first = true;
            crop_size(s, f->crop_w ? f->crop_w : f->width, f->crop_h ? f->crop_h : f->height);
        } else {
            crop_size(s, t->width, t->height);
        }
        crop_sync(s);
        *src = &s->base;
    }
    demux_close(d);
}

// Our own decoders first; Media Foundation covers the rest. If both fail and
// ours recognised the file, its reason is the more useful one.
MediaStatus media_open_video(const wchar_t *path, ID3D11Device *device, bool allow_hw,
                             VideoSource **out, char *err, size_t errcap)
{
    static MediaStatus (*const native[])(const wchar_t *, ID3D11Device *, bool, VideoSource **, char *, size_t) = {
        hevc_open_video,
        h264_open_video,
        vp9_open_video,
        vp8_open_video,
        av1_open_video,
        mpeg2_open_video,
        vc1_open_video,
        wmv8_open_video,
        h263_open_video, // (before MPEG-4 Part 2: its short-header tracks)
        mpeg4_open_video,
        mjpeg_open_video,
        theora_open_video,
        dv_open_video,
        vc3_open_video,
        prores_open_video,
    };
    char native_err[160] = "";
    MediaStatus st = MEDIA_UNSUPPORTED;
    for (size_t i = 0; i < RT_COUNTOF(native) && st == MEDIA_UNSUPPORTED && !native_err[0]; i++) {
        st = native[i](path, device, allow_hw, out, native_err, sizeof(native_err));
        if (st == MEDIA_OK) {
            rt_log("media: video via %s", (*out)->backend);
            media_container_crop(path, out); // (Media Foundation's frames: as its own apertures say)
            return st;
        }
    }
    if (native_err[0])
        rt_log("media: native decoder: %s", native_err);
    st = mf_open_video(path, device, allow_hw, out, err, errcap);
    if (st == MEDIA_OK) {
        rt_log("media: video via %s", (*out)->backend);
    } else if (native_err[0]) {
        rt_strcpy(err, errcap, native_err);
        if (st == MEDIA_NO_STREAM) // ours found one, even where Media Foundation finds none
            st = MEDIA_UNSUPPORTED;
    } else if (st == MEDIA_NO_STREAM) {
        // Media Foundation can't read the file (FLV, say), but our demuxer finds a video track that no decoder
        // takes (VP6, Sorenson H.263): say so rather than play the sound as if there were no picture
        Demux *d;
        char why[160];
        if (demux_open(&d, path, DEMUX_VIDEO, why, sizeof(why))) {
            char name[48];
            demux_codec_label(&demux_track(d)->list[demux_track(d)->index], name, sizeof(name));
            rt_snprintf(err, errcap, "%s video isn't one GVG decodes", name);
            demux_close(d);
            st = MEDIA_UNSUPPORTED;
        }
    }
    return st;
}

MediaStatus media_open_picture_track(const wchar_t *path, DemuxKind kind, int index, VideoSource **out, char *err,
                                     size_t errcap)
{
    MediaStatus st = hevc_open_picture_track(path, kind, index, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        st = av1_open_picture_track(path, kind, index, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED && !err[0])
        rt_strcpy(err, errcap, "neither HEVC nor AV1");
    return st;
}

// A backend that recognises the file but can't decode its audio (an MP4 or
// Matroska track in another codec) answers MEDIA_NO_STREAM, which stops the
// search: the file-scanning backends after it mustn't guess at it.
// A track other than the first is in a container: only track_open_audio, the
// demuxers' backend, is asked for one.
static MediaStatus open_native(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap)
{
    static MediaStatus (*const native[])(const wchar_t *, AudioSource **, char *, size_t) = {
        flac_open_audio,
        ogg_open_audio,
        ac3_open_audio,
        mp3_open_audio,
    };
    // pcm first: it goes by the file's first bytes, and audio samples can look like anything to a scanner
    MediaStatus st = track > 0 ? MEDIA_UNSUPPORTED : pcm_open_audio(path, out, err, errcap);
    if (st == MEDIA_UNSUPPORTED)
        st = track_open_audio(path, track, out, err, errcap);
    for (size_t i = 0; i < RT_COUNTOF(native) && st == MEDIA_UNSUPPORTED && track <= 0; i++)
        st = native[i](path, out, err, errcap);
    return st;
}

MediaStatus media_open_native_audio(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap)
{
    return open_native(path, track, out, err, errcap);
}

// A file our demuxers read for its video, with no sound in it that they see.
static bool ours_without_audio(const wchar_t *path)
{
    Demux *d;
    char err[160];
    if (demux_open(&d, path, DEMUX_AUDIO, err, sizeof(err))) {
        demux_close(d);
        return false;
    }
    if (!demux_open(&d, path, DEMUX_VIDEO, err, sizeof(err)))
        return false;
    demux_close(d);
    return true;
}

MediaStatus media_open_audio_track(const wchar_t *path, int track, AudioSource **out, char *err, size_t errcap)
{
    char native_err[160] = "";
    MediaStatus st = open_native(path, track, out, native_err, sizeof(native_err));
    if (st == MEDIA_OK) {
        rt_log("media: audio via %s (track %d)", (*out)->backend, (*out)->track + 1);
        return st;
    }
    st = mf_open_audio(path, track, out, err, errcap);
    if (st == MEDIA_OK) {
        rt_log("media: audio via %s (track %d)", (*out)->backend, (*out)->track + 1);
    } else if (track < 0 && st != MEDIA_NO_STREAM && ours_without_audio(path)) {
        // Media Foundation can't open a file that we can (MPEG-4 Part 2 in MPEG-TS, say), and we find no sound in
        // it: a silent video, not an error
        rt_log("media: %s; no audio track in the file", err);
        rt_strcpy(err, errcap, "No audio track");
        st = MEDIA_NO_STREAM;
    }
    return st;
}

MediaStatus media_open_audio(const wchar_t *path, AudioSource **out, char *err, size_t errcap)
{
    return media_open_audio_track(path, -1, out, err, errcap);
}

int media_audio_tracks(const wchar_t *path, DemuxTrackInfo *out, int cap)
{
    Demux *d;
    char err[160];
    if (demux_open(&d, path, DEMUX_AUDIO, err, sizeof(err))) {
        const DemuxTrack *t = demux_track(d);
        int n = RT_MIN(t->count, cap);
        memcpy(out, t->list, (size_t)n * sizeof(*out));
        demux_close(d);
        return n;
    }
    return mf_audio_tracks(path, out, cap);
}
