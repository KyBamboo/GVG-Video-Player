# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the left column's flat value against the pixels around it. 32x16, q 8: block 0 flat V0, block 1 textured
by escapes (table 6), blocks 2, 3 flat; block (1, 0) final level 0 when it is flat: P against V0 and block 1's bottom
row; least squares, then sums with rounding tested exactly."""
import random
import numpy as np
import x8w as W
import x8_flat as FL

q = 8
W.setsize(32, 16)
E6 = '111101111'
rng = random.Random(2)
X, Y = [], []
for trial in range(400):
    L0 = rng.choice([-30, -12, -5, 4, 9, 20, 40])
    s, pos = '', 0
    places = sorted(rng.sample(range(1, 20), rng.randrange(1, 4)))
    for i, p in enumerate(places):
        s += E6 + W.ub(rng.randrange(0, 3), 4) + W.ub(p - pos - 1, 6) + ('1' if i == len(places) - 1 else '0') + rng.choice('01')
        pos = p
    bits = '0' + '010' + FL.dc(L0) + '010' + '0000' + '110' + s
    if W.frame(bits, q) is None or not W.ends_at(bits, len(bits), q, 1):
        continue
    bits += '1011' + '1011'                 # blocks 2, 3 flat (block 2: after a block with AC, the same DC table)
    f0 = W.frame(bits, q)
    if f0 is None or not W.ends_at(bits, len(bits), q, 3):
        continue
    b = bits + '1011'
    f = W.frame(b, q)
    if f is None or not W.ends_at(b, len(b), q, 4):
        continue
    blk = f[0][8:16, 0:8]
    if not (blk == blk[0, 0]).all():
        continue
    V0 = int(f0[0][7, 0])
    TR = f0[0][7, 8:16].astype(int)
    X.append([V0] + TR.tolist())
    Y.append(int(blk[0, 0]))
X, Y = np.array(X), np.array(Y)
A = np.hstack([X, np.ones((len(X), 1))])
w, *_ = np.linalg.lstsq(A, Y.astype(float), rcond=None)
print('%d samples; weights V0 %.4f, TR %s, constant %.2f' % (len(Y), w[0], ' '.join('%.4f' % v for v in w[1:9]), w[9]))
for name, fn in {
    '(15 V0 + TR0 + TR1 + 8) >> 4': lambda x: (15 * x[0] + x[1] + x[2] + 8) >> 4,
    '(7 V0 + TR0 + 4) >> 3': lambda x: (7 * x[0] + x[1] + 4) >> 3,
    '((16 V0 + TR0 + TR1 + V0 + 9) 6899) >> 17': lambda x: ((17 * x[0] + x[1] + x[2] + 9) * 6899) >> 17,
}.items():
    print('%-45s exact in %d of %d' % (name, sum(fn(x) == y for x, y in zip(X, Y)), len(Y)))
