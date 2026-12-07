# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The 4-point pass of WMV 8's 8x4 transform (abt_fit.py: the 8-point rows are MPEG-2's row pass): from each 8x4
half, the row pass's output R (exact) and Windows' result (unclamped columns only) as (4 inputs, 4 outputs) pairs;
least squares for the 4x4 matrix and offset, then the matrix times powers of two, to read integer constants.

  python abt_fit4.py
"""
import numpy as np
import abt_fit as A
import idct_fit as F

D = A.D
X, Y = [], []
for c, r, o in zip(D['110_c'], D['110_r'], D['110_o']):
    R = np.array([F.mpeg2_ref_1d_row([int(v) for v in row]) for row in c])
    d = o.astype(int) - r
    for x in range(8):
        if ((o[:, x] > 0) & (o[:, x] < 255)).all():
            X.append(R[:, x])
            Y.append(d[:, x])
X, Y = np.array(X, float), np.array(Y, float)
print('%d columns' % len(X))
A1 = np.concatenate([X, np.ones((len(X), 1))], axis=1)
for n in range(4):
    w, *_ = np.linalg.lstsq(A1, Y[:, n], rcond=None)
    print('output %d: weights x 2^17 %s, offset %.3f' % (n, np.round(w[:4] * (1 << 17), 1), w[4]))
print('orthonormal 4-point / (8 sqrt 8) x 2^17:')
print(np.round(A.dct(4) / A.K * (1 << 17), 1))
