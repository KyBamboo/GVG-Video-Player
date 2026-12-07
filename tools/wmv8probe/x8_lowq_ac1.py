# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: does block 0 take AC codes? An AC-follows DC code (low-q table 0, level 5), three
table bits, the table's last run 0 level 1 code and a sign, from each set (low-q and q 13 block-0 sets): refused or
not, and the coefficient read back (x8w.sparse with any magnitude) when not.

  python x8_lowq_ac1.py
"""
import os, json
import numpy as np
import x8w as W

W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
TAB = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
acdc = {r[2]: r[0] for r in LQ['0'] if r[1] == 'ac' and r[2] is not None}
W.FREE[0] = True
for q in (1, 2, 3, 4, 5, 6):
    row = []
    for s in ('lq_b0', 'hq_b0'):
        for t in range(8):
            code = [c for c in TAB['ac'][s][str(t)]['codes'] if c[1] and c[2] == 0 and c[3] == 1][0][0]
            bits = '0' + '000' + acdc[5] + W.ub(t, 3) + code + '0'
            f = W.frame(bits, q)
            if f is None:
                row.append('%s%d:refused' % (s[0], t))
                continue
            c = W.sparse(f, q, 0)
            row.append('%s%d:%s' % (s[0], t, sorted(c.items()) if c else '?'))
    print('q %d: %s' % (q, ' '.join(row)), flush=True)
