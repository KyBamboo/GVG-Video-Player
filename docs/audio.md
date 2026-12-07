# 🔊 Audio decoders

[🏠 README](../README.md) · [📚 All docs](README.md)

Every sound format GVG decodes with its own code, and how each one was checked.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## AAC

- **Our own AAC decoder** (AAC-LC and HE-AAC in MP4, Matroska, AVI, FLV and transport streams, 7.35-96 kHz, mono to 7.1): Huffman
  spectral data, scale factors, M/S and intensity stereo, noise
  substitution, pulse data, TNS, and the long/start/short/stop filterbank
  with sine and KBD windows (IMDCT through an FFT). Encoder priming is
  trimmed from the edit list, and seeks decode one frame of pre-roll so the
  overlap is right. It matches Media Foundation to 127 dB SNR (float
  rounding) on 512 phone videos and on 44.1/48 kHz mono, stereo and 5.1
  test streams, and runs several hundred times faster than real time.
  HE-AAC is ours too (`src/sbr.c`, `src/ps.c`): SBR, signalled or found in
  the stream, over cores of 8 to 48 kHz (out at twice the core rate, or at
  the core rate where a stream signals downsampled SBR), and parametric
  stereo (HE-AAC v2, baseline as its profile has it), written from the standard, with their
  Huffman codes and tables and the points where Windows' decoder goes its
  own way measured through that decoder as a black box (`tools/aacprobe`).
  On ISO's HE-AAC conformance streams (ISO/IEC 14496-26, fetched for
  testing and not included; `tools/aacprobe/iso_check.py`) it matches ISO's
  reference decoder to 101-130 dB on all 71 streams:
  parametric stereo with fine-resolution IID to 119-125 dB, downsampled SBR
  (which Windows doesn't do) to 115-127 dB, and SBR at 64-96 kHz out (where
  Windows plays the core alone) to 103-127 dB. Where Windows departs from
  the standard, GVG keeps to the standard as ISO's decoder does: Windows has
  4 for the 1 of 1 + E_curr in its gains, and where a strongly tonal low
  band makes the prediction nearly singular its predictor goes its own way.
  With Windows' 4 set for the comparison, random SBR streams (every core
  rate, mono and stereo, coupled or not) match Windows to 68-116 dB
  (medians 80-116) without inverse filtering and 50-85 dB with it.
  Parametric stereo matches Windows above 344 Hz (64-120 dB); in the lowest
  QMF band its decorrelation is not matched yet (13-42 dB there).

## MP3 (and MP2, MP1)

- **Our own MP3 decoder** (MPEG-1, 2 and 2.5 Layer III in .mp3 files, and
  in MP4, Matroska, AVI, FLV and MPEG program and transport streams): the
  bit reservoir, MPEG-1 and LSF scale factors, Huffman spectral data, M/S
  and intensity stereo, short/mixed block reordering, alias reduction, the
  IMDCT with all four window shapes and the polyphase synthesis (through a
  fast 32-point DCT, SSE windowing). Opening indexes every frame (after
  ID3v2 tags, resynchronising over junk), which makes durations and
  seeking exact for VBR too; seeks decode just the frames the bit
  reservoir reaches back into. The decoder delay is trimmed and, with a
  LAME header, the encoder delay and padding (gapless). Frames that refer
  to data lost in a gap of the stream decode as silence rather than noise,
  and a damaged granule is decoded only as far as its own bits go. On a
  1,689-file music library (MPEG-1, 2 and 2.5; CBR, VBR; M/S and intensity
  stereo), 1,569 of the 1,577 intact files match Media Foundation's 16-bit
  output within 2/32768 everywhere. Of the other eight, two differ by one
  sample, one has junk at its start that Media Foundation syncs to
  differently, and five differ in a few intensity-stereo granules. It
  decodes about 600 times faster than real time (Media Foundation: about
  400). **Layers I and II** (MP1/MP2, the audio of MPEG-1 video and DVB
  broadcasts) share its synthesis filterbank: the bit allocation tables
  chosen by bitrate and sample rate (and the LSF one), grouped 3-, 5- and
  9-level samples, scale factors and joint stereo. Layer II from MPEG-1
  program streams matches Media Foundation's MP2 decoder to 138 dB (float
  rounding), in .mpg files and raw .mp2, also after seeking.

