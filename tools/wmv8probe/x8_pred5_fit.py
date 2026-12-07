# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fit x8_pred5.py's data: block 5's prediction per orientation code as weights on the pixels around it (rows 6-7
above it from x 6 to 23, columns 6-7 left of it); prints, per code, the worst residual and each pixel's main
weights (input named T6:x / T7:x for rows 6 and 7 at frame column x, L6:y / L7:y for columns 6, 7 at frame row y)."""
import sys, os
import numpy as np
import x8w as W

name = sys.argv[1] if len(sys.argv) > 1 else 'x8_pred5.npz'
Z = np.load(os.path.join(W.L.DATA, name))
C, P = Z['ctx'], Z['pred']
n = len(C)
inputs = [('T%d:%d' % (r, x), (r, x)) for r in (6, 7) for x in range(6, 24)] + [('L%d:%d' % (c, y), (y, c)) for c in (6, 7) for y in range(8, 16)]
A = np.array([[C[i][y, x] for _, (y, x) in inputs] + [1] for i in range(n)], float)
codes = [int(a) for a in sys.argv[2:]] or range(P.shape[1])
for k in codes:
    worst = 0
    rows = []
    for yy in range(8):
        cells = []
        for xx in range(8):
            t = P[:, k, yy, xx].astype(float)
            w, *_ = np.linalg.lstsq(A, t, rcond=None)
            worst = max(worst, np.abs(A @ w - t).max())
            big = [(inputs[i][0], w[i]) for i in np.argsort(-np.abs(w[:-1]))[:3] if abs(w[i]) > 0.06]
            cells.append(' '.join('%s%+.2f' % b for b in big))
        rows.append(cells)
    print('code %d: worst residual %.2f' % (k, worst))
    for yy in (0, 3, 7):
        print('   row %d: %s' % (yy, ' | '.join(rows[yy][xx] for xx in (0, 3, 7))))
