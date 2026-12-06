# 📚 GVG Player docs

[🏠 Back to the README](../README.md)

The [README](../README.md) is the short tour. These pages have the full detail: how each format is decoded,
how it was checked, and how the player is built.

## 🎬 What it plays

| | |
|---|---|
| 🎞️ [Video decoders](video.md) | HEVC, H.264, VP8, VP9, AV1, MPEG-1 and 2, WMV and VC-1, the MPEG-4 family, Motion JPEG, Theora, H.263, DV, VC-3, ProRes |
| 🔊 [Audio decoders](audio.md) | AAC, MP3, FLAC, Opus, Vorbis, AC-3 and E-AC-3, DTS, the four WMAs, uncompressed audio |
| 📦 [Files and discs](containers.md) | MP4 and MOV, Matroska and WebM, AVI, FLV, MXF, MPEG streams, DVD-Video folders, chained Ogg, the container's crop and pixel shape |
| 🖼️ [Pictures](pictures.md) | Showing pictures, every picture decoder, colour management, gain-mapped HDR photos |
| ▶️ [The player](player.md) | Subtitles, audio tracks, the picture on screen, sound, controls, the music screen, Media Foundation |

## 🎮 Using it

| | |
|---|---|
| 🎮 [Using GVG Player](using.md) | Every command-line option, installing and registering, every key, the log |
| 🔬 [`--compare` and `mktestvid`](compare.md) | Checking and timing the decoders, and making test streams |

## 🛠️ Inside it

| | |
|---|---|
| 🛠️ [Building](building.md) | With GCC or Visual Studio, and the rules for code without a C runtime |
| ⚙️ [How it works](how-it-works.md) | The threads, the clock, and what every source file does |
| 🧪 [Testing](testing.md) | The test run, the conformance suites, the test encoders and the probes |
| 🗺️ [Roadmap](roadmap.md) | What's done and what's still to do |

The tools that worked out formats with no published description have their own notes, in the README of each
folder under [`tools/`](../tools) (for example [`tools/wmaprobe`](../tools/wmaprobe/README.md) and
[`tools/wmvprobe`](../tools/wmvprobe/README.md)).

🐍 The Python scripts these pages name (the test encoders, checks, probes and the generators such as
`tools/make_vsproj.py`) are kept out of the public repository on GitHub. Without them, the test run skips
the parts that need them.

📸 The two screenshots in [`images/`](images) were taken by the test run (`tests/run_tests.ps1`) from its own
generated test media.
