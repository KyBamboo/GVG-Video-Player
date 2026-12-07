// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// player.c - playback engine. See player.h.
#include "player.h"
#include "audio_out.h"
#include <avrt.h>

#define QUEUE_CAP 8
#define QUEUE_DEPTH 5                        // decoded frames buffered ahead
#define DISPLAY_LEAD (8 * HNS_PER_MS)        // frames become visible ~one vsync after present
#define AUDIO_START_WAIT (1000 * HNS_PER_MS) // longest audio waits for the first video frame
#define AUDIO_RETRY (1000 * HNS_PER_MS)      // how often a missing audio device is tried again
#define VIZ_RING (1 << 17)                   // mono samples kept for the visualiser (> 1 s at 96 kHz)
#define VIZ_GAP (50 * HNS_PER_MS)            // a jump in audio timestamps this big starts the ring over

struct Player {
    wchar_t *path;
    PlayerOptions opt;

    VideoSource *video;
    AudioSource *audio;
    HANDLE video_thread, audio_thread;
    HANDLE video_opened, audio_opened; // set when each thread has tried to open its stream
    HANDLE go;                         // set once has_video/has_audio are final
    HANDLE audio_wake;                 // pokes the audio thread when a command arrives
    MediaStatus video_status, audio_status;
    char video_err[160], audio_err[160];

    bool has_video, has_audio;
    int64_t duration;
    char warning[160];
    char audio_codec[32]; // the audio source's, copied (it changes with the track)

    volatile LONG pending_releases; // frames handed to release_async, not yet released

    SRWLOCK lock;
    CONDITION_VARIABLE cv; // wakes the video thread: queue space, seek, quit

    // ---- everything below is protected by `lock` ----
    bool quit;
    bool paused;
    bool ended;
    bool paused_at_end;
    uint32_t seek_serial;
    int64_t seek_target;
    float volume;
    bool muted;
    uint32_t volume_serial;
    int audio_track, audio_want; // playing, and asked for
    uint32_t audio_serial;       // goes up with each request
    uint32_t notice_serial;
    char notice[160];

    VideoFrame queue[QUEUE_CAP];
    int q_head, q_count;
    bool video_eof;   // the video thread has queued its last frame
    bool force_show;  // show the next frame regardless of the clock
    bool frame_shown; // a frame has been shown since the last seek (audio waits for it)
    bool audio_done;   // all audio played
    bool audio_silent; // no working device: the audio "plays" on the QPC clock until one works
    char silent_why[128];
    bool audio_on_display; // the device is a monitor's speakers
    bool hw_decoding;

    // Master clock: at QPC time clk_time the playback position was clk_pts.
    int64_t clk_pts, clk_time;
    bool clk_running;

    // Stats, logged on close.
    uint32_t frames_shown, frames_dropped;
    int64_t late_sum, late_max; // how far behind the clock frames were shown

    // Audio-only files: a mono copy of the PCM handed to the device, for the
    // visualiser (written by the audio thread, all under viz_lock).
    SRWLOCK viz_lock;
    float *viz_ring;
    uint32_t viz_rate;
    int64_t viz_start_pts; // pts of the first sample since the ring started over
    uint64_t viz_count;    // samples written since then
};

// ---------------------------------------------------------------------------
// Clock and queue (lock held)

static int64_t clock_get(Player *p)
{
    return p->clk_running ? p->clk_pts + (rt_now_hns() - p->clk_time) : p->clk_pts;
}

static void clock_freeze(Player *p)
{
    p->clk_pts = clock_get(p);
    p->clk_running = false;
}

static void clock_run(Player *p)
{
    p->clk_time = rt_now_hns();
    p->clk_running = true;
}

static bool audio_is_master(Player *p)
{
    return p->has_audio && !p->audio_done && !p->audio_silent;
}

// Releasing a decoded frame hands its surface back to the decoder, and with
// Media Foundation that can block for tens of milliseconds while the decoder
// is busy. The render thread must never wait on the decoder, so it gives
// frames to a thread-pool worker to release instead.
typedef struct ReleaseJob {
    Player *p;
    VideoFrame frame;
} ReleaseJob;

