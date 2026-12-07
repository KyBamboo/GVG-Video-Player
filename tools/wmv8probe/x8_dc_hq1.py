# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables from quantiser 13: is any of them one of the eight below 13 (data/x8_dc_lq_full.json)? Final
codes of a low-q table given in block 0 under each high-q table choice; the block's value against 128 +
((q L + 4) >> 3) and whether block 1 (all 1s after) stays as it is with no code before.

  python x8_dc_hq1.py Q
"""
import sys, os, json, random
import x8w as W

q = int(sys.argv[1]) if len(sys.argv) > 1 else 13
W.setsize(32, 16)
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
rng = random.Random(1)
for tl in sorted(LQ, key=int):
    fin = [r for r in LQ[tl] if r[1] == 'final' and r[2] is not None and 3 <= abs(r[2]) <= 70]
    picks = rng.sample(fin, 6)
    row = []
    for th in range(8):
        hits = 0
        for bits, k, lv in picks:
            f = W.frame('0' + W.ub(th, 3) + bits, q)
            if f is not None and W.value(f, 0) == 128 + ((q * lv + 4) >> 3):
                hits += 1
        row.append(hits)
    print('low-q table %s codes under high-q tables 0-7: %s of 6 give the level' % (tl, row), flush=True)
