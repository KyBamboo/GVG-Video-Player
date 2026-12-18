# 🖼️ Pictures

[🏠 README](../README.md) · [📚 All docs](README.md)

How GVG shows pictures, its own picture decoders, colour management and HDR photos.

File paths here are from the repository's top folder (`src/…`, `tests/…`, `tools/…`).

## 🔎 Thumbnails in File Explorer

Windows shows PNG, JPEG and the other common kinds by itself. Once GVG is installed (`gvg --install`) or registered
(`gvg --register`), these get thumbnails too:

| Kind | Files |
|---|---|
| **Photoshop** | .psd, .psb |
| **SVG** | .svg, .svgz |
| **Games and textures** | .dds (Windows itself shows only those in BC1 to BC3), .tga, .qoi |
| **High dynamic range** | .hdr, .pic, and .exr when it's uncompressed |
| **netpbm** | .pbm, .pgm, .ppm, .pnm, .pam |

- It's the picture the player shows, made smaller. See-through parts stay see-through.
- An SVG that's all dark or all light gets white or dark behind it, so you can see it on any window.
- **Files that keep their icon**: those the player can't open either, those over 256 MB, and an SVG that takes more than
  15 seconds to draw.
- Another program's thumbnails for one of these types are left alone.

How it's done: the DLL that makes [3D models' thumbnails](models.md#-thumbnails-in-file-explorer) (`src/thumbs.c`) decodes
them with the player's own decoders (`src/thumbpic.c`), large ones one at a time. SVG is the exception: like
the player, the DLL has a process of its own draw each one, and stops it when the time is up (see SVG under "Showing
pictures").

`tests\thumb_check.py` asks for them as Windows does and compares each with what the player decodes, shrunk the same way:

- 🎯 **288 real files** found on one PC (252 of them SVG, the rest DDS, netpbm, OpenEXR and TGA): 287 the same as in the
  player. The other is a broken SVG, which gets none.
- The test pictures of every format above (`tests\morepics_check.py`), at 256 and 48 pixels: all the same.
- 3,900 damaged copies of those gave a thumbnail or none, and none crashed it.
- Files of a few hundred bytes that say they're 11,000 x 11,000 took up to 3.2 seconds each, and never more than 2.8 GB of
  memory between them; larger claims are refused at once.

None of the real files was a Photoshop, QOI or Radiance one: those have been tried on the test pictures only.

## Showing pictures

- **Pictures**: PNG, JPEG, GIF, WebP, HEIC, AVIF, BMP, ICO, CUR, TIFF, netpbm (PBM, PGM, PPM, PAM), QOI, TGA,
  Radiance HDR, DDS, Photoshop (PSD, PSB) and uncompressed OpenEXR through our own decoders; SVG drawn by
  Windows' Direct2D; JPEG XR, JPEG XL and cameras' raw files (DNG, CR2, CR3, NEF, ARW, ORF, RW2, RAF and more,
  with Windows' Raw Image Extension) through Windows'. They are shown fitted to the window (never enlarged), on black, with the
  format and size at the bottom left, the name in the middle of the bottom bar (as in playback: clicked, it
  opens the path box), the fullscreen button and the arrows; the controls hide when the mouse rests, as in
  playback. Pictures over 8192 pixels on a side are halved until they fit
  (no screen shows more); the GPU's mipmaps scale them down smoothly. **Every format but SVG, JPEG XR, JPEG XL
  and raw files is decoded by our own decoders** (below); those, and any file ours refuses, go to the Windows
  Imaging Component, as Media Foundation once played everything. Photos are turned upright by their orientation:
  our JPEG decoder reads Exif's, our TIFF decoder the Orientation tag, our HEIF decoder its turns and mirrors, and
  for pictures Windows decodes, Windows' `System.Photo.Orientation` (a PNG's or WebP's Exif isn't read). Besides
  the usual extensions, `.dib` is BMP, `.jfif` and `.jpe` JPEG, `.pnm` netpbm, `.pic` Radiance and `.wdp` JPEG XR.
  **Colour managed** (`src/icc.c`): a picture's ICC profile, its H.273 primaries and transfer (PNG's cICP,
  HEIF's colr, the bitstream's), sRGB, or gamma and chromaticities, taken to the display's profile. Animated GIFs play, looping. **Zoom**: the mouse wheel zooms
  in and out around the pointer, + and - around the middle, 0 fits the picture to the window again and 1 shows
  its own pixels; zoomed in past the window, it is dragged with the mouse. The bottom line says the zoom.
  Animated WebPs, APNGs, HEIC sequences and animated AVIFs play too; an APNG that says how many times it plays
  comes to rest on its last frame, as its specification says.

- **See-through pictures** lie on a checkerboard, so you can see both what's on them and where they're clear: light
  squares under a dark or colourful drawing, dark ones under a white one. **B** switches to the other. A solid picture has
  nothing behind it. Which it gets (`image_ground` in `src/image.c`) goes by how well the drawing's edge stands out on each,
  and a little by the rest of it: a white sticker with a black outline gets the light one, a white plate with black words on
  it the dark one. An animation keeps the one its first frame with something on it got. It's drawn only in the window: the
  picture itself, and its thumbnail, stay as they are. `tests/ground_check.py` compares the window's pixels with those it
  works out itself, 8-bit and in wide colour: all 20 tests within rounding.

## PNG and APNG

- **Our own PNG decoder** (`src/png.c`, from the W3C's PNG specification, ISO/IEC 15948): every colour type
  at every bit depth it allows (greyscale at 1, 2, 4, 8 and 16 bits, palettes at 1 to 8, RGB, grey with
  alpha and RGBA at 8 and 16), Adam7 interlacing, the five filters, palettes shorter than their depth
  allows, and tRNS as palette alpha or as a transparent grey level or colour (masked to the bit depth, as
  the specification says decoders must). Its colour chunks (cICP, iCCP, sRGB, gAMA, cHRM) go to colour
  management (below); text and the rest are passed over. A file cut short or broken shows what came before
  the damage.
  **APNG** (the third edition's acTL, fcTL and fdAT): frames at their places, blended over or replacing what
  is there, disposed of as each says (left, cleared, or put back as it was, a first frame's "previous"
  counting as "background"), the default image in the animation or not, delays as fractions of a second
  (10 ms or less shown for 100, as browsers do), and num_plays. An animation with any error (chunks out of
  sequence, a frame outside the canvas, num_frames not the count, a CRC or a zlib stream cut short) shows
  its default image, as the specification asks (13.1); the animation's chunks and data are checked when the
  file opens, so that happens before it starts. Checked on the 234 files `tests/apng_enc.py` (written from
  the specification) makes, with each frame as it should be composed: **all 204 animations exact** (blends
  of partial alpha onto partial alpha within 2, the rounding the specification leaves open), all 30 that
  must show as stills do, and every default image identical to Windows'.
  It is **identical to Windows' PNG decoder on all 533 intact pictures** `tests\png_check.py` writes (for
  three seeds), every sample of every pixel at 16 bits: each colour type and depth, interlaced and not, at
  sizes from 1x1 up through those where Adam7's passes are empty, each filter, tRNS in every form, zlib at
  every level and split over many IDATs, ancillary chunks around them. (The colour of a pixel both make
  fully transparent isn't compared: Windows turns grey pictures with a transparent level into palette
  pictures whose transparent entry is black.) A 12000x800 PNG decodes in about 80 ms. Its inflate
  (`src/inflate.c`, also Matroska's zlib tracks') was rewritten for it: codes are looked up 10 bits at a
  time from a 64-bit bit buffer, where it had read them a bit at a time.

## JPEG

- **Our own JPEG decoder** (`src/jpeg.c`, from ITU-T T.81 and JFIF, T.871): baseline and extended sequential
  Huffman coding, and progressive (spectral selection and successive approximation, EOB runs, the refinement
  scans' correction bits), any sampling factors from 1 to 4 (fractional ratios too), restart intervals,
  scans of one component or several, greyscale, YCbCr and RGB (Adobe's APP14), CMYK and YCCK (Adobe's
  inverted storage undone; Windows' own CMYK files give the same ink within 3), 8-bit and 16-bit
  quantization tables, an ICC profile in APP2 pieces, and T.81 Annex K's Huffman tables for files that leave
  theirs out (Motion JPEG frames). The inverse DCT is computed as the formula has it (in floating point,
  rounded once), not as a fast fixed-point approximation; chroma is upsampled as Windows' decoder does it,
  measured: interpolated between the nearest samples where the ratio each way is 1 or 2, repeated at 3 and 4
  and where it is halved across to 2 samples or fewer. Arithmetic coding, lossless, hierarchical and 12-bit
  files are left to Windows' decoder. A 4000x3000 photo decodes in about 200 ms. Checked on 533 files a test encoder
  written here from T.81 makes (`tests/jpeg_enc.py`; every sampling, baseline, one scan per component, four
  progressive scripts down to three bits of successive approximation, restarts every 1 to 64 MCUs, sizes
  from 1x1, quality 1 to 100, Exif orientations in both byte orders): **the coefficients ours decodes are
  exactly those the encoder wrote, in all 533** (`gvg --jpeg-coefs`); and its pictures are within 3 of
  Windows' decoder in all 513 that Windows decodes (it refuses fractional sampling ratios), 0.25% of samples
  more than 1 off, the rest being the inverse DCT's and the colour conversion's rounding, which T.81 leaves
  to decoders (`tests/jpeg_check.py`).

## GIF

- **Our own GIF decoder** (`src/gif.c`, from the GIF89a specification): LZW at every code size, with clear
  codes and with full tables kept, interlacing, global and local colour tables, transparency, and animation:
  frames composed onto the screen as browsers show them (the screen starts transparent, disposal 2 clears to
  transparent, 3 restores what was there), delays under 20 ms taken as 100 ms. Each frame is identical to
  Windows' decoder's (which gives frames uncomposed), and the composed frames and delays to the
  specification's, on 123 GIFs `tests/gif_check.py` writes (each colour count from 2 to 256, noise that fills
  the code table again and again, interlaced pictures 1 to 33 rows high, GIF87a, and random animations with
  every disposal method), for two seeds.

## WebP

- **Our own WebP decoder** (`src/webp.c`, from RFC 9649): lossy pictures on our VP8 decoder (BT.601 at limited
  range, chroma interpolated between the nearest samples), with their ALPH alpha planes (raw or lossless-coded,
  every filter); lossless VP8L with every transform (the 14 predictors, colour, subtract-green, colour indexing
  at every bundling width), the colour cache, LZ77 with the 2D distance map, and meta prefix codes; and
  animation (ANMF frames placed, blended or not, disposed, composed as browsers show them: on a transparent
  canvas, durations of 10 ms or less taken as 100). Checked on 363 files a test encoder written here from the
  RFCs makes (`tests/webp_enc.py`, `tests/webp_check.py`): all 231 lossless pictures exact, the VP8 planes of
  all 107 lossy ones identical to the encoder's own reconstruction, every lossy alpha plane exact, all 18
  animations composed as the RFC has it; and against Windows' WebP decoder, lossless identical and lossy within
  1, on all but two files whose header says they have no alpha while their pictures have it (Windows then
  shows them opaque; the RFC says that flag is only a hint). Google's own encoder's files (Chromium's canvas,
  lossy, lossy with alpha and lossless) decode the same way.

## HEIC and AVIF

- **Our own HEIF reader** (`src/heif.c`, from ISO/IEC 23008-12; HEIC and AVIF): the primary item, its data in
  any number of extents in the file or in `idat`, `grid` items (tiles decoded in parallel, the picture cropped
  to the output size), `iden`, an alpha auxiliary image, and the transformations in their order: `clap`,
  `irot`, `imir` (axis 0 exchanging top and bottom, as the standard's amendment and Windows have it). HEVC
  pictures go through our HEVC decoder (`src/hevc_still.c`: an IRAP picture with its hvcC's parameter sets,
  cropped to its conformance window), AV1 ones through our AV1 decoder (the av1C's sequence header when the item
  has none). Colour as the item's `colr` (nclx) says, else as its bitstream says, and unspecified, BT.601 (what
  libheif and libavif do); 4:2:0 chroma sited on the left as HEVC and AV1 video have it. An iPhone-sized photo
  (48 tiles of 512x512, 4032x3024) decodes in about 0.25 s. Checked on 118 files a muxer written here makes
  (`tests/heif_mux.py`, `tests/heif_check.py`) from HEVC and AV1 key frames (8 and 10-bit, 4:2:0, 4:2:2,
  4:4:4, monochrome, grids, crops, rotations, mirrors, alpha, every iloc layout): all show at the size the
  standard gives, and every primary picture is identical to the same picture decoded as video. Windows'
  decoder differs where it departs from the standard, measured by the muxer's check: it uses BT.709 for 8-bit
  pictures and BT.601 for grids whatever `colr` says, crops only on even pixels, shifts the tiles of grids of
  odd size, drops alpha, and refuses items in several extents. A `prem` reference (colours multiplied by
  alpha) is undone. Layered AV1 items show the operating point their `a1op` picks and the layer their `lsel`
  names (else the operating point's highest). AV1 chroma is sited where the sequence header's
  chroma_sample_position says (unknown: in the middle, as the JPEGs and PNGs AVIFs are made from have it).
  Not done: image items coded predictively from other items (`pred`; Windows refuses those too) and H.264
  image items.

## HEIC sequences and animated AVIF

- **HEIF image sequences** (`src/heifseq.c`; HEIC sequences, animated AVIF): a `pict` track of HEVC or AV1
  pictures, decoded by the video decoders (the MP4 reader takes `pict` tracks as video and `auxv` ones as
  auxiliary video), with an alpha track (`auxv`, an `auxl` reference to it, `auxi` saying alpha) and `prem`;
  colour as the track's `colr`, else its bitstream's, else BT.601, as stills. A file shows its sequence when
  its major brand is a sequence brand (`msf1`, `hevc`, `avis`...) or it has no primary item; else its still.
  What shows when follows the edit list (ISO/IEC 14496-12 8.6.6): empty edits are pauses, each edit a stretch
  of the media (frames whose composition times fall in it; a sample with the offset 0x80000000 never does),
  the last frame held past the media's end, the list repeated to the track's duration if its flag says so
  (all 1s: forever; the last time as far as it reaches); without an edit list, every frame, forever, as
  browsers loop them. Checked on 40 files `tests/heifseq_mux.py` makes from conformance streams (B-frames
  reordered by ctts, P-only, hidden AV1 frames, 8 and 10-bit, 4:2:0, 4:2:2, 4:4:4, monochrome, alpha before
  or after the colour track, stz2, co64, edit lists, two picture tracks, each brand): **all 40 show what
  they should, every frame and alpha plane identical to the stream decoded as video**, with the durations
  and plays the file gives. An alpha track that ends early leaves the frames after it opaque.

## BMP, ICO and CUR

- **Our own BMP, ICO and CUR decoder** (`src/bmp.c`, from Microsoft's documentation): every header (core, info,
  V2-V5, OS/2's of 16-64 bytes, longer ones as V5), 1, 2, 4 and 8 bits with palettes (an index past the
  palette opaque black), 16, 24 and 32 bits, bitfields and alpha bitfields (any contiguous masks, scaled
  exactly to 8 bits), RLE8 and RLE4 with deltas (pixels never set transparent, as browsers show them), JPEG
  and PNG inside, both row orders, V4/V5 colour spaces (calibrated, sRGB, embedded profiles; linked profiles
  are not opened); a 32-bit picture's fourth byte is alpha when any pixel's isn't 0 (browsers' rule).
  Icons and cursors: their largest (deepest) image, PNG or a DIB with its AND mask. Checked on 277 files
  `tests/bmp_enc.py` writes: **all 245 decodable ones exactly as they should be**, and 31 of the 32 broken
  ones refused (the one left, a 20-byte header, is OS/2's, which allows it). Windows' decoder departs from the
  documentation in 86 of them (it refuses 2-bit pictures, alpha bitfields, embedded JPEG and PNG and some
  headers, scales some fields by bits rather than exactly, shows unset RLE pixels black, ignores 32-bit alpha).

## TIFF

- **Our own TIFF decoder** (`src/tiff.c`, from TIFF 6.0, Adobe's notes on Deflate, JPEG and floating point,
  BigTIFF, and ITU-T T.4 and T.6): classic and BigTIFF, either byte order, strips or tiles, chunky or planar;
  no compression, PackBits, LZW, Deflate, JPEG (with JPEGTables), old-style JPEG (compression 6), CCITT modified
  Huffman, Group 3 (1D and 2D) and Group 4; predictors 2 and 3; FillOrder 2; 1-64-bit integers (signed too), 16, 24, 32 and 64-bit floats
  (linear light: encoded for the display unless a profile says otherwise); white or black is zero, RGB,
  palettes, CMYK (with its alpha), YCbCr subsampled (planar too), CIELab and ICCLab; associated and
  unassociated alpha; Orientation; the ICC profile tag. **Pages**: every image in the IFDs' main chain is a
  page, but reduced-resolution copies and transparency masks (NewSubfileType), so a thumbnail isn't page 2;
  Page Down and Page Up turn them (Home and End: the first and last), the line under the picture says which
  ("page 3 of 4"), and a page that won't decode leaves the others to turn to. Strips cut short show the rows
  that decoded whole. Checked on 350 files `tests/tiff_enc.py` writes (48 of them by Windows' own encoder):
  **all 339 decodable ones as they should be** (16-bit CMYK within 2 at 8 bits, the depth our CMYK path works
  at), all 11 broken ones refused. Windows refuses 52 of them (BigTIFF, uncompressed YCbCr, odd depths, 24 and
  64-bit floats, 16-bit Lab) and differs in 47. The 6 with pages: the pages counted as they should be, and
  every later page identical to Windows' decoding of its IFD (or, where Windows refuses the file, the size it
  was made at); libtiff's `text.tif`'s second page too (its first is ThunderScan, which ours doesn't do).

## More formats

- **More picture formats of our own** (`src/raster.c` what they give back: 8 or 16-bit RGBA, or high dynamic
  range as 16-bit PQ with 1.0 as 203 cd/m2, so HDR pictures show their highlights on an HDR display and are
  tone-mapped on an SDR one):
  - **netpbm** (`src/pnm.c`, from netpbm's format pages): PBM, PGM and PPM, plain and raw, maxval to 65535
    (16 bits above 255), comments, several images in a file (the first shown); PAM with its tuple types.
  - **QOI** (`src/qoi.c`, specification 1.0) and **TGA** (`src/tga.c`, Truevision's TGA 2.0): every image type
    (colour-mapped, true-colour, grey, raw and run-length), colour maps with a first index, the four origins,
    runs across rows, the extension area's alpha kinds (alpha, premultiplied, none; 1.0 files' all-zero alpha bits
    taken as opaque). TGA has no signature, so it's tried last, on a header whose fields all make sense.
  - **Radiance HDR** (`src/radiance.c`, Radiance File Formats): RGBE and XYZE, flat and both run-length
    encodings, the eight scanline orders, PRIMARIES taken to BT.709's.
  - **DDS** (`src/dds.c`, Microsoft's Programming Guide for DDS and the Khronos Data Format Specification's S3TC,
    RGTC and BPTC chapters): legacy masks, DXGI's integer, SNORM, float, 10:10:10:2, 11:11:10 and 9:9:9:5 formats,
    BC1-BC5, BC6H and BC7 (the partition and anchor tables and BC6H's block layouts as Khronos publishes them),
    premultiplied and opaque alpha; the first surface. Windows' own DDS decoder took only BC1-BC3. Checked against
    Direct3D 11's own reading of the same surfaces (`gvg --dds-gpu`): BC7, BC6H, BC4, BC5 and the floats the same,
    BC1-BC3 within Direct3D's coarser rounding of their mixed colours.
  - **Photoshop** (`src/psd.c`, Adobe's Photoshop File Formats Specification): PSD and PSB's merged image, raw,
    PackBits or ZIP, in every colour mode (bitmap, grey, indexed with its transparent index, RGB, CMYK with its
    profile, Lab, multichannel, duotone), 8, 16 and 32 bits (HDR), its transparency where the layer count says so.
    ZIP with prediction is refused: its predictor isn't published.
  - **OpenEXR** (`src/exr.c`, OpenEXR's File Layout and Technical Introduction): **uncompressed files only**, scan
    lines or tiles, single or multi-part, HALF, FLOAT and UINT channels, RGB(A), luminance or luminance/chroma,
    the data window in the display window, chromaticities. The layout document leaves every compression method
    (RLE, ZIP, PIZ, PXR24, B44, DWA) to OpenEXR's source code, which isn't a published standard, so compressed
    files are refused saying so. (Uncompressed is what SMPTE ST 2065-4's ACES files are.)
  - **SVG** (`src/svg.c`): drawn by Direct2D (Windows 10 1703 and later) at the drawing's own size, scaled up to
    1024 pixels on its longer side so it stays sharp; .svgz too. Direct2D draws static SVG, and passes over style
    sheets, so `src/svgstyle.c` puts what a `<style>` says into each element's own `style` first: rules for an element's
    name, a class or an id. Rules that go by an element's place (`g .a`, `a > b`), `@` rules (but for `@font-face`) and
    CSS variables aren't followed. Links between a drawing's parts work both ways they're written, SVG 2's `href` and
    the older `xlink:href` (Direct2D knows only the older one, so the same file turns the one into the other). Three
    elements Direct2D draws nothing of are put another way too: a `<symbol>` shows wherever the drawing uses it, what's
    in an `<a>` shows like the rest, and a `<switch>` shows the first of its parts that's for everyone or for your
    Windows' language. A file with nothing but symbols in it, as websites keep their icons in, shows nothing, as in a
    browser.

    **Text** Direct2D doesn't draw at all, so `src/svgtext.c` turns each `<text>` into its letters' outlines, which
    `src/svgfont.c` gets from your PC's fonts, or those packed in the drawing, through Windows' DirectWrite. Lines are
    centred or end where the drawing says; words in the middle of one can have a font, size, weight or colour of their
    own; letters go where `x`, `y`, `dx`, `dy` and `rotate` put them, along a path, spaced, or squeezed into a length.
    Underlines, raised and lowered text, right-to-left scripts, text from top to bottom, emoji in flat colours,
    outlines, gradients and text as a clip path work too. For a font your PC lacks there's a close relative if we know
    one (Arial for Helvetica, Verdana for DejaVu Sans), else the next one the drawing names, and at last Times New
    Roman. Letters that have to be made bold or slanted, of a font that has none such, are made as Edge makes them, and
    stay as far apart. `tests/svgtext_check.py` draws its texts twice, once with the letters' outlines taken from
    Windows another way and put in place by the test itself: all 83 the same. Of 2,000 more, with random places, sizes
    and spans, 1,998 have every letter where Microsoft Edge has it, and the other two where Edge rounded to a whole
    pixel.

    **Masks, patterns and markers** Direct2D passes over too, so `src/svgeffect.c` does them first. What has a mask is drawn by
    itself, at the size it comes to on the screen, and so is its mask; the one is taken times the other, pixel by pixel, and put
    back into the drawing as a picture. What's filled or outlined with a pattern is a picture too: the pattern's tile, drawn
    once and laid out over the shape. Markers (arrowheads, a chart's dots) become copies of what they show at each corner of
    their path, turned the way it goes. All three can be inside one another, and on groups, uses, inner drawings, pictures and
    text. Masks by light or by transparency, in either kind of units; patterns turned, stretched, linked to one another, with a
    viewBox of their own; markers at the start, the corners and the end, turned with the path, reversed at its start or at a
    fixed angle, in the line's width or the drawing's units, cut off at their box or not, in the path's own colours
    (`context-fill`, `context-stroke`). Two things Direct2D gets wrong are put right on the way: it leaves out the opacity of
    what's painted with a gradient, and the `transform` of an inner `<svg>`. `tests/svgeffect_check.py` draws 96 drawings with
    them twice, the second time in what Direct2D draws by itself (patterns as copies in a clip, markers as copies put in place
    by the test, masks as opacities): all the same. Of 1,000 random drawings with them compared with Microsoft Edge, 965 are
    within 300 of their 524,288 pixels; in the other 35 the most is markers on a part of a path that has no length, the rest the
    edges of clips, which Edge doesn't smooth. Markers on such parts (a moveto with nothing after it, a line back to where it
    is) point as SVG 2 says, which isn't always where Edge points them. Of several masks on one element only the first is used.
    A marker coloured `context-fill` or `context-stroke` where that's a gradient has the gradient in its own units. Drawings
    that ask for a great many masks, patterns or cut-off markers at a large size (thousands at once, say) get as many as can be
    drawn in about seven seconds and a few hundred megabytes, the rest left out, so the drawing still comes in time (and a
    thumbnail within its 1 GB).

    **Filters** (blurs, drop shadows, colour changes, lighting, clouds) aren't in Direct2D's SVG either, so `src/svgfilter.c`
    works them out, from the Filter Effects 1 specification: all 17 primitives, the three kinds of light, and CSS's functions
    (`blur()`, `drop-shadow()`, `grayscale()` and the rest), by themselves or in a list with `url()`s. What has a filter is
    drawn by itself at the size it comes to on the screen, and what comes of the filter is put back as a picture, before its
    clip, mask and opacity. Where the specification leaves something open, it's done as Microsoft Edge does it, found by
    trying: a filter with nothing in it hides what it's on, for one, and a link to no filter leaves it as it is.
    `tests/svgfilter_check.py` draws 77 drawings with filters twice, the second time in plain shapes and colours from the
    specification's formulas, and compares 7 blurs, clouds and convolutions with pictures it works out itself: all as they
    should be. Of 480 random drawings with filters compared with Edge, 476 have at most 1% of their pixels clearly different
    (by more than 32 of 255 levels). Of the other four, one is a mistake of Edge's that we don't follow (a tile as a filter's
    last step isn't cut to the filter's area, or the filter's left out altogether); two have clouds whose small rounding
    differences are made large by a light or a table of steps; and in one a displacement goes by colours that are almost
    clear, of which 8 bits leave little, and there ours is the rougher. Very dark colours blended in linearRGB can be some
    levels off Edge's. Filters that ask for too much get coarser pixels, and those that aren't done in about seven seconds
    are left out, so the drawing still comes in time.

    **Drawings and fonts packed in a drawing** (as `data:` addresses) are drawn and used. An SVG that's a picture in
    another (`src/svgembed.c`) goes through all of the above by itself, with its own ids, styles and fonts, at the size it
    comes to on the screen, and is put back as a picture; it may hold others, up to 16 deep. How it fits its place is as
    Microsoft Edge has it, found by trying: one with a `viewBox` goes by its own `preserveAspectRatio`, one without is
    stretched from its width and height. Fonts come from `@font-face` rules (`src/svgface.c`): TrueType, OpenType, WOFF and
    WOFF2, which DirectWrite unpacks, and `local()` ones. Which of a family some text gets goes by CSS Fonts 4: its width,
    slant and weight, then for each character the faces whose `unicode-range` has it, then the next family. Variable fonts
    follow the text's weight, width, slant and size; `size-adjust`, `ascent-override` and `descent-override` count too.
    `tests/svgpacked_check.py` draws 69 drawings with them twice, the second time with the picture's shapes in their place or
    the same font as it's installed: all the same. Of 700 random mixes of fonts, weights, slants, widths and ranges compared
    with Edge, 686 have the same letters in the same places; in the other 14 several fonts fit a text equally well, CSS
    leaves open which one it gets, and Edge now and then takes another than GVG. Two settings for variable fonts aren't read (`font-variation-settings`, `font-optical-sizing`). Of 5,800 drawings
    with damaged fonts or rules every one is drawn, with another font if need be.

    Still missing: a `<foreignObject>` isn't drawn, small capitals aren't small, and fonts made of SVG's own `<glyph>`s aren't
    used (browsers have dropped those too). A `#view` at the end of a packed drawing's address isn't followed. Nothing a
    drawing points to outside itself is fetched, fonts among them.

    A few lines of SVG (copies of copies of copies, say) can keep Direct2D busy for hours, and it can't be interrupted.
    So a second `gvg.exe` does the drawing (`src/svgproc.c`), and the window goes on working meanwhile: you can move on
    to the next file or close the player, and the drawing stops at once. After 15 seconds, or at 4 GB of memory, it's
    stopped too, and the player says the drawing would take too long. `tests/svg_check.py` tries this with the worst
    kinds we know of, and checks that nothing is left running.
  - **Cameras' raw files** go straight to Windows' Raw Image Extension (most are TIFF inside, whose first page is
    only a preview); without the extension, the picture says it needs it.

  `tests/morepics_check.py` writes more than 150 of these from their specifications and checks every pixel: all as they
  should be (HDR within one PQ step), and the two meant to be refused refused.

## Colour management

- **Colour management** (`src/icc.c`, from ICC.1:2022 and its version 2, H.273, IEC 61966-2-1, ST 2084 and
  BT.2100): ICC profiles of every kind a picture carries (matrix/TRC with curv and para curves of every type,
  grey, lut8, lut16 and lutAtoB with Lab or XYZ PCS, RGB, grey and CMYK, through their perceptual A2B0), from
  PNG's iCCP, JPEG's APP2, WebP's ICCP, HEIF's colr, TIFF's, BMP's and Photoshop's; H.273 primaries and transfer (PNG's
  cICP, HEIF's colr nclx, the HEVC or AV1 bitstream's; PQ and HLG tone-mapped: reference white 203 cd/m2,
  rolled off above 0.75 so the peak reaches white); sRGB; PNG's gAMA and cHRM (a gAMA of 45455, which the
  specification gives as sRGB's and real sRGB pictures carry, as sRGB's curve); BMP's calibrated spaces. To the
  display's profile (Windows' for the monitor the window is on, read again with each picture and when the window
  moves to another monitor or the display changes; sRGB where it has none or it isn't a matrix/TRC one);
  sRGB to an sRGB display costs nothing. **Wide colour and HDR shown as such**: where Windows manages the
  display's colour (advanced colour: HDR, or Auto Color Management), it takes scRGB, so while a picture shows
  the swap chain is one (half floats, linear, BT.709's primaries, values beyond 0..1), and pictures that say
  what their colours are go to it unclipped: a Display P3 or Adobe RGB photo's saturated colours as they are
  rather than fitted into sRGB, and PQ and HLG pictures at their own brightness, SDR white at Windows' SDR
  white level and the highlights rolled off onto the display's own peak (DXGI's MaxLuminance over the SDR
  white: the headroom; 1000 cd/m2 for a display that doesn't say), not onto SDR white. The picture and the
  controls are drawn as before into a half-float frame (sRGB-encoded, extended beyond 0..1, so scaling,
  filtering and blending are as on an SDR display), then taken to scRGB; video keeps its 8-bit swap chain.
  Checked (`tests/wide_check.py`) as for an advanced-colour display (`--display-wide`): the 59 colour test
  pictures that need converting, clipped, are the 8-bit ones within 1 (134,440 values outside sRGB kept), the
  9 that don't are unchanged (and, tried by hand, CMYK TIFFs with three print profiles, Windows' RSWOP among
  them, likewise); the 4 HDR pictures (PQ in BT.2020, P3-D65 and DCI-P3, HLG) at a headroom of 4
  within half floats' precision (0.11%) of the file's own reckoning from ST 2084, BT.2100 and the primaries;
  and the viewer's scRGB frames, read back, the 8-bit ones within 1 (semi-transparent colours outside sRGB
  excepted: they stay outside it when blended). This laptop's display is SDR, so the swap chain was seen
  working (Windows takes scRGB on any display) but not on an HDR screen. A 24-megapixel P3 picture: 233 ms
  instead of 145. Matrix pictures go through tables and a matrix (about 15 ms for 12
  megapixels), LUT profiles pixel by pixel, exactly (Windows' CMYK print profile: about 0.25 s for 12
  megapixels). Checked against `tests/icc_make.py`'s reference transform, written from the specifications:
  **every profile's 4,479 test colours identical** (PCS and sRGB), and **all 68 pictures** as they should
  look. Windows' own CMM is 1-2 levels from the reference typically, up to 42 on unusual profiles. On the
  103 pictures with embedded profiles Windows itself ships or installs (sRGB, GIMP's sRGB, a Display P3
  photo): within 3 of Windows' CMM in 89, every one within 1 on average; the rest are near black and out of
  sRGB's gamut, where Windows' CMM approximates (a P3 red of -0.0003 linear it shows as 23, ours clips to 0).

## Gain-mapped HDR photos

- **Gain-mapped HDR photos** (`src/gainmap.c`, from Google's Ultra HDR Image Format v1.1, whose metadata is
  Adobe's hdrgm XMP): the JPEGs Android phones and Adobe's tools write, an SDR picture with a second JPEG after it
  saying how much brighter each part is in the HDR rendition. Found through the primary's XMP directory
  (Container:Directory's Item:Length and Item:Padding), or the Multi-Picture Format entries without one; its
  metadata (GainMapMin and Max, Gamma, OffsetSDR and OffsetHDR, one value or one per channel, HDRCapacityMin and
  Max, BaseRenditionIsHDR) read as attributes, elements or arrays under any prefix. On an HDR display (wide
  colour) the map is applied as much as the display's headroom calls for, the spec's weight, per pixel in the
  picture's own linear light before it goes to scRGB, the map sampled bilinearly (centres aligned: our choice,
  the spec says "bilinear or better"); on an SDR display the SDR picture shows as it is, as at weight 0.
  Metadata the spec calls invalid means the map is left out. The format line says "JPEG (HDR)". Checked on 66
  files `tests/gainmap_enc.py` writes from the spec alone (its own encoder and its own reckoning of the spec's
  formulas, against ours as decoded): **all 284 file-and-headroom checks** (headrooms 1, 2, 4, 16 and each
  file's HDRCapacity edges) within 0.5%, 45 valid files (1 and 3-channel maps, full to odd-ratio sizes, sRGB and
  Display P3, every metadata form) and 21 the spec says to ignore. It found three of our bugs first (a map
  applied at weight 0 on the 8-bit fallback, a primary's Version 1.1 taken, and the gamma curve's steep start
  interpolated too coarsely). A 9-megapixel one: 356 ms on an HDR display, 191 on SDR. Not done: ISO 21496-1's
  binary metadata (JPEG APP2, AVIF's and HEIC's 'tmap' items: the standard isn't public, its preview refused us)
  and Apple's own HEIC gain maps (Apple documents the formula, not the MakerNote its headroom is in).

## Checked on real pictures

- **Real-world pictures**: every PNG, JPEG, GIF, BMP, ICO, CUR, TIFF and WebP that Windows and the installed
  programs carry here (14,897 files) decoded by ours and by Windows': identical or within the decoders'
  rounding in all but 16, all explained: 32-bit BMPs whose fourth byte is alpha (ours shows it, Windows
  ignores it) and a 1x1 PNG with a wrong zlib checksum (Windows shows black, ours the pixel it holds).
  Icons compared at the image ours shows (their largest).
- **Other people's test files** (`tests/realworld_check.py`, the collections in `build/realtest`, fetched with
  the user's leave):
  - Nokia's HEIF conformance files: every still's picture identical to its bitstream decoded as video (4:4:4
    and 10-bit too); every image sequence frame for frame, and playing as its description says (an edit list
    playing frames twice, a pause, repeats a whole and a fractional number of times, forever, a sample not for
    showing). Against Windows only its matrix rule differs (BT.709 for any 8-bit picture: our planes put
    through BT.709 come within 0.2-1.5 of it on average).
  - AOM's AVIF test files (Apple, Link-U, Microsoft, Netflix, Xiph: 288 files): all decode; every transform
    of Link-U's shows as its original does; every size Microsoft's notes give; Netflix's 56 against
    libavif's own decodings: the lossless and 4:4:4 ones identical, the 4:2:0 ones within a few levels (the
    upsampling filters'); Xiph's layered files at the layer their operating point gives.
  - libtiff's test pictures: identical to Windows wherever both decode what the file says (old-style LZW,
    tiles given in the strip tags, Group 3 and 4 faxes, 2-16-bit flowers chunky and planar), old-style JPEG
    (whole, or made whole from its tables) within 3; the rest are Windows departing from TIFF 6.0 (12-bit
    scaled by shifting, 32-bit integers read as floats, ReferenceBlackWhite ignored). ThunderScan (text.tif)
    isn't done: it has no published description.

---

[🏠 README](../README.md) · [📚 All docs](README.md)
