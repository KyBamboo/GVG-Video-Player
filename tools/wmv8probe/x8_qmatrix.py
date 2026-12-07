# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: frame bit 0's quantisation matrix. Block 1 after orientation code 5 (the other AC mode, table 0 by
three bits; scan B), one coefficient by the 7-bit escape at each run 0-62 and a few levels, with bit 0 = 0 and 1:
the magnitude Windows used, found exactly by trying values at the escape's place through the reference transform
against block 1's prediction.

  python x8_qmatrix.py Q      writes data/x8_qmatrix_qQ.json: {bit0: [[magnitude per level] per run]}
"""
import sys, os, json
import numpy as np
import x8w as W
import idct_fit as F

Q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
LEVELS = (3, 15, 30)
W.setsize(32, 16)
E = '111101111'
ESC7 = '1111101101111'   # the other mode's table 0: escape with a 7-bit level
SCAN = [tuple(p) for p in json.load(open(os.path.join(W.L.DATA, 'x8_ac_lq_m0.json')))['0']['scan']]


def ctx(bit0):
    return (bit0 + '010' + '001' + '0' + '110' + E + '0001' + '000000' + '0' + '0' + E + '0001' + '000001' + '0' + '1' + E
            + '0000' + '000011' + '1' + '0' + '00' + '11101')


def magnitude(block, pred, pos, guess):
    r = block - pred
    for m in sorted(range(max(1, guess // 2), guess * 3 + 40), key=lambda v: abs(v - guess)):
        c = np.zeros((8, 8), int)
        c[pos] = m
        if np.array_equal(F.mpeg2_ref(c), r):
            return m
    return None


out = {}
for bit0 in '01':
    c = ctx(bit0)
    f = W.frame(c + '1011', Q)
    pred = f[0][:8, 8:16].astype(int)
    rows = []
    for run in range(63):
        row = []
        for lv in LEVELS:
            b = c + '0000' + '000' + ESC7 + W.ub(lv, 7) + W.ub(run, 6) + '1' + '0'
            g = W.frame(b, Q)
            row.append(None if g is None else magnitude(g[0][:8, 8:16].astype(int), pred, SCAN[run + 1], W.ac_mag(Q, lv + 1)))
        rows.append(row)
    out[bit0] = rows
for run in range(63):
    a, b = out['0'][run], out['1'][run]
    print('run %2d %s: %s | %s | ratio %s' % (run, SCAN[run + 1], a, b,
                                              ' '.join('%.3f' % (y / x) if x and y else '-' for x, y in zip(a, b))))
json.dump(out, open(os.path.join(W.L.DATA, 'x8_qmatrix_q%d.json' % Q), 'w'))
