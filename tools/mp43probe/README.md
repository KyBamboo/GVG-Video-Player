# 🎞️ mp43probe: how Microsoft MPEG-4 v3 (DivX 3) was worked out

- 🎯 **For:** `src/wmv8.c`'s version 3 (MP43, DIV3 and its other names)
- ⚖️ **Checked against:** Windows' Mpeg43 Decoder MFT, on frames from the WMV 7 models of `tools/wmv8probe`
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\wmv8test.dll`)
- ▶️ **Try:** `py -3.11 c_check.py`, from this folder

How Microsoft's MPEG-4 v3 (fourcc MP43; "DivX 3", DIV3, and its other names) was worked out, for `src/wmv8.c`'s
version 3. As with WMV 7 and 8 (`tools/wmv8probe`): no specification exists, so what is generally said of the format
(that WMV 7 grew out of it) served as the hypothesis, put to Windows' own decoder (its "Mpeg43 Decoder MFT") on
hand-built frames and kept, changed or dropped on what came back. Microsoft's DLLs were not disassembled, and no
other decoder's source or tables were used.

Windows has no MPEG-4 v3 encoder, so every frame here comes from the WMV 7 models of `tools/wmv8probe` (`w7frame.py`,
`w7pframe.py`), changed where MPEG-4 v3 turned out to differ. Run the scripts from this folder.

## Talking to Windows

`build\wmvoracle.dll` (`tools/wmvprobe/wmvoracle.c`) with fourcc MP43. Two things were needed:

- The decoder gives a picture only for samples marked as clean points (`MFSampleExtension_CleanPoint`); without the
  mark it takes every frame and returns nothing.
- It outputs only packed 4:2:2 (YUY2, UYVY...). `wmvoracle.c` turns YUY2 into I420 from each row pair's first chroma
  row and counts the pairs whose second row differs (`wv_yuy2_rows_differ`): none ever has, so the chroma is the
  decoder's 4:2:0 exactly.

## The library

- `m3lib.py`: the oracle call, the picture headers.
- `m3key.py`: `Model3`, WMV 7's key-frame model with MPEG-4 v3's rules; `check(...)` puts random key frames to Windows.
- `m3p.py`: `PModel3`, WMV 7's P-frame model likewise; `check(...)` random sequences (`everything=True`: every option
  at random).
- `scan_probe.py`: the intra scan, place by place (a block with one coefficient, found again by a forward DCT).
- `trailer.py`: the trailer after a key frame's macroblocks, with 9 to 24 bits left there.
- `c_check.py [count] [seed]`: GVG's decoder (`build\wmv8test.dll` with fourcc MP43) against Windows and the model on
  random sequences of every option.

## What was found

Everything not listed is WMV 7's: the macroblock pattern codes (key frames and P frames, with the key frames' luma
pattern prediction), the AC prediction bit, the DC difference codes and tables, the six coefficient tables (intra luma
0-2, intra chroma 0-2, which inter blocks also take), the escape's first form, dequantisation, the inverse transform
(the MPEG-2 reference one, as Windows' WMV decoder has it), skip bits, the vector codes and tables, median vector
prediction (the left vector alone on a slice's first row), half-sample motion compensation with edges extended, the
chroma vector rule, and intra macroblocks in P frames (DC and AC prediction from this frame's intra blocks only).

- Picture header (`m3lib.py`): type (2 bits, 00 key, 01 P), quantiser (5); key frames then the slice code (5; slices
  = code - 22), the chroma and luma coefficient table selectors (0, 10, 11) and the DC table selector (1); P frames the
  skip-bits flag (1), the table selector, the DC table selector and the vector table selector (1). No frame rate, bit
  rate, rounding flag or per-macroblock selectors.
- DC scale (`m3key.py`): MPEG-4 Part 2's scaler, luma 8, 2q, q + 8, 2q - 16 and chroma 8, (q + 13) / 2, q - 6 (WMV 7:
  (q >> 1) + 6 for both); the predictor outside the picture (1024 + scale / 2) / scale of the plane's own scale.
- DC prediction direction: from the top when |a - b| <= |b - c| (WMV 7: <, ties from the left).
- Scans (`scan_probe.py`, random frames): the zigzag for intra blocks without AC prediction and for inter blocks;
  with AC prediction MPEG-4's alternate-horizontal scan predicting from the top, alternate-vertical from the left.
- Escape, second form: the run plus the table's longest run for the code's last and level in intra blocks; plus that
  and 1 in inter blocks (WMV 7: plus 1 in both).
- Escape, third form: last (1), run (6), level (8, two's complement), nothing stated first (WMV 7: lengths stated by a
  frame's first such escape).
- Slices: DC and AC prediction don't reach above a slice's first row (WMV 7: they do); the key frames' luma pattern
  prediction does. The slice count is the first key frame's: Windows ignores later key frames' slice codes.
- Rounding: WMV 7's frame rate (5), bit rate (11) and rounding flag come as a trailer after a key frame's last
  macroblock, and Windows reads them only when 17 bits or more are left there (`trailer.py`: never from 16 or fewer).
  With the flag set, the P frames up to the next key frame alternate their rounding, 0 first; without the trailer,
  rounding is always 0. Found on real files (`tools/mp42probe/real_files.py`): encoders write it, the hand-built
  frames never had it.
- An escape's third form with a level of 0: Windows decodes such a frame, but not as a coefficient of 0 (v1 and v2 do
  that); what it makes of it wasn't worked out, and ours still takes it as damage. Encoders don't write it.

`c_check.py` (with the trailer now and then) and `tests/mp43_check.py` (clips in AVI and Matroska through
`gvg --compare`, with `--mf` Windows' own AVI playback) check the decoder against all of it; so does
`tools/mp42probe/real_files.py` on real files.

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
