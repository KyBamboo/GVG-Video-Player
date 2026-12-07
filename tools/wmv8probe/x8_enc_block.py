# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
import sys, os
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import numpy as np
import w8lib as L, w8lab as E, x8w as W

w, h, kb, seed = 176, 144, 20, 1
units, keys, times, priv = L.encode('WMV2', L.ramp(w, h, 2, seed=seed), w, h, kb, (30, 1))
b = L.bits_of(units[0])
q = int(b[8:13], 2)
body = b[14:14 + 400]
f = W.frame(body, q)
c0 = W.sparse(f, q, 0)
print('block 0 bits', body[:67])
print('base', sorted(c0.items()))
for i in range(1, 67):
    bb = body[:i] + ('1' if body[i] == '0' else '0') + body[i + 1:]
    g = W.frame(bb, q)
    if g is None:
        print(i, body[i], 'broken')
        continue
    c = W.sparse(g, q, 0)
    if c is None:
        print(i, body[i], 'no fit')
        continue
    d = {k: c.get(k, 0) for k in set(c) | set(c0) if c.get(k, 0) != c0.get(k, 0)}
    print(i, body[i], sorted(d.items()))
