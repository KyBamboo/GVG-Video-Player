# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: block 5 (row 1, column 1 of a 32x16 frame) predicted with every orientation code (table 00) and no
residual, its neighbours (blocks 0-4) textured at random through table 6's escape; frame bit 0 = 0.

  python x8_pred5.py N SEED [NEIGHBOUR_CODE]    writes data/x8_pred5[_code].npz: the frames' luma and block 5 per code
"""
import sys, os, random
import numpy as np
import x8w as W

Q = 9
ORIENT00 = ['0', '100', '101', '1100', '1101', '11101', '111000', '111001', '111100', '111101', '111110', '111111']
ESC4 = '111101111'


def coefs(rng, k, maxplace=30):
    places = sorted(rng.sample(range(1, maxplace), k))
    s, pos = '', 0
    for i, p in enumerate(places):
        s += ESC4 + W.ub(rng.randrange(0, 3), 4) + W.ub(p - pos - 1, 6) + ('1' if i == k - 1 else '0') + rng.choice('01')
        pos = p
    return s


def build(rng, nc):
    """Blocks 0-4's bits, each checked to end where meant: block 0 its own tables, 1-4 an orientation code (table 00
    chosen at block 1), DC table 2's AC-follows +-1, table 6 codes; counts falling so no block reaches its estimate."""
    bits = '0' + '010' + '001' + rng.choice('01') + '110' + coefs(rng, 6)
    if not W.ends_at(bits, len(bits), Q, 0):
        return None
    for blk, (pre, n) in enumerate((('00' + nc, 5), (nc, 4), (nc, 3), (nc, 5)), 1):
        b = bits + pre + '001' + rng.choice('01') + coefs(rng, n)
        if W.frame(b, Q) is None or not W.ends_at(b, len(b), Q, blk):
            return None
        bits = b
    return bits


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    nc = sys.argv[3] if len(sys.argv) > 3 else '0'
    rng = random.Random(seed)
    W.setsize(32, 16)
    ctxs, preds = [], []
    tries = 0
    while len(ctxs) < n and tries < 20 * n:
        tries += 1
        bits = build(rng, nc)
        if bits is None:
            continue
        f = W.frame(bits, Q)
        if f[0].min() < 5 or f[0][:16, :32].max() > 250:
            continue
        row = []
        for oc in ORIENT00:
            b = bits + oc + '1011'
            g = W.frame(b, Q)
            if g is None or not W.ends_at(b, len(b), Q, 5):
                row = None
                break
            row.append(g[0][8:16, 8:16].astype(int))
        if row is None:
            continue
        ctxs.append(f[0][:16, :32].astype(int))
        preds.append(np.array(row))
        if len(ctxs) % 50 == 0:
            print(len(ctxs), 'of', tries, flush=True)
    np.savez(os.path.join(W.L.DATA, 'x8_pred5%s.npz' % ('' if nc == '0' else '_' + nc)), ctx=np.array(ctxs), pred=np.array(preds))
    print(len(ctxs), 'contexts of', tries, 'tries')
