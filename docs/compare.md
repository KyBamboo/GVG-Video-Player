# 🔬 Checking the decoders: `--compare` and `mktestvid`

[🏠 README](../README.md) · [📚 All docs](README.md)

The tools behind the bit-exact claims: `gvg --compare` checks and times our decoders against the GPU, Media Foundation or Windows' picture decoders, and `mktestvid` writes test streams with Windows' encoders. [Testing](testing.md) says how the test scripts use them.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## `gvg --compare`

Checking and timing our video and sound decoders, whatever the file's codec (`--hevc-compare` is an older name for
`--compare`):

```
gvg --compare FILE.mp4 [--frames N] [--start SEC] [--keep-going] [--threads N] 2> report.txt
gvg --compare FILE.mp4 --ref mf [--frames N] 2> report.txt
gvg --compare FILE.mp4 --bench [--frames N] [--threads N] 2> speed.txt
gvg --compare FILE.mp4 --profile prof.bin 2> report.txt
gvg --compare FILE.mp4 --audio [--track N] [--frames SEC] [--start SEC] [--dump PREFIX] [--ref-file FILE] [--profile prof.bin] 2> report.txt
gvg --compare --gpu-profiles 2> profiles.txt
gvg --compare FILE --yuv OUT.yuv [--frames N] [--software] [--no-crop | --container-crop] [--16bit] [--no-simd] 2> report.txt
gvg --compare FILE.ivf --yuv OUT.yuv [--gpu-dry-run] [--no-grain] [--all-layers] 2> report.txt
gvg --compare FILE --ref mf-sw --ref-yuv OUT.yuv [--frames N] 2> report.txt
gvg --compare --audio --list PATHS.txt [--frames SEC] 2> report.txt
gvg --compare --packets OUT.txt FILE
```

