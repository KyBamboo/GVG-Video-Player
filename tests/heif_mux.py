# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HEIF still-image muxer (test tool): wraps HEVC and AV1 key frames as HEIC and AVIF files, for our HEIF reader.

Written from ISO/IEC 23008-12 (HEIF), ISO/IEC 14496-12 (ISOBMFF boxes), ISO/IEC 14496-15 (hvcC), AOM's AV1 Codec
ISOBMFF binding and AVIF specifications (av1C, the AVIF brands, AV1 image items) and MIAF; no other
implementation's source.

Usage:
  heif_mux.py suite OUTDIR [--mktestvid EXE]      several dozen files and OUTDIR\\cases.json describing them; the
                                                  HEVC clips they come from are made in OUTDIR\\src first
  heif_mux.py single IN OUT [options]             one file from IN: an MP4 with HEVC (hvcC sample entry) or an
                                                  IVF with AV1; OUT's .json (cases.json's layout) describes it
  heif_mux.py info IN                             IN's coded pictures: key frames, sizes, bit depth, colour
  heif_mux.py verify OUTDIR|FILE.json             reads every file of cases.json back (a separate parser) and
                                                  checks items, extents, properties and references against it
  heif_mux.py check OUTDIR|FILE.json [--work DIR] [--gvg EXE] [--only TEXT] [--json OUT]
                                                  decodes each file of a suite with Windows' own decoders (WIC:
                                                  the HEIF Image Extension with the HEVC and AV1 Video Extensions)
                                                  and compares their pictures with the same coded pictures
                                                  decoded as video by `gvg --compare SRC --yuv --software`: size,
                                                  which crop / rotation / mirroring Windows shows (the best of the
                                                  eight, with and without the clap), the matrix and range its RGB
                                                  fits best, alpha, thumbnail, orientation metadata; with a low
                                                  PSNR, where it put the crop or each tile. Status: ok, noalpha
                                                  (right but opaque), differs, refused. Windows' pictures are
                                                  left as PNGs in the work folder.

What Windows (WIC, Microsoft HEIF Decoder, checked 2026-11-28) does with these files: it applies clap, irot
and imir itself (orientation metadata stays 1) and reads imir as the second edition does; it never gives alpha
(Bgr32); it refuses items in several extents in mdat (in idat they work); its crop rectangle always has
left + width and top + height even, so other crops come out a pixel off, and grids whose output (or clap)
size is odd get later tiles a pixel off; it refuses an HEVC grid of an IDR tile then a CRA tile (the other
order works); 8-bit pictures use BT.709 (single images) or BT.601 (grids) whatever colr says, though its
full_range_flag counts, while 10-bit ones follow colr's matrix (BT.601 without one); BT.2020 primaries are
converted; an av1C without configOBUs makes it take the picture as full range.

