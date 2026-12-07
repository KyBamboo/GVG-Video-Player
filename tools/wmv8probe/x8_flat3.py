# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 near-flat neighbourhoods: block 0 = DC plus one small coefficient (an escape at a chosen run) so its right
column varies by 1-2; block 1 (top row) final level 0 at q 8: its flat value is the predicted P. P against the left
column's sum: which rounding of which sum."""
import itertools
import numpy as np
import x8w as W

q = 6
W.setsize(32, 16)
E6 = '111101111'
rows = []
for dcL, dcs in (('001', '0'), ('001', '1'), ('010', '0'), ('0001', '0'), ('0110', '1')):
    for run in range(0, 63):
        for lv in (0, 1):
            for s in '01':
                b0 = '0' + '010' + dcL + dcs + '110' + E6 + W.ub(lv, 4) + W.ub(run, 6) + '1' + s
                f0 = W.frame(b0, q)
                if f0 is None:
                    continue
                Lc = f0[0][:8, 7].astype(int)
                if not 1 <= Lc.max() - Lc.min() <= 2:
                    continue
                b = b0 + '1011'
                f = W.frame(b, q)
                if f is None or not W.ends_at(b, len(b), q, 1):
                    continue
                blk = f[0][:8, 8:16]
                if not (blk == blk[0, 0]).all():
                    rows.append((Lc.tolist(), 'not flat'))
                    continue
                rows.append((Lc.tolist(), int(blk[0, 0])))
seen = {}
for Lc, P in rows:
    seen[tuple(Lc)] = P
print(len(seen), 'columns')
R = lambda P: ((((P * (65536 // q) + 4096) >> 13) * q + 4) >> 3)
cands = {
    '(sum8 + 4) >> 3': lambda L: (sum(L) + 4) >> 3,
    'sum8 >> 3': lambda L: sum(L) >> 3,
    '(sum8 x 2 + m x 8 ... ) 16 px with the fill': lambda L: (2 * sum(L) + 8 * ((sum(L) + 4) >> 3)) // 24,
    '(sum16 + 8) >> 4 (left + fill 8)': lambda L: (sum(L) + 8 * ((sum(L) + 4) >> 3) + 8) >> 4,
    '(sum17 + 9) * 6899 >> 17 (left + 9 fill)': lambda L: ((sum(L) + 9 * ((sum(L) + 4) >> 3) + 9) * 6899) >> 17,
}
for name, fn in cands.items():
    bad = [(L, P) for L, P in seen.items() if P != 'not flat' and R(fn(L)) != P]
    print('%-45s: %d of %d differ %s' % (name, len(bad), sum(1 for P in seen.values() if P != 'not flat'), bad[:3]))
print('not flat:', [L for L, P in seen.items() if P == 'not flat'][:5])
