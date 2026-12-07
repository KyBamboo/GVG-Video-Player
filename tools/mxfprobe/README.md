# 📦 mxfprobe: how the MXF reader was written and is checked

- 🎯 **For:** `src/mxf.c`
- ⚖️ **Checked against:** SMPTE ST 377-1, ST 379-1 and the essence mappings; public sample files
- 🧰 **Needs:** Python 3 with numpy, `build\gvg.exe` (from `build.bat`), and the samples in `build\samples\mxf` (not kept here)
- ▶️ **Try:** `py -3.11 mxf_check.py`, from this folder

How `src/mxf.c` was written and is checked. It was written from SMPTE ST 377-1 (the file format: KLV coding,
partitions, the primer pack, header metadata, index tables), ST 379-1 (the generic container: essence element keys,
the track number in each key's last four bytes) and the mappings for DV (ST 383), MPEG and H.264 (ST 381-1 and
381-3) and sound (ST 382). The sets' keys and items come from SMPTE's metadata registers (Groups.xml, Elements.xml
and Labels.xml from registry.smpte-ra.org, in `build\specs\mxf\registers`). No other MXF reader's source was read.
The sample files are public ones (FFmpeg's sample site, the freeMXF project, a few others) in `build\samples\mxf`;
neither they nor the registers are kept in the repository.

## The scripts

- `registers.py [SYMBOL ...] | --labels TEXT`: what the registers say about the sets mxf.c reads (key, items with
  their ULs, static tags, types and lengths, inherited ones too), or the labels matching TEXT.
- `mxfdump.py FILE [--items] [--all]`: a file KLV by KLV: partitions, the primer, every set with its items named
  through the primer (`--items` for all of them), index table segments, runs of essence elements by key with their
  sizes (`--all`: each one). What mxf.c ought to make of a file, at a glance.
- `mxf_check.py [FILE_OR_FOLDER ...] [--only NAME] [--frames N]`: the files through the player against their essence,
  which it finds on its own: elements by key, walked from the header partition, nothing from the header metadata
  but MPEG-4 headers kept in a descriptor. Pictures: the first picture track's elements joined into the stream
  they carry (MPEG-2 a raw `.m2v`, DV a raw `.dif`; H.264 and MPEG-4 cut into pictures and put in an AVI) and
  both decoded (`gvg --compare --software --yuv`): every picture of the MXF must be the stream's. Seeking: from
  halfway, what comes must be a run of those pictures from less than 2 s before the time. Sound: every track the
  player lists, dumped (`gvg --compare --audio --track N --dump`), must be some sound elements' samples exactly
  (little-endian PCM of 16, 24 or 32 bits, or A-law decoded here by G.711); DV sound must be what the same DIF
  frames give as a raw `.dif`, its frame edges no rougher than the rest. What the player refuses it must name.

## What real files do

- **Track numbers that don't match the elements.** `op1a_mpeg_wav.mxf` gives its sound track the picture
  track's number. mxf.c looks at the first 4096 KLVs for the numbers actually used: a track whose number is
  found keeps it, and one whose number isn't found (or is taken by a track of another kind) takes an unclaimed
  number whose item byte (0x15 picture, 0x16 sound, 0x18 DV's compound) fits its kind; tracks with no elements
  are dropped.
- **Sound tracks sharing one number.** Sony's XAVC Long GOP (`AVC-LongG_25_1080-59.94i.MXF`) has four mono AES3
  tracks with the same number (16010C01) in a constant-duration custom-wrapped container: each run of four
  elements between the pictures' is one GOP's sound (96096 samples, 2.002 s) for each track in turn. mxf.c gives
  such tracks turns: track k of n takes the k'th element of each run (a run ends at another track's element).
- **Headers out of the elements.** Sony's XDCAM proxy (`C0023S01.mxf`, MPEG-4 Part 2 at 352x288 with four A-law
  tracks) keeps the VO and VOL headers only in a private item of its picture descriptor (tag 8201); mxf.c keeps any
  descriptor item from 8 to 128 bytes that starts with a start code and gives it to the decoder as its
  configuration. Its pictures come in custom-wrapped elements of a GOP each, cut at the VOPs.
