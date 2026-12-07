# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: what follows an AC-follows DC code in block 0. Hypotheses: NB table bits (0-4) then a
table's last run 0 level 1 code and a sign, for each set and table; the ones whose block reads back as the DC and
one coefficient at (1, 0) or (0, 1), with that coefficient's magnitude.

  python x8_lowq_ac2.py Q
"""
import sys, os, json
import x8w as W

q = int(sys.argv[1]) if len(sys.argv) > 1 else 5
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
TAB = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
acdc = {r[2]: r[0] for r in LQ['0'] if r[1] == 'ac' and r[2] is not None}
W.FREE[0] = True
for s in ('lq_b0', 'lq_m0', 'hq_b0', 'hq_m0'):
    for t in range(8):
        code = [c for c in TAB['ac'][s][str(t)]['codes'] if c[1] and c[2] == 0 and c[3] == 1][0][0]
        for nb in range(0, 5):
            for v in range(2 ** nb):
                bits = '0' + '000' + acdc[5] + W.ub(v, nb) + code + '0'
                f = W.frame(bits, q)
                if f is None:
                    continue
                c = W.sparse(f, q, 0)
                if c and len(c) == 2 and ((1, 0) in c or (0, 1) in c):
                    print('%s table %d, %d bits %s: %s' % (s, t, nb, W.ub(v, nb), sorted(c.items())), flush=True)
