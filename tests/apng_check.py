# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our APNG decoder (src\\png.c) on the suite tests\\apng_enc.py writes (build\\apngcheck), against its sidecars:

- every frame as composed (gvg --anim-frames) against NAME.frames: exactly where NAME.fmask says 0, within 2 where it
  says 2 (an over blend of partial alpha onto partial alpha, whose rounding the specification leaves open); colours
  not compared where both alphas are 0; delays as given, but 10 ms or less shown for 100, as browsers do;
- files cases.json marks static (no acTL, or an animation with an error, which the specification says to show as
  the default image: 13.1) as one frame, the default image;
- and every file's default image against Windows' decoder (gvg --compare-image).

Usage: apng_check.py [DIR]
"""
import json, os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def frames_of(path):
    out = os.path.join(ROOT, 'build', 'apngcheck_out.bin')
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--anim-frames', path, out], capture_output=True, text=True, errors='replace', timeout=300)
    if not os.path.exists(out):
        return None, r.stderr.strip()[-160:]
    d = open(out, 'rb').read()
    os.remove(out)
    return d, ''


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'apngcheck')
    cases = {c['file']: c for c in json.load(open(os.path.join(folder, 'cases.json')))}
    good = {'animated': [0, 0], 'static': [0, 0]}
    for name in sorted(cases):
        c = cases[name]
        base = os.path.join(folder, name[:-4])
        want = open(base + '.frames', 'rb').read()
        mask = open(base + '.fmask', 'rb').read() if os.path.exists(base + '.fmask') else None
        kind = 'static' if c.get('static') else 'animated'
        good[kind][1] += 1
        got, why = frames_of(os.path.join(folder, name))
        if got is None:
            print('%-36s ours gave nothing: %s' % (name, why))
            continue
        if got[:12] != want[:12]:
            print('%-36s ours %s, want %s (%s)' % (name, struct.unpack('<3I', got[:12]), struct.unpack('<3I', want[:12]),
                                                 c.get('why', '')[:70]))
            continue
        w, h, count = struct.unpack('<3I', want[:12])
        px, at, ok = w * h * 4, 12, True
        for f in range(count):
            dw, dg = struct.unpack('<I', want[at:at + 4])[0], struct.unpack('<I', got[at:at + 4])[0]
            if kind == 'animated' and dg != (100 if dw <= 10 else dw):
                print('%-36s frame %d: delay %d, ours %d' % (name, f, dw, dg))
                ok = False
                break
            a, b = want[at + 4:at + 4 + px], got[at + 4:at + 4 + px]
            m = mask[12 + f * w * h:12 + (f + 1) * w * h] if mask else None
            if a != b:
                for i in range(0, px, 4):
                    if a[i:i + 4] == b[i:i + 4] or (a[i + 3] == 0 and b[i + 3] == 0):
                        continue
                    tol = 2 if m and m[i // 4] == 2 else 0
                    if any(abs(a[i + k] - b[i + k]) > tol for k in range(4)):
                        print('%-36s frame %d pixel %d,%d: want %s, ours %s (mask %d)' % (
                            name, f, i // 4 % w, i // 4 // w, tuple(a[i:i + 4]), tuple(b[i:i + 4]), m[i // 4] if m else 0))
                        ok = False
                        break
            if not ok:
                break
            at += 4 + px
        good[kind][0] += ok
    print('animated: %d of %d as the sidecars; static: %d of %d' % (*good['animated'], *good['static']))
    # the default images against Windows
    names = sorted(cases)
    bad = []
    for i in range(0, len(names), 60):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 60], cwd=folder, capture_output=True, text=True,
                           errors='replace', timeout=900)
        for line in r.stderr.splitlines():
            line = re.sub(r'^\[ *[0-9.]+\] ', '', line)
            m = re.match(r'(\S+\.png)\s+(.*)', line)
            if m and m.group(1) in cases and not re.search(r'identical|within|refuses it.*so does Windows', m.group(2)):
                bad.append('%s: %s' % (m.group(1), m.group(2)))
    for b in bad:
        print('Windows:', b[:160])
    print('default images against Windows: %d of %d agree' % (len(names) - len(bad), len(names)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
