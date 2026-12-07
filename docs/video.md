# 🎞️ Video decoders

[🏠 README](../README.md) · [📚 All docs](README.md)

Every video format GVG decodes with its own code, and how each one was checked. For the files they come in, see [Files and discs](containers.md).

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## HEVC (H.265)

- **Our own HEVC (H.265) decoder.** It reads MP4, Matroska, AVI, FLV and MPEG program and transport
  stream files with our own readers ([Files and discs](containers.md)), and raw HEVC streams (.hevc, .h265, .265, .bit:
  Annex B byte streams, split into access units by their NAL units and
  timed in output order), and has an HEVC parser:
  parameter sets, slice headers, picture order count, reference picture sets,
  decoded picture buffer and output order. The pixels are reconstructed either
  by the GPU's HEVC engine through D3D11 video decoding, or by our own
  **software decoder** (Main, Main 10 and the range extensions' profiles:
  monochrome, 4:2:0, 4:2:2 and 4:4:4 at 8 to 16 bits, luma and chroma
  depths may differ) when there is no GPU decoder, for what the GPU can't
  decode, or with `--no-hwdec`. No Media Foundation and no codec pack are involved, so phone
  HEVC videos play on a stock Windows install. Files whose B-frames lack
  composition offsets (MP4s Windows writes from hardware encoders) get
  their pictures' times back in order.
- The software HEVC decoder is **bit-exact**: `gvg --compare` decodes a
  file on the GPU and in software and compares every pixel. It covers CABAC,
  intra prediction, merge/AMVP/TMVP motion, weighted prediction, scaling
  lists, transforms, deblocking and SAO, with SSE2 for transforms, motion
  compensation and SAO. Frame threading decodes several pictures at once:
  a heavy 1080p phone clip decodes at about 36 fps on one core and 146 fps
  on six (Core i5-9600K).
- **10-bit HEVC (Main 10) in software.** The sample code (intra
  prediction, interpolation, weighted prediction, residuals, deblocking,
  SAO, PCM) is built twice from templates: for 8-bit pictures as before,
  and for 16-bit samples with the bit depth applied at run time, the
  quantiser, interpolation, prediction and filter thresholds following it.
  SSE2 covers 10-bit interpolation (32-bit sums through `pmaddwd`),
  prediction, the inverse DCT and the P010 copy for display. It is
  bit-exact on all 11 of the JCT-VC Main 10 conformance bitstreams
  (weighted prediction, 10-bit luma with 9-bit chroma and transform skip,
  negative QPs in deblocking, initial QP -38, WPP with 64, 32 and 16-pixel
  CTBs; checked against their MD5s with `tests\hevc_conformance.py`), and
  pixel-identical to the GPU on Main 10 from the GPU's own encoder, also
  after seeking. 1080p Main 10 decodes at about half the 8-bit speed:
  85 fps on one core, 314 on six for a test clip.
- **The HEVC range extensions in software** (the RExt profiles of HEVC
  version 2): monochrome, 4:2:2 and 4:4:4 (RGB too) at up to 16 bits, and
  their coding tools. These are transform skip up to 32x32 with residual
  rotation and its own significance contexts, implicit and explicit RDPCM,
  cross-component prediction, chroma QP offset lists, extended precision
  (coefficients of up to 23 bits, transformed in 64-bit arithmetic),
  persistent Rice adaptation, CABAC bypass alignment, intra smoothing
  switched off, high-precision weighted prediction offsets and SAO offset
  scaling. 4:2:2 chroma is two square blocks per transform unit, with its own
  intra mode mapping; 4:4:4 chroma is coded like luma, with a chroma mode per
  partition of NxN CUs. For display, 4:2:2 and 4:4:4 are averaged down to
  4:2:0, and RGB (matrix_coeffs 0) is turned into BT.709 YCbCr. That last
  conversion is unplayed: no conformance stream signals RGB. It is bit-exact on all 49 JCT-VC
  RExt conformance bitstreams, from 8 to 16 bits (`tests\hevc_conformance.py`).
  HM, the reference decoder, built here by `tests\hm_reference.py`, shows
  where a picture first goes wrong. Inter prediction above 12 bits (only
  Monochrome 16 allows it) isn't decoded: its intermediates are kept in
  16 bits. The GPU path stays Main and Main 10.
- **Picture output as the standard has it** (C.5.2), for both HEVC paths:
  the "bumping" process (the reorder limit and a full DPB) and the
  pictures it lets go. An IRAP that starts a sequence mid-stream discards
  the pictures still waiting when `no_output_of_prior_pics_flag` says so, and
  always after an end of sequence. An end of sequence takes effect after the
  picture it follows.
- **Picture size and format changes mid-stream** (HEVC and H.264, on the GPU
  and in software). A new coded video sequence may bring an SPS of another
  size, bit depth, chroma format or interlacing; an SPS may even come again
  with the same id and another size. Every picture carries its own format
  to the renderer, so pictures of the old format still waiting for output,
  in the player's queue or on screen stay as they are. Software frames are
  made anew as their surfaces come free, and GPU surfaces get a new
  texture array while the old one is kept until its last picture is
  released. `tests\format_change.py` joins conformance streams that change
  at every joint (QCIF to 720x480 MBAFF to CIF field pictures, 8 to 16 bits,
  4:0:0 to 4:4:4) and checks that they decode frame for frame as their parts
  do. Decoding moves between the GPU and software with the format: a
  sequence the GPU can't decode (4:2:2, 10-bit H.264, the HEVC range
  extensions) goes to the software decoder, and the next one it can goes
  back to the GPU (unless the GPU lacks the decoder altogether, or
  `--no-hwdec`). The slices are kept as NAL units and copied into the GPU's
  bitstream buffer only when the GPU decodes the picture, so either decoder
  can take any picture; each picture goes out as what it was decoded into,
  a GPU surface or a software frame. An end of sequence takes effect after
  the picture it follows in H.264 too.

## H.264 (AVC)

