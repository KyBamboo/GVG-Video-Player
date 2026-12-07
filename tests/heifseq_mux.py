# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HEIF image sequence muxer (test tool): animated AVIF ('avis') and HEIF image sequences of HEVC pictures ('msf1',
'hevc', 'hevx'), made from coded pictures already on disk, for our image sequence reader.

Written from ISO/IEC 23008-12 (HEIF clause 7: image sequence tracks with the 'pict' handler, auxiliary image
sequence tracks with the 'auxv' handler, the AuxiliaryTypeInfoBox 'auxi' in their sample entry and an 'auxl' track
reference to the master track, the CodingConstraintsBox 'ccst', the sequence brands), ISO/IEC 14496-12 (ISOBMFF:
moov, mvhd, trak, tkhd, tref, edts/elst, mdia, mdhd, hdlr, minf, vmhd, dinf, stbl, stsd, stts, ctts, stss, stsc,
stsz/stz2, stco/co64, colr), ISO/IEC 14496-15 (hvcC, HEVC samples of length-prefixed NAL units), AOM's "AV1 Codec
ISO Media File Format Binding" (av01, av1C and its configOBUs, samples of one temporal unit without temporal
delimiters, sync samples, no ctts) and the AVIF specification (the 'avis' brand, AV1 alpha image sequences), and
MIAF; no other implementation's source. It reuses tests\\heif_mux.py's readers (MP4 hvcC, IVF, HEVC SPS / output
order, AV1 sequence and frame headers) and box writers.

Usage:
  heifseq_mux.py suite OUTDIR                 the files (build\\heifseq when OUTDIR is that) and OUTDIR\\cases.json
  heifseq_mux.py verify OUTDIR [--decode [--gvg EXE]]
                                              reads every file back with a separate minimal parser and checks its
                                              boxes against cases.json: brands, which picture a viewer shows, track
                                              order, handlers, track references, sample entries (size, config,
                                              colr, ccst, auxi), tkhd/mdhd/mvhd versions and sizes, sample counts,
                                              each sample inside the file and inside an mdat, the samples' bytes
                                              (MD5) and sizes, sync samples, presentation durations from stts and
                                              ctts, edit lists, the still item's data. With --decode each track's
                                              samples (as read back) are also written out as a raw stream (Annex B
                                              or IVF) and decoded by `gvg --compare X --software --yuv`, and frame k
                                              compared, byte for byte, with frame colour.frames[k] (alpha.frames[k])
                                              of the source decoded the same way.
  heifseq_mux.py info SRC [N]                 a source's samples (its first N): sync, output index, size

Sources (all already on disk; HEVC Annex B streams are turned into length-prefixed samples with an hvcC built from
their parameter sets, which are then left out of the samples, as 'hvc1' wants; AUDs and filler data are dropped;
AV1 temporal units lose their temporal delimiter OBUs):
  HEVC 8-bit 4:2:0, B pictures reordered: build\\hevc\\v1\\WPP_A_ericsson_MAIN_2 (416x240, 48 pictures), alpha from
    WPP_B_ericsson_MAIN_2 (same size and structure); P pictures only: WP_A_Toshiba_3 (first 24 of 256)
  HEVC 10-bit 4:2:0, reordered: WPP_A_ericsson_MAIN10_2 / WPP_B_ericsson_MAIN10_2 (416x240, 48), and the MP4
    build\\testmedia\\hevc10.mp4 (1280x720, its first 21 samples: an IDR picture and 5 groups of B pictures)
  HEVC 4:4:4 (RExt, 'hevx'): CCP_8bit_RExt_QCOM (1280x720, 9), CCP_10bit_RExt_QCOM (1920x1080, 9); 4:2:2 10-bit:
    WPP_AND_TILE_10Bit422Test_HIGH_TP_444_10BIT_RExt_Apple_2 (1920x1080, 3: I P P)
  HEVC all intra, MP4: build\\heifcheck\\src\\hevc320x180.mp4, hevc160x90.mp4 (30 IDR pictures each)
  AV1 (build\\dav1d_data\\8-bit\\data): 00000548 (352x288 4:2:0, 15, key frames at 0 and 12), 00001105 (352x288
    monochrome, 5: alpha), 00000593 (208x144, 10, hidden frames and show_existing_frame), 00000671 / 00000672
    (160x90 10-bit 4:2:0, 10), 00000666 (160x90 8-bit 4:4:4), 00000681 (10-bit 4:4:4), 00000661 (8-bit 4:2:2);
    build\\aomvec: av1-1-b8-24-monochrome (320x180, 10, hidden frames), av1-1-b8-02-allintra (first 8, all key frames)

Frame numbers are the source's output order (H.265 picture order count, coded video sequence by coded video
sequence, as heif_mux.py works it out; AV1: one shown frame per temporal unit), which is the order gvg --compare
writes frames in. A sequence made of a source's first N samples (decode order) shows those pictures in output order.

Timing: each case gives every shown frame a duration D[k] (media timescale). Decode times are the running sum of
D (so stts lists D in order); a reordered HEVC track gets composition offsets: ctts version 1 (signed, the first
shown frame at composition time 0) or version 0 (all offsets >= 0, the first shown frame at composition time
"delay", with an edit list whose media_time is that delay). A frame's shown duration is the next shown frame's
composition time minus its own, the last one's the composition end (media duration + delay) minus its own.

