# 🛠️ Building GVG Player

[🏠 README](../README.md) · [📚 All docs](README.md)

GVG Player is written in C with **no C runtime**: no msvcrt, no ucrt, no libgcc. The executable imports only
Windows system DLLs and is about 7 MB.

Two ways to build, giving the same program: MinGW-w64 GCC with `build.bat`, or Visual Studio with
`msvc\GVG.sln`. Then the rules every source file follows to stay free of the C runtime.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## With GCC

Needs MinGW-w64 GCC (e.g. `winget install BrechtSanders.WinLibs.MCF.UCRT`).

```
build.bat          optimised build -> build\gvgthumb.dll (which goes inside gvg.exe), build\gvg.exe, build\mktestvid.exe, build\wmaoracle.dll, build\wmaprotest.dll,
                   build\wmalltest.dll, build\wmvoracle.dll, build\vc1test.dll
build.bat debug    -O0 -g
```

To confirm nothing from a C runtime slipped in:

```
objdump -p build\gvg.exe | findstr "DLL Name"
```

## With Visual Studio

Needs Visual Studio with the *Desktop development with C++* workload (MSVC and a Windows SDK). Open
`msvc\GVG.sln`, choose Release or Debug (x64) and build, or from a Developer Command Prompt:

```
msbuild msvc\GVG.sln /p:Configuration=Release /p:Platform=x64
```

The player is `build\msvc\x64\Release\gvg.exe` (or `...\Debug\`: unoptimised, with symbols), with `mktestvid.exe`
and the tool DLLs beside it; the objects go in `build\msvc\obj`. Made and checked with Visual Studio 2026 (toolset
v145); the projects take whichever toolset is installed, and Visual Studio 2022 17.5 or later should build them too
(not tried: it is the first with `/experimental:c11atomics`).

The solution has a project for each program `build.bat` builds, with the same files and options:
`tools\make_vsproj.py` writes them from `build.bat`'s own lists. So `build.bat` stays the one list of sources:
after changing it, run `py -3 tools\make_vsproj.py` rather than editing the `.vcxproj` files. What all the
projects share (C17, the warnings, no C runtime, the 2 MB stack MinGW gives) is in `msvc\gvg.props`.

It is CRT-free too: `src\msvc.h`, force-included, stands in for GCC's built-ins with MSVC's intrinsics;
`src\chkstk_msvc.asm` is the stack probe MSVC's code calls; `src\msvc_guids.c` defines the COM interface IDs that
MinGW's libuuid has and the SDK's libraries don't; and every project links with `/NODEFAULTLIB`. To check:

```
dumpbin /dependents build\msvc\x64\Release\gvg.exe
```

What differs:

- Speed. The software decoders run 8-22% slower in the Visual Studio build (one thread on the test clips, frames a
  second: H.264 22% fewer, HEVC 16%, AV1 15% at 1080p and 8% on a small all-intra one), being MSVC's `/O2` against
  GCC's `-O3`: the SIMD is the same in both, every function of it. Whole-program optimisation and `/Ob3` won back
  no more than 6%, so they are off. Decoding on the GPU is the same in both. For playing, use `build.bat`'s; the
  solution is for building and debugging in Visual Studio.
- The tool scripts load their DLLs from `build\`, that is, `build.bat`'s. `tools\av1simd\check.py` takes another
  with `AV1SIMDTEST_DLL`: with Visual Studio's (`build\msvc\x64\Release\av1simdtest.dll`) all 747 SIMD functions
  match the C as MSVC compiles it, and with AVX2 hidden the 288 that have SSE versions.

`tests\compare_builds.py` runs the two builds on the local test collections and compares every output byte for
byte: each software decoder's frames, the audio decoders' samples, and pictures as decoded, colour-managed and in
wide colour. On 2026-11-29 the two gave the same output for all 3,690 files: 1,162 video streams (every libaom and
dav1d AV1 vector, the HEVC and H.264 conformance suites, 63 other clips), 27 audio files and 2,501 pictures (with
the 47 broken files both refuse). The Debug build gave the same on the clips tried.

```
py -3 tests\compare_builds.py build\gvg.exe build\msvc\x64\Release\gvg.exe --per 0
```

## Rules for no-CRT code

- The entry point is `gvg_entry` (set with `-Wl,--entry`, or `/ENTRY` in Visual Studio), not
  `main`/`WinMain`. It parses the command line itself and ends with `ExitProcess`.
- Never call anything from `<stdio.h>`, `<stdlib.h>`, `<math.h>` or
  `<string.h>` except `memcpy`/`memset`/`memmove`/`memcmp`, which `rt.c`
  defines because GCC emits calls to them for struct copies.
- Use the `rt_*` functions (`rt_alloc`, `rt_snprintf`, `rt_log`…) or Win32.
- `-nostdlib` makes the link fail if anything slips in. That is the safety net.
- COM is used from C through the `COBJMACROS` wrappers (`IMFSample_Release(x)`).
- Big stack frames are fine: `rt.c` provides the `___chkstk_ms` stack probe (`src\chkstk_msvc.asm` MSVC's
  `__chkstk`).
- Two reads from one bit reader go in two statements, never one expression (`get(b, 8) << 8 | get(b, 8)`):
  C leaves the order of an expression's operands open, and GCC and MSVC take them in different orders.
  `tests\compare_builds.py` caught four of these (FLAC's long Rice codes, and the 32-bit reads of WMA Pro,
  Lossless and Voice).

---

[🏠 README](../README.md) · [📚 All docs](README.md)
