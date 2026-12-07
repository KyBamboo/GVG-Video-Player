# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the scan each orientation code gives block 5 (x8_pred5.py's context), read from an escape's run field
swept 0-62: codes of block 0's AC mode through table 6's escape, the others through the other mode's table 0
(chosen by three bits at its first use) and its escape. Frame bit 0 = 0."""
import sys, os, json, random
import numpy as np
import x8w as W
import x8_pred5 as P5

Q = 9
W.setsize(32, 16)
rng = random.Random(int(sys.argv[1]) if len(sys.argv) > 1 else 3)
ctx = None
while ctx is None:
    ctx = P5.build(rng, '0')
scans = {}
for k, oc in enumerate(P5.ORIENT00):
    base = ctx + oc + '1011'
    f = W.frame(base, Q)
    W.PRED[5] = f[0][8:16, 8:16].astype(int)
    if k < 5:
        acpre, esc = '', '111101111'
    else:
        acpre, esc = '000', '1111101101110'
    scan = [(0, 0)]
    for run in range(63):
        b = ctx + oc + '0000' + acpre + esc + W.ub(0, 4) + W.ub(run, 6) + '1' + '0'
        g = W.frame(b, Q)
        co = {p: v for p, v in (W.sparse(g, Q, 5) or {}).items() if p != (0, 0)} if g is not None else {}
        scan.append(list(co)[0] if len(co) == 1 else None)
    scans[k] = scan
    print('code %2d: %s' % (k, ' '.join('%d%d' % p if p else '??' for p in scan[1:24])), flush=True)
names = {}
for k, s in scans.items():
    key = tuple(s)
    names.setdefault(key, []).append(k)
print(len(names), 'distinct scans:', list(names.values()))
json.dump({str(k): [list(p) if p else None for p in s] for k, s in scans.items()}, open(os.path.join(W.L.DATA, 'x8_scans.json'), 'w'))
