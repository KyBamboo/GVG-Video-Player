# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""An intra macroblock in the encoder's predicted frame: frame 1 is frame 0 (a smooth random texture) with macroblock
(2, 1) flat at luma 200 (chroma 128). Prints that macroblock's bits (between the skip bits) and where block 0's DC
code (for 200 against the default predictor) sits in them, at several bit rates and sizes.

  python p_intra_mb.py
"""
import json, os
import numpy as np
import w8lib as L, w7model as M

DC = json.load(open(os.path.join(L.DATA, 'dc_codes.json')))
for w, h, kbps in ((96, 64, 40), (96, 64, 2000), (320, 240, 40), (320, 240, 2000)):
    rng = np.random.default_rng(7)
    base = rng.integers(30, 226, (h, w)).astype(int)
    for _ in range(3):
        base = (base + np.roll(base, 1, 0) + np.roll(base, 1, 1) + np.roll(base, (1, 1), (0, 1))) // 4
    f0 = base.astype(np.uint8)
    f1 = f0.copy()
    f1[16:32, 32:48] = 200
    chroma = bytes([128]) * (2 * (w // 2) * (h // 2))
    units, keys, times, priv = L.encode('WMV1', f0.tobytes() + chroma + f1.tobytes() + chroma, w, h, kbps)
    bits = L.bits_of(units[1])
    r = L.Reader(bits)
    hdr = dict(type=r.u(2), q=r.u(5), skip=r.u(1))
    if kbps > 50:
        hdr['per_mb'] = r.u(1)
    if kbps <= 50 or not hdr['per_mb']:
        v = 0 if r.peek(1) == '0' else (1 if r.peek(2) == '10' else 2)
        r.pos += 1 if v == 0 else 2
        hdr['rl'] = v
    hdr['dc'], hdr['mv'] = r.u(1), r.u(1)
    rest = bits[r.pos:]
    k = 1 * (w // 16) + 2
    q = hdr['q']
    s = M.dc_scale(q)
    d = (200 * 8 + s // 2) // s - M.dc_pred0(q)
    codes = {v: c for c, v in DC['luma%d' % hdr['dc']]['codes'].items()}
    dcode = (codes[abs(d)] if abs(d) in codes else DC['luma%d' % hdr['dc']]['escape'] + L.ub(abs(d), 8)) + ('0' if d > 0 else '1')
    if hdr['skip'] and rest[:k] == '1' * k and rest[k] == '0':
        body = rest[k + 1:k + 120]
        print('%dx%d %d kbps %s: macroblock bits start %s; block 0 DC (%+d) code %s found at %d' % (
            w, h, kbps, hdr, body[:60], d, dcode, body.find(dcode + '111')))
    else:
        print('%dx%d %d kbps %s: not as expected: %s' % (w, h, kbps, hdr, rest[:60]))
