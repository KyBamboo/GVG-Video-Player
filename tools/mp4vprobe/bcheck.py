# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random B frames (benc.py) against Windows: an I frame at time 0, a P frame at time trd (no residuals, so the
references are exact), then a B frame at time trb, sent in that decode order. Windows should give the frames
back in display order: I, B, P.

bcheck.py [seed] [count] [--residual]"""
import sys
import numpy as np
import benc, pcheck, pfr
from mp4vlib import Vol, vos_vo_vol, decode


def random_b(rng, v, pf, trb, trd, residual):
    fcode_f, fcode_b = int(rng.integers(1, 3)), int(rng.integers(1, 3))
    qp0 = qp = int(rng.integers(4, 20))
    mbs = []
    for my in range(v.h // 16):
        row = []
        for mx in range(v.w // 16):
            kind = str(rng.choice(['direct', 'interp', 'back', 'fwd']))
            lim = 10
            right = 2 * (v.w + 16 - 16 * (mx + 1))
            r = lambda: (int(rng.integers(-lim, min(lim, right))), int(rng.integers(-lim, lim)))
            m = dict(kind=kind, fmv=r(), bmv=r(), delta=(int(rng.integers(-3, 4)), int(rng.integers(-3, 4))),
                     modb_full=bool(rng.random() < 0.2))
            if residual and rng.random() < 0.5:
                m['coefs'] = [[(int(p), int(rng.integers(-6, 7)) or 1) for p in sorted(rng.choice(np.arange(64), int(rng.integers(1, 4)), replace=False))]
                              if rng.random() < 0.4 else [] for _ in range(6)]
                if any(m['coefs']) and kind != 'direct':
                    m['dq'] = int(rng.choice([0, -2, 2]))
                    if not 1 <= qp + m['dq'] <= 31:  # the quant stays in range
                        m['dq'] = 0
                    qp += m['dq']
            row.append(m)
        mbs.append(row)
    return benc.BFrame(v, mbs, qp0, pf, trb, trd, trb, fcode_f, fcode_b)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    residual = '--residual' in sys.argv
    quarter = '--qpel' in sys.argv
    direct_16 = '--direct16' in sys.argv
    rng = np.random.default_rng(int(args[0]) if args else 1)
    n = int(args[1]) if len(args) > 1 else 20
    bad = 0
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 7)), 16 * int(rng.integers(2, 5))
        v = Vol(w, h, verid=2, quarter=True, vot=17, profile=0xF3) if quarter else Vol(w, h)
        trd = int(rng.integers(2, 6))
        trb = int(rng.integers(1, trd))
        tl = pfr.tiles(rng, w, h)
        bi = vos_vo_vol(v)
        past = pfr.iframe(v, tl, bi)
        pf = pcheck.random_p(rng, v, False)
        pf.time = trd
        pf.qpel = quarter
        unit_p = pf.encode(past)
        bf = random_b(rng, v, pf, trb, trd, residual)
        bf.qpel = quarter
        bf.direct_16 = direct_16
        for row in bf.mbs:  # B quant changes need a quant that stays in range
            pass
        unit_b = bf.encode(past, pf.picture)
        f, times, fails, size = decode([bi.bytes(), unit_p, unit_b], w, h)
        if len(f) != 3:
            bad += 1
            print('frame %d: %d frames back (times %s)' % (t, len(f), times))
            continue
        got = [x.astype(int) for x in f[1]]
        worst = max(int(np.abs(got[i] - bf.picture[i]).max()) for i in range(3))
        if worst > (1 if residual else 0):
            bad += 1
            d = np.abs(got[0] - bf.picture[0])
            ys, xs = np.nonzero(d > (1 if residual else 0))
            where = (int(ys[0] // 16), int(xs[0] // 16)) if len(ys) else None
            kind = bf.mbs[where[0]][where[1]]['kind'] if where else 'chroma only'
            print('frame %d (%dx%d, trb %d trd %d): off by %d, first luma macroblock %s (%s)' %
                  (t, w, h, trb, trd, worst, where, kind))
    print('%d of %d random B frames as the model says%s' % (n - bad, n, ' (within 1)' if residual else ' (exactly)'))


if __name__ == '__main__':
    main()