cases.json: {"cases": [...], "broken": [...]}, one object per file with (at least):
  file, codec (hevc/av1), width, height (what is shown: tkhd's 16.16 size, also the sample entry's),
  colour {src (relative to the project), frames (the source frames in the order the sequence shows them),
    samples (the source frame of each sample, decode order)}, alpha null or the same for the alpha track,
  premultiplied (a 'prem' track reference from the colour track to the alpha track), durations_ms (per shown
  frame, round(1000 * duration / timescale), one pass through the media), shows (animation / still: see below),
  still (the source frame of the primary image item, or null), colr (the sample entry's nclx, or null), features,
  why, viewer (what a viewer should do: edits, loops, delays), brands, edits, presentation, tracks (every track's
  boxes: track_ID, handler, timescale, versions, sample count, sizes, MD5 of the samples, sync samples, chunking,
  ctts, config record), still_item, layout (top-level box order), bytes.
  Broken files also have defect and expected (what a forgiving viewer should show).

What a viewer should show ("shows"): the animation when the major brand is a sequence brand (avis, msf1, hevc,
hevx) or when the file has no primary image item; the still (the primary item) when the major brand is an image
brand (avif, heic, heix, mif1) and there is a primary item. ISOBMFF's major brand is the file's "best use"; AVIF
(6.3) notes that "a file that is primarily an image sequence still has at least an image item".

Edit lists (14496-12 8.6.6): none: the media plays once from composition time 0 (a reordered track then has ctts
version 1); one edit, flags 0: the edit plays once; flags 1 ("repeat_edits"): the whole edit list repeats until the
track duration (tkhd) is filled, so a track duration of all 1s (unknown / indefinite) loops forever and one of 3
times the edits plays it 3 times; an empty edit (media_time -1) first: nothing is shown for its duration, then the
media (and with flags 1 the pause comes back before every pass). After the presentation ends a viewer keeps the
last frame.

Choices where the texts at hand say little (HEIF itself and MIAF were not available to read; AVIF and the AV1
binding were):
  - every pict and auxv track has a vmhd, and a ccst in its sample entry: all_ref_pics_intra 1, intra_pred_used 1,
    max_ref_per_pic 0 for all-intra sources, else 0, 1 and an upper bound (AV1: 7 references; HEVC: 15);
  - tkhd flags: colour tracks 3 (enabled, in movie), alpha tracks 1 (enabled) except one case with 3;
  - an alpha track has as many samples as its colour track, at the same composition times (its own timescale
    in one case), and the colour track's edit list; 'prem' is a track reference from the colour track to the
    alpha track, as HEIF's 'prem' item reference goes from the master image to the alpha image;
  - alpha URNs: AVIF's urn:mpeg:mpegB:cicp:systems:auxiliary:alpha for AV1; HEVC tracks use
    urn:mpeg:hevc:2015:auxid:1 (one case the CICP URN);
  - brands: sequence files list msf1 (and hevc / hevx, or avis and av01) and iso8; miaf (and MA1B) only when the
    file has a primary image item, since MIAF files have one; AV1 sample entries have a colr when av1C has no
    configOBUs (the binding requires it);
  - two colour tracks: both pict, the first (in moov, also the lower track_ID) is the one shown.
"""
import hashlib, json, os, shutil, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import heif_mux as HM  # noqa: E402
from heif_mux import box, fullbox, relpath, ROOT  # noqa: E402

B = os.path.join(ROOT, 'build')
V1 = os.path.join(B, 'hevc', 'v1')
REXT = os.path.join(B, 'hevc', 'rext')
D8 = os.path.join(B, 'dav1d_data', '8-bit', 'data')
D10 = os.path.join(B, 'dav1d_data', '10-bit', 'data')
AOM = os.path.join(B, 'aomvec')

SOURCES = {
    'hv8': os.path.join(V1, 'WPP_A_ericsson_MAIN_2', 'WPP_A_ericsson_MAIN_2.bit'),
    'hv8a': os.path.join(V1, 'WPP_B_ericsson_MAIN_2', 'WPP_B_ericsson_MAIN_2.bit'),
    'hv8p': os.path.join(V1, 'WP_A_Toshiba_3', 'WP_A_Toshiba_3.bit'),
    'hv10': os.path.join(V1, 'WPP_A_ericsson_MAIN10_2', 'WPP_A_ericsson_MAIN10_2.bit'),
    'hv10a': os.path.join(V1, 'WPP_B_ericsson_MAIN10_2', 'WPP_B_ericsson_MAIN10_2.bit'),
    'hv10mp4': os.path.join(B, 'testmedia', 'hevc10.mp4'),
    'hv444': os.path.join(REXT, 'CCP_8bit_RExt_QCOM_1', 'CCP_8bit_RExt_QCOM', 'CCP_8bit_RExt_QCOM.bin'),
    'hv444_10': os.path.join(REXT, 'CCP_10bit_RExt_QCOM_1', 'CCP_10bit_RExt_QCOM', 'CCP_10bit_RExt_QCOM.bin'),
    'hv422_10': os.path.join(REXT, 'WPP_AND_TILE_10Bit422Test_HIGH_TP_444_10BIT_RExt_Apple_2',
                             'WPP_AND_TILE_10Bit422Test_HIGH_TP_444_10BIT_RExt_Apple_2.bit'),
    'hvintra': os.path.join(B, 'heifcheck', 'src', 'hevc320x180.mp4'),
    'hvsmall': os.path.join(B, 'heifcheck', 'src', 'hevc160x90.mp4'),
    'a8': os.path.join(D8, '00000548.ivf'),
    'a8a': os.path.join(D8, '00001105.ivf'),
    'a8h': os.path.join(D8, '00000593.ivf'),
    'a10': os.path.join(D10, '00000671.ivf'),
    'a10a': os.path.join(D10, '00000672.ivf'),
    'a444': os.path.join(D8, '00000666.ivf'),
    'a444_10': os.path.join(D10, '00000681.ivf'),
    'a422': os.path.join(D8, '00000661.ivf'),
    'amono': os.path.join(AOM, 'av1-1-b8-24-monochrome.ivf'),
    'aintra': os.path.join(AOM, 'av1-1-b8-02-allintra.ivf'),
}

SEQUENCE_BRANDS = {'avis', 'msf1', 'hevc', 'hevx'}
IMAGE_BRANDS = {'avif', 'heic', 'heix', 'mif1', 'mif2'}
ALPHA_URN = 'urn:mpeg:mpegB:cicp:systems:auxiliary:alpha'
HEVC_ALPHA_URN = 'urn:mpeg:hevc:2015:auxid:1'
ALL_ONES = {0: 0xffffffff, 1: 0xffffffffffffffff}


# ---------------------------------------------------------------- sources
class Source:
    """A source's samples in decode order, each with the source frame (output order index) it shows."""

    def cut(self, n):
        if n is None or n >= len(self.samples):
            return self
        c = Source()
        c.__dict__.update(self.__dict__)
        c.samples, c.sync, c.out_index = self.samples[:n], self.sync[:n], self.out_index[:n]
        c.tids = self.tids[:n] if self.tids else None
        c.intra_only = all(self.intra[:n])
        c.cut_count = n
        return c


def annexb_nals(d):
    """NAL units of an H.265 Annex B byte stream (start codes removed, trailing_zero_8bits dropped)."""
    starts = []
    i = 0
    while True:
        j = d.find(b'\x00\x00\x01', i)
        if j < 0:
            break
        starts.append(j + 3)
        i = j + 3
    out = []
    for k, s in enumerate(starts):
        e = starts[k + 1] - 3 if k + 1 < len(starts) else len(d)
        nal = d[s:e].rstrip(b'\x00')
        if nal:
            out.append(nal)
    return out


def nal_type(n):
    return n[0] >> 1 & 63


def sps_id(nal):
    r = HM.Bits(HM.rbsp(nal[:64]), 2)
    r.u(4)
    max_sub = r.u(3)
    r.u(1)
    HM.hevc_ptl(r, max_sub)
    return r.ue()


def hevc_slice_type(nal, ppss):
    """slice_type of a picture's first slice segment (H.265 7.3.6.1): 0 B, 1 P, 2 I."""
    t = nal_type(nal)
    r = HM.Bits(HM.rbsp(nal[:64]), 2)
    r.u(1)
    if 16 <= t <= 23:
        r.u(1)
    pps = ppss[r.ue()]
    r.u(pps['extra_bits'])
    return r.ue()


def hvcc_record(vps, spss, ppss_nals):
    """HEVCDecoderConfigurationRecord (14496-15 8.3.3.1): profile_tier_level copied from the SPS, every parameter set
    in arrays marked complete, NAL unit lengths of 4 bytes."""
    sps = spss[0]
    r = HM.rbsp(sps)
    info = HM.hevc_sps(sps)
    max_sub, nesting = r[2] >> 1 & 7, r[2] & 1
    rec = bytes([1]) + r[3:15]  # profile space, tier, profile, 32 compatibility flags, 48 constraint flags, level
    rec += bytes([0xf0, 0x00, 0xfc, 0xfc | info['chroma_format_idc'], 0xf8 | (info['bit_depth_luma'] - 8),
                  0xf8 | (info['bit_depth_chroma'] - 8), 0, 0, (max_sub + 1) << 3 | nesting << 2 | 3])
    arrays = [(32, vps), (33, spss), (34, ppss_nals)]
    rec += bytes([len(arrays)])
    for t, nals in arrays:
        rec += bytes([0x80 | t]) + struct.pack('>H', len(nals))
        for n in nals:
            rec += struct.pack('>H', len(n)) + n
    return rec


def lp(nals, size=4):
    return b''.join(len(n).to_bytes(size, 'big') + n for n in nals)


def hevc_finish(s, samples, ls, cfg):
    arrays, _ = HM.hvcc_arrays(cfg)
    sps_nal = next(n for t, ns in arrays if t == 33 for n in ns)
    sps = HM.hevc_sps(sps_nal)
    ppss = dict(HM.hevc_pps(n) for t, ns in arrays if t == 34 for n in ns)
    rank = HM.hevc_output_order(samples, ls, sps, ppss)
    s.codec, s.entry, s.config, s.config_no_obus = 'hevc', b'hvc1', cfg, None
    s.samples, s.length_size = samples, ls
    s.out_index = [rank[i] for i in range(len(samples))]
    s.sync, s.intra, s.tids = [], [], []
    for smp in samples:
        vcl = [n for n in HM.nal_units(smp, ls) if nal_type(n) < 32]
        s.sync.append(all(16 <= nal_type(n) <= 23 for n in vcl))
        s.intra.append(hevc_slice_type(vcl[0], ppss) == 2)
        s.tids.append((vcl[0][1] & 7) - 1)
    s.intra_only = all(s.intra)
    s.width, s.height = sps['width'], sps['height']
    s.disp = (sps['width'], sps['height'])
    s.bit_depth, s.colour = sps['bit_depth_luma'], sps['colour']
    s.chroma = {0: '4:0:0', 1: '4:2:0', 2: '4:2:2', 3: '4:4:4'}[sps['chroma_format_idc']]
    s.profile_idc = cfg[1] & 31
    s.hidden = False
    s.cut_count = None


def load_hevc_annexb(path):
    d = open(path, 'rb').read()
    params = {32: {}, 33: {}, 34: {}}
    aus, pending, cur = [], [], None
    for nal in annexb_nals(d):
        t = nal_type(nal)
        if t in (32, 33, 34):
            key = nal[2] >> 4 if t == 32 else sps_id(nal) if t == 33 else HM.hevc_pps(nal)[0]
            if params[t].setdefault(key, nal) != nal:
                raise ValueError('%s: parameter set %d/%d changes mid-stream (would need hev1)' % (path, t, key))
        if t < 32:
            if nal[2] >> 7:  # first_slice_segment_in_pic_flag: a new access unit
                cur = pending + [nal]
                pending = []
                aus.append(cur)
            else:
                cur.append(nal)
        elif t in (32, 33, 34, 35, 39) or 41 <= t <= 44 or 48 <= t <= 55:
            pending.append(nal)  # these start the next access unit
        elif cur is not None:
            cur.append(nal)
    # parameter sets go to the hvcC; AUDs and filler data are dropped
    samples = [lp([n for n in au if nal_type(n) not in (32, 33, 34, 35, 38)]) for au in aus]
    cfg = hvcc_record([params[32][k] for k in sorted(params[32])], [params[33][k] for k in sorted(params[33])],
                      [params[34][k] for k in sorted(params[34])])
    s = Source()
    s.path, s.kind = path, 'Annex B'
    hevc_finish(s, samples, 4, cfg)
    return s


def load_hevc_mp4(path):
    d = open(path, 'rb').read()
    moov = HM.find(d, 0, len(d), [b'moov'])
    t = next(HM.track(d, s0, e0) for typ, s0, e0 in HM.boxes(d, moov[0], moov[1]) if typ == b'trak')
    if t['codec'] != b'hvc1':
        raise ValueError('%s: not hvc1' % path)
    _, ls = HM.hvcc_arrays(t['config'])
    s = Source()
    s.path, s.kind = path, 'MP4'
    hevc_finish(s, [d[x['off']:x['off'] + x['size']] for x in t['samples']], ls, t['config'])
    return s


def load_av1_ivf(path):
    d = open(path, 'rb').read()
    s = Source()
    s.path, s.kind, s.codec, s.entry = path, 'IVF', 'av1', b'av01'
    s.samples, s.sync, s.intra, s.out_index, s.tids = [], [], [], [], None
    seq = seq_obu = None
    renders = set()
    s.hidden = False
    for i, tu in enumerate(HM.ivf_frames(d)):
        ob = HM.obus(tu)
        keep = []
        sync = None
        intra = True
        frames = 0
        for o in ob:
            if not o['has_size']:
                raise ValueError('%s: an OBU without obu_size' % path)
            if o['type'] == HM.OBU_TEMPORAL_DELIMITER:
                continue
            keep.append(tu[o['start']:o['end']])
            if o['type'] == HM.OBU_SEQUENCE_HEADER:
                this = tu[o['start']:o['end']]
                if seq_obu is not None and this != seq_obu:
                    raise ValueError('%s: sequence headers differ (AVIF 3 wants them identical)' % path)
                seq_obu = this
                seq = HM.av1_sequence_header(tu[o['payload']:o['end']])
                if sync is None:
                    sync = 'seq'
            if o['type'] in (HM.OBU_FRAME, HM.OBU_FRAME_HEADER):
                fh = HM.av1_frame_header(tu[o['payload']:o['end']], seq, o['tid'], o['sid'])
                frames += 1
                if sync in (None, 'seq'):  # the first frame header of the temporal unit
                    sync = sync == 'seq' and not fh['show_existing_frame'] and fh['frame_type'] == HM.KEY_FRAME \
                        and fh['show_frame']
                if fh['show_existing_frame']:
                    s.hidden = True
                    continue
                if fh['frame_type'] not in (HM.KEY_FRAME, HM.INTRA_ONLY_FRAME):
                    intra = False
                if not fh['show_frame']:
                    s.hidden = True
                if fh['frame_type'] == HM.KEY_FRAME and fh['show_frame']:
                    renders.add(tuple(fh['render_size']))
        s.samples.append(b''.join(keep))
        s.sync.append(bool(sync))
        s.intra.append(intra)
        s.out_index.append(i)
    s.seq, s.seq_obu = seq, seq_obu
    s.config = HM.av1c_record(seq, seq_obu)
    s.config_no_obus = HM.av1c_record(seq, None)
    s.width, s.height = seq['max_frame_width'], seq['max_frame_height']
    if len(renders) != 1:
        raise ValueError('%s: render sizes %s' % (path, renders))
    s.disp = renders.pop()
    s.bit_depth, s.colour = seq['bit_depth'], seq['colour']
    s.chroma = '4:0:0' if seq['mono_chrome'] else {(1, 1): '4:2:0', (1, 0): '4:2:2', (0, 0): '4:4:4'}[
        (seq['subsampling_x'], seq['subsampling_y'])]
    s.intra_only = all(s.intra)
    s.cut_count = None
    return s


_loaded = {}


def source(key, count=None):
    path = SOURCES.get(key, key)
    if path not in _loaded:
        d = open(path, 'rb').read(4)
        _loaded[path] = load_av1_ivf(path) if d == b'DKIF' else load_hevc_mp4(path) if path.lower().endswith(
            '.mp4') else load_hevc_annexb(path)
    return _loaded[path].cut(count)


def cmd_info(path, n=None):
    s = source(path, n)
    print('%s: %s %s, %dx%d (shown %dx%d), %d-bit %s, %d samples, colour %s, config %s' % (
        relpath(s.path), s.kind, s.codec, s.width, s.height, s.disp[0], s.disp[1], s.bit_depth, s.chroma,
        len(s.samples), s.colour, s.config.hex()))
    for i, smp in enumerate(s.samples):
        print('  sample %3d: frame %3d %s%s %6d bytes' % (i, s.out_index[i], 'sync' if s.sync[i] else '    ',
                                                         ' intra' if s.intra[i] else '      ', len(smp)))
    return 0


# ---------------------------------------------------------------- boxes
MATRIX = struct.pack('>9i', 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)


def mvhd(version, timescale, duration, next_id):
    t = struct.pack('>QQIQ', 0, 0, timescale, duration) if version else struct.pack('>IIII', 0, 0, timescale, duration)
    return fullbox(b'mvhd', version, 0, t, struct.pack('>IH', 0x10000, 0x100), b'\0' * 10, MATRIX, b'\0' * 24,
                   struct.pack('>I', next_id))


def tkhd(version, flags, track_id, duration, alt_group, w, h):
    t = struct.pack('>QQIIQ', 0, 0, track_id, 0, duration) if version else struct.pack('>IIIII', 0, 0, track_id, 0,
                                                                                       duration)
    return fullbox(b'tkhd', version, flags, t, b'\0' * 8, struct.pack('>hhhH', 0, alt_group, 0, 0), MATRIX,
                   struct.pack('>II', w << 16, h << 16))


def mdhd(version, timescale, duration):
    lang = (ord('u') - 0x60) << 10 | (ord('n') - 0x60) << 5 | (ord('d') - 0x60)
    t = struct.pack('>QQIQ', 0, 0, timescale, duration) if version else struct.pack('>IIII', 0, 0, timescale, duration)
    return fullbox(b'mdhd', version, 0, t, struct.pack('>HH', lang, 0))


def hdlr(handler, name):
    return fullbox(b'hdlr', 0, 0, b'\0' * 4, handler, b'\0' * 12, name.encode() + b'\0')


def elst(version, flags, entries):
    fmt = '>Qqhh' if version else '>Iihh'
    return fullbox(b'elst', version, flags, struct.pack('>I', len(entries)),
                   *[struct.pack(fmt, dur, mt, 1, 0) for dur, mt in entries])


def visual_entry(typ, w, h, compressor, children):
    name = compressor.encode()
    return box(typ, b'\0' * 6, struct.pack('>H', 1), b'\0' * 16,
               struct.pack('>HHIIIH', w, h, 0x00480000, 0x00480000, 0, 1),
               bytes([len(name)]) + name + b'\0' * (31 - len(name)), struct.pack('>Hh', 0x18, -1), *children)


def ccst(all_ref_pics_intra, intra_pred_used, max_ref_per_pic):
    return fullbox(b'ccst', 0, 0, struct.pack('>I', all_ref_pics_intra << 31 | intra_pred_used << 30 |
                                              max_ref_per_pic << 26))


def runs(values):
    """[count, value] runs (stts, ctts entries)."""
    out = []
    for v in values:
        if out and out[-1][1] == v:
            out[-1][0] += 1
        else:
            out.append([1, v])
    return out


# ---------------------------------------------------------------- tracks
def filler_pad(samples, tids):
    """Every sample padded with a filler data NAL unit (H.265 7.3.2.8, type 38, after the picture's VCL NAL units)
    to one size, so stsz can give a single sample_size."""
    target = max(len(x) for x in samples) + 8
    out = []
    for smp, tid in zip(samples, tids):
        k = target - len(smp) - 4 - 3
        nal = bytes([38 << 1, tid + 1]) + b'\xff' * k + b'\x80'
        out.append(smp + struct.pack('>I', len(nal)) + nal)
    return out


class Track:
    pass


def durations_list(n, base, special):
    d = [base] * n
    for k, v in (special or {}).items():
        d[k if k >= 0 else n + k] = v
    return d


def build_track(spec, src, movie_ts, D=None, colour_track=None):
    """Sample tables for one track. D: duration of each shown frame (media timescale) when the track takes its
    timing from another (an alpha track from its colour track)."""
    t = Track()
    t.spec, t.src, t.role = spec, src, spec['role']
    t.id = spec['id']
    t.handler = b'auxv' if t.role == 'alpha' else b'pict'
    samples = list(src.samples)
    if spec.get('pad'):
        samples = filler_pad(samples, src.tids)
    t.samples = samples
    n = len(samples)
    t.ts = spec['timescale']
    if D is None:
        D = durations_list(n, spec['dur'][0], spec['dur'][1] if len(spec['dur']) > 1 else None)
    if len(D) != n:
        raise ValueError('track %d: %d durations for %d samples' % (t.id, len(D), n))
    t.D = D
    order = sorted(range(n), key=lambda i: src.out_index[i])  # presentation order: sample numbers
    pos = {i: k for k, i in enumerate(order)}
    t.order, t.frames = order, [src.out_index[i] for i in order]
    S = [0]
    for x in D:
        S.append(S[-1] + x)
    t.media_duration = S[n]
    reorder = any(pos[i] != i for i in range(n))
    mode = spec.get('ctts', 'v1') if reorder else None
    if t.src.codec == 'av1' and mode:
        raise ValueError('AV1 tracks have no ctts')
    t.ctts = mode
    t.delay = max(S[i] - S[pos[i]] for i in range(n)) if mode == 'v0' else 0
    t.dts = S[:n]
    t.cts = [S[pos[i]] + t.delay for i in range(n)]
    t.stts = list(D)
    t.offsets = [c - d for c, d in zip(t.cts, t.dts)]
    # sync samples
    t.sync = list(src.sync)
    stss = spec.get('stss', 'auto')
    if stss == 'auto':
        t.stss = None if all(t.sync) else [i + 1 for i in range(n) if t.sync[i]]
    elif stss == 'explicit':
        t.stss = [i + 1 for i in range(n) if t.sync[i]]
    else:
        raise ValueError(stss)
    # chunks
    pattern = spec.get('chunks', [n])
    t.chunks = []
    k = 0
    while sum(t.chunks) < n:
        t.chunks.append(min(pattern[k % len(pattern)], n - sum(t.chunks)))
        k += 1
    t.stsc = []
    for c, spc in enumerate(t.chunks):
        if not t.stsc or t.stsc[-1][1] != spc:
            t.stsc.append((c + 1, spc, 1))
    t.stsz = spec.get('stsz', 'per_sample')
    if t.stsz == 'constant' and len(set(len(x) for x in samples)) != 1:
        raise ValueError('track %d: samples of different sizes for a constant stsz' % t.id)
    if t.stsz == 'stz2_16' and max(len(x) for x in samples) >= 65536:
        raise ValueError('track %d: samples too large for stz2 with 16-bit fields' % t.id)
    t.co = spec.get('offsets', 'stco')
    t.version = spec.get('version', 0)
    # edits: ('empty', movie units) / ('media',) for the whole media from its first composition time
    t.edits = None
    t.edit_flags = spec.get('edit_flags', 0)
    t.edit_version = spec.get('edit_version', t.version)
    if spec.get('edits'):
        t.edits = []
        for e in spec['edits']:
            if e[0] == 'empty':
                t.edits.append((e[1], -1))
            else:
                md = t.media_duration * movie_ts
                if md % t.ts:
                    raise ValueError('track %d: media duration not a whole number of movie units' % t.id)
                t.edits.append((md // t.ts, t.delay))
    elif t.delay:
        raise ValueError('track %d: ctts version 0 with a delay needs an edit list' % t.id)
    edit_total = sum(d for d, _ in t.edits) if t.edits else None
    loops = spec.get('loops')
    if loops == 'forever':
        t.track_duration = ALL_ONES[t.version]
    elif loops:
        t.track_duration = loops * edit_total
    elif t.edits:
        t.track_duration = edit_total
    else:
        md = t.media_duration * movie_ts
        if md % t.ts:
            raise ValueError('track %d: media duration not a whole number of movie units' % t.id)
        t.track_duration = md // t.ts
    if loops and t.edit_flags != 1:
        raise ValueError('loops need edit flags 1')
    # sample entry
    cfg = src.config if spec.get('config_obus', True) else src.config_no_obus
    t.config = cfg
    t.colr = spec.get('colr')
    kids = [box(b'hvcC' if src.codec == 'hevc' else b'av1C', cfg)]
    if t.colr:
        kids.append(HM.p_colr(t.colr))
    t.ccst = None
    if spec.get('ccst', True):
        t.ccst = (1, 1, 0) if src.intra_only else (0, 1, 15 if src.codec == 'hevc' else 7)
        kids.append(ccst(*t.ccst))
    t.urn = None
    if t.role == 'alpha':
        t.urn = spec.get('urn', ALPHA_URN if src.codec == 'av1' else HEVC_ALPHA_URN)
        kids.append(fullbox(b'auxi', 0, 0, t.urn.encode() + b'\0'))
    t.entry = visual_entry(src.entry, src.width, src.height, 'HEVC Coding' if src.codec == 'hevc' else 'AOM Coding',
                           kids)
    t.flags = spec.get('flags', 1 if t.role == 'alpha' else 3)
    t.alt_group = spec.get('alt_group', 0)
    t.tref = []
    if t.role == 'alpha':
        t.tref.append((b'auxl', [colour_track.id]))
    return t


def stbl(t, chunk_offsets, broken):
    n = len(t.samples)
    sizes = [len(x) for x in t.samples]
    parts = [fullbox(b'stsd', 0, 0, struct.pack('>I', 1), t.entry)]
    rs = runs(t.stts)
    parts.append(fullbox(b'stts', 0, 0, struct.pack('>I', len(rs)), *[struct.pack('>II', c, v) for c, v in rs]))
    if t.ctts:
        rs = runs(t.offsets)
        v = 1 if t.ctts == 'v1' else 0
        parts.append(fullbox(b'ctts', v, 0, struct.pack('>I', len(rs)),
                             *[struct.pack('>Ii' if v else '>II', c, o) for c, o in rs]))
    if t.stss is not None:
        parts.append(fullbox(b'stss', 0, 0, struct.pack('>I', len(t.stss)), *[struct.pack('>I', x) for x in t.stss]))
    parts.append(fullbox(b'stsc', 0, 0, struct.pack('>I', len(t.stsc)), *[struct.pack('>III', *e) for e in t.stsc]))
    listed = sizes[:-2] if broken == 'stsz_short' else sizes
    if t.stsz == 'constant':
        parts.append(fullbox(b'stsz', 0, 0, struct.pack('>II', sizes[0], len(listed))))
    elif t.stsz == 'stz2_16':
        parts.append(fullbox(b'stz2', 0, 0, b'\0\0\0', bytes([16]), struct.pack('>I', len(listed)),
                             *[struct.pack('>H', x) for x in listed]))
    else:
        parts.append(fullbox(b'stsz', 0, 0, struct.pack('>II', 0, len(listed)), *[struct.pack('>I', x) for x in listed]))
    if t.co == 'co64':
        parts.append(fullbox(b'co64', 0, 0, struct.pack('>I', len(chunk_offsets)),
                             *[struct.pack('>Q', x) for x in chunk_offsets]))
    else:
        parts.append(fullbox(b'stco', 0, 0, struct.pack('>I', len(chunk_offsets)),
                             *[struct.pack('>I', x) for x in chunk_offsets]))
    return box(b'stbl', *parts)


def trak(t, chunk_offsets, broken):
    parts = [tkhd(t.version, t.flags, t.id, t.track_duration, t.alt_group, t.src.disp[0], t.src.disp[1])]
    if t.tref:
        parts.append(box(b'tref', *[box(typ, *[struct.pack('>I', x) for x in ids]) for typ, ids in t.tref]))
    if t.edits:
        parts.append(box(b'edts', elst(t.edit_version, t.edit_flags, t.edits)))
    minf = box(b'minf', fullbox(b'vmhd', 0, 1, b'\0' * 8),
               box(b'dinf', fullbox(b'dref', 0, 0, struct.pack('>I', 1), fullbox(b'url ', 0, 1))),
               stbl(t, chunk_offsets, broken))
    parts.append(box(b'mdia', mdhd(t.version, t.ts, t.media_duration),
                     hdlr(t.handler, 'GVG heifseq_mux ' + ('alpha' if t.role == 'alpha' else 'pictures')), minf))
    return box(b'trak', *parts)


def meta_box(items, refs):
    """A primary image item (and an alpha item) whose data is already in the file: iloc version 0, file offsets.
    items: [(id, type, hidden, offset, length, props)], props [(box, essential)]."""
    iloc = bytearray(bytes([0x44, 0x00]) + struct.pack('>H', len(items)))
    for iid, _, _, off, ln, _ in items:
        iloc += struct.pack('>HHHII', iid, 0, 1, off, ln)
    ipco, ipma = [], bytearray(struct.pack('>I', len(items)))
    for iid, _, _, _, _, props in items:
        ipma += struct.pack('>HB', iid, len(props))
        for p, essential in props:
            if p not in ipco:
                ipco.append(p)
            ipma.append(essential << 7 | ipco.index(p) + 1)
    parts = [hdlr(b'pict', 'GVG heifseq_mux still'), fullbox(b'pitm', 0, 0, struct.pack('>H', items[0][0])),
             fullbox(b'iloc', 0, 0, bytes(iloc)),
             fullbox(b'iinf', 0, 0, struct.pack('>H', len(items)),
                     *[fullbox(b'infe', 2, 1 if hid else 0, struct.pack('>HH', iid, 0), typ, b'\0')
                       for iid, typ, hid, _, _, _ in items])]
    if refs:
        parts.append(fullbox(b'iref', 0, 0, *[box(typ, struct.pack('>HH', f, len(to)),
                                                  *[struct.pack('>H', x) for x in to]) for typ, f, to in refs]))
    parts.append(box(b'iprp', box(b'ipco', *ipco), fullbox(b'ipma', 0, 0, bytes(ipma))))
    return fullbox(b'meta', 0, 0, *parts)


def item_props(t, alpha=False):
    s = t.src
    props = [(box(b'hvcC' if s.codec == 'hevc' else b'av1C', t.config), 1), (HM.p_ispe(s.width, s.height), 0),
             (HM.p_pixi([s.bit_depth] * (1 if s.chroma == '4:0:0' else 3)), 0)]
    if t.colr and not alpha:
        props.append((HM.p_colr(t.colr), 0))
    if alpha:
        props.append((fullbox(b'auxC', 0, 0, t.urn.encode() + b'\0'), 0))
    return props


# ---------------------------------------------------------------- files
def write_case(spec, outdir):
    name = spec['name']
    ext = '.avif' if spec['codec'] == 'av1' else '.heic'
    path = os.path.join(outdir, name + ext)
    broken = spec.get('broken')
    tspecs = spec['tracks']
    by_role = {}
    movie_ts = spec.get('movie_ts') or next(ts['timescale'] for ts in tspecs if ts['role'] == 'colour')
    colour_spec = next(ts for ts in tspecs if ts['role'] == 'colour')
    tracks = {}
    # the colour track first (the alpha track takes its timing from it)
    order = sorted(tspecs, key=lambda ts: ts['role'] == 'alpha')
    for ts in order:
        src = source(ts['src'], ts.get('count'))
        if ts['role'] == 'alpha':
            c = tracks['colour']
            D = c.D
            ts = dict(ts)
            ts.setdefault('timescale', c.ts)
            if ts['timescale'] != c.ts:
                D = []
                for x in c.D:
                    if x * ts['timescale'] % c.ts:
                        raise ValueError('%s: alpha durations not exact' % name)
                    D.append(x * ts['timescale'] // c.ts)
            if broken == 'alpha_short':
                D = D[:len(src.samples)]
            for k in ('edits', 'edit_flags', 'edit_version', 'loops', 'version'):
                if k in colour_spec and k not in ts:
                    ts[k] = colour_spec[k]
            t = build_track(ts, src, movie_ts, D, c)
            if (src.width, src.height) != (c.src.width, c.src.height):
                raise ValueError('%s: alpha %dx%d, colour %dx%d' % (name, src.width, src.height, c.src.width,
                                                                    c.src.height))
        else:
            t = build_track(ts, src, movie_ts)
        tracks[ts['role']] = t
        by_role[ts['role']] = t
    moov_order = [tracks[ts['role']] for ts in tspecs]
    if spec.get('prem'):
        tracks['colour'].tref.append((b'prem', [tracks['alpha'].id]))
    # mdat: chunk by chunk, the tracks interleaved in moov order (or one track after the other)
    pieces = []  # (track or None, chunk index or item, bytes)
    still = spec.get('still')
    if still is not None:
        still = dict(still, item=True)  # never an empty (false) dict
    copies = []
    if still and still.get('copy'):
        copies.append(('colour', tracks['colour'].samples[0]))
        if still.get('alpha'):
            copies.append(('alpha', tracks['alpha'].samples[0]))
    for role, data in copies:
        pieces.append((None, role, data))
    mdat_order = moov_order if not spec.get('mdat_alpha_first') else sorted(moov_order, key=lambda t: t.role != 'alpha')
    if spec.get('interleave', True):
        for j in range(max(len(t.chunks) for t in moov_order)):
            for t in mdat_order:
                if j < len(t.chunks):
                    pieces.append((t, j, None))
    else:
        for t in mdat_order:
            for j in range(len(t.chunks)):
                pieces.append((t, j, None))
    payload = bytearray()
    rel = {t.id: [None] * len(t.chunks) for t in moov_order}
    copy_rel = {}
    first = {t.id: [sum(t.chunks[:j]) for j in range(len(t.chunks))] for t in moov_order}
    for t, j, data in pieces:
        if t is None:
            copy_rel[j] = len(payload)
            payload += data
            continue
        rel[t.id][j] = len(payload)
        for i in range(first[t.id][j], first[t.id][j] + t.chunks[j]):
            payload += t.samples[i]
    mdat = struct.pack('>I4s', 8 + len(payload), b'mdat') + bytes(payload)
    major, compat = spec['major'], spec['compat']
    ftyp = box(b'ftyp', major.encode(), b'\0\0\0\0', *[c.encode() for c in compat])

    def sample_abs(t, i, mdat_start):
        j = next(j for j in range(len(t.chunks)) if first[t.id][j] <= i < first[t.id][j] + t.chunks[j])
        return mdat_start + 8 + rel[t.id][j] + sum(len(t.samples[k]) for k in range(first[t.id][j], i))

    def build(mdat_start, total):
        items, refs = [], []
        if still:
            c = tracks['colour']
            off = mdat_start + 8 + copy_rel['colour'] if still.get('copy') else sample_abs(c, 0, mdat_start)
            items.append((1, c.src.entry, False, off, len(c.samples[0]), item_props(c)))
            if still.get('alpha'):
                a = tracks['alpha']
                off = mdat_start + 8 + copy_rel['alpha'] if still.get('copy') else sample_abs(a, 0, mdat_start)
                items.append((2, a.src.entry, True, off, len(a.samples[0]), item_props(a, alpha=True)))
                refs.append((b'auxl', 2, [1]))
        meta = meta_box(items, refs) if still else b''
        traks = []
        for t in moov_order:
            offs = [mdat_start + 8 + r for r in rel[t.id]]
            if broken == 'offset_past_end' and t.role == 'colour':
                offs[-1] = total + 4096
            traks.append(trak(t, offs, broken if t.role == 'colour' else None))
        durs = [t.track_duration for t in moov_order]
        mv = spec.get('mvhd_version', 0)
        mdur = ALL_ONES[mv] if any(d == ALL_ONES[t.version] for d, t in zip(durs, moov_order)) else max(durs)
        moov = box(b'moov', mvhd(mv, movie_ts, mdur, max(t.id for t in moov_order) + 1), *traks)
        return meta, moov

    meta0, moov0 = build(0, 0)
    head = len(ftyp) + len(meta0)
    mdat_first = spec.get('mdat_first', False)
    mdat_start = head if mdat_first else head + len(moov0)
    total = head + len(moov0) + len(mdat)
    meta, moov = build(mdat_start, total)
    assert len(meta) == len(meta0) and len(moov) == len(moov0)
    layout = ['ftyp'] + (['meta'] if still else []) + (['mdat', 'moov'] if mdat_first else ['moov', 'mdat'])
    data = ftyp + meta + (mdat + moov if mdat_first else moov + mdat)
    assert len(data) == total
    open(path, 'wb').write(data)
    return describe(spec, name + ext, tracks, moov_order, movie_ts, layout, len(data), still, by_role)


def track_desc(t, moov_index):
    s = t.src
    return {
        'role': t.role, 'track_ID': t.id, 'moov_index': moov_index, 'handler': t.handler.decode(),
        'tkhd': {'version': t.version, 'flags': t.flags, 'duration': t.track_duration, 'alternate_group': t.alt_group,
                 'width': s.disp[0], 'height': s.disp[1]},
        'mdhd': {'version': t.version, 'timescale': t.ts, 'duration': t.media_duration},
        'tref': {typ.decode(): ids for typ, ids in t.tref},
        'sample_entry': {'type': s.entry.decode(), 'width': s.width, 'height': s.height,
                         'config': t.config.hex(), 'config_obus': s.codec == 'av1' and len(t.config) > 4,
                         'colr': colr_desc(t.colr), 'ccst': None if t.ccst is None else dict(zip(
                             ('all_ref_pics_intra', 'intra_pred_used', 'max_ref_per_pic'), t.ccst)),
                         'auxi': t.urn},
        'codec': s.codec, 'src': relpath(s.path), 'source_kind': s.kind, 'cut': s.cut_count,
        'bit_depth': s.bit_depth, 'chroma': s.chroma, 'bitstream_colour': s.colour,
        'sample_count': len(t.samples), 'sample_sizes': [len(x) for x in t.samples],
        'samples_md5': hashlib.md5(b''.join(t.samples)).hexdigest(),
        'samples': [s.out_index[i] for i in range(len(t.samples))], 'frames': t.frames,
        'sync': [i + 1 for i in range(len(t.samples)) if t.sync[i]], 'stss': t.stss,
        'stts': t.stts, 'ctts': None if not t.ctts else {'version': 1 if t.ctts == 'v1' else 0, 'offsets': t.offsets},
        'composition_delay': t.delay, 'durations': t.D, 'durations_ms': [round(1000 * x / t.ts) for x in t.D],
        'chunks': t.chunks, 'stsc': t.stsc, 'stsz': t.stsz, 'chunk_offsets': t.co,
        'edits': None if not t.edits else {'version': t.edit_version, 'flags': t.edit_flags,
                                           'entries': [{'segment_duration': d, 'media_time': m} for d, m in t.edits]},
        'filler_padded': bool(t.spec.get('pad')),
    }


def colr_desc(c):
    if not c:
        return None
    return {'colour_type': 'nclx', 'primaries': c['primaries'], 'transfer': c['transfer'], 'matrix': c['matrix'],
            'full_range': c['full_range']}


def shows_rule(major, has_primary):
    if major in SEQUENCE_BRANDS or not has_primary:
        return 'animation'
    return 'still' if major in IMAGE_BRANDS else 'animation'


def describe(spec, file, tracks, moov_order, movie_ts, layout, size, still, by_role):
    c = tracks['colour']
    a = tracks.get('alpha')
    tds = [track_desc(t, k) for k, t in enumerate(moov_order)]
    shows = shows_rule(spec['major'], bool(still))
    feats = list(spec.get('features', []))

    def f(x):
        if x not in feats:
            feats.append(x)
    f('avis' if c.src.codec == 'av1' else 'hevc')
    f('%d-bit' % c.src.bit_depth)
    f(c.src.chroma)
    f('major ' + spec['major'])
    f('meta primary item (still)' if still else 'moov only')
    if still and still.get('copy'):
        f('still item data copied')
    elif still:
        f('still item data shared with sample 1')
    f(layout[-1] == 'mdat' and 'mdat after moov' or 'mdat before moov')
    for t in moov_order:
        r = {'alpha': 'alpha ', 'colour2': 'second track: '}.get(t.role, '')
        if t.ctts:
            f(r + 'ctts version %s (reordered pictures)' % t.ctts[1])
        f(r + ('no stss (all sync)' if t.stss is None else 'stss %s' % ('(every sample listed)' if all(t.sync)
                                                                            else 'with %d of %d' % (len(t.stss), len(t.samples)))))
        if len(t.stsc) > 1:
            f(r + 'stsc %d entries' % len(t.stsc))
        f(r + {'per_sample': 'stsz per sample', 'constant': 'stsz constant size', 'stz2_16': 'stz2 16-bit'}[t.stsz])
        f(r + t.co)
        f(r + 'mdhd timescale %d' % t.ts)
        if t.version:
            f(r + 'tkhd/mdhd version 1')
        if t.edits:
            f(r + 'elst flags %d%s' % (t.edit_flags, ', empty edit first' if t.edits[0][1] == -1 else ''))
        if t.colr:
            f(r + 'colr nclx')
        if t.ccst is None:
            f(r + 'no ccst')
        if t.src.codec == 'av1':
            f(r + ('av1C with configOBUs' if len(t.config) > 4 else 'av1C without configOBUs'))
        if t.src.hidden:
            f(r + 'hidden frames / show_existing_frame')
    if spec.get('mvhd_version'):
        f('mvhd version 1')
    if movie_ts != c.ts:
        f('movie timescale %d' % movie_ts)
    if a:
        f('alpha track %s the colour track' % ('before' if moov_order.index(a) < moov_order.index(c) else 'after'))
        f('auxi ' + a.urn)
    if spec.get('prem'):
        f('prem')
    if 'colour2' in tracks:
        f('two colour tracks')
    if len(set(c.D)) > 1:
        f('varied durations')
    loops = c.spec.get('loops')
    delay = sum(d for d, m in c.edits if m == -1) * 1000 / movie_ts if c.edits else 0
    delay_ms = int(delay) if delay == int(delay) else delay
    if c.edits and c.edit_flags == 1:
        loop = 'forever' if loops == 'forever' else loops or 1
    else:
        loop = 1
    viewer = []
    if shows == 'still':
        viewer.append('show the primary item (source frame %d) as a still picture%s' % (
            c.frames[0], ', with the alpha item' if still.get('alpha') else ''))
    else:
        if delay_ms:
            viewer.append('show nothing for %g ms (empty edit), then' % delay_ms)
        viewer.append('play the %d frames' % len(c.frames))
        if a:
            viewer.append('with the alpha track\'s luma as their alpha%s,' % (
                ' (the colour premultiplied by it)' if spec.get('prem') else ''))
        viewer.append({1: 'once, then keep the last frame', 'forever': 'and loop forever'}.get(
            loop, '%s times, then keep the last frame' % loop))
        if delay_ms and loop != 1:
            viewer.append('(the pause comes back before every pass)')
        if 'colour2' in tracks:
            viewer.append('(the first pict track; the second one is not shown)')
    out = {
        'file': file, 'codec': c.src.codec, 'width': c.src.disp[0], 'height': c.src.disp[1],
        'colour': {'src': relpath(c.src.path), 'frames': c.frames, 'samples': tds[moov_order.index(c)]['samples']},
        'alpha': None if not a else {'src': relpath(a.src.path), 'frames': a.frames,
                                     'samples': tds[moov_order.index(a)]['samples']},
        'premultiplied': bool(spec.get('prem')), 'durations_ms': [round(1000 * x / c.ts) for x in c.D],
        'shows': shows, 'still': c.frames[0] if still else None, 'colr': colr_desc(c.colr),
        'features': feats, 'why': spec['why'], 'viewer': ' '.join(viewer),
        'brands': {'major': spec['major'], 'compatible': spec['compat']},
        'presentation': {'start_delay_ms': delay_ms, 'loops': loop,
                         'movie_timescale': movie_ts, 'mvhd_version': spec.get('mvhd_version', 0)},
        'edits': tds[moov_order.index(c)]['edits'],
        'still_item': None if not still else {
            'item_ID': 1, 'type': c.src.entry.decode(), 'frame': c.frames[0], 'sample': 1,
            'data': 'a copy in mdat' if still.get('copy') else 'the bytes of the colour track\'s sample 1',
            'alpha_item': {'item_ID': 2, 'frame': a.frames[0], 'aux_type': a.urn} if still.get('alpha') else None},
        'tracks': tds, 'layout': layout, 'bytes': size,
    }
    if spec.get('broken'):
        out['broken'] = spec['broken']
        out['defect'] = spec['defect']
        out['expected'] = spec['expected']
        out['viewer'] = spec['expected']
    return out


# ---------------------------------------------------------------- the suite
def T(role, src, tid, **kw):
    d = {'role': role, 'src': src, 'id': tid}
    d.update(kw)
    return d


def colr(p, t, m, f):
    return {'primaries': p, 'transfer': t, 'matrix': m, 'full_range': f}


AVIS = ['avis', 'msf1', 'iso8', 'av01']
AVIS_STILL = ['avis', 'avif', 'mif1', 'msf1', 'miaf', 'iso8', 'av01']
MSF1 = ['msf1', 'hevc', 'iso8']
MSF1_STILL = ['msf1', 'hevc', 'mif1', 'heic', 'miaf', 'iso8']
HEVX = ['msf1', 'hevx', 'iso8']


def suite_specs():
    S = []

    def add(name, codec, major, compat, tracks, why, **kw):
        d = {'name': name, 'codec': codec, 'major': major, 'compat': compat, 'tracks': tracks, 'why': why}
        d.update(kw)
        S.append(d)

    # ---- AVIF sequences
    add('as_basic', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, timescale=1000, dur=(40,), chunks=[5])],
        'plain AV1 image sequence: av1C with configOBUs, two key frames (stss), 3 chunks of 5, moov then mdat')
    add('as_no_config_obus', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, timescale=90000, dur=(3600,), chunks=[1], config_obus=False, colr=colr(1, 13, 6, 0))],
        'av1C without configOBUs (sequence headers only in the sync samples) and the colr the binding then '
        'requires; one sample per chunk; mdat before moov', mdat_first=True)
    add('as_still_avis', 'av1', 'avis', AVIS_STILL + ['MA1B'],
        [T('colour', 'a8', 1, timescale=1000, dur=(40,), chunks=[4])],
        'a primary image item (frame 0, sharing sample 1\'s bytes) and the sequence; major avis: the animation',
        still={})
    add('as_still_avif', 'av1', 'avif', AVIS_STILL + ['MA1B'],
        [T('colour', 'a8', 1, timescale=1000, dur=(40,), chunks=[4])],
        'the same with major brand avif: the still; the item\'s data a copy of sample 1', still={'copy': True})
    add('as_hidden_frames', 'av1', 'avis', AVIS,
        [T('colour', 'a8h', 1, timescale=1000, dur=(100, {3: 1, 7: 3000}), chunks=[3, 1, 4, 2])],
        'temporal units with hidden frames and show_existing_frame; a 1 ms and a 3 s frame; 4 chunks of 3, 1, 4, 2 '
        'samples (stsc with 4 entries)')
    add('as_10bit_v1', 'av1', 'avis', AVIS,
        [T('colour', 'a10', 1, timescale=30, dur=(1, {4: 60}), version=1, chunks=[2, 3])],
        '10-bit 4:2:0; mvhd, tkhd and mdhd version 1; mdhd timescale 30 (each frame 1 tick, one of 60), movie '
        'timescale 600', mvhd_version=1, movie_ts=600)
    add('as_444_stz2', 'av1', 'avis', AVIS,
        [T('colour', 'a444', 1, timescale=1000, dur=(50,), stsz='stz2_16', chunks=[10])],
        '8-bit 4:4:4 (profile 1) with sample sizes in a stz2 of 16-bit fields')
    add('as_444_10bit_co64', 'av1', 'avis', AVIS,
        [T('colour', 'a444_10', 1, timescale=24000, dur=(1001,), offsets='co64', chunks=[3])],
        '10-bit 4:4:4 with 64-bit chunk offsets (co64), 23.976 frames a second')
    add('as_422', 'av1', 'avis', AVIS,
        [T('colour', 'a422', 1, timescale=1000, dur=(80,), stss='explicit', chunks=[5])],
        '8-bit 4:2:2 (profile 2); stss present though only sample 1 is sync')
    add('as_mono', 'av1', 'avis', AVIS,
        [T('colour', 'amono', 1, timescale=1000, dur=(60,), chunks=[2])],
        'a monochrome colour track (320x180) with hidden frames')
    add('as_allintra_loop', 'av1', 'avis', AVIS,
        [T('colour', 'aintra', 1, count=8, timescale=1000, dur=(125,), edits=[('media',)], edit_flags=1,
           loops='forever', chunks=[1, 2])],
        'all key frames (every sample sync, no stss); one edit with flags 1 and a track duration of all 1s: '
        'loops forever')
    add('as_edit_once', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, timescale=1000, dur=(40, {-1: 1000}), edits=[('media',)], edit_flags=0, chunks=[8])],
        'one edit covering the track, flags 0: plays once and stops on the last frame (shown 1 s)')
    add('as_edit_empty', 'av1', 'avis', AVIS,
        [T('colour', 'a8h', 1, timescale=1000, dur=(100,), edits=[('empty', 500), ('media',)], edit_flags=0)],
        'an empty edit (media_time -1, 500 ms) before the media: nothing for half a second, then the frames once')
    add('as_alpha', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, count=5, timescale=1000, dur=(100,), chunks=[2]),
         T('alpha', 'a8a', 2, chunks=[2])],
        'alpha auxiliary track (auxv, auxi with the alpha URN, tref auxl) after the colour track, monochrome (but '
        'color_range 0: AVIF 4.1 wants 1), chunks interleaved')
    add('as_alpha_first', 'av1', 'avis', AVIS,
        [T('alpha', 'a8a', 2, timescale=1000, chunks=[5]),
         T('colour', 'a8', 1, count=5, timescale=90000, dur=(9000, {2: 90}), chunks=[5])],
        'the alpha track before the colour track in moov (and in mdat), with its own timescale (1000 against '
        '90000); mdat before moov', mdat_first=True, mdat_alpha_first=True)
    add('as_alpha_prem', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, count=5, timescale=1000, dur=(100,), chunks=[1]),
         T('alpha', 'a8a', 2, chunks=[1])],
        'alpha with a prem track reference from the colour track to the alpha track: premultiplied colour',
        prem=True)
    add('as_alpha_10bit', 'av1', 'avis', AVIS,
        [T('colour', 'a10', 1, timescale=1000, dur=(70,), chunks=[4]),
         T('alpha', 'a10a', 2, chunks=[4], flags=3)],
        '10-bit alpha (the luma of a 4:2:0 picture: AVIF wants monochrome); the alpha tkhd says in_movie '
        '(flags 3) yet it is still alpha (handler auxv)')
    add('as_alpha_still_avif', 'av1', 'avif', AVIS_STILL,
        [T('colour', 'a8', 1, count=5, timescale=1000, dur=(100,), chunks=[5]),
         T('alpha', 'a8a', 2, chunks=[5])],
        'primary item and alpha item (auxl iref) as well as both tracks; major avif: the still with alpha',
        still={'alpha': True})
    add('as_alpha_still_avis', 'av1', 'avis', AVIS_STILL,
        [T('colour', 'a8', 1, count=5, timescale=1000, dur=(100,), chunks=[5]),
         T('alpha', 'a8a', 2, chunks=[5])],
        'the same with major avis: the animation with alpha', still={'alpha': True, 'copy': True})
    add('as_two_tracks', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, timescale=1000, dur=(40,), chunks=[5]),
         T('colour2', 'a8h', 2, timescale=1000, dur=(60,), chunks=[5])],
        'two pict tracks (352x288 and 208x144, alternate_group 0): show the first')

    # ---- HEVC sequences
    add('hs_basic', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[8])],
        'HEVC 8-bit with reordered B pictures: ctts version 1 (signed offsets, first frame at 0), no edit list')
    add('hs_ctts_v0_edit', 'hevc', 'hevc', MSF1,
        [T('colour', 'hv8', 1, timescale=90000, dur=(3600,), ctts='v0', edits=[('media',)], chunks=[6, 10])],
        'ctts version 0 (unsigned offsets) and one edit whose media_time skips the composition delay; major hevc')
    add('hs_10bit_mp4', 'hevc', 'hevc', MSF1,
        [T('colour', 'hv10mp4', 1, count=21, timescale=90000, dur=(2970, {5: 90, 12: 270000}), version=1,
           chunks=[7], colr=colr(1, 1, 1, 0))],
        '10-bit 1280x720 from an MP4 (its hvcC as it was), first 21 samples; a 1 ms and a 3 s frame; versions 1; '
        'colr BT.709 limited', mvhd_version=1, movie_ts=1000)
    add('hs_10bit', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv10', 1, timescale=30, dur=(1, {10: 90}), ctts='v0', edits=[('media',)], chunks=[16])],
        '10-bit 416x240 reordered, mdhd timescale 30, ctts version 0 with its edit')
    add('hs_444', 'hevc', 'msf1', HEVX,
        [T('colour', 'hv444', 1, timescale=1000, dur=(100,), chunks=[3], colr=colr(1, 13, 1, 0))],
        'RExt 8-bit 4:4:4 (cross-component prediction), reordered; hevx brand; colr nclx')
    add('hs_444_10bit', 'hevc', 'hevx', HEVX,
        [T('colour', 'hv444_10', 1, timescale=1000, dur=(100,), chunks=[2, 7], offsets='co64')],
        'RExt 10-bit 4:4:4 1920x1080 (conformance window 1088 to 1080), reordered; major hevx; co64')
    add('hs_422_10bit', 'hevc', 'msf1', HEVX,
        [T('colour', 'hv422_10', 1, timescale=1000, dur=(500,))],
        'RExt 10-bit 4:2:2 1920x1080, I P P (no reordering, no ctts)')
    add('hs_intra_constant', 'hevc', 'msf1', MSF1,
        [T('colour', 'hvintra', 1, timescale=30000, dur=(1001,), pad=True, stsz='constant')],
        'all IDR pictures (no stss), each padded with a filler data NAL unit to one size: stsz with a constant '
        'sample_size; one chunk')
    add('hs_p_only', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8p', 1, count=24, timescale=600, dur=(20, {4: 1, 9: 1800}),
           chunks=[1, 2, 3, 4, 5], offsets='co64')],
        'P pictures only (no ctts); a 1/600 s and a 3 s frame; stsc of 5 entries (1 to 5 samples a chunk); co64')
    add('hs_still_msf1', 'hevc', 'msf1', MSF1_STILL,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[12])],
        'a primary image item (the IDR picture, sharing sample 1\'s bytes) and the sequence; major msf1: the '
        'animation', still={})
    add('hs_still_heic', 'hevc', 'heic', MSF1_STILL,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[12])],
        'the same with major heic: the still (item data a copy); mdat before moov', still={'copy': True},
        mdat_first=True)
    add('hs_still_mif1', 'hevc', 'mif1', MSF1_STILL,
        [T('colour', 'hvintra', 1, timescale=1000, dur=(100,), chunks=[10])],
        'all-intra sequence with a primary item; major mif1 (HEIF\'s structural image brand): the still',
        still={})
    add('hs_alpha', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[8]), T('alpha', 'hv8a', 2, chunks=[8])],
        'HEVC alpha track (auxi urn:mpeg:hevc:2015:auxid:1, tref auxl) after the colour track, both reordered '
        '(ctts version 1), interleaved')
    add('hs_alpha_first', 'hevc', 'msf1', MSF1,
        [T('alpha', 'hv8a', 1, chunks=[16], urn=ALPHA_URN), T('colour', 'hv8', 2, timescale=1000, dur=(40,),
                                                                chunks=[16])],
        'alpha track first in moov with track_ID 1 (the colour track is 2), the CICP alpha URN; mdat before moov, '
        'the tracks not interleaved', mdat_first=True, interleave=False)
    add('hs_alpha_prem', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), ctts='v0', edits=[('media',)], chunks=[8]),
         T('alpha', 'hv8a', 2, ctts='v0', chunks=[8])],
        'prem track reference (premultiplied colour); both tracks ctts version 0 with an edit each', prem=True)
    add('hs_alpha_10bit', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv10', 1, timescale=1000, dur=(40,), chunks=[24]), T('alpha', 'hv10a', 2, chunks=[24])],
        '10-bit colour and 10-bit alpha')
    add('hs_alpha_still_heic', 'hevc', 'heic', MSF1_STILL,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[8]), T('alpha', 'hv8a', 2, chunks=[8])],
        'primary item with an alpha item, and both tracks; major heic: the still with alpha', still={'alpha': True})
    add('hs_repeat_3', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8p', 1, count=12, timescale=1000, dur=(100,), edits=[('media',)], edit_flags=1, loops=3)],
        'one edit with flags 1 and a track duration of 3 edits: plays 3 times, then stops on the last frame')
    add('hs_empty_repeat', 'hevc', 'msf1', MSF1,
        [T('colour', 'hvintra', 1, timescale=1000, dur=(50,), stss='explicit', edits=[('empty', 1000), ('media',)],
           edit_flags=1, loops='forever', edit_version=1)],
        'an empty edit of 1 s, then the media, flags 1, forever (elst version 1): a pause before every pass; stss '
        'lists every sample')
    add('hs_two_tracks', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[8], alt_group=1),
         T('colour2', 'hvsmall', 2, timescale=1000, dur=(40,), chunks=[8], alt_group=1)],
        'two pict tracks (416x240, 160x90) in alternate group 1: show the first')

    # ---- broken files (a forgiving viewer's behaviour in "expected")
    add('broken_offset_past_end', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, timescale=1000, dur=(40,), chunks=[5])],
        'the last chunk offset (samples 11-15) points past the end of the file',
        broken='offset_past_end', defect='stco: chunk 3 at an offset past the end of the file',
        expected='frames 0-9 (samples 1-10, the readable ones), then stays on frame 9')
    add('broken_stsz_short', 'av1', 'avis', AVIS,
        [T('colour', 'a8h', 1, timescale=1000, dur=(100,), chunks=[10])],
        'stsz lists 8 sample sizes, stts 10 samples', broken='stsz_short',
        defect='stsz sample_count 8, stts 10 samples',
        expected='frames 0-7 (the samples stsz gives sizes for), then stops on frame 7')
    add('broken_alpha_short', 'av1', 'avis', AVIS,
        [T('colour', 'a8', 1, count=5, timescale=1000, dur=(100,), chunks=[5]),
         T('alpha', 'a8a', 2, count=3, chunks=[3])],
        'the alpha track has 3 samples, the colour track 5', broken='alpha_short',
        defect='alpha track: 3 samples (and 300 ms) against the colour track\'s 5 (500 ms)',
        expected='all 5 colour frames; frames 0-2 with their alpha, frames 3-4 opaque')
    add('broken_no_ccst', 'hevc', 'msf1', MSF1,
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), ccst=False, chunks=[8])],
        'no ccst in the pict sample entry (HEIF requires one)', broken='no_ccst',
        defect='sample entry without CodingConstraintsBox', expected='the animation as if ccst were there')
    add('broken_image_brand_no_item', 'hevc', 'heic', ['heic', 'mif1', 'msf1', 'hevc'],
        [T('colour', 'hv8', 1, timescale=1000, dur=(40,), chunks=[8])],
        'major brand heic but no meta / primary item', broken='image_brand_no_item',
        defect='heic and mif1 require a primary image item; the file has only moov',
        expected='the animation (no primary item to show)')
    return S


