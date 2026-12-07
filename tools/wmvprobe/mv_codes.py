# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the motion vector codes through Windows' decoder: hand-built P frames in half-pel bilinear mode, all
macroblocks skipped but a central one holding the string under test, over a reference with random blocks. A string is
tried as each class pair: (cx, cy) with the extra bits (all zero) those classes take, the vector they mean tested in
the output, pixel for pixel.

Classes as hypothesised, each confirmed only by the output: a difference of class c is offset[c] plus size[c] extra
bits, the last of them the sign (half-pel: class 5 takes one bit fewer).

  python mv_codes.py           walks the four tables' codes without coefficients, writes data/mv_codes.json
"""
import json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'mv_codes.json')
D = json.load(open(os.path.join(HERE, 'data', 'dc_codes.json')))
LUMA = {v: k for k, v in D['luma0']['codes'].items()}
CHROMA = {v: k for k, v in D['chroma0']['codes'].items()}
OFFSET = [0, 1, 3, 7, 15, 31]
SIZE = [0, 2, 3, 4, 5, 7]  # half-pel: 8 for class 5 less one
W_, H_ = 96, 96
MBW, MBH = 6, 6
MX, MY = 2, 2  # the macroblock under test
PRIV = L.seq()

def dc_bits(table, rng, span):
    m = int(rng.integers(0, span))
    return table[m] + ('' if m == 0 else ('1' if rng.integers(2) else '0'))

def random_i(seed=1, span=14):
    """A reference: an I frame with no AC and random DC differences."""
    rng = np.random.default_rng(seed)
    s = ''
    for _ in range(MBW * MBH):
        s += '1' + '0'
        for _b in range(4):
            s += dc_bits(LUMA, rng, span)
        for _b in range(2):
            s += dc_bits(CHROMA, rng, span)
    return L.to_bytes(L.i_header(pq=5) + s)

REF_UNIT = random_i()
REF = L.decode(PRIV, [REF_UNIT], W_, H_)[0][0]

def p_header(mvtab, cbptab=0, pq=5, mvmode='0000'):
    """A P frame's header: raw skip plane (the flags then come with the macroblocks), half-pel bilinear."""
    return L.ub(1, 2) + '1' + L.ub(pq, 5) + ('0' if pq <= 8 else '') + mvmode + '0' + '0000' + L.ub(mvtab, 2) + L.ub(cbptab, 2) + '0' + '0'

def frame(bits, mvtab, pad='0'):
    k = MY * MBW + MX
    # the skip flags, with ones to spare: after a long vector, the skipped macroblocks that predict from it read a bit
    # more each, the choice of neighbour
    s = p_header(mvtab, 0) + '1' * k + '0' + bits + '1' * (2 * (MBW * MBH - k - 1))
    fr, fails = L.decode(PRIV, [REF_UNIT, L.to_bytes(s, pad)], W_, H_)
    return fr[1] if len(fr) > 1 else None

def expected(dx, dy, rnd):
    """The macroblock's luma under a half-pel bilinear vector (dx, dy in half pels)."""
    y = REF[0].astype(int)
    x0, y0 = MX * 16 + (dx >> 1), MY * 16 + (dy >> 1)
    a = y[y0:y0 + 17, x0:x0 + 17]
    if dx & 1 and dy & 1:
        return (a[:16, :16] + a[:16, 1:17] + a[1:17, :16] + a[1:17, 1:17] + 2 - rnd) >> 2
    if dx & 1:
        return (a[:16, :16] + a[:16, 1:17] + 1 - rnd) >> 1
    if dy & 1:
        return (a[:16, :16] + a[1:17, :16] + 1 - rnd) >> 1
    return a[:16, :16]

def matches(f, dx, dy):
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return False
    mb = f[0][MY * 16:MY * 16 + 16, MX * 16:MX * 16 + 16].astype(int)
    return any(np.array_equal(mb, expected(dx, dy, r)) for r in (0, 1))

