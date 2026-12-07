# 🔊 wmaprobe: how GVG's WMA decoders were worked out

- 🎯 **For:** `src/wma.c`, `src/wmapro.c`, `src/wmall.c` and `src/wmavoice.c` (WMA 1 and 2, Pro, Lossless and Voice) and their tables
- ⚖️ **Checked against:** Windows' WMA decoders and encoders, as black boxes
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first (`build\wmaoracle.dll` and our decoders as DLLs)
- ▶️ **Try:** `py -3.11 tools\wmaprobe\gentables.py --check`, from the project's top folder

Microsoft never published WMA. GVG's decoders (`src/wma.c`, `src/wma_tables.h`
for WMA 1 and 2; `src/wmapro.c`, `src/wmapro_tables.h` for WMA Pro, see
[WMA Pro](#wma-pro) below; `src/wmall.c` for WMA Lossless, see
[WMA Lossless](#wma-lossless); `src/wmavoice.c`, `src/wmavoice_tab.h` for WMA
Voice, see [WMA Voice](#wma-voice)) were worked out from Windows' own WMA decoders
used as black boxes: these scripts build streams bit by bit, have Windows
decode them, and read what came out. Nothing of Windows' decoder is disassembled or looked into,
and no other decoder's code was used. Run again, the scripts measure every
table in `src/wma_tables.h` afresh and test every rule `src/wma.c` follows.

## How a probe works

`build.bat` builds `build\wmaoracle.dll` (`oracle.c`), which hands
superframes to Windows' WMA decoder (its Media Foundation transform) and
returns the float samples, and the timestamps, it produces. A probe is a
short stream: a silent block, the blocks under test, silent blocks. A
forward MDCT of the output inverts the decoder's transform exactly, so the
coefficients of each coded block read back to float precision, about 1e-6
(`wmalib.block_coefs`). The questions then become:

- does a bit string parse? (the expected coefficients come out, then silence)
- what value does it give? (a coefficient, a band's level, an exponent curve)

`wmalib.py` holds the shared parts: the oracle, a bit writer, the stream
builder, the readback, and `Format`, which states the rules `src/wma.c`
follows, so the scripts can test them.

## The scripts

| Script | What it measures |
|---|---|
| `codes.py` | the six run/level codes, walked codeword by codeword: a prefix is a codeword when, followed by either sign bit, it decodes to one coefficient of opposite signs; also the end-of-block code and the escape. Every code comes out complete (Kraft sum exactly 1). |
| `bands.py` | each block size's exponent band count, band sizes and coefficient limit, at 8 to 48 kHz |
| `windows.py` | the block windows next to blocks of other sizes |
| `scales.py` | how a coefficient is scaled (level, gain, exponent, block size, sign), mid/side, and how exponents carry over between blocks |
| `rules.py` | which code table, whether noise coding, how many block sizes, for 7 sample rates, mono and stereo, and bit rates either side of every threshold; `--version 1` for WMA 1 (and `--rates` for others, such as 12000 and 24000) |
| `noise.py hgain` | the code of the noise bands' level differences |
| `noise.py layout` | noise coding's high bands in every block size |
| `noise.py levels` | how loud the noise is and what it scales with |
| `lsp.py` | LSP-coded exponents: their bits, the curve they give, the codebook |
| `timing.py` | what Windows drops at the start of a stream, and where it places its output |
| `wma1.py` | where WMA 1 differs: its exponent bands at 11 rates (with the empty last band at 24 kHz), the first exponent's width, the first and last coded bins, a coefficient's scale, the second channel's byte alignment, the high bands |
| `gentables.py` | writes `src/wma_tables.h` from the measurements (`--check` compares instead) |
| `compare.py FILE.wma` | GVG's decoder against Windows' on a real file (WMA 1 or 2): the SNR, and for noise-coded streams the energy in each noise band |

Each script's opening comment says how it reaches its answer. Results go to
`build\wmaprobe` (`--out DIR` puts them elsewhere).

## Running them

They need Python 3 with numpy, `build.bat` run first, and Windows' WMA
decoder (it is part of Windows; N editions need the Media Feature Pack).

```
py -3.11 tools\wmaprobe\codes.py
py -3.11 tools\wmaprobe\bands.py
py -3.11 tools\wmaprobe\noise.py hgain
py -3.11 tools\wmaprobe\lsp.py
py -3.11 tools\wmaprobe\gentables.py --check
```

These four measure everything `src/wma_tables.h` holds, in a few minutes
each, and `gentables.py --check` should report the file the same. The LSP
values are measured to about 1e-6, so the check compares them as numbers.
The other scripts print their findings next to the rule `src/wma.c` follows.

## WMA 1

Windows can still decode WMA 1 (format 0x160) but no longer encode it, so
there are no fresh files: its frames are built by hand, as the WMA 2
probes build theirs, starting from what WMA 2 had shown, and each
difference was found with a frame that parses only one way. It shares WMA 2's code tables,
LSP codebook and noise level code (`wma_tables.h`), and its rules for the
code table and for noise coding at 44.1, 22.05, 16, 11.025 and 8 kHz. A
false lead worth knowing: a 5-bit first exponent read as 4 bits looks like
an extra bit per channel, because the zero bits around it absorb the shift;
probing with odd values (`wma1.py first`) is what settles a width. Likewise
an extra exponent band and an extra noise flag are both one more 0 bit in a
flat frame, and only giving a band or a flag a value tells them apart.

```
py -3.11 tools\wmaprobe\wma1.py bands
py -3.11 tools\wmaprobe\rules.py --version 1 --rates 8000,11025,12000,16000,22050,24000,32000,44100,48000
py -3.11 tools\wmaprobe\compare.py FILE.wma
```

## WMA Pro

WMA Pro (format 0x162) was worked out the same way, with one advantage over
WMA 1: Windows can still encode it, so real streams of every type are there
to check against. `oracle.c` also drives Windows' WMA encoder (`wo_types`
lists the types it offers, `wo_encode` runs one, `wo_read_file` reads an
audio file to PCM through Windows' source reader) and sets the decoder's
high-resolution property (key {8d3fe592-eecc-4f4e-9aff-5af1679d38d2}), without
which it refuses more than two channels and 96 kHz. `build.bat` also builds
`build\wmaprotest.dll` (`wmaprotest.c`): GVG's own decoder, to run on the
same packets.

| Script | What it does |
|---|---|
| `wmaprolib.py` | what the WMA Pro probes share: the encoder and decoder, GVG's decoder (`ours`), the packet layout, frame and field builders, the readback, made-up codec data for streams the encoder won't make (1 or 5 channels, any rate, any encode option) |
| `wmapro_codes.py` | the seven codes (two run/level, two scale factor, three vector), walked codeword by codeword, and the default matrices of 3 to 8 channels: `walk` measures, `tables` writes `src/wmapro_tables.h`, `check` compares |
| `wmapro_rules.py` | each rule `src/wmapro.c` follows: `framing`, `header`, `closing`, `escapes`, `fields`, `transforms`, `lfe`, `postproc`, `timing`, `rates` (the script's opening comment says what each measures) |
| `wmapro_model.py` | the bitstream in Python, written from the measurements before `src/wmapro.c` was: an independent parse of Windows' encoder output |
| `wmapro_check.py` | GVG's decoder against Windows': `types` (every type the encoder offers), `crafted` (random streams at every encode option, 8-192 kHz, 1-8 channels), `music --dir DIR --count N` (real music through the encoder; it prints counts and statistics only, never names) |

```
py -3.11 tools\wmaprobe\wmapro_codes.py walk
py -3.11 tools\wmaprobe\wmapro_codes.py check
py -3.11 tools\wmaprobe\wmapro_rules.py transforms
py -3.11 tools\wmaprobe\wmapro_check.py types
py -3.11 tools\wmaprobe\wmapro_check.py crafted
```

`walk` takes under two minutes and `check` should report
`src/wmapro_tables.h` the same; `types` takes a few minutes and should find
every standard type matching Windows to more than 110 dB (122-129 dB), at the
same length, except a handful with a frame in the mode below. Not worked out:
the rarer values of the envelope field of WMA 10 Pro's 32 kHz low bit rate scheme
(values 1-3 are read: below, after the 44.1/48 kHz one), and

- a subframe mode marked by the bit after the extended header, which the
  encoder sets now and then for sharp transients in synthetic signals
  (never in the real music tried). Flipping bits of such frames suggests a
  6-bit gain, an 8-bit multiplier and per-channel envelope fields after it;
  GVG decodes such a frame as silence and counts it damaged.

Two leads that cost time: a parse can look right when it isn't, because
the codes resynchronise (a wrong bit string often still ends where the
length says after a frame or two), so each finding was confirmed by
reading the coefficients back; and the encoder's packets aren't one frame
each, so frames built by hand go into packets the way it lays them out.

## WMA Lossless

WMA Lossless (format 0x163) is Windows' WMA encoder in its variable bit rate
mode at quality 100: `oracle.c`'s `wo_qtypes` lists the types the encoder
offers itself once that mode is set (`wo_qencode` encodes with one), and
only eight formats come out lossless (44.1 kHz stereo at 16 and 24 bits,
48 kHz stereo at 24, 48 to 96 kHz at 24 bits in stereo or 5.1). A lossless
stream decodes back to its input, so every one the encoder writes is a
test: a parse that reproduces the input exactly is right. The encoder uses
one set of settings throughout (one subframe a frame, a fixed filter, mid/side,
one LMS filter of order 16), so the rest of the format was worked out by
building frames field by field, as for the other decoders, against
Windows' decoder: `wmalllib.py`'s `Writer` writes what `wmall_model.py`
reads, and `pack` lays the frames out in packets as the encoder does.
`build.bat` builds `build\wmalltest.dll` (`wmalltest.c`), GVG's decoder,
for the same comparisons.

| Script | What it does |
|---|---|
| `wmalllib.py` | what the WMA Lossless probes share: the encoder and decoder, GVG's decoder (`ours`) and the model (`model`), made-up formats, the frame writer, the packet layout, three-way comparison |
| `wmall_model.py` | the format in Python, written from the measurements before `src/wmall.c` was |
| `wmall_rules.py` | each rule `src/wmall.c` follows: `framing`, `residues`, `speed`, `arithmetic`, `lpc`, `mclms`, `limits` (the script's opening comment says what each measures) |
| `wmall_check.py` | GVG's decoder against Windows' and the input: `types` (every format the encoder offers, five kinds of signal), `crafted` (random streams with every feature Windows decodes), `files` (files from `mktestvid --wmalossless`, and from real music with `--dir`/`--count`, through `gvg --compare --audio` from the start and after seeks; it prints counts and statistics only, never names) |

```
py -3.11 tools\wmaprobe\wmall_check.py types
py -3.11 tools\wmaprobe\wmall_check.py crafted --count 60
py -3.11 tools\wmaprobe\wmall_rules.py speed
```

`types` should find every stream decoding to its input, but silence at 88.2
and 96 kHz, where Windows' decoder gives no more than 48 frames for a packet
of hundreds; `crafted` should find every stream the same in Windows, the
model and ours. What took finding out, in the order it came up:

- the residue code's running sum starts at the average a seekable subframe
  sends, times 64 (not shifted by the average's scale: Windows' encoder
  always writes scale 5, where the two agree; scale 0 Windows reads its own
  way);
- the LMS update speed: a seekable subframe clears every channel's transient
  counter and sets a coded channel's to its length, a transient sets it to
  at least half its subframe's length, and it runs down only where the
  filters run; without the encode options' 0x100 a speed change rescales the
  first update values of the buffer, not those at its current place;
- 32-bit arithmetic that wraps everywhere, a rounding term of 2^31 at LMS
  scaling 0, 16-bit coefficients that wrap in 16-bit streams, a history
  clipped to 24 bits in 20-bit ones;
- LPC, which Windows runs over the frame's first n samples, n the
  subframe's length, wherever the subframe is: the first subframe's is
  right, a later one's re-filters the samples before it (already output)
  and only its own up to sample n, so a later subframe of a power-of-two
  length gets none;
- what Windows refuses (the stream stops): more than 4 LMS filters, orders
  over 256, scalings over 12, a fixed filter over order 4 or scaling 12,
  quantiser steps over 128, LPC scaling 15, subframe layouts that differ
  between channels, frame lengths, arithmetic coding; and subframes under 16
  samples, which only frames shorter than the encoder's can have.

Windows' ASF writer drops packets past the type's bit rate, which six
channels of noisy 24-bit audio exceed: such files are broken at the source,
in Windows' decoder as in ours. `mktestvid --wmalossless` keeps one random
low bit, which fits.

## WMA Voice

WMA Voice (format 0x000a) has its own decoder and encoder in Windows, which
`oracle.c` uses for that format (the decoder by its class id, the encoder
found by its output type). It is a CELP speech codec, so nothing reads back
exactly: the measurements stand on one kind of frame that does. A silence
frame (comfort noise) is a pure all-pole synthesis of a known excitation,
untouched by the postfilter: the excitation is a gain times a stretch of a
fixed 1000-sample sequence, at an offset from the frame count. Fitting an
LPC to such a frame reads its LSPs back to about 1e-4 radian, and the
frames before it show through its first samples: the synthesis state they
left, which is linear in their excitation. That readout is what measured
the LSP codebooks (independent and residual, 10 and 16 LSPs), the gains,
the pitch filters, and checked every excitation rule. The postfilter (pitch
smoothing, resynthesis, a shaping filter made from the LPC spectrum, a gain
that follows the synthesis' level) was fitted on whole outputs, its shaping
from hardcoded frames of many LSP sets, one curve per shaping mode.
`build.bat` builds `build\wmavoicetest.dll` (`wmavoicetest.c`: `src/wmavoice.c`
with `WMAVOICE_PROBES`, which can output its synthesis before the postfilter,
let the scripts change its measured tables, and trace its frames and
postfilter units).

The scripts are in `voice/` (run them from there; their measurements are in
`voice/data`). Each one's opening comment says how it reaches its answer.

| Script | What it measures |
|---|---|
| `vlib.py`, `vparse.py`, `vcraft.py`, `vstreams.py`, `vours.py` | what the Voice probes share: the encoder and decoder through the oracle, the format's parameters, a parser, the frame writer and packet layout, our decoder |
| `vsil.py`, `vread.py`, `vmeas.py`, `vlsp.py`, `vtab.py`, `vtab16.py`, `vres.py`, `vglobal.py` | the silence-frame fit, the synthesis-state readout, LSP measurement and the codebooks' model (stages, stabilisation) |
| `seq.py`, `seq_start.py` | the comfort-noise sequence |
| `gain_silence.py`, `gain_silence_fix.py` | the silence gains (the second re-measures the low ones through a resonant LPC, above 16-bit rounding) |
| `lsp10_stages.py`, `lsp10_stage0.py`, `lsp16.py`, `lsp_mean.py` | the independent LSP codebooks, 10 and 16 LSPs, and the second mean |
| `lsp10_interp.py`, `lsp10_residual.py`, `lsp16_interp.py`, `lsp16_residual.py` | residual mode: the interpolation coefficients and the residual codebooks |
| `gain_hard.py`, `gain_fcb.py`, `gain_acb.py`, `gain_acb_scale.py` | the hardcoded gains, and the 7-bit gain index's fixed-codebook (log) and pitch gains, by readout |
| `pitch_filters.py quarter`, `pitch_filters.py eighth` | the two pitch interpolation filters, tap by tap (Gauss-Newton on readouts) |
| `shaping.py`, `shaping_modes.py`, `shaping_curve.py`, `shaping_mode_curves.py` | the shaping filter per LSP set, and its curves per shaping mode |
| `aw.py codes`, `aw.py random`, `aw.py single` | the AW frames' pulses against Windows': every start code, random frames, every single-pulse index |
| `check.py types`, `check.py crafted`, `check.py beep` | our decoder against Windows' on every type the encoder offers, on crafted streams, on `mktestvid`'s beep |
| `tables.py` | writes `src/wmavoice_tab.h` from `voice/data` (`--check` compares) |

```
cd tools\wmaprobe\voice
py -3.11 check.py types
py -3.11 aw.py codes
py -3.11 tables.py --check
```

`check.py types` should find six of the seven types within 38-44 dB of
Windows (16 kHz at 12 kbit/s about 31 dB, below), `aw.py codes` all but a
few frames above 0.95 correlation (those are the postfilter's state left
from the frame before, which our postfiltered output has too). What took
finding out, in the order it came up:

- the frame type code (pairs of bits, then twelve 1s and two bits), the
  residual-mode LSP layout and the AW frames' fields, by parse lengths on
  the encoder's streams; the AW fields' order (the spreads before the
  single pulse) and the single pulse's rules, by moving one bit at a time;
- the gain prediction, by reading out the synthesis state after frames
  whose gain history differed: two traps were the state that "silent"
  hardcoded frames leave (it must be subtracted) and a column that is
  nearly zero when the LPC decays fast (resonant LSP sets avoid it);
- the postfilter works per block, at the block's own pitch and LPC, not per
  80 samples: flipping one pulse changes Windows' output from the start of
  that pulse's block;
- the asymmetric pitch's filter is a low-pass even at a whole-sample pitch;
  the quarter-sample filter copies there;
- bits 0-1 of the codec data's flags pick the postfilter's layout: 01 (11
  kHz, 16 kHz at 16 kbit/s, 22 kHz) has units of 20, 40 or 80 samples (bit
  21, 22 or 23) at the LPC of each unit's end and the frame's pitch;
- bits 25-27 pick the shaping (modes 0-4 the same; 5, 6 and 7 scale its
  log magnitude, by 0.71, 0.51 and 0.27, add a fixed curve over frequency
  and tilts set by the LPC spectrum's log range and its lag-1 correlation;
  measured at 8 kHz with the flags changed, since at 16 kHz crafted streams
  have only the independent 16-LSP tables, less precise);
- the asymmetric pitch's change per sample is rounded down (16 fraction
  bits), and its eighth-sample fraction to the nearest with halves down:
  glides of a multiple of 5 samples, or downward, showed it;
- silence frames leave the postfilter's whole state alone (the smoothing's
  history, the resynthesis memory, the shaping filter's tail, the gain),
  and the gain's ratio is that of 16-bit samples.

Not done: shaping mode 5 (16 kHz at 12 kbit/s) keeps an error of about 0.4
dB rms in its log magnitude (its tilts depend on more of the LPC than the
two features used), so that type is about 31 dB from Windows, its hardcoded
frames 24; a tone switched on after long silence (`check.py beep`) is 14-26
dB, the gain at its onset (left by the tail of the sound before) not quite
Windows'.

## What the LSP codebook took

The LSP tables were the one part that could not be read off directly. A
block's exponent curve E, read back at every bin, has E^-4 a polynomial of
degree 10 in cos(pi i / n); it splits into a part from the even-numbered
indices and one from the odd ones. When two curves differ in one even index,
their difference (scaled right, which two more curves pin down) has double
roots at the other even fields' values, and a simple root halfway between
the changed field's old and new value. `lsp.py book` gets every field's
middle value from the double roots, every other value from the simple roots,
and refines them all in one fit. Some of Windows' tables turn out not to be
in order; that is how they decode.

## WMA 10 Pro's low bit rate mode (0xc042: 44.1 and 48 kHz)

Turned off for a while (2026-11-07) for Microsoft's patents on frequency
extension, and back on since 2026-11-08, GVG being an educational project.
The 32 kHz scheme (0x20c6) is a different one: its own section follows.

`src/wmapro.c`'s opening comment has the format. How it was read:

- `lbr.py`: the encoder's types, what its streams carry. A block's core stops
  at a bin, and above that (`lbr.core_of` zeroes the codec data bytes, so ours
  gives the core) Windows' output is the core's bins again, band by band.
- `lbr2.py`, `lbr3.py`: a band's source, sign, power and level read from the
  output: where the source is zero so is the band, which finds the source
  exactly. `lbr3.py map` flips each bit of an extended header and says which
  band changes how: that showed each band's record, field by field.
- `lbr4.py`: crafted extended headers. `delta2` and `first2` walk the level
  codes codeword by codeword. Be strict about what counts as in step: the power
  code's two lengths let a stream fall back in step by itself a band later, so
  the band itself has to read back as what was sent, with two different sources
  (a first attempt checking only later bands found a false, tidy code table).
- `lbr5.py`: streams built by hand with chosen block sizes and core tops, and
  `lbr5.py noise` reads the noise table (`gen_lbr_tables.py` writes
  `src/wmapro_lbr_tables.h` from `lbr_measured.json`).
- `lbrparse.py`: the parser in Python. Over everything the encoder wrote, does
  the parse end at the header's last bit? That test settled most of the syntax:
  which of the 3 per-channel bits means what, how narrow the position gets, and
  what a band's width is before any limit.
- `lbr6.py`, `lbr7.py`: ours against Windows on what Windows' encoder writes:
  the signals, block by block where the spectra part, and real music
  (statistics only).

The noise has 1021 values: the widest band (769) from the furthest position
(252). Read through overlapping bands, its values agree to 3e-6 of its rms.

Three things only showed on real or sparse material, each found by that same
parse test: a band at level -140 or below has no more bits at all (tones sit
there, and the level chain isn't held to the floor); a channel with nothing in
it has no fields or bands, and the layout then takes the 00 form; and a frame
whose length field says a whole packet goes on to where the next packet's count
says (the "11896-bit frames" that looked damaged).

Measured against Windows: all 16 types, about 125 dB on noise, gated noise, hiss,
a sweep and the test mix, the limit of comparing 32-bit floats; pure tones 110 to
124 dB; real music (`lbr7.py music`, 25 tracks of 30 s at each of 5 types) a median
of 124.7 dB, the worst track 106.9 dB, one frame of 83,650 off by more than 1e-4.
`lbr7.py fails` parses everything the encoder writes for real music: one header in
28,471 doesn't end on its last bit (a later block, one channel, `00` layout: its
count doesn't fit the bits left, not worked out, and the decoder leaves that block's
top empty). `lbr8.py fuzz` puts damaged streams through ours. The start of the extension in a transform
group is the group's last coefficient even in bands the transform doesn't cover,
and even where the output channel cancels to zero: going by the output channels
looked right for tones and broke everything else.

## WMA 10 Pro's low bit rate mode at 32 kHz (0x20c6)

Decoded by GVG since 2026-11-09 (parked before for patents, until the project
became an educational one). `src/wmapro.c`'s opening comment has the format as
worked out; everything came out of Windows' encoder and decoder, nothing from
specifications or patent text.

What a stream is: the core is the first channel of a mid/side pair (both output
channels the mono), up to a bin near 1000; the subframes' extended headers carry
a settings block in key frames (every tenth), a stereo set per frame (20 bands of
level, decorrelation and phase) and a high band (bins from the core's top to
1984). The stereo is made in a 256-hop complex lapped transform of the mono.

- `lbr9.py`, `lbr10.py`: the first looks (cores made by hand under the encoder's
  headers, which bits move what), and the exact MDST of a frame from its
  neighbours.
- `lbr11.py`: synthetic signals for a corpus of the encoder's headers.
- `lbr12.py`: the oracle. Windows refuses a header only when the bit after its
  parse is 1, so a header must also be refused with a 1 appended (`STRICT`) for
  "accepted" to mean "parsed to its end"; `walk` lists the strings that can
  stand for a stretch of bits (prefix code tables), `try` edits. The encoder
  isn't deterministic (the same signal can give another stream even within one
  process), so set `CACHE=DIR` to keep each signal's first encode.
- `lbr13.py`-`lbr16.py`: streams of key frames made by hand (a random core, chosen
  stereo values): the level, phase and decorrelation gains, the exact
  MDCT/MDST, the mixing equations, the decorrelator's all-pass and its ducking.
- `lbr17.py`: hand-made frames with short blocks. Windows parses a block's
  header differently when the block's core is silent, so made cores have to
  match what the header expects.
- `lbr32.py`: the stereo and high band syntax as a writer and a reader.
- `lbr33.py`: the stereo synthesis as a model (`slot_synthesis4`), which the C
  code follows; `lbr34.py`: the high band fill.
- `lbr35.py`: GVG against Windows: synthetic streams, real music (statistics
  only), and seeking.

Findings that took longest:

- The high band starts at the core's top (one past its last nonzero
  coefficient), not at a fixed bin; its layout code (5 bits) gives 4 to 14 bands
  in units 1, 1, 2, 2, 4, 4, 4, 4, 8... spread from there to 1984. A band's level
  is in dB: rms 10^((level - 278.515) / 20) over a frame-long block. Level 128
  turns the band off (the records aren't read, and trailing bits aren't checked:
  use more than 128 for strict tests). The level-change escape takes 5-bit parts
  while a part is 31, like the core's quantiser step.
- Decorrelation runs 0 to 10; at 10 (no coherence) no phase is sent and the
  phase is 0. The phase is interpolated between frames by the steps as sent
  (-3..4), going round only for more than 4. At a half turn with full coherence
  the left channel's angle is 0/0, taken as 0 (left = 5 x mid, right = -5 x mid).
  Before a stream's first stereo set (frames without a core have none) there are
  no values to come from: the first set's apply at once, no ramp from the
  defaults (2026-11-14: a track opening with three such frames, 85 -> 121 dB).
  The normalising k is capped where the geometric mean of the two channels'
  magnitudes, k ((1 + u)^2 + b^2)^(1/4) ((1 - u)^2 + b^2)^(1/4), reaches 5 (not k
  itself at 5: at a half turn near full coherence k would grow as 1 / u; Windows'
  k 5.0332 at level 1 and 5 at level 0, then through coherence changes; found
  2026-11-14 in the lab with sets held at phase 4, music tracks 70 -> 90 dB).
- Stereo band 19 (1120-2048, the whole high band) has one all-pass link, whose
  output is turned over; bands 17-18 two links; the rest three. The links'
  phases come from the band's centre f (bands 0-3: the centre less 4) in 2048
  bins: pi + K f, pi + 4/3 K f and -K f, with K = 1.2 pi / 2048 exactly (the
  fitted 0.1055 degrees left the decorrelated part 57-109 dB off Windows, worse
  up the bands; exact, 122-126 dB in the lab, 2026-11-14).
- The stereo pass runs on the same block grid as the envelope sets (2026-11-13):
  each block of 256 or 128 is analysed and synthesised with its own WMA Pro
  window (a block of 256 between blocks of 256 is a slot of the earlier model),
  with its frame's parameters (by the group rule below; for whole frames the slot
  it starts in), and the all-pass takes a step per block. Found with a lab of real headers and cores of my own, stereo sets
  rewritten to constant values: with no decorrelation the left and right then
  match Windows to 126 dB at blocks of 128 (32 dB on the slot grid). A block of
  128 steps the 256 bins' all-pass like any block (2026-11-13): its spectrum X
  goes in spread to 256 bins, bin k on the even bin 2k times sqrt 2 and the odd
  bin 2k + 1 midway, (X[k] + X[k + 1]) / sqrt 2; its decorrelated bin k is
  sqrt 2 (D[2k] + D[2k + 1]), ducked per band against its own bins. Found in the
  lab (frames 40-55 of a test stream, constant stereo: the side is the
  decorrelated part alone) by solving the first short block's coefficients from
  Windows' output with its short cores silent (pair sums, 30-43 dB per band),
  then with the short cores 18 dB louder than what comes before (no ducking
  inside them) by regressing the next block's isolated first half on the model's
  parts: the input's bin k + 1 came in at a third of bin k. Through, between and
  after short blocks the lab now matches Windows to 60-66 dB (4.7-17 dB before).
  An earlier lab (frames 30-45) put the short blocks in the decorrelator's
  start-up, where Windows already has state from samples before the first output
  and GVG starts from zero: its verdicts on transient models were unreliable.
- That lab's sets were the same in every band and frame, which hid two more
  rules (found 2026-11-13 with the same lab and sets varying by band, by frame
  or both; music near 128 blocks had been 17-38 dB):
  - A frame's parameters are reached in block counts, not time: the i-th
    block of a grid of c blocks sits at i + 1/2, each grid is cut at c / 2, and
    frame f's values are reached over the span from frame f-1's cut to its own,
    a block's weight its place in that span (so (i + 1/2) / count over the
    second half of the grid before and the first half of its own; an odd grid's
    middle block, on the cut, takes its own frame's values). Whole frames: their
    8 slots as before; around 128s spans of 9 or 10 blocks that end earlier or
    later than the slots would. (Measured with no decorrelation, where side /
    mid is the level factor u at each block; the odd grids on music, where it
    took tracks from 40-60 dB to 72-90.)
  - A 128 block's bin k takes the band of the 256 bin 2k + 1 (bins 0 and 1:
    bands 1 and 3; above, the same as 2k): its coherent gain, mix and ducking.
    Its coherent bins C[k] (not X) go into the all-pass spread to 256 bins, the
    even bin sqrt 2 C[k], the odd (C[k] + C[k + 1]) / sqrt 2.
  With both, the lab with sets varying by band and frame matches Windows through
  the short blocks as elsewhere (mid 74-77 dB, side 62-68; 15-35 before).
- The absolute level's codes past five 1s (2026-11-12, hand-made key frames,
  each code's length checked by the next band's level): 1 s for 6, 00 s 7, 0100 s
  8, 011 s 9, 01010 s 10, 010110 s 11, 010111 and 5 bits v and s for 12 + v (not
  4 bits and a sign, which misread every set with a level of 6 or more).
- A frame's high band is an optional full set (a 0 when there is none), then a
  4-bit envelope field (0: none). After a frame with short blocks, or one whose
  high band is only an envelope set (the "second form"), the next frame must
  carry an envelope set. Fields 1-3 (walked 2026-11-11 by bit flips and
  hand-made streams; tables in lbr_measured.json env32_*): 2 and 3 take 3 bits
  moving the set's first bin from where the last set had it (128 at a key frame;
  odd values 1 +, 3 -, 5 +2x, 7 -2x of 2 for field 2, of 8 for field 3; even
  values not worked out); the level X (5 bits, 3 dB; 31 takes 3 more); a code
  per block after the first (0: every band has a point, 11: some, 10 and a level
  X': a segment starts there); the start values of bands 1-5 over the band
  below (5 a segment) and the full blocks' cells (runs of ones then a last
  value, one run over all of them; the start values' code has an escape,
  10101011, for long runs: the run past the table's in 4-bit parts summed while
  15, then an index in 3-bit parts summed while 7; the cells' longest code,
  10100111001001111, is 16 ones with no last value, the run going on in the next
  code: run past the region's end it sets only ones' signs and adds no sign bit,
  found 2026-11-12 from Windows' levels); the partial blocks' points
  (runs of bands without a point then its size, one run over all of them); the
  signs (a region whose last code runs past its end sets the first signs from
  the values beyond and shortens the rest); a 0 and per band a record (noise
  bit, power code for core bands, sign bit, 6-bit position). Levels: each band's
  points form one line (in time, across segments), held after the last.
- The blocks: the slot transform follows the core's subframes (a subframe of
  256 or more is cut into blocks of 256, one of 128 is a block of its own,
  windows sloping over the smaller neighbour as WMA Pro's). A set shapes the
  blocks whose centres fall from its frame's slot -1 centre to slot 7's and that
  no frame-domain set of its frame or the frame before covers: a whole frame's
  full set covers its block, a split frame's its last subframe (F/n up), and any
  subframe before the last may carry a set of its own for itself (the full set's
  body without its 1, 0: after the settings and stereo flags in the frame's
  first header, after the stereo flag in a later subframe that carries the
  frame's first header, from bit 0 after that; the last header's full set then
  is a 1 and the body). Fields 8-15 give the blocks themselves, then a 3-bit
  field (1-3 and its shift bits): 10 and it, all of them; 1100 and 3 bits v,
  those after the v-th (counting slot -1's as the 0th); 1101 and v, those up to
  it; 1110 and a bit per block after the 0th, those set; 1111 the same and the
  0th. In each such block the bins from the first bin to 31/32 (6 bands, units
  1, 1, 2, 2, 4, 4; a 128 block at half the bins) are replaced, before the
  stereo: the core from the same block's bins by the position rule below, or the noise
  from 4 pos on by the band's widths in the set's earlier blocks, at rms
  10^(3 level / 20) / 32768; bins above are cleared. Levels between points in
  time go by the blocks' places in the grid, counted (not by time: 2026-11-13, a 256
  after two 128s sits halfway between its neighbours' points). The first bin's state: a key frame's settings
  block codes it (from its bit 75: 128 + 2v, see wmapro.c's l32_key_bin; the
  code 01 11 u is v = -15 + 2u, found 2026-11-13 when a key frame went back to
  128 where the encoder had 110), and each shift of fields 2 and 3 moves it for
  good. A key frame whose first header holds the settings alone (a split key
  frame) leaves the next header its flag: a 0 and a set of that subframe's own.
- A split frame's last header: a 1, then the stereo set's 6-bit field, which
  with the bits after the set counts the frame's subframes of 128: 000011 none,
  000010 two (and a 0 after the set), 000001 1 four (a 0 after), 000001 0 six
  (two 0s after; one frame of six seen, none of more).
- A last subframe without a core (no coefficients sent) has no full-set flag:
  its envelope field follows the flags or the stereo set directly (2026-11-13,
  gated noise: the "field 3 even codes", fields 4/5 and most unreadable sets
  there were this one-bit misreading). A key frame's stereo flag sits right
  after its settings block (75 bits, the start-bin code, 8 bits); a 0 there is
  a key frame without a stereo set. Field 2's code 0 is no shift (key frames).
- Field 5 (seen where the core reaches 9 kHz and more): 6 bits v, a flag (no
  effect seen), a 2-bit field 1-3 read as usual (2 and 3 with their shift bits),
  then a set of 4 + v bands (v 0-2 seen): the usual units, the first 4 + v of
  them, spread over the whole span from the first bin to 31/32. The band count
  stays for later sets of any field until the next key frame (6 there). Found
  with tilted noise (full band, quieter above 9-13 kHz): such frames then match
  Windows to 100-110 dB.
- The stereo half turn: the left channel's angle is atan2's, also where px < 0
  (a half turn with the left channel the quieter: both channels a half turn
  round against taking it as 0, which only the true 0/0 of level 0 is).
- An envelope band's copy position, as 44.1/48 kHz's: its range is the first
  bin + 1 less the band's width, in the bins of the set's first block (a 128's
  or a 256's); over a range above 64 the position goes by ((2 pos + 1) range +
  63) >> 7, else it is the bin itself (at most range - 1), and it is read in
  just enough bits for the range (6 at most; noise positions always 6). The
  result doubles in a 256 block and halves (down) in a 128. Found on music whose
  first bin field 3's shifts pushed to 94-100 (2026-11-13): sets starting with a
  128 have ranges of 27 for their top two bands, 5 bits; read as 6, their bands
  had copies past the core and noise where Windows copies (-3 dB), and the sets
  only ended on the header's last bit if a record was shortened by hand.
- The full set's band edges: a step per unit in 16-bit fixed point, truncated
  (the last band to 31/32), so an edge whose share of the span is whole falls a
  bin short when the step isn't (9-band sets: span divisible by 3, not 30): the
  band after it starts a bin lower, so with exact edges its copy or noise sat a
  bin off (2026-11-13: 41 of 2199 bands on four tracks, 0-30 dB, now 61-120).
  Any 11 bits or more give the same edges.
- The full set's copy positions follow the same range rule: the range is the
  core's top + 1 less the band's width, in the block's bins (a 128's in a
  256's, the source then halved); over 64 the rule ((2 pos + 1) range + 64)
  >> 7, else the bin itself; the bits for the range where the set is read (its
  subframe). Seen on music: 5-band sets in 1024 subframes, wide top bands with
  ranges of 53-62 (10-13 dB, then 34-38), and a 128 subframe that only fits
  with its range in a 256's bins.
- A split frame with sets of its own subframes and no full set (its last header
  ends after the full-set flag): the last full set fills none of its subframes;
  those without a set of their own stay empty above the core (2026-11-13: a mono
  track's [1024, 1024] frame 35 -> 90 dB; two others' high bands 29 -> 70-74).
- The full set's level changes: the table had no codes for -31 and -32, the
  one gap in the code tree (111111101110); 1111111011100 is -31 (frame 117 of a
  test stream, 0 to 63-76 dB against Windows), so 1111111011101 is -32.

Measured (`lbr35.py`): frames of one block with a full high band set match
Windows to 59-66 dB on stereo test signals (122 dB on a mono one, the high band to
116 dB). Envelope sets read as above match Windows in their slots to 106-126 dB
(hand-made streams and sp13's real frames, split frames included; on music 97%
of the sets read to their header's last bit and the levels match to 0.1 of a
step). On six encodes of 12 s of noise sent as one channel (left = right), all
1090 envelope sets read to their header's last bit and the whole comes to 68 dB
below the high band and 59 dB in it (2026-11-12; 38 and 11 before the cells' 16
ones, the six 128s and the -31 level). On real music (8 tracks of 20 s) the whole
came to 42.1 dB on 2026-11-13 (16.8 before the envelope sets, 28.8 before the level
escape, 33.3 before the block grid, 39.8 before the short blocks' all-pass). On 30
tracks of 20 s (same encodes for each build) it is 101.6 dB, 114.8 below bin 940
and 83.4 above (2026-11-14; 37.7 with the half-turn fix, 40.7 after the high band's
edges, positions and key frames, 51.0 after the parameter groups and 128 bands,
78.3 after the empty subframes, 79.5 after the envelope level counts, 92.3 after
the k cap and the exact link phases, 101.6 after the first stereo set at once). Note `wmaprolib.frames` lost a frame whose length field
straddled two packets until 2026-11-12, which shifted the numbering of every
analysis after it. After a seek, the output
matches the decode from the start within 6 frames (106 dB on music) and to 150 dB
by the 12 frames the decoder asks to decode before the target.

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `lbr14.py` | the 32 kHz low bit rate mode: an exact MDCT and MDST pair to model the stereo synthesis with |
| `lbr15.py` | the 32 kHz low bit rate mode: the decorrelator seen through steady sinusoids, as a complex gain per frequency |
| `voice/vaw.py`, `voice/vawx.py` | AW pulse frames: the bit layout, checked on the encoder's streams, and crafted frames for the probes |
| `voice/vawp.py` | AW frames after near-silent ones: Windows' excitation, worked back from its output |
| `voice/vexc.py` | the excitation checked through silence frames, whose output is the synthesis alone |
| `voice/vwien.py`, `voice/vwmodel.py` | the shaping (Wiener) filter: fitted on hardcoded frames, and a model of it from the LPC |
| `voice/vdata.py`, `voice/vopt.py` | where the Voice probes keep their measurements (`voice/data`), and a small minimizer |

The Voice measurements are in `voice/data`. `voice/tables.py` builds `src/wmavoice_tab.h` from them.

| Files | What they hold |
| ----- | -------------- |
| `lsp10i_*.json`, `lsp10r_*.json`, `stage0_rest0.json` | the 10-LSP codebooks: independent and residual mode |
| `lsp16i*.json`, `lsp16r_*.json`, `lsp_def_offset.json` | the 16-LSP codebooks, and the mean |
| `gain_*.json`, `gains16_bg.json`, `gc_readout16.json`, `gp_readout16.json` | the gains |
| `ipol1_gn_9f0.json`, `ipol2_gn_8.json` | the two pitch interpolation filters |
| `seq_silence.json`, `seq_silence2.json` | the comfort-noise sequence |
| `wiener_*.json`, `mode_shape2.json` | the shaping filter's data and its curves |

Some of these are earlier passes, kept as a record. Each script's opening comment says what it reads and writes.

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
