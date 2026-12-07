# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first differing picture of an ifuzz.py stream, macroblock by macroblock: what GVG decoded there (a probes build)
and where Windows' output differs (luma rows, chroma rows).

  python ifuzz_dbg.py CONFIG SEED [--frames N] [--size WxH]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, ifuzz as Z

if __name__ == '__main__':
    a = sys.argv[1:]
    name, seed = a[0], int(a[1])
    frames = int(a[a.index('--frames') + 1]) if '--frames' in a else 3
    w, h = [int(x) for x in (a[a.index('--size') + 1] if '--size' in a else '64x64').split('x')]
    g = Z.IGen(w, h, seed, **Z.CONFIGS[name])
    units, kinds = g.stream(frames)
    A, _, _, _ = W.decode('WVC1', w, h, g.priv, units)
    B, _ = C.ours('WVC1', w, h, g.priv, units)
    bad = next((i for i in range(min(len(A), len(B))) if not all(np.array_equal(A[i][c], B[i][c]) for c in range(3))), None)
    if bad is None:
        sys.exit(print('identical'))
    info, extra = C.probe('WVC1', w, h, g.priv, units, bad)
    print('picture %d (%s), rnd/mode/pq/tt %s' % (bad, kinds[bad], extra))
    mbw = (w + 15) // 16
    for mx, my, nl, nc, mxd in C.diff_mbs(A[bad], B[bad], w, h, 30):
        i = info[my * mbw + mx]
        dy = A[bad][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int) - B[bad][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
        du = A[bad][1][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int) - B[bad][1][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int)
        print('MB %d,%d: skip %d intra %s mv %s cmv %s | luma rows %s cols %s | chroma rows %s, max %d' % (
            mx, my, i['skip'], i['intra'][:4], i['mv'], i['cmv'], sorted(set(np.nonzero(dy)[0].tolist())),
            sorted(set(np.nonzero(dy)[1].tolist())), sorted(set(np.nonzero(du)[0].tolist())), mxd))
