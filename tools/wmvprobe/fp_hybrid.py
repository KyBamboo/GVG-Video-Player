# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Whether a field P macroblock's prediction reads a bit naming its above or left neighbour's vector (as progressive
P pictures' "hybrid" prediction does), and when: the macroblock under test is the field's last (5, 5), none coded, its
above (5, 4) and left (4, 5) neighbours one vector each (a, c: random, large) or intra, its above left (4, 4) none
coded (0); the rest none coded. Decoded with a 0 and with a 1 after the last macroblock's mode: if the two differ, the
bit is read (1 the above one's, 0 the left one's).

  python fp_hybrid.py [N]          saves data/fp_hybrid.json
"""
import json, os, sys
import numpy as np
import fp as P, fp_pred as FP, fp_mode as FM, ifp_mode as Mo

HERE = os.path.dirname(os.path.abspath(__file__))
CODES = FP.CODES
N = P.MBW * P.MBH

def trial(rng, ka, kc, a, c):
    out = {}
    for bit in '01':
        s = P.p_head(mvmode='1mv', mbmodetab=0)
        for k in range(N):
            xy = (k % P.MBW, k // P.MBW)
            if xy == (5, 5):
                s += CODES['1mv0'] + bit
            elif xy in ((5, 4), (4, 5)):
                kd, v = (ka, a) if xy == (5, 4) else (kc, c)
                s += CODES['intra'] + '0' + FM.I.ZL * 4 + FM.I.ZC * 2 if kd == 'x' else CODES['1mv'] + Mo.mv_bits(*v)
            else:
                s += CODES['1mv0']
        f = P.decode(s)
        if P.broken(f):
            return None
        pf = P.field_of(f, 1)
        out[bit] = FP.seen(pf, (5, 5))
        out['a'] = FP.seen(pf, (5, 4)) if ka == 'm' else None
        out['c'] = FP.seen(pf, (4, 5)) if kc == 'm' else None
    return out

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    rng = np.random.default_rng(31)
    recs = []
    for k in range(n):
        ka, kc = [('m', 'm'), ('m', 'x'), ('x', 'm')][k % 3]
        big = int(rng.choice([12, 24, 40, 64]))
        a, c = FP.mv(rng, big), FP.mv(rng, big)
        r = trial(rng, ka, kc, a, c)
        if r is None:
            print('broken', ka, kc, a, c)
            continue
        r.update(kinds=ka + kc)
        recs.append(r)
        print(ka + kc, 'a', r['a'], 'c', r['c'], '-> bit 0', r['0'], 'bit 1', r['1'], 'read' if r['0'] != r['1'] else '')
    json.dump(recs, open(os.path.join(HERE, 'data', 'fp_hybrid.json'), 'w'), indent=0)