def cmd_suite(outdir):
    os.makedirs(outdir, exist_ok=True)
    cases, broken = [], []
    for spec in suite_specs():
        try:
            c = write_case(spec, outdir)
        except (ValueError, OSError, KeyError) as e:
            print('%s: FAILED: %s' % (spec['name'], e))
            return 1
        (broken if spec.get('broken') else cases).append(c)
        print('%-30s %8d bytes %4dx%-4d %3d frames %-9s %s' % (c['file'], c['bytes'], c['width'], c['height'],
                                                             len(c['durations_ms']), c['shows'], c['why'][:70]))
    json.dump({'cases': cases, 'broken': broken}, open(os.path.join(outdir, 'cases.json'), 'w'), indent=1)
    print('%d files (%d broken), cases.json written' % (len(cases) + len(broken), len(broken)))
    return 0


# ---------------------------------------------------------------- reading the files back (independent of the writer)
def rboxes(d, s, e):
    out = []
    while s + 8 <= e:
        size, typ = struct.unpack('>I4s', d[s:s + 8])
        h = 8
        if size == 1:
            size, h = struct.unpack('>Q', d[s + 8:s + 16])[0], 16
        elif size == 0:
            size = e - s
        if size < h or s + size > e:
            raise ValueError('box %r at %d overruns its parent' % (typ, s))
        out.append((typ.decode('latin-1'), s + h, s + size))
        s += size
    if s != e:
        raise ValueError('%d stray bytes at %d' % (e - s, s))
    return out


