# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: what each orientation code means in block 5 when its neighbours (blocks 1-4) take codes 0-4 at random:
block 5's 12 predictions matched against the 12 exact predictions of x8_pred5_exact.py (numbered by their code in
x8_pred5.py's context). Prints each neighbour code combination's mapping, code -> prediction."""
import sys, os, json, random
import numpy as np
import x8w as W
import x8_pred5 as P5
import x8_pred5_exact as X

Q = 9
ORIENT00 = P5.ORIENT00


def build(rng, codes):
    bits = '0' + '010' + '001' + rng.choice('01') + '110' + P5.coefs(rng, 6)
    if not W.ends_at(bits, len(bits), Q, 0):
        return None
    for blk, (pre, n) in enumerate((('00', 5), ('', 4), ('', 3), ('', 5)), 1):
        b = bits + pre + ORIENT00[codes[blk - 1]] + '001' + rng.choice('01') + P5.coefs(rng, n)
        if W.frame(b, Q) is None or not W.ends_at(b, len(b), Q, blk):
            return None
        bits = b
    return bits


def match(ctx, pred):
    e = X.edges(ctx)
    hits = []
    for k, fn in X.F.items():
        want = np.array([[fn(e, y, x) for x in range(8)] for y in range(8)])
        if np.array_equal(want, pred):
            hits.append(k)
    return hits


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    rng = random.Random(seed)
    W.setsize(32, 16)
    seen = {}
    got = 0
    for trial in range(n * 5):
        codes = [rng.randrange(5) for _ in range(4)]
        bits = build(rng, codes)
        if bits is None:
            continue
        f = W.frame(bits, Q)
        ctx = f[0][:16, :32].astype(int)
        m = []
        for oc in ORIENT00:
            b = bits + oc + '1011'
            g = W.frame(b, Q)
            if g is None or not W.ends_at(b, len(b), Q, 5):
                m = None
                break
            h = match(ctx, g[0][8:16, 8:16].astype(int))
            m.append(h[0] if len(h) == 1 else ('?' if not h else 'x'))
        if m is None:
            continue
        key = tuple(codes)
        seen.setdefault(key, []).append(tuple(m))
        got += 1
        if got >= n:
            break
    for key in sorted(seen):
        ms = set(seen[key])
        print('neighbour codes (1, 2, 3, 4) = %s: %s' % (key, ' / '.join(' '.join('%2s' % v for v in m) for m in ms)))
    json.dump({' '.join(map(str, k)): [list(m) for m in set(v)] for k, v in seen.items()},
              open(os.path.join(W.L.DATA, 'x8_orient_map.json'), 'w'))
