# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the orientation-code threshold exactly: block 0 textures from two coefficients (escapes at runs a and
b, levels), block 1's left column range of every value near 2q; does block 1 read a code (and below, is range < q
another case)? 32x16."""
import sys, itertools
import numpy as np
import x8w as W

q = int(sys.argv[1])
W.setsize(32, 16)
E6 = '111101111'
seen = {}
for (ra, la, sa), (rb, lb, sb) in itertools.product(itertools.product((0, 4, 5), range(0, 6), '01'), repeat=2):
    if rb <= ra:
        continue
    b0 = ('0' + '010' + '001' + '0' + '110' + E6 + W.ub(la, 4) + W.ub(ra, 6) + '0' + sa +
          E6 + W.ub(lb, 4) + W.ub(rb - ra - 1, 6) + '1' + sb)
    f0 = W.frame(b0, q)
    if f0 is None:
        continue
    Lc = f0[0][:8, 7].astype(int)
    r = int(Lc.max() - Lc.min())
    if r in seen or not (q - 3 <= r <= q + 2 or 2 * q - 3 <= r <= 2 * q + 2):
        continue
    if not W.ends_at(b0, len(b0), q, 0):
        continue
    code = W.ends_at(b0 + '000' + '1011', len(b0) + 7, q, 1)
    none = W.ends_at(b0 + '1011', len(b0) + 4, q, 1)
    seen[r] = ('code' if code and not none else 'none' if none and not code else 'both' if code else '?')
print('q %d, 2q %d: %s' % (q, 2 * q, sorted(seen.items())))
