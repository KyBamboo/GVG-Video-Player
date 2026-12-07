# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 flat neighbourhoods, the lone DC levels: block 0 flat at V (every level of DC table 2 from -128 to 128),
block 1 final levels -1, 0, 1: its values per V; then per V the quantised prediction p with
((L + p) m + 4) >> 3 = value for all three levels (m the DC step q), and p against V.

  python x8_flat2.py Q      writes data/x8_flat_qQ.json"""
import sys, os, json
import x8w as W
import x8_flat as FL

q = int(sys.argv[1])
W.setsize(32, 16)
rows = []
for L0 in range(-128, 129):
    if abs(L0) <= 1:
        continue
    b0 = '0' + '010' + FL.dc(L0)
    f0 = W.frame(b0, q)
    V = int(f0[0][0, 0])
    vals = []
    for L1 in (-1, 0, 1):
        f = W.frame(b0 + '010' + FL.dc(L1), q)
        blk = f[0][:8, 8:16]
        vals.append(int(blk[0, 0]) if (blk == blk[0, 0]).all() else None)
    ps = [p for p in range(-10, 300) if all(v is None or ((L + p) * q + 4) >> 3 == v for L, v in zip((-1, 0, 1), vals))]
    rows.append((V, vals, ps))
seen = {}
for V, vals, ps in rows:
    seen.setdefault(V, (vals, ps))
print('q %d: V -> values (-1, 0, 1), p:' % q)
print(' '.join('%d:%s' % (V, ps[0] if len(ps) == 1 else ps) for V, (vals, ps) in sorted(seen.items())))
json.dump(sorted((V, vals, ps) for V, (vals, ps) in seen.items()), open(os.path.join(W.L.DATA, 'x8_flat_q%d.json' % q), 'w'))
