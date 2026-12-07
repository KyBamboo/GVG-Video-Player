# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An inter macroblock with residual in the encoder's predicted frame: frame 1 is frame 0 (smooth random texture)
with macroblock (2, 1) displaced by one pixel to the left (vector (2, 0)) and DELTA added to one block of it. Prints
the macroblock's bits split around the vector code (the header's table): code | vector | blocks.

  python p_inter_mb.py [DELTA] [KBPS]
"""
import json, os, sys
import numpy as np
import w8lib as L

delta = int(sys.argv[1]) if len(sys.argv) > 1 else 6
kbps = int(sys.argv[2]) if len(sys.argv) > 2 else 40
MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
w, h = 96, 64
rng = np.random.default_rng(7)
base = rng.integers(30, 226, (h + 32, w + 32)).astype(int)
for _ in range(3):
    base = (base + np.roll(base, 1, 0) + np.roll(base, 1, 1) + np.roll(base, (1, 1), (0, 1))) // 4
f0 = base[16:16 + h, 16:16 + w].astype(np.uint8)
for blk in range(6):
    f1 = f0.astype(int).copy()
    u = np.full((h // 2, w // 2), 128)
    v = np.full((h // 2, w // 2), 128)
    f1[16:32, 32:48] = base[16 + 16:16 + 32, 16 + 33:16 + 49]
    u1, v1 = u.copy(), v.copy()
    if blk < 4:
        y0, x0 = 16 + (blk >> 1) * 8, 32 + (blk & 1) * 8
        f1[y0:y0 + 8, x0:x0 + 8] += delta
    else:
        (u1 if blk == 4 else v1)[8:16, 16:24] += delta
    frames = f0.tobytes() + u.astype(np.uint8).tobytes() + v.astype(np.uint8).tobytes()
    frames += np.clip(f1, 0, 255).astype(np.uint8).tobytes() + u1.astype(np.uint8).tobytes() + v1.astype(np.uint8).tobytes()
    units, keys, times, priv = L.encode('WMV1', frames, w, h, kbps)
    bits = L.bits_of(units[1])
    r = L.Reader(bits)
    hdr = dict(type=r.u(2), q=r.u(5), skip=r.u(1))
    if kbps > 50:
        hdr['per_mb'] = r.u(1)
    if kbps <= 50 or not hdr['per_mb']:
        vv = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
        r.pos += 1 if vv == 0 else 2
        hdr['rl'] = vv
    hdr['dc'], hdr['mv'] = r.u(1), r.u(1)
    rest = bits[r.pos:]
    k = 1 * (w // 16) + 2
    mvc = next(c for c, val in MV[str(hdr['mv'])]['codes'].items() if val == [2, 0])
    if hdr['skip'] and rest[:k] == '1' * k and rest[k] == '0':
        body = rest[k + 1:]
        n_after = (w // 16) * (h // 16) - k - 1
        body = body[:len(body.rstrip('0')) - n_after]
        i = body.find(mvc)
        print('block %d %s: %s | %s | %s' % (blk, hdr, body[:i], mvc, body[i + len(mvc):]))
    else:
        print('block %d %s: not one coded macroblock: %s' % (blk, hdr, rest[:70]))
