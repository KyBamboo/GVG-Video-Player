# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What a macroblock of a B field that goes one way offers its neighbours the other way (fb.py's anchors, the first
field): M at (2, 2) goes backward (a random vector, either reference); T below it at (2, 3) goes forward with only a
prediction, its other candidates intra ((3, 2), (1, 3)), so T's reference and vector are what M offers forward. M's
candidates (above (2, 1), above right (3, 1), left (1, 2)) are random kinds: forward (a random vector, either reference;
seen), intra, or backward (what it offers forward hidden, '?'). The rest intra. And the same the other way round (M
forward, T backward). Saves data/fb_keep.json.

  python fb_keep.py [N] [--hidden]
"""
import json, os, sys
import numpy as np
import fb as FB, fp as P, fp_pred as FP, fp_pred2 as F2

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
RAW = '00000'
M_, T_ = (2, 2), (2, 3)
NB = {'A': (2, 1), 'B': (3, 1), 'C': (1, 2)}
GO = {'F': '1', 'B': '00'}

def seen(pf, xy, way):
    names = ('F0', 'F1') if way == 'F' else ('B0', 'B1')
    hits = FB.find(pf, *xy, 0, names=names)
    return [hits[0][0], list(hits[0][1])] if len(hits) == 1 else ('many' if hits else None)

def trial(rng, keep, hidden):
    take = 'B' if keep == 'F' else 'F'
    kinds = [keep, 'x'] + ([take] if hidden else [])
    lay = {xy: kinds[int(rng.integers(len(kinds)))] for xy in NB.values()}
    lay[M_] = take
    vec = {xy: FP.mv(rng, 8) for xy in lay}
    flag = {xy: int(rng.integers(2)) for xy in lay}
    s = FB.b_head(fwd=RAW)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        if xy == T_:
            s += FP.CODES['1mv0'] + GO[keep]
        elif xy in lay and lay[xy] != 'x':
            s += FP.CODES['1mv'] + GO[lay[xy]] + F2.mv2_bits(vec[xy], flag[xy])
        else:
            s += INTRA
    f = FB.decode(s, FB.b_head(fwd=RAW) + INTRA * N)
    if f is None or P.broken(f):
        return None
    pf = P.field_of(f, 0)
    rec = {'keep': keep, 'M': seen(pf, M_, take), 'T': seen(pf, T_, keep)}
    for name, xy in NB.items():
        kd = lay[xy]
        rec[name] = [kd, seen(pf, xy, kd) if kd != 'x' else None]
    return rec

if __name__ == '__main__':
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    n = int(a[0]) if a else 40
    hidden = '--hidden' in sys.argv
    rng = np.random.default_rng(90 + hidden)
    out = []
    for k in range(n):
        r = trial(rng, 'FB'[k % 2], hidden)
        print(r, flush=True)
        if r:
            out.append(r)
    json.dump(out, open(os.path.join(HERE, 'data', 'fb_keep%s.json' % ('_hidden' if hidden else '')), 'w'), indent=0)
