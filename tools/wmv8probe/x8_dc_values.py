# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block 0's value for each final DC level (DC table 2) at each quantiser, and fits."""
import sys, os, json
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import numpy as np
import x8w as W, idct_fit as F

CLASSES = [('110', 1, 0), ('1110', 2, 0), ('11110', 3, 0), ('111110', 4, 0), ('111111', 5, 1), ('1010111', 7, 1),
           ('10101101', 9, 2), ('101011000101', 13, 2), ('10101100011', 17, 4), ('10101100100', 33, 5)]


def code(L):
    if L == 0:
        return '1011'
    a = abs(L)
    for c, base, n in CLASSES:
        if base <= a < base + 2 ** n:
            return c + W.ub(a - base, n) + ('1' if L < 0 else '0')


out = {}
for q in range(1, 32):
    row = {}
    for L in range(-64, 65):
        f = W.frame('1' + '010' + code(L), q)
        row[L] = None if f is None else W.value(f, 0)
    out[q] = row
    print(q, ' '.join('%s' % row[L] for L in range(-6, 7)), '|', row[20], row[-20], row[64], row[-64], flush=True)
json.dump(out, open('data/x8_dc_values.json', 'w'))
# fits: 128 + idct of a DC coefficient q*L (the reference transform's DC-only path: (c + 4) >> 3)
for q in range(1, 32):
    bad = []
    for L in range(-64, 65):
        v = out[q][L]
        want = min(255, max(0, 128 + ((q * L + 4) >> 3)))
        if v != want:
            bad.append((L, v, want))
    print('q %2d: %d differ from 128 + ((q L + 4) >> 3): %s' % (q, len(bad), bad[:6]))