static void CALLBACK release_job(PTP_CALLBACK_INSTANCE instance, void *ctx)
{
    ReleaseJob *job = ctx;
    job->p->video->vt->release(job->p->video, &job->frame);
    InterlockedDecrement(&job->p->pending_releases);
    rt_free(job);
}

static void release_async(Player *p, VideoFrame *f)
{
    ReleaseJob *job = rt_alloc(sizeof(*job));
    job->p = p;
    job->frame = *f;
    InterlockedIncrement(&p->pending_releases);
    if (!TrySubmitThreadpoolCallback(release_job, job, NULL))
        release_job(NULL, job);
    memset(f, 0, sizeof(*f));
}

static VideoFrame queue_pop(Player *p)
{
    VideoFrame f = p->queue[p->q_head];
    p->q_head = (p->q_head + 1) % QUEUE_CAP;
    p->q_count--;
    return f;
}

static void queue_flush(Player *p, bool async)
{
    while (p->q_count) {
        VideoFrame f = queue_pop(p);
        if (async)
            release_async(p, &f);
        else
            p->video->vt->release(p->video, &f);
    }
}

// While the screen takes frames more slowly than they are due (presents held
// back by Windows, the window being dragged), a queued frame whose successor
// is already due will never be shown: player_poll_frame would drop it. The
// video thread drops such frames itself as their time passes, so decoding
// keeps the clock's pace and the frame shown next is the current one; waiting
// for the screen to take them instead let the video fall seconds behind the
// sound. Returns how long until the next queued frame is overtaken (INFINITE
// while paused, or before the first frame after a seek is up).
static DWORD drop_overtaken(Player *p)
{
    if (!p->clk_running || p->force_show || !p->frame_shown)
        return INFINITE;
    int64_t now = clock_get(p) + DISPLAY_LEAD;
    while (p->q_count >= 2) {
        int64_t next = p->queue[(p->q_head + 1) % QUEUE_CAP].pts;
        if (next > now)
            return (DWORD)RT_MIN((next - now) / HNS_PER_MS + 1, 1000);
        VideoFrame f = queue_pop(p);
        release_async(p, &f);
        p->frames_dropped++;
    }
    return INFINITE;
}

static void seek_locked(Player *p, int64_t target)
{
    if (p->duration > 0 && target > p->duration)
        target = p->duration;
    if (target < 0)
        target = 0;
    p->seek_serial++;
    p->seek_target = target;
    if (p->video)
        queue_flush(p, true);
    p->video_eof = false;
    p->force_show = true;
    p->frame_shown = false;
    p->audio_done = false;
    p->ended = false;
    if (p->paused_at_end) {
        p->paused_at_end = false;
        p->paused = false;
    }
    p->clk_pts = target;
    p->clk_running = false;
    WakeAllConditionVariable(&p->cv);
}

// Start the QPC clock when audio isn't driving it, and detect the end.
static void update_state(Player *p)
{
    if (!audio_is_master(p) && !p->clk_running && !p->paused && (p->frame_shown || !p->has_video))
        clock_run(p);

    bool video_done = !p->has_video || (p->video_eof && p->q_count == 0);
    bool audio_done = !p->has_audio || p->audio_done || (p->audio_silent && clock_get(p) >= p->duration);
    if (!p->ended && video_done && audio_done) {
        clock_freeze(p);
        if (p->duration > 0) // the last frame starts before the end; show the full time
            p->clk_pts = p->duration;
        p->ended = true;
        if (!p->paused)
            p->paused = p->paused_at_end = true;
    }
}

// ---------------------------------------------------------------------------
// Video thread

