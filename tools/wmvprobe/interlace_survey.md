# Interlaced VC-1: what Windows makes and decodes

> 📌 This is the survey from before interlaced decoding was written. `src/vc1.c` now decodes interlaced VC-1, and the
> player uses it. Where it stands is in [README.md's Interlace section](README.md#interlace).

A survey for decoding interlaced Advanced profile (WVC1) in `src/vc1.c`, 2026-11-26. Everything here comes from Windows'
encoder and decoder MFTs through `build\wmvoracle.dll`. Each claim says how it was checked. `vc1_interlace.py` reads the
headers and runs single encodes. `interlace_checks.py [check...]` reruns every measurement below; the check's name is
given in brackets. Test content is `vc1_interlace.woven`: a panning texture with moving blocks, each field taken from its
own instant (top field earlier). It is 320x240 at 3000 kbps unless said otherwise.

## Getting interlaced streams out of the encoder

Two property store keys do it (pid >= 0 in `wmvlib.prop`). Both were found by setting each of the encoder's 65 store
keys in turn and looking at the result:

| Key | Type | Effect |
|---|---|---|
| `56976073-06c3-4b3b-ad41-b7417fce8474`, pid 26 (`INTERLACED`) | VT_BOOL | TRUE: interlaced input types are accepted and the sequence header gets INTERLACE = 1. It was the only key of the 65 that made an interlaced input type acceptable. |
| `4e91bf89-665a-49da-bb94-88c550cfcd28`, pid 61 (`CODING`) | VT_I4 | 0 (default): progressive pictures (FCM 0). 1: interlaced frames (FCM 10). 2: field pairs (FCM 11). 3: frame or field pair, chosen by content. 4: progressive or field pair, chosen by content. 5, 6, 8 and -1 give the same bytes as 0 [coding]. |

- **Without INTERLACED**, every interlaced MF_MT_INTERLACE_MODE (3, 4, 5, 7) on the input type is refused at
  SetInputType (`wv_encode` -2). Modes 0 and 2 encode as progressive [settings].
- **With INTERLACED**, input modes 0, 2, 3, 4, 5 and 7 all give byte-identical streams. So do the per-sample
  MFSampleExtension_Interlaced and BottomFieldFirst flags. The encoder ignores the source's field order [settings,
  layout].
- **ICodecAPI**: AVEncWMVInterlacedEncoding, AVEncVideoForceSourceScanType, AVEncVideoOutputScanType,
  AVEncVideoFieldSwap, AVEncMPVFrameFieldMode and the other interlace GUIDs are not supported (`wv_codecapi`).
- **CODING 3 and 4 adapt to content.** On still or panning content, 3 gives frames and 4 gives progressive pictures; on
  woven content both give field pairs. In one stream of still, then woven, then panning content, the mode changes
  within the stream, and Windows decodes all of it. In every case seen, the mode changed at a key frame (the scene cut)
  [content].
- **Other keys** change interlace-relevant headers and are useful for test streams [options]. All of these decode in
  Windows:
  - pid 47 = 1: EXTENDED_DMV = 1.
  - pid 67 = 1: DQUANT = 1.
  - pid 63 = TRUE: CLOSED_ENTRY = 1.
  - pid 84 = 2: the sequence header and entry point go into the units. The first unit carries 0F, 0E and 0D start
    codes; each later key frame carries 0E and 0D.
  - The ICodecAPI B-frame count (`check_streams.BFRAMES`) and GOP length work as in progressive.
- **What no setting changed**: TFF is always 0 and RFF always 0. None of the 65 keys changes them, nor do the input
  types or the sample flags. Never produced: I/I, P/I, B/BI or BI/B field pairs (key frames are I/P even at GOP 1),
  TFCNTR, pan-scan, FINTERP, PSF and slices.

New in the oracle for this work (existing behaviour unchanged; `check_streams.py --quick` still 0 differences for WVC1
and WMV3):

- `wv_set_attrs`: media type and sample attributes on encoder and decoder.
- `wv_flags`: the interlace flags on the output samples, and the decoder's output interlace mode.
- `wv_get_props`, `wv_interfaces`, `wv_bag_read` and `wv_bag_props`: the encoder's properties and interfaces.
- `wv_set_option`: a VIDEOINFOHEADER2 partial output type. The encoder refuses it (-3), and it isn't needed.

