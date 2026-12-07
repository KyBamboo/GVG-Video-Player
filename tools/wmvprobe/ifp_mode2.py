# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the macroblock mode codes of interlaced frame P pictures (MBMODETAB 0-3, 4MVSWITCH 0 and 1) through Windows'
decoder, a string being tried as each kind with a continuation built from what's known (the vector codes,
data/imv_codes.json; the coded block patterns, data/icbp_codes.json). The macroblock under test is the picture's last,
its neighbours skipped.

Layout as hypothesised and tried: MBMODE, [CBPCY], [2MVBP or 4MVBP], the vectors present, the blocks; an intra
macroblock FIELDTX, a has-coefficients bit, [CBPCY], ACPRED, the blocks. The block patterns (2MVBP, 4MVBP) aren't
known yet: each string up to 4 bits is tried in their place.

Kinds: 1mv (a vector), 1mv0 (none: the prediction, here 0), with +cbp (frame or field transform), 2mv (two field
vectors), 4mv (four frame vectors), 4mvf (four field vectors), intra.

  python ifp_mode2.py [--four F] [--tab T]     writes data/imbmode_codes.json
"""
import json, os, sys, time, itertools
import numpy as np
import ifp as F, ifp_mode as Mo, ilab as I

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'imbmode_codes.json')
LX, LY = Mo.LX, Mo.LY
CBP = json.load(open(os.path.join(HERE, 'data', 'icbp_codes.json')))
Q63 = {v: k for k, v in CBP['0'].items()}[63]
Q2 = {v: k for k, v in CBP['0'].items()}  # pattern -> code, table 0
BPS = [''.join(b) for n in range(1, 5) for b in itertools.product('01', repeat=n)]
A, B, C, D = (-8, 0), (8, 0), (-4, 0), (12, 0)
DC3 = Mo.DC3

def luma_pred(kind, mvs):
    """The luma prediction of the last macroblock: kind 'frame' (one vector), 'field' (top, bottom), '4' (four frame
    blocks), '4f' (top left, top right, bottom left, bottom right field halves)."""
    x0, y0 = LX * 16, LY * 16
    if kind == 'frame':
        return F.predict(mvs[0], x0, y0)
    out = np.zeros((16, 16), np.int64)
    if kind == 'field':
        for b in (0, 1):
            out[b::2] = F.field_predict(mvs[b], x0, y0, b)
    elif kind == '4':
        for n in range(4):
            out[(n >> 1) * 8:(n >> 1) * 8 + 8, (n & 1) * 8:(n & 1) * 8 + 8] = F.predict(mvs[n], x0 + (n & 1) * 8, y0 + (n >> 1) * 8, 8, 8)
    else:
        for n in range(4):
            b, r = n >> 1, n & 1
            out[b::2, r * 8:r * 8 + 8] = F.field_predict(mvs[n], x0 + r * 8, y0, b, 8, 8)
    return out

def residual_ok(f, pred, pattern):
    """Whether the luma is the prediction plus flat offsets on the luma blocks of the pattern (frame or field
    blocks): the layout, or None."""
    if F.broken(f):
        return None
    y = F.mb_of(f, LX, LY) - pred
    out = set()
    for layout in ('frame', 'field'):
        ok = True
        for b in range(4):
            blk = y[(b >> 1) * 8:(b >> 1) * 8 + 8, (b & 1) * 8:(b & 1) * 8 + 8] if layout == 'frame' else y[(b >> 1)::2, (b & 1) * 8:(b & 1) * 8 + 8]
            coded = pattern >> (5 - b) & 1
            if blk.min() != blk.max() or bool(blk[0, 0]) != bool(coded):
                ok = False
                break
        if ok:
            out.add(layout)
    return frozenset(out) or None

def both(bits, test):
    r = test(Mo.last(bits, pad='0', **HDR))
    return r if r and test(Mo.last(bits, pad='1', **HDR)) == r else None

def mvb(v):
    return Mo.mv_bits(*v)

def t_intra(m):
    cont = '0' + '0' + '0' + I.ZL * 4 + I.ZC * 2
    def flat(f):
        if F.broken(f):
            return None
        mb = F.mb_of(f, LX, LY)
        c = [f[k][LY * 8:LY * 8 + 8, LX * 8:LX * 8 + 8] for k in (1, 2)]
        return 'intra' if mb.min() == mb.max() == 128 and all(x.min() == x.max() == 128 for x in c) else None
    return both(m + cont, flat)

def t_1mv(m):
    for v in (A, (5, -3)):
        if not both(m + mvb(v), lambda f, v=v: residual_ok(f, luma_pred('frame', [v]), 0)):
            return None
    return '1mv'

def t_cbp1(m):
    """1MV with coefficients, the vector present or not: the transform's layout from the output."""
    for present in (False, True):
        lays = {'frame', 'field'}
        for pat, mv in ((63, A), (32, (5, -3))):
            v = mv if present else (0, 0)
            lay = both(m + Q2[pat] + (mvb(v) if present else '') + DC3 * 6, lambda f: residual_ok(f, luma_pred('frame', [v]), pat))
            if not lay:
                lays = None
                break
            lays &= lay
        if lays and len(lays) == 1:
            return ('1mv' if present else '1mv0') + '+cbp ' + lays.pop()
    return None

