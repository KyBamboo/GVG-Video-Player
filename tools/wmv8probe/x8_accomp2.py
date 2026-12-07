# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the AC term a DC level adds, exactly. Block 1 (top row) after orientation codes 0 (prediction 1,
horizontal), 2 (prediction 2, vertical), 1 (prediction 0, smooth), a final DC level L (DC table 2's codes): the
residual against level 0 tried as DC q L plus a value a at (0, 1) and/or b at (1, 0)."""
import sys
import numpy as np
import x8w as W
import idct_fit as F

q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
W.setsize(32, 16)
E6 = '111101111'
B0 = '0' + '010' + '001' + '0' + '110' + E6 + '0010' + W.ub(0, 6) + '0' + '0' + E6 + '0001' + W.ub(2, 6) + '1' + '1'
CL = [(2, '1110', 0), (3, '11110', 0), (4, '111110', 0), (5, '111111', 1), (7, '1010111', 1), (9, '10101101', 2),
      (13, '101011000101', 2), (17, '10101100011', 4), (33, '10101100100', 5)]


def dc(L):
    a = abs(L)
    for base, c, n in CL:
        if base <= a < base + 2 ** n:
            return c + W.ub(a - base, n) + ('1' if L < 0 else '0')


for code, name, where in (('0', 'pred 1', [(0, 1)]), ('101', 'pred 2', [(1, 0)]), ('100', 'pred 0', [(0, 1), (1, 0)])):
    base = W.frame(B0 + '00' + code + '1011', q)[0][:8, 8:16].astype(int)
    res = []
    for L in (2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 40, -2, -5, -16):
        g = W.frame(B0 + '00' + code + dc(L), q)
        r = g[0][:8, 8:16].astype(int) - base
        hits = []
        for a in range(-60, 61):
            c = np.zeros((8, 8), int)
            c[0, 0] = q * L
            for p in where:
                c[p] = a
            if np.array_equal(F.mpeg2_ref(c), r):
                hits.append(a)
        res.append('%d: %s' % (L, hits[0] if len(hits) == 1 else hits[:3]))
    print('q %d %s: %s' % (q, name, ', '.join(res)), flush=True)
