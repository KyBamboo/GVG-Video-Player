# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An encoder X8 frame at quantiser 13 or more: block 0's bits, read by flipping each (in a 64x48 lab frame)."""
import sys, os
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import numpy as np
import w8lib as L, w8lab as E, x8w as W

for w, h, kb, seed in ((200, 120, 20, 3), (176, 144, 20, 5), (176, 144, 15, 7), (160, 120, 12, 1)):
    units, keys, times, priv = L.encode('WMV2', L.ramp(w, h, 2, seed=seed), w, h, kb, (30, 1))
    b = L.bits_of(units[0])
    q = int(b[8:13], 2)
    print(w, h, kb, 'q', q, 'x8', b[13])
    if b[13] != '1' or q < 13:
        continue
    body = b[14:14 + 400]
    f = W.frame(body, q)
    if f is None:
        print('  lab frame broken')
        continue
    c0 = W.sparse(f, q, 0)
    print('  block 0', c0)
    for i in range(1, 70):
        bb = body[:i] + ('1' if body[i] == '0' else '0') + body[i + 1:]
        g = W.frame(bb, q)
        if g is None:
            print('  ', i, body[i], 'broken')
            continue
        dch = W.first_diff(f, g)
        c = W.sparse(g, q, 0)
        dd = None if c is None or c0 is None else sorted({k: c.get(k, 0) for k in set(c) | set(c0) if c.get(k, 0) != c0.get(k, 0)}.items())
        print('  ', i, body[i], 'first changed', dch, dd)
    break
