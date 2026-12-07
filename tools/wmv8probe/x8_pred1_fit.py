# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fit x8_pred1.py's data: each orientation code's prediction of block 1, pixel by pixel, as weights on block 0's
right column (and a constant); prints each pixel's weights and the worst residual."""
import sys, os
import numpy as np
import x8w as W

Z = np.load(os.path.join(W.L.DATA, 'x8_pred1.npz'))
X, Y = Z['x'], Z['y']          # X: n x 8 x 8 (block 0), Y: n x 12 x 8 x 8 (block 1 per code)
n = len(X)
A = np.hstack([X.reshape(n, 64).astype(float), np.ones((n, 1))])
codes = [int(a) for a in sys.argv[1:]] or range(Y.shape[1])
for k in codes:
    print('code %d' % k)
    worst = 0
    for yy in range(8):
        line = []
        for xx in (0, 1, 7):
            t = Y[:, k, yy, xx].astype(float)
            w, *_ = np.linalg.lstsq(A, t, rcond=None)
            r = np.abs(A @ w - t).max()
            worst = max(worst, r)
            big = [(i // 8, i % 8, w[i]) for i in np.argsort(-np.abs(w[:64]))[:4] if abs(w[i]) > 0.04]
            line.append('(%d,%d): %s c%.1f' % (yy, xx, ' '.join('%d%d:%+.2f' % b for b in big), w[64]))
        print('   ' + ' | '.join(line))
    print('  worst residual %.2f' % worst)
