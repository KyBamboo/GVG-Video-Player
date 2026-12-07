# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The encoder's WMV 7 predicted frames: the first bits of each, read as the hypothesised header (type 2 bits, 1 a
predicted frame; quantiser 5; skip codes in use 1; above 50 kbit/s a per-macroblock selector flag, else (or when it
is 0) the table selector 0/10/11; DC table 1; vector table 1), for a still picture and for pictures moving by
(dx, dy) a frame.

  python p_survey.py
"""
import numpy as np
import w8lib as L

w, h = 64, 48


def moving(dx, dy, n=4):
    rng = np.random.default_rng(3)
    big = rng.integers(40, 216, (h + 64, w + 64)).astype(np.uint8)
    big = (big.astype(int) + np.roll(big, 1, 0) + np.roll(big, 1, 1) + np.roll(big, (1, 1), (0, 1))) // 4
    out = b''
    for t in range(n):
        y = big[32 + t * dy:32 + t * dy + h, 32 + t * dx:32 + t * dx + w].astype(np.uint8)
        out += y.tobytes() + bytes([128]) * (2 * (w // 2) * (h // 2))
    return out


for name, frames in (('still', moving(0, 0)), ('right 1', moving(1, 0)), ('down 2', moving(0, 2)),
                     ('left 3 up 1', moving(-3, -1))):
    for kbps in (40, 300):
        units, keys, times, priv = L.encode('WMV1', frames, w, h, kbps)
        for k, u in enumerate(units[1:3], 1):
            r = L.Reader(L.bits_of(u))
            hdr = dict(type=r.u(2), q=r.u(5), skip=r.u(1))
            if kbps > 50:
                hdr['per_mb'] = r.u(1)
            if kbps <= 50 or not hdr.get('per_mb'):
                v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
                r.pos += 1 if v == 0 else 2
                hdr['rl'] = v
            hdr['dc'], hdr['mv'] = r.u(1), r.u(1)
            print('%-12s %4d kbps frame %d (%3d bytes): %s; next %s' % (name, kbps, k, len(u), hdr, r.bits[r.pos:r.pos + 40]))
