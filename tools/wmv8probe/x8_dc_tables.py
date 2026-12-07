# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the DC codes (x8walk.walk_dc2: final and AC-follows halves, classes with extra bits and a sign) of the
eight tables block 0's three bits choose, at a quantiser below 13 (8) and from 13 (20); and block 1's (its own
three bits, after block 0's table 7 and code 1) for every table, to see whether it chooses from the same eight.

  python x8_dc_tables.py      writes data/x8_dc.json
"""
import json, os, time
import w8lib as L
import x8walk as XW

out = {}
t0 = time.time()
for q in (8, 20):
    for t in range(8):
        cl, left = XW.walk_dc2('1' + L.ub(t, 3), q)
        out['q%d block0 t%d' % (q, t)] = dict(codes=cl, left=left)
        print('q %d block 0 table %d: %d codes (%d final), kraft %.4f, %d left (%.0f s)' % (
            q, t, len(cl), sum(1 for c in cl if c[1] == 'final'), sum(2.0 ** -len(c[0]) for c in cl), len(left),
            time.time() - t0), flush=True)
    for t in range(8):
        cl, left = XW.walk_dc2('1' + '111' + '1' + L.ub(t, 3), q, blk=1)
        out['q%d block1 t%d' % (q, t)] = dict(codes=cl, left=left)
        a = sorted((c[0], c[1], c[2]) for c in cl)
        b = sorted((c[0], c[1], c[2]) for c in out['q%d block0 t%d' % (q, t)]['codes'])
        print('q %d block 1 table %d: %d codes, the same as block 0\'s table %d: %s' % (q, t, len(cl), t, a == b), flush=True)
json.dump(out, open(os.path.join(L.DATA, 'x8_dc.json'), 'w'), indent=1)
