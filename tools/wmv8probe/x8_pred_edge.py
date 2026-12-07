# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: predictions of edge blocks (block 1: top row, only a left neighbour; block 4: left column, only a top
one), every orientation code with DC level 0, neighbours textured at random (x8_pred5.py's way); then fill rules for
the missing pixels tested against x8_pred5_exact's 12 formulas through the code's row (M1 for the top row, M2 for
the left column).

  python x8_pred_edge.py N SEED     collects data/x8_pred_edge.npz and tests
"""
import sys, os, random
import numpy as np
import x8w as W
import x8_pred5 as P5
import x8_pred5_exact as X

Q = 9
M1 = [1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10]
M2 = [2, 0, 1, 4, 3, 10, 9, 6, 5, 7, 8, 11]


def collect(n, seed):
    rng = random.Random(seed)
    W.setsize(32, 16)
    out1, out4 = [], []
    while len(out1) < n:
        b0 = '0' + '010' + '001' + rng.choice('01') + '110' + P5.coefs(rng, 6)
        if not W.ends_at(b0, len(b0), Q, 0):
            continue
        r1 = []
        for oc in P5.ORIENT00:
            b = b0 + '00' + oc + '1011'
            g = W.frame(b, Q)
            if g is None or not W.ends_at(b, len(b), Q, 1):
                r1 = None
                break
            r1.append(g[0][:8, 8:16].astype(int))
        bits = P5.build(rng, '0')
        if r1 is None or bits is None:
            continue
        # block 4 right after blocks 0-3 of a context (build() also gives block 4: cut it off)
        ctx = bits
        cut = None
        for L in range(len(ctx), 0, -1):
            pass
        out1.append((W.frame(b0, Q)[0][:16, :32].astype(int), np.array(r1)))
    return out1


def edges_with(c, y0, x0, fill_top=None, fill_left=None):
    """The neighbourhood of the block at (y0, x0) in frame c, missing parts filled by the given rules."""
    e = {}
    L = c[y0:y0 + 8, x0 - 1] if x0 > 0 else None
    L6 = c[y0:y0 + 8, x0 - 2] if x0 > 0 else None
    T = c[y0 - 1, x0:x0 + 16] if y0 > 0 else None
    T6 = c[y0 - 2, x0:x0 + 16] if y0 > 0 else None
    Cc = c[y0 - 1, x0 - 1] if x0 > 0 and y0 > 0 else None
    if T is None:
        v = fill_top(L)
        T = np.full(16, v)
        T6 = np.full(16, v)
        Cc = v
    if L is None:
        v = fill_left(T)
        L = np.full(8, v)
        L6 = np.full(8, v)
        Cc = v
    return dict(L=L.astype(int), L6=L6.astype(int), T=T.astype(int), T6=T6.astype(int), C=int(Cc))


RULES = {
    'mean': lambda a: (int(a[:8].sum()) + 4) >> 3,
    'first': lambda a: int(a[0]),
    'last': lambda a: int(a[7]),
    '128': lambda a: 128,
}

if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    data = collect(n, seed)
    for name, rule in RULES.items():
        ok = [0] * 12
        for ctx, preds in data:
            e = edges_with(ctx, 0, 8, fill_top=rule)
            for code in range(12):
                fn = X.F[M1[code]]
                want = np.array([[fn(e, y, x) for x in range(8)] for y in range(8)])
                ok[code] += np.array_equal(want, preds[code])
        print('top row, fill %-6s: codes exact in %s of %d' % (name, ok, len(data)))
