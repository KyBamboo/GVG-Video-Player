# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 edge fills, continued: block 4 (left column, row 1: no left neighbour) and block 3 (top row, right edge)
and block 9 (row 1, right edge: no top-right) of a 32x16 frame, every code with DC level 0, rows of codes from the
measured rule; fill rules tested against x8_pred5_exact's formulas."""
import sys, random
import numpy as np
import x8w as W
import x8_pred5 as P5
import x8_pred5_exact as X
import x8_estrun3 as E3

Q = 9
M = {0: list(range(12)), 1: [1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10], 2: [2, 0, 1, 4, 3, 10, 9, 6, 5, 7, 8, 11]}
ROW = lambda a, b, c: 1 if b == 1 else 2 if a == 2 else ({0: 0, 1: 2, 2: 1}[c] if (a, b) == (1, 2) else 0)
CLS = lambda p: 1 if p == 1 else 2 if p == 2 else 0
mean8 = lambda a: (int(np.asarray(a[:8]).sum()) + 4) >> 3


def blocks0to3(rng):
    bits = '0' + '010' + '001' + rng.choice('01') + '110' + P5.coefs(rng, 6)
    if not W.ends_at(bits, len(bits), Q, 0):
        return None
    for blk, (pre, n) in enumerate((('00' + '0', 5), ('0', 4), ('0', 3)), 1):
        b = bits + pre + '001' + rng.choice('01') + P5.coefs(rng, n)
        if W.frame(b, Q) is None or not W.ends_at(b, len(b), Q, blk):
            return None
        bits = b
    return bits


def test(c, y0, x0, preds, row, fill_left=None, fill_tr=None):
    L = c[y0:y0 + 8, x0 - 1] if x0 > 0 else None
    L6 = c[y0:y0 + 8, x0 - 2] if x0 > 0 else None
    T = c[y0 - 1, x0:x0 + 16].astype(int).copy()
    T6 = c[y0 - 2, x0:x0 + 16].astype(int).copy()
    C = c[y0 - 1, x0 - 1] if x0 > 0 else None
    if fill_tr is not None:
        T[8:] = fill_tr(T)
        T6[8:] = fill_tr(T6)
    if L is None:
        v = fill_left(T)
        L, L6, C = np.full(8, v), np.full(8, v), v
    e = dict(L=np.asarray(L).astype(int), L6=np.asarray(L6).astype(int), T=T, T6=T6, C=int(C))
    return [np.array_equal(np.array([[X.F[M[row][k]](e, y, x) for x in range(8)] for y in range(8)]), preds[k]) for k in range(12)]


if __name__ == '__main__':
    n = int(sys.argv[1])
    rng = random.Random(2)
    W.setsize(32, 16)
    res4, res9 = {}, {}
    got = 0
    while got < n:
        bits = blocks0to3(rng)
        if bits is None:
            continue
        p4 = []
        for oc in P5.ORIENT00:
            b = bits + oc + '1011'
            g = W.frame(b, Q)
            if g is None or not W.ends_at(b, len(b), Q, 4):
                p4 = None
                break
            p4.append(g[0][8:16, 0:8].astype(int))
        if p4 is None:
            continue
        c = W.frame(bits, Q)[0][:16, :32].astype(int)
        cc = np.zeros((18, 34), int)   # shift so column -1 exists for the formulas' C lookups
        for name, rule in (('mean of T', mean8), ('T[0]', lambda a: int(a[0])), ('128', lambda a: 128)):
            r = test(c, 8, 0, p4, 2, fill_left=rule)
            res4.setdefault(name, [0] * 12)
            res4[name] = [a + b for a, b in zip(res4[name], r)]
        got += 1
    for name, r in res4.items():
        print('block 4 (left column, row M2), fill %-9s: exact %s of %d' % (name, r, n))
