# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first AC codes, from the encoder: a 32x32 grey picture whose first 8x8 block alone has detail (one cosine).
Everything after the first macroblock should be the repeating zero macroblock, so the first macroblock's bits are
isolated; printed with the header read, for the split into pattern code, AC prediction bit, DC codes and AC codes.

  python ac_bootstrap.py [AMPLITUDE] [FREQ_X FREQ_Y]
"""
import math, sys
import w8lib as L, w7lab as K

amp = float(sys.argv[1]) if len(sys.argv) > 1 else 20
fx, fy = (int(sys.argv[2]), int(sys.argv[3])) if len(sys.argv) > 3 else (1, 0)
w = h = 32
y = bytearray([128] * (w * h))
for r in range(8):
    for c in range(8):
        y[r * w + c] = max(0, min(255, int(round(128 + amp * math.cos((2 * c + 1) * fx * math.pi / 16) *
                                                 math.cos((2 * r + 1) * fy * math.pi / 16)))))
frame = bytes(y) + bytes([128]) * (2 * 16 * 16)
for kbps in (40, 2000):
    units, keys, times, priv = L.encode('WMV1', frame * 2, w, h, kbps)
    bits = L.bits_of(units[0])
    r = L.Reader(bits)
    hdr = dict(type=r.u(2), q=r.u(5), slice=r.u(5), fps=r.u(5), kbit=r.u(11), flip=r.u(1))
    if hdr['kbit'] > 50:
        hdr['per_mb_rl'] = r.u(1)
    if hdr['kbit'] <= 50 or not hdr['per_mb_rl']:
        for k in ('rl_chroma', 'rl'):
            hdr[k] = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
            r.pos += 1 if hdr[k] == 0 else 2
    hdr['dc'] = r.u(1)
    rest = bits[r.pos:]
    z = '1' + '0' + ('1' * 4 + '00' * 2 if hdr['dc'] == 0 else '?')
    tail = z * 3
    cut = rest.rfind(tail)
    print('%d kbps: %s' % (kbps, hdr))
    print('  after the header %d bits; three zero macroblocks found at %d; first macroblock: %s' % (
        len(rest), cut, rest[:cut] if cut >= 0 else rest[:80]))
    fr, fails = L.decode('WMV1', w, h, priv, units[:1])
    blk = fr[0][0][:8, :8]
    print('  Windows: first block row 0', list(int(v) for v in blk[0]), 'column 0', list(int(v) for v in blk[:, 0]))
