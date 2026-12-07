# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter, first look: random model frames (x8model, exact with the loop filter off) decoded by
Windows with the stream's loop switch on; where the pictures differ (by pixel position within the 8x8 block, and
whether differences reach block interiors: a filter inside the decoding loop would carry on through predictions).

  python x8_loop1.py N SEED W H Q
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import w8lab as E

M.HYP['dc_tables'] = [0, 1, 2, 3, 4, 6, 7]
LOOP = E.settings(loop=1)
n, seed, w, h, q = (int(a) for a in sys.argv[1:6])
rng = random.Random(seed)
hist = {0: np.zeros((8, 8), int), 1: np.zeros((8, 8), int), 2: np.zeros((8, 8), int)}
nd = 0
for i in range(n):
    m = M.X8Model(w, h, q, rng=rng)
    try:
        m.run()
    except M.Unknown:
        continue
    f0 = X.frame(m.bits, q, w, h)
    f1 = X.frame(m.bits, q, w, h, priv=LOOP)
    if f0 is None or f1 is None:
        print('refused', f0 is None, f1 is None)
        continue
    same0 = all(np.array_equal(a, b) for a, b in zip((m.Y, m.U, m.V), f0))
    d = [np.abs(a.astype(int) - b.astype(int)) for a, b in zip(f0, f1)]
    for pl in range(3):
        H, W_ = d[pl].shape
        hist[pl] += (d[pl] > 0).reshape(H // 8, 8, W_ // 8, 8).sum(axis=(0, 2))
    print('frame %d: model=off %s; differing pixels Y %d U %d V %d, max %d' % (
        i, same0, (d[0] > 0).sum(), (d[1] > 0).sum(), (d[2] > 0).sum(), max(x.max() for x in d)))
    if (d[0] > 0).any() and nd < 2:
        nd += 1
        np.set_printoptions(linewidth=250)
        print((f1[0].astype(int) - f0[0].astype(int))[:24, :40])
for pl in range(3):
    print('plane', pl)
    print(hist[pl])