def t_bp(m, q, kind, n, assign):
    """A block pattern string bp after m (and q) that gives vectors per assign(pattern) -> list; the pattern found."""
    mvs = [A, B, C, D][:n]
    for bp in BPS:
        for pat in (range(1 << n) if n == 2 else [15]):
            want = [mvs[k] if pat >> (n - 1 - k) & 1 else (0, 0) for k in range(n)]
            bits = m + q + bp + ''.join(mvb(v) for v in want if v != (0, 0)) + (DC3 * 6 if q else '')
            lay = both(bits, lambda f: residual_ok(f, luma_pred(kind, want), 63 if q else 0))
            if lay:
                return bp, pat, lay
    return None

BPT = json.load(open(os.path.join(HERE, 'data', 'ibp_codes.json'))) if os.path.exists(os.path.join(HERE, 'data', 'ibp_codes.json')) else {}

def t_known_bp(m, kind, n, table):
    """The kind with its block pattern codes known (table: pattern -> code), all vectors present, without coefficients
    and with (pattern 63)."""
    full = (1 << n) - 1
    mvs = [A, B] if n == 2 else [(-8, 0), (0, 8), (8, 0), (0, -8)]
    for pats in ((0,), (63, 32)):
        lays = {'frame', 'field'}
        for pat in pats:
            q = Q2[pat] if pat else ''
            for mvset in (mvs, mvs[::-1]):
                bits = m + q + table[full] + ''.join(mvb(v) for v in mvset) + (DC3 * 6 if q else '')
                lay = both(bits, lambda f: residual_ok(f, luma_pred(kind, mvset), pat))
                if not lay:
                    lays = None
                    break
                lays &= lay
            if lays is None:
                break
        if lays and (pats == (0,) or len(lays) == 1):
            return '' if pats == (0,) else '+cbp ' + lays.pop()
    return None

def t_multi(m, four):
    kinds = [('2mv', 'field', 2, '2mv0')] + ([('4mv', '4', 4, '4mv0'), ('4mvf', '4f', 4, '4mv0')] if four else [])
    for name, kind, n, key in kinds:
        if key in BPT:
            r = t_known_bp(m, kind, n, {v: k for k, v in BPT[key].items()})
            if r is not None:
                return name + r
        elif FREE:
            r = t_bp(m, '', kind, n, None)
            if r:
                return name + '? (bp %s = %s)' % (r[0], format(r[1], '0%db' % n))
    return None

FREE = False

def walk(four, tab, maxlen=14):
    global HDR
    HDR = dict(four=four, mbmodetab=tab)
    codes, t0 = {}, time.time()
    frontier = ['0', '1']
    while frontier:
        m = frontier.pop(0)
        kind = t_intra(m) or t_1mv(m) or t_cbp1(m) or t_multi(m, four)
        if kind:
            codes[m] = kind
            print('  4mvswitch %d table %d: %-10s %s' % (four, tab, m, kind), flush=True)
            continue
        if len(m) < maxlen:
            frontier += [m + '0', m + '1']
        else:
            codes[m] = '?'
            print('  4mvswitch %d table %d: %-10s unknown' % (four, tab, m), flush=True)
    print('4mvswitch %d table %d: %d codes, kraft %.4f, %.0f s' % (four, tab, len(codes), sum(2.0 ** -len(c) for c in codes), time.time() - t0), flush=True)
    return codes

HDR = {}
if __name__ == '__main__':
    a = sys.argv[1:]
    FREE = '--free' in a
    fours = [int(a[a.index('--four') + 1])] if '--four' in a else [0, 1]
    tabs = [int(a[a.index('--tab') + 1])] if '--tab' in a else [0, 1, 2, 3]
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for four in fours:
        for tab in tabs:
            data['%d%d' % (four, tab)] = walk(four, tab)
            json.dump(data, open(OUT, 'w'), indent=0)



