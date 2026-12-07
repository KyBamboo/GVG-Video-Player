# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Candidate integer inverse transforms against Windows' WMV 7 output (data/idct_blocks.npz from idct_data.py):
the count of samples and blocks each gets wrong. All use the cosines scaled by 2048 * sqrt(2) (W1-W7) and 181/256
for 1/sqrt(2); they differ in the factorisation's rounding points.

  python idct_fit.py
"""
import math, os
import numpy as np
import w8lib as L

W1, W2, W3, W5, W6, W7, W0 = 2841, 2676, 2408, 1609, 1108, 565, 2048


def exact(c, mode):
    k = np.array([[(math.sqrt(0.5) if u == 0 else 1.0) / 2 * math.cos((2 * x + 1) * u * math.pi / 16)
                   for u in range(8)] for x in range(8)])
    s = k @ c @ k.T
    if mode == 'half_up':
        return np.floor(s + 0.5 + 1e-9)
    if mode == 'half_even':
        return np.round(s)
    return np.trunc(s)


def evenodd_1d(b, pre_shift, pre_round, out_shift):
    """One pass of the even/odd split: b[0..7] (ints) to 8 outputs. The products are taken >> pre_shift (with
    pre_round added) before the butterflies, the sums rounded >> out_shift at the end."""
    a1 = (W1 * b[1] + W7 * b[7] + pre_round) >> pre_shift
    a7 = (W7 * b[1] - W1 * b[7] + pre_round) >> pre_shift
    a5 = (W5 * b[5] + W3 * b[3] + pre_round) >> pre_shift
    a3 = (W3 * b[5] - W5 * b[3] + pre_round) >> pre_shift
    a2 = (W2 * b[2] + W6 * b[6] + pre_round) >> pre_shift
    a6 = (W6 * b[2] - W2 * b[6] + pre_round) >> pre_shift
    a0 = (W0 * b[0] + W0 * b[4]) >> pre_shift
    a4 = (W0 * b[0] - W0 * b[4]) >> pre_shift
    s1 = (181 * (a1 - a5 + a7 - a3) + 128) >> 8
    s2 = (181 * (a1 - a5 - a7 + a3) + 128) >> 8
    r = 1 << (out_shift - 1)
    return [(a0 + a2 + a1 + a5 + r) >> out_shift, (a4 + a6 + s1 + r) >> out_shift,
            (a4 - a6 + s2 + r) >> out_shift, (a0 - a2 + a7 + a3 + r) >> out_shift,
            (a0 - a2 - a7 - a3 + r) >> out_shift, (a4 - a6 - s2 + r) >> out_shift,
            (a4 + a6 - s1 + r) >> out_shift, (a0 + a2 - a1 - a5 + r) >> out_shift]


def evenodd(c, row_first=True):
    m = [[int(v) for v in row] for row in c]
    if not row_first:
        m = [list(r) for r in zip(*m)]
    rows = [evenodd_1d(r, 0, 0, 8) for r in m]
    cols = [evenodd_1d([rows[y][x] for y in range(8)], 3, 4, 14) for x in range(8)]
    out = np.array([[cols[x][y] for x in range(8)] for y in range(8)])
    return out if row_first else out.T


def w32(v):
    """A C int's value: 32 bits, wrapping (Windows' transform wraps on extreme blocks, as C's int does)."""
    return ((v + (1 << 31)) & 0xFFFFFFFF) - (1 << 31)


