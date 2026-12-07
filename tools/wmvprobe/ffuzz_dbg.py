# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first differing picture of an ffuzz.py stream: in each field, the macroblocks where Windows' output and GVG's
differ (luma and chroma sample counts, the largest difference).

  python ffuzz_dbg.py CONFIG SEED [--frames N] [--size WxH]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, ffuzz as Z

if __name__ == '__main__':
    a = sys.argv[1:]
    name, seed = a[0], int(a[1])
    frames = int(a[a.index('--frames') + 1]) if '--frames' in a else 3
    w, h = [int(x) for x in (a[a.index('--size') + 1] if '--size' in a else '64x64').split('x')]
    g = Z.FGen(w, h, seed, **Z.CONFIGS[name])
    g.log = []
    units, kinds = g.stream(frames)
    A, _, _, _ = W.decode('WVC1', w, h, g.priv, units)
    B, _ = C.ours('WVC1', w, h, g.priv, units)
    bad = next((i for i in range(min(len(A), len(B))) if not all(np.array_equal(A[i][c], B[i][c]) for c in range(3))), None)
    if bad is None:
        sys.exit(print('identical'))
    print('picture %d (%s)' % (bad, kinds[bad]))
    for par in (0, 1):
        ya, yb = A[bad][0][par::2].astype(int), B[bad][0][par::2].astype(int)
        ca = [A[bad][c][par::2].astype(int) for c in (1, 2)]
        cb = [B[bad][c][par::2].astype(int) for c in (1, 2)]
        mbw, mbh = (w + 15) // 16, (ya.shape[0] + 15) // 16
        out = []
        for my in range(mbh):
            for mx in range(mbw):
                dl = ya[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16] != yb[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16]
                dc = sum(int((x[my * 8:my * 8 + 8, mx * 8:mx * 8 + 8] != y[my * 8:my * 8 + 8, mx * 8:mx * 8 + 8]).sum()) for x, y in zip(ca, cb))
                if dl.any() or dc:
                    mxd = int(np.abs(ya[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16] - yb[my * 16:my * 16 + 16, mx * 16:mx * 16 + 16]).max())
                    out.append(((mx, my), int(dl.sum()), dc, mxd))
        print('field of parity %d: %d macroblocks differ %s' % (par, len(out), out[:12]))
    for entry in getattr(g, 'log', [])[:int(a[a.index('--log') + 1]) if '--log' in a else 0]:
        print(entry)