static DWORD WINAPI video_main(void *arg)
{
    Player *p = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    p->video_status = media_open_video(p->path, p->opt.device, p->opt.allow_hw, &p->video,
                                       p->video_err, sizeof(p->video_err));
    SetEvent(p->video_opened);
    if (p->video_status != MEDIA_OK)
        goto out;
    WaitForSingleObject(p->go, INFINITE);

    uint32_t serial = 0;
    bool eof = false;
    int64_t drop_before = INT64_MIN;
    for (;;) {
        AcquireSRWLockExclusive(&p->lock);
        while (!p->quit && p->seek_serial == serial && (eof || p->q_count >= QUEUE_DEPTH)) {
            DWORD wait = eof ? INFINITE : drop_overtaken(p);
            if (eof || p->q_count >= QUEUE_DEPTH)
                SleepConditionVariableSRW(&p->cv, &p->lock, wait, 0);
        }
        if (p->quit) {
            ReleaseSRWLockExclusive(&p->lock);
            break;
        }
        if (p->seek_serial != serial) {
            serial = p->seek_serial;
            drop_before = p->seek_target;
            ReleaseSRWLockExclusive(&p->lock);
            eof = !p->video->vt->seek(p->video, drop_before); // fails past the end
            if (eof) {
                AcquireSRWLockExclusive(&p->lock);
                if (p->seek_serial == serial)
                    p->video_eof = true;
                ReleaseSRWLockExclusive(&p->lock);
            }
            continue;
        }
        ReleaseSRWLockExclusive(&p->lock);

        VideoFrame f;
        if (p->video->vt->read(p->video, &f) != MEDIA_OK) {
            eof = true;
            AcquireSRWLockExclusive(&p->lock);
            if (p->seek_serial == serial)
                p->video_eof = true;
            ReleaseSRWLockExclusive(&p->lock);
            SetEvent(p->audio_wake); // audio may be waiting for a first frame that never comes
            continue;
        }
        // After a seek, decoding restarts at a keyframe; skip up to the target.
        if (f.pts + f.duration <= drop_before) {
            p->video->vt->release(p->video, &f);
            continue;
        }

        AcquireSRWLockExclusive(&p->lock);
        if (p->seek_serial != serial || p->quit) {
            ReleaseSRWLockExclusive(&p->lock);
            p->video->vt->release(p->video, &f); // decoded before a seek: stale
            continue;
        }
        p->queue[(p->q_head + p->q_count) % QUEUE_CAP] = f;
        p->q_count++;
        if (f.texture)
            p->hw_decoding = true;
        ReleaseSRWLockExclusive(&p->lock);
    }

    AcquireSRWLockExclusive(&p->lock);
    queue_flush(p, false);
    ReleaseSRWLockExclusive(&p->lock);
    while (p->pending_releases > 0) // frames still being released by workers use the source
        Sleep(1);
    p->video->vt->close(p->video);
    p->video = NULL;
out:
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
// Audio thread

typedef struct AudioState {
    Player *p;
    AudioOut out;
    uint32_t frame_bytes, rate;
    AudioChunk chunk;
    uint32_t chunk_pos;
    bool have_chunk;
    uint32_t serial, track_serial;
    int64_t drop_before;
    int64_t base_pts; // pts of the first frame written since the last reset
    bool base_set;
    bool eof, started, running, done;
    int64_t wait_start;
} AudioState;

static void audio_drop_chunk(AudioState *a)
{
    if (a->have_chunk) {
        a->p->audio->vt->release(a->p->audio, &a->chunk);
        a->have_chunk = false;
    }
}

// Flush the device and restart decoding at `target`.
static void audio_restart(AudioState *a, int64_t target)
{
    audio_drop_chunk(a);
    if (a->out.client)
        audio_out_reset(&a->out);
    a->started = a->running = a->eof = a->base_set = a->done = false;
    a->drop_before = target;
    // A seek past the last audio sample fails (e.g. seeking to the very end):
    // there is nothing left to play from here.
    if (!a->p->audio->vt->seek(a->p->audio, target))
        a->eof = true;
    a->wait_start = rt_now_hns();
}

static void audio_report_done(AudioState *a)
{
    Player *p = a->p;
    a->done = true;
    AcquireSRWLockExclusive(&p->lock);
    if (p->seek_serial == a->serial)
        p->audio_done = true;
    ReleaseSRWLockExclusive(&p->lock);
}

static float pcm_sample(const uint8_t *data, size_t i, bool is_float, int bytes)
{
    if (is_float)
        return ((const float *)data)[i];
    const uint8_t *s = data + i * (size_t)bytes;
    switch (bytes) {
    case 1: return (float)((int)s[0] - 128) / 128.0f;
    case 2: return (float)(int16_t)(s[0] | s[1] << 8) / 32768.0f;
    case 3: return (float)((int32_t)((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24) >> 8) / 8388608.0f;
    default: return (float)(int32_t)((uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24)
                  / 2147483648.0f;
    }
}

// Keeps a mono copy of `frames` frames of PCM starting at `pts`.
static void viz_push(Player *p, const WAVEFORMATEX *wf, const uint8_t *data, uint32_t frames, int64_t pts)
{
    if (!p->viz_ring)
        return;
    bool is_float = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT
                 || (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && ((const WAVEFORMATEXTENSIBLE *)wf)->SubFormat.Data1 == 3);
    int ch = RT_MAX((int)wf->nChannels, 1), bytes = wf->wBitsPerSample / 8;
    float scale = 1.0f / (float)ch;
    AcquireSRWLockExclusive(&p->viz_lock);
    int64_t expect = p->viz_start_pts + rt_muldiv64((int64_t)p->viz_count, HNS_PER_SEC, p->viz_rate);
    int64_t gap = pts - expect;
    if (!p->viz_count || gap > VIZ_GAP || gap < -VIZ_GAP) { // a seek: start over
        p->viz_start_pts = pts;
        p->viz_count = 0;
    }
    for (uint32_t f = 0; f < frames; f++) {
        float sum = 0;
        for (int c = 0; c < ch; c++)
            sum += pcm_sample(data, (size_t)f * ch + c, is_float, bytes);
        p->viz_ring[(p->viz_count + f) & (VIZ_RING - 1)] = sum * scale;
    }
    p->viz_count += frames;
    ReleaseSRWLockExclusive(&p->viz_lock);
}

// (Re)open the default device and resume at the clock: after headphones were
// unplugged, or once a missing device works again.
static bool audio_reopen(AudioState *a, char *err, size_t errcap)
{
    Player *p = a->p;
    audio_drop_chunk(a);
    audio_out_close(&a->out);
    if (!audio_out_open(&a->out, p->audio->format, err, errcap))
        return false;
    AcquireSRWLockExclusive(&p->lock);
    int64_t now = clock_get(p);
    float volume = p->volume;
    bool muted = p->muted;
    p->audio_silent = false;
    p->audio_on_display = a->out.on_display;
    ReleaseSRWLockExclusive(&p->lock);
    audio_out_set_volume(&a->out, volume, muted);
    audio_restart(a, now);
    return true;
}

// No working device (e.g. the display's speakers while it sleeps): play on
// without sound, the clock running off QPC, and keep trying the device.
static void audio_go_silent(AudioState *a, const char *why)
{
    Player *p = a->p;
    rt_log("audio: %s; playing without sound until a device works", why);
    audio_drop_chunk(a);
    audio_out_close(&a->out);
    a->started = a->running = false;
    AcquireSRWLockExclusive(&p->lock);
    p->audio_silent = true;
    rt_strcpy(p->silent_why, sizeof(p->silent_why), why);
    ReleaseSRWLockExclusive(&p->lock);
}

// The visualiser's ring at the sound's rate (audio-only files)
static void viz_setup(Player *p, uint32_t rate)
{
    AcquireSRWLockExclusive(&p->viz_lock);
    if (!p->viz_ring)
        p->viz_ring = rt_alloc(VIZ_RING * sizeof(float));
    p->viz_rate = rate;
    p->viz_count = 0;
    ReleaseSRWLockExclusive(&p->viz_lock);
}

// Another audio track, asked for while playing: opened before the one playing
// is let go, so a track that can't be played leaves things as they were.
static bool audio_switch(AudioState *a, int track, bool *device_ok, char *err, size_t errcap)
{
    Player *p = a->p;
    AudioSource *next = NULL;
    char why[160];
    MediaStatus st = media_open_audio_track(p->path, track, &next, why, sizeof(why));
    AcquireSRWLockExclusive(&p->lock);
    if (st != MEDIA_OK) {
        rt_snprintf(p->notice, sizeof(p->notice), "Can't play audio track %d: %s", track + 1,
                    why[0] ? why : "no decoder for it");
        p->notice_serial++;
        p->audio_want = p->audio_track;
        ReleaseSRWLockExclusive(&p->lock);
        rt_log("audio: track %d: %s", track + 1, why);
        return false;
    }
    ReleaseSRWLockExclusive(&p->lock);
    audio_drop_chunk(a);
    p->audio->vt->close(p->audio);
    p->audio = next;
    a->frame_bytes = next->format->nBlockAlign;
    a->rate = next->format->nSamplesPerSec;
    if (!p->has_video)
        viz_setup(p, a->rate);
    AcquireSRWLockExclusive(&p->lock);
    rt_strcpy(p->audio_codec, sizeof(p->audio_codec), next->codec);
    p->audio_track = next->track;
    int64_t now = clock_get(p);
    ReleaseSRWLockExclusive(&p->lock);
    rt_log("audio: now track %d, %s, %u Hz, %u channels", next->track + 1, next->codec,
           (unsigned)next->format->nSamplesPerSec, (unsigned)next->format->nChannels);
    // The device in the new format, from where playback is
    if (*device_ok) {
        *device_ok = audio_reopen(a, err, errcap);
        if (!*device_ok)
            audio_go_silent(a, err);
    } else {
        audio_restart(a, now);
    }
    return true;
}

static DWORD WINAPI audio_main(void *arg)
{
    Player *p = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    AudioState *a = rt_alloc(sizeof(*a));
    a->p = p;

    p->audio_status = media_open_audio_track(p->path, p->opt.audio_track, &p->audio, p->audio_err, sizeof(p->audio_err));
    if (p->audio_status != MEDIA_OK && p->opt.audio_track >= 0) { // that track can't be played: the default one
        rt_log("audio: track %d: %s", p->opt.audio_track + 1, p->audio_err);
        rt_snprintf(p->notice, sizeof(p->notice), "Can't play audio track %d: %s", p->opt.audio_track + 1, p->audio_err);
        p->notice_serial++;
        p->audio_status = media_open_audio(p->path, &p->audio, p->audio_err, sizeof(p->audio_err));
    }
    if (p->audio_status == MEDIA_OK) {
        rt_strcpy(p->audio_codec, sizeof(p->audio_codec), p->audio->codec);
        p->audio_track = p->audio_want = p->audio->track;
    }
    char err[128];
    bool device_ok = false;
    if (p->audio_status == MEDIA_OK) {
        device_ok = audio_out_open(&a->out, p->audio->format, err, sizeof(err));
        if (device_ok)
            p->audio_on_display = a->out.on_display;
        else
            audio_go_silent(a, err);
    }
    SetEvent(p->audio_opened);
    if (p->audio_status != MEDIA_OK)
        goto out;
    WaitForSingleObject(p->go, INFINITE);

    DWORD task_index = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Playback", &task_index);
    a->frame_bytes = p->audio->format->nBlockAlign;
    a->rate = p->audio->format->nSamplesPerSec;
    if (!p->has_video) // the visualiser shows what is heard
        viz_setup(p, a->rate);
    a->drop_before = INT64_MIN;
    a->wait_start = rt_now_hns();
    uint32_t volume_serial = 0;
    int64_t retry_at = rt_now_hns() + AUDIO_RETRY;

    for (;;) {
        AcquireSRWLockExclusive(&p->lock);
        bool quit = p->quit, paused = p->paused;
        bool video_ready = p->frame_shown || p->video_eof || !p->has_video;
        uint32_t serial = p->seek_serial, vserial = p->volume_serial, tserial = p->audio_serial;
        int64_t target = p->seek_target;
        float volume = p->volume;
        bool muted = p->muted;
        int want = p->audio_want;
        ReleaseSRWLockExclusive(&p->lock);
        if (quit)
            break;

        if (tserial != a->track_serial) { // another audio track
            a->track_serial = tserial;
            if (audio_switch(a, want, &device_ok, err, sizeof(err))) {
                volume_serial = vserial - 1; // the new device's volume
                retry_at = rt_now_hns() + AUDIO_RETRY;
                continue;
            }
        }

        if (serial != a->serial) {
            a->serial = serial;
            audio_restart(a, target);
        }
        if (!device_ok) { // playing without sound: try the device again now and then
            int64_t now = rt_now_hns();
            if (now >= retry_at) {
                retry_at = now + AUDIO_RETRY;
                device_ok = audio_reopen(a, err, sizeof(err));
                if (device_ok) {
                    rt_log("audio: device works again");
                    volume_serial = vserial; // audio_reopen set the volume
                    continue;
                }
            }
            WaitForSingleObject(p->audio_wake, 100);
            continue;
        }
        if (vserial != volume_serial) {
            volume_serial = vserial;
            audio_out_set_volume(&a->out, volume, muted);
        }
        if (a->started && paused == a->running) {
            if (paused)
                audio_out_stop(&a->out);
            else
                audio_out_start(&a->out);
            a->running = !paused;
        }

        bool progress = false;

        // Decode the next chunk.
        if (!a->have_chunk && !a->eof) {
            progress = true;
            if (p->audio->vt->read(p->audio, &a->chunk) != MEDIA_OK) {
                a->eof = true;
            } else {
                a->have_chunk = true;
                a->chunk_pos = 0;
                if (a->chunk.pts < a->drop_before) { // trim what lies before a seek target
                    int64_t skip = rt_muldiv64(a->drop_before - a->chunk.pts, a->rate, HNS_PER_SEC) * a->frame_bytes;
                    if (skip >= (int64_t)a->chunk.size)
                        audio_drop_chunk(a);
                    else
                        a->chunk_pos = (uint32_t)skip;
                }
                if (a->have_chunk && !a->base_set) {
                    a->base_pts = a->chunk.pts + rt_muldiv64(a->chunk_pos / a->frame_bytes, HNS_PER_SEC, a->rate);
                    a->base_set = true;
                }
            }
        }

        // Feed the device.
        if (a->have_chunk) {
            int32_t writable = audio_out_writable(&a->out);
            if (writable < 0) { // headphones unplugged, the display went to sleep...
                rt_log("audio: device lost, reopening");
                device_ok = audio_reopen(a, err, sizeof(err));
                if (!device_ok) {
                    audio_go_silent(a, err);
                    retry_at = rt_now_hns() + AUDIO_RETRY;
                }
                continue;
            }
            uint32_t frames = RT_MIN((uint32_t)writable, (a->chunk.size - a->chunk_pos) / a->frame_bytes);
            if (frames && audio_out_write(&a->out, a->chunk.data + a->chunk_pos, frames)) {
                viz_push(p, p->audio->format, a->chunk.data + a->chunk_pos, frames,
                         a->chunk.pts + rt_muldiv64(a->chunk_pos / a->frame_bytes, HNS_PER_SEC, a->rate));
                a->chunk_pos += frames * a->frame_bytes;
                progress = true;
            }
            if (a->chunk_pos + a->frame_bytes > a->chunk.size)
                audio_drop_chunk(a);
        }

        // Start once the buffer is full (or the stream ended) and the first
        // video frame is on screen, so both begin together.
        if (!a->started && a->base_set && !paused) {
            bool filled = a->have_chunk || a->eof || audio_out_queued(&a->out) >= a->out.buffer_frames / 2;
            bool waited = rt_now_hns() - a->wait_start > AUDIO_START_WAIT;
            if (filled && (video_ready || waited)) {
                audio_out_start(&a->out);
                a->started = a->running = true;
            }
        }

        // Publish the playback position as the master clock.
        if (a->running && !a->done) {
            int64_t played, qpc;
            if (audio_out_position(&a->out, &played, &qpc)) {
                AcquireSRWLockExclusive(&p->lock);
                if (p->seek_serial == a->serial && !p->paused) {
                    p->clk_pts = a->base_pts + played;
                    p->clk_time = qpc;
                    p->clk_running = true;
                }
                ReleaseSRWLockExclusive(&p->lock);
            }
        }

        if (a->eof && !a->have_chunk && !a->done) {
            if (!a->base_set || (a->started && audio_out_queued(&a->out) == 0))
                audio_report_done(a);
        }

        if (!progress) {
            HANDLE wait[2] = { a->out.event, p->audio_wake };
            WaitForMultipleObjects(2, wait, FALSE, 50);
        }
    }

    audio_drop_chunk(a);
    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
out:
    audio_out_close(&a->out);
    if (p->audio) {
        p->audio->vt->close(p->audio);
        p->audio = NULL;
    }
    rt_free(a);
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------------------
// Public API (main thread)

Player *player_open(const wchar_t *path, const PlayerOptions *opt, char *err, size_t errcap)
{
    Player *p = rt_alloc(sizeof(*p));
    p->path = rt_wcsdup(path);
    p->opt = *opt;
    InitializeSRWLock(&p->lock);
    InitializeSRWLock(&p->viz_lock);
    InitializeConditionVariable(&p->cv);
    p->volume = opt->volume;
    p->muted = opt->muted;
    p->volume_serial = 1;
    p->force_show = true;
    p->video_opened = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->audio_opened = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->go = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->audio_wake = CreateEventW(NULL, FALSE, FALSE, NULL);

    p->video_thread = CreateThread(NULL, 0, video_main, p, 0, NULL);
    p->audio_thread = CreateThread(NULL, 0, audio_main, p, 0, NULL);
    HANDLE opened[2] = { p->video_opened, p->audio_opened };
    WaitForMultipleObjects(2, opened, TRUE, INFINITE);

    p->has_video = p->video_status == MEDIA_OK;
    p->has_audio = p->audio_status == MEDIA_OK;
    if (!p->has_video && !p->has_audio) {
        const char *why = p->video_status != MEDIA_NO_STREAM ? p->video_err
                        : p->audio_status != MEDIA_NO_STREAM ? p->audio_err
                                                             : "The file has no audio or video";
        rt_strcpy(err, errcap, why);
        player_close(p);
        return NULL;
    }
    if (!p->has_video && p->video_status != MEDIA_NO_STREAM)
        rt_strcpy(p->warning, sizeof(p->warning), p->video_err);
    else if (!p->has_audio && p->audio_status != MEDIA_NO_STREAM)
        rt_strcpy(p->warning, sizeof(p->warning), p->audio_err);
    if (p->warning[0])
        rt_log("player: %s", p->warning);

    int64_t vd = p->has_video ? p->video->duration : 0;
    int64_t ad = p->has_audio ? p->audio->duration : 0;
    p->duration = RT_MAX(vd, ad);
    SetEvent(p->go);
    return p;
}

void player_close(Player *p)
{
    if (!p)
        return;
    AcquireSRWLockExclusive(&p->lock);
    p->quit = true;
    WakeAllConditionVariable(&p->cv);
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->go);
    SetEvent(p->audio_wake);
    if (p->frames_shown)
        rt_log("player: %u frames shown, %u dropped, late avg %.1f ms max %.1f ms", p->frames_shown,
               p->frames_dropped, (double)p->late_sum / p->frames_shown / HNS_PER_MS,
               (double)p->late_max / HNS_PER_MS);
    HANDLE threads[2] = { p->video_thread, p->audio_thread };
    WaitForMultipleObjects(2, threads, TRUE, INFINITE);
    CloseHandle(p->video_thread);
    CloseHandle(p->audio_thread);
    CloseHandle(p->video_opened);
    CloseHandle(p->audio_opened);
    CloseHandle(p->go);
    CloseHandle(p->audio_wake);
    rt_free(p->viz_ring);
    rt_free(p->path);
    rt_free(p);
}

int player_audio_window(Player *p, float *out, int n, uint32_t *rate)
{
    memset(out, 0, (size_t)n * sizeof(float));
    AcquireSRWLockExclusive(&p->lock);
    int64_t now = clock_get(p);
    ReleaseSRWLockExclusive(&p->lock);
    int got = 0;
    AcquireSRWLockShared(&p->viz_lock);
    *rate = p->viz_rate;
    if (p->viz_ring && p->viz_count) {
        int64_t first = rt_muldiv64(now - p->viz_start_pts, p->viz_rate, HNS_PER_SEC) - n / 2;
        int64_t oldest = (int64_t)p->viz_count - VIZ_RING, end = (int64_t)p->viz_count;
        for (int i = 0; i < n; i++) {
            int64_t k = first + i;
            if (k >= 0 && k >= oldest && k < end) {
                out[i] = p->viz_ring[k & (VIZ_RING - 1)];
                got++;
            }
        }
    }
    ReleaseSRWLockShared(&p->viz_lock);
    return got;
}

void player_set_paused(Player *p, bool paused)
{
    AcquireSRWLockExclusive(&p->lock);
    if (p->ended && !paused) {
        seek_locked(p, 0); // play again from the start
        p->paused = false;
    } else if (paused != p->paused) {
        p->paused = paused;
        p->paused_at_end = false;
        if (paused)
            clock_freeze(p);
        else if (!audio_is_master(p) && (p->frame_shown || !p->has_video))
            clock_run(p);
        // With audio as master, the audio thread restarts the clock.
    }
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->audio_wake);
}

void player_toggle_pause(Player *p)
{
    AcquireSRWLockExclusive(&p->lock);
    bool paused = p->paused;
    ReleaseSRWLockExclusive(&p->lock);
    player_set_paused(p, !paused);
}

void player_seek(Player *p, int64_t pts)
{
    AcquireSRWLockExclusive(&p->lock);
    seek_locked(p, pts);
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->audio_wake);
}

void player_seek_relative(Player *p, int64_t delta)
{
    AcquireSRWLockExclusive(&p->lock);
    seek_locked(p, clock_get(p) + delta);
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->audio_wake);
}