Options for single (IN's key frames are numbered by their sample or IVF frame index):
  --frame N                 the key frame to wrap (default: the first)
  --grid RxC --frames A,B,... [--output WxH] [--field32]
                            a grid derived image of R rows and C columns of those key frames (row by row, as
                            hidden items in a dimg reference); output size by default the size they cover
  --thumb FILE[:N]          a thumbnail item (thmb) from another file's key frame N
  --alpha FILE[:N]          an alpha auxiliary item (auxl) from FILE's key frame N (its luma: the same size
                            as the primary image; monochrome for AVIF), hidden unless --alpha-visible; it gets
                            the primary's clap, irot and imir too
  --other-first FILE[:N]    an image item before the primary (the primary isn't the first item)
  --clap W,H,LEFT,TOP       crop to W x H with its top-left corner at LEFT,TOP
  --irot A                  rotate A * 90 degrees anticlockwise (after the crop)
  --imir MODE               mirror (after the rotation): 0 exchanges top and bottom, 1 left and right (HEIF's
                            second edition; the first edition's "axis" wording reads the other way round)
  --colr M,F | P,T,M,F      colr nclx: matrix M (primaries 1 and transfer 13 when only M,F), full range F (0/1)
  --no-pixi                 no pixi property
  --iloc V                  iloc version 0, 1 (default) or 2
  --offset-size N, --length-size N, --base-offset-size N
                            iloc field sizes (0, 4 or 8; defaults 4, 4, 0)
  --extents N               each coded item in N extents
  --scramble                extents out of order in mdat, with bytes between them
  --idat                    coded items in idat (construction method 1) instead of mdat
  --grid-in-mdat            the grid's ImageGrid data in mdat (default: idat, mdat with iloc version 0)
  --ids32                   32-bit item IDs (infe 3, iloc 2, pitm/iinf/iref/ipma 1)
  --ipma-flags N            ipma flags (1: 15-bit property indices)
  --mdat-first              mdat before meta; --mdat-large: mdat with a 64-bit size
  --meta-order reversed     meta's boxes after hdlr in reverse order
  --no-config-obus          AVIF: av1C without the sequence header OBU in configOBUs

Files written for each OUT (NAME is OUT without its extension): every coded picture as its own file, the item's
data exactly: NAME.tileN.hevc (the primary picture is tile0; length-prefixed NAL units, the length size from
the hvcC) with the hvcC record (no box header) in NAME.hvcc, or NAME.tileN.obu (OBUs with obu_size, the
temporal unit without its temporal delimiter) with the av1C record in NAME.av1c. Thumbnails, alpha and other
items: NAME.thumb.hevc / NAME.thumb.hvcc, NAME.alpha.*, NAME.other.*.

cases.json is a list, one object per file:
  file, format (heic/avif), kind (image/grid), description, brands {major, compatible},
  primary_item, items [{id, type, hidden, role (primary, tileN, thumbnail, alpha, other), and for coded
    pictures: codec, source (relative to the project), frame (sample/IVF frame index), output_frame (the
    picture's index when the source is decoded as video: HEVC by picture order count, so hevc10.mp4's CRA
    picture, sample 125, is output 128), size [w, h] (as ispe), bit_depth, chroma,
    coded_file, config_file, location (mdat/idat), extents}],
  grid {rows, columns, tile_size, output_size, tiles [item IDs, row by row], field_size} or null,
  image_size [w, h] (the primary item's ispe: picture or grid output size, before transforms),
  transforms [{clap: {width, height, left, top}}, {irot: A, degrees_anticlockwise}, {imir: MODE, flip}]
    in the order HEIF applies them (clap, then irot, then imir), each step's output size with it,
  output_size [w, h] (after them), orientation_exif (the EXIF orientation value irot and imir amount to),
  colr {primaries, transfer, matrix, full_range} or null, bitstream_colour (the VUI's / sequence header's),
  colour_used (colr, or without one BT.601 and the bitstream's range: an assumption, the sources leave the
  matrix unspecified), pixi [bits per channel] or null, alpha {item, aux_type, source, frame, ...} or null,
  thumbnail {item, size} or null, layout {iloc version, field sizes, extents, ...}, notes.
"""
import array, json, math, operator, os, struct, subprocess, sys, tempfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
from mp42mkv import boxes, find, track  # noqa: E402


# ---------------------------------------------------------------- bits
class Bits:
    def __init__(self, data, pos=0):
        self.d = data
        self.p = pos * 8

    def u(self, n):
        v = 0
        for _ in range(n):
            v = v << 1 | (self.d[self.p >> 3] >> (7 - (self.p & 7)) & 1)
            self.p += 1
        return v

    def ue(self):
        z = 0
        while not self.u(1):
            z += 1
        return (1 << z) - 1 + self.u(z)

    def se(self):
        k = self.ue()
        return (k + 1) // 2 if k & 1 else -(k // 2)

    def uvlc(self):
        z = 0
        while not self.u(1):
            z += 1
        return (1 << 32) - 1 if z >= 32 else self.u(z) + (1 << z) - 1


# ---------------------------------------------------------------- HEVC
def rbsp(nal):
    out = bytearray()
    zeros = 0
    for b in nal:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


def hevc_ptl(r, max_sub):
    r.u(8)
    r.u(32)
    r.u(48)
    r.u(8)
    prof, lev = [], []
    for _ in range(max_sub):
        prof.append(r.u(1))
        lev.append(r.u(1))
    if max_sub:
        for _ in range(max_sub, 8):
            r.u(2)
    for i in range(max_sub):
        if prof[i]:
            r.u(88)
        if lev[i]:
            r.u(8)


def hevc_sps(nal):
    """The SPS fields a still image needs (H.265 7.3.2.2), through the VUI's colour description."""
    r = Bits(rbsp(nal), 2)
    r.u(4)
    max_sub = r.u(3)
    r.u(1)
    hevc_ptl(r, max_sub)
    r.ue()
    s = {'chroma_format_idc': r.ue(), 'separate_colour_plane': 0}
    if s['chroma_format_idc'] == 3:
        s['separate_colour_plane'] = r.u(1)
    s['coded_width'], s['coded_height'] = r.ue(), r.ue()
    crop = [0, 0, 0, 0]
    if r.u(1):
        crop = [r.ue() for _ in range(4)]  # left, right, top, bottom in chroma units
    sw = 2 if s['chroma_format_idc'] in (1, 2) else 1
    sh = 2 if s['chroma_format_idc'] == 1 else 1
    s['conformance_window'] = {'left': crop[0] * sw, 'right': crop[1] * sw, 'top': crop[2] * sh, 'bottom': crop[3] * sh}
    s['width'] = s['coded_width'] - sw * (crop[0] + crop[1])
    s['height'] = s['coded_height'] - sh * (crop[2] + crop[3])
    s['bit_depth_luma'] = r.ue() + 8
    s['bit_depth_chroma'] = r.ue() + 8
    poc_bits = s['poc_bits'] = r.ue() + 4
    ordering = r.u(1)
    for _ in range(0 if ordering else max_sub, max_sub + 1):
        r.ue(), r.ue(), r.ue()
    for _ in range(6):
        r.ue()
    if r.u(1) and r.u(1):  # scaling_list_enabled_flag, sps_scaling_list_data_present_flag
        for size_id in range(4):
            for _ in range(0, 6, 3 if size_id == 3 else 1):
                if not r.u(1):
                    r.ue()
                else:
                    if size_id > 1:
                        r.se()
                    for _ in range(min(64, 1 << (4 + (size_id << 1)))):
                        r.se()
    r.u(1), r.u(1)  # amp, sao
    if r.u(1):  # pcm
        r.u(8)
        r.ue(), r.ue()
        r.u(1)
    num_rps = r.ue()
    ndp = []
    for i in range(num_rps):
        if i and r.u(1):  # inter_ref_pic_set_prediction_flag (delta_idx_minus1 is 0 in the SPS)
            r.u(1)
            r.ue()
            n = 0
            for _ in range(ndp[i - 1] + 1):
                n += 1 if r.u(1) else r.u(1)
            ndp.append(n)
        else:
            neg, pos = r.ue(), r.ue()
            for _ in range(neg + pos):
                r.ue()
                r.u(1)
            ndp.append(neg + pos)
    if r.u(1):  # long_term_ref_pics_present_flag
        for _ in range(r.ue()):
            r.u(poc_bits)
            r.u(1)
    r.u(1), r.u(1)  # temporal mvp, strong intra smoothing
    s['colour'] = None
    if r.u(1):  # vui_parameters_present_flag
        if r.u(1) and r.u(8) == 255:
            r.u(32)
        if r.u(1):
            r.u(1)
        if r.u(1):  # video_signal_type_present_flag
            r.u(3)
            full = r.u(1)
            if r.u(1):
                s['colour'] = {'primaries': r.u(8), 'transfer': r.u(8), 'matrix': r.u(8), 'full_range': full}
            else:
                s['colour'] = {'primaries': 2, 'transfer': 2, 'matrix': 2, 'full_range': full}
    return s


def hevc_pps(nal):
    r = Bits(rbsp(nal), 2)
    pid = r.ue()
    r.ue()
    return pid, {'dependent_slices': r.u(1), 'output_flag_present': r.u(1), 'extra_bits': r.u(3)}


def hevc_output_order(samples, length_size, sps, ppss):
    """Each picture's index in output order (H.265 8.3.1: PicOrderCntVal, coded video sequence by coded video
    sequence), which MP4 timestamps don't always give: hevc10.mp4 has no ctts, yet its CRA picture's leading
    pictures come out before it."""
    max_lsb = 1 << sps['poc_bits']
    keys = []
    prev_lsb = prev_msb = 0
    cvs = -1
    for data in samples:
        nal = next(n for n in nal_units(data, length_size) if (n[0] >> 1 & 63) < 32)
        t, tid = nal[0] >> 1 & 63, (nal[1] & 7) - 1
        r = Bits(rbsp(nal[:96]), 2)
        if not r.u(1):
            raise ValueError('a picture without its first slice segment first')
        if 16 <= t <= 23:
            r.u(1)
        pps = ppss[r.ue()]
        r.u(pps['extra_bits'])
        r.ue()
        if pps['output_flag_present']:
            r.u(1)
        if sps['separate_colour_plane']:
            r.u(2)
        lsb = 0 if t in (19, 20) else r.u(sps['poc_bits'])
        if 16 <= t <= 20 or cvs < 0:  # BLA, IDR or the first picture: a new coded video sequence
            cvs += 1
            msb = 0
        elif lsb < prev_lsb and prev_lsb - lsb >= max_lsb // 2:
            msb = prev_msb + max_lsb
        elif lsb > prev_lsb and lsb - prev_lsb > max_lsb // 2:
            msb = prev_msb - max_lsb
        else:
            msb = prev_msb
        if tid == 0 and not 6 <= t <= 9 and not (t <= 14 and t % 2 == 0):
            prev_lsb, prev_msb = lsb, msb
        keys.append((cvs, msb + lsb))
    order = sorted(range(len(keys)), key=keys.__getitem__)
    return {k: i for i, k in enumerate(order)}


def hvcc_arrays(cfg):
    """An HEVCDecoderConfigurationRecord's NAL unit arrays: [(type, [NAL units])], and the NAL length size."""
    length_size = (cfg[21] & 3) + 1
    p = 23
    arrays = []
    for _ in range(cfg[22]):
        typ = cfg[p] & 63
        n = struct.unpack('>H', cfg[p + 1:p + 3])[0]
        p += 3
        nals = []
        for _ in range(n):
            k = struct.unpack('>H', cfg[p:p + 2])[0]
            nals.append(cfg[p + 2:p + 2 + k])
            p += 2 + k
        arrays.append((typ, nals))
    return arrays, length_size


def nal_units(sample, length_size):
    p = 0
    while p + length_size <= len(sample):
        n = int.from_bytes(sample[p:p + length_size], 'big')
        yield sample[p + length_size:p + length_size + n]
        p += length_size + n


# ---------------------------------------------------------------- AV1
OBU_SEQUENCE_HEADER, OBU_TEMPORAL_DELIMITER, OBU_FRAME_HEADER, OBU_FRAME = 1, 2, 3, 6
KEY_FRAME, INTRA_ONLY_FRAME, SWITCH_FRAME = 0, 2, 3


def leb128(d, p):
    v = 0
    for i in range(8):
        b = d[p + i]
        v |= (b & 0x7f) << (7 * i)
        if not b & 0x80:
            return v, p + i + 1
    raise ValueError('bad leb128')


def obus(d):
    p = 0
    out = []
    while p < len(d):
        h = d[p]
        o = {'type': h >> 3 & 15, 'start': p, 'has_size': h >> 1 & 1, 'tid': 0, 'sid': 0}
        q = p + 1
        if h & 4:
            o['tid'], o['sid'] = d[q] >> 5, d[q] >> 3 & 3
            q += 1
        if o['has_size']:
            size, q = leb128(d, q)
        else:
            size = len(d) - q
        o['payload'], o['end'] = q, q + size
        out.append(o)
        p = q + size
    return out


def av1_sequence_header(b):
    """AV1 5.5: the sequence header's fields."""
    r = Bits(b)
    s = {'seq_profile': r.u(3), 'still_picture': r.u(1), 'reduced_still_picture_header': r.u(1)}
    s['decoder_model_info_present'] = 0
    s['equal_picture_interval'] = 0
    s['op_idc'], s['op_decoder_model'] = [0], [0]
    if s['reduced_still_picture_header']:
        s['seq_level_idx_0'], s['seq_tier_0'] = r.u(5), 0
    else:
        if r.u(1):  # timing_info_present_flag
            r.u(32), r.u(32)
            s['equal_picture_interval'] = r.u(1)
            if s['equal_picture_interval']:
                r.uvlc()
            s['decoder_model_info_present'] = r.u(1)
            if s['decoder_model_info_present']:
                s['buffer_delay_length'] = r.u(5) + 1
                r.u(32)
                s['buffer_removal_time_length'] = r.u(5) + 1
                s['frame_presentation_time_length'] = r.u(5) + 1
        initial_display_delay_present = r.u(1)
        s['op_idc'], s['op_decoder_model'] = [], []
        for i in range(r.u(5) + 1):
            s['op_idc'].append(r.u(12))
            level = r.u(5)
            tier = r.u(1) if level > 7 else 0
            if i == 0:
                s['seq_level_idx_0'], s['seq_tier_0'] = level, tier
            dm = 0
            if s['decoder_model_info_present']:
                dm = r.u(1)
                if dm:
                    r.u(s['buffer_delay_length'])
                    r.u(s['buffer_delay_length'])
                    r.u(1)
            s['op_decoder_model'].append(dm)
            if initial_display_delay_present and r.u(1):
                r.u(4)
    s['frame_width_bits'], s['frame_height_bits'] = r.u(4) + 1, r.u(4) + 1
    s['max_frame_width'] = r.u(s['frame_width_bits']) + 1
    s['max_frame_height'] = r.u(s['frame_height_bits']) + 1
    s['frame_id_numbers_present'] = 0 if s['reduced_still_picture_header'] else r.u(1)
    if s['frame_id_numbers_present']:
        delta, extra = r.u(4) + 2, r.u(3) + 1
        s['frame_id_length'] = delta + extra
    r.u(3)  # 128x128 superblocks, filter intra, intra edge filter
    s['force_screen_content_tools'], s['force_integer_mv'], s['order_hint_bits'] = 2, 2, 0
    if not s['reduced_still_picture_header']:
        r.u(4)  # interintra, masked compound, warped motion, dual filter
        order_hint = r.u(1)
        if order_hint:
            r.u(2)
        s['force_screen_content_tools'] = 2 if r.u(1) else r.u(1)
        if s['force_screen_content_tools'] > 0:
            s['force_integer_mv'] = 2 if r.u(1) else r.u(1)
        if order_hint:
            s['order_hint_bits'] = r.u(3) + 1
    s['enable_superres'] = r.u(1)
    r.u(2)  # cdef, restoration
    # color_config()
    high = r.u(1)
    s['high_bitdepth'], s['twelve_bit'] = high, 0
    if s['seq_profile'] == 2 and high:
        s['twelve_bit'] = r.u(1)
    s['bit_depth'] = 12 if s['twelve_bit'] else 10 if high else 8
    s['mono_chrome'] = 0 if s['seq_profile'] == 1 else r.u(1)
    cp = tc = mc = 2
    if r.u(1):
        cp, tc, mc = r.u(8), r.u(8), r.u(8)
    s['chroma_sample_position'] = 0
    if s['mono_chrome']:
        s['color_range'] = r.u(1)
        s['subsampling_x'] = s['subsampling_y'] = 1
    elif cp == 1 and tc == 13 and mc == 0:
        s['color_range'], s['subsampling_x'], s['subsampling_y'] = 1, 0, 0
    else:
        s['color_range'] = r.u(1)
        if s['seq_profile'] == 0:
            s['subsampling_x'] = s['subsampling_y'] = 1
        elif s['seq_profile'] == 1:
            s['subsampling_x'] = s['subsampling_y'] = 0
        elif s['bit_depth'] == 12:
            s['subsampling_x'] = r.u(1)
            s['subsampling_y'] = r.u(1) if s['subsampling_x'] else 0
        else:
            s['subsampling_x'], s['subsampling_y'] = 1, 0
        if s['subsampling_x'] and s['subsampling_y']:
            s['chroma_sample_position'] = r.u(2)
    if not s['mono_chrome']:
        r.u(1)  # separate_uv_delta_q
    s['film_grain_params_present'] = r.u(1)
    s['colour'] = {'primaries': cp, 'transfer': tc, 'matrix': mc, 'full_range': s['color_range']}
    return s


def av1_frame_header(b, s, tid, sid):
    """The start of uncompressed_header() (AV1 5.9.2): frame type, show flags and, for key frames, the size."""
    r = Bits(b)
    f = {'show_existing_frame': 0}
    if s['reduced_still_picture_header']:
        f['frame_type'], f['show_frame'] = KEY_FRAME, 1
    else:
        f['show_existing_frame'] = r.u(1)
        if f['show_existing_frame']:
            return f
        f['frame_type'], f['show_frame'] = r.u(2), r.u(1)
        if f['show_frame'] and s['decoder_model_info_present'] and not s['equal_picture_interval']:
            r.u(s['frame_presentation_time_length'])
        if not f['show_frame']:
            r.u(1)
    if f['frame_type'] != KEY_FRAME:
        return f
    if not f['show_frame']:
        r.u(1)  # error_resilient_mode
    r.u(1)  # disable_cdf_update
    sct = r.u(1) if s['force_screen_content_tools'] == 2 else s['force_screen_content_tools']
    if sct and s['force_integer_mv'] == 2:
        r.u(1)
    if s['frame_id_numbers_present']:
        r.u(s['frame_id_length'])
    override = 0 if s['reduced_still_picture_header'] else r.u(1)
    r.u(s['order_hint_bits'])
    if s['decoder_model_info_present'] and r.u(1):
        for idc, dm in zip(s['op_idc'], s['op_decoder_model']):
            if dm and (idc == 0 or (idc >> tid & 1 and idc >> (sid + 8) & 1)):
                r.u(s['buffer_removal_time_length'])
    if not f['show_frame']:
        r.u(8)  # refresh_frame_flags
    if override:
        w, h = r.u(s['frame_width_bits']) + 1, r.u(s['frame_height_bits']) + 1
    else:
        w, h = s['max_frame_width'], s['max_frame_height']
    f['upscaled_width'], f['frame_width'], f['frame_height'] = w, w, h
    if s['enable_superres'] and r.u(1):
        denom = r.u(3) + 9
        f['frame_width'] = (w * 8 + denom // 2) // denom
    f['render_size'] = [r.u(16) + 1, r.u(16) + 1] if r.u(1) else [w, h]
    return f


def av1c_record(s, seq_obu):
    rec = bytes([0x81, s['seq_profile'] << 5 | s['seq_level_idx_0'],
                 s['seq_tier_0'] << 7 | s['high_bitdepth'] << 6 | s['twelve_bit'] << 5 | s['mono_chrome'] << 4 |
                 s['subsampling_x'] << 3 | s['subsampling_y'] << 2 | s['chroma_sample_position'], 0])
    return rec + (seq_obu or b'')


def ivf_frames(d):
    if d[:4] != b'DKIF':
        raise ValueError('not an IVF file')
    p = struct.unpack('<H', d[6:8])[0]
    out = []
    while p + 12 <= len(d):
        n = struct.unpack('<I', d[p:p + 4])[0]
        out.append(d[p + 12:p + 12 + n])
        p += 12 + n
    return out


# ---------------------------------------------------------------- sources
class Picture:
    """A key frame to wrap as an image item."""


def relpath(path):
    path = os.path.abspath(path)
    try:
        rel = os.path.relpath(path, ROOT)
    except ValueError:
        return path.replace('\\', '/')
    return (path if rel.startswith('..') else rel).replace('\\', '/')


_sources = {}


def load_source(path):
    """Every key frame of an MP4 (HEVC) or IVF (AV1) file, by sample / frame index."""
    path = os.path.abspath(path)
    if path in _sources:
        return _sources[path]
    d = open(path, 'rb').read()
    pics = {}
    if d[:4] == b'DKIF':
        frames = ivf_frames(d)
        for i, tu in enumerate(frames):
            ob = obus(tu)
            seq = [o for o in ob if o['type'] == OBU_SEQUENCE_HEADER]
            fr = [o for o in ob if o['type'] in (OBU_FRAME, OBU_FRAME_HEADER)]
            if not seq or not fr:
                continue
            s = av1_sequence_header(tu[seq[0]['payload']:seq[0]['end']])
            f = av1_frame_header(tu[fr[0]['payload']:fr[0]['end']], s, fr[0]['tid'], fr[0]['sid'])
            if f['show_existing_frame'] or f['frame_type'] != KEY_FRAME or not f['show_frame']:
                continue
            p = Picture()
            p.codec, p.source, p.frame, p.output_frame = 'av01', path, i, i
            p.seq, p.fh = s, f
            p.seq_obu = tu[seq[0]['start']:seq[0]['end']]
            p.config = av1c_record(s, p.seq_obu)
            p.config_no_obus = av1c_record(s, None)
            p.data = b''.join(tu[o['start']:o['end']] for o in ob if o['type'] != OBU_TEMPORAL_DELIMITER)
            p.width, p.height = f['upscaled_width'], f['frame_height']
            p.bit_depth = s['bit_depth']
            p.channels = 1 if s['mono_chrome'] else 3
            p.chroma = '4:0:0' if s['mono_chrome'] else {(1, 1): '4:2:0', (1, 0): '4:2:2', (0, 0): '4:4:4'}[
                (s['subsampling_x'], s['subsampling_y'])]
            p.colour = s['colour']
            p.frames = len(frames)
            p.info = 'profile %d level %d, %s%s' % (s['seq_profile'], s['seq_level_idx_0'],
                                                   'reduced still picture header, ' if s['reduced_still_picture_header'] else '',
                                                   'film grain' if s['film_grain_params_present'] else 'no film grain')
            pics[i] = p
    else:
        moov = find(d, 0, len(d), [b'moov'])
        video = None
        for typ, s0, e0 in boxes(d, moov[0], moov[1]):
            if typ == b'trak':
                t = track(d, s0, e0)
                if t['handler'] == b'vide':
                    video = t
                    break
        if not video or video['codec'] not in (b'hvc1', b'hev1'):
            raise ValueError('%s: no HEVC video track' % path)
        cfg = video['config']
        arrays, length_size = hvcc_arrays(cfg)
        sps = hevc_sps(next(n for t, ns in arrays if t == 33 for n in ns))
        ppss = dict(hevc_pps(n) for t, ns in arrays if t == 34 for n in ns)
        try:
            rank = hevc_output_order([d[x['off']:x['off'] + x['size']] for x in video['samples']], length_size,
                                     sps, ppss)
        except (ValueError, KeyError, IndexError, StopIteration):
            order = sorted(range(len(video['samples'])), key=lambda k: video['samples'][k]['cts'])
            rank = {k: i for i, k in enumerate(order)}
        for i, smp in enumerate(video['samples']):
            data = d[smp['off']:smp['off'] + smp['size']]
            types = [n[0] >> 1 & 63 for n in nal_units(data, length_size)]
            vcl = [t for t in types if t < 32]
            if not smp['key'] or not vcl or not all(16 <= t <= 23 for t in vcl):
                continue
            p = Picture()
            p.codec, p.source, p.frame, p.output_frame = 'hvc1', path, i, rank[i]
            p.config, p.data, p.sps, p.nal_types = cfg, data, sps, types
            p.width, p.height = sps['width'], sps['height']
            p.bit_depth = sps['bit_depth_luma']
            p.channels = 1 if sps['chroma_format_idc'] == 0 else 3
            p.chroma = {0: '4:0:0', 1: '4:2:0', 2: '4:2:2', 3: '4:4:4'}[sps['chroma_format_idc']]
            p.colour = sps['colour']
            p.frames = len(video['samples'])
            cw = sps['conformance_window']
            p.info = 'coded %dx%d%s, NAL types %s' % (
                sps['coded_width'], sps['coded_height'],
                ', conformance window %d,%d,%d,%d' % (cw['left'], cw['right'], cw['top'], cw['bottom'])
                if any(cw.values()) else '', types)
            pics[i] = p
    _sources[path] = pics
    return pics


def picture(path, frame=None):
    pics = load_source(path)
    if not pics:
        raise ValueError('%s: no key frames' % path)
    if frame is None:
        return pics[min(pics)]
    if frame not in pics:
        raise ValueError('%s: frame %d is not a key frame (key frames: %s)' % (path, frame, sorted(pics)[:20]))
    return pics[frame]


def cmd_info(path):
    pics = load_source(path)
    for i in sorted(pics):
        p = pics[i]
        print('frame %d (output %d): %s %dx%d %d-bit %s, %d bytes, colour %s; %s' % (
            i, p.output_frame, p.codec, p.width, p.height, p.bit_depth, p.chroma, len(p.data), p.colour, p.info))
    if pics:
        print('%d key frames of %d' % (len(pics), next(iter(pics.values())).frames))
    else:
        print('no key frames')


# ---------------------------------------------------------------- boxes
def box(t, *parts):
    payload = b''.join(parts)
    return struct.pack('>I4s', 8 + len(payload), t) + payload


def fullbox(t, version, flags, *parts):
    return box(t, struct.pack('>I', version << 24 | flags), *parts)


def uint(v, size):
    if not size:
        if v:
            raise ValueError('%d in a field of size 0' % v)
        return b''
    return v.to_bytes(size, 'big')


def p_ispe(w, h):
    return fullbox(b'ispe', 0, 0, struct.pack('>II', w, h))


def p_pixi(bits):
    return fullbox(b'pixi', 0, 0, bytes([len(bits)] + bits))


def p_colr(c):
    return box(b'colr', b'nclx', struct.pack('>HHHB', c['primaries'], c['transfer'], c['matrix'], c['full_range'] << 7))


def p_clap(c, w, h):
    """CleanApertureBox: the crop's centre is (w - 1) / 2 + horizOff, so a crop of c['width'] from c['left']
    has horizOff = left + (cw - w) / 2, written in halves."""
    return box(b'clap', struct.pack('>IIIIiIiI', c['width'], 1, c['height'], 1,
                                    2 * c['left'] + c['width'] - w, 2, 2 * c['top'] + c['height'] - h, 2))


AUX_ALPHA = {'hvc1': 'urn:mpeg:hevc:2015:auxid:1', 'av01': 'urn:mpeg:mpegB:cicp:systems:auxiliary:alpha'}


class Item:
    def __init__(self, iid, typ, hidden=False):
        self.id, self.type, self.hidden = iid, typ, hidden
        self.data, self.where, self.extents = b'', 'mdat', 1
        self.props = []  # (property box, essential), in ipma order


def split(data, n):
    """n extents, cut at uneven points (not on NAL unit or OBU boundaries)."""
    if n <= 1 or len(data) < 8 * n:
        return [data]
    pts = [0] + [len(data) * k // n + (k * 7) % 5 + 1 for k in range(1, n)] + [len(data)]
    return [data[a:b] for a, b in zip(pts, pts[1:])]


DEFAULT_LAYOUT = {'iloc': 1, 'offset_size': 4, 'length_size': 4, 'base_offset_size': 0, 'extents': 1,
                  'scramble': False, 'idat': False, 'grid_in_idat': True, 'ids32': False, 'ipma_flags': 0,
                  'mdat_first': False, 'mdat_large': False, 'meta_order': 'normal', 'first_id': 1,
                  'tiles_first': False}


def write_heif(path, brands, items, primary, refs, L):
    """ftyp, meta (hdlr, pitm, iloc, iinf, iref, iprp, idat) and mdat. refs: [(type, from, [to])]."""
    ids32 = L['ids32']
    idat = bytearray()
    chunks = []
    ext = {}
    for it in items:
        pieces = split(it.data, it.extents)
        ext[it.id] = [None] * len(pieces)
        for k, pc in enumerate(pieces):
            if it.where == 'idat':
                ext[it.id][k] = (len(idat), len(pc))
                idat += pc
            else:
                chunks.append((items.index(it), k, pc))
    if L['scramble']:  # later extents first, items in reverse, a few bytes between them
        chunks.sort(key=lambda c: (-c[1], -c[0]))
    mdat = bytearray()
    for i, k, pc in chunks:
        if L['scramble'] and mdat:
            mdat += b'\xee' * 5
        ext[items[i].id][k] = (len(mdat), len(pc))
        mdat += pc

    def meta(mdat_start):
        v, osz, lsz, bsz = L['iloc'], L['offset_size'], L['length_size'], L['base_offset_size']
        withdata = [it for it in items if it.data]
        b = bytearray(bytes([osz << 4 | lsz, bsz << 4]))
        b += struct.pack('>I' if v == 2 else '>H', len(withdata))
        for it in withdata:
            b += it.id.to_bytes(4 if v == 2 else 2, 'big')
            method = 1 if it.where == 'idat' else 0
            if v >= 1:
                b += struct.pack('>H', method)
            elif method:
                raise ValueError('idat needs iloc version 1 or 2')
            b += b'\0\0'  # data_reference_index: this file
            area = 0 if method else mdat_start
            es = ext[it.id]
            if osz == 0:  # no extent_offset: the extent starts at base_offset
                if len(es) != 1 or not bsz:
                    raise ValueError('offset_size 0 needs one extent and a base_offset')
                b += uint(area + es[0][0], bsz) + struct.pack('>H', 1) + uint(es[0][1], lsz)
                continue
            base = area if bsz else 0
            b += uint(base, bsz) + struct.pack('>H', len(es))
            for off, n in es:
                b += uint(area + off - base, osz) + uint(n, lsz)
        iloc = fullbox(b'iloc', v, 0, b)
        idb = 4 if ids32 else 2
        iinf = fullbox(b'iinf', 1 if ids32 else 0, 0, uint(len(items), idb),
                       *[fullbox(b'infe', 3 if ids32 else 2, 1 if it.hidden else 0, uint(it.id, idb), b'\0\0',
                                 it.type, b'\0') for it in items])
        pitm = fullbox(b'pitm', 1 if ids32 else 0, 0, uint(primary, idb))
        iref = b''
        if refs:
            iref = fullbox(b'iref', 1 if ids32 else 0, 0,
                           *[box(t, uint(f, idb), struct.pack('>H', len(to)), *[uint(x, idb) for x in to])
                             for t, f, to in refs])
        ipco = []
        body = bytearray()
        withprops = sorted((it for it in items if it.props), key=lambda it: it.id)
        body += struct.pack('>I', len(withprops))
        for it in withprops:
            body += uint(it.id, idb) + bytes([len(it.props)])
            for p, essential in it.props:
                if p not in ipco:
                    ipco.append(p)
                i = ipco.index(p) + 1
                if L['ipma_flags'] & 1:
                    body += struct.pack('>H', essential << 15 | i)
                elif i < 128:
                    body += bytes([essential << 7 | i])
                else:
                    raise ValueError('more than 127 properties need ipma flags 1')
        iprp = box(b'iprp', box(b'ipco', *ipco), fullbox(b'ipma', 1 if ids32 else 0, L['ipma_flags'], body))
        parts = [pitm, iloc, iinf, iref, iprp, box(b'idat', idat) if idat else b'']
        if L['meta_order'] == 'reversed':
            parts.reverse()
        hdlr = fullbox(b'hdlr', 0, 0, b'\0' * 4, b'pict', b'\0' * 12, b'heif_mux\0')
        return fullbox(b'meta', 0, 0, hdlr, *parts)

    ftyp = box(b'ftyp', brands[0], b'\0\0\0\0', *brands[1])
    mdat_head = 16 if L['mdat_large'] else 8
    mdat_box = b''
    if mdat:
        mdat_box = (struct.pack('>I4sQ', 1, b'mdat', 16 + len(mdat)) if L['mdat_large'] else
                    struct.pack('>I4s', 8 + len(mdat), b'mdat')) + mdat
    if L['mdat_first']:
        out = ftyp + mdat_box + meta(len(ftyp) + mdat_head)
    else:
        m0 = meta(0)
        m = meta(len(ftyp) + len(m0) + mdat_head)
        assert len(m) == len(m0)
        out = ftyp + m + mdat_box
    open(path, 'wb').write(out)
    return len(out)


# ---------------------------------------------------------------- geometry
D8 = ['identity', 'rot90ccw', 'rot180', 'rot90cw', 'flip_lr', 'flip_tb', 'transpose', 'antitranspose']
EXIF = {'identity': 1, 'flip_lr': 2, 'rot180': 3, 'flip_tb': 4, 'transpose': 5, 'rot90cw': 6,
        'antitranspose': 7, 'rot90ccw': 8}
IROT = {0: 'identity', 1: 'rot90ccw', 2: 'rot180', 3: 'rot90cw'}
# imir: HEIF's second edition (ISO/IEC 23008-12:2022, 6.5.12) calls the bit "mode": 0 exchanges the top and
# bottom (Exif orientation 4), 1 the left and right (Exif orientation 2). The first edition called it "axis",
# "a vertical (axis = 0) or horizontal (axis = 1) axis for the mirroring", which reads the other way round;
# Windows' decoder follows the second edition.
IMIR = {0: 'flip_tb', 1: 'flip_lr'}


def d8(name, p, w, h):
    """One of the eight rotations and mirrorings of a plane of bytes (row by row): (plane, width, height)."""
    p = bytes(p)
    if name == 'identity':
        return p, w, h
    if name == 'flip_lr':
        return b''.join(p[y * w:(y + 1) * w][::-1] for y in range(h)), w, h
    if name == 'flip_tb':
        return b''.join(p[y * w:(y + 1) * w] for y in reversed(range(h))), w, h
    if name == 'rot180':
        return p[::-1], w, h
    if name == 'transpose':
        return b''.join(p[x::w] for x in range(w)), h, w
    if name == 'rot90ccw':
        return b''.join(p[x::w] for x in reversed(range(w))), h, w
    if name == 'rot90cw':
        return b''.join(p[x::w][::-1] for x in range(w)), h, w
    if name == 'antitranspose':
        return b''.join(p[x::w][::-1] for x in reversed(range(w))), h, w
    raise ValueError(name)


def d8_compose(steps):
    """The one element of the eight that applying steps in order amounts to."""
    t = bytes(range(6))
    p, w, h = t, 3, 2
    for s in steps:
        p, w, h = d8(s, p, w, h)
    return next(n for n in D8 if d8(n, t, 3, 2) == (p, w, h))


# ---------------------------------------------------------------- cases
def colr_dict(c):
    if c is None:
        return None
    if len(c) == 2:
        return {'primaries': 1, 'transfer': 13, 'matrix': c[0], 'full_range': c[1]}
    return {'primaries': c[0], 'transfer': c[1], 'matrix': c[2], 'full_range': c[3]}


def make_case(spec, outdir):
    """Writes one file (and its coded pictures) from a spec; returns its cases.json entry."""
    name, fmt = spec['name'], spec['format']
    L = dict(DEFAULT_LAYOUT, **spec.get('layout', {}))
    if L['iloc'] == 0:
        L['grid_in_idat'] = False
    ext = '.heic' if fmt == 'heic' else '.avif'
    path = os.path.join(outdir, name + ext)
    stem = os.path.join(outdir, name)
    codec = 'hvc1' if fmt == 'heic' else 'av01'
    next_id = [L['first_id']]
    items, refs, desc = [], [], []
    config_written = {}
    transforms = []
    colr = colr_dict(spec.get('colr'))
    with_pixi = spec.get('pixi', True)

    def new_item(typ, hidden=False):
        it = Item(next_id[0], typ, hidden)
        next_id[0] += 1
        items.append(it)
        return it

    def transform_props(w, h):
        props = []
        if spec.get('clap'):
            props.append((p_clap(spec['clap'], w, h), 1))
        if spec.get('irot') is not None:
            props.append((box(b'irot', bytes([spec['irot']])), 1))
        if spec.get('imir') is not None:
            props.append((box(b'imir', bytes([spec['imir']])), 1))
        return props

    def coded(src, role, hidden, extra_props=(), with_colr=False, with_transforms=False):
        pic = picture(*src)
        if pic.codec != codec:
            raise ValueError('%s: %s picture in a %s file' % (name, pic.codec, fmt))
        it = new_item(pic.codec.encode(), hidden)
        it.data = pic.data
        it.where = 'idat' if L['idat'] else 'mdat'
        it.extents = L['extents']
        cfg = pic.config
        if pic.codec == 'av01' and not spec.get('config_obus', True):
            cfg = pic.config_no_obus
        it.props = [(box(b'hvcC' if pic.codec == 'hvc1' else b'av1C', cfg), 1), (p_ispe(pic.width, pic.height), 0)]
        if with_pixi:
            it.props.append((p_pixi([pic.bit_depth] * pic.channels), 0))
        if with_colr and colr:
            it.props.append((p_colr(colr), 0))
        it.props += list(extra_props)
        if with_transforms:
            it.props += transform_props(pic.width, pic.height)
        cname = '' if role.startswith('tile') else '.' + role
        coded_file = '%s.%s.%s' % (name, role, 'hevc' if pic.codec == 'hvc1' else 'obu')
        open(os.path.join(outdir, coded_file), 'wb').write(pic.data)
        config_file = '%s%s.%s' % (name, cname, 'hvcc' if pic.codec == 'hvc1' else 'av1c')
        if config_file in config_written and config_written[config_file] != cfg:
            raise ValueError('%s: tiles with different configurations' % name)
        config_written[config_file] = cfg
        open(os.path.join(outdir, config_file), 'wb').write(cfg)
        d = {'id': it.id, 'type': pic.codec, 'hidden': hidden, 'role': 'thumbnail' if role == 'thumb' else role,
             'codec': pic.codec,
             'source': relpath(pic.source), 'frame': pic.frame, 'output_frame': pic.output_frame,
             'size': [pic.width, pic.height], 'bit_depth': pic.bit_depth, 'chroma': pic.chroma,
             'bitstream_colour': pic.colour, 'coded_file': coded_file, 'config_file': config_file,
             'location': it.where, 'extents': len(split(it.data, it.extents))}
        desc.append(d)
        return it, pic, d

    other = None
    if spec.get('other_first'):
        other, _, d = coded(spec['other_first'], 'other', False, with_colr=True)
    grid = spec.get('grid')
    tiles = []
    if grid:
        if not L['tiles_first']:
            g = new_item(b'grid')
        for k, src in enumerate(grid['tiles']):
            t, pic, _ = coded(src, 'tile%d' % k, True, with_colr=True)
            tiles.append((t, pic))
        if L['tiles_first']:  # the tiles get the lower item IDs
            g = new_item(b'grid')
        gdesc = {'id': g.id, 'type': 'grid', 'hidden': False, 'role': 'primary'}
        desc.append(gdesc)
        tw, th = tiles[0][1].width, tiles[0][1].height
        if any((p.width, p.height) != (tw, th) for _, p in tiles):
            raise ValueError('%s: tiles of different sizes' % name)
        rows, cols = grid['rows'], grid['columns']
        assert rows * cols == len(tiles)
        ow, oh = grid.get('output') or (cols * tw, rows * th)
        if not ((cols - 1) * tw < ow <= cols * tw and (rows - 1) * th < oh <= rows * th):
            raise ValueError('%s: output size %dx%d does not fit the grid' % (name, ow, oh))
        field32 = grid.get('field32', False)
        g.data = struct.pack('>BBBB', 0, 1 if field32 else 0, rows - 1, cols - 1) + struct.pack(
            '>II' if field32 else '>HH', ow, oh)
        g.where = 'idat' if L['grid_in_idat'] else 'mdat'
        g.props = [(p_ispe(ow, oh), 0)]
        if with_pixi:
            g.props.append((p_pixi([tiles[0][1].bit_depth] * tiles[0][1].channels), 0))
        if colr:
            g.props.append((p_colr(colr), 0))
        g.props += transform_props(ow, oh)
        refs.append((b'dimg', g.id, [t.id for t, _ in tiles]))
        gdesc['grid_data_location'] = g.where
        prim, iw, ih = g, ow, oh
        main_pic = tiles[0][1]
        grid_desc = {'rows': rows, 'columns': cols, 'tile_size': [tw, th], 'output_size': [ow, oh],
                     'tiles': [t.id for t, _ in tiles], 'field_size': 32 if field32 else 16}
    else:
        prim, main_pic, d = coded(spec['image'], 'tile0', False, with_colr=True, with_transforms=True)
        d['role'] = 'primary'
        iw, ih = main_pic.width, main_pic.height
        grid_desc = None
    thumb = alpha = None
    if spec.get('thumb'):
        t, tp, _ = coded(spec['thumb'], 'thumb', False)
        refs.append((b'thmb', t.id, [prim.id]))
        thumb = {'item': t.id, 'size': [tp.width, tp.height]}
    if spec.get('alpha'):
        ap = picture(*spec['alpha'])
        if (ap.width, ap.height) != (iw, ih):
            raise ValueError('%s: alpha %dx%d for a %dx%d image' % (name, ap.width, ap.height, iw, ih))
        urn = AUX_ALPHA[codec]
        a, ap, ad = coded(spec['alpha'], 'alpha', not spec.get('alpha_visible'),
                          extra_props=[(fullbox(b'auxC', 0, 0, urn.encode() + b'\0'), 0)], with_transforms=True)
        refs.append((b'auxl', a.id, [prim.id]))
        alpha = {'item': a.id, 'aux_type': urn, 'source': ad['source'], 'frame': ad['frame'],
                 'output_frame': ad['output_frame'], 'monochrome': ap.chroma == '4:0:0', 'bit_depth': ap.bit_depth,
                 'bitstream_full_range': (ap.colour or {}).get('full_range', 0),
                 'transforms': 'the same transformative properties as the primary item'}
    # transforms, in the order HEIF applies them, with the size after each
    w, h = iw, ih
    if spec.get('clap'):
        c = spec['clap']
        if not (0 <= c['left'] and c['left'] + c['width'] <= w and 0 <= c['top'] and c['top'] + c['height'] <= h):
            raise ValueError('%s: clap outside the image' % name)
        w, h = c['width'], c['height']
        transforms.append({'clap': dict(c), 'size': [w, h]})
    if spec.get('irot') is not None:
        if spec['irot'] & 1:
            w, h = h, w
        transforms.append({'irot': spec['irot'], 'degrees_anticlockwise': 90 * spec['irot'], 'size': [w, h]})
    if spec.get('imir') is not None:
        transforms.append({'imir': spec['imir'], 'flip': 'top-bottom' if spec['imir'] == 0 else 'left-right',
                           'size': [w, h]})
    steps = [IROT[spec['irot']]] if spec.get('irot') is not None else []
    steps += [IMIR[spec['imir']]] if spec.get('imir') is not None else []
    orient = d8_compose(steps)
    if fmt == 'heic':
        brands = (b'heic', [b'mif1', b'heic'])
    else:
        brands = (b'avif', [b'avif', b'mif1', b'miaf'])
    size = write_heif(path, brands, items, prim.id, refs, L)
    order = {it.id: k for k, it in enumerate(items)}
    desc.sort(key=lambda d: order[d['id']])
    bc = main_pic.colour or {'primaries': 2, 'transfer': 2, 'matrix': 2, 'full_range': 0}
    return {
        'file': name + ext, 'format': fmt, 'kind': 'grid' if grid else 'image', 'description': spec.get('desc', ''),
        'bytes': size, 'brands': {'major': brands[0].decode(), 'compatible': [b.decode() for b in brands[1]]},
        'primary_item': prim.id, 'items': desc, 'grid': grid_desc, 'image_size': [iw, ih],
        'transforms': transforms, 'output_size': [w, h], 'orientation': orient, 'orientation_exif': EXIF[orient],
        'colr': colr, 'bitstream_colour': main_pic.colour,
        'colour_used': colr or {'matrix': 6, 'full_range': bc['full_range'],
                                'note': 'no colr and an unspecified matrix in the bitstream: BT.601 assumed'},
        'pixi': [main_pic.bit_depth] * main_pic.channels if with_pixi else None,
        'alpha': alpha, 'thumbnail': thumb,
        'other_item': {'item': other.id, 'note': 'an image item before the primary one'} if other else None,
        'layout': {k: L[k] for k in DEFAULT_LAYOUT}, 'notes': spec.get('notes', []),
    }


def parse_src(s):
    if ':' in s[2:]:
        k = s.rindex(':')
        return (s[:k], int(s[k + 1:]))
    return (s, None)


def cmd_single(args):
    src, out = args[0], args[1]
    a = args[2:]

    def opt(n, default=None):
        return a[a.index(n) + 1] if n in a else default
    name = os.path.splitext(os.path.basename(out))[0]
    fmt = 'avif' if open(src, 'rb').read(4) == b'DKIF' else 'heic'
    spec = {'name': name, 'format': fmt}
    frame = int(opt('--frame')) if opt('--frame') else None
    if opt('--grid'):
        r, c = (int(x) for x in opt('--grid').lower().split('x'))
        frames = [int(x) for x in opt('--frames').split(',')]
        spec['grid'] = {'rows': r, 'columns': c, 'tiles': [(src, f) for f in frames], 'field32': '--field32' in a}
        if opt('--output'):
            spec['grid']['output'] = tuple(int(x) for x in opt('--output').lower().split('x'))
    else:
        spec['image'] = (src, frame)
    for k, n in (('thumb', '--thumb'), ('alpha', '--alpha'), ('other_first', '--other-first')):
        if opt(n):
            spec[k] = parse_src(opt(n))
    if opt('--clap'):
        w, h, l, t = (int(x) for x in opt('--clap').split(','))
        spec['clap'] = {'width': w, 'height': h, 'left': l, 'top': t}
    if opt('--irot'):
        spec['irot'] = int(opt('--irot'))
    if opt('--imir'):
        spec['imir'] = int(opt('--imir'))
    if opt('--colr') and opt('--colr') != 'none':
        spec['colr'] = tuple(int(x) for x in opt('--colr').split(','))
    spec['pixi'] = '--no-pixi' not in a
    spec['config_obus'] = '--no-config-obus' not in a
    spec['alpha_visible'] = '--alpha-visible' in a
    L = {}
    for k, n in (('iloc', '--iloc'), ('offset_size', '--offset-size'), ('length_size', '--length-size'),
                 ('base_offset_size', '--base-offset-size'), ('extents', '--extents'), ('ipma_flags', '--ipma-flags')):
        if opt(n):
            L[k] = int(opt(n))
    for k, n in (('scramble', '--scramble'), ('idat', '--idat'), ('ids32', '--ids32'), ('mdat_first', '--mdat-first'),
                 ('mdat_large', '--mdat-large')):
        if n in a:
            L[k] = True
    if '--grid-in-mdat' in a:
        L['grid_in_idat'] = False
    if opt('--meta-order'):
        L['meta_order'] = opt('--meta-order')
    if L.get('ids32'):
        L['first_id'] = 70000
        L['iloc'] = 2
    spec['layout'] = L
    outdir = os.path.dirname(os.path.abspath(out))
    case = make_case(spec, outdir)
    want = os.path.abspath(out)
    if os.path.abspath(os.path.join(outdir, case['file'])) != want:
        os.replace(os.path.join(outdir, case['file']), want)
        case['file'] = os.path.basename(want)
    json.dump([case], open(os.path.splitext(want)[0] + '.json', 'w'), indent=1)
    print('%s: %d bytes, %s %dx%d -> %dx%d' % (case['file'], case['bytes'], case['kind'], case['image_size'][0],
                                              case['image_size'][1], case['output_size'][0], case['output_size'][1]))
    return 0


# ---------------------------------------------------------------- the suite
HEVC_CLIPS = [('hevc640x360.mp4', '640x360'), ('hevc256x256.mp4', '256x256'), ('hevc512x256.mp4', '512x256'),
              ('hevc320x180.mp4', '320x180'), ('hevc160x90.mp4', '160x90')]


def suite_specs(src):
    B = os.path.join(ROOT, 'build')
    hv = {k: os.path.join(src, f) for k, (f, _) in zip(('640', '256', '512', '320', '160'), HEVC_CLIPS)}
    hv10 = os.path.join(B, 'testmedia', 'hevc10.mp4')
    aom = os.path.join(B, 'aomvec')
    allintra = os.path.join(aom, 'av1-1-b8-02-allintra.ivf')
    sets = {
        'heic': {
            'main': (hv['640'], 0), 'other': (hv['640'], 15), 'thumb': (hv['160'], 0),
            'tiles': [(hv['256'], f) for f in (0, 5, 10, 15, 20, 25)], 'wide': [(hv['512'], f) for f in (0, 10, 20)],
            'alpha_main': (hv['256'], 3), 'alpha': (hv['256'], 20),
            'ten': (hv10, 0), 'ten_tiles': [(hv10, 125), (hv10, 0)], 'ten_alpha': (hv10, 125),
            'odd': (hv['320'], 0),
            'clap_center': {'width': 480, 'height': 260, 'left': 80, 'top': 50},
            'clap_odd': {'width': 401, 'height': 251, 'left': 37, 'top': 23},
            'clap_all': {'width': 400, 'height': 300, 'left': 100, 'top': 30},
            'grid_out': {(2, 2): (500, 480), (2, 3): (700, 500), (1, 3): (1500, 250), (3, 1): (500, 700),
                         'odd': (701, 501)},
            'grid_clap': {'width': 401, 'height': 301, 'left': 51, 'top': 77},
            'ten_grid_out': (2500, 700),
        },
        'avif': {
            'main': (allintra, 0), 'other': (allintra, 20), 'thumb': (os.path.join(aom, 'av1-1-b8-01-size-66x66.ivf'), 0),
            'tiles': [(allintra, f) for f in (0, 6, 12, 18, 24, 30)], 'wide': [(allintra, f) for f in (3, 15, 27)],
            'alpha_main': (allintra, 9), 'alpha': (os.path.join(B, 'dav1d_data', '8-bit', 'data', '00001105.ivf'), 0),
            'ten': (os.path.join(aom, 'av1-1-b10-00-quantizer-10.ivf'), 0),
            'ten_tiles': [(os.path.join(aom, 'av1-1-b10-00-quantizer-10.ivf'), 0),
                          (os.path.join(aom, 'av1-1-b10-00-quantizer-40.ivf'), 0)],
            'ten_alpha': (os.path.join(aom, 'av1-1-b10-00-quantizer-63.ivf'), 0),
            'odd': (os.path.join(aom, 'av1-1-b8-01-size-226x198.ivf'), 0),
            'clap_center': {'width': 256, 'height': 192, 'left': 48, 'top': 48},
            'clap_odd': {'width': 251, 'height': 171, 'left': 33, 'top': 17},
            'clap_all': {'width': 300, 'height': 200, 'left': 20, 'top': 40},
            'grid_out': {(2, 2): (700, 560), (2, 3): (1000, 570), (1, 3): (1000, 288), (3, 1): (352, 800),
                         'odd': (1001, 571)},
            'grid_clap': {'width': 501, 'height': 401, 'left': 0, 'top': 0},
            'ten_grid_out': (1200, 360),
        },
    }
    specs = []
    for fmt in ('heic', 'avif'):
        S = sets[fmt]
        p = 'h_' if fmt == 'heic' else 'a_'
        topleft_note = ['AVIF 1.2 wants clap anchored at 0,0 (top-left); this one is not'] if fmt == 'avif' else []

        def add(name, desc, **kw):
            specs.append(dict(name=p + name, format=fmt, desc=desc, **kw))

        def grid(r, c, tiles, out=None, field32=False):
            return {'rows': r, 'columns': c, 'tiles': tiles, 'output': out, 'field32': field32}
        add('single', 'one image, no colr', image=S['main'])
        for m in (1, 6, 9):
            for full in (0, 1):
                add('colr_m%d_%s' % (m, 'full' if full else 'limited'),
                    'colr nclx matrix %d, %s range' % (m, 'full' if full else 'limited'), image=S['main'], colr=(m, full))
        for r in range(4):
            add('irot%d' % r, 'irot %d (%d degrees anticlockwise)' % (r, 90 * r), image=S['main'], irot=r)
        for m in range(2):
            add('imir%d' % m, 'imir %d (%s)' % (m, 'top-bottom' if m == 0 else 'left-right'), image=S['main'], imir=m)
        add('irot1_imir0', 'irot 1 then imir 0', image=S['main'], irot=1, imir=0)
        add('irot3_imir1', 'irot 3 then imir 1', image=S['main'], irot=3, imir=1)
        add('clap_center', 'clap, centred crop', image=S['main'], clap=S['clap_center'], notes=topleft_note)
        add('clap_odd', 'clap with odd offsets and odd size', image=S['main'], clap=S['clap_odd'], notes=topleft_note)
        add('clap_irot1_imir0', 'clap, then irot 1, then imir 0', image=S['main'], clap=S['clap_all'], irot=1, imir=0,
            notes=topleft_note)
        if fmt == 'avif':
            add('clap_topleft', 'clap anchored at 0,0, odd size', image=S['main'],
                clap={'width': 301, 'height': 251, 'left': 0, 'top': 0})
            add('clap_topleft_even', 'clap anchored at 0,0, even size', image=S['main'],
                clap={'width': 300, 'height': 250, 'left': 0, 'top': 0})
        t = S['tiles']
        go = S['grid_out']
        add('grid_2x2', 'grid 2x2, output smaller than the tiles cover', grid=grid(2, 2, t[:4], go[(2, 2)]))
        add('grid_2x3', 'grid of 2 rows and 3 columns, output smaller', grid=grid(2, 3, t, go[(2, 3)]))
        add('grid_1x3', 'grid of 1 row and 3 columns', grid=grid(1, 3, S['wide'], go[(1, 3)]))
        add('grid_3x1', 'grid of 3 rows and 1 column', grid=grid(3, 1, S['wide'], go[(3, 1)]))
        add('grid_2x2_exact', 'grid 2x2, output exactly what the tiles cover', grid=grid(2, 2, t[2:6]))
        add('grid_field32', 'grid 2x3 with 32-bit output size fields', grid=grid(2, 3, t, go[(2, 3)], True))
        add('grid_odd_output', 'grid 2x3 with an odd output width and height', grid=grid(2, 3, t, go['odd']))
        add('grid_irot1', 'grid 2x2 with irot 1 on the grid item', grid=grid(2, 2, t[:4], go[(2, 2)]), irot=1)
        add('grid_clap', 'grid 2x2 with clap on the grid item', grid=grid(2, 2, t[:4], go[(2, 2)]), clap=S['grid_clap'])
        add('grid_thumb', 'grid 2x2 with a thumbnail', grid=grid(2, 2, t[:4], go[(2, 2)]), thumb=S['thumb'])
        add('grid_tiles_first', 'grid 2x2 whose tiles have lower item IDs than the grid (primary last)',
            grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'tiles_first': True})
        add('primary_not_first', 'an image item (another picture) before the primary one', image=S['main'],
            other_first=S['other'])
        add('thumb', 'one image with a thumbnail', image=S['main'], thumb=S['thumb'])
        add('alpha', 'one image with an alpha auxiliary image', image=S['alpha_main'], alpha=S['alpha'],
            notes=['alpha: a monochrome picture with color_range 0 (AVIF wants 1)'] if fmt == 'avif' else
            ['alpha: the luma of another 4:2:0 picture'])
        add('alpha_clap_irot1', 'alpha, with clap and irot 1 on both items', image=S['alpha_main'], alpha=S['alpha'],
            clap={'width': 200, 'height': 150, 'left': 0, 'top': 0}, irot=1)
        add('10bit', '10-bit image', image=S['ten'])
        add('10bit_colr_m9', '10-bit image, colr matrix 9 (BT.2020) with BT.709 primaries, limited range',
            image=S['ten'], colr=(1, 13, 9, 0))
        add('10bit_colr_bt2020', '10-bit image, colr BT.2020 (9, 14, 9, limited)', image=S['ten'], colr=(9, 14, 9, 0),
            notes=['BT.2020 primaries: a colour-managed reader converts them, so its RGB differs from a plain '
                   'matrix conversion'])
        add('10bit_grid_1x2', '10-bit grid of 1 row and 2 columns', grid=grid(1, 2, S['ten_tiles'], S['ten_grid_out']))
        if fmt == 'heic':
            add('10bit_grid_idr_cra', '10-bit grid of 1 row and 2 columns: an IDR picture, then a CRA picture',
                grid=grid(1, 2, S['ten_tiles'][::-1], S['ten_grid_out']))
        add('10bit_alpha', '10-bit image with a 10-bit alpha (the luma of another 4:2:0 picture)', image=S['ten'],
            alpha=S['ten_alpha'], notes=['alpha not monochrome' + (' (AVIF wants mono_chrome 1)' if fmt == 'avif' else '')])
        add('odd_size', 'HEVC: coded 320x192 with a conformance window to 320x180' if fmt == 'heic' else
            'AV1 226x198 (odd chroma height)', image=S['odd'])
        add('idat', 'coded data in idat (construction method 1)', image=S['main'], thumb=S['thumb'], layout={'idat': True})
        add('extents3', 'every item in 3 extents', image=S['alpha_main'], alpha=S['alpha'], thumb=S['thumb'],
            layout={'extents': 3})
        add('extents_scrambled', 'grid tiles in 2 extents each, out of order in mdat with gaps',
            grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'extents': 2, 'scramble': True})
        add('extents_idat', 'coded data in idat, every item in 3 extents', image=S['main'], thumb=S['thumb'],
            layout={'idat': True, 'extents': 3})
        add('extents_base_offset', 'grid tiles in 2 extents each, iloc base_offset of 4 bytes',
            grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'base_offset_size': 4, 'extents': 2})
        add('iloc_v0', 'iloc version 0 (grid data in mdat)', grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'iloc': 0})
        add('offsets8', 'iloc offset and length fields of 8 bytes', image=S['main'], thumb=S['thumb'],
            layout={'offset_size': 8, 'length_size': 8})
        add('base_offset4', 'iloc base_offset of 4 bytes (extent offsets relative to mdat)',
            grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'base_offset_size': 4})
        add('base_offset8', 'iloc base_offset of 8 bytes', image=S['main'], layout={'base_offset_size': 8})
        add('offset_size0', 'iloc offset_size 0: each extent at its base_offset', image=S['main'], thumb=S['thumb'],
            layout={'offset_size': 0, 'base_offset_size': 4})
        add('ids32', '32-bit item IDs from 70000 (infe 3, iloc 2, pitm, iinf, iref and ipma 1)',
            grid=grid(2, 2, t[:4], go[(2, 2)]), thumb=S['thumb'], layout={'ids32': True, 'iloc': 2, 'first_id': 70000})
        add('ipma_flags1', 'ipma with 15-bit property indices', image=S['main'], thumb=S['thumb'], layout={'ipma_flags': 1})
        add('mdat_first', 'mdat before meta', image=S['alpha_main'], alpha=S['alpha'], layout={'mdat_first': True})
        add('mdat_large', 'mdat with a 64-bit size', image=S['main'], layout={'mdat_large': True})
        add('meta_reversed', 'meta\'s boxes after hdlr in reverse order (idat, iprp, iref, iinf, iloc, pitm)',
            grid=grid(2, 2, t[:4], go[(2, 2)]), layout={'meta_order': 'reversed'})
        add('no_pixi', 'no pixi property', image=S['main'], pixi=False)
    D = os.path.join(B, 'dav1d_data', '8-bit', 'data')
    specs += [
        dict(name='a_no_config_obus', format='avif', desc='av1C without configOBUs (as AVIF 1.2 recommends)',
             image=sets['avif']['main'], config_obus=False),
        dict(name='a_mono', format='avif', desc='monochrome 8-bit image (320x180)',
             image=(os.path.join(aom, 'av1-1-b8-24-monochrome.ivf'), 0)),
        dict(name='a_mono10', format='avif', desc='monochrome 10-bit image (320x180)',
             image=(os.path.join(aom, 'av1-1-b10-24-monochrome.ivf'), 0)),
        dict(name='a_444', format='avif', desc='4:4:4 8-bit image (profile 1)', image=(os.path.join(D, '00000640.ivf'), 0)),
        dict(name='a_422', format='avif', desc='4:2:2 8-bit image (profile 2)', image=(os.path.join(D, '00000661.ivf'), 0)),
    ]
    return specs


