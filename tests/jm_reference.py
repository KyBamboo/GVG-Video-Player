# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The JM reference software for the H.264 streams that come without reference output (test tool).

JM is the JVT's own H.264 decoder and encoder (not part of GVG; https://iphome.hhi.de/suehring/tml/download/jm19.0.zip,
from Fraunhofer HHI). Unzip it into build\\jm\\src (giving build\\jm\\src\\JM), then:

  jm_reference.py --build                      builds build\\jm\\bin\\ldecod.exe and lencod.exe with GCC (on PATH)
  jm_reference.py FOLDER [--only A,B] [--jobs N]
                                               checks JM against every stream under FOLDER (laid out as for
                                               h264_conformance.py) that has a reference: the YUV byte for byte, or
                                               FFmpeg's STREAM.framecrc frame by frame
  jm_reference.py FOLDER --write [--crc] [--only A,B]
                                               for streams with no reference at all, writes JM's output beside the
                                               stream as STREAM_jm_dec.yuv, which h264_conformance.py then checks
                                               (4:4:4 coded as RGB, which JM writes as R, G, B: in the coded planes'
                                               order, G, B, R, as gvg --yuv writes them); with --crc, as
                                               STREAM_jm_dec.framecrc, FFmpeg's framecrc lines for JM's frames
                                               instead (for streams too big to keep the YUV of: the 2008 4:4:4 ones)
  jm_reference.py FOLDER --encode OUT [--only A,B]
                                               encodes with lencod what the conformance streams lack (switching SP
                                               and SI slices, slice groups in MBAFF, field and frame/field pictures,
                                               4:4:4 coded as one picture and interlaced, lossless 4:2:0 and 4:4:4,
                                               data partitioning),
                                               from two of FOLDER's reference YUVs and JM's own 4:4:4 clip, each into
                                               OUT\\NAME with ldecod's output as its reference: h264_conformance.py OUT
                                               checks them