void player_set_audio_track(Player *p, int track)
{
    if (!p->has_audio)
        return;
    AcquireSRWLockExclusive(&p->lock);
    p->audio_want = track;
    p->audio_serial++;
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->audio_wake);
}

void player_set_volume(Player *p, float volume, bool muted)
{
    AcquireSRWLockExclusive(&p->lock);
    p->volume = volume;
    p->muted = muted;
    p->volume_serial++;
    ReleaseSRWLockExclusive(&p->lock);
    SetEvent(p->audio_wake);
}

void player_status(Player *p, PlayerStatus *st)
{
    memset(st, 0, sizeof(*st));
    AcquireSRWLockExclusive(&p->lock);
    int64_t pos = clock_get(p);
    if (p->duration > 0 && pos > p->duration)
        pos = p->duration;
    st->position = pos < 0 ? 0 : pos;
    st->duration = p->duration;
    st->paused = p->paused;
    st->ended = p->ended;
    st->hw_decoding = p->hw_decoding;
    st->audio_silent = p->audio_silent;
    st->audio_on_display = p->audio_on_display;
    if (p->audio_silent)
        rt_snprintf(st->warning, sizeof(st->warning), "No sound: %s", p->silent_why);
    else
        rt_strcpy(st->warning, sizeof(st->warning), p->warning);
    rt_strcpy(st->audio_codec, sizeof(st->audio_codec), p->has_audio ? p->audio_codec : "");
    st->audio_track = p->audio_track;
    st->audio_switching = p->audio_want != p->audio_track;
    st->notice_serial = p->notice_serial;
    rt_strcpy(st->notice, sizeof(st->notice), p->notice);
    ReleaseSRWLockExclusive(&p->lock);
    st->has_video = p->has_video;
    st->has_audio = p->has_audio;
    if (p->has_video) {
        st->video_width = p->video->display_width;
        st->video_height = p->video->display_height;
    }
    rt_strcpy(st->video_codec, sizeof(st->video_codec), p->has_video ? p->video->codec : "");
}

