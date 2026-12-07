# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Coefficients against Windows: every luma block of a frame its own random coefficients (DC, mode, class, a few
AC levels at random places), each macroblock its own QNO, all fitting their blocks' areas; Windows' pictures against
dvac.py's (doubles), block by block.

    py -3.11 ac_probe.py [frames] [seed] [codes per block] [pal]"""
import random, sys
import numpy as np
import dvlib as D, dvmodel as M, dvac as A


def block_bits(levels, mode, cls):
    """DC, mode, class, the AC codes (run, amp) in scan order, EOB."""
    out = format(levels.get(0, 0) & 0x1FF, '09b') + str(mode) + format(cls, '02b')
    at = 1
    for p in sorted(k for k in levels if k):
        out += D.code(p - at, levels[p])
        at = p + 1
    return out + D.EOB


def random_block(rng, ncodes, area_bits):
    while True:
        mode, cls = rng.randrange(2), rng.randrange(4)
        lv = {0: rng.randrange(-200, 201)}
        for p in rng.sample(range(1, 64), rng.randrange(1, ncodes + 1)):
            lv[p] = rng.choice([-1, 1]) * rng.choice([1, 1, 2, 3, rng.randrange(1, 30)])
        bits = block_bits(lv, mode, cls)
        if len(bits) <= area_bits:
            return lv, mode, cls, bits


def run(nframes=2, seed=1, ncodes=3, pal=False):
    rng = random.Random(seed)
    stats = {'blocks': 0, 'exact': 0, 'off1': 0, 'worse': 0}
    worst = []
    for t in range(nframes):
        data, want = {}, {}
        for s in range(12 if pal else 10):
            for n in range(135):
                i, j, k = M.cm_of(pal, s, n)
                x, y, kind = M.mb_place_pal(i, j, k) if pal else M.mb_place_ntsc(i, j, k)
                ys, _ = M.blocks_of_mb(pal, x, y, kind)
                qno = rng.randrange(16)
                bl = []
                for b in range(4):
                    lv, mode, cls, bits = random_block(rng, ncodes, 112)
                    bl.append(bits)
                    want[ys[b]] = (lv, qno, cls, mode)
                bl += [D.dc_block(0), D.dc_block(0)]
                data[(s, n)] = D.areas(bl, qno=qno)
        got = D.decode([D.frame(pal, lambda s, n: data[(s, n)])], pal)[0][0].astype(int)
        for (bx, by), (lv, qno, cls, mode) in want.items():
            exp = A.pixels(lv, qno, cls, mode)
            d = np.abs(got[by:by + 8, bx:bx + 8] - exp)
            stats['blocks'] += 1
            m = int(d.max())
            stats['exact' if m == 0 else 'off1' if m == 1 else 'worse'] += 1
            if m > 1 and len(worst) < 5:
                worst.append((m, lv, qno, cls, mode))
    print(stats)
    for w in worst:
        print('   off by %d: levels %s QNO %d class %d mode %d' % w)


if __name__ == '__main__':
    a = sys.argv[1:]
    run(int(a[0]) if a else 2, int(a[1]) if len(a) > 1 else 1, int(a[2]) if len(a) > 2 else 3, len(a) > 3 and a[3] == 'pal')
