# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The trailer after an MPEG-4 v3 key frame's macroblocks: a frame rate (5), a bit rate (11) and a rounding flag, as
WMV 7 has them in its header. Key frames from m3key.Model3 end with it (flag set) and exactly 9 to 24 bits after the
macroblocks; P frames from m3p.PModel3 follow with rounding 0, 1, 0. Windows alternates the rounding so when 17 bits
or more are left, and reads nothing from fewer.

    py -3.11 trailer.py
"""
import random
import numpy as np
import m3lib as M3, m3key as K3, m3p as P3
import w7lab as K
res = {}
for seed in range(40):
    rng = random.Random(seed)
    mbw, mbh = 3, 2
    q0 = rng.randrange(2, 20)
    im = K3.Model3(mbw, mbh, q0, rng, acpred_odds=0.3, coded_odds=0.8, max_codes=6)
    body = M3.i_header(q=q0, slice_code=23, rl=im.rl, rl_chroma=im.rl_chroma, dc=im.dct) + im.frame_bits()
    for short in (False, True):
        extra = (-(len(body) + 17)) % 8
        r = 17 + extra - (8 if short and extra < 8 else 0)  # short: one byte less, so the flag sits past the end
        trailer = ('11001' + format(600, '011b') + '1' + '0' * extra)[:r] if r >= 0 else ''
        units = [K.L.to_bytes(body + trailer)]
        want = [im.planes]
        prev = im.planes
        r2 = random.Random(seed + 1000)
        for j in range(3):
            q = r2.randrange(2, 20)
            pm = P3.PModel3(prev, mbw, mbh, q, r2, j & 1, rl=0, mv_table=0, use_skip=0, odds=(0, 1, 0), coded_odds=0.3, vrange=12)
            units.append(K.L.to_bytes(M3.p_header(q=q, skip=0, rl=0, dc=pm.dc_table, mv=0) + pm.frame_bits()))
            want.append(pm.planes); prev = pm.planes
        fr, _, _ = M3.decode(units, 16 * mbw, 16 * mbh)
        alt = all(all(np.array_equal(f[i].astype(int), w[i]) for i in range(3)) for f, w in zip(fr, want))
        res.setdefault(r, []).append(alt)
for r in sorted(res): print('bits left %2d: rounding alternated in %d of %d' % (r, sum(res[r]), len(res[r])))
