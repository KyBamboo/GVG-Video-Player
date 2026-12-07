# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our JPEG decoder (src\\jpeg.c) on the suite tests\\jpeg_enc.py writes (build\\jpegcheck): the coefficients its
entropy decoding gives (gvg --jpeg-coefs) against those the encoder wrote, byte for byte (baseline, sequential in
several scans, every progressive script, restarts, every sampling); and its pictures against Windows' decoder (gvg
--compare-image), which T.81 doesn't make exact (the inverse DCT's and the colour conversion's rounding, chroma
upsampling): the largest difference and how many samples are more than 1 off.

Usage: jpeg_check.py [DIR]   (default build\\jpegcheck; make it with: py -3.11 tests\\jpeg_enc.py suite build\\jpegcheck)
"""
import json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'jpegcheck')
    names = sorted(f for f in os.listdir(folder) if f.endswith('.jpg'))
    bad_coef = 0
    for n in names:
        path = os.path.join(folder, n)
        out = path[:-4] + '.ours'
        r = subprocess.run([GVG, '--jpeg-coefs', path, out], capture_output=True, text=True, errors='replace')
        want = open(path[:-4] + '.coef', 'rb').read()
        got = open(out, 'rb').read() if os.path.exists(out) else b''
        if os.path.exists(out):
            os.remove(out)
        if got != want:
            bad_coef += 1
            first = next((i for i in range(min(len(got), len(want))) if got[i] != want[i]), min(len(got), len(want)))
            print('%-40s coefficients differ (at byte %d of %d)%s' % (n, first, len(want), ' ' + r.stderr.strip()[-80:]
                                                                      if not got else ''))
    print('coefficients: %d of %d files exactly as written' % (len(names) - bad_coef, len(names)))

    stats, refused = [], []
    for i in range(0, len(names), 60):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 60], cwd=folder, capture_output=True, text=True,
                           errors='replace', timeout=900)
        for line in r.stderr.splitlines():
            line = line.split('] ', 1)[-1]
            m = re.match(r'image (\S+): JPEG .*max difference (\d+), (\d+) of (\d+) samples more than 1 off, PSNR ([0-9.]+)', line)
            if m:
                stats.append((m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4)), float(m.group(5))))
            elif line.startswith('image '):
                refused.append(line)
    for line in refused:
        print(line)
    if stats:
        worst = max(s[1] for s in stats)
        off = sum(s[2] for s in stats)
        total = sum(s[3] for s in stats)
        print('pictures against Windows: %d compared; largest difference %d; %d of %d samples (%.4f%%) more than 1 off; '
              'lowest PSNR %.1f dB' % (len(stats), worst, off, total, 100.0 * off / max(total, 1), min(s[4] for s in stats)))
        hist = {}
        for s in stats:
            hist[s[1]] = hist.get(s[1], 0) + 1
        print('largest difference per picture:', ', '.join('%d: %d' % kv for kv in sorted(hist.items())))
        for s in sorted(stats, key=lambda s: -s[1])[:8]:
            print('  %-40s max %d, %d more than 1 off, %.1f dB' % (s[0], s[1], s[2], s[4]))
    return 1 if bad_coef else 0


if __name__ == '__main__':
    sys.exit(main())
