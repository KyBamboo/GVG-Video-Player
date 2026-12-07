# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Wide colour (scRGB, for displays whose colour Windows manages: HDR or Auto Color Management), on the colour suite
tests\\icc_make.py writes (build\\icccheck):

- every picture through gvg --decode --wide 1 (headroom 1: an advanced-colour SDR display) against gvg --decode
  --colour (an sRGB display): where it comes in wide colour (sRGB-encoded half floats, extended beyond 0..1), its
  values clipped are the 8-bit ones (within 1), and colours outside sRGB are kept (counted); where it doesn't, it's
  a picture that needs nothing (sRGB, or said to be) and the 8-bit one is as it is;
- the HDR pictures (cICP PQ and HLG) through gvg --decode --wide 4, as light, against this file's own reckoning from
  the samples (gvg --decode): ST 2084's EOTF or BT.2100's HLG with its OOTF at 1000 cd/m2, 203 cd/m2 as 1.0, the
  primaries to BT.709's (Bradford to D65 where the white differs), our tone curve per channel onto a headroom of 4
  (unchanged up to 3, the peak at 4);
- the viewer drawing wide-gamut pictures through its scRGB swap chain (gvg --display-wide 2.5) against its 8-bit one
  (--display-profile srgb): the screenshots (taken from the scRGB buffer, SDR white as 255) the same within 1 (but
  where colours outside sRGB are partly transparent: see below).

Usage: wide_check.py [DIR]
"""
import math, os, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
OUT = os.path.join(ROOT, 'build', 'wide_out.bin')


def decode(path, *flags):
    if os.path.exists(OUT):
        os.remove(OUT)
    r = subprocess.run([GVG, '--decode', path, OUT] + list(flags), capture_output=True, timeout=120)
    if not os.path.exists(OUT):
        return None
    d = open(OUT, 'rb').read()
    w, h, depth = struct.unpack('<IIi', d[:12])
    n = w * h * 4
    if depth == -16:
        px = struct.unpack('<%de' % n, d[12:12 + 2 * n])
    elif depth == 16:
        px = struct.unpack('<%dH' % n, d[12:12 + 2 * n])
    else:
        px = d[12:12 + n]
    return w, h, depth, px


def to8(e):
    """A wide colour value (sRGB-encoded, extended) as an 8-bit one: clipped"""
    return int(min(max(e, 0.0), 1.0) * 255 + 0.5)


def linear(e):
    """A wide colour value as light: sRGB's curve, extended (mirrored below 0, carried on above 1)"""
    a = abs(e)
    v = a / 12.92 if a <= 0.04045 else ((a + 0.055) / 1.055) ** 2.4
    return -v if e < 0 else v


# --- the reference for HDR pictures ---

def xyz_of(x, y):
    return [x / y, 1.0, (1 - x - y) / y]


def inv3(m):
    a, b, c = m[0]; d, e, f = m[1]; g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def apply(m, v):
    return [sum(m[i][k] * v[k] for k in range(3)) for i in range(3)]


def to_xyz(p):
    cols = [xyz_of(p[0], p[1]), xyz_of(p[2], p[3]), xyz_of(p[4], p[5])]
    m = [[cols[j][i] for j in range(3)] for i in range(3)]
    s = apply(inv3(m), xyz_of(p[6], p[7]))
    return [[m[i][j] * s[j] for j in range(3)] for i in range(3)]


BRADFORD = [[0.8951, 0.2664, -0.1614], [-0.7502, 1.7135, 0.0367], [0.0389, -0.0685, 1.0296]]


def adapt(src, dst):
    cs, cd = apply(BRADFORD, xyz_of(*src)), apply(BRADFORD, xyz_of(*dst))
    return mul(inv3(BRADFORD), mul([[cd[0] / cs[0], 0, 0], [0, cd[1] / cs[1], 0], [0, 0, cd[2] / cs[2]]], BRADFORD))


P709 = [0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290]
PRIMARIES = {9: [0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290],
             11: [0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.314, 0.351],
             12: [0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290]}


def to_709(code):
    p = PRIMARIES[code]
    return mul(inv3(to_xyz(P709)), mul(adapt(p[6:8], P709[6:8]), to_xyz(p)))


def pq(v):
    m1, m2 = 2610 / 16384, 2523 / 4096 * 128
    c1, c2, c3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    e = v ** (1 / m2)
    return (max(e - c1, 0) / (c2 - c3 * e)) ** (1 / m1)


def hlg(v):
    a, b, c = 0.17883277, 0.28466892, 0.55991073
    return v * v / 3 if v <= 0.5 else (math.exp((v - c) / a) + b) / 12


def tone(x, peak, top):
    k = 0.75 * top
    if x <= k or peak <= top:
        return x
    t, T = (x - k) / (top - k), (peak - k) / (top - k)
    return k + (top - k) * t * (1 + t / (T * T)) / (1 + t)


