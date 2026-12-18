# ⚙️ How it works

[🏠 README](../README.md) · [📚 All docs](README.md)

The threads, the clock that keeps sound and picture together, and what every source file does.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## Threads and the clock

```
             video thread                       main thread (UI + render)
 file ──► VideoSource ──► frame queue (5) ──► pick the frame due at the clock
             (decode)                         copy into our texture, YUV→RGB
                                              shader, OSD, Present each vsync
                                                        ▲
             audio thread                               │ clock
 file ──► AudioSource ──► WASAPI (500 ms buffer) ──► playback position
             (decode)
```

- Each stream has its own reader and thread, so a slow or badly interleaved
  file can't make one stream starve the other.
- The audio device's playback position is the clock. Without audio, once
  audio ends, or while no audio device works, the clock runs from
  QueryPerformanceCounter instead.
- Decoded frames are released on thread-pool workers. Releasing a Media
  Foundation sample can block while the decoder is busy, and the render
  thread must never wait on the decoder.
- When the screen takes frames more slowly than they are due (Windows
  holding back presents, as it does with the display off, or the window
  being dragged), the video thread drops each queued frame whose successor
  is already due, as the render thread would, rather than waiting for the
  render thread to take it. Waiting held decoding to five frames per
  present, so with presents ~4 times a second a 30 fps file fell behind its
  sound by seconds (Movie_008.webm: 3.2 s late on average, 6.4 at most; now
  12 ms). Each stretch of more than 100 ms without a new frame is logged as
  it happens, with its time in the file (`render: N ms without a frame, at
  T s in the file`), and at exit the log says how frames reached the screen (`render:`
  renders once the swap chain was ready or after the wait timed out, the
  longest gap between renders and the slowest Present) and how they were
  shown (`player:` frames shown and dropped, how late).
- Moving or sizing the window and menus (the tracks menu, the window menu)
  run modal loops of their own, which don't return to the main loop; a 15
  ms timer draws frames while they last. The Open dialogs (media and
  subtitles) run on a thread of their own, owned by the main window, and
  post the chosen file back (WM_FILE_CHOSEN). Before, the picture stopped
  while a menu or dialog was open, the sound playing on (the Open dialog
  held it 2.2 s, dropping 65 frames; with only the timer, Windows building
  and closing the dialog still held it 0.15-0.4 s); now neither leaves a
  gap over ~50 ms.

## The source files

Every file of the project, by what it is for.

### ▶️ The player

The window, the picture and sound, subtitles and the music screen.

