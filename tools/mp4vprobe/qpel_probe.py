# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Quarter-pel: Windows against qpel.py's variants, sub-position by sub-position.

A reference with texture at every pixel, known exactly: the tile I frame shuffled by two P frames of whole-pel
four-vector macroblocks (copies). Then a P frame whose macroblocks all use one quarter-pel vector (1 vector), and
one with four (8x8 blocks); luma compared per variant."""
import sys
import numpy as np
import penc, pfr, mc, qpel
from mp4vlib import Vol, vos_vo_vol, decode

W, H = 64, 48


def shuffle_p(rng, v, ref, time):
    mbs = [[dict(kind='inter4', dq=0, mvs=[(4 * int(rng.integers(-5, 6)), 4 * int(rng.integers(-5, 6))) for _ in range(4)],
                 coefs=[[]] * 6) for _ in range(W // 16)] for _ in range(H // 16)]
    pf = penc.PFrame(v, mbs, 2, fcode=2, time=time)
    pf.qpel = True
    unit = pf.encode(ref)
    return pf, unit


def main():
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    v = Vol(W, H, verid=2, quarter=True, vot=17, profile=0xF3)
    tl = pfr.tiles(rng, W, H)
    bi = vos_vo_vol(v)
    ref = pfr.iframe(v, tl, bi)
    units = [bi.bytes()]
    for t in (1, 2):
        pf, u = shuffle_p(rng, v, ref, t)
        units.append(u)
        ref = pf.picture
    f, *_ = decode(units, W, H)
    ref = [f[2][i].astype(int) for i in range(3)]  # Windows' own chroma, whatever its rule
    if len(f) < 3 or not (f[2][0].astype(int) == ref[0]).all():  # luma (chroma's rule isn't known yet)
        sys.exit('the whole-pel shuffle frames differ: %d frames' % len(f))
    results = {}
    for rnd in (0, 1):
        for fy in range(4):
            for fx in range(4):
                for nv in (1, 4):
                    mv0 = (4 * int(rng.integers(-2, 3)) + fx, 4 * int(rng.integers(-2, 3)) + fy)
                    mbs = [[dict(kind='inter' if nv == 1 else 'inter4', dq=0, mvs=[mv0] * 4, coefs=[[]] * 6)
                            for _ in range(W // 16)] for _ in range(H // 16)]
                    pf = penc.PFrame(v, mbs, 2, fcode=2, rounding=rnd, time=3)
                    pf.qpel = True
                    u = pf.encode(ref)
                    g, *_ = decode(units + [u], W, H)
                    if len(g) < 4:
                        results.setdefault((fx, fy), []).append('no frame')
                        continue
                    got = g[3][0].astype(int)
                    fits = []
                    for diag in ('sep', 'h_v', 'hv_full', 'l4'):
                        ok = True
                        for my in range(H // 16):
                            for mx in range(W // 16):
                                n = 16 if nv == 1 else 8
                                for by in range(0, 16, n):
                                    for bx in range(0, 16, n):
                                        x0, y0 = 16 * mx + bx, 16 * my + by
                                        p = qpel.predict(ref[0], x0, y0, n, mv0[0], mv0[1], rnd, diag)
                                        ok = ok and (p == got[y0:y0 + n, x0:x0 + n]).all()
                        if ok:
                            fits.append(diag)
                    results.setdefault((fx, fy), []).append('%s%s r%d: %s' % (nv, 'mv', rnd, ','.join(fits) or 'none'))
    for k in sorted(results):
        print(k, results[k])


if __name__ == '__main__':
    main()
