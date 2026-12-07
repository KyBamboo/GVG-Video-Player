# 🔊 aacprobe: how GVG's HE-AAC decoder was checked and measured

- 🎯 **For:** `src/sbr.c` and `src/ps.c` (HE-AAC's SBR and parametric stereo) and their tables
- ⚖️ **Checked against:** Windows' AAC decoder as a black box, and ISO's HE-AAC conformance streams
- 🧰 **Needs:** Python 3 with numpy, and `build.bat` run first
- ▶️ **Try:** `py -3.11 tools\aacprobe\sbr_check.py 20 --no-invf`, from the project's top folder

GVG decodes HE-AAC itself: SBR (`src/sbr.c`, `src/sbr_tables.h`) and
parametric stereo (`src/ps.c`, `src/ps_tables.h`) on top of its AAC-LC
decoder (`src/aac.c`). Their processing follows the standard (ISO/IEC
14496-3); its tables, and the points where Windows' decoder does a thing
its own way, were taken from Windows' AAC decoder used as a black box: these
scripts build HE-AAC streams bit by bit, have Windows decode them, and
compare what comes out with GVG's decoder run on the same access units.
Nothing of Windows' decoder is disassembled or looked into, and no other
decoder's code was used.

## How a probe works

`build.bat` builds `build\aacoracle.dll` (`aacoracle.c`), which hands raw
access units, with an AudioSpecificConfig, to Windows' AAC decoder (its
Media Foundation transform, which decodes HE-AAC v1 and v2) and returns its
float output, and `build\aactest.dll` (`aactest.c`), GVG's decoder built with
`SBR_PROBES`: hooks through which a script gives it code tables and gain
constants to try. `aaclib.py` holds the shared parts: a bit writer, an
AAC-LC core encoder (long windows, one codebook, one scale factor: enough to
carry any spectrum), the AudioSpecificConfig, the fill element that carries
SBR, both decoders. `sbrlib.py` derives SBR's frequency band tables from a
header and writes `sbr_extension_data()`.

A probe is a few frames: often a silent core, with SBR bands of one subband
each holding a sinusoid, so that every value coded shows as a tone's level;
or a noise core, for the high band's patching and the stereo parameters.
Windows' output and GVG's, aligned to the sample, then agree to 100-140 dB
(float rounding) when GVG does what Windows does, and fall to 10-40 dB when
not.

## What was found this way

- The QMF analysis modulation is exp(i pi (k + 0.5)(2n - 0.5) / 64): with
  -0.25 in its place the low band came out a quarter sample late.
- Windows' gains have 4 where the standard's 1 + E_curr has 1 (the gain of a
  band over a nearly silent core shows it), and the gain's cap of 1e5
  applies to the gain so computed. ISO's reference decoder has the
  standard's 1, as its conformance streams show (below), so GVG keeps to
  the standard there; `aaclib.py` gives the probes Windows' 4.
- The QMF window, the noise table and the gain, limiter, boost and
  inverse filtering rules match Windows to 117-138 dB as written
  (`rules.py`, `sbr_check.py` below).
- Gain smoothing fades each envelope in from the last envelope's gains (the
  smoothing filter's taps before the envelope's first slot take them), not
  over the last four slots: the same unless the envelope before is shorter
  than four slots.
- A sinusoid flagged in the last frame goes on from the frame's start even
  where that frame's transient kept it from starting; a frame Windows
  conceals (below) has no sinusoids, so none go on from it.
- The limiter keeps the SBR range's top as its last patch border, also where
  a last patch too short to keep left bands below it uncovered.
- Where goalSb falls inside the SBR range, a patch that would stop there
  with 1 to 3 bands left above it is taken again up to where it reaches.
- Where the standard's limits are broken (k2 - k0 above 48, 35 or 32 bands
  at the output rates; kx above 32; more than five patches) Windows' output
  goes wrong (silent, noise, or the decoding stops); GVG's falls back to the
  core alone.
