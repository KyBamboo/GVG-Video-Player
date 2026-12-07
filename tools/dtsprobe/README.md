# 🔊 dtsprobe: how the DTS decoder came about and is checked

- 🎯 **For:** `src/dts.c` (the DTS core) and `src/dts_tables.h`
- ⚖️ **Checked against:** the standard (ETSI TS 102 114), real streams with reference output, and a third-party decoder as a black box
- 🧰 **Needs:** Python 3 with numpy; PyMuPDF to read the standard's PDF; PyAV for the black box (`pip install --target DIR av`)
- ▶️ **Try:** `py -3.11 tools\dtsprobe\dtscheck.py SUITE_DIR WORK_DIR`, with FFmpeg's `dts/dcadec-suite` test data in SUITE_DIR

How `src/dts.c` (the DTS core) came about and how it is checked. Its source is ETSI TS 102 114 V1.6.1, a free download,
kept in no repository here. Windows has no DTS decoder to compare with, only a pass-through converter for S/PDIF.

## The two tables the spec leaves out

Of the two VQ code books a core needs, clause D.10 says "Due to its extensive size, this table is not included here".
They are measured instead, as WMA's and VC-1's tables were from Windows' decoders: `measure_vq.py` builds frames that
select every entry and feeds them to a third-party decoder as a black box, here the `libavcodec` binary inside the PyAV
wheel (`pip install --target DIR av`). Nothing of it was read but its output, and nothing of it is in this repository.
The numbers are necessarily the ones every decoder has, since streams are coded with them.

- High-frequency VQ, 1024 vectors of 32: all elements come out whole sixteenths, to within 0.008.
- ADPCM, 4096 vectors of 4: all coefficients come out whole 1/8192ths, to within 0.13, and three further samples of each
  impulse response agree with what the coefficients predict, to 3e-6 of the impulse.
- Measured twice at different levels, with no differences. The spec's one printed example, the first entry's 9928, agrees.

The same sweep put every code of the audio Huffman books through it. Two print errors came up in V1.6.1 and are settled
in `spectables.py` and `gentables.py`: table D65 stops at +-30 and lacks four codes of 15 bits; table D129 prints +37 twice.

## The files

| File | What it does |
| ---- | ------------ |
| `spectables.py` | Reads Annex D from the PDF by each word's place on the page (PyMuPDF), checking each Huffman book is complete |
| `gentables.py` | Writes `src/dts_tables.h` from those and the measurements |
| `dtslib.py` | Hand-built frames with plain codes, and the spec's filter bank as impulse responses, to take output back to subband samples |
| `first_look.py` | Does the black box follow the spec's filter bank? It does: -143 dB for the non-perfect one |
| `measure_vq.py` | The measurements above |
| `perfect_filter.py` | The perfect-reconstruction filter against the black box |
| `dtscheck.py` | Ours against real streams with reference output, in Matroska, DVD and Blu-ray wrappers |
| `fuzz.py` | Random streams through every path of the format, ours against the black box, config by config |
| `torture.py` | Seeking and damage in each container |
| `clips.py` | A small encoder and the clips for `tests\run_tests.ps1` |

## What was checked, and how far

- Real streams: FFmpeg's FATE test data (`dts/dcadec-suite`, `dts/dts.ts`, downloaded for testing and not kept here). The two
  5.1 core streams with reference output match at 129-133 dB per channel, LFE too, in all three wrappers. `dts.ts`, a real
  transport stream, has all 129,536 frames within 1/32768 of its 16-bit reference in all six channels. These references
  are other decoders' output, not DTS's own.
- Random streams, against the black box: within 24/2^23 of full scale in each config, its fixed-point rounding against
  our floats. They needed three things kept steady to compare at all: frame length, a channel's subbands, and SUMF within
  a stream, since where those change the spec doesn't settle what happens to a predictor's history or a filter's memory.
- Seeks: after one frame of warm-up, the output equals the decode from the start, in each container.
- Damage: random bytes and cut-out stretches: no crash, nothing non-finite.

## Where we follow the spec rather than the black box

No real stream here settles these: all 19 use the non-perfect filter and LFE at 64x.

- Perfect-reconstruction filter (FILTS=1): the printed table and the black box's differ, at -70 dB. The printed one is the
  better bank by its own test (largest cross term -158 dB against -146 dB).
- LFE at 128x (LFF=1): they differ at -36 dB.
- LFE in frames under 512 samples: the black box drifts from the spec's formula, which we follow. No such frames are known.

## Not done

Extensions aren't read (XCH, XXCH, X96, XBR, XLL, LBR): 6.1 and 7.1 streams play as their 5.1 core, 96 kHz as 48 kHz,
lossless and high-rate as the lossy core. A stream with no core (DTS Express, some DTS-HD) doesn't play. Termination
frames with a partial subsubframe (PSC) come out as silence of their length. Dialogue normalisation and dynamic range
aren't applied. Raw `.dts`/`.dtshd` files and DTS in WAV aren't connected.

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