def mpeg2_ref_1d_row(b):
    x1, x2, x3, x4, x5, x6, x7 = w32(b[4] << 11), b[6], b[2], b[1], b[7], b[5], b[3]
    if not (x1 | x2 | x3 | x4 | x5 | x6 | x7):
        return [w32(b[0] << 3)] * 8
    x0 = w32((b[0] << 11) + 128)
    x8 = w32(W7 * (x4 + x5)); x4 = w32(x8 + (W1 - W7) * x4); x5 = w32(x8 - (W1 + W7) * x5)
    x8 = w32(W3 * (x6 + x7)); x6 = w32(x8 - (W3 - W5) * x6); x7 = w32(x8 - (W3 + W5) * x7)
    x8 = w32(x0 + x1); x0 = w32(x0 - x1)
    x1 = w32(W6 * (x3 + x2)); x2 = w32(x1 - (W2 + W6) * x2); x3 = w32(x1 + (W2 - W6) * x3)
    x1 = w32(x4 + x6); x4 = w32(x4 - x6); x6 = w32(x5 + x7); x5 = w32(x5 - x7)
    x7 = w32(x8 + x3); x8 = w32(x8 - x3); x3 = w32(x0 + x2); x0 = w32(x0 - x2)
    x2 = w32(w32(181 * w32(x4 + x5)) + 128) >> 8; x4 = w32(w32(181 * w32(x4 - x5)) + 128) >> 8
    return [w32(x7 + x1) >> 8, w32(x3 + x2) >> 8, w32(x0 + x4) >> 8, w32(x8 + x6) >> 8,
            w32(x8 - x6) >> 8, w32(x0 - x4) >> 8, w32(x3 - x2) >> 8, w32(x7 - x1) >> 8]


def mpeg2_ref_1d_col(b):
    x1, x2, x3, x4, x5, x6, x7 = w32(b[4] << 8), b[6], b[2], b[1], b[7], b[5], b[3]
    if not (x1 | x2 | x3 | x4 | x5 | x6 | x7):
        return [w32(b[0] + 32) >> 6] * 8
    x0 = w32((b[0] << 8) + 8192)
    x8 = w32(W7 * (x4 + x5) + 4); x4 = w32(x8 + (W1 - W7) * x4) >> 3; x5 = w32(x8 - (W1 + W7) * x5) >> 3
    x8 = w32(W3 * (x6 + x7) + 4); x6 = w32(x8 - (W3 - W5) * x6) >> 3; x7 = w32(x8 - (W3 + W5) * x7) >> 3
    x8 = w32(x0 + x1); x0 = w32(x0 - x1)
    x1 = w32(W6 * (x3 + x2) + 4); x2 = w32(x1 - (W2 + W6) * x2) >> 3; x3 = w32(x1 + (W2 - W6) * x3) >> 3
    x1 = w32(x4 + x6); x4 = w32(x4 - x6); x6 = w32(x5 + x7); x5 = w32(x5 - x7)
    x7 = w32(x8 + x3); x8 = w32(x8 - x3); x3 = w32(x0 + x2); x0 = w32(x0 - x2)
    x2 = w32(w32(181 * w32(x4 + x5)) + 128) >> 8; x4 = w32(w32(181 * w32(x4 - x5)) + 128) >> 8
    return [w32(x7 + x1) >> 14, w32(x3 + x2) >> 14, w32(x0 + x4) >> 14, w32(x8 + x6) >> 14,
            w32(x8 - x6) >> 14, w32(x0 - x4) >> 14, w32(x3 - x2) >> 14, w32(x7 - x1) >> 14]


def mpeg2_ref(c):
    rows = [mpeg2_ref_1d_row([int(v) for v in r]) for r in c]
    cols = [mpeg2_ref_1d_col([rows[y][x] for y in range(8)]) for x in range(8)]
    return np.array([[cols[x][y] for x in range(8)] for y in range(8)])


CANDIDATES = {
    'exact, halves up': lambda c: exact(c, 'half_up'),
    'exact, halves to even': lambda c: exact(c, 'half_even'),
    'MPEG-2 reference (rows, columns)': mpeg2_ref,
    'even/odd, rows then columns': lambda c: evenodd(c, True),
    'even/odd, columns then rows': lambda c: evenodd(c, False),
}

if __name__ == '__main__':
    Z = np.load(os.path.join(L.DATA, 'idct_blocks.npz'))
    COEFS, OUTS = Z['coefs'].astype(np.int64), Z['outs']
    for name, fn in CANDIDATES.items():
        bad_s = bad_b = 0
        for c, o in zip(COEFS, OUTS):
            p = np.clip(np.array(fn(c), dtype=np.int64), 0, 255)
            d = int((p != o).sum())
            bad_s += d
            bad_b += d > 0
        print('%-36s %6d samples wrong in %5d of %d blocks' % (name, bad_s, bad_b, len(COEFS)))
