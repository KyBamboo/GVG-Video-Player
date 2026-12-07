# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What a macroblock of an interlaced frame B picture that goes one way keeps as its vector the other way, made visible:
the macroblock M at (2, 2) goes one way (1MV, a random vector), and T below it at (2, 3) goes the other way with only a
prediction, its other candidates intra ((3, 2) and (1, 3)), so T's vector is what M offers that way. M's candidates
(above (2, 1), above right (3, 1), left (1, 2)) are random kinds: the other way with a random vector (visible), direct
and skipped (the anchors of ifb2.py's MOVING option: every vector (8, 0), so direct is (4, 0) forward, (-4, 0)
backward), intra, or M's own way (what it keeps hidden, '?'). The rest are direct and skipped.

  python ifb_keep.py [N] [--hidden]     (--hidden: M's candidates may be M's own way too)
"""
import json, os, sys
import numpy as np
import ifb as B, ifb2 as X, ifp as F, ilab as I
import ifb_pred as P

X.MOVING = True
HERE = os.path.dirname(os.path.abspath(__file__))
MODES = P.MODES
N = F.MBW * F.MBH
M_, T_ = (2, 2), (2, 3)
NB = {'A': (2, 1), 'B': (3, 1), 'C': (1, 2)}
DIRECT = {'F': (4, 0), 'B': (-4, 0)}
BT = {'F': '10', 'B': '0'}  # BMVTYPE at BFRACTION 1/2

def mb_bits(kind, v=None):
    if kind == 'd':
        return '11'
    if kind == 'x':
        return '0' + MODES['intra'] + '000' + I.ZL * 4 + I.ZC * 2
    if kind == 't':  # predicted only, Cr coded
        return None
    return '0' + MODES['1mv'] + '0' + BT[kind] + P.M.mvb(v)

def trial(rng, keep, hidden):
    take = 'F' if keep == 'B' else 'B'
    kinds = [keep, 'd', 'x'] + ([take] if hidden else [])
    lay = {xy: kinds[int(rng.integers(len(kinds)))] for xy in NB.values()}
    lay[M_] = take
    lay[(3, 2)] = lay[(1, 3)] = 'x'
    vecs = {xy: P.mv(rng) for xy in lay}
    s = B.b_header(direct='00000', skip='00000', intcomp='0', bp4tab=0)
    for k in range(N):
        xy = (k % F.MBW, k // F.MBW)
        if xy == T_:
            s += '0' + MODES['1mv0+cbp frame'] + '0' + BT[keep] + P.Q[1] + P.M.DC3
        else:
            s += mb_bits(lay.get(xy, 'd'), vecs.get(xy))
    p, ref_u, ref = F.setup(1)
    fr, _ = I.decode(p, [ref_u, I.unit(X.p_bits()), I.unit(s)], F.W_, F.H_)
    if len(fr) != 3:
        return None
    f = fr[1]
    def seen(xy, way):
        hits = [v for w, v in P.find_at(f, *xy) if w == way]
        return hits[0] if len(hits) == 1 else ('many' if hits else None)
    rec = {'keep': keep, 'M': seen(M_, take), 'T': seen(T_, keep)}
    for name, xy in NB.items():
        kd = lay[xy]
        rec[name] = [kd, seen(xy, keep) if kd == keep else seen(xy, take) if kd == take else DIRECT[keep] if kd == 'd' else None]
    return rec

def med(a, b, c):
    return max(min(a, b), min(max(a, b), c))

def rules(rec):
    """Each rule's value from the candidates that are known (None if one it needs isn't)."""
    keep = rec['keep']
    c = {}
    for n in 'ABC':
        kd, v = rec[n]
        if kd == 'x':
            c[n] = None
        elif kd in ('d', keep):
            c[n] = tuple(v) if isinstance(v, (list, tuple)) else '?'
        else:
            c[n] = '?'
    avail = [n for n in 'ABC' if c[n] is not None]
    known = all(c[n] != '?' for n in avail)
    out = {}
    if not known:
        return out, c
    vs = [c[n] for n in avail]
    if len(vs) == 3:
        m = tuple(med(*[v[j] for v in vs]) for j in range(2))
        out['p'] = out['p2'] = m
    elif len(vs) == 2:
        out['p'] = tuple(med(vs[0][j], vs[1][j], 0) for j in range(2))
        out['p2'] = c[[n for n in 'CAB' if n in avail][0]]
    elif len(vs) == 1:
        out['p'] = out['p2'] = vs[0]
    else:
        out['p'] = out['p2'] = (0, 0)
    for order in ('CAB', 'ACB', 'ABC'):
        first = [n for n in order if n in avail]
        out[order] = c[first[0]] if first else (0, 0)
    # a field vector's rule: the larger group of same ((y >> 2) even) and other, the same on a tie; median of three, of
    # two C before A before B, or the one
    same = [n for n in avail if not (c[n][1] >> 2) & 1]
    other = [n for n in avail if (c[n][1] >> 2) & 1]
    g = other if len(other) > len(same) else same
    if len(g) == 3:
        out['fld'] = tuple(med(*[c[n][j] for n in g]) for j in range(2))
    elif g:
        out['fld'] = c[[n for n in 'CAB' if n in g][0]]
    else:
        out['fld'] = (0, 0)
    return out, c

if __name__ == '__main__':
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    n = int(a[0]) if a else 40
    hidden = '--hidden' in sys.argv
    rng = np.random.default_rng(11 if not hidden else 12)
    out, score = [], {}
    for k in range(n):
        rec = trial(rng, 'BF'[k % 2], hidden)
        if rec is None:
            print('broken')
            continue
        out.append(rec)
        r, c = rules(rec)
        t = tuple(rec['T']) if isinstance(rec['T'], (list, tuple)) else rec['T']
        cnt = sum(v is not None for v in c.values())
        for name, v in r.items():
            score.setdefault((cnt, name), [0, 0])
            score[(cnt, name)][0] += v == t
            score[(cnt, name)][1] += 1
        print(rec['keep'], 'M', rec['M'], 'cands', c, '-> T', t, ' '.join('%s%s' % (nm, '=' if v == t else 'x') for nm, v in r.items()))
    json.dump(out, open(os.path.join(HERE, 'data', 'ifb_keep%s.json' % ('_hidden' if hidden else '')), 'w'), indent=0)
    for key in sorted(score):
        print('%d candidates, rule %s: %d of %d' % (key[0], key[1], *score[key]))
