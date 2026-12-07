# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 flat neighbourhoods: block 0 flat at value V (its final DC level, DC table 2), block 1 (its own DC table
bits: block 0 had no AC) with final levels -3..3: block 1's value against V, per q."""
import sys
import x8w as W

W.setsize(32, 16)
CL = [(2, '1110', 0), (3, '11110', 0), (4, '111110', 0), (5, '111111', 1), (7, '1010111', 1), (9, '10101101', 2),
      (13, '101011000101', 2), (17, '10101100011', 4), (33, '10101100100', 5), (65, '10101100101', 6)]


def dc(L):
    if L == 0:
        return '1011'
    a = abs(L)
    if a == 1:
        return '110' + ('1' if L < 0 else '0')
    for base, c, n in CL:
        if base <= a < base + 2 ** n:
            return c + W.ub(a - base, n) + ('1' if L < 0 else '0')


for q in ([int(v) for v in sys.argv[1].split(',')] if __name__ == '__main__' else []):
    for L0 in (-40, -13, -5, -1, 0, 1, 4, 9, 25):
        b0 = '0' + '010' + dc(L0)
        f0 = W.frame(b0, q)
        V = int(f0[0][0, 0])
        row = []
        for L1 in (-3, -2, -1, 0, 1, 2, 3):
            b = b0 + '010' + dc(L1)
            f = W.frame(b, q)
            ok = f is not None and W.ends_at(b, len(b), q, 1)
            blk = f[0][:8, 8:16] if ok else None
            row.append(int(blk[0, 0]) - V if ok and (blk == blk[0, 0]).all() else '?')
        print('q %2d: block 0 level %3d = %3d; block 1 - V for levels -3..3: %s' % (q, L0, V, row), flush=True)
