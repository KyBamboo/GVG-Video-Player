# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the motion vector codes of interlaced frame P pictures (IMVTAB 0-3) through Windows' decoder, the macroblock
under test one vector with no coefficients (mode code 00 with MBMODETAB 0, 4MVSWITCH 0: ifp_survey.py) over ifp.py's
reference. Its neighbours are all skipped, so the vector is the difference itself.

Hypothesis (general knowledge of the format), checked on every code by the output: a code is a pair of classes, x 0-8
and y 0-7; class c takes c extra bits, the magnitude's c - 1 then the sign, for offset[c] + magnitude; one code is an
escape with the two differences in fixed lengths.

  python ifp_mv.py [TABLE ...]     writes data/imv_codes.json
"""
import json, os, sys, time
import numpy as np
import ifp as F

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'imv_codes.json')
OFFSET = [0, 1, 2, 4, 8, 16, 32, 64, 128]
MODE_1MV = '00'

def extras(c, ones):
    if c == 0:
        return '', 0
    mag = (1 << (c - 1)) - 1 if ones else 0
    v = OFFSET[c] + mag
    return F.ub(mag, c - 1) + ('1' if ones else '0'), (-v if ones else v)

def mv_of(bits, tab):
    """The vector the macroblock shows for these bits after the mode code, or None."""
    f = F.p_frame(MODE_1MV + bits, mvtab=tab)
    if F.broken(f):
        return None
    mb = F.mb_of(f)
    return mb

def shows(mb, mv):
    return mb is not None and np.array_equal(mb, F.predict(mv, F.MX * 16, F.MY * 16))

def classify(S, tab):
    """(cx, cy) if the string S is a code of that class pair, else None."""
    mb0 = None
    for cy in range(8):
        for cx in range(9):
            ex0, vx0 = extras(cx, False)
            ey0, vy0 = extras(cy, False)
            mb = mv_of(S + ex0 + ey0, tab)
            if not shows(mb, (vx0, vy0)):
                continue
            ex1, vx1 = extras(cx, True)
            ey1, vy1 = extras(cy, True)
            if shows(mv_of(S + ex1 + ey1, tab), (vx1, vy1)):
                return (cx, cy)
    return None

def escape_form(S, tab):
    """The escape's lengths (nx, ny) if S is the escape: the differences as nx and ny bits, two's complement."""
    for nx, ny in ((9, 8), (8, 7), (10, 9), (9, 9), (8, 8), (10, 8)):
        good = True
        for vx, vy in ((5, -3), (-17, 9), (30, 2)):
            b = format(vx & ((1 << nx) - 1), '0%db' % nx) + format(vy & ((1 << ny) - 1), '0%db' % ny)
            if not shows(mv_of(S + b, tab), (vx, vy)):
                good = False
                break
        if good:
            return (nx, ny)
    return None

def walk(tab, maxlen=20):
    codes, t0 = {}, time.time()
    frontier = ['0', '1']
    esc = None
    while frontier:
        S = frontier.pop(0)
        c = classify(S, tab)
        if c is not None:
            codes[S] = list(c)
            continue
        if esc is None:
            e = escape_form(S, tab)
            if e:
                esc = S
                codes[S] = ['esc', e[0], e[1]]
                print('  table %d: escape %s, lengths %s' % (tab, S, e), flush=True)
                continue
        if len(S) < maxlen:
            frontier += [S + '0', S + '1']
        else:
            print('  table %d: %s no code' % (tab, S), flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes)
    print('table %d: %d codes, kraft %.6f, longest %d, %.0f s' % (tab, len(codes), kraft, max(map(len, codes)), time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    tabs = [int(a) for a in sys.argv[1:]] or [0, 1, 2, 3]
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for t in tabs:
        data[str(t)] = walk(t)
        json.dump(data, open(OUT, 'w'), indent=0)