The first compares every frame of our software decoder with our GPU path
and prints a difference map at the first mismatch (`--keep-going` carries on
past it; `--threads N` sets the software decoder's threads). `--ref mf` instead
checks our GPU path (parser, reference marking, DXVA parameters) against
Media Foundation, and `--ref mf-sw` against Media Foundation kept off the
GPU. Against Media Foundation, a 10-bit stream is asked of it as P010 (it
gave 8-bit NV12, which made every 10-bit HEVC frame look wrong) and its
decoders' own post-filters are off (MPEG-4 Part 2's deblocking). With those,
the test media's HEVC Main 10 in MP4 and MPEG-TS match Media Foundation on
all 240 frames. `--ref mf-sw` showed where the remaining VC-1 difference
lies: interlaced VC-1 with B frames from MP4 differs from Media Foundation on
this laptop's GPU (25 and 39 of 48 frames), and matches it exactly in
software, on all 10 MP4 files. `--bench` times software decoding alone. `--profile`
samples the decoding thread (single-threaded) and writes instruction
offsets that `build\gvg.map` turns into function names (for `--audio`,
while ours decodes). `--audio` decodes SEC seconds of the audio (AAC, MPEG
audio, FLAC, Opus, Vorbis, AC-3, WMA, or any other of ours that Media Foundation decodes too; `--track N` takes
the file's N'th sound track, 1 the first) with our decoder and with Media Foundation (float or integer
PCM), aligns them and reports per channel the largest difference, the
SNR and how many samples are more than 2/32768 off once ours is clipped like
a 16-bit reference (Media Foundation's MP3 decoder outputs 16-bit). For
Opus it leaves out the first packet (see [Opus](audio.md#opus)) and conceals lost frames
the way libopus 1.3 does, as Windows' decoder does; playback follows
libopus 1.4, whose comfort noise differs slightly. With
`--start`, ours seeks and is checked against Media Foundation's
uninterrupted decode. `--dump` writes both as raw float32 for offline
analysis (ours alone if Media Foundation can't decode the file).
`--ref-yuv` writes Media Foundation's frames the way `--yuv` writes ours,
to look at (it found Windows' handling of Theora's picture offsets).
`--ref-file` has Media Foundation decode another file with the same audio,
such as a WebM's Vorbis track remuxed into Ogg (see [Testing](testing.md)). `--list` runs
the audio check on every path (UTF-8, one per line) of a text file in one
process. `--packets` writes every packet our demuxer hands out, video then
audio, one line each: its size, time, key flag and a hash of its bytes.
`--yuv` writes the decoded frames (from the GPU, read back, or with
`--software` from our software decoder), each after a 12-byte header of
width, height and bytes per sample, then planar 4:2:0; above 8 bits the
samples are 16-bit little-endian. 4:2:2 and 4:4:4 H.264 and HEVC are
written as decoded, planar 4:2:2 (chroma of full height) or 4:4:4 (G, B, R
for RGB streams), the third header word having chroma_format_idc << 16
added (2 or 3); monochrome HEVC as its luma alone, with 4 << 16 (as HM, its
reference decoder, writes it; monochrome H.264 comes as 4:2:0 with
mid-gray chroma, as JM writes it). `--no-crop` writes whole decoded
pictures instead of their conformance windows, as decoded picture hash
SEI messages cover them; `--container-crop` crops them to the container's
crop and pixel shape too (a clean aperture, PixelCrop; `pasp`, a display
size), as the player shows them, and the log gives the first picture's size,
pixel aspect and display size. `--16bit` has the software H.264 decoder
keep 8-bit pictures in 16-bit samples, the code it uses above 8 bits, so
8-bit streams check that code too. `--no-simd` has the AV1 decoder use its
C functions instead of our SIMD (`src/av1/x86_*.c`; symbol decoding keeps
its SSE2), with `--yuv` to compare the two on any stream or with `--bench`
to time them. `--gpu-dry-run` (with `--yuv`) takes AV1's GPU path without a
GPU: our parameters, tile tables and reference slots, all but the
submission, with a software decoder alongside checking each frame's
reference slots and each shown picture (its order hint, frame type, size and
time), and writing its own pictures; `av1: dry run:` lines report what
didn't match. `--no-grain` and `--all-layers` have the AV1 software decoder
give its pictures without their film grain, and every spatial layer of a
scalable stream, as dav1d's own tests check them (`tests\dav1d_testdata.py`).

## 🖼️ `gvg --compare-image` and the picture checks

```
gvg --compare-image FILE... [--box] [--cosited] 2> report.txt
```

`--compare-image` decodes each picture with ours and with the Windows Imaging Component and compares them. The
colour of a pixel both make fully transparent doesn't count, and both refusing a file counts as agreeing.

| Format | How closely |
|---|---|
| PNG | every sample at 16 bits (ours at 8 widened by 257, as Windows widens them; Windows' 16-bit grey as it decodes it, since its converter to RGBA moves a fifth of those values by 1) |
| GIF | each frame on its own (Windows' decoder doesn't compose them), every sample exactly |
| WebP | lossless frames exactly, lossy ones as the largest difference and how many samples are more than 1 off; alpha exactly |
| JPEG | the largest difference, how many samples are more than 1 off, and the PSNR: the standard fixes neither the inverse DCT's rounding nor the chroma upsampling |
| HEIF (HEIC, AVIF) | the size after grids and turns, then as JPEG, with alpha on its own |
| BMP, ICO, TIFF | the largest difference at 8 bits (16-bit pictures at 16); a TIFF's later pages too |

`--box` has our JPEG decoder repeat chroma samples instead of blending them (decoders without "fancy" upsampling do
that; ours blends by default, as Windows does). `--cosited` swaps where our HEIF decoder puts 4:2:0 and 4:2:2
chroma (by default 4:2:0's on the left, as HEVC and AV1 video have it, and 4:2:2's in the middle).

The other picture checks each write raw data that a test script reads and checks:

| Check | What it writes | Used by |
|---|---|---|
| `--decode IN OUT` | a still picture as our decoder gives it: width, height and depth (32 bits each), then RGBA. `--colour` as the screen shows it (8 bits), `--cmyk` a CMYK picture's ink, `--wide HEADROOM` wide colour as half floats (headroom 1 is an SDR screen in Windows' advanced colour), `--viewer` as the picture viewer loads it (Windows' decoders where we have none); `--page N` a page of a TIFF (1 the first), `--display-profile FILE` the screen's ICC profile | `testsmp_check.py`, `icc_check.py`, `tiff_check.py`, `wide_check.py`, `morepics_check.py`, `wic_formats_check.py` |
| `--anim-frames IN OUT` | the composed frames of a GIF, WebP, APNG or HEIF image sequence, each with its delay (`--gif-frames` is the same check) | `gif_check.py`, `apng_check.py`, `webp_check.py`, `heifseq_check.py` |
| `--heif-yuv IN OUT` | a HEIF's main picture as decoded, before colour conversion; for a WebP, its first frame's VP8 planes (`--webp-yuv` is the same check) | `heif_check.py`, `webp_check.py` |
| `--seq-yuv IN OUT` | a HEIF image sequence's frames as decoded (`--alpha`: its alpha track's) | `heifseq_check.py` |
| `--jpeg-coefs IN OUT` | the quantized coefficients our JPEG decoder reads, to compare with what a test encoder wrote | `jpeg_check.py` |
| `--icc PROFILE IN OUT` | test colours through an ICC profile: their D50 XYZ and their sRGB | `icc_check.py` |
| `--dds-gpu IN OUT` | a DDS's first surface as Direct3D 11's software rasterizer (WARP) reads it, as float RGBA | `morepics_check.py` |

## 🧊 `gvg --model-info`

```
gvg --model-info FILE [--dump OUT] 2> report.txt
```

Prints what a 3D model or drawing holds, as GVG read it: the format and how long reading took, triangles, points and lines,
its corners, its area and volume, its unit, which way is up, and what was left out. `--dump` writes the triangles and
lines themselves, which `tests\model_check.py` reads. The exit code is 1 for a file it refuses.

`gvg --model-forms FILE [N]` lists its faces and edges, as measuring sees them: flat, round and how big, where, and of how many
triangles each (with N, about that many faces and no edges). `tests\faces_check.py` reads it.

## `mktestvid`

`build\mktestvid.exe` can re-encode a video with Windows' H.264 encoders to
make test streams: `--input FILE --profile base|main|high --bframes N
--refs N --slices N --cavlc|--cabac --sw-encoder`. `--hevc` encodes HEVC
with the GPU's encoder instead, and `--main10` Main 10 (its drawn frames
then get a moving 2-bit dither below their 8 bits). For AAC test streams it
encodes the audio of an existing file: `--audio-input FILE --rate 44100|48000
--channels 1|2|6 --kbps N` (stereo 96-192, 5.1 576 or 768), with
`--no-video` for audio-only files; `--flac [--bits 16|24]` writes a .flac
with Windows' FLAC encoder instead, and `--ac3` encodes stereo AC-3 with
its Dolby Digital encoder. `--mpg` writes an MPEG-2 program stream with
Windows' muxer (H.264 and AAC or AC-3 in it) instead of MP4. `--wma` writes
a .wma file with Windows' WMA encoder, at the bit rate it offers nearest
`--kbps` for `--rate` and `--channels` (at 44.1 kHz stereo 32 kbit/s and
below it uses noise coding, at 16 kHz and below LSP exponents too);
`--wmavoice --channels 1` writes WMA Voice (8, 11.025, 16 or 22.05 kHz).
`--fragmented` writes a fragmented MP4 with Windows' fragmented muxer.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