| File | What |
| ---- | ---- |
| `src/rt.c` | the CRT replacement: mem*, heap, printf-style formatting, log, `___chkstk_ms` |
| `src/main.c` | entry point, window, input, OSD |
| `src/player.c` | threads, frame queue, A/V clock, seeking |
| `src/render.c` | D3D11 swap chain (8-bit sRGB, or scRGB half floats for wide colour), shaders (HDR and wide-gamut video: `ps_yuv_hdr`), GDI-rasterised text (wrapped too), images, rounded shapes, checkerboards, PNG capture |
| `src/nowplaying.c` | the audio-only screen: cover, tags, visualiser, backdrop |
| `src/subs.c` | subtitles: SRT, ASS/SSA, WebVTT, timed text into ASS events, picture subtitles into picture events; a track read around playback |
| `src/picsub.c` | picture subtitles: DVD subpicture units (VobSub's setup), Blu-ray PGS display sets |
| `src/subrender.c` | ASS layout and raster (GDI glyphs, distance-transform borders, blur, shadow), placing and fading |
| `src/tags.c` | tag readers: ID3v2.2-2.4/ID3v1, FLAC, Ogg comments, MP4 ilst, Matroska tags and attachments, RIFF INFO, ASF; folder covers |
| `src/spectrum.c` | spectrum analyser: Hann-windowed FFT, log-frequency bands, bar and peak motion |
| `src/audio_out.c` | WASAPI shared-mode output |
| `src/compare.c` | `--compare`: GPU vs software (or MF) check, audio check, benchmark, profiler |
| `src/folder.c` | the files beside the one open (in Explorer's name order), for the previous and next arrows |
| `src/assoc.c` | `--register`, `--unregister`, `--install`: GVG Player in Windows' "Open with" lists and Default apps, and its thumbnails in File Explorer, for the current user or installed for every user |

### 📦 Files, tracks and backends

Finding the tracks in a file and handing them to a decoder.

| File | What |
| ---- | ---- |
| `src/inflate.c` | DEFLATE and zlib, for PNG, TIFF, PSD, SVGZ and Matroska's compressed tracks |
| `src/media.h` | decoder backend interface (`VideoSource`, `AudioSource`) |
| `src/media.c` | picks a backend: ours first, then Media Foundation |
| `src/media_track.c` | audio tracks of every file `demux.c` reads: AAC, MP1/MP2/MP3, Opus, Vorbis, FLAC, AC-3, DTS, WMA, PCM, DV's sound; timestamps, trims, gaps, seeking |
| `src/asf.c` | ASF reader: header objects, packets and payloads, media objects, audio spread, seeking on object times |
| `src/ogg.c` | Ogg reader: pages, CRCs, packets, resync, lost pages, page search, a chained file's links (bisected by serial number) |
| `src/demux.c` | one track of an MP4, Matroska, IVF, MPEG-PS/TS, ASF, AVI, FLV or MXF file or a DVD folder, or a raw HEVC, H.264 or MPEG video stream, codec configurations in one layout |
| `src/avi.c` | AVI files: RIFF pieces, OpenDML and idx1 indexes or walking the chunks, times by count, start codes to lengths, sound cut into frames |
| `src/flv.c` | FLV files: the header, tags and their timestamps, the script data (onMetaData) |
| `src/mxf.c` | MXF files: partitions, the primer and header metadata's sets, packages, tracks and descriptors, track numbers set right, essence elements found KLV by KLV and cut into pictures and sound chunks, DV's sound pairs as tracks, seeking on edit units |
| `src/mpegsys.c` | MPEG program and transport streams: packs, PSM, PAT/PMT, PES reassembly, access units, timestamps, bisection seeking |
| `src/mp4.c` | MP4/MOV demuxer: sample tables, edit lists, track rotation, movie fragments |
| `src/mkv.c` | Matroska/WebM demuxer: EBML, Clusters, lacing, Cues and bisection seeking, resync, chapters |
| `src/dvd.c` | DVD-Video's IFO files: titles, program chains, cells, chapters, audio streams; the disc's name |
| `src/media_mf.c` | Media Foundation backend |

### 🎞️ Video

The video decoders, each with its backend (`media_*.c`) that feeds it and hands frames to the player.

| File | What |
| ---- | ---- |
| `src/media_hevc.c` | native HEVC: DPB, POC, RPS, output order and bumping (C.5.2) |
| `src/media_h264.c` | native H.264: POC, frame_num gaps, reference marking (MMCO) of frames and fields, output order |
| `src/vdec.c` | shared by all the native video backends: decode surface pool, D3D11 video decoding (DXVA) |
| `src/swpool.c` | frame threading for the software decoders: workers, row progress |
| `src/cabac.h` | CABAC arithmetic decoder shared by H.264 and HEVC |
| `src/h264.c` | H.264 bitstream parser: SPS/PPS/VUI/slice headers (and data partitions'), scaling matrices, slice group maps, where pictures start |
| `src/h264_sw.c` | software H.264: macroblock layer, slices and their data partitions, reference lists, picture driver |
| `src/h264_sw_syntax.c` | CAVLC and CABAC syntax elements, residual blocks (4:4:4's Cb and Cr as luma's) |
| `src/h264_cabac_init.h` | H.264's CABAC context initialisation values (Tables 9-12 to 9-33) |
| `src/h264_cabac_init444.h` | the CABAC contexts 4:4:4 adds, written from JM's tables by `tools/h264_cabac444.py` |
| `src/h264_sw_pred.c` | MV prediction (MBAFF neighbours too), direct modes, 8-bit MC (SSE2); intra and weighted MC from `h264_sw_pred_tmpl.h` |
| `src/h264_sw_pred_tmpl.h` | intra prediction, weighted prediction and (above 8 bits) interpolation, per sample size (8/16-bit) |
| `src/h264_sw_tr.c` | dequantisation, 4x4/8x8 transforms, DC transforms, at any bit depth; SP and SI decoding |
| `src/h264_sw_filter.c` | deblocking: boundary strengths (MBAFF's mixed edges too), SSE2 filters at 8 bits |
| `src/h264_sw_filter_tmpl.h` | deblocking filters and macroblock edges per sample size (8/16-bit) |
| `src/hevc.c` | HEVC bitstream parser: SPS/PPS (and their range extensions)/slice headers, scaling lists, RPS |
| `src/hevc_sw.c` | software HEVC: CABAC, coding tree and transform tree syntax for every chroma format, QP, picture driver, display conversion |
| `src/hevc_sw_pred.c` | merge/AMVP/TMVP; intra prediction and motion compensation from `hevc_sw_pred_tmpl.h` |
| `src/hevc_sw_pred_tmpl.h` | intra prediction, interpolation, weighted prediction, per sample size (8/16-bit) |
| `src/hevc_sw_tr.c` | dequantisation, inverse DCT/DST (SSE2), at any bit depth; transform skip, RDPCM, cross-component prediction, extended precision |
| `src/hevc_sw_filter.c` | deblocking and SAO, one CTB row at a time |
| `src/hevc_sw_filter_tmpl.h` | deblocking and SAO filters per sample size (8/16-bit) |
| `src/hevc_sw_mt.c` | HEVC pictures on the frame-threading workers |
| `src/media_theora.c` | Ogg Theora video: headers, granule positions, packets numbered back from pages, seeking, NV12 output |
| `src/theora.c` | Theora decoder: headers, coded blocks, modes, vectors, tokens, DC prediction, integer iDCT, loop filter |
| `src/mpeg4.c` | MPEG-4 Part 2 decoder: headers, I/P/B VOPs, AC/DC prediction, both quantisations, half and quarter samples, direct mode, video packets, packed B frames, interlaced video (field DCT and prediction, field direct mode), GMC (S VOPs, 1-3 warping points), data partitioning and the reversible codes, timestamps put in display order |
| `src/mpeg4_tables.h` | its code tables, scans and default matrices, as measured (generated by `tools/mp4vprobe/gentables.py`) |
| `src/media_mpeg4.c` | MPEG-4 Part 2 backend: headers from the track or the first packets, NV12 out, seeking |
| `src/h263.c` | H.263 and Sorenson H.263 decoder: picture headers (PLUSPTYPE too), GOBs and slices, macroblocks, vector prediction (Annex D's ranges), overlapped prediction, PB-frames, advanced intra coding, deblocking filter, alternative inter VLC, modified quantization, exact IDCT |
| `src/h263_tables.h` | H.263's code tables (MCBPC, CBPY, MVD, TCOEF and Annex I's intra TCOEF), written by `tools/h263tables.py` from the Recommendation's text |
| `src/media_h263.c` | H.263 backend: H.263, Sorenson H.263 and short-header MPEG-4 tracks, NV12 out, seeking |
| `src/dv.c` | DV decoder (25, 50 and 100 Mb/s): the frame's header and VAUX, the three passes over a video segment, Table 25's codes, dequantisation, the 8-8 and 2-4-8 transforms, the macroblock layouts of 525/60, 625/50, DVCPRO, DVCPRO50 and DVCPRO HD's 1080i and 720p; DV's sound, DVCPRO50's and DVCPRO HD's pairs a DIF channel each |
| `src/media_dv.c` | DV backend: frames from any container, 4:1:1, 4:2:0 and 4:2:2 into NV12, aspect and field order, 720p's two pictures a frame, seeking |
| `src/vc3.c` | VC-3 (DNxHD, DNxHR) decoder: coding unit headers, the compression IDs' parameters and rasters, unit sizes (table C.1, Formula 9.1), DC and AC codes, inverse quantization, the inverse DCT in doubles, 1260's mixed fields, ACF colour, DCT and run-length alpha, rows of macroblocks on all cores |
| `src/vc3_tables.h` | its code tables and weights (written by `tools/vc3_tables.py` from ST 2019-1's Annexes D and E) |
| `src/media_vc3.c` | VC-3 backend: frames from any container, NV12, P010 or BGRA out (and its own planes for `--yuv`), aspect, seeking |
| `src/prores.c` | Apple ProRes decoder: frame and picture headers, slice tables and sizes, the Golomb combination codes and their adaptation, both scans, matrices and quantization, the inverse DCT in doubles, fields, 8 and 16-bit alpha, rows of slices on all cores |
| `src/media_prores.c` | ProRes backend: frames from any container (with or without frame_size and 'icpf'), P010 out (and its own planes for `--yuv`), colour, aspect, seeking |
| `src/media_mpeg2.c` | native MPEG-1/2 video: timing, 3:2 pull-down, deinterlacing (SSE2), NV12 output, seeking |
| `src/vc1.c` | WMV 9 and VC-1 decoder: Simple, Main and Advanced profile; progressive pictures, interlaced frames and field pairs; its code tables and rules measured from Windows' decoder (`tools/wmvprobe`) |
| `src/vc1_tables.h` | its code tables and scans, written by `tools/wmvprobe/vc1tables.py` |
| `src/media_vc1.c` | WMV 9 and VC-1 backend: ASF, AVI and Matroska (VC-1 from MP4 and MPEG-TS too), frames in display order, NV12 out |
| `src/wmv8.c` | WMV 7 and WMV 8 decoder, with Microsoft MPEG-4 v3 (DivX 3), v2 and v1 as its versions 3, 2 and 1; every table and rule measured from Windows' decoder (`tools/wmv8probe`, `tools/mp43probe`, `tools/mp42probe`) |
| `src/wmv8x8.c` | WMV 8's X8 key frames: spatial prediction by orientation, their own DC and AC tables, the loop filter |
| `src/wmv8_tables.h`, `wmv8x8_tables.h` | their tables, written by `tools/wmv8probe/w8tables.py` and `x8tables_c.py` |
| `src/media_wmv8.c` | WMV 7 and 8 and Microsoft MPEG-4 v1-v3 backend: ASF, AVI and Matroska, NV12 out |
| `src/media_mjpeg.c` | Motion JPEG from AVI, Matroska and MP4/MOV on `jpeg.c`: interlaced fields woven, T.81 Annex K's tables for frames that have none |
| `src/mpeg2.c` | MPEG-1/2 video decoder: headers, macroblocks, VLCs, reference IDCT, motion compensation, field pictures, concealment |
| `src/mpeg2_tables.h` | MPEG-1/2 VLC code strings, scans, default matrices, the IDCT's cosine table |
| `src/media_vp9.c` | native VP9 video: superframes; on the GPU frame headers, reference slots, DXVA; else the software decoder's frames as NV12/P010 |
| `src/vp9.c` | VP9 software decoder: frame headers, probability updates and adaptation, frame buffers, threads |
| `src/vp9_block.c` | VP9 tiles: partitions, modes, motion vector candidates, coefficient tokens |
| `src/vp9_recon.c`, `vp9_recon_tmpl.h` | VP9 inverse transforms, intra and inter prediction, per bit depth (SSE2/SSSE3 at 8 bits) |
| `src/vp9_lf.c`, `vp9_lf_tmpl.h` | VP9 loop filter: edge masks by superblock, filters per bit depth (SSE2 at 8 bits) |
| `src/vp9_tables.h` | VP9 default probabilities, scans, quantiser steps, filters (from libvpx, checksummed) |
| `src/media_vp8.c` | native VP8 video: WebM/Matroska track, NV12 output frames, seeking |
| `src/media_av1.c` | native AV1 video: MP4/Matroska/IVF track; on the GPU the decoder only parses and we fill DXVA's parameters and tile table and keep the reference slots (and the `--gpu-dry-run` checks); else the decoder's pictures as NV12/P010 (8-bit: its own luma plane, the frame holding the picture); seeking |
| `src/av1/` | AV1 decoder, ported from dav1d 1.5.4 (see `src/av1/config.h`): OBUs and headers, entropy decoding, prediction, transforms, in-loop filters, film grain, threads; `bitdepth8.c`/`bitdepth16.c` build its pixel code per bit depth; `x86_*.c` are our SIMD versions of its hottest functions at every bit depth (`x86_itx_1d.h` is made from `itx_1d.c`) |
| `src/vp8.c` | VP8 decoder: headers, modes and vectors, tokens, prediction, transforms, loop filter (SSE2) |
| `src/vp8_tables.h` | VP8 coefficient, mode and vector probabilities, quantiser steps (generated) |
| `src/bits.h` | Exp-Golomb bit reader, emulation-prevention removal |

### 🔊 Sound

The sound decoders and the backends for files that hold only sound.

| File | What |
| ---- | ---- |
| `src/aac.c` | AAC-LC decoder: bitstream, stereo tools, TNS, filterbank |
| `src/aac_tables.h` | AAC Huffman codebooks and scale factor band tables (generated) |
| `src/aac_sf.h` | AAC's scale factor code (WMA's exponents use it too) |
| `src/sbr.c`, `src/ps.c` | HE-AAC on top of `aac.c`: Spectral Band Replication and parametric stereo, from ISO/IEC 14496-3 (`tools/aacprobe` says how they were checked) |
| `src/sbr_tables.h`, `src/ps_tables.h` | their tables, written by `tools/aacprobe/sbrtables.py` and `pstables.py` |
| `src/wma.c` | WMA 1 and 2 decoder: superframes and the bit reservoir, blocks and windows, VLC and LSP exponents, run/level coefficients, mid/side, noise coding |
| `src/wma_tables.h` | WMA run/level codes, short-block band layouts, the noise level code and the LSP codebook, measured from Windows' decoder |
| `src/wmapro.c` | WMA Pro decoder: packets and frames across them, tiles, channel groups and their matrices, scale factors, vector and run/level coefficients, the LFE, post-processing, output timing |
| `src/wmapro_tables.h` | WMA Pro's seven codes and default channel matrices, measured from Windows' decoder |
| `src/wmapro_lbr_tables.h` | WMA 10 Pro's low bit rate codes and noise table, measured from Windows' decoder |
| `src/wmall.c` | WMA Lossless decoder: frames found by decoding them across packets, the residue code, LMS cascades and their update speed, MCLMS, mid/side, the fixed filter, LPC, raw PCM |
| `src/wmavoice.c` | WMA Voice decoder: superframes across packets, LSPs (per frame or per superframe), comfort noise, hardcoded and pulse excitation, AW frames, pitch prediction, gains, the postfilter |
| `src/wmavoice_tab.h` | WMA Voice's tables (comfort noise, gains, LSP codebooks, pitch filters, shaping curves), measured from Windows' decoder |
| `src/mdct.c` | the inverse MDCT (through an FFT) shared by Vorbis and WMA |
| `src/media_mp3.c` | native MP3 (and MP2/MP1) files: frame index, ID3v2/Xing/LAME, gaps, gapless trim, seeking |
| `src/mp3.c` | MPEG audio decoder: Layer III (reservoir, stereo, IMDCT), Layers I/II (allocation, grouping), synthesis |
| `src/mp3_tables.h` | Layer III Huffman codebooks, band widths, synthesis window (generated) |
| `src/dts.c` | DTS core decoder: headers, side information, Huffman and block codes, ADPCM, VQ, joint and sum/difference coding, filter banks, LFE |
| `src/dts_tables.h` | DTS's tables: Annex D's, and its two VQ code books as measured (written by `tools/dtsprobe/gentables.py`) |
| `src/media_pcm.c` | WAV, RIFX, RF64, Wave64, AIFF, AIFC and AU files: finding the format and the data, seeking |
| `src/pcm.c` | uncompressed audio: sample layouts into float, WAVEFORMATEX, G.711, DVD's groups |
| `src/media_flac.c` | native FLAC files: metadata, read buffer, resync, gap filling, seeking |
| `src/flac.c` | FLAC decoder: frame headers, subframes, Rice residuals, stereo, CRCs |
| `src/media_ac3.c` | native AC-3/E-AC-3 files: access unit index, resync, seeking |
| `src/ac3.c` | AC-3/E-AC-3 decoder: bit allocation, mantissas, coupling, SPX, AHT, IMDCT, TPNP, substreams |
| `src/ac3_tables.h`, `eac3_tables.h` | A/52 tables: bit allocation, quantisers, windows, AHT codebooks (generated from the specification) |
| `src/media_ogg.c` | Ogg Opus and Vorbis files: headers, granule timestamps, start and end trim, gaps, seeking, chained links (each set up on its own, formats converted to the first's) |
| `src/opus.c` | Opus packets: TOC, frame packing, SILK/CELT/hybrid frames, mode switches |
| `src/opus_rc.h` | the Opus range decoder (shared by SILK and CELT) |
| `src/silk.c` | SILK decoder: side info, pulses, LSF to LPC, synthesis, stereo, PLC/CNG, resampler |
| `src/silk_fix.h` | SILK's fixed-point operations |
| `src/silk_tables.h` | SILK codebooks and probability tables (generated) |
| `src/celt.c` | CELT decoder: energies, bit allocation, PVQ bands, IMDCT/FFT, post-filter |
| `src/celt_tables.h` | CELT band layout, allocation, pulse cache, energy models (generated) |
| `src/vorbis.c` | Vorbis decoder: setup, codebooks, floors, residues, coupling, IMDCT, windows |
| `src/vorbis_tables.h` | Vorbis floor 1 amplitude table |

### 🖼️ Pictures

The picture decoders and colour management.

| File | What |
| ---- | ---- |
| `src/image_wic.c` | a picture decoded by Windows (WIC), and a file read whole |
| `src/image.c` | picture loading (ours, else WIC), animations, what goes behind a see-through picture, blurred backdrops, accent colours |
| `src/png.c`, `src/jpeg.c`, `src/gif.c` | our PNG (with APNG's animation), JPEG (baseline, progressive, Exif orientation) and GIF (with animation) decoders |
| `src/webp.c` | our WebP decoder: lossy on `vp8.c`, lossless VP8L, ALPH alpha, animation |
| `src/heif.c` | our HEIF reader (HEIC, AVIF): items, grids, transformations, alpha, colour |
| `src/hevc_still.c` | one HEVC IRAP picture from its hvcC and data, for HEIC |
| `src/heifseq.c` | HEIF image sequences (HEIC sequences, animated AVIF) on the video decoders, with alpha tracks |
| `src/bmp.c` | our BMP, ICO and CUR decoder |
| `src/tiff.c` | our TIFF decoder: strips and tiles, LZW, Deflate, PackBits, JPEG, CCITT fax, every photometric |
| `src/icc.c` | colour management: ICC profiles (matrix/TRC, LUTs), H.273 descriptions, HDR tone mapping, the display's profile, wide colour (advanced colour, SDR white, headroom), gain maps applied |
| `src/gainmap.c` | gain-mapped HDR photos (Ultra HDR JPEG): the gain map found (XMP directory, MPF), its hdrgm metadata, the spec's weight and arithmetic |
| `src/raster.c` | which of the simpler picture decoders takes a file, and what they give back (8/16-bit RGBA, or HDR as 16-bit PQ); primaries to BT.709 |
| `src/pnm.c`, `src/qoi.c`, `src/tga.c`, `src/radiance.c` | netpbm, QOI, TGA and Radiance HDR decoders |
| `src/dds.c` | DDS: uncompressed formats, BC1-BC7 (BPTC's tables as Khronos publishes them) |
| `src/psd.c`, `src/exr.c` | Photoshop's merged image; uncompressed OpenEXR |
| `src/svg.c` | SVG through Direct2D (its methods called through their vtables) |
| `src/svgstyle.c` | what Direct2D passes over in an SVG, put the way it takes it: style sheets into the elements' `style` attributes, SVG 2's `href` into `xlink:href`, `<symbol>`, `<a>` and `<switch>` into elements it draws, text into outlines |
| `src/svgtext.c`, `src/svgtext.h` | an SVG's text as its letters' outlines: which characters there are, the style around them, where each letter goes (SVG 2's text layout), textPath, underlines |
| `src/svgeffect.c`, `src/svgeffect.h` | an SVG's masks, patterns, markers and filters, and the opacity of gradient paints: the drawing written anew, masked, patterned and filtered parts and the drawings packed in it drawn by themselves and put back as pictures, markers as copies at their path's corners |
| `src/svgfilter.c`, `src/svgfilter.h` | an SVG's filters (Filter Effects 1): the 17 primitives, the three lights and CSS's filter functions, worked out in 8-bit pixels in sRGB or linearRGB, each only as far as it's needed |
| `src/svgtree.c`, `src/svgtree.h` | an SVG read into a tree for that: elements, their attributes and styles as handed down, links by id, each element's box (SVG 2's bounding box), a path's corners and directions for markers |
| `src/svggeom.c`, `src/svggeom.h` | lengths, transforms, viewBoxes and paths as an SVG's attributes write them; `src/svgpicture.c`, `src/svgpicture.h`: pixels put into an SVG as PNG tiles (packed with fixed Huffman codes) |
| `src/svgfont.c`, `src/svgfont.h` | fonts for that, through DirectWrite (its methods called through their vtables): found by name, installed or packed in the drawing (each of those in a collection of its own), text put on a line, outlines, letters made bold or slanted, and emoji's colours |
| `src/svgface.c`, `src/svgface.h` | an SVG's `@font-face` rules: where each font is from, and which of a family some text gets (CSS Fonts 4) |
| `src/svgembed.c`, `src/svgembed.h` | `data:` addresses, and SVGs that are pictures in another: how large they are and how they fit their place |
| `src/thumbpic.c` | a picture's thumbnail for File Explorer: decoded, shrunk; an SVG's, in the `gvg.exe` that draws it |
| `src/svgproc.c`, `src/svgproc.h` | an SVG drawn by a second `gvg.exe` (`--draw-svg`), for the player and for thumbnails: shared memory between the two, a time and a memory limit, and stopping it early |

### 🧊 3D models

The readers, what they share, and the view ([3D models and drawings](models.md) says what each reads).

| File | What |
| ---- | ---- |
| `src/model.c` | what the model readers share: growing lists of points, triangles and lines, normals, filled polygons, textures, numbers and text, files beside the one open; `--model-info` |
| `src/modelview.c` | a model in the window: loading on a thread, the Direct3D drawing, the camera, the standard views, what the bottom bar says |
| `src/modelcut.c`, `src/shells.c` | a model cut open: the solids' cut faces and their outline; which parts of a model are solids |
| `src/modelmeasure.c` | measuring: the corner, edge or place on a face under the mouse, the line between two of them and how long it is |
| `src/modelshapes.c` | measuring faces, edges and holes: the one under the mouse in colour, how big it is, how far from the other or at what angle |
| `src/forms.c` | what a model's faces and edges are, worked out from its triangles and lines: flat, straight, circles, cylinders, cones, balls, rings; the distance or angle between two; `--model-forms` |
| `src/thumbs.c`, `src/thumbs.h` | `gvg-thumbnails.dll`, which goes inside `gvg.exe`: File Explorer's thumbnails of models, drawn by `src/modelview.c`, and of pictures (`src/thumbpic.c`) |
| `src/stl.c`, `src/obj.c` | STL, binary and text; OBJ with its materials |
| `src/threemf.c`, `src/zip.c`, `src/xml.c` | 3MF, and the small zip and XML readers it needs |
| `src/fbx_tree.c`, `src/fbx.c` | FBX: the file's records, binary and text; its objects, where each one is, materials and pictures |
| `src/dxf.c`, `src/dxf_text.c` | DXF: tables, blocks and entities; TEXT and MTEXT |
| `src/step.c` | STEP: the file's items, units, colours, assemblies, what to show |
| `src/step_geom.c`, `src/step_face.c` | STEP's curves and surfaces; its trimmed faces into triangles |
| `src/nurbs.c` | B-spline and NURBS curves and surfaces |
| `src/cdt.c` | constrained Delaunay triangulation: outlines with holes into triangles |
| `src/glyphs.c` | letters of Windows' fonts as triangles, for DXF's text |
| `src/vec3.h` | vectors and placements |

### 🛠️ Building

For Visual Studio and the program's resources.

| File | What |
| ---- | ---- |
| `res/gvg.rc` | icon and version information, compiled in by windres |
| `msvc/` | the Visual Studio solution: `GVG.sln`, a project per program (written by `tools/make_vsproj.py` from `build.bat`) and `gvg.props`, the settings they share |
| `src/msvc.h`, `src/msvc_guids.c`, `src/chkstk_msvc.asm` | for Visual Studio only: GCC's built-ins as MSVC intrinsics (force-included), the COM interface IDs MinGW's libuuid has, and MSVC's stack probe |

### 🧰 Tools

What worked the formats out, and the generators (each tool folder has its own README).

| File | What |
| ---- | ---- |
| `tools/README.md` | the tools page: every tool and what it is for |
| `tools/mktestvid.c` | writes test clips with timestamps burned into every frame |
| `tools/make_icon.py` | draws the program icon, `res/gvg.ico` (needs Pillow) |
| `tools/h264_cabac444.py` | writes `src/h264_cabac_init444.h` from the JM reference software's CABAC tables, checking its luma values against ours (`--check` compares) |
| `tools/h263tables.py` | writes `src/h263_tables.h` from the text of ITU-T Rec. H.263 (`pdftotext -raw` of its PDF in `build\specs\h263`), checking every row and that each table is a prefix code (`--check` compares) |
| `tools/vc3_tables.py` | writes `src/vc3_tables.h` from the text of SMPTE ST 2019-1 (`pdftotext -raw` of Annexes D and E): every weight table and code, checking each code's length, that no code is a prefix of another and that each table's codes fill the code space exactly |
| `tools/vc3test/` | `vc3test.c`: the VC-3 decoder as a DLL (`build\vc3test.dll`, with `-DVC3_TEST`: the coefficients going into each inverse transform too) for `tests/vc3_conformance.py` and `tests/vc3_samples.py` |
| `tools/prorestest/` | `prorestest.c`: the ProRes decoder as a DLL (`build\prorestest.dll`, with `-DPRORES_TEST`: each block's quantized coefficients and each slice's quantization index too) for `tests/prores_check.py` |
| `tools/mp43probe/` | how Microsoft MPEG-4 v3 (DivX 3) was worked out against Windows' decoder from the WMV 7 models, and the check of ours against both (see its README) |
| `tools/mp42probe/` | how Microsoft MPEG-4 v2 and v1 were worked out against Windows' decoder, and the check of ours against both (see its README) |
| `tools/dvprobe/` | how the DV decoder was written from SMPTE 314M and 370M and measured against Windows' decoder where the standards leave it open, the check of ours against a model and Windows, a fuzzer, and the checks on real files: video, sound, status bits, DVCPRO50 and DVCPRO HD and their sound (see its README) |
| `tools/mxfprobe/` | `mxfdump.py` (what an MXF file holds, KLV by KLV, sets and items named from SMPTE's registers) and `mxf_check.py` (the MXF samples through the player against their essence found independently: every picture, a seek, every sound track) (see its README) |
| `tools/dtsprobe/` | how the DTS decoder came about and is checked: the spec's tables read from its PDF, the code books measured, hand-built and random streams against a black box, real streams against reference output (see its README) |
| `tools/pcmprobe/` | a generator of every PCM layout in every container, and the checks of our readers against it and against Windows (see its README) |
| `tools/wmvprobe/` | the probes that worked out WMV 9 and VC-1 from Windows' encoder and decoder: the oracle DLL (`wmvoracle.c`), the walkers behind `src/vc1_tables.h`, the measurements of each rule, a generator of random streams (`fuzz.py`), and `vc1test.c` (our decoder as a DLL, to compare it with Windows') (see its README) |
| `tools/mp4vprobe/` | the probes that worked out MPEG-4 Part 2 from Windows' decoder: hand-built streams, the walkers behind `src/mpeg4_tables.h`, the measurements of each rule, model encoders for I, P and B frames, `mp4vtest.c` (our decoder as a DLL), and `clips.py` (test clips of real pictures) (see its README) |
| `tools/wmaprobe/` | the probes that worked out WMA, WMA Pro, WMA Lossless and (in `voice/`) WMA Voice from Windows' decoders: the oracle DLL (`oracle.c`, with Windows' encoders too), the measurements behind `src/wma_tables.h`, `src/wmapro_tables.h` and `src/wmavoice_tab.h`, the checks of `src/wma.c`'s, `src/wmapro.c`'s and `src/wmall.c`'s rules, and `wmaprotest.c`, `wmalltest.c` and `wmavoicetest.c` (our decoders as DLLs, to check them against Windows') (see its README) |
| `tools/picsubtest/` | `picsubtest.c` (our picture subtitle decoders as a DLL) and `fuzz.py` (the generator's units decoded as made; damaged ones survived) |
| `tools/inflatetest/` | `inflatetest.c` (our DEFLATE decoder as a DLL) and `check.py` (against Python's zlib, and damaged streams) |
| `tools/av1simd/` | `av1simdtest.c` (the AV1 decoder's DSP functions in C and in our SIMD, as a DLL; `dsp8.c`/`dsp16.c` build the C per bit depth), `check.py` (each SIMD function against its C on random input, and their timings), `gen_itx_1d.py` (writes `src/av1/x86_itx_1d.h` from `itx_1d.c`) and `gen_sgr_drivers.py` (writes the C's self-guided restoration drivers into `src/av1/x86_lr.c`) |
| `tools/make_vsproj.py` | writes `msvc/`'s solution and projects from `build.bat`'s lists |
| `tools/export_github.ps1` | makes the `Github` folder: a copy of the project, with a fresh git history, to publish on GitHub |

### 🧪 Tests

The test run, the test encoders and the checks ([Testing](testing.md) says how to run them).

| File | What |
| ---- | ---- |
| `tests/run_tests.ps1` | the test run: makes the test clips, plays each scenario, checks the log and takes screenshots ([Testing](testing.md)) |
| `tests/hevc_conformance.py` | checks the HEVC decoders against the JCT-VC conformance MD5s (version 1 and RExt), narrowing mismatches down with the streams' picture hashes |
| `tests/hm_reference.py` | builds HM's decoder and shows where gvg's frames first differ from it |
| `tests/format_change.py` | joins conformance streams into ones that change picture size and format at every joint, and checks them against their parts |
| `tests/h264_conformance.py` | checks the H.264 decoders against the JVT conformance streams' reference output |
| `tests/jm_reference.py` | builds the JM reference decoder and encoder (fixing a bug of each); gives the conformance streams without reference output one (as checksums for the 2008 4:4:4 streams), and encodes the Extended-profile (SP, SI, slice groups, data partitioning), 4:4:4 and lossless streams the set lacks |
| `tests/audio2mp4.py` | wraps AC-3/E-AC-3 into MP4 (test material) |
| `tests/mp42avi.py` | remuxes MP4 into AVI in every form the reader takes (test material) |
| `tests/mp42frag.py` | rewrites MP4 as fragmented MP4 in every form the reader takes (test material) |
| `tests/mktracks.py` | Matroska or MP4 with several audio and subtitle tracks (test material) |
| `tests/subs/` | SRT, ASS and WebVTT test files |
| `tests/picsubs.py` | picture subtitles: DVD subpicture units in VobSub .idx/.sub files and PGS in .sup files (test material; also used by `mkdvd.py` and `mktracks.py`) |
| `tests/mkdvd.py` | a DVD-Video folder: two title sets, cells across VOB files, audio and subpicture streams (test material) |
| `tests/frag_check.py` | checks the fragment reader, packet by packet, against the MP4s the files came from and against Windows |
| `tests/mpeg4_check.py` | checks every frame of the MPEG-4 Part 2 clips in each container against the models' pictures |
| `tests/mp42flv.py`, `tests/flv_check.py` | write FLV files (H.264, HEVC, AV1; AAC, MP3, PCM; with and without onMetaData, a size change) and check every frame and sample against their sources |
| `tests/jpeg_enc.py`, `tests/jpeg_check.py` | a JPEG encoder written from T.81 (baseline, progressive, every sampling, restarts, Exif) that writes a 533-file suite with each file's coefficients; the check compares ours with them exactly and with Windows' pictures |
| `tests/gif_check.py` | writes 123 GIFs (every code size, interlacing, animations with every disposal) and checks each frame against Windows and the composition against the specification |
| `tests/webp_enc.py`, `tests/webp_check.py` | a WebP encoder written from RFC 9649 and RFC 6386 (lossless with every transform and code, a VP8 key-frame encoder, ALPH, animation) writing 363 files with exact sidecars; the check compares ours with them and with Windows |
| `tests/heif_mux.py`, `tests/heif_check.py` | a HEIF muxer (HEIC and AVIF from HEVC and AV1 key frames: grids, transformations, colr, alpha, every iloc layout) writing 118 files; the check compares sizes with the standard's, pictures with the video path's, and RGB with Windows' |
| `tests/apng_enc.py`, `tests/apng_check.py` | an APNG writer and compositor written from the PNG specification's third edition: 234 files (every format, dispose and blend, delays, split chunks, broken animations) with each frame as it should show; the check compares ours with them and the default images with Windows' |
| `tests/bmp_enc.py`, `tests/bmp_check.py` | a BMP, ICO and CUR writer from Microsoft's documentation: 277 files (every header, depth, bitfields, RLE, colour space, icon layout, broken ones) with their pixels; the check compares ours (`gvg --decode`) with them and Windows' |
| `tests/tiff_enc.py`, `tests/tiff_check.py` | a TIFF writer from TIFF 6.0 and its notes (and Windows' own encoder): 350 files of every compression, layout, depth and photometric, with their pixels; the check compares ours with them and Windows' |
| `tests/icc_make.py`, `tests/icc_check.py` | 40 ICC profiles written from the ICC specification (and Windows' own two), 4,479 colours through a reference transform, 68 pictures carrying them (PNG iCCP/sRGB/gAMA/cHRM/cICP with PQ and HLG, JPEG APP2, WebP ICCP); the check runs ours (`gvg --icc`, `gvg --decode --colour`) against them |
| `tests/gainmap_enc.py` | an Ultra HDR writer from Google's spec (on `jpeg_enc.py`): 66 gain-mapped JPEGs (1 and 3-channel maps, every size ratio, sRGB and P3, every XMP form, MPF-only, padding, invalid metadata) with what they mean; `check` reckons each at headrooms 1-16 from the spec's formulas and compares ours (`gvg --decode --wide H`) |
| `tests/hdrvideo_check.py`, `tests/avif_to_ivf.py` | HDR and wide-gamut video: the renderer's test frame (`--video-pattern`) in PQ, HLG and BT.2020 SDR, on SDR and in wide colour, against its own reckoning from ST 2084, BT.2100, BT.1886 and the primaries (8-bit screenshots and the scRGB read back); an HDR AVIF's AV1 as IVF video |
| `tests/ground_check.py` | what's behind see-through pictures in the window (light or dark squares), zoomed, animated, with pages and in wide colour too, against the pixels it works out itself |
| `tests/wide_check.py` | wide colour on `icc_make.py`'s pictures: `gvg --decode --wide H` against the 8-bit conversion and, for PQ and HLG, against its own reckoning from the standards at a headroom of 4; the viewer's scRGB frames (`--display-wide`) against its 8-bit ones |
| `tests/heifseq_mux.py`, `tests/heifseq_check.py` | a muxer of HEIF image sequences (HEIC and AVIF, from conformance streams: alpha tracks, sample tables of every kind, edit lists, brands) writing 45 files; the check compares what each shows, every frame and alpha plane (`gvg --seq-yuv`) with the stream decoded as video, durations and plays |
| `tests/mjpeg_clips.py` | Motion JPEG AVIs (4:2:0, without Huffman tables, 4:2:2, interlaced fields) from the JPEG encoder |
| `tests/h263_enc.py`, `tests/h263_check.py`, `tests/h263test.c` | an H.263 and Sorenson H.263 encoder written from the specifications (every mode it decodes, random choices, PB-frames, slices in any order, escapes) that reconstructs as a decoder must; the check puts its clips in 3GP, MP4, AVI, Matroska and FLV and compares ours with it, after a seek too, and with Windows' decoder (`--mf`); `build\h263test.dll` runs the decoder for the encoder's own scripts |
| `tests/mp43_check.py` | Microsoft MPEG-4 v3 (DivX 3) clips from `tools/mp43probe`'s models in AVI (MP43, DIV3) and Matroska: every frame against the model, after a seek too, and with `--mf` against Windows' AVI playback |
| `tests/msmpeg4_v12_check.py` | Microsoft MPEG-4 v2 and v1 clips from `tools/mp42probe`'s models in AVI (MP42, DIV2, MPG4, MP41) and Matroska: every frame against the model, after a seek too, and with `--mf` against Windows' AVI playback |
| `tests/dv_check.py` | DV clips of random frames from `tools/dvprobe`'s model encoder in raw .dv, AVI types 1 and 2, QuickTime (DV, DVCPRO) and Matroska: every frame against the model, after a seek too, the aspect in the log; and damaged files (bytes changed, segments blanked, a broken header, a frame of the other system, a file cut short) |
| `tests/vc3_conformance.py` | VC-3 against SMPTE RP 2019-2's conformance streams and the SMPTE reference decoder's outputs: every block's coefficients exactly, the samples within 1 at the stream's depth (and how close at 12 bits) |
| `tests/vc3_samples.py` | VC-3 in real files (MXF, QuickTime, raw): frames cut out and checked as above, the reference given copies whose HD raster is put right where a writer got it wrong; then each file through the player, frame for frame |
| `tests/prores_enc.py` | ProRes frames written from RDD 36 with made-up coefficients (every choice the syntax leaves an encoder varied), RDD 36's samples for them in doubles, and QuickTime, Matroska and AVI files of them |
| `tests/clean_aperture.py` | The container's crop (QuickTime's clean aperture, Matroska's PixelCrop): `gvg --compare --container-crop` on made-up ProRes files and real ones, each crop exactly the part of the picture the box says; where FFmpeg crops |
| `tests/pixel_aspect.py` | The pixel shape pictures are shown in (QuickTime's `pasp`, Matroska's display size, DV's own) and the window's size from it: `gvg --compare --container-crop` on made-up ProRes files, real ones with a `pasp` or display size, and DV files; FFmpeg's sample aspect ratio compared |
| `tests/prores_check.py` | ProRes: the made-up frames' coefficients, quantization indices and alpha exactly, samples as RDD 36's; FFmpeg (a black box) on them and on real files; the player on both, frame for frame |
| `tests/ogg_chain_check.py` | chained Ogg files: Opus links (random CELT frames, mono and stereo), a minimal Vorbis link at 44.1 kHz, two Theora clips of different sizes; each chain against its parts, from the start and after a seek |
| `tests/theora_enc.py`, `tests/theora_check.py` | a Theora encoder written from the specification (every mode, token and run form, 4:2:0/4:2:2/4:4:4, offset picture regions, repeats, Ogg pages) that reconstructs as a decoder must; the check compares ours with it, after a seek too, and with Windows' Theora decoder (`--mf`) |
| `tests/thumb_check.py` | thumbnails asked of the DLL as File Explorer does: their size and what's in them (a picture's against the player's decoding), several at once, and damaged files |
| `tests/svgtext_check.py` | text in SVGs: each one drawn again from its letters' outlines, taken through GDI and put in place by the test, and compared |
| `tests/svgeffect_check.py` | masks, patterns, markers and see-through gradients in SVGs: each drawing drawn again in what Direct2D draws by itself and compared; then ones that use them without end or far too often, which have to be done in time |
| `tests/svgfilter_check.py` | filters in SVGs: each drawing drawn again in shapes and colours worked out from the spec's formulas, blurs, turbulence and convolutions against pictures the test works out; then filters far too large, deep or many, which have to be done in time |
| `tests/svgpacked_check.py` | drawings and fonts packed in SVGs: each drawing drawn again with the picture's shapes in their place, or the same font as it's installed; then far too many pictures in pictures, and damaged fonts |
| `tests/svg_check.py` | SVGs that would take hours: the window has to go on answering, the drawing has to be given up in time, and nothing may be left running |
| `tests/assoc_check.py`, `tests/assoctest.c` | what `--register`, `--install` and their opposites leave in the registry and on disk, tried on a registry file and a folder of their own |
| `tests/fbx_real.py` | FBX files from real programs, read a second time by a reader of its own: every triangle of gvg's against the polygon it came from |
| `tests/model_make.py`, `tests/model_check.py` | writers for STL, OBJ, 3MF, FBX, DXF and STEP; the check writes models of known shape, compares the triangles, size, area, volume and colours gvg reads, then damages each file and opens it again |
| `tests/measure_check.py` | measuring and cutting in the window: clicks all over models of known shape, against a ray tracer of its own; the cut faces' colours, the keys, the slider |
| `tests/faces_check.py` | measuring faces, edges and holes: shapes whose every face is known, in files and clicked at in the window, one and two at a time; the round faces of KiCad's parts against the sizes in their STEP files |
| `tests/png_check.py` | writes 540 PNGs of every kind (and damaged ones) and checks our decoder against Windows' with `gvg --compare-image` |
| `tests/avi_check.py` | checks the AVI reader, frame by frame and sample by sample, against the streams' other containers |
| `tests/mp42ts.py` | remuxes MP4 or raw MPEG video into MPEG transport streams (test material) |
| `tests/mpeg2_conformance.py` | checks the MPEG-1/2 decoder against the reference decoder |
| `tests/tagged_audio.py` | synthesised music tagged in every format we read, with covers (test material) |
| `tests/morepics_check.py` | the new picture formats written from their specifications and checked pixel by pixel; DDS against Direct3D's own decoding |
| `tests/wic_formats_check.py` | pictures through the viewer's own path (`--decode --viewer`): DDS, and a DNG through Windows' Raw Image Extension |
| `tests/compare_builds.py` | runs two builds (GCC's and Visual Studio's) on the local test collections and compares every frame, sample and picture byte for byte |
| `tests/mp42mkv.py` | remuxes MP4 (H.264 or HEVC, AAC) into Matroska in every form the reader takes (test material) |
| `tests/audio2mkv.py` | wraps a FLAC, MP3, AC-3 or E-AC-3 file's frames into Matroska (test material) |
| `tests/webm2ogg.py` | remuxes a WebM file's Vorbis or Opus track into Ogg (test material) |
| `tests/flac_torture.py`, `tests/flac_check.py` | a FLAC encoder that uses every coding tool at random and writes the exact PCM too; the check compares ours with it sample for sample |
| `tests/heaac_clips.py` | HE-AAC and HE-AAC v2 clips for the test run, from `tools/aacprobe`'s encoder |
| `tests/vpx_vectors.py` | checks VP8, VP9 and AV1 against libvpx's and libaom's test vectors (an MD5 per frame) |
| `tests/dav1d_testdata.py` | checks AV1 against dav1d's own test data (an MD5 per stream) |
| `tests/realworld_check.py` | the picture decoders on other people's test files (HEIF conformance and others), kept in `build\realtest` |
| `tests/opusgen/` | a local page and server for making Opus test streams in a browser |

---

[🏠 README](../README.md) · [📚 All docs](README.md)
