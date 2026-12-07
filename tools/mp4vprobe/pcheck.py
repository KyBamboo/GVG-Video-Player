# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random P frames (penc.py) against Windows' decoder.

pcheck.py [seed] [count] [--residual]: without --residual, no coefficients in inter blocks and intra macroblocks
of whole-number flat blocks (DC only, quant <= 4), so every pixel must match exactly: vector prediction, wrap,
f_code, half-pel rounding, chroma vectors, edges, skips. With --residual, coefficients and AC too, within 1."""
import sys
import numpy as np
import penc, pfr
from mp4vlib import Vol, vos_vo_vol, decode


def random_p(rng, v, residual):
    fcode = int(rng.integers(1, 4))
    s = 1 << (fcode - 1)
    qp0 = int(rng.integers(1, 5)) if not residual else int(rng.integers(2, 20))
    qp = qp0
    mbs = []
    for my in range(v.h // 16):
        row = []
        for mx in range(v.w // 16):
            r = rng.random()
            kind = 'skip' if r < 0.15 else 'intra' if r < 0.25 else 'inter4' if r < 0.55 else 'inter'
            m = dict(kind=kind, dq=0)
            if kind in ('inter', 'intra') and rng.random() < 0.3:
                dq = int(rng.choice([-2, -1, 1, 2]))
                if (1 if residual else 1) <= qp + dq <= (31 if residual else 4):
                    m['dq'] = dq
                    qp += dq
            if kind in ('inter', 'inter4'):
                big = rng.random() < 0.2
                lim = 32 * s if big else 12
                # not past 16 pixels beyond the right edge: Windows' chroma buffers stop there (see mc_edges)
                right = 2 * (v.w + 16 - 16 * (mx + 1))
                m['mvs'] = [(int(rng.integers(-lim, min(lim, right))), int(rng.integers(-lim, lim))) for _ in range(4)]
                m['coefs'] = []
                for k in range(6):
                    c = []
                    if residual and rng.random() < 0.5:
                        pos = sorted(rng.choice(np.arange(0, 64), int(rng.integers(1, 5)), replace=False))
                        c = [(int(p), int(rng.integers(-15, 16)) or 1) for p in pos]
                    m['coefs'].append(c)
            if kind == 'intra':
                m['ac_pred'] = bool(rng.random() < 0.5) and residual
                lv = []
                for k in range(6):
                    L = np.zeros(64, int)
                    if residual:
                        L[0] = int(rng.integers(20, 2040 // penc.enc.dc_scaler(qp, k >= 4)))
                        for _ in range(int(rng.integers(0, 4))):
                            L[int(rng.integers(1, 64))] = int(rng.integers(-8, 9))
                    else:
                        L[0] = int(rng.integers(0, 256))  # quant <= 4: DC scaler 8, the level is the pixel
                    lv.append(L)
                m['levels'] = lv
            row.append(m)
        mbs.append(row)
    return penc.PFrame(v, mbs, qp0, fcode=fcode, rounding=int(rng.integers(0, 2)))


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    residual = '--residual' in sys.argv
    quarter = '--qpel' in sys.argv
    seed = int(args[0]) if args else 1
    n = int(args[1]) if len(args) > 1 else 30
    rng = np.random.default_rng(seed)
    bad = 0
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 8)), 16 * int(rng.integers(2, 6))
        v = Vol(w, h, verid=2, quarter=True, vot=17, profile=0xF3) if quarter else Vol(w, h)
        tl = pfr.tiles(rng, w, h)
        b = vos_vo_vol(v)
        ref = pfr.iframe(v, tl, b)
        unit_i = b.bytes()
        pf = random_p(rng, v, residual)
        pf.qpel = quarter
        unit_p = pf.encode(ref)
        f, *_ = decode([unit_i, unit_p], w, h)
        if len(f) < 2:
            bad += 1
            print('frame %d (%dx%d, f_code %d): no P frame from Windows' % (t, w, h, pf.fcode))
            continue
        got = [x.astype(int) for x in f[1]]
        worst = max(int(np.abs(got[i] - pf.picture[i]).max()) for i in range(3))
        if worst > (1 if residual else 0):
            bad += 1
            d = np.abs(got[0] - pf.picture[0])
            ys, xs = np.nonzero(d > (1 if residual else 0))
            where = (ys[0] // 16, xs[0] // 16) if len(ys) else None
            kind = pf.mbs[where[0]][where[1]]['kind'] if where else 'chroma only'
            print('frame %d (%dx%d, f_code %d, rounding %d): off by %d, first luma macroblock %s (%s)' %
                  (t, w, h, pf.fcode, pf.rounding, worst, where, kind))
    print('%d of %d random P frames as the model says%s' % (n - bad, n, ' (within 1)' if residual else ' (exactly)'))


if __name__ == '__main__':
    main()
