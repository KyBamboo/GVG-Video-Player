# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""What Windows' decoder gives back for a frame broken partway: an invalid code in macroblock k."""
import numpy as np
import t01_flat as t
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode


def frame(v, by, bu, bv, break_at=None, junk='000000000000'):
    b = vos_vo_vol(v)
    vop_header(v, 'I', 0, 2, b=b)
    mw, mh = v.w // 16, v.h // 16
    planes = [by, bu, bv]

    def level(p, y, x):
        return 128 if y < 0 or x < 0 else planes[p][y, x]

    n = 0
    for my in range(mh):
        for mx in range(mw):
            if n == break_at:
                b.code(junk)  # an invalid mcbpc (stuffing is 0000 0000 1)
            n += 1
            b.code('1')
            b.put(0, 1)
            b.code('0011')
            for k in range(6):
                p, y, x = (0, 2 * my + k // 2, 2 * mx + k % 2) if k < 4 else (k - 3, my, mx)
                fa, fb, fc = level(p, y, x - 1), level(p, y - 1, x - 1), level(p, y - 1, x)
                t.put_dc(b, int(planes[p][y, x]) - int(fc if abs(fa - fb) < abs(fb - fc) else fa), k >= 4)
    b.stuff()
    return b.bytes()


v = Vol()
rng = np.random.default_rng(4)
by = rng.integers(16, 236, (18, 22))
bu = rng.integers(16, 241, (9, 11))
bv = rng.integers(16, 241, (9, 11))
want = np.kron(by, np.ones((8, 8), int))
for brk in (None, 0, 50, 300):
    f, times, fails, size = decode([frame(v, by, bu, bv, brk)], 176, 144)
    if not f:
        print('break at %s: no frame, %d failures' % (brk, fails))
        continue
    y = f[0][0].astype(int)
    blocks_ok = (np.abs(y - want).reshape(18, 8, 22, 8).max(axis=(1, 3)) == 0)
    mbs_ok = blocks_ok.reshape(9, 2, 11, 2).all(axis=(1, 3)).flatten()
    first_bad = int(np.argmin(mbs_ok)) if not mbs_ok.all() else None
    print('break at %s: %d frames, %d failures, MBs right %d of 99, first wrong %s, mean Y %.1f, zeros %d' %
          (brk, len(f), fails, mbs_ok.sum(), first_bad, y.mean(), int((y == 0).sum())))
