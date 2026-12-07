# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walks WMV 7's intra DC difference codes through Windows' decoder (tools/wmvprobe/dc_codes.py's method): a hand-built
32x32 key frame's first block (or first chroma block) holds the bit string under test and every other block codes a
difference of 0, so the block's new DC carries on through prediction and the whole plane shows it. At quantiser 2
one DC step is one level of output (measured: the encoder's +32 gives 160 from 128). A string that isn't a whole
code takes bits from the next block and the frame comes back broken (zeros).

A string giving a plane at 128 is the code of 0; one whose two sign bits give 128 + d and 128 - d is the code of
|d|; one followed by 8 bits of magnitude and a sign bit (40, 60 tried) is the escape.

  python dc_codes.py          walks luma and chroma of DC tables 0 and 1, writes data/dc_codes.json
"""
import itertools, json, os, time
import w8lib as L, w7lab as K

DATA = os.path.join(L.DATA, 'dc_codes.json')
W_, H_ = 32, 32
BASE = 128


class Walk:
    def __init__(self, table, zl, zc):
        self.table, self.zl, self.zc = table, zl, zc
        self.tests = 0

    def zero_mb(self):
        return '1' + '0' + self.zl * 4 + self.zc * 2

    def frame(self, first_mb):
        self.tests += 1
        f, fails = K.i_frame(first_mb + self.zero_mb() * 3, w=W_, h=H_, q=2, slice_code=23, dc=self.table)
        return f

    def plane(self, f, k):
        """Plane k's single value, if every plane is flat and the other two at the base."""
        if f is None:
            return None
        for i, p in enumerate(f):
            if p.min() != p.max() or (i != k and int(p[0, 0]) != BASE):
                return None
        return int(f[k][0, 0])

    def luma(self, bits):
        return self.plane(self.frame('1' + '0' + bits + self.zl * 3 + self.zc * 2), 0)

    def chroma(self, bits):
        return self.plane(self.frame('1' + '0' + self.zl * 4 + bits + self.zc), 1)


def walk(w, read, name):
    """{code: magnitude} and the escape code, breadth first."""
    codes, esc, t0 = {}, None, time.time()
    frontier = ['0', '1']
    while frontier:
        P = frontier.pop(0)
        if read(P) == BASE:
            codes[P] = 0
            continue
        vp, vn = read(P + '0'), read(P + '1')
        if vp is not None and vn is not None and vp - BASE == BASE - vn and vp != BASE:
            codes[P] = abs(vp - BASE)
            continue
        if esc is None and len(P) >= 4:
            a, b = read(P + L.ub(40, 8) + '1'), read(P + L.ub(60, 8) + '1')
            if a == BASE - 40 and b == BASE - 60:
                esc = P
                continue
        if len(P) < 26:
            frontier += [P + '0', P + '1']
    vals = sorted(codes.values())
    kraft = sum(2.0 ** -len(c) for c in codes) + (2.0 ** -len(esc) if esc else 0)
    print('%s: %d codes, magnitudes %d..%d, %d distinct, longest %d, escape %s, kraft %.6f, %d tests, %.0f s' % (
        name, len(codes), vals[0], vals[-1], len(set(vals)), max(map(len, codes)), esc, kraft, w.tests,
        time.time() - t0), flush=True)
    return codes, esc


def zeros_of(table):
    """The codes of a difference of 0, luma and chroma: the short pair that gives a flat frame at the base."""
    strs = [''.join(b) for n in range(1, 5) for b in itertools.product('01', repeat=n)]
    for zl, zc in itertools.product(strs, strs):
        w = Walk(table, zl, zc)
        f = w.frame(w.zero_mb())
        if f is not None and all(p.min() == BASE and p.max() == BASE for p in f):
            return zl, zc
    raise ValueError('no zero codes for table %d' % table)


def main():
    out = {}
    for table in (0, 1):
        zl, zc = zeros_of(table)
        print('table %d zero codes: luma %s chroma %s' % (table, zl, zc), flush=True)
        for kind in ('luma', 'chroma'):
            w = Walk(table, zl, zc)
            codes, esc = walk(w, getattr(w, kind), 'table %d %s' % (table, kind))
            out['%s%d' % (kind, table)] = {'codes': codes, 'escape': esc}
            os.makedirs(L.DATA, exist_ok=True)
            json.dump(out, open(DATA, 'w'), indent=1)


if __name__ == '__main__':
    main()
