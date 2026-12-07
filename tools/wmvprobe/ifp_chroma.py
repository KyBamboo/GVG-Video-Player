# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The chroma vectors of field vectors in interlaced frame P pictures: a two-field-vector macroblock (the picture's
last, no coefficients) over a textured reference, random field vectors; for each field, every chroma field and vector
(quarter pels of that field) whose bilinear prediction is Windows' chroma lines, printed with the luma vector.

  python ifp_chroma.py [N]
"""
import sys
import numpy as np
import ifp as F, ifp_mode as Mo, ifp_mode2 as M

SEED = 101

def bilinear(plane, x, y, cx, cy, w, h, rnd=0):
    P = 20
    src = np.pad(plane.astype(np.int64), P, mode='edge')
    sx, sy = x + (cx >> 2) + P, y + (cy >> 2) + P
    fx, fy = (cx & 3) * 2, (cy & 3) * 2
    a = src[sy:sy + h + 1, sx:sx + w + 1]
    return ((8 - fx) * (8 - fy) * a[:h, :w] + fx * (8 - fy) * a[:h, 1:w + 1] + (8 - fx) * fy * a[1:h + 1, :w] + fx * fy * a[1:h + 1, 1:w + 1] + 32 - 4 * rnd) >> 6

def search(out_u, out_v, ref, b, x0c, y0c):
    """(parity, cx, cy) whose prediction of field b's chroma lines (8 x 4) matches."""
    found = []
    lines_u, lines_v = out_u[b::2], out_v[b::2]
    for par in (0, 1):
        fu, fv = ref[1][par::2], ref[2][par::2]
        fy0 = (y0c + b) >> 1
        for cy in range(-24, 25):
            for cx in range(-24, 25):
                if np.array_equal(bilinear(fu, x0c, fy0, cx, cy, 8, 4), lines_u) and np.array_equal(bilinear(fv, x0c, fy0, cx, cy, 8, 4), lines_v):
                    found.append((par, cx, cy))
    return found

if __name__ == '__main__':
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 12
    rng = np.random.default_rng(5)
    ref = F.setup(SEED)[2]
    M.HDR = dict(four=0, mbmodetab=0)
    x0c, y0c = Mo.LX * 8, Mo.LY * 8
    for _ in range(n):
        mvs = [(int(rng.integers(-12, 13)), int(rng.integers(-12, 13))) for _ in range(2)]
        mvs = [(x, y) if (x, y) != (0, 0) else (1, 1) for x, y in mvs]
        bits = '11' + '11' + M.mvb(mvs[0]) + M.mvb(mvs[1])
        f = F.p_frame(bits, seed=SEED, mx=Mo.LX, my=Mo.LY, four=0, mbmodetab=0)
        if F.broken(f):
            print(mvs, 'broken')
            continue
        u = f[1][y0c:y0c + 8, x0c:x0c + 8].astype(np.int64)
        v = f[2][y0c:y0c + 8, x0c:x0c + 8].astype(np.int64)
        print('luma field vectors %s -> chroma: top %s  bottom %s' % (mvs, search(u, v, ref, 0, x0c, y0c)[:3], search(u, v, ref, 1, x0c, y0c)[:3]), flush=True)
