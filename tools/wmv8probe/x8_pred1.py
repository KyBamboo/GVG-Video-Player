# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: block 1's spatial prediction (top row, only a left neighbour), per orientation code, from random textures
in block 0 (AC table 6 codes, q < 13): block 1 = orientation table 00 + code + DC level 0 (no residual).

  python x8_pred1.py N SEED      writes data/x8_pred1.npz (block 0 and block 1 pixels per code)
"""
import sys, os, json, random
import numpy as np
import x8w as W

Q = 9
ORIENT00 = ['0', '100', '101', '1100', '1101', '11101', '111000', '111001', '111100', '111101', '111110', '111111']
AC6 = json.load(open(os.path.join(W.L.DATA, 'x8_ac_q9.json')))['6']
MORE = [(c, r) for c, k, r, p, m in AC6['codes'] if k == 'more' and r <= 6 and len(c) <= 10]
LAST = [(c, r) for c, k, r, p, m in AC6['codes'] if k == 'last' and r <= 6 and len(c) <= 10]
PRE = '1' + '010' + '001' + '0' + '110'   # DC table 2, AC follows +1, AC table 6


ESC4 = '111101111'   # table 6: escape, 4-bit level


def block0(rng):
    """Random coefficients by escapes: 3-10 of levels 1-4 at random places."""
    k = rng.randrange(3, 11)
    places = sorted(rng.sample(range(1, 40), k))
    s, pos = '', 0
    for i, p in enumerate(places):
        s += ESC4 + W.ub(rng.randrange(0, 4), 4) + W.ub(p - pos - 1, 6) + ('1' if i == k - 1 else '0') + rng.choice('01')
        pos = p
    return s


if __name__ == '__main__':
    n, seed = int(sys.argv[1]), int(sys.argv[2])
    rng = random.Random(seed)
    W.setsize(32, 16)
    xs, ys, codes = [], [], []
    tries = 0
    while len(xs) < n and tries < n * 10:
        tries += 1
        b0 = PRE + block0(rng)
        f0 = W.frame(b0, Q)
        if f0 is None or not W.ends_at(b0, len(b0), Q, 0):
            continue
        p0 = f0[0][:8, :8].astype(int)
        if p0.min() < 8 or p0.max() > 247 or np.ptp(p0[:, 7]) < 2 * Q:
            continue
        row = []
        for oc in ORIENT00:
            b = b0 + '00' + oc + '1011'
            f = W.frame(b, Q)
            if f is None or not W.ends_at(b, len(b), Q, 1):
                row = None
                break
            row.append(f[0][:8, 8:16].astype(int))
        if row is None:
            continue
        xs.append(p0)
        ys.append(np.array(row))
        if len(xs) % 20 == 0:
            print(len(xs), 'contexts', flush=True)
    np.savez(os.path.join(W.L.DATA, 'x8_pred1.npz'), x=np.array(xs), y=np.array(ys))
    print(len(xs), 'contexts of', tries)