def kids(d, s, e):
    m = {}
    for t, a, b in rboxes(d, s, e):
        m.setdefault(t, []).append((a, b))
    return m


def one(m, t):
    v = m.get(t)
    if not v or len(v) != 1:
        raise ValueError('%d %s boxes' % (len(v or []), t))
    return v[0]


def u(d, p, n):
    return int.from_bytes(d[p:p + n], 'big')


def parse_track(d, s, e):
    m = kids(d, s, e)
    tk = {}
    a, b = one(m, 'tkhd')
    v, fl = d[a], u(d, a + 1, 3)
    p = a + 4
    if v == 1:
        tid, dur = u(d, p + 16, 4), u(d, p + 24, 8)
        p += 32
    else:
        tid, dur = u(d, p + 8, 4), u(d, p + 16, 4)
        p += 20
    alt = struct.unpack('>h', d[p + 10:p + 12])[0]
    w, h = u(d, p + 52, 4), u(d, p + 56, 4)
    tk['tkhd'] = {'version': v, 'flags': fl, 'track_ID': tid, 'duration': dur, 'alternate_group': alt,
                  'width': w / 65536, 'height': h / 65536}
    tk['tref'] = {}
    if 'tref' in m:
        for t, a2, b2 in rboxes(d, *one(m, 'tref')):
            tk['tref'][t] = [u(d, x, 4) for x in range(a2, b2, 4)]
    tk['edits'] = None
    if 'edts' in m:
        a2, b2 = one(kids(d, *one(m, 'edts')), 'elst')
        v2, fl2 = d[a2], u(d, a2 + 1, 3)
        n = u(d, a2 + 4, 4)
        ents = []
        p = a2 + 8
        for _ in range(n):
            if v2 == 1:
                sd, mt = u(d, p, 8), struct.unpack('>q', d[p + 8:p + 16])[0]
                p += 16
            else:
                sd, mt = u(d, p, 4), struct.unpack('>i', d[p + 4:p + 8])[0]
                p += 8
            if u(d, p, 2) != 1 or u(d, p + 2, 2) != 0:
                raise ValueError('media rate not 1')
            p += 4
            ents.append({'segment_duration': sd, 'media_time': mt})
        tk['edits'] = {'version': v2, 'flags': fl2, 'entries': ents}
    md = kids(d, *one(m, 'mdia'))
    a, b = one(md, 'mdhd')
    v = d[a]
    ts, dur = (u(d, a + 20, 4), u(d, a + 24, 8)) if v == 1 else (u(d, a + 12, 4), u(d, a + 16, 4))
    tk['mdhd'] = {'version': v, 'timescale': ts, 'duration': dur}
    a, b = one(md, 'hdlr')
    tk['handler'] = d[a + 8:a + 12].decode('latin-1')
    mi = kids(d, *one(md, 'minf'))
    tk['media_header'] = [k for k in ('vmhd', 'nmhd') if k in mi]
    dr = kids(d, *one(kids(d, *one(mi, 'dinf')), 'dref'))  # noqa: F841 (presence)
    st = kids(d, *one(mi, 'stbl'))
    # sample description
    a, b = one(st, 'stsd')
    if u(d, a + 4, 4) != 1:
        raise ValueError('stsd: %d entries' % u(d, a + 4, 4))
    (etype, ea, eb), = rboxes(d, a + 8, b)
    se = {'type': etype, 'width': u(d, ea + 24, 2), 'height': u(d, ea + 26, 2), 'children': []}
    for t, ca, cb in rboxes(d, ea + 78, eb):
        se['children'].append(t)
        if t in ('hvcC', 'av1C'):
            se['config'] = d[ca:cb].hex()
        elif t == 'colr':
            if d[ca:ca + 4] != b'nclx':
                raise ValueError('colr not nclx')
            pr, tr, mx = struct.unpack('>HHH', d[ca + 4:ca + 10])
            se['colr'] = {'colour_type': 'nclx', 'primaries': pr, 'transfer': tr, 'matrix': mx,
                          'full_range': d[ca + 10] >> 7}
        elif t == 'ccst':
            x = u(d, ca + 4, 4)
            se['ccst'] = {'all_ref_pics_intra': x >> 31, 'intra_pred_used': x >> 30 & 1, 'max_ref_per_pic': x >> 26 & 15}
        elif t == 'auxi':
            se['auxi'] = d[ca + 4:cb].split(b'\0')[0].decode()
    tk['sample_entry'] = se
    # stts
    a, b = one(st, 'stts')
    deltas = []
    for k in range(u(d, a + 4, 4)):
        c, dl = u(d, a + 8 + 8 * k, 4), u(d, a + 12 + 8 * k, 4)
        deltas += [dl] * c
    n = len(deltas)
    offs = [0] * n
    tk['ctts'] = None
    if 'ctts' in st:
        a, b = one(st, 'ctts')
        v = d[a]
        i = 0
        for k in range(u(d, a + 4, 4)):
            c = u(d, a + 8 + 8 * k, 4)
            o = struct.unpack('>i' if v else '>I', d[a + 12 + 8 * k:a + 16 + 8 * k])[0]
            for _ in range(c):
                if i < n:
                    offs[i] = o
                i += 1
        if i != n:
            raise ValueError('ctts covers %d samples, stts %d' % (i, n))
        tk['ctts'] = {'version': v, 'offsets': offs}
    tk['stss'] = None
    if 'stss' in st:
        a, b = one(st, 'stss')
        tk['stss'] = [u(d, a + 8 + 4 * k, 4) for k in range(u(d, a + 4, 4))]
    # sizes
    if 'stsz' in st:
        a, b = one(st, 'stsz')
        fixed, cnt = u(d, a + 4, 4), u(d, a + 8, 4)
        sizes = [fixed] * cnt if fixed else [u(d, a + 12 + 4 * k, 4) for k in range(cnt)]
        tk['stsz'] = 'constant' if fixed else 'per_sample'
    else:
        a, b = one(st, 'stz2')
        fs, cnt = d[a + 7], u(d, a + 8, 4)
        if fs != 16:
            raise ValueError('stz2 field_size %d' % fs)
        sizes = [u(d, a + 12 + 2 * k, 2) for k in range(cnt)]
        tk['stsz'] = 'stz2_16'
    # chunks
    if 'stco' in st:
        a, b = one(st, 'stco')
        chunks = [u(d, a + 8 + 4 * k, 4) for k in range(u(d, a + 4, 4))]
        tk['chunk_offsets'] = 'stco'
    else:
        a, b = one(st, 'co64')
        chunks = [u(d, a + 8 + 8 * k, 8) for k in range(u(d, a + 4, 4))]
        tk['chunk_offsets'] = 'co64'
    a, b = one(st, 'stsc')
    stsc = [tuple(u(d, a + 8 + 12 * k + 4 * j, 4) for j in range(3)) for k in range(u(d, a + 4, 4))]
    tk['stsc'] = [list(x) for x in stsc]
    per_chunk = []
    for k, (fc, spc, sdi) in enumerate(stsc):
        last = stsc[k + 1][0] if k + 1 < len(stsc) else len(chunks) + 1
        if sdi != 1:
            raise ValueError('sample_description_index %d' % sdi)
        per_chunk += [spc] * (last - fc)
    tk['chunks'] = per_chunk
    sample_off = []
    for c, spc in zip(chunks, per_chunk):
        o = c
        for _ in range(spc):
            k = len(sample_off)
            if k >= len(sizes):
                break
            sample_off.append(o)
            o += sizes[k]
    tk.update(n_stts=n, n_stsz=len(sizes), n_chunked=sum(per_chunk), sizes=sizes, offsets=sample_off,
              deltas=deltas, ct_offsets=offs)
    return tk


