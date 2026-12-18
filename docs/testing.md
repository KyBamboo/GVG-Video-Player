# 🧪 Testing

[🏠 README](../README.md) · [📚 All docs](README.md)

How every decoder and reader is checked: the test run, the conformance suites, the test encoders written from the standards, and the probes that measured Windows' decoders.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

```
powershell -ExecutionPolicy Bypass -File tests\run_tests.ps1
```

This generates H.264, AAC, FLAC, AC-3 and WMA test clips with `mktestvid` and plays
them through our GPU and software decoders and our audio decoders
(including seeking), end-of-file, 60 fps, audio-only, missing and non-media
files; where the GPU can encode HEVC, also a Main 10 clip, on the GPU and
in software; an MPEG-2 program stream from Windows' own muxer; WMA at
128 and 32 kbit/s (the second with noise coding) and at 16 kHz (LSP
exponents), WMA Pro, WMA Lossless and WMA Voice (at its four rates). Add
`-HevcFile some.mp4` to also test the native HEVC decoder,
`-Mp3File some.mp3` for the MP3 decoder, `-OpusFile some.opus` and
`-VorbisFile some.ogg` for the Ogg decoders, `-WebmFile some.webm` for
WebM audio, `-Vp8File some.webm` for the VP8 decoder and `-Vp9File
some.webm` for VP9 on the GPU (playing and seeking), and `-Ac3File
some.eac3` for 5.1 AC-3 or E-AC-3, and `-Mpeg2File some.mpg` for MPEG-1/2
video (playing and seeking): Windows
has no HEVC, Opus, Vorbis or E-AC-3 encoder, its AC-3 encoder writes only
stereo here, its MP3 encoder can't write a file at all, and its MPEG-2
encoder isn't one its sink writer can use, so those need real files. With
Python on the path, the H.264 clip is also remuxed into Matroska (laced
audio and Block groups; and as a live recording without index, sizes or
frame rate) and into transport streams (H.264 with AAC in .ts, with AC-3 in
.m2ts, and the Main 10 clip), and played and sought in. It checks the
logs and writes screenshots to `build\test-output`. Every test frame shows its
own timestamp, and a red dot plus a beep mark each whole second. The timing
checks need the machine at full speed. If the display turns off or the
session locks during a run, or the laptop is on battery, Windows throttles
presentation, frames arrive 0.5–1.6 s late and the subtitle-timing
scenarios fail. With someone at the machine on mains, all 169 scenarios
pass here with frames a few milliseconds late on average (2026-11-21).

FLAC's rarer coding tools are checked with a test encoder (Python with
numpy): `tests\flac_torture.py OUT --channels N --bits N [--variable]
[--wasted] [--rate-code explicit]` writes OUT.flac, using every coding tool
at random, and OUT.pcm, the exact samples it encodes; `tests\flac_check.py
OUT` decodes it with gvg and compares sample for sample.

`tests\webm2ogg.py IN.webm OUT.ogg` remuxes the Vorbis or Opus track of a
WebM file into Ogg (with exact granule positions), for checking our
decoders against Media Foundation with `--compare --audio`.

Matroska test files come from two remuxers. `tests\mp42mkv.py IN.mp4
OUT.mkv` rewrites an H.264 or HEVC + AAC MP4 with `--no-cues`, `--lacing
xiph|ebml|fixed`, `--groups` (Block groups), `--live` (unknown sizes, no
index or duration), `--strip` (header stripping), `--aac-legacy` (an old
CodecID without configuration), `--no-default-duration`, `--damage` (a
Block header zeroed mid-file) and `--chapters` (two editions, a hidden
chapter). `tests\audio2mkv.py IN.flac|IN.mp3|IN.ac3
OUT.mka [--lacing] [--no-cues]` wraps FLAC, MP3, AC-3 or E-AC-3 frames, to
compare with `--compare --audio OUT.mka --ref-file IN.flac`;
`tests\audio2mp4.py IN.ac3 OUT.mp4` does the same for AC-3 in MP4.

