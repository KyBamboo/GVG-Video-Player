# 🎞️ mp4vprobe: how MPEG-4 Part 2 was worked out and is checked

- 🎯 **For:** `src/mpeg4.c` (MPEG-4 Part 2: DivX 4 and later, Xvid) and `src/mpeg4_tables.h`
- ⚖️ **Checked against:** Windows' MPEG-4 Part 2 decoder, on streams built here bit by bit
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\mp4vtest.dll`)
- ▶️ **Try:** `py -3.11 ours_check.py`, from this folder

How `src/mpeg4.c` (MPEG-4 Part 2: DivX 4 and later, Xvid) was worked out, and how it is checked. The ISO/IEC 14496-2
standard was not used: its text and conformance streams come only with the paid standard. What is generally known about
the format served as hypotheses. Each was put to Windows' own MPEG-4 Part 2 decoder (the `MP4V` MFT) on hand-built
streams, then kept, changed or dropped on what came back. Microsoft's DLLs were not disassembled, and no other decoder's
code or tables were looked at.

Windows has no MPEG-4 Part 2 encoder. So every stream here is built by hand, bit by bit, by the scripts.

Windows is reached through `build\wmvoracle.dll` (`tools/wmvprobe/wmvoracle.c`, which takes any fourcc), our decoder
through `build\mp4vtest.dll` (`mp4vtest.c`; built with `-DMP4V_PROBES` it also says where a frame failed). `build.bat`
builds both. Run the Python from this folder.

Two facts carry the method. Windows' decoder runs a deblocking and deringing post-filter, which
`CODECAPI_AVDecDisableVideoPostProcessing` turns off (`codecapi_scan.py` found it; `mp4vlib.decode` sets it). After that, a
frame it can't read comes back as no frame at all, and a whole one comes back exactly. So a hand-built frame tells whether
it was read to the end, and its pixels show what each part meant.

## The library

- `mp4vlib.py`: bit strings, the headers (VOS, VO, VOL, VOP), Windows' decoder, and ours (`ours()`).
- `ifr.py`, `pfr.py`: hand-built I frames (flat blocks but the one under test) and P frames (over flat tiles).
- `vlc.py`: writing coefficients with the measured tables and the escape's three modes.
- `enc.py`, `penc.py`, `benc.py`: model encoders for I, P and B frames. Each writes a frame from the levels, vectors and
  modes it is given, and works out the picture a decoder that follows the measured rules gives (with the exact IDCT).
- `mc.py`, `qpel.py`: half-sample and quarter-sample prediction as measured.

## The code tables

The walkers grow each code tree by trying bit strings on Windows until it closes (Kraft sum 1, less any unused codes).
They write `data/*.json`. `gentables.py` turns those into `src/mpeg4_tables.h`; `gentables.py --check` says whether the
header still matches.

| Walker | Table |
|---|---|
| `mcbpc_i_codes.py` | I macroblock type and chroma pattern (8 codes and stuffing) |
| `mcbpc_p_codes.py` | P macroblock type and chroma pattern (20 codes and stuffing) |
| `cbpy_codes.py` | luma pattern (16 codes; inter macroblocks take its complement) |
| `tcoef_codes.py`, `tcoef_inter_codes.py` | intra and inter coefficients (102 codes each and the escape) |
| `mvd_codes.py` | vector differences (65 codes) |
| `ac_scans.py` | the two alternate scans that AC prediction implies |
| `matrix_probe.py` | the default MPEG quantisation matrices, weight by weight |
| `rvlc_codes.py`, `rvlc_check.py` | the reversible codes of data partitioning: 169 codewords, each with an intra and an inter meaning, and their escape |

The reversible codes needed care. A block that ends on the end of the data is ambiguous (the stuffing after it was read
as a sign), so a second block with a known code follows the one under test. And in P frames Windows decodes a partition
backwards from its end when reading forwards breaks (what reversible codes are for), so strings that are no codes passed
there: the inter meanings were read for the intra walk's codewords instead.

## The rules

| Script | What it settled |
|---|---|
| `t01_flat.py`, `t02_broken.py` | first contact; what a broken frame gives |
| `esc_check.py` | the escape's three modes |
| `intra_check.py` | DC and AC prediction, quant changes, dequantisation (40 random I frames) |
| `dcthr_check.py` | intra_dc_vlc_thr: the quant it compares, and the DC coded as a coefficient |
| `pcheck.py` | P frames: skips, vectors and their prediction, f_code, rounding, four vectors, intra macroblocks (`--residual`, `--qpel`) |
| `bprobe.py`, `bdelta.py`, `bcheck.py` | B frames: modb, types, dbquant, direct mode and its delta, interpolation (`--residual`, `--qpel`) |
| `qpel_probe.py`, `qpel_chroma.py` | quarter samples: the filter, its mirrored edges, the order of the passes, chroma |
| `mq_check.py` | MPEG quantisation, with default and loaded matrices |
| `idct_probe.py`, `idct_fit.py` | Windows' IDCT: a fixed-point one, within 1 of the exact one; it overflows near the limits |
| `video_check.py` | video packets: the resync marker's length (I 17, P 16 + f_code, B 16 + the larger f_code), the header, no prediction across packets (`--b18`, `--delta`) |
| `edge_check.py` | sizes that aren't multiples of 16: vectors past the edge read the decoded macroblocks there, then repeat |
| `feat_probe.py` | first contact with interlacing, data partitioning and GMC |
| `dp_check.py` | data partitioning: each part's contents and order, the DC and motion markers, the reversible tables, packets, intra_dc_vlc_thr (`--dcthr`, `--ours`) |
| `il_check.py` | interlaced video: `intra` (field DCT, the alternate scan), `rules` and `p` (field prediction, its vectors, the reference padded as a frame), `brules` and `b` (B field vectors, the row's predictors), `direct` (field direct mode's field times and frame-unit verticals); `--qpel`, `--ours` |
| `gmc.py`, `gmc_check.py` | global motion compensation: `trans` (one point), `warp` (two and three points: the virtual points, both roundings, chroma), `mb` (mcsel, a GMC macroblock's vector and its clamp), `bafter` (B frames after S VOPs), `random` (`--qpel`, `--ours`) |
| `sprite_probe.py` | static sprites: Windows refuses them (beside GMC streams from the same header writer, which it decodes) |

## Checking our decoder

- `ours_check.py [seed] [count]`: our decoder on the same random streams as the checks above (I, P with and without
  residuals and quarter samples, B, MPEG quantisation). It must equal the models exactly, and Windows within its IDCT's 1.
- `long_check.py`: 600 frames in a row, past what an 8-bit counter holds (a bug once).
- `video_check.py`, `edge_check.py`, `dp_check.py --ours`, `il_check.py ... --ours` and `gmc_check.py random --ours`
  compare ours as well.
- `speed.py [frames] [--qpel]`: ours and Windows timed on a 720p stress stream (random P frames, every macroblock
  coded).
- `clips.py DIR SOURCE_VIDEO`: real pictures (a video's first frames, a quarter of the size) through a small encoder built
  on the model encoders, in AVI (as Xvid writes it, and packed as DivX does), MP4, Matroska (its own way, and as AVI's
  video goes there), and MPEG-TS; and three more streams using data partitioning (reversible, in packets, no B frames),
  interlacing (field DCT, field prediction and field direct mode on a pattern of macroblocks, the source being
  progressive) and GMC (two warping points), with the models' pictures in
  `expected.json`. `tests\run_tests.ps1` makes them, and `tests\mpeg4_check.py DIR` compares every frame of each file, from
  the start and from the middle.

## Where ours departs from Windows

- Windows' IDCT (above): ours is the exact one.
- In B VOPs with both f_codes 1, ours also takes an 18-bit resync marker, which Windows loses.
- Windows looks for a B VOP's resync marker only before macroblocks it reads bits for; ours before every one. They
  differ only on empty packets.
- Vectors more than about 8 chroma samples past the right edge: Windows' chroma there is garbage; ours repeats the edge.
- Interlaced B VOPs with quarter samples: in a field-predicted macroblock of one direction that carries coefficients,
  Windows gives the bottom field the top field's residual (field DCT: blocks 0/1 on both fields, 2/3 lost; frame DCT:
  each bottom row the residual of the top row above it). Ours applies the residual as everywhere else.
- B VOPs in a layer with the reversible codes come out broken from Windows, coefficients or not; ours reads them as in
  any partitioned layer (where B VOPs aren't partitioned, which Windows confirms without the reversible codes).
- An S VOP with no warping points: Windows' picture is garbage; ours copies the reference.

## Not done

Static sprites, GMC with brightness changes, GMC together with interlacing or data partitioning, and interlacing with
data partitioning: streams using them are refused, and so go to Media Foundation.

Static sprites can't be worked out this way: Windows' decoder doesn't do them (`sprite_probe.py`: with the same layer
header but for its sprite_enable field, a GMC stream decodes and a static sprite one gives no picture, its media type
refused when the header comes as user data), FFmpeg doesn't either, and the standard's test streams for them are
sold with ISO/IEC 14496-4 (its electronic annex), not published.

(`tools/wmvprobe/wmvoracle.c` now asks only for Windows' software decoders: AMD's graphics driver registers a
hardware MPEG-4 Part 2 decoder that the oracle had been picking, which refuses to work without a Direct3D device, so
every probe here failed with "wv_decode: -2". After the fix `gmc_check.py random --ours` and `ours_check.py` agree as
before; one `ours_check.py 1 20` B stream differs from the model by 2 where ours is within the transform's 1 of
Windows, a limit of the model.)

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `data/mcbpc_i.json`, `data/mcbpc_p.json`, `data/cbpy_intra.json`, `data/mvd.json`, `data/tcoef_intra.json`, `data/tcoef_inter.json`, `data/rvlc.json`, `data/rvlc_intra.json`, `data/rvlc_inter.json` | the measured code tables, from the walkers above; `gentables.py` writes `src/mpeg4_tables.h` from them |
| `data/ac_scans.json` | the scans (`ac_scans.py`) |
| `data/default_matrices.json` | the default quantisation matrices (`matrix_probe.py`) |
| `data/idct_blocks.npz` | blocks of Windows' inverse transform, for `idct_fit.py` |
| `tcoef_intra.txt`, `tcoef_inter.txt` | the two coefficient tables printed code by code, with their escape and Kraft sum, for reading |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
