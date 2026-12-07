// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// main.c - entry point, window, input and on-screen display.
//
// There is no CRT, so there is no main()/WinMain(): the linker points the
// process entry at gvg_entry, which parses the command line itself and ends
// with ExitProcess.
//
// Usage: gvg [options] [file]
//   --no-hwdec              decode on the CPU
//   --no-deinterlace        show interlaced MPEG-2, H.264 and VC-1 frames as they are (both fields woven)
//   --mf-interlaced-vc1     leave interlaced VC-1 to Media Foundation, as before GVG decoded it
//   --threads N             CPU decoding threads (default: one per core)
//   --volume N              start volume, 0-100
//   --start SEC             start playback at SEC seconds
//   --fullscreen            start in fullscreen
//   --repeat                start with repeat on (play the file again when it ends)
//   --screenshot-dir DIR    where S saves screenshots (default: Pictures)
//   --quit-after SEC        close after SEC seconds (for scripted tests)
//   --shot SEC FILE.png     save the window contents at SEC seconds (repeatable)
//   --audio-outage SEC LEN  act as if the audio device were gone from SEC for LEN seconds (for tests)
//   --audio-track N         start with the file's N'th audio track
//   --sub FILE              show the subtitles of FILE (.srt, .ass, .ssa, .vtt; .idx/.sub, .sup pictures)
//   --sub-track N           show the file's N'th subtitle track (0: none)
//   --cycle-audio SEC       switch to the next audio track at SEC seconds (for tests)
//   --title N               a DVD-Video folder's N'th title (default: the longest)
//   --next-chapter SEC      go to the next chapter at SEC seconds (for tests)
//   --next-file SEC         go to the next file in the folder at SEC seconds, as its arrow does (for tests)
//   --switch-title SEC N    play the DVD's N'th title from SEC seconds, as its menu does (for tests)
//   --page N                a TIFF with pages: start at its N'th
//   --next-page SEC         turn to the next page at SEC seconds, as Page Down does (for tests)
//   --path-box SEC          open the path box at SEC seconds, as clicking the name does (for tests)
//   --copy-path SEC         press its Copy at SEC seconds (for tests)
//   --window-size W,H       start with the window's inside W x H pixels (for tests)
//   --video-pattern T,P,N   a test frame in transfer T, primaries P, peak N cd/m2, instead of a file (for tests)
//   --display-profile F     show pictures for the display profile F (or "srgb") (for tests)
//   --display-wide W[,H]    show pictures as for a display in wide colour: SDR white W, headroom H (for tests)
//   --register              list GVG in Windows' Open with and Default apps for this user (assoc.c)
//   --unregister            take it out again
//   --install               copy it to Program Files and register that for every user (asks for admin)
//   --uninstall             remove the installed copy and its registration
#include "rt.h"
#include "media.h"
#include "player.h"
#include "audio_out.h"
#include "nowplaying.h"
#include "render.h"
#include "subs.h"
#include "subrender.h"
#include "dvd.h"
#include "folder.h"
#include "image.h"
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <dwmapi.h>

#define APP_NAME L"GVG Player"
#define CLASS_NAME L"GVGPlayerWindow"
#define OSD_TIMEOUT (2 * HNS_PER_SEC)
#define NOTICE_TIMEOUT (1 * HNS_PER_SEC)
#define SEEK_STEP (5 * HNS_PER_SEC)
#define SEEK_BIG_STEP (60 * HNS_PER_SEC)
#define MAX_CHAPTERS 256
#define BACK_STEP (10 * HNS_PER_SEC)    // the skip back button
#define FORWARD_STEP (30 * HNS_PER_SEC) // the skip forward button
#define TIMER_MODAL 1 // draws while a modal loop (moving, sizing, a menu, a dialog) keeps run_loop from it
#define MAX_SHOTS 8
#define MAX_SUB_FILES 8
#define CMD_AUDIO 1000     // + track
#define CMD_SUB_OFF 2000
#define CMD_SUB_TRACK 2001 // + track
#define CMD_SUB_FILE 3000  // + file
#define CMD_SUB_LOAD 4000
#define CMD_TITLE 5000     // + a DVD's title - 1
#define MAX_DVD_TITLES 100

typedef struct UiRect {
    float x, y, w, h;
} UiRect;

// The control bar's buttons: three at the left (then the time), four at the right.
typedef enum Button {
    BTN_PLAY,
    BTN_BACK,
    BTN_FORWARD,
    BTN_TRACKS, // audio and subtitles: a menu
    BTN_REPEAT,
    BTN_VOLUME, // mutes
    BTN_FULLSCREEN,
    BTN_COUNT,
} Button;

typedef struct ScriptedShot {
    int64_t at;
    const wchar_t *path;
} ScriptedShot;

typedef struct App {
    HWND hwnd;
    Renderer r;
    Player *player;
    PlayerStatus st;
    wchar_t *path;
    char error[256];
    bool allow_hw;
    float volume;
    bool muted;
    bool repeat; // play the file again when it ends
    bool display_profile_forced; // --display-profile: pictures go to that profile's colours, whatever the monitor
    bool was_silent;           // the last status had no working audio device
    EXECUTION_STATE awake;     // what we last asked of SetThreadExecutionState

    bool fullscreen;
    WINDOWPLACEMENT placement;
    float dpi; // 1.0 at 96 DPI
    bool dirty;
    int64_t osd_until;
    int64_t notice_until;
    wchar_t notice[160];
    bool dragging;
    int mouse_x, mouse_y;
    const wchar_t *screenshot_dir;
    wchar_t pending_shot[MAX_PATH * 2]; // S pressed: saved with the next frame
    bool file_dialog;                   // an Open dialog is up (on its own thread)

    // How frames reached the screen, logged at exit: renders once the swap chain
    // was ready for one or after the wait for it timed out, the longest time
    // between two renders during playback and the slowest Present.
    struct {
        uint32_t ready, timed_out, stalls;
        int64_t last, max_gap, max_present;
    } rstat;

    // Scripted runs (tests).
    int64_t start_time;
    int64_t quit_after;
    ScriptedShot shots[MAX_SHOTS];
    int shot_count, shot_next;

    TextSprite t_title, t_time, t_status, t_center, t_sub, t_notice;
    TextSprite t_buttons[BTN_COUNT];
    TextSprite t_nav[2];
    // The file's name in the middle of the bottom bar; clicked, the path box over the window: its full path in a
    // field, a Copy button beside it
    TextSprite t_name, t_path_title, t_path, t_copy, t_close;
    UiRect name_rc;          // where the name was drawn (name_shown)
    bool name_shown;
    float bar_h;             // the bottom panel's height as last drawn (taller with the name on a line of its own)
    bool path_box;
    wchar_t full_path[1040]; // what it shows: the path made whole (a relative one from the command line too)
    int64_t copied_until;    // the Copy button says "Copied" till then
    int64_t path_box_at, copy_path_at; // --path-box, --copy-path (tests)
    int pattern[3];          // --video-pattern: transfer, primaries, peak (tests); pattern_on once it's up
    bool pattern_on;
    wchar_t *nav[2];  // the files before and after this one in its folder (folder.c), NULL where there is none
    bool keep_size;   // the next open_file leaves the window's size alone (going through the folder)
    int64_t next_file_at; // --next-file
    int64_t next_page_at; // --next-page

    // A picture on show (then there's no player)
    ImageSprite picture;
    uint32_t pic_w, pic_h; // its own size (what's shown may be scaled down)
    char pic_format[48];
    int pic_page, pic_pages; // a picture with pages (TIFF): which is shown (0 the first), how many
    int next_page;           // the page the next open shows
    TextSprite t_pic_info;
    ImageAnim anim;         // an animated picture's frames (GIF)
    Image anim_frame;
    int64_t anim_next;      // when its next frame is due
    float zoom;             // 0: fitted to the window; else window pixels to a picture pixel
    float pan_x, pan_y;     // zoomed in: the picture's point (its own pixels) at the window's middle
    bool panning;           // dragging it
    int pan_mx, pan_my;
    float pan_x0, pan_y0;
    NowPlaying np; // the audio-only screen

    // Tracks
    int start_audio_track;       // --audio-track, for the first file
    int start_sub;               // --sub-track - 1, -1: none, -2: as the file says
    const wchar_t *start_sub_file;
    int64_t cycle_audio_at;      // --cycle-audio
    int64_t next_chapter_at;     // --next-chapter
    int64_t switch_title_at;     // --switch-title
    int switch_title;
    int64_t chapters[MAX_CHAPTERS]; // where the file's chapters start, in order
    int chapter_count;
    wchar_t name[MAX_PATH];      // what the file is called on screen: its name, or a DVD's (and title)
    int next_title;              // the DVD title the next open plays (--title, the menu); 0: the longest
    DvdTitleInfo dvd_titles[MAX_DVD_TITLES];
    int dvd_title_count;         // 0: not a DVD
    int dvd_title;               // the one playing, from 1
    bool audio_listed;
    DemuxTrackInfo audio_tracks[DEMUX_MAX_TRACKS];
    int audio_count;
    DemuxTrackInfo sub_tracks[DEMUX_MAX_TRACKS]; // the file's own
    int sub_count;
    wchar_t sub_files[MAX_SUB_FILES][MAX_PATH]; // beside it, or dropped on it
    int sub_file_count;
    int sub_sel;                 // -1 none, then the tracks, then the files
    Subs *subs;
    SubRender *subrender;
    int subs_shown;              // events drawn last frame (logged when it changes)
    int subs_logged;
    uint32_t player_notice;      // the player's last notice shown
} App;

static App app;

static float S(float v)
{
    return v * app.dpi;
}

static void utf8_to_wide(const char *s, wchar_t *out, int cap)
{
    rt_utf8_to_wide(s, out, cap);
}

