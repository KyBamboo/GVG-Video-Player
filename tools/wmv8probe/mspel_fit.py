# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fitting WMV 8's sub-pixel interpolation (mspel_probe.py): for half-pixel vectors in x, y or both, and the bit
after the vector 0 or 1, Windows' macroblock against 4-tap candidates on the reference (least squares first, then
exact integer forms).

  python mspel_fit.py
"""
import numpy as np
import mspel_probe as S

ref = S.ref
Y = ref.planes[0].astype(int)
mbx, mby = S.mbx, S.mby


def output(v, bit):
    f = S.frame(S.INTER0 + S.MVC[v] + bit + '0000')
    return f[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16].astype(int)


def taps(v, axis):
    """For each output sample, the 4 reference samples along an axis around the whole-pixel position."""
    x0, y0 = mbx * 16 + (v[0] >> 1), mby * 16 + (v[1] >> 1)
    t = np.zeros((16, 16, 4), int)
    for y in range(16):
        for x in range(16):
            for i, o in enumerate((-1, 0, 1, 2)):
                t[y, x, i] = Y[y0 + y + (o if axis == 1 else 0), x0 + x + (o if axis == 0 else 0)]
    return t


def lstsq(t, o):
    A = np.concatenate([t.reshape(-1, 4), np.ones((256, 1))], axis=1)
    w, *_ = np.linalg.lstsq(A, o.reshape(-1).astype(float), rcond=None)
    return w


h4 = lambda t, r=8: np.clip((-t[..., 0] + 9 * t[..., 1] + 9 * t[..., 2] - t[..., 3] + r) >> 4, 0, 255)

for v, axis in (((3, 2), 0), ((-5, 4), 0), ((4, 3), 1), ((2, -5), 1)) if __name__ == '__main__' else ():
    for bit in '01':
        o = output(v, bit)
        t = taps(v, axis)
        w = lstsq(t, o)
        print('vector %s (%s half), bit %s: least squares weights %s offset %.2f; (-1 9 9 -1 + 8) >> 4 misses %d of 256' % (
            v, 'x' if axis == 0 else 'y', bit, np.round(w[:4] * 16, 2), w[4], int((h4(t) != o).sum())))