bool player_poll_frame(Player *p, VideoFrame *out)
{
    bool got = false, first = false;
    AcquireSRWLockExclusive(&p->lock);
    update_state(p);
    if (p->q_count && p->force_show) {
        *out = queue_pop(p);
        got = first = true;
        p->force_show = false;
        p->frame_shown = true;
        if (!audio_is_master(p))
            p->clk_pts = out->pts;
    } else if (p->q_count) {
        // Show the newest due frame and drop any older ones we were too late for.
        int64_t now = clock_get(p) + DISPLAY_LEAD;
        while (p->q_count && p->queue[p->q_head].pts <= now) {
            if (got) {
                release_async(p, out);
                p->frames_dropped++;
            }
            *out = queue_pop(p);
            got = true;
        }
        if (got && p->clk_running) {
            int64_t late = RT_MAX(0, now - DISPLAY_LEAD - out->pts);
            p->late_sum += late;
            p->late_max = RT_MAX(p->late_max, late);
        }
    }
    if (got) {
        p->frames_shown++;
        WakeAllConditionVariable(&p->cv);
    }
    ReleaseSRWLockExclusive(&p->lock);
    if (first)
        SetEvent(p->audio_wake); // audio starts once the first frame is up
    return got;
}

void player_release_frame(Player *p, VideoFrame *frame)
{
    release_async(p, frame);
}
