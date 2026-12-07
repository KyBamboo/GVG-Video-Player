# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: fit the AC terms a DC level adds (x8_accomp2.py's setting) as t = (c D + 2^15) >> 16 per place, D the DC
coefficient (q L), subtracted (added where the sign says +): for each D the term values near the least-squares
estimate that reproduce the block exactly are collected, then constants c consistent with every D are searched.

  python x8_accomp_fit.py TYPE      row (code 0, prediction 1) | col (code 101, prediction 2) | both (code 100, 0)
"""
import sys, os, itertools
import numpy as np
import x8w as W
import idct_fit as F

W.setsize(32, 16)
E6 = '111101111'
B0 = '0' + '010' + '001' + '0' + '110' + E6 + '0010' + W.ub(0, 6) + '0' + '0' + E6 + '0001' + W.ub(2, 6) + '1' + '1'
CL = [(2, '1110', 0), (3, '11110', 0), (4, '111110', 0), (5, '111111', 1), (7, '1010111', 1), (9, '10101101', 2),
      (13, '101011000101', 2), (17, '10101100011', 4), (33, '10101100100', 5), (65, '10101100101', 6)]
TYPES = {
    'row': ('0', [((0, 1),), ((0, 3),), ((0, 5),), ((0, 7),)]),
    'col': ('101', [((1, 0),), ((3, 0),), ((5, 0),), ((7, 0),)]),
    'both': ('100', None),
}


def dc(L):
    a = abs(L)
    for base, c, n in CL:
        if base <= a < base + 2 ** n:
            return c + W.ub(a - base, n) + ('1' if L < 0 else '0')


LEVELS = list(range(2, 40, 3)) + list(range(40, 100, 7)) + [-3, -11, -27, -50, -80]


def residuals(code):
    out = []
    for q in range(6, 13):
        base = W.frame(B0 + '00' + code + '1011', q)[0][:8, 8:16].astype(int)
        for L in LEVELS:
            g = W.frame(B0 + '00' + code + dc(L), q)
            if g is None:
                continue
            blk = g[0][:8, 8:16].astype(int)
            if blk.min() == 0 or blk.max() == 255:
                continue
            out.append((q * L, blk - base))
    return out


def groups_from_ls(data, thresh=0.004):
    """Places whose least-squares value grows with D (ratio over the large-D samples)."""
    ratios = {}
    for D, r in data:
        if abs(D) < 300:
            continue
        est = np.linalg.solve(W._BASIS, r.reshape(64).astype(float)).reshape(8, 8)
        for v in range(8):
            for u in range(8):
                if (v, u) != (0, 0):
                    ratios.setdefault((v, u), []).append(est[v, u] / D)
    g = [(p, float(np.median(x))) for p, x in ratios.items() if abs(np.median(x)) > thresh]
    return sorted(g, key=lambda t: -abs(t[1]))


def feasible(D, r, places, est):
    """Term tuples (one value per place group) near est reproducing r exactly."""
    opts = [range(int(round(e)) - 2, int(round(e)) + 3) for e in est]
    out = []
    for vals in itertools.product(*opts):
        c = np.zeros((8, 8), int)
        c[0, 0] = D
        for grp, v in zip(places, vals):
            for p in grp:
                c[p] += v
        if np.array_equal(F.mpeg2_ref(c), r):
            out.append(vals)
    return out


if __name__ == '__main__':
    kind = sys.argv[1]
    if len(sys.argv) > 2 and sys.argv[2] == 'all':
        LEVELS = list(range(2, 111)) + [-l for l in range(2, 111, 3)]
    code, places = TYPES[kind]
    data = residuals(code)
    ls = groups_from_ls(data)
    print('%d blocks; places by slope: %s' % (len(data), [(p, round(s, 4)) for p, s in ls]))
    if places is None:
        # pair the transposed places (equal slopes) into groups
        seen, places = set(), []
        for p, s in ls:
            if p in seen:
                continue
            t = (p[1], p[0])
            grp = (p, t) if t != p and t in dict(ls) else (p,)
            seen.update(grp)
            places.append(grp)
    slopes = [dict(ls).get(g[0], 0.0) for g in places]
    print('groups', places)
    feas = []
    for D, r in data:
        est = [s * D for s in slopes]
        f = feasible(D, r, places, est)
        feas.append((D, f))
    print('blocks with no exact tuple: %d of %d' % (sum(1 for D, f in feas if not f), len(feas)))
    # constants per group: c with (c D + 2^15) >> 16 == the tuple's value for some tuple of every block
    consts = []
    for i, s in enumerate(slopes):
        c0 = int(round(s * 65536))
        ok = [c for c in range(c0 - 400, c0 + 401)
              if all(any(t[i] == ((c * D + 32768) >> 16) for t in f) for D, f in feas if f)]
        consts.append(ok)
        print('group %s: constants fitting every block: %s' % (places[i], (ok[0], ok[-1], len(ok)) if ok else 'none'))
    # jointly: every combination of the ranges
    if all(consts) and len(consts) <= 5:
        import json

        fits = [combo for combo in itertools.product(*consts) if all(any(all(t[i] == ((combo[i] * D + 32768) >> 16) for i in range(len(combo))) for t in f) for D, f in feas if f)]
        print('joint fits: %d, e.g. %s' % (len(fits), fits[:6]))
        json.dump(fits, open(os.path.join(W.L.DATA, 'x8_accomp_%s.json' % kind), 'w'))
    if all(consts):
        mids = [c[len(c) // 2] for c in consts]
        good = all(any(all(t[i] == ((mids[i] * D + 32768) >> 16) for i in range(len(mids))) for t in f) for D, f in feas if f)
        print('middle constants %s jointly exact on every block: %s' % (mids, good))
