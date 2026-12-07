# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The five header bits after the skip map (every switch off, p8_header.py): each set to 1 alone, with the vector
written from WMV 7's table 1; where Windows reads the vector right, that bit selects the vector table. Then each
bit set alone with table 0 (which bits change nothing for an inter macroblock without coefficients)."""
import json, os
import w8lib as L, w8p

MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MVC = {t: {tuple(v): c for c, v in MV[str(t)]['codes'].items()} for t in (0, 1)}

ref = w8p.Ref8(6, 5, seed=2)
mbx, mby = 2, 2
k = mby * 6 + mbx
head = '1' + L.ub(6, 5) + ref.skip_cols({(mbx, mby)})
for t in (1, 0):
    for i in range(5):
        rest = ''.join('1' if j == i else '0' for j in range(5))
        got = [ref.vector_of(ref.pf(head + rest + '01' + MVC[t][v]), k) for v in ((4, 2), (-6, 3))]
        print('table %d, bit %d set: %s' % (t, i, got))
