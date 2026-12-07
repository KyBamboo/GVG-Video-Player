# 🎞️ wmv8probe: how WMV 7 and WMV 8 were worked out

- 🎯 **For:** `src/wmv8.c` and `src/wmv8x8.c` (WMV1 and WMV2, X8 key frames included) and their tables
- ⚖️ **Checked against:** Windows' WMV 7 and 8 encoders and decoder, on hand-built frames and the encoder's own streams
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\wmv8test.dll`)
- ▶️ **Try:** `py -3.11 c_check.py`, from this folder

How WMV 7 (WMV1) and WMV 8 (WMV2) are being worked out, for a decoder of our own. As with WMV 9
(`tools/wmvprobe`) and MPEG-4 Part 2 (`tools/mp4vprobe`): no specification exists, so the format's outline starts as
hypotheses from what is generally known about it, each put to Windows' decoder on hand-built frames and kept,
changed or dropped on what comes back; every code table is measured by walking Windows' decoder until its code tree
closes. Microsoft's DLLs are not disassembled, and no other decoder's source or tables are used (FFmpeg's are LGPL).

Everything talks to Windows through `build\wmvoracle.dll` (`tools/wmvprobe/wmvoracle.c`, via its `wmvlib.py`):
Windows' WMV 7 and 8 encoders make test streams from raw frames, and its decoder (one MFT for WMV1, WMV2 and WMV3)
turns frames we hand it into pictures. A frame it can't read comes back as zeros. Odd widths and heights get no
pictures back at all (even sizes that aren't multiples of 16 work). The scripts need numpy; run them from this
folder.

## The library

- `w8lib.py`: the oracle, bit strings, a bit reader, flat and moving test pictures.
- `w7lab.py`: hand-built WMV 7 key frames (header from named fields, macroblock bits with pattern codes through
  the prediction rule: `mb_bits`).
- `w7model.py`: the measured tables with runs, DC scale and predictor, dequantisation, random blocks (escapes
  included).
- `w7frame.py`: random key frames and the model's picture of them, to the sample; `check(...)` puts them to
  Windows (`everything=True`: every option at random), `check(..., only=T)` shows frame T's differing blocks.
- `w7p.py`: a textured reference key frame and hand-built P frames on it, vectors read back from pictures.
- `w7pframe.py`: random sequences (a key frame, then P frames) and the model's pictures; `check(...)` as for key
  frames (`everything=True`, `only=T`), `p_debug.py SEED T` for one sequence's differing blocks.
- `idct_fit.py`: candidate inverse transforms (the MPEG-2 reference one, as Windows has it, 32-bit wrapping
  included) against blocks from `idct_data.py` (writes `data/idct_blocks.npz`, ~10 MB, not kept).

## What is known (WMV 7 key frames)

- Header (`header_survey.py`): type (2 bits, 0 a key frame), quantiser (5), slice code (5; the encoder writes 26,
  and 23 works for one slice), frame rate (5; 14 for 15 fps), bit rate in kbit/s (11), rounding flag (1); above 50
  kbit/s a flag for coefficient table selectors per macroblock; when that's absent or 0 the chroma then luma table
  selectors (0, 10, 11); the DC table selector (1).
- Macroblock (`flat_frames.py`, `first_frames.py`, `ac_bootstrap.py`, `ac_first.py`): pattern code (which blocks
  have AC), AC prediction (1 bit), then each block's DC difference code (a sign bit after a nonzero one) and its AC
  codes if the pattern says so. A flat macroblock under DC table 0 is `1 0 1111 0000`. DC prediction carries a
  block's value on to the blocks after it. At quantiser 2 a DC step is one output level.
- DC codes (`dc_codes.py`, `data/dc_codes.json`): four tables (luma and chroma of DC tables 0 and 1), each 119
  codes for 0-118 and an escape (8 bits of magnitude, then the sign), each tree complete.
- Intra AC codes (`ac_codes.py`, `data/ac_codes.json`): luma tables 0, 1, 2 (132, 185, 102 codes and an escape)
  and chroma tables 0, 1, 2 (148, 168, 102 and an escape). The escape's mode 1 raises a code's level, mode 2 moves
  it on (mode 3, fixed-length fields, not yet measured). Table 2 (luma and chroma alike) leaves the branch 000000000
  unused (1/512 of the code space): Windows reads each 0 there as a level-1 coefficient (`ac_open*.py`). The intra
  luma scan starts (0,0), (1,0), (0,1), (0,2).
- Key-frame pattern codes (`mb_i_codes.py`, `data/mb_i_codes_actual.json`): 64 codes, complete, as the patterns
  they give in a frame of one macroblock (16x16: a coded luma block 1, 2 or 3 changes how the next macroblocks'
  codes read). `chroma_bootstrap.py` and `block_bootstrap.py` take single codes from the encoder's frames.
- Pattern prediction (`block_pred.py`, `data/mb_i_codes.json` the codes' own bits): a luma block's bit is its coded
  flag XOR a prediction from its left (a), top-left (b) and top (c) neighbours (0 outside): c if b != c, else a.
  Chroma bits aren't predicted.
- DC (`dc_scale.py`): scale 8 for quantisers 1-3, else (q >> 1) + 6, luma and chroma alike; the predictor outside
  the picture is (1024 + scale / 2) / scale; prediction from the top (c) if |a - b| < |b - c|, else from the left
  (a); a DC-only block is ((DC level) scale + 4) >> 3, clamped.
- Scans (`scan_orders.py`, `data/scans.json`): one for luma and chroma without AC prediction (starting (0,0),
  (1,0), (0,1), (0,2)); with it, a column-first one when predicting from the left (also for a block whose
  neighbours are all outside) and a row-first one from the top.
- AC prediction (the macroblock's bit): the neighbour's first column (from the left) or first row (from the top)
  of final levels is added to the block's levels, coded or not; the neighbour must have been decoded (else none).
- Dequantisation: AC 2 q |level| + ((q - 1) | 1), with the sign; no saturation (2511 and 3751 come through as
  they are).
- Inverse transform (`idct_fit.py`): the MPEG-2 reference decoder's fast one (W1-W7 2841 ... 565, rows then
  columns, its rounding), in C ints that wrap at 32 bits: blocks of extreme coefficients (a row result near 30000,
  181 times a column sum past 2^31) come out of Windows as that wrapping makes them.
- The escape (`esc3_check.py`, `esc3_lengths.py`): form 1 (escape 1, code) adds the table's largest level for the
  code's last and run; form 2 (escape 01, code) adds the table's largest run for its last and level, plus 1; form 3
  (escape 00): last, then on the frame's first such escape the level length (q < 8: 3 bits, 0 meaning 8 + 1 more
  bit; q >= 8: 2 plus the 0s before a 1, at most 8) and the run length (2 bits + 3), then run, sign, level. Later
  form-3 escapes in the frame keep those lengths.
- Slices: codes below 23 make Windows refuse the frame; 23-31 change nothing in a key frame (no prediction is
  reset at a slice's start).
- Table selectors per macroblock (header bit rate over 50 and the flag 1): 0 / 10 / 11 after the AC prediction bit,
  in a macroblock with any AC, for its luma and chroma.

`w7frame.check(300, seed, mbw=5, mbh=4, everything=True)` (every option at random, quantisers 1-31): 900 of 900
frames exact over three seeds.

## What is known (WMV 7 predicted frames)

A P frame Windows can't read is missing from the output (a key frame comes back as zeros). `w7p.py` builds a
textured key frame (checked against Windows) and P frames on it; `w7pframe.py` is the model, as `w7frame.py` is for
key frames.

- Header (`p_survey.py`, `p_first.py`): type 01, quantiser (5), skip codes in use (1); above 50 kbit/s (the key
  frame's bit rate) the per-macroblock selector flag; when that's absent or 0 the coefficient table selector (0,
  10, 11; one for luma, chroma and inter blocks); the DC table selector (1); the vector table selector (1).
- Skip (`p_repeat.py`, `p_one_mb.py`): with the header's flag 1 each macroblock starts with a bit, 1 for skipped (the
  reference's pixels, vector 0), 0 for coded; with it 0 there is no bit and every macroblock is coded.
- Macroblock codes (`mb_p_codes.py`, `data/mb_p_codes.json`): 128 codes, complete, for intra or inter and the six
  blocks' coded flags (not predicted, unlike key frames): inter with nothing coded is `01`, intra `1000000`.
- Vectors (`mv_codes.py`, `data/mv_codes.json`): two tables of 1099 codes and an escape (table 0 `00000000`,
  table 1 `1011`; then 6 bits each of x + 32 and y + 32), differences -32..31 in half pixels. Prediction
  (`mv_pred.py`): the median of left, top and top-right (0 outside the picture, the top-right 0 past the right
  edge); in the top row, and in the first row of each slice (the key frame's slice code - 22 slices, rows // that
  each, at least 1: `w7pframe.check(..., slices=True)`), the left one alone. The sum wraps into -64..63.
- Motion compensation (`mc_check.py`): bilinear at half pixels, (a + b + 1 - r) >> 1 and (a + b + c + d + 2 - r) >> 2,
  the reference's edges extended as far as a vector reaches. r (`rnd_keys.py`): after a key frame whose rounding
  flag is 1, 0 in the first P frame, then alternating; after one whose flag is 0 it stays as the last P frame left
  it (0 at the start of a stream). Chroma vectors are (v >> 1) | (v & 1) each way (H.263's rule).
- Inter blocks (`p_inter_mb.py`, `inter_scan.py`): coefficient codes from the chroma intra table of the selector,
  in luma and chroma alike, read in the inter scan (`data/scans.json` "inter") from the DC's place on; every
  coefficient dequantised 2 q |level| + ((q - 1) | 1); the transform's output added to the prediction, clamped.
- Inter macroblock: [skip bit], code, [selector], vector difference, blocks.
- Intra macroblocks (`p_intra_mb.py`, `p_intra_try.py`): as in key frames (pattern from the macroblock code, AC
  prediction bit, the DC table from the header), with DC and AC prediction only from this frame's intra blocks;
  every other neighbour counts as outside (the default DC, no AC).
- Inter-intra prediction (`aic_dir.py`, `aic_check.py`, `aic_fit.py`, `aic_fit_planes.py`, `p_debug.py`), when the
  key frame's bit rate is 128 kbit/s or less (`aic_when.py`; 129 and up: off) and the frame's width times height (as
  given, not rounded up to macroblocks: 320x238 is on, at 300 macroblocks) is below 320 x 240 (`aic_size.py`), in
  intra macroblocks of P frames: after the AC prediction bit a direction code
  `0`, `10`, `110`, `111` for (luma, chroma) = (left, left), (top, left), (left, top), (top, top). Block 0 and the
  chroma blocks take their DC predictor from the neighbouring block that way: an intra block's DC level, any other
  block's decoded pixels as ((sum + 4) >> 3) // scale, the default outside the picture. Block 1 then predicts from
  block 0 (left), block 2 from block 0 (top), block 3 by the gradients. The direction also picks the AC prediction
  scan and neighbour (AC only from an intra neighbour).
- Table selectors per macroblock (the header flag 1): 0 / 10 / 11 when any block is coded; in an inter macroblock
  right after its code, in an intra one after the AC prediction bit and the inter-intra code.
- Escapes: all three forms as in key frames; form 3's lengths are stated once per frame, by its first such escape,
  intra or inter.

`w7pframe.check(60, seed, everything=True)` (random bit rates either side of 128, rounding flag, 1-4 P frames each
predicting from the last, skip use, both DC and vector tables, escapes, selectors, vectors past the edges): 60 of
60 sequences exact at 64x48 (seed 21) and 60 of 60 at 96x80 (seed 22).

`w7pframe.check(40, 31, everything=True, slices=True)` and `(30, 32, mbw=3, mbh=6, ...)`: 70 of 70 (3 of 30 when
slices are ignored).

## What is known (WMV 8)

WMV 8 is WMV 7 with a different header and settings, new macroblock code tables, and five optional tools. The lab:
`w8lab.py` (settings, key-frame header), `w8p.py` (a WMV 8 reference and hand-built P frames), `w8model.py` (the
loop filter, the sub-pixel filter, the 8x4 and 4x8 transforms), `w8frame.py` and `w8pframe.py` (random key and P
frames against Windows, as for WMV 7).

- Settings, the stream's 4 bytes (`w8_survey.py`): frame rate (5), bit rate in kbit/s (11), six switches in the
  order sub-pixel motion, loop filter, transform sizes, X8 key frames, predictor choice, per-macroblock table
  selectors; a slice count (3; 0 makes Windows refuse the stream); 7 bits, 0. The encoder sets the loop filter
  only below 352x288 and X8 below 640x480.
- Key frame (`w8frame.py`): 0, 7 bits Windows ignores, quantiser (5), [X8 flag if switch 4; 1: an X8 frame,
  not yet worked out], [per-macroblock selector flag if switch 6], [chroma and luma selectors 0 / 10 / 11 when that
  is absent or 0], DC table (1). The macroblocks are exactly WMV 7's (`w8frame.check(200, 6, mbw=5, mbh=4,
  everything=True, sw=dict(loop=0))`: 200 of 200). Slices change nothing in key frames (`w8_slices.py`).
- Loop filter (switch 2; `lf_probe.py`, `lf_sweep.py`): after a picture is decoded, every 8x8 block edge in all
  three planes, horizontal edges first, then vertical, by MPEG-4 Part 2's deblocking filter (Annex F) in its
  default mode only: with v1..v8 the pixels across the edge, a0 = (2 v3 - 5 v4 + 5 v5 - 2 v6 + 4) >> 3, a1 and
  a2 likewise inside each block; if |a0| < q, d = 5 (sign(a0) min(|a0|, |a1|, |a2|) - a0) / 8 (truncated) clipped
  between 0 and (v4 - v5) / 2, v4 -= d, v5 += d. In P frames too, over the whole picture (skipped macroblocks
  included), at the P frame's quantiser; the filtered picture is the next frame's reference. Key frames with it:
  200 of 200 (`w8frame.check(200, 8, mbw=5, mbh=4, everything=True, sw=dict(loop=1))`).
- P frame (`p8_survey.py`, `p8_header*.py`): 1, quantiser (5), a skip mode (2) and its map, then the macroblock
  table selector (0 / 10 / 11), [sub-pixel bit if switch 1], [transform-size field if switch 3], [per-macroblock
  selector flag if switch 6], [coefficient table selector when that is absent or 0], DC table, vector table.
- Skip modes: 00 none skipped, no map; 01 a bit per macroblock (1 skipped); 10 by rows and 11 by columns (a bit per
  row or column, 1 all skipped, else 0 and a bit per macroblock).
- Macroblock codes (`mb8_p_codes.py`, `data/mb8_p_codes_A|B|C.json`): three complete tables of 128 (inter with
  nothing coded `001`, `0`, `00`). The selector's 0, 10, 11 pick A, B, C at quantisers 1-10, C, A, B at 11-20 and
  B, C, A at 21-31.
- Inter macroblock: code, [predictor bit], [selector], [transform-size field], vector difference (WMV 7's
  tables), [sub-pixel bit], blocks. Everything else as WMV 7: vector prediction (slice tops included), rounding
  (restarting at 0 after every key frame), inter and intra blocks, selectors, escapes. No inter-intra prediction.
- Predictor choice (switch 5; `w8pframe.PModel8.predict_mv`): in a frame not using the sub-pixel filter, outside
  the first column and a slice's first row, where the left and top vectors differ by 8 or more half pixels in x or
  y, a bit takes the left (0) or top (1) vector as the prediction instead of the median (7 and 9 fail).
- Sub-pixel motion (switch 1, the P header's bit 1; `mspel_probe.py`, `mspel_fit*.py`): luma only (chroma stays
  bilinear), rounding alternation not applied. With H(a, b, c, d) = (-a + 9b + 9c - d + 8) >> 4 clamped: half in
  x, H along the row; half in y, H down the column; both, H down the column of row H values. A vector with a half
  in it has a bit after it; 1 moves a quarter pixel right: the average (+1, >> 1) with the value half a pixel
  further right (the next pixel, the both-halves value, the next column's vertical value). Whole-pixel vectors
  have no bit.
- Transform sizes (switch 3; `abt_probe.py`, `abt_scan.py`, `abt_data.py`, `abt_fit*.py`): the P header's field is
  1 and a type 0 / 10 / 11 for the frame (8x8, 8x4, 4x8), or 0: then each inter macroblock with coded blocks has 0
  and a type for the macroblock, or 1 and a type at the start of each coded block. A coded 8x4 or 4x8 block (luma
  and chroma; intra blocks stay 8x8) has a half code (11 the first half only, 0 the second only, 10 both; top or
  left first), then each coded half's coefficients as inter blocks have them, in 32-place scans
  (`data/scans.json` "abt84", "abt48"). Transforms: 8x4, MPEG-2's reference row pass on each row, then down each
  column x0..x3 -> (W4 (x0 +- x2) +- (W2 x1 + W6 x3) or (W6 x1 - W2 x3) + 2^16) >> 17 with W4 2896, W2 3784, W6
  1568; 4x8, that 4-point pass along each row with (+ 128) >> 8, then MPEG-2's column pass (1440 of 1440 halves).
- Slices (the settings' count; rows // count each, at least 1): in P frames the vector prediction of a slice's
  first row is the left vector alone, and the predictor choice is off there.

`w8pframe.check(60, 28, everything=True)` (every switch at random per sequence apart from X8 frames, slice counts
1-7, 1-5 frames with key frames among them, skip modes, tables, sub-pixel use, transform types per frame,
macroblock or block, escapes, vectors past the edges): 60 of 60 at 64x48, 40 of 40 at 48x96 (seed 29), and 60 of 60
with the settings' bit rate at random from 20 to 2047 (seed 33: no inter-intra prediction at any rate).

## GVG's decoder

`src/wmv8.c` is the C decoder built from all of the above; `w8tables.py` writes its tables (`src/wmv8_tables.h`)
from `data/*.json`, checking each is prefix-free and complete. `build.bat` makes `build\wmv8test.dll` from it, and
`c_check.py` runs every decode the model checks make through both it and Windows: 720 of 720 random sequences the
same, 1303 of 1303 pictures (WMV 7 key frames 300, P 100 sequences; WMV 8 key frames 200, P 120, every option at
random). `c_check.py encoder` does Windows' encoder's own streams: WMV 7 and 8 at 176x144, 320x240, 352x288,
640x480 and 200x120, 40, 300 and 2000 kbit/s, 24 frames each: all 30 the same in every picture, the WMV 8 ones
with X8 key frames (40 kbit/s below 640x480) included.

X8 key frames are `src/wmv8x8.c`, which follows `x8model.py` step by step; `x8tables_c.py` writes its tables
(`src/wmv8x8_tables.h`: the sixteen DC tables as classes, each expanded back and compared with its codes; the 32 AC
tables, six orientation tables, three scans, the quantisation matrix and the smooth prediction's weights), checking
each code table prefix-free and complete. `c_check.py x8 [N]`: x8model's random frames through ours and Windows'
(sixteen settings, quantisers 1-31, loop filter off and on, the quantisation matrix half the time, zero-residual
blocks, DC levels to 150): 240 of 240 the same at N = 15. `c_check.py encoder_x8`: Windows' encoder's WMV 8 streams at 12-110
kbit/s, 128x96 to 480x272, 12 pictures each: 96 of 96 the same in every picture, 60 of them with an X8 key frame
(quantisers 7, 8, 9, 13, 15, 16, 22, 30). The player no longer leaves streams that allow X8 to Media Foundation:
`gvg --compare` on `mktestvid --wmv8 --size 176x144 --fps 5` (its first key frame X8 at q 9, then P frames and two
ordinary key frames) against Media Foundation: 30 of 30 frames identical.

## How X8 was worked out

X8 key frames are done (see GVG's decoder above). This is how they were measured, kept as a record: the first look,
the second pass, and the first pass it corrected.

X8 key frames (the key frame's flag 1). First look (`x8_survey.py`): Windows' encoder makes them at quantisers 7 and
up (7, 9, 13 seen) when the settings allow them; at 4-5 it makes ordinary key frames. A hand-built X8 frame of all
1s after the flag decodes as a flat picture (128; chroma 129 at q 20), all 0s is refused: a base to change one place
at a time, as the other tables were walked. Flipping one bit of it at a time (64x48, q 8 and 20): bit 0 changes
nothing; bits 1-7 change the whole luma plane (the first block's table choices and DC, carried on by prediction);
then one bit per 8x8 luma block, and from the second block row on a period of four, luma, luma, U, V: blocks in
raster order of 8x8 luma blocks, the chroma pair after each 2x2 group's last one; bits 17-19, before the first
chroma pair, change both chroma planes (a chroma table choice).

X8, second pass (`x8w.py`; 2026-11-27). The first pass below misread two things: a run of 0s can shift a
boundary without showing (so its AC-follows DC codes and "escape tail" were wrong), and a block's first bits can
change nothing visible (an orientation choice whose predictions agree), which made the old boundary test fail. Now:
- `x8w.ends_at`: a block's bits end before P when flipping bit P - 1 changes that block and no flip of the next 8
  bits changes it or an earlier one. `x8w.sparse`: a block's residual read back as exact coefficients through the
  MPEG-2 reference transform, with AC magnitudes 2 q L + ((q - 1) | 1). Probes use 16x16 frames where they can (fewer
  later blocks to go wrong on the 1s that follow).
- Ground truth: Windows' encoder's X8 frame (176x144, 20 kbit/s, q 9), its block 0 read bit by bit in a lab frame
  (each sign bit flips one coefficient): bit 0; DC table (3 bits); DC code (class code, extra bits, sign); AC table
  (3 bits); then every AC code followed by its sign bit.
- DC: both halves (final, AC follows) signed; DC coefficient q L. A DC-only block of level L at q 6-12 is
  128 + ((q L + 4) >> 3), except levels -1 and +1 at some q (another path, not yet measured); q 1-5 differ (about
  2 q L, not exact); q 13 up use another set of tables. `data/x8_dc_q6.json` (walks at q 6 with the AC tail 110 +
  10110): tables 0, 2, 4, 5, 6, 7 close; 1 and 3 not yet.
- AC table: three bits after the first AC-follows DC code. Block 0 changes table (three bits again) before its 16th
  code. `data/x8_ac_q9.json`: block 0's eight tables (q 6-12; walked at q 9, the deep corners at 6), each code a
  (last, run, level) with its sign bit after it; per table two escapes (code, level 4 or 7 bits as value + 1, run 6,
  last 1, sign 1; e.g. table 6 `111101111` and `11011101001111`), a 'more' code of run 61, and two codes no stream
  can use (run 62: no place for a next code). Walker: `walk_ac2` (a code is accepted when its sign bit negates its
  coefficient and two different last codes after it agree).
- Block 0's scan (`data/x8_scan0.json`, 460 checks against chained codes): (1,0) (0,1) (0,2) (1,1) (2,0) (3,0)
  (2,1) (1,2) (0,3) (0,4) (1,3) (2,2) (3,1) (4,0) (5,0) (6,0) (7,0) (5,1) ... as (vertical, horizontal) frequency.
- Block 1 (top row): after a block with AC coefficients it reuses that block's DC table; after a flat block it
  reads three bits for its own. Next to a block of strong texture it first reads an orientation code: two bits
  choosing one of four tables (q < 13), 12 codes each: 00: 0 100 101 1100 1101 11101 111000 111001 111100 111101
  111110 111111; 01: 01 10 110 0010 0011 1110 00000 00001 00010 00011 11110 11111; 10: 00 01 100 101 110 11101
  111000 111001 111100 111101 111110 111111; 11: 01 10 000 0010 0011 1101 11000 11001 11100 11101 11110 11111.
  Their predictions are still to be matched up and fitted.
- Encoder frame at q 13 (200x120, 20 kbit/s): block 0 = bit 0, DC table, DC code bits 4-13 + 5 extras + sign,
  AC table bits 20-22: the start for the q 13 tables. Its DC table 3 walked with that AC as the tail gives a small
  AC-follows code (001 + sign = +-1), so `x8_ac_tables.py hq_b0 13 10110010` walks block 0's tables from q 13.
- Every one of block 0's eight tables (q < 13) has exactly 339 codes, 2 escapes and 2 unusable codes.
- Orientation codes (table 00) and AC mode (`x8_orient_acmode.py`): after codes 0-4 (0, 100, 101, 1100, 1101)
  block 1 reads its AC with block 0's tables (no new table bits) when block 0 had 2 or more coefficients, and needs
  three table bits (another mode's first use, from the same tables) when block 0 had 1; after codes 5-11 it uses
  another set of eight tables (`x8_ac_tables_ctx.py lq_m0 ...`, walked in block 1 after code 5: 339 codes each too).
- Frame bit 0 turns on a quantisation matrix: with it 1, block 1's coefficients after orientation code 5 no longer
  come out as 2 q L + ((q - 1) | 1) (block 0's never change). Probes now set it to 0.
- Scans (`x8_scans.py`, block 5 of a 32x16 frame, every neighbour after orientation code 0, `data/x8_scans.json`):
  three in all, chosen through the orientation: block 0's; one down the first column first (10 20 01 30 40 50 11
  02 ...); one along the first row first (01 10 02 03 11 20 30 21 ...). In block 5's context codes 0, 5, 6, 7 give
  the first, 1, 4, 8, 11 the second, 2, 3, 9, 10 the third; in block 1's code 5 gives the second (so a code is
  relative to a predicted orientation).
- Spatial prediction (`x8_pred5.py` collects, `x8_pred5_fit.py` fits, `x8_pred5_exact.py` and
  `x8_pred_smooth.py` test): block 5 of a 32x16 frame, neighbours textured at random and all after orientation code
  0, each of the 12 codes with DC level 0 (no residual), 500 contexts, all 12 exact. With L the left column (L6 the
  one before it), T the row above (16 pixels: the top-right block's bottom row continues it), T6 the row above that,
  C the corner, and "the corner edge" e(d) = C for d = 0, T[d - 1] for d > 0, L[-d - 1] for d < 0:
  code 0: smooth: along each edge a sum of the 8 pixels (for the top, also T[8], T[9] for columns 5-7 and T[10],
  T[11] for column 7), each pixel << 4 then >> (d >> 1) for distance d, the odd distances' sum added as
  (s 181 + 128) >> 8; then (top sum of column x * A + left sum of row y * B + 2^15) >> 16 with a pair (A, B) per pixel
  (`data/x8_smooth_weights.json`; 640, 640 at (0, 0)); code 1: (L[y] + L6[y] + 1) >> 1; code 2: (T[x] + T6[x] + 1)
  >> 1; code 3: ((8 - x) L[y] + x T[x] + 4) >> 3; code 4: ((8 - y) T[x] + y L[y] + 4) >> 3; code 5: e(x - y); code
  6: T[min(x + y + 1, 15)]; code 7: L[min(x + y + 1, 7)]; code 8: T[min(x + 2y + 2, 15)]; code 9:
  T[min(x + ((y + 1) >> 1), 15)]; code 10: T[x - ((y + 1) >> 1)] if that is >= 0, else C if it is -1 and
  y - 2x - 2 < 0, else L[y - 2x - 2]; code 11: x >= 2y + 1: (e(x - 2y - 1) + e(x - 2y) + 1) >> 1, else
  e(-(y - 1 - (x >> 1)) - 1). In another context the same code can mean another of these (the scans show it).
  Checked again on 1000 new contexts (seed 7): all exact, the weight pairs unchanged. (`x8_pred5.py 1000 7` writes
  `data/x8_pred5.npz`, about 10 MB, not kept; the fits read it.)
- What a code means (`x8_orient_map.py`: block 5's 12 predictions matched to the 12 above while blocks 1-4 take
  codes 0-4 at random; `data/x8_orient_map.json`): one of three rows, code -> prediction number:
  M0 = 0 1 2 3 4 5 6 7 8 9 10 11; M1 = 1 0 2 3 4 11 8 6 5 7 9 10 (code 0 the horizontal 1); M2 = 2 0 1 4 3 10 9 6 5
  7 8 11 (code 0 the vertical 2). Block 5 uses M1 when its left neighbour's prediction was 1 (horizontal), else M2
  when its top neighbour's was 2 (vertical), else M0 (seen with the top-left block always 0). The top row reads
  M1 (block 1: code 2 is the vertical 2), the left column M2 (block 4: code 2 is the horizontal 1). Predictions 3
  and 4 count as neither. With the top-left neighbour too (`x8_orient_map2.py`, block 8, the first chroma pair DC
  only, found by trying): with a = top, b = left, c = top-left, each 1 for prediction 1, 2 for 2, else 0: row 1 if
  b = 1; else row 2 if a = 2; else, if a = 1 and b = 2, row 0, 2, 1 for c = 0, 1, 2; else row 0 (q 9). Still to
  measure: q 13 up, other frame places.
- The AC alphabet: all 16 tables walked below q 13 (block 0's eight and the other mode's eight) cover the same
  339 (last, run, level) symbols, only their codes differ; plus two escapes and two unusable codes each. A walk that
  finds another count (the q 13 ones so far: 355, 332, clipping at large levels) is wrong somewhere.
- Quantisation matrix (`x8_qmatrix.py`, block 1 after code 5, scan B, `data/x8_qmatrix_q9.json`): with bit 0 = 1
  a coefficient's magnitude grows with its place, 1.0 at (1,0) (2,0) (0,1) (3,0) (4,0), about 1.18 at (0,4), 2.0 at
  (7,7); not one factor for every level at a place (at (0,4), levels 1-16: 29 53 69 93 117 133 157 181 204 221 245
  268 285 309 333 349), and one coefficient alone can be read +-1 (the transform's rounding), so the rule isn't
  fitted yet: read it with a second, known coefficient beside it.
- The quantisation matrix exactly (`x8_qmatrix2.py`: each place and level read alone and beside a known coefficient,
  the magnitudes both allow; `data/x8_qmatrix_T.json`): a coefficient's signed value v = +-(2 q L + ((q - 1) | 1))
  becomes (v T) >> 8 (the shift on the signed value), T by scan place 1-63: 256 256 256 256 256 259 262 265 269 272
  275 278 282 285 288 292 295 299 303 306 310 314 317 321 325 329 333 337 341 345 349 353 358 362 366 371 375 379
  384 389 393 398 403 408 413 417 422 428 433 438 443 448 454 (or 455) 459 465 470 476 482 488 493 499 505 511.
  With frame bit 0 on it applies to luma blocks whose orientation symbol is 3 or more and to every chroma block
  (block 0 and symbols 0-2 never): `x8_fuzz` 60 of 60 random frames exact with bit 0 on (64x48 q 9 and 12).
- Below q 6, AC data that decodes at 6-12 is refused (not yet understood).
- Third pass (same day, "Do 1" again). The q 13 tables: `x8w.clip_identify` reads a coefficient from a block that
  clips (clip(prediction + transform) tried exactly, the DC +-2 as the read DC can be off by one), used by
  `walk_ac2` when `sparse` fails; and a walker bug fixed (a terminator that ends the other one, table 7's 100 and
  1100, took the wrong tail). Block 0's eight tables from q 13 (`data/x8_ac_hq_b0.json`) and the other mode's
  (`data/x8_ac_hq_m0.json`, block 1 after orientation table 0's code 5 at q 13, the scan from the q 6-12 walk):
  each exactly the 339-symbol alphabet, except the other mode's table 4 from q 13: twice 374 codes with 40 holes
  under 0010010111101000..., missing only (more, run 61, level 1); 0010010111101000 itself doesn't read as that
  code, so that corner still needs walking (31 of 32 tables done).
- `x8_tables.py` gathers every AC table, scan and orientation table into `data/x8_tables.json`, checking each AC
  table prefix-free, its code space exactly full with the two escapes and two unusable codes, and the 339 symbols.
- DC tables: walking them in block 1 next to a block of 0 or 255 (`x8_dc_tables2.py`, to see large levels)
  misreads: there block 1 seems to read an orientation code first (the missing top row is filled with something
  other than the left pixels), so its bits shift. In block 0 at mid-grey with the boundary test looking 32 bits
  ahead (`x8_dc_walk3.py 6 ...`: past saturated luma blocks to the chroma ones, whose flips always show), all
  eight trees below q 13 close (`data/x8_dc_w3_q6.json`). Their levels are not assigned yet: ordering classes by
  sampled values puts saturated ones anywhere, so the halves don't tile 1-256; next, every code's level read
  exactly (the AC half's DC coefficient through clip_identify, the final half's value), then the q 13 set.
- Orientation tables (`x8_orient_tables.py`, `data/x8_orient_lq.json`, `_hq.json`): code -> symbol per table, found
  by block 5 reading row M0 when its neighbours take each table's symbol 1. Below q 13 (codes as listed above):
  table 00 symbols 0-11 in order; 01: 3 4 7 6 8 9 0 1 2 5 10 11; 10: 0 1 2 3 4 7 6 5 8 9 10 11; 11: 3 4 0 1 2 7 6 5
  8 9 10 11. From q 13 one bit chooses: 0 = 00 01 100 101 110 11101 111000 111001 111100 111101 111110 111111,
  1 = 0 10 110 11100 11101 111101 1111000 1111001 1111100 1111101 1111110 1111111, both symbols 0-11 in order.
- Coefficient counts (`x8_estrun.py`, `x8_estrun2.py`: each block's AC as level-1 escapes of table 6 before its
  table switch and table 3's after, the switch place found by trying and confirmed by the coefficients read back -
  ending in the right place alone let several parses through): a block passes on the number of AC codes it read
  (all of them, a switch or not; 0 for DC only). Its estimate: block 0 16; the top row its left neighbour's; the
  left column its top neighbour's; inside, the least of left and top, and of the top-left too when the block's
  column and row (in 8x8 blocks) have a 1 bit in common (`x8_estrun3.py`: block 5 at (1, 1) and block 9 at (3, 1)
  take it, block 8 at (2, 1) does not; 40 + 28 random frames exact). It switches table (mode 3) before code number "estimate", or from the start if the estimate is 0 or 1;
  DC table mode 0 when the estimate is 0.
- Edge blocks (`x8_pred_edge.py`, `x8_pred_edge2.py`, `x8_pred_edge3.py`; the 12 formulas through the code's row):
  in the top row the missing row above (all 16 pixels, the row above that and the corner) is the mean of the left
  column, (sum + 4) >> 3; in the left column the missing column (both, and the corner) is the mean of the first
  8 pixels above, (sum + 4) >> 3; at the right edge from row 1 the missing top-right is the last pixel above
  repeated. Every code exact (40, 30 and 20 contexts).
- Chroma (`x8_chroma_dc.py`): a chroma block reads its own three DC table bits at its first use (the first U), V
  then reuses them; a DC-only chroma level L is 128 + ((m L + 4) >> 3) with m = q + ((q + 3) >> 3) at q 6-12 (7
  to 13; luma's m is q), levels +-2 to +-12 all exact.
- Chroma AC (`x8_chroma1.py`): the first U with AC reads three table bits and the other mode's tables (q 9: its
  table 0's escape reads right, block 0's table 0's doesn't), block 0's scan, AC magnitudes 2 q L + ((q - 1) | 1).
  Chroma prediction (`x8_chroma2.py`): U1 (top row, left neighbour U0) predicts with formula 1 (horizontal) when
  U0's right column has a range of 10 or more at q 9, else formula 0 (ranges 3, 9): possibly range < chroma's DC
  step (10 at q 9); other places and q not yet tried.
- A DC level beside a directional prediction is not added flat (`x8_accomp.py`, `x8_accomp2.py`, block 1 after
  each code, final DC levels): with predictions 6 and 8 it is (DC q L only); with 1, 3, 7 the block also gets
  first-row terms (0, 1), (0, 3), (0, 5), (0, 7) against the DC's sign (about -0.10, -0.0125, -0.0125 and less of
  the DC coefficient: the DC ramps up away from the left edge); with 2, 4, 9 the same down the first column; with
  0, 5, 10, 11 both, (0, 1) and (1, 0) about -0.057 of it, (1, 1) about +0.016, and smaller ones.
  `x8_accomp_fit.py row|col all` (levels 2-110 and negatives at q 6-12, 773 and 883 blocks, every one exact): each
  term is (c D + 2^15) >> 16 subtracted... added with c negative: row and column alike c = -6269 (or -6268) at
  (0, 1), -708/-709 at (0, 3), -171..-173 at (0, 5), -73 at (0, 7) (`data/x8_accomp_row.json`, `_col.json`: the
  joint fits; the rest is only settled by larger DCs). The smooth type (`x8_accomp_both.py`): pairs (0, 1)/(1, 0)
  about -3812, (1, 1) +1094, (0, 3)/(3, 0) -506, (2, 0)/(0, 2) -489, (0, 5)/(5, 0) -169, (4, 0)/(0, 4) -141,
  (1, 2)/(2, 1) +136, (1, 3)/(3, 1) +133 (least squares, x 2^-16). Exact (`x8_accomp_both.py` with x8fast's batch
  transform, then `x8_accomp_both2.py`; all 872 blocks): -3811 at (0, 1), (1, 0); +1084 at (1, 1); -506 at (0, 3),
  (3, 0); -487 at (0, 2), (2, 0); -173 at (0, 5), (5, 0); 135: - at (0, 4), (4, 0), + at (1, 2), (2, 1), (1, 3),
  (3, 1); 61: - at (0, 6), (6, 0), + at (1, 5), (5, 1); 42: - at (0, 7), (7, 0), + at (1, 4), (4, 1), (4, 4). Not at
  block 0 (its DC is added flat).
- Flat neighbourhoods (range < 3; `x8_flat.py`, `x8_flat2.py`, `x8_flat3.py`): the prediction is a solid P (top
  row: the left column's mean (sum + 4) >> 3, 88 near-flat columns at q 6; block 0: 128); final levels -1, 0, 1
  give ((L + ((P (65536 / m) + 4096) >> 13)) m + 4) >> 3 (m the DC step: all V at q 6-12, 65536 / m rounded or cut
  both fit); larger levels P + the DC with the smooth type's terms. This also gives block 0's odd +-1 values.
- The flat value exactly (`x8_flat4.py`, `x8_flat5.py`: the left column against a textured top-right, 138 of 138):
  P = ((S + 9) 6899) >> 17, S the sum of 19 pixels: the 8 to the left, the corner, the first 10 above (two of the
  top-right block's; missing ones filled as for the predictions). The top-right is in the sum, not in the range.
- Found by the random frames (`x8_fuzz.py`, `x8_chroma_inside.py` and alternatives decoded again): a block's range
  (orientation code, flat) is over the left column and the 8 pixels above, not the corner, chroma alike; chroma's
  scan follows its prediction as luma's does; a chroma block inside the frame predicts with its macroblock's
  top-left luma block's class (1, 2 or else 0) when its range reaches the chroma DC step, else formula 0; a luma
  block inside the frame without a code predicts with formula 0 if its range is below q, else 3 when its row is 1,
  4 when it is 2, 0 when it is 0.
- With all of the above, `x8model.py` is exactly Windows on every random frame tried: 180 of 180 at 64x64 q 7,
  112x48 q 11, 80x64 q 10, 48x48 q 6, 128x96 q 9 (30-40 each), and 40 of 40 at 64x48 q 9 / 48x32 q 12, 30 of 30
  at 96x64 q 8, 20 of 20 at 16x32, 48x16, 80x16 (q 6-12, DC tables 0, 2, 3, every AC and orientation table, frame
  bit 0 off, loop filter off). A single-macroblock frame (16x16) is refused by Windows nearly always (not pursued).
- DC tables below q 13 (`data/x8_dc_lq_full.json`, `x8_dc_check.py`): seven of eight complete, each half one code
  per level -256..256: 0, 2, 3, 6 by `x8_dc_deep.py`; 1, 7 by it once its level assignment filled the gaps in order;
  4 by a direct test of its two unread regions (`x8_dc_fix.py 4 001111:final:7:129 0010000:ac:6:193`: 001111 + 7
  bits is final 129-256, 0010000 doesn't read as final so it is AC-follows 193-256); levels 0 and +-1 by
  elimination. Checked on Windows: 160 of 160 random frames exact with all seven in use and levels up to +-256
  (64x48 q 9 and 7, 48x32 q 12, 80x48 q 6). Table 5 not yet: its region 0011 holds AC-follows 9-256 and final
  3-256 with a saturated corner (a first strict walk of it at q 8 found the classes up to about 128, one of them
  reading inconsistently).
- The model (`x8model.py`, decoder and random-frame generator in one; `x8_fuzz.py` puts its frames to Windows,
  `x8_fuzz_dbg.py` shows the first difference): q 6-12, bit 0 off, loop filter off; cases not measured raise
  Unknown (flat neighbourhoods, levels +-1 alone, the quantisation matrix). With the DC terms in (row and column
  exact, the smooth type's least-squares constants): 32x16 q 9, 60 random frames: none the same yet, 5 compared,
  their first differences small (2-4 in one coefficient) and all in blocks of predictions 0, 5, 10, 11 (the smooth
  type's constants); 55 stopped at flat neighbourhoods (edge range < 3) not yet modelled. At 16x16, Windows refuses
  many generated frames (not yet understood).
- When the orientation code is read (`x8_range.py`, `x8_range2.py`): a top-row block reads one exactly when the
  range (max - min) of the left column it predicts from is at least 2q (q 6-12; q 11: 21 no, 22 yes); without one it
  predicts with formula 0.
- DC final halves' large levels (`x8_dc_levels.py` at q 8 reads every code not saturating; `x8_dc_final.py`
  re-walks at q 1, where nothing saturates but small levels vanish, only the classes q 8 could not read): table
  0's and 3's are one class of 7 extra bits (129-256) each; tables 1 and 2 still give junk there; 4-7 not run.
  `data/x8_dc_lq.json` has every code's level where q 8 reads it: final halves exact up to 128 in tables 0, 3, 4
  (all 257 codes), 32 in 2 and 7, 24 in 6, 2 in 5 (the rest lies in classes q 8 saturates); AC-follows halves up to
  256 in 6 and 7 (all 513), 192 in 0-4 with about ten codes unread, 16 in 5.
- X8's loop filter (the stream's loop switch; `x8_loop1.py` first look, `x8_loop3.py` samples of the top row's
  vertical edges, whose blocks never predict from filtered pixels, `x8lf.py` the edge filter, `x8_loop_dbg.py`): it
  runs inside the decoding loop, right after each block (luma and chroma alike, strength q in both): first the
  edge above the block (rows y - 2 .. y + 1, the block's 8 columns), then the edge to its left (columns x - 2 ..
  x + 1, its 8 rows); later blocks predict from the filtered pixels. Each edge, with v0..v9 the pixels across it
  (v4 | v5), MPEG-4 Annex F's flatness count (|v_i - v_i+1| <= 2 over the nine pairs) chooses: 6 or more and
  max - min of v1..v8 below 2q: a flat mode, v3..v6 each (3 v + the straight line from v2 to v7 at its place
  times 5 + 4) >> 3, i.e. v3' = (4 v2 + 3 v3 + v7 + 4) >> 3, v4' = (3 v2 + 3 v4 + 2 v7 + 4) >> 3, v5' = (2 v2 + 3 v5
  + 3 v7 + 4) >> 3, v6' = (v2 + 3 v6 + 4 v7 + 4) >> 3; otherwise WMV 8's own filter (MPEG-4's default mode, v4 and
  v5, |a0| < q). 2520, 2700 and 2700 + 2340 top-row edge rows exact at q 6, 9, 12. An edge is skipped when the
  block (not flat) has no residual at all (DC only, level 0) and its prediction continues across it: 0 or 1 for
  the left edge, 0 or 2 for the edge above. `x8_fuzz.py ... loop alldc zero=0.1 bit0=0.5`: 180 of 180 random
  frames exact (q 6-12, 48x32 to 112x48), and 40 of 40 at 64x48 q 9.
- DC tables, all sixteen, by a strict walk (`x8_dc_hq2.py Q TABLES`, block 0 at mid-grey): a code ends where flipping
  its last bit changes block 0 and nothing in the 32 bits after does; an AC-follows code must end so with two tails
  that are one large escape coefficient each (level 100 at q 13, 50 below, signs opposite), whose ramp keeps part of
  block 0 unsaturated whatever the DC, so its level reads exactly through the transform; a class (prefix, n extra
  bits, sign) must hold at e = 0, 1, every single bit and, when readable, the last. Final levels that saturate (from
  about 78 at q 13) are left as one region per half and placed by elimination (`x8_dc_hq_full.py`). From q 13
  (`data/x8_dc_hq_full.json`): all eight complete, 1026 codes each, every level -256..256 once per half; table 7 is
  the low-q table 4 code for code. Low-q table 5 (`x8_dc_t5.py`; walked at q 8, where a level is one grey step):
  its two large final regions read in block 1 after a final -120 in block 0: 0011110001101 + 6 bits is 129-192,
  001111000111 + 6 bits 193-256 (elimination alone would have taken one 7-bit class, which fits the same space).
  The strict walk reproduces low-q table 4 exactly. `x8_fuzz.py ... alldc`: all eight in use, 20 of 20 at q 9.
- From q 13 (`x8_fuzz.py`, `x8_dbg2.py`: the first differing block decoded again with each prediction forced): the
  DC, AC (block 0's set and the other mode's) and orientation tables are the q 13 sets (one bit chooses the
  orientation table); a block whose left neighbour predicted vertically (2) and top neighbour horizontally (1)
  reads row M1 whatever the top-left (below q 13 M0, M2, M1 by it); everything else as below 13, chroma's DC step
  q + ((q + 3) >> 3) included. The other mode's table 4's missing code (`x8_hqm0_t4.py`, `x8_tables_fix.py`):
  0010010111101 is not last, run 61, level 1 (40 random frames exact using it 170 times); all 32 AC tables now hold
  the 339 symbols.
- The transform, at extremes (q 22 and 31, DC levels to 256): a block with AC coefficients goes through MPEG-2's
  reference transform with the row pass's results kept in 16 bits (wrapping: a large chroma DC with its DC terms
  flips whole columns to the other extreme); a block with the DC alone takes none: pred + (D + 4) >> 3, no wrapping.
  Neither happens in a sane stream (|D| <= 8 * 255).
- The loop filter's flatness test from q 14 (`x8_loop3.py` at q 14-31): the difference limit is (q + 10) >> 3, so 2
  to q 13, 3 from 14, 4 from 22, 5 from 30 (fitted at q 9, 12, 14, 15, 17, 19, 21, 22, 26, 29, 30, 31: no row wrong);
  the thresholds q and 2q stay.
- `x8_fuzz.py ... loop alldc zero=0.1 bit0=0.5 dc_span=150`: 180 of 180 random frames exact at q 14, 17, 22, 26, 31
  and 9 (48x32 to 112x48), and 60 of 60 at q 13; without the loop filter 160 of 160 at q 13, 15, 20, 31, and 60 of 60
  at q 18, 27, 31 with DC levels to 256.
- Quantisers 1-5 (Windows' encoder makes ordinary key frames there, but its decoder takes X8 ones): every level
  carries one bit more, which is why AC data that decodes at 6-12 was refused. A DC code (final or AC-follows) is
  followed, after its sign, by a bit X: the level is sign (2 |L| - X), a level 0 staying 0 whatever X says
  (`x8_lowq_dc.py`, `x8_lowq_dc2.py`: at q 5 level 40 gives 178 then 0, 177 then 1; with 1s after, as earlier
  probes had, it looked like D = 2 q |L| - q). An AC code or escape is followed, before its sign, by a bit R: the level
  is 2 L - 1 + R (`x8_lowq_ac*.py`, `x8_lowq_esc.py`: at q 5 magnitudes 15, 25, 35 ... 115 and 125, exactly
  2 q L' + ((q - 1) | 1)). From there everything is as at q 6-12 with these levels and step q: the flat path for -1..1,
  the DC terms, chroma's step q + ((q + 3) >> 3), the quantisation matrix, the loop filter (its flatness limit
  (q + 10) >> 3 is 1 here: fitted at q 5, consistent at 2). One case exists only at q 1, where 2q = 2 is below the
  flat test's 3 (`x8_q1_range2.py`): a block of edge range 2 is flat (the solid prediction) and also reads an
  orientation code, whose symbol itself (row M0) is the block's prediction number for its DC terms, scan, class
  and AC mode. `x8_fuzz.py ... loop alldc zero=0.1 bit0=0.5 dc_span=150`: 210 of 210 random frames exact at q 1-5;
  `c_check.py x8 15`: ours 90 of 90 there (240 of 240 over q 1-31).
- Not measured: the quantisation matrix's place 53 (454 or 455: no frame told them apart).

X8 so far, first pass (`x8lab.py`, `x8walk.py`, `x8ac.py`, `x8_dc_tables.py`; a code's end is found by flipping
bits: the first block a flip changes; superseded where the second pass says so):
- Bit 0 after the flag: no visible effect on flat frames. Block 0: three bits choosing one of eight DC tables (a
  different eight from quantiser 13 up), then its DC code; block 1 another three bits (its own table choice), and
  the first chroma pair three more; later blocks reuse the tables chosen.
- DC codes (`x8walk.py dc2 8 7`, table 7 below q 13): a class code, extra bits (a number), then a sign bit (0
  positive; none for level 0). Two halves: final (no AC) and AC-follows. Table 7: final 1 = 0, 01 = 1, 0011 = 2,
  00101 = 3, 001001 = 4, 0010001 +1 bit = 5-6, 00100001 +1 = 7-8, 0010000011010 +3 = 9-16, ...11011 +4 = 17-32,
  ...11100 +5 = 33-64, ...11101 +6 = 65-128; AC-follows 0000 = 0, 00010 = 1, 000110 = 2, 0001110 = 3, 0001111 +2 =
  4-7, 001000000 +2 = 8-11, 0010000010 +2 = 12-15, 0010000011000 +4 = 16-31.
- Scale: a final level moves a flat block by about q/8 grey levels from q 6 up, 2q/8 at q 1-5 (with rounding of
  the prediction itself); with AC, about q/2 a level plus ((q - 1) | 1)/8: a DC coefficient 4 q |L| + ((q - 1) | 1)
  through the 8x8 transform, to be fitted exactly.
- AC: after an AC-follows DC code, three bits choose an AC table; in table 0 (q 6-12) fourteen 1s are one escape
  (11, then fixed fields, the last bit the sign) giving one coefficient and ending the block - `NF_TAIL`, used to
  complete AC-follows codes when walking DC tables. Below q 6 that tail is refused.
- AC table 0 (`x8ac.py walk 0`, q 8): magnitudes 23, 39, 55, 71, 87 for levels 1-5, so 2 q |L| + ((q - 1) | 1);
  (the fitted 22-25 for level 1 is the pixels' rounding; bit 0 of the frame changes none of these). The escape's length depends on where it starts (it isn't 14 bits after every code), so
  "code + escape tail" doesn't find every non-last code; that walk's leaves are mostly several codes in a row.
  `x8ac.py walk2 0` terminates with a known last code instead (001010: level +1 at (1, 0)): 232 codes (Kraft 0.30)
  before depth 13, with the escape's subtree (11...) and others still unresolved. Next: the escape's fields first
  (their lengths and meanings, by starting place), the scan for block 0 (a run-0 code repeated, as inter_scan.py did
  for WMV 7), then the table code by code.

## Not tested

Odd frame sizes (the oracle returns no pictures for them; sizes
not a multiple of 16 are, by the 200x120 encoder streams, loop filter included), and table 2's unused branch
(000000000, which Windows reads as level-1 coefficients; ours calls it damage).

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `wmv8test.c` | `build\wmv8test.dll`: GVG's WMV 7 and 8 decoder, to call from Python |
| `idct_check.py`, `idct_split.py`, `x8fast.py` | the inverse transform: random key frames against the model, where the two candidate transforms differ, and Windows' transform on many blocks at once in numpy |
| `clip_map.py`, `coef_limit.py`, `dc_look.py` | how Windows limits samples out of range and very large coefficients; block means of the first rows |
| `x8_ac_walk.py`, `x8_ac_deep.py`, `x8_ac_deep2.py`, `x8_ac_esc.py`, `x8_ac_holes.py` | X8's AC tables: the walk, the deep corners, the escapes and the last holes |
| `x8_dc_walk.py`, `x8_dc_walk_hq.py`, `x8_dc_hq1.py`, `x8_dc_values.py`, `x8_dc2_enc.py` | X8's DC tables, below and from quantiser 13, and each level's value |
| `x8_enc_block.py`, `x8_enc_block13.py` | block 0 of Windows' encoder's X8 frames, read by flipping each bit |
| `x8_orient1.py`, `x8_orient_walk.py`, `x8_pred1.py`, `x8_pred1_fit.py`, `x8_mode0_scan.py`, `x8_scan_check.py` | X8's orientation codes, block 1's prediction and the scans |
| `x8_lowq1.py` | X8 at quantisers 1-5, the first look |
| `x8_loop2.py`, `x8_loop_fit.py` | X8's loop filter: hypotheses in the model, and fits on its samples |

The measurements are in `data/`. `w8tables.py` and `x8tables_c.py` write `src/wmv8_tables.h` and
`src/wmv8x8_tables.h` from them.

| Files | What they hold |
| ----- | -------------- |
| `mb8_p_codes_A.json`, `_B.json`, `_C.json` | WMV 8's three P macroblock code tables |
| `chroma_bootstrap.json`, `clip_map.json`, `dc_scale.json`, `lf_sweep.json`, `abt_blocks.npz` | what the scripts of the same names found (`abt_blocks.npz` is `abt_data.py`'s) |
| `x8_*.json` | the X8 walks and measurements, from the `x8_*.py` scripts of the same names |
| `x8_flat_q6.json` to `x8_flat_q12.json` | flat neighbourhoods at each quantiser (`x8_flat2.py`) |
| `x8_estrun_1.json`, `_2.json`, `x8_estrun3_3.json` | coefficient counts (`x8_estrun.py`, `x8_estrun3.py`) |
| `x8_loop_v_q*.npz` | the loop filter's samples at each quantiser (`x8_loop3.py`), for `x8_loop_fit.py` and `x8lf.py` |

Some of these are earlier passes, kept as a record (`x8_ac_hq_b0_old.json`, for one).

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
