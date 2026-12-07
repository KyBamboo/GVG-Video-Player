# 🔊 pcmprobe: how the PCM readers are checked

- 🎯 **For:** `src/pcm.c`, `src/media_pcm.c` and the LPCM in `src/mpegsys.c`
- ⚖️ **Checked against:** a generator of every PCM layout in every container, and Windows where it opens the file
- 🧰 **Needs:** Python 3 with numpy, and `build\gvg.exe` (from `build.bat`)
- ▶️ **Try:** `py -3.11 tools\pcmprobe\check.py DIR` (DIR gets the test files)

How `src/pcm.c`, `src/media_pcm.c` and the LPCM in `src/mpegsys.c` are checked.

- `pcmlib.py` lays one known signal out in every format: WAV and its variants, AIFF, AU, Matroska, MP4/MOV, ASF, DVD
  program streams, Blu-ray transport streams. Each writer gives back what a decoder should output.
- `check.py DIR [name-part ...]` writes each case into DIR and compares `gvg --compare --audio` with it sample by
  sample, from the start and from a seek. Where Windows opens the file too, it compares with Windows as well. Long
  files make seeking find its place in the file, and `hurt-*` cases cut or spoil a file in the middle.
- `dvd_windows.py PROGRAM_STREAM.mpg DIR` puts DVD LPCM of each layout beside real video and compares with Windows,
  which opens LPCM in a program stream only alongside video.
- `clips.py DIR [PROGRAM_STREAM.mpg]` writes the clips for `tests\run_tests.ps1`.

## What Windows was good for

Windows' own results are worth knowing, since they decide what a match with it means:

| File | What Windows does |
| ---- | ----------------- |
| WAV, 8 to 32 bits, float, extensible, RF64, mu-law and A-law (mono 8 kHz) | Identical with ours. At 32 bits it differs by 2^-23 at most, in its own scaling to float. |
| WAV, 24 bits in 32-bit containers, or 20 valid bits in 24 | Misreads them as packed. Ours uses the container. |
| WAV, 12 or 20 bits, 64-bit float, RIFX, BW64, Wave64, AIFF, AU | Can't open them. |
| Matroska `A_PCM/INT/LIT`, `A_PCM/FLOAT/IEEE`, `A_MS/ACM` | Identical with ours. |
| Matroska `A_PCM/INT/BIG`, MOV `lpcm` big-endian | Reads them as little-endian. Ours goes by what the file says. |
| MOV `sowt`, `twos`, `in24`, `in32`, `fl32`, little-endian `lpcm`; ASF | Identical with ours. |
| MP4 `ipcm`, `fpcm` | Can't open them. |
| DVD LPCM | 16-bit mono and stereo, only alongside video: identical. Anything else in the stream has no decoder (0xe06d8032, no MFT takes it). |
| Blu-ray LPCM | Hands on the stored samples in stream order, whatever they are, and loses the last unit. So 16-bit stereo and 4 channels are identical with ours; with odd channel counts it keeps the empty sample as if it were audio, and 5.1 and 7.1 stay in stored order. Its channel counts by code do agree with ours. 24 bits it can't open. |

## What rests on what

- DVD's 7-byte header: [dvd.sourceforge.net's page on it](https://dvd.sourceforge.net/dvdinfo/lpcm.html). It calls
  rates 2 and 3 reserved; 44.1 and 32 kHz are what they are taken for elsewhere.
- DVD's 20 and 24-bit groups: [MultimediaWiki's description](https://wiki.multimedia.cx/index.php/PCM). No decoder here
  could confirm them and no real disc has been tried: the generator and the decoder share that reading.
- Blu-ray's header, the empty sample with odd channel counts and the channel order: there is no public specification.
  They are what is generally known of the format, and neither Windows nor a real disc has confirmed the order or the
  padding.
- Real files found on this machine, counts only: of 185 WAV, AIFF and AU files, 140 are identical with Windows, 3 differ
  by Windows' scaling at 32 bits, 41 Windows can't open, and 1 is MS ADPCM (not ours). Among those, one sound exists in
  AIFF, AU and WAV (the data of Python's test suite): 24 and 32 bits are identical across the three, 8 and 16 bits and
  mu-law correlate above 0.99999 (the files were dithered separately).

---

[🧰 All tools](../README.md) · [🏠 README](../../README.md)
