# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: when a block reads an orientation code, and what it predicts when it doesn't, against the range of the
pixels it predicts from. Block 0: DC +1 and one (1, 0) coefficient of level L (its right column then varies by an
amount set by L); block 1 (top row): with an orientation code (table 00, code 0) or without, DC level 0; its
prediction matched to the 12 formulas (top row missing: the left column's mean). 32x16, q given."""
import sys
import numpy as np
import x8w as W
import x8_pred5_exact as X

q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
W.setsize(32, 16)
E6 = '111101111'
for lv in list(range(0, 16)) + [20, 30]:
    for s in '01':
        b0 = '0' + '010' + '001' + '0' + '110' + E6 + W.ub(lv, 4 if lv < 16 else 4) + W.ub(0, 6) + '1' + s if lv < 16 else \
             '0' + '010' + '001' + '0' + '110' + '11011101001111' + W.ub(lv, 7) + W.ub(0, 6) + '1' + s
        f0 = W.frame(b0, q)
        if f0 is None or not W.ends_at(b0, len(b0), q, 0):
            print(lv, s, 'block 0?')
            continue
        Lc = f0[0][:8, 7].astype(int)
        rng_ = int(Lc.max() - Lc.min())
        res = []
        for name, pre in (('code', '00' + '0'), ('none', '')):
            b = b0 + pre + '1011'
            g = W.frame(b, q)
            if g is None or not W.ends_at(b, len(b), q, 1):
                continue
            m = (int(Lc.sum()) + 4) >> 3
            e = dict(L=Lc, L6=f0[0][:8, 6].astype(int), T=np.full(16, m), T6=np.full(16, m), C=m)
            pred = g[0][:8, 8:16].astype(int)
            match = [k for k in range(12) if np.array_equal(np.array([[X.F[k](e, y, x) for x in range(8)] for y in range(8)]), pred)]
            flat = (pred == pred[0, 0]).all()
            res.append('%s -> %s%s' % (name, match, ' flat %d' % pred[0, 0] if flat else ''))
        print('level %2d sign %s: left column range %3d (min %3d max %3d, mean %3d): %s' % (lv + 1, s, rng_, Lc.min(), Lc.max(), (int(Lc.sum()) + 4) >> 3, '; '.join(res)), flush=True)
