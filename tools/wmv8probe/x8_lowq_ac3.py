# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: block 0 = AC-follows DC (level L) + X + table 0 bits + lq_b0 table 0's last run 0 level
1 code + sign S, for X in '', '0', '1', '00', '01', '10', '11' and both signs: refused or the coefficients read back.

  python x8_lowq_ac3.py Q
"""
import sys, os, json
import x8w as W

q = int(sys.argv[1]) if len(sys.argv) > 1 else 5
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
TAB = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
acdc = {r[2]: r[0] for r in LQ['0'] if r[1] == 'ac' and r[2] is not None}
code = [c for c in TAB['ac']['lq_b0']['0']['codes'] if c[1] and c[2] == 0 and c[3] == 1][0][0]
W.FREE[0] = True
for L in (5, -5, 2, 9):
    for X in ('', '0', '1', '00', '01', '10', '11'):
        out = []
        for S in '01':
            bits = '0' + '000' + acdc[L] + X + '000' + code + S
            f = W.frame(bits, q)
            c = None if f is None else W.sparse(f, q, 0)
            out.append('S%s:%s' % (S, 'refused' if f is None else (sorted(c.items()) if c else '?')))
        print('L %3d X %-3s %s' % (L, X, '  '.join(out)), flush=True)