3D models are checked on their own: `py -3.11 tests\model_check.py` writes STL, OBJ, 3MF, FBX, DXF and STEP
files of known shape (`tests\model_make.py`), compares what gvg reads from them, then damages every one and
opens it again (`--only stl,step` for some, `--damaged N` copies of each file, `--seed N` for other damage).
The test run plays one of each kind too: shown, turned and zoomed, stepped through with the folder's arrows,
and one cut short. `py -3.11 -I tests\fbx_real.py` checks FBX files from real programs, which aren't in the repository: put
some in `build\samples\fbx`, or name them. [3D models and drawings](models.md) has the results.

`py -3.11 tests\measure_check.py` opens models in the player's window, whole and cut open, clicks all over them and compares
every point the player says it measured from with a ray tracer of its own (it needs NumPy, and takes about nine minutes;
`--only box,hollow` for some, `--step 60` for fewer clicks). Leave the mouse and keyboard alone meanwhile.

`py -3.11 tests\faces_check.py` checks measuring whole faces, edges and holes, in about a minute. It builds shapes whose every
face it knows and compares the kind, the size and the place GVG finds (`gvg --model-forms FILE` lists them), then clicks at
them in the window, and at pairs of them, with the distances and angles worked out in the script. If KiCad is installed, it
compares the round faces of 60 of its STEP parts with the sizes written in the files (`--files 100000` for all of them).

`py -3.11 -I tests\thumb_check.py FOLDER` asks for File Explorer's thumbnail of every model and picture in a folder (with `--broken`, of
damaged ones, which `model_check.py --keep` leaves in `build\model_tests\damaged`; `--damage N` makes N damaged copies of
each file itself). `tests\morepics_check.py` leaves pictures for it in `build\morepics`. `py -3.11 tests\assoc_check.py` checks what
`--register`, `--install` and their opposites write, on a registry file and a Program Files folder made for it, so this PC's
own stay as they are.

`py -3.11 tests\svgtext_check.py` checks the text in SVGs: it draws each text a second time from its letters' outlines,
which it gets from Windows another way than the player does (GDI) and puts in place itself, and compares the two.

`py -3.11 tests\svgeffect_check.py` checks masks, patterns and markers in SVGs: it draws each drawing a second time in what
Direct2D draws by itself (a pattern as copies of its tile in a clip, a marker as copies turned and put in place by the test,
a mask as an opacity) and compares the two, random patterns and markers too (`--random N`). Then it opens drawings that
use them in themselves, in one another thousands deep, or a hundred thousand times, at 400 x 200 and 8000 x 4000: each
has to be drawn within 14 seconds. (Its drawings stay in `build\svgeffect`.)

`py -3.11 tests\svgfilter_check.py` checks filters in SVGs: it draws each drawing a second time in plain shapes and colours
worked out from Filter Effects 1's formulas (moves, floods, tiles, colour matrices, component transfers, blends, composites,
flat lighting, CSS's functions), checks blurs, turbulence and a convolution against pictures it works out itself, pixel by
pixel, and checks that filters that do nothing, or hide what they're on, do as Edge does. Then it opens filters that are
far too much (blurs and morphologies a billion wide, a million octaves, 3,000 primitives, 190 filters inside one another,
filters that show themselves) at 400 x 200 and 8000 x 4000: each has to be drawn within 14 seconds. (Its drawings stay in
`build\svgfilter`.)

`py -3.11 tests\svgpacked_check.py` checks drawings and fonts packed in SVGs: it draws each drawing a second time with the
packed picture's shapes in their place, or with the same font as it's installed in Windows, and compares the two. It makes
the WOFF and WOFF2 files from Windows' own fonts as it goes, so none are kept here. Then it opens drawings with pictures in
pictures without end, which have to be drawn within 14 seconds, and 200 with damaged fonts and `@font-face` rules
(`--fuzz N`), each of which has to be drawn all the same. (Its drawings stay in `build\svgpacked`.)

