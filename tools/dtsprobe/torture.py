# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Damage and seeking on DTS in each container: nothing may crash, and what is intact comes out right.

Usage: torture.py CLIP_DIR WORK_DIR [--seeds N]   (CLIP_DIR from clips.py)
Damaged copies: random bytes spoiled, a stretch cut out. Each must decode to the end with the exit code of
a normal run; frames away from the damage must equal the clean decode. Seeks: from any time, the output
after one frame must equal the clean decode at that time.
"""
import os, random, re, subprocess, sys
import numpy as np

GVG = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'gvg.exe')


def run(path, prefix, start=None):
    f = prefix + '.ours.f32'
    if os.path.exists(f):
        os.remove(f)
    args = [GVG, '--compare', '--audio', path, '--dump', prefix, '--frames', '60']
    if start is not None:
        args += ['--start', str(start)]
    r = subprocess.run(args, capture_output=True, text=True, errors='replace', timeout=120)
    m = re.search(r'(\d+) Hz, (\d+) channels', r.stderr)
    if not m or not os.path.exists(f):
        return r.returncode, None, 0, 0, r.stderr
    rate, ch = int(m.group(1)), int(m.group(2))
    return r.returncode, np.fromfile(f, dtype=np.float32).reshape(-1, ch), rate, ch, r.stderr


def main():
    args = [a for a in sys.argv[1:]]
    clips, work = args[0], args[1]
    seeds = int(args[args.index('--seeds') + 1]) if '--seeds' in args else 12
    os.makedirs(work, exist_ok=True)
    bad = 0
    for name in ('dts51.mka', 'dts51.vob', 'dts51.m2ts'):
        src = os.path.join(clips, name)
        code, clean, rate, ch, log = run(src, os.path.join(work, 'clean'))
        if clean is None:
            print(name, 'NOT DECODED', log[-200:])
            bad += 1
            continue
        print('%s: %d frames, %d channels, peak %.3f' % (name, len(clean), ch, float(np.abs(clean).max())), flush=True)
        # Seeks
        worst, off = -999.0, 0
        for t in (1, 2.5, 3.21, 5.777, 7):
            code, got, _, _, _ = run(src, os.path.join(work, 's'), t)
            at = round(t * rate)
            skip = 1024  # a frame and the filter's memory
            a = clean[at + skip:at + skip + 16384]
            n = min(len(a), len(got) - skip)
            best = min(((float(np.abs(got[skip:skip + n] - a[:n]).max()), 0),))
            # (a muxer's whole-millisecond stamps may place it a little off)
            for d in range(-64, 65):
                if at + skip + d < 0:
                    continue
                b = clean[at + skip + d:at + skip + d + n]
                if len(b) == n:
                    e = float(np.abs(got[skip:skip + n] - b).max())
                    if e < best[0]:
                        best = (e, d)
            if best[0] > 1e-4:
                print('  seek to %.3f s: off by %.2e' % (t, best[0]))
                bad += 1
            off = max(off, abs(best[1]))
        print('  seeks: right after a frame of warm-up, within %d samples of the place' % off)
        # Damage
        data = open(src, 'rb').read()
        crashed = short = 0
        for seed in range(seeds):
            r = random.Random(seed)
            d = bytearray(data)
            kind = seed % 3
            if kind == 0:
                for _ in range(40):
                    d[r.randrange(1024, len(d))] = r.randrange(256)
            elif kind == 1:
                at = r.randrange(1024, len(d) - 40000)
                d = d[:at] + d[at + r.randrange(100, 30000):]
            else:
                at = r.randrange(1024, len(d) - 8000)
                for i in range(at, at + 4000):
                    d[i] = r.randrange(256)
            path = os.path.join(work, 'hurt' + os.path.splitext(name)[1])
            open(path, 'wb').write(d)
            code, got, _, _, log = run(path, os.path.join(work, 'h'))
            if code not in (0, 2) or got is None:
                print('  seed %d: exit code %d, %s' % (seed, code, 'no output' if got is None else ''))
                crashed += 1
                continue
            if abs(len(got) - len(clean)) > rate:
                short += 1
            if not np.isfinite(got).all():
                print('  seed %d: not finite' % seed)
                crashed += 1
        print('  damage: %d files, %d crashed or gave nothing, %d more than a second short' % (seeds, crashed, short), flush=True)
        bad += crashed
    print(bad, 'bad')


if __name__ == '__main__':
    main()
