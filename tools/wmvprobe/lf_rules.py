# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The loop filter's rule for the edge between a macroblock's lower two luma blocks, measured: a reference with a step
across that edge only, a P frame whose central macroblock has four vectors and no coefficients in those two blocks, and
different things in the blocks above them. The third line of each group of four shows whether the group was filtered.

  python lf_rules.py
"""
import sys
import numpy as np
import wmvlab as L, inter_scan as I, mv_codes as V
import json, os

PRIV = L.seq(vstx=1, loop=1)
MX, MY = 2, 2
STEP = 14
HERE = os.path.dirname(os.path.abspath(__file__))
CBP = I.CODE
ZERO_C = '010'  # motion vector table 0: zero difference, coefficients
INTRA_N = '001101'
INTRA_C = '111'
T = next(c for c, e in I.AC['lm_inter']['codes'].items() if e[0] == 1 and tuple(e[1]) == (1, 0))
ZL, ZC = V.LUMA[0], V.CHROMA[0]
TI = None

def reference():
    """An I frame of flat blocks, those of the central macroblock's lower right block a step above the rest."""
    bw = 2 * V.MBW
    dc = {}
    s = L.i_header(pq=5)
    step = 5 // 2 + 6  # the DC step at quantiser 5
    default = (1024 + step // 2) // step
    def code(diff, table):
        m = abs(diff)
        return table[m] + ('' if m == 0 else ('1' if diff < 0 else '0'))
    cdc = {}
    for my in range(V.MBH):
        for mx in range(V.MBW):
            s += '1' + '0'  # no block coded (as coded against the prediction: nothing coded so far), no AC prediction
            for n in range(4):
                x, y = 2 * mx + (n & 1), 2 * my + (n >> 1)
                a, c, b = dc.get((x - 1, y), default), dc.get((x, y - 1), default), dc.get((x - 1, y - 1), default)
                pred = c if abs(a - b) < abs(b - c) else a
                want = default + (STEP if (mx, my, n) == (MX, MY, 3) else 0)
                s += code(want - pred, V.LUMA)
                dc[(x, y)] = want
            s += ZC * 2
    return L.to_bytes(s)

REF_UNIT = reference()
REF = L.decode(PRIV, [REF_UNIT], V.W_, V.H_)[0][0]

def header(ttfrm, pq=20):
    # PQINDEX 20 is quantiser 17: half-pel bilinear is '1'; four vectors need mixed: '0000' at high quantisers
    return L.ub(1, 2) + '1' + L.ub(pq, 5) + '0000'

K = MY * V.MBW + MX

def frame(cbp, mvs, tail, ttfrm=0):
    """The central macroblock with four vectors: pattern, vector codes, the rest."""
    hdr = L.ub(1, 2) + '1' + L.ub(20, 5) + '0000'
    # the type plane raw, the skip plane raw; tables; frame's transform type
    hdr += '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + L.ub(ttfrm, 2) + '0' + '0'
    s = hdr + '01' * 0
    for k in range(V.MBW * V.MBH):
        if k == K:
            s += '1' + '0' + CBP[cbp] + mvs + tail  # four vectors, not skipped
        else:
            s += '0' + '1'  # one vector, skipped
    fr, fails = L.decode(PRIV, [REF_UNIT, L.to_bytes(s)], V.W_, V.H_)
    return fr[1] if len(fr) > 1 else None

def groups(f):
    """Whether each group of the edge was filtered, by its third line: (top, bottom); or None if the frame is broken."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return None
    x, y = MX * 16 + 8, MY * 16 + 8
    d = f[0].astype(int) - REF[0].astype(int)
    return bool(d[y + 2, x] or d[y + 2, x - 1]), bool(d[y + 6, x] or d[y + 6, x - 1])

def show(name, f):
    g = groups(f)
    print('%-58s %s' % (name, 'broken' if g is None else 'top %s bottom %s' % ('F' if g[0] else '-', 'F' if g[1] else '-')), flush=True)

def main():
    # nothing coded at all in the luma: chroma pattern only
    # b1 inter: uncoded, or with coefficients of each shape (frame transform type)
    show('all four predicted, one chroma block coded', frame(2, '', T + '0'))
    show('b1 8x8 coded', frame(16, ZERO_C, T + '0'))
    show('b1 8x4 both', frame(16, ZERO_C, '0' + T + '0' + T + '0', 1))
    show('b1 8x4 top', frame(16, ZERO_C, '11' + T + '0', 1))
    show('b1 8x4 bottom', frame(16, ZERO_C, '10' + T + '0', 1))
    show('b1 4x8 both', frame(16, ZERO_C, '0' + T + '0' + T + '0', 2))
    show('b1 4x8 left', frame(16, ZERO_C, '11' + T + '0', 2))
    show('b1 4x8 right', frame(16, ZERO_C, '10' + T + '0', 2))
    tt = json.load(open(os.path.join(HERE, 'data', 'tt_codes.json')))['20']
    sub = {v: k for k, v in tt['subblk'].items()}
    for p in (8, 4, 2, 1, 15):
        show('b1 4x4 pattern %d' % p, frame(16, ZERO_C, sub[p] + (T + '0') * bin(p).count('1'), 3))
    show('b0 8x8 coded', frame(32, ZERO_C, T + '0'))
    # b1 intra: the AC prediction flag is read only if a neighbour is intra (there's none here)
    show('b1 intra, nothing coded', frame(16, INTRA_N, ZL))
    show('b1 intra, coded', frame(16, INTRA_C, ZL + next(c for c, e in I.AC['lm_intra']['codes'].items() if e[0] == 1) + '0'))
    show('b0 intra, nothing coded', frame(32, INTRA_N, ZL))
    show('b0 and b1 intra, nothing coded', frame(48, INTRA_N + INTRA_N, '0' + ZL + ZL))
    show('b0, b1, b3 inter, b2 intra', frame(8, INTRA_N, ZL))
    show('b1 a different vector, no coefficients', frame(16, '00010' + '00' + '00', ''))
    show('b2 a different vector, no coefficients', frame(8, '00010' + '00' + '00', ''))
    show('b0 a different vector, no coefficients', frame(32, '00010' + '00' + '00', ''))

if __name__ == '__main__':
    main()
