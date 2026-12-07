# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the vector codes of interlaced field P pictures with two references (NUMREF 1, IMVTAB 0-7) through Windows'
decoder: fp.py's two frames, the P field's first macroblock one vector (mode 1mv, MBMODETAB 0) and the string under
test, the others none coded after it (so they take its vector, and a string read wrongly breaks them). With no
neighbours the prediction is (0, 0) from the field of the other parity.

Hypothesis (from a first look at the short codes): a code is a pair of classes, x 0-8 and y 0-13, y's low bit naming
the reference (0 the predicted one, here the other parity; 1 the other), its class y >> 1; a class c takes c extra bits
(c - 1 of magnitude, then the sign) for 2^(c-1) + magnitude, as interlaced frames' codes; one code is an escape. A
string's classes are found by comparing the macroblock with every class pair's prediction (extra bits 0), then checked
with them all 1 and with magnitude 1, sign 1.

  python fp_mv2.py [TABLE ...]       writes data/fmv2_codes.json
"""
import json, os, sys, time
import numpy as np
import fp as P, fp_pred as FP

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'fmv2_codes.json')
N = P.MBW * P.MBH
TAB = 0
_cache = {}

def mb_of(bits):
    """The first macroblock of the P field for these bits after its mode, the rest none coded; None if broken."""
    key = (TAB, bits)
    if key not in _cache:
        s = P.p_head(numref=1, mvmode='1mv', mbmodetab=0, imvtab=TAB) + FP.CODES['1mv'] + bits + FP.CODES['1mv0'] * (N - 1)
        r = P.decode2(s)
        _cache[key] = None if r is None or P.broken(r[1]) else P.field_of(r[1], 1)[0:16, 0:16]
    return _cache[key]

def shows(mb, which, v):
    return mb is not None and np.array_equal(mb, P.predict2(which, v, 0, 0))

def extras(c, mag_ones, neg):
    if c == 0:
        return '', 0
    mag = (1 << (c - 1)) - 1 if mag_ones else 0
    v = (1 << (c - 1)) + mag
    return P.ub(mag, c - 1) + ('1' if neg else '0'), (-v if neg else v)

def classify(S):
    # (all-zero extra bits for classes cx, cy are cx + cy zeros: one decode for each sum)
    for k in range(15):
        mb = mb_of(S + '0' * k)
        if mb is None:
            continue
        for cx in range(max(0, k - 6), min(8, k) + 1):
            cy = k - cx
            for which in ('opp', 'same'):
                x0, y0 = extras(cx, False, False)[1], extras(cy, False, False)[1]
                if not shows(mb, which, (x0, y0)):
                    continue
                ok = True
                for mag_ones, neg in ((True, False), (True, True), (False, True)):
                    ex, x = extras(cx, mag_ones, neg)
                    ey, y = extras(cy, mag_ones, neg)
                    if not shows(mb_of(S + ex + ey), which, (x, y)):
                        ok = False
                        break
                if ok:
                    return (cx, cy * 2 + (which == 'same'))
    return None

def escape_form(S):
    """The escape's lengths (nx, ny) and how the reference goes in it, if S is the escape: x as nx bits and y as ny bits
    (raw, taken modulo the range), the reference y's low bit (then halved) or a bit of its own after or before."""
    for nx, ny in ((9, 8), (9, 9), (8, 8), (8, 7), (10, 9), (9, 7)):
        for form in ('low bit up', 'low bit', 'bit after', 'bit before'):
            good = True
            for vx, vy, flag in ((5, 3, 0), (17, 9, 1), (30, 2, 1), (2, 11, 0)):
                if form == 'low bit up':  # y's low bit the reference, the value (y + bit) >> 1 (fesc in the notes)
                    b = format(vx, '0%db' % nx) + format(vy * 2 - flag, '0%db' % ny)
                elif form == 'low bit':
                    b = format(vx, '0%db' % nx) + format(vy * 2 + flag, '0%db' % ny)
                elif form == 'bit after':
                    b = format(vx, '0%db' % nx) + format(vy, '0%db' % ny) + str(flag)
                else:
                    b = str(flag) + format(vx, '0%db' % nx) + format(vy, '0%db' % ny)
                if not shows(mb_of(S + b), 'same' if flag else 'opp', (vx, vy)):
                    good = False
                    break
            if good:
                return (nx, ny, form)
    return None

def walk(tab, maxlen=23):
    global TAB
    TAB = tab
    codes, t0 = {}, time.time()
    frontier = ['0', '1']
    esc = None
    while frontier:
        S = frontier.pop(0)
        c = classify(S)
        if c is not None:
            codes[S] = list(c)
            print('  table %d: %-18s %s' % (tab, S, c), flush=True)
            continue
        # (an escape followed by its zeros is (0, 0) from the predicted field: only strings showing that are tried as one)
        if esc is None and any(shows(mb_of(S + '0' * k), 'opp', (0, 0)) for k in range(14, 21)):
            e = escape_form(S)
            if e:
                esc = S
                codes[S] = ['esc'] + list(e)
                print('  table %d: escape %s, %s' % (tab, S, e), flush=True)
                continue
        if len(S) < maxlen:
            frontier += [S + '0', S + '1']
        else:
            print('  table %d: %s no code' % (tab, S), flush=True)
    kraft = sum(2.0 ** -len(c) for c in codes)
    print('table %d: %d codes, kraft %.6f, longest %d, %.0f s' % (tab, len(codes), kraft, max(map(len, codes)), time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    tabs = [int(a) for a in sys.argv[1:]] or list(range(8))
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for t in tabs:
        data[str(t)] = walk(t)
        json.dump(data, open(OUT, 'w'), indent=0)