`py -3.11 tests\svg_check.py` opens SVGs in the player that Direct2D would draw for hours. It asks the window for an answer
all the while, moves on to other files, closes the player and ends it, and checks that no process is left behind. (Windows
open and close on the screen for a minute and a half.)

`py -3.11 tests\ground_check.py` checks what the player puts behind see-through pictures. It makes the pictures, opens each
in the player, presses B, and compares the window with the pixels it works out itself. (It opens and closes windows for
about a minute; the pictures and screenshots stay in `build\ground`.)

A DVD-Video folder comes from `tests\mkdvd.py OUT_DIR LPCM.vob DTS.vob`:
two titles in two title sets, the first two cells long (the second cell's
clock starting again) across two VOB files, with LPCM and DTS audio in two
languages and two chapters; every pack a 2048-byte sector with navigation
packs, and one title set's IFO damaged so its backup is read. The tests
play it, seek across the cells, switch titles, audio tracks and chapters.

Fragmented MP4s come from `tests\mp42frag.py IN.mp4 OUT.mp4`: a fragment
every `--seconds` (or `--at-keys`), the data placed by `--base
moof|explicit|legacy`, `--runs N` to a track fragment (`--interleave`d
between tracks), `--split-traf`, `--every-field` (no defaults), `--negative`
(version 1's signed offsets), `--no-tfdt`, `--from S` (times S seconds in),
`--keep S` (the first seconds left in the moov's tables), `--extras` (styp,
sidx, free, mehd, mfra) and `--pcm-frames N` for uncompressed audio.
`tests\frag_check.py MEDIA WORK` writes each form and compares its packets
(`gvg --compare --packets`) with the source's, and Windows' own fragmented
file (`winfrag.mp4`) with Windows reading it.

Files with several tracks come from `tests\mktracks.py OUT.mkv|OUT.mp4
VIDEO.mp4 --audio FILE.mp4[:LANG[:NAME[:FLAGS]]] --sub FILE[:LANG[:NAME[:FLAGS]]]`
(flags: `d` default, `n` not, `f` forced, `z` zlib-compressed): Matroska with AAC and AC-3 tracks
and S_TEXT/UTF8, ASS or WEBVTT subtitles in BlockGroups, S_VOBSUB from an .idx/.sub
pair and S_HDMV/PGS from a .sup; MP4 written afresh
with the tracks around one mdat, SRT as 3GPP timed text (its `<b>`, `<i>`,
`<u>` and `<font color>` as styled runs) and WebVTT as ISO WebVTT.

Picture subtitles come from `tests\picsubs.py OUT_DIR [W H]`: a VobSub pair
(`vobsub.idx`/`.sub`, with a second language) and a PGS file (`pgs.sup`, one picture of
two objects, the second cropped), each with a picture whose end isn't given; the
tests play them as files, in Matroska, in an .m2ts (`mp42ts.py --pgs`) and in the DVD
folder (whose subpicture streams `mkdvd.py` makes with them).

Transport streams come from `tests\mp42ts.py IN OUT.ts`: video from an MP4
(H.264 or HEVC: Annex B with delimiters and parameter sets) or a raw MPEG-1/2
video stream (timed from its temporal references), audio from an MP4 (AAC
in ADTS, AC-3, E-AC-3, MP3) or `--audio FILE.mp4`; `--m2ts` writes 192-byte
Blu-ray packets with an HDMV registration, `--dvb` carries AC-3 as DVB does,
`--radio-first` lists an audio-only program first, `--pts-start` makes the
timestamps wrap, and `--damage` drops packets and breaks one's sync. Compare
with `gvg --compare OUT.ts` (Media Foundation reads transport streams too).

`tests\mpeg2_conformance.py FOLDER --ref mpeg2decode.exe [--ts]` checks the
MPEG-1/2 decoder against the ISO/IEC 13818-4 conformance streams
(https://standards.iso.org/ittf/PubliclyAvailableStandards/ISO_IEC_13818-4_2004_Conformance_Testing/Video/bitstreams/main-profile/,
not kept here) frame by frame, with the MPEG Software Simulation Group's
reference decoder making the reference pictures (built from its sources;
not part of GVG); `--ts` puts each stream in a transport stream first.
The 4:2:2 profile's streams (`.../bitstreams/422-profile/`, gunzipped)
are checked the same way.

`py -3.11 tests\vc3_conformance.py [STREAMS]` checks the VC-3 decoder
(through `build\vc3test.dll`) against SMPTE RP 2019-2's conformance
streams and what SMPTE's reference decoder makes of them (RP 2019-2's
decoder, built with GCC as the RP describes and run as a black box,
`vc3testdecoder -i NAME.cmp -o NAME.raw -D NAME.dct`, its outputs in
`build\vc3ref\out`; neither the streams nor the decoder is kept here).
`py -3.11 tests\vc3_samples.py` does the same with frames cut out of the
real files in `build\samples\vc3`, then plays each file through the player.

