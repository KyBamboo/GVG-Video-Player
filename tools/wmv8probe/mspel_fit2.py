# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's sub-pixel interpolation, 2-D: least squares over the 4x4 reference window around the whole-pixel
position (rows and columns -1..2), for the cases the 1-D fit (mspel_fit.py) leaves open; then exact candidate
forms built from the 4-tap filter H(a, b, c, d) = (-a + 9b + 9c - d + 8) >> 4, clamped.

  python mspel_fit2.py
"""
import numpy as np
import mspel_fit as F

Y = F.Y


def window(v):
    x0, y0 = F.mbx * 16 + (v[0] >> 1), F.mby * 16 + (v[1] >> 1)
    t = np.zeros((16, 16, 4, 4), int)
    for y in range(16):
        for x in range(16):
            t[y, x] = Y[y0 + y - 1:y0 + y + 3, x0 + x - 1:x0 + x + 3]
    return t


def fit(t, o):
    A = np.concatenate([t.reshape(256, 16), np.ones((256, 1))], axis=1)
    w, *_ = np.linalg.lstsq(A, o.reshape(-1).astype(float), rcond=None)
    return np.round(w[:16].reshape(4, 4) * 256, 1), round(w[16], 2)


def H(a, b, c, d):
    return np.clip((-a + 9 * b + 9 * c - d + 8) >> 4, 0, 255)


def hrow(t, r):
    """The horizontal half-pixel value in window row r."""
    return H(t[..., r, 0], t[..., r, 1], t[..., r, 2], t[..., r, 3])


def vcol(t, c):
    return H(t[..., 0, c], t[..., 1, c], t[..., 2, c], t[..., 3, c])


cands = {
    'H of rows (x half)': lambda t: hrow(t, 1),
    'avg(H of rows, right pixel)': lambda t: (hrow(t, 1) + t[..., 1, 2] + 1) >> 1,
    'V of columns (y half)': lambda t: vcol(t, 1),
    'avg(V col 1, V col 2)': lambda t: (vcol(t, 1) + vcol(t, 2) + 1) >> 1,
    'H of V columns': lambda t: H(vcol(t, 0), vcol(t, 1), vcol(t, 2), vcol(t, 3)),
    'V of H rows': lambda t: H(hrow(t, 0), hrow(t, 1), hrow(t, 2), hrow(t, 3)),
    'avg(V col 1, H of V cols)': lambda t: (vcol(t, 1) + H(vcol(t, 0), vcol(t, 1), vcol(t, 2), vcol(t, 3)) + 1) >> 1,
    'avg(H of V cols, V col 2)': lambda t: (H(vcol(t, 0), vcol(t, 1), vcol(t, 2), vcol(t, 3)) + vcol(t, 2) + 1) >> 1,
    'avg(V of H rows, H row... )': lambda t: (H(hrow(t, 0), hrow(t, 1), hrow(t, 2), hrow(t, 3)) + vcol(t, 2) + 1) >> 1,
    'avg(pixel, H of row)': lambda t: (t[..., 1, 1] + hrow(t, 1) + 1) >> 1,
    'avg(V col 1, V of H rows)': lambda t: (vcol(t, 1) + H(hrow(t, 0), hrow(t, 1), hrow(t, 2), hrow(t, 3)) + 1) >> 1,
    'avg(V col 1, V of H rows), no +1': lambda t: (vcol(t, 1) + H(hrow(t, 0), hrow(t, 1), hrow(t, 2), hrow(t, 3))) >> 1,
    'pixel': lambda t: t[..., 1, 1],
}

for v, what in (((4, 3), 'y half'), ((2, -5), 'y half'), ((3, 3), 'both half'), ((-5, 1), 'both half'), ((4, 2), 'whole'),
                ((-6, 4), 'whole')):
    t = window(v)
    for bit in '01':
        o = F.output(v, bit)
        w, off = fit(t, o)
        good = [name for name, fn in cands.items() if (fn(t) == o).all()]
        print('vector %s (%s), bit %s: exact forms %s' % (v, what, bit, good or 'none'))
        if not good:
            print('    least squares x256 (rows -1..2, columns -1..2), offset %.2f:\n%s' % (off, w))
