# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Quarter-pel chroma: for each luma vector (1-vector macroblocks), and each sum of four (4-vector ones), which
half-pel chroma vector Windows uses (chroma predicted bilinearly, as without quarter-pel)."""
import sys
import numpy as np
import penc, pfr, mc
from mp4vlib import Vol, vos_vo_vol, decode

W, H = 64, 48


def chroma_vec(got, ref, mx, my):
    hits = []
    for cx in range(-20, 21):
        for cy in range(-20, 21):
            p = mc.predict(ref[1], 8 * mx, 8 * my, 8, 8, cx, cy)
            q = mc.predict(ref[2], 8 * mx, 8 * my, 8, 8, cx, cy)
            if (p == got[1][8 * my:8 * my + 8, 8 * mx:8 * mx + 8]).all() and (q == got[2][8 * my:8 * my + 8, 8 * mx:8 * mx + 8]).all():
                hits.append((cx, cy))
    return hits


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    v = Vol(W, H, verid=2, quarter=True, vot=17, profile=0xF3)
    # a chroma reference with texture: random per-pixel I frame chroma isn't exact; tiles then shuffles by
    # whole chroma pixels (luma vectors of 8 quarter-pels: 2 luma pixels, 1 chroma pixel under any rule)
    tl = pfr.tiles(rng, W, H)
    bi = vos_vo_vol(v)
    ref0 = pfr.iframe(v, tl, bi)
    mbs = [[dict(kind='inter', dq=0, mvs=[(8 * int(rng.integers(-3, 4)), 8 * int(rng.integers(-3, 4)))] * 4, coefs=[[]] * 6)
            for _ in range(W // 16)] for _ in range(H // 16)]
    pf = penc.PFrame(v, mbs, 2, fcode=2, time=1)
    pf.qpel = True
    u1 = pf.encode(ref0)
    f, *_ = decode([bi.bytes(), u1], W, H)
    ref = [x.astype(int) for x in f[1]]
    one, four = {}, {}
    for val in range(-12, 13):
        mbs = [[dict(kind='inter', dq=0, mvs=[(val, -val)] * 4, coefs=[[]] * 6) for _ in range(W // 16)] for _ in range(H // 16)]
        p2 = penc.PFrame(v, mbs, 2, fcode=2, time=2)
        p2.qpel = True
        u2 = p2.encode(ref)
        g, *_ = decode([bi.bytes(), u1, u2], W, H)
        got = [x.astype(int) for x in g[2]]
        one[val] = sorted(set(chroma_vec(got, ref, 1, 1)))
    for s in range(-24, 25):
        # four vectors summing to s: three zeros... (s, 0, 0, 0) per component
        mvs = [(s, -s), (0, 0), (0, 0), (0, 0)]
        mbs = [[dict(kind='inter4', dq=0, mvs=mvs, coefs=[[]] * 6) for _ in range(W // 16)] for _ in range(H // 16)]
        p2 = penc.PFrame(v, mbs, 2, fcode=2, time=2)
        p2.qpel = True
        u2 = p2.encode(ref)
        g, *_ = decode([bi.bytes(), u1, u2], W, H)
        got = [x.astype(int) for x in g[2]]
        four[s] = sorted(set(chroma_vec(got, ref, 1, 1)))
    print('1 vector: luma quarter-pels -> chroma half-pels (x, y for luma (v, -v))')
    for k, x in one.items():
        print('  %+3d -> %s' % (k, x))
    print('4 vectors: sum of luma quarter-pels -> chroma half-pels')
    for k, x in four.items():
        print('  %+3d -> %s' % (k, x))


if __name__ == '__main__':
    main()