- **Our own H.264 (AVC) decoder**, the same way: our parser, picture order
  counts (types 0-2), frame_num gaps, sliding-window and MMCO reference
  marking and output order, with the pixels from the GPU (D3D11) or from our
  **software decoder**: CAVLC and CABAC, all intra modes, P and B
  macroblocks with spatial and temporal direct prediction, explicit and
  implicit weighted prediction, 4x4/8x8 transforms, scaling matrices,
  I_PCM and deblocking (Baseline, Main and High profiles; in software also
  Extended, High 10, High 4:2:2 and High 4:4:4, lossless included, from
  monochrome to 4:4:4 and 8 to 14 bits). Interlaced video is ours too, on the GPU and in
  software: field pictures (a frame's two fields decoded into one surface)
  and MBAFF frames, whose macroblock pairs are each coded as a frame or as
  two fields (scans and CABAC contexts chosen per macroblock, neighbours
  found across pairs coded the other way, deblocking along such edges).
  8-bit interlaced frames are deinterlaced on the way out by a pixel shader
  that follows MPEG-2's rule (below); `--no-deinterlace` shows them woven,
  as 10-bit ones always are. The GPU's H.264 decoder takes only 8-bit
  4:2:0, so deeper pictures and other chroma formats decode in software,
  whose sample code is built twice from templates as HEVC's is: for 8-bit
  pictures, and for 16-bit samples with the bit depth applied at run time
  (the quantiser, clipping, deblocking thresholds and weighted-prediction
  offsets following it), out as P010. 4:2:2 has chroma of full height:
  macroblocks of 8x16 chroma samples, its own chroma DC transform and
  codes, intra and inter prediction and deblocking edges to match; the
  player gets it averaged down to 4:2:0 (in interlaced video, each field's
  lines with its own). Monochrome pictures get mid-gray chroma, as the
  reference decoder writes them. 4:4:4 codes its chroma as luma: Cb and Cr
  take luma's intra modes, interpolation, transforms (8x8 too), Intra16x16
  DC, deblocking and CABAC coding, with their own QP, scaling lists and the
  contexts 4:4:4 adds (`src\h264_cabac_init444.h`, from the JM reference
  software by `tools\h264_cabac444.py`, which checks JM's luma values
  against ours first); with separate colour planes each plane is decoded
  as a monochrome picture of its own (macroblocks, motion and deblocking
  its own). Lossless macroblocks (qpprime_y_zero_transform_bypass_flag at
  QP'Y 0) add their levels as they stand, accumulated along rows or columns
  after horizontal and vertical intra prediction (8.3.5.1), in any chroma
  format. The player gets 4:4:4 averaged down to 4:2:0, and 4:4:4 coded as
  G, B, R (matrix_coefficients 0) turned into BT.709 YCbCr first. The Baseline and Extended profiles' slice
  groups (FMO: all seven kinds of map, in frames, fields and MBAFF frames)
  and slices in any order (ASO) decode in software too, and so do the
  Extended profile's SP and SI slices, switching ones included, whose
  macroblocks transform their prediction and requantise it with the coded
  levels, and its data partitioning: a slice's partition A holds the
  macroblocks' types, modes, motion and QP changes, B the residual of its
  intra macroblocks (and I_PCM samples) and C that of its inter ones, each
  read by a reader of its own in step with A. With constrained intra
  prediction an intra macroblock counts the blocks of inter neighbours as
  holding no coefficients (9.2.1), and a missing B or C leaves its
  macroblocks without their residual, as the reference decoder does. The
  GPU's decoder has none of these, so such streams go to software. A
  picture's slices are found by their headers, as 7.4.1.2.4 says, not by
  which comes first.
  Raw H.264 streams play like any file (Annex B byte streams, recognised by
  their contents: .264 and .h264 files, and the conformance suite's .26l,
  .jsv and others), as do H.264 tracks in MP4, Matroska, AVI, FLV, MXF and MPEG
  streams. A raw stream's field pictures each take half a frame's time, so
  that seeking lands where the decoded frames' times say. SSE2 does the 8-bit motion compensation, 8x8 transforms and
  deblocking (above 8 bits it is plain C), with the same frame threading:
  1080p phone video decodes at about 50 fps on one core and 238 fps on six.
- The H.264 decoders are **bit-exact on the JVT conformance bitstreams**
  (ITU-T H.264.1; `tests\h264_conformance.py`, see [Testing](testing.md)). Of the 230
  streams (the AVC and FRExt sets without the alpha streams, the High
  4:2:2 set, and the professional profiles' High 10 intra, High 4:2:2
  intra and 13 High 4:4:4 and CAVLC 4:4:4 streams), the software
  decoder matches the reference output frame for frame on all 230, and so
  does the GPU path (slice groups, SP slices, High 10, 4:2:2, 4:4:4,
  lossless and monochrome falling back to software): progressive, field
  and MBAFF streams, CAVLC and CABAC, temporal direct prediction, explicit
  and implicit weighting, many references and slices, slice groups and
  arbitrary slice order, SP slices, High 10 and 4:2:2 at 8 and 10 bits
  (intra, P and B pictures, at 10 bits field and MBAFF too), 14-bit 4:4:4
  with separate colour planes (intra, P and B pictures, lossless ones with
  slice groups, RGB) and monochrome. Where a stream comes without reference
  output (the High 10 and High 4:2:2 intra streams, and High 4:2:2 intra
  Hi422FR1 and FR6), FFmpeg's checksums for it stand in; where there are
  none either (FREH10-1 and -2, 10-bit 1080p, the ten High 4:2:2 streams
  with P and B pictures, and every 4:4:4 one), the JM reference decoder's
  output does (`tests\jm_reference.py`: JM 19.0 built from source with one
  bug of its SP chroma fixed, which then matches all 189 of the other
  streams' reference outputs and all 16 of FFmpeg's checksums). The
  conformance set has no switching SP or SI slices, no slice groups in
  interlaced video, no 4:4:4 coded as one picture or interlaced, and no
  data partitioning: 25 streams JM's encoder makes with them (4:4:4 CAVLC
  and CABAC, 8x8 too, lossless 4:2:0 and 4:4:4, 4:4:4 field pictures and
  MBAFF frames; partitioned slices with constrained intra prediction, SP
  slices, slice groups, MBAFF, field pictures and I_PCM) match JM's decoder
  too; 4:4:4 MBAFF frames with field macroblocks remain unchecked, as JM's
  encoder can't make them. The professional profiles' eleven 2008 streams,
  1080p 14-bit RGB 4:4:4 coded as one picture (CAVLC 4:4:4 Intra, and High
  4:4:4 intra and with P pictures, CAVLC and CABAC; 120 frames each), match
  JM's decoder too, frame by frame by checksum. Run with 8-bit pictures kept in 16-bit samples
  (`--16bit`), the code used above 8 bits passes the same. Phone videos
  and test streams from Windows' encoders match the GPU too, and streams
  damaged at random (1,907 runs: 8 to 14 bits, CAVLC and CABAC, 4:2:0,
  4:2:2, 4:4:4 and monochrome, lossless, slice groups, SP and SI,
  partitions lost, cut short, repeated or swapped, and field streams
  missing slices) decode without a crash or a hang.

## VP8

- **Our own VP8 decoder** (WebM, Matroska, IVF, AVI and FLV), in software: the boolean
  decoder, the frame and probability headers (segmentation, loop filter
  deltas, quantisers, golden and alt-ref updates, saved probabilities),
  key frame and inter modes with the near-vector search and split motion
  vectors, coefficient tokens from up to eight partitions, intra prediction
  with VP8's edge rules, six-tap and bilinear motion compensation reaching
  past the picture's edges, the inverse WHT and DCT, and the normal and
  simple loop filters, one macroblock row behind. It follows RFC 6386's
  reference decoder, and libvpx where the two differ. The loop filter and
  motion compensation use SSE2: 1080p decodes at about 200 fps on one core
  (Media Foundation's VP8 decoder dropped a quarter of the frames playing
  the same files). It is pixel-identical with Media Foundation on 23 WebM
  screen recordings (11,112 frames: all ten subblock modes, split vectors,
  golden and alt-ref prediction) and on browser-encoded streams (odd and
  tiny sizes, 0.1-12 Mbit/s, temporal layers, segmentation, frequent key
  frames), also after seeking; and bit-exact on all 62 of libvpx's VP8
  test vectors (hidden alt-ref frames, up to eight token partitions,
  segmentation, sharpness, the simple filter and the other bitstream
  versions, odd and tiny sizes).

## VP9

- **VP9** (WebM, Matroska, MP4, IVF, AVI and FLV), without the Store's VP9 extension, **on
  the GPU** where it decodes the stream: our demuxers, superframe splitting,
  the uncompressed frame
  header (sizes, the eight reference slots, loop filter deltas, quantiser,
  segmentation, tiles) and DXVA's picture parameters; the GPU's VP9 engine
  parses the compressed header, keeps the probability contexts and
  reconstructs the pixels. Profile 0 and profile 2 (10-bit, to P010), up to
  4K. Pixel-identical with Media Foundation on browser-encoded streams (96x64
  to 3840x2160 and odd sizes, 0.2-15 Mbit/s, 2-8 tile columns, temporal
  layers with error resilience, frequent key frames, 10-bit), also after
  seeking; and bit-exact on 49 of 50 of libvpx's VP9 test vectors
  (superframes with hidden alt-ref frames, frames shown again, intra-only
  frames to start from, segmentation, compound prediction, two probability
  contexts, lossless, up to 16x4 tiles, frame-parallel mode, sizes from
  8x8, frames changing size without a key frame, spatial layers, 10-bit).
  The other one has 19200-pixel-wide frames, beyond the
  GPU's decoder. As libvpx does, a packet shows only its last shown frame,
  and the decoder is made for the largest frame of the first packets.
- **VP9 in software** everywhere else (no VP9 GPU decoder, `--no-hwdec`,
  12-bit, 4:2:2, 4:4:0, 4:4:4): a port of libvpx's decoder, all four
  profiles at 8, 10 and 12 bits, bit-exact on all 314 of libvpx's VP9 test
  vectors (including the 19200-pixel frames, every chroma format and bit
  depth, reference scaling, odd sizes from 8x8, up to 16 tile columns).
  Tile columns decode in parallel and the loop filter runs as a wavefront
  of superblock rows. At 8 bits, motion compensation uses SSSE3 (SSE2 on
  older CPUs) with both filter passes in registers, and the inverse
  transforms and loop filter use SSE2; 10 and 12 bits are plain C. On a
  six-core i5-9600K, 1080p from a single tile decodes at about 90 fps on one
  thread and 110 on six, and 4K in eight tile columns at about 150. The
  player gets NV12 or P010 (other chroma formats averaged down to 4:2:0).

## AV1

- **AV1** (MP4, Matroska/WebM, IVF, AVI and FLV), on the GPU where it decodes AV1 and
  in software otherwise, without the Store's AV1 extension. In software it is
  a port of dav1d 1.5.4, VideoLAN's AV1 decoder (BSD licence,
  see below), in `src/av1`. Its C code is kept as it is apart from what
  touches the system (our heap, logging and Win32 threads instead of the C
  runtime and pthreads, and no assembly) and the hooks that let it parse
  for the GPU (below). That covers all of AV1: 8, 10
  and 12 bits, 4:0:0 to 4:4:4, every intra and inter tool, palette and
  intra block copy, the loop filter, CDEF, loop restoration,
  super-resolution, film grain (applied to the output) and scalable
  streams (the top layer is shown), with dav1d's frame, tile and
  post-filter threads. It is bit-exact on all 242 of libaom's test vectors
  (8 and 10 bits, every size from 16x16 to 226x226, intra block copy,
  motion field projection, size changes, film grain, SVC, monochrome), on
  one thread and on six, and through the player's backend. The player gets
  NV12 or P010 (monochrome with grey chroma, 4:2:2 and 4:4:4 averaged down
  to 4:2:0); an 8-bit picture of even size goes out with the decoder's own
  luma plane, the output frame holding the picture until the player hands
  it back, so only its chroma is copied (interleaved). That made Chrome's
  1080p and 4K streams 1.04 and 1.05 times faster to decode, on one thread
  and on all, and lowered the player's peak memory on them (156 MB from
  167, 396 from 444). dav1d's assembly isn't used; in its place, our own SIMD
  (`src/av1/x86_*.c`, intrinsics, each checked against the C on random
  input by `tools/av1simd`, as dav1d's checkasm does) covers its hottest
  work at every bit depth: symbol decoding and deblocking in SSE2, the
  inverse transforms in AVX2 (itx_1d.c's own expressions in 32-bit lanes,
  so they match the C for any input), motion compensation (8-tap, warped
  and scaled, the last with each column's position and filter set up once
  per block and the rows above kept in a ring) in SSSE3 and SSE4.1, edge
  extension and super-resolution upscaling in SSE4.1 (the upscaling's
  column positions and filters set up once per strip of 64 columns; at 8
  bits its sums are 16-bit, because each pair of taps has one of each sign
  and the total's wrap is undone by an offset), CDEF in
  SSE4.1, the Wiener filter in SSE4.1
  and AVX2, the self-guided restoration filters in AVX2 (the C's own drivers, written
  out by `tools/av1simd/gen_sgr_drivers.py`, with each row of A and B kept
  as the terms the finishing filters take from it, so each pixel reads
  three of them instead of nine), intra prediction in SSE4.1 (every
  predictor, chroma from luma and palette; the directional ones read a
  padded copy of their edge, so steep angles need no masking), and
  compound prediction in SSE4.1 and AVX2 (the average, weighted, masked and
  self-masking blends of two predictions, in 32-bit sums or with
  saturation only where the result clips, so they match the C for any
  intermediates; and the inter-intra and OBMC blends), and film grain in
  SSE4.1 (the grain templates, their random numbers made 8 at a time and
  the auto-regressive filter's taps from the rows above summed 8 values at a
  time, its rows made in diagonal order so that the serial chains of up to
  8 independent pieces of rows step along together, a piece in each lane;
  and the grain's application to luma and each chroma subsampling, the
  scaling table read a value at a time), with the templates' random values
  (a gather of 8) and the application in AVX2
  too (at 8 bits the 256-entry scaling table is 16 pshufb tables picked by a
  tree of byte blends, 32 lookups in 35 instructions; above that, the table
  is expanded per call into dwords, each entry already shifted for the
  multiply and held in both halves, so two gathers and a blend give 16
  lookups in order).
  On a six-core i5-9600K,
  before the transforms, Wiener, warp and 10-bit work, streams from
  Chrome's AV1 encoder decoded at about 105 fps at 1080p and 30 fps at 4K
  on one thread, 410 and 120 fps on six.
  On a Ryzen 7 7730U laptop that work (with faster small copies and an SSE2
  copy of the pictures out) took them from 111 to 139 fps at 1080p and 29
  to 36 at 4K on one thread (they are limited elsewhere on all 16 threads:
  439 to 449, 111 to 117), libaom's good-quality 8-bit test vectors 1.3 times
  and its 10-bit ones 1.8 times faster. Self-guided restoration in AVX2
  (3.4 to 4.6 times its C) then made the 10-bit vectors another 1.1 times
  faster (the 8-bit ones hardly use it), and intra prediction in SSE4.1
  (1.2 to 8 times its C, the most on larger blocks) another 1.03 times at
  8 bits and 1.04 at 10. Compound prediction in SSE4.1 (1.4 to 12 times
  its C, which GCC already vectorises in part) made the vectors that use it
  most (libaom's two-pass size-change ones) 1.1 times faster; Chrome's
  real-time streams hardly use it. Film grain in SSE4.1 (2.9 to 6 times its
  C) made libaom's two film grain vectors 1.3 times faster (it was 30% of
  their decoding, now 10%), and AVX2 versions of compound prediction and
  the Wiener filter (1.5 to 3 and 1.5 times their SSE4.1) another 1.03
  times on the compound-heavy vectors and 1.01 on the quantizer ones. The
  grain's application in AVX2 (at 8 bits 2 times its SSE4.1 on luma and 4:4:4
  chroma, 1.6 on subsampled chroma, whose two rows share a lookup; at 10 bits
  1.2 times on luma and 1.1 to 1.25 on chroma, where plain gathers of the
  byte table had been no faster than single reads) made the 8-bit film grain
  vector another 1.035 times faster and the 10-bit one 1.017 (grain is only a
  tenth of these small vectors' decoding). Scaled motion compensation (4 to
  5.6 times its C at 8 bits, 3.3 to 4.1 at 10) made libaom's two-layer SVC
  vectors, where it was a fifth of the decoding, 1.17 times faster. Faster
  grain templates (the luma and 4:4:4 ones 1.45 times, subsampled chroma 1.3,
  whose short rows leave few pieces to run together) don't show in those
  film grain vectors' decoding, where the templates are about 2% of it.
  Super-resolution upscaling (12 to 14 times its C) and edge extension (1.1
  to 1.5 times; the C already used the fast small copies, and both are
  limited by stores) were the last of the DSP functions in C. libaom's test
  vectors don't use super-resolution, but 41 of dav1d's own test streams do
  (below), and match dav1d's checksums with our SIMD and with the C; so
  does dav1d's issue 172 sample, every frame of it super-resolved, with
  the SIMD, the C and the GPU dry run alike (it has no checksum of its
  own); edge extension runs whenever a motion vector reaches
  past a picture's edge, so the vectors with motion use it (it is 0.1% of
  the decoding of Chrome's 1080p stream). A put whose motion vector is whole
  pixels is a copy, and now moves each row in pieces of the block's width
  rather than calling `memcpy` for it: 2 to 4 times faster on blocks in the
  cache, but no faster on Chrome's streams (within 2%), where those copies
  (4.3% of the 1080p stream's decoding, 5.7% of the 4K one's) wait on reads
  of the reference picture rather than on the calls.

  On the GPU (D3D11 video decoding, DXVA's AV1 profile 0: 8- and 10-bit
  4:2:0), the same decoder only parses, through hooks added to it
  (`src/av1/api.h`): for each frame it hands over the sequence and frame
  headers, the headers its reference slots hold and the tile groups, and
  keeps the slots' headers as decoding would. `src/media_av1.c` fills DXVA's
  picture parameters from them (coding back what dav1d keeps decoded: CDEF
  damping, restoration types in the specification's order, film grain
  coefficients plus 128; the segmentation features' enable bits, which dav1d
  didn't keep, are now kept too), lays each tile's data end to end with a
  tile table pointing into it, and keeps the surface in each of the 8
  reference slots; the GPU does the rest, film grain included. A temporal
  unit shows its last shown frame, as in software with the top spatial
  layer. The decoder is made for the sequence header's largest frame (frame
  sizes may change below it, with scaled references), and made again for a
  later, larger sequence; frames of the old one that the player still holds
  keep their texture. Monochrome, 4:2:2, 4:4:4, 12 bits, `--no-hwdec` and
  GPUs without an AV1 decoder decode in software, and so does a stream whose
  first frame the GPU refuses. This laptop's GPU has no AV1 decoder, so the
  path has only run as a dry run here (`gvg --compare --gpu-dry-run`): all of
  it but the submission, with a software decoder alongside checking what
  each frame's slots hold and which picture each temporal unit shows. All
  242 of libaom's vectors that take the GPU path (all but the two
  monochrome ones) pass it, with no mismatch, as do Chrome's 1080p and 4K
  streams (eight and sixteen tiles) and a seek. Whether a GPU decodes
  correctly from those parameters is still to be seen on a machine with an
  AV1 decoder.