def changed_block(f, dx, dy):
    """Whether the frame's macroblock is the vector's prediction with its first block changed by a little and its
    other blocks as predicted."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return False
    mb = f[0][MY * 16:MY * 16 + 16, MX * 16:MX * 16 + 16].astype(int)
    for r in (0, 1):
        d = mb - expected(dx, dy, r)
        e = d.copy()
        e[:8, :8] = 0
        if not e.any() and d[:8, :8].any() and np.abs(d[:8, :8]).max() <= 4:
            return True
    return False

def same(f):
    return all(np.array_equal(f[c], REF[c]) for c in range(3))

def flat_mb(f):
    if f is None or f[1].max() == 0:
        return False
    mb = f[0][MY * 16:MY * 16 + 16, MX * 16:MX * 16 + 16]
    return mb.min() == mb.max()

def extras_of(c, ones):
    """Extra bits of class c and the difference they mean, half pels: all zeros but for the sign and the last of the magnitude,
    or all ones (a low magnitude in class 5, which would leave the frame)."""
    n = SIZE[c]
    if n == 0:
        return '', 0
    mag = 3 if c == 5 else (1 << (n - 1)) - 1 if ones else 1 if n > 2 else 0
    sign = 1 if ones else 0
    v = OFFSET[c] + mag
    return L.ub((mag << 1) | sign, n), -v if sign else v

def proven(P, cx, cy, mvtab, tail):
    """The same code with other extra bits means those differences, with the tail's coefficients or none; for the class
    with no extra bits, the other pattern's coefficients instead."""
    ok = changed_block if tail else matches
    if cx == 0 and cy == 0:
        return not tail or second_block(frame(P + Q2 + TERM + '0', mvtab), 0, 0)
    for ones in (False, True):
        ex, dx = extras_of(cx, ones)
        ey, dy = extras_of(cy, ones)
        if not ok(frame(P + ex + ey + tail, mvtab), dx, dy):
            return False
    return True

def second_block(f, dx, dy):
    """As changed_block, for the macroblock's second block."""
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return False
    mb = f[0][MY * 16:MY * 16 + 16, MX * 16:MX * 16 + 16].astype(int)
    for r in (0, 1):
        d = mb - expected(dx, dy, r)
        e = d.copy()
        e[:8, 8:] = 0
        if not e.any() and d[:8, 8:].any() and np.abs(d[:8, 8:]).max() <= 4:
            return True
    return False

def first_look(bits, mvtab):
    """The string followed by zeros, its macroblock alone unskipped: zeros are extra bits of 0 and, after them, the coded
    pattern of no block in all four tables, so that the output is the vector's prediction whatever the class."""
    rows = '0' * MY + '1' + ''.join('1' if x == MX else '0' for x in range(MBW)) + '0' * (MBH - MY - 1)
    s = L.ub(1, 2) + '1' + L.ub(5, 5) + '0' + '0000' + '1' + '010' + rows + L.ub(mvtab, 2) + L.ub(0, 2) + '0' + '0'
    fr, fails = L.decode(PRIV, [REF_UNIT, L.to_bytes(s + bits + '0' * 48)], W_, H_)
    return fr[1] if len(fr) > 1 else None

