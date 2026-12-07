# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 at quantiser 1: a block whose edge range is 2 (both 'flat', range < 3, and 'reads a code', range >= 2q).
Block 0 = AC-follows DC + one coefficient chosen so its right column spans 2; block 1 (top row, its left column that
one) written with no orientation code or with one (table 00, each symbol), then a final DC level; Windows' block 1
against x8model's decode under each reading.

  python x8_q1_range2.py
"""
import os, json, itertools
import numpy as np
import x8lab as X
import x8model as M
import x8w as W

q = 1
LQ = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq_full.json')))
TAB = json.load(open(os.path.join(W.L.DATA, 'x8_tables.json')))
acdc = {r[2]: r[0] for r in LQ['0'] if r[1] == 'ac' and r[2] is not None}
fin = {r[2]: r[0] for r in LQ['0'] if r[1] == 'final' and r[2] is not None}
t0 = TAB['ac']['lq_b0']['0']
w, h = 32, 16


def model(bits, flat_code):
    M.HYP['flat_code'] = flat_code
    m = M.X8Model(w, h, q, bits=bits)
    try:
        m.run()
    except Exception:
        pass
    return m


found = None
for (run, lv), R in itertools.product([(r, l) for r in range(0, 6) for l in (1, 2, 3)], '01'):
    cs = [c for c in t0['codes'] if c[1] and c[2] == run and c[3] == lv]
    if not cs:
        continue
    b0 = '0' + '000' + acdc[3] + '0' + '000' + cs[0][0] + R + '0'
    f = X.frame(b0, q, w, h)
    if f is None:
        continue
    col = f[0][:8, 7].astype(int)
    if np.ptp(col) == 2:
        found = b0
        print('block 0: run %d level %d refinement %s, right column %s' % (run, lv, R, col.tolist()))
        break
assert found
for L1 in (5, -7, 0, 1):
    for name, mid, fc in [('no code', '', None)] + [('code sym %d' % s, '00' + c, 'use') for s, c in enumerate(TAB['orient']['lq']['00'])][:6]:
        bits = found + mid + fin[L1] + '0'
        f = X.frame(bits, q, w, h)
        if f is None:
            print('L1 %3d %-11s refused' % (L1, name))
            continue
        win = f[0][:8, 8:16].astype(int)
        m = model(bits, fc)
        mine = m.Y[:8, 8:16]
        same0 = np.array_equal(f[0][:8, :8], m.Y[:8, :8])
        good = []
        if fc:
            for k in range(12):
                M.HYP['force'] = {(0, 1): k}
                mk = model(bits, fc)
                if np.array_equal(mk.Y[:8, 8:16], win):
                    good.append(k)
            M.HYP['force'] = {}
        print('L1 %3d %-11s block 0 same %s, block 1 same %s; textured predictions that give it %s; rows 0, 7: %s %s' % (
            L1, name, same0, np.array_equal(win, mine), good, win[0].tolist(), win[7].tolist()), flush=True)
