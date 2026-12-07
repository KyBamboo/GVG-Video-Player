# 🎞️ mp42probe: how Microsoft MPEG-4 v2 and v1 were worked out

- 🎯 **For:** `src/wmv8.c`'s versions 2 and 1 (MP42, DIV2, MPG4, MP41, DIV1)
- ⚖️ **Checked against:** Windows' Mpeg4 Decoder MFT, on frames from the models in this folder
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\wmv8test.dll`)
- ▶️ **Try:** `py -3.11 c_check.py`, from this folder

How Microsoft's MPEG-4 v2 (fourcc MP42, also DIV2) and v1 (MPG4, also MP41 and DIV1) were worked out, for
`src/wmv8.c`'s versions 2 and 1. As with MPEG-4 v3 (`tools/mp43probe`): no specification exists, so guesses were put
to Windows' own decoder on hand-built frames and kept, changed or dropped on what came back. Microsoft's DLLs were
not disassembled, and no other decoder's source or tables were used.

Windows has no encoder for either version (nor an old VfW one on this machine), so every frame here comes from the
models in this folder, built up rule by rule. Run the scripts from this folder.

## Talking to Windows

`build\wmvoracle.dll` (`tools/wmvprobe/wmvoracle.c`) with fourcc MP42 or MPG4: both go to Windows' "Mpeg4 Decoder
MFT" (mpg4decd.dll). As with MPEG-4 v3, it gives pictures only for samples marked as clean points, and only as packed
4:2:2 (YUY2), whose chroma row pairs were always copies.

A frame Windows can't parse gives no error: the output buffer comes back as it was, which is often an earlier
picture or the heap's contents (text included). Early probes mistook such leftovers for decodes; from then on a frame
counted only when its picture was exactly the one a hypothesis predicted (or, for the first header probes, came out
the same on two decodes with every block flat).

## The library

- `m2lib.py`: the oracle call.
- `m2key.py`: `Key2`, the key-frame model (both versions); `check(...)` puts random key frames to Windows.
- `m2p.py`: `P2`, the P-frame model; `check(...)` random sequences (`everything=True`: every option at random).
- `type_walk.py VERSION [key|p]`: walks the macroblock type and chroma pattern codes.
- `code_check.py [VERSION]`: every coefficient code alone in a luma and a chroma block.
- `c_check.py [count] [seed] [version]`: GVG's decoder (`build\wmv8test.dll`) against Windows and the models on random
  sequences of every option.
- `real_files.py [frames]`: real v1, v2 and v3 files (`build\samples\msmpeg4`, 14 of them downloaded from FFmpeg's
  public sample site: AVI and ASF, Microsoft's encoders, DivX 3's and FFmpeg's), each file's frames decoded by ours and
  by Windows' decoder.

## What was found

Both versions:

- H.263's macroblock layer with MPEG-4 Part 2's code tables (as measured on Windows' MPEG-4 Part 2 decoder,
  `tools/mp4vprobe/data`): cbpy (inter macroblocks 15 minus it, but see below), the vector differences (-32..32 half
  samples), the intra coefficient table for intra luma blocks and the inter table for intra chroma blocks and every
  inter block, from the first place for inter blocks, after the DC for intra ones (`code_check.py`: every code right,
  the other table wrong in 92 of 102).
- DC differences: MPEG-4's dct_dc_size codes with every bit inverted (luma 100 for size 0, chroma 00), then MPEG-4's
  differential bits (and a marker after sizes above 8). DC scale 8 at every quantiser, luma and chroma, 128 outside.
- H.263 dequantisation; the MPEG-2 reference inverse transform, as Windows' WMV and MPEG-4 v3 decoders have it (all
  102 single-code blocks exact with it; the exact transform is off by 1 in 11).
- The zigzag scan (AC prediction aside).
- P frames: a vector is the prediction plus the difference, less 64 from 64 up and plus 64 from -64 down (so -63..63;
  the sum isn't wrapped into -32..31); the prediction the median of the left, above and above-right macroblocks'
  vectors (skipped and intra ones 0; 0 outside, but on the top row the left one alone); half-sample motion compensation
  with the edges extended, rounding always 0; the chroma vector (m >> 1) | (m & 1). Inter residuals are clipped.
- Escape levels of 0 and -128 are taken as written.

Version 2 (MP42):

- Picture header: type (2 bits, 00 key, 01 P), quantiser (5); key frames the slice code (5, at least 23; slices =
  code - 22, and as with v3 the first key frame's count holds: Windows ignores later key frames' codes); P frames a
  skip-bits flag (1).
- Key-frame macroblock: a chroma pattern code of its own, 1 (none), 01 (both), 001 (Cb), 000 (Cr), not H.263's mcbpc
  (no quantiser changes); ac_pred_flag; cbpy; the blocks.
- P-frame macroblock: a skip bit (1 skipped) when the flag says so; a type and pattern code of its own, inter 1, 00,
  011, 01001 (patterns 0, Cr, Cb, both) and intra 0101, 0100001, 0100000, 010001 (`type_walk.py`; complete, so no
  quantiser changes or four-vector macroblocks); cbpy, inverted for inter macroblocks except with both chroma blocks
  coded (01001), where Windows reads it uninverted; an inter macroblock's vector, an intra one's ac_pred_flag.
- DC prediction as MPEG-4 v3's: the gradient rule with ties from the top, from this frame's intra blocks only, not
  above a slice's first row; AC prediction likewise, with MPEG-4's alternate scans (horizontal from the top, vertical
  from the left). Vector prediction also takes a slice's first row as a top row.
- Escapes as MPEG-4 v3's (WMV 7's order): 1 + a code whose level the table's longest for its last and run is added
  to; 01 + a code whose run the table's longest for its last and level is added to, in inter blocks too (v3 adds 1
  more there); 00 + last (1), run (6), level (8, two's complement).

Version 1 (MPG4):

- 37 bits before the picture header that Windows doesn't read at all (any values do): in encoders' streams a start
  code, 00 00 01 00, and a picture number (5 bits).
- Picture header: type (2), quantiser (5); key frames a slice code (5: Windows refuses 0, and slices change nothing);
  P frames nothing more: every macroblock has its skip bit.
- Macroblocks: H.263's mcbpc codes, but every type other than plain inter is read as an intra macroblock with the
  code's chroma pattern and no quantiser change: in key frames types 3 and 4 (stuffing refused), in P frames types 1
  (inter with a quantiser change), 2 (four vectors), 3, 4 and the stuffing code (as pattern 0). `type_walk.py`
  can be fooled here by leftover pictures (see above); random payloads settled it. No AC prediction; cbpy inverted for
  every macroblock of a P frame, intra ones too.
- DC prediction: each block from the previous intra block of its plane in coding order, 128 at the start of every
  macroblock row (inter macroblocks leave it be).
- An uncoded intra block's pixels are its DC level kept to 8 bits (272 shows as 16, -12 as 244), not clipped; a coded
  block (even one whose coefficients are all 0) is clipped as usual.
- Escape: H.263's, last (1), run (6), level (8, two's complement).

`c_check.py` (150 random sequences of each version: every picture of ours the same as Windows' and the models') and
`tests/msmpeg4_v12_check.py` (clips in AVI under each name and Matroska through `gvg --compare`, after a seek too, and
with `--mf` Windows' own AVI playback) check the decoder against all of it.

Real files (`real_files.py`): all 14 the same as Windows' decoder picture for picture (up to 300 frames each), but for
msmpeg4-bug.avi's frame 80, a damaged frame (FFmpeg's decoder errs on it too): Windows drops it whole, repeating the
picture before, where ours keeps the 102 macroblocks it could read, so the two differ until the next key frame. They
showed one thing the hand-built frames had missed, MPEG-4 v3's rounding trailer (`tools/mp43probe`). Windows' own
playback of some of these files shows different pictures at given times (it leaves out the first picture of some old
ASF files and repeats pictures where the timestamps leave gaps), but fed the same frames its decoder makes the same
pictures as ours.

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `v1_types.py` | version 1's macroblock type codes against Windows, with random payloads every time, so no picture left over from an earlier decode can pass for a match |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
