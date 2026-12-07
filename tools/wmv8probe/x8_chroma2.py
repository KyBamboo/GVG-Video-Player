# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 chroma prediction: U0 textured at random (the other mode's table 0, escapes), V0 flat, luma flat; U1 (left
neighbour U0) with DC level 0: which of the 12 formulas (top row missing: the left column's mean) it is."""
import sys, json, os, random
import numpy as np
import x8w as W
import x8_pred5_exact as X

Q = 9
W.setsize(32, 16)
LUMA6 = '0' + '010' + '1011' + '010' + '1011' + '1011' + '1011' + '1011' + '1011'
T = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
ESC = T['ac']['lq_m0']['0']['esc4']
rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
hits = {}
got = 0
for trial in range(int(sys.argv[1]) * 5):
    k = rng.randrange(3, 8)
    places = sorted(rng.sample(range(1, 30), k))
    s, pos = '', 0
    for i, p in enumerate(places):
        s += ESC + W.ub(rng.randrange(0, 3), 4) + W.ub(p - pos - 1, 6) + ('1' if i == k - 1 else '0') + rng.choice('01')
        pos = p
    u0 = LUMA6 + '010' + '0000' + '000' + s
    if W.frame(u0, Q) is None or not W.ends_at(u0, len(u0), Q, 6):
        continue
    v0 = u0 + '1011'
    if not W.ends_at(v0, len(v0), Q, 7):
        continue
    bits = v0 + '1011' + '1011'          # luma blocks 8, 9 flat
    if not W.ends_at(bits, len(bits), Q, 9):
        continue
    b = bits + '1011'                     # U1: DC level 0
    f = W.frame(b, Q)
    if f is None or not W.ends_at(b, len(b), Q, 10):
        continue
    U = f[1].astype(int)
    pred = U[0:8, 8:16]
    L = U[0:8, 7]
    m = (int(L.sum()) + 4) >> 3
    e = dict(L=L, L6=U[0:8, 6], T=np.full(16, m), T6=np.full(16, m), C=m)
    match = [kk for kk in range(12) if np.array_equal(np.array([[X.F[kk](e, y, x) for x in range(8)] for y in range(8)]), pred)]
    hits.setdefault(tuple(match), []).append(int(L.max() - L.min()))
    got += 1
    if got >= int(sys.argv[1]):
        break
print('U1 predictions matching formulas, with the left column ranges:', {k: sorted(v) for k, v in hits.items()})