def parse_file(path):
    d = open(path, 'rb').read()
    top = rboxes(d, 0, len(d))
    f = {'layout': [t for t, _, _ in top], 'size': len(d), 'data': d}
    if top[0][0] != 'ftyp':
        raise ValueError('ftyp is not first')
    a, b = top[0][1:]
    f['major'] = d[a:a + 4].decode()
    f['compatible'] = [d[x:x + 4].decode() for x in range(a + 8, b, 4)]
    f['mdats'] = [(a2, b2) for t, a2, b2 in top if t == 'mdat']
    tm = {}
    for t, a2, b2 in top:
        tm.setdefault(t, []).append((a2, b2))
    a, b = one(tm, 'moov')
    mo = rboxes(d, a, b)
    mv = next((a2, b2) for t, a2, b2 in mo if t == 'mvhd')
    v = d[mv[0]]
    f['mvhd'] = {'version': v, 'timescale': u(d, mv[0] + (20 if v else 12), 4),
                 'duration': u(d, mv[0] + 24, 8) if v else u(d, mv[0] + 16, 4)}
    f['tracks'] = [parse_track(d, a2, b2) for t, a2, b2 in mo if t == 'trak']
    f['meta'] = None
    if 'meta' in tm:
        a, b = one(tm, 'meta')
        mm = kids(d, a + 4, b)
        ha = one(mm, 'hdlr')[0]
        pa = one(mm, 'pitm')[0]
        meta = {'handler': d[ha + 8:ha + 12].decode(), 'primary': u(d, pa + 4, 2), 'items': {}}
        ia, ib = one(mm, 'iinf')
        for t, ea, eb in rboxes(d, ia + 6, ib):
            iid = u(d, ea + 4, 2)
            meta['items'][iid] = {'type': d[ea + 8:ea + 12].decode(), 'hidden': bool(u(d, ea + 1, 3) & 1),
                                  'refs': {}, 'props': []}
        la = one(mm, 'iloc')[0]
        if d[la] != 0 or d[la + 4] != 0x44 or d[la + 5] != 0:
            raise ValueError('iloc: not version 0 with 4-byte offsets and lengths')
        p = la + 8
        for _ in range(u(d, la + 6, 2)):
            iid, dri, ne = u(d, p, 2), u(d, p + 2, 2), u(d, p + 4, 2)
            if dri or ne != 1:
                raise ValueError('iloc: item %d' % iid)
            meta['items'][iid]['extent'] = (u(d, p + 6, 4), u(d, p + 10, 4))
            p += 14
        if 'iref' in mm:
            ra, rb = one(mm, 'iref')
            for t, ea, eb in rboxes(d, ra + 4, rb):
                meta['items'][u(d, ea, 2)]['refs'][t] = [u(d, ea + 4 + 2 * k, 2) for k in range(u(d, ea + 2, 2))]
        pr = kids(d, *one(mm, 'iprp'))
        ipco = [(t, d[a2:b2]) for t, a2, b2 in rboxes(d, *one(pr, 'ipco'))]
        ma = one(pr, 'ipma')[0]
        p = ma + 8
        for _ in range(u(d, ma + 4, 4)):
            iid, k = u(d, p, 2), d[p + 2]
            for j in range(k):
                x = d[p + 3 + j]
                meta['items'][iid]['props'].append((ipco[(x & 127) - 1][0], ipco[(x & 127) - 1][1], x >> 7))
            p += 3 + k
        f['meta'] = meta
    return f


