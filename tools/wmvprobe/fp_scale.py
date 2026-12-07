# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How a P field with two references scales a candidate's vector to the other reference (fp.py's two frames, NUMREF 1):
the source macroblock (2, 2) has no candidates (intra all round, so the prediction is (0, 0) from the field of the
other parity) and a vector v naming either reference; the one after it (3, 2), its only candidate the source, names the
other reference with a (0, 0) difference, so its vector is v scaled. Every other macroblock intra. REFDIST in the
pair's header 0 to 4.

  python fp_scale.py [N] [--refdist R ...]        saves data/fp_scale.json
"""
import json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import fp as P, fp_pred as FP, fp_pred2 as F2

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
S_, T_ = (2, 2), (3, 2)

def find_wide(mb, mx, my, which, xr=300, yr=100):
    """Every vector within the ranges whose prediction from the reference (wide padded) is the macroblock."""
    out = []
    for fy in range(4):
        for fx in range(4):
            ph = P.wide_phase(which, fx, fy)
            off = 2 if which == 'opp' else 0
            # vy + off = 4 * iy + fy: search whole steps
            y0, x0 = my * 16 + 320, mx * 16 + 320
            a = ph[y0 - yr // 4 - 1:y0 + yr // 4 + 17, x0 - xr // 4 - 1:x0 + xr // 4 + 17]
            hit = (win(a, (16, 16)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                iy, ix = int(j) - yr // 4 - 1, int(i) - xr // 4 - 1
                out.append((ix * 4 + fx, iy * 4 + fy - off))
    return out

def trial(v, flag, refdist):
    s = P.p_head(numref=1, mvmode='1mv', mbmodetab=0, imvtab=0)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        if xy == S_:
            s += FP.CODES['1mv'] + F2.mv2_bits(v, flag)
        elif xy == T_:
            s += FP.CODES['1mv'] + F2.mv2_bits((0, 0), 1)
        else:
            s += INTRA
    r = P.decode2(s, refdist=refdist)
    if r is None or P.broken(r[1]):
        return None
    pf = P.field_of(r[1], 1)
    src = 'same' if flag else 'opp'
    other = 'opp' if flag else 'same'
    got_s = find_wide(pf[S_[1] * 16:S_[1] * 16 + 16, S_[0] * 16:S_[0] * 16 + 16], *S_, src)
    got_t = find_wide(pf[T_[1] * 16:T_[1] * 16 + 16, T_[0] * 16:T_[0] * 16 + 16], *T_, other)
    return {'v': v, 'flag': flag, 'refdist': refdist, 'source_seen': got_s[:3], 'scaled': got_t[:3]}

def values(rng, n):
    xs = [1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33, 34, 40, 63, 64, 65, 100, 127, 128, 200, 255]
    ys = [1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 14, 15, 16, 17, 20, 31, 32, 33, 40, 50, 63]
    out = []
    for k in range(n):
        x = xs[k % len(xs)] * (-1 if rng.integers(2) else 1)
        y = ys[(k * 7) % len(ys)] * (-1 if rng.integers(2) else 1)
        out.append((x, y))
    return out

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[0]) if a and not a[0].startswith('--') else 44
    rds = [int(x) for x in a[a.index('--refdist') + 1:]] if '--refdist' in a else [0, 1, 2, 3, 4]
    rng = np.random.default_rng(60)
    path = os.path.join(HERE, 'data', 'fp_scale.json')
    data = json.load(open(path)) if os.path.exists(path) else []
    for rd in rds:
        for v in values(rng, n):
            for flag in (0, 1):
                r = trial(v, flag, rd)
                print(r, flush=True)
                if r:
                    data.append(r)
        json.dump(data, open(path, 'w'), indent=0)
