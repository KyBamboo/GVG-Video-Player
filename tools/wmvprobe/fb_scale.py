# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How a B field scales a candidate's vector to the other reference of the same direction (fb.py's anchors): the source
macroblock (2, 2) goes one way (forward or backward) with a vector v naming either reference, no candidates (intra all
round); the one after it (3, 2), its only candidate the source, goes the same way naming the other reference with a
(0, 0) difference, so its vector is v scaled. In the first field (top), or in the second (bottom) after a first all
intra. BFRACTION 1/2, 1/4, 3/4. Saves data/fb_scale.json.

  python fb_scale.py [N]
"""
import functools, json, os, sys
import numpy as np
from numpy.lib.stride_tricks import sliding_window_view as win
import fb as FB, fp as P, fp_pred as FP, fp_pred2 as F2, fp_scale as S

HERE = os.path.dirname(os.path.abspath(__file__))
N = P.MBW * P.MBH
INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
RAW = '00000'
S_, T_ = (1, 2), (2, 2)

@functools.lru_cache(maxsize=None)
def phase(name, fx, fy):
    return P._phase_of(np.pad(FB.refs()[name].astype(np.int64), 320, mode='edge'), fx, fy, 0)

def find(mb, mx, my, name, parity, xr=300, yr=100):
    off = 0 if int(name[1]) == parity else (2 if parity else -2)
    out = []
    for fy in range(4):
        for fx in range(4):
            ph = phase(name, fx, fy)
            y0, x0 = my * 16 + 320, mx * 16 + 320
            a = ph[y0 - yr // 4 - 1:y0 + yr // 4 + 17, x0 - xr // 4 - 1:x0 + xr // 4 + 17]
            hit = (win(a, (16, 16)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                iy, ix = int(j) - yr // 4 - 1, int(i) - xr // 4 - 1
                out.append((ix * 4 + fx, iy * 4 + fy - off))
    return out

def find_in(ref, mb, mx, my, off, xr=300, yr=100):
    """find() against a given field (padded and interpolated here), its other-parity offset off."""
    out = []
    for fy in range(4):
        for fx in range(4):
            ph = P._phase_of(np.pad(ref.astype(np.int64), 320, mode='edge'), fx, fy, 0)
            y0, x0 = my * 16 + 320, mx * 16 + 320
            a = ph[y0 - yr // 4 - 1:y0 + yr // 4 + 17, x0 - xr // 4 - 1:x0 + xr // 4 + 17]
            hit = (win(a, (16, 16)) == mb).all(axis=(2, 3))
            for j, i in zip(*np.nonzero(hit)):
                iy, ix = int(j) - yr // 4 - 1, int(i) - xr // 4 - 1
                out.append((ix * 4 + fx, iy * 4 + fy - off))
    return out

def trial_f2(v, flag, bfrac):
    """Forward in the second field: its other parity's reference is the first field, here every macroblock backward
    with no difference (a copy of the later anchor's bottom field, moved half a line)."""
    s = FB.b_head(fwd=RAW)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        if xy == S_:
            s += FP.CODES['1mv'] + '1' + F2.mv2_bits(v, flag)
        elif xy == T_:
            s += FP.CODES['1mv'] + '1' + F2.mv2_bits((0, 0), 1)
        else:
            s += INTRA
    first = FB.b_head(fwd=RAW) + (FP.CODES['1mv0'] + '00') * N
    f = FB.decode(first, s, bfrac=bfrac)
    if f is None or P.broken(f):
        return None
    pf = P.field_of(f, 1)
    refs = {'opp': P.field_of(f, 0), 'same': FB.refs()['F1']}
    src, other = ('same', 'opp') if flag else ('opp', 'same')
    mb = lambda xy: pf[xy[1] * 16:xy[1] * 16 + 16, xy[0] * 16:xy[0] * 16 + 16]
    off = lambda w: 2 if w == 'opp' else 0
    return {'v': v, 'flag': flag, 'way': 'F', 'field': 1, 'bfrac': bfrac,
            'source_seen': find_in(refs[src], mb(S_), *S_, off(src))[:3], 'scaled': find_in(refs[other], mb(T_), *T_, off(other))[:3]}

def trial(v, flag, way, field, bfrac):
    if way == 'F' and field == 1:
        return trial_f2(v, flag, bfrac)
    go = '1' if way == 'F' else '00'  # (the raw forward bit; backward BMVTYPE 0)
    s = FB.b_head(fwd=RAW)
    for k in range(N):
        xy = (k % P.MBW, k // P.MBW)
        if xy == S_:
            s += FP.CODES['1mv'] + go + F2.mv2_bits(v, flag)
        elif xy == T_:
            s += FP.CODES['1mv'] + go + F2.mv2_bits((0, 0), 1)
        else:
            s += INTRA
    intra_field = FB.b_head(fwd=RAW) + INTRA * N
    f1, f2 = (s, intra_field) if field == 0 else (intra_field, s)
    f = FB.decode(f1, f2, bfrac=bfrac)
    if f is None or P.broken(f):
        return None
    parity = field  # (TFF: the first field top)
    pf = P.field_of(f, parity)
    anchor = 'F' if way == 'F' else 'B'
    opp, same = anchor + str(1 - parity), anchor + str(parity)
    if way == 'F' and field == 1:
        return None  # (the second field's forward other parity is the first field: not read here)
    src, other = (same, opp) if flag else (opp, same)
    mb = lambda xy: pf[xy[1] * 16:xy[1] * 16 + 16, xy[0] * 16:xy[0] * 16 + 16]
    return {'v': v, 'flag': flag, 'way': way, 'field': field, 'bfrac': bfrac,
            'source_seen': find(mb(S_), *S_, src, parity)[:3], 'scaled': find(mb(T_), *T_, other, parity)[:3]}

if __name__ == '__main__':
    a = sys.argv[1:]
    n = int(a[0]) if a and not a[0].startswith('--') else 24
    rds = [int(x) for x in a[a.index('--refdist') + 1].split(',')] if '--refdist' in a else [0]
    fracs = a[a.index('--bfrac') + 1].split(',') if '--bfrac' in a else ['1/2', '1/4', '3/4']
    rng = np.random.default_rng(80)
    path = os.path.join(HERE, 'data', 'fb_scale.json')
    data = json.load(open(path)) if os.path.exists(path) else []
    for rd in rds:
        FB.REFDIST = rd
        for bfrac in fracs:
            for way, field in (('F', 0), ('B', 0), ('B', 1)):
                for v in S.values(rng, n):
                    for flag in (0, 1):
                        r = trial(v, flag, way, field, bfrac)
                        if r:
                            r['refdist'] = rd
                            data.append(r)
                        print(r, flush=True)
                json.dump(data, open(path, 'w'), indent=0)
