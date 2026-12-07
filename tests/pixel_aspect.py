# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The pixels' shape the player shows pictures in, and the window's size from it: QuickTime's and ISO/IEC 14496-12's
pixel aspect ratio ('pasp': horizontal and vertical spacing), Matroska's DisplayWidth and DisplayHeight (the size the
picture, after PixelCrop, is shown at; DisplayUnit 0-2 a size, 3 a display aspect ratio, 4 unknown, so ignored), and
otherwise the bitstream's own (DV's from its system and its 16:9 flag).

gvg --compare FILE --software --container-crop --yuv OUT --frames 1 logs the first picture's size, pixel aspect and
display size; this checks them on
- ProRes files that tests/prores_enc.py writes (its frame header saying 4:3, or nothing), with and without 'pasp', a
  'clap' as well, and in Matroska with and without a display size of every unit, and with PixelCrop;
- the real files in build\\samples that have a 'pasp' or a Matroska display size, and every DV file there.
The container's shape is over the bitstream's (as FFmpeg takes it); the display is the part shown, its width scaled
by the pixel aspect, rounded to the nearest. FFmpeg's pixel aspect (a black box, ffprobe, where it's there) is
compared too: where it differs, that's said, not failed.

Usage: pixel_aspect.py [--gvg EXE] [--ffprobe EXE] [--samples DIR] [--out DIR] [--no-ffmpeg]"""
import argparse, glob, os, re, struct, subprocess, sys
from fractions import Fraction

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
import prores_enc  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument('--gvg', default=os.path.join(ROOT, 'build', 'gvg.exe'))
ap.add_argument('--ffprobe', default=os.path.join(ROOT, 'build', 'ffmpeg', 'bin', 'ffprobe.exe'))
ap.add_argument('--samples', default=os.path.join(ROOT, 'build', 'samples'))
ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'clap_tests'))
ap.add_argument('--no-ffmpeg', action='store_true')
args = ap.parse_args()
os.makedirs(args.out, exist_ok=True)
use_ffmpeg = not args.no_ffmpeg and os.path.exists(args.ffprobe)


def boxes(data, at, end):
    while at + 8 <= end:
        size, kind = struct.unpack_from('>I4s', data, at)
        head = 8
        if size == 1:
            size, head = struct.unpack_from('>Q', data, at + 8)[0], 16
        elif size == 0:
            size = end - at
        if size < head or at + size > end:
            return
        yield kind, at + head, at + size
        at += size


def mov_shape(path):
    """The first video sample entry's 'pasp' (h, v), or None"""
    data = open(path, 'rb').read()
    found = []

    def walk(at, end):
        for kind, b, e in boxes(data, at, end):
            if kind in (b'moov', b'trak', b'mdia', b'minf', b'stbl'):
                walk(b, e)
            elif kind == b'hdlr' and data[b + 4:b + 8] != b'dhlr' and data[b + 8:b + 12] != b'vide':
                return  # (not a video track; QuickTime's data handler, in minf, doesn't say)
            elif kind == b'stsd' and not found:
                for ek, eb, ee in boxes(data, b + 8, e):
                    found.append(None)
                    if ee - eb >= 78:
                        for ck, cb, ce in boxes(data, eb + 78, ee):
                            if ck == b'pasp' and ce - cb >= 8:
                                found[-1] = struct.unpack_from('>II', data, cb)
                    break
    walk(0, len(data))
    return found[0] if found else None


def vint(data, at, marker):
    first = data[at]
    n = 1
    while n <= 8 and not first & (0x80 >> (n - 1)):
        n += 1
    v = first if marker else first & (0xFF >> n)
    for k in range(1, n):
        v = v << 8 | data[at + k]
    return v, at + n, (not marker and v == (1 << (7 * n)) - 1)


