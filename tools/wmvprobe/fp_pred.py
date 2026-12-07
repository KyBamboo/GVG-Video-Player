# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Vector prediction in interlaced field P pictures, NUMREF 0 (fp.py's pair: the bottom field from the top one): the
macroblocks above left, above, above right and left of the one under test are random kinds (one vector, a random
difference; one vector, none coded; intra), the rest none coded; the one under test none coded, so its vector is the
prediction. Every vector is read from the output (less the (0, 2) of the other field). At (2, 2), and at the right edge
(5, 2) (its above right is outside).

  python fp_pred.py [N] [--edge]        saves data/fp_pred.json (fp_pred_edge.json)
"""
import json, os, sys
import numpy as np
import fp as P, fp_mode as FM, ifp_mode as Mo

HERE = os.path.dirname(os.path.abspath(__file__))
CODES = {v.split(' ')[0]: k for k, v in json.load(open(os.path.join(HERE, 'data', 'fmbmode_codes.json')))['1mv0'].items()}
N = P.MBW * P.MBH
OPP = (0, 2)

def mv(rng, big=10):
    while True:
        v = (int(rng.integers(-big, big + 1)), int(rng.integers(-big, big + 1)))
        if v != (0, 0):
            return v

def seen(pf, xy):
    hits = P.find_at(pf, *xy)
    hits = [(x - OPP[0], y - OPP[1]) for x, y in hits]
    return hits[0] if len(hits) == 1 else ('many' if hits else None)

BIG = 10

def config(rng, tx, ty, test_bits=None):
    around = [(tx - 1, ty - 1), (tx, ty - 1), (tx + 1, ty - 1), (tx - 1, ty)]
    lay = {xy: 'msx'[int(rng.integers(3))] for xy in around if 0 <= xy[0] < P.MBW}
    s = P.p_head(mvmode='1mv', mbmodetab=0)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        kd = lay.get(xy, 's')
        if xy == (tx, ty) and test_bits is not None:
            s += test_bits
        elif kd == 's' or xy == (tx, ty):
            s += CODES['1mv0']
        elif kd == 'x':
            s += CODES['intra'] + '0' + FM.I.ZL * 4 + FM.I.ZC * 2
        else:
            s += CODES['1mv'] + Mo.mv_bits(*mv(rng, BIG))
    f = P.decode(s)
    if P.broken(f):
        return lay, None
    pf = P.field_of(f, 1)
    rec = {'%d,%d' % xy: [kd, seen(pf, xy) if kd != 'x' else None] for xy, kd in lay.items()}
    rec['test'] = seen(pf, (tx, ty))
    return lay, rec

if __name__ == '__main__':
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    n = int(a[0]) if a else 60
    edge = '--edge' in sys.argv
    tx, ty = (5, 2) if edge else (2, 2)
    rng = np.random.default_rng(5 + edge)
    out = []
    for k in range(n):
        lay, rec = config(rng, tx, ty)
        if rec is None:
            print('broken', lay)
            continue
        out.append(rec)
    json.dump(out, open(os.path.join(HERE, 'data', 'fp_pred%s.json' % ('_edge' if edge else '')), 'w'), indent=0)
    print(len(out), 'configurations; e.g.', out[:3])