`py -3.11 tests\prores_check.py` checks the ProRes decoder (through
`build\prorestest.dll`) on frames `tests\prores_enc.py` writes from RDD 36,
then against FFmpeg (`build\ffmpeg\bin\ffmpeg.exe`, gyan.dev's essentials
build, run as a black box; not kept here) on the same frames and on the real
files in `build\samples\prores` (FFmpeg's FATE samples and others from
samples.ffmpeg.org), and plays each through the player; `--no-ffmpeg` leaves
FFmpeg out.

`py -3.11 tests\clean_aperture.py` checks the container's crop (QuickTime's
clean aperture, Matroska's PixelCrop) on ProRes files `tests\prores_enc.py`
writes with crops of every kind and on the real files in `build\samples`
that have a `clap`: `gvg --compare --software --yuv` with `--container-crop`
must give exactly the part of each picture without it that the box says.
Where FFmpeg crops elsewhere is said, not failed. `py -3.11
tests\pixel_aspect.py` checks the pixel shape the same files are shown in
(`pasp`, Matroska's display size, DV's own) and the window's size from it,
from the first picture `gvg --compare --yuv` logs, and compares FFmpeg's
(ffprobe's sample aspect ratio).

The WMA decoder has its own probes in `tools\wmaprobe` (see its README),
which use Windows' WMA decoder as a black box through `build\wmaoracle.dll`.
`codes.py`, `bands.py`, `noise.py hgain` and `lsp.py` measure everything in
`src\wma_tables.h` again, and `gentables.py --check` compares; `rules.py`,
`scales.py`, `windows.py`, `noise.py` and `timing.py` test the rules
`src\wma.c` follows; `compare.py FILE.wma` checks our decoder against
Windows' on a file (for noise-coded streams, band by band). For WMA Pro,
`wmapro_codes.py` walks every code again (`tables` rewrites
`src\wmapro_tables.h`, `check` compares), `wmapro_rules.py` measures each
rule `src\wmapro.c` follows, and `wmapro_check.py` checks our decoder
(`build\wmaprotest.dll`) against Windows' on every type Windows' encoder
offers, on crafted streams and on real music. For WMA Lossless,
`wmall_rules.py` measures each rule `src\wmall.c` follows and
`wmall_check.py` checks our decoder (`build\wmalltest.dll`) on every
format Windows' encoder offers, on random crafted streams and on files.
For WMA Voice, `tools\wmaprobe\voice` holds the scripts that measured each
table (`tables.py` rewrites `src\wmavoice_tab.h` from their data,
`--check` compares) and `check.py`, which checks our decoder
(`build\wmavoicetest.dll`) against Windows' on every type its encoder
offers and on crafted streams.

Windows has no Opus encoder, but browsers do: `tests\opusgen\server.py`
serves two pages on `http://127.0.0.1:8765/` that synthesise a test signal
(chords, a sweep, clicks, noise, silence) and save Opus files next to the
script. `encode.html` uses WebCodecs' encoder with many settings (2.5-60
ms frames, low-delay, VoIP and audio applications, 8-48 kHz, FEC, DTX,
6-510 kbit/s) and writes Ogg Opus; `record.html` records WebM through
MediaRecorder (60 ms packets of three frames, hybrid mode switches), which
`webm2ogg.py` turns into Ogg. `vpx.html` likewise draws an animation
(motion off every edge, scrolling, zoom, noise, a cut, a fade) and encodes
it with WebCodecs' VP8 and VP9 encoders under ten settings each (sizes
from 96x64 to 4K and odd ones, 0.1-15 Mbit/s, realtime, temporal layers,
frequent key frames, VP9 profile 2) into WebM files, which `gvg --compare
FILE.webm --ref mf` checks frame by frame (`?only=name,name` picks some).

