# 🧰 Tools

This folder holds what was used to work out GVG's decoders and to check them. None of it is part of the player.
There are three kinds of tool:

- 🔍 **Probes** worked out formats that have no free specification, or the parts a standard leaves open.
- ✅ **Checks** compare our decoders and readers with a reference.
- 🛠️ **Generators** write some of the source files.

Every folder has a README that says what its tool is for, what it needs and how to run it.

## 🧰 What you need

- Windows, and `build.bat` run first: most tools load a DLL that it builds into `build\`.
- Python 3 (`py -3.11`). Most probes also need numpy (`py -3.11 -m pip install numpy`).
- Anything else a tool needs is in its README.

## 🔍 Probes

Each probe builds streams by hand, gives them to a reference decoder used as a black box (mostly Windows' own), and
keeps or drops a guess by what comes back. Microsoft's DLLs were never disassembled, and no other decoder's source
or tables were used.

| Folder | What it worked out |
| ------ | ------------------ |
| 🎞️ [`wmvprobe`](wmvprobe/README.md) | WMV 9 and VC-1, interlaced included |
| 🎞️ [`wmv8probe`](wmv8probe/README.md) | WMV 7 and WMV 8, X8 key frames included |
| 🎞️ [`mp4vprobe`](mp4vprobe/README.md) | MPEG-4 Part 2 (DivX 4 and later, Xvid) |
| 🎞️ [`mp43probe`](mp43probe/README.md) | Microsoft MPEG-4 v3 (DivX 3) |
| 🎞️ [`mp42probe`](mp42probe/README.md) | Microsoft MPEG-4 v2 and v1 |
| 📼 [`dvprobe`](dvprobe/README.md) | DV, DVCPRO, DVCPRO50, DVCPRO HD and DV's sound, where the standards leave it to the decoder |
| 🔊 [`wmaprobe`](wmaprobe/README.md) | WMA 1 and 2, WMA Pro, WMA Lossless and WMA Voice |
| 🔊 [`aacprobe`](aacprobe/README.md) | HE-AAC's SBR and parametric stereo: their tables, and where Windows goes its own way |
| 🔊 [`dtsprobe`](dtsprobe/README.md) | DTS: the two code books its standard leaves out, and the check of the decoder |

## ✅ Checks

| Folder | What it checks |
| ------ | -------------- |
| 📦 [`mxfprobe`](mxfprobe/README.md) | the MXF reader, against what's really in each sample file |
| 🔊 [`pcmprobe`](pcmprobe/README.md) | the PCM readers: every layout in every container |
| ⚡ [`av1simd`](av1simd/README.md) | the AV1 decoder's SIMD against its C: 747 functions |
| 🗜️ [`inflatetest`](inflatetest/README.md) | our DEFLATE decoder against Python's zlib |
| 🖼️ [`picsubtest`](picsubtest/README.md) | the DVD and Blu-ray subtitle decoders, on good and damaged data |
| 🎬 [`vc3test`](vc3test/README.md) | the VC-3 (DNxHD, DNxHR) decoder as a DLL, for `tests\vc3_conformance.py` |
| 🎬 [`prorestest`](prorestest/README.md) | the ProRes decoder as a DLL, for `tests\prores_check.py` |

## 🛠️ Single files

| File | What it does |
| ---- | ------------ |
| `mktestvid.c` | `build\mktestvid.exe`: test clips with timestamps burned into every frame ([how to use it](../docs/compare.md)) |
| `make_icon.py` | draws the program icon, `res/gvg.ico` (needs Pillow) |
| `make_vsproj.py` | writes the Visual Studio solution in `msvc/` from `build.bat`'s lists ([Building](../docs/building.md)) |
| `h264_cabac444.py` | writes `src/h264_cabac_init444.h` from the JM reference software's CABAC tables (`--check` compares) |
| `h263tables.py` | writes `src/h263_tables.h` from the text of ITU-T Rec. H.263 (`--check` compares) |
| `vc3_tables.py` | writes `src/vc3_tables.h` from the text of SMPTE ST 2019-1 |
| `export_github.ps1` | makes the `Github` folder: a copy of the project, with a fresh git history, to publish on GitHub |

[Testing](../docs/testing.md) shows how these fit into the test run, and [How it works](../docs/how-it-works.md)
lists every file.

---

[🏠 README](../README.md) · [📚 All docs](../docs/README.md)