def mkv_shape(path):
    """The first video track's {'pixel': (w, h), 'crop': (l, t, r, b), 'display': (w, h), 'unit': n}, or None"""
    data = open(path, 'rb').read(1 << 22)

    def elements(at, end):
        while at < end:
            try:
                eid, at2, _ = vint(data, at, True)
                size, at3, unknown = vint(data, at2, False)
            except IndexError:
                return
            yield eid, at3, end if unknown else min(at3 + size, end)
            at = end if unknown else at3 + size

    def uint(b, e):
        return int.from_bytes(data[b:e], 'big')
    for eid, b, e in elements(0, len(data)):
        if eid != 0x18538067:
            continue
        for sid, sb, se in elements(b, e):
            if sid == 0x1F43B675:
                return None
            if sid != 0x1654AE6B:
                continue
            for tid, tb, te in elements(sb, se):
                if tid != 0xAE:
                    continue
                kind, video = None, None
                for k, kb, ke in elements(tb, te):
                    if k == 0x83:
                        kind = uint(kb, ke)
                    elif k == 0xE0:
                        video = {}
                        for v, vb, ve in elements(kb, ke):
                            video[v] = uint(vb, ve)
                if kind == 1 and video is not None:
                    return {'pixel': (video.get(0xB0, 0), video.get(0xBA, 0)),
                            'crop': tuple(video.get(i, 0) for i in (0x54CC, 0x54BB, 0x54DD, 0x54AA)),
                            'display': (video.get(0x54B0), video.get(0x54BA)), 'unit': video.get(0x54B2, 0)}
    return None


def container_par(path, shown):
    """The container's pixel aspect for the part shown (w, h), as a Fraction, or None (none given)"""
    ext = os.path.splitext(path)[1].lower()
    if ext in ('.mov', '.mp4', '.m4v'):
        p = mov_shape(path)
        return Fraction(p[0], p[1]) if p and p[0] and p[1] else None
    if ext in ('.mkv', '.webm'):
        m = mkv_shape(path)
        if m and m['display'][0] and m['display'][1] and m['unit'] <= 3:
            return Fraction(m['display'][0] * shown[1], m['display'][1] * shown[0])
    return None


DV_PAR = {(True, False): Fraction(16, 15), (True, True): Fraction(64, 45),
          (False, False): Fraction(8, 9), (False, True): Fraction(32, 27)}


def dv_shape(path):
    """A DV file's first frame's (625/50, 16:9), from its header block's DSF and APT and its VAUX source control
    pack (0x61): DISP, PC2's low 3 bits, BCSYS, PC3's low 2. 16:9 (squeezed into 720): DVCPRO's (APT 1; SMPTE 314M
    table 14) 001, or 010; consumer DV's type 0 (IEC 61880) 010, type 1 (ETSI EN 300 294; ITU-R BT.1119 table 2)
    111, "16:9 full format (anamorphic)". None if there's no frame or pack."""
    data = open(path, 'rb').read(8 << 20)
    at = data.find(b'\x1f\x07\x00')
    while at >= 0 and (data[at + 3] & 0x3F) != 0x3F:  # (a header block's reserved bits are ones)
        at = data.find(b'\x1f\x07\x00', at + 1)
    if at < 0:
        return None
    pal = bool(data[at + 3] & 0x80)
    apt = data[at + 4] & 7
    frame = data[at:at + (144000 if pal else 120000)]
    for blk in range(len(frame) // 80):
        b = frame[blk * 80:(blk + 1) * 80]
        if (b[0] >> 5) != 2:  # VAUX blocks
            continue
        for p in range(15):
            pk = b[3 + 5 * p:8 + 5 * p]
            if pk[0] == 0x61:
                disp, bcsys = pk[2] & 7, pk[3] & 3
                wide = disp in (1, 2) if apt == 1 else disp == 7 if bcsys == 1 else disp == 2
                return pal, wide
    return pal, False


def ours(path):
    """gvg's first picture: (shown w, h, pixel aspect Fraction or None, display (w, h), log)"""
    out = os.path.join(args.out, 'aspect.yuv')
    cmd = [args.gvg, '--compare', path, '--software', '--container-crop', '--yuv', out, '--frames', '1']
    p = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=600)
    log = p.stdout + p.stderr
    m = re.search(r'yuv: first picture (\d+)x(\d+), pixel aspect (\d+):(\d+), display (\d+)x(\d+)', log)
    if not m:
        return None, log
    w, h, n, d, dw, dh = (int(v) for v in m.groups())
    return (w, h, Fraction(n, d) if n and d else None, (dw, dh)), log