def presentation(tk):
    """Each shown frame's duration (media timescale) from stts and ctts, in composition order."""
    n = min(tk['n_stts'], tk['n_stsz'])
    dts = [0]
    for x in tk['deltas'][:n]:
        dts.append(dts[-1] + x)
    cts = [dts[i] + tk['ct_offsets'][i] for i in range(n)]
    order = sorted(range(n), key=lambda i: cts[i])
    end = dts[n] + min(cts) if n else 0  # the media's duration, shifted to start at the first composition time
    durs = [cts[order[k + 1]] - cts[order[k]] for k in range(n - 1)] + ([end - cts[order[-1]]] if n else [])
    return order, durs, min(cts) if n else 0, end


def check_case(c, outdir, broken):
    errs = []
    path = os.path.join(outdir, c['file'])
    f = parse_file(path)
    d = f['data']

    def want(cond, msg):
        if not cond:
            errs.append(msg)
    want(f['major'] == c['brands']['major'] and f['compatible'] == c['brands']['compatible'], 'ftyp %s %s' % (
        f['major'], f['compatible']))
    want(f['layout'] == c['layout'], 'layout %s' % f['layout'])
    want(f['size'] == c['bytes'], 'size %d' % f['size'])
    meta = f['meta']
    has_primary = bool(meta and meta['primary'] in meta['items'])
    want(shows_rule(f['major'], has_primary) == c['shows'], 'shows')
    tracks = f['tracks']
    want(len(tracks) == len(c['tracks']), '%d tracks' % len(tracks))
    pict = [t for t in tracks if t['handler'] == 'pict']
    by_id = {t['tkhd']['track_ID']: t for t in tracks}
    want(len(by_id) == len(tracks), 'track_IDs not unique')
    want(f['mvhd']['version'] == c['presentation']['mvhd_version'] and
         f['mvhd']['timescale'] == c['presentation']['movie_timescale'], 'mvhd %s' % f['mvhd'])
    durs_all_ones = [t['tkhd']['duration'] == ALL_ONES[t['tkhd']['version']] for t in tracks]
    want(f['mvhd']['duration'] == (ALL_ONES[f['mvhd']['version']] if any(durs_all_ones) else
                                   max(t['tkhd']['duration'] for t in tracks)), 'mvhd duration')
    for td, tk in zip(c['tracks'], tracks):
        r = '%s track %d: ' % (td['role'], td['track_ID'])
        want(tk['tkhd']['track_ID'] == td['track_ID'], r + 'track_ID %d' % tk['tkhd']['track_ID'])
        want(tk['handler'] == td['handler'], r + 'handler %s' % tk['handler'])
        want(tk['media_header'] == ['vmhd'], r + 'media header %s' % tk['media_header'])
        for k in ('version', 'flags', 'duration', 'alternate_group'):
            want(tk['tkhd'][k] == td['tkhd'][k], r + 'tkhd %s %s' % (k, tk['tkhd'][k]))
        want((tk['tkhd']['width'], tk['tkhd']['height']) == (td['tkhd']['width'], td['tkhd']['height']),
             r + 'tkhd size')
        want(tk['mdhd'] == td['mdhd'], r + 'mdhd %s' % tk['mdhd'])
        want(tk['tref'] == td['tref'], r + 'tref %s' % tk['tref'])
        for k in ('version', 'flags', 'entries'):
            want((tk['edits'] or {}).get(k) == (td['edits'] or {}).get(k), r + 'elst %s' % k)
        se, sd = tk['sample_entry'], td['sample_entry']
        want(se['type'] == sd['type'] and se['width'] == sd['width'] and se['height'] == sd['height'],
             r + 'sample entry %s %dx%d' % (se['type'], se['width'], se['height']))
        want(se['children'][0] == ('hvcC' if sd['type'] == 'hvc1' else 'av1C'), r + 'config box not first')
        want(se.get('config') == sd['config'], r + 'config record')
        want(se.get('colr') == sd['colr'], r + 'colr')
        want(se.get('ccst') == sd['ccst'], r + 'ccst %s' % se.get('ccst'))
        want(se.get('auxi') == sd['auxi'], r + 'auxi %s' % se.get('auxi'))
        if sd['type'] == 'av01' and not sd['config_obus']:
            want('colr' in se, r + 'av1C without configOBUs and no colr')
        want(tk['ctts'] == td['ctts'], r + 'ctts')
        want(tk['stss'] == td['stss'], r + 'stss %s' % tk['stss'])
        want(tk['stsz'] == td['stsz'] and tk['chunk_offsets'] == td['chunk_offsets'], r + 'stsz/stco kind')
        want(tk['chunks'] == td['chunks'], r + 'chunks %s' % tk['chunks'])
        want(tk['deltas'] == td['stts'], r + 'stts')
        n = td['sample_count']
        if broken == 'stsz_short' and td['role'] == 'colour':
            want(tk['n_stts'] == n and tk['n_stsz'] == n - 2, r + 'stsz not short')
        else:
            want(tk['n_stts'] == n and tk['n_stsz'] == n and tk['n_chunked'] >= n,
                 r + 'samples: stts %d, stsz %d, chunks %d, want %d' % (tk['n_stts'], tk['n_stsz'], tk['n_chunked'], n))
        # every sample inside the file and inside an mdat
        bad = [i for i, (o, s) in enumerate(zip(tk['offsets'], tk['sizes']))
               if not any(a <= o and o + s <= b for a, b in f['mdats'])]
        if broken == 'offset_past_end' and td['role'] == 'colour':
            want(bad and all(tk['offsets'][i] >= f['size'] for i in bad), r + 'no offset past the end')
            good = [i for i in range(len(tk['offsets'])) if i not in bad]
            want(good == list(range(len(good))), r + 'readable samples not a prefix')
        else:
            want(not bad, r + 'samples outside the mdat: %s' % bad[:5])
            data = b''.join(d[o:o + s] for o, s in zip(tk['offsets'], tk['sizes']))
            if broken != 'stsz_short' or td['role'] != 'colour':
                want(hashlib.md5(data).hexdigest() == td['samples_md5'], r + 'sample bytes differ')
                want(tk['sizes'] == td['sample_sizes'], r + 'sample sizes')
        sync = tk['stss'] if tk['stss'] is not None else list(range(1, tk['n_stts'] + 1))
        want(sync == td['sync'], r + 'sync samples')
        if broken != 'stsz_short':
            order, durs, first_ct, end = presentation(tk)
            ts = tk['mdhd']['timescale']
            want([round(1000 * x / ts) for x in durs] == td['durations_ms'], r + 'durations %s' % durs[:8])
            want([td['samples'][i] for i in order] == td['frames'], r + 'presentation order')
            want(tk['mdhd']['duration'] == sum(tk['deltas']), r + 'mdhd duration')
            mts = f['mvhd']['timescale']
            if tk['edits']:
                media = [e for e in tk['edits']['entries'] if e['media_time'] != -1]
                for e in media:
                    want(e['media_time'] == first_ct, r + 'edit media_time %d, first composition time %d' % (
                        e['media_time'], first_ct))
                    want(e['segment_duration'] * ts == (end - first_ct) * mts, r + 'edit duration')
                total = sum(e['segment_duration'] for e in tk['edits']['entries'])
                if tk['edits']['flags'] & 1:
                    want(tk['tkhd']['duration'] == ALL_ONES[tk['tkhd']['version']] or tk['tkhd']['duration'] % total
                         == 0, r + 'repeated edits do not fill the track duration')
                else:
                    want(tk['tkhd']['duration'] == total, r + 'tkhd duration is not the edits\'')
            else:
                want(first_ct == 0, r + 'composition starts at %d without an edit list' % first_ct)
                want(tk['tkhd']['duration'] * ts == (end - first_ct) * mts, r + 'tkhd duration')
    if broken == 'no_ccst':
        want(not any('ccst' in t['sample_entry']['children'] for t in pict), 'ccst present')
    else:
        want(all('ccst' in t['sample_entry']['children'] for t in tracks), 'a sample entry without ccst')
    if broken == 'image_brand_no_item':
        want(f['major'] in IMAGE_BRANDS and not meta, 'not an image brand without a primary item')
    # which tracks: the first pict track is the colour one; the alpha one refers to it
    colour = next(td for td in c['tracks'] if td['role'] == 'colour')
    want(pict and pict[0]['tkhd']['track_ID'] == colour['track_ID'], 'first pict track is not the colour track')
    want(c['colour']['frames'] == colour['frames'] and c['durations_ms'] == colour['durations_ms'], 'colour summary')
    want((c['width'], c['height']) == (colour['tkhd']['width'], colour['tkhd']['height']), 'width/height')
    want(c['colr'] == colour['sample_entry']['colr'], 'colr summary')
    alpha = next((td for td in c['tracks'] if td['role'] == 'alpha'), None)
    aux = [t for t in tracks if t['handler'] == 'auxv']
    want(bool(alpha) == bool(c['alpha']) == bool(aux), 'alpha')
    if alpha:
        at = by_id[alpha['track_ID']]
        want(at['tref'].get('auxl') == [colour['track_ID']], 'auxl')
        want(c['alpha']['frames'] == alpha['frames'], 'alpha summary')
        want(at['sample_entry'].get('auxi') in (ALPHA_URN, HEVC_ALPHA_URN), 'auxi URN')
        if broken == 'alpha_short':
            want(alpha['sample_count'] < colour['sample_count'], 'alpha not short')
        else:
            want(alpha['sample_count'] == colour['sample_count'] and alpha['durations_ms'] == colour['durations_ms'],
                 'alpha timing differs from the colour track\'s')
    want(c['premultiplied'] == ('prem' in by_id[colour['track_ID']]['tref']), 'prem')
    if c['premultiplied']:
        want(by_id[colour['track_ID']]['tref']['prem'] == [alpha['track_ID']], 'prem target')
    # the still
    want(bool(meta) == bool(c['still_item']), 'meta')
    if meta:
        want(meta['handler'] == 'pict', 'meta handler')
        it = meta['items'].get(meta['primary'])
        ct = by_id[colour['track_ID']]
        want(it and it['type'] == colour['sample_entry']['type'] and not it['hidden'], 'primary item')
        if it:
            o, n = it['extent']
            want(o + n <= f['size'] and d[o:o + n] == d[ct['offsets'][0]:ct['offsets'][0] + ct['sizes'][0]],
                 'still item data is not sample 1')
            props = {t: (b, e) for t, b, e in it['props']}
            cfg = 'hvcC' if it['type'] == 'hvc1' else 'av1C'
            want(props.get(cfg, (b'', 0))[0].hex() == colour['sample_entry']['config'] and props[cfg][1] == 1,
                 'still item config')
            want(struct.unpack('>II', props['ispe'][0][4:12]) == (colour['sample_entry']['width'],
                                                                  colour['sample_entry']['height']), 'ispe')
        ai = c['still_item']['alpha_item']
        want(bool(ai) == (len(meta['items']) == 2), 'alpha item')
        if ai:
            a_it = meta['items'][ai['item_ID']]
            at = by_id[alpha['track_ID']]
            o, n = a_it['extent']
            want(a_it['refs'].get('auxl') == [meta['primary']] and a_it['hidden'], 'alpha item auxl')
            want(d[o:o + n] == d[at['offsets'][0]:at['offsets'][0] + at['sizes'][0]], 'alpha item data')
            want(any(t == 'auxC' and b[4:].split(b'\0')[0].decode() == ai['aux_type'] for t, b, e in a_it['props']),
                 'alpha item auxC')
    return errs, f


