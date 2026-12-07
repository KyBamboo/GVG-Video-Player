# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""STA, the four bits before each compressed macroblock's QNO (SMPTE 314M table 26: error, concealment, whether the
segment's data runs on from one macroblock to the next), as Windows' decoder takes it. Found from dropout.dv (a
damaged tape, its trouble segments marked 1010) and then statuses set by hand on clean frames of the real files:

- any status but 0000 in a segment and it has no pass 3 (no macroblock's spare bits go to another's blocks);
- x111 (an error in the macroblock) and that macroblock has no pass 2 either (its blocks only their own areas);
- nothing is concealed: types A, B and C decode as the bits say, not from the frame before or after.

    py -3.11 status_check.py

Checks, luma within 3 of Windows (wmvoracle.dll) as real_files.py does: each of the 16 statuses on one macroblock
position (q 0-4) in every segment, then random statuses on random macroblocks, on frames of four real files that
Windows decodes within 3 untouched (no column-2 overflow blocks)."""
import glob, os, random, sys
import numpy as np
import dvlib as D, real_files as R
from c_check import ours

TOL = 3


def with_sta(f, sets):
    """f with each (segment, cm number, status) of sets written into the macroblock's first byte."""
    f = bytearray(f)
    for s, n, v in sets:
        at = (s * 150 + 6 + (n // 15) * 16 + 1 + n % 15) * 80 + 3
        f[at] = (v << 4) | (f[at] & 15)
    return bytes(f)


def main():
    rng = random.Random(9)
    names = sorted(os.path.basename(p) for p in glob.glob(os.path.join(R.FOLDER, '*.dv')))[:4]
    bad = total = 0
    for name in names:
        path = os.path.join(R.FOLDER, name)
        frames = R.file_frames(path, open(path, 'rb').read())[:12]
        pal = len(frames[0]) == 144000
        clean = [f for f, g in zip(frames, D.decode(frames, pal))
                 if g is not None and np.abs(g[0].astype(int) - ours(f)[0][0].astype(int)).max() <= TOL
                 and not any(f[(s * 150 + 6 + (n // 15) * 16 + 1 + n % 15) * 80 + 3] >> 4
                             for s in range(len(f) // 12000) for n in range(135))]
        if not clean:
            continue
        segs = len(clean[0]) // 12000
        tests, what = [], []
        for v in range(16):
            for q in range(5):
                tests.append(with_sta(clean[(v * 5 + q) % len(clean)],
                                      [(s, 5 * k + q, v) for s in range(segs) for k in range(27)]))
                what.append('status %s on q %d' % (format(v, '04b'), q))
        for i in range(20):
            f = clean[i % len(clean)]
            sets = [(rng.randrange(segs), rng.randrange(135), rng.randrange(16))
                    for _ in range(rng.choice([5, 50, 400]))]
            tests.append(with_sta(f, sets))
            what.append('%d random statuses' % len(sets))
        got = D.decode(tests, pal)
        worst = 0
        for t, g, w in zip(tests, got, what):
            total += 1
            d = -1 if g is None else int(np.abs(g[0].astype(int) - ours(t)[0][0].astype(int)).max())
            worst = max(worst, d)
            if not 0 <= d <= TOL:
                bad += 1
                print('  %s: %s, luma off by %d' % (name, w, d))
        print('%-60s %d frames, luma within %d' % (name, len(tests), worst))
    print('%d of %d frames within %d of Windows' % (total - bad, total, TOL))
    return 1 if bad or not total else 0


if __name__ == '__main__':
    sys.exit(main())
