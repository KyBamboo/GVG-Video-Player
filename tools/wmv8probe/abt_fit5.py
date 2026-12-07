# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Integer forms of WMV 8's 4-point pass (abt_fit4.py: constants near 4096 cos(pi/4), cos(pi/8), sin(pi/8)): direct
sums  out = (W4 (x0 +- x2) +- W2 x1 +- W6 x3 + round) >> shift, for the 8x4 columns (after MPEG-2's row pass,
shift 17) and the 4x8 rows (before MPEG-2's column pass, shift 8), constants and roundings tried; the butterfly
form (even and odd parts summed before the shift) is the same thing.

  python abt_fit5.py
"""
import itertools
import numpy as np
import abt_fit as A
import idct_fit as F


def p4(x, W4, W2, W6, rnd, shift):
    x0, x1, x2, x3 = (int(v) for v in x)
    a0, a1 = W4 * (x0 + x2), W4 * (x0 - x2)
    b0, b1 = W2 * x1 + W6 * x3, W6 * x1 - W2 * x3
    return [(a0 + b0 + rnd) >> shift, (a1 + b1 + rnd) >> shift, (a1 - b1 + rnd) >> shift, (a0 - b0 + rnd) >> shift]


def t84(W4, W2, W6, rnd, shift=17):
    def fn(c):
        R = np.array([F.mpeg2_ref_1d_row([int(v) for v in row]) for row in c])
        return np.array([p4(R[:, x], W4, W2, W6, rnd, shift) for x in range(8)]).T
    return fn


def t48(W4, W2, W6, rnd, shift=8):
    def fn(c):
        R = np.array([p4(row, W4, W2, W6, rnd, shift) for row in c])  # 8 x 4
        return np.array([F.mpeg2_ref_1d_col([int(v) for v in R[:, x]]) for x in range(4)]).T
    return fn


if __name__ == '__main__':
    import sys
    sys.stdout.reconfigure(line_buffering=True)
    best = {}
    for key, mk, rnds in (('110', t84, (1 << 16, (1 << 16) - 1, 0)), ('111', t48, (128, 127, 0))):
        print(key)
        for W4, W2, W6, rnd in itertools.product((2896, 2897), (3784, 3783, 3785), (1567, 1568), rnds):
            g = A.score('W %d %d %d, +%d' % (W4, W2, W6, rnd), mk(W4, W2, W6, rnd), key)
            if g == 720:
                best.setdefault(key, []).append((W4, W2, W6, rnd))
    print('exact everywhere:', best)
