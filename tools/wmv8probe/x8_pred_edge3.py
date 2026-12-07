# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 edge fills: block 9 of a 32x16 frame (row 1, column 3, the right edge: no top-right block), every code
with DC level 0; with every neighbour after code 0 its row is M0 (the measured rule), so code k is prediction k.
The missing top-right filled by rules and tested against x8_pred5_exact's formulas."""
import sys, random
import numpy as np
import x8w as W
import x8_pred5 as P5
import x8_pred5_exact as X
import x8_orient_map2 as OM2

Q = 9
W.setsize(32, 16)
rng = random.Random(3)
RULES = {'T[7]': lambda T: np.full(8, T[7]), 'mean T': lambda T: np.full(8, (int(T[:8].sum()) + 4) >> 3),
         '128': lambda T: np.full(8, 128), 'mirror': lambda T: T[7::-1]}
res = {k: [0] * 12 for k in RULES}
got = tries = 0
while got < int(sys.argv[1]) and tries < 40 * int(sys.argv[1]):
    tries += 1
    bits, ch = OM2.build(rng, [0, 0, 0, 0, 0])
    if bits is None:
        continue
    b8 = None
    for pre in ('0', ''):
        b = bits + pre + '001' + rng.choice('01') + P5.coefs(rng, 2)
        if W.frame(b, Q) is not None and W.ends_at(b, len(b), Q, 8):
            b8 = b
            break
    if b8 is None:
        continue
    preds = []
    for oc in P5.ORIENT00:
        b = b8 + oc + '1011'
        g = W.frame(b, Q)
        if g is None or not W.ends_at(b, len(b), Q, 9):
            preds = None
            break
        preds.append(g[0][8:16, 24:32].astype(int))
    if preds is None:
        continue
    c = W.frame(b8, Q)[0].astype(int)
    for name, rule in RULES.items():
        T = np.concatenate([c[7, 24:32], rule(c[7, 24:32])])
        T6 = np.concatenate([c[6, 24:32], rule(c[6, 24:32])])
        e = dict(L=c[8:16, 23], L6=c[8:16, 22], T=T, T6=T6, C=int(c[7, 23]))
        for k in range(12):
            want = np.array([[X.F[k](e, y, x) for x in range(8)] for y in range(8)])
            res[name][k] += np.array_equal(want, preds[k])
    got += 1
for name, r in res.items():
    print('right edge, top-right filled %-7s: exact %s of %d (%d tries)' % (name, r, got, tries))
