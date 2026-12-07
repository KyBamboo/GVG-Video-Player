# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What intensity compensation in a P field leaves for the pictures after it: an I/I pair, a P/P pair whose fields copy
a reference (fp_ic.py's whole-line vectors), then a B/B pair whose first field (top) copies a forward reference (the
I/I pair's fields: 'opp' its bottom, 'same' its top). Each copy compared with the reference as it was and through
every table given.

  python fp_ic2.py
"""
import json, os
import numpy as np
import fp as P, fp_pred as FP, fp_pred2 as F2, fb as FB, flab as FL, ilab as I, ifb as B, ifp_mode as Mo
from fp_ic import table, observed

N = P.MBW * P.MBH
SEEDS = (100, 101, 102)
B_INTRA = FP.CODES['intra'] + '0' + FP.FM.I.ZL * 4 + FP.FM.I.ZC * 2
T = {'T1': (20, 10), 'T2': (40, 60), 'T3': (50, 5), 'T4': (12, 40)}

def copy_p(parity, rf, ic=None):
    if ic:
        s = P.p_head(numref=0, reffield=rf, mvmode='ic', ic=('1mv', ic[0], sum((T[t] for t in ic[1]), ())))
    else:
        s = P.p_head(numref=0, reffield=rf, mvmode='1mv')
    v = (0, 0) if rf else (0, -2 if parity else 2)
    return s + (FP.CODES['1mv'] + Mo.mv_bits(*v) if v != (0, 0) else FP.CODES['1mv0']) + FP.CODES['1mv0'] * (N - 1)

def copy_b(parity, which):
    """A B field all forward copying its forward reference 'opp' or 'same' (no candidates: the other parity's
    predicted; the code's flag names the same)."""
    s = FB.b_head(mvmode='1mv', fwd='1' + '010' + '0' * P.MBH)
    if which == 'opp':
        s += FP.CODES['1mv'] + F2.mv2_bits((0, -2 if parity else 2), 0)
    else:
        s += FP.CODES['1mv'] + F2.mv2_bits((0, 0), 1)
    return s + FP.CODES['1mv0'] * (N - 1)

def names(ref, out, used):
    t = observed(ref, out)
    if t is None:
        return 'not a table'
    found = []
    cands = {'as it was': lambda v: v}
    for a in used:
        cands[a] = lambda v, a=a: table(*T[a])[0][v]
        for b in used:
            if b != a:
                cands[b + '(' + a + ')'] = lambda v, a=a, b=b: table(*T[b])[0][table(*T[a])[0][v]]
    for k, f in cands.items():
        if all(f(v) == o for v, o in t.items()):
            found.append(k)
    return ' or '.join(found) or 'other'

def run(p1, p2, bwhich=None):
    """p1, p2: (reffield, ic) of the P/P pair's fields (top, bottom)."""
    u0 = FL.unit(FL.pair_head('I/I') + P.ref_bits(SEEDS[0]), P.ref_bits(SEEDS[1]))
    u1 = FL.unit(FL.pair_head('P/P') + copy_p(0, *p1) + '0' * 16, copy_p(1, *p2) + '0' * 16)
    units = [u0, u1]
    if bwhich:
        b1 = copy_b(0, bwhich)
        b2 = FB.b_head(fwd='00000') + B_INTRA * N
        units.append(FL.unit(FL.pair_head('B/B', bfrac=B.BFRAC['1/2']) + b1 + '0' * 16, b2 + '0' * 16))
    fr, _ = I.decode(P.priv(), units, P.W_, P.H_)
    if len(fr) != len(units):
        return 'broken'
    a0 = fr[0]
    a1 = fr[2] if bwhich else fr[1]
    used = sorted({t for p in (p1, p2) if p[1] for t in p[1][1]})
    top_ref = P.field_of(a0, 1) if p1[0] == 0 else P.field_of(a0, 0)
    bot_ref = P.field_of(a1, 0) if p2[0] == 0 else P.field_of(a0, 1)
    out = 'P top: %s; P bottom: %s' % (names(top_ref, P.field_of(a1, 0), used), names(bot_ref, P.field_of(a1, 1), used))
    if bwhich:
        ref = P.field_of(a0, 1 if bwhich == 'opp' else 0)
        out += '; B top from the I/I %s field: %s' % ('bottom' if bwhich == 'opp' else 'top', names(ref, P.field_of(fr[1], 0), used))
    return out

if __name__ == '__main__':
    cases = [
        ((1, ('1', ('T1', 'T2'))), (1, None)),          # first field both, second none reading the I/I bottom
        ((1, ('1', ('T1', 'T2'))), (1, ('01', ('T3',)))),  # second field compensating the I/I bottom again
        ((1, None), (1, ('01', ('T3',)))),               # only the second field
        ((1, ('00', ('T1',))), (1, None)),
    ]
    for p1, p2 in cases:
        for bw in (None, 'opp', 'same'):
            print('P/P', p1, p2, 'B', bw, '->', run(p1, p2, bw), flush=True)
