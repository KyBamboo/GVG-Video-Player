# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The coefficient orders when ac_pred_flag is set, measured position by position.

Block 0 of the first macroblock predicts its DC from the left (all neighbours outside: no gradient either way);
block 2 (below it), with block 0's DC set apart, predicts from above. A lone coefficient at each run in block 0
gives the left-predicted order, in block 2 the above-predicted one (block 0 then has no AC to pass on)."""
import json, os
import numpy as np
from mp4vlib import Vol, vos_vo_vol, vop_header, decode
import ifr, vlc

T = vlc.intra()
QP = 8
LEVEL = 6


def frame(blk, run):
    v = Vol(64, 32)
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, QP, b=b)
    for mb in range(8):
        b.code('1')
        b.put(1 if mb == 0 else 0, 1)  # ac_pred_flag
        b.code(('00010' if blk == 0 else '00100') if mb == 0 else '0011')  # cbpy: block 0 / block 2 only
        for k in range(6):
            if mb == 0 and k == 0 and blk == 2:
                b.code('10' + '11')  # luma DC size 2, +3: block 2 then predicts from above
            else:
                b.code('11' if k >= 4 else '011')
            if mb == 0 and k == blk:
                b.code(T.event(1, run, LEVEL))
    b.stuff()
    return b.bytes()


def position(blk, run):
    f, *_ = decode([frame(blk, run)], 64, 32)
    if not f:
        return None
    y = f[0][0].astype(float)
    r0, c0 = (0, 0) if blk == 0 else (8, 0)
    got = y[r0:r0 + 8, c0:c0 + 8]
    best = (1e9, None)
    for p in range(1, 64):
        F = np.zeros(64)
        F[p] = ifr.dequant(LEVEL, QP)
        img = ifr.idct_float(F.reshape(8, 8))
        e = np.abs((got - got.mean()) - (img - img.mean())).max()
        best = min(best, (e, p))
    return best


out = {}
for blk, name in ((0, 'from_left'), (2, 'from_above')):
    order = [0]
    for run in range(63):
        e, p = position(blk, run)
        order.append(p)
        if e > 1.5:
            print('  %s run %d: best fit error %.2f' % (name, run, e))
    out[name] = order
    print('%s (ac_pred, DC %s): %s' % (name, name.replace('_', ' '), order))
    print('  a permutation: %s' % (sorted(order) == list(range(64))))
json.dump(out, open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'ac_scans.json'), 'w'))
