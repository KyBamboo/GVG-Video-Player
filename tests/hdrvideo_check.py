# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HDR and wide-gamut video through the renderer (src\\render.c's ps_yuv_hdr), against this file's own reckoning.

gvg --video-pattern TRANSFER,PRIMARIES,PEAK shows a P010 frame the window's size (no OSD): 8 bands, each a luma ramp
from 64 to 940 (10-bit limited range) across under one chroma (main.c's pattern_chroma, repeated here). Its
screenshot, taken from the swap chain (8-bit; or scRGB read back as an SDR screen shows it: SDR white as 255, above
it clipped), is compared pixel for pixel, in the middle rows of each band, with:

  Y'CbCr to R'G'B' as the renderer's matrix has it (BT.2020's or BT.709's, limited range: 16/255 black, 255/219 and
  255/224 scales, on the P010 values as the GPU reads them), clipped to 0..1; then to light: ST 2084's EOTF (PQ),
  BT.2100's inverse OETF with its OOTF at 1000 cd/m2 (HLG), or BT.1886's gamma 2.4 (SDR), as multiples of 203 cd/m2
  for HDR; the primaries to BT.709's (BT.2020 and P3-D65 share D65's white: the plain matrix); HDR tone-mapped per
  channel onto the top (1 for an SDR display, the headroom for one in wide colour): unchanged up to 0.75 of it, then
  k + (top - k) t (1 + t / T^2) / (1 + t), t and T the value and the peak (the metadata's, else 1000 cd/m2; HLG's
  1000) past k over top - k, and within -top..top (light past the peak it says it has); then for the
  display: HDR with sRGB's curve, SDR with 1/2.4 (as SDR video has always gone out), clipped to 0..1.