## FLAC

- **Our own FLAC decoder** (native .flac, and in Matroska and MP4, 4-32 bits, 1-8 channels, any
  sample rate): CONSTANT, VERBATIM, FIXED and LPC subframes (orders up to
  32, unrolled loops for the common ones), wasted bits, partitioned Rice
  residuals with escapes, left/side, side/right and mid/side stereo, and
  both CRCs on every frame. Seeking uses the seek table and bisection and
  lands on the frame holding the target; an ID3v2 tag in front and an
  unknown length are handled. Damaged frames become silence of the same
  length and frames lost to a gap are filled with silence, so the timeline
  holds. It is lossless and bit-exact: identical to Media Foundation on
  Windows' own encoder's output (8-96 kHz, mono to 5.1, 16 and 24 bits),
  and identical to the source on streams from a test encoder that uses
  every coding tool at random (including 4-, 8-, 12-, 17-, 20-, 31- and
  32-bit samples, 3-8 channels, variable and odd block sizes and every
  header coding). About 900 times faster than real time for 16-bit
  stereo (Media Foundation: about 650).

## Opus

- **Our own Opus decoder** (Ogg Opus files, [chained](containers.md#chained-ogg) ones too, and in Matroska/WebM, MP4 and FLV;
  mono and stereo, every mode):
  our Ogg reader (page CRCs, resynchronisation, lost-page detection,
  bisection seeking), the Opus packet layer (all four ways of packing
  frames, padding) and the range decoder, then
  - SILK in the reference decoder's fixed-point arithmetic: side
    information, shell-coded pulses, line spectral frequencies to
    prediction filters, long- and short-term synthesis, stereo unmixing and
    the resampler to 48 kHz; empty (DTX) and lost frames get SILK's
    packet-loss concealment and comfort noise;
  - CELT as the reference's float decoder does it: coarse and fine band
    energies, the bit allocation, pyramid vector quantised band shapes with
    their splitting, stereo, time-frequency changes and folding,
    anti-collapse, the inverse MDCT (a mixed-radix FFT), the pitch
    post-filter and de-emphasis;
  - hybrid frames (SILK below 8 kHz, CELT above), and the switches between
    modes with their redundant CELT frames and cross-fades.

  Timestamps come from the pages' granule positions, with the pre-skip
  counted from the stream's first sample and the end trimmed to the last
  page; seeks decode 80 ms of pre-roll. Checked against Media Foundation's
  Opus decoder (libopus 1.3): SILK is bit-exact on 13 voice messages (SILK
  wideband, 1 and 6 frames per packet, with DTX, whole length) and on
  generated narrow/medium/wideband, mono and stereo, 10-60 ms and in-band
  FEC streams; CELT (2.5-20 ms frames, wide to full band, mono and stereo,
  up to 510 kbit/s) and hybrid streams match to float rounding (141-148 dB
  SNR), also after seeking. Only Media Foundation's first packet is out of
  step (see `--compare`). Lost CELT frames are concealed with the
  reference's noise-based method; its pitch-based one is not implemented.
  About 1,200 times faster than real time for SILK, 500 for CELT stereo
  (Media Foundation: about 15-90).

## Vorbis

- **Our own Vorbis decoder** (Ogg Vorbis, [chained](containers.md#chained-ogg) files too, and in Matroska/WebM; 1-8 channels): codebooks
  (canonical Huffman codes through a lookup table and a tree, lattice and
  listed VQ), floor 1 and the old LSP floor 0, residues 0, 1 and 2, square
  polar channel coupling, the inverse MDCT (through an FFT) with Vorbis's
  power-sine windows for mixed block sizes, and the overlap-add. The same
  Ogg layer places packets by granule position (streams that start before
  0 are trimmed, as the specification asks), fills lost pages with silence
  and seeks with a block of pre-roll. Layouts of 3 to 8 channels come out
  in WAVE speaker order. On 18 real files (mono and stereo, 44.1 and 48
  kHz) every sample is within 1/32768 of Media Foundation's 16-bit output,
  also after seeking; about 1,200 times faster than real time (Media
  Foundation: about 80).

## AC-3 and E-AC-3

- **Our own AC-3 and E-AC-3 decoder** (Dolby Digital and Dolby Digital
  Plus), written from the ATSC A/52 specification: raw .ac3, .eac3 and .ec3
  files, AC-3 and E-AC-3 tracks in MP4, Matroska, FLV and MPEG program and
  transport streams, and AC-3 in AVI. It covers the
  exponent strategies, the parametric bit allocation in the specification's
  integer arithmetic, grouped mantissas with dither, coupling with phase
  flags, rematrixing, the 512- and 256-point IMDCT with the KBD window,
  dynamic range and heavy compression, and the frame CRCs. For E-AC-3 it
  adds frame-level strategies, spectral extension, the adaptive hybrid
  transform (vector and gain-adaptive quantisation, the 6-point DCT),
  transient pre-noise processing, and dependent substreams for 7.1. Levels
  follow Windows' decoder: dialogue at -20 dBFS, with the stream's heavy
  compression (applied as A/52 defines it; Windows' own curve for those
  words differs by up to 0.35 dB). Each access unit comes out one unit
  late, because pre-noise processing reworks it once the next one is
  decoded. Raw files are indexed on opening, which gives exact durations
  and seeking and resynchronises over damage; damaged frames become
  silence.

  It was checked against Windows' Dolby decoder on nine AC-3 and E-AC-3
  streams and on AC-3 from Windows' own encoder and MP4 muxer. The streams
  cover 2.0, 2.1 and 5.1, coupling, rematrixing, short blocks, mono with
  AHT, 5.1 with AHT, SPX and pre-noise processing, and 7.1 (an AC-3 5.1
  core with an E-AC-3 dependent substream, all eight channels in Windows'
  places; Windows' own file readers give only its 5.1 core). Ours is the
  same signal 32 samples earlier, at 26-37 dB SNR. The remaining difference is
  dither, plus spectral extension's noise: both are random, so no two
  decoders share them. Raw, MP4 and Matroska (laced or not) decode to
  identical bytes. Speed is about 280 times real time for 5.1 and 680 for
  stereo (Media Foundation: 140-260). Not done: enhanced coupling (such
  frames are muted; few streams use it). Untested for want of samples: the
  reduced sample rates.

## DTS

- **Our own DTS decoder**, for the core of DTS Coherent Acoustics (`src/dts.c`),
  from ETSI TS 102 114: up to 5.1 channels, ADPCM, high-frequency VQ, joint
  intensity and sum/difference coding, both filter banks. It reads DVD's
  sub-streams in program streams; in transport streams Blu-ray's types (with the
  core of DTS-HD), ATSC's, and DVB's private data; Matroska's `A_DTS`, MP4's
  `dtsc`, `dtsh` and `dtsl`, and AVI's. Windows has no DTS decoder at all, so these files
  played only as far as their video before.
  The spec leaves out two code books its decoder can't do without ("Due to its
  extensive size, this table is not included here"). They were measured: hand-built
  frames selecting every entry went through a third-party decoder (a libavcodec
  binary) as a black box, as WMA's tables came from Windows'. Nothing of it was read
  but its output, and none of it is here. Measuring twice at different levels gave
  the same numbers, and the spec's one printed example agrees. The sweep also settled
  two print errors in the spec's code tables.
  On real streams with reference output (FFmpeg's test data), 5.1 core streams match
  at 129-133 dB per channel and a real transport stream stays within 1/32768 of its
  16-bit reference on all 129,536 frames. Random streams through every path of the
  format stay within 24/2^23 of the black box. After a seek, the output equals the
  decode from the start, once a frame of warm-up is past. No DTS disc or encoder's
  file beyond those test streams has been tried, and nobody has listened to it yet.
  Two rare things no real stream here settles follow the spec where the
  black box differs: the perfect-reconstruction filter (at -70 dB) and LFE at 128x (at
  -36 dB). Extensions aren't read: 6.1 and 7.1 play as their 5.1 core, 96 kHz as 48 kHz,
  DTS-HD Master Audio as its lossy core, and a stream with no core doesn't play.
  Termination frames with a partial subsubframe come out as silence, dialogue
  normalisation and dynamic range aren't applied, and raw `.dts` files and DTS in WAV
  aren't connected. See `tools/dtsprobe`.

## WMA

- **Our own WMA decoder** (WMA 2, "Windows Media Audio Standard": the WMA of
  nearly every .wma file, and WMA 1 before it; in AVI too) and **ASF reader**. Microsoft
  never published the format, so it was worked out from Windows' own WMA
  decoder as a black box: crafted superframes went in, and its output, read
  back with a forward MDCT, showed what each part of the format does. The
  code tables were walked out of it codeword by codeword the same way (their
  Kraft sums come out exactly 1). Nothing was disassembled and no other
  decoder's code was used; the probes that measured it all are in
  `tools/wmaprobe`, and run again they rebuild `src/wma_tables.h` as it is.
  It covers superframes and the bit reservoir, block sizes from 2048 down to
  128 samples with their windows, exponents and their reuse (in AAC's scale
  factor code, or as ten line spectral pairs, which Windows' encoder uses at
  16 kHz and below), the three pairs of run/level code tables, mid/side
  stereo, and noise coding at low bit rates: high bands filled with noise at
  coded levels, and a little noise under the coded coefficients. Windows'
  noise is triangular; ours has the same distribution and level but its own
  sequence. It also drops what Windows drops at the start (the first frame,
  and the encoder's empty priming frame) and times the output as Windows
  does. The ASF reader handles the header objects, packets with single,
  multiple and compressed payloads, media objects split over packets, and
  audio spread (an error correction that scatters a stream's chunks over
  several packets; put back in order, which Media Foundation's ASF reader
  doesn't do). Seeking bisects on object times and places the output to the
  sample from the superframes' frame counts. On a real music library (319
  files, 44.1 kHz stereo at 64-192 kbit/s) every sample is within 2.2e-6 of
  Windows' float output (124 dB SNR or better), on the same timeline, and
  also after seeking. On a noise-coded file (32 kHz, 32 kbit/s) the waveform
  matches below the noise bands, and in them the energy is within 0.1 dB.
  Files from Windows' encoder (8-48 kHz, mono and stereo, 5-128 kbit/s)
  match likewise: within float rounding without noise coding, and in
  noise-band energy within 0.5 dB with it. LSP exponents match to 90-100 dB
  (the codebook is measured to about 1e-6), also after seeking. WMA 1
  (format 0x160; Windows can only decode it now) was worked out the same
  way, against the same decoder. It has a frame per packet, a 5-bit first
  exponent, its own band edges (rounded to the bin, with an empty last band
  at 24 kHz), coefficients from bin 3, a different scale, a byte-aligned
  second channel and its own noise rules by rate. On real files, 44.1 kHz
  stereo matches Windows to 127 dB; 22.05 kHz LSP stereo with audio spread to 93
  dB, also after seeking; 16 kHz LSP mono with noise coding scores against
  Windows exactly as against our own decoder with another noise seed, band
  by band, and the noise bands' energy is within 0.15 dB. Crafted streams at
  8-48 kHz check the rules. WMA 1 with superframes or block switching (not
  seen in real files) goes to Media Foundation.

## WMA Pro

- **Our own WMA Pro decoder** ("Windows Media Audio Professional", WMA 9 and
  10 Pro: 1 to 8 channels, 16 or 24 bits, up to 192 kHz), worked out the
  same way, against the same decoder, with Windows' own WMA encoder making
  real streams to check against. Every one of its seven codes (run/level,
  scale factor and vector codes) was walked out of the decoder codeword by
  codeword, and every rule measured: the packets and the frames that run
  across them, subframe layouts, mid/side and rotation matrices (Windows
  rounds them to 1/256), the default matrices of 3 to 8 channels, the LFE's
  cutoff near 440 Hz, the post-processing matrix (which Windows applies,
  blending it from frame to frame), and where the output starts and ends;
  `tools/wmaprobe` measures it all again and rebuilds `src/wmapro_tables.h`.
  It matches Windows' float output to 122-129 dB on real music through
  Windows' encoder (20 tracks at three bit rates, 124 dB or better), on
  crafted streams at every encode option, 8-192 kHz, 1-8 channels and any
  subframe layout, and on a test signal at 125 of the 130 standard types the
  encoder offers (44.1-96 kHz, 2, 6 and 8 channels, 16 and 24 bits, 128-768
  kbit/s), on the same timeline and also after seeking. In the other 5 the
  test signal's sharp transients made the encoder use, for one or two
  frames, a subframe mode not worked out (never seen in the real music):
  such a frame comes out as silence. WMA 10 Pro's low bit rate mode is ours
  too at 44.1 and 48 kHz (16 of the encoder's 18 types, 48-96 kbit/s in
  stereo) and at 32 kHz (the other 2, below). In the first the
  subframes' extended headers rebuild the top of the spectrum from copies of
  the core and a noise table, with the codes, the noise and the rules read out
  of Windows' decoder as a black box. Against Windows that came to about 125
  dB on noise, sweeps and a test mix, 110-124 dB on pure tones, and a median of
  124.7 dB on real music (125 tracks across 5 types; the worst 106.9 dB, from
  the one frame in 83,650 that differs by more than 1e-4). The 32 kHz types
  (32 kbit/s, codec data 0x20c6) work differently: a mono core, a high band
  copied up from it, and stereo made from the mono (per band a level,
  coherence and phase, applied in a 256-hop lapped transform through all-pass
  decorrelators), read out of Windows' encoder and decoder the same way.
  Frames of one frame-long block with a plain high band match Windows to
  59-66 dB on stereo test signals (122 dB on a mono one). Near transients the
  encoder sends the high band as envelope sets over the frame's slots: those
  are read too, and match Windows in their slots to 106-126 dB (the rarer values
  of the envelope field aren't worked out; such frames keep the last full set).
  On real music (30 tracks of 20 s) the whole comes to 101.6 dB: 114.8 below
  bin 940, 83.4 above (`tools/wmaprobe` has the steps that got it there). Seeking decodes from the key frame before (the
  stereo is sent as changes between key frames).

## WMA Lossless

- **Our own WMA Lossless decoder** (WMA 9 Lossless: 1 to 8 channels, 16 to
  24 bits, up to 192 kHz), worked out the same way. Windows' encoder makes
  lossless streams (its quality-100 mode), which must decode back to their
  input, and frames built bit by bit show the rest: the residue code and its
  running average, cascades of sign-sign LMS filters and their update speed
  around transients, the multichannel LMS, mid/side, the fixed filter, the
  quantiser step, LPC (which Windows, in a later subframe, runs over the
  frame's first samples rather than the subframe's), raw PCM, and 32-bit
  arithmetic that wraps as Windows' does. Every stream Windows' encoder
  makes in its eight formats (44.1-96 kHz, stereo and 5.1, 16 and 24 bits)
  decodes back to its input, as do real files written by Windows' ASF
  writer, compared with Media Foundation from the start and after seeking,
  and 180 random streams built with every feature Windows decodes match it
  sample for sample. Windows decodes no arithmetic coding, no frame lengths
  and no subframe layouts that differ between channels; neither does GVG.

## WMA Voice

- **Our own WMA Voice decoder** (WMA 9 Voice, format 0x000a: the speech
  codec, mono at 8 to 22.05 kHz and 4 to 20 kbit/s), worked out the same
  way, against Windows' Voice decoder, with its Voice encoder making real
  streams. It is a CELP codec: superframes of three 160-sample frames that
  run across packets, LSPs coded per frame or per superframe (10 or 16 of
  them, in vector stages, interpolated, with residuals), comfort noise,
  hardcoded excitation, pulse codebooks with pitch prediction (fractional
  pitches through two interpolation filters, measured tap by tap), the
  pulse-train AW frames of the 5 kbit/s type, predicted gains, and a
  postfilter that smooths the excitation at the pitch, resynthesizes it,
  shapes it with a filter made from the LPC spectrum and follows the
  synthesis' level. Every table was measured: frames whose output is a pure
  synthesis (comfort noise) read back the LSPs, gains and the synthesis
  state that the frames before them left, which pins down the excitation
  sample by sample. A Voice decoder can't match exactly (a floating-point
  postfilter), and it isn't meant to: on speech-like test signals through
  Windows' encoder it follows Windows' output to 38-44 dB at six of the
  seven types, both postfilter layouts and every frame type included; at 16
  kHz and 12 kbit/s (whose shaping mode is modelled less closely) to 31 dB.
  Seeking decodes three superframes ahead.

## Uncompressed audio (WAV, AIFF and more)

- **Our own uncompressed audio** (`src/pcm.c`). WAV files with integers of 8
  to 32 bits (12 and 20 in their containers, 24 in 32), 32 and 64-bit float,
  A-law and mu-law, and WAVE_FORMAT_EXTENSIBLE's speaker maps; RIFX, RF64/BW64
  and Wave64 for big-endian and past 4 GB; AIFF, AIFC and AU, which Windows
  can't open at all. A recorder's unfinished file (sizes of 0 or all ones, or
  past the end) plays up to where it stops, and chunks may come in any order.
  PCM tracks in Matroska, MP4/MOV (`sowt`, `twos`, `raw `, `NONE`, `in24`, `in32`, `fl32`,
  `fl64`, `lpcm`, `ipcm`, `fpcm`, `ulaw`, `alaw`, read by the chunk rather than
  by the frame), ASF, AVI, FLV (G.711 too) and MXF (A-law and D-10's AES3 too). In MPEG streams: DVD-Video's LPCM in private stream 1
  (16, 20 and 24 bits, up to 8 channels) and Blu-ray's in transport streams (16
  to 24 bits, up to 7.1, 48 to 192 kHz).
  Every layout is checked sample by sample against what a generator put in, from
  the start and from a seek (`tools/pcmprobe`, which also lists what Windows does
  with each). Where Windows opens the same file ours is identical, apart from
  where Windows misreads it (24 bits in 32-bit containers, big-endian tracks) and
  from its own scaling at 32 bits, 2^-23 at most. Of 185 real WAV, AIFF and AU
  files found on this machine, 140 match Windows exactly, 3 differ by that
  scaling, 41 Windows can't open, and 1 is MS ADPCM, which isn't ours.
  Two things no decoder here could confirm, as Windows has no answer and no real
  disc has been tried: DVD's 20 and 24-bit groups, which follow public
  descriptions of the format, and Blu-ray's channel order and the empty sample it
  stores with odd channel counts, which follow what is generally known of it, as
  no specification is public. Windows hands those samples on as stored, so for 5.1
  and 7.1 ours deliberately differs from it. DVD's emphasis, mute and dynamic range
  flags are ignored, a seek in a Matroska file can land up to a millisecond off
  (its timestamps are whole milliseconds), and though the audio output takes every
  format in the test scenarios, nobody has listened to them yet. Not ours: ADPCM and other
  compressed audio in WAV, DVD-Audio's LPCM and MLP, SMPTE 302M in transport
  streams, and over 8 channels.

## DV's sound

- **DV's own sound** (`src/dv.c`), from the DIF blocks of raw DV files, type-1 AVIs, QuickTime's `dvca`
  tracks and MXF: 48, 44.1 and 32 kHz 16-bit, and 32 kHz 12-bit nonlinear. DVCPRO50's four channels and
  DVCPRO HD's eight come as pairs, a track each. [The DV section](video.md#dv) says how it was checked.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
