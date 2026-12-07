# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where do the two transforms that match Windows so far (the MPEG-2 reference and the even/odd split, rows first)
differ? Random coefficient blocks as WMV 7 key frames make them (DC level times its scale, AC 2 q level + ((q - 1)
| 1)), with levels up to LMAX at up to N positions."""
import random, sys
import numpy as np
import idct_fit as F
import w7model as M

rng = random.Random(3)
lmax = int(sys.argv[1]) if len(sys.argv) > 1 else 40
found = 0
for t in range(200000):
    q = rng.randrange(1, 32)
    c = np.zeros((8, 8), dtype=np.int64)
    c[0, 0] = rng.randrange(0, 200) * M.dc_scale(q)
    for _ in range(rng.randrange(1, 12)):
        v, u = rng.randrange(8), rng.randrange(8)
        if u or v:
            c[v, u] = M.dequant_ac(rng.choice([-1, 1]) * rng.randrange(1, lmax + 1), q)
    a = np.clip(F.mpeg2_ref(c), 0, 255)
    b = np.clip(F.evenodd(c, True), 0, 255)
    if (a != b).any():
        found += 1
        if found <= 5:
            print('q %d: differ at %d samples; nonzero coefficients %s' % (
                q, int((a != b).sum()), {(int(v), int(u)): int(c[v, u]) for v, u in zip(*np.nonzero(c))}))
print('%d of 200000 random blocks differ' % found)
