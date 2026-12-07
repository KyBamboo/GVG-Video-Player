# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first frame of a random stream (fuzz.py) where the decoders differ, macroblock by macroblock.

  python fuzz_dbg.py CONFIG SEED [TAG] [FRAMES] [WxH]
"""
import sys
import numpy as np
import fuzz as F, compare_frames as C, wmvlib as W

def main():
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
    if False not in same:
        return
    f = same.index(False)
    nb = g.c['maxb']
    unit = C.decode_index(units, nb, f)
    info, extra = C.probe(tag, w, h, g.priv, units, unit)
    print('frame', f, 'unit', unit, kinds[unit], 'rnd, mode, pq, tt', extra, 'zero frame' if a[f][0].max() == 0 and a[f][1].max() == 0 else '')
    mbw = (w + 15) // 16
    for (mx, my, ny, nc, m) in C.diff_mbs(a[f], b[f], w, h)[:30]:
        i = info[my * mbw + mx]
        print('MB %d,%d luma %d chroma %d max %d | skip %d four %d intra %s pat %s split %s mv %s cmv %s' % (mx, my, ny, nc, m, i['skip'], i['four'], ''.join(map(str, i['intra'])), i['pat'], ''.join(map(str, i['split'])), i['mv'] if i['four'] else i['mv'][0], i['cmv']))
        d = a[f][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int) - b[f][0][my * 16:my * 16 + 16, mx * 16:mx * 16 + 16].astype(int)
        ys, xs = np.nonzero(d)
        if len(ys):
            print('    luma', [(int(x), int(y), int(d[y, x])) for y, x in zip(ys, xs)][:12])
        for c in (1, 2):
            d = a[f][c][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int) - b[f][c][my * 8:my * 8 + 8, mx * 8:mx * 8 + 8].astype(int)
            ys, xs = np.nonzero(d)
            if len(ys):
                print('    plane', c, [(int(x), int(y), int(d[y, x])) for y, x in zip(ys, xs)][:12])

if __name__ == '__main__':
    main()
