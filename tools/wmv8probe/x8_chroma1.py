# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 chroma, first look (32x16, q 9, frame bit 0 = 0, luma blocks DC only): U0's AC (does it read three table
bits, from which set? which scan?) by its escape swept over runs; then U1 (left neighbour U0) with DC level 0
matched against the 12 formulas with the top row missing (filled with the left column's mean)."""
import sys, json, os, random
import numpy as np
import x8w as W
import x8_pred5_exact as X

Q = 9
W.setsize(32, 16)
LUMA6 = '0' + '010' + '1011' + '010' + '1011' + '1011' + '1011' + '1011' + '1011'   # blocks 0-5 flat (est 0: mode 0)
T = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
# chroma U0: its DC table bits, AC-follows level 0 ('0000' in table 2), then AC table bits + escape (4-bit level)
res = {}
for setname in ('lq_m0', 'lq_b0'):
    for t in ('0',):
        esc = T['ac'][setname][t]['esc4']
        place = []
        for run in range(0, 20):
            b = LUMA6 + '010' + '0000' + W.ub(int(t), 3) + esc + '0010' + W.ub(run, 6) + '1' + '0'
            f = W.frame(b, Q)
            if f is None or not W.ends_at(b, len(b), Q, 6):
                place.append(None)
                continue
            W.PRED[6] = 128
            co = {k: v for k, v in (W.sparse(f, Q, 6) or {}).items() if k != (0, 0)}
            place.append(list(co.items())[0] if len(co) == 1 else ('?', len(co)))
        print(setname, 'table', t, 'U0 escape runs 0-19 ->', place, flush=True)