# ---------------------------------------------------------------- decoding check
def yuv_frames(path):
    out = []
    if not os.path.exists(path):
        return out
    d = open(path, 'rb').read()
    at = 0
    while at + 12 <= len(d):
        w, h, word = struct.unpack('<3I', d[at:at + 12])
        bps, layout = word & 0xffff, word >> 16
        cw, ch = {0: ((w + 1) // 2, (h + 1) // 2), 1: ((w + 1) // 2, (h + 1) // 2), 2: ((w + 1) // 2, h),
                  3: (w, h), 4: (0, 0)}[layout]
        n = (w * h + 2 * cw * ch) * bps
        out.append(d[at:at + 12 + n])
        at += 12 + n
    return out


def decode(gvg, path, frames, work):
    out = os.path.join(work, 'dec.yuv')
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([gvg, '--compare', path, '--software', '--yuv', out, '--frames', str(frames)], capture_output=True,
                   timeout=900)
    return yuv_frames(out)


def elementary(tk, d, work, name):
    """A track's samples as a raw stream gvg reads: Annex B (the hvcC's NAL units first) or IVF."""
    se = tk['sample_entry']
    cfg = bytes.fromhex(se['config'])
    samples = [d[o:o + s] for o, s in zip(tk['offsets'], tk['sizes'])]
    if se['type'] == 'hvc1':
        arrays, ls = HM.hvcc_arrays(cfg)
        out = bytearray()
        for _, nals in arrays:
            for n in nals:
                out += b'\0\0\0\1' + n
        for smp in samples:
            for n in HM.nal_units(smp, ls):
                out += b'\0\0\0\1' + n
        path = os.path.join(work, name + '.hevc')
    else:
        out = bytearray(b'DKIF' + struct.pack('<HH4sHHIIII', 0, 32, b'AV01', se['width'], se['height'], 30, 1,
                                              len(samples), 0))
        for k, smp in enumerate(samples):
            tu = b'\x12\x00' + smp  # a temporal delimiter OBU again
            out += struct.pack('<IQ', len(tu), k) + tu
        path = os.path.join(work, name + '.ivf')
    open(path, 'wb').write(out)
    return path


def decode_check(cases, outdir, gvg):
    work = tempfile.mkdtemp(prefix='heifseq_')
    refs = {}
    bad = 0
    for c in cases:
        f = parse_file(os.path.join(outdir, c['file']))
        msgs = []
        for td, tk in zip(c['tracks'], f['tracks']):
            src = os.path.join(ROOT, td['src'])
            need = max(td['frames']) + 1
            if src not in refs or len(refs[src]) < need:
                refs[src] = decode(gvg, src, need, work)
            got = decode(gvg, elementary(tk, f['data'], work, 'track'), len(td['frames']), work)
            want = sorted(td['frames'])
            same = sum(1 for k, fr in enumerate(want) if k < len(got) and fr < len(refs[src]) and got[k] == refs[src][fr])
            if len(got) != len(want) or same != len(want):
                msgs.append('%s track: %d of %d frames identical (%d decoded)' % (td['role'], same, len(want), len(got)))
            else:
                msgs.append('%s %d frames identical' % (td['role'], same))
        fail = any('of' in m for m in msgs)
        bad += fail
        print('%-30s %s %s' % (c['file'], 'FAIL' if fail else 'ok  ', '; '.join(msgs)), flush=True)
    shutil.rmtree(work, ignore_errors=True)
    return bad


def cmd_verify(outdir, args):
    outdir = os.path.abspath(outdir)
    j = json.load(open(os.path.join(outdir, 'cases.json')))
    bad = 0
    for group in ('cases', 'broken'):
        for c in j[group]:
            try:
                if (group == 'broken') != ('broken' in c):
                    raise ValueError('in the wrong list')
                errs, _ = check_case(c, outdir, c.get('broken'))
            except (ValueError, KeyError, IndexError, struct.error) as e:
                errs = ['parse error: %r' % e]
            bad += bool(errs)
            print('%-30s %s' % (c['file'], 'FAIL: ' + '; '.join(errs) if errs else 'ok'))
    n = len(j['cases']) + len(j['broken'])
    print('%d files (%d broken on purpose), %d with errors' % (n, len(j['broken']), bad))
    if '--decode' in args:
        gvg = args[args.index('--gvg') + 1] if '--gvg' in args else os.path.join(ROOT, 'build', 'gvg.exe')
        dbad = decode_check(j['cases'], outdir, gvg)
        print('decoded: %d of %d files with every frame identical to its source frame' % (len(j['cases']) - dbad,
                                                                                           len(j['cases'])))
        bad += dbad
    return 1 if bad else 0


def main():
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == 'suite':
        return cmd_suite(os.path.abspath(a[1]))
    if len(a) >= 2 and a[0] == 'verify':
        return cmd_verify(a[1], a[2:])
    if len(a) >= 2 and a[0] == 'info':
        return cmd_info(a[1], int(a[2]) if len(a) > 2 else None)
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main())
