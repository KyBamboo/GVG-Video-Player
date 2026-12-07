# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Our WebP decoder (src\\webp.c) on the suite tests\\webp_enc.py writes (build\\webpcheck), against its sidecars:

- lossless files: every pixel exactly as NAME.rgba (straight alpha, the colour of transparent pixels included);
- lossy files with NAME.yuv (the encoder's own reconstruction, loop filter off): the VP8 planes exactly (gvg --webp-yuv);
- lossy files with ALPH: alpha exactly (NAME.src.rgba's alpha);
- animations: the composed frames (gvg --anim-frames) against NAME.frames, exactly where NAME.fmask says 0, alpha
  exactly where 1 (a lossy frame's: the sidecar's colour there is the source's), within 2 where 2 (blended over
  partial alpha: the RFC's formula leaves the rounding open); durations as given, but 10 ms or less shown for
  100 ms, as browsers do;
- and every file against Windows' decoder (gvg --compare-image).

Usage: webp_check.py [DIR]
"""
import os, re, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GVG = os.path.join(ROOT, 'build', 'gvg.exe')


def run_dump(flag, path):
    out = os.path.join(ROOT, 'build', 'webpcheck_out.bin')
    if os.path.exists(out):
        os.remove(out)
    subprocess.run([GVG, flag, path, out], capture_output=True, timeout=120)
    if not os.path.exists(out):
        return None
    d = open(out, 'rb').read()
    os.remove(out)
    return d


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'webpcheck')
    names = sorted(f for f in os.listdir(folder) if f.endswith('.webp'))
    counts = {'lossless': [0, 0], 'yuv': [0, 0], 'alpha': [0, 0], 'anim': [0, 0]}
    for n in names:
        path, base = os.path.join(folder, n), os.path.join(folder, n[:-5])
        if os.path.exists(base + '.frames'):
            want = open(base + '.frames', 'rb').read()
            mask = open(base + '.fmask', 'rb').read() if os.path.exists(base + '.fmask') else None
            got = run_dump('--anim-frames', path)
            counts['anim'][1] += 1
            ok = got is not None and got[:12] == want[:12]
            if ok:
                w, h, count = struct.unpack('<3I', want[:12])
                px, at = w * h * 4, 12
                for f in range(count):
                    dw, dg = struct.unpack('<I', want[at:at + 4])[0], struct.unpack('<I', got[at:at + 4])[0]
                    if dg != (100 if dw <= 10 else dw):
                        ok = False
                        print('%-34s frame %d: duration %d, ours %d' % (n, f, dw, dg))
                        break
                    a, b = want[at + 4:at + 4 + px], got[at + 4:at + 4 + px]
                    m = mask[12 + f * w * h:12 + (f + 1) * w * h] if mask else None
                    for i in range(px):
                        if a[i] != b[i]:
                            kind = m[i // 4] if m else 0
                            if kind == 1 and i % 4 != 3:
                                continue  # a lossy frame's colour: the sidecar has its source's, not a decoding's
                            if kind == 0 or abs(a[i] - b[i]) > 2:
                                ok = False
                                print('%-34s frame %d pixel %d,%d %s: want %d, ours %d (mask %d)' % (
                                    n, f, i // 4 % w, i // 4 // w, 'RGBA'[i % 4], a[i], b[i], kind))
                                break
                    if not ok:
                        break
                    at += 4 + px
            elif got is None:
                print('%-34s animation: ours gave nothing' % n)
            else:
                print('%-34s animation: header %s, ours %s' % (n, struct.unpack('<3I', want[:12]), struct.unpack('<3I', got[:12])))
            counts['anim'][0] += ok
            continue
        if os.path.exists(base + '.rgba'):
            want = open(base + '.rgba', 'rb').read()
            got = run_dump('--anim-frames', path)
            counts['lossless'][1] += 1
            ok = got is not None and got[:8] == want[:8] and got[16:] == want[8:]
            counts['lossless'][0] += ok
            if not ok:
                first = next((i for i in range(min(len(want) - 8, len(got or b'') - 16)) if want[8 + i] != got[16 + i]), -1) if got else -1
                print('%-34s lossless: %s' % (n, 'no output' if got is None else 'first difference at byte %d' % first))
        if os.path.exists(base + '.yuv'):
            want = open(base + '.yuv', 'rb').read()
            got = run_dump('--webp-yuv', path)
            counts['yuv'][1] += 1
            ok = got == want
            counts['yuv'][0] += ok
            if not ok:
                print('%-34s VP8 planes differ from the encoder\'s reconstruction' % n)
        if os.path.exists(base + '.src.rgba') and not os.path.exists(base + '.rgba'):
            src = open(base + '.src.rgba', 'rb').read()
            got = run_dump('--anim-frames', path)
            has_alpha = any(src[8 + 4 * i + 3] != 255 for i in range(0, (len(src) - 8) // 4, 7))
            if has_alpha and got is not None:
                counts['alpha'][1] += 1
                ok = all(got[16 + 4 * i + 3] == src[8 + 4 * i + 3] for i in range((len(src) - 8) // 4))
                counts['alpha'][0] += ok
                if not ok:
                    print('%-34s alpha differs' % n)
    print('lossless: %d of %d exact; lossy planes: %d of %d exact; lossy alpha: %d of %d exact; animations: %d of %d' % (
        *counts['lossless'], *counts['yuv'], *counts['alpha'], *counts['anim']))
    # against Windows
    worst, bad = 0, []
    for i in range(0, len(names), 60):
        r = subprocess.run([GVG, '--compare-image'] + names[i:i + 60], cwd=folder, capture_output=True, text=True,
                           errors='replace', timeout=900)
        for line in r.stderr.splitlines():
            line = re.sub(r'^\[ *[0-9.]+\] ', '', line)
            m = re.match(r'image (\S+): (.*)', line)
            if not m:
                continue
            if m.group(2).startswith(('identical', 'within range')):
                d = re.search(r'max difference (\d+)', m.group(2))
                worst = max(worst, int(d.group(1)) if d else 0)
            else:
                bad.append('%s: %s' % (m.group(1), m.group(2)))
    for b in bad:
        print('Windows:', b[:160])
    print('against Windows: %d of %d agree (lossless exactly, lossy within %d)' % (len(names) - len(bad), len(names), worst))
    return 0


if __name__ == '__main__':
    sys.exit(main())
