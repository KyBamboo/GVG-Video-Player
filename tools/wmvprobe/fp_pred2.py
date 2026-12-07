# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Vector prediction in interlaced field P pictures with two references (NUMREF 1; fp.py's two frames, the P field
the second frame's bottom): the macroblocks above left, above, above right and left of the one under test (2, 2) are
random kinds (one vector: a random difference, either reference; none coded; intra), the rest none coded. Each
neighbour's reference and vector are read from the output; the one under test is read twice, none coded (the
predicted reference) and coded (0, 0) naming the other reference. Saved for fitting: data/fp_pred2[_rN].json.

  python fp_pred2.py [N] [--refdist R] [--edge]
"""
import json, os, sys
import numpy as np
import fp as P, fp_pred as FP

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
MV2 = {tuple(v): c for c, v in json.load(open(os.path.join(HERE, 'data', 'fmv2_codes.json')))['0'].items() if v[0] != 'esc'}
CODES = FP.CODES

def mv2_bits(v, flag):
    """The difference v naming the predicted reference (flag 0) or the other (1)."""
    cls = [abs(x).bit_length() for x in v]
    s = MV2[(cls[0], cls[1] * 2 + flag)]
    for x, c in zip(v, cls):
        if c:
            s += P.ub(abs(x) - (1 << (c - 1)), c - 1) + ('1' if x < 0 else '0')
    return s

def seen(pf, xy):
    hits = P.find2(pf, *xy)
    return list(hits[0]) if len(hits) == 1 else ('many' if hits else None)

def config(rng, tx, ty, refdist, big=10):
    around = [(tx - 1, ty - 1), (tx, ty - 1), (tx + 1, ty - 1), (tx - 1, ty)]
    lay = {xy: 'msx'[int(rng.integers(3))] if rng.integers(4) else 'm' for xy in around if 0 <= xy[0] < P.MBW}
    flags = {xy: int(rng.integers(2)) for xy in lay}
    vecs = {xy: FP.mv(rng, big) for xy in lay}
    out = {}
    for which, test in (('pred', CODES['1mv0']), ('other', CODES['1mv'] + mv2_bits((0, 0), 1))):
        s = P.p_head(numref=1, mvmode='1mv', mbmodetab=0, imvtab=0)
        for k in range(N):
            xy = (k % P.MBW, k // P.MBW)
            kd = lay.get(xy, 's')
            if xy == (tx, ty):
                s += test
            elif kd == 's':
                s += CODES['1mv0']
            elif kd == 'x':
                s += CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
            else:
                s += CODES['1mv'] + mv2_bits(vecs[xy], flags[xy])
        r = P.decode2(s, refdist=refdist)
        if r is None:
            return None
        pf = P.field_of(r[1], 1)
        if which == 'pred':
            out = {'%d,%d' % xy: [kd, seen(pf, xy) if kd != 'x' else None] for xy, kd in lay.items()}
        out[which] = seen(pf, (tx, ty))
    return out

if __name__ == '__main__':
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    n = int(a[0]) if a else 60
    refdist = int(sys.argv[sys.argv.index('--refdist') + 1]) if '--refdist' in sys.argv else 0
    edge = '--edge' in sys.argv
    tx, ty = (5, 2) if edge else (2, 2)
    rng = np.random.default_rng(50 + refdist + 10 * edge)
    recs = []
    for k in range(n):
        r = config(rng, tx, ty, refdist)
        if r is None:
            print('broken')
            continue
        recs.append(r)
        print(r, flush=True)
    name = 'fp_pred2%s%s.json' % ('_r%d' % refdist if refdist else '', '_edge' if edge else '')
    json.dump(recs, open(os.path.join(HERE, 'data', name), 'w'), indent=0)
