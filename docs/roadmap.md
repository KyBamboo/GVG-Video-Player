# 🗺️ Roadmap

[🏠 README](../README.md) · [📚 All docs](README.md)

What is done (struck through) and what is still to do.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

All decoders are written here, in C, with no CRT.

1. ~~Software HEVC reconstruction~~ (done, bit-exact, frame-threaded),
   ~~Main 10~~, ~~the range extensions~~ (monochrome to 4:4:4, up to
   16 bits, all their coding tools) and ~~the version 1 conformance
   suite~~ (all bit-exact on the conformance streams), and ~~picture size
   and format changes mid-stream~~ (for H.264 too, moving between the GPU
   and software as the format needs). Still to do: inter prediction above
   12 bits, separate colour planes, and the screen content coding tools.
2. ~~H.264 through the same path~~ (done: GPU and bit-exact software),
   with ~~interlaced H.264~~ (field pictures and MBAFF), ~~raw .264/.h264
   streams~~, ~~High 10~~, ~~High 4:2:2~~, ~~monochrome~~, ~~High 4:4:4~~
   (with separate colour planes) and ~~lossless~~, and the Extended
   profile's ~~slice groups~~, ~~SP/SI slices~~ and ~~data partitioning~~
   in software: all of the standard's own (Annex A) profiles, though not
   the MVC and SVC extensions. ~~MKV/WebM demuxing~~
   and ~~VP8~~ (done, software; the GPU here also offers VP8 decoding),
   ~~VP9 on the GPU~~ and ~~in software~~ and ~~AV1~~ (done, in software,
   from dav1d, with our SIMD for its hottest functions), with ~~SIMD for
   the transforms, the Wiener filter, warped motion and 10/12 bits~~,
   ~~self-guided restoration~~, ~~intra prediction~~, ~~compound
   prediction~~ and ~~film grain~~, and ~~AV1 on GPUs that decode it~~
   (written and dry-run here; still to be run on a GPU with an AV1 decoder).
3. Our own audio decoders: ~~AAC-LC~~, ~~MP3~~, ~~FLAC~~, ~~Opus~~,
   ~~Vorbis~~ and ~~AC-3/E-AC-3~~ (done, all checked against Media
   Foundation; FLAC and Opus's SILK bit-exact), also inside MP4 and
   Matroska.
4. No Media Foundation at all. In order: ~~AC-3~~, ~~10-bit HEVC (Main
   10) in software~~, ~~MPEG-2 video~~ (with ~~MPEG audio Layers I/II~~
   and ~~MPEG-PS and MPEG-TS demuxers~~), and ~~WMA~~ (WMA 2 with the
   ~~ASF demuxer~~, then ~~WMA 1~~, ~~WMA Pro~~, ~~WMA Lossless~~ and
   ~~WMA Voice~~, worked out with Windows' decoders as black boxes), and
   ~~HE-AAC v1/v2~~ (SBR and
   parametric stereo, measured through Windows' decoder; its lowest band's
   stereo decorrelation is still to match). After those, Opus's
   multichannel mappings, and in this order ~~WMV 9 and VC-1~~ (progressive,
   measured through Windows' encoder and decoder; interlaced VC-1's frames
   and field pairs are done too) and ~~WMV 7 and 8~~ (the same way, WMV 8's X8 key frames included), ~~WAV/PCM and LPCM in MPEG streams~~, ~~DTS in MPEG
   streams~~ (the core; its extensions are still to do), ~~an AVI demuxer~~, and
   ~~WMA 10 Pro's low bit rate mode~~ (at 32 kHz its time envelopes near
   transients are still to do), then ~~fragmented MP4~~, ~~subtitles and audio track choice~~, and
   ~~an MPEG-4 Part 2 decoder~~ (DivX, Xvid: with interlaced video, GMC and data
   partitioning).
5. ~~DVD-Video folders~~ (titles, chapters, audio languages, subpictures); still
   to do: menus, multi-angle titles and seamless branching, ISO images and disc
   drives, and CSS-encrypted discs.
6. ~~Subtitles (SRT/ASS, then embedded tracks), track selection~~ and ~~picture
   subtitles~~ (DVD, VobSub, PGS); still to do: DVB subtitles, `\t` animation and
   karaoke, fonts attached to Matroska files.
7. 10-bit/HDR output (Main 10 already decodes to P010), playlists, resume
   position, audio device switching. ~~Previous and next file in the folder~~.
8. ~~The FLV container~~, ~~Motion JPEG~~. Video formats still left to Media
   Foundation, all rare now: ~~Theora~~, ~~H.263 and Sorenson Spark~~, ~~DivX 3
   (MS-MPEG-4 v3)~~, ~~MS-MPEG-4 v1 and v2~~, ~~DV~~ (ours now, with its sound, DVCPRO50 and DVCPRO HD),
   ~~MPEG-2's 4:2:2 profile and D-10's sound~~, ~~VC-3 (DNxHD, DNxHR)~~, ~~Apple ProRes~~, and MPEG-4 Part 2's
   static sprites. AVC-Intra files without their parameter sets wait on a published source for those (RP 2027
   doesn't give them). ~~QuickTime's clean aperture (`clap`)~~, with Matroska's PixelCrop, ~~and `pasp`~~ with Matroska's display size. VP6 (Flash video's) can't
   be done the way this project does decoders: there is no complete published
   specification (the one On2 released was withdrawn; the unofficial one says
   it is incomplete), the only full description is another decoder's source,
   and there is nothing to check one against (Windows has no VP6 decoder).
9. Pictures, our own decoders the way video went: ~~showing pictures, through
   the Windows Imaging Component~~, ~~PNG~~ (bit-exact with Windows'),
   ~~JPEG~~ (baseline and progressive, Exif orientation, Motion JPEG video),
   ~~GIF with its animation~~, ~~zooming and panning~~, ~~WebP~~ (lossy on our
   VP8 decoder, lossless, alpha, animation), ~~AVIF~~ and ~~HEIC~~ (on our AV1
   and HEVC decoders), ~~APNG's animation~~, ~~HEIF image sequences and AVIF
   animations~~, ~~BMP, ICO and TIFF~~, ~~colour management (ICC profiles, wide
   gamut, HDR tone mapping)~~, ~~wide gamut and HDR shown as such (an scRGB
   swap chain for displays where Windows manages colour)~~, ~~a TIFF's pages~~,
   ~~gain-mapped HDR photos (Ultra HDR JPEG)~~, ~~HDR and wide-gamut video
   (tone-mapped for SDR, as such on HDR displays)~~. HDR10+'s dynamic
   metadata (per-scene tone mapping) waits on its syntax: AOM's HDR10+ AV1
   specification gives only its T.35 header and defers the rest to CTA-861's
   Annex S (free from CTA after signing up) and SMPTE ST 2094-40 (paid); Dolby
   Vision's isn't published. ISO 21496-1 gain maps (AVIF and HEIC 'tmap', JPEG APP2) wait on the
   standard's text, which isn't public; Apple's own HEIC gain maps on a
   description of the MakerNote their headroom is kept in.
10. ~~3D models and drawings: STL, OBJ, 3MF, FBX, DXF and STEP~~, with ~~thumbnails in File Explorer~~ (some pictures' too), ~~measuring and cutting a model open~~. Still to do: FBX's animation and
   bones, and its version 6 tried on real files; STEP's assembly tree, its
   dimensions and notes (PMI), and DXF's paper layouts.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
