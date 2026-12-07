# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""One macroblock moved: frame 1 is frame 0 (a smooth random texture) but macroblock (2, 1) takes frame 0's content
displaced by (dx, dy) whole pixels. With skip codes the encoder should skip all else and code that macroblock as
inter, vector (2 dx, 2 dy) in half pixels, no residual. Prints its bits (between the skip bits), per displacement.

  python p_one_mb.py
"""
import numpy as np
import w8lib as L

w, h = 96, 64
rng = np.random.default_rng(7)
base = rng.integers(30, 226, (h + 32, w + 32)).astype(int)
for _ in range(3):
    base = (base + np.roll(base, 1, 0) + np.roll(base, 1, 1) + np.roll(base, (1, 1), (0, 1))) // 4
f0 = base[16:16 + h, 16:16 + w].astype(np.uint8)
chroma = bytes([128]) * (2 * (w // 2) * (h // 2))
mbx, mby = 2, 1
k = mby * (w // 16) + mbx
out = {}
for dx, dy in ((0, 0), (1, 0), (2, 0), (0, 1), (-1, 0), (0, -1), (1, 1), (3, -2), (5, 0), (-4, 3)):
    f1 = f0.copy()
    f1[mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16] = base[16 + mby * 16 + dy:16 + mby * 16 + 16 + dy,
                                                              16 + mbx * 16 + dx:16 + mbx * 16 + 16 + dx]
    units, keys, times, priv = L.encode('WMV1', f0.tobytes() + chroma + f1.tobytes() + chroma, w, h, 2000)
    bits = L.bits_of(units[1])
    r = L.Reader(bits)
    hdr = dict(type=r.u(2), q=r.u(5), skip=r.u(1), per_mb=r.u(1))
    if not hdr['per_mb']:
        v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
        r.pos += 1 if v == 0 else 2
        hdr['rl'] = v
    hdr['dc'], hdr['mv'] = r.u(1), r.u(1)
    rest = bits[r.pos:]
    if hdr['skip'] and rest[:k] == '1' * k and rest[k] == '0':
        body = rest[k + 1:]
        n_after = (w // 16) * (h // 16) - k - 1
        cut = len(body.rstrip('0')) - n_after  # the trailing skip bits, then zero padding
        print('(%2d, %2d) %s: macroblock bits %s' % (dx, dy, hdr, body[:cut]))
    else:
        print('(%2d, %2d) %s: not one coded macroblock: %s' % (dx, dy, hdr, rest[:80]))
