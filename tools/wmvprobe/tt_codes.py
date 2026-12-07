# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the transform type codes of P frames through Windows' decoder: a central macroblock with a zero vector and
coefficients, each coded (sub)block holding one known coefficient, so that the output shows which parts of the block were
coded and with which transform shape. Where two halves are coded the first has a positive coefficient and the second a
negative one, which tells 8x4 from 4x8 and shows their order.

  python tt_codes.py PQINDEX      all three codes at that quantiser
  python tt_codes.py all          at every quantiser; writes data/tt_codes.json
"""
import json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L, ac_codes as A
import mv_codes as V

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'tt_codes.json')
AC = json.load(open(A.DATA))
CBP = json.load(open(os.path.join(HERE, 'data', 'cbp_inter.json')))['0']
CODE = {v: k for k, v in CBP.items()}
PRIV = L.seq(vstx=1)
MV0 = '010'
K = V.MY * V.MBW + V.MX
REF = L.decode(PRIV, [V.REF_UNIT], V.W_, V.H_)[0][0]
IMPLICIT = [0, 1, 2, 3, 4, 5, 6, 7, 8, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 29, 31]

def terminator(set_name):
    # the highest level there is at the block's first position, ending the block: low quantisers need it to show
    return max(((e[2], c) for c, e in AC[set_name]['codes'].items() if e[0] == 1 and tuple(e[1]) == (1, 0)))[1]

def term_for(pq):
    # the frame's selector is 0: the high rate set up to PQINDEX 8, then the low motion set
    return terminator('hr_inter' if pq <= 8 else 'lm_inter')

def hdr(pq, tt_field):
    mode = '0000' if IMPLICIT[pq] <= 12 else '1'  # half-pel bilinear
    return L.ub(1, 2) + '1' + L.ub(pq, 5) + ('0' if pq <= 8 else '') + mode + '0' + '0000' + L.ub(0, 2) + L.ub(0, 2) + tt_field + '0' + '0'

def frame(pq, tt_field, mb, pad='0'):
    s = hdr(pq, tt_field) + '1' * K + '0' + MV0 + mb + '1' * (V.MBW * V.MBH - K - 1)
    fr, fails = L.decode(PRIV, [V.REF_UNIT, L.to_bytes(s, pad)], V.W_, V.H_)
    return fr[1] if len(fr) > 1 else None

def regions(f):
    """The MB's first two blocks as 8x8 sign arrays against the reference; None if the frame is broken or anything else
    changed."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return None
    d = f[0].astype(int) - REF[0].astype(int)
    y0, x0 = V.MY * 16, V.MX * 16
    a, b = np.sign(d[y0:y0 + 8, x0:x0 + 8]), np.sign(d[y0:y0 + 8, x0 + 8:x0 + 16])
    e = d.copy()
    e[y0:y0 + 8, x0:x0 + 16] = 0
    if e.any() or any(np.any(f[c] != REF[c]) for c in (1, 2)):
        return None
    return a, b

def mask4(p):
    """The 4x4 sub-block pattern p (8 top left, 4 top right, 2 bottom left, 1 bottom right) as signs."""
    m = np.zeros((8, 8), int)
    for i in range(4):
        if p >> (3 - i) & 1:
            m[(i >> 1) * 4:(i >> 1) * 4 + 4, (i & 1) * 4:(i & 1) * 4 + 4] = 1
    return m

def mask(shape):
    """A transform shape's signs: both halves coded means the first positive, the second negative."""
    m = np.zeros((8, 8), int)
    if shape == '8x8':
        m[:] = 1
    elif shape == '8x4':
        m[:4] = 1
        m[4:] = -1
    elif shape == '4x8':
        m[:, :4] = 1
        m[:, 4:] = -1
    elif shape == '8x4_top':
        m[:4] = 1
    elif shape == '8x4_bottom':
        m[4:] = 1
    elif shape == '4x8_left':
        m[:, :4] = 1
    elif shape == '4x8_right':
        m[:, 4:] = 1
    return m

def walk_subblk(pq):
    """{code: pattern} with the frame's type 4x4."""
    t0 = time.time()
    T = term_for(pq)
    codes, tests = {}, 0
    frontier = ['0', '1']
    tt = '1' + L.ub(3, 2)
    while frontier:
        P = frontier.pop(0)
        hit = None
        for p in range(1, 16):
            tail = (T + '0') * bin(p).count('1')
            tests += 1
            r = regions(frame(pq, tt, CODE[32] + P + tail))
            if r is None or not np.array_equal(r[0], mask4(p)):
                continue
            r2 = regions(frame(pq, tt, CODE[32] + P + tail, '1'))
            if r2 is not None and np.array_equal(r2[0], mask4(p)):
                hit = p
                break
        if hit is not None:
            codes[P] = hit
            continue
        if len(P) < max([8] + [len(c) for c in codes]) + 2:
            frontier += [P + '0', P + '1']
    print('sub-block patterns, PQINDEX %d: %d codes, kraft %.6f, %d tests, %.0f s' % (
        pq, len(codes), sum(2.0 ** -len(c) for c in codes), tests, time.time() - t0), flush=True)
    return codes