- **Empty elements.** `op1a_mpeg_wav.mxf` has 625 picture elements of which the last 525 are empty (4 s of video in
  25 s of sound).
- **One frame, repeated.** `freeMXF-mxf-dv-1.mxf`'s 25 DV frames are byte for byte the same, so its sound jumps at
  every frame's edge as the file has it.
- **Avid's keys.** Avid's OP-Atom files (`1sec_mxf_test_*.mxf`) key their essence 06 0E 2B 34 01 02 01 01 0E 04 03
  01 (a private range) in place of 0D 01 03 01, and carry dark metadata under keys that aren't SMPTE's.
- **Incomplete headers.** A header partition whose status is open or incomplete (1 or 2) has its metadata
  read from the footer partition where the file has one.

## Results

`mxf_check.py` on the 19 files (18 in `build\samples\mxf` and the DVCPRO HD 720/60p one in `build\samples\dv\720p`):
all as they should be.

| File | Pictures | Sound |
|---|---|---|
| `720p60_DVCProHD_problem.mxf` | DVCPRO HD 720/60p, frame-wrapped: 392 pictures (250 compared) | 4 mono 16-bit AES3 tracks, exact |
| `PAL_SD_DV50_colorbar.mxf` | DVCPRO50 625/50: 250 | 16 mono 16-bit tracks, exact (its DIF blocks hold none) |
| `camsvidonly.mxf` | DVCPRO HD 720/50p, clip-wrapped, cut short: 18 | DIF sound, 4 pairs: CH1-4 live, CH5-8 silent |
| `freeMXF-mxf-dv-1.mxf`, `mxf+dvvideo+++fail_to_remux_P2_mxf_file.mxf` | DV 625/50, frame- and clip-wrapped | DIF sound |
| `MXFa003a_cgop.mxf`, `freeMXF-mxf1.mxf`, `freeMXF-mxf1a.mxf`, `op1a_mpeg_wav.mxf` | MPEG-2 Main profile | 16-bit PCM where there is any |
| `AVC-LongG_25_1080-59.94i.MXF` | H.264 High 4:2:2 10-bit (XAVC Long GOP), 1080i: 168 | 4 mono 24-bit tracks sharing a number, exact |
| `h264_vid.mxf` | H.264 1080p: 240 | none |
| `C0023S01.mxf` | MPEG-4 Part 2 352x288 (VOL in the descriptor): 95 | 4 A-law tracks, exact |
| `1sec_mxf_test_A*.mxf`, `pcm_s24le_to_pcm_s16le.mxf` | none | 16- and 24-bit PCM, exact (the second cut short) |
| `AVCI50_Test.mxf` | AVC-Intra 50 with no SPS or PPS anywhere: refused | 8-channel 24-bit, exact |
| `1sec_mxf_test_Video*.mxf` | MPEG-2 4:2:2 profile: refused | none |
| `pal_imx_720_576.mxf`, `mxf+mpeg2video+pcm_s16le++34582.mxf` | D-10 (IMX), MPEG-2 4:2:2: refused | D-10 AES3 (SMPTE 331M): refused |
| `sonyx180-1080-i50.MXF` | no header partition (a fragment): refused | |

Seeking: each file's picture after a seek from halfway is the right one. H.264 Long GOP and MPEG-2 open GOPs start at
an intra picture after B pictures that refer to the GOP before; those are dropped (`media_h264.c`'s lead_surface,
`mpeg2.c`'s dropped fields) and their time counted, since without timestamps pictures are timed by their order.

## Not done

MPEG-2 4:2:2 profile (D-10/IMX, XDCAM HD422) needs our MPEG-2 decoder to take 4:2:2; D-10's sound needs SMPTE
331M's AES3 element layout; AVC-Intra without parameter sets would need SMPTE RP 2027's default ones; index tables
are not read (seeking goes by edit units, which frame-wrapped and evenly cut essence give directly); JPEG 2000,
VC-3 (DNxHD), ProRes and VC-1 essence go to no decoder.

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