--only takes folder names (--encode: the encodings' names) separated by commas. The build fixes two lines of JM's win32.h that MinGW rejects, and
one bug of its decoder: SP and SI chroma DC (block.c, itrans_sp_cr) pairs each DC level with the transposed
coefficient of the prediction's 2x2 transform. Unfixed, JM 19.0 matched 187 of the 189 reference YUVs (not the SP
streams SP1_BT_A and sp2_bt_b, whose chroma differs from frame 10, their first SP picture); fixed, all 189, and
FFmpeg's checksums on all 9 streams that have them. And one of its encoder: with data partitioning, a partition B
holding only I_PCM samples was left out of the stream (macroblock.c, writeIPCMData).
"""
import os, random, shutil, subprocess, sys, tempfile, time, zlib
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
JM = os.path.join(ROOT, 'build', 'jm', 'src', 'JM')
LDECOD = os.path.join(ROOT, 'build', 'jm', 'bin', 'ldecod.exe')
LENCOD = os.path.join(ROOT, 'build', 'jm', 'bin', 'lencod.exe')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h264_conformance  # (find_files)


def patch(path, pairs):
    """Each old text replaced by its new one, once: a file patched already is left as it is."""
    text = open(path).read()
    fixed = text
    for old, new in pairs:
        if new not in fixed:
            fixed = fixed.replace(old, new)
    if fixed != text:
        open(path, 'w').write(fixed)


def build():
    """ldecod and lencod with GCC: MinGW defines WIN32 but isn't MSVC, so win32.h's MSVC-only intptr_t and _inline
    lines are kept from it; -fcommon for JM's globals defined in several files; ws2_32 for the RTP code. And the
    SP chroma DC fix (8.6.1, 8.6.2: dcs and dcr pair the same (i, j); mp1[1] is JM's (1, 0), the level at cof[4][0])."""
    patch(os.path.join(JM, 'lcommon', 'inc', 'win32.h'), [
        ('#if (_MSC_VER < 1400)', '#if defined(_MSC_VER) && (_MSC_VER < 1400)'),
        ('# define  inline   _inline\n# define  forceinline __forceinline',
         '#ifdef __GNUC__\n# define  forceinline inline\n#else\n# define  inline   _inline\n'
         '# define  forceinline __forceinline\n#endif')])
    patch(os.path.join(JM, 'ldecod', 'src', 'block.c'), [('cof[n2<<2][n1<<2]', 'cof[n1<<2][n2<<2]')])
    # lencod: I_PCM samples are written without marking their partition written, so with data partitioning a
    # partition B that holds nothing else is left out of the stream (ldecod then makes its macroblocks gray)
    patch(os.path.join(JM, 'lencod', 'src', 'macroblock.c'), [
        ('  writeIPCMByteAlign(dataPart->bitstream, &se, &(currMB->bits.mb_y_coeff));',
         '  dataPart->bitstream->write_flag = 1;\n  writeIPCMByteAlign(dataPart->bitstream, &se, &(currMB->bits.mb_y_coeff));')])
    os.makedirs(os.path.dirname(LDECOD), exist_ok=True)
    for tool, exe in (('ldecod', LDECOD), ('lencod', LENCOD)):
        src = [os.path.join(JM, d, 'src', f) for d in (tool, 'lcommon')
               for f in sorted(os.listdir(os.path.join(JM, d, 'src'))) if f.endswith('.c')]
        cmd = ['gcc', '-std=gnu99', '-O2', '-fcommon', '-fno-strict-aliasing', '-fsigned-char', '-w',
               '-I' + os.path.join(JM, tool, 'inc'), '-I' + os.path.join(JM, 'lcommon', 'inc'),
               '-D__USE_LARGEFILE64', '-D_FILE_OFFSET_BITS=64', '-o', exe] + src + ['-lm', '-lws2_32']
        r = subprocess.run(cmd)
        print('built ' + exe if r.returncode == 0 else 'gcc failed for ' + tool)
        if r.returncode:
            return r.returncode
    return 0


# --encode: what lencod makes (Extended profile, CAVLC), from QCIF or CIF pictures of the conformance set
SP_SET = {'SPPicturePeriodicity': 2, 'QPSPSlice': 32, 'QPSP2Slice': 30}
MBAFF = {'MbInterlace': 2, 'ReferenceReorder': 0, 'PocMemoryManagement': 0} # (lencod has neither with MBAFF)
ENCODINGS = [ # name, picture size, frames, settings; jm_sp's coefficients (sp.dat) are what jm_sp_switch switches to
    ('jm_sp', 'qcif', 24, dict(SP_SET, SP_output=1, SP_output_name='"sp.dat"')),
    ('jm_sp_switch', 'qcif', 24, dict(SP_SET, SP2_FRAMES=1, SP2_input_name1='"sp.dat"', SP2_input_name2='"sp.dat"')),
    ('jm_si', 'qcif', 24, dict(SP_SET, SI_FRAMES=1)),
    ('jm_si_cip', 'qcif', 24, dict(SP_SET, SI_FRAMES=1, UseConstrainedIntraPred=1)),
    ('jm_fmo_mbaff', 'cif', 8, dict(MBAFF, num_slice_groups_minus1=1, slice_group_map_type=1)),
    ('jm_fmo_mbaff_box', 'cif', 8, dict(MBAFF, num_slice_groups_minus1=1, slice_group_map_type=3,
                                        slice_group_change_rate_minus1=15)),
    ('jm_fmo_field', 'cif', 8, dict(PicInterlace=1, num_slice_groups_minus1=1, slice_group_map_type=3,
                                    slice_group_change_direction_flag=1, slice_group_change_rate_minus1=20)),
    ('jm_fmo_paff', 'cif', 8, dict(PicInterlace=2, num_slice_groups_minus1=1, slice_group_map_type=5,
                                   slice_group_change_rate_minus1=30)),
]
# High 4:4:4 Predictive (from encoder.cfg): 4:4:4 coded as one picture (the conformance set's are all separate
# colour planes), lossless 4:2:0 and 4:4:4, and 4:4:4 interlaced (its streams are all frames)
HI444 = {'ProfileIDC': 244, 'YUVFormat': 3, 'NumberBFrames': 1, 'HierarchicalCoding': 0, 'QPISlice': 28,
         'QPPSlice': 29, 'QPBSlice': 30}
LOSSLESS = {'LosslessCoding': 1, 'QPISlice': 0, 'QPPSlice': 0, 'QPBSlice': 0}
ENCODINGS += [
    ('jm444_cavlc', 'qcif444', 3, dict(HI444, SymbolMode=0)),
    ('jm444_cabac', 'qcif444', 3, dict(HI444, SymbolMode=1, Transform8x8Mode=0)),
    ('jm444_cabac_8x8', 'qcif444', 3, dict(HI444, SymbolMode=1, Transform8x8Mode=2)),
    ('jm444_lossless_cavlc', 'qcif444', 3, dict(HI444, **LOSSLESS, SymbolMode=0)),
    ('jm444_lossless_cabac', 'qcif444', 3, dict(HI444, **LOSSLESS, SymbolMode=1)),
    ('jm420_lossless_cavlc', 'qcif', 6, dict(HI444, **LOSSLESS, YUVFormat=1, SymbolMode=0)),
    ('jm420_lossless_cabac', 'qcif', 6, dict(HI444, **LOSSLESS, YUVFormat=1, SymbolMode=1)),
    # (lencod crashes on 4:4:4 MBAFF with field macroblocks, and on frame/field-adaptive 4:4:4 pictures: MBAFF frames
    # of frame pairs only, MbInterlace 3, and field pictures)
    ('jm444_mbaff', 'cif444', 6, dict(HI444, **dict(MBAFF, MbInterlace=3), SymbolMode=1)),
    ('jm444_field', 'cif444', 6, dict(HI444, PicInterlace=1, SymbolMode=0)),
    ('jm444_lossless_field', 'cif444', 4, dict(HI444, **LOSSLESS, PicInterlace=1, SymbolMode=1)),
]
# Data partitioning (Extended profile): each slice as partitions A, B (intra residual) and C (inter residual); with
# constrained intra prediction and forced intra macroblocks in P and B pictures (nC of intra macroblocks beside
# inter ones), SP slices, slice groups, MBAFF and field pictures, and I_PCM (at QP 0, where lencod picks it)
DP = {'PartitionMode': 1}
ENCODINGS += [
    ('jm_dp', 'qcif', 24, dict(DP, SliceMode=1, SliceArgument=33)),
    ('jm_dp_cip', 'qcif', 24, dict(DP, UseConstrainedIntraPred=1, RandomIntraMBRefresh=12, SliceMode=1,
                                   SliceArgument=50)),
    # (lencod's SP pictures break constrained intra prediction: ldecod rejects their intra modes)
    ('jm_dp_sp', 'qcif', 24, dict(SP_SET, **DP)),
    ('jm_dp_fmo', 'cif', 8, dict(DP, UseConstrainedIntraPred=1, RandomIntraMBRefresh=20, num_slice_groups_minus1=2,
                                 slice_group_map_type=1)),
    ('jm_dp_mbaff', 'cif', 8, dict(MBAFF, **DP, UseConstrainedIntraPred=1, RandomIntraMBRefresh=20)),
    ('jm_dp_paff', 'cif', 8, dict(DP, PicInterlace=2)),
    ('jm_dp_pcm', 'qcif_noise', 4, dict(DP, EnableIPCM=1, QPISlice=0, QPPSlice=1, QPBSlice=2)),
]
# name: width, height, 4:4:4, source (a conformance stream's reference YUV, JM's own 4:4:4 clip, or (444 from a
# 4:2:0 one) its chroma repeated across and down; _noise: its left 64 columns random, which at QP 0 lencod codes
# as I_PCM, in P and B pictures too; from 1, as lencod writes I_PCM samples of 0 as 1)
SOURCES = {'qcif': (176, 144, False, ('SP1_BT_A', 'sp1_bt_a.yuv')),
           'qcif_noise': (176, 144, False, ('SP1_BT_A', 'sp1_bt_a.yuv')),
           'cif': (352, 288, False, ('CAPAMA3_Sand_F', 'CAPAMA3_Sand_F.yuv')),
           'qcif444': (176, 144, True, 'foreman_part_qcif_444.yuv'),
           'cif444': (352, 288, True, ('CAPAMA3_Sand_F', 'CAPAMA3_Sand_F.yuv'))}


def make_source(folder, size, frames, path):
    w, h, full, src = SOURCES[size]
    if isinstance(src, str): # JM's (3 frames)
        shutil.copy(os.path.join(JM, 'bin', src), path)
        return min(frames, os.path.getsize(path) // (w * h * 3))
    with open(os.path.join(folder, *src), 'rb') as f:
        data = f.read(w * h * 3 // 2 * frames)
    if size.endswith('_noise'):
        data, rng = bytearray(data), random.Random(1)
        for k in range(frames):
            at = k * w * h * 3 // 2
            for y in range(h):
                data[at + y * w:at + y * w + 64] = bytes(rng.randrange(1, 256) for _ in range(64))
            for c in range(2):
                for y in range(h // 2):
                    p = at + w * h + c * (w * h // 4) + y * (w // 2)
                    data[p:p + 32] = bytes(rng.randrange(1, 256) for _ in range(32))
    if not full:
        open(path, 'wb').write(data)
        return frames
    out = bytearray()
    for k in range(frames):
        fr = data[k * w * h * 3 // 2:(k + 1) * w * h * 3 // 2]
        out += fr[:w * h]
        for c in range(2):
            plane = fr[w * h + c * (w * h // 4):w * h + (c + 1) * (w * h // 4)]
            for y in range(h):
                row = plane[(y >> 1) * (w // 2):(y >> 1) * (w // 2) + w // 2]
                out += bytes(v for v in row for _ in (0, 1))
    open(path, 'wb').write(out)
    return frames


def encode(folder, out, only=None):
    work = tempfile.mkdtemp(prefix='jm_enc_') # (lencod's files, jm_sp's coefficients among them)
    try:
        return encode_in(folder, out, work, only)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def encode_in(folder, out, work, only):
    shutil.copy(os.path.join(JM, 'bin', 'encoder_extended.cfg'), os.path.join(work, 'extended.cfg'))
    shutil.copy(os.path.join(JM, 'bin', 'encoder.cfg'), os.path.join(work, 'high.cfg'))
    failed = 0
    for name, size, frames, settings in ENCODINGS:
        if only and name not in only and not (name == 'jm_sp' and 'jm_sp_switch' in only): # (its sp.dat)
            continue
        w, h, full, _ = SOURCES[size]
        inp = os.path.join(work, '%s_%d.yuv' % (size, frames))
        frames = make_source(folder, size, frames, inp)
        frame = w * h * 3 if settings.get('YUVFormat', 1) == 3 else w * h * 3 // 2 # (decoded: 4:2:0 or 4:4:4, 8 bits)
        cfg = {'ProfileIDC': 88, 'LevelIDC': 40, 'IntraPeriod': 0, 'NumberReferenceFrames': 3, 'SearchRange': 16,
               'Verbose': 0, 'QPISlice': 30, 'QPPSlice': 31, 'InputFile': '"%s"' % os.path.basename(inp),
               'SourceWidth': w, 'SourceHeight': h, 'FramesToBeEncoded': frames, 'OutputFile': '"%s.264"' % name,
               'ReconFile': '"%s_rec.yuv"' % name}
        cfg.update(settings)
        with open(os.path.join(work, name + '.cfg'), 'w') as f:
            f.write(''.join('%s = %s\n' % kv for kv in cfg.items()))
        base = 'high.cfg' if cfg['ProfileIDC'] == 244 else 'extended.cfg'
        r = subprocess.run([LENCOD, '-d', base, '-f', name + '.cfg'], cwd=work, capture_output=True, text=True,
                           errors='replace', timeout=3600)
        stream = os.path.join(work, name + '.264')
        dst = os.path.join(out, name)
        os.makedirs(dst, exist_ok=True)
        dec = os.path.join(dst, name + '_jm_dec.yuv')
        if r.returncode or not os.path.exists(stream):
            print('%-18s lencod failed: %s' % (name, (r.stdout + r.stderr)[-300:]))
            failed += 1
            continue
        shutil.copy(stream, os.path.join(dst, name + '.264'))
        jm_decode(os.path.join(dst, name + '.264'), dec, work)
        ok = os.path.exists(dec) and os.path.getsize(dec) == frame * frames
        failed += not ok
        # (where lencod's own pictures differ from what ldecod makes of its stream, the encoder has drifted: the
        # stream still decodes one way, ldecod's, but its pictures may look poor)
        rec = os.path.join(work, name + '_rec.yuv')
        same = ok and os.path.exists(rec) and open(rec, 'rb').read() == open(dec, 'rb').read()
        print('%-20s %s' % (name, ('made, %d frames; ldecod %s lencod' % (frames, 'agrees with' if same else 'differs from'))
                                  if ok else 'ldecod failed'))
    return 1 if failed else 0


def sps_info(stream):
    """The first SPS of an Annex B stream (7.3.2.1.1): (chroma_format_idc, bit depth, cropped width and height,
    matrix_coefficients), or None"""
    data = open(stream, 'rb').read(1 << 20)
    i = 0
    while True:
        i = data.find(b'\x00\x00\x01', i)
        if i < 0 or i + 4 > len(data):
            return None
        if data[i + 3] & 31 == 7:
            break
        i += 3
    rbsp, zeros = bytearray(), 0
    for b in data[i + 4:i + 4 + 4096]:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        rbsp.append(b)
        zeros = zeros + 1 if b == 0 else 0
    bits, pos = ''.join(format(b, '08b') for b in rbsp), [0]

    def u(n):
        v = int(bits[pos[0]:pos[0] + n] or '0', 2)
        pos[0] += n
        return v

    def ue():
        z = 0
        while pos[0] < len(bits) and bits[pos[0]] == '0':
            z += 1
            pos[0] += 1
        pos[0] += 1
        return (1 << z) - 1 + u(z)

    def se():
        k = ue()
        return (k + 1) // 2 if k & 1 else -(k // 2)

    profile = u(8)
    u(16)
    ue()
    cf, depth = 1, 8
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
        cf = ue()
        if cf == 3:
            u(1)
        depth = ue() + 8
        ue()
        u(1)
        if u(1): # seq_scaling_matrix_present_flag
            for k in range(8 if cf != 3 else 12):
                if u(1):
                    last = nxt = 8
                    for j in range(16 if k < 6 else 64):
                        if nxt:
                            nxt = (last + se() + 256) % 256
                        last = nxt or last
    ue()
    poc_type = ue()
    if poc_type == 0:
        ue()
    elif poc_type == 1:
        u(1)
        se()
        se()
        for _ in range(ue()):
            se()
    ue()
    u(1)
    w, hm = (ue() + 1) * 16, ue() + 1
    frame_mbs_only = u(1)
    h = hm * 16 * (2 - frame_mbs_only)
    if not frame_mbs_only:
        u(1)
    u(1)
    if u(1): # frame cropping, in chroma sample units
        cx, cy = (1, 2 - frame_mbs_only) if cf in (0, 3) else (2, 2 * (2 - frame_mbs_only)) if cf == 1 else (2, 2 - frame_mbs_only)
        l, r, t, b = ue(), ue(), ue(), ue()
        w, h = w - cx * (l + r), h - cy * (t + b)
    matrix = 2
    if u(1): # VUI
        if u(1) and u(8) == 255:
            u(32)
        if u(1):
            u(1)
        if u(1):
            u(4)
            if u(1):
                u(16)
                matrix = u(8)
    return cf, depth, w, h, matrix


def rgb_to_coded_order(stream, path):
    """JM writes 4:4:4 streams coded as G, B, R (matrix_coefficients 0) as R, G, B: back to the coded planes' order"""
    info = sps_info(stream)
    if not info or info[0] != 3 or info[4] != 0:
        return False
    cf, depth, w, h, _ = info
    plane = w * h * (2 if depth > 8 else 1)
    data = open(path, 'rb').read()
    out = bytearray()
    for at in range(0, len(data) - 3 * plane + 1, 3 * plane):
        r, g, b = data[at:at + plane], data[at + plane:at + 2 * plane], data[at + 2 * plane:at + 3 * plane]
        out += g + b + r
    open(path, 'wb').write(out)
    return True


def write_framecrc(stream, path, dest):
    """JM's output (path) as FFmpeg's framecrc lines, each frame's size and Adler-32 (from 0) as gvg --yuv writes
    it (RGB in the coded planes' order): for streams whose YUV would be too big to keep. The frame count, or None."""
    info = sps_info(stream)
    if not info:
        return None
    cf, depth, w, h, matrix = info
    bps = 2 if depth > 8 else 1
    cw, ch = (w, h) if cf == 3 else ((w + 1) // 2, h) if cf == 2 else ((w + 1) // 2, (h + 1) // 2)
    size, plane, rgb = (w * h + 2 * cw * ch) * bps, w * h * bps, cf == 3 and matrix == 0
    lines = []
    with open(path, 'rb') as f:
        while True:
            fr = f.read(size)
            if len(fr) < size:
                break
            if rgb: # R, G, B -> G, B, R
                fr = fr[plane:] + fr[:plane]
            k = len(lines)
            lines.append('0, %10d, %10d,        1, %8d, 0x%08x\n' % (k, k, size, zlib.adler32(fr, 0)))
    with open(dest, 'w') as f:
        f.write('#tb 0: 1/25\n' + ''.join(lines))
    return len(lines)


def jm_decode(stream, out, cwd):
    """JM in a folder of its own (it writes log files there). Paths with spaces survive only quoted in a
    config file, not on its command line."""
    with open(os.path.join(cwd, 'run.cfg'), 'w') as f:
        f.write('InputFile = "%s"\nOutputFile = "%s"\nRefFile = "%s"\nSilent = 1\n' % (
            stream, out, os.path.join(cwd, 'none.yuv')))
    cfg = os.path.join(JM, 'bin', 'decoder.cfg') # (JM's defaults; WriteUV = 1 writes mid-gray chroma for 4:0:0)
    return subprocess.run([LDECOD, '-d', cfg, '-f', 'run.cfg'], cwd=cwd, capture_output=True, text=True,
                          errors='replace', timeout=3600)


def same_file(a, b):
    """'' if the files are the same, else the first differing byte."""
    with open(a, 'rb') as fa, open(b, 'rb') as fb:
        at = 0
        while True:
            x, y = fa.read(1 << 20), fb.read(1 << 20)
            if x != y:
                i = next((j for j in range(min(len(x), len(y))) if x[j] != y[j]), min(len(x), len(y)))
                return 'differs at byte %d (JM %d bytes, reference %d)' % (
                    at + i, os.path.getsize(a), os.path.getsize(b))
            if not x:
                return ''
            at += len(x)


def same_framecrc(path, crc_path):
    """'' if the frames have FFmpeg's sizes and Adler-32s (started at 0), else the first that doesn't."""
    want = [(int(l.split(',')[4]), int(l.split(',')[5], 16)) for l in open(crc_path)
            if l.strip() and not l.startswith('#')]
    with open(path, 'rb') as f:
        for k, (n, crc) in enumerate(want):
            if zlib.adler32(f.read(n), 0) != crc:
                return 'frame %d differs from FFmpeg\'s' % k
        if f.read(1):
            return 'JM has more frames than FFmpeg (%d)' % len(want)
    return ''


def one(folder, name, write, crc_only=False):
    sub = os.path.join(folder, name)
    stream, ref = h264_conformance.find_files(sub)
    if ref and ref.lower().endswith(('_jm_dec.yuv', '_jm_dec.framecrc')): # (JM's own, from --write)
        ref = None
    if not stream or bool(ref) == write:
        return None
    cwd = tempfile.mkdtemp(prefix='jm_')
    out = os.path.join(cwd, 'out.yuv')
    try:
        t = time.time()
        r = jm_decode(stream, out, cwd)
        if not os.path.exists(out) or not os.path.getsize(out):
            return 'JM wrote nothing (exit %d): %s' % (r.returncode, (r.stdout + r.stderr)[-300:])
        if write and crc_only:
            dest = os.path.join(sub, os.path.splitext(os.path.basename(stream))[0] + '_jm_dec.framecrc')
            n = write_framecrc(stream, out, dest)
            return 'wrote %s (%s frames, %.0f s)' % (os.path.basename(dest), n, time.time() - t)
        rgb = rgb_to_coded_order(stream, out)
        if write:
            dest = os.path.join(sub, os.path.splitext(os.path.basename(stream))[0] + '_jm_dec.yuv')
            os.replace(out, dest)
            return 'wrote %s (%d bytes, %.0f s%s)' % (os.path.basename(dest), os.path.getsize(dest), time.time() - t,
                                                     '; RGB, as G, B, R' if rgb else '')
        crc = ref.lower().endswith('.framecrc')
        why = same_framecrc(out, ref) if crc else same_file(out, ref)
        return 'FAIL: ' + why if why else 'ok, JM = ' + ('FFmpeg' if crc else os.path.basename(ref))
    finally:
        for f in os.listdir(cwd):
            os.remove(os.path.join(cwd, f))
        os.rmdir(cwd)


def main():
    args = sys.argv[1:]
    if '--build' in args:
        return build()
    folder = os.path.abspath(args[0])
    only = args[args.index('--only') + 1].split(',') if '--only' in args else None
    if '--encode' in args:
        return encode(folder, os.path.abspath(args[args.index('--encode') + 1]), only)
    jobs = int(args[args.index('--jobs') + 1]) if '--jobs' in args else 6
    write, crc_only = '--write' in args, '--crc' in args
    names = [n for n in sorted(os.listdir(folder), key=str.lower)
             if os.path.isdir(os.path.join(folder, n)) and (only is None or n in only)]
    failed = 0
    with ThreadPoolExecutor(jobs) as pool:
        for name, result in zip(names, pool.map(lambda n: one(folder, n, write, crc_only), names)):
            if result:
                failed += result.startswith(('FAIL', 'JM wrote nothing'))
                print('%-28s %s' % (name, result), flush=True)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
