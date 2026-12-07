# 🎞️ wmvprobe: how WMV 9 and VC-1 were worked out

- 🎯 **For:** `src/vc1.c` (WMV 9 and VC-1, interlaced included) and `src/vc1_tables.h`
- ⚖️ **Checked against:** Windows' WMV 9 encoder and decoder, on hand-built streams and the encoder's own
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmvoracle.dll`, `build\vc1test.dll`)
- ▶️ **Try:** `py -3.11 fuzz.py --tag WVC1`, from this folder

How `src/vc1.c` (WMV 9 and VC-1) was worked out, and how it is checked. The SMPTE specification was not used. The format's
outline started as hypotheses from what is generally known about it. Each was then put to Windows' decoder on hand-built
streams, and kept, changed or dropped on what came back. Microsoft's DLLs were not disassembled.

Everything here talks to Windows through `build\wmvoracle.dll` (`wmvoracle.c`), which feeds Windows' WMV 9 encoder and decoder
MFTs through Media Foundation, and to our decoder through `build\vc1test.dll` (`vc1test.c`, with `-DVC1_PROBES`, which reports
what each macroblock did). `build.bat` builds both; `sh build_probe.sh` rebuilds only the second. Run the Python from this
folder. The fourcc tag each script takes is `WMV3` (Simple and Main profile) or `WVC1` (Advanced).

The method rests on one fact: a frame Windows finds broken comes back as all zeros, so a hand-built frame says whether it was
read to the end. A code is known when the frames with it decode, and what it means shows in the pixels.

## The library

- `wmvlib.py`: the oracle from Python (encode, decode).
- `wmvlab.py`: bit strings and hand-built frames.
- `compare_frames.py`: our decoder from Python, macroblock probes, differences by macroblock.
- `vc1model.py`: a model of the transform and prediction in Python, for the early measurements.
- `asfread.py`: a small ASF reader for `check_file.py`.
- `mkvwrap.py`: puts an ASF file's video in a minimal Matroska file, to test that path.

## The code tables

The walkers grow each table's code tree by trying bit strings on Windows until it closes (Kraft sum 1), and write
`data/*.json`. `vc1tables.py` turns those into `src/vc1_tables.h`.

| Walker | Table |
|---|---|
| `dc_codes.py` | DC differences |
| `ac_codes.py` | the 8 sets of run/level codes |
| `cbpi_codes.py`, `cbp_codes.py` | coded block patterns, intra and the 4 inter tables |
| `mv_codes.py` | the 4 vector tables (73 codes each) |
| `tt_codes.py` | transform types, macroblock and block, and the sub-block patterns |
| `norm6_codes.py` | the 6-macroblock bit-plane code |
| `inter_scan.py`, `inter_scan_adv.py` | zigzag orders of the inter transform sizes |

## The rules

Each of these measures one thing and prints it, mostly next to what our decoder does.

- `tx_check.py`: transforms.
- `flags_check.py`, `overlap_check.py`, `skip_check.py`: header options, overlap smoothing, skipped frames.
- `lf_rules.py`, `lf_read.py`, `lf_read_fuzz.py`: the loop filter's rules, read from what it did.
- `pred4mv.py`, `pred_b.py`, `pred_b2.py`: vector prediction in four-vector macroblocks and B frames.
- `col_limit.py`, `col_direct.py`: the limits on vectors a B frame takes from the later anchor. `col_limit.py` shows the limit
  (next macroblock's vector found by matching), `col_direct.py` what a direct macroblock really uses (every pair of vectors
  tried).
- `edge_block.py`: where a block pointing far outside the frame really reads from.
- `dbg_frame.py`, `fuzz_dbg.py`, `fuzz_b.py`: the first differing frame of a stream, macroblock by macroblock.

## Checking

- `check_streams.py TAG [--quick]`: Windows' encoder at many settings, Windows' decoder against ours.
- `survey.py TAG [--quick]`: sizes, rates and motion.
- `fuzz.py [--tag TAG] [--seed N] [--frames N] [--size WxH] [CONFIG...]`: random streams from a generator that writes what the
  encoder leaves out, one configuration of header options at a time. `big`, `bigb`, `bigbl` and `bigx` use the longest vectors
  (the generator then has to work out vector prediction itself, as long vectors bring in bits that depend on it).
- `check_file.py FILE [--seek]`: a real file through both, and with `--seek` from each later key frame.

## Interlace

Interlaced Advanced profile. `interlace_survey.md` is the survey; `vc1_interlace.py` makes interlaced streams with
Windows' encoder and reads their headers, `interlace_checks.py` holds the survey's measurements. For them the oracle can
also set media type and sample attributes, read the samples' interlace flags, and list and read the encoder's
properties (`wv_set_attrs`, `wv_flags`, `wv_get_props` and the rest, all in `wmvlib.py`). Where `vc1.c` stands:

- **Progressive pictures (FCM 0)** in interlaced sequences: `interlace_prog.py`, 22 of 22 encoder streams the same.
- **Interlaced frame I and BI pictures (FCM 10)**: the same as Windows in every configuration `ifuzz.py` makes (`i`
  to `iall`: frame and field macroblocks, loop filter, overlap, DQUANT, explicit quantiser), and the encoder's
  all-key-frame streams. Measured: `ifr_survey.py` (the header: FIELDTX plane, then ACPRED plane), `iscan.py` and
  `iscan_edge.py` (their own scan without AC prediction, also for a block with no neighbour), `lf_ifr.py` (the loop
  filter by fields), `ov_ifr.py` (overlap only across vertical edges).
- **Interlaced frame P pictures**: every table walked through Windows (`ifp.py` is their library): vectors
  (`ifp_mv.py`), coded block patterns (`ifp_cbp.py`, through an intra macroblock), 2MVBP and 4MVBP (`ifp_bp.py`), the
  macroblock modes (`ifp_mode2.py`; `ifp_mode.py`, `ifp_joint.py` were first tries, `ifp_survey.py` the first look).
  Rules: field vectors' meaning (`ifp_fieldmv.py`), their chroma (`ifp_chroma.py`), vector prediction
  (`ifp_pred.py` measures, `ifp_predfit.py` fits: every case of 80 and 60 at the centre and the right edge), scans of
  each transform size (`iscan_p.py`, `iscan_tt.py`), the loop filter (`lf_ifp.py`; `lf_ifp2.py`, `lf_ifp4.py` probe
  single blocks). `ifuzz.py`'s P configurations (`p1mv` to `pext`, `pic`, `pquant`) are the same as Windows, `ifuzz_dbg.py`
  shows a picture's first differences by macroblock.
  The loop filter (`lf_ifp5.py`, `lf_ifp6.py`): every block edge, macroblocks of field vectors without coefficients by
  fields, edges inside split transforms by fields (8x4 and 4x8 halves by the coefficients beside them, 4x4 whole),
  all in the picture's order, inner groups that would reach outside the picture left. DMVRANGE (`ifuzz.py pdmv`) and
  an odd chroma height (the last line shows the one two above) too. Windows' encoder's streams without B frames: the
  same at every size and option tried.
- **Interlaced frame B pictures**: `ifb.py`, `ifb2.py` (distinguishable anchors), `ifb_survey.py` measured the
  layout (skip flag; direct flag; mode; BMVTYPE; a switch for field vectors one way; patterns; vectors), `ifb_direct.py`
  direct vectors (the anchor's first block's, a field's too, as a frame vector; by fields when the mode is of field
  vectors), `ifb_pred.py` prediction each way, `ifb_keep.py` what a macroblock going one way keeps the other way (made
  visible: the only candidate of the one below it): a prediction by a field vector's rule, a field neighbour offering
  its top field's vector. The same as Windows: every B configuration of `ifuzz.py`, and Windows' encoder's interlaced
  frame streams (`interlace_prog.py 1`: 44 of 44, one and two B frames, odd sizes; a B picture of an odd chroma height
  shows its own last line).
- **Field pairs (FCM 11)**: `flab.py` builds them (a unit holds the pair, the second field behind 00 00 01 0C),
  `ffuzz.py` makes random ones of every kind (`ffuzz_dbg.py` shows the first differences). Each field is a picture of
  every other line, with its own header from PQINDEX.
  - I and BI fields are progressive I pictures (scans, loop filter, overlap); BI/BI pairs carry BFRACTION too.
  - P fields (`fp.py`): one reference (NUMREF 0: REFFIELD 0 the other parity's field just before, 1 the anchor's of the
    same parity) or two (NUMREF 1). Walked: the macroblock modes (`fp_mode.py`: 8 tables of one vector, 8 mixed), the
    vector codes of two references (`fp_mv2.py`: 8 tables of 126, y's class's low bit naming the reference; the escape
    9 and 8 bits, the reference y's low bit); one reference uses interlaced frames' codes. Measured: the layout (mode,
    vector difference, pattern; intra: quantiser, AC prediction bit, pattern), prediction (`fp_pred.py`,
    `fp_pred4.py`: at the right edge the above left macroblock's lower left block), the hybrid bit (`fp_hybrid.py`),
    two references' rule (`fp_pred2.py`: the parity more candidates have, the others scaled) and their scaling
    (`fp_scale.py` second fields, `fp_scale1.py` first fields, by REFDIST), the other parity's half line (luma and
    chroma, `fp_chroma.py`), four vectors' chroma (`fp_chroma4.py`: the reference more blocks read), the vertical
    wrap (half the range with two references; a bottom field reading the top one one higher), an odd field's even
    reference height (`fp_oddedge.py`), half-pel modes (values doubled, scaling in half pels), scans (interlaced
    frames' for inter blocks and intra ones), the loop filter counting another reference as another vector.
  - Intensity compensation in P fields (`fp_ic.py`): MVMODE's escape, MVMODE2, INTCOMPFIELD (1 both reference
    fields, the top one by the first LUMSCALE and LUMSHIFT, the bottom one by the second; 00 the top one; 01 the
    bottom one: named by parity, whichever field this is), progressive pictures' tables for luma and chroma. What it
    leaves (`fp_ic2.py`, `fp_ic3.py`): the reference field stays compensated for every field after reading it (the
    pair's second field, the B fields after, the next anchor's fields, a second field's compensation of its own first
    field too), compensations adding up, the frame shown as decoded. A field naming a reference not there (the
    stream's first frame's same parity) is broken for Windows.
  - B fields (`fb.py`): MVMODE without intensity compensation (its last code 000), FORWARDMB, BMVTYPE (0 backward, 10
    direct, 11 interpolated; four vectors not forward go backward, no BMVTYPE), interpolated's bit for the second
    vector, two references each way (forward the earlier anchor's, the second field's other parity being its first
    field; backward the later anchor's), scaling by FRFD and BRFD (`fb_scale.py`, `fb_scale2.py`: a first field's
    backward table of its own), what a one-way macroblock keeps the other way (`fb_keep.py`: its prediction; of four
    vectors one, the whole macroblock's prediction), direct vectors (`fb_direct.py`, `fb_direct2.py`: the later anchor's
    same parity field's, scaled by BFRACTION, from the parity it read; in half-pel modes in half pels; `fb_direct4.py`:
    over a macroblock of four vectors, the reference more blocks read, the same parity's on a tie, and the median of
    those blocks' vectors, as P fields' chroma), no hybrid bit, every block edge filtered and those inside split
    transforms.
  - The same as Windows: every configuration of `ffuzz.py`, 195 of 195 streams over three seeds, and its intensity
    compensation ones (`pic` to `icall`: all but a sample column of an out-of-range coefficient), and Windows'
    encoder's field pairs (`interlace_prog.py 2`: 44 of 44, one and two B frames, all sizes).
  - Not tried: a frame-coded picture reading a frame whose fields a P field compensated (vc1.c reads it as decoded;
    Windows' encoder codes a stream all one way).
- HALFQP (`halfq.py`, for every kind of picture): the half step goes only to macroblocks quantised by PQUANT, not to
  those of ALTPQUANT even of the same value (random streams forced to it: 1 of 40 the same before, 40 of 40 after).
- The player now decodes interlaced VC-1 itself (`gvg --mf-interlaced-vc1` leaves it to Media Foundation).
  `interlace_file.py` writes the encoder's streams into Matroska files for trying it: through the player, its frames
  are the same as `vc1test.dll`'s. (`gvg --compare FILE --ref mf` on such a file differs on interlaced frames
  because Media Foundation's source reader treats them on the way; Windows' decoder used directly agrees.)

## What differs, and what isn't done

The expected leftovers are in [`docs/video.md`](../../docs/video.md#wmv-9-and-vc-1). In `fuzz.py`'s full run: `multires` stops the run in WMV3, as that form is refused
(name the configurations after it to go on). `rtm0` only means something in WMV3. A single sample at 255 now and then is an
out-of-range coefficient. With `bigx` in WVC1 Windows sometimes returns one frame fewer, dropping a B frame.

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `ilab.py` | hand-built interlaced Advanced profile pictures for the probes, and Windows' decoding of them |
| `lf_ifp3.py` | the loop filter inside split transform blocks of interlaced frame P pictures |
| `vc1_containers.py` | VC-1 in MPEG-TS and MP4, through GVG's readers and decoder against Windows' decoder, every frame |

The measurements are in `data/`.

| Files | What they hold |
| ----- | -------------- |
| `ac_codes.json`, `cbp_inter.json`, `cbp_intra.json`, `dc_codes.json`, `mv_codes.json`, `norm6_codes.json`, `tt_codes.json` | the code tables, from the walkers above |
| `fmbmode_codes.json`, `fmv2_codes.json`, `ibp_codes.json`, `icbp_codes.json`, `imbmode_codes.json`, `imv_codes.json` | the interlaced pictures' code tables |
| `scans*.json` | the scans, progressive and interlaced |
| `fp_*.json`, `fb_*.json` | P and B fields: prediction, scaling and what a macroblock keeps |
| `ifp_*.json`, `ifb_*.json` | interlaced frame P and B pictures: prediction and what a macroblock keeps |

`vc1tables.py` writes `src/vc1_tables.h` from the code tables and scans.

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
