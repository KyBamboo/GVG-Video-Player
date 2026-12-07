# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5, first look: block 0's final DC codes (low-q tables, data/x8_dc_lq_full.json) at each
q: the flat value Windows gives against the level, and whether block 1 (all 1s after) is as it is at q 6.

  python x8_lowq1.py [TABLE]
"""
import sys, os, json
import x8w as W

t = sys.argv[1] if len(sys.argv) > 1 else '0'
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
fin = sorted([r for r in LQ[t] if r[1] == 'final' and r[2] is not None and abs(r[2]) <= 40], key=lambda r: r[2])
pick = [r for r in fin if r[2] in (-40, -17, -9, -5, -3, -2, -1, 0, 1, 2, 3, 4, 5, 8, 9, 16, 17, 33, 40)]
for q in (1, 2, 3, 4, 5, 6):
    out = []
    for bits, k, lv in pick:
        f = W.frame('0' + W.ub(int(t), 3) + bits, q)
        out.append('%d:%s' % (lv, '-' if f is None else W.value(f, 0)))
    print('q %d: %s' % (q, ' '.join(out)), flush=True)
