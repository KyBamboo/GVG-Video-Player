# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The encoder's predicted frame of a periodic texture moving by (dx, dy) whole pixels a frame: interior macroblocks
should all code the same vector with no residual, so their bits repeat. Prints the header and the longest repeating
unit found in the macroblock bits.

  python p_repeat.py DX DY [KBPS]
"""
import sys
import numpy as np
import w8lib as L

dx, dy = int(sys.argv[1]), int(sys.argv[2])
kbps = int(sys.argv[3]) if len(sys.argv) > 3 else 2000
w, h = 128, 96
rng = np.random.default_rng(4)
tile = rng.integers(30, 226, (16, 16))
tile = (tile + np.roll(tile, 1, 0) + np.roll(tile, 1, 1) + np.roll(tile, (1, 1), (0, 1))) // 4
field = np.tile(tile, (h // 16 + 4, w // 16 + 4)).astype(np.uint8)
frames = b''
for t in range(3):
    y = field[16 + t * dy:16 + t * dy + h, 16 + t * dx:16 + t * dx + w]
    frames += y.tobytes() + bytes([128]) * (2 * (w // 2) * (h // 2))
units, keys, times, priv = L.encode('WMV1', frames, w, h, kbps)
bits = L.bits_of(units[1])
r = L.Reader(bits)
hdr = dict(type=r.u(2), q=r.u(5), skip=r.u(1))
if kbps > 50:
    hdr['per_mb'] = r.u(1)
if kbps <= 50 or not hdr.get('per_mb'):
    v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
    r.pos += 1 if v == 0 else 2
    hdr['rl'] = v
hdr['dc'], hdr['mv'] = r.u(1), r.u(1)
rest = bits[r.pos:]
print('frame 1: %d bytes, %s; %d macroblock bits for %d macroblocks' % (len(units[1]), hdr, len(rest), (w // 16) * (h // 16)))
best = None
for p in range(2, 40):
    for start in range(0, 200):
        run = 0
        while start + (run + 2) * p <= len(rest) and rest[start + run * p:start + (run + 1) * p] == rest[start:start + p]:
            run += 1
        if run >= 4 and (best is None or run * p > best[2] * best[1]):
            best = (start, p, run)
if best:
    s, p, n = best
    print('unit %s (%d bits) repeats %d times from bit %d; before it: %s' % (rest[s:s + p], p, n, s, rest[:s]))
