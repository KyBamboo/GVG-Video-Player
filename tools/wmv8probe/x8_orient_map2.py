# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the code row of block 8 (row 1, column 2 of a 32x16 frame) against its neighbours' predictions: left
block 5, top block 2, top-left block 1, top-right block 3 (codes 0-4 at random; blocks 0-5 textured), the first
chroma pair in between DC-only (its bits found by trying). Prints (top-left, top, left predictions) -> row."""
import sys, os, json, random
import numpy as np
import x8w as W
import x8_pred5 as P5
import x8_orient_map as OM

Q = int(sys.argv[3]) if len(sys.argv) > 3 else 9
M = {0: list(range(12)), 1: [1, 0, 2, 3, 4, 11, 8, 6, 5, 7, 9, 10], 2: [2, 0, 1, 4, 3, 10, 9, 6, 5, 7, 8, 11]}
ROWS = {tuple(v): k for k, v in M.items()}
CHROMA = [('010' + '1011', '1011'), ('010' + '1011', '010' + '1011'), ('1011', '1011'), ('110' + '1011', '1011')]


def build(rng, codes):
    bits = OM.build(rng, codes[:4])
    if bits is None:
        return None, None
    b = bits + P5.ORIENT00[codes[4]] + '001' + rng.choice('01') + P5.coefs(rng, 3)
    if W.frame(b, Q) is None or not W.ends_at(b, len(b), Q, 5):
        return None, None
    for u, v in CHROMA:
        bu = b + u
        if W.frame(bu, Q) is not None and W.ends_at(bu, len(bu), Q, 6) and W.ends_at(bu + v, len(bu + v), Q, 7):
            return bu + v, (u, v)
    return None, 'chroma'


def cls(p):
    return 1 if p == 1 else 2 if p == 2 else 0


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    rng = random.Random(seed)
    W.setsize(32, 16)
    res, fails = {}, {}
    got = 0
    for trial in range(n * 6):
        codes = [rng.randrange(5) for _ in range(5)]
        bits, ch = build(rng, codes)
        if bits is None:
            fails[ch] = fails.get(ch, 0) + 1
            continue
        f = W.frame(bits, Q)
        ctx = f[0][:16, :32].astype(int)
        # block 8's neighbourhood in x8_pred5_exact's frame of reference: shift the frame 8 pixels left
        sub = np.zeros((16, 32), int)
        sub[:, :24] = ctx[:, 8:32]
        row = []
        for oc in P5.ORIENT00:
            b = bits + oc + '1011'
            g = W.frame(b, Q)
            if g is None or not W.ends_at(b, len(b), Q, 8):
                row = None
                break
            h = OM.match(sub, g[0][8:16, 16:24].astype(int))
            row.append(h[0] if len(h) == 1 else '?')
        if row is None:
            fails['block 8'] = fails.get('block 8', 0) + 1
            continue
        p1, p2 = M[1][codes[0]], M[1][codes[1]]        # top row: row M1
        p4 = M[2][codes[3]]                              # left column: row M2
        r5 = 1 if p4 == 1 else 2 if p1 == 2 else 0       # block 5's row (its top-left, block 0, is 0)
        p5 = M[r5][codes[4]]
        key = (cls(p1), cls(p2), cls(p5))
        r8 = ROWS.get(tuple(row), tuple(row))
        res.setdefault(key, set()).add(r8)
        got += 1
        if got >= n:
            break
    for k in sorted(res):
        print('top-left %d, top %d, left %d: rows %s' % (k + (sorted(map(str, res[k])),)))
    print('failures', fails)