static int strcmp_ascii(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

static bool wcs_same(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

// ---------------------------------------------------------------------------
// Layout

static UiRect seek_bar_rect(void)
{
    UiRect b = { S(16), (float)app.r.height - S(58), (float)app.r.width - S(32), S(14) };
    return b;
}

// Buttons sit under the seek bar: play, back and forward at the left, repeat,
// volume and fullscreen at the right.
static UiRect button_rect(Button b)
{
    float s = S(36), right = (float)app.r.width - S(10) - s;
    float x = b <= BTN_FORWARD ? S(10) + (float)b * s : right - (float)(BTN_FULLSCREEN - b) * s;
    UiRect r = { x, (float)app.r.height - S(46), s, s };
    return r;
}

static bool point_in(UiRect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

// The button under (x, y), or BTN_COUNT
static Button button_at(int x, int y)
{
    for (int b = 0; b < BTN_COUNT; b++)
        if (point_in(button_rect((Button)b), x, y))
            return (Button)b;
    return BTN_COUNT;
}

static float snap(float v)
{
    return (float)(int)(v + 0.5f);
}

static bool osd_visible(int64_t now)
{
    if (app.path_box) // (the controls stay while the path box is up)
        return true;
    if (app.picture.srv) // a picture: the controls go when the mouse rests, as in playback
        return now < app.osd_until;
    return !app.player || app.st.paused || app.dragging || now < app.osd_until;
}

// The previous (side 0) and next (1) arrows at the window's left and right edges, halfway down, shown with the
// other controls where there is a file that way
static UiRect nav_rect(int side)
{
    float s = S(44);
    UiRect r = { side ? (float)app.r.width - S(12) - s : S(12), snap(((float)app.r.height - s) * 0.5f), s, s };
    return r;
}

static bool nav_shown(int side, int64_t now)
{
    return app.nav[side] && osd_visible(now);
}

// The arrow under (x, y): 0 or 1, -1 for none
static int nav_at(int x, int y, int64_t now)
{
    for (int side = 0; side < 2; side++)
        if (nav_shown(side, now) && point_in(nav_rect(side), x, y))
            return side;
    return -1;
}

// The button under (x, y) that is showing: all of them in playback, only fullscreen for a picture
static Button control_at(int x, int y, int64_t now)
{
    if (!osd_visible(now))
        return BTN_COUNT;
    if (app.player)
        return button_at(x, y);
    if (app.picture.srv && point_in(button_rect(BTN_FULLSCREEN), x, y))
        return BTN_FULLSCREEN;
    return BTN_COUNT;
}

static void show_osd(void)
{
    app.osd_until = rt_now_hns() + OSD_TIMEOUT;
    app.dirty = true;
}

static void show_notice(const char *fmt, ...) __attribute__((format(gnu_printf, 1, 2)));
static void show_notice(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    rt_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    utf8_to_wide(buf, app.notice, ARRAY_COUNT(app.notice));
    app.notice_until = rt_now_hns() + NOTICE_TIMEOUT;
    app.dirty = true;
}

// ---------------------------------------------------------------------------
// OSD

static void draw_centered(TextSprite *t, const char *text, int px, bool bold, float y)
{
    wchar_t w[160];
    utf8_to_wide(text, w, ARRAY_COUNT(w));
    renderer_text_set(&app.r, t, w, px, bold);
    renderer_draw_text(&app.r, t, (float)(int)(((float)app.r.width - (float)t->width) * 0.5f), y, 1.0f);
}

// A button's symbol in Windows' icon font (Segoe MDL2 Assets)
static wchar_t button_glyph(Button b, const PlayerStatus *st)
{
    switch (b) {
    case BTN_PLAY:
        return st->paused ? 0xE768 : 0xE769; // Play (also once playback has ended: it plays again), Pause
    case BTN_BACK:
        return 0xED3C; // SkipBack10
    case BTN_FORWARD:
        return 0xED3D; // SkipForward30
    case BTN_TRACKS:
        return 0xE7F0; // ClosedCaption
    case BTN_REPEAT:
        return 0xE8EE; // RepeatAll
    case BTN_VOLUME:
        if (app.muted)
            return 0xE74F; // Mute
        return app.volume <= 0.0f ? 0xE992 : app.volume < 0.34f ? 0xE993 : app.volume < 0.67f ? 0xE994 : 0xE995;
    default:
        return app.fullscreen ? 0xE73F : 0xE740; // BackToWindow, FullScreen
    }
}

static void draw_button(Button b, const PlayerStatus *st)
{
    Renderer *r = &app.r;
    UiRect rc = button_rect(b);
    if (point_in(rc, app.mouse_x, app.mouse_y))
        renderer_fill_shape(r, SHAPE_ELLIPSE, rc.x, rc.y, rc.w, rc.h, 1, 1, 1, 0.18f);
    TextSprite *t = &app.t_buttons[b];
    renderer_icon_set(r, t, button_glyph(b, st), (int)S(b == BTN_PLAY ? 18 : 16));
    float x = snap(rc.x + (rc.w - (float)t->width) * 0.5f), y = snap(rc.y + (rc.h - (float)t->height) * 0.5f);
    if ((b == BTN_REPEAT && app.repeat) || (b == BTN_TRACKS && app.subs)) { // on: in the accent colour, with a dot under it
        renderer_draw_text_rgb(r, t, x, y, 0.30f, 0.62f, 1.0f, 1.0f);
        float d = snap(S(4));
        renderer_fill_shape(r, SHAPE_ELLIPSE, snap(rc.x + (rc.w - d) * 0.5f), snap(rc.y + rc.h - S(5)), d, d, 0.30f,
                            0.62f, 1.0f, 1.0f);
    } else {
        renderer_draw_text(r, t, x, y, 1.0f);
    }
}

static void draw_buttons(const PlayerStatus *st)
{
    for (int b = 0; b < BTN_COUNT; b++)
        draw_button((Button)b, st);
}

// The scale a picture fits the window at (never enlarged)
static float picture_fit(void)
{
    float W = (float)app.r.width, H = (float)app.r.height;
    return RT_MIN(1.0f, RT_MIN(W / (float)app.pic_w, H / (float)app.pic_h));
}

static float picture_scale(void)
{
    return app.zoom > 0 ? app.zoom : picture_fit();
}

// Zoomed in, the middle kept where the picture still fills the window (or centred along a side it doesn't fill)
static void clamp_pan(void)
{
    float s = picture_scale(), W = (float)app.r.width / s, H = (float)app.r.height / s;
    float pw = (float)app.pic_w, ph = (float)app.pic_h;
    app.pan_x = pw <= W ? pw / 2 : RT_CLAMP(app.pan_x, W / 2, pw - W / 2);
    app.pan_y = ph <= H ? ph / 2 : RT_CLAMP(app.pan_y, H / 2, ph - H / 2);
}

// A picture, fitted to the window (never enlarged) and centred, or zoomed in around (pan_x, pan_y)
static void draw_picture(void)
{
    float W = (float)app.r.width, H = (float)app.r.height, s = picture_scale();
    if (app.zoom > 0)
        clamp_pan();
    float cx = app.zoom > 0 ? app.pan_x : (float)app.pic_w / 2, cy = app.zoom > 0 ? app.pan_y : (float)app.pic_h / 2;
    // (what's shown may be a scaled-down copy: it is stretched over the picture's own size)
    float w = snap((float)app.pic_w * s), h = snap((float)app.pic_h * s);
    renderer_draw_image(&app.r, &app.picture, snap(W / 2 - cx * s), snap(H / 2 - cy * s), w, h, NULL, 0, 1.0f);
}

// Zoom by factor, keeping the picture's point under (mx, my) where it is; back to fitted at or below the fit
static void zoom_picture(float factor, int mx, int my)
{
    if (!app.picture.srv)
        return;
    float W = (float)app.r.width, H = (float)app.r.height, s0 = picture_scale(), fit = picture_fit();
    float cx = app.zoom > 0 ? app.pan_x : (float)app.pic_w / 2, cy = app.zoom > 0 ? app.pan_y : (float)app.pic_h / 2;
    float px = cx + ((float)mx - W / 2) / s0, py = cy + ((float)my - H / 2) / s0; // the point under the mouse
    float s1 = RT_MIN(s0 * factor, 32.0f);
    if (s1 <= fit * 1.001f) {
        app.zoom = 0;
        show_notice("Fit");
    } else {
        app.zoom = s1;
        app.pan_x = px - ((float)mx - W / 2) / s1;
        app.pan_y = py - ((float)my - H / 2) / s1;
        clamp_pan();
        show_notice("%d%%", (int)(s1 * 100.0f + 0.5f));
    }
    app.dirty = true;
}

static void zoom_picture_to(float scale)
{
    if (!app.picture.srv)
        return;
    zoom_picture(scale > 0 ? scale / picture_scale() : 0.0f, (int)app.r.width / 2, (int)app.r.height / 2);
}

// Whether the zoomed picture is bigger than the window, so that dragging moves it
static bool picture_pannable(void)
{
    float s = picture_scale();
    return app.picture.srv && app.zoom > 0 && ((float)app.pic_w * s > (float)app.r.width + 0.5f ||
                                               (float)app.pic_h * s > (float)app.r.height + 0.5f);
}

static void draw_nav(int64_t now);

// The file's name in the middle of the bottom bar, between what's at its left (up to `left`) and right (from
// `right`), cut with an ellipsis to fit (nothing if there's no room); kept in name_rc for clicks, which open the
// path box
static void draw_name(float left, float right, float y)
{
    Renderer *r = &app.r;
    float W = (float)r->width, room = right - left - S(32);
    app.name_shown = false;
    if (room < S(48) || !app.name[0])
        return;
    renderer_text_set_fit(r, &app.t_name, app.name, (int)S(15), true, (int)room);
    float w = (float)app.t_name.width, x = snap((W - w) * 0.5f); // in the middle if it fits there, else beside
    x = RT_MAX(x, snap(left + S(16)));
    x = RT_MIN(x, snap(right - S(16) - w));
    UiRect rc = { x - S(8), y - S(5), w + S(16), (float)app.t_name.height + S(10) };
    app.name_rc = rc;
    app.name_shown = true;
    if (app.path_box || point_in(rc, app.mouse_x, app.mouse_y))
        renderer_fill_rounded(r, rc.x, rc.y, rc.w, rc.h, S(6), 0, 1, 1, 1, 0.16f);
    renderer_draw_text(r, &app.t_name, x, y, 1.0f);
}

// The path box: a panel in the middle of the window, its title, the field with the path (wrapped), Copy beside it,
// a close button in its corner
typedef struct PathBox {
    UiRect panel, field, copy, close;
    float title_x, title_y, text_x, text_y;
} PathBox;

static PathBox path_box_layout(void)
{
    Renderer *r = &app.r;
    float W = (float)r->width, H = (float)r->height, pad = S(20);
    float pw = RT_MIN(W - S(32), S(640)), copy_w = S(88), gap = S(10), row = S(36);
    float fw = pw - 2 * pad - copy_w - gap, inner = RT_MAX(fw - S(24), S(40));
    renderer_text_set(r, &app.t_path_title, L"File path", (int)S(15), true);
    int lines = (int)((H - S(100)) / S(21)); // (as many lines as the window has room for, 2 to 16)
    renderer_text_set_wrapped(r, &app.t_path, app.full_path, (int)S(15), false, (int)inner, RT_CLAMP(lines, 2, 16));
    float fh = RT_MAX(row, (float)app.t_path.height + S(18));
    float ph = pad + (float)app.t_path_title.height + S(14) + fh + pad;
    PathBox b;
    b.panel = (UiRect){ snap((W - pw) * 0.5f), snap(RT_MAX((H - ph) * 0.5f - S(24), S(8))), pw, snap(ph) };
    b.title_x = b.panel.x + pad;
    b.title_y = b.panel.y + pad - S(2);
    b.field = (UiRect){ b.panel.x + pad, snap(b.title_y + (float)app.t_path_title.height + S(14)), snap(fw), snap(fh) };
    b.copy = (UiRect){ b.field.x + b.field.w + gap, b.field.y, copy_w, row };
    b.close = (UiRect){ b.panel.x + pw - S(42), b.panel.y + S(10), S(32), S(32) };
    b.text_x = b.field.x + S(12);
    b.text_y = snap(b.field.y + (fh - (float)app.t_path.height) * 0.5f);
    return b;
}

static void draw_path_box(int64_t now)
{
    Renderer *r = &app.r;
    float W = (float)r->width, H = (float)r->height;
    PathBox b = path_box_layout();
    renderer_fill_rect(r, 0, 0, W, H, 0, 0, 0, 0.45f); // (the rest of the window dimmed)
    renderer_fill_rounded(r, b.panel.x, b.panel.y + S(6), b.panel.w, b.panel.h, S(12), S(18), 0, 0, 0, 0.6f);
    renderer_fill_rounded(r, b.panel.x, b.panel.y, b.panel.w, b.panel.h, S(12), 0, 0.14f, 0.14f, 0.16f, 1);
    renderer_draw_text(r, &app.t_path_title, b.title_x, b.title_y, 1.0f);
    // the field: a border round its dark inside
    renderer_fill_rounded(r, b.field.x, b.field.y, b.field.w, b.field.h, S(6), 0, 0.42f, 0.42f, 0.46f, 1);
    renderer_fill_rounded(r, b.field.x + S(1), b.field.y + S(1), b.field.w - S(2), b.field.h - S(2), S(5), 0, 0.06f,
                          0.06f, 0.07f, 1);
    renderer_draw_text(r, &app.t_path, b.text_x, b.text_y, 1.0f);
    // Copy (Copied for a moment after)
    bool hot = point_in(b.copy, app.mouse_x, app.mouse_y);
    renderer_fill_rounded(r, b.copy.x, b.copy.y, b.copy.w, b.copy.h, S(6), 0, hot ? 0.40f : 0.30f, hot ? 0.70f : 0.62f,
                          1.0f, 1);
    renderer_text_set(r, &app.t_copy, now < app.copied_until ? L"Copied" : L"Copy", (int)S(15), true);
    renderer_draw_text(r, &app.t_copy, snap(b.copy.x + (b.copy.w - (float)app.t_copy.width) * 0.5f),
                       snap(b.copy.y + (b.copy.h - (float)app.t_copy.height) * 0.5f), 1.0f);
    // close
    if (point_in(b.close, app.mouse_x, app.mouse_y))
        renderer_fill_shape(r, SHAPE_ELLIPSE, b.close.x, b.close.y, b.close.w, b.close.h, 1, 1, 1, 0.16f);
    renderer_icon_set(r, &app.t_close, 0xE711, (int)S(12)); // Cancel
    renderer_draw_text(r, &app.t_close, snap(b.close.x + (b.close.w - (float)app.t_close.width) * 0.5f),
                       snap(b.close.y + (b.close.h - (float)app.t_close.height) * 0.5f), 1.0f);
}

static void path_box_show(bool show)
{
    if (show && !app.path)
        return;
    if (show) {
        DWORD n = GetFullPathNameW(app.path, ARRAY_COUNT(app.full_path), app.full_path, NULL);
        if (!n || n >= ARRAY_COUNT(app.full_path)) { // (as it is)
            size_t len = RT_MIN(rt_wcslen(app.path), ARRAY_COUNT(app.full_path) - 1);
            memcpy(app.full_path, app.path, len * sizeof(wchar_t));
            app.full_path[len] = 0;
        }
    }
    app.path_box = show;
    app.copied_until = 0;
    rt_log("path box: %s", show ? "shown" : "closed");
    show_osd();
}

// The file's full path (the path box's) to the clipboard, as text
static void copy_path(void)
{
    if (!app.path_box || !app.full_path[0])
        return;
    size_t n = rt_wcslen(app.full_path) + 1;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, n * sizeof(wchar_t));
    wchar_t *p = mem ? GlobalLock(mem) : NULL;
    bool ok = false;
    if (p) {
        memcpy(p, app.full_path, n * sizeof(wchar_t));
        GlobalUnlock(mem);
        if (OpenClipboard(app.hwnd)) {
            EmptyClipboard();
            ok = SetClipboardData(CF_UNICODETEXT, mem) != NULL; // (the clipboard owns it now)
            CloseClipboard();
        }
    }
    if (mem && !ok)
        GlobalFree(mem);
    rt_log("path box: the path %s", ok ? "copied to the clipboard" : "couldn't be copied");
    if (ok)
        app.copied_until = rt_now_hns() + 2 * HNS_PER_SEC;
    else
        show_notice("Couldn't copy the path");
    app.dirty = true;
}

// A click while the path box is up: Copy, close, or outside the panel (closes it)
static void path_box_click(int x, int y)
{
    PathBox b = path_box_layout();
    if (point_in(b.copy, x, y))
        copy_path();
    else if (point_in(b.close, x, y) || !point_in(b.panel, x, y))
        path_box_show(false);
}

// Whether the bar's row between `left` and `right` is too narrow for the name (or for enough of it: 160 pixels), so
// it goes on a line of its own above, cut to the window's width there (t_title: its whole width)
static bool name_above(float left, float right)
{
    renderer_text_set(&app.r, &app.t_title, app.name, (int)S(15), true);
    return app.name[0] && right - left - S(32) < RT_MIN((float)app.t_title.width, S(160));
}

// The controls over a picture: what it is at the bottom left, its name in the middle (in a narrow window, on a line of
// its own above), the fullscreen button, the arrows
static void draw_picture_osd(int64_t now)
{
    Renderer *r = &app.r;
    float W = (float)r->width, H = (float)r->height;
    if (osd_visible(now)) {
        char buf[128];
        wchar_t wbuf[128];
        int pct = (int)(picture_scale() * 100.0f + 0.5f);
        rt_snprintf(buf, sizeof(buf), "%s   %u \xc3\x97 %u   %d%%", app.pic_format, app.pic_w, app.pic_h, pct);
        if (app.pic_pages > 1) // (Page Up and Page Down turn them)
            rt_snprintf(buf + rt_strlen(buf), sizeof(buf) - rt_strlen(buf), "   page %d of %d", app.pic_page + 1,
                        app.pic_pages);
        utf8_to_wide(buf, wbuf, ARRAY_COUNT(wbuf));
        renderer_text_set(r, &app.t_pic_info, wbuf, (int)S(15), false);
        float left = S(16) + (float)app.t_pic_info.width, right = button_rect(BTN_FULLSCREEN).x;
        bool above = name_above(left, right);
        app.bar_h = above ? S(86) : S(56);
        renderer_fill_rect(r, 0, H - app.bar_h, W, app.bar_h, 0, 0, 0, 0.55f);
        renderer_draw_text(r, &app.t_pic_info, S(16), H - S(38), 1.0f);
        draw_button(BTN_FULLSCREEN, &app.st);
        if (above)
            draw_name(0, W, H - S(72));
        else
            draw_name(left, right, H - S(38));
        draw_nav(now);
    } else {
        app.name_shown = false;
    }
    if (now < app.notice_until) {
        renderer_text_set(r, &app.t_notice, app.notice, (int)S(20), true);
        renderer_draw_text(r, &app.t_notice, W - S(20) - (float)app.t_notice.width, S(18), 1.0f);
    }
    if (app.path_box)
        draw_path_box(now);
}

static void draw_nav(int64_t now)
{
    Renderer *r = &app.r;
    for (int side = 0; side < 2; side++) {
        if (!nav_shown(side, now))
            continue;
        UiRect rc = nav_rect(side);
        bool hot = point_in(rc, app.mouse_x, app.mouse_y);
        renderer_fill_shape(r, SHAPE_ELLIPSE, rc.x, rc.y, rc.w, rc.h, 0.16f, 0.16f, 0.16f, 0.6f); // (seen on black too)
        if (hot)
            renderer_fill_shape(r, SHAPE_ELLIPSE, rc.x, rc.y, rc.w, rc.h, 1, 1, 1, 0.18f);
        TextSprite *t = &app.t_nav[side];
        renderer_icon_set(r, t, side ? 0xE76C : 0xE76B, (int)S(18)); // ChevronRight, ChevronLeft
        renderer_draw_text(r, t, snap(rc.x + (rc.w - (float)t->width) * 0.5f), snap(rc.y + (rc.h - (float)t->height) * 0.5f),
                           1.0f);
    }
}

static void draw_osd(int64_t now)
{
    Renderer *r = &app.r;
    float W = (float)r->width, H = (float)r->height;
    char buf[256];
    wchar_t wbuf[256];
    app.name_shown = false;
    if (app.pattern_on) // (the test pattern alone)
        return;

    if (app.picture.srv) {
        draw_picture_osd(now);
        return;
    }
    if (!app.player) {
        const char *msg = app.error[0] ? app.error : "Drop a video or picture here, or press O to open a file";
        draw_centered(&app.t_center, msg, (int)S(20), false, H * 0.5f - S(14));
        draw_nav(now); // (a file that won't open: on to the next)
        return;
    }

    const PlayerStatus *st = &app.st;
    app.name_shown = false;

    if (osd_visible(now)) {
        // The row under the seek bar: the time after the left buttons, the name in the middle, the status
        // right-aligned before the right buttons where there's room for both (a narrow window drops the status
        // first, then puts the name on a line of its own above the seek bar, cut to fit)
        char pos[32], dur[32];
        bool hours = st->duration >= 3600 * HNS_PER_SEC;
        rt_format_time(pos, sizeof(pos), st->position, hours);
        rt_format_time(dur, sizeof(dur), st->duration, hours);
        rt_snprintf(buf, sizeof(buf), "%s / %s", pos, dur);
        utf8_to_wide(buf, wbuf, ARRAY_COUNT(wbuf));
        renderer_text_set(r, &app.t_time, wbuf, (int)S(15), false);
        UiRect fwd = button_rect(BTN_FORWARD);
        float time_x = fwd.x + fwd.w + S(8);
        if (time_x + (float)app.t_time.width > button_rect(BTN_TRACKS).x - S(4)) { // (too narrow: the position alone)
            utf8_to_wide(pos, wbuf, ARRAY_COUNT(wbuf));
            renderer_text_set(r, &app.t_time, wbuf, (int)S(15), false);
        }
        char vol[24];
        if (app.muted)
            rt_strcpy(vol, sizeof(vol), "Muted");
        else
            rt_snprintf(vol, sizeof(vol), "Vol %d%%", (int)(app.volume * 100.0f + 0.5f));
        rt_snprintf(buf, sizeof(buf), "%s%s%s%s%s   %s", st->ended ? "Ended   " : st->paused ? "Paused   " : "",
                    st->video_codec, st->has_video && st->has_audio ? " / " : "", st->audio_codec,
                    st->has_video ? (st->hw_decoding ? "  (GPU)" : "  (CPU)") : "", vol);
        utf8_to_wide(buf, wbuf, ARRAY_COUNT(wbuf));
        renderer_text_set(r, &app.t_status, wbuf, (int)S(15), false);
        float time_end = time_x + (float)app.t_time.width, right = button_rect(BTN_TRACKS).x - S(8);
        float status_x = right - (float)app.t_status.width;
        renderer_text_set(r, &app.t_title, app.name, (int)S(15), true); // (its whole width: t_name is cut to fit)
        bool status = status_x - time_end >= RT_MIN((float)app.t_title.width, S(240)) + S(64);
        bool above = name_above(time_end, status ? status_x : right);
        if (above) // (the row without the name: the status if it fits there at all)
            status = status_x - time_end >= S(16);

        // Bottom panel with the seek bar.
        float panel = above ? S(100) : S(76);
        app.bar_h = panel;
        renderer_fill_rect(r, 0, H - panel, W, panel, 0, 0, 0, 0.55f);
        UiRect b = seek_bar_rect();
        bool hot = app.dragging || point_in(b, app.mouse_x, app.mouse_y);
        float bh = hot ? S(6) : S(4);
        float by = b.y + (b.h - bh) * 0.5f;
        float frac = st->duration > 0 ? (float)st->position / (float)st->duration : 0.0f;
        frac = RT_CLAMP(frac, 0.0f, 1.0f);
        renderer_fill_rect(r, b.x, by, b.w, bh, 1, 1, 1, 0.25f);
        renderer_fill_rect(r, b.x, by, b.w * frac, bh, 0.30f, 0.62f, 1.0f, 1.0f);
        for (int i = 0; i < app.chapter_count && st->duration > 0; i++) { // a notch where each chapter starts
            float cf = (float)app.chapters[i] / (float)st->duration;
            if (cf > 0.0f && cf < 1.0f)
                renderer_fill_rect(r, b.x + b.w * cf - S(1), by, S(2), bh, 0, 0, 0, 0.7f);
        }
        if (hot)
            renderer_fill_shape(r, SHAPE_ELLIPSE, b.x + b.w * frac - S(7), by + bh * 0.5f - S(7), S(14), S(14), 1, 1, 1, 1);

        draw_buttons(st);
        draw_nav(now);
        renderer_draw_text(r, &app.t_time, time_x, H - S(38), 1.0f);
        if (status)
            renderer_draw_text(r, &app.t_status, status_x, H - S(38), 1.0f);
        if (above)
            draw_name(0, W, H - S(90));
        else
            draw_name(time_end, status ? status_x : right, H - S(38));
    }

    if (now < app.notice_until) {
        renderer_text_set(r, &app.t_notice, app.notice, (int)S(20), true);
        renderer_draw_text(r, &app.t_notice, W - S(20) - (float)app.t_notice.width, S(18), 1.0f);
    }
    if (app.path_box)
        draw_path_box(now);
}

// Over the picture (or, for sound alone, the window)
static void draw_subtitles(void)
{
    if (!app.subs || !app.player)
        return;
    float x = 0, y = 0, w = (float)app.r.width, h = (float)app.r.height;
    int frame_h = 0;
    if (app.st.has_video && !renderer_video_rect(&app.r, &x, &y, &w, &h, &frame_h))
        return;
    subs_set_position(app.subs, app.st.position);
    // with the controls showing, lines at the bottom stay above them
    float floor = osd_visible(rt_now_hns()) ? (float)app.r.height - RT_MAX(app.bar_h, S(76)) - S(4) : 1e9f;
    int shown = subrender_draw(app.subrender, &app.r, app.subs, app.st.position, x, y, w, h, frame_h, floor);
    if (shown != app.subs_shown && app.subs_logged < 200) {
        app.subs_logged++;
        rt_log("subs: %d on screen at %.3f s", shown, (double)app.st.position / HNS_PER_SEC);
    }
    app.subs_shown = shown;
}

// HDR and wide-gamut video on a display Windows manages the colour of: wide colour (the swap chain scRGB while it
// plays), tone-mapped onto the display's headroom; elsewhere, and for other video, 8-bit sRGB as ever
static void video_colour(void)
{
    float white = 1, room = 1;
    bool want = renderer_video_wants_wide(&app.r) && colour_display_wide(&white, &room);
    renderer_set_wide(&app.r, want, white);
    renderer_set_headroom(&app.r, app.r.wide ? room : 1);
}

// --video-pattern: a P010 frame the window's size, as video in transfer/primaries/peak: 8 bands, each a luma ramp
// from black to white (10-bit limited range: 64 to 940 across) under one chroma (tests/hdrvideo_check.py)
static const int pattern_chroma[8][2] = { { 512, 512 }, { 448, 960 }, { 300, 300 }, { 960, 448 },
                                          { 512, 900 }, { 200, 700 }, { 800, 300 }, { 600, 600 } };

static void show_pattern(void)
{
    uint32_t W = app.r.width & ~1u, H = app.r.height & ~1u;
    uint16_t *y = rt_alloc((size_t)W * H * 2), *uv = rt_alloc((size_t)W * (H / 2) * 2);
    if (!y || !uv || W < 16 || H < 16) {
        rt_free(y);
        rt_free(uv);
        return;
    }
    for (uint32_t r = 0; r < H; r++)
        for (uint32_t x = 0; x < W; x++)
            y[(size_t)r * W + x] = (uint16_t)((64 + (876 * x + (W - 1) / 2) / (W - 1)) << 6);
    for (uint32_t r = 0; r < H / 2; r++) {
        int b = (int)(r * 2 * 8 / H);
        for (uint32_t x = 0; x < W / 2; x++) {
            uv[(size_t)r * W + 2 * x] = (uint16_t)(pattern_chroma[b][0] << 6);
            uv[(size_t)r * W + 2 * x + 1] = (uint16_t)(pattern_chroma[b][1] << 6);
        }
    }
    VideoFrame f;
    memset(&f, 0, sizeof(f));
    VideoFormat *v = &f.format;
    v->pixfmt = PIXFMT_P010;
    v->width = v->crop_w = W;
    v->height = v->crop_h = H;
    v->par_num = v->par_den = 1;
    v->matrix = app.pattern[1] == 1 ? COLOR_BT709 : COLOR_BT2020;
    v->transfer = (uint8_t)app.pattern[0], v->primaries = (uint8_t)app.pattern[1], v->peak = (uint16_t)app.pattern[2];
    f.plane[0] = (const uint8_t *)y, f.pitch[0] = (int32_t)W * 2;
    f.plane[1] = (const uint8_t *)uv, f.pitch[1] = (int32_t)W * 2;
    renderer_upload_frame(&app.r, &f);
    rt_free(y);
    rt_free(uv);
    app.pattern_on = true;
    app.dirty = true;
    rt_log("pattern: %ux%u, transfer %d, primaries %d, peak %d", W, H, app.pattern[0], app.pattern[1], app.pattern[2]);
}

static void render(void)
{
    if (!app.r.rtv)
        return;
    int64_t now = rt_now_hns();
    if (app.player && !app.st.paused) { // time since the last frame drawn during playback
        if (app.rstat.last) {
            int64_t gap = now - app.rstat.last;
            app.rstat.max_gap = RT_MAX(app.rstat.max_gap, gap);
            if (gap > 100 * HNS_PER_MS && app.rstat.stalls++ < 50)
                rt_log("render: %.0f ms without a frame, at %.3f s in the file", (double)gap / HNS_PER_MS,
                       (double)app.st.position / HNS_PER_SEC);
        }
        app.rstat.last = now;
    } else {
        app.rstat.last = 0;
    }
    if (app.player) {
        VideoFrame f;
        if (player_poll_frame(app.player, &f)) {
            renderer_upload_frame(&app.r, &f);
            player_release_frame(app.player, &f);
        }
        player_status(app.player, &app.st);
        if (app.repeat && app.st.ended) { // play again from the start
            rt_log("repeat");
            player_set_paused(app.player, false);
            player_status(app.player, &app.st);
        }
        if (app.st.audio_silent != app.was_silent) { // the audio device went away or came back
            app.was_silent = app.st.audio_silent;
            if (app.st.has_video)
                show_notice("%s", app.was_silent ? app.st.warning : "Sound is back");
        }
        if (app.st.notice_serial != app.player_notice) { // e.g. an audio track that can't be played
            app.player_notice = app.st.notice_serial;
            show_notice("%s", app.st.notice);
            app.notice_until += 2 * HNS_PER_SEC;
        }
    }
    if (app.player || app.pattern_on)
        video_colour();
    renderer_begin(&app.r);
    renderer_draw_video(&app.r);
    if (app.picture.srv)
        draw_picture();
    if (app.player && !app.st.has_video)
        nowplaying_draw(&app.np, &app.r, app.player, &app.st, app.dpi);
    draw_subtitles();

    // A user screenshot shows just the video; scripted ones include the OSD.
    const wchar_t *shot = NULL;
    if (app.pending_shot[0]) {
        bool ok = renderer_end(&app.r, app.pending_shot);
        show_notice(ok ? "Screenshot saved" : "Screenshot failed");
        app.pending_shot[0] = 0;
        return;
    }
    draw_osd(now);
    if (app.shot_next < app.shot_count && now - app.start_time >= app.shots[app.shot_next].at)
        shot = app.shots[app.shot_next++].path;
    int64_t t0 = rt_now_hns();
    renderer_end(&app.r, shot);
    app.rstat.max_present = RT_MAX(app.rstat.max_present, rt_now_hns() - t0);
    app.dirty = false;
}

// S: save the current frame as "<Pictures>\<file> <position>.png".
static void take_screenshot(void)
{
    if (!app.player)
        return;
    wchar_t *pictures = NULL;
    const wchar_t *dir = app.screenshot_dir;
    if (!dir) {
        if (FAILED(SHGetKnownFolderPath(&FOLDERID_Pictures, 0, NULL, &pictures)))
            return;
        dir = pictures;
    }
    int64_t ms = app.st.position / HNS_PER_MS;
    char name[MAX_PATH * 3];
    rt_snprintf(name, sizeof(name), "%ls\\%ls %d-%02d-%02d.%03d.png", dir, app.name,
                (int)(ms / 3600000), (int)(ms / 60000 % 60), (int)(ms / 1000 % 60), (int)(ms % 1000));
    CoTaskMemFree(pictures);
    utf8_to_wide(name, app.pending_shot, ARRAY_COUNT(app.pending_shot));
    app.dirty = true;
}

// ---------------------------------------------------------------------------
// Window management

static void set_fullscreen(bool on)
{
    HWND hwnd = app.hwnd;
    DWORD style = (DWORD)GetWindowLongW(hwnd, GWL_STYLE);
    if (on && !app.fullscreen) {
        MONITORINFO mi = { sizeof(mi) };
        app.placement.length = sizeof(app.placement);
        GetWindowPlacement(hwnd, &app.placement);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(hwnd, GWL_STYLE, (LONG)(style & ~WS_OVERLAPPEDWINDOW));
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else if (!on && app.fullscreen) {
        SetWindowLongW(hwnd, GWL_STYLE, (LONG)(style | WS_OVERLAPPEDWINDOW));
        SetWindowPlacement(hwnd, &app.placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    app.fullscreen = on;
    app.dirty = true;
}

// Size the window to the video (at most 85% of the monitor), centred. min_w x min_h: the least it is made (a
// picture's: a thin panorama or a small icon gets room around it).
static void fit_window_to_video(uint32_t vw, uint32_t vh, float min_w, float min_h)
{
    if (app.fullscreen || IsZoomed(app.hwnd) || !vw || !vh)
        return;
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(MonitorFromWindow(app.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    float max_w = (float)(wa.right - wa.left) * 0.85f, max_h = (float)(wa.bottom - wa.top) * 0.85f;
    float w = (float)vw, h = (float)vh;
    float scale = RT_MIN(1.0f, RT_MIN(max_w / w, max_h / h));
    w = RT_MIN(RT_MAX(w * scale, min_w), max_w);
    h = RT_MIN(RT_MAX(h * scale, min_h), max_h);
    RECT rc = { 0, 0, (LONG)w, (LONG)h };
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    SetWindowPos(app.hwnd, NULL, wa.left + ((wa.right - wa.left) - ww) / 2, wa.top + ((wa.bottom - wa.top) - wh) / 2,
                 ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void update_title(void)
{
    wchar_t title[512];
    char buf[512];
    if (app.path)
        rt_snprintf(buf, sizeof(buf), "%ls - GVG Player", app.name);
    else
        rt_strcpy(buf, sizeof(buf), "GVG Player");
    utf8_to_wide(buf, title, ARRAY_COUNT(title));
    SetWindowTextW(app.hwnd, title);
}

// ---------------------------------------------------------------------------
// Tracks

static const char *lang_name(const char *code, char *buf, size_t cap)
{
    static const struct { const char *code, *name; } names[] = {
        { "eng", "English" }, { "jpn", "Japanese" }, { "ger", "German" }, { "deu", "German" }, { "fre", "French" },
        { "fra", "French" }, { "spa", "Spanish" }, { "ita", "Italian" }, { "por", "Portuguese" }, { "rus", "Russian" },
        { "chi", "Chinese" }, { "zho", "Chinese" }, { "kor", "Korean" }, { "ara", "Arabic" }, { "hin", "Hindi" },
        { "dut", "Dutch" }, { "nld", "Dutch" }, { "swe", "Swedish" }, { "nor", "Norwegian" }, { "nob", "Norwegian" },
        { "dan", "Danish" }, { "fin", "Finnish" }, { "pol", "Polish" }, { "tur", "Turkish" }, { "gre", "Greek" },
        { "ell", "Greek" }, { "heb", "Hebrew" }, { "hun", "Hungarian" }, { "cze", "Czech" }, { "ces", "Czech" },
        { "tha", "Thai" }, { "vie", "Vietnamese" }, { "ind", "Indonesian" }, { "may", "Malay" }, { "msa", "Malay" },
        { "ukr", "Ukrainian" }, { "rum", "Romanian" }, { "ron", "Romanian" }, { "tgl", "Tagalog" }, { "fil", "Filipino" },
    };
    if (!code[0] || !strcmp_ascii(code, "und") || !strcmp_ascii(code, "zxx") || !strcmp_ascii(code, "mis"))
        return "";
    for (size_t i = 0; i < ARRAY_COUNT(names); i++)
        if (!strcmp_ascii(code, names[i].code))
            return names[i].name;
    wchar_t w[32], out[64];
    rt_utf8_to_wide(code, w, ARRAY_COUNT(w));
    if (GetLocaleInfoEx(w, LOCALE_SENGLISHLANGUAGENAME, out, ARRAY_COUNT(out)) > 0) {
        rt_snprintf(buf, cap, "%ls", out);
        return buf;
    }
    return code;
}

// "English · AC-3 5.1 · Commentary"
static void track_label(const DemuxTrackInfo *t, bool audio, char *out, size_t cap)
{
    char codec[40], lbuf[64], ch[16] = "";
    demux_codec_label(t, codec, sizeof(codec));
    const char *lang = lang_name(t->lang, lbuf, sizeof(lbuf));
    if (audio && t->channels)
        rt_snprintf(ch, sizeof(ch), " %s", t->channels == 1 ? "mono" : t->channels == 2 ? "stereo" : t->channels == 6 ? "5.1"
                                          : t->channels == 8 ? "7.1" : "");
    if (audio && t->channels > 2 && t->channels != 6 && t->channels != 8)
        rt_snprintf(ch, sizeof(ch), " %d ch", t->channels);
    rt_snprintf(out, cap, "%s%s%s%s%s%s%s", lang, lang[0] ? " \xc2\xb7 " : "", codec, ch, t->name[0] ? " \xc2\xb7 " : "",
                t->name, t->forced ? " (forced)" : "");
}

static void list_audio(void)
{
    if (app.audio_listed || !app.path)
        return;
    app.audio_count = media_audio_tracks(app.path, app.audio_tracks, DEMUX_MAX_TRACKS);
    app.audio_listed = true;
}

static void close_subs(void)
{
    subs_close(app.subs);
    app.subs = NULL;
    if (app.subrender)
        subrender_reset(app.subrender);
    app.subs_shown = 0;
}

// Shows subtitles `sel` (-1: none; then the file's tracks, then the files); with notice, says so.
static void select_subs(int sel, bool notice)
{
    close_subs();
    app.sub_sel = -1;
    if (sel < 0 || !app.path) {
        if (notice)
            show_notice("Subtitles off");
        return;
    }
    char err[160] = "";
    if (sel < app.sub_count) {
        app.subs = subs_open_track(app.path, sel, err, sizeof(err));
    } else if (sel - app.sub_count < app.sub_file_count) {
        app.subs = subs_open_file(app.sub_files[sel - app.sub_count], err, sizeof(err));
    }
    if (!app.subs) {
        rt_log("subs: %s", err);
        show_notice("Subtitles: %s", err[0] ? err : "can't read them");
        return;
    }
    if (!app.subrender)
        app.subrender = subrender_create();
    app.sub_sel = sel;
    if (notice) {
        char label[200];
        if (sel < app.sub_count)
            track_label(&app.sub_tracks[sel], false, label, sizeof(label));
        else
            rt_snprintf(label, sizeof(label), "%ls", rt_path_filename(app.sub_files[sel - app.sub_count]));
        show_notice("Subtitles: %s", label);
    }
    app.dirty = true;
}

static bool is_subtitle_file(const wchar_t *path)
{
    size_t n = rt_wcslen(path);
    if (n < 4)
        return false;
    const wchar_t *e = path + n - 4;
    wchar_t x[5];
    for (int i = 0; i < 4; i++)
        x[i] = e[i] >= 'A' && e[i] <= 'Z' ? (wchar_t)(e[i] + 32) : e[i];
    x[4] = 0;
    return !memcmp(x, L".srt", 8) || !memcmp(x, L".ass", 8) || !memcmp(x, L".ssa", 8) || !memcmp(x, L".vtt", 8) ||
           !memcmp(x, L".idx", 8) || !memcmp(x, L".sub", 8) || !memcmp(x, L".sup", 8);
}

// A subtitle file for what is playing: added to the list and shown
static void add_subtitle_file(const wchar_t *path)
{
    if (!app.player)
        return;
    int i = 0;
    while (i < app.sub_file_count && !wcs_same(app.sub_files[i], path))
        i++;
    if (i == app.sub_file_count) {
        if (app.sub_file_count == MAX_SUB_FILES)
            i = MAX_SUB_FILES - 1;
        else
            app.sub_file_count++;
        size_t n = RT_MIN(rt_wcslen(path), (size_t)MAX_PATH - 1);
        memcpy(app.sub_files[i], path, n * sizeof(wchar_t));
        app.sub_files[i][n] = 0;
    }
    select_subs(app.sub_count + i, true);
}

// The file's subtitle tracks and the files beside it; which to show first:
// --sub/--sub-track, else a file of the same name, else a forced track, else
// one marked default.
static void open_subtitles(const wchar_t *path)
{
    app.sub_count = 0;
    Demux *d;
    char err[160];
    if (demux_open(&d, path, DEMUX_SUBTITLE, err, sizeof(err))) {
        const DemuxTrack *t = demux_track(d);
        app.sub_count = RT_MIN(t->count, DEMUX_MAX_TRACKS);
        memcpy(app.sub_tracks, t->list, (size_t)app.sub_count * sizeof(t->list[0]));
        demux_close(d);
    }
    app.sub_file_count = subs_find_files(path, app.sub_files, MAX_SUB_FILES);
    rt_log("subs: %d tracks in the file, %d files beside it", app.sub_count, app.sub_file_count);
    int sel = -1;
    if (app.start_sub_file) {
        const wchar_t *f = app.start_sub_file;
        app.start_sub_file = NULL;
        add_subtitle_file(f);
        return;
    }
    if (app.start_sub != -2) {
        sel = app.start_sub < app.sub_count ? app.start_sub : -1;
        app.start_sub = -2;
    } else if (app.sub_file_count) {
        sel = app.sub_count;
    } else {
        for (int i = 0; i < app.sub_count && sel < 0; i++)
            if (app.sub_tracks[i].forced && app.sub_tracks[i].codec)
                sel = i;
        for (int i = 0; i < app.sub_count && sel < 0; i++)
            if (app.sub_tracks[i].is_default && app.sub_tracks[i].codec)
                sel = i;
    }
    if (sel >= 0)
        select_subs(sel, false);
}

static void cycle_subs(void)
{
    if (!app.player)
        return;
    int total = app.sub_count + app.sub_file_count;
    if (!total) {
        show_notice("No subtitles");
        return;
    }
    int sel = app.sub_sel + 1;
    if (sel >= total)
        sel = -1;
    select_subs(sel, true);
}

static void choose_audio(int track)
{
    if (!app.player || !app.st.has_audio)
        return;
    list_audio();
    if (track < 0 || track >= app.audio_count)
        return;
    char label[200];
    track_label(&app.audio_tracks[track], true, label, sizeof(label));
    player_set_audio_track(app.player, track);
    show_notice("Audio %d/%d: %s", track + 1, app.audio_count, label);
}

static void cycle_audio(void)
{
    if (!app.player || !app.st.has_audio)
        return;
    list_audio();
    if (app.audio_count <= 1) {
        show_notice("Only one audio track");
        return;
    }
    choose_audio((app.st.audio_track + 1) % app.audio_count);
}

// Menus and moving or sizing the window run modal loops of their own, which
// dispatch messages but don't return to run_loop: without the timer the
// picture would stop (the sound playing on) until they end.
static void keep_drawing(bool on)
{
    if (on)
        SetTimer(app.hwnd, TIMER_MODAL, 15, NULL);
    else
        KillTimer(app.hwnd, TIMER_MODAL);
}

// The Open dialogs (a media file, or subtitles) run on a thread of their own.
// On the main thread, Windows building and closing the dialog held up drawing
// for 0.15-0.4 s each time, and its modal loop kept run_loop from running.
// The thread hands the chosen file (or NULL) back with WM_FILE_CHOSEN.
#define WM_FILE_CHOSEN (WM_APP + 1) // wParam: subtitles; lParam: the path (rt_alloc'd) or NULL

static DWORD WINAPI file_dialog_thread(void *arg)
{
    bool subtitles = arg != NULL;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    wchar_t file[MAX_PATH * 4] = { 0 };
    OPENFILENAMEW ofn = { 0 };
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = app.hwnd; // a window of the main thread: the dialog is modal to it all the same
    ofn.lpstrFilter =
        subtitles ? L"Subtitles\0*.srt;*.ass;*.ssa;*.vtt;*.idx;*.sub;*.sup\0All files\0*.*\0"
                  : L"Media files\0*.mp4;*.m4v;*.mkv;*.webm;*.mov;*.avi;*.wmv;*.asf;*.ts;*.m2ts;*.mts;*.m2t;"
                    L"*.mpg;*.mpeg;*.vob;*.m1v;*.m2v;*.264;*.h264;*.hevc;*.265;*.3gp;*.flv;*.ogv;*.mp3;*.mp2;*.m4a;*.aac;*.flac;*.wav;*.w64;*.aif;*.aiff;*.aifc;*.au;*.snd;*.wma;"
                    L"*.ogg;*.opus;*.3g2;*.f4v;*.divx;*.tod;*.m2p;*.mk3d;*.mka;*.weba;*.oga;*.m4b;*.dv;*.dif;*.mxf;*.dnxhd;*.dnxhr;*.ifo;"
                    L"*.png;*.jpg;*.jpeg;*.jpe;*.jfif;*.gif;*.bmp;*.dib;*.tif;*.tiff;*.ico;*.webp;*.heic;*.heif;"
                    L"*.avif;*.jxr;*.wdp;*.jxl;*.cur;*.dds;*.pbm;*.pgm;*.ppm;*.pnm;*.pam;*.qoi;*.tga;*.hdr;*.pic;*.psd;*.psb;*.exr;*.svg;*.svgz;"
                    L"*.dng;*.cr2;*.cr3;*.crw;*.nef;*.nrw;*.arw;*.srf;*.sr2;*.orf;"
                    L"*.rw2;*.raf;*.pef;*.srw;*.x3f;*.3fr;*.iiq;*.rwl;*.erf;*.kdc;*.dcr;*.mrw;*.mos\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = ARRAY_COUNT(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    wchar_t *chosen = GetOpenFileNameW(&ofn) ? rt_wcsdup(file) : NULL;
    CoUninitialize();
    if (!PostMessageW(app.hwnd, WM_FILE_CHOSEN, subtitles, (LPARAM)chosen))
        rt_free(chosen); // the window is gone
    return 0;
}

static void file_dialog(bool subtitles)
{
    if (app.file_dialog)
        return; // one at a time
    HANDLE t = CreateThread(NULL, 0, file_dialog_thread, subtitles ? (void *)1 : NULL, 0, NULL);
    if (t) {
        app.file_dialog = true;
        CloseHandle(t);
    }
}

static void append_item(HMENU m, UINT id, bool checked, bool enabled, const char *text)
{
    wchar_t w[256];
    rt_utf8_to_wide(text, w, ARRAY_COUNT(w));
    AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0) | (enabled ? 0 : MF_GRAYED), id, w);
}

static void open_file(const wchar_t *path);

// Another of the DVD's titles, from its start
static void play_title(int title)
{
    wchar_t *path = rt_wcsdup(app.path);
    if (!path)
        return;
    app.next_title = title;
    open_file(path);
    rt_free(path);
    show_notice("Title %d/%d", app.dvd_title, app.dvd_title_count);
}

// The tracks button's menu: a DVD's titles, audio tracks, subtitles, a file of them
static void tracks_menu(void)
{
    if (!app.player)
        return;
    list_audio();
    HMENU m = CreatePopupMenu();
    if (!m)
        return;
    char label[220], line[260];
    if (app.dvd_title_count > 1) {
        append_item(m, 0, false, false, "Titles");
        for (int i = 0; i < app.dvd_title_count; i++) {
            const DvdTitleInfo *ti = &app.dvd_titles[i];
            char when[32];
            rt_format_time(when, sizeof(when), RT_MAX(ti->duration, 0), false);
            label[0] = 0;
            if (ti->chapters > 1)
                rt_snprintf(label, sizeof(label), ",  %d chapters", ti->chapters);
            if (ti->duration < 0)
                rt_snprintf(line, sizeof(line), "%d.  (can't be read)", i + 1);
            else
                rt_snprintf(line, sizeof(line), "%d.  %s%s", i + 1, when, label);
            append_item(m, (UINT)(CMD_TITLE + i), i + 1 == app.dvd_title, ti->duration >= 0, line);
        }
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }
    append_item(m, 0, false, false, "Audio");
    if (app.audio_count <= 1) {
        rt_snprintf(line, sizeof(line), "    %s", app.st.has_audio ? app.st.audio_codec : "None");
        if (app.audio_count == 1)
            track_label(&app.audio_tracks[0], true, label, sizeof(label)), rt_snprintf(line, sizeof(line), "%s", label);
        append_item(m, CMD_AUDIO, app.st.has_audio, app.st.has_audio, line);
    } else {
        for (int i = 0; i < app.audio_count; i++) {
            track_label(&app.audio_tracks[i], true, label, sizeof(label));
            rt_snprintf(line, sizeof(line), "%d.  %s", i + 1, label);
            append_item(m, (UINT)(CMD_AUDIO + i), i == app.st.audio_track, app.st.has_audio, line);
        }
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    append_item(m, 0, false, false, "Subtitles");
    append_item(m, CMD_SUB_OFF, app.sub_sel < 0, true, "Off");
    for (int i = 0; i < app.sub_count; i++) {
        track_label(&app.sub_tracks[i], false, label, sizeof(label));
        rt_snprintf(line, sizeof(line), "%d.  %s%s", i + 1, label, app.sub_tracks[i].codec ? "" : " (not supported)");
        append_item(m, (UINT)(CMD_SUB_TRACK + i), app.sub_sel == i, app.sub_tracks[i].codec != 0, line);
    }
    for (int i = 0; i < app.sub_file_count; i++) {
        rt_snprintf(line, sizeof(line), "%ls", rt_path_filename(app.sub_files[i]));
        append_item(m, (UINT)(CMD_SUB_FILE + i), app.sub_sel == app.sub_count + i, true, line);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    append_item(m, CMD_SUB_LOAD, false, true, "Open subtitle file...");
    UiRect rc = button_rect(BTN_TRACKS);
    POINT pt = { (LONG)rc.x, (LONG)rc.y };
    ClientToScreen(app.hwnd, &pt);
    UINT cmd = (UINT)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y,
                                      app.hwnd, NULL);
    DestroyMenu(m);
    if (cmd >= CMD_AUDIO && cmd < CMD_AUDIO + DEMUX_MAX_TRACKS && app.audio_count > 1)
        choose_audio((int)(cmd - CMD_AUDIO));
    else if (cmd == CMD_SUB_OFF)
        select_subs(-1, true);
    else if (cmd >= CMD_SUB_TRACK && cmd < CMD_SUB_TRACK + DEMUX_MAX_TRACKS)
        select_subs((int)(cmd - CMD_SUB_TRACK), true);
    else if (cmd >= CMD_SUB_FILE && cmd < CMD_SUB_FILE + MAX_SUB_FILES)
        select_subs(app.sub_count + (int)(cmd - CMD_SUB_FILE), true);
    else if (cmd == CMD_SUB_LOAD)
        file_dialog(true);
    else if (cmd >= CMD_TITLE && cmd < CMD_TITLE + MAX_DVD_TITLES && (int)(cmd - CMD_TITLE) + 1 != app.dvd_title) {
        play_title((int)(cmd - CMD_TITLE) + 1);
        return;
    }
    show_osd();
}

// app.name: the file's, or a DVD's with the title playing when it has more than one
static void name_file(const wchar_t *path)
{
    app.dvd_title_count = dvd_titles(path, app.dvd_titles, MAX_DVD_TITLES);
    app.dvd_title = 0;
    if (!app.dvd_title_count) {
        const wchar_t *n = rt_path_filename(path);
        size_t len = RT_MIN(rt_wcslen(n), (size_t)MAX_PATH - 1);
        memcpy(app.name, n, len * sizeof(wchar_t));
        app.name[len] = 0;
        return;
    }
    // the title dvd_open picks: the one asked for, else the longest (the first of them)
    int64_t best = -1;
    for (int i = 0; i < app.dvd_title_count; i++)
        if (dvd_chosen_title() ? i + 1 == dvd_chosen_title() : app.dvd_titles[i].duration > best)
            app.dvd_title = i + 1, best = app.dvd_titles[i].duration;
    wchar_t disc[MAX_PATH];
    dvd_name(path, disc, MAX_PATH);
    char buf[MAX_PATH * 3];
    if (app.dvd_title_count > 1)
        rt_snprintf(buf, sizeof(buf), "%ls (title %d)", disc, app.dvd_title);
    else
        rt_snprintf(buf, sizeof(buf), "%ls", disc);
    utf8_to_wide(buf, app.name, MAX_PATH);
    rt_log("dvd: %d titles; %ls", app.dvd_title_count, app.name);
}

#define PICTURE_MAX 8192 // pictures larger than this on a side are halved till they fit: no screen shows more

// A picture (or an animation's frame) onto the GPU: wide colour as such where the swap chain is (else, or if there's
// no room for its half floats, as 8 bits, clipped to sRGB)
static bool upload_picture(Image *im)
{
    if (im->wide && app.r.wide && renderer_image_set_wide(&app.r, &app.picture, im->wide, im->width, im->height))
        return true;
    if (im->wide && !image_wide_to_pixels(im))
        return false;
    return renderer_image_set(&app.r, &app.picture, im->pixels, im->width, im->height);
}

// A picture file (its page `page`, if it has pages): decoded (image.c) and shown until the next file
static void open_picture(const wchar_t *path, bool keep_size, int page)
{
    Image im;
    char err[160];
    const char *decoder;
    int64_t t0 = rt_now_hns();
    if (!app.display_profile_forced)
        colour_use_window_display(app.hwnd); // (the monitor the window is on: its profile now)
    // A display Windows manages the colour of takes scRGB: pictures go to it so while they show (whatever they are,
    // so going through a folder doesn't switch the swap chain back and forth); else, or if it can't be, as 8 bits
    float white = 1;
    colour_allow_wide(true);
    bool wide = colour_display_wide(&white, NULL) && renderer_set_wide(&app.r, true, white);
    colour_allow_wide(wide);
    if (!wide)
        renderer_set_wide(&app.r, false, 1);
    bool loaded = image_load_file(path, PICTURE_MAX, page, &im, app.pic_format, sizeof(app.pic_format), &decoder, err,
                                  sizeof(err), &app.anim);
    app.pic_page = im.page, app.pic_pages = RT_MAX(im.pages, 1); // (a page that won't decode: the others still turn)
    if (!loaded) {
        rt_snprintf(app.error, sizeof(app.error), "%ls: %s", rt_path_filename(path), err);
        rt_log("open failed: %s", err);
        app.dirty = true;
        return;
    }
    int64_t t1 = rt_now_hns();
    bool shown = upload_picture(&im);
    rt_log("image: %s %ux%u via %s, %.1f ms to decode%s", app.pic_format, im.full_width, im.full_height, decoder,
           (double)(t1 - t0) / HNS_PER_MS, im.width != im.full_width ? " (shown halved)" : "");
    app.pic_w = im.full_width;
    app.pic_h = im.full_height;
    image_free(&im);
    if (app.anim.frames > 1) {
        app.anim_next = rt_now_hns() + app.anim.first_delay * HNS_PER_MS;
        rt_log("image: an animation of %d frames", app.anim.frames);
    }
    if (!shown) {
        rt_snprintf(app.error, sizeof(app.error), "%ls: too big to show", rt_path_filename(path));
        app.dirty = true;
        return;
    }
    if (!keep_size)
        fit_window_to_video(app.pic_w, app.pic_h, S(640), S(400));
    show_osd();
}

static void open_file(const wchar_t *path)
{
    app.path_box = false; // (another file: its own path)
    image_sprite_free(&app.picture);
    image_anim_free(&app.anim);
    image_free(&app.anim_frame);
    app.zoom = 0;
    app.panning = false;
    close_subs();
    app.sub_sel = -1;
    app.sub_count = app.sub_file_count = 0;
    app.audio_listed = false;
    app.audio_count = 0;
    app.chapter_count = 0;
    dvd_set_title(app.next_title); // this file's for as long as it's open (changing audio tracks opens it again)
    app.next_title = 0;
    if (app.player) {
        player_close(app.player);
        app.player = NULL;
    }
    nowplaying_close(&app.np);
    renderer_clear_frame(&app.r);
    memset(&app.st, 0, sizeof(app.st));
    app.error[0] = 0;
    rt_free(app.path);
    app.path = rt_wcsdup(path);
    name_file(path);
    update_title();
    rt_log("open: %ls", path);
    bool keep_size = app.keep_size;
    app.keep_size = false;
    for (int side = 0; side < 2; side++) {
        rt_free(app.nav[side]);
        app.nav[side] = NULL;
    }
    if (!app.dvd_title_count) // (a DVD's folder holds its parts, not other files)
        folder_neighbours(path, &app.nav[0], &app.nav[1]);
    int page = app.next_page;
    app.next_page = 0;
    app.pic_page = 0, app.pic_pages = 0;
    if (folder_is_picture(path)) {
        open_picture(path, keep_size, page);
        return;
    }
    renderer_set_wide(&app.r, false, 1); // (video: 8-bit sRGB till its frames say they're HDR or wide-gamut)
    if (!app.display_profile_forced)
        colour_use_window_display(app.hwnd);
    colour_allow_wide(!app.r.wide_failed);

    PlayerOptions opt = { app.r.device, app.allow_hw, app.volume, app.muted, app.start_audio_track };
    app.start_audio_track = -1;
    char err[200];
    app.player = player_open(path, &opt, err, sizeof(err));
    if (!app.player) {
        rt_snprintf(app.error, sizeof(app.error), "%ls: %s", rt_path_filename(path), err);
        rt_log("open failed: %s", err);
        app.dirty = true;
        return;
    }
    player_status(app.player, &app.st);
    app.was_silent = app.st.audio_silent; // the notice below tells
    app.player_notice = app.st.notice_serial;
    open_subtitles(path);
    app.chapter_count = demux_chapters(path, app.chapters, MAX_CHAPTERS);
    if (app.chapter_count > 1)
        rt_log("chapters: %d", app.chapter_count);
    else
        app.chapter_count = 0; // (one is no use)
    rt_log("open: video %s, audio %s, duration %.3f s", app.st.has_video ? app.st.video_codec : "none",
           app.st.has_audio ? app.st.audio_codec : "none", (double)app.st.duration / HNS_PER_SEC);
    if (app.st.has_video)
        rt_log("open: video shown at %ux%u", app.st.video_width, app.st.video_height);
    if (!keep_size) // (going through a folder, the window stays put: its arrows stay under the mouse)
        fit_window_to_video(app.st.video_width, app.st.video_height, 0, 0);
    if (!app.st.has_video)
        nowplaying_open(&app.np, &app.r, path);
    show_osd();
    if (app.st.warning[0] && app.st.has_video) { // e.g. no decoder for the audio track (the audio screen shows its own)
        show_notice("%s", app.st.warning);
        app.notice_until += 4 * HNS_PER_SEC;
    }
}


// The file before (dir < 0) or after (dir > 0) this one in its folder, looked up again (files come and go)
static void go_file(int dir)
{
    if (!app.path || app.dvd_title_count)
        return;
    wchar_t *prev, *next;
    folder_neighbours(app.path, &prev, &next);
    wchar_t *to = dir < 0 ? prev : next;
    if (to) {
        rt_log("nav: %s file", dir < 0 ? "previous" : "next");
        app.keep_size = true;
        open_file(to);
    } else {
        rt_log("nav: no file %s this one", dir < 0 ? "before" : "after");
        show_notice(dir < 0 ? "First file in the folder" : "Last file in the folder");
    }
    rt_free(prev);
    rt_free(next);
}

// A picture's page `page` (Page Up, Page Down, Home, End): the file opened again at it, the window kept
static void go_page(int page)
{
    if (page < 0 || page >= app.pic_pages) {
        show_notice(page < 0 ? "First page" : "Last page");
        return;
    }
    if (page == app.pic_page)
        return;
    rt_log("nav: page %d of %d", page + 1, app.pic_pages);
    wchar_t *path = rt_wcsdup(app.path);
    int pages = app.pic_pages;
    app.keep_size = true;
    app.next_page = page;
    open_file(path);
    rt_free(path);
    show_notice("Page %d of %d", app.pic_page + 1, RT_MAX(app.pic_pages, pages));
}

static void change_volume(float delta)
{
    app.volume = RT_CLAMP(app.volume + delta, 0.0f, 1.0f);
    app.muted = false;
    if (app.player)
        player_set_volume(app.player, app.volume, app.muted);
    show_notice("Volume %d%%", (int)(app.volume * 100.0f + 0.5f));
}

static void seek_to_mouse(int x)
{
    UiRect b = seek_bar_rect();
    if (!app.player || app.st.duration <= 0 || b.w <= 0)
        return;
    float frac = RT_CLAMP(((float)x - b.x) / b.w, 0.0f, 1.0f);
    player_seek(app.player, (int64_t)((double)frac * (double)app.st.duration));
    app.st.position = (int64_t)((double)frac * (double)app.st.duration);
    show_osd();
}

static void relative_seek(int64_t delta)
{
    if (!app.player)
        return;
    player_seek_relative(app.player, delta);
    show_notice("%s%d s", delta < 0 ? "-" : "+", (int)((delta < 0 ? -delta : delta) / HNS_PER_SEC));
    show_osd();
}

// To the next chapter (dir 1), or back (-1) to the start of this one, or of the one before when just past that
static void chapter_seek(int dir)
{
    if (!app.player || app.chapter_count < 2)
        return;
    player_status(app.player, &app.st);
    int64_t pos = app.st.position;
    int cur = 0;
    for (int i = 0; i < app.chapter_count; i++)
        if (app.chapters[i] <= pos + HNS_PER_SEC / 2) // (a seek to a chapter can land just before it)
            cur = i;
    int to = dir > 0 ? cur + 1 : pos - app.chapters[cur] > 3 * HNS_PER_SEC ? cur : cur - 1;
    if (to >= app.chapter_count) {
        rt_log("chapter: none after %d", app.chapter_count);
        show_notice("Last chapter");
        return;
    }
    to = RT_MAX(to, 0);
    player_seek(app.player, app.chapters[to]);
    app.st.position = app.chapters[to];
    rt_log("chapter: %d of %d at %.3f s", to + 1, app.chapter_count, (double)app.chapters[to] / HNS_PER_SEC);
    show_notice("Chapter %d/%d", to + 1, app.chapter_count);
    show_osd();
}

static void toggle_pause(void)
{
    if (!app.player)
        return;
    player_toggle_pause(app.player);
    show_osd();
}

static void toggle_mute(void)
{
    app.muted = !app.muted;
    if (app.player)
        player_set_volume(app.player, app.volume, app.muted);
    show_notice(app.muted ? "Muted" : "Unmuted");
}

static void toggle_repeat(void)
{
    app.repeat = !app.repeat;
    show_notice(app.repeat ? "Repeat on" : "Repeat off");
    show_osd();
}

static void press_button(Button b)
{
    switch (b) {
    case BTN_PLAY: toggle_pause(); break;
    case BTN_BACK: relative_seek(-BACK_STEP); break;
    case BTN_FORWARD: relative_seek(FORWARD_STEP); break;
    case BTN_TRACKS: tracks_menu(); break;
    case BTN_REPEAT: toggle_repeat(); break;
    case BTN_VOLUME: toggle_mute(); break;
    default: set_fullscreen(!app.fullscreen); break;
    }
}

static void on_key(WPARAM vk)
{
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (app.path_box && (vk == VK_ESCAPE || (ctrl && vk == 'C'))) { // the path box: Esc closes it, Ctrl+C copies
        if (vk == VK_ESCAPE)
            path_box_show(false);
        else
            copy_path();
        return;
    }
    if (!app.player && app.path && (vk == VK_LEFT || vk == VK_RIGHT)) { // a picture (or a file that won't open)
        go_file(vk == VK_RIGHT ? 1 : -1);
        return;
    }
    if (!app.player && app.path && app.pic_pages > 1 && (vk == VK_PRIOR || vk == VK_NEXT || vk == VK_HOME || vk == VK_END)) {
        go_page(vk == VK_PRIOR ? app.pic_page - 1 : vk == VK_NEXT ? app.pic_page + 1 : vk == VK_HOME ? 0 : app.pic_pages - 1);
        return;
    }
    if (app.picture.srv) { // zoom: + and -, 0 to fit, 1 for the picture's own pixels
        int cx = (int)app.r.width / 2, cy = (int)app.r.height / 2;
        if (vk == VK_OEM_PLUS || vk == VK_ADD) {
            zoom_picture(1.25f, cx, cy);
            return;
        }
        if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) {
            zoom_picture(0.8f, cx, cy);
            return;
        }
        if (vk == '0' || vk == VK_NUMPAD0) {
            zoom_picture_to(0);
            return;
        }
        if (vk == '1' || vk == VK_NUMPAD1) {
            zoom_picture_to(1.0f);
            return;
        }
    }
    switch (vk) {
    case VK_SPACE:
    case 'K': toggle_pause(); break;
    case VK_LEFT: relative_seek(-(ctrl ? SEEK_BIG_STEP : SEEK_STEP)); break;
    case VK_RIGHT: relative_seek(ctrl ? SEEK_BIG_STEP : SEEK_STEP); break;
    case VK_PRIOR: // chapters when the file has them
        if (app.chapter_count > 1)
            chapter_seek(1);
        else
            relative_seek(SEEK_BIG_STEP);
        break;
    case VK_NEXT:
        if (app.chapter_count > 1)
            chapter_seek(-1);
        else
            relative_seek(-SEEK_BIG_STEP);
        break;
    case VK_HOME:
        if (app.player) {
            player_seek(app.player, 0);
            show_osd();
        }
        break;
    case VK_UP: change_volume(0.05f); break;
    case VK_DOWN: change_volume(-0.05f); break;
    case 'M': toggle_mute(); break;
    case 'L': toggle_repeat(); break; // L for loop
    case 'F':
    case VK_RETURN: set_fullscreen(!app.fullscreen); break;
    case VK_ESCAPE:
        if (app.fullscreen)
            set_fullscreen(false);
        break;
    case 'O': file_dialog(false); break;
    case 'N': go_file(1); break;  // the next file in the folder
    case 'P': go_file(-1); break; // the one before
    case 'S': take_screenshot(); break;
    case 'A': cycle_audio(); break;
    case 'C': cycle_subs(); break;
    case 'Q': DestroyWindow(app.hwnd); break;
    }
}

// The display under the window does something else with colour now (the window moved to another, HDR switched on
// or off, another profile): the picture again, for it
static void display_colour_check(void)
{
    if (app.player && !app.display_profile_forced) { // (video: its frames follow it as they're drawn)
        if (colour_use_window_display(app.hwnd))
            app.dirty = true;
        return;
    }
    if (!app.picture.srv || !app.path || app.player || app.display_profile_forced || !colour_use_window_display(app.hwnd))
        return;
    rt_log("colour: the display changed: the picture again");
    wchar_t *path = rt_wcsdup(app.path);
    app.keep_size = true;
    app.next_page = app.pic_page;
    open_file(path);
    rt_free(path);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_DISPLAYCHANGE:
        display_colour_check();
        break;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && app.r.swapchain) {
            renderer_resize(&app.r, LOWORD(lp), HIWORD(lp));
            render();
        }
        return 0;
    case WM_ENTERSIZEMOVE: // moving or sizing: DefWindowProc runs a modal loop
    case WM_ENTERMENULOOP: // the tracks menu (TrackPopupMenuEx) or the window menu
        keep_drawing(true);
        return 0;
    case WM_EXITSIZEMOVE:
        keep_drawing(false);
        display_colour_check(); // (moved onto another monitor?)
        return 0;
    case WM_EXITMENULOOP:
        keep_drawing(false);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_MODAL)
            render();
        return 0;
    case WM_PAINT:
        ValidateRect(hwnd, NULL);
        app.dirty = true;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        app.dpi = (float)HIWORD(wp) / 96.0f;
        const RECT *rc = (const RECT *)lp;
        SetWindowPos(hwnd, NULL, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app.dirty = true;
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 320;
        mm->ptMinTrackSize.y = 200;
        return 0;
    }
    case WM_KEYDOWN:
        on_key(wp);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) { // Alt+Enter
            set_fullscreen(!app.fullscreen);
            return 0;
        }
        break;
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (x != app.mouse_x || y != app.mouse_y) {
            app.mouse_x = x;
            app.mouse_y = y;
            show_osd();
        }
        if (app.dragging)
            seek_to_mouse(x);
        if (app.panning) { // a zoomed picture follows the mouse
            float s = picture_scale();
            app.pan_x = app.pan_x0 - (float)(x - app.pan_mx) / s;
            app.pan_y = app.pan_y0 - (float)(y - app.pan_my) / s;
            clamp_pan();
            app.dirty = true;
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        // A double click's second press arrives as WM_LBUTTONDBLCLK: on a
        // control it is just another click, elsewhere it toggles fullscreen.
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int64_t now = rt_now_hns();
        if (app.path_box) { // (it takes the clicks while it's up)
            path_box_click(x, y);
            return 0;
        }
        bool controls = app.player && osd_visible(now);
        Button b = control_at(x, y, now);
        int side = nav_at(x, y, now);
        if (osd_visible(now) && app.name_shown && point_in(app.name_rc, x, y)) {
            path_box_show(true);
        } else if (side >= 0) {
            go_file(side ? 1 : -1);
        } else if (b != BTN_COUNT) {
            press_button(b);
        } else if (controls && point_in(seek_bar_rect(), x, y)) {
            app.dragging = true;
            SetCapture(hwnd);
            seek_to_mouse(x);
        } else if (msg == WM_LBUTTONDOWN && picture_pannable()) {
            app.panning = true;
            app.pan_mx = x, app.pan_my = y;
            app.pan_x0 = app.pan_x, app.pan_y0 = app.pan_y;
            SetCapture(hwnd);
        } else if (msg == WM_LBUTTONDBLCLK) {
            set_fullscreen(!app.fullscreen);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (app.dragging) {
            app.dragging = false;
            ReleaseCapture();
            show_osd();
        }
        if (app.panning) {
            app.panning = false;
            ReleaseCapture();
        }
        return 0;
    case WM_RBUTTONUP:
        if (app.player) {
            player_toggle_pause(app.player);
            show_osd();
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (app.picture.srv) { // a picture: zoom in or out where the mouse is
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            zoom_picture(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.25f : 0.8f, pt.x, pt.y);
        } else {
            change_volume(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 0.05f : -0.05f);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && app.path) {
            int64_t now = rt_now_hns();
            if ((app.player || app.picture.srv) && !osd_visible(now)) {
                SetCursor(NULL);
                return TRUE;
            }
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (app.path_box) { // a hand over its buttons
                PathBox pb = path_box_layout();
                SetCursor(LoadCursorW(NULL, (LPCWSTR)(point_in(pb.copy, pt.x, pt.y) || point_in(pb.close, pt.x, pt.y)
                                                          ? IDC_HAND : IDC_ARROW)));
                return TRUE;
            }
            if (nav_at(pt.x, pt.y, now) >= 0 || control_at(pt.x, pt.y, now) != BTN_COUNT
                || (app.player && point_in(seek_bar_rect(), pt.x, pt.y))
                || (app.name_shown && point_in(app.name_rc, pt.x, pt.y))) {
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
                return TRUE;
            }
            if (app.panning || picture_pannable()) { // a zoomed picture: it can be dragged
                SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_SIZEALL));
                return TRUE;
            }
        }
        break;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        wchar_t file[MAX_PATH * 4];
        if (DragQueryFileW(drop, 0, file, ARRAY_COUNT(file))) {
            if (is_subtitle_file(file) && app.player)
                add_subtitle_file(file);
            else
                open_file(file);
        }
        DragFinish(drop);
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_FILE_CHOSEN: { // from file_dialog_thread
        wchar_t *path = (wchar_t *)lp;
        app.file_dialog = false;
        if (path) {
            if (wp)
                add_subtitle_file(path);
            else
                open_file(path);
            rt_free(path);
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Startup

static void enable_dpi_awareness(void)
{
    typedef BOOL(WINAPI * SetContextFn)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    SetContextFn set_context = (SetContextFn)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (!set_context || !set_context((HANDLE)-4)) // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        SetProcessDPIAware();
}

static float window_dpi_scale(HWND hwnd)
{
    typedef UINT(WINAPI * GetDpiFn)(HWND);
    GetDpiFn get_dpi = (GetDpiFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT dpi = get_dpi ? get_dpi(hwnd) : 0;
    if (!dpi) {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(NULL, dc);
    }
    return dpi ? (float)dpi / 96.0f : 1.0f;
}

static int64_t parse_seconds(const wchar_t *s)
{
    int64_t whole = 0, frac = 0, scale = HNS_PER_SEC;
    bool neg = *s == L'-';
    if (neg)
        s++;
    while (*s >= L'0' && *s <= L'9')
        whole = whole * 10 + (*s++ - L'0');
    if (*s == L'.') {
        s++;
        while (*s >= L'0' && *s <= L'9' && scale > 1) {
            scale /= 10;
            frac += (*s++ - L'0') * scale;
        }
    }
    int64_t v = whole * HNS_PER_SEC + frac;
    return neg ? -v : v;
}

static bool arg_is(const wchar_t *a, const wchar_t *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

// While something plays, keep Windows awake, and the display too for video or
// when the sound comes out of the monitor's own speakers (they sleep with it).
static void keep_awake(void)
{
    EXECUTION_STATE want = ES_CONTINUOUS;
    if (app.player && !app.st.paused) {
        want |= ES_SYSTEM_REQUIRED;
        if (app.st.has_video || app.st.audio_on_display)
            want |= ES_DISPLAY_REQUIRED;
    }
    if (want != app.awake) {
        SetThreadExecutionState(want);
        app.awake = want;
        rt_log("power: %s", want & ES_DISPLAY_REQUIRED ? "keeping the display on"
                            : want & ES_SYSTEM_REQUIRED ? "keeping the system awake"
                                                        : "sleep allowed");
    }
}

static int run_loop(void)
{
    MSG msg;
    bool osd_was_visible = true;
    for (;;) {
        bool want_frame = (app.player && !app.st.paused) || app.dirty;
        HANDLE waitable = app.r.waitable;
        int64_t timeout = want_frame ? 100 : 250;
        if (app.anim.frames > 1 && !app.anim.done) { // (no later than the animation's next frame)
            int64_t due = (app.anim_next - rt_now_hns()) / HNS_PER_MS;
            timeout = RT_CLAMP(due, (int64_t)0, timeout);
        }
        DWORD res = MsgWaitForMultipleObjectsEx(want_frame ? 1 : 0, &waitable, (DWORD)timeout, QS_ALLINPUT,
                                                MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                return (int)msg.wParam;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        int64_t now = rt_now_hns();
        if (app.cycle_audio_at > 0 && now - app.start_time >= app.cycle_audio_at) {
            app.cycle_audio_at = 0;
            cycle_audio();
        }
        if (app.next_chapter_at > 0 && now - app.start_time >= app.next_chapter_at) {
            app.next_chapter_at = 0;
            chapter_seek(1);
        }
        if (app.next_page_at > 0 && now - app.start_time >= app.next_page_at) {
            app.next_page_at = 0;
            on_key(VK_NEXT);
        }
        if (app.path_box_at > 0 && now - app.start_time >= app.path_box_at) { // (tests: as a click on the name)
            app.path_box_at = 0;
            path_box_show(true);
        }
        if (app.copy_path_at > 0 && now - app.start_time >= app.copy_path_at) { // (tests: as a click on Copy)
            app.copy_path_at = 0;
            if (app.path_box)
                copy_path();
        }
        if (app.copied_until && now >= app.copied_until) { // Copied: back to Copy
            app.copied_until = 0;
            app.dirty = true;
        }
        if (app.next_file_at > 0 && now - app.start_time >= app.next_file_at) {
            app.next_file_at = 0;
            go_file(1);
        }
        if (app.anim.frames > 1 && !app.anim.done && now >= app.anim_next) { // an animated picture's next frame
            int delay = 100;
            if (image_anim_next(&app.anim, &app.anim_frame, &delay) && upload_picture(&app.anim_frame))
                app.dirty = true;
            app.anim_next += delay * HNS_PER_MS;
            if (app.anim_next < now) // (fallen behind, a menu or a drag having held things up: from now)
                app.anim_next = now + delay * HNS_PER_MS;
        }
        if (app.switch_title_at > 0 && now - app.start_time >= app.switch_title_at) {
            app.switch_title_at = 0;
            if (app.player && app.dvd_title_count)
                play_title(app.switch_title);
        }
        if (app.quit_after > 0 && now - app.start_time >= app.quit_after) {
            rt_log("quit-after reached");
            app.quit_after = 0;
            DestroyWindow(app.hwnd);
            continue;
        }
        if (app.shot_next < app.shot_count && now - app.start_time >= app.shots[app.shot_next].at)
            app.dirty = true; // render even when idle so the shot is taken
        bool osd = osd_visible(now);
        if (osd != osd_was_visible || (app.notice_until && now >= app.notice_until)) {
            osd_was_visible = osd;
            if (now >= app.notice_until)
                app.notice_until = 0;
            app.dirty = true;
            if (!osd) {
                POINT pt;
                RECT rc;
                GetCursorPos(&pt);
                ScreenToClient(app.hwnd, &pt);
                GetClientRect(app.hwnd, &rc);
                if (PtInRect(&rc, pt) && GetForegroundWindow() == app.hwnd)
                    SetCursor(NULL);
            }
        }
        if (want_frame && (res == WAIT_OBJECT_0 || res == WAIT_TIMEOUT)) {
            if (app.player && !app.st.paused) {
                if (res == WAIT_OBJECT_0)
                    app.rstat.ready++;
                else
                    app.rstat.timed_out++;
            }
            render();
        }
        keep_awake();
    }
}

// --volume N: 0-100 as 0.0-1.0
static float parse_volume(const wchar_t *arg)
{
    float v = (float)parse_seconds(arg) / (float)HNS_PER_SEC / 100.0f; // not inside RT_CLAMP: it evaluates twice
    return RT_CLAMP(v, 0.0f, 1.0f);
}

int compare_main(int argc, wchar_t **argv); // compare.c
int compare_image_main(int argc, wchar_t **argv);
int jpeg_coefs_main(int argc, wchar_t **argv);
int gif_frames_main(int argc, wchar_t **argv);
int heif_yuv_main(int argc, wchar_t **argv);
int seq_yuv_main(int argc, wchar_t **argv);
int decode_main(int argc, wchar_t **argv);
int icc_main(int argc, wchar_t **argv);
int dds_gpu_main(int argc, wchar_t **argv);
int assoc_register(void);                    // assoc.c
int assoc_unregister(void);
int assoc_install(void);
int assoc_uninstall(void);
int assoc_install_elevated(void);
int assoc_uninstall_elevated(void);

static int app_main(int argc, wchar_t **argv)
{
    if (argc > 1 && (arg_is(argv[1], L"--compare") || arg_is(argv[1], L"--hevc-compare"))) // developer check
        return compare_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--compare-image")) // developer check: our PNG and JPEG decoders against Windows'
        return compare_image_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--jpeg-coefs")) // developer check: our JPEG decoder's coefficients
        return jpeg_coefs_main(argc, argv);
    if (argc > 1 && (arg_is(argv[1], L"--heif-yuv") || arg_is(argv[1], L"--webp-yuv"))) // developer check: a HEIF's
        return heif_yuv_main(argc, argv);                                                // or lossy WebP's planes
    if (argc > 1 && arg_is(argv[1], L"--decode")) // developer check: a still picture as our decoder gives it
        return decode_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--dds-gpu")) // developer check: a DDS surface as Direct3D's WARP reads it
        return dds_gpu_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--icc")) // developer check: colour management on a profile's test colours
        return icc_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--seq-yuv")) // developer check: a HEIF image sequence's planes, frame by frame
        return seq_yuv_main(argc, argv);
    if (argc > 1 && (arg_is(argv[1], L"--gif-frames") || arg_is(argv[1], L"--anim-frames"))) // developer check: our
                                                                                             // GIF and WebP frames
        return gif_frames_main(argc, argv);
    if (argc > 1 && arg_is(argv[1], L"--register"))
        return assoc_register();
    if (argc > 1 && arg_is(argv[1], L"--unregister"))
        return assoc_unregister();
    if (argc > 1 && arg_is(argv[1], L"--install"))
        return assoc_install();
    if (argc > 1 && arg_is(argv[1], L"--uninstall"))
        return assoc_uninstall();
    if (argc > 1 && arg_is(argv[1], L"--install-elevated")) // (--install's part as administrator)
        return assoc_install_elevated();
    if (argc > 1 && arg_is(argv[1], L"--uninstall-elevated"))
        return assoc_uninstall_elevated();
    const wchar_t *file = NULL;
    int64_t start_pos = -1;
    bool start_fullscreen = false;
    int window_w = 0, window_h = 0; // --window-size
    app.allow_hw = true;
    app.volume = 1.0f;
    app.start_audio_track = -1;
    app.start_sub = -2;
    app.sub_sel = -1;
    for (int i = 1; i < argc; i++) {
        const wchar_t *a = argv[i];
        if (arg_is(a, L"--no-hwdec"))
            app.allow_hw = false;
        else if (arg_is(a, L"--no-deinterlace"))
            media_deinterlace = false;
        else if (arg_is(a, L"--mf-interlaced-vc1"))
            vc1_mf_interlace = true;
        else if (arg_is(a, L"--fullscreen") || arg_is(a, L"-f"))
            start_fullscreen = true;
        else if (arg_is(a, L"--repeat"))
            app.repeat = true;
        else if (arg_is(a, L"--display-profile") && i + 1 < argc) { // (a profile file, or "srgb")
            size_t n = 0;
            const wchar_t *p = argv[++i];
            uint8_t *icc = arg_is(p, L"srgb") ? NULL : image_read_file(p, 1 << 22, &n);
            char why[96] = "";
            if (!colour_set_display(icc, n, why, sizeof(why)))
                rt_log("colour: --display-profile won't do (%s): sRGB", icc ? why : "can't read it");
            rt_free(icc);
            app.display_profile_forced = true;
        }
        else if (arg_is(a, L"--display-wide") && i + 1 < argc) { // (tests: "white[,headroom]", as for HDR)
            const wchar_t *p = argv[++i];
            float white = (float)parse_seconds(p) / (float)HNS_PER_SEC, room = 1;
            while (*p && *p != L',')
                p++;
            if (*p)
                room = (float)parse_seconds(p + 1) / (float)HNS_PER_SEC;
            colour_force_wide(white, room);
            app.display_profile_forced = true;
            rt_log("colour: as for a display in wide colour: SDR white %.2f, headroom %.2f", white, room);
        }
        else if (arg_is(a, L"--threads") && i + 1 < argc)
            media_decode_threads = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC);
        else if (arg_is(a, L"--volume") && i + 1 < argc)
            app.volume = parse_volume(argv[++i]);
        else if (arg_is(a, L"--start") && i + 1 < argc)
            start_pos = parse_seconds(argv[++i]);
        else if (arg_is(a, L"--quit-after") && i + 1 < argc)
            app.quit_after = parse_seconds(argv[++i]);
        else if (arg_is(a, L"--screenshot-dir") && i + 1 < argc)
            app.screenshot_dir = argv[++i];
        else if (arg_is(a, L"--shot") && i + 2 < argc && app.shot_count < MAX_SHOTS) {
            app.shots[app.shot_count].at = parse_seconds(argv[++i]);
            app.shots[app.shot_count++].path = argv[++i];
        } else if (arg_is(a, L"--audio-track") && i + 1 < argc) {
            app.start_audio_track = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC) - 1;
        } else if (arg_is(a, L"--sub") && i + 1 < argc) {
            app.start_sub_file = argv[++i];
        } else if (arg_is(a, L"--sub-track") && i + 1 < argc) {
            app.start_sub = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC) - 1;
        } else if (arg_is(a, L"--title") && i + 1 < argc) {
            app.next_title = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC);
        } else if (arg_is(a, L"--cycle-audio") && i + 1 < argc) {
            app.cycle_audio_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--next-chapter") && i + 1 < argc) {
            app.next_chapter_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--next-file") && i + 1 < argc) {
            app.next_file_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--page") && i + 1 < argc) { // a picture with pages: start at this one (1 the first)
            int page = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC) - 1; // (not inside RT_MAX: it evaluates twice)
            app.next_page = RT_MAX(page, 0);
        } else if (arg_is(a, L"--next-page") && i + 1 < argc) { // (tests: Page Down at that time)
            app.next_page_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--window-size") && i + 1 < argc) { // (tests: "width,height", client pixels)
            const wchar_t *p = argv[++i];
            window_w = (int)(parse_seconds(p) / HNS_PER_SEC);
            while (*p && *p != L',')
                p++;
            if (*p)
                window_h = (int)(parse_seconds(p + 1) / HNS_PER_SEC);
        } else if (arg_is(a, L"--video-pattern") && i + 1 < argc) { // (tests: "transfer,primaries,peak")
            const wchar_t *p = argv[++i];
            for (int k = 0; k < 3; k++) {
                app.pattern[k] = (int)(parse_seconds(p) / HNS_PER_SEC);
                while (*p && *p != L',')
                    p++;
                if (*p)
                    p++;
            }
        } else if (arg_is(a, L"--path-box") && i + 1 < argc) { // (tests: the name clicked at that time)
            app.path_box_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--copy-path") && i + 1 < argc) { // (tests: Copy clicked at that time)
            app.copy_path_at = parse_seconds(argv[++i]);
        } else if (arg_is(a, L"--switch-title") && i + 2 < argc) {
            app.switch_title_at = parse_seconds(argv[++i]);
            app.switch_title = (int)(parse_seconds(argv[++i]) / HNS_PER_SEC);
        } else if (arg_is(a, L"--audio-outage") && i + 2 < argc) {
            int64_t from = rt_now_hns() + parse_seconds(argv[++i]);
            audio_out_simulate_outage(from, from + parse_seconds(argv[++i]));
        } else if (a[0] == L'-' && a[1] == L'-')
            rt_log("unknown option %ls", a);
        else
            file = a;
    }

    enable_dpi_awareness();
    // This thread presents every vsync; don't let decoder threads starve it.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (!media_startup()) {
        MessageBoxW(NULL, L"Media Foundation is not available on this system.", APP_NAME, MB_ICONERROR);
        return 1;
    }

    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); // res/gvg.rc
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = CLASS_NAME;
    RegisterClassExW(&wc);

    app.hwnd = CreateWindowExW(0, CLASS_NAME, APP_NAME, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 960, 540,
                               NULL, NULL, inst, NULL);
    if (!app.hwnd)
        return 1;
    // DWM throttles presents during the window-open animation, which would
    // drop the first frames of playback. Appear instantly instead.
    BOOL no_transitions = TRUE;
    DwmSetWindowAttribute(app.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &no_transitions, sizeof(no_transitions));
    app.dpi = window_dpi_scale(app.hwnd);
    RECT rc = { 0, 0, (LONG)S(960), (LONG)S(540) };
    if (window_w > 0 && window_h > 0) { // --window-size: this size, kept for the first file
        rc.right = window_w, rc.bottom = window_h;
        app.keep_size = true;
    }
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    SetWindowPos(app.hwnd, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
    DragAcceptFiles(app.hwnd, TRUE);

    char err[256];
    if (!renderer_init(&app.r, app.hwnd, err, sizeof(err))) {
        wchar_t werr[256];
        utf8_to_wide(err, werr, ARRAY_COUNT(werr));
        MessageBoxW(app.hwnd, werr, APP_NAME, MB_ICONERROR);
        return 1;
    }
    app.start_time = rt_now_hns();
    // Show the window before opening the file: composition settles while the
    // file is probed rather than during the first frames of playback.
    ShowWindow(app.hwnd, SW_SHOWNORMAL);
    if (start_fullscreen)
        set_fullscreen(true);
    render();
    if (app.pattern[0] || app.pattern[1])
        show_pattern();
    else if (file)
        open_file(file);
    if (app.player && start_pos > 0)
        player_seek(app.player, start_pos);
    app.dirty = true;

    int rc_exit = run_loop();

    rt_log("shutting down");
    rt_log("render: %u frames when the swap chain was ready, %u after waiting for it timed out; longest gap %.1f ms, "
           "slowest present %.1f ms", app.rstat.ready, app.rstat.timed_out, (double)app.rstat.max_gap / HNS_PER_MS,
           (double)app.rstat.max_present / HNS_PER_MS);
    close_subs();
    subrender_destroy(app.subrender);
    if (app.player)
        player_close(app.player);
    rt_log("player closed");
    nowplaying_close(&app.np);
    TextSprite *sprites[] = { &app.t_title, &app.t_time, &app.t_status, &app.t_center, &app.t_sub, &app.t_notice,
                              &app.t_name, &app.t_path_title, &app.t_path, &app.t_copy, &app.t_close };
    for (size_t i = 0; i < ARRAY_COUNT(sprites); i++)
        text_sprite_free(sprites[i]);
    for (int i = 0; i < BTN_COUNT; i++)
        text_sprite_free(&app.t_buttons[i]);
    for (int i = 0; i < 2; i++) {
        text_sprite_free(&app.t_nav[i]);
        rt_free(app.nav[i]);
    }
    text_sprite_free(&app.t_pic_info);
    image_sprite_free(&app.picture);
    image_anim_free(&app.anim);
    image_free(&app.anim_frame);
    renderer_shutdown(&app.r);
    media_shutdown();
    CoUninitialize();
    rt_log("bye");
    return rc_exit;
}

void gvg_entry(void)
{
    rt_init();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = app_main(argc, argv);
    LocalFree(argv);
    ExitProcess((UINT)rc);
}