def walk(mvtab, q, term):
    """{code: [cx, cy, with coefficients]}: 'long' the long form, 'intra' the intra macroblock. q, term: a pattern code of the
    first block alone (table 0) and a code ending a block, for the codes with coefficients."""
    t0 = time.time()
    codes, tests, left = {}, 0, []
    frontier = ['0', '1']
    found = set()  # each symbol has one code: those found aren't tried again
    classes = [(a, c) for a in range(6) for c in range(6) if not (a == 5 and c == 5)]
    while frontier:
        if sum(2.0 ** -len(c) for c in codes) >= 1.0:
            break
        P = frontier.pop(0)
        hit = None
        tests += 1
        look = first_look(P, mvtab)
        for cx, cy in classes:
            if (cx, cy, 0) in found and (cx, cy, 1) in found:
                continue
            if not matches(look, OFFSET[cx], OFFSET[cy]):
                continue
            extra = '0' * (SIZE[cx] + SIZE[cy])
            tail = q + term + '0'
            if (cx, cy, 1) not in found:
                tests += 2
                if changed_block(frame(P + extra + tail, mvtab), OFFSET[cx], OFFSET[cy]) and changed_block(frame(P + extra + tail, mvtab, '1'), OFFSET[cx], OFFSET[cy]) and proven(P, cx, cy, mvtab, tail):
                    hit = [cx, cy, 1]
            if not hit and (cx, cy) != (0, 0) and (cx, cy, 0) not in found:
                tests += 2
                if matches(frame(P + extra, mvtab), OFFSET[cx], OFFSET[cy]) and matches(frame(P + extra, mvtab, '1'), OFFSET[cx], OFFSET[cy]) and proven(P, cx, cy, mvtab, ''):
                    hit = [cx, cy, 0]
            if hit:
                break
        for coef in (False, True):
            if hit:
                break
            tail = q + term + '0' if coef else ''
            ok = changed_block if coef else matches
            # the long form: 8 and 7 bits of absolute difference, half-pel
            if ('long', 0, int(coef)) not in found:
                tests += 1
                if ok(frame(P + L.ub(12, 8) + L.ub(10, 7) + tail, mvtab), 12, 10) and ok(frame(P + L.ub(20, 8) + L.ub(6, 7) + tail, mvtab), 20, 6):
                    hit = ['long', 0, int(coef)]
                    break
            # the intra macroblock: AC prediction flag, six DC codes of 0
            if ('intra', 0, int(coef)) not in found:
                intra = P + '0' + ('' if not coef else INTRA_PATTERN) + A_ZL * 4 + A_ZC * 2
                tests += 1
                # (with the AC prediction flag either way, and padding either way)
                intra1 = P + '1' + ('' if not coef else INTRA_PATTERN) + A_ZL * 4 + A_ZC * 2
                if all(flat_mb(g) for g in (frame(intra, mvtab), frame(intra, mvtab, '1'), frame(intra1, mvtab), frame(intra1, mvtab, '1'))):
                    hit = ['intra', 0, int(coef)]
                    break
        if not hit and (0, 0, 0) not in found:
            # the zero vector without coefficients: nothing shows, so the macroblocks after it must show as they should
            f = frame(P, mvtab)
            f2 = frame(P, mvtab, '1')
            tests += 2
            if f is not None and f2 is not None and same(f) and same(f2):
                hit = [0, 0, 0]
        if hit:
            codes[P] = hit
            found.add(tuple(hit))
            print('  %s = %s (%d codes, %d tests, %.0f s)' % (P, hit, len(codes), tests, time.time() - t0), flush=True)
            continue
        if len(P) < max([14] + [len(c) for c in codes]) + 3:
            frontier += [P + '0', P + '1']
        else:
            left.append(P)
    print('table %d: %d codes, kraft %.6f, left open %d (e.g. %s), %d tests, %.0f s' % (
        mvtab, len(codes), sum(2.0 ** -len(c) for c in codes), len(left), left[:4], tests, time.time() - t0), flush=True)
    return codes

if __name__ == '__main__':
    print('reference luma', REF[0].min(), REF[0].max(), flush=True)
    cbp = json.load(open(os.path.join(HERE, 'data', 'cbp_inter.json')))['0']
    Q = next(c for c, v in cbp.items() if v == 32)
    Q2 = next(c for c, v in cbp.items() if v == 16)
    INTRA_PATTERN = next(c for c, v in cbp.items() if v == 0)
    ac = json.load(open(os.path.join(HERE, 'data', 'ac_codes.json')))
    TERM = next(c for c, e in ac['hr_inter']['codes'].items() if e[0] == 1 and e[2] == 1 and tuple(e[1]) == (1, 0))
    A_ZL, A_ZC = LUMA[0], CHROMA[0]
    out = json.load(open(DATA)) if os.path.exists(DATA) else {}
    for t in ([int(a) for a in sys.argv[1:]] or range(4)):
        codes = walk(t, Q, TERM)
        out = json.load(open(DATA)) if os.path.exists(DATA) else {}
        out[str(t)] = codes
        json.dump(out, open(DATA, 'w', newline='\n'), indent=0)
