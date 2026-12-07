# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter: random frames (x8model with the filter in its loop) against Windows with the loop switch
on; for each differing frame the first differing pixel (in luma raster order) and the differences around it.

  python x8_loop_dbg.py N SEED W H Q [k=v odds]
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import w8lab as E

M.HYP['dc_tables'] = [0, 1, 2, 3, 4, 6, 7]
LOOP = E.settings(loop=1)
n, seed, w, h, q = (int(a) for a in sys.argv[1:6])
odds = {k: float(v) for k, v in (a.split('=') for a in sys.argv[6:])}
rng = random.Random(seed)
np.set_printoptions(linewidth=200)
for i in range(n):
    m = M.X8Model(w, h, q, rng=rng, odds=odds, loop=True)
    m.run()
    f = X.frame(m.bits, q, w, h, priv=LOOP)
    if f is None:
        continue
    for name, P, pl in (('Y', m.Y, 0), ('U', m.U, 1), ('V', m.V, 2)):
        d = f[pl].astype(int) - P
        if d.any():
            ys, xs = np.nonzero(d)
            j = np.argmin(ys * 1000 + xs)
            y, x = ys[j], xs[j]
            y0, x0 = max(0, y - 4), max(0, x - 6)
            print('frame %d %s first diff at (%d, %d), %d pixels differ' % (i, name, y, x, (d != 0).sum()))
            print(d[y0:y0 + 10, x0:x0 + 14])
            break
    else:
        print('frame %d same' % i)