def cmd_suite(outdir, mktestvid):
    src = os.path.join(outdir, 'src')
    os.makedirs(src, exist_ok=True)
    for f, size in HEVC_CLIPS:
        path = os.path.join(src, f)
        if not os.path.exists(path):  # every frame an IDR picture
            r = subprocess.run([mktestvid, path, '--hevc', '--size', size, '--seconds', '1', '--gop', '1', '--no-audio'],
                               capture_output=True, text=True)
            if r.returncode or not os.path.exists(path):
                print('mktestvid failed for %s: %s' % (f, r.stderr.strip()))
                return 1
    cases = []
    for spec in suite_specs(src):
        try:
            c = make_case(spec, outdir)
        except (ValueError, OSError) as e:
            print('%s: skipped: %s' % (spec['name'], e))
            continue
        cases.append(c)
        print('%-28s %7d bytes  %-5s %4dx%-4d -> %4dx%-4d %s' % (
            c['file'], c['bytes'], c['kind'], c['image_size'][0], c['image_size'][1], c['output_size'][0],
            c['output_size'][1], c['description']))
    json.dump(cases, open(os.path.join(outdir, 'cases.json'), 'w'), indent=1)
    print('%d files, cases.json written' % len(cases))
    return 0


# ---------------------------------------------------------------- reading the files back
def read_heif(path):
    """Parses a file this tool wrote, independently of the writer: items with their data from iloc, properties
    from ipco/ipma, references, the primary item."""
    d = open(path, 'rb').read()
    top = {t: (s, e) for t, s, e in boxes(d, 0, len(d))}
    ms, me = top[b'meta']
    ms += 4
    kids = {t: (s, e) for t, s, e in boxes(d, ms, me)}
    if next(boxes(d, ms, me))[0] != b'hdlr' or d[kids[b'hdlr'][0] + 8:kids[b'hdlr'][0] + 12] != b'pict':
        raise ValueError('meta does not start with a pict hdlr')

    def full(t):
        s, e = kids[t]
        return d[s], int.from_bytes(d[s + 1:s + 4], 'big'), s + 4, e
    v, _, p, _ = full(b'pitm')
    primary = int.from_bytes(d[p:p + (4 if v else 2)], 'big')
    v, _, p, e = full(b'iinf')
    n = int.from_bytes(d[p:p + (4 if v else 2)], 'big')
    items = {}
    for t, s, e2 in boxes(d, p + (4 if v else 2), e):
        iv, fl = d[s], int.from_bytes(d[s + 1:s + 4], 'big')
        w = 4 if iv == 3 else 2
        iid = int.from_bytes(d[s + 4:s + 4 + w], 'big')
        items[iid] = {'id': iid, 'hidden': bool(fl & 1), 'type': d[s + 6 + w:s + 10 + w].decode(), 'props': [],
                      'refs': {}}
    if len(items) != n:
        raise ValueError('iinf: %d entries, %d infe boxes' % (n, len(items)))
    idat = d[kids[b'idat'][0]:kids[b'idat'][1]] if b'idat' in kids else b''
    v, _, p, _ = full(b'iloc')
    osz, lsz, bsz, isz = d[p] >> 4, d[p] & 15, d[p + 1] >> 4, d[p + 1] & 15 if v else 0
    p += 2
    w = 4 if v == 2 else 2
    cnt = int.from_bytes(d[p:p + w], 'big')
    p += w

    def num(size):
        nonlocal p
        x = int.from_bytes(d[p:p + size], 'big')
        p += size
        return x
    for _ in range(cnt):
        iid = num(w)
        method = num(2) & 15 if v else 0
        num(2)
        base = num(bsz)
        data = bytearray()
        extents = []
        for _ in range(num(2)):
            if v and isz:
                num(isz)
            off, ln = num(osz), num(lsz)
            src = d if method == 0 else idat
            data += src[base + off:base + off + ln]
            extents.append((base + off, ln))
        items[iid].update(data=bytes(data), method=method, extents=extents)
    if b'iref' in kids:
        v, _, p, e = full(b'iref')
        w = 4 if v else 2
        for t, s, e2 in boxes(d, p, e):
            f = int.from_bytes(d[s:s + w], 'big')
            k = int.from_bytes(d[s + w:s + w + 2], 'big')
            items[f]['refs'].setdefault(t.decode(), []).extend(
                int.from_bytes(d[s + w + 2 + j * w:s + w + 2 + (j + 1) * w], 'big') for j in range(k))
    ips, ipe = kids[b'iprp']
    iprp = {t: (s, e) for t, s, e in boxes(d, ips, ipe)}
    ipco = [(t.decode(), d[s:e]) for t, s, e in boxes(d, *iprp[b'ipco'])]
    s, e = iprp[b'ipma']
    v, fl = d[s], int.from_bytes(d[s + 1:s + 4], 'big')
    p = s + 4
    for _ in range(num(4)):
        iid = num(4 if v else 2)
        for _ in range(num(1)):
            x = num(2 if fl & 1 else 1)
            essential = x >> (15 if fl & 1 else 7)
            idx = x & (0x7fff if fl & 1 else 0x7f)
            items[iid]['props'].append((ipco[idx - 1][0], ipco[idx - 1][1], essential))
    return {'primary': primary, 'items': items, 'ftyp': d[top[b'ftyp'][0]:top[b'ftyp'][1]]}


