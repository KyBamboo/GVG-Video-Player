# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's loop filter across vertical edges alone: key frames 256x32 whose luma block columns alternate between a
background level and test levels (every row the same, so horizontal edges see no step), chroma flat. For each
quantiser and step, the four pixels each side of each edge before (the model, unfiltered) and after (Windows).
Odd test columns have an internal edge on their left and a macroblock edge on their right; even ones the reverse.

  python lf_sweep.py      writes data/lf_sweep.json: [q, edge x, mb edge?, 8 pixels before, 8 after]
"""
import json, os
import numpy as np
import w8lib as L, w7model as M
import lf_probe as P

out = []
for q in range(1, 32):
    s = M.dc_scale(q)
    L0 = (128 * 8) // s
    steps = [d for d in range(-60, 61) if d and 0 <= ((L0 + d) * s + 4) >> 3 <= 255]
    for parity in (1, 0):
        for start in range(0, len(steps), 16):
            chunk = steps[start:start + 16]
            Y = np.full((4, 32), L0)
            cols = [c for c in range(32) if c % 2 == parity][:len(chunk)]
            for c, d in zip(cols, chunk):
                Y[:, c] = L0 + d
            C = np.full((2, 16), L0)
            f = P.picture((Y, C, C.copy()), q, w=256, h=32)
            g = P.picture((Y, C, C.copy()), q, loop=0, w=256, h=32)
            for c in cols:
                for x in (8 * c, 8 * c + 8):
                    if 4 <= x <= 252:
                        out.append([q, x, x % 16 == 0, g[0][12, x - 4:x + 4].astype(int).tolist(),
                                    f[0][12, x - 4:x + 4].astype(int).tolist()])
json.dump(out, open(os.path.join(L.DATA, 'lf_sweep.json'), 'w'))
print('%d edges' % len(out))
for q in (8,):
    for r in out:
        if r[0] == q and r[3][3] == 128:
            print(r)
