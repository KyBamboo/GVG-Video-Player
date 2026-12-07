# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Global motion compensation (sprite_enable 2, S VOPs), step by step against Windows' decoder.

  gmc_check.py trans [seed] [count]   one warping point: S VOPs of skipped macroblocks over an exact reference (flat
                                       8x8 tiles), random displacements at every accuracy; Windows against gmc.py
  gmc_check.py warp [seed] [count]    1-3 warping points, random warps, sizes and accuracies; every combination of
                                       gmc.py's rounding hypotheses scored (luma, chroma)
  gmc_check.py mb [seed] [count]      S VOP macroblocks: 0 GMC (mcsel), 1 a vector predicted from 0's, 2 skipped,
                                       3 a vector predicted from 2's: which vector rules Windows agrees with
  gmc_check.py bafter [seed] [count]  B frames after an S VOP (skipped, GMC and inter macroblocks): what a skipped
                                       S macroblock is to the B frame, and direct mode from GMC macroblocks
  gmc_check.py random [seed] [count]  random S VOPs (pcheck's macroblocks, some GMC, with residuals) and B frames
                                       after them; --qpel; --ours: ours too (which must equal the model)

Measured: one point a translation by (du, dv) half samples; two and three points the affine warp through virtual
points at W' and H' (the powers of 2 from W and H), per sample (a + d/2) >> log2 d; chroma at its samples' centres;
one point's chroma (x >> 1) | (x & 1) of the luma displacement in 1/s. mcsel after mcbpc (one-vector inter
macroblocks); skipped macroblocks warped. A GMC or skipped macroblock's vector, for the neighbours and for direct mode
in the B frames after it: the mean displacement of its luma samples, halves away from zero, clamped to the f_code
range; a skipped S macroblock is no skip to the B frames (direct from that vector).

