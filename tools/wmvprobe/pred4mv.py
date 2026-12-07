# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which neighbours a macroblock of four vectors predicts from: neighbours given whole-pel vectors far apart, the
macroblock itself skipped, and the vector of each of its blocks found in Windows' output by matching the reference.
With and without the sequence header's RTM flag, at the frame's left edge, in the middle and at the right edge.

  python pred4mv.py
"""
import numpy as np
import wmvlab as L, wmvlib as W, mv_codes as V, compare_frames as C

PQ = 5
MBW, MBH = 6, 6
REF_UNIT = V.random_i(seed=7, span=40)
CODE = {tuple(v): c for c, v in V.json.load(open(V.DATA))['0'].items()}

def diff_bits(d):
    """Class and extra bits of a difference of whole pels (quarter units, multiple of 4, in -16..16)."""
    m = abs(d)
    if m == 0:
        return 0, ''
    c = next(k for k in range(1, 6) if V.OFFSET[k] <= m <= V.OFFSET[k] + (1 << ({1: 1, 2: 2, 3: 3, 4: 4, 5: 7}[k])) - 1)
    n = {1: 2, 2: 3, 3: 4, 4: 5, 5: 8}[c]
    return c, L.ub(((m - V.OFFSET[c]) << 1) | (1 if d < 0 else 0), n)

def mv_bits(dx, dy):
    cx, ex = diff_bits(dx)
    cy, ey = diff_bits(dy)
    return CODE[(cx, cy, 0)] + ex + ey

def frame(target, given):
    """MB `target` skipped with four vectors; `given` {k: (dx, dy)} differences for some before it."""
    s = L.ub(1, 2) + '1' + L.ub(PQ, 5) + '0' + '01' + '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '0' + '0'
    for k in range(MBW * MBH):
        if k == target:
            s += '1' + '1'
        elif k in given:
            s += '0' + '0' + mv_bits(*given[k])
        else:
            s += '0' + '1'
    return L.to_bytes(s)

def find(fr, ref, x, y):
    """The block's vector: (dx, dy) in whole pels by matching 8x8 luma."""
    blk = fr[y:y + 8, x:x + 8]
    found = []
    for dy in range(-12, 13):
        for dx in range(-12, 13):
            yy, xx = y + dy, x + dx
            if yy < 0 or xx < 0 or yy + 8 > ref.shape[0] or xx + 8 > ref.shape[1]:
                continue
            if np.array_equal(ref[yy:yy + 8, xx:xx + 8], blk):
                found.append((dx * 4, dy * 4))
    return found

def run(rtm, mx, my=2):
    priv = L.seq(rtm=rtm)
    k = my * MBW + mx
    # (dx, dy) differences so that the neighbours end up apart; each's prediction comes out as GVG reads it
    given = {}
    if my > 0:
        if mx > 0:
            given[k - MBW - 1] = (4, 0)
        given[k - MBW] = (-8, 4)
        if mx < MBW - 1:
            given[k - MBW + 1] = (12, -4)
    if mx > 0:
        given[k - 1] = (-4, -8)
    u = frame(k, given)
    a = L.decode(priv, [REF_UNIT, u], V.W_, V.H_)[0]
    b, dmg = C.ours('WMV3', V.W_, V.H_, priv, [REF_UNIT, u])
    info, _ = C.probe('WMV3', V.W_, V.H_, priv, [REF_UNIT, u], 1)
    ref = a[0][0]
    out = []
    for n in range(4):
        x, y = mx * 16 + (n & 1) * 8, my * 16 + (n >> 1) * 8
        out.append(find(a[1][0], ref, x, y))
    gv = info[k]['mv']
    nb = {name: info[j]['mv'][0] for name, j in (('above left', k - MBW - 1), ('above', k - MBW), ('above right', k - MBW + 1), ('left', k - 1)) if 0 <= j < 36 and (name == 'above' or (name != 'left' and (mx > 0 if 'left' in name else mx < MBW - 1)) or (name == 'left' and mx > 0))}
    print('RTM %d, MB %d,%d: neighbours %s' % (rtm, mx, my, nb))
    print('   Windows blocks %s' % out)
    print('   GVG     blocks %s; frames same %s' % (gv, all(np.array_equal(a[1][c], b[1][c]) for c in range(3))))

if __name__ == '__main__':
    for rtm in (1, 0):
        for mx in (0, 2, 5):
            run(rtm, mx)
