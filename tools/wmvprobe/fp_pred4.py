# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which blocks of four-vector neighbours a P field macroblock's prediction takes (fp.py's pair, NUMREF 0, mixed
vectors): the macroblock under test one vector, none coded, at (2, 2) or at the right edge (5, 2); its above left,
above, above right and left neighbours four vectors (random differences) or one; every block's vector read from the
output. For each case the candidates' blocks that fit are listed.

  python fp_pred4.py [N] [--edge]
"""
import json, os, sys, itertools
import numpy as np
import fp as P, fp_pred as FP, ifp_mode as Mo, ifp_mode2 as M2

HERE = os.path.dirname(os.path.abspath(__file__))
MODES = {v.split(' (')[0]: k for k, v in json.load(open(os.path.join(HERE, 'data', 'fmbmode_codes.json')))['mixed0'].items()}
BP4 = {v: k for k, v in M2.BPT['4mv0'].items()}
N = P.MBW * P.MBH

def med(a, b, c):
    return max(min(a, b), min(max(a, b), c))

def block_mv(pf, xy, n):
    hits = P.find_at(pf, *xy, block=n)
    hits = [(x, y - 2) for x, y in hits]
    return hits[0] if len(hits) == 1 else None

def trial(rng, tx, ty):
    around = [(tx - 1, ty - 1), (tx, ty - 1), (tx + 1, ty - 1), (tx - 1, ty)]
    lay = {xy: '4' if rng.integers(3) else '1' for xy in around if 0 <= xy[0] < P.MBW}
    s = P.p_head(mvmode='mixed', mbmodetab=0, bp4tab=0)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        kd = lay.get(xy)
        if kd == '4':
            s += MODES['4mv'] + BP4[15] + ''.join(Mo.mv_bits(*FP.mv(rng, 6)) for _ in range(4))
        elif kd == '1':
            s += MODES['1mv'] + Mo.mv_bits(*FP.mv(rng, 6))
        else:
            s += MODES['1mv0']
    f = P.decode(s)
    if P.broken(f):
        return None
    pf = P.field_of(f, 1)
    blocks = {xy: [block_mv(pf, xy, n) for n in range(4)] for xy in lay}
    test = block_mv(pf, (tx, ty), 0)
    return lay, blocks, test

if __name__ == '__main__':
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    n = int(a[0]) if a else 30
    edge = '--edge' in sys.argv
    tx, ty = (5, 2) if edge else (2, 2)
    rng = np.random.default_rng(41 + edge)
    pos = {'A': (tx, ty - 1), 'B': (tx - 1, ty - 1) if edge else (tx + 1, ty - 1), 'C': (tx - 1, ty)}
    fits = {}
    for k in range(n):
        r = trial(rng, tx, ty)
        if r is None:
            print('broken')
            continue
        lay, blocks, test = r
        if test is None or any(v is None for bl in blocks.values() for v in bl):
            print('unread')
            continue
        # every choice of a block for each of A, B, C: does the median give the test's vector?
        good = []
        for ba, bb, bc in itertools.product(range(4), repeat=3):
            va, vb, vc = blocks[pos['A']][ba], blocks[pos['B']][bb], blocks[pos['C']][bc]
            if tuple(med(va[j], vb[j], vc[j]) for j in range(2)) == test:
                good.append((ba, bb, bc))
        key = ''.join(lay[pos[c]] for c in 'ABC')
        fits.setdefault(key, []).append(set(good))
        print(key, 'fits', sorted(good)[:12], flush=True)
    for key, sets in fits.items():
        common = set.intersection(*sets)
        print('kinds A,B,C %s: %d cases, blocks (A, B, C) that fit all: %s' % (key, len(sets), sorted(common)))