- An envelope value above 70 (1.5 dB steps) or 35 (3 dB), or a pointer past
  the last envelope, makes the frame unreadable: Windows holds the last good
  envelope over it, 3 dB down each frame in a row, and GVG does the same.
  The fade stops near level 1 (1.5 dB steps), and a held envelope below that
  is raised to it; GVG's floor is a fit (40-70 dB against Windows over long
  holds), as its exact form was not found.
- An envelope value below 0 breaks the chain of time deltas: Windows holds
  that frame, and every frame after it until one codes its first envelope
  and noise floor in frequency.
- Noise floor values are kept within 0..35 by Windows' decoder and ISO's
  (ISO's `i_*_new` streams code 31): the frequency deltas sum first, and the
  next frame's time deltas step from the value kept. The noise time code's
  -15 and -31, which from a floor of 15 both land on 0, are told apart by a
  walk from a floor of 31 (they had been swapped).
- Where the low band is strongly tonal and inverse filtering is on, the
  covariance method's matrix is nearly singular and Windows' predictor
  departs from the standard's formula (by 10-40 dB in such bands; fitting it
  band by band shows no one regularisation behind it). GVG keeps to the
  standard: random streams with inverse filtering agree to 50-85 dB, without
  it to 68-116 dB (medians 80-116; `sbr_check.py 20 --no-invf`).
- Parametric stereo in Windows is baseline: the phase parameters (IPD/OPD)
  are skipped whatever they hold, as in the HE-AAC v2 profile. A stream whose
  parametric stereo starts with fine IID (modes 3-5) Windows takes for plain
  AAC, mono at the core rate, but it takes fine IID after coarse frames: the
  fine codes were walked so. Their codeword for 0 is '1', not '0' as in the
  coarse codes. A frame it cannot read keeps the last values, read on the
  new mode's scale (coarse +7, 25 dB, held into fine frames is 16 dB). GVG
  decodes fine IID from the start too.
- Windows splits QMF band 0 for parametric stereo as if turned by pi/4 a
  slot against GVG's bands: its parameter bands fall on the band's lower
  half, the next quarter and the top quarter. GVG turns the band by that
  around the hybrid filters (`src/ps.c`); with it, IID matches Windows to
  105-125 dB. With ICC, the decorrelation of that band (below 344 Hz at
  44.1 kHz) still differs from Windows' (13-42 dB there; above it, 64-120
  dB): decorrelating its hybrid bands as if unturned comes closest so far.
- IID and ICC values beyond their range are clamped, and the next band's
  delta steps from the clamped value.
- Mono HE-AAC comes out of Windows in stereo from the start: parametric
  stereo can begin at any frame (ISO's PS streams start it about frame 53).
  GVG does the same.
- Windows plays the core alone, at the doubled rate, for one header the
  standard allows: a logarithmic master table from k0 = 28 to k2 = 64
  (reachable at 16 and 22.05 kHz out). No band count makes it read the
  frames, so it refuses the header; why was not found. GVG decodes it.
- Windows applies no SBR where the output would pass 48 kHz (it plays the
  core at the core rate), and does no downsampled SBR: given an extension
  rate equal to the core's, it decodes at twice the rate (cores up to 24
  kHz) or plays the core alone. GVG follows the standard in both.
- Windows' LFE in 5.1 HE-AAC matches GVG's only when shifted by 961 samples,
  about the QMF banks' delay: Windows seems not to put it through them. GVG
  keeps it in step with the other channels.

## ISO's conformance streams

