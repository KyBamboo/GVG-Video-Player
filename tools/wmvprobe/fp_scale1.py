# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""fp_scale.py for a first field: an I/I pair, then a P/P pair whose first (top) field has two references, the I/I
pair's bottom field (the other parity) and top field (the same); its second field none coded (NUMREF 0). Saves
data/fp_scale1.json.

  python fp_scale1.py [N] [--refdist R ...]
"""
import functools, json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import fp as P, fp_pred as FP, fp_pred2 as F2, fp_scale as S, flab as FL, ilab as I

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH

@functools.lru_cache(maxsize=None)
def ref(which):
    u0 = FL.unit(FL.pair_head('I/I') + P.ref_bits(2), P.ref_bits(3))
    fr, fails = I.decode(P.priv(), [u0], P.W_, P.H_)
    return P.field_of(fr[0], 1 if which == 'opp' else 0)

@functools.lru_cache(maxsize=None)
def phase(which, fx, fy):
    return P._phase_of(np.pad(ref(which).astype(np.int64), 320, mode='edge'), fx, fy, 0)

def find(mb, mx, my, which, xr=300, yr=100):
    out = []
    off = -2 if which == 'opp' else 0  # (the top field reading the bottom one: half a line up)
    for fy in range(4):
        for fx in range(4):
            ph = phase(which, fx, fy)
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
        if xy == S.S_:
            s += FP.CODES['1mv'] + F2.mv2_bits(v, flag)
        elif xy == S.T_:
            s += FP.CODES['1mv'] + F2.mv2_bits((0, 0), 1)
        else:
            s += S.INTRA
    second = P.p_head(numref=0, reffield=0, mvmode='1mv', mbmodetab=0) + FP.CODES['1mv0'] * N
    u0 = FL.unit(FL.pair_head('I/I') + P.ref_bits(2), P.ref_bits(3))
    u1 = FL.unit(FL.pair_head('P/P', refdist=refdist) + s + '0' * 16, second + '0' * 16)
    fr, fails = I.decode(P.priv(), [u0, u1], P.W_, P.H_)
    if len(fr) != 2 or P.broken(fr[1]):
        return None
    pf = P.field_of(fr[1], 0)
    src, other = ('same', 'opp') if flag else ('opp', 'same')
    got_s = find(pf[S.S_[1] * 16:S.S_[1] * 16 + 16, S.S_[0] * 16:S.S_[0] * 16 + 16], *S.S_, src)
    got_t = find(pf[S.T_[1] * 16:S.T_[1] * 16 + 16, S.T_[0] * 16:S.T_[0] * 16 + 16], *S.T_, other)
    return {'v': v, 'flag': flag, 'refdist': refdist, 'source_seen': got_s[:3], 'scaled': got_t[:3]}

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[0]) if a and not a[0].startswith('--') else 44
    rds = [int(x) for x in a[a.index('--refdist') + 1:]] if '--refdist' in a else [0, 1, 2, 3, 4]
    rng = np.random.default_rng(61)
    path = os.path.join(HERE, 'data', 'fp_scale1.json')
    data = json.load(open(path)) if os.path.exists(path) else []
    for rd in rds:
        for v in S.values(rng, n):
            for flag in (0, 1):
                r = trial(v, flag, rd)
                print(r, flush=True)
                if r:
                    data.append(r)
        json.dump(data, open(path, 'w'), indent=0)
