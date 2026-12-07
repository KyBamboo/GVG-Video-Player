# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fitting WMV 8's 8x4 and 4x8 inverse transforms against data/abt_blocks.npz (abt_data.py): for each candidate,
how many halves come out exactly (clamp(reference + transform(coefficients)) equal to Windows' output), and the
spread of the errors.

  python abt_fit.py
"""
import math, os
import numpy as np
import w8lib as L

D = np.load(os.path.join(L.DATA, 'abt_blocks.npz'))


def dct(n):
    return np.array([[(math.sqrt(1 / n) if u == 0 else math.sqrt(2 / n)) * math.cos((2 * x + 1) * u * math.pi / (2 * n))
                      for u in range(n)] for x in range(n)])  # [x, u]


def exact(c, rnd='half_up'):
    r, k = c.shape
    s = dct(r) @ c @ dct(k).T
    if rnd == 'half_up':
        return np.floor(s + 0.5 + 1e-9).astype(int)
    if rnd == 'half_even':
        return np.round(s).astype(int)
    return np.trunc(s).astype(int)


def score(name, fn, key):
    c, r, o = D[key + '_c'], D[key + '_r'], D[key + '_o']
    good, errs = 0, []
    for i in range(len(c)):
        w = np.clip(r[i] + fn(c[i]), 0, 255)
        e = o[i] - w
        good += not e.any()
        errs += e[e != 0].tolist()
    vals = {int(k): int(v) for k, v in zip(*np.unique(errs, return_counts=True))} if errs else {}
    print('  %-34s %3d of %d exact, errors %s' % (name, good, len(c), vals))
    return good


import idct_fit as F

K = 8 * math.sqrt(8)  # MPEG-2 reference row pass: 8 sqrt 8 times the orthonormal transform; its column pass, 1 / that


def rows8_cols4_float(c):
    """8x4: MPEG-2's row pass on each 8-wide row, then a float 4-point pass down the columns (scaled 1 / K)."""
    R = np.array([F.mpeg2_ref_1d_row([int(v) for v in row]) for row in c])
    return np.floor(dct(4) @ R / K + 0.5 + 1e-9).astype(int)


def rows4_float_cols8(c):
    """4x8: a float 4-point pass along each 4-wide row (scaled K, rounded), then MPEG-2's column pass."""
    R = np.floor(c @ dct(4).T * K + 0.5 + 1e-9).astype(int)  # 8 x 4
    cols = [F.mpeg2_ref_1d_col([int(v) for v in R[:, x]]) for x in range(4)]
    return np.array(cols).T


def cols4_float_rows8(c):
    """8x4, the other order: float 4-point down columns first (scaled K), then MPEG-2's column pass along rows."""
    R = np.floor(dct(4) @ c * K + 0.5 + 1e-9).astype(int)
    return np.array([F.mpeg2_ref_1d_col([int(v) for v in row]) for row in R])


def cols8_rows4_float(c):
    """4x8, the other order: MPEG-2's row pass down each 8-high column, then float 4-point along rows."""
    R = np.array([F.mpeg2_ref_1d_row([int(v) for v in c[:, x]]) for x in range(4)]).T  # 8 x 4
    return np.floor(R @ dct(4).T / K + 0.5 + 1e-9).astype(int)


if __name__ == '__main__':
    for key, shape in (('110', '8 wide, 4 high'), ('111', '4 wide, 8 high')):
        print('%s (%s):' % (key, shape))
        for rnd in ('half_up', 'half_even', 'trunc'):
            score('exact, ' + rnd, lambda c, rnd=rnd: exact(c, rnd), key)
        if key == '110':
            score('rows MPEG-2, cols 4 float', rows8_cols4_float, key)
            score('cols 4 float, rows MPEG-2 col', cols4_float_rows8, key)
        else:
            score('rows 4 float, cols MPEG-2', rows4_float_cols8, key)
            score('cols MPEG-2 row, rows 4 float', cols8_rows4_float, key)