## Headers

**Private data**: one byte, then the sequence header (00 00 01 0F) and the entry point (00 00 01 0E). At the same
settings, the interlaced stream's private data differs from the progressive one in two places only:

- **The first byte**: 0x27 progressive, 0x25 progressive with B frames, 0x07 interlaced, 0x05 interlaced with B frames.
  Its meaning is unknown.
- **The INTERLACE bit** (bit 41 of the sequence header).

**Sequence header** (interlaced): profile 3, level 1, colour format 1, PULLDOWN 1, INTERLACE 1, TFCNTRFLAG 0,
FINTERPFLAG 0, PSF 0, a display extension (display size, frame rate), and HRD with 1 bucket.

**Entry point**: the same as in progressive. REFDIST_FLAG 1, LOOPFILTER 1, EXTENDED_MV 1 and VSTRANSFORM 1. FASTUVMC 0,
DQUANT 0, OVERLAP 0, QUANTIZER 0 (implicit) and EXTENDED_DMV 0. No coded size and no range mapping.

**Units**:

- Each unit holds one whole frame, both fields of a pair included.
- The first field (or the frame) is raw data with no start code. The second field follows 00 00 01 0C.
- An I/P key frame of 36120 bytes splits 20729 (I field) and 15391 (P field).
- Putting 00 00 01 0D in front of every unit decodes the same.
- Splitting a field pair into two units makes Windows output nothing.

**Picture header**: the fields in order, with how each was checked. Bit positions come from `parse_picture`. The
checks:

- **flip**: change the field's bit in every picture and decode with Windows.
- **correlation**: the field's value follows what the encoder was asked for.

| Field | Seen | Evidence |
|---|---|---|
| FCM (VLC) | 0 progressive, 10 frame, 11 field | Follows CODING exactly; changing it breaks the picture. |
| PTYPE (VLC, as progressive) or FPTYPE (3 bits) | progressive: I P B BI skip; frame: I P B skip; field: I/P P/P B/B BI/BI | I/P at every key frame. B/B and BI/BI where the B frames are (BI/BI at a scene cut). Skip only in still content (frame mode gives skip; field mode gives P/P). |
| TFF, RFF (PULLDOWN 1, INTERLACE 1, PSF 0) | always 0, 0 | Flip TFF: the output BottomFieldFirst flag goes 1 to 0. Pixels stay the same in progressive and frame pictures. In field pairs the first field moves to the other lines (new even lines equal old odd lines exactly), so with TFF 0 the first field is the bottom one. Flip RFF: RepeatFirstField 0 to 1, same pixels. |
| RNDCTRL | 0 on I, alternating on P | Flip: P and B pixels change a little; the I frame is unchanged. |
| UVSAMP | 1 in progressive pictures, 0 in frame and field pictures | Flip: no change at all in Windows' output. |
| REFDIST (field pairs I/P and P/P) | 0, 1 or 2 (2-bit codes) | Correlation: it is the number of B frames between anchors (0 without B frames, 1 with one, 2 with two). |
| BFRACTION, progressive B and field B/B (before PQINDEX) | 1/2 with 1 B frame; 1/3, 2/3 with 2 | Correlation. Flip: each of its bits changes only the B picture, which still decodes. |
| PQINDEX, HALFQP | as progressive | They line up with the neighbouring pictures' values. Flip: breaks or changes the picture. HALFQP is present when PQINDEX <= 8; QUANTIZER is 0, so there is no PQUANTIZER. |
| BFRACTION, interlaced frame B (after PQINDEX and HALFQP) | 1/2; 1/3, 2/3; 1/4, 1/2, 3/4 with 1, 2, 3 B frames | Correlation with the B frame's position. Read at the progressive position, the "BFRACTION" was always 1/3 and the PQINDEX after it climbed 4, 8, 12, 12, 16, 20. Read after the quantizer, both are right. Flip: changing 1/2 to 3/4 or 2/3 leaves the picture identical; changing it to 1/3 changes the picture. |
| Second field (after 00 00 01 0C) | starts with 5 bits equal to the first field's PQINDEX | Correlation only, in every pair seen. Not flipped. |