## MPEG-1 and MPEG-2

- **Our own MPEG-1 and MPEG-2 video decoder** (Main and 4:2:2 profiles, in software),
  written from the standards: sequence, GOP and picture headers with their
  extensions, the VLC tables as code strings built into two-level lookups,
  intra and non-intra blocks with both scans, quantiser matrices and
  scales, MPEG-2 saturation and mismatch control (MPEG-1's oddification),
  the IEEE 1180 reference IDCT computed exactly as the reference decoder
  does (double precision, SSE2), frame and field pictures, frame, field,
  16x8 and dual-prime motion compensation, skipped macroblocks, concealment
  motion vectors, D pictures, size changes between sequences, and 3:2
  pull-down timing. Damaged pictures are concealed from the reference
  picture. Interlaced frames are deinterlaced on the way out (motion
  adaptive: the second field's lines are kept where the picture is still or
  smooth, and averaged where the fields' motion would comb), as Media
  Foundation's video processing does; `--no-deinterlace` shows them woven.
  It is bit-exact with the MPEG reference decoder on all 48 of the ISO/IEC
  13818-4 Main Profile conformance streams (raw and remuxed into transport
  streams; see [Testing](testing.md)) and on two real MPEG-1 files (every intact frame,
  through the program stream reader). The 4:2:2 profile (D-10/IMX, XDCAM
  HD422, contribution links) is shown with its chroma lines put together
  two by two (within each field when interlaced), and `gvg --compare --yuv`
  writes its own 4:2:2 planes, which are bit-exact with the reference
  decoder on all nine of 13818-4's 4:2:2 profile streams. Raw .m1v/.m2v
  streams, MPEG program and transport streams, Matroska, MP4, AVI and MXF tracks
  (and QuickTime's HDV, XDCAM and IMX names for them) reach it.

## WMV 9 and VC-1

- **Our own WMV 9 and VC-1 decoder** (WMV3: Simple and Main profile; WVC1:
  Advanced profile, progressive and interlaced; from ASF, AVI and Matroska, and Advanced profile from MP4,
  MPEG-TS and Blu-ray M2TS too, in software), worked
  out with Windows' encoder and decoder as black boxes, without the SMPTE
  specification: the format's outline started as hypotheses, each put to
  Windows on hand-built streams, and every code table was measured by
  walking Windows' decoder (`tools/wmvprobe`). It does I, P, B, BI and
  skipped frames, one and four vectors, all motion modes, intensity
  compensation, variable transforms, quantiser changes per macroblock, loop
  filtering, overlap smoothing, range reduction, range mapping and slices,
  and the rules Main profile only has by accident (its loop filter's
  neighbours, and B-frame vectors limited at half the macroblock's position).
  It is pixel-identical with Windows on Windows' encoder's streams (64x64 to
  1080p, 100 kbit/s to 40 Mbit/s, several encoder settings, with and without
  B frames), on whole files from that encoder, from the start and from each
  key frame, and on random streams built to cover what the encoder leaves
  out (every header option, BI frames, intensity compensation, vectors up to
  the longest). No file from any other encoder has been tried, as none was at
  hand. It decodes 1080p at 55-72 fps on one core (Windows' decoder: 120-145).
  It departs from Windows on purpose in one place: a range-reduced frame
  followed by a full-range one, which Windows sometimes shows expanded twice
  (it varies run to run). Two kinds of stress stream still differ, neither
  seen from an encoder: coefficients out of range (a few samples; Windows
  wraps at 16 bits), and vectors with RTM=0 (old beta streams, some cases).
  Windows sometimes drops a B frame of a random stream with extended-range
  vectors; the frames around it match. Interlaced Advanced profile
  (`tools/wmvprobe/interlace_survey.md` is the survey: Windows' encoder
  makes every kind, through two of its property-store keys): its progressive
  pictures, interlaced frames (I, BI, P and B) and field pairs (I, BI, P and
  B fields, P fields' intensity compensation included) decode the same as
  Windows, on random streams of every kind and on Windows' encoder's streams
  at every size tried (176x144 to 1280x720, odd sizes too, with and without B
  frames). The player decodes interlaced VC-1 itself now, deinterlacing as
  for H.264 (`--mf-interlaced-vc1` leaves it to Media Foundation as before).
  Not decoded: Main profile's multiresolution, X8 intra, sync markers,
  TRANSTAB and FASTTX=0. In MPEG-TS (SMPTE RP 227: stream_type 0xEA, or a
  'VC-1' registration descriptor) the stream is cut into frames at its frame
  start codes, the headers before a frame going with it, and decoding starts
  at a sequence header or entry point; in MP4 (SMPTE RP 2025) the 'dvc1' box
  gives the sequence header and entry point. `tools/wmvprobe/vc1_containers.py`
  writes Windows' encoder's streams (progressive and interlaced, with and
  without B frames) into MPEG-TS, M2TS and MP4 (samples with and without start
  codes) and plays them through the player's demuxers: every frame the same as
  Windows' decoder on the same frames, 20 of 20 files, from the start and from
  a seek to 0.9 s. Media Foundation can't open VC-1 in MPEG-TS at all; it opens
  the MP4s (decoding on this laptop's GPU) and agrees with ours on the
  progressive ones and the interlaced ones without B frames, but not on the
  interlaced ones with B frames (25 and 39 of 48 frames differ), where ours is
  Windows' software decoder on the same frames exactly. No VC-1 MPEG-TS or MP4
  file from other software has been tried, as none was at hand.

## WMV 7 and WMV 8

- **Our own WMV 7 and WMV 8 decoder** (`src/wmv8.c`: fourccs WMV1 and WMV2, from
  ASF, AVI and Matroska, in software), worked out the same way with Windows'
  encoder and decoder as black boxes (`tools/wmv8probe`, whose README has the
  evidence for every table and rule): WMV 7's key and P frames (DC and AC
  prediction, three escape forms, the MPEG-2 reference decoder's fast integer
  transform with its 32-bit wrapping, half-pixel motion with alternating
  rounding, inter-intra prediction at low rates and sizes, slices), and WMV 8's
  additions (skip maps, its own macroblock tables, MPEG-4 Part 2's deblocking
  filter as its loop filter, a four-tap sub-pixel filter with a quarter-pixel
  step, 8x4 and 4x8 transforms, a choice of vector predictor). Against Windows:
  every picture the same on 720 random sequences with every option at random
  (1303 pictures) and on its encoder's streams at five sizes and three bit rates
  each, and `--compare --ref mf` finds every frame of `mktestvid --wmv7`/`--wmv8`
  files identical. WMV 8's X8 key frames too (`src/wmv8x8.c`: another intra
  coding, which Windows' encoder uses at low bit rates below 640x480: spatial
  prediction from neighbouring pixels in twelve directions, sixteen DC and 32 AC
  code tables, a quantisation matrix, its own in-loop deblocking), measured the
  same way: every picture the same on random X8 frames at every quantiser (1-31)
  with and without the loop filter, and on 96 of Windows' encoder's low-rate
  streams, 60 of them starting with an X8 frame (quantisers 7 to 30), P frames
  included.

## Microsoft MPEG-4 (DivX 3, v1 and v2)

- **Microsoft MPEG-4 v3 ("DivX 3")** in the same decoder (fourccs MP43, DIV3,
  DIV4, MPG3 and the like, from AVI, ASF and Matroska), worked out against
  Windows' MPEG-4 v3 decoder (`tools/mp43probe`, whose README has the
  evidence). It turned out to be WMV 7's macroblock layer, tables and transform
  with a rule set of its own: a shorter picture header, MPEG-4 Part 2's DC
  scaler, ties of the DC prediction taken from the top, MPEG-4's zigzag and
  alternate scans, its own escape lengths (the second form differing between
  intra and inter blocks), slices that cut DC and AC prediction (as many as the
  first key frame says: Windows ignores later key frames' slice codes), and WMV
  7's rounding flag moved to a trailer after the key frame's macroblocks, read
  only when 17 bits or more are left there. Windows has no MPEG-4 v3 encoder, so the WMV 7 models
  were changed into MPEG-4 v3 ones as each rule was found; against Windows:
  every picture the same on 30 random sequences with every option at random
  (up to 96x80, a key frame and up to four P frames) and on 96 random key frames, and `tests/mp43_check.py`'s clips (AVI as MP43 and DIV3,
  Matroska) are exact through the player, after a seek too, and the same as
  Windows' own AVI playback frame for frame.
- **Microsoft MPEG-4 v2 and v1** in the same decoder too (fourccs MP42 and DIV2,
  MPG4, MP41 and DIV1, from AVI, ASF and Matroska), worked out against Windows'
  MPEG-4 decoder (`tools/mp42probe`, whose README has the evidence). Unlike v3
  they turned out to be H.263's macroblock layer with MPEG-4 Part 2's code
  tables (the intra coefficient table for intra luma blocks, the inter one for
  all others), DC differences in MPEG-4's size codes with every bit inverted,
  a DC scale of 8, and v3's transform, motion compensation and vector range
  (-63 to 63 half samples). v2 has chroma pattern codes of its own in key frames,
  a type table of its own in P frames (with one entry that leaves the luma
  pattern uninverted), AC prediction and v3's DC prediction, slices and escapes;
  v1 has 37 unread bits before each picture (a start code and a picture number),
  H.263's macroblock type codes (all but plain inter read as intra), an inverted luma pattern on every macroblock of a P
  frame, DC prediction from the previous block in the row, H.263's escape, and
  uncoded intra blocks whose pixels wrap rather than clip. Windows has no
  encoder for either, so every frame came from models built up rule by rule;
  against Windows: every picture the same on 150 random sequences of each
  (up to 96x80, sizes not a multiple of 16 too, key frames and up to five P frames,
  every option at random), and `tests/msmpeg4_v12_check.py`'s clips (AVI under
  each name, Matroska) are exact through the player, after a seek too, and the
  same as Windows' own AVI playback frame for frame.
  On 14 real files of all three versions (AVI and ASF, from FFmpeg's public
  samples: Microsoft's, DivX 3's and FFmpeg's encoders), every picture is the
  same as Windows' decoder makes of the same frames, apart from one damaged frame
  in a file kept for its damage, which Windows drops whole and ours decodes up
  to where it breaks (`tools/mp42probe/real_files.py`). They turned up v3's
  rounding trailer, which the hand-built frames never had.

## MPEG-4 Part 2 (DivX, Xvid)

- **Our own MPEG-4 Part 2 decoder** (`src/mpeg4.c`: DivX 4 to 6, Xvid and the
  like; Simple and Advanced Simple profile; from AVI, MP4, Matroska, MXF and
  MPEG-TS/PS, in software), worked out with Windows' decoder as
  a black box and without the standard. Windows has no encoder for it, so
  every test stream was built by hand; Windows' post-filter was turned off
  so its pictures could be compared, and every code table was measured by
  walking its decoder (`tools/mp4vprobe`). It does I, P and B VOPs, H.263
  and MPEG quantisation (default and loaded matrices), DC and AC prediction,
  intra_dc_vlc_thr, one and four vectors, half and quarter samples, direct,
  interpolated, forward and backward B macroblocks, quant changes, video
  packets (resync markers, with the header extension), empty VOPs, DivX's
  packed B frames, interlaced video (field DCT, the alternate scan, field
  prediction in P and B frames, field direct mode, with quarter samples too),
  global motion compensation (Xvid's and DivX's GMC: S VOPs with one to three
  warping points at any accuracy), and data partitioning with or without the
  reversible codes (as phones and cameras write MPEG-4). Sizes that aren't multiples of 16 predict from the decoded
  macroblocks past the picture's edge, as Windows does. Timestamps given in decode order (AVI's
  chunks) come out in display order. Windows' IDCT is a fixed-point one and
  ours is the exact one, so pictures differ from Windows' by 1 here and there
  (2 once prediction carries it on). Media Foundation's playback also deblocks
  and derings MPEG-4 Part 2 pictures by default (up to 8 off a decoder that
  follows the standard), which `gvg --compare --ref mf` now turns off
  (CODECAPI_AVDecDisableVideoPostProcessing): on the test clips, key frames are
  then within 1 of ours, the rest within 2. Against Python models of the measured
  rules, ours is exact: on hundreds of random streams of every kind, each tool
  measured on its own, and on real
  pictures encoded through those models (`tools/mp4vprobe/clips.py`) in each
  container, from the start and after a seek. On a 720p stress stream (every
  macroblock coded, 24 Mbit/s) it decodes 124 frames a second on one core, 88
  with quarter samples; Windows' decoder 265-280. No file from a real DivX or
  Xvid encoder has been tried, as none was at hand. Where Windows goes wrong,
  ours follows the format instead: B frames with quarter samples whose field-
  predicted macroblocks (one direction) carry coefficients get the top field's
  residual on both fields in Windows, and Windows breaks B frames in layers with
  the reversible codes. Not decoded, and so left to Media Foundation: static
  sprites, GMC with brightness changes, interlacing or data partitioning
  together with GMC, interlacing with data partitioning, shapes other than
  rectangles, and H.263's short header (which our H.263 decoder takes). DivX 3
  (`DIV3`) is Microsoft's MPEG-4 v3, another codec, decoded with WMV 7 (above).

## Motion JPEG

- **Motion JPEG video** (`src/media_mjpeg.c`, on the JPEG decoder): AVI (`MJPG`, `AVRN`, `DMB1`, `JPEG`),
  Matroska (`V_MJPEG`, and the AVI names in VfW-style tracks) and MP4/MOV (`jpeg`, `mjpa`); frames without Huffman tables (as AVI's leave them out)
  use Annex K's; interlaced video, two JPEGs a frame, is woven (the top field first) and deinterlaced like
  the rest. Output is NV12 at full range, as JFIF's YCbCr is. On `tests/mjpeg_clips.py`'s clips, 4:2:0 is
  within 1 of Media Foundation's decoder on every frame, and the frames without tables decode identically to
  those with them; 4:2:2's chroma, which both turn into 4:2:0 for the screen, differs by Windows' video
  processor's filter there (ours averages the two rows).

## Theora

- **Our own Theora decoder** (`src/theora.c`, `src/media_theora.c`), written from Xiph.Org's Theora
  Specification (3.2.1, the June 2017 revision): Ogg Theora (`.ogv`) with the audio through our Vorbis
  or Opus decoder; 4:2:0, 4:2:2 and 4:4:4; picture regions of any size offset inside the frame; every macro block
  mode, block-level qi values, INTER_MV_FOUR with uncoded blocks, the zero-length EOB run, runs past 4129;
  0-byte packets hold the frame before. Granule positions place the frames, and a seek bisects on them for the
  key frame the target's position names. Frames are kept as the specification keeps them, the bottom row
  first, so its rules apply as written; the output is NV12 the right way up (4:2:2 and 4:4:4 chroma averaged,
  the decoder's own planes alongside for `--yuv`). `tests/theora_enc.py` is a Theora encoder written from the
  same specification that uses all of that (random Huffman trees with codes up to 31 bits, every token,
  copied quantization ranges...) and reconstructs exactly as a decoder must; `tests/theora_check.py` checks
  ours against it and against Windows' Theora decoder (the Web Media Extensions'). Every frame is identical:
  4:2:0 sample for sample; with an offset picture region, wherever Windows shows it (it leaves out the
  horizontal offset); 4:2:2 and 4:4:4, which Windows turns into NV12 itself, luma for luma, its chroma being
  a fixed 8-tap filter of ours to within rounding. One reading differs: the specification reads a quant
  range's size in ilog(62 - qi) bits, Windows' decoder in ilog(63 - qi) (a bit more where 63 - qi is a power
  of 2). Ours follows the specification, and reads a setup header the other way when only that parses.
  Chained Ogg files play link after link ([Chained Ogg](containers.md#chained-ogg)).

## H.263 and Sorenson Spark

- **Our own H.263 decoder** (`src/h263.c`, `src/media_h263.c`), written from ITU-T Rec. H.263 (01/2005), and
  **Sorenson H.263** (Flash video's "Sorenson Spark", codec 2) from the SWF File Format Specification (version
  19), which describes it as H.263 with its own picture header. H.263 in 3GP and MP4 (`s263`, `h263`), AVI and
  Matroska (`H263` and its other FourCCs), and MPEG-4 Part 2 tracks made of short-header pictures (H.263's
  baseline); Sorenson H.263 in FLV (and AVI or Matroska as `FLV1`). The baseline with GOB headers, the five
  standard sizes and PLUSPTYPE's custom sizes, pixel aspect ratios, picture clocks and rounding type; and the
  optional modes of Annex D (unrestricted vectors, with and without PLUSPTYPE), F (four vectors and overlapped
  prediction), G (PB-frames: the B picture comes out first), I (advanced intra coding), J (deblocking filter),
  K (slices, rectangular and in any order), S (alternative inter VLC) and T (modified quantization). Streams
  using the others (arithmetic coding, reference picture selection, scalability, resampling...) are refused,
  saying which. Sorenson's versions 0 and 1 (its escape codes), sizes up to 65535, disposable frames, four
  vectors and vectors over the edges always allowed. The code tables are taken from the Recommendation's text
  by `tools/h263tables.py`, which checks each. `tests/h263_enc.py` is an encoder written from the same two
  specifications that uses all of it and reconstructs as a decoder must; `tests/h263_check.py` puts its clips
  in every container and checks ours against it through the player, after a seek too: every frame is exact.
  Windows' own decoder (its MPEG-4 Part 2 decoder takes H.263) agrees within the rounding of its fixed-point
  inverse DCT (ours is the exact one; H.263 leaves the arithmetic open) on everything it decodes: the baseline,
  Annex D, PLUSPTYPE's custom sizes and rounding, and Annex F's four vectors, as well as the clips Windows' own
  H.263 encoder makes. It drops Annex F's overlapped prediction (which the Recommendation requires), and
  doesn't do PB-frames, Annexes I, J, K, S and T or MPEG-4 short headers, and there is no Sorenson decoder in
  Windows: those are checked against our encoder only. Three real Sorenson files (from FFmpeg's public test media,
  version 1 at 160x120, 640x480 and 720x306) decode whole, and settled what the SWF specification leaves open:
  its "unrestricted motion vector support is always on" means vectors over the picture's edges (D.1) with the
  baseline's vector differences, not D.2's longer range, which turns one of them to garbage. Sorenson's encoder
  also writes the 7-bit escape level -64 that the specification calls forbidden; ours takes it.

## DV

- **Our own DV decoder** (`src/dv.c`, `src/media_dv.c`), written from SMPTE 314M-2005 and SMPTE 370M-2006: 25 Mb/s
  DV, consumer DV's 525/60 (4:1:1) and 625/50 (4:2:0) and DVCPRO's 625/50 (4:1:1); 50 Mb/s DVCPRO50 (4:2:2, two DIF
  channels a frame); 100 Mb/s DVCPRO HD (four channels: 1080/50i, 1080/60i, 720/50p and 720/60p, two 720p pictures
  to a frame), from raw `.dv` and `.dif` files (DIF frames one after another, which nothing in Windows reads), AVI
  type 1 (`iavs`) and type 2 (`dvsd`, `dv25`, `cdvc`, `dsvd`, `dv50`, `dvh1`), QuickTime (`dvc `, `dvcp`, `dvpp`, `dv5n`,
  `dv5p`, `dvh5`, `dvh6`, `dvhq`, `dvhp`, `dvh2`, `dvh3`), Matroska and MXF. The three passes that spread a video
  segment's bits over its macroblocks, Table 25's codes (four of which are printed a digit short), the 8-8 and
  2-4-8 transforms with the weighting undone in the exact transform, the frame's aspect (4:3 or 16:9) and field
  order from its VAUX packs. Every frame is a key frame and comes out woven, the bottom field first (DVCPRO HD's
  1080i the top), for the renderer to deinterlace. DV's sound too, from its DIF blocks (raw files, AVI type 1,
  QuickTime's `dvca` tracks, MXF): 48, 44.1 and 32 kHz 16-bit and 32 kHz 12-bit nonlinear, invalid samples held as
  Windows holds them; it matches Windows' (which reads it only from AVIs) sample for sample on the 12 real files
  with sound, but for runs of invalid samples at a frame's start, for which Windows makes up a value.
  What IEC 61834 has and SMPTE 314M doesn't (consumer DV's 625/50 macroblock layout) and what the standard leaves
  to the decoder were measured on Windows' DV decoder on frames built by hand (`tools/dvprobe`, whose README has
  the evidence): ours equals a model of the standard to the sample and is within 2 of Windows (whose transform is
  a fixed-point one) on random frames whose bits overflow through all three passes, and takes each macroblock's
  status bits as Windows does (any status but "no error" stops the segment's bits being shared; found on a
  damaged tape). `tests/dv_check.py` checks every container through the player against the model, after a seek
  too, and damaged files; `tools/dvprobe/fuzz.py` decodes thousands of damaged frames against no-access pages. On
  21 real 25 Mb/s files (FFmpeg's public samples: raw DV and DVCPRO, AVI types 1 and 2, QuickTime, Matroska, one
  of a tape with dropouts) every frame plays and is within 3 of Windows, but for blocks where Windows' transform
  overflows: a weighted coefficient in the transform's third column past 256, which the standard allows and
  cameras write, comes out of Windows up to 65 off (ours keeps the exact transform). As Windows does, a frame
  whose header block is damaged is decoded as the stream's kind. About 3.7 ms a frame on one core. Windows has no
  DVCPRO50 or DVCPRO HD decoder, so those were checked on five real files for clean reads, pictures that look
  right and the player showing every picture as decoded; 370M doesn't give the weighting's scale, which was found
  from colour bars and the pictures' blockiness, and no file here has DVCPRO HD's field-coded macroblocks. About
  32 1080i frames a second. DVCPRO50's four sound channels and DVCPRO HD's eight are read too, a pair to each DIF
  channel, each pair a track of its own (CH1 and CH2 first). No real file here has sound in those, but for one
  DVCPRO HD MXF from a P2 camera (whose sound runs on smoothly across frames), so `tools/dvprobe/pro_audio.py`
  fills real frames' audio blocks with tones as 314M and 370M lay them out, and every pair comes back through the
  player sample for sample.

## VC-3 (DNxHD, DNxHR)

- **Our own VC-3 decoder** (Avid DNxHD and DNxHR; `src/vc3.c`, `src/media_vc3.c`), written from SMPTE ST
  2019-1:2026: every compression ID of the HD profile (1235 to 1260) and the HR profile (1270 to 1274, 1300 and
  1301), 4:2:2, 4:2:0, 4:4:4 and RGB at 8, 10 and 12 bits, progressive frames, field pairs and 1260's mixed
  fields, and alpha (DCT-coded, or 1270's lossless run-length coding; decoded, not shown). Its code tables are
  read out of the standard's Annex E by `tools/vc3_tables.py`, which checks every code (none a prefix of another,
  Kraft's sum exactly 1). The inverse DCT is done in doubles, as the standard defines it, and a frame's rows of
  macroblocks are shared among all the cores: about 5 ms a 1080p HQX frame, 12 ms for 4:4:4 with alpha. From MXF
  (ST 2019-4), QuickTime (`AVdn`, `AVdh`), AVI and Matroska (`AVDN`, `AVDH`), and raw `.dnxhd` and `.dnxhr` files (coding
  units one after another, each as long as its header, table C.1 or Formula 9.1 says, anything else between them
  skipped).
  8-bit Y'CbCr is shown as NV12, 10 and 12-bit as P010 and RGB as BGRA, 4:2:2 and 4:4:4 chroma averaged to 4:2:0
  (within each field when interlaced); `gvg --compare --yuv` writes the decoder's own planes. Checked against SMPTE
  RP 2019-2's 40 conformance streams and the SMPTE reference decoder, built as RP 2019-2 says and used as a black
  box (its source wasn't read): `tests/vc3_conformance.py` finds the coefficients going into every inverse
  transform identical to the reference decoder's diagnostic output on all 39 streams it decodes, and the samples
  within 1 of its own at each stream's depth (RP 2019-2's limit; 94 to 100% identical at 12 bits). The reference
  decoder stops on an assertion on the stream with run-length alpha, which ours decodes cleanly, to the picture its
  lossy-alpha twin gives. Found on the reference decoder, where the standard is quiet: RGB coded as Y'CbCr (ACF)
  is rounded to 12 bits and clipped before it is turned back into RGB. `tests/vc3_samples.py` does the same with
  frames cut out of 7 public sample files (MXF, QuickTime and raw, one of them from Adobe Premiere Pro; 1440x1080
  to 4096x2160 RGB at 12 bits) and plays each through the player. Two of them have headers that
  contradict their compression ID (a 1260 file saying 1920 samples a line, a 1242 MXF saying 1080 lines a field),
  which the reference decoder refuses; ST 2019-1 9.3.5 makes the HD profile's raster the ID's, so ours takes that,
  and matches the reference decoder given copies with the header put right (the 1260 file's frames exactly). The
  1242 MXF also labels each frame's top field FFC 3 (the second field) and its bottom field FFC 2, in that order:
  a frame's coding units go top field first in the order the container gives them, whatever they say, which
  makes its lines interleave three times as smoothly as the other way round. The reference decoder refuses that
  file's frames even then, over a CRC the headers don't announce, so it was checked by eye.

## Apple ProRes

- **Our own Apple ProRes decoder** (`src/prores.c`, `src/media_prores.c`), written from SMPTE RDD 36:2022:
  bitstream versions 0 and 1, 4:2:2 and 4:4:4 (422 Proxy, LT, 422 and HQ; 4444 and 4444 XQ), progressive frames
  and field pairs in either order (each field its own height in macroblocks, as RDD 36 6.2 says), any size, and 8
  and 16-bit alpha (decoded, not shown). The inverse DCT is done in doubles, as RDD 36 defines it, and a picture's
  rows of slices are shared among all the cores: about 5 ms a 1080p 422 HQ frame and 18 ms a 3840x2160 4444 one
  on 16 threads. From QuickTime (`apco`, `apcs`, `apcn`, `apch`, `ap4h`, `ap4x`), MXF (RDD 44's picture coding
  and container labels, or the frame header itself where neither is there), Matroska (`V_PRORES`, whose frames
  leave out frame_size and 'icpf', and the VFW fourccs) and AVI. Shown as P010 at 10 bits (4:2:2) or 12 (4:4:4),
  chroma averaged to 4:2:0 within each field; colour from the frame header (where RDD 36's 0 and 2 mean
  unspecified, then the container's), the pixel shape from its aspect ratio code, the frame rate from the
  container or else the frame's code; `gvg --compare --yuv` writes the decoder's own planes. Apple's reference
  decoder that comes with RDD 36 wasn't used (its licence is for evaluation only). `tests/prores_enc.py` writes
  frames from RDD 36 with made-up coefficients, varying everything the syntax leaves to an encoder (slice sizes,
  header lengths, stuffing, zero bytes after components' data, escaped alpha differences, custom matrices,
  quantization indices past 128, field pairs of different heights), and `tests/prores_check.py` finds every
  block's coefficients, every slice's quantization index and all alpha exactly the encoder's on 18 such cases, and
  the samples RDD 36's in doubles (but where a value lies within 1e-6 of a half). FFmpeg, as a black box, decodes
  the same frames within 1 and 17 public sample files within 1 of ours (whose samples are also RDD 36's from the
  coefficients we read), and the player plays them all frame for frame as the decoder decodes them, from
  QuickTime, MXF, Matroska and AVI. Found on FFmpeg, where it differs from RDD 36: it clamps samples to 4 to
  2^b - 5 (RDD 36 allows that or the whole range, which ours uses), takes a matrix_coefficients of 0 for H.273's
  GBR rather than "unspecified", refuses field pairs whose fields need different numbers of macroblock rows (a
  height of 33, say), and its fixed-point transform overflows on blocks whose values go far past the range; its
  encoder writes chroma components of no bytes when all their coefficients are 0, which ours takes as zeros, as
  FFmpeg's decoder does. Files with a clean aperture (`clap`) are cropped to it ([the container's crop](containers.md#the-containers-crop)).

---

[🏠 README](../README.md) · [📚 All docs](README.md)
