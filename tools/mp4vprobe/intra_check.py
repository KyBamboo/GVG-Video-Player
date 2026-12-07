# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random intra frames from enc.py against Windows' decoder: quant changes, AC prediction, all sorts of levels.
Pixels may differ by 1 where Windows' IDCT rounds otherwise (see idct_probe.py); anything more is a failure."""
import sys
import numpy as np
import enc
from mp4vlib import Vol, decode


def random_frame(rng, w, h):
    v = Vol(w, h)
    qp = int(rng.integers(3, 31))
    qp0 = qp
    mbs = []
    for my in range(h // 16):
        row = []
        for mx in range(w // 16):
            if rng.random() < 0.4:
                qp = int(np.clip(qp + rng.choice([-2, -1, 1, 2]), 1, 31))
            blocks = []
            for k in range(6):
                L = np.zeros(64, int)
                L[0] = int(rng.integers(40, 2048 // enc.dc_scaler(qp, k >= 4) - 1))
                # a few coefficients, more often in the first row and column
                for _ in range(int(rng.integers(0, 6))):
                    idx = int(rng.choice([rng.integers(1, 8), 8 * rng.integers(1, 8), rng.integers(1, 64)]))
                    L[idx] = int(rng.integers(-12, 13))
                blocks.append(L)
            row.append(dict(qp=qp, ac_pred=bool(rng.random() < 0.6), blocks=blocks))
        mbs.append(row)
    return enc.IFrame(v, mbs, qp0)


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 30
    rng = np.random.default_rng(seed)
    bad = 0
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 8)), 16 * int(rng.integers(2, 6))
        fr = random_frame(rng, w, h)
        unit = fr.encode()
        f, *_ = decode([unit], w, h)
        if not f:
            print('frame %d (%dx%d): no frame from Windows' % (t, w, h))
            bad += 1
            continue
        worst = max(int(np.abs(f[0][i].astype(int) - fr.picture[i]).max()) for i in range(3))
        if worst > 1:
            bad += 1
            d = np.abs(f[0][0].astype(int) - fr.picture[0])
            ys, xs = np.nonzero(d > 1)
            print('frame %d (%dx%d): off by %d, first at luma (%d, %d) = macroblock (%d, %d)' %
                  (t, w, h, worst, ys[0] if len(ys) else -1, xs[0] if len(xs) else -1,
                   ys[0] // 16 if len(ys) else -1, xs[0] // 16 if len(xs) else -1))
    print('%d of %d random intra frames as the model says (within 1)' % (n - bad, n))


if __name__ == '__main__':
    main()
