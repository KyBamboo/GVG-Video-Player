# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our BMP, ICO and CUR decoder (src\\bmp.c) on the suite tests\\bmp_enc.py writes (build\\bmpcheck): each file's
pixels as decoded (gvg --decode, before colour management) against NAME.rgba, exactly or within cases.json's
tolerance, the colour of pixels both make fully transparent not compared where the case says it can be anything;
files cases.json says to refuse, refused. Then every file against Windows' decoder (gvg --compare-image), for the
record (Windows departs from the suite's rules where bmp_enc.py's docstring says).

Usage: bmp_check.py [DIR]   (tiff_check.py uses the same comparison for build\\tiffcheck)
"""
import json, os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def decode(path, colour=False):
    """Ours: (w, h, depth, bytes) or (None, why)."""
    out = os.path.join(ROOT, 'build', 'decode_check.bin')
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([GVG, '--decode', path, out] + (['--colour'] if colour else []), capture_output=True, text=True,
                       errors='replace', timeout=300)
    if not os.path.exists(out):
        m = re.search(r'decode: [^:]*: (.*)', r.stderr)
        return None, (m.group(1) if m else r.stderr.strip()[-120:])
    d = open(out, 'rb').read()
    os.remove(out)
    w, h, depth = struct.unpack('<3I', d[:12])
    return (w, h, depth, d[12:]), ''


def sidecar(base):
    """The expected pixels: (w, h, depth, bytes)."""
    if os.path.exists(base + '.rgba16'):
        d = open(base + '.rgba16', 'rb').read()
        w, h = struct.unpack('<2I', d[:8])
        return w, h, 16, d[8:]
    for ext in ('.rgba', '.srgb'):
        if os.path.exists(base + ext):
            d = open(base + ext, 'rb').read()
            w, h = struct.unpack('<2I', d[:8])
            return w, h, 8, d[8:]
    return None


def samples(depth, data):
    if depth == 16:
        return struct.unpack('<%dH' % (len(data) // 2), data)
    return data


def compare(ours, want, tol, alpha0_any=True):
    """'' if they agree, else what differs."""
    w, h, d, data = ours
    ww, wh, wd, wdata = want
    if (w, h) != (ww, wh):
        return 'size %dx%d, want %dx%d' % (w, h, ww, wh)
    a, b = samples(d, data), samples(wd, wdata)
    # to the sidecar's depth
    if d != wd:
        a = [(v * 65535 + 127) // 255 for v in a] if wd == 16 else [(v * 255 + 32767) // 65535 for v in a]
    t = tol * (257 if wd == 16 else 1)
    if d != wd:  # (ours at 8 bits against a 16-bit sidecar, as 16-bit CMYK comes out, converted at 8 bits: 2 steps)
        t = max(t, 2 * 257 if wd == 16 else 1)
    n = w * h
    worst, where = 0, None
    for i in range(n):
        pa, pb = a[4 * i:4 * i + 4], b[4 * i:4 * i + 4]
        if pa == pb or (alpha0_any and pa[3] == 0 and pb[3] == 0):
            continue
        dd = max(abs(x - y) for x, y in zip(pa, pb))
        if dd > worst:
            worst, where = dd, (i % w, i // w, tuple(pa), tuple(pb))
    if worst > t:
        return 'differs by %d at %s (ours %s, want %s)' % (worst, where[:2], where[2], where[3])
    return ''


def run(folder, label):
    cases = json.load(open(os.path.join(folder, 'cases.json')))
    if isinstance(cases, dict):
        cases = cases.get('cases', [])
    good = refuse_ok = refuse_n = 0
    for c in cases:
        name = c['file']
        path, base = os.path.join(folder, name), os.path.join(folder, os.path.splitext(name)[0])
        ours, why = decode(path)
        if c.get('expected') == 'refuse':
            refuse_n += 1
            if ours is None:
                refuse_ok += 1
            else:
                print('%-40s decoded, want it refused (%s)' % (name, c.get('why', '')[:60]))
            continue
        want = sidecar(base)
        if want is None:
            print('%-40s no sidecar' % name)
            continue
        if ours is None:
            print('%-40s ours refuses it (%s); want pixels (%s)' % (name, why, c.get('why', '')[:50]))
            continue
        bad = compare(ours, want, c.get('tolerance', 0) or 0, c.get('alpha0_rgb_any', True))
        if bad:
            print('%-40s %s  [%s]' % (name, bad, c.get('why', '')[:60]))
        else:
            good += 1
    total = len(cases) - refuse_n
    print('%s: %d of %d as the sidecars; %d of %d refused as they should be' % (label, good, total, refuse_ok, refuse_n))
    # Windows
    names = [c['file'] for c in cases]
    agree = 0
    for i in range(0, len(names), 60):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 60], cwd=folder, capture_output=True, text=True,
                           errors='replace', timeout=900)
        agree += sum(1 for line in r.stderr.splitlines() if re.search(r'image \S+: (identical|ours refuses it \(.*\); so does)', line))
    print('%s against Windows: %d of %d identical (or both refuse)' % (label, agree, len(names)))


if __name__ == '__main__':
    run(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'bmpcheck'), 'BMP/ICO/CUR')
