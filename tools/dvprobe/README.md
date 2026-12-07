# 📼 dvprobe: how the DV decoder was written and checked

- 🎯 **For:** `src/dv.c`: DV, DVCPRO, DVCPRO50, DVCPRO HD and DV's sound
- ⚖️ **Checked against:** SMPTE 314M and 370M, Windows' DV decoder, a model encoder and real files
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\dvtest.dll`)
- ▶️ **Try:** `py -3.11 c_check.py`, from this folder

How `src/dv.c`, GVG's DV decoder (25 Mb/s consumer DV and DVCPRO, 50 Mb/s DVCPRO50, 100 Mb/s DVCPRO HD, and DV's
sound), was written and checked. Its sources are SMPTE 314M-2005 and SMPTE 370M-2006 (`build/specs/dv`, from
SMPTE's site), read against Windows' own decoder ("DV Decoder MFT", fourcc dvsd) on frames built here by hand. Where the standard leaves something to the decoder (the transform's arithmetic) or
points to IEC 61834 (consumer DV's 625/50 4:2:0 layout, which isn't free), what Windows does was measured and
written down. No other decoder's source or tables were used. Run the scripts from this folder.

## Talking to Windows

`build\wmvoracle.dll` (`tools/wmvprobe/wmvoracle.c`) with fourcc dvsd, which reaches Windows' DV decoder. It gives
packed 4:2:2 (YUY2); `wv_yuy2_full(1)` has the oracle hand back every chroma row as it came, so 4:2:2 planes reach
Python whole. Every DIF frame is a key frame, and the decoder takes them one by one.

Windows' media sources are no use for comparing samples: AVI and Matroska hand DV over scaled to square pixels
(720x540, 768x576, the VAUX's 16:9 ignored), and none reads raw .dv files or QuickTime's DV.

## The library

- `dvlib.py`: DIF blocks and frames (header, subcode, VAUX, audio and video blocks in their places), Table 25's codes,
  a block's bits, and the oracle call (`decode`).
- `dvmodel.py`: where each compressed macroblock goes in the picture and which blocks it has; `layout_check()` puts
  DC-only frames to Windows.
- `dvac.py`: a block's coefficients to pixels, in doubles: dequantisation (Table 23, by QNO, class and area), the
  weighting of 5.2.2 undone, the inverse 8-8 or 2-4-8 transform, and the exact separable form `src/dv.c` uses.
- `ac_probe.py`: random coefficients in every luma block (all fitting their own areas), Windows against `dvac.py`.
- `idct_fit.py`: Windows' transform's output for thousands of blocks (collected into `data/idct.npz` when it isn't
  there), then families of fixed-point separable transforms fitted to it offline.
- `dvenc.py`: a model encoder: random blocks everywhere, written with all three of 5.6's passes (a block's own area;
  what doesn't fit into its macroblock's free space, block by block; what still doesn't into the video segment's,
  macroblock by macroblock), and the planes they should make.
- `frame_check.py [frames] [seed] [ntsc|pal]`: whole random frames against Windows, luma and chroma (blocks whose
  samples would clip, whose coefficients would wrap or that would overflow Windows' transform are left out).
- `c_check.py [frames] [seed]`: GVG's decoder (`build\dvtest.dll`, `dvtest.c`) on random frames of 525/60 DV, 625/50
  DV and 625/50 DVCPRO: equal to the model to the sample, within 2 of Windows.
- `dvdec.py`: a video segment's blocks read back in Python (all three passes), to look at a real frame's blocks.
- `dense_check.py [seed]`: blocks with 16 to 40 coefficients, as busy as real pictures': Windows' transform error.
- `overflow_probe.py`: one large coefficient at each place, both modes: where Windows' transform overflows.
- `real_files.py [frames] [--only NAME]`: real 25 Mb/s files (`build\samples\dv`, 21 of them from FFmpeg's public
  sample site): every frame by ours and by Windows, and through the player.
- `status_check.py`: each macroblock's STA bits, set by hand on clean frames of four real files (every status at
  every macroblock place, then random ones), ours against Windows.
- `audio_check.py [--only NAME] [FILE...]`: DV's sound in the real files, the player's against Windows' (which
  reads it only from type-1 AVIs, so each file's frames go to Windows in one).
- `real_hd.py [--only NAME]`: the real DVCPRO50 and DVCPRO HD files (three and two), which Windows can't decode:
  every picture read cleanly, and the player's the same as ours (the 720p MXF played as it is, through `src/mxf.c`).
- `pro_audio.py`: DVCPRO50's four sound channels and DVCPRO HD's eight, filled with tones into real frames' audio
  blocks: GVG's decoder (`dt_audio`) and each of the player's tracks against what was written, sample for sample.
- `fuzz.py [frames] [seed]`: GVG's decoder on damaged frames (random bytes, bit flips, runs of zeros or ones, random
  headers and signal types, frames cut short; DVCPRO HD's too, from the real files' first frames), each frame ending against a page that can't be read and each output plane against one
  that can't be written; every frame decoded twice, into planes of 00h and of FFh, which must come out the same.

The player's side (raw .dv, AVI types 1 and 2, QuickTime, Matroska, seeking, damaged files) is `tests/dv_check.py`.

## What was found

The bitstream, all as SMPTE 314M has it:

- A frame is 10 (525/60) or 12 (625/50) DIF sequences of 150 80-byte blocks: a header block, two subcode, three
  VAUX, then nine times an audio block and 15 video blocks. Video block n of sequence s is compressed macroblock
  i, j, k with k = n / 5, and by n % 5 superblock column 2, 1, 3, 0, 4 and row s + 2, 6, 8, 0, 4 (mod the rows); each
  run of five is a video segment.
- A compressed macroblock: STA and QNO, then six fixed areas (four of 14 bytes for luma, two of 10 for Cr and Cb),
  each starting with its block's DC (9 bits), mode (8-8 or 2-4-8) and class, then (run, amplitude) codes to EOB.
- Table 25 has four codes printed a digit short, against its own length column and Table 24: (7,1) 11100000,
  (8,1) 11100001, (1,16) 111110111110, (1,17) 111110111111. Runs of zeros past the table are 1111110 and 6 bits;
  amplitudes past it 1111111, 8 bits and a sign. A code's run skips that many places, then its amplitude takes one.
- Dequantisation: Table 23's steps by QNO, class and area; class 3 is doubled (undoing the encoder's initial halving).
- 525/60 macroblocks are 32x8 with 4:1:1 chroma, laid out as figure 26 shows (superblocks sharing half columns; the
  right edge has 16x16 macroblocks whose 4x16 chroma is coded as one 8x8 block, its lower 8 lines the right half).
  DVCPRO's 625/50 (application ID 001 in the header block) is the same with 12 rows.

What Windows does where the standard leaves it open (or IEC 61834 has it):

- Consumer DV's 625/50: 4:2:0, superblocks of 9 columns of 16x16 macroblocks by 3 rows, in the same serpentine
  order; Y0 top left, Y1 top right, Y2 bottom left, Y3 bottom right; chroma rows alternate between the fields.
- STA (each compressed macroblock's first four bits: 314M table 26's error, concealment and continuity) decides
  which passes run (`status_check.py`): any status but 0000 in a video segment and it has no pass 3; 0111 or 1111
  (an error in the macroblock) and that macroblock has no pass 2 either. Nothing is concealed: types A and B (the
  macroblock from the frame before or after) decode as the bits say, whatever came before. Found from
  `dropout.dv`, a tape with dropouts whose damaged segments carry 1010, where Windows was up to 227 off until ours
  did the same.
- Weighted coefficients are kept to 10 bits, wrapping: a block whose coefficients overflow decodes
  as if they had wrapped (not clipped).
- The transform is a fixed-point one that no family of integer separable transforms tried in `idct_fit.py` matched
  exactly. GVG uses the exact transform in doubles (floor(s + 128.5)). Windows is within 2 of it on blocks of up to
  16 coefficients and within 3 on busier ones (`dense_check.py`), always below: its 8-8 transform truncates (the exact
  one floored is within 1 of it on `idct_fit.py`'s blocks) and its 2-4-8 one rounds. A block with only a DC is
  128 + DC / 2 (GVG rounds halves up, Windows rounds them down).
- Windows' transform overflows on a weighted coefficient in column 2 (h = 2, any row, either mode) past 256: it is
  taken as 256 (or -256), and twice the excess is taken off column 6 of the same row (`overflow_probe.py`: with that
  rule Windows is within 1 of every probe block; without it up to 255 off). SMPTE 314M allows -511 to 511 (5.3.2;
  class 3 keeps the whole range), and real cameras use it: three of the real files have such blocks, the same ones
  frame after frame, up to 65 off in Windows. GVG keeps the exact transform, which follows the standard.
- Every frame is decoded as the media type's kind, whatever its header block says: a frame whose header block is
  damaged (`pond.dv` has two, overwritten with 01 03 05 07...) is decoded all the same. GVG does that too (a frame
  whose header block says it's of the other system is still skipped).
- Its 4:2:2 output: 4:2:0's chroma row r repeated on its field's two lines; 4:1:1's columns each sample then the
  average of it and the next within an 8-wide block (4 at the right edge), else the sample again.

The VAUX: its source control pack (61h) says 16:9 with DISP 001 under SMPTE 314M (Table 14; application ID 001) and
010 in consumer DV; FF and FS say which field comes first (field 1, the odd lines counting from 0, unless FS is 0);
IL whether the frame is interlaced. GVG's frames go out woven, the bottom field first, for the renderer to deinterlace.

## Sound

Each DIF sequence's nine audio blocks hold the frame's sound, sample i in sequence (i/3 + 2(i%3)) mod the half's
sequences and audio block 3(i%3) + (i mod 9 half) / 3 half (314M 4.6.2.2), the AAUX source pack saying the rate,
the quantisation and how many samples this frame has. 16-bit: two bytes a sample, the first half of the sequences
the first channel, the second half the second. 12-bit nonlinear (32 kHz): three bytes to a pair, both channels in
the first half (the second half's pair isn't read).

What Windows does (`audio_check.py`): an invalid sample (the error code, 8000h or at 12 bits 800h) is the last
good one before it in the frame, or for one at the frame's start the next; a run at a frame's start gets a value
from none of the stream's samples (336, 18464, 25504 seen), where GVG puts the frame's first good sample. Windows
takes each frame's length from sequence 0's audio block 3 whatever is there; GVG from the first source pack in
the frame's first audio blocks, so a dropout's FFh doesn't make a frame 63 units long. A frame without sound GVG
can read keeps the time with the last samples held. On the 12 real files with sound (48, 44.1 and 32 kHz 16-bit,
32 kHz 12-bit; raw DV, type-1 AVI, QuickTime's `dvca` track) every sample is Windows', the runs at frames' starts
aside.

DVCPRO50 and DVCPRO HD (314M and 370M 4.6.2.2): each DIF channel holds one pair, channel i CH 2i+1 in the first half
of its sequences and CH 2i+2 in the second, shuffled as at 25 Mb/s; the AS pack's STYPE (bits 0-4 of its third
byte) says how many audio blocks a frame has, 00010 four (DVCPRO50) and 00011 eight (DVCPRO HD). A pair whose two
halves both say AUDIO MODE 1111b has no sound. GVG lists each pair with sound as a track (CH1, CH2 first). No
real file here has sound in them but `camsvidonly.mxf` (a P2 camera's DVCPRO HD 720/50p, CH1-4 live, CH5-8 silent),
whose sound runs on across frames as smoothly as within them (`tools/mxfprobe/mxf_check.py` measures that);
`pro_audio.py` fills real frames of DVCPRO50 625/50, DVCPRO HD 1080/50i and 720/60p with a tone a channel (and
error codes, and pairs marked invalid), and every pair comes back exactly, in the decoder and through the player
(`gvg --compare --audio --track N`), 525/60's five-frame sequence (1600, 1602, 1602, 1602, 1602 samples) too.

## DVCPRO50 and DVCPRO HD

Windows has no decoder for either (its DV decoder takes 25 Mb/s only), so these follow the standards with no
reference to measure against, and `real_hd.py` checks only that real files read cleanly and that the player shows
what the decoder makes.

- DVCPRO50 (314M, signal type 00100): two DIF channels a frame, their headers' FSC 0 and 1; channel f's sequence s
  holds superblock rows 2i + f. 4:2:2 macroblocks of 16x8 (Y0 Y1 Cr Cb, areas 14, 14, 10, 10 bytes and two more,
  E0 and E1, for the overflow), everything else as at 25 Mb/s.
- DVCPRO HD (370M, signal types 10100 and 10101 1080i, 11000 720p; bit 5 the 50 Hz system): four DIF channels
  (FSC and FSP), 10 or 12 sequences each. Coded 1280x1080 (1080/60i, shown 1920), 1440x1080 (1080/50i) and
  960x720 (720p, two pictures a frame: channels 0-1 the first, 2-3 the second). Macroblocks of 16x16 4:2:2,
  eight blocks (Y0-Y3, Cr0 Cr1, Cb0 Cb1; areas of 10 bytes, Cb's 8), one DCT mode bit for the whole macroblock
  (its field flag), 370M's own quantiser steps (1 to 52) shifted by class, AC limited to 2047, and its own weights
  (figures 33-35). 1080i's 1080 lines are 67.5 macroblock rows: 1080/60i keeps rows 0-3 and 64-66 and the half
  row at the bottom in the right of a rearranged 90 x 60 frame, 1080/50i in an edge unit, sequence 11 of channel 0.
- The weighting's scale: 370M gives the weights but not what they're divided by. C = coef x W / 32 (a DC of twice
  the mean, as at 25 Mb/s) puts colour bars at their levels and DVCPRO50's (/16 put black below 0 and doubled the
  chroma), and halving or doubling the AC from there makes real pictures blockier (block-edge steps 1.43 against
  7.04 and 2.20).
- Field-coded macroblocks (the mode bit 1: the upper block of each vertical pair the even lines, the lower the
  odd) are as 370M has them, but neither real HD file has one.

## Real files

`real_files.py` on the 21 25 Mb/s files in `build\samples\dv` (raw .dv of 525/60, 625/50 and DVCPRO; AVI types 1 and 2,
Canopus' CDVC fourcc; QuickTime DV and DVCPRO, one with a DV sound track of DIF frames of its own; Matroska): every
frame decodes, Windows is within 3 of ours but for 456 blocks in three files, which are exactly what its column-2
overflow makes, and the player gives our frames, as many as each file has. One file's IDs mark every audio and video
block as VAUX (GVG goes by the blocks' places, as Windows does); `dv420_misdetected_as_411.mkv` has four frames with
damaged segments, where Windows agrees with ours all the same.
`dropout.dv` (a tape with dropouts) was the one that differed, up to 227 in two frames, until ours took the
macroblocks' status bits as Windows does.

`real_hd.py` on the DVCPRO50 and DVCPRO HD files (`dvcpro50.avi`, `dvcpro50_aurora.avi`, `DVCPRO50_PCM_24BE.mov`,
`DVCPROHD_1080i50.mov`, and `720p\720p60_DVCProHD_problem.mxf`): 534 DVCPRO50 frames, 201 1080/50i
and 392 720/60p pictures, none with a segment in trouble, and the player's every one the same as ours. 1080/60i
and 720/50p have no real file here (only frames relabelled from the others).

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `data/` | made by `idct_fit.py` when it's missing (`data/idct.npz`, about 5 MB); not kept in the repository |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
