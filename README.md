# 🎬 GVG Player

**A video, picture and 3D model player for Windows, written in C.**

GVG Player opens your videos, music, pictures and 3D models with decoders of its own. Most are written from the
published standards; the AV1, VP9, VP8 and Opus decoders are ported from their reference decoders
(see [Licence](#-licence)). It needs no codec packs and no Store extensions. It has no C runtime either:
the whole player is one `gvg.exe` of about 7 MB that uses only Windows' own system DLLs.

GVG Player is an educational project: it shows how these formats work by decoding them from scratch, and
it is not sold.

[![Licence: MIT](https://img.shields.io/badge/licence-MIT-blue)](LICENSE)
![Platform: Windows](https://img.shields.io/badge/platform-Windows-0078D6)
![Language: C](https://img.shields.io/badge/language-C-555555)
![C runtime: none](https://img.shields.io/badge/C%20runtime-none-brightgreen)
![Size: about 7 MB](https://img.shields.io/badge/size-about%207%20MB-orange)

![GVG Player playing a song: the cover, title, artist and album over a blurred backdrop, a spectrum visualiser and the control bar](docs/images/music-screen.png)

## ✨ Highlights

- 📱 **Phone videos just play.** HEVC (H.265) plays on a plain Windows install, with no codec pack and no
  Store extension. So do VP9 and AV1.
- ⚡ **Fast.** Your graphics card decodes H.264, HEVC and VP9 when it can. When it can't, GVG's own
  software decoders take over: a heavy 1080p HEVC phone clip decodes at about 146 frames a second on six
  cores.
- ✅ **Bit-exact.** The main decoders match the official test streams bit for bit.
  See [Checked, not guessed](#-checked-not-guessed).
- 🌈 **HDR that isn't washed out.** HDR10 and HLG video is tone-mapped for your screen, and pictures are
  colour managed with their ICC profiles.
- 🎵 **A screen for music.** Songs show their cover, title, artist and album, with a spectrum visualiser
  in the cover's colours.
- 💬 **Subtitles and tracks.** Text and picture subtitles, from a file or inside the video. Switch audio
  tracks and subtitles while it plays.
- 🧊 **3D models too.** Open an STL, STEP, OBJ, FBX, 3MF or DXF file and turn it with the mouse. Measure
  distances, hole diameters and angles, or cut it open to look inside.
- 🔎 **Thumbnails Windows doesn't have.** File Explorer shows your 3D models as they look, and Photoshop, QOI, TGA,
  DDS, HDR, uncompressed OpenEXR and SVG pictures too.
- 📀 **DVD folders.** Open a `VIDEO_TS` folder to pick titles, chapters, audio languages and subtitles.
- 📁 **Flip through a folder.** Arrows at the window's edges open the previous or next file.
- 🪶 **One small file.** `gvg.exe` needs no other files, no runtime and no codec pack.

## 🎞️ What it plays

| | |
|---|---|
| 🎞️ **Video** | H.264, HEVC (H.265), AV1, VP9, VP8, MPEG-1, MPEG-2, WMV 7, 8 and 9, VC-1, MPEG-4 Part 2 (DivX, Xvid), DivX 3 and Microsoft MPEG-4 v1 and v2, H.263 and Sorenson Spark, Theora, Motion JPEG, DV (with DVCPRO, DVCPRO50 and DVCPRO HD), VC-3 (DNxHD, DNxHR), Apple ProRes |
| 🔊 **Audio** | AAC and HE-AAC, MP3 (and MP2, MP1), FLAC, Opus, Vorbis, AC-3 and E-AC-3 (Dolby Digital), DTS (its core), WMA (Standard, Pro, Lossless and Voice), WAV, AIFF and other uncompressed audio |
| 📦 **Files** | MP4, MOV, MKV, WebM, AVI, FLV, MXF, MPEG program and transport streams (.mpg, .vob, .ts, .m2ts), WMV and WMA, Ogg, IVF, raw video streams, DVD-Video folders |
| 🖼️ **Pictures** | PNG and APNG, JPEG, GIF, WebP, HEIC, AVIF, BMP, ICO, CUR, TIFF, netpbm, QOI, TGA, Radiance HDR, DDS, Photoshop (PSD, PSB), OpenEXR (uncompressed); SVG, JPEG XR, JPEG XL and camera raw files through Windows |
| 🧊 **3D models** | STL, STEP (.step, .stp), OBJ and FBX with their colours and pictures, 3MF, DXF drawings |
| 💬 **Subtitles** | SRT, ASS/SSA, WebVTT, text tracks inside MKV and MP4, DVD subpictures, VobSub (.idx/.sub), Blu-ray PGS (.sup) |

GVG decodes all of these itself, except the ones that say "through Windows". Anything else is handed to
Windows' Media Foundation.

👉 Every format in detail: [video](docs/video.md) · [audio](docs/audio.md) · [files and discs](docs/containers.md)
· [pictures](docs/pictures.md) · [3D models](docs/models.md) · [the player](docs/player.md)

![ASS subtitles drawn by GVG's own renderer over a test clip: one in the top left with softened edges, one placed in the middle with a border, one moving and fading](docs/images/subtitles.png)

## 📥 Install

1. ⬇️ **Download it.** Get the newest zip from
   [Releases](https://github.com/KyBamboo/GVG-Video-Player/releases) and unzip it anywhere. `gvg.exe` runs as it is.
2. 📥 **Install it, if you like.** Run `gvg.exe --install`. Windows asks for administrator rights. GVG copies
   itself to `Program Files\GVG Player` and adds itself to "Open with" for everyone on the PC. 3D models, and
   pictures Windows has no thumbnails for, get them in File Explorer.
3. ⭐ **Make it your default.** GVG then opens Windows' **Default apps** settings. Pick GVG Player for the
   file types you want. It never changes your defaults by itself.

🛡️ `gvg.exe` isn't signed, so Windows SmartScreen may say "Windows protected your PC". Choose **More info**, then
**Run anyway**, or build it yourself:

1. 🧰 **Get a compiler.** MinGW-w64 GCC, for example:
   ```
   winget install BrechtSanders.WinLibs.MCF.UCRT
   ```
2. 🔨 **Build it.** In the project's folder, run `build.bat`. The player is `build\gvg.exe`.

💡 Good to know:

- To update, run `--install` again from a new download or build.
- To remove it, run `gvg --uninstall`, or uninstall it from Windows' list of installed apps in Settings.
- Don't want to install? `gvg.exe` runs from anywhere. `gvg --register` adds it to "Open with" for just
  you, with no administrator rights.
- Prefer Visual Studio? Open `msvc\GVG.sln`. See [Building](docs/building.md).

## 🎮 Using it

Open a file any of these ways:

- 🖱️ Double-click it (once GVG is your default), or right-click it → **Open with** → **GVG Player**.
- 📂 Drop it on the window, or press **O**.
- ⌨️ From a terminal: `gvg "My video.mp4"`

Subtitles next to a video with the same name (`Film.srt`, `Film.en.srt`) load by themselves.

### ⌨️ Keys for videos and music

| Key | What it does |
|---|---|
| **Space** or **K** (or right-click) | ⏯️ Play / pause |
| **←** / **→** | ⏪ Back / forward 5 seconds (hold **Ctrl** for 60) |
| **Page Up** / **Page Down** | ⏭️ Next / previous chapter (no chapters: forward / back 60 seconds) |
| **Home** | ⏮️ Back to the start |
| **↑** / **↓** or mouse wheel | 🔊 Volume |
| **M** | 🔇 Mute |
| **L** | 🔁 Repeat |
| **F**, **Enter** or double-click | 🖥️ Fullscreen (**Esc** leaves) |
| **A** | 🗣️ Next audio track |
| **C** | 💬 Next subtitles (after the last: off) |
| **N** / **P** | 📁 Next / previous file in the folder |
| **S** | 📸 Save a screenshot (PNG, in your Pictures folder) |
| **O** | 📂 Open a file |
| **Q** | 🚪 Quit |

### 🖼️ Keys for pictures

| Key or mouse | What it does |
|---|---|
| Mouse wheel | 🔍 Zoom in and out around the pointer |
| **+** / **-** | 🔍 Zoom in / out |
| **0** | 🖼️ Fit to the window |
| **1** | 🔎 Actual pixels |
| Drag | ✋ Move a zoomed-in picture |
| **B** | 🏁 Light or dark checks behind a see-through picture |
| **←** / **→** or **P** / **N** | 📁 Previous / next file in the folder |
| **Page Up** / **Page Down** | 📄 Previous / next page of a TIFF (**Home**, **End**: first, last) |

### 🧊 Keys for 3D models

| Key or mouse | What it does |
|---|---|
| Drag | 🔄 Turn the model (a flat drawing moves instead) |
| Right-drag or **Shift** + drag | ✋ Move it |
| Mouse wheel | 🔍 Zoom in and out around the pointer |
| **0** | 🧊 Fit to the window |
| **1** to **7** | 👁️ Front, back, left, right, top, bottom, corner |
| **W** | 🕸️ Shaded, with the mesh, or wireframe |
| **M** | 📏 Measure between two points; again: faces, edges and holes |
| **C** | ✂️ Cut it open, or whole again (**X**, **Y**, **Z**: across which axis) |
| **←** / **→** or **P** / **N** | 📁 Previous / next file in the folder |

Right-click for a menu with all the views.

### 🖱️ The control bar

Move the mouse and the control bar appears. It has play/pause, back 10 seconds, forward 30 seconds, the
seek bar, the **CC** menu (DVD titles, audio tracks, subtitles, a subtitle file), repeat, mute and
fullscreen. Click the file's name to see its full path, with a **Copy** button.

### 🧩 Handy options

```
gvg --start 90 film.mkv              start 90 seconds in
gvg --fullscreen --volume 50 clip.mp4
gvg --sub film.en.srt film.mp4       show the subtitles in that file
gvg --no-hwdec clip.mp4              decode on the CPU instead of the graphics card
```

👉 Every key and option: [Using GVG Player](docs/using.md)

## ✅ Checked, not guessed

Each decoder is written from the format's published specification (ITU-T, ISO/IEC, SMPTE, IETF RFCs and
the makers' own) where there is one. Then it is checked against reference decoders and the official test
streams:

- 🎯 **HEVC**: bit-exact on all 147 JCT-VC version 1 conformance streams and all 49 range-extension ones.
- 🎯 **H.264**: matches the reference output on all 230 JVT conformance streams, in software and on the GPU.
- 🎯 **AV1**: bit-exact on libaom's test vectors and on all 358 8-bit and 71 10-bit streams of dav1d's
  own test data.
- 🎯 **MPEG-2**: bit-exact with the MPEG reference decoder on all 48 ISO/IEC 13818-4 Main Profile
  conformance streams.
- 🎯 **VC-3**: checked on SMPTE RP 2019-2's 40 conformance streams against SMPTE's reference decoder.
- 🔍 For formats Microsoft never published (WMA, WMV 7 and 8, DivX 3 and its cousins), Windows' own
  decoders were used as black boxes, and GVG's output is compared with theirs.
- 🔍 FBX has no published specification either: Autodesk keeps it to itself. GVG's reader comes from what others have
  written about the files, and [its page](docs/models.md#fbx-in-detail) says how far it has been checked.

`gvg --compare` decodes a video twice, on the graphics card and in software (or against Windows' decoder),
and compares every pixel. See [`--compare` and `mktestvid`](docs/compare.md).

🧪 To run the tests:

```
powershell -ExecutionPolicy Bypass -File tests\run_tests.ps1
```

[Testing](docs/testing.md) explains what they cover.

## 📚 Docs

| | |
|---|---|
| 🎞️ [Video decoders](docs/video.md) | Every video format: how it's decoded and checked |
| 🔊 [Audio decoders](docs/audio.md) | Every sound format: how it's decoded and checked |
| 📦 [Files and discs](docs/containers.md) | MP4, MKV, AVI, FLV, MXF, ASF, MPEG streams, Ogg, raw streams, DVD folders, crop and pixel shape |
| 🖼️ [Pictures](docs/pictures.md) | The picture decoders, colour management and HDR photos |
| 🧊 [3D models](docs/models.md) | STL, STEP, OBJ, FBX, 3MF and DXF: what's read, the controls, how it's checked |
| ▶️ [The player](docs/player.md) | Subtitles, tracks, the screen, sound, controls and the music screen |
| 🎮 [Using GVG Player](docs/using.md) | Every option and key, installing, and the log |
| 🛠️ [Building](docs/building.md) | GCC or Visual Studio, and the rules for code without a C runtime |
| ⚙️ [How it works](docs/how-it-works.md) | The threads, the clock, and what every source file does |
| 🔬 [`--compare` and `mktestvid`](docs/compare.md) | Checking and timing the decoders |
| 🧪 [Testing](docs/testing.md) | The test run, the conformance suites and the test encoders |
| 🧰 [Tools](tools/README.md) | The probes that worked formats out, and the checks and generators |
| 🗺️ [Roadmap](docs/roadmap.md) | What's done and what's next |

## 📜 Licence

GVG Player is under the MIT licence: see [`LICENSE`](LICENSE).

Four parts are derived from other projects and stay under their own
BSD-style licences, whose notices are in [`NOTICE`](NOTICE): the AV1 decoder
(dav1d), the VP9 decoder (libvpx), the Opus decoder (the libopus / RFC
6716 reference implementation) and the VP8 decoder (the RFC 6386
reference decoder). Ship `NOTICE` with any copy of GVG, in source or
binary form. Everything else is written from the published standards, or,
for the few formats that have none, from public descriptions and tests.

Every source file says which licence it is under in its first lines, as
an SPDX identifier: `MIT` for GVG's own files, `BSD-2-Clause` for the AV1
decoder's (`src/av1`), `BSD-3-Clause` for the VP9, Opus and VP8 decoders',
and `MIT AND BSD-3-Clause` for the two that are GVG's own with parts from
libvpx or RFC 6386 (`src/media_vp9.c`, `tests/webp_enc.py`). The scripts
that write source files (`tools/make_vsproj.py`, `gen_itx_1d.py` and the
table generators) write the same lines.
