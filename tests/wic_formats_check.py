# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""wic_formats_check.py - pictures through the viewer's own path (gvg --decode IN OUT --viewer): DDS (written here from
Microsoft's DDS and block compression documentation: uncompressed 32-bit, BC1 with and without its transparent colour,
BC3; decoded by GVG's own DDS decoder, which Windows' took only in part) and a camera's raw file as DNG (Adobe's DNG
specification 1.4: linear RGB, 16 bits), which only Windows' Raw Image Extension renders and our TIFF decoder must
leave to it. (tests/morepics_check.py checks DDS in full, against Direct3D's own decoding.)

DDS must match exactly, but for BC1/BC3's interpolated colours (within 3: implementations round them differently);
the DNG, through the raw renderer's colour matrix and tone curve, must keep its colour bars' colours and a smooth grey
ramp.

Usage: wic_formats_check.py [OUTDIR]   (default build\\wiccheck)
"""
import os, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


# ------------------------------------------------------------------------------------------------------------ DDS

def dds_header(w, h, pf, pitch=None, linear=None):
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | (0x8 if pitch is not None else 0x80000)
    head = struct.pack('<7I', 124, flags, h, w, pitch if pitch is not None else linear, 0, 0) + b'\0' * 44
    return b'DDS ' + head + pf + struct.pack('<4I', 0x1000, 0, 0, 0) + b'\0' * 4


def pf_rgba():
    return struct.pack('<2I4s5I', 32, 0x41, b'\0\0\0\0', 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000)


def pf_fourcc(cc):
    return struct.pack('<2I4s5I', 32, 0x4, cc, 0, 0, 0, 0, 0)


def picture(w, h, alpha):
    """RGBA rows: hue bands across, brightness down; alpha as given (None: a ramp)."""
    px = []
    for y in range(h):
        for x in range(w):
            r, g, b = (x * 255 // max(1, w - 1), y * 255 // max(1, h - 1), (x * 7 + y * 13) & 255)
            a = alpha if alpha is not None else (x + y) * 255 // max(1, w + h - 2)
            px.append((r, g, b, a))
    return px


def write_rgba_dds(path, w, h, px):
    data = b''.join(struct.pack('4B', b, g, r, a) for r, g, b, a in px)
    open(path, 'wb').write(dds_header(w, h, pf_rgba(), pitch=w * 4) + data)


def c565(r, g, b):
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def x565(c):
    r, g, b = c >> 11, (c >> 5) & 63, c & 31
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)


def bc1_block(cols, three):
    """cols: 16 RGBA; returns (8 bytes, the 16 RGBA it decodes to per the documentation's formulas, exact flags)."""
    lum = [r * 3 + g * 6 + b for r, g, b, a in cols]
    hi, lo = cols[lum.index(max(lum))], cols[lum.index(min(lum))]
    c0, c1 = c565(*hi[:3]), c565(*lo[:3])
    if three:
        c0, c1 = min(c0, c1), max(c0, c1)  # c0 <= c1: three colours and transparent black
    elif c0 == c1:
        c1 = c1 - 1 if c1 else 1
        if c0 < c1:
            c0, c1 = c1, c0
    elif c0 < c1:
        c0, c1 = c1, c0
    e0, e1 = x565(c0), x565(c1)
    if c0 > c1:
        pal = [e0 + (255,), e1 + (255,), tuple((2 * a + b) / 3 for a, b in zip(e0, e1)) + (255,),
               tuple((a + 2 * b) / 3 for a, b in zip(e0, e1)) + (255,)]
    else:
        pal = [e0 + (255,), e1 + (255,), tuple((a + b) / 2 for a, b in zip(e0, e1)) + (255,), (0, 0, 0, 0)]
    idx, out = 0, []
    for i, (r, g, b, a) in enumerate(cols):
        if three and a < 128:
            k = 3
        else:
            k = min(range(3 if three else 4), key=lambda j: sum((p - q) ** 2 for p, q in zip(pal[j][:3], (r, g, b))))
        idx |= k << (2 * i)
        out.append((pal[k], k >= 2 and pal[k][3] == 255))
    return struct.pack('<HHI', c0, c1, idx), out


def bc3_alpha(alphas):
    a0, a1 = max(alphas), min(alphas)
    if a0 == a1:
        a0 = min(255, a0 + 1) if a0 < 255 else a0
        a1 = a0 - 1
    pal = [a0, a1] + [((8 - i) * a0 + (i - 1) * a1) / 7 for i in range(2, 8)]
    bits, out = 0, []
    for i, a in enumerate(alphas):
        k = min(range(8), key=lambda j: abs(pal[j] - a))
        bits |= k << (3 * i)
        out.append((pal[k], k >= 2))
    return struct.pack('<BB', a0, a1) + bits.to_bytes(6, 'little'), out


def write_bc_dds(path, w, h, px, kind):
    """kind: 'bc1', 'bc1a' (with transparent texels), 'bc3'. Returns the expected RGBA and which are interpolated."""
    blocks, exp = [], [None] * (w * h)
    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            cols = [px[(by + y) * w + bx + x] for y in range(4) for x in range(4)]
            data, dec = bc1_block(cols, kind == 'bc1a')
            if kind == 'bc3':
                adata, adec = bc3_alpha([c[3] for c in cols])
                data = adata + data
                dec = [((p[0], p[1], p[2], ad[0]), ok or aok) for (p, ok), ad, aok in
                       zip(dec, adec, [x[1] for x in adec])]
            for i, d in enumerate(dec):
                exp[(by + i // 4) * w + bx + i % 4] = d
            blocks.append(data)
    cc = b'DXT1' if kind != 'bc3' else b'DXT5'
    open(path, 'wb').write(dds_header(w, h, pf_fourcc(cc), linear=len(b''.join(blocks))) + b''.join(blocks))
    return exp


# ------------------------------------------------------------------------------------------------------------ DNG

BARS = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (0, 1, 1), (1, 0, 1), (1, 1, 0), (1, 1, 1), (0, 0, 0)]


def write_dng(path, w=256, h=128):
    """Linear RGB, 16 bits: colour bars in the top half (at a quarter of full scale), a grey ramp below."""
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            if y < h // 2:
                c = BARS[x * len(BARS) // w]
                v = [int(k * 16383) for k in c]
            else:
                v = [x * 40000 // (w - 1)] * 3
            row += v
        rows.append(struct.pack('<%dH' % len(row), *row))
    data = b''.join(rows)
    # XYZ (D65) -> linear sRGB: the camera's colours are sRGB's
    cm = [3.2406, -1.5372, -0.4986, -0.9689, 1.8758, 0.0415, 0.0557, -0.2040, 1.0570]
    tags = []  # (tag, type, count, value bytes)
    def tag(t, typ, vals):
        fmt = {1: 'B', 2: 's', 3: 'H', 4: 'I', 5: 'II', 10: 'ii'}[typ]
        if typ == 2:
            b = vals.encode() + b'\0'
            tags.append((t, 2, len(b), b))
        elif typ in (5, 10):
            b = b''.join(struct.pack('<' + fmt, *v) for v in vals)
            tags.append((t, typ, len(vals), b))
        else:
            tags.append((t, typ, len(vals), struct.pack('<%d%s' % (len(vals), fmt), *vals)))
    tag(254, 4, [0]); tag(256, 4, [w]); tag(257, 4, [h]); tag(258, 3, [16, 16, 16]); tag(259, 3, [1])
    tag(262, 3, [34892]); tag(271, 2, 'GVG'); tag(272, 2, 'Test'); tag(273, 4, [0]); tag(274, 3, [1])
    tag(277, 3, [3]); tag(278, 4, [h]); tag(279, 4, [len(data)]); tag(284, 3, [1])
    tag(50706, 1, [1, 4, 0, 0]); tag(50707, 1, [1, 1, 0, 0]); tag(50708, 2, 'GVG Test')
    tag(50717, 4, [65535]); tag(50721, 10, [(int(round(v * 10000)), 10000) for v in cm])
    tag(50728, 5, [(1, 1), (1, 1), (1, 1)]); tag(50778, 3, [21])
    tags.sort()
    ifd_off = 8
    n = len(tags)
    extra_off = ifd_off + 2 + n * 12 + 4
    extra, entries = b'', []
    for t, typ, cnt, b in tags:
        if len(b) <= 4:
            entries.append(struct.pack('<HHI', t, typ, cnt) + b.ljust(4, b'\0'))
        else:
            entries.append(struct.pack('<HHII', t, typ, cnt, extra_off + len(extra)))
            extra += b + (b'\0' if len(b) & 1 else b'')
    strip = extra_off + len(extra)
    entries = [e if struct.unpack('<H', e[:2])[0] != 273 else struct.pack('<HHII', 273, 4, 1, strip) for e in entries]
    out = b'II*\0' + struct.pack('<I', ifd_off) + struct.pack('<H', n) + b''.join(entries) + b'\0\0\0\0' + extra + data
    open(path, 'wb').write(out)
    return w, h


# ---------------------------------------------------------------------------------------------------------- check

def viewer_decode(path):
    out = path + '.rgba'
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--decode', path, out, '--viewer'], capture_output=True, timeout=120)
    log = r.stderr.decode('utf-8', 'replace')
    if not os.path.exists(out):
        return None, log
    d = open(out, 'rb').read()
    w, h, depth = struct.unpack('<3I', d[:12])
    return (w, h, [tuple(d[12 + 4 * i:16 + 4 * i]) for i in range(w * h)]), log


def decoder_of(log):
    for l in log.splitlines():
        if 'decoded by' in l:
            return l.split('decoded by', 1)[1].strip()
    return '?'


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'wiccheck')
    os.makedirs(out, exist_ok=True)
    bad = 0
    w, h = 64, 32
    cases = []
    px = picture(w, h, 255)
    p = os.path.join(out, 'rgba_opaque.dds')
    write_rgba_dds(p, w, h, px)
    cases.append((p, [(c, False) for c in px], 0))
    pxa = picture(w, h, None)
    p = os.path.join(out, 'rgba_alpha.dds')
    write_rgba_dds(p, w, h, pxa)
    cases.append((p, [(c, False) for c in pxa], 2))  # (straight from premultiplied: within 2 at low alpha)
    for kind, src in (('bc1', px), ('bc1a', [c[:3] + ((0 if (i % 7) == 0 else 255),) for i, c in enumerate(px)]),
                      ('bc3', pxa)):
        p = os.path.join(out, kind + '.dds')
        exp = write_bc_dds(p, w, h, src, kind)
        cases.append((p, exp, 0))
    for p, exp, tol in cases:
        got, log = viewer_decode(p)
        name = os.path.basename(p)
        if not got:
            print('%-16s FAILED: %s' % (name, log.strip().splitlines()[-1:] or log))
            bad += 1
            continue
        gw, gh, gp = got
        worst = 0
        for (e, interp), g in zip(exp, gp):
            if e[3] == 0 and g[3] == 0:  # transparent: its colour is nothing
                continue
            # interpolated colours within 3; the end points within 1 (5 and 6-bit values widened with rounding
            # rather than by repeating their top bits); colour at low alpha within what premultiplying loses
            t = (3 if interp else max(tol, 1 if '.dds' in p and 'rgba' not in p else 0)) + \
                (-(-255 // max(1, round(e[3]))) if 0 < e[3] < 255 else 0)
            ta = 3 if interp else 0
            dc = max(abs(round(x) - y) for x, y in zip(e[:3], g[:3])) if e[3] >= 16 else 0
            worst = max(worst, dc - t, abs(round(e[3]) - g[3]) - ta)
        ok = (gw, gh) == (w, h) and worst <= 0
        bad += not ok
        print('%-16s %s, %dx%d by %s%s' % (name, 'the same' if ok else 'DIFFERENT', gw, gh, decoder_of(log),
                                          '' if ok else ' (off by %d past the tolerance)' % worst))
    # the raw file
    p = os.path.join(out, 'linear_rgb.dng')
    dw, dh = write_dng(p)
    got, log = viewer_decode(p)
    if not got:
        line = log.strip().splitlines()[-1] if log.strip() else '?'
        print('%-16s FAILED: %s' % ('linear_rgb.dng', line))
        bad += 1
    else:
        gw, gh, gp = got
        sx, sy = gw / dw, gh / dh
        problems = []
        for i, c in enumerate(BARS):
            x0, x1 = int((i + 0.25) * gw / len(BARS)), int((i + 0.75) * gw / len(BARS))
            cells = [gp[y * gw + x] for y in range(int(gh * 0.1), int(gh * 0.4)) for x in range(x0, x1)]
            mean = [sum(p[k] for p in cells) / len(cells) for k in range(3)]
            on = [mean[k] for k in range(3) if c[k]]
            off = [mean[k] for k in range(3) if not c[k]]
            if on and off and min(on) < max(off) + 40:
                problems.append('bar %d %s: %s' % (i, c, [round(m) for m in mean]))
            if not on and max(mean) > 40:
                problems.append('black bar: %s' % [round(m) for m in mean])
        ramp = [gp[int(gh * 0.75) * gw + x] for x in range(gw)]
        grey = max(max(p[:3]) - min(p[:3]) for p in ramp)
        steps = [sum(ramp[x + 1][:3]) - sum(ramp[x][:3]) for x in range(gw - 1)]
        if min(steps) < -3:
            problems.append('the grey ramp goes down (by %d)' % -min(steps))
        if grey > 16:
            problems.append('the grey ramp is coloured (by %d)' % grey)
        if sum(ramp[-1][:3]) - sum(ramp[0][:3]) < 300:
            problems.append('the grey ramp hardly rises')
        bad += bool(problems)
        print('%-16s %s, %dx%d by %s%s' % ('linear_rgb.dng', 'colours right' if not problems else 'WRONG', gw, gh,
                                          decoder_of(log), '' if not problems else ': ' + '; '.join(problems)))
    print('%d wrong' % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