def ffmpeg_par(path):
    """ffprobe's sample aspect ratio for the video (the stream's, else the frames'), a Fraction, or why not"""
    p = subprocess.run([args.ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                        'stream=sample_aspect_ratio', '-of', 'csv=p=0', path], capture_output=True, text=True,
                       errors='replace', timeout=600)
    m = re.match(r'(\d+):(\d+)', p.stdout.strip())
    if not m:  # (none for the stream: the first frame's, as FFmpeg's players take it then)
        q = subprocess.run([os.path.join(os.path.dirname(args.ffprobe), 'ffmpeg.exe'), '-hide_banner', '-i', path,
                            '-frames:v', '1', '-vf', 'showinfo', '-f', 'null', '-'], capture_output=True, text=True,
                           errors='replace', timeout=600)
        m = re.search(r'sar:(\d+)/(\d+)', q.stderr)
        if not m:
            return p.stdout.strip() or 'nothing'
    n, d = int(m.group(1)), int(m.group(2))
    return Fraction(n, d) if n and d else 'unknown (%d:%d)' % (n, d)


def check(path, want_par, how):
    """want_par(shown w, h, log): the pixel aspect to expect, a Fraction (None: 1:1, or what the decoder says isn't
    known here). (verdict, what, ours)"""
    got, log = ours(path)
    if got is None:
        return 'refused', 'gvg decodes nothing', None
    w, h, par, (dw, dh) = got
    shape = par or Fraction(1)  # (a decoder's 0:0: square)
    want = want_par(w, h, log)
    if want is not None and shape != want:
        return 'FAIL', 'pixel aspect %s, not %s (%s)' % (shape, want, how), None
    if (dw, dh) != ((w * shape.numerator + shape.denominator // 2) // shape.denominator, h):
        return 'FAIL', '%dx%d shown at %s:%s, but the display is %dx%d' % (w, h, shape.numerator, shape.denominator,
                                                                          dw, dh), None
    return 'ok', '%dx%d at %d:%d shown as %dx%d (%s)' % (w, h, shape.numerator, shape.denominator, dw, dh, how), shape


def made_up():
    """ProRes files with pixel shapes of every kind: (name, path, want_par, how)"""
    out = []

    def fixed(f):
        return lambda w, h, log: f

    def frames(aspect, stripped=False):
        return [prores_enc.encode(prores_enc.Config(width=128, height=72, chroma=2, limit=16384, aspect=aspect,
                                                    stripped=stripped), seed=k) for k in range(2)]
    header43 = Fraction(4 * 72, 3 * 128)  # the frame header's 4:3 picture: 3:4 pixels
    f43, f0 = frames(2), frames(0)
    for name, fr, pasp, clap, want, how in (
            ('header43', f43, None, None, header43, 'the frame header: 4:3'),
            ('header43_pasp11', f43, (1, 1), None, Fraction(1), "'pasp' 1:1 over the header's 4:3"),
            ('header43_pasp21', f43, (2, 1), None, Fraction(2), "'pasp' 2:1 over the header's 4:3"),
            ('header0_pasp43', f0, (4, 3), None, Fraction(4, 3), "'pasp' 4:3, the header saying nothing"),
            ('header0_pasp_zero', f0, (0, 1), None, Fraction(1), "'pasp' 0:1, ignored"),
            ('clap_pasp', f43, (4, 3), (112, 1, 64, 1, 0, 1, 0, 1), Fraction(4, 3), "'clap' 112x64 and 'pasp' 4:3")):
        path = os.path.join(args.out, 'asp_%s.mov' % name)
        prores_enc.write_mov(path, fr, pasp=pasp, clap=clap)
        out.append(('mov_' + name, path, fixed(want), how))
    s43 = frames(2, True)
    for name, display, crop, want, how in (
            ('no_display', None, None, header43, "no display size: the header's 4:3"),
            ('display_pixel', (128, 72, None), None, Fraction(1), 'display 128x72, the pixel size'),
            ('display_256x72', (256, 72, None), None, Fraction(2), 'display 256x72'),
            ('display_cm', (34, 18, 1), None, Fraction(34 * 72, 18 * 128), 'display 34x18 cm'),
            ('display_dar', (16, 9, 3), None, Fraction(1), 'display aspect ratio 16:9'),
            ('display_dar43', (4, 3, 3), None, header43, 'display aspect ratio 4:3'),
            ('display_unknown', (256, 72, 4), None, header43, 'display 256x72 in unknown units, ignored'),
            ('crop_display', (224, 64, None), (6, 4, 10, 4), Fraction(2), 'PixelCrop to 112x64, display 224x64'),
            ('taller_track', (128, 80, None), None, Fraction(1), 'a track of 128x80 for 72 lines, display 128x80'),
            ('taller_track_wide', (256, 80, None), None, Fraction(2), 'a track of 128x80 for 72 lines, display 256x80')):
        path = os.path.join(args.out, 'asp_mkv_%s.mkv' % name)
        prores_enc.write_mkv(path, s43, display=display, crop=crop, pixel=(128, 80) if 'taller' in name else None)
        out.append(('mkv_' + name, path, fixed(want), how))
    return out


def dv_bits():
    """A real 625/50 frame (build\\samples\\dv\\dropout.dv's first) written with every APT, BCSYS and DISP"""
    src = os.path.join(args.samples, 'dv', 'dropout.dv')
    if not os.path.exists(src):
        return []
    data = open(src, 'rb').read(1 << 20)
    at = data.find(b'\x1f\x07\x00')
    frame = data[at:at + 144000]
    out = []
    for apt in (0, 1):
        for bcsys in (0, 1):
            for disp in range(8):
                f = bytearray(frame)
                for o in range(0, len(f), 80):
                    if (f[o] >> 5) == 0:  # header blocks: APT
                        f[o + 4] = (f[o + 4] & ~7) | apt
                    elif (f[o] >> 5) == 2:  # VAUX blocks: the source control packs' DISP and BCSYS
                        for q in range(15):
                            if f[o + 3 + 5 * q] == 0x61:
                                f[o + 5 + 5 * q] = (f[o + 5 + 5 * q] & ~7) | disp
                                f[o + 6 + 5 * q] = (f[o + 6 + 5 * q] & ~3) | bcsys
                name = 'dvbits_apt%d_bcsys%d_disp%d' % (apt, bcsys, disp)
                path = os.path.join(args.out, name + '.dv')
                open(path, 'wb').write(bytes(f) * 3)
                out.append((name, path, lambda w, h, log, p=path: DV_PAR[dv_shape(p)],
                            'APT %d, BCSYS %d, DISP %d%d%d' % (apt, bcsys, disp >> 2, disp >> 1 & 1, disp & 1)))
    return out


def real():
    out = []
    own = os.path.join(ROOT, 'build', 'testmedia', 'dv')  # (tests' own DV files)
    for p in sorted(glob.glob(os.path.join(args.samples, '**', '*'), recursive=True)) + sorted(glob.glob(os.path.join(own, '*'))):
        ext = os.path.splitext(p)[1].lower()
        if not os.path.isfile(p) or ext not in ('.mov', '.mp4', '.m4v', '.mkv', '.webm', '.dv', '.dif', '.avi'):
            continue
        is_dv = os.path.basename(os.path.dirname(p)).lower() == 'dv' or ext in ('.dv', '.dif')
        if ext in ('.mov', '.mp4', '.m4v'):
            pasp = mov_shape(p)
            given = 'pasp %d:%d' % pasp if pasp and pasp[0] and pasp[1] else None
        elif ext in ('.mkv', '.webm'):
            m = mkv_shape(p)
            given = 'display %sx%s, unit %d' % (m['display'] + (m['unit'],)) if m and m['display'][0] else None
        else:
            given = None
        if not given and not is_dv:
            continue

        def want(w, h, log, p=p):
            c = container_par(p, (w, h))
            if c is not None:
                return c
            if re.search(r'dv: [^,]*, (DV|DVCPRO|DVCPRO50) (625/50|525/60) ', log):
                shape = dv_shape(p)
                return DV_PAR[shape] if shape else None
            return None  # (DVCPRO HD's: as its decoder gives it)
        out.append((os.path.relpath(p, args.samples) if p.startswith(args.samples) else os.path.relpath(p, ROOT), p,
                    want, given or "the bitstream's"))
    return out


failed = 0
for stage, cases in (('made-up files (tests/prores_enc.py)', made_up()),
                     ("DV's 16:9 bits (a real frame with each APT, BCSYS and DISP)", dv_bits()),
                     ('real files (%s, and build\\testmedia\\dv)' % args.samples, real())):
    print('---', stage)
    for name, path, want, how in cases:
        verdict, why, shape = check(path, want, how)
        ff = ''
        if use_ffmpeg and verdict == 'ok':
            r = ffmpeg_par(path)
            ff = '; FFmpeg the same' if r == shape else '; FFmpeg: ' + (r if isinstance(r, str) else
                                                                     '%d:%d' % (r.numerator, r.denominator))
        print('%-4s %s: %s%s' % (verdict, name, why, ff))
        failed += verdict == 'FAIL'
print('all passed' if not failed else '%d failed' % failed)
sys.exit(1 if failed else 0)