def load_cases(arg):
    """cases.json in a folder, or a .json file (as single writes) and its folder."""
    arg = os.path.abspath(arg)
    if arg.lower().endswith('.json') and os.path.isfile(arg):
        return os.path.dirname(arg), json.load(open(arg))
    return arg, json.load(open(os.path.join(arg, 'cases.json')))


def cmd_verify(arg):
    """Reads every file of cases.json back and checks it against the description and the coded picture files."""
    outdir, cases = load_cases(arg)
    bad = 0
    for c in cases:
        errs = []
        try:
            h = read_heif(os.path.join(outdir, c['file']))
        except (ValueError, KeyError, IndexError) as e:
            print('%-28s FAIL: %s' % (c['file'], e))
            bad += 1
            continue
        items = h['items']
        if h['primary'] != c['primary_item']:
            errs.append('primary %d' % h['primary'])
        for it in c['items']:
            got = items.get(it['id'])
            if not got:
                errs.append('item %d missing' % it['id'])
                continue
            if got['hidden'] != it['hidden'] or got['type'] != it['type']:
                errs.append('item %d: %s hidden %s' % (it['id'], got['type'], got['hidden']))
            props = {t: (b, e) for t, b, e in got['props']}
            if 'coded_file' in it:
                if got['data'] != open(os.path.join(outdir, it['coded_file']), 'rb').read():
                    errs.append('item %d: data differs from %s' % (it['id'], it['coded_file']))
                cfg = 'hvcC' if it['codec'] == 'hvc1' else 'av1C'
                if props.get(cfg, (None, 0)) != (open(os.path.join(outdir, it['config_file']), 'rb').read(), 1):
                    errs.append('item %d: %s differs or not essential' % (it['id'], cfg))
                if len(got['extents']) != it['extents']:
                    errs.append('item %d: %d extents' % (it['id'], len(got['extents'])))
            ispe = props.get('ispe')
            want = it['size'] if 'size' in it else c['image_size']
            if not ispe or list(struct.unpack('>II', ispe[0][4:12])) != want:
                errs.append('item %d: ispe' % it['id'])
        prim = items[c['primary_item']]
        if c['grid']:
            g, gd = c['grid'], prim['data']
            f32 = gd[1] & 1
            ow, oh = struct.unpack('>II' if f32 else '>HH', gd[4:12 if f32 else 8])
            if (gd[2] + 1, gd[3] + 1, [ow, oh]) != (g['rows'], g['columns'], g['output_size']):
                errs.append('grid data %s' % gd.hex())
            if prim['refs'].get('dimg') != g['tiles']:
                errs.append('dimg %s' % prim['refs'].get('dimg'))
        trans = [t for t, _, _ in prim['props'] if t in ('clap', 'irot', 'imir')]
        if trans != [next(k for k in t if k in ('clap', 'irot', 'imir')) for t in c['transforms']]:
            errs.append('transforms %s' % trans)
        names = [t for t, _, _ in prim['props']]
        if trans and names[-len(trans):] != trans:
            errs.append('transformative properties not last')
        if any(e != 1 for t, _, e in prim['props'] if t in ('clap', 'irot', 'imir')):
            errs.append('transformative property not essential')
        if c['alpha'] and items[c['alpha']['item']]['refs'].get('auxl') != [c['primary_item']]:
            errs.append('auxl')
        if c['thumbnail'] and items[c['thumbnail']['item']]['refs'].get('thmb') != [c['primary_item']]:
            errs.append('thmb')
        bad += bool(errs)
        print('%-28s %s' % (c['file'], 'FAIL: ' + '; '.join(errs) if errs else 'ok'))
    print('%d files, %d with errors' % (len(cases), bad))
    return 1 if bad else 0