`tools\wmvprobe` checks our WMV 9 and VC-1 decoder against Windows'
(`build\wmvoracle.dll`, `build\vc1test.dll`): `check_streams.py TAG` on the
encoder's output at many settings, `survey.py TAG` on sizes and rates,
`fuzz.py --tag TAG` on random streams with every header option, and
`check_file.py FILE [--seek]` on a real file, from the start and from each key
frame (TAG is WMV3 or WVC1; its README says more).

`tools\mp4vprobe` checks our MPEG-4 Part 2 decoder: `ours_check.py` on random streams
against the models and Windows, and `clips.py DIR VIDEO` makes clips of real pictures that
`tests\mpeg4_check.py DIR` checks frame by frame in each container (its README says more).

`gvg --compare --gpu-profiles` lists the GPU's video decoding profiles
(H.264, HEVC, VP8, VP9, AV1...) and the surface formats each accepts.

`tests\hevc_conformance.py FOLDER [--only TEXT] [--gpu]` checks our HEVC
decoders against the JCT-VC conformance bitstreams
(https://www.itu.int/wftp3/av-arch/jctvc-site/bitstream_exchange/draft_conformance/:
HEVC_v1, 147 zips, 123 MB, and RExt, 49 zips, 70 MB; not kept here): unzip
each into a folder of its own under FOLDER (here `build\hevc\v1` and
`build\hevc\rext`). For each raw stream it runs `gvg --compare STREAM --yuv
OUT --software` (or the GPU with `--gpu`) and compares the MD5 of the frames
with the decoded output's in the stream's MD5 files, which come in several
layouts. A mismatch is narrowed down to the first differing frame, plane and
sample where the reference YUV comes too. Most streams carry decoded picture
hash SEI messages (an MD5, CRC or checksum per plane of each picture): the
script then decodes again with `--no-crop` and names the first picture, in
output order, that matches none of them. RExt passes all 49 streams (about
40 seconds). Version 1 passes all 147 (about a minute; the 11 Main 10
streams among them, and RAP_B_Bossen and VPSSPSPPS_A_MainConcept, which
change the picture size mid-stream). `tests\hm_reference.py
--build` builds the decoder of HM, the reference software (HM-16.20,
https://vcgit.hhi.fraunhofer.de/jvet/HM/-/archive/HM-16.20/HM-16.20.zip,
unzipped into `build\hm\src`; not part of GVG), and `hm_reference.py STREAM`
lists where our frames first differ from HM's.

`tests\format_change.py OUT` joins conformance streams (from
`build\jvt\streams` and `build\hevc`) that each start with an IDR picture
into raw streams that change picture size and format at every joint, and
checks that `gvg --compare --yuv` decodes each frame for frame as it does
the parts on their own. There are four runs: H.264 on the GPU (QCIF, 720x480 MBAFF, CIF
field pictures, High), H.264 in software (with 4:2:2 and 10-bit parts too),
H.264 with the GPU allowed, starting with a 4:2:2 part and alternating
parts the GPU decodes with ones only software does, so that decoding moves
between them five times (GPU and software agree bit for bit, so each part on its own,
decoded where its format goes, is the reference), and HEVC in software (8 to
16 bits, 4:0:0 to 4:4:4). The joined streams it leaves in OUT
(`build\format_change`) are what the playback pass's `sizechange*` and
`gpuswitch*` scenarios play and seek in.

