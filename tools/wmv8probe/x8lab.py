# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV 8 X8 key frames: the X8 flag, then given bits, then 1s (an all-1s X8 frame decodes flat,
x8_survey.py); Windows' picture and short accounts of it.

  python x8lab.py      the first block's table bits (bits 1-3) at each value, at q 8 and 20
"""
import numpy as np
import w8lib as L, w8lab as E, w7lab as K

PRIV = E.settings(loop=0)


def frame(bits, q=8, w=64, h=48, fill='1', n=6000, priv=PRIV):
    """Windows' picture (or None) of an X8 key frame: header, X8 flag, bits, then fill."""
    return E.picture(priv, w, h, '0' + '0000000' + L.ub(q, 5) + '1' + bits + fill * n)


def blocks(p, size=8):
    """Each 8x8 block of a plane: its value if flat, else '*'."""
    h, w = p.shape
    out = []
    for y in range(0, h, size):
        row = []
        for x in range(0, w, size):
            b = p[y:y + size, x:x + size]
            row.append('%3d' % b.flat[0] if (b == b.flat[0]).all() else '  *')
        out.append(' '.join(row))
    return out


def describe(f):
    return K.describe(f)


if __name__ == '__main__':
    for q in (8, 20):
        for v in range(8):
            f = frame('1' + L.ub(v, 3), q)
            print('q %2d, bits 1-3 = %s: %s' % (q, L.ub(v, 3), describe(f)))
