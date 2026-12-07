# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantisers 1-5: AC escapes. Block 0 = final-less DC (AC-follows level 5, refinement 0: L' = 10) + table 0
bits + lq_b0 table 0's 4-bit escape + level field (value + 1) + run 0 + last 1 + bits B, read exactly as a DC and one
coefficient at (1, 0); and the same for a plain code of level 2 and 3 (refinement, sign).

  python x8_lowq_esc.py Q
"""
import sys, os, json
import numpy as np
import x8w as W
import x8_lowq_ac4 as A

q = int(sys.argv[1]) if len(sys.argv) > 1 else 5
t0 = A.TAB['ac']['lq_b0']['0']
for lvf in (1, 2, 3, 6):
    for B in ('0', '1', '00', '01', '10', '11'):
        bits = '0' + '000' + A.acdc[5] + '0' + '000' + t0['esc4'] + W.ub(lvf - 1, 4) + '000000' + '1' + B
        f = W.frame(bits, q)
        r = None if f is None else A.read(f, (1, 0))
        print('escape level field %d then %-2s: %s' % (lvf, B, 'refused' if f is None else r[:3]), flush=True)
for lv in (2, 3):
    code = [c for c in t0['codes'] if c[1] and c[2] == 0 and c[3] == lv][0][0]
    for B in ('00', '01', '10', '11'):
        f = W.frame('0' + '000' + A.acdc[5] + '0' + '000' + code + B, q)
        r = None if f is None else A.read(f, (1, 0))
        print('code level %d then %s: %s' % (lv, B, 'refused' if f is None else r[:3]), flush=True)
