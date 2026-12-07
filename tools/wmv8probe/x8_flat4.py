# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the left column's flat prediction. 32x16, q 8: row 0's four blocks flat (DC only, each its own level
against the one before), block (1, 0) final level 0: its value P against the top row's values."""
import random
import numpy as np
import x8w as W
import x8_flat as FL

q = 8
W.setsize(32, 16)
rng = random.Random(1)
rows = []
for trial in range(40):
    Ls = [rng.choice([-20, -9, -4, 3, 6, 15, 30]) for _ in range(4)]
    bits = '0' + '010' + FL.dc(Ls[0]) + '010' + FL.dc(Ls[1]) + FL.dc(Ls[2]) + FL.dc(Ls[3])
    f0 = W.frame(bits, q)
    if f0 is None or not W.ends_at(bits, len(bits), q, 3):
        continue
    V = [int(f0[0][0, x]) for x in (0, 8, 16, 24)]
    b = bits + '1011'
    f = W.frame(b, q)
    if f is None or not W.ends_at(b, len(b), q, 4):
        rows.append((V, '?'))
        continue
    blk = f[0][8:16, 0:8]
    rows.append((V, int(blk[0, 0]) if (blk == blk[0, 0]).all() else 'tex'))
for V, P in rows:
    print('top row blocks %s -> block (1,0) %s' % (V, P))
