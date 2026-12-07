# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measures the scan orders and inverse transforms of inter blocks through Windows' decoder: a flat reference, a central
macroblock with a zero vector and one coefficient in its first (sub)block, written with the escape's fixed lengths so that
any run and level can be had. For each run the output must be the transform of a coefficient at exactly one position.

  python inter_scan.py        writes data/scans_inter.json
"""
import json, os, sys
import numpy as np
import wmvlib as W, wmvlab as L, ac_codes as A
import mv_codes as V

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'scans_inter.json')
AC = json.load(open(A.DATA))
CBP = json.load(open(os.path.join(HERE, 'data', 'cbp_inter.json')))['0']
CODE = {v: k for k, v in CBP.items()}
TT = json.load(open(os.path.join(HERE, 'data', 'tt_codes.json')))['5']
SUB = {v: k for k, v in TT['subblk'].items()}
PRIV = L.seq(vstx=1)
K = V.MY * V.MBW + V.MX
FLAT = V.random_i(span=1)
REF = L.decode(PRIV, [FLAT], V.W_, V.H_)[0][0][0].astype(int)
ESC = AC['hr_inter']['escape']
PQ = 5

T8 = np.array([[12, 12, 12, 12, 12, 12, 12, 12], [16, 15, 9, 4, -4, -9, -15, -16], [16, 6, -6, -16, -16, -6, 6, 16],
               [15, -4, -16, -9, 9, 16, 4, -15], [12, -12, -12, 12, 12, -12, -12, 12], [9, -16, 4, 15, -15, -4, 16, -9],
               [6, -16, 16, -6, -6, 16, -16, 6], [4, -9, 15, -16, 16, -15, 9, -4]])
T4 = np.array([[17, 17, 17, 17], [22, 10, -10, -22], [17, -17, -17, 17], [10, -22, 22, -10]])

def hdr(ttfrm):
    return L.ub(1, 2) + '1' + L.ub(PQ, 5) + '0' + '0000' + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + '1' + L.ub(ttfrm, 2) + '0' + '0'

def esc(run, level):
    """A block's only coefficient, by the escape's fixed lengths (the first in the frame says them: level 7, run 6 bits)."""
    return ESC + '00' + '1' + '111' + '11' + L.ub(run, 6) + ('1' if level < 0 else '0') + L.ub(abs(level), 7)

def frame(ttfrm, sub, run, level):
    s = hdr(ttfrm) + '1' * K + '0' + '010' + CODE[32] + sub + esc(run, level) + '1' * (V.MBW * V.MBH - K - 1)
    fr, fails = L.decode(PRIV, [FLAT, L.to_bytes(s)], V.W_, V.H_)
    if len(fr) < 2 or (fr[1][0].max() == 0 and fr[1][1].max() == 0):
        return None
    y0, x0 = V.MY * 16, V.MX * 16
    return (fr[1][0][y0:y0 + 8, x0:x0 + 8].astype(int) - REF[y0:y0 + 8, x0:x0 + 8])

def model(w, h, u, v, value):
    """The residual of the coefficient at column u, row v of a w x h transform."""
    Tw, Th = (T8 if w == 8 else T4), (T8 if h == 8 else T4)
    c = np.zeros((h, w), dtype=int)
    c[v, u] = value
    a = np.zeros((h, w), dtype=int)
    for r in range(h):
        for x in range(w):
            a[r, x] = (int(np.dot(c[r], Tw[:, x])) + 4) >> 3
    o = np.zeros((h, w), dtype=int)
    for x in range(w):
        for y in range(h):
            o[y, x] = (int(np.dot(a[:, x], Th[:, y])) + 64 + (1 if h == 8 and y >= 4 else 0)) >> 7
    return o

SHAPES = {
    '8x8': (0, '', 8, 8, (0, 0)),
    '8x4_top': (1, '11', 8, 4, (0, 0)),
    '8x4_bottom': (1, '10', 8, 4, (4, 0)),
    '4x8_left': (2, '11', 4, 8, (0, 0)),
    '4x8_right': (2, '10', 4, 8, (0, 4)),
    '4x4_0': (3, SUB[8], 4, 4, (0, 0)),
    '4x4_1': (3, SUB[4], 4, 4, (0, 4)),
    '4x4_2': (3, SUB[2], 4, 4, (4, 0)),
    '4x4_3': (3, SUB[1], 4, 4, (4, 4)),
}

def measure(name, level=20):
    ttfrm, sub, w, h, (oy, ox) = SHAPES[name]
    scan = []
    misses = 0
    for run in range(w * h):
        d = frame(ttfrm, sub, run, level)
        if d is None:
            print(name, 'run', run, 'broken')
            break
        e = d.copy()
        e[oy:oy + h, ox:ox + w] = 0
        if e.any():
            print(name, 'run', run, 'changes outside')
        block = d[oy:oy + h, ox:ox + w]
        value = level * 2 * PQ
        hits = [(u, v) for v in range(h) for u in range(w) if np.array_equal(model(w, h, u, v, value), block)]
        if len(hits) != 1:
            # the nearest instead, and how near
            near = min(((np.abs(model(w, h, u, v, value) - block).sum(), u, v) for v in range(h) for u in range(w)))
            print(name, 'run', run, 'exact', hits, 'nearest', near)
            misses += 1
            scan.append((near[1], near[2]))
        else:
            scan.append(hits[0])
    print(name, len(scan), 'positions,', len(set(scan)), 'distinct,', misses, 'not exact')
    return scan

if __name__ == '__main__':
    out = {}
    for name in SHAPES:
        out[name] = measure(name)
    json.dump(out, open(DATA, 'w', newline='\n'), indent=0)
    for n in ('8x8', '8x4_top', '4x8_left', '4x4_0'):
        print(n, out[n])
    print('same 8x4:', out['8x4_top'] == out['8x4_bottom'], '4x8:', out['4x8_left'] == out['4x8_right'],
          '4x4:', all(out['4x4_%d' % i] == out['4x4_0'] for i in range(4)))