**Sizes**: 176x144, 320x240, 352x288, 720x480, 720x576, 1280x720, 1920x1080, 322x242 and 100x76 all encode in frame and
field mode, and Windows decodes them. Field heights such as 72, 121 and 38 lines are not whole macroblock rows. No coded
size appears in the entry point [sizes].

## Windows' decoder

It decodes everything above: progressive pictures, frames and field pairs, with B frames, with GOPs, and with each
option [bframes, gop, options, sizes].

- **Output layout**: whole frames at the full size, fields woven. The line layout is the source's: the error against the
  source is 1.3 to 3; with the lines swapped it is about 40 [layout].
- **Output type**: MF_MT_INTERLACE_MODE 7 (mixed) when INTERLACE is 1, and 2 for a progressive sequence.
- **Sample flags**: every sample is flagged Interlaced 1, BottomFieldFirst = !TFF, RepeatFirstField = RFF and
  SingleField 0. This includes progressive pictures in an interlaced sequence.
- **The decoder's input type**: its interlace mode makes no difference.
- **Random access**: decoding from a later I/P (or frame I) key frame gives the same frames as from the start [gop].
- **Damaged pictures**: a damaged B picture is dropped (one frame fewer); other damaged pictures come back all zero.

## What GVG does today

Update, same day: `vc1_create` now accepts INTERLACE = 1 and decodes FCM 0 pictures (`interlace_prog.py`: 22 of 22
CODING 0 streams the same as Windows), and interlaced frame I, BI and P pictures (FCM 10; see README.md's Interlace
section for what's measured and what isn't yet: in P pictures, the loop filter's edges inside split transforms).
Interlaced B frames and field pairs are logged and left out. `media_vc1.c` still leaves interlaced sequences to Media
Foundation unless `vc1_native_interlace` is set (`gvg --compare` sets it). What follows is as the survey found it,
before those changes.

- **The refusal**: `vc1_create` (`src/vc1.c`, the `s->interlace` test near the end) refuses any sequence header with
  INTERLACE = 1. It logs "interlaced Advanced profile isn't decoded yet". `media_vc1.c` then reports "VC-1 video in a
  form we don't decode", and `media.c` passes the file to Media Foundation. That includes CODING 0 streams, whose
  pictures are all progressive. Confirmed: `vc1test.dll` returns -1 for CODING 0, 1 and 2 [gvg].
- **What is already there**: `read_adv_header` reads the first FCM bit and refuses frame and field pictures. It skips
  UVSAMP, and skips TFF and RFF as the two pulldown bits.
- **Units**: `decode_advanced` ignores 0C units. A unit with no leading start code is taken whole as the frame, so the
  second field would ride along with the first.
- **Progressive pictures are done** [gvg]. CODING 0 streams with 0, 1 and 2 B frames were rewritten as progressive
  sequences (`as_progressive`: INTERLACE cleared, and each picture's FCM bit and UVSAMP removed). Windows decodes the
  rewritten streams the same as the originals. GVG decodes them bit-exact with Windows' decode of the originals (10 of
  10 frames each). The first step, accepting INTERLACE = 1 and decoding FCM 0 pictures, needs header handling only.

## Open questions

- What the private data's first byte means.
- What only hand-built or patched streams can test: TFF 1, RFF 1, PSF, pan-scan, TFCNTR, FINTERP, and the field pairs
  I/I, P/I, B/BI and BI/B.
- Interlaced frame B: why 1/2, 2/3 and 3/4 decode identically while 1/3 doesn't. One hypothesis: the encoder uses no
  direct macroblocks, and BFRACTION only selects something on its side of 1/2.
- Not surveyed: everything after the quantizer. In frame headers that is MVRANGE, DMVRANGE, the bitplanes and the tables;
  in field headers, everything after PQINDEX (both fields). This is the bulk of the work and goes by the same flip and
  hand-built-frame method as the progressive tables.
- Whether CODING 3 and 4 ever change mode at a picture that isn't a key frame.
- How GVG's player should show woven interlaced frames (deinterlacing). What the Media Foundation path does today was
  not looked at.
- Only the decoder the oracle picks was used: the first one `MFTEnumEx` lists, run synchronously with no D3D device.
  DXVA decoding was not tried.

---

[⬅️ wmvprobe](README.md) · [🧰 All tools](../README.md)