In wide colour the swap chain's scRGB is read back too (gvg --shot FILE.half: half floats as they are) and compared
with the light reckoned (times SDR white's scRGB value), above SDR white as well, within 0.5% (or 0.001 SDR white,
where the primaries' matrix cancels light of 100 SDR whites and more to nearly nothing).

Usage: hdrvideo_check.py
"""
import math, os, struct, subprocess, sys, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
SHOT = os.path.join(ROOT, 'build', 'hdrvideo_shot.png')
CHROMA = [(512, 512), (448, 960), (300, 300), (960, 448), (512, 900), (200, 700), (800, 300), (600, 600)]

P709 = [0.64, 0.33, 0.30, 0.60, 0.15, 0.06]
PRIMARIES = {9: [0.708, 0.292, 0.170, 0.797, 0.131, 0.046], 12: [0.680, 0.320, 0.265, 0.690, 0.150, 0.060]}
D65 = (0.3127, 0.3290)


def xyz(x, y):
    return [x / y, 1.0, (1 - x - y) / y]


def inv3(m):
    a, b, c = m[0]; d, e, f = m[1]; g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    return [[(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det],
            [(f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det],
            [(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det]]


def mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def to_xyz(p):
    cols = [xyz(p[0], p[1]), xyz(p[2], p[3]), xyz(p[4], p[5])]
    m = [[cols[j][i] for j in range(3)] for i in range(3)]
    w = xyz(*D65)
    s = [sum(inv3(m)[i][k] * w[k] for k in range(3)) for i in range(3)]
    return [[m[i][j] * s[j] for j in range(3)] for i in range(3)]


def gamut(code):
    if code not in PRIMARIES:
        return [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
    return mul(inv3(to_xyz(P709)), to_xyz(PRIMARIES[code]))


def yuv_matrix(bt2020):
    kr, kb = (0.2627, 0.0593) if bt2020 else (0.2126, 0.0722)
    kg = 1 - kr - kb
    ys, cs, y0, c0 = 255 / 219, 255 / 224, 16 / 255, 128 / 255
    rv, gu, gv, bu = cs * 2 * (1 - kr), cs * 2 * kb * (1 - kb) / kg, cs * 2 * kr * (1 - kr) / kg, cs * 2 * (1 - kb)
    yo = -ys * y0
    return lambda Y, U, V: (ys * Y + rv * V + yo - rv * c0, ys * Y - gu * U - gv * V + yo + (gu + gv) * c0,
                            ys * Y + bu * U + yo - bu * c0)


def pq(v):
    m1, m2, c1, c2, c3 = 2610 / 16384, 2523 / 4096 * 128, 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
    p = v ** (1 / m2)
    return (max(p - c1, 0) / (c2 - c3 * p)) ** (1 / m1) * 10000 / 203


def hlg(v):
    a, b, c = 0.17883277, 0.28466892, 0.55991073
    return v * v / 3 if v <= 0.5 else (math.exp((v - c) / a) + b) / 12


def tone(x, peak, top):
    k = 0.75 * top
    if peak <= top or x <= k:
        return x
    t, T = (x - k) / (top - k), (peak - k) / (top - k)
    return k + (top - k) * t * (1 + t / (T * T)) / (1 + t)


def srgb(l):
    return l * 12.92 if l <= 0.0031308 else 1.055 * l ** (1 / 2.4) - 0.055


def expected(Ycode, chroma, tf, prim, peak, top):
    m = yuv_matrix(prim != 1)
    e = [min(max(v, 0.0), 1.0) for v in m((Ycode << 6) / 65535, (chroma[0] << 6) / 65535, (chroma[1] << 6) / 65535)]
    if tf == 16:
        l = [pq(v) for v in e]
    elif tf == 18:
        l = [hlg(v) for v in e]
        ys = 0.2627 * l[0] + 0.6780 * l[1] + 0.0593 * l[2]
        k = 1000 / 203 * max(ys, 1e-9) ** 0.2
        l = [v * k for v in l]
    else:
        l = [v ** 2.4 for v in e]
    g = gamut(prim)
    l = [sum(g[i][k] * l[k] for k in range(3)) for i in range(3)]
    if tf in (16, 18):
        pk = (peak if tf == 16 and peak else 1000) / 203
        return [round(srgb(min(max(tone(v, pk, top), 0.0), 1.0)) * 255) for v in l]
    return [round(min(max(v, 0.0), 1.0) ** (1 / 2.4) * 255) for v in l]


def srgb_dec(e):
    a = abs(e)
    v = a / 12.92 if a <= 0.04045 else ((a + 0.055) / 1.055) ** 2.4
    return -v if e < 0 else v


def expected_scrgb(Ycode, chroma, tf, prim, peak, top, white):
    """Wide colour: the scRGB the swap chain holds (light times SDR white's scRGB value), unclipped"""
    m = yuv_matrix(prim != 1)
    e = [min(max(v, 0.0), 1.0) for v in m((Ycode << 6) / 65535, (chroma[0] << 6) / 65535, (chroma[1] << 6) / 65535)]
    if tf == 16:
        l = [pq(v) for v in e]
    elif tf == 18:
        l = [hlg(v) for v in e]
        ys = 0.2627 * l[0] + 0.6780 * l[1] + 0.0593 * l[2]
        l = [v * 1000 / 203 * max(ys, 1e-9) ** 0.2 for v in l]
    else:
        l = [v ** 2.4 for v in e]
    g = gamut(prim)
    l = [sum(g[i][k] * l[k] for k in range(3)) for i in range(3)]
    if tf in (16, 18):
        pk = (peak if tf == 16 and peak else 1000) / 203
        return [min(max(tone(v, pk, top), -top), top) * white for v in l]
    # SDR: out as SDR video goes (1/2.4), then taken as sRGB-encoded, as the frame holds it
    return [srgb_dec(math.copysign(abs(v) ** (1 / 2.4), v)) * white for v in l]


def half(h):
    return struct.unpack('<e', struct.pack('<H', h))[0]


def png_rgb(path):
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
    return w, h, bpp, bytes(out)


# transfer, primaries, peak, display (None: SDR; (white, headroom): as for wide colour), what
CASES = [
    (16, 9, 1000, None, 'PQ, BT.2020, MaxCLL 1000, on SDR'),
    (16, 9, 4000, None, 'PQ, BT.2020, peak 4000, on SDR'),
    (16, 9, 0, None, 'PQ, BT.2020, no peak given (1000), on SDR'),
    (16, 12, 1000, None, 'PQ, P3-D65, on SDR'),
    (18, 9, 0, None, 'HLG, BT.2020, on SDR'),
    (14, 9, 0, None, 'SDR, BT.2020, on SDR'),
    (1, 1, 0, None, 'SDR, BT.709 (as it is), on SDR'),
    (16, 9, 1000, (2.5, 4), 'PQ, BT.2020, in wide colour, headroom 4'),
    (18, 9, 0, (2.5, 4), 'HLG, BT.2020, in wide colour, headroom 4'),
    (14, 9, 0, (2.5, 1), 'SDR, BT.2020, in wide colour (Auto Color Management)'),
]


def main():
    bad = 0
    for tf, prim, peak, wide, what in CASES:
        if os.path.exists(SHOT):
            os.remove(SHOT)
        args = [GVG, '--video-pattern', '%d,%d,%d' % (tf, prim, peak), '--quit-after', '1.2', '--shot', '0.8', SHOT]
        if wide:
            args[1:1] = ['--display-wide', '%g,%g' % wide]
        r = subprocess.run(args, capture_output=True, timeout=60)
        log = r.stderr.decode('utf-8', 'replace')
        if not os.path.exists(SHOT):
            print('FAIL %s: no screenshot' % what)
            bad += 1
            continue
        if wide and 'swap chain scRGB' not in log and tf != 1:
            print('FAIL %s: not in wide colour' % what)
            bad += 1
        w, h, bpp, px = png_rgb(SHOT)
        W, H = w & ~1, h & ~1
        top = wide[1] if wide else 1
        worst, off, n = 0, 0, 0
        for band in range(8):
            row = (2 * band + 1) * H // 16  # (the band's middle)
            for x in range(W):
                Yc = 64 + (876 * x + (W - 1) // 2) // (W - 1)
                want = expected(Yc, CHROMA[band], tf, prim, peak, top)
                i = (row * w + x) * bpp
                got = px[i:i + 3]
                d = max(abs(a - b) for a, b in zip(got, want))
                worst = max(worst, d)
                off += d > 1
                n += 1
        ok = worst <= 2 and off <= n // 100
        bad += not ok
        print('%s %-58s largest difference %d, %d of %d pixels more than 1 off' % ('ok  ' if ok else 'FAIL', what, worst, off, n))
        if wide: # the scRGB itself, above SDR white too
            half_shot = SHOT[:-4] + '.half'
            if os.path.exists(half_shot):
                os.remove(half_shot)
            subprocess.run(args[:-1] + [half_shot], capture_output=True, timeout=60)
            if not os.path.exists(half_shot):
                print('FAIL %s: no scRGB read back' % what)
                bad += 1
                continue
            d = open(half_shot, 'rb').read()
            hw, hh = struct.unpack('<2I', d[:8])
            vals = struct.unpack('<%dH' % (hw * hh * 4), d[8:8 + hw * hh * 8])
            worst_rel, above, over_top = 0.0, 0, 0.0
            for band in range(8):
                row = (2 * band + 1) * (hh & ~1) // 16
                for x in range(hw & ~1):
                    Yc = 64 + (876 * x + ((hw & ~1) - 1) // 2) // ((hw & ~1) - 1)
                    want = expected_scrgb(Yc, CHROMA[band], tf, prim, peak, top, wide[0])
                    got = [half(vals[(row * hw + x) * 4 + c]) for c in range(3)]
                    for a, b in zip(got, want): # (0.5%, or 0.001 SDR white near 0: where the primaries' matrix
                        # cancels light of 100 SDR whites and more to nothing, float precision shows)
                        err = max(abs(a - b) - 0.001 * wide[0], 0)
                        worst_rel = max(worst_rel, err / max(abs(b), 0.05 * wide[0]))
                        above += b > wide[0] * 1.001
                        over_top = max(over_top, a / wide[0])
            ok = worst_rel <= 0.005
            bad += not ok
            print('%s %-58s scRGB: largest difference %.4f (relative), %d values above SDR white, the brightest %.2f '
                  'SDR whites' % ('ok  ' if ok else 'FAIL', '', worst_rel, above, over_top))
    print('%d failed' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
