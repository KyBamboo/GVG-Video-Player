# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 chroma: the first U block's value for DC levels (DC table 2's final codes, chroma's own three table bits)
after four flat luma blocks, 16x16, q 6-12: the chroma DC step against the luma one (128 + ((q L + 4) >> 3))."""
import numpy as np
import x8w as W

W.setsize(16, 16)
CODES = {0: '1011', 1: '110', 2: '1110', 3: '11110', 4: '111110'}
for L in (5, 6):
    CODES[L] = '111111' + str(L - 5)
for L in (7, 8):
    CODES[L] = '1010111' + str(L - 7)
for L in range(9, 13):
    CODES[L] = '10101101' + W.ub(L - 9, 2)


def code(L):
    return CODES[0] if L == 0 else CODES[abs(L)] + ('1' if L < 0 else '0')


luma = '0' + '010' + '1011' + '010' + '1011' + '1011' + '1011'
for q in range(6, 13):
    row = []
    for L in (-12, -8, -5, -3, -2, 2, 3, 5, 8, 12):
        b = luma + '010' + code(L)
        f = W.frame(b, q)
        ok = f is not None and W.ends_at(b, len(b), q, 4)
        row.append((int(f[1][0, 0]) - 128) if ok else None)
    steps = sorted(set(m for m in range(4, 40) if all(r is None or r == ((m * L + 4) >> 3) for r, L in zip(row, (-12, -8, -5, -3, -2, 2, 3, 5, 8, 12)))))
    print('q %2d: U - 128 %s; steps m with ((m L + 4) >> 3): %s (q + ((q + 3) >> 3) = %d)' % (q, row, steps, q + ((q + 3) >> 3)))
