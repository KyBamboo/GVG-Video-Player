# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Targeted B frame probes: every macroblock one kind, the P frame's macroblocks of chosen kinds; how many
frames match the model exactly."""
import sys
import numpy as np
import benc, penc, pfr
from mp4vlib import Vol, vos_vo_vol, decode


def run(rng, bkind, pkinds, delta_zero=True, n=8, w=64, h=48, mvlim=8):
    ok = 0
    for t in range(n):
        v = Vol(w, h)
        trd = int(rng.integers(2, 6))
        trb = int(rng.integers(1, trd))
        tl = pfr.tiles(rng, w, h)
        bi = vos_vo_vol(v)
        past = pfr.iframe(v, tl, bi)
        pm = []
        for my in range(h // 16):
            row = []
            for mx in range(w // 16):
                k = str(rng.choice(pkinds))
                m = dict(kind=k, dq=0)
                if k in ('inter', 'inter4'):
                    m['mvs'] = [(int(rng.integers(-mvlim, mvlim)), int(rng.integers(-mvlim, mvlim))) for _ in range(4)]
                    m['coefs'] = [[]] * 6
                if k == 'intra':
                    m['ac_pred'] = False
                    m['levels'] = [np.array([int(rng.integers(0, 256))] + [0] * 63) for _ in range(6)]
                row.append(m)
            pm.append(row)
        pf = penc.PFrame(v, pm, 2, fcode=2, time=trd)
        unit_p = pf.encode(past)
        bm = []
        for my in range(h // 16):
            row = []
            for mx in range(w // 16):
                r = lambda: (int(rng.integers(-mvlim, mvlim)), int(rng.integers(-mvlim, mvlim)))
                row.append(dict(kind=bkind, fmv=r(), bmv=r(),
                                delta=(0, 0) if delta_zero else (int(rng.integers(-3, 4)), int(rng.integers(-3, 4)))))
            bm.append(row)
        bf = benc.BFrame(v, bm, 4, pf, trb, trd, trb, 2, 2)
        unit_b = bf.encode(past, pf.picture)
        f, *_ = decode([bi.bytes(), unit_p, unit_b], w, h)
        if len(f) == 3 and all((f[1][i].astype(int) == bf.picture[i]).all() for i in range(3)):
            ok += 1
    return ok


if __name__ == '__main__':
    rng = np.random.default_rng(int(sys.argv[1]) if len(sys.argv) > 1 else 1)
    for bkind in ('fwd', 'back', 'interp'):
        print('%-7s over inter P macroblocks: %d of 8' % (bkind, run(rng, bkind, ['inter'])))
    print('direct, delta 0, over inter (1 vector): %d of 8' % run(rng, 'direct', ['inter']))
    print('direct, delta 0, over inter4: %d of 8' % run(rng, 'direct', ['inter4']))
    print('direct, delta 0, over intra: %d of 8' % run(rng, 'direct', ['intra']))
    print('direct, deltas, over inter: %d of 8' % run(rng, 'direct', ['inter'], delta_zero=False))
