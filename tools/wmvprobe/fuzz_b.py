# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first B frame of a random stream (fuzz.py) where the decoders differ: what each differing macroblock and those around it
were doing.

  python fuzz_b.py CONFIG SEED [TAG] [FRAMES] [WxH]
"""
import sys
import numpy as np
import fuzz as F, compare_frames as C, wmvlib as W

name, seed = sys.argv[1], int(sys.argv[2])
tag = sys.argv[3] if len(sys.argv) > 3 else 'WMV3'
frames = int(sys.argv[4]) if len(sys.argv) > 4 else 8
w, h = [int(x) for x in (sys.argv[5] if len(sys.argv) > 5 else '96x96').split('x')]
g = F.Gen(tag, w, h, seed, **F.CONFIGS[name])
units, kinds = g.stream(frames)
a, _, fails, _ = W.decode(tag, w, h, g.priv, units)
b, damaged = C.ours(tag, w, h, g.priv, units)
same = [all(np.array_equal(a[i][c], b[i][c]) for c in range(3)) for i in range(min(len(a), len(b)))]
print(kinds, ''.join('1' if x else '0' for x in same), 'damaged', damaged)
if False in same:
    f = same.index(False)
    unit = C.decode_index(units, g.c['maxb'], f)
    info, extra = C.probe(tag, w, h, g.priv, units, unit)
    print('frame', f, 'unit', unit, kinds[unit], 'rnd, mode, pq, tt', extra, 'frac', [c for c in units[unit][:2]])
    mbw = (w + 15) // 16
    WAYS = ['forward', 'backward', 'both', 'intra']
    def line(mx, my):
        i = info[my * mbw + mx]
        return 'MB %d,%d %s%s%s fw %s bk %s col %s' % (mx, my, WAYS[i['way']], ' direct' if i['direct'] else '', ' skip' if i['skip'] else '', i['mv'][0], i['mv'][1], i['mv'][2])
    anchor, _x = C.probe(tag, w, h, g.priv, units, unit - 1)
    for (mx, my, ny, nc, m) in C.diff_mbs(a[f], b[f], w, h)[:8]:
        print('luma %d chroma %d max %d: %s' % (ny, nc, m, line(mx, my)))
        i = anchor[my * mbw + mx]
        print('     anchor unit', unit - 1, kinds[unit - 1], 'four', i['four'], 'skip', i['skip'], 'intra', i['intra'][:4], 'mv', i['mv'])
        for (x, y) in ((mx - 1, my), (mx, my - 1), (mx + 1 if mx < mbw - 1 else mx - 1, my - 1)):
            if 0 <= x < mbw and y >= 0:
                print('    ', line(x, y))