SHAPES = ['8x8', '8x4_top', '8x4_bottom', '8x4', '4x8_left', '4x8_right', '4x8', '4x4']

def tail_of(shape, T, sub):
    """The bits after a code of this shape, one coefficient to each coded part."""
    if shape in ('8x4', '4x8'):
        return T + '0' + T + '1'
    if shape == '4x4':
        return sub[15] + (T + '0') * 4
    return T + '0'

def want_of(shape):
    return mask4(15) if shape == '4x4' else mask(shape)

def walk_tt(pq, what, sub, first=None):
    """what = 'mb': {code: shape} for the first block. what = 'blk': {code: shape} for the second block of a macroblock whose
    first block is 8x8 by the code 'first', a code that leaves the next block its own."""
    t0 = time.time()
    T = term_for(pq)
    codes, tests = {}, 0
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        hit = None
        for shape in SHAPES:
            tail, want = tail_of(shape, T, sub), want_of(shape)
            tests += 1
            bits, idx = (CODE[32] + P + tail, 0) if what == 'mb' else (CODE[48] + first + T + '0' + P + tail, 1)
            r = regions(frame(pq, '0', bits))
            if r is None or not np.array_equal(r[idx], want):
                continue
            r2 = regions(frame(pq, '0', bits, '1'))
            if r2 is not None and np.array_equal(r2[idx], want):
                hit = shape
                break
        if hit:
            codes[P] = hit
            continue
        if len(P) < max([8] + [len(c) for c in codes]) + 2:
            frontier += [P + '0', P + '1']
    print('%s, PQINDEX %d: %d codes, kraft %.6f, %d tests, %.0f s' % (what, pq, len(codes), sum(2.0 ** -len(c) for c in codes), tests, time.time() - t0), flush=True)
    return codes

def classify(pq, code, shape, sub):
    """What the macroblock's second block reads when the first had this code, tried in turn: nothing more than the same
    shape's coefficients ('same'), or the choice of halves ('halves'); neither means its own code."""
    T = term_for(pq)
    first = tail_of(shape, T, sub)
    base = CODE[48] + code + first
    out = []
    want_first = want_of(shape)
    def ok(bits, want):
        r = regions(frame(pq, '0', bits))
        if r is None or not (np.array_equal(r[0], want_first) and np.array_equal(r[1], want)):
            return False
        r = regions(frame(pq, '0', bits, '1'))
        return r is not None and np.array_equal(r[0], want_first) and np.array_equal(r[1], want)
    if ok(base + first, want_first):
        out.append('same')
    if shape.startswith('8x4'):
        if ok(base + '0' + T + '0' + T + '1', mask('8x4')) and ok(base + '10' + T + '0', mask('8x4_bottom')) and ok(base + '11' + T + '0', mask('8x4_top')):
            out.append('halves')
    if shape.startswith('4x8'):
        if ok(base + '0' + T + '0' + T + '1', mask('4x8')) and ok(base + '10' + T + '0', mask('4x8_right')) and ok(base + '11' + T + '0', mask('4x8_left')):
            out.append('halves')
    return out

def walk_class(pq):
    subc = walk_subblk(pq)
    sub = {v: k for k, v in subc.items()}
    mb = walk_tt(pq, 'mb', sub)
    kinds = {c: classify(pq, c, s, sub) for c, s in mb.items()}
    own = next(c for c, s in mb.items() if s == '8x8' and 'same' not in kinds[c])
    blk = walk_tt(pq, 'blk', sub, own)
    return {'subblk': subc, 'mb': {c: [mb[c], kinds[c]] for c in mb}, 'blk': blk}

if __name__ == '__main__':
    what = sys.argv[1]
    if what == 'all':
        out = {}
        for pq in range(1, 32):
            out[str(pq)] = walk_class(pq)
            json.dump(out, open(DATA, 'w', newline='\n'), indent=0)
    else:
        r = walk_class(int(what))
        for name in ('subblk', 'mb', 'blk'):
            print(name)
            for k, v in sorted(r[name].items(), key=lambda kv: (len(kv[0]), kv[0])):
                print(' ', k, v)
