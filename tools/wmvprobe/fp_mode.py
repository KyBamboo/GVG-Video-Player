# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the macroblock mode codes of interlaced field P pictures (MBMODETAB 0-7, one vector or mixed) through
Windows' decoder (fp.py's pair, NUMREF 0: the bottom field predicted from the top one). Every macroblock but the last
(5, 5) holds the table's "one vector, none coded, no coefficients" code (found first: the code that, in every
macroblock, gives the reference moved by (0, 2)); the last holds the string under test, tried as each kind with a
continuation from what's known:

  1mv0, 1mv0+cbp     no vector (the prediction, 0), with a coded block pattern (data/icbp_codes.json) and a flat offset
                     on each block
  1mv, 1mv+cbp       a vector (data/imv_codes.json, hypothesised the same tables as interlaced frames'), the pattern
                     before or after it
  4mv, 4mv+cbp       four vectors after a 4MVBP (data/ibp_codes.json), the pattern before it or after the vectors
  intra, intra+cbp   an AC prediction bit and DCs (flat blocks), the pattern before or after the bit

  python fp_mode.py [--mode 1mv|mixed] [--tab T]     writes data/fmbmode_codes.json
"""
import json, os, sys, time, itertools
import numpy as np
import fp as P, ilab as I, ifp_mode as Mo, ifp_mode2 as M2

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, 'data', 'fmbmode_codes.json')
N = P.MBW * P.MBH
LX, LY = P.MBW - 1, P.MBH - 1
Q = M2.Q2
DC3 = Mo.DC3
BP4 = {k: {v: c for c, v in t.items()} for k, t in M2.BPT.items()}
OPP = (0, 2)  # (the bottom field reading the top one: half a field line down)
HDR = {}
SKIP = None

def mvb(v):
    return Mo.mv_bits(*v)

class Field(np.ndarray):
    pass

AT = [LX, LY]

def run(bits, pad='0', inner=False):
    """The P field (luma, with .chroma the macroblock under test's) with bits in the last macroblock, or (inner) in the
    one before it, a skipped one after."""
    s = SKIP * (N - 2) + bits + SKIP if inner else SKIP * (N - 1) + bits
    f = P.decode(P.p_head(**HDR) + s, pad=pad)
    if P.broken(f):
        return None
    AT[0] = LX - 1 if inner else LX
    pf = P.field_of(f, 1).view(Field)
    pf.chroma = [P.field_of(f, 1, c)[LY * 8:LY * 8 + 8, AT[0] * 8:AT[0] * 8 + 8] for c in (1, 2)]
    pf.last_ok = bool(P.find_at(pf, LX, LY)) if inner else True
    return pf

def both(bits, test):
    """The test's result on the output with either padding, and in the macroblock before the last (the last then still
    a prediction)."""
    r = None
    for pad, inner in (('0', False), ('1', False), ('0', True)):
        a = run(bits, pad, inner)
        t = test(a) if a is not None and a.last_ok else None
        AT[0] = LX
        if not t or (r is not None and t != r):
            return None
        r = t
    return r

def mb(pf):
    return pf[LY * 16:LY * 16 + 16, AT[0] * 16:AT[0] * 16 + 16]

def pred(mvs):
    """The luma prediction of the last macroblock: one vector, or four (blocks)."""
    ph = P.phases()
    out = np.zeros((16, 16), np.int64)
    if len(mvs) == 1:
        mvs = mvs * 4
    for n, v in enumerate(mvs):
        v = (v[0] + OPP[0], v[1] + OPP[1])
        x, y = AT[0] * 16 + (n & 1) * 8 + (v[0] >> 2) + 40, LY * 16 + (n >> 1) * 8 + (v[1] >> 2) + 40
        out[(n >> 1) * 8:(n >> 1) * 8 + 8, (n & 1) * 8:(n & 1) * 8 + 8] = ph[(v[0] & 3, v[1] & 3)][y:y + 8, x:x + 8]
    return out

def offsets_ok(pf, mvs, pattern):
    y = mb(pf) - pred(mvs)
    for b in range(4):
        blk = y[(b >> 1) * 8:(b >> 1) * 8 + 8, (b & 1) * 8:(b & 1) * 8 + 8]
        if blk.min() != blk.max() or bool(blk[0, 0]) != bool(pattern >> (5 - b) & 1):
            return False
    return True

def flat128(a):
    return a.min() == a.max() == 128

def t_intra(m):
    def flat(pf):
        return 'intra' if flat128(mb(pf)) and all(flat128(c) for c in pf.chroma) else None
    if both(m + '0' + I.ZL * 4 + I.ZC * 2, flat):
        return 'intra'
    # with a pattern: Cr coded (an AC coefficient after its DC), the rest flat
    for order in ('acp first', 'cbp first'):
        q = Q[1]
        cont = ('0' + q if order == 'acp first' else q + '0') + I.ZL * 4 + I.ZC + I.ZC + INTRA_AC
        def cr_only(pf):
            return order if flat128(mb(pf)) and flat128(pf.chroma[0]) and pf.chroma[1].min() != pf.chroma[1].max() else None
        if both(m + cont, cr_only):
            return 'intra+cbp (' + order + ')'
    return None

def t_1mv0(m):
    if both(m, lambda pf: 'ok' if offsets_ok(pf, [(0, 0)], 0) else None):
        return '1mv0'
    if both(m + Q[63] + DC3 * 6, lambda pf: 'ok' if offsets_ok(pf, [(0, 0)], 63) else None) and \
       both(m + Q[32] + DC3, lambda pf: 'ok' if offsets_ok(pf, [(0, 0)], 32) else None):
        return '1mv0+cbp'
    return None

def t_1mv(m):
    vs = [(-8, 0), (5, -3)]
    if all(both(m + mvb(v), lambda pf, v=v: 'ok' if offsets_ok(pf, [v], 0) else None) for v in vs):
        return '1mv'
    for order in ('mv first', 'cbp first'):
        ok = True
        for v, pat in ((vs[0], 63), (vs[1], 32)):
            body = mvb(v) + Q[pat] if order == 'mv first' else Q[pat] + mvb(v)
            n = bin(pat).count('1')
            if not both(m + body + DC3 * n, lambda pf, v=v, pat=pat: 'ok' if offsets_ok(pf, [v], pat) else None):
                ok = False
                break
        if ok:
            return '1mv+cbp (' + order + ')'
    return None

def t_4mv(m):
    tab = BP4['4mv%d' % HDR.get('bp4tab', 0)]
    vs = [(-8, 0), (0, 8), (8, 0), (0, -8)]
    full = tab[15] + ''.join(mvb(v) for v in vs)
    if both(m + full, lambda pf: 'ok' if offsets_ok(pf, vs, 0) else None):
        return '4mv'
    for order in ('cbp first', 'cbp after'):
        body = Q[63] + full if order == 'cbp first' else full + Q[63]
        if both(m + body + DC3 * 6, lambda pf: 'ok' if offsets_ok(pf, vs, 63) else None):
            return '4mv+cbp (' + order + ')'
    return None

def find_skip(maxlen=7):
    global SKIP
    for n in range(1, maxlen + 1):
        for t in itertools.product('01', repeat=n):
            c = ''.join(t)
            f = P.decode(P.p_head(**HDR) + c * N)
            if not P.broken(f) and P.find_global(P.field_of(f, 1)) == [OPP]:
                SKIP = c
                return c
    return None

def walk(mode, tab, maxlen=12):
    global HDR
    HDR = dict(mvmode=mode, mbmodetab=tab)
    t0 = time.time()
    skip = find_skip()
    print('%s table %d: the skip code %s' % (mode, tab, skip), flush=True)
    if skip is None:
        return {}
    codes = {}
    frontier = ['0', '1']
    kinds = [t_1mv0, t_intra, t_1mv] + ([t_4mv] if mode == 'mixed' else [])
    while frontier:
        m = frontier.pop(0)
        kind = None
        for t in kinds:
            kind = t(m)
            if kind:
                break
        if kind:
            codes[m] = kind
            print('  %s table %d: %-10s %s' % (mode, tab, m, kind), flush=True)
            continue
        if len(m) < maxlen:
            frontier += [m + '0', m + '1']
        else:
            codes[m] = '?'
            print('  %s table %d: %-10s unknown' % (mode, tab, m), flush=True)
    print('%s table %d: %d codes, kraft %.4f, %.0f s' % (mode, tab, len(codes), sum(2.0 ** -len(c) for c in codes), time.time() - t0), flush=True)
    return codes

def intra_ac():
    """A chroma block's AC code (run 0, level 1, the last) in the intra chroma set at PQINDEX 5 (TRANSACFRM 0: high
    rate inter), so the Cr block isn't flat."""
    import json as _j
    ac = _j.load(open(os.path.join(HERE, 'data', 'ac_codes.json')))
    return min((c for c, e in ac['hr_inter']['codes'].items() if e[0] == 1 and e[2] == 1), key=len) + '0'

try:
    INTRA_AC = intra_ac()
except StopIteration:
    INTRA_AC = ''

if __name__ == '__main__':
    a = sys.argv[1:]
    modes = [a[a.index('--mode') + 1]] if '--mode' in a else ['1mv', 'mixed']
    tabs = [int(a[a.index('--tab') + 1])] if '--tab' in a else list(range(8))
    data = json.load(open(OUT)) if os.path.exists(OUT) else {}
    for mode in modes:
        for tab in tabs:
            data['%s%d' % (mode, tab)] = walk(mode, tab)
            json.dump(data, open(OUT, 'w'), indent=0)
