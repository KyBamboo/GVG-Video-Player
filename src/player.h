// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// player.h - playback engine: decode threads, frame queue and the A/V clock.
//
// Threads:
//   video thread  reads decoded frames into a small queue
//   audio thread  reads PCM and feeds WASAPI; its playback position is the
//                 master clock
//   main thread   (the caller) pulls due frames from the queue each vsync
//
// If there is no audio (or it ends first) the clock runs off QPC instead. So
// it does while no audio device works: the audio plays silently on that clock
// and the device is tried again every second.
#pragma once
#include "rt.h"
#include "media.h"

typedef struct Player Player;

typedef struct PlayerOptions {
    ID3D11Device *device; // for GPU decoding; may be NULL
    bool allow_hw;
    float volume;         // 0..1
    bool muted;
    int audio_track;      // which audio track to start with (media_audio_tracks' order), -1: the file's default
} PlayerOptions;

typedef struct PlayerStatus {
    int64_t position;
    int64_t duration;
    bool paused;
    bool ended;
    bool has_video;
    bool has_audio;
    bool hw_decoding;
    bool audio_silent;     // no audio device works right now: playing without sound
    bool audio_on_display; // the sound comes out of the monitor (HDMI/DisplayPort)
    uint32_t video_width, video_height; // display size
    char video_codec[32];
    char audio_codec[32];
    int audio_track;   // the one playing (media_audio_tracks' order)
    bool audio_switching; // a change of audio track asked for and not yet made
    char warning[160]; // e.g. a stream that could not be decoded, or no sound
    uint32_t notice_serial; // goes up with each new notice
    char notice[160];       // e.g. why a change of audio track failed
} PlayerStatus;

// Opens `path` and starts decoding (playback starts unpaused). Returns NULL
// and fills `err` if nothing in the file can be played.
Player *player_open(const wchar_t *path, const PlayerOptions *opt, char *err, size_t errcap);
void player_close(Player *p);

void player_set_paused(Player *p, bool paused);
void player_toggle_pause(Player *p);
void player_seek(Player *p, int64_t pts);
void player_seek_relative(Player *p, int64_t delta);
void player_set_volume(Player *p, float volume, bool muted);
// Plays the file's track'th audio track from where playback is; it keeps the
// one playing if that one can't be played (PlayerStatus.notice says why).
void player_set_audio_track(Player *p, int track);
void player_status(Player *p, PlayerStatus *st);

// For the visualiser of audio-only files: `n` mono samples centred on what
// is being heard now (zeros where there are none) and their sample rate.
// Returns how many samples were real.
int player_audio_window(Player *p, float *out, int n, uint32_t *rate);

// Called once per displayed frame by the render loop. If a new frame is due,
// returns true and fills `out`; hand it back with player_release_frame after
// uploading it.
bool player_poll_frame(Player *p, VideoFrame *out);
void player_release_frame(Player *p, VideoFrame *frame);