ISO/IEC 14496-26's HE-AAC streams (the 71 `al_sbr_*`) and their reference
decodings (80 files, high quality; the multichannel ones a file a channel)
were fetched from ISO's site for conformance testing (they are not
part of GVG). They brought in rules that ISO's reference decoder and
Windows both follow: on a new header's tables the noise and sinusoid
sequences start again from index 0; the QMF analysis carries nothing above
kx (the next frame's first slots show it where kx moves up); and noise
floors are kept within 0..35 (above). They settled the downsampled
synthesis's modulation, (k + 0.5)(2n - 127.5), with which the 32-band
synthesis gives back what the analysis took in, and showed that ISO's
gains have the standard's 1 + E_curr, not Windows' 4 + E_curr.

Against ISO's references GVG comes to 101-130 dB on all 71 streams (the
worst channel of each; most at 120-128, the 24-bit references' floor):
parametric stereo with fine IID to 119-125 dB, downsampled SBR to 115-127
dB and 64-96 kHz out to 103-127 dB. The lowest, 101-112 dB, are dual-rate
streams over low cores whose error sits in a few frames at some of the
stream's repeated headers (in one channel of `sr_32_2_fsaac16`, 99% of it
in six frames); Windows differs there too, and the cause is open (taking
every header as a reset is far worse).
The references are clipped at full scale, so `iso_check.py` clips both
decoders' output the same way. Windows comes to 99-125 dB against them
where it decodes the same; its 5.1 LFE is 961 samples out of step (49 dB,
GVG 104).

## The scripts

| Script | What it does |
|---|---|
| `sbr_codes.py TABLE \| all \| --check` | walks SBR's ten envelope and noise codes codeword by codeword: a bit string is a codeword of value v when Windows decodes a stream coding one value as it (with the noise floor and sinusoid flags after it intact) and GVG, given the string as v, puts out the same signal while no neighbouring value does. Every code comes out complete (Kraft sum exactly 1). Writes `data/sbr_codes.json`. |
| `ps_codes.py TABLE \| all \| --check` | the same for parametric stereo's IID and ICC codes, each stream laid out to end on the last bit of its payload so that a misread runs past the end. Only steps that land inside the values' range are tried from each start value (beyond it the decoders clamp), and a codeword whose value no start so far can tell is not searched below; ICC is tried at a band above the one Windows decorrelates differently. Each string is given the value that matches best (a neighbour can come within 70 dB). The fine IID codes' streams start with coarse frames, and their codeword for 0 is found by test. Writes `data/ps_codes.json`. |
| `sbrtables.py [--check]` | writes `src/sbr_tables.h` from `data/` (QMF window, noise table, start offsets, codes) |
| `pstables.py [--check]` | writes `src/ps_tables.h` from `data/ps_codes.json` |
| `rules.py` | each rule above that a short probe shows, GVG against Windows in dB |
| `sbr_check.py [N] [--no-invf]` | GVG against Windows on random SBR streams (`sbrgen.py`): random headers, grids, envelopes, noise floors, inverse filtering, sinusoids, coupling, at every core rate HE-AAC uses, mono and stereo; `--no-invf` leaves out inverse filtering (above) |
| `iso_check.py DIR [NAME ...]` | GVG on ISO/IEC 14496-26's HE-AAC streams (DIR, fetched separately: `streams\` and `refs\`) against ISO's reference decodings and Windows' |
| `sbrenc.py` | a plain HE-AAC (v1, or v2 with `ps`) encoder for test clips; `m4a.py` puts its access units in an .m4a (`tests\heaac_clips.py` makes the player's) |

## Running them

They need Python 3 with numpy, `build.bat` run first, and Windows' AAC
decoder (part of Windows; N editions need the Media Feature Pack).

```
py -3.11 tools\aacprobe\sbr_codes.py --check
py -3.11 tools\aacprobe\ps_codes.py --check
py -3.11 tools\aacprobe\rules.py
py -3.11 tools\aacprobe\sbr_check.py 20 --no-invf
```

`AACORACLE_DLL` and `AACTEST_DLL` name copies of the two DLLs to use instead
of `build\`'s, so that `build.bat` can run while a walk does.

## 🗂️ More files

| File | What it is |
| ---- | ---------- |
| `data/sbr_codes.json`, `data/ps_codes.json` | the measured codes, from `sbr_codes.py` and `ps_codes.py` |
| `data/qmf_window.json`, `data/noise_table.json` | SBR's QMF window and noise table, which `sbrtables.py` writes into `src/sbr_tables.h` |

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
