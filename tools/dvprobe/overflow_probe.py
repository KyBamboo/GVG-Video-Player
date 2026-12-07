# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where Windows' DV transform overflows: one large weighted coefficient (+-300, +-500: within the 10 bits DV allows)
at each of the 63 AC places, 8-8 and 2-4-8, in the first luma block of each macroblock (class 3 at QNO 15: step 1,
doubled), the other blocks only a DC; Windows' block against the exact transform (dvac.py) and against the rule found
on real files (henrich-weirdqt.mov, v-2002.03.21_18-01-28.avi): a coefficient in column 2 past 256 is taken as 256
with twice the excess taken off column 6 of the same row.

    py -3.11 overflow_probe.py"""
import numpy as np
import dvlib as D, dvenc as E, dvmodel as M, dvac as A


def with_rule(F):
    F = F.copy()
    for v in range(8):
        if abs(F[v, 2]) > 256:
            c = 256 * np.sign(F[v, 2])
            F[v, 6] -= 2 * (c - F[v, 2])
            F[v, 2] = c
    return F


def pixels(F, mode):
    Fp = F.copy()
    Fp[0, 0] *= 2
    return np.clip(np.floor(A.MAT_V[mode] @ (Fp @ A.MAT_H.T) + 128.5 + 1e-9), 0, 255)


def main():
    tests = [(mode, p, sign * level) for mode in (0, 1) for p in range(1, 64) for level in (150, 250)
             for sign in (1, -1)]
    pal = False
    segs, placed, at = {}, {}, 0
    for s in range(10):
        for k in range(27):
            mbs = []
            for q in range(5):
                n = 5 * k + q
                i, j, kk = M.cm_of(pal, s, n)
                x, y, kind = M.mb_place_ntsc(i, j, kk)
                ys, _ = M.blocks_of_mb(False, x, y, kind)
                blocks = []
                for l in range(6):
                    if l == 0 and at < len(tests):
                        mode, p, level = tests[at]
                        placed[(ys[0][0], ys[0][1])] = tests[at]
                        at += 1
                        blocks.append(E.block_bits({0: 0, p: level}, mode, 3))
                    else:
                        blocks.append(E.block_bits({0: 0}, 0, 0))
                mbs.append((15, 0, blocks))
            cms, dropped = E.segment(mbs)
            assert not dropped
            for q in range(5):
                segs[(s, 5 * k + q)] = cms[q]
    f = D.frame(pal, lambda s, n: segs[(s, n)])
    g = D.decode([f], pal)[0][0].astype(int)
    over = {}
    worst_rule = 0
    for (x, y), (mode, p, level) in placed.items():
        F = A.dequant({0: 0, p: level}, 15, 3, mode)
        win = g[y:y + 8, x:x + 8]
        exact = int(np.abs(pixels(F, mode) - win).max())
        rule = int(np.abs(pixels(with_rule(F), mode) - win).max())
        h, v = (A.PLACE248 if mode else A.PLACE88)[p]
        if exact > 3:
            over.setdefault((mode, v, h), []).append((int(F[v, h]), exact, rule))
        worst_rule = max(worst_rule, rule)
    print('%d blocks: Windows more than 3 from the exact transform at (mode, row, column) %s' % (
        len(placed), {k: v for k, v in sorted(over.items())}))
    print('with the rule, Windows within %d of every block' % worst_rule)


if __name__ == '__main__':
    main()
