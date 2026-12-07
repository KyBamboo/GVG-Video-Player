# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks the intra DC differential codes through Windows' decoder, from nothing: a hand-built I frame's first block
(or first chroma block) holds the bit string under test, its value in the output tells what the string means, and
every other block codes a difference of 0. Windows gives a frame of zeros for a frame it can't read, so a string
that isn't a whole codeword (it takes bits of the next block, and the frame goes wrong) shows at once.

  python dc_codes.py          walks all four tables (luma and chroma of DC table 0 and 1), writes data/dc_codes.json

The output value of a block with no AC follows from the DC value through the 8x8 inverse transform, so a value in
the output gives the DC difference: value(pred + d) with pred 1024 / step at the frame's corner. Negative differences
are read (from a predictor of 128 at PQINDEX 5, positive ones soon clip), the sign bit is the bit after the code.
"""
import itertools, json, os, sys, time
import numpy as np
import wmvlib as W, wmvlab as L

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data', 'dc_codes.json')
PQ = 5
STEP = 8
PRED = 128
BASE = 144  # a block with no differences from the default predictor

def out_value(dc):
    """A flat block's value from its quantised DC, through the inverse transform's two passes."""
    a = (12 * dc * STEP + 4) >> 3
    return (12 * a + 64) >> 7

BY_VALUE = {}
for d in range(-127, 112):
    BY_VALUE[out_value(PRED + d)] = d

class Walk:
    def __init__(self, table, zl, zc):
        self.table, self.zl, self.zc = table, zl, zc
        self.priv = L.seq()
        self.tests = 0

    def zero_mb(self):
        return '1' + '0' + self.zl * 4 + self.zc * 2

    def frame(self, first_mb):
        self.tests += 1
        f, fails = L.i_frame(first_mb + self.zero_mb() * 3, priv=self.priv, pq=PQ, dctab=self.table)
        return f

    def luma(self, bits):
        """The frame's luma value with bits as the first block, if the frame is as it should be (flat, chroma at
        its base), else None."""
        f = self.frame('1' + '0' + bits + self.zl * 3 + self.zc * 2)
        if f is None or f[0].min() != f[0].max() or f[1].min() != BASE or f[1].max() != BASE or f[2].min() != BASE or f[2].max() != BASE:
            return None
        return int(f[0][0, 0])

    def chroma(self, bits):
        """Likewise with bits as the first chroma block: its plane's value, the others at base."""
        f = self.frame('1' + '0' + self.zl * 4 + bits + self.zc)
        if f is None or f[1].min() != f[1].max() or f[0].min() != BASE or f[0].max() != BASE or f[2].min() != BASE or f[2].max() != BASE:
            return None
        return int(f[1][0, 0])

def walk(w, read, name):
    """{code: magnitude} and the escape code: breadth first, each string as a code of 0, as a code with a sign bit
    after it, and as an escape (8 bits of magnitude and the sign after it)."""
    codes, esc, t0 = {}, None, time.time()
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        v = read(P)
        if v == BASE:
            codes[P] = 0
            continue
        vn, vp = read(P + '1'), read(P + '0')
        if vn is not None and vp is not None and vn != vp and vn in BY_VALUE:
            codes[P] = -BY_VALUE[vn]
            continue
        if esc is None and len(P) >= 4:
            a, b = read(P + L.ub(40, 8) + '1'), read(P + L.ub(60, 8) + '1')
            if a is not None and b is not None and BY_VALUE.get(a) == -40 and BY_VALUE.get(b) == -60:
                esc = P
                continue
        if len(P) < 28:
            frontier += [P + '0', P + '1']
    vals = sorted(codes.values())
    kraft = sum(2.0 ** -len(c) for c in codes) + (2.0 ** -len(esc) if esc else 0)
    print('%s: %d codes, values %d..%d, %d distinct, longest %d, escape %s, kraft %.6f, %d tests, %.0f s' % (
        name, len(codes), vals[0], vals[-1], len(set(vals)), max(map(len, codes)), esc, kraft, w.tests, time.time() - t0),
        flush=True)
    return codes, esc

def zeros_of(table):
    """The two codes of a difference of 0: the short pair that gives a flat frame at the base value."""
    strs = [''.join(b) for n in range(1, 6) for b in itertools.product('01', repeat=n)]
    for zl, zc in itertools.product(strs, strs):
        w = Walk(table, zl, zc)
        f = w.frame(w.zero_mb())
        if f is not None and all(p.min() == BASE and p.max() == BASE for p in f):
            return zl, zc
    raise ValueError('no zero codes found for table %d' % table)

def main():
    out = {}
    for table in (0, 1):
        zl, zc = zeros_of(table)
        print('table %d zero codes: luma %s chroma %s' % (table, zl, zc), flush=True)
        w = Walk(table, zl, zc)
        codes, esc = walk(w, w.luma, 'table %d luma' % table)
        out['luma%d' % table] = {'codes': codes, 'escape': esc}
        w = Walk(table, zl, zc)
        codes, esc = walk(w, w.chroma, 'table %d chroma' % table)
        out['chroma%d' % table] = {'codes': codes, 'escape': esc}
        os.makedirs(os.path.dirname(DATA), exist_ok=True)
        json.dump(out, open(DATA, 'w'), indent=1)

if __name__ == '__main__':
    main()