HDR = {'png_cicp_2020_pq.png': (9, 'pq'), 'png_cicp_p3d65_pq.png': (12, 'pq'), 'png_cicp_dcip3_pq.png': (11, 'pq'),
       'png_cicp_2020_hlg.png': (9, 'hlg')}


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'icccheck')
    pics = os.path.join(folder, 'pictures')
    names = sorted(f for f in os.listdir(pics) if os.path.splitext(f)[1] in ('.png', '.jpg', '.webp'))
    bad = []
    wide_n = plain_n = beyond_total = 0
    for name in names:
        path = os.path.join(pics, name)
        wide, eight = decode(path, '--wide', '1'), decode(path, '--colour')
        if not wide or not eight:
            bad.append('%s: nothing decoded' % name)
            continue
        if wide[2] != -16:
            plain_n += 1
            if wide[3] != eight[3]:
                bad.append('%s: not wide, yet not as the 8-bit one' % name)
            continue
        wide_n += 1
        w, h, _, px = wide
        worst = beyond = 0
        for i in range(w * h):
            a8 = eight[3][4 * i + 3]
            for c in range(3):
                v = px[4 * i + c]
                if v < -1 / 510 or v > 1 + 1 / 510:
                    beyond += 1
                if a8:
                    worst = max(worst, abs(to8(v) - eight[3][4 * i + c]))
            worst = max(worst, abs(int(px[4 * i + 3] * 255 + 0.5) - a8))
        beyond_total += beyond
        if worst > 1:
            bad.append('%s: wide colour clipped is %d from the 8-bit one' % (name, worst))
    print('wide colour, headroom 1: %d pictures in scRGB, as the 8-bit ones clipped (within 1), %d channel values '
          'outside sRGB kept; %d that need nothing, as they are' % (wide_n, beyond_total, plain_n))

    for name, (prim, tf) in HDR.items():
        path = os.path.join(pics, name)
        raw, wide = decode(path), decode(path, '--wide', '4')
        if not raw or not wide or wide[2] != -16:
            bad.append('%s: no wide colour at headroom 4' % name)
            continue
        w, h, depth, s = raw
        top = 1.0 * 4
        m = to_709(prim)
        worst = 0
        hi = 0
        scale = 65535.0 if depth == 16 else 255.0
        for i in range(w * h):
            v = [s[4 * i + c] / scale for c in range(3)]
            if tf == 'pq':
                lin, peak = [pq(x) * 10000 / 203 for x in v], 10000 / 203
            else:
                lin = [hlg(x) for x in v]
                ys = 0.2627 * lin[0] + 0.6780 * lin[1] + 0.0593 * lin[2]
                k = 1000 / 203 * (ys ** 0.2 if ys > 0 else 0)
                lin, peak = [x * k for x in lin], 1000 / 203
            want = [tone(x, peak, top) for x in apply(m, lin)]
            for c in range(3):
                got = linear(wide[3][4 * i + c])
                worst = max(worst, abs(got - want[c]) / max(1.0, abs(want[c])))
                hi += want[c] > 1
        if worst > 0.002:
            bad.append('%s: %.4f from the reference (relative)' % (name, worst))
        print('  %-24s headroom 4: largest difference %.5f (relative), %d channel values above SDR white' % (name, worst, hi))

    shots = 0
    # (with alpha, one whose colours are inside sRGB: where they're outside it and partly transparent, the 8-bit
    # path clips them before they're blended over what's behind, the scRGB one after: they differ there, as they
    # should, pngA_mtx_v4_mixed.png's by up to 15)
    for name in ('png_cicp_p3_srgb.png', 'png_gama_chrm_prophoto.png', 'png_rgb_mab_big_lab.png', 'jpg_mab_big_lab.jpg',
                 'pngA_gray_v2_gamma18.png'):
        path = os.path.join(pics, name)
        a = screenshot(path, ['--display-profile', 'srgb'])
        b = screenshot(path, ['--display-wide', '2.5'])
        if not a or not b or len(a) != len(b):
            bad.append('%s: no screenshot' % name)
            continue
        worst = max(abs(x - y) for x, y in zip(a, b))
        if worst > 1:
            bad.append('%s: the scRGB screenshot is %d from the 8-bit one' % (name, worst))
        shots += 1
    print('viewer: %d pictures drawn through the scRGB swap chain as through the 8-bit one (within 1)' % shots)
    for b in bad:
        print('FAIL', b)
    print('%d failed' % len(bad))
    return 1 if bad else 0


def screenshot(pic, flags):
    """The viewer's screenshot of the picture (RGB bytes), its log checked for the path it took"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    shot = os.path.join(ROOT, 'build', 'wide_shot.png')
    if os.path.exists(shot):
        os.remove(shot)
    r = subprocess.run([GVG] + flags + ['--quit-after', '1.5', '--shot', '1', shot, pic], capture_output=True, timeout=60)
    log = r.stderr.decode('utf-8', 'replace')
    if '--display-wide' in flags and 'swap chain scRGB' not in log:
        return None
    if not os.path.exists(shot):
        return None
    return png_rgb(shot)


def png_rgb(path):
    import zlib
    d = open(path, 'rb').read()
    pos, idat = 8, b''
    while pos < len(d):
        n, t = struct.unpack('>I4s', d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if t == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', body[:10])
        elif t == b'IDAT':
            idat += body
        pos += 12 + n
    raw, bpp = zlib.decompress(idat), (4 if ct == 6 else 3)
    stride, out, prev, i = w * bpp, bytearray(), bytearray(w * bpp), 0
    for _ in range(h):
        f, line = raw[i], bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += line
        prev = line
    return bytes(out)


if __name__ == '__main__':
    sys.exit(main())
