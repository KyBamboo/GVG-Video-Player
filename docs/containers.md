# 📦 Files and discs

[🏠 README](../README.md) · [📚 All docs](README.md)

The file types GVG opens with its own readers, DVD-Video folders, and how a file's own crop and pixel shape are applied.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## MP4 and MOV

- **Our own MP4/MOV reader** (`src/mp4.c`): the moov's sample tables, edit lists and
  track rotation, and fragmented MP4 (ISO/IEC 14496-12 8.8, as DASH and CMAF packagers,
  recorders that write as they go, and Windows' fragmented muxer write it): every moof's
  runs of samples with the defaults of mvex/trex and tfhd, each way of saying where a
  run's data is (an explicit base, default-base-is-moof, or the older rule of following
  on from the track fragment before), tfdt or times that follow on from the fragment
  before, trun version 1's negative composition offsets, and samples in the tables and
  the fragments both. Segments picked up partway into a stream, all their times from
  tfdt, start at 0:00. Checked on Windows' own fragmented muxer (`mktestvid
  --fragmented`: H.264 with and without B-frames, AAC, AC-3): every picture identical to
  Windows decoding the same file, and the sound starting at the same sample. And on 24
  forms of file our own converter writes (`tests/mp42frag.py`, `tests/frag_check.py`)
  from Windows' MP4s: every packet's bytes, time and key flag as from the original. 520
  damaged fragmented files opened without a crash; a damaged run stops at the end of the
  file rather than claiming billions of samples. No
  fragmented file from anywhere else has been tried (there is none on this machine), and
  Windows' fragmented muxer takes no HEVC. Encrypted fragments (cenc) aren't read, and
  only a track's first sample description is used.
  Its tracks go to our decoders for H.264, HEVC, VP9, AV1, MPEG-1/2 and MPEG-4 Part 2 (`mp4v`), VC-1, H.263,
  DV and DVCPRO, VC-3, ProRes and Motion JPEG video, and AAC, MP3, Opus, FLAC, AC-3, E-AC-3, DTS, PCM and DV
  sound (`dvca`).

## Matroska and WebM

- **Our own Matroska/WebM demuxer** (.mkv, .mka, .webm): EBML, the
  SeekHead, Info and Tracks, then the Clusters read as a stream, Blocks and
  Block groups with Xiph, EBML and fixed-size lacing, header stripping and
  zlib compression, and
  the unknown sizes of live recordings (a browser's MediaRecorder), and
  chapters (the default edition's, unless it is ordered). A file
  without an index (Cues) is sought by bisecting on the Clusters'
  timestamps, a file without a duration gets one from its last Cluster, and
  damaged data is skipped to the next Cluster that looks right. H.264,
  HEVC, VP8, VP9, AV1, MPEG-1/2, MPEG-4 Part 2, Motion JPEG and ProRes
  tracks go to our decoders, and so do VfW-style tracks (`V_MS/VFW/FOURCC`)
  of WMV 7, 8 and 9, VC-1, Microsoft MPEG-4 v1-v3, H.263, Sorenson Spark,
  DV and VC-3; so do AAC, MP3, Opus, Vorbis, FLAC, AC-3, E-AC-3, DTS and
  PCM tracks. The rest go to Media Foundation. Audio is placed by the container's
  timestamps: Opus's CodecDelay and DiscardPadding trim the start and end,
  Vorbis timestamps are recognised as marking either end of a packet
  (muxers differ), and timing jitter under 200 ms is ignored as Media
  Foundation does, while bigger gaps (lost data) become silence. Checked
  against Media Foundation: WebM Opus from browser recordings matches to
  143 dB also after seeking; WebM Vorbis matches Media Foundation's decode
  of the same track remuxed to Ogg (it has no Vorbis decoder for WebM);
  H.264 and HEVC in Matroska decode identically, AAC to 127 dB, FLAC
  bit-exact, MP3 to the 16-bit limit; on test files with every lacing,
  with and without an index, as live recordings and with damage.

## AVI

- **Our own AVI reader** (`src/avi.c`), with OpenDML's extensions past 4 GB. It takes
  the index from OpenDML's tables, else idx1 (either way its offsets are written),
  else, for a file that lost its index, from the chunks themselves; `rec ` lists and
  files cut short are read too. H.264, HEVC, MPEG-1/2, MPEG-4 Part 2 (DivX, Xvid, under
  their many fourccs), VP8, VP9, AV1, WMV 7, 8 and 9, VC-1, Microsoft MPEG-4 v1-v3 (DivX 3),
  DV, VC-3, ProRes, Motion JPEG, H.263 and Sorenson Spark video go to our decoders, with start codes turned into lengths and a configuration
  made from the parameter sets found. Sound: PCM, A-law, mu-law, MPEG audio, AC-3, DTS,
  raw AAC and WMA, and DV's sound in type-1 AVIs, whatever way the chunks cut it. AVI has no timestamps, so pictures
  are numbered in output order at the header's rate, and an empty chunk repeats the
  picture before.
  Checked on files our own muxer writes (`tests/mp42avi.py`, `tests/avi_check.py`) from
  Windows' encoders' streams: every frame of H.264 (with and without B-frames), HEVC,
  WMV 9 and VC-1, and every sound sample of AAC, AC-3, DTS and MP3, are exactly as from
  the same stream in MP4, ASF, Matroska or a raw file, through each kind of index, with
  data past 6 GB, and with sound cut anywhere. Windows reading the same H.264 files
  gives identical frames at the same times, empty chunks included. Few AVIs from other
  writers have been tried: the machine has one, whose sound matches Windows sample for
  sample but for its first 2 ms, which Windows drops, and whose Indeo video nothing here
  decodes. MPEG-1/2, VP8, VP9 and AV1 in AVI haven't been tried at all, for want of
  files; MPEG-4 Part 2 only on our own clips, Microsoft's MPEG-4 v1, v2 and v3 on ours and a few real ones, DV
  (types 1 and 2) on ours and a few real ones. Other video codecs we don't have still go to Media
  Foundation, which decodes what Windows has decoders for; so do AAC with ADTS headers
  and other sound. A file's first video stream is played, and whichever of its audio
  streams is chosen.

## FLV

- **Our own FLV reader** (`src/flv.c`, from Adobe's FLV specification 10.1 and Enhanced RTMP), for Flash video
  and stream recordings (OBS saved FLV by default for years). Windows has no FLV reader at all, so before this
  no .flv file played. Video: H.264, HEVC both as FLV's codec 12 (the Chinese extension streaming sites use) and
  as Enhanced RTMP's `hvc1`, and Enhanced RTMP's `avc1`, `av01`, `vp09` and `vp08`, with composition times;
  a configuration record that changes mid-stream (a recording whose resolution changed) is passed on as
  parameter sets before the next frame. Sound: AAC, MP3, PCM (8-bit unsigned, 16-bit), G.711 A-law and mu-law,
  and Enhanced RTMP's `mp4a`, `.mp3`, `ac-3`, `ec-3` and `Opus`. Tags are read in order as playback goes, not
  indexed first, since recordings can be hours long and each track reads the file on its own. Seeking uses
  onMetaData's keyframe index where the writer put one, and otherwise halves the file until it finds a tag a
  little before the time (recognised by its type, stream ID and the PreviousTagSize after it), then reads on to
  the last key frame at or before it. The duration is the last tag's time, found through the size the file ends
  with. A damaged stretch is skipped to the next tag that looks whole. Sorenson Spark (H.263) goes to our H.263
  decoder; VP6, the other codec of old Flash video, isn't decoded: the sound plays with a note saying so.
  Checked on files `tests/mp42flv.py` writes from the test media (`tests/flv_check.py`): every frame of H.264
  (with B frames too, as FLV's codec and as Enhanced RTMP's), HEVC Main 10 (codec 12 and `hvc1`), AV1 at 8 and
  10 bits, and a file that changes from 1280x720 to 640x360 halfway, is identical to the same stream decoded from
  its MP4 or IVF, from the start and after seeks with the keyframe index and without onMetaData at all; AAC
  matches Media Foundation's decoding of the source to 142-143 dB, MP3 and PCM exactly. No FLV from another
  writer has been tried (there are none on this machine), nor VP8 or VP9 in FLV (no test streams here).

## MXF

- **Our own MXF reader** (`src/mxf.c`, from SMPTE ST 377-1, the generic container ST 379-1 and its mappings:
  ST 383 for DV, ST 381 for MPEG and H.264, ST 386 for D-10, ST 2019-4 for VC-3, RDD 44 for ProRes, ST 382 for
  sound), for the files
  broadcast and professional cameras record (Sony's XDCAM, IMX and XAVC, Panasonic's P2, Avid's OP-Atom media),
  which Windows doesn't read at all. The
  header metadata comes from the header partition, or from the footer when the header says it's incomplete,
  through the primer pack; tracks are found from the file package's descriptors (a MultipleDescriptor's
  sub-descriptors linked by track ID) and their essence elements by track number, which is corrected where a writer
  got it wrong (a sound track given the picture's number; Sony's XAVC giving its four sound tracks one number,
  their two-second elements taking turns). Frame-, clip- and custom-wrapped essence, run-ins, files cut short.
  Pictures: DV, DVCPRO, DVCPRO50 and DVCPRO HD (to our DV decoder, with the sound in their DIF blocks as tracks of
  their own), MPEG-2 Main and 4:2:2 profiles (D-10/IMX, whose VBI lines above the picture are left out as the
  descriptor's display rectangle says, and XDCAM HD422), VC-3, ProRes, H.264 (XAVC Long GOP and others; start codes made
  lengths, the parameter sets from the stream) and MPEG-4 Part 2 (Sony's proxies, whose VOL is in a private
  descriptor item). Sound: PCM from WAVE and AES3 elements (16 and 24 bits, mono to 8 channels a track), D-10's
  eight-channel AES3 elements (SMPTE 331M: each element's count of samples, then 4-byte AES3 subframes, the
  channels the descriptor names) and A-law. MXF has no timestamps but each edit unit's place, so pictures are
  timed in the order they come out and seeking goes to the last key picture at or before the time; after a seek
  into an open GOP the H.264 and MPEG-2 decoders now drop the leading pictures that refer to pictures before it,
  their time counted all the same. Not read: AVC-Intra files that leave out their parameter sets (SMPTE RP 2027
  says which parameter sets such files rely on, but gives neither their bytes nor AVC-Intra's scaling matrices,
  so nothing written from the standards can stand in for them), and files without a header partition; the player
  says which. Checked on 26 public samples by `tools/mxfprobe/mxf_check.py`, which finds the essence itself,
  KLV by KLV: every picture is the one decoded from the stream the elements carry (written out as raw MPEG-2, DIF
  or VC-3, or in an AVI), a seek from halfway lands on the right run of pictures, and every sound track is its
  elements' samples exactly.

## MPEG program and transport streams

- **Our own MPEG program and transport stream reader** (.mpg, .mpeg, .vob;
  .ts, .m2ts, .mts with 188-, 192- and 204-byte packets). Program streams:
  pack and PES headers (MPEG-1 and MPEG-2), the program stream map when
  there is one, DVD's AC-3, DTS and LPCM sub-streams. Transport streams: the PAT and the
  programs' maps (CRC-checked), PES packets put back together across
  transport packets, continuity counters, resynchronisation over lost or
  damaged packets, and the first program with video. Streams of MPEG-1/2
  video, H.264, HEVC, VC-1, MPEG-4 Part 2, MPEG audio, AAC in ADTS, AC-3/E-AC-3 (ATSC, DVB
  and Blu-ray signalling), DTS and Blu-ray LPCM go to our decoders, cut into access units: H.264
  and HEVC with their parameter sets gathered into a configuration record,
  ADTS headers turned into an AudioSpecificConfig, E-AC-3 dependent
  substreams kept with their frames. Blu-ray's PGS subtitle streams are read as subtitles. Times count from the first clock
  reference (SCR/PCR), as Media Foundation's do, so its decoders and ours
  stay in step when one of a file's tracks goes to it; timestamps that wrap
  past 2^33 are followed. Seeking bisects the file on timestamps and starts
  from the last picture decoding can start at before the target (going
  back further for long GOPs). Checked against Media Foundation on H.264
  and HEVC Main 10 with AAC and AC-3 in .ts and .m2ts files and on Windows'
  own MPEG-2 program streams (H.264 with B-frames, AAC, AC-3): every frame
  identical, AAC to 126 dB, AC-3 as from MP4, also after seeking, with
  damage, and where Media Foundation itself stumbles (timestamps wrapping,
  an audio-only program listed first).

## DVD-Video folders

- **DVD-Video folders** (a VIDEO_TS folder, the folder or disc holding one,
  or its VIDEO_TS.IFO or VTS_nn_0.IFO; drop it on the window or name it on
  the command line). The video manager's title list and each title set's
  IFO (or, when that is damaged, its .BUP backup) give a title's program
  chains, their cells and programs; the cells are read from the title
  set's VOB files as one program stream, across the files' boundaries, and
  where a cell's clock starts again (or jumps), its timestamps are moved on
  to follow the cells before, so the title plays, seeks and shows its time
  as one stream. The longest title plays unless another is chosen (the
  tracks menu lists them, `--title N`); the audio streams are listed as the
  disc lists them, with their languages and kinds (director's comments,
  for the visually impaired); the programs are chapters (Page Up / Page
  Down); the subpicture streams are its subtitles (see picture subtitles).
  Of a multi-angle title only the first angle plays. Not read yet: menus,
  ISO images and disc drives, and encrypted (CSS) discs.

## Chained Ogg

- **Chained Ogg files** (RFC 3533's chaining: streams one after another, as
  recorded radio keeps each song), for Opus, Vorbis and Theora: the links are
  found by bisecting on the streams' serial numbers (so hour-long recordings
  open at once), each link's stream gets its own headers and decoder, its
  time follows on from the links before, the duration is all of them, and a
  seek picks the link before bisecting in it. Sound links in another format
  than the first are converted to it (channels mixed or repeated, the rate
  by linear interpolation); video links may change size. `tests/ogg_chain_check.py`
  writes Opus links of random CELT frames, a minimal Vorbis link and chains of
  the Theora test clips: each chain decodes exactly as its parts one after
  another, also after a seek into a later link. (Windows' Ogg reader, the Web
  Media Extensions', plays only the first link.)

## ASF, plain Ogg, raw streams and sound files

- **ASF** (.wmv, .wma, .asf; `src/asf.c`): WMV 7, 8 and 9, VC-1 and Microsoft MPEG-4 v1-v3 video, and WMA of
  every kind and PCM sound, go to our decoders. The reader takes the header objects, the packets and their
  payloads, puts each media object back together (undoing audio spread), and seeks by bisecting on the objects'
  times. [WMA](audio.md#wma) says how it was checked.
- **Ogg** (`src/ogg.c`): Opus, Vorbis and Theora, as one stream or [chained](#chained-ogg), with page CRCs,
  resynchronisation, lost pages and bisection seeking.
- **IVF**, libvpx's plain frame container, as the VP8, VP9 and AV1 test vectors come.
- **Raw video streams**, as conformance streams come: H.264 and HEVC byte streams (access units found by their
  NAL units' types), MPEG-1/2 video, DV's DIF frames (.dv, .dif) and VC-3.
- **Sound files**: MP3 (and MP2, MP1), FLAC, AC-3 and E-AC-3, WAV and its kin (RIFX, RF64/BW64, Wave64), AIFF,
  AIFC and AU each have a reader of their own. [Audio decoders](audio.md) has them.

## The container's crop

- **The container's crop**, for all our own decoders: QuickTime's and ISO/IEC 14496-12's clean aperture (`clap`: a
  width and height, fractions, centred on the picture's centre moved by two offsets, also fractions) and Matroska's
  PixelCrop (`media_container_crop` in `src/media.c` wraps the decoder's frames; `demux_aperture_rect` in
  `src/demux.c` works out the part to show). A clean aperture's edges are rounded down to whole pixels, which is
  where FFmpeg 9 puts them too (DV's 702 54/59-pixel aperture shows 703 of 720 pixels from the 9th), and it is
  taken against the picture as decoded: DVCPRO HD's sample entries give the size the picture is shown at (1920 for
  1440 pixels), against which FFmpeg crops DVCPRO HD 1080i to 936 pixels wide where its clean aperture means 1416.
  One that doesn't fit in the picture, or doesn't crop, is left out, and the window's size shrinks with the crop
  (the first frame is decoded on opening, so the window is sized from the picture as decoded).
  `tests/clean_aperture.py` checks it on 16 ProRes files of `tests/prores_enc.py`'s with clean apertures and
  PixelCrop of every kind (moved, fractions, odd edges, past the picture, the whole picture, a sample entry wider
  than the picture) and on the 5 real files here with a `clap` that GVG decodes (DV, DVCPRO50, DVCPRO HD, XDCAM
  HD422, ProRes 4444): each cropped frame exactly the part of the whole one that the box says. FFmpeg crops all of
  them in the same place but the two whose sample entries are wider than their pictures (and decodes nothing of
  a file whose PixelCrop leaves nothing).

## The container's pixel shape

- **The container's pixel shape**, the same way: QuickTime's pixel aspect ratio (`pasp`) and Matroska's
  DisplayWidth and DisplayHeight (the size the track's PixelWidth x PixelHeight after PixelCrop is shown at, even
  where the pictures as decoded are a little smaller, as 1080 lines in a 1088-line track; DisplayUnit 0-2 a size, 3 a
  display aspect ratio, 4 "unknown", which is ignored) are over the bitstream's own, as FFmpeg takes them
  (`demux_aperture_par` in `src/demux.c`), and the window takes the shape: DV's 703-pixel aperture at 59:54 is
  768x576. A standard-definition DV picture's window is likewise its pixels' shape (720x576 at 16:15 is 768x576,
  720x480 at 8:9 640x480; 16:9 ones 1024 and 853 wide). A DV frame is 16:9 by its VAUX source control pack's
  display mode (DISP): DVCPRO's 001 (SMPTE 314M's table 14) or 010; consumer DV's by its broadcast system (BCSYS,
  IEC 61834's pointer to another standard's list): type 0's (IEC 61880) 010, type 1's (ETSI EN 300 294) 111, which
  ITU-R BT.1119's table 2 calls "16:9 full format (anamorphic)", its other codes being 4:3 frames (letterboxes, or
  14:9 within 4:3). `tests/pixel_aspect.py` checks all of it: on ProRes files of `tests/prores_enc.py`'s (a frame
  header of 4:3 or none; `pasp`, with a `clap` too; every display unit; display size with PixelCrop), on a real DV
  frame written with every APT, BCSYS and DISP, and on the real files here with a `pasp` or a display size and
  every DV file. FFmpeg's pixel aspect is the same on all but a few: it ignores ProRes' frame header, takes a
  Matroska track without a display size as square (Matroska's default; GVG keeps the bitstream's), reads DVCPRO's
  001 as 4:3, and reads consumer DV's 010 and 111 as 16:9 whatever the type (one camcorder file here, type 0 with
  111, has round lights at 4:3).

---

[🏠 README](../README.md) · [📚 All docs](README.md)
