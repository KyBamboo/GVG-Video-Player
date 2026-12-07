# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The encoder's first macroblock when only luma block K (0-3) has detail (one cosine), split against the expected
layout (pattern code, AC prediction 0, DC zeros '1' with block K's AC after its DC, chroma '00' '00'), and the same
macroblock rebuilt by hand with luma table 0's 1010 0 in block K's place.

  python block_bootstrap.py K
"""
import math, sys
import numpy as np
import w8lib as L, w7lab as K

k = int(sys.argv[1]) if len(sys.argv) > 1 else 1
w = h = 32
y = np.full((h, w), 128, dtype=np.uint8)
oy, ox = (k // 2) * 8, (k % 2) * 8
for r in range(8):
    for c in range(8):
        y[oy + r, ox + c] = int(round(128 + 20 * math.cos((2 * c + 1) * math.pi / 16)))
frame = y.tobytes() + bytes([128]) * 512
units, keys, times, priv = L.encode('WMV1', frame * 2, w, h, 40)
bits = L.bits_of(units[0])
r = L.Reader(bits)
r.u(2)
q = r.u(5)
r.u(5 + 5 + 11 + 1)
sel = []
for _ in range(2):
    v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
    r.pos += 1 if v == 0 else 2
    sel.append(v)
dc = r.u(1)
rest = bits[r.pos:]
mb0 = rest[:rest.rfind(K.ZERO_MB * 3)]
print('block %d: q %d rl_chroma %d rl %d dc %d; first macroblock %s' % (k, q, sel[0], sel[1], dc, mb0))
before = '0' + '1' * (k + 1)
after = '1' * (3 - k) + '0000'
i = mb0.find(before, 1)
print('  candidate split: pattern %s | 0 | %s | AC %s | %s' % (mb0[:i], '1' * (k + 1), mb0[i + len(before):-len(after)],
                                                             mb0[-len(after):]))
