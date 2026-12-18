# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""morepics_check.py - writes pictures in the simpler formats GVG decodes itself, each from its specification, with
the pixels they hold, and checks gvg --decode (our decoder's own output, at 8 or 16 bits) against them:

  netpbm (pbm, pgm, ppm, pam pages): P1-P7, maxvals 1 to 65535 (scaled), comments, plain and raw, two images in a
          file (the first shown), PAM's tuple types and extra planes, a raster cut short
  QOI    (specification 1.0): an encoder using every chunk (RGB, RGBA, INDEX, DIFF, LUMA, RUN), RGB and RGBA
  TGA    (Truevision 2.0): types 1, 2, 3, 9, 10, 11; 8 and 16-bit indices into 15/16/24/32-bit colour maps from a
          first index; 15/16/24/32-bit and 8/16-bit grey pixels; the four origins; runs crossing rows; version 2.0's
          footer with each Attributes Type, and 1.0 files with alpha bits (all zero: opaque)
  Radiance (File Formats, Picture File Format): flat, old and new run-length scanlines, the eight resolution
          orders, BT.709 primaries given (the PQ of the stored values, within 1), Radiance's own primaries and XYZE
          (through the same colour maths, within 2)

Usage: morepics_check.py [OUTDIR]   (default build\\morepics)
"""
import math, os, random, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def decode(path, extra=()):
    out = path + '.bin'
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--decode', path, out] + list(extra), capture_output=True, timeout=120)
    log = r.stderr.decode('utf-8', 'replace').strip().splitlines()
    if not os.path.exists(out):
        return None, log[-1] if log else '?'
    d = open(out, 'rb').read()
    w, h, depth = struct.unpack('<3I', d[:12])
    n = w * h * 4
    px = list(struct.unpack('<%dB' % n, d[12:12 + n])) if depth == 8 else list(struct.unpack('<%dH' % n, d[12:12 + 2 * n]))
    fmt = next((l.split('decode: ', 1)[1] for l in log if 'decode: ' in l and 'x' in l), '')
    return (w, h, depth, px), fmt


def scale(v, maxval, bits):
    top = 255 if bits == 8 else 65535
    return (v * top + maxval // 2) // maxval


# ------------------------------------------------------------------------------------------------------- netpbm

def pnm_cases(rng):
    cases = []
    w, h = 13, 7
    def grid(maxval, planes):
        return [[[rng.randint(0, maxval) for _ in range(planes)] for _ in range(w)] for _ in range(h)]
    def expect(g, maxval, layout):  # layout: 0 grey, 1 grey+alpha, 2 rgb, 3 rgba
        bits = 16 if maxval > 255 else 8
        top = 255 if bits == 8 else 65535
        px = []
        for row in g:
            for s in row:
                if layout <= 1:
                    c = [scale(s[0], maxval, bits)] * 3
                else:
                    c = [scale(v, maxval, bits) for v in s[:3]]
                a = scale(s[1] if layout == 1 else s[3], maxval, bits) if layout & 1 else top
                px += c + [a]
        return bits, px
    def raw_samples(g, maxval):
        out = b''
        for row in g:
            for s in row:
                for v in s:
                    out += bytes([v]) if maxval < 256 else struct.pack('>H', v)
        return out
    for maxval in (255, 100, 1000, 65535):
        g = grid(maxval, 3)
        head = b'P6\n# a comment\n%d %d\n# another\n%d\n' % (w, h, maxval)
        cases.append(('ppm_raw_%d.ppm' % maxval, head + raw_samples(g, maxval), expect(g, maxval, 2)))
        g1 = grid(maxval, 1)
        cases.append(('pgm_raw_%d.pgm' % maxval, b'P5 %d %d %d\n' % (w, h, maxval) + raw_samples(g1, maxval),
                      expect(g1, maxval, 0)))
    g = grid(15, 3)
    txt = b'P3\n# feep\n%d %d\n15\n' % (w, h) + b'\n'.join(b' '.join(b'%d' % v for s in row for v in s) for row in g)
    cases.append(('ppm_plain.ppm', txt + b'\n', expect(g, 15, 2)))
    g = grid(300, 1)
    txt = b'P2 %d\n# in the middle\n%d 300\n' % (w, h) + b'\n'.join(b'  '.join(b'%d' % s[0] for s in row) for row in g)
    cases.append(('pgm_plain_16.pgm', txt + b'\n', expect(g, 300, 0)))
    # PBM: 1 is black
    bitsg = [[rng.randint(0, 1) for _ in range(w)] for _ in range(h)]
    rows = b''
    for row in bitsg:
        v = 0
        for x, b in enumerate(row):
            v |= b << (7 - x % 8) << (8 * ((w + 7) // 8 - 1 - x // 8))
        rows += v.to_bytes((w + 7) // 8, 'big')
    pbm_exp = (8, [c for row in bitsg for b in row for c in ([0, 0, 0, 255] if b else [255, 255, 255, 255])])
    cases.append(('pbm_raw.pbm', b'P4\n%d %d\n' % (w, h) + rows, pbm_exp))
    plain = b'P1\n%d %d\n' % (w, h) + b'\n'.join(b''.join(b'%d' % b for b in row[:6]) + b' ' +
                                                 b' '.join(b'%d' % b for b in row[6:]) for row in bitsg)
    cases.append(('pbm_plain.pbm', plain + b'\n', pbm_exp))
    # PAM
    for tt, planes, layout, maxval in (('RGB_ALPHA', 4, 3, 255), ('GRAYSCALE_ALPHA', 2, 1, 4000),
                                       ('GRAYSCALE', 1, 0, 255), ('RGB', 4, 2, 255)):  # (RGB with a 4th plane: ignored)
        g = grid(maxval, planes)
        head = b'P7\nWIDTH %d\nHEIGHT %d\nDEPTH %d\nMAXVAL %d\n# comment\nTUPLTYPE %s\nENDHDR\n' % (
            w, h, planes, maxval, tt.encode())
        cases.append(('pam_%s.pam' % tt.lower(), head + raw_samples(g, maxval), expect(g, maxval, layout)))
    bw = [[[rng.randint(0, 1)] for _ in range(w)] for _ in range(h)]
    head = b'P7\nWIDTH %d\nHEIGHT %d\nDEPTH 1\nMAXVAL 1\nTUPLTYPE BLACKANDWHITE\nENDHDR\n' % (w, h)
    cases.append(('pam_bw.pam', head + raw_samples(bw, 1), expect(bw, 1, 0)))  # (0 black in PAM)
    g = grid(255, 2)
    head = b'P7\nWIDTH %d\nHEIGHT %d\nDEPTH 2\nMAXVAL 255\nTUPLTYPE SOMETHING ELSE\nENDHDR\n' % (w, h)
    cases.append(('pam_unknown.pam', head + raw_samples(g, 255), expect(g, 255, 1)))
    # two images: the first
    g, g2 = grid(255, 3), grid(255, 3)
    two = b'P6 %d %d 255\n' % (w, h) + raw_samples(g, 255) + b'P6 %d %d 255\n' % (w, h) + raw_samples(g2, 255)
    cases.append(('ppm_two.ppm', two, expect(g, 255, 2)))
    # cut short: the rows there are, the rest transparent black
    g = grid(255, 3)
    data = b'P6 %d %d 255\n' % (w, h) + raw_samples(g, 255)
    keep = 3 * w * 3 + 5  # three rows, a pixel and a bit
    bits, px = expect(g, 255, 2)
    whole = (3 * w + 1) * 4  # (the pixels complete in the data)
    cases.append(('ppm_short.ppm', data[:len(data) - 3 * w * h + keep], (bits, px[:whole] + [0] * (len(px) - whole))))
    return cases


# ---------------------------------------------------------------------------------------------------------- QOI

def qoi_encode(w, h, px, channels, space=0):
    out = bytearray(b'qoif' + struct.pack('>II', w, h) + bytes([channels, space]))
    seen = [(0, 0, 0, 0)] * 64
    prev = (0, 0, 0, 255)
    run = 0
    for i, p in enumerate(px):
        if p == prev:
            run += 1
            if run == 62 or i == len(px) - 1:
                out.append(0xc0 | (run - 1))
                run = 0
            continue
        if run:
            out.append(0xc0 | (run - 1))
            run = 0
        k = (p[0] * 3 + p[1] * 5 + p[2] * 7 + p[3] * 11) % 64
        if seen[k] == p:
            out.append(k)
        else:
            seen[k] = p
            if p[3] == prev[3]:
                d = [(p[c] - prev[c] + 128) % 256 - 128 for c in range(3)]
                dg = d[1]
                if all(-2 <= x <= 1 for x in d):
                    out.append(0x40 | (d[0] + 2) << 4 | (d[1] + 2) << 2 | (d[2] + 2))
                elif -32 <= dg <= 31 and -8 <= d[0] - dg <= 7 and -8 <= d[2] - dg <= 7:
                    out += bytes([0x80 | (dg + 32), (d[0] - dg + 8) << 4 | (d[2] - dg + 8)])
                else:
                    out += bytes([0xfe, p[0], p[1], p[2]])
            else:
                out += bytes([0xff]) + bytes(p)
        prev = p
    return bytes(out) + b'\0' * 7 + b'\1'


def qoi_cases(rng):
    cases = []
    w, h = 61, 37
    for channels in (3, 4):
        px = []
        for y in range(h):
            for x in range(w):
                if x < 15:  # runs
                    c = (200, 100, 50, 255)
                elif x < 30:  # small steps (DIFF, LUMA)
                    c = ((x * 3 + y) % 256, (x * 5 + y * 2) % 256, (x * 4) % 256, 255)
                elif x < 45:  # a few colours again and again (INDEX)
                    c = [(10, 20, 30, 255), (40, 50, 60, 255), (70, 80, 90, 255)][(x + y) % 3]
                else:  # noise (RGB), and alpha (RGBA)
                    c = (rng.randrange(256), rng.randrange(256), rng.randrange(256),
                         255 if channels == 3 else rng.randrange(256))
                px.append(c)
        cases.append(('qoi_%s.qoi' % ('rgba' if channels == 4 else 'rgb'), qoi_encode(w, h, px, channels, channels - 3),
                      (8, [v for p in px for v in p])))
    long_run = [(1, 2, 3, 255)] * (62 * 3 + 5)
    cases.append(('qoi_runs.qoi', qoi_encode(len(long_run), 1, long_run, 3), (8, [v for p in long_run for v in p])))
    return cases


# ---------------------------------------------------------------------------------------------------------- TGA

def x5(v):
    return v << 3 | v >> 2


def tga_file(itype, depth, w, h, stored, cmap=None, cmap_bits=0, first=0, desc=0, attr=None, rle=False, idtext=b''):
    """stored: the pixels' bytes in stored order, one bytes object each."""
    head = struct.pack('<BBBHHBHHHHBB', len(idtext), 1 if cmap is not None else 0, itype | (8 if rle else 0),
                       first if cmap is not None else 0, len(cmap) if cmap is not None else 0,
                       cmap_bits if cmap is not None else 0, 0, 0, w, h, depth, desc)
    body = idtext + (b''.join(cmap) if cmap is not None else b'')
    if not rle:
        body += b''.join(stored)
    else:  # runs where pixels repeat, raw packets elsewhere, crossing rows freely
        i = 0
        while i < len(stored):
            j = i
            while j + 1 < len(stored) and stored[j + 1] == stored[i] and j - i < 127:
                j += 1
            if j > i:
                body += bytes([0x80 | (j - i)]) + stored[i]
                i = j + 1
                continue
            j = i
            while j + 1 < len(stored) and j - i < 127 and stored[j + 1] != stored[j]:
                j += 1
            body += bytes([j - i]) + b''.join(stored[i:j + 1])
            i = j + 1
    data = head + body
    if attr is not None:  # version 2.0: an extension area and the footer
        ext = bytearray(495)
        ext[0:2] = struct.pack('<H', 495)
        ext[494] = attr
        off = len(data)
        data += bytes(ext) + struct.pack('<II', off, 0) + b'TRUEVISION-XFILE.\0'
    return data


def order(w, h, desc):
    """(x, y) of each stored pixel, from the origin bits (4: right to left, 5: top to bottom)."""
    out = []
    for r in range(h):
        for c in range(w):
            out.append((w - 1 - c if desc & 0x10 else c, r if desc & 0x20 else h - 1 - r))
    return out


def tga_cases(rng):
    cases = []
    w, h = 23, 9
    pic = [[(rng.randrange(256), rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(w)]
           for _ in range(h)]
    for y in range(h):  # some repeats for the runs
        for x in range(5):
            pic[y][x] = (9, 99, 199, 128)
    for depth in (24, 32, 16, 15):
        for desc_o in (0x00, 0x20, 0x10, 0x30):
            for rle in (False, True):
                if depth in (16, 15) and desc_o not in (0, 0x20):
                    continue
                abits = 8 if depth == 32 else 1 if depth == 16 else 0
                stored, expv = [], [0] * (w * h * 4)
                for (x, y) in order(w, h, desc_o):
                    r, g, b, a = pic[y][x]
                    if depth >= 24:
                        stored.append(bytes([b, g, r] + ([a] if depth == 32 else [])))
                        e = (r, g, b, a if depth == 32 else 255)
                    else:
                        v = (r >> 3) << 10 | (g >> 3) << 5 | b >> 3 | (0x8000 if a >= 128 else 0)
                        stored.append(struct.pack('<H', v))
                        e = (x5(r >> 3), x5(g >> 3), x5(b >> 3), (255 if a >= 128 else 0) if depth == 16 else 255)
                    expv[(y * w + x) * 4:(y * w + x) * 4 + 4] = e
                attr = 3 if depth in (32, 16) else None
                name = 'tga_rgb%d_%s%s.tga' % (depth, {0: 'bl', 0x20: 'tl', 0x10: 'br', 0x30: 'tr'}[desc_o],
                                               '_rle' if rle else '')
                cases.append((name, tga_file(2, depth, w, h, stored, desc=desc_o | abits, attr=attr, rle=rle,
                                             idtext=b'gvg'), (8, expv)))
    # attribute types: 0 (no alpha), 4 (premultiplied); a 1.0 file with alpha bits, and one with them all zero
    for attr, tag in ((0, 'attr0'), (4, 'premul'), (None, 'v1'), ('zero', 'v1zero')):
        stored, expv = [], [0] * (w * h * 4)
        for (x, y) in order(w, h, 0x20):
            r, g, b, a = pic[y][x]
            if attr == 'zero':
                a = 0
            if attr == 4:  # stored premultiplied; we give back straight colour
                rp, gp, bp = (r * a + 127) // 255, (g * a + 127) // 255, (b * a + 127) // 255
                stored.append(bytes([bp, gp, rp, a]))
                e = tuple(min(255, (c * 255 + a // 2) // a) if 0 < a < 255 else c for c in (rp, gp, bp)) + (a,)
            else:
                stored.append(bytes([b, g, r, a]))
                e = (r, g, b, 255 if attr in (0, 'zero') else a)
            expv[(y * w + x) * 4:(y * w + x) * 4 + 4] = e
        cases.append(('tga_%s.tga' % tag, tga_file(2, 32, w, h, stored, desc=0x28,
                                                   attr=attr if isinstance(attr, int) else None), (8, expv)))
    # colour-mapped: 8 and 16-bit indices, entries of every size, a first index
    for ibits, ebits, first in ((8, 24, 0), (8, 32, 5), (16, 16, 300), (8, 15, 2)):
        n = 40
        cmap_rgba = [(rng.randrange(256), rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(n)]
        entries, cm_exp = [], []
        for r, g, b, a in cmap_rgba:
            if ebits >= 24:
                entries.append(bytes([b, g, r] + ([a] if ebits == 32 else [])))
                cm_exp.append((r, g, b, a if ebits == 32 else 255))
            else:
                v = (r >> 3) << 10 | (g >> 3) << 5 | b >> 3 | (0x8000 if a >= 128 else 0)
                entries.append(struct.pack('<H', v))
                cm_exp.append((x5(r >> 3), x5(g >> 3), x5(b >> 3), (255 if a >= 128 else 0) if ebits == 16 else 255))
        idx = [[rng.randrange(n) for _ in range(w)] for _ in range(h)]
        for rle in (False, True):
            stored, expv = [], [0] * (w * h * 4)
            for (x, y) in order(w, h, 0):
                k = idx[y][x] + first
                stored.append(bytes([k]) if ibits == 8 else struct.pack('<H', k))
                expv[(y * w + x) * 4:(y * w + x) * 4 + 4] = cm_exp[idx[y][x]]
            alpha = ebits in (32, 16)
            if alpha:
                pass
            else:
                for i in range(3, len(expv), 4):
                    expv[i] = 255
            cases.append(('tga_map%d_%d%s.tga' % (ibits, ebits, '_rle' if rle else ''),
                          tga_file(1, ibits, w, h, stored, cmap=entries, cmap_bits=ebits, first=first,
                                   attr=3 if alpha else None, rle=rle), (8, expv)))
    # grey: 8-bit, and 16-bit with an attribute (alpha) byte
    for depth in (8, 16):
        for rle in (False, True):
            stored, expv = [], [0] * (w * h * 4)
            for (x, y) in order(w, h, 0x20):
                r, g, b, a = pic[y][x]
                stored.append(bytes([r]) if depth == 8 else bytes([r, a]))
                expv[(y * w + x) * 4:(y * w + x) * 4 + 4] = (r, r, r, 255 if depth == 8 else a)
            cases.append(('tga_grey%d%s.tga' % (depth, '_rle' if rle else ''),
                          tga_file(3, depth, w, h, stored, desc=0x20 | (8 if depth == 16 else 0),
                                   attr=3 if depth == 16 else None, rle=rle), (8, expv)))
    return cases


# ----------------------------------------------------------------------------------------------------- Radiance

def rgbe(r, g, b):
    v = max(r, g, b)
    if v < 1e-32:
        return (0, 0, 0, 0)
    m, e = math.frexp(v)
    f = m * 256.0 / v
    return (int(r * f), int(g * f), int(b * f), e + 128)


def unrgbe(c):
    if not c[3]:
        return (0.0, 0.0, 0.0)
    f = math.ldexp(1.0, c[3] - 136)
    return tuple((c[k] + 0.5) * f for k in range(3))


def pq(l):
    if not l > 0:
        return 0
    l = min(1.0, l * 203 / 10000)
    m1, m2, c1, c2, c3 = 2610 / 16384, 2523 / 4096 * 128, 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    p = l ** m1
    return int(((c1 + c2 * p) / (1 + c3 * p)) ** m2 * 65535 + 0.5)


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mat_inv(m):
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def rgb2xyz(c):
    p = [[c[2 * k] / c[2 * k + 1] for k in range(3)], [1, 1, 1],
         [(1 - c[2 * k] - c[2 * k + 1]) / c[2 * k + 1] for k in range(3)]]
    W = [c[6] / c[7], 1, (1 - c[6] - c[7]) / c[7]]
    s = [sum(mat_inv(p)[k][j] * W[j] for j in range(3)) for k in range(3)]
    return [[p[i][k] * s[k] for k in range(3)] for i in range(3)]


def bradford(wx, wy):
    B = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]
    src = [wx / wy, 1, (1 - wx - wy) / wy]
    dst = [0.3127 / 0.3290, 1, (1 - 0.3127 - 0.3290) / 0.3290]
    s = [sum(B[i][j] * src[j] for j in range(3)) for i in range(3)]
    d = [sum(B[i][j] * dst[j] for j in range(3)) for i in range(3)]
    D = [[d[0] / s[0], 0, 0], [0, d[1] / s[1], 0], [0, 0, d[2] / s[2]]]
    return mat_mul(mat_mul(mat_inv(B), D), B)


BT709 = [0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290]


def to709(prim, xyz):
    inv709 = mat_inv(rgb2xyz(BT709))
    if xyz:
        m = mat_mul(inv709, bradford(1 / 3, 1 / 3))
        return [[v / 179 for v in row] for row in m]
    return mat_mul(inv709, mat_mul(bradford(prim[6], prim[7]), rgb2xyz(prim)))


def hdr_scanlines(rows, kind):
    out = b''
    for row in rows:
        m = len(row)
        if kind == 'flat':
            out += b''.join(bytes(c) for c in row)
        elif kind == 'old':  # repeats as run pixels
            i = 0
            while i < m:
                out += bytes(row[i])
                j = i
                while j + 1 < m and row[j + 1] == row[i]:
                    j += 1
                n = j - i
                shift = 0
                while n:
                    out += bytes([1, 1, 1, n & 255])
                    n >>= 8
                i = j + 1
        else:  # new: 2, 2, length, then each component
            out += bytes([2, 2, m >> 8, m & 255])
            for c in range(4):
                comp = [p[c] for p in row]
                i = 0
                while i < m:
                    j = i
                    while j + 1 < m and comp[j + 1] == comp[i] and j - i < 126:
                        j += 1
                    if j - i >= 2:
                        out += bytes([128 + j - i + 1, comp[i]])
                        i = j + 1
                    else:
                        k = i
                        while k + 1 < m and k - i < 127 and not (k + 2 < m and comp[k + 1] == comp[k + 2]):
                            k += 1
                        out += bytes([k - i + 1]) + bytes(comp[i:k + 1])
                        i = k + 1
    return out


ORDERS = ['-Y N +X M', '-Y N -X M', '+Y N -X M', '+Y N +X M', '+X M +Y N', '-X M +Y N', '-X M -Y N', '+X M -Y N']


def hdr_cases(rng):
    cases = []
    W, H = 37, 11  # the picture in Radiance's standard coordinates: x right, y up
    vals = [[(rng.random() * 3, rng.random() * 0.5, rng.random() * 8) for _ in range(W)] for _ in range(H)]
    for y in range(H):
        for x in range(8):
            vals[y][x] = (0.25, 0.5, 1.0)  # runs
    cols = [[rgbe(*vals[y][x]) for x in range(W)] for y in range(H)]
    def file(order, kind, prim=None, xyz=False):
        s = order.split()
        a1, a2 = s[0], s[2]
        n1 = W if a1[1] == 'X' else H
        n2 = W if a2[1] == 'X' else H
        rows = []
        for i in range(n1):
            row = []
            for j in range(n2):
                c1 = i if a1[0] == '+' else n1 - 1 - i
                c2 = j if a2[0] == '+' else n2 - 1 - j
                x, y = (c1, c2) if a1[1] == 'X' else (c2, c1)
                row.append(cols[y][x])
            rows.append(row)
        res = '%s %d %s %d' % (a1, n1, a2, n2)
        head = '#?RADIANCE\nSOFTWARE=gvg test\nFORMAT=32-bit_rle_%s\nEXPOSURE=1.0\n' % ('xyze' if xyz else 'rgbe')
        if prim:
            head += 'PRIMARIES=%s\n' % ' '.join('%.4f' % v for v in prim)
        return (head + '\n' + res + '\n').encode() + hdr_scanlines(rows, kind)
    def expect(m):
        px = []
        for y in range(H - 1, -1, -1):
            for x in range(W):
                v = unrgbe(cols[y][x])
                px += [pq(sum(m[c][k] * v[k] for k in range(3))) for c in range(3)] + [65535]
        return px
    ident = to709(BT709, False)
    for k, o in enumerate(ORDERS):
        kind = ['new', 'old', 'flat'][k % 3]
        cases.append(('hdr_%d_%s.hdr' % (k, kind), file(o, kind, prim=BT709), (16, expect(ident), 1)))
    radiance = [0.640, 0.330, 0.290, 0.600, 0.150, 0.060, 0.333, 0.333]
    cases.append(('hdr_default_primaries.hdr', file(ORDERS[0], 'new'), (16, expect(to709(radiance, False)), 2)))
    cases.append(('hdr_xyze.hdr', file(ORDERS[0], 'new', xyz=True), (16, expect(to709(None, True)), 2)))
    return cases


# ---------------------------------------------------------------------------------------------------------- DDS

def dds_header(w, h, pf, dx10=None, linear=0):
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | (0x80000 if linear else 0x8)
    head = struct.pack('<7I', 124, flags, h, w, linear or w * 4, 0, 0) + b'\0' * 44
    out = b'DDS ' + head + pf + struct.pack('<4I', 0x1000, 0, 0, 0) + b'\0' * 4
    if dx10 is not None:
        fmt, alpha_mode = dx10
        out += struct.pack('<5I', fmt, 3, 0, 1, alpha_mode)
    return out


def pf_masks(flags, bits, r, g, b, a):
    return struct.pack('<2I4s5I', 32, flags, b'\0\0\0\0', bits, r, g, b, a)


def pf_cc(cc):
    if isinstance(cc, int):
        return struct.pack('<2I4s5I', 32, 4, struct.pack('<I', cc), 0, 0, 0, 0, 0)
    return struct.pack('<2I4s5I', 32, 4, cc, 0, 0, 0, 0, 0)


def unit(v, maxv, bits):
    return int(v * (255 if bits == 8 else 65535) / maxv + 0.5)


def dds_mask_cases(rng):
    """Legacy masks: (name, flags, bits per pixel, masks R G B A); random pixels, the expected RGBA."""
    w, h = 16, 8
    kinds = [
        ('a8r8g8b8', 0x41, 32, (0xff0000, 0xff00, 0xff, 0xff000000)),
        ('x8r8g8b8', 0x40, 32, (0xff0000, 0xff00, 0xff, 0)),
        ('a8b8g8r8', 0x41, 32, (0xff, 0xff00, 0xff0000, 0xff000000)),
        ('r8g8b8', 0x40, 24, (0xff0000, 0xff00, 0xff, 0)),
        ('r5g6b5', 0x40, 16, (0xf800, 0x7e0, 0x1f, 0)),
        ('a1r5g5b5', 0x41, 16, (0x7c00, 0x3e0, 0x1f, 0x8000)),
        ('a4r4g4b4', 0x41, 16, (0xf00, 0xf0, 0xf, 0xf000)),
        ('a8r3g3b2', 0x41, 16, (0xe0, 0x1c, 0x3, 0xff00)),
        ('a2b10g10r10', 0x41, 32, (0x3ff, 0xffc00, 0x3ff00000, 0xc0000000)),
        ('g16r16', 0x40, 32, (0xffff, 0xffff0000, 0, 0)),
        ('l8', 0x20000, 8, (0xff, 0, 0, 0)),
        ('a8l8', 0x20001, 16, (0xff, 0, 0, 0xff00)),
        ('l16', 0x20000, 16, (0xffff, 0, 0, 0)),
        ('a4l4', 0x20001, 8, (0xf, 0, 0, 0xf0)),
        ('a8', 0x2, 8, (0, 0, 0, 0xff)),
    ]
    cases = []
    for name, flags, bpp, masks in kinds:
        widths = [bin(m).count('1') for m in masks]
        bits = 16 if max(widths) > 8 else 8
        top = 255 if bits == 8 else 65535
        data, exp = b'', []
        for _ in range(w * h):
            v = 0
            ch = []
            for m, n in zip(masks, widths):
                if not m:
                    ch.append(None)
                    continue
                c = rng.randrange(1 << n)
                shift = (m & -m).bit_length() - 1
                v |= c << shift
                ch.append(unit(c, (1 << n) - 1, bits))
            data += v.to_bytes(bpp // 8, 'little')
            lum, alpha_only = flags & 0x20000, (flags & 0x2) and not (flags & 0x20040)
            if lum:
                px = [ch[0]] * 3 + [ch[3] if ch[3] is not None else top]
            elif alpha_only:
                px = [top] * 3 + [ch[3]]
            else:
                px = [c if c is not None else 0 for c in ch[:3]] + [ch[3] if ch[3] is not None else top]
            exp += px
        cases.append(('dds_%s.dds' % name, dds_header(w, h, pf_masks(flags, bpp, *masks)) + data, (bits, exp)))
    return cases


def dds_dxgi_cases(rng):
    """DX10 headers with integer formats: random values, the expected RGBA (straight; premultiplied divided back)."""
    w, h = 16, 8
    n = w * h
    cases = []
    def add(name, fmt, data, bits, exp, alpha_mode=0):
        cases.append(('dds_dx10_%s.dds' % name, dds_header(w, h, pf_cc(b'DX10'), (fmt, alpha_mode)) + data, (bits, exp)))
    px = [[rng.randrange(256) for _ in range(4)] for _ in range(n)]
    add('rgba8', 28, b''.join(bytes(p) for p in px), 8, [v for p in px for v in p])
    add('rgba8_srgb', 29, b''.join(bytes(p) for p in px), 8, [v for p in px for v in p])
    add('bgra8', 87, b''.join(bytes([p[2], p[1], p[0], p[3]]) for p in px), 8, [v for p in px for v in p])
    add('bgrx8', 88, b''.join(bytes([p[2], p[1], p[0], p[3]]) for p in px), 8, [v for p in px for v in p[:3] + [255]])
    add('bgra8_opaque', 87, b''.join(bytes([p[2], p[1], p[0], p[3]]) for p in px), 8,
        [v for p in px for v in p[:3] + [255]], alpha_mode=3)
    # premultiplied: stored colour = round(c * a / 255); given back divided (and capped)
    pm = []
    exp = []
    for p in px:
        a = p[3]
        q = [(c * a + 127) // 255 for c in p[:3]]
        pm.append(bytes(q + [a]))
        exp += [min(255, (c * 255 + a // 2) // a) if 0 < a < 255 else c for c in q] + [a]
    add('rgba8_premul', 28, b''.join(pm), 8, exp, alpha_mode=2)
    p16 = [[rng.randrange(65536) for _ in range(4)] for _ in range(n)]
    add('rgba16', 11, b''.join(struct.pack('<4H', *p) for p in p16), 16, [v for p in p16 for v in p])
    add('r16', 56, b''.join(struct.pack('<H', p[0]) for p in p16), 16, [v for p in p16 for v in [p[0]] * 3 + [65535]])
    add('rg16', 35, b''.join(struct.pack('<2H', p[0], p[1]) for p in p16), 16,
        [v for p in p16 for v in [p[0], p[1], 0, 65535]])
    p10 = [[rng.randrange(1024) for _ in range(3)] + [rng.randrange(4)] for _ in range(n)]
    add('rgb10a2', 24, b''.join(struct.pack('<I', p[0] | p[1] << 10 | p[2] << 20 | p[3] << 30) for p in p10), 16,
        [v for p in p10 for v in [unit(c, 1023, 16) for c in p[:3]] + [unit(p[3], 3, 16)]])
    add('r8', 61, bytes(p[0] for p in px), 8, [v for p in px for v in [p[0]] * 3 + [255]])
    add('rg8', 49, b''.join(bytes(p[:2]) for p in px), 8, [v for p in px for v in [p[0], p[1], 0, 255]])
    add('a8', 65, bytes(p[3] for p in px), 8, [v for p in px for v in [255, 255, 255, p[3]]])
    def sn(v):  # 8-bit SNORM to the [0, 255] it shows as
        f = max(-1.0, (v - 256 if v > 127 else v) / 127)
        return int((f + 1) / 2 * 255 + 0.5)
    add('rgba8_snorm', 31, b''.join(bytes(p) for p in px), 8, [sn(v) for p in px for v in p])
    p565 = [(rng.randrange(32), rng.randrange(64), rng.randrange(32)) for _ in range(n)]
    add('b5g6r5', 85, b''.join(struct.pack('<H', r << 11 | g << 5 | b) for r, g, b in p565), 8,
        [v for r, g, b in p565 for v in [unit(r, 31, 8), unit(g, 63, 8), unit(b, 31, 8), 255]])
    p5551 = [(rng.randrange(32), rng.randrange(32), rng.randrange(32), rng.randrange(2)) for _ in range(n)]
    add('b5g5r5a1', 86, b''.join(struct.pack('<H', a << 15 | r << 10 | g << 5 | b) for r, g, b, a in p5551), 8,
        [v for r, g, b, a in p5551 for v in [unit(r, 31, 8), unit(g, 31, 8), unit(b, 31, 8), a * 255]])
    p4 = [[rng.randrange(16) for _ in range(4)] for _ in range(n)]
    add('b4g4r4a4', 115, b''.join(struct.pack('<H', p[3] << 12 | p[0] << 8 | p[1] << 4 | p[2]) for p in p4), 8,
        [v for p in p4 for v in [c * 17 for c in p]])
    return cases


def gpu_decode(path):
    out = path + '.gpu'
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([GVG, '--dds-gpu', path, out], capture_output=True, timeout=120)
    if not os.path.exists(out):
        return None
    d = open(out, 'rb').read()
    w, h = struct.unpack('<2I', d[:8])
    return w, h, list(struct.unpack('<%df' % (w * h * 4), d[8:8 + 16 * w * h]))


def bc7_block(rng, mode):
    b = bytearray(rng.randbytes(16))
    if mode == 8:
        b[0] = 0
    else:
        b[0] = (b[0] & ~((2 << mode) - 1) & 255) | (1 << mode)
    return bytes(b)


BC6_MODES = [0, 1, 2, 6, 10, 14, 18, 22, 26, 30, 3, 7, 11, 15, 19, 23, 27, 31]


def bc6_block(rng, mode):
    b = bytearray(rng.randbytes(16))
    if mode < 2:
        b[0] = (b[0] & ~3) | mode
    else:
        b[0] = (b[0] & ~31) | mode
    return bytes(b)


def dds_gpu_cases(rng):
    """Random blocks of every kind (and every BC7 and BC6H mode), and float formats: checked against WARP."""
    cases = []
    w, h = 64, 36  # (144 blocks)
    nb = (w // 4) * (h // 4)
    for name, cc, size in (('bc1', b'DXT1', 8), ('bc2', b'DXT3', 16), ('bc3', b'DXT5', 16), ('bc4u', b'BC4U', 8),
                           ('bc4s', b'BC4S', 8), ('bc5u', b'ATI2', 16), ('bc5s', b'BC5S', 16)):
        blocks = b''.join(rng.randbytes(size) for _ in range(nb))
        cases.append(('dds_%s.dds' % name, dds_header(w, h, pf_cc(cc), linear=len(blocks)) + blocks, name))
    blocks = b''.join(bc7_block(rng, k % 9) for k in range(nb))
    cases.append(('dds_bc7.dds', dds_header(w, h, pf_cc(b'DX10'), (98, 0), linear=len(blocks)) + blocks, 'bc7'))
    for fmt, name in ((95, 'bc6u'), (96, 'bc6s')):
        blocks = b''.join(bc6_block(rng, BC6_MODES[k % len(BC6_MODES)]) for k in range(nb))
        cases.append(('dds_%s.dds' % name, dds_header(w, h, pf_cc(b'DX10'), (fmt, 0), linear=len(blocks)) + blocks,
                      name))
    def floats(n, top):
        return [rng.random() ** 2 * top for _ in range(n)]
    n = w * h
    v = floats(n * 4, 8)
    for k in range(3, len(v), 4):
        v[k] = 1.0
    cases.append(('dds_rgba32f.dds', dds_header(w, h, pf_cc(b'DX10'), (2, 0)) + struct.pack('<%df' % len(v), *v),
                  'float'))
    hv = [rng.randrange(0x7c00) for _ in range(n * 4)]  # (finite halves, alpha 1.0)
    for k in range(3, len(hv), 4):
        hv[k] = 0x3c00
    cases.append(('dds_rgba16f.dds', dds_header(w, h, pf_cc(113)) + struct.pack('<%dH' % len(hv), *hv), 'float'))
    cases.append(('dds_rg11b10f.dds', dds_header(w, h, pf_cc(b'DX10'), (26, 0)) +
                  b''.join(struct.pack('<I', rng.randrange(0x7c0) | rng.randrange(0x7c0) << 11 | rng.randrange(0x3e0) << 22)
                           for _ in range(n)), 'float'))
    cases.append(('dds_rgb9e5.dds', dds_header(w, h, pf_cc(b'DX10'), (67, 0)) +
                  b''.join(struct.pack('<I', rng.randrange(1 << 32)) for _ in range(n)), 'float'))
    cases.append(('dds_r16f.dds', dds_header(w, h, pf_cc(b'DX10'), (54, 0)) +
                  b''.join(struct.pack('<H', rng.randrange(0x7c00)) for _ in range(n)), 'float1'))
    return cases


def check_against_gpu(path, kind, got):
    """Our pixels against WARP's: BC7 exactly, BC1-BC3 within 3, BC4 and BC5 within 1, floats within a PQ step."""
    ref = gpu_decode(path)
    if not ref:
        return 'Direct3D would not read it'
    w, h, f = ref
    gw, gh, depth, gp = got
    if (gw, gh) != (w, h):
        return 'size %dx%d against %dx%d' % (gw, gh, w, h)
    worst, where = 0, None
    for i in range(w * h):
        r = f[4 * i:4 * i + 4]
        if kind.startswith('float') or kind.startswith('bc6'):
            if kind == 'float1':  # (one channel: Direct3D gives it as red, we as grey)
                r = [r[0]] * 3 + [r[3]]
            e = [pq(c) for c in r[:3]] + [int(min(1.0, max(0.0, r[3])) * 65535 + 0.5)]
            tol = 1
        else:
            if kind in ('bc4s', 'bc5s'):
                r = [(c + 1) / 2 for c in r[:3]] + [r[3]]
            if kind.startswith('bc4'):
                r = [r[0]] * 3 + [1.0]
            if kind.startswith('bc5'):
                r = [r[0], r[1], 0.0, 1.0]
            e = [int(min(1.0, max(0.0, c)) * 255 + 0.5) for c in r]
            # BC7 exactly; BC1-BC3's interpolated colours within 3 (the specification's mixes are of real numbers,
            # rounded here; Direct3D's rounding is coarser); BC4 and BC5 within 1
            tol = 0 if kind == 'bc7' else 3 if kind in ('bc1', 'bc2', 'bc3') else 1
        g = gp[4 * i:4 * i + 4]
        if e[3] == 0 and g[3] == 0:
            continue
        d = max(abs(a - b) for a, b in zip(e, g)) - tol
        if d > worst:
            worst, where = d, (i, g, e)
    if worst > 0:
        i, g, e = where
        return 'off by %d past the tolerance at pixel %d (ours %s, Direct3D %s)' % (worst, i, g, e)
    return None


# ---------------------------------------------------------------------------------------------------------- PSD

def packbits(row):
    out, i = b'', 0
    while i < len(row):
        j = i
        while j + 1 < len(row) and row[j + 1] == row[i] and j - i < 127:
            j += 1
        if j > i:
            out += bytes([(257 - (j - i + 1)) & 255, row[i]])
            i = j + 1
            continue
        j = i
        while j + 1 < len(row) and j - i < 127 and not (j + 2 < len(row) and row[j + 1] == row[j + 2]):
            j += 1
        out += bytes([j - i]) + row[i:j + 1]
        i = j + 1
    return out


def psd_file(w, h, depth, mode, planes, comp=0, table=None, resources=b'', merged_alpha=None, psb=False):
    """planes: one bytes object (rows) per channel. merged_alpha: None, 'count' (layer count -1) or 'lr16'."""
    L = (lambda v: struct.pack('>Q', v)) if psb else (lambda v: struct.pack('>I', v))
    out = b'8BPS' + struct.pack('>H', 2 if psb else 1) + b'\0' * 6 + struct.pack('>HIIHH', len(planes), h, w, depth, mode)
    out += struct.pack('>I', len(table)) + table if table else struct.pack('>I', 0)
    out += struct.pack('>I', len(resources)) + resources
    if merged_alpha == 'count':
        info = L(2) + struct.pack('>h', -1)
        out += L(len(info)) + info
    elif merged_alpha == 'lr16':
        block = b'8BIM' + b'Lr16' + L(4) + struct.pack('>h', -1) + b'\0\0'
        sect = L(0) + struct.pack('>I', 0) + block
        out += L(len(sect)) + sect
    else:
        out += L(0)
    rb = (w * depth + 7) // 8
    out += struct.pack('>H', comp)
    if comp == 0:
        out += b''.join(planes)
    elif comp == 1:
        rows = [p[y * rb:(y + 1) * rb] for p in planes for y in range(h)]
        packed = [packbits(r) for r in rows]
        out += b''.join(struct.pack('>I' if psb else '>H', len(p)) for p in packed) + b''.join(packed)
    else:
        import zlib
        out += zlib.compress(b''.join(planes))
    return out


def resource(rid, data):
    return b'8BIM' + struct.pack('>H', rid) + b'\0\0' + struct.pack('>I', len(data)) + data + (b'\0' if len(data) & 1 else b'')


def lab_srgb(L, a, b):
    fy = (L + 16) / 116
    f = [fy + a / 500, fy, fy - b / 200]
    wpt = [0.9642, 1.0, 0.8249]
    xyz = [wpt[i] * (f[i] ** 3 if f[i] > 6 / 29 else 3 * (6 / 29) ** 2 * (f[i] - 4 / 29)) for i in range(3)]
    m = [[3.1338561, -1.6168667, -0.4906146], [-0.9787684, 1.9161415, 0.0334540], [0.0719453, -0.2289914, 1.4052427]]
    out = []
    for i in range(3):
        v = sum(m[i][k] * xyz[k] for k in range(3))
        v = 0 if v <= 0 else 1 if v >= 1 else 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
        out.append(v)
    return out


def psd_cases(rng):
    cases = []
    w, h = 21, 9
    n = w * h
    def chan(bits):
        if bits == 8:
            return bytes(rng.randrange(256) for _ in range(n))
        return b''.join(struct.pack('>H', rng.randrange(65536)) for _ in range(n))
    def s8(p, i):
        return p[i]
    def s16(p, i):
        return struct.unpack('>H', p[2 * i:2 * i + 2])[0]
    for comp in (0, 1, 2):
        r, g, b, a = chan(8), chan(8), chan(8), chan(8)
        cases.append(('psd_rgb_c%d.psd' % comp, psd_file(w, h, 8, 3, [r, g, b], comp),
                      (8, [v for i in range(n) for v in (r[i], g[i], b[i], 255)])))
        cases.append(('psd_rgba_c%d.psd' % comp, psd_file(w, h, 8, 3, [r, g, b, a], comp, merged_alpha='count'),
                      (8, [v for i in range(n) for v in (r[i], g[i], b[i], a[i])])))
    r, g, b, a, x = chan(8), chan(8), chan(8), chan(8), chan(8)
    cases.append(('psd_rgb_extra_channel.psd', psd_file(w, h, 8, 3, [r, g, b, x], 1),  # (an alpha channel, not see-through)
                  (8, [v for i in range(n) for v in (r[i], g[i], b[i], 255)])))
    r, g, b, a = chan(16), chan(16), chan(16), chan(16)
    cases.append(('psd_rgb16_lr16.psd', psd_file(w, h, 16, 3, [r, g, b, a], 1, merged_alpha='lr16'),
                  (16, [v for i in range(n) for v in (s16(r, i), s16(g, i), s16(b, i), s16(a, i))])))
    cases.append(('psb_rgb16.psb', psd_file(w, h, 16, 3, [r, g, b], 1, psb=True),
                  (16, [v for i in range(n) for v in (s16(r, i), s16(g, i), s16(b, i), 65535)])))
    gr = chan(8)
    cases.append(('psd_grey.psd', psd_file(w, h, 8, 1, [gr], 1), (8, [v for i in range(n) for v in (gr[i],) * 3 + (255,)])))
    for mode, name in ((7, 'multichannel'), (8, 'duotone')):
        cases.append(('psd_%s.psd' % name, psd_file(w, h, 8, mode, [gr, chan(8)], 0),
                      (8, [v for i in range(n) for v in (gr[i],) * 3 + (255,)])))
    table = bytes(rng.randrange(256) for _ in range(768))
    idx = bytes(rng.randrange(40) for _ in range(n))
    cases.append(('psd_indexed.psd', psd_file(w, h, 8, 2, [idx], 1, table=table, resources=resource(1047, struct.pack('>H', 7))),
                  (8, [v for i in range(n) for v in (table[idx[i]], table[256 + idx[i]], table[512 + idx[i]],
                                                     0 if idx[i] == 7 else 255)])))
    bits = bytes(rng.randrange(256) for _ in range(((w + 7) // 8) * h))
    rbw = (w + 7) // 8
    bexp = []
    for y in range(h):
        for x in range(w):
            v = 0 if (bits[y * rbw + x // 8] >> (7 - x % 8)) & 1 else 255
            bexp += [v, v, v, 255]
    cases.append(('psd_bitmap.psd', psd_file(w, h, 1, 0, [bits], 1), (8, bexp)))
    # Lab, 8 and 16-bit (through the same Lab -> sRGB arithmetic: within 1)
    for depth in (8, 16):
        Lc, ac, bc = chan(depth), chan(depth), chan(depth)
        exp = []
        for i in range(n):
            if depth == 8:
                L, A, B = Lc[i] / 255 * 100, ac[i] - 128, bc[i] - 128
            else:
                L, A, B = s16(Lc, i) / 65535 * 100, (s16(ac, i) - 32768) / 256, (s16(bc, i) - 32768) / 256
            top = 255 if depth == 8 else 65535
            exp += [int(c * top + 0.5) for c in lab_srgb(L, A, B)] + [top]
        cases.append(('psd_lab%d.psd' % depth, psd_file(w, h, depth, 9, [Lc, ac, bc], 1), (depth, exp, 1)))
    # 32-bit floats: linear light, through PQ
    fl = [[rng.random() ** 2 * 4 for _ in range(n)] for _ in range(3)]
    planes = [struct.pack('>%df' % n, *c) for c in fl]
    cases.append(('psd_rgb32.psd', psd_file(w, h, 32, 3, planes, 0),
                  (16, [v for i in range(n) for v in [pq(struct.unpack('>f', struct.pack('>f', fl[c][i]))[0]) for c in range(3)] + [65535]], 1)))
    # CMYK: checked as ink (gvg --decode --cmyk), 0 none: the file's 255 - v
    c, m, y, k = chan(8), chan(8), chan(8), chan(8)
    cases.append(('psd_cmyk.psd', psd_file(w, h, 8, 4, [c, m, y, k], 1),
                  (8, [255 - p[i] for i in range(n) for p in (c, m, y, k)], 0, ['--cmyk'])))
    return cases


# ------------------------------------------------------------------------------------------------------ OpenEXR

def exr_attr(name, typ, value):
    return name.encode() + b'\0' + typ.encode() + b'\0' + struct.pack('<I', len(value)) + value


def exr_header(chans, dw, vw, comp=0, tiles=None, prim=None, extra=b''):
    cl = b''.join(n.encode() + b'\0' + struct.pack('<IB3xII', t, 0, xs, ys) for n, t, xs, ys in sorted(chans)) + b'\0'
    h = exr_attr('channels', 'chlist', cl) + exr_attr('compression', 'compression', bytes([comp]))
    h += exr_attr('dataWindow', 'box2i', struct.pack('<4i', *dw)) + exr_attr('displayWindow', 'box2i', struct.pack('<4i', *vw))
    h += exr_attr('lineOrder', 'lineOrder', b'\0') + exr_attr('pixelAspectRatio', 'float', struct.pack('<f', 1))
    h += exr_attr('screenWindowCenter', 'v2f', struct.pack('<2f', 0, 0)) + exr_attr('screenWindowWidth', 'float', struct.pack('<f', 1))
    if tiles:
        h += exr_attr('tiles', 'tiledesc', struct.pack('<IIB', tiles[0], tiles[1], tiles[2]))
    if prim:
        h += exr_attr('chromaticities', 'chromaticities', struct.pack('<8f', *prim))
    return h + extra


def half_bits(v):
    return struct.unpack('<H', struct.pack('<e', v))[0]


def exr_rows(chans, values, x0, x1, y):
    """One row's data (channels alphabetical); values[name](x, y) gives each sample."""
    out = b''
    for n, t, xs, ys in sorted(chans):
        if y % ys:
            continue
        for x in range(x0, x1 + 1):
            if x % xs:
                continue
            v = values[n](x, y)
            out += struct.pack('<H', half_bits(v)) if t == 1 else struct.pack('<f', v) if t == 2 else struct.pack('<I', int(v))
    return out


def exr_scanline_file(chans, values, dw, vw, prim=None, comp=0):
    head = exr_header(chans, dw, vw, comp=comp, prim=prim)
    out = struct.pack('<II', 20000630, 2) + head + b'\0'
    rows = list(range(dw[1], dw[3] + 1))
    table_at = len(out)
    out += b'\0' * 8 * len(rows)
    offs = []
    for y in rows:
        offs.append(len(out))
        d = exr_rows(chans, values, dw[0], dw[2], y)
        out += struct.pack('<iI', y, len(d)) + d
    return out[:table_at] + b''.join(struct.pack('<Q', o) for o in offs) + out[table_at + 8 * len(rows):]


def exr_tiled_file(chans, values, dw, tw, th):
    """Tiles of level 0, then a level 1 (mipmap) the decoder must skip."""
    head = exr_header(chans, dw, dw, tiles=(tw, th, 1))
    out = struct.pack('<II', 20000630, 2 | 0x200) + head + b'\0'
    W, H = dw[2] - dw[0] + 1, dw[3] - dw[1] + 1
    tiles = [(tx, ty, 0) for ty in range((H + th - 1) // th) for tx in range((W + tw - 1) // tw)]
    tiles += [(tx, ty, 1) for ty in range(((H + 1) // 2 + th - 1) // th) for tx in range(((W + 1) // 2 + tw - 1) // tw)]
    table_at = len(out)
    out += b'\0' * 8 * len(tiles)
    offs = []
    for tx, ty, lv in tiles:
        offs.append(len(out))
        if lv:
            d = b'\x55' * 64  # (junk of the wrong size: never read)
        else:
            x0, y0 = dw[0] + tx * tw, dw[1] + ty * th
            x1, y1 = min(x0 + tw - 1, dw[2]), min(y0 + th - 1, dw[3])
            d = b''.join(exr_rows(chans, values, x0, x1, y) for y in range(y0, y1 + 1))
        out += struct.pack('<4iI', tx, ty, lv, lv, len(d)) + d
    return out[:table_at] + b''.join(struct.pack('<Q', o) for o in offs) + out[table_at + 8 * len(tiles):]


def exr_cases(rng):
    cases = []
    W, H = 19, 11
    vals = {c: {(x, y): rng.random() ** 2 * 6 for x in range(-8, 40) for y in range(-8, 30)} for c in 'RGBA'}
    for x in vals['A']:
        vals['A'][x] = rng.random()
    def get(c, kind):  # the sample as stored (halves rounded through the half format)
        def f(x, y):
            v = vals[c][(x, y)]
            return struct.unpack('<e', struct.pack('<e', v))[0] if kind == 1 else struct.unpack('<f', struct.pack('<f', v))[0]
        return f
    def expect(dw, vw, rgb_of, alpha_of, m):
        px = []
        for y in range(vw[1], vw[3] + 1):
            for x in range(vw[0], vw[2] + 1):
                if dw[0] <= x <= dw[2] and dw[1] <= y <= dw[3]:
                    c = rgb_of(x, y)
                    a = alpha_of(x, y)
                    px += [pq(sum(m[i][k] * c[k] for k in range(3))) for i in range(3)] + [int(min(1, max(0, a)) * 65535 + 0.5)]
                else:
                    px += [0, 0, 0, 0]
        return px
    ident = to709(BT709, False)
    dw = (0, 0, W - 1, H - 1)
    for t, name in ((1, 'half'), (2, 'float')):
        chans = [(c, t, 1, 1) for c in 'RGBA']
        values = {c: get(c, t) for c in 'RGBA'}
        cases.append(('exr_rgba_%s.exr' % name, exr_scanline_file(chans, values, dw, dw),
                      (16, expect(dw, dw, lambda x, y: [values[c](x, y) for c in 'RGB'], values['A'], ident), 1)))
    chans = [(c, 1, 1, 1) for c in 'RGB']
    values = {c: get(c, 1) for c in 'RGB'}
    dwo, vwo = (3, 2, 3 + W - 1, 2 + H - 1), (0, 0, W + 5, H + 4)
    cases.append(('exr_windows.exr', exr_scanline_file(chans, values, dwo, vwo),
                  (16, expect(dwo, vwo, lambda x, y: [values[c](x, y) for c in 'RGB'], lambda x, y: 1.0, ident), 1)))
    prim = [0.68, 0.32, 0.265, 0.69, 0.15, 0.06, 0.3127, 0.3290]  # (Display P3's)
    cases.append(('exr_p3.exr', exr_scanline_file(chans, values, dw, dw, prim=prim),
                  (16, expect(dw, dw, lambda x, y: [values[c](x, y) for c in 'RGB'], lambda x, y: 1.0, to709(prim, False)), 1)))
    lay = [('beauty.' + c, 1, 1, 1) for c in 'RGB'] + [('depth.Z', 2, 1, 1)]
    lv = {'beauty.' + c: get(c, 1) for c in 'RGB'}
    lv['depth.Z'] = lambda x, y: 99.0
    cases.append(('exr_layer.exr', exr_scanline_file(lay, lv, dw, dw),
                  (16, expect(dw, dw, lambda x, y: [lv['beauty.' + c](x, y) for c in 'RGB'], lambda x, y: 1.0, ident), 1)))
    yv = {'Y': get('G', 1)}
    cases.append(('exr_luminance.exr', exr_scanline_file([('Y', 1, 1, 1)], yv, dw, dw),
                  (16, expect(dw, dw, lambda x, y: [yv['Y'](x, y)] * 3, lambda x, y: 1.0, ident), 1)))
    # luminance/chroma, chroma 2x2 (taken from its nearest sample)
    wl = rgb2xyz(BT709)[1]
    ry = lambda x, y: struct.unpack('<e', struct.pack('<e', vals['R'][(x, y)] / 3 - 0.4))[0]
    by = lambda x, y: struct.unpack('<e', struct.pack('<e', vals['B'][(x, y)] / 3 - 0.4))[0]
    lc = {'Y': get('G', 1), 'RY': ry, 'BY': by}
    def lc_rgb(x, y):
        Y = lc['Y'](x, y)
        cx, cy = x - x % 2, y - y % 2
        R, B = Y * (ry(cx, cy) + 1), Y * (by(cx, cy) + 1)
        return [R, (Y - R * wl[0] - B * wl[2]) / wl[1], B]
    cases.append(('exr_lumchroma.exr', exr_scanline_file([('Y', 1, 1, 1), ('RY', 1, 2, 2), ('BY', 1, 2, 2)], lc, dw, dw),
                  (16, expect(dw, dw, lc_rgb, lambda x, y: 1.0, ident), 1)))
    # tiled, with a mipmap level to skip
    chans = [(c, 1, 1, 1) for c in 'RGBA']
    values = {c: get(c, 1) for c in 'RGBA'}
    cases.append(('exr_tiled.exr', exr_tiled_file(chans, values, dw, 8, 4),
                  (16, expect(dw, dw, lambda x, y: [values[c](x, y) for c in 'RGB'], values['A'], ident), 1)))
    return cases


def exr_refusals():
    """A compressed file: refused, and why."""
    chans = [(c, 1, 1, 1) for c in 'RGB']
    values = {c: (lambda x, y: 0.5) for c in 'RGB'}
    return [('exr_zip.exr', exr_scanline_file(chans, values, (0, 0, 7, 3), (0, 0, 7, 3), comp=3), 'not published')]


# ---------------------------------------------------------------------------------------------------------- SVG

def svg_checks(out):
    """Drawings Direct2D draws for us: their size as drawn, and colours inside shapes (away from antialiased edges)."""
    import gzip
    basic = ('<?xml version="1.0"?>\n<svg xmlns="http://www.w3.org/2000/svg" width="100" height="50">'
             '<rect x="0" y="0" width="50" height="50" fill="#ff0000"/>'
             '<circle cx="75" cy="25" r="20" fill="rgb(0,0,255)"/></svg>')
    import base64
    import ctypes
    import zlib

    def chunk(kind, d):
        return struct.pack('>I', len(d)) + kind + d + struct.pack('>I', zlib.crc32(kind + d))
    green = base64.b64encode(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 4, 4, 8, 2, 0, 0, 0))
                             + chunk(b'IDAT', zlib.compress((b'\0' + b'\0\xff\0' * 4) * 4)) + chunk(b'IEND', b''))
    name = ctypes.create_unicode_buffer(85)
    ctypes.windll.kernel32.LCIDToLocaleName(ctypes.windll.kernel32.GetUserDefaultUILanguage(), name, 85, 0)
    language = name.value.split('-')[0].encode()  # what a <switch> goes by

    def bar(x, colour, more=b''):
        return b'<rect x="%d" width="20" height="100" fill="%s" %s/>' % (x, colour, more)
    red, blue = b'#ff0000', b'#0000ff'
    cases = [
        # name, data, (width, height), [(x, y, (r, g, b, a)) in drawing units, scaled to the size drawn]
        ('svg_basic.svg', basic.encode(), (1024, 512), [(25, 25, (255, 0, 0, 255)), (75, 25, (0, 0, 255, 255)),
                                                        (98, 2, (None, None, None, 0))]),
        ('svg_basic.svgz', gzip.compress(basic.encode()), (1024, 512), [(25, 25, (255, 0, 0, 255)),
                                                                        (75, 25, (0, 0, 255, 255))]),
        ('svg_viewbox.svg', b'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 200 100">'
                            b'<rect width="100" height="100" fill="#00ff00"/></svg>', (1024, 512),
         [(50, 50, (0, 255, 0, 255)), (150, 50, (None, None, None, 0))]),
        ('svg_inches.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="2in" height="1in" viewBox="0 0 2 1">'
                           b'<rect x="1" width="1" height="1" fill="#ffff00"/></svg>', (1024, 512),
         [(1.5, 0.5, (255, 255, 0, 255)), (0.5, 0.5, (None, None, None, 0))]),
        ('svg_styles.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><defs><style type="text/css">'
                           b'<![CDATA[ /* .r{fill:#000} */ @media print { rect { fill: #111 } } @import "x.css"; '
                           b'rect{fill:#0000ff}.hide{opacity:0}\n.r, .q , #n{ fill : #ff0000 ; } .r.b{fill:#00ff00}'
                           b'#top{fill:#ffff00}.imp{fill:#ff00ff !important}.v{fill:var(--x)} g .r{fill:'
                           b'#222} .u{fill:url("#g")} ]]>'
                           b'</style><linearGradient id="g"><stop stop-color="#00ffff"/></linearGradient></defs>'
                           b'<rect class="hide" width="200" height="100"/><rect class="r" width="20" height="100"/>'
                           b'<rect class="x r&#32;b" x="20" width="20" height="100"/>'
                           b'<rect class="b r" x="20" width="20" height="100"/>'
                           b'<rect id="top" class="r" x="40" width="20" height="100"/>'
                           b'<rect class="r" style="fill:#808080" x="60" width="20" height="100"/>'
                           b'<rect class="imp" style="fill:#808080" x="80" width="20" height="100"/>'
                           b"<rect class='v' x='100' width='20' height='100'/><rect class=\"u\" x=\"120\" width=\"20\" height=\"100\"/>"
                           b'<rect x="140" width="20" height="100" fill="#ffffff"/></svg>', (1024, 512),
         [(10, 50, (255, 0, 0, 255)), (30, 50, (0, 255, 0, 255)), (50, 50, (255, 255, 0, 255)), (70, 50, (128, 128, 128, 255)),
          (90, 50, (255, 0, 255, 255)), (110, 50, (0, 0, 255, 255)), (130, 50, (0, 255, 255, 255)), (150, 50, (0, 0, 255, 255)),
          (180, 50, (0, 0, 0, 0))]),
        # links as SVG 2 writes them (href) and as 1.1 did (xlink:href); with both, the first counts
        ('svg_links.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><style>.s{opacity:1}</style><defs>'
                          b'<rect id="r" width="20" height="100" fill="#ff0000"/>'
                          b'<rect id="b" width="20" height="100" fill="#0000ff"/>'
                          b'<g id="two"><use href="#r"/></g><linearGradient id="y"><stop stop-color="#ffff00"/>'
                          b'</linearGradient>'
                          b'<linearGradient id="l" href="#y"/><radialGradient id="c" href="#y"/></defs>'
                          b'<use href="#r"/><use x="20" xlink:href="#r" href="#b" xmlns:xlink="http://www.w3.org/1999/xlink"/>'
                          b'<use href = \'#b\' x="40" xmlns:xlink="http://www.w3.org/1999/xlink" xlink:href="#r"></use>'
                          b'<use xmlns:xlink="http://www.w3.org/1999/xlink" x="60" xlink:href="#r"/>'
                          b'<image x="80" width="20" height="100" preserveAspectRatio="none" href="data:image/png;base64,' + green + b'"/>'
                          b'<rect x="100" width="20" height="100" fill="url(#l)"/>'
                          b'<rect x="120" width="20" height="100" fill="url(#c)"/>'
                          b'<use x="140"\n  href="#two"\n/><use class="s" href="#b" style="stroke:none" x="160"/>'
                          b'<!-- <use href="#r" x="180"/> -->'
                          b'<a href="#r"/></svg>', (1024, 512),
         [(10, 50, (255, 0, 0, 255)), (30, 50, (0, 0, 255, 255)), (50, 50, (0, 0, 255, 255)), (70, 50, (255, 0, 0, 255)),
          (90, 50, (0, 255, 0, 255)), (110, 50, (255, 255, 0, 255)), (130, 50, (255, 255, 0, 255)), (150, 50, (255, 0, 0, 255)),
          (170, 50, (0, 0, 255, 255)), (190, 50, (0, 0, 0, 0))]),
        # symbols: drawn where they're used only, fitted and cut to the size given there, though hidden themselves; and
        # what's in an <a>
        ('svg_symbols.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><svg style="display:none">'
                            b'<style>.no{display:none}</style><symbol id="s" class="no" viewBox="0 0 10 10">'
                            b'<rect x="-5" y="-5" width="20" height="20" fill="#ff0000"/>'
                            b'<rect width="5" height="5" fill="#0000ff"/></symbol>'
                            b'<symbol id="t" viewBox="0 0 20 10" preserveAspectRatio="none">'
                            b'<use href="#s" width="10" height="10"/>'
                            b'<a><use href="#s" x="10" width="10" height="10"/></a></symbol></svg>'
                            b'<use href="#s" x="10" y="10" width="40" height="80"/>'
                            b'<use href="#t" x="60" y="20" width="60" height="60"/>'
                            b'<q:symbol xmlns:q="http://www.w3.org/2000/svg" id="u" viewBox="0 0 1 1">'
                            b'<q:rect width="1" height="1"/></q:symbol>'
                            b'<use href="#u" x="130" width="20" height="20" fill="#00ff00"/>'
                            b'<a href="https://example.invalid/" target="_blank">'
                            b'<rect x="160" width="20" height="100" fill="#ffff00"/></a></svg>',
         (1024, 512),
         [(15, 35, (0, 0, 255, 255)), (45, 35, (255, 0, 0, 255)), (15, 65, (255, 0, 0, 255)), (30, 14, (255, 0, 0, 255)),
          (30, 6, (0, 0, 0, 0)), (5, 50, (0, 0, 0, 0)),
          (55, 50, (0, 0, 0, 0)), (65, 30, (0, 0, 255, 255)), (85, 30, (255, 0, 0, 255)), (95, 30, (0, 0, 255, 255)),
          (115, 70, (255, 0, 0, 255)),
          (90, 85, (0, 0, 0, 0)), (140, 10, (0, 255, 0, 255)), (140, 30, (0, 0, 0, 0)), (170, 50, (255, 255, 0, 255)),
          (190, 50, (0, 0, 0, 0))]),
        # <switch>: the first that's for everyone or for this user's language, and that could be drawn
        ('svg_switch.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><switch>'
                           b'<foreignObject width="20" height="20">'
                           b'<div xmlns="http://www.w3.org/1999/xhtml"><a>x</a></div></foreignObject>' + bar(0, red) + bar(0, blue) + b'</switch>'
                           b'<switch>' + bar(20, blue, b'systemLanguage="xx"') + bar(20, red, b'systemLanguage="yy, %s-ZZ"' % language.upper())
                           + bar(20, blue) + b'</switch><switch>' + bar(40, blue, b'systemLanguage="%sx,x%s"' % (language, language))
                           + bar(40, blue, b'requiredExtensions="http://example.invalid/"') + b'<switch>' + bar(40, blue, b'systemLanguage="xx"')
                           + bar(40, red) + b'</switch>' + bar(40, blue) + b'</switch><switch>' + bar(60, blue, b'systemLanguage="xx"')
                           + b'</switch><switch><title>t</title><g systemLanguage="xx">' + bar(0, red, b'id="r"') + b'</g></switch>'
                           b'<use href="#r" x="80"/></svg>', (1024, 512),
         [(10, 50, (255, 0, 0, 255)), (30, 50, (255, 0, 0, 255)), (50, 50, (255, 0, 0, 255)), (70, 50, (0, 0, 0, 0)),
          (90, 50, (255, 0, 0, 255))]),
        ('svg_big.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="8000" height="1000">'
                        b'<rect width="8000" height="1000" fill="#808080"/></svg>', (4096, 512),
         [(4000, 500, (128, 128, 128, 255))]),
        ('svg_text.svg', b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100">'
                         b'<rect width="200" height="100" fill="white"/><text x="10" y="80" fill="red" '
                         b'font-family="Consolas" font-size="100">\xe2\x96\x88</text><text x="100" y="50">Hello</text></svg>',
         (1024, 512), [(20, 50, (255, 0, 0, 255)), (55, 80, (255, 0, 0, 255)), (80, 50, (255, 255, 255, 255))]),
    ]
    bad = 0
    for name, data, size, samples in cases:
        p = os.path.join(out, name)
        open(p, 'wb').write(data)
        got, fmt = decode(p)
        if not got:
            print('  %s: FAILED (%s)' % (name, fmt))
            bad += 1
            continue
        w, h, depth, px = got
        problems = []
        if (w, h) != size:
            problems.append('drawn at %dx%d, expected %dx%d' % (w, h, size[0], size[1]))
        else:
            # drawing units to pixels: from the case's own width (its viewBox's for 'inches')
            units_w = {'svg_inches.svg': 2, 'svg_viewbox.svg': 200, 'svg_big.svg': 8000}.get(name, 100 if 'basic' in name else 200)
            s = w / units_w
            for x, y, want in samples:
                i = (int(y * s) * w + int(x * s)) * 4
                g = px[i:i + 4]
                if any(wv is not None and abs(wv - gv) > 2 for wv, gv in zip(want, g)):
                    problems.append('at (%g, %g): %s, expected %s' % (x, y, g, want))
        if name == 'svg_basic.svg' and not problems:  # the gradient's steady rise
            pass
        if problems:
            print('  %s: %s [%s]' % (name, '; '.join(problems), fmt))
            bad += 1
    # a gradient: steadily rising from black to white along a row
    grad = (b'<svg xmlns="http://www.w3.org/2000/svg" width="256" height="16"><defs><linearGradient id="g">'
            b'<stop offset="0" stop-color="black"/><stop offset="1" stop-color="white"/></linearGradient></defs>'
            b'<rect width="256" height="16" fill="url(#g)"/></svg>')
    p = os.path.join(out, 'svg_gradient.svg')
    open(p, 'wb').write(grad)
    got, fmt = decode(p)
    if not got:
        print('  svg_gradient.svg: FAILED (%s)' % fmt)
        bad += 1
    else:
        w, h, depth, px = got
        row = [px[((h // 2) * w + x) * 4] for x in range(w)]
        drops = sum(1 for a, b in zip(row, row[1:]) if b < a)
        if drops or row[0] > 8 or row[-1] < 247:
            print('  svg_gradient.svg: not a steady rise (from %d to %d, %d drops)' % (row[0], row[-1], drops))
            bad += 1
    # broken: refused
    p = os.path.join(out, 'svg_broken.svg')
    open(p, 'wb').write(b'<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"><rect width="5"')
    got, msg = decode(p)
    if got:
        print('  svg_broken.svg: drawn, though it is broken')
        bad += 1
    print('%-9s %3d files, %3d as they should be' % ('SVG', len(cases) + 2, len(cases) + 2 - bad))
    return bad


# --------------------------------------------------------------------------------------------------------- check

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'morepics')
    os.makedirs(out, exist_ok=True)
    rng = random.Random(7)
    groups = [('netpbm', pnm_cases(rng)), ('QOI', qoi_cases(rng)), ('TGA', tga_cases(rng)), ('Radiance', hdr_cases(rng)),
              ('DDS', dds_mask_cases(rng) + dds_dxgi_cases(rng)), ('PSD', psd_cases(rng)), ('OpenEXR', exr_cases(rng))]
    bad = 0
    # DDS against Direct3D's own decoding (WARP): block-compressed and float formats
    good = 0
    gpu_cases = dds_gpu_cases(rng)
    for name, data, kind in gpu_cases:
        p = os.path.join(out, name)
        open(p, 'wb').write(data)
        got, fmt = decode(p)
        why = check_against_gpu(p, kind, got) if got else 'FAILED (%s)' % fmt
        if why:
            print('  %s: %s [%s]' % (name, why, fmt))
            bad += 1
        else:
            good += 1
    print('%-9s %3d files, %3d the same as Direct3D' % ('DDS (D3D)', len(gpu_cases), good))
    for gname, cases in groups:
        good = 0
        for case in cases:
            name, data, exp = case
            bits, px = exp[0], exp[1]
            tol = exp[2] if len(exp) > 2 else 0
            extra = exp[3] if len(exp) > 3 else ()
            p = os.path.join(out, name)
            open(p, 'wb').write(data)
            got, fmt = decode(p, extra)
            if not got:
                print('  %s: FAILED (%s)' % (name, fmt))
                bad += 1
                continue
            w, h, depth, gp = got
            if depth != bits or len(gp) != len(px):
                print('  %s: %d-bit, %d samples; expected %d-bit, %d' % (name, depth, len(gp), bits, len(px)))
                bad += 1
                continue
            worst = max(abs(a - b) for a, b in zip(gp, px))
            if worst > tol:
                i = next(k for k, (a, b) in enumerate(zip(gp, px)) if abs(a - b) > tol)
                print('  %s: DIFFERENT, by up to %d (first at pixel %d: %s, expected %s) [%s]' % (
                    name, worst, i // 4, gp[i - i % 4:i - i % 4 + 4], px[i - i % 4:i - i % 4 + 4], fmt))
                bad += 1
                continue
            good += 1
        print('%-9s %3d files, %3d the same' % (gname, len(cases), good))
    bad += svg_checks(out)
    # refused, with the reason
    for name, data, why in exr_refusals():
        p = os.path.join(out, name)
        open(p, 'wb').write(data)
        got, msg = decode(p)
        if got or why not in msg:
            print('  %s: expected a refusal saying "%s", got %s' % (name, why, 'pixels' if got else repr(msg)))
            bad += 1
        else:
            print('%-9s refused as it should be: %s' % (name, msg.split(': ')[-1][:100]))
    print('%d wrong' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
