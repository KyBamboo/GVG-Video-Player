# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: AC terms a block's DC level adds. Block 1 (top row, after a textured block 0) with each orientation
code and a final DC level L, against the same block with level 0: the residual read back as coefficients (rounded
estimate, checked exactly through the reference transform); per code (and its prediction number under row M1)."""
import sys, json, os
import numpy as np
import x8w as W
import idct_fit as F

q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
W.setsize(32, 16)
ORIENT00 = ['0', '100', '101', '1100', '1101', '11101', '111000', '111001', '111100', '111101', '111110', '111111']
M1 = [1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10]
E6 = '111101111'
B0 = '0' + '010' + '001' + '0' + '110' + E6 + '0010' + W.ub(0, 6) + '0' + '0' + E6 + '0001' + W.ub(2, 6) + '1' + '1'
CODES = {2: '1110', 3: '11110', 4: '111110', 5: '1111110', 6: '1111111', 7: '10101110', 8: '10101111'}


def dc(L):
    return CODES[abs(L)] + ('1' if L < 0 else '0')


def exact(r):
    est = np.linalg.solve(W._BASIS, r.reshape(64).astype(float)).reshape(8, 8)
    c = np.round(est).astype(int)
    if np.array_equal(F.mpeg2_ref(c), r):
        return c
    for v in range(8):
        for u in range(8):
            for d in (-1, 1):
                cc = c.copy()
                cc[v, u] += d
                if np.array_equal(F.mpeg2_ref(cc), r):
                    return cc
    return None


assert W.ends_at(B0, len(B0), q, 0)
for k, oc in enumerate(ORIENT00):
    base = W.frame(B0 + '00' + oc + '1011', q)[0][:8, 8:16].astype(int)
    out = []
    for L in (2, 3, 5, 8, -2, -5):
        b = B0 + '00' + oc + dc(L)
        g = W.frame(b, q)
        if g is None or not W.ends_at(b, len(b), q, 1):
            out.append('%d: ?' % L)
            continue
        r = g[0][:8, 8:16].astype(int) - base
        c = exact(r)
        if c is None:
            out.append('%d: no fit' % L)
            continue
        nz = {(v, u): int(c[v, u]) for v in range(8) for u in range(8) if c[v, u]}
        out.append('%d: %s' % (L, nz))
    print('code %2d (prediction %2d): %s' % (k, M1[k], '; '.join(out)), flush=True)
