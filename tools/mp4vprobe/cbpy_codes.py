# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The intra cbpy code table, measured: for every bit string of 2-6 bits and every set of luma blocks, does
an I macroblock with that cbpy and a last coefficient ('0111' + sign: last, position 1, level +1) in
exactly those blocks decode to exactly those pixels?

Writes data/cbpy_intra.json: {code: block set as a 4-bit number, block 0 the high bit}."""
import itertools, json, os
import numpy as np
import ifr

L1 = '01110'
ONE = ifr.block_of([(1, 1)], 8)


def expected(mask, w=64, h=32):
    y = np.full((h, w), 128.0)
    for k in range(4):
        if mask >> (3 - k) & 1:
            y[8 * (k // 2):8 * (k // 2) + 8, 8 * (k % 2):8 * (k % 2) + 8] = ONE
    return y


BASE = ifr.run(None, cbpy_code='0011', blocks={})  # no coefficients: the chroma to expect


def matches(c, mask):
    f = ifr.run(None, cbpy_code=c, blocks={k: L1 for k in range(4) if mask >> (3 - k) & 1})
    return f is not None and (f[0] == expected(mask)).all() and (f[1] == BASE[1]).all() and (f[2] == BASE[2]).all()


found = {}
for n in range(2, 7):
    for bits in itertools.product('01', repeat=n):
        c = ''.join(bits)
        if any(c.startswith(k) for k in found):
            continue
        hits = [m for m in range(16) if matches(c, m)]
        if len(hits) == 1:
            found[c] = hits[0]
        elif len(hits) > 1:
            print('%s matches %s' % (c, hits))
kraft = sum(2.0 ** -len(c) for c in found)
print('%d codes, Kraft sum %.4f' % (len(found), kraft))
for c, m in sorted(found.items(), key=lambda x: x[1]):
    print('  %2d %s  %s' % (m, format(m, '04b'), c))
here = os.path.dirname(os.path.abspath(__file__))
os.makedirs(os.path.join(here, 'data'), exist_ok=True)
json.dump(found, open(os.path.join(here, 'data', 'cbpy_intra.json'), 'w'), indent=1)
