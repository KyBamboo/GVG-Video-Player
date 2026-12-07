# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's decoder (src/mpeg4.c, through build/mp4vtest.dll) on the same random streams as the model checks: it must
equal the Python model exactly (both use the exact IDCT), and Windows within the IDCT's 1.

ours_check.py [seed] [count per kind]"""
import sys
import numpy as np
import intra_check, pcheck, bcheck, pfr, mq_check
from mp4vlib import Vol, vos_vo_vol, decode, ours


def compare(name, units, model_frames, w, h, tol_win):
    try:
        got, damaged, size = ours(units)
    except RuntimeError as e:
        return '%s: %s' % (name, e)
    if len(got) != len(model_frames):
        return '%s: %d frames from ours, %d meant' % (name, len(got), len(model_frames))
    for k, (g, m) in enumerate(zip(got, model_frames)):
        for i in range(3):
            if not (g[i].astype(int) == m[i]).all():
                d = np.abs(g[i].astype(int) - m[i])
                ys, xs = np.nonzero(d)
                return '%s: frame %d plane %d differs from the model by %d, first at (%d, %d)' % (name, k, i, d.max(), ys[0], xs[0])
    win, *_ = decode(units, w, h)
    if len(win) == len(got):
        worst = max(int(np.abs(a[i].astype(int) - b[i].astype(int)).max()) for a, b in zip(win, got) for i in range(3))
        if worst > tol_win:
            return '%s: Windows differs from ours by %d' % (name, worst)
    return None


def main():
    seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 10
    rng = np.random.default_rng(seed)
    fails = []
    counts = {}

    def note(kind, err):
        counts[kind] = counts.get(kind, 0) + 1
        if err:
            fails.append(err)

    for t in range(n):  # intra frames
        w, h = 16 * int(rng.integers(2, 8)), 16 * int(rng.integers(2, 6))
        fr = intra_check.random_frame(rng, w, h)
        unit = fr.encode()
        note('I', compare('I %d' % t, [unit], [fr.picture], w, h, 1))
    for quarter in (False, True):
        for residual in (False, True):
            for t in range(n):  # P frames
                w, h = 16 * int(rng.integers(2, 8)), 16 * int(rng.integers(2, 6))
                v = Vol(w, h, verid=2, quarter=True, vot=17, profile=0xF3) if quarter else Vol(w, h)
                tl = pfr.tiles(rng, w, h)
                b = vos_vo_vol(v)
                ref = pfr.iframe(v, tl, b)
                pf = pcheck.random_p(rng, v, residual)
                pf.qpel = quarter
                up = pf.encode(ref)
                kind = 'P%s%s' % (' qpel' if quarter else '', ' residual' if residual else '')
                note(kind, compare('%s %d' % (kind, t), [b.bytes(), up], [ref, pf.picture], w, h, 1 if residual else 0))
            for t in range(n):  # B frames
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
                up = pf.encode(past)
                bf = bcheck.random_b(rng, v, pf, trb, trd, residual)
                bf.qpel = quarter
                ub = bf.encode(past, pf.picture)
                kind = 'B%s%s' % (' qpel' if quarter else '', ' residual' if residual else '')
                note(kind, compare('%s %d' % (kind, t), [bi.bytes(), up, ub], [past, bf.picture, pf.picture], w, h,
                                   1 if residual else 0))
    for t in range(n):  # MPEG quantisation, loaded matrices
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        zi = [8] + [int(x) for x in rng.integers(4, 64, 63)]
        zp = [int(x) for x in rng.integers(4, 64, 64)]
        mats = (mq_check.raster_from_zigzag(zi), mq_check.raster_from_zigzag(zp))
        v = Vol(w, h, quant_type=1, intra_matrix=zi, inter_matrix=zp)
        fr = intra_check.random_frame(rng, w, h)
        for row in fr.mbs:
            for m in row:
                for L in m['blocks']:
                    L[1:] = np.clip(L[1:], -4, 4)
        fr.v = v
        fr.mpeg = mats
        ui = fr.encode()
        pf = pcheck.random_p(rng, v, True)
        for row in pf.mbs:
            for m in row:
                if 'coefs' in m:
                    m['coefs'] = [[(p, int(np.clip(l, -4, 4)) or 1) for p, l in c] for c in m['coefs']]
        pf.mpeg = mats
        up = pf.encode(fr.picture)
        note('MPEG quant', compare('MPEG quant %d' % t, [ui, up], [fr.picture, pf.picture], w, h, 2))
    for k, c in counts.items():
        bad = sum(1 for f in fails if f.startswith(k + ' '))
        print('%-18s %d of %d as the model' % (k, c - bad, c))
    for f in fails[:12]:
        print('  ' + f)


if __name__ == '__main__':
    main()