# ---------------------------------------------------------------- the Windows check
WIC_SCRIPT = r'''
param([string]$List, [string]$Out)
Add-Type -AssemblyName PresentationCore
$i = 0
foreach ($f in [IO.File]::ReadAllLines($List)) {
  $r = [ordered]@{ file = $f }
  try {
    $d = [System.Windows.Media.Imaging.BitmapDecoder]::Create([Uri]$f,
      [System.Windows.Media.Imaging.BitmapCreateOptions]::IgnoreColorProfile,
      [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad)
    $r.decoder = $d.CodecInfo.FriendlyName
    $r.frames = $d.Frames.Count
    $fr = $d.Frames[0]
    $r.width = $fr.PixelWidth
    $r.height = $fr.PixelHeight
    $r.format = $fr.Format.ToString()
    try { $t = $fr.Thumbnail; if ($t -ne $null) { $r.thumbnail = @($t.PixelWidth, $t.PixelHeight) } }
    catch { $r.thumbnail_error = $_.Exception.GetBaseException().Message }
    try {
      $m = $fr.Metadata
      if ($m -ne $null) {
        $r.metadata_format = $m.Format
        foreach ($q in @('System.Photo.Orientation', '/heifProps/{ushort=1}')) {
          try { $v = $m.GetQuery($q); if ($v -ne $null) { $r[$q] = $v } } catch { }
        }
      }
    } catch { $r.metadata_error = $_.Exception.GetBaseException().Message }
    $c = New-Object System.Windows.Media.Imaging.FormatConvertedBitmap($fr,
      [System.Windows.Media.PixelFormats]::Bgra32, $null, 0)
    $stride = $c.PixelWidth * 4
    $buf = New-Object byte[] ($stride * $c.PixelHeight)
    $c.CopyPixels($buf, $stride, 0)
    $raw = Join-Path $Out ('wic' + $i + '.bgra')
    [IO.File]::WriteAllBytes($raw, $buf)
    $r.raw = $raw
  } catch { $r.error = $_.Exception.GetBaseException().Message }
  $i++
  Write-Output ($r | ConvertTo-Json -Compress)
}
'''


