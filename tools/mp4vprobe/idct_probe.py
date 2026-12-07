# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Windows' inverse DCT: random coefficient blocks against candidate IDCTs.

MPEG quantisation with a flat intra matrix of 8s at quant 1 makes each AC coefficient its level (2 L W Q / 16),
so blocks of any coefficients can be sent. Hypotheses also tested here: MPEG quantisation's mismatch control
(the sum of the coefficients made odd through the last one) and the matrix loading."""
import sys
import numpy as np
import ifr, vlc
from mp4vlib import Vol

T = vlc.intra()
W, H = 64, 32
VOL = Vol(W, H, quant_type=1, intra_matrix=[8] * 64)
BASE = ifr.run(None, cbpy_code='0011', blocks={}, qp=1, vol=VOL)


def chen_wang(F):
    """An integer separable IDCT of the Chen-Wang kind: 11-bit row constants, rows then columns."""
    W1, W2, W3, W5, W6, W7 = 2841, 2676, 2408, 1609, 1108, 565
    b = [int(x) for x in F.flatten()]

    def row(r):
        x = b[8 * r:8 * r + 8]
        x0, x1, x2, x3, x4, x5, x6, x7 = (x[0] << 11) + 128, x[4] << 11, x[6], x[2], x[1], x[7], x[5], x[3]
        if not (x1 | x2 | x3 | x4 | x5 | x6 | x7):
            b[8 * r:8 * r + 8] = [x[0] << 3] * 8
            return
        x8 = W7 * (x4 + x5); x4 = x8 + (W1 - W7) * x4; x5 = x8 - (W1 + W7) * x5
        x8 = W3 * (x6 + x7); x6 = x8 - (W3 - W5) * x6; x7 = x8 - (W3 + W5) * x7
        x8 = x0 + x1; x0 -= x1
        x1 = W6 * (x3 + x2); x2 = x1 - (W2 + W6) * x2; x3 = x1 + (W2 - W6) * x3
        x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7
        x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2
        x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8
        b[8 * r:8 * r + 8] = [(x7 + x1) >> 8, (x3 + x2) >> 8, (x0 + x4) >> 8, (x8 + x6) >> 8,
                              (x8 - x6) >> 8, (x0 - x4) >> 8, (x3 - x2) >> 8, (x7 - x1) >> 8]

    def col(c):
        x = b[c::8]
        x0, x1, x2, x3, x4, x5, x6, x7 = (x[0] << 8) + 8192, x[4] << 8, x[6], x[2], x[1], x[7], x[5], x[3]
        if not (x1 | x2 | x3 | x4 | x5 | x6 | x7):
            v = (x[0] + 32) >> 6
            for i in range(8):
                b[c + 8 * i] = v
            return
        x8 = W7 * (x4 + x5) + 4; x4 = (x8 + (W1 - W7) * x4) >> 3; x5 = (x8 - (W1 + W7) * x5) >> 3
        x8 = W3 * (x6 + x7) + 4; x6 = (x8 - (W3 - W5) * x6) >> 3; x7 = (x8 - (W3 + W5) * x7) >> 3
        x8 = x0 + x1; x0 -= x1
        x1 = W6 * (x3 + x2) + 4; x2 = (x1 - (W2 + W6) * x2) >> 3; x3 = (x1 + (W2 - W6) * x3) >> 3
        x1 = x4 + x6; x4 -= x6; x6 = x5 + x7; x5 -= x7
        x7 = x8 + x3; x8 -= x3; x3 = x0 + x2; x0 -= x2
        x2 = (181 * (x4 + x5) + 128) >> 8; x4 = (181 * (x4 - x5) + 128) >> 8
        out = [(x7 + x1) >> 14, (x3 + x2) >> 14, (x0 + x4) >> 14, (x8 + x6) >> 14,
               (x8 - x6) >> 14, (x0 - x4) >> 14, (x3 - x2) >> 14, (x7 - x1) >> 14]
        for i in range(8):
            b[c + 8 * i] = out[i]

    for r in range(8):
        row(r)
    for c in range(8):
        col(c)
    return np.clip(np.array(b).reshape(8, 8), 0, 255)


def exact(F):
    return np.clip(np.floor(ifr.idct_float(F) + 0.5), 0, 255)


def coefficients(coefs, mismatch):
    F = np.zeros(64, int)
    F[0] = 1024
    for pos, lev in coefs:
        F[ifr.ZIGZAG[pos]] = lev
    if mismatch and F.sum() % 2 == 0:
        F[63] += -1 if F[63] % 2 else 1
    return F.reshape(8, 8)


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 5)
    stats = {}
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 400
    for t in range(n):
        k = int(rng.integers(1, 12))
        pos = sorted(rng.choice(np.arange(1, 64), k, replace=False))
        coefs = [(int(p), int(rng.integers(-150, 151)) or 1) for p in pos]
        f = ifr.run(None, qp=1, cbpy_code='00010', blocks={0: T.block(coefs)}, vol=VOL)
        if f is None:
            stats['no frame'] = stats.get('no frame', 0) + 1
            continue
        got = f[0][:8, :8].astype(int)
        for mismatch in (False, True):
            F = coefficients(coefs, mismatch)
            for name, fn in (('exact', exact), ('chen-wang', chen_wang)):
                key = '%s%s' % (name, ' +mismatch' if mismatch else '')
                e = int(np.abs(fn(F) - got).max())
                s = stats.setdefault(key, [0, 0, 0])
                s[0] += e == 0
                s[1] += 1
                s[2] = max(s[2], e)
    for k, v in stats.items():
        print('%-22s %s' % (k, v if isinstance(v, int) else '%d of %d blocks exact, worst %d' % tuple(v)))


if __name__ == '__main__':
    main()
