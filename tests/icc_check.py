# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our colour management (src\\icc.c) on the suite tests\\icc_make.py writes (build\\icccheck):

- every profile's patches through gvg --icc: the PCS values (D50 XYZ) and the sRGB values against the reference
  transform's (the largest differences, per kind of profile: matrix/TRC, grey, lut8/lut16, lutAtoB, Windows');
- every picture (PNG with iCCP, sRGB, gAMA, cHRM, cICP; JPEG with APP2; WebP with ICCP) decoded and managed for an
  sRGB display (gvg --decode --colour) against NAME.srgb, within the case's tolerance (and NAME.tol's per pixel,
  where there is one; LUT pictures may match NAME.simplex.srgb instead: tetrahedral interpolation).

Our one departure from the reference, by choice: PNG's gAMA of 45455 (1/2.2) is taken as sRGB's curve (the PNG
specification's Table 17 gives it as sRGB's gAMA, and real pictures carrying it are sRGB ones; the reference applies
a pure power of 2.2): those cases must come out as they are, unconverted (ICC_SRGB_GAMMA below).

Usage: icc_check.py [DIR]
"""
import json, os, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bmp_check import decode  # noqa: E402

ICC_SRGB_GAMMA = {'png_gama045455.png', 'png_gray_gama045455.png', 'png_gama_chrm_srgb.png'}


def run_icc(profile, inputs, channels):
    tmp_in, tmp_out = os.path.join(ROOT, 'build', 'icc_in.bin'), os.path.join(ROOT, 'build', 'icc_out.bin')
    with open(tmp_in, 'wb') as f:
        f.write(struct.pack('<I', len(inputs)))
        for v in inputs:
            f.write(struct.pack('<%df' % channels, *v))
    if os.path.exists(tmp_out):
        os.remove(tmp_out)
    subprocess.run([GVG, '--icc', profile, tmp_in, tmp_out], capture_output=True, timeout=120)
    if not os.path.exists(tmp_out):
        return None
    d = open(tmp_out, 'rb').read()
    n = len(inputs)
    xyz = struct.unpack('<%df' % (3 * n), d[4:4 + 12 * n])
    rgb = struct.unpack('<%df' % (3 * n), d[4 + 12 * n:4 + 24 * n])
    return [xyz[3 * i:3 * i + 3] for i in range(n)], [rgb[3 * i:3 * i + 3] for i in range(n)]


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'icccheck')
    profiles = {p['name']: p for p in json.load(open(os.path.join(folder, 'profiles.json')))['profiles']}
    patches = json.load(open(os.path.join(folder, 'patches.json')))['profiles']
    kinds = {}
    refused = []
    for entry in patches:
        p = profiles.get(entry['profile'])
        if not p:
            continue
        ch = entry['channels']
        inputs = [[v / 255.0 for v in pt['in8']] for pt in entry['patches']]
        got = run_icc(os.path.join(folder, 'profiles', p['file']), inputs, ch)
        kind = p.get('kind_label', '?')
        k = kinds.setdefault(kind, {'profiles': 0, 'pcs': 0.0, 'srgb': 0.0, 'worst': ''})
        k['profiles'] += 1
        if got is None:
            refused.append(p['name'])
            continue
        xyz, rgb = got
        for pt, x, r in zip(entry['patches'], xyz, rgb):
            dp = max(abs(a - b) for a, b in zip(x, pt['pcs']))
            dr = max(abs(a - b) for a, b in zip(r, pt['srgb'])) * 255
            if dp > k['pcs']:
                k['pcs'] = dp
            if dr > k['srgb']:
                k['srgb'] = dr
                k['worst'] = '%s %s: ours %s, want %s' % (p['name'], pt['in8'], [round(v * 255, 1) for v in r],
                                                         [round(v * 255, 1) for v in pt['srgb']])
    print('profiles (patches through gvg --icc): largest PCS difference, largest sRGB difference in 8-bit levels')
    for kind, k in sorted(kinds.items()):
        print('  %-14s %2d profiles  PCS %.5f  sRGB %.2f   (%s)' % (kind, k['profiles'], k['pcs'], k['srgb'], k['worst'][:90]))
    for r in refused:
        print('  refused:', r)
    # pictures
    cases = json.load(open(os.path.join(folder, 'cases.json')))['cases']
    good = 0
    pics = os.path.join(folder, 'pictures')
    policy = 0
    for c in cases:
        name = c['file']
        base = os.path.join(pics, os.path.splitext(c.get('sidecar', name))[0])
        ours, why = decode(os.path.join(pics, name), colour=True)
        if ours is None:
            print('%-40s ours gave nothing (%s)' % (name, why))
            continue
        if name in ICC_SRGB_GAMMA:  # ours: sRGB, so as it is
            raw, _ = decode(os.path.join(pics, name))
            if raw and raw[2] == 16:  # (to 8 bits, as ours rounds)
                v = struct.unpack('<%dH' % (len(raw[3]) // 2), raw[3])
                raw = (raw[0], raw[1], 8, bytes((x * 255 + 32767) // 65535 for x in v))
            if raw and raw[3] == ours[3]:
                good += 1
                policy += 1
            else:
                print('%-40s gAMA 45455 should be sRGB: not as it is' % name)
            continue
        w, h, depth, data = ours
        wants = [open(base + '.srgb', 'rb').read()]
        if os.path.exists(base + '.simplex.srgb'):
            wants.append(open(base + '.simplex.srgb', 'rb').read())
        tol_map = open(base + '.tol', 'rb').read()[8:] if os.path.exists(base + '.tol') else None
        tol = c.get('tolerance', 1)
        best = None
        for want in wants:
            ww, wh = struct.unpack('<2I', want[:8])
            if (ww, wh) != (w, h):
                best = 'size %dx%d, want %dx%d' % (w, h, ww, wh)
                continue
            px = want[8:]
            bad, worst = 0, 0
            for i in range(w * h):
                t = max(tol, tol_map[i]) if tol_map else tol
                d = max(abs(data[4 * i + k] - px[4 * i + k]) for k in range(4))
                if data[4 * i + 3] == 0 and px[4 * i + 3] == 0:
                    d = 0
                worst = max(worst, d)
                bad += d > t
            if not bad:
                best = ''
                break
            if best is None or best.startswith('size'):
                best = '%d pixels past the tolerance %d (worst %d)' % (bad, tol, worst)
        if best:
            print('%-40s %s  [%s]' % (name, best, c.get('why', '')[:60]))
        else:
            good += 1
    print('pictures: %d of %d as the sidecars (%d of them gAMA 45455, ours as sRGB, by choice)' % (good, len(cases), policy))
    return 0


if __name__ == '__main__':
    sys.exit(main())