Hypotheses (gmc.py): the warping points' codes (dmv_length, then the value as a DC difference's, then a marker);
with one point a translation by (du, dv) / s, s = 2 << accuracy, bilinear."""
import sys
import numpy as np
import gmc, pfr
from mp4vlib import Bits, Vol, vos_vo_vol, vop_header, decode


def reference(rng, v, b):
    return pfr.iframe(v, pfr.tiles(rng, v.w, v.h), b)


def svop_skipped(v, time, points, quant=4, rounding=0):
    """An S VOP whose macroblocks are all skipped (not_coded)."""
    b = vop_header(v, 'S', time, quant, rounding=rounding, trajectory=gmc.trajectory(points))
    for _ in range((v.w // 16) * (v.h // 16)):
        b.put(1, 1)
    b.stuff()
    return b.bytes()


def trans(seed, n):
    rng = np.random.default_rng(seed)
    res = {}
    for t in range(n):
        w, h = 16 * int(rng.integers(2, 5)), 16 * int(rng.integers(2, 4))
        acc = t % 4
        v = Vol(w, h, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=1, warp_accuracy=acc)
        b0 = vos_vo_vol(v)
        ref = reference(rng, v, b0)
        lim = 3 * (2 << acc)
        du, dv = int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1))
        rnd = int(rng.integers(0, 2))
        unit = svop_skipped(v, 1, [(du, dv)], rounding=rnd)
        win, *_ = decode([b0.bytes(), unit], w, h)
        model = gmc.predict(ref, v, [(du, dv)], rnd)
        r = res.setdefault(acc, [0, 0])
        r[0] += 1
        if len(win) == 2:
            worst = [int(np.abs(win[1][i].astype(int) - model[i]).max()) for i in range(3)]
            r[1] += max(worst) == 0
            if max(worst):
                print('accuracy %d, (%d, %d), rounding %d: off by %s (luma, u, v)' % (acc, du, dv, rnd, worst))
        else:
            print('accuracy %d, (%d, %d): Windows gave %d frames' % (acc, du, dv, len(win)))
    for acc, (c, g) in sorted(res.items()):
        print('accuracy %d (1/%d sample): Windows as the model %d of %d' % (acc, 2 << acc, g, c))


def warp(seed, n):
    import itertools
    rng = np.random.default_rng(seed)
    cases = []
    for t in range(n):
        pts = 1 + t % 3
        w, h = 16 * int(rng.integers(2, 9)), 16 * int(rng.integers(2, 7))
        acc = int(rng.integers(0, 4))
        v = Vol(w, h, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=pts, warp_accuracy=acc)
        b0 = vos_vo_vol(v)
        ref = reference(rng, v, b0)
        lim = int(rng.choice([4, 16, 40]))
        points = [(int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1))) for _ in range(pts)]
        rnd = int(rng.integers(0, 2))
        unit = svop_skipped(v, 1, points, rounding=rnd)
        win, *_ = decode([b0.bytes(), unit], w, h)
        cases.append((v, ref, points, rnd, win))
    score = {}
    for d2, d3, c1 in itertools.product(['away', 'up'], ['up', 'away'], ['or', 'trunc', 'round']):
        gmc.DIV2, gmc.DIV3 = d2, d3
        k = [0, 0, 0]
        for v, ref, points, rnd, win in cases:
            if len(win) != 2:
                continue
            m = gmc.predict(ref, v, points, rnd, c1)
            k[0] += (win[1][0].astype(int) == m[0]).all()
            k[1] += all((win[1][i].astype(int) == m[i]).all() for i in (1, 2))
            k[2] += 1
        score[(d2, d3, c1)] = k
    print("(virtual points' division, per-sample division, one point's chroma): luma, chroma exact of n")
    for key, k in sorted(score.items(), key=lambda kv: -(kv[1][0] + kv[1][1])):
        print('  %-24s %d, %d of %d' % (key, *k))


def mb(seed, n, quarter=False):
    import itertools, penc
    rng = np.random.default_rng(seed)
    cases = []
    for t in range(n):
        pts = 1 + t % 3
        w, h = 64, 32
        acc = int(rng.integers(0, 4))
        v = Vol(w, h, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=pts, warp_accuracy=acc, quarter=quarter)
        b0 = vos_vo_vol(v)
        ref = reference(rng, v, b0)
        lim = int(rng.choice([4, 16]))
        points = [(int(rng.integers(-lim, lim + 1)), int(rng.integers(-lim, lim + 1))) for _ in range(pts)]
        V1 = (int(rng.integers(-8, 9)), int(rng.integers(-8, 9)))
        V3 = (int(rng.integers(-8, 9)), int(rng.integers(-8, 9)))
        cases.append((v, b0, ref, points, V1, V3, int(rng.integers(0, 2))))
    score = {}
    for rule, skipv in itertools.product(['round', 'away', 'floor', 'trunc', 'half2_away', 'half2_round', 'half2_trunc'], [True]):
        ok = 0
        for v, b0, ref, points, V1, V3, rnd in cases:
            mbs = [[dict(kind='skip') for _ in range(4)] for _ in range(2)]
            mbs[0][0] = dict(kind='gmc', coefs=[[]] * 6)
            mbs[0][1] = dict(kind='inter', mvs=[V1] * 4, coefs=[[]] * 6)
            mbs[0][2] = dict(kind='skip')
            mbs[0][3] = dict(kind='inter', mvs=[V3] * 4, coefs=[[]] * 6)
            pf = penc.PFrame(v, mbs, 4, rounding=rnd)
            pf.sprite = points
            pf.qpel = quarter
            pf.gmc_mv_rule, pf.gmc_skip_vector = rule, skipv
            unit = pf.encode(ref)
            win, *_ = decode([b0.bytes(), unit], v.w, v.h)
            ok += len(win) == 2 and all((win[1][i].astype(int) == pf.picture[i]).all() for i in range(3))
        score[(rule, skipv)] = ok
    print("(a GMC macroblock vector's rounding, skipped ones have it too): of %d" % n)
    for k, c in sorted(score.items(), key=lambda kv: -kv[1]):
        print('  %-18s %d' % (k, c))


def bafter(seed, n):
    import benc, bcheck, penc
    rng = np.random.default_rng(seed)
    cases = []
    for t in range(n):
        pts = 1 + t % 3
        w, h = 16 * int(rng.integers(2, 5)), 16 * int(rng.integers(2, 4))
        acc = int(rng.integers(0, 4))
        v = Vol(w, h, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=pts, warp_accuracy=acc)
        b0 = vos_vo_vol(v)
        ref = reference(rng, v, b0)
        points = [(int(rng.integers(-8, 9)), int(rng.integers(-8, 9))) for _ in range(pts)]
        kinds = [[str(rng.choice(['skip', 'gmc', 'inter'])) for _ in range(w // 16)] for _ in range(h // 16)]
        vecs = [[(int(rng.integers(-6, 7)), int(rng.integers(-6, 7))) for _ in range(w // 16)] for _ in range(h // 16)]
        trd = int(rng.integers(2, 5))
        trb = int(rng.integers(1, trd))
        cases.append((v, b0, ref, points, kinds, vecs, trd, trb, int(rng.integers(0, 10 ** 6))))
    for rule in ('skip', 'vector', 'zero'):
        ok = 0
        for v, b0, ref, points, kinds, vecs, trd, trb, seed2 in cases:
            mbs = [[dict(kind=k, mvs=[vecs[y][x]] * 4, coefs=[[]] * 6) for x, k in enumerate(row)] for y, row in enumerate(kinds)]
            pf = penc.PFrame(v, mbs, 4)
            pf.sprite, pf.time = points, trd
            up = pf.encode(ref)
            r2 = np.random.default_rng(seed2)
            bf = bcheck.random_b(r2, v, pf, trb, trd, False)
            bf.s_skip_rule = rule
            ub = bf.encode(ref, pf.picture)
            win, *_ = decode([b0.bytes(), up, ub], v.w, v.h)
            ok += len(win) == 3 and all((win[1][i].astype(int) == bf.picture[i]).all() for i in range(3))
        print('a skipped S macroblock to the B frame: %-7s %d of %d' % (rule, ok, n))


def random_s(seed, n, quarter, with_ours):
    import bcheck, pcheck, penc
    from mp4vlib import ours
    rng = np.random.default_rng(seed)
    res = [0, 0, 0, 0, 0]
    for t in range(n):
        pts = 1 + t % 3
        w, h = 16 * int(rng.integers(2, 6)), 16 * int(rng.integers(2, 5))
        acc = int(rng.integers(0, 4))
        v = Vol(w, h, verid=2, sprite=2, vot=17, profile=0xF5, warp_points=pts, warp_accuracy=acc, quarter=quarter)
        b0 = vos_vo_vol(v)
        ref = reference(rng, v, b0)
        points = [(int(rng.integers(-10, 11)), int(rng.integers(-10, 11))) for _ in range(pts)]
        residual = t % 2 == 1
        pf = pcheck.random_p(rng, v, residual)
        for row in pf.mbs:
            for m in row:
                if m['kind'] == 'inter' and rng.random() < 0.5:
                    m['kind'] = 'gmc'
        pf.sprite, pf.qpel = points, quarter
        trd = int(rng.integers(2, 5))
        trb = int(rng.integers(1, trd))
        pf.time = trd
        up = pf.encode(ref)
        bf = bcheck.random_b(rng, v, pf, trb, trd, False)
        bf.qpel = quarter
        ub = bf.encode(ref, pf.picture)
        units, model = [b0.bytes(), up, ub], [ref, bf.picture, pf.picture]
        win, *_ = decode(units, w, h)
        tol = 1 if residual else 0
        sgood = len(win) == 3 and all(int(np.abs(win[2][i].astype(int) - pf.picture[i]).max()) <= tol for i in range(3))
        bgood = len(win) == 3 and all(int(np.abs(win[1][i].astype(int) - bf.picture[i]).max()) <= tol for i in range(3))
        res[0] += 1
        res[1] += sgood
        res[2] += bgood
        if not (sgood and bgood):
            print('t%d %dx%d %d points: S %s, B %s' % (t, w, h, pts, 'ok' if sgood else 'differs', 'ok' if bgood else 'differs'))
        if with_ours:
            try:
                got, *_ = ours(units)
            except RuntimeError as e:
                got = []
            res[3] += len(got) == 3 and all((got[2][i].astype(int) == pf.picture[i]).all() for i in range(3))
            res[4] += len(got) == 3 and all((got[1][i].astype(int) == bf.picture[i]).all() for i in range(3))
    print('S VOPs: Windows as the model %d of %d; B after them %d%s' % (res[1], res[0], res[2],
          ('; ours: S %d, B %d' % (res[3], res[4])) if with_ours else ''))


def main():
    what = sys.argv[1]
    args = [a for a in sys.argv[2:] if not a.startswith('--')]
    seed = int(args[0]) if args else 1
    n = int(args[1]) if len(args) > 1 else 16
    if what == 'trans':
        trans(seed, n)
    elif what == 'warp':
        warp(seed, n)
    elif what == 'random':
        random_s(seed, n, '--qpel' in sys.argv, '--ours' in sys.argv)
    elif what == 'bafter':
        bafter(seed, n)
    elif what == 'mb':
        mb(seed, n, '--qpel' in sys.argv)


if __name__ == '__main__':
    main()
