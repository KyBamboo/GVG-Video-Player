# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the smooth type's DC terms with the ten fitted constants (x8_accomp_both.py) and one more shared constant
tried over candidate place sets, on every block: which make all of them exact."""
import itertools
import numpy as np
import x8fast as XF
import x8_accomp_fit as A

A.LEVELS = list(range(2, 111)) + [-l for l in range(2, 111, 3)]
data = A.residuals('100')
FIX = [(((0, 1), (1, 0)), -3811), (((1, 1),), 1084), (((0, 3), (3, 0)), -506), (((2, 0), (0, 2)), -487),
       (((0, 5), (5, 0)), -173), (((4, 0), (0, 4)), -135), (((1, 2), (2, 1)), 135), (((1, 3), (3, 1)), 135),
       (((1, 5), (5, 1)), 61), (((0, 6), (6, 0)), -61)]
term = lambda c, D: (c * D + 32768) >> 16
Ds = np.array([D for D, r in data])
R = np.array([r for D, r in data])


def coefs(extra):
    c = np.zeros((len(data), 8, 8), dtype=np.int64)
    c[:, 0, 0] = Ds
    for places, k in FIX + extra:
        t = (k * Ds + 32768) >> 16
        for p in places:
            c[:, p[0], p[1]] += t
    return c


base_ok = (XF.idct(coefs([])) == R).all(axis=(1, 2))
print('ten constants alone: %d of %d blocks exact' % (base_ok.sum(), len(data)))
neg = [(0, 7), (7, 0)]
pos_sets = {'none': [], '(1,4)(4,1)': [(1, 4), (4, 1)], '(4,4)': [(4, 4)], '(1,4)(4,1)(4,4)': [(1, 4), (4, 1), (4, 4)],
            '(2,4)(4,2)': [(2, 4), (4, 2)], '(1,6)(6,1)': [(1, 6), (6, 1)]}
for name, pos in pos_sets.items():
    for k in range(20, 70):
        ok = (XF.idct(coefs([(tuple(neg), -k), (tuple(pos), k)] if pos else [(tuple(neg), -k)])) == R).all(axis=(1, 2))
        if ok.all():
            print('(0,7)(7,0) -%d and %s +%d: every block exact' % (k, name, k))
    best = max(range(20, 70), key=lambda k: (XF.idct(coefs([(tuple(neg), -k), (tuple(pos), k)] if pos else [(tuple(neg), -k)])) == R).all(axis=(1, 2)).sum())
    n = (XF.idct(coefs([(tuple(neg), -best), (tuple(pos), best)] if pos else [(tuple(neg), -best)])) == R).all(axis=(1, 2)).sum()
    print('  %-18s best %d: %d exact' % (name, best, n))