`tests\h264_conformance.py FOLDER [--software] [--16bit] [--only TEXT]`
does the same for our H.264 decoders with the JVT conformance bitstreams
(ITU-T H.264.1, https://www.itu.int/wftp3/av-arch/jvt-site/draft_conformance/:
the AVCv1 and FRExt sets, the latter's High 4:2:2 streams Hi422*_SONY,
and Professional_profiles' PPH10I1-7, PPH422I1-7 and the 4:4:4 zips
PPCV444I4-7, PPH444I4-7 and PPH444P6-10; not kept here), each zip unzipped
into a folder of its own under FOLDER. For each
raw stream it runs `gvg --compare STREAM --yuv OUT` on the GPU (streams
the GPU can't decode, such as High 10, fall back to software) or with
`--software`, and compares every frame byte for byte with the reference
decoder's output that comes with the stream, naming the first frame and
plane that differ. `--16bit` runs the software decoder with 8-bit
pictures in 16-bit samples and narrows them back before comparing. The
PPH10I and PPH422I streams and Hi422FR1 and FR6 come without reference
output: for those it checks a STREAM.framecrc put beside the stream,
FFmpeg's FATE checksums for it (`tests/ref/fate/h264-conformance-frext-`
`pph10i*`, `-pph422i*` and `-hi422fr1_sony_a`, `-hi422fr6_sony_a`; frames
as gvg writes them). Streams with neither are listed and skipped: give
them a reference with `tests\jm_reference.py`, which builds the JM
reference decoder and encoder (JM 19.0,
https://iphome.hhi.de/suehring/tml/download/jm19.0.zip, unzipped into
`build\jm\src`; not part of GVG) with `--build`, fixing JM's SP chroma on
the way (it pairs each chroma DC level with the transposed coefficient of
the prediction, so unfixed it misses the SP streams' references) and its
encoder's I_PCM with data partitioning (a partition B holding nothing but
I_PCM samples was left out of the stream), checks
the decoder against every stream that has a reference, and with `FOLDER
--write` puts its output beside the 25 that have none (FREH10-1, FREH10-2,
ten Hi422 and the 13 4:4:4 ones) as STREAM_jm_dec.yuv, 8.4 GB in all (RGB
streams, which JM writes as R, G, B, in the coded planes' order G, B, R).
A run takes 1-3 minutes and should end with 230 passed and none failed;
anything else is a regression. `jm_reference.py FOLDER --encode
build\jm\streams` makes, with JM's encoder, what the conformance set lacks:
switching SP and SI slices (with and without constrained intra
prediction), slice groups in MBAFF, field and frame/field pictures, 4:4:4
coded as one picture (CAVLC, CABAC, 8x8), lossless 4:2:0 and 4:4:4,
4:4:4 field pictures and MBAFF frames, and data partitioning (with
constrained intra prediction and intra macroblocks among inter ones, SP
slices, slice groups, MBAFF, frame/field pictures, and I_PCM from a
picture with a band of noise), 25 streams with JM's decoder's output
beside them, which `h264_conformance.py build\jm\streams` checks the same
way (25 passed; `--encode OUT --only NAME,NAME` makes some of them).
Professional_profiles also has eleven streams from 2008 that aren't zipped
(PPCV444I1-3, PPH444I1-3 and PPH444P1-5_2008.bits, 845 MB in all; the six
intra ones match the CRCs H.264.1 lists for them): 1080p 14-bit RGB 4:4:4,
whose JM output would take 16 GB, so `jm_reference.py FOLDER --write --crc`
gives each a STREAM_jm_dec.framecrc instead, its frames' Adler-32s, checked
as FFmpeg's are. Each in a folder of its own under `build\jvt\streams_2008`
(apart from the 230), `h264_conformance.py build\jvt\streams_2008` checks
them in about 40 seconds (11 passed).

`tests\vpx_vectors.py FOLDER` checks our VP8 and VP9 decoders against
libvpx's own test vectors: put VECTOR.ivf/.webm files with their
VECTOR.md5 in FOLDER (they're at
https://storage.googleapis.com/downloads.webmproject.org/test_data/libvpx/,
named in libvpx's test/test_vectors.cc; not kept here). For each it runs
`gvg --compare VECTOR --yuv OUT`, which writes our decoder's frames as raw
I420 (VP9 from the GPU, read back, or with `--software` from the software
decoder), and compares every frame's MD5 with the expected one. IVF, libvpx's raw frame container, opens like any other
file. The same script checks the AV1 decoder against libaom's test vectors
(https://storage.googleapis.com/aom-test-data/, named in libaom's
test/test_vectors.cc; all 244 there now pass, with our SIMD and with
`--no-simd`, on one thread, six and all: `--threads N` passes on gvg's).
Without `--software` AV1 takes the GPU where it has an AV1 decoder;
`--gpu-dry-run` takes the GPU path without one (see [the `--compare` tool](compare.md)), and
fails a vector on any mismatch it reports.

`tests\dav1d_testdata.py FOLDER` checks the AV1 decoder against a folder of
dav1d's own test data (https://code.videolan.org/videolan/dav1d-test-data,
not kept here; `build\dav1d_data\8-bit\data` holds its `8-bit/data`): the
folder's `meson.build` gives each stream the MD5 dav1d's tests expect, one
over every output picture's planes, without film grain and with every
spatial layer, which `gvg --compare STREAM --yuv OUT --no-grain
--all-layers` writes: the pictures the player gets (4:2:0), or for 4:2:2
and 4:4:4, which the player averages down to 4:2:0, the decoder's own planes,
which `--yuv` writes in their place (as for H.264 and HEVC). All 358 streams
of `8-bit/data` match (317 in 4:2:0, 41 in 4:2:2 or 4:4:4), and all 71 of
`10-bit/data` (`build\dav1d_data\10-bit\data`: 15 in 4:2:0, 15 in 4:2:2, 41
in 4:4:4), with our SIMD and with `--no-simd`; through `--gpu-dry-run` too
(which also logs what each uses: 41 of the 8-bit ones use super-resolution,
4 scaled references). libaom's vectors are all 4:2:0, so these are the only
check of AV1's 4:2:2 and 4:4:4 here.

`tools\av1simd\check.py [N] [--seed S] [--only GROUP] [--no-avx2]` runs every SIMD
function of the AV1 decoder (through `build\av1simdtest.dll`, or the DLL
`AV1SIMDTEST_DLL` names, such as Visual Studio's) against its C
function on N random cases each (default 2000), as dav1d's checkasm does,
and needs the outputs to match exactly: the picture with a guard band around
the block, and what is left in buffers the function clears. Groups: `itx`
(the inverse transforms, every size and type), `cdef`, `mc` (the 8-tap put
and prep, every filter pair, size and fraction; the scaled ones and
bilinear, with steps over the whole range reference scaling allows, 64 to
2048 in 1/1024 pixel; warped motion; edge extension of blocks inside,
across and outside each edge of pictures of every size; and super-resolution
upscaling at every scale the decoder allows, and wider ones), `lf`
(the deblocking filter), `lr` (the Wiener filter and the three
self-guided filters, every edge case), `ipred` (every intra predictor
and directional angle, with and without edge filtering, chroma from luma
and palette), `comp` (compound prediction at every block size, w_mask
at each subsampling, and the inter-intra and OBMC blends) and `fg` (film
grain: the luma and chroma grain templates and their application, with
and without overlap, from random parameters), each at 8, 10 and 12 bits,
747 functions in all. `--no-avx2` hides AVX2 from the SIMD side, to check
the SSE4.1 versions of the functions that have both (compound prediction,
the Wiener filter, the grain templates and the grain's application). The inputs include the extremes that
the C clips or wraps: the coefficients' full range, pictures of 0 and
maximum alternating, self-guided strengths beyond the table's,
chroma-from-luma AC values over the whole 16-bit range, compound
intermediates from the C's prep, over the whole 16-bit range and at its
ends, and for film grain above 8 bits, pixels past the row's width beyond
the bit depth (as a picture's padding may hold).
`--bench` times each C function against its SIMD.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
