# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block 1 with an orientation code of the other AC mode (table 00 code 5, '11101'): its AC table bits, last codes,
a run-0 'more' code, and its scan by chaining that code (residual against block 1's prediction with DC 0)."""
import sys, os, json, random
import numpy as np
import x8w as W

Q = 9
W.setsize(32, 16)
PRE = (sys.argv[3] if len(sys.argv) > 3 else '0') + '010' + '001' + '0' + '110'
ESC4 = '111101111'
oc = sys.argv[1] if len(sys.argv) > 1 else '11101'
t = int(sys.argv[2]) if len(sys.argv) > 2 else 0
# block 0: five small coefficients, a texture of moderate contrast
b0 = PRE + ESC4 + '0001' + W.ub(0, 6) + '0' + '0' + ESC4 + '0001' + W.ub(1, 6) + '0' + '1' + ESC4 + '0000' + W.ub(3, 6) + '1' + '0'
assert W.ends_at(b0, len(b0), Q, 0)
base = b0 + '00' + oc + '1011'
f = W.frame(base, Q)
assert W.ends_at(base, len(base), Q, 1)
P = f[0][:8, 8:16].astype(int)
W.PRED[1] = P
print('block 1 prediction rows 0, 7:', P[0].tolist(), P[7].tolist())
hdr = b0 + '00' + oc + '0000' + W.ub(t, 3)   # DC table 2's AC-follows level 0, then the AC table
lasts = W.last_codes(hdr, Q, blk=1, depth=9)
one = sorted([(c, {p: v for p, v in (co or {}).items() if p != (0, 0)}) for c, co in lasts], key=lambda r: len(r[0]))
one = [(c, co) for c, co in one if len(co) == 1]
print(len(lasts), 'last codes; the shortest:', one[:6])
T1 = one[0][0]
(pos1, v1), = one[0][1].items()
# a 'more' code whose coefficient is at T1's place (run 0): try short strings S with S + T1 giving two coefficients
cands = []
import itertools
for n in range(2, 8):
    for bits in itertools.product('01', repeat=n):
        S = ''.join(bits)
        b = hdr + S + T1
        g = W.frame(b, Q)
        if g is None or not W.ends_at(b, len(b), Q, 1):
            continue
        co = {p: v for p, v in (W.sparse(g, Q, 1) or {}).items() if p != (0, 0)}
        if len(co) == 2 and co.get(pos1, 0) > 0:
            b2 = hdr + S + S + T1
            g2 = W.frame(b2, Q)
            if g2 is not None and W.ends_at(b2, len(b2), Q, 1):
                co2 = {p: v for p, v in (W.sparse(g2, Q, 1) or {}).items() if p != (0, 0)}
                if len(co2) == 3:
                    cands.append((S, co))
    if cands:
        break
print('run-0 more codes:', cands[:3])
M = cands[0][0]
scan = [(0, 0), pos1]
prev = {pos1}
for k in range(1, 63):
    b = hdr + M * k + T1
    g = W.frame(b, Q)
    if g is None:
        print('k', k, 'broken')
        break
    co = W.sparse(g, Q, 1)
    if co is None:
        print('k', k, 'no fit')
        break
    s = set(p for p in co if p != (0, 0))
    new = s - prev
    if len(new) != 1:
        print('k', k, 'new', new)
        break
    scan.append(new.pop())
    prev = s
print(len(scan), scan)