def windows_decode(files, work):
    script = os.path.join(work, 'wic_decode.ps1')
    open(script, 'w').write(WIC_SCRIPT)
    lst = os.path.join(work, 'wic_files.txt')
    open(lst, 'w').write('\n'.join(files))
    r = subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', script, '-List', lst,
                        '-Out', work], capture_output=True, text=True, errors='replace')
    out = {}
    for line in r.stdout.splitlines():
        if line.strip().startswith('{'):
            d = json.loads(line)
            out[os.path.normcase(os.path.abspath(d['file']))] = d
    if r.stderr.strip():
        print(r.stderr.strip()[:2000])
    return out


class Yuv:
    """The pictures `gvg --compare --yuv` wrote (see tests\\dav1d_testdata.py), read one at a time."""
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.index = []
        size, p = os.path.getsize(path), 0
        while p + 12 <= size:
            self.f.seek(p)
            w, h, word = struct.unpack('<3I', self.f.read(12))
            bps, layout = word & 0xffff, word >> 16
            cw, ch = {0: ((w + 1) // 2, (h + 1) // 2), 2: ((w + 1) // 2, h), 3: (w, h), 4: (0, 0)}[layout]
            self.index.append((p + 12, w, h, bps, layout, cw, ch))
            p += 12 + (w * h + 2 * cw * ch) * bps

    def frame(self, i):
        off, w, h, bps, layout, cw, ch = self.index[i]
        self.f.seek(off)
        d = self.f.read((w * h + 2 * cw * ch) * bps)
        if bps == 2:
            a = array.array('H')
            a.frombytes(d)
            d = a
        return {'w': w, 'h': h, 'layout': layout, 'cw': cw, 'ch': ch, 'Y': d[:w * h],
                'U': d[w * h:w * h + cw * ch], 'V': d[w * h + cw * ch:w * h + 2 * cw * ch]}


KRB = {1: (0.2126, 0.0722), 5: (0.299, 0.114), 6: (0.299, 0.114), 9: (0.2627, 0.0593), 10: (0.2627, 0.0593)}
_luts = {}


def luts(bits, matrix, full):
    """Tables for YUV to RGB: luma by sample value, chroma by 8 times the (upsampled) sample value."""
    key = (bits, matrix, full)
    if key not in _luts:
        kr, kb = KRB.get(matrix, KRB[6])
        kg = 1 - kr - kb
        n, S, OFF = 1 << bits, 16, 1 << 15
        sc, mid = 1 << (bits - 8), 1 << (bits - 1)
        yv = (lambda i: i * 255 / (n - 1)) if full else (lambda i: (i - 16 * sc) * 255 / (219 * sc))
        cv = (lambda i: (i / 8 - mid) * 255 / (n - 1)) if full else (lambda i: (i / 8 - mid) * 255 / (224 * sc))
        _luts[key] = ([round(S * yv(i)) + OFF for i in range(n)],
                      [round(S * 2 * (1 - kr) * cv(i)) for i in range(8 * n)],
                      [round(-S * 2 * kb * (1 - kb) / kg * cv(i)) for i in range(8 * n)],
                      [round(-S * 2 * kr * (1 - kr) / kg * cv(i)) for i in range(8 * n)],
                      [round(S * 2 * (1 - kb) * cv(i)) for i in range(8 * n)],
                      bytes(max(0, min(255, (k - OFF + S // 2) // S)) for k in range(2 * OFF)))
    return _luts[key]


def chroma_row(p, cw, ch, y, w, layout):
    """One row of a chroma plane upsampled to the luma's size, times 8: linear filters, horizontally co-sited
    and (4:2:0) vertically centred, as Windows' decoders do it (closer to them than repeating samples)."""
    add, mul = operator.add, operator.mul
    if layout == 0:
        k = y >> 1
        near = p[k * cw:(k + 1) * cw]
        k2 = max(0, k - 1) if not y & 1 else min(ch - 1, k + 1)
        col = list(map(add, map(mul, near, [3] * cw), p[k2 * cw:(k2 + 1) * cw]))  # times 4
    else:
        col = list(map(mul, p[y * cw:(y + 1) * cw], [4] * cw))
    if layout == 3:
        return list(map(add, col, col))
    row = [0] * (2 * cw)
    row[0::2] = map(add, col, col)
    row[1::2] = map(add, col, col[1:] + col[-1:])
    return row[:w]


def to_rgb(fr, bits, matrix, full, chans):
    """A decoded picture as 8-bit R, G and B planes."""
    LY, LRV, LGU, LGV, LBU, CLIP = luts(bits, matrix, full)
    w, h, cw, ch, layout = fr['w'], fr['h'], fr['cw'], fr['ch'], fr['layout']
    add = operator.add
    out = {c: bytearray() for c in chans}
    grey = [8 << (bits - 1)] * w
    for y in range(h):
        ly = list(map(LY.__getitem__, fr['Y'][y * w:(y + 1) * w]))
        if layout == 4:
            uu = vv = grey
        else:
            uu = chroma_row(fr['U'], cw, ch, y, w, layout)
            vv = chroma_row(fr['V'], cw, ch, y, w, layout)
        if 'R' in out:
            out['R'] += bytes(map(CLIP.__getitem__, map(add, ly, map(LRV.__getitem__, vv))))
        if 'G' in out:
            out['G'] += bytes(map(CLIP.__getitem__, map(add, map(add, ly, map(LGU.__getitem__, uu)),
                                                         map(LGV.__getitem__, vv))))
        if 'B' in out:
            out['B'] += bytes(map(CLIP.__getitem__, map(add, ly, map(LBU.__getitem__, uu))))
    return out


def alpha_plane(fr, bits, full):
    n, sc = (1 << bits) - 1, 1 << (bits - 8)
    lut = bytes(max(0, min(255, round(i * 255 / n if full else (i - 16 * sc) * 255 / (219 * sc))))
                for i in range(n + 1))
    return bytes(map(lut.__getitem__, fr['Y']))


SQ = [i * i for i in range(256)] + [(i - 512) ** 2 for i in range(256, 512)]
DIV255 = bytes((k + 127) // 255 for k in range(255 * 255 + 1))


def psnr(a, b):
    if len(a) != len(b) or not a:
        return 0.0
    e = sum(map(SQ.__getitem__, map(operator.sub, a, b)))
    return 99.0 if e == 0 else 10 * math.log10(255 * 255 * len(a) / e)


def rows(p, w, h, step):
    return p if step == 1 else b''.join(p[y * w:(y + 1) * w] for y in range(0, h, step))


def crop(p, w, c):
    return b''.join(p[(c['top'] + y) * w + c['left']:(c['top'] + y) * w + c['left'] + c['width']]
                    for y in range(c['height']))


def best_shift(a, aw, ax, ay, b, bw, bx, by, w, h, ah, reach=2):
    """The shift (dx, dy) of a's w x h region at (ax, ay) (a: aw x ah) that best matches b's w x h region at
    (bx, by): (PSNR, dx, dy)."""
    best = (0.0, 0, 0)
    if w <= 0 or h <= 0:
        return best
    rb = crop(b, bw, {'left': bx, 'top': by, 'width': w, 'height': h})
    for dy in range(-reach, reach + 1):
        for dx in range(-reach, reach + 1):
            if ax + dx < 0 or ay + dy < 0 or ax + dx + w > aw or ay + dy + h > ah:
                continue
            s = psnr(crop(a, aw, {'left': ax + dx, 'top': ay + dy, 'width': w, 'height': h}), rb)
            if s > best[0]:
                best = (s, dx, dy)
    return best


def png(path, w, h, planes):
    """An 8-bit RGB or RGBA PNG from planes [R, G, B(, A)]."""
    n = len(planes)
    px = bytearray(w * h * n)
    for k, p in enumerate(planes):
        px[k::n] = p
    raw = b''.join(b'\0' + px[y * w * n:(y + 1) * w * n] for y in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6 if n == 4 else 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b''))


def cmd_check(args):
    def opt(n, default=None):
        return args[args.index(n) + 1] if n in args else default
    work = os.path.abspath(opt('--work', os.path.join(tempfile.gettempdir(), 'heif_mux_check')))
    gvg = opt('--gvg', os.path.join(ROOT, 'build', 'gvg.exe'))
    only = opt('--only', '')
    os.makedirs(work, exist_ok=True)
    outdir, cases = load_cases(args[0])
    cases = [c for c in cases if only in c['file']]
    win = windows_decode([os.path.join(outdir, c['file']) for c in cases], work)

    # the same coded pictures decoded as video
    need = {}
    for c in cases:
        for it in c['items']:
            if 'source' in it:
                src = os.path.join(ROOT, it['source']) if not os.path.isabs(it['source']) else it['source']
                need[src] = max(need.get(src, 0), it['output_frame'] + 1)
    refs = {}
    for src, n in sorted(need.items()):
        yuv = os.path.join(work, 'ref_%08x_%s.yuv' % (zlib.crc32(os.path.normcase(src).encode()),
                                                       os.path.splitext(os.path.basename(src))[0]))
        if not os.path.exists(yuv) or len(Yuv(yuv).index) < n:
            subprocess.run([gvg, '--compare', src, '--yuv', yuv, '--software', '--frames', str(n)],
                           capture_output=True, text=True, errors='replace')
        refs[relpath(src)] = Yuv(yuv)

    results = []
    for c in cases:
        r = check_case(c, win.get(os.path.normcase(os.path.join(outdir, c['file']))), refs, work)
        results.append(r)
        print('%-28s %-9s %s' % (c['file'], r['status'], r['summary']), flush=True)
    n = {s: sum(r['status'] == s for r in results) for s in ('ok', 'noalpha', 'differs', 'refused', 'error')}
    print('%d files: %d as expected, %d as expected but without their alpha, %d shown differently, %d refused%s' % (
        len(results), n['ok'], n['noalpha'], n['differs'], n['refused'],
        ', %d not compared (reference missing)' % n['error'] if n['error'] else ''))
    json.dump(results, open(opt('--json', os.path.join(work, 'check.json')), 'w'), indent=1)
    return 0


MATRICES = [(6, 0), (6, 1), (1, 0), (1, 1), (9, 0), (9, 1)]


def check_case(c, w, refs, work):
    r = {'file': c['file'], 'expected_size': c['output_size']}
    if not w or 'error' in w or 'raw' not in w:
        r['status'] = 'refused'
        r['windows_error'] = (w or {}).get('error', 'no result')
        r['summary'] = 'Windows: ' + r['windows_error']
        return r
    W, H = w['width'], w['height']
    r.update({'windows_size': [W, H], 'windows_format': w.get('format'), 'windows_thumbnail': w.get('thumbnail'),
              'windows_orientation': w.get('System.Photo.Orientation', w.get('/heifProps/{ushort=1}'))})
    raw = open(w['raw'], 'rb').read()
    wp = {'B': raw[0::4], 'G': raw[1::4], 'R': raw[2::4], 'A': raw[3::4]}
    png(os.path.join(work, os.path.splitext(c['file'])[0] + '.png'), W, H, [wp['R'], wp['G'], wp['B'], wp['A']])
    items = {it['id']: it for it in c['items']}
    cu = c['colour_used']

    def pic_planes(it, matrix, full, chans):
        fr = refs[it['source']].frame(it['output_frame'])
        if [fr['w'], fr['h']] != it['size']:
            raise ValueError('reference picture %dx%d, item %s' % (fr['w'], fr['h'], it['size']))
        return to_rgb(fr, it['bit_depth'], matrix, full, chans), fr['w'], fr['h']

    def primary(matrix, full, chans):
        g = c['grid']
        if not g:
            return pic_planes(items[c['primary_item']], matrix, full, chans)
        ow, oh = g['output_size']
        tw, th = g['tile_size']
        out = {ch: bytearray(ow * oh) for ch in chans}
        for k, tid in enumerate(g['tiles']):
            y0, x0 = k // g['columns'] * th, k % g['columns'] * tw
            tp, _, _ = pic_planes(items[tid], matrix, full, chans)
            n = min(tw, ow - x0)
            for ty in range(min(th, oh - y0)):
                for ch in chans:
                    out[ch][(y0 + ty) * ow + x0:(y0 + ty) * ow + x0 + n] = tp[ch][ty * tw:ty * tw + n]
        return out, ow, oh

    clap = next((t['clap'] for t in c['transforms'] if 'clap' in t), None)

    def sources(matrix, full, chans):
        """What Windows might show: the image with or without its clap, the first tile alone, other items."""
        p, pw, ph = primary(matrix, full, chans)
        yield 'image', p, pw, ph
        if clap:
            yield 'image+clap', {ch: crop(p[ch], pw, clap) for ch in chans}, clap['width'], clap['height']
        if c['grid']:
            yield ('first tile',) + pic_planes(items[c['grid']['tiles'][0]], matrix, full, chans)
        for key in ('other_item', 'thumbnail'):
            if c.get(key):
                yield (key,) + pic_planes(items[c[key]['item']], matrix, full, chans)

    # geometry: which source and which of the eight rotations / mirrorings matches Windows' green best
    step = max(1, H // 300)
    wg = rows(wp['G'], W, H, step)
    best = None
    try:
        for label, p, pw, ph in sources(cu['matrix'], cu['full_range'], 'G'):
            for t in D8:
                tw, th = (ph, pw) if t in ('rot90ccw', 'rot90cw', 'transpose', 'antitranspose') else (pw, ph)
                if (tw, th) != (W, H):
                    continue
                q, _, _ = d8(t, p['G'], pw, ph)
                s = psnr(rows(q, W, H, step), wg)
                if best is None or s > best[0]:
                    best = (s, label, t)
    except (ValueError, KeyError, IndexError) as e:
        r['status'], r['summary'] = 'error', 'reference: %s' % e
        return r
    want = ('image+clap' if clap else 'image', c['orientation'])
    if best is None:
        r['status'] = 'differs'
        r['summary'] = 'Windows %dx%d, expected %dx%d; no source matches that size' % (W, H, *c['output_size'])
        return r
    r['geometry'] = {'source': best[1], 'transform': best[2], 'psnr_green': round(best[0], 2)}
    r['expected_geometry'] = {'source': want[0], 'transform': want[1]}

    # colour: which matrix and range give Windows' RGB, with that geometry
    alpha = c.get('alpha')
    wa = wp['A']
    opaque = wa.count(255) == len(wa)

    def premul(p):
        return p if opaque or not alpha else bytes(map(DIV255.__getitem__, map(operator.mul, p, wa)))
    wrgb = b''.join(rows(premul(wp[ch]), W, H, step) for ch in 'RGB')
    scores = {}
    for m, f in MATRICES + ([] if (cu['matrix'], cu['full_range']) in MATRICES else [(cu['matrix'], cu['full_range'])]):
        for label, p, pw, ph in sources(m, f, 'RGB'):
            if label == best[1]:
                e = b''.join(rows(premul(d8(best[2], p[ch], pw, ph)[0]), W, H, step) for ch in 'RGB')
                scores['%d/%s' % (m, 'full' if f else 'limited')] = round(psnr(e, wrgb), 2)
                break
    used = '%d/%s' % (cu['matrix'], 'full' if cu['full_range'] else 'limited')
    bm = max(scores, key=scores.get)
    r['psnr_by_matrix'] = scores
    r['windows_matrix'] = bm
    r['psnr_expected_colour'] = scores.get(used)
    r['psnr'] = scores[bm]

    # alpha
    if alpha:
        if opaque:
            r['alpha'] = 'ignored (all opaque)'
        else:
            ai = items[alpha['item']]
            fr = refs[ai['source']].frame(ai['output_frame'])
            res = {}
            for full in (1, 0):
                a = alpha_plane(fr, ai['bit_depth'], full)
                aw, ah = fr['w'], fr['h']
                if best[1] == 'image+clap':
                    a, aw, ah = crop(a, aw, clap), clap['width'], clap['height']
                if best[1] in ('image', 'image+clap'):
                    a = d8(best[2], a, aw, ah)[0]
                    res['full' if full else 'limited'] = round(psnr(a, wa), 2)
            r['alpha'] = res
    elif not opaque:
        r['alpha'] = 'Windows shows transparency where the file has no alpha'

    good = r['psnr'] >= 30
    notes = []
    if not good and best[1] in ('image', 'image+clap'):
        # where did Windows put the crop, or each tile? (one or two pixels off shows as a low PSNR)
        M = 4
        inv = {'rot90ccw': 'rot90cw', 'rot90cw': 'rot90ccw'}.get(best[2], best[2])
        wpre, ww, wh = d8(inv, wp['G'], W, H)
        if c['grid']:  # each tile's offset from where it belongs (in the cropped picture with a clap)
            g = c['grid']
            tw, th = g['tile_size']
            cx, cy = (clap['left'], clap['top']) if best[1] == 'image+clap' else (0, 0)
            offs = []
            for k, tid in enumerate(g['tiles']):
                x0, y0 = k % g['columns'] * tw - cx, k // g['columns'] * th - cy
                vx0, vy0, vx1, vy1 = max(0, x0), max(0, y0), min(ww, x0 + tw), min(wh, y0 + th)
                if vx1 - vx0 <= 2 * M or vy1 - vy0 <= 2 * M:
                    continue
                tp, _, _ = pic_planes(items[tid], cu['matrix'], cu['full_range'], 'G')
                s = best_shift(wpre, ww, vx0 + M, vy0 + M, tp['G'], tw, vx0 - x0 + M, vy0 - y0 + M,
                               vx1 - vx0 - 2 * M, vy1 - vy0 - 2 * M, wh)
                offs.append([k, s[1], s[2], round(s[0], 1)])
            r['windows_tile_offsets'] = offs
            moved = ['tile %d %+d,%+d' % tuple(o[:3]) for o in offs if o[1] or o[2]]
            if moved:
                notes.append('Windows places ' + ', '.join(moved))
        elif best[1] == 'image+clap':
            p, pw, ph = primary(cu['matrix'], cu['full_range'], 'G')
            s = best_shift(p['G'], pw, clap['left'] + M, clap['top'] + M, wpre, ww, M, M, ww - 2 * M, wh - 2 * M, ph)
            r['windows_clap_offset'] = s[1:]
            notes.append('Windows crops at left %+d, top %+d from the file\'s (%.1f dB there)' % (s[1], s[2], s[0]))
    if [W, H] == c['output_size'] and (best[1], best[2]) == want and good:
        r['status'] = 'ok'
    else:
        r['status'] = 'differs'
    if alpha and r['status'] == 'ok':
        if opaque:
            r['status'] = 'noalpha'
        elif max(r['alpha'].values() or [0]) < 30:
            r['status'] = 'differs'
    if (best[1], best[2]) != want:
        notes.append('shows %s %s (expected %s %s)' % (best[1], best[2], want[0], want[1]))
    if not good:
        notes.append('PSNR only %.1f' % r['psnr'])
    if r['windows_orientation'] is not None:
        notes.append('orientation metadata %s (irot/imir make %d)' % (r['windows_orientation'], c['orientation_exif']))
    if alpha:
        notes.append('alpha %s' % r['alpha'])
    if c.get('thumbnail') or r['windows_thumbnail']:
        notes.append('thumbnail %s (file: %s)' % (r['windows_thumbnail'], (c.get('thumbnail') or {}).get('size')))
    r['summary'] = '%dx%d (expected %dx%d), PSNR %.1f with %s (colour used %s: %s) %s' % (
        W, H, c['output_size'][0], c['output_size'][1], r['psnr'], bm, used, r['psnr_expected_colour'], '; '.join(notes))
    return r


def main():
    args = sys.argv[1:]
    if len(args) >= 2 and args[0] == 'info':
        for a in args[1:]:
            print(a)
            cmd_info(a)
        return 0
    if len(args) >= 2 and args[0] == 'suite':
        mk = args[args.index('--mktestvid') + 1] if '--mktestvid' in args else os.path.join(ROOT, 'build', 'mktestvid.exe')
        return cmd_suite(os.path.abspath(args[1]), mk)
    if len(args) >= 3 and args[0] == 'single':
        return cmd_single(args[1:])
    if len(args) >= 2 and args[0] == 'check':
        return cmd_check(args[1:])
    if len(args) >= 2 and args[0] == 'verify':
        return cmd_verify(args[1])
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main())
