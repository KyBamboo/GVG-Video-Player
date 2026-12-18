# ▶️ The player

[🏠 README](../README.md) · [📚 All docs](README.md)

What the player does around the decoders: subtitles and tracks, the picture on screen, sound, controls, the music screen, and what is left to Windows' Media Foundation.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## Subtitles

- **Subtitles** (`src/subs.c`, `src/subrender.c`): SRT, ASS/SSA and WebVTT files, and
  the text tracks inside Matroska (S_TEXT/UTF8, S_TEXT/ASS and SSA, S_TEXT/WEBVTT) and
  MP4 (3GPP timed text, ISO WebVTT). A track inside the file is read on a thread of its
  own around where playback is, so a long film is never read through first. Files beside
  the video with its name (`Film.srt`, `Film.en.srt`) load by themselves; others can be
  dropped on the window or opened from the tracks menu. What shows first: such a file,
  else a track marked forced, else one marked default. Our own ASS renderer draws them
  with Windows' fonts through GDI (Japanese, Chinese and so on through Windows' font
  linking): styles, colours and transparency, round borders (a distance transform) and
  BorderStyle 3 boxes, shadows, `\be` and `\blur`, wrapping as WrapStyle says,
  alignment and margins, `\pos`, `\move`, `\fad` and `\fade`, font, size, bold,
  italic, underline, strikeout, scaling and spacing changes, `\r`, and lines that keep out of each
  other's way (and above the control bar while it shows). SRT's and WebVTT's tags
  (`<b>`, `<i>`, `<u>`, `<s>`, `<font color>` and `<font face>`, WebVTT's `line:` setting) and timed text's styled
  runs become the same override tags; those get a style of our own. Not done yet: `\t`
  animation, karaoke timing, rotation and shearing, `\clip`, drawings, and fonts attached to
  Matroska files. Checked on our own test files
  (`tests/subs`, `tests/mktracks.py`); no subtitled film from elsewhere has been tried.

- **Picture subtitles** (`src/picsub.c`): DVD's subpictures (in DVD-Video folders, with the
  title set's languages and stream numbers for the picture's shape, and the program
  chain's palette; in plain .vob/.mpg files, in plain colours), VobSub (.idx with its
  .sub, also in Matroska as S_VOBSUB, its CodecPrivate the .idx's setup) and Blu-ray's
  PGS (.sup files, Matroska's S_HDMV/PGS, and .m2ts transport streams). DVD's units:
  the run-length coded fields, the four colours and contrasts, the area, start and stop
  times from the control sequences, forced starts. PGS: compositions, windows, palettes
  with alpha, objects in several segments, cropping, epochs, and display sets that
  replace or clear what shows; several objects make one picture. A picture whose end the
  stream doesn't give lasts until the next. They're drawn from their canvas (the video's
  frame) onto the picture, kept above the controls while those show. Matroska tracks
  compressed with zlib (as mkvmerge does VobSub's) are inflated by our own DEFLATE decoder
  (`src/inflate.c`; checked against Python's zlib on 1536 streams). Checked on our own
  units and display sets (`tests/picsubs.py`, its text drawn with Arial), and both
  decoders survive damaged data (`tools/picsubtest/fuzz.py`); no disc or film from
  elsewhere has been tried. Not read yet: DVB subtitles, MP4's VobSub, DVD's forced
  subpictures on their own while subtitles are off, and colour or contrast changes inside
  a DVD picture.
  Damaged files and samples (107 of them) and extreme values played without a crash.

## Audio tracks

- **Audio track choice**: a file's audio tracks are listed (Matroska and MP4 with their
  language and name, MPEG-TS with its language descriptors, MPEG-PS, a DVD title's
  streams with their languages, ASF, AVI, FLV, MXF and raw DV; Media Foundation's view of
  anything else) and can be switched while playing: the new
  track is opened before the old one is let go (one that can't be played leaves things
  as they were), the sound device reopens in its format, and it carries on from where
  playback is. A file starts with its default track (Matroska's default flag, MP4's
  first enabled sound track).

## The picture on screen

- Our own renderer: frames stay on the GPU and a pixel shader converts YUV to
  RGB using the stream's BT.601/709/2020 matrix and range, with correct aspect
  ratio, cropping and letterboxing. Phone videos stored sideways are turned
  upright from the MP4 track's rotation, Matroska's projection roll (or
  Media Foundation's), and the
  window and screenshots follow.

- **HDR and wide-gamut video** (`src/render.c`'s `ps_yuv_hdr`): the colour primaries and transfer each
  stream says it has (its bitstream's: H.264 and HEVC VUI, AV1's sequence header, ProRes's frame header (PQ
  and HLG too), VC-3's and Theora's own; else its container's:
  MP4's colr and vpcC, Matroska's Colour; Media Foundation's for what it decodes) and its HDR peak (HEVC's
  mastering display and content light level SEI, AV1's metadata OBUs, MP4's mdcv and clli, Matroska's MaxCLL
  and MasteringMetadata) go with each frame to the renderer. PQ (HDR10) and HLG video is no longer shown as if
  it were SDR (washed out): its light (ST 2084's EOTF, or BT.2100's HLG with its OOTF at 1000 cd/m2; 203 cd/m2
  as SDR white, BT.2408's reference white) goes to BT.709's primaries and is tone-mapped as HDR pictures are
  (unchanged to 0.75 of the top, rolled off to it from there; the peak MaxCLL, else the mastering display's,
  else 1000 cd/m2): onto SDR white for an SDR display, onto the display's own peak (its headroom) where
  Windows manages colour (HDR), there through the scRGB swap chain pictures use. SDR video in BT.2020's or
  P3's primaries is taken to BT.709's (by BT.1886's gamma 2.4 and back, as SDR video has always gone out),
  clipped on an SDR display, kept whole in wide colour. SDR BT.709 video goes out as it always has, through the
  8-bit swap chain. Checked (`tests/hdrvideo_check.py`) on a test frame of known Y'CbCr values (`gvg
  --video-pattern`): PQ (peak 1000, 4000, none), PQ in P3, HLG, BT.2020 SDR and BT.709 SDR on SDR, and PQ, HLG
  and BT.2020 SDR in wide colour at a headroom of 4, every pixel within 1 of this file's own reckoning from
  the standards, and in wide colour the scRGB itself, read back (`--shot FILE.half`), within 0.5% up to the
  headroom; and on Netflix's HDR test picture as a second of AV1 video (`tests/avif_to_ivf.py`): PQ found in
  its sequence header, 30 frames, tone-mapped, and in wide colour through scRGB. Not seen on an HDR screen yet.
  Dynamic metadata (HDR10+, Dolby Vision) isn't used: the static peak is.

## Sound

- WASAPI audio output. Its playback position is the master clock that video
  frames are timed against. With no working audio device (a monitor's
  speakers while the display sleeps, say) playback carries on without sound
  and picks the device up again within a second of it coming back.

## Controls

- Keeps Windows awake while playing, and the display on for video, or for
  any sound coming out of the monitor's own speakers.

- Accurate seeking, pause, volume/mute, fullscreen, drag & drop, open dialog,
  PNG screenshots, per-monitor DPI.

- **The window fits what opens**: a video sizes it to the picture, at most 85% of
  the screen and centred; a picture makes it at least 640 x 400 too. Not in
  fullscreen or when maximised.

- An OSD control bar: play/pause, skip back 10 s and forward 30 s, tracks
  (audio, subtitles, a DVD's titles, and loading a subtitle file), repeat, mute and fullscreen buttons, a seek bar, time,
  the file's name (clicked: its full path, to copy), codec info and volume. It
  hides while playing and returns when the mouse moves. In a narrow window the codec info gives way first,
  then the name moves to a line of its own above the seek bar (above the info line for a picture), cut with an
  ellipsis to fit, and the time shows the position alone where the duration wouldn't fit.

- **Previous and next file**: arrows at the window's left and right edges, halfway down, shown with the
  other controls, open the file before or after this one in its folder (`src/folder.c`): the media files and
  pictures there, in the order Explorer lists them by name (`StrCmpLogicalW`: "clip 9" before "clip 10"),
  hidden and system files left out. An arrow shows only where there is a file that way, and the folder is
  read again on each step, so files added or deleted meanwhile count. Going through a folder leaves the
  window's size alone, so the arrows stay under the mouse; N and P do the same from the keyboard, and so do
  Left and Right on a picture or a 3D model. A file that won't open keeps its arrows, to step past it. Not for DVDs (their
  folder holds the disc's parts).

## Music

- Audio files get a screen of their own: the cover picture, title, artist
  and album, and a spectrum visualiser of what is being heard, over a
  blurred copy of the cover. The bars take the cover's colours. Our own tag
  readers cover ID3v2/ID3v1 (MP3), FLAC, Ogg Opus/Vorbis, MP4/M4A,
  Matroska, WAV, AIFF and WMA; files without a picture use the folder's
  `cover.jpg`/`folder.jpg`, and untagged files show their name.

## Its icon

- Its own icon (`res/gvg.ico`, drawn by `tools/make_icon.py`).

## Media Foundation

- Everything else goes through Media Foundation, with hardware (D3D11/DXVA)
  or software decoding: what our decoders leave (MPEG-4 Part 2's static sprites,
  for one), interlaced VC-1 with `--mf-interlaced-vc1`, and sound codecs we don't
  decode. Only codecs
  graphics chips decode (H.264, HEVC, VP9, AV1, MPEG-2, VC-1) get the D3D11
  device; the others' frames come in system memory for our renderer to
  upload. With the device, Windows copied a software decoder's frames into GPU
  memory through a video processor: 46-52 ms a 720p WMV 8 frame on this
  laptop (back when Windows decoded WMV 8), so that video fell 0.3-1.3 s behind
  its sound; now 0.9 ms, decoding included. (Windows' WMV decoder says it can use D3D11, for WMV 9's sake, so
  the codec decides, not the decoder.) The log gives the time per frame
  (`mf: N video frames read, X ms a frame`).

What plays: everything our own readers and decoders take ([Containers](containers.md),
[Video](video.md), [Audio](audio.md)), none of which needs a Store extension, and then
whatever else Media Foundation can decode on the machine.

"Everything" is the goal, and see the [roadmap](roadmap.md) for how the rest gets covered.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
