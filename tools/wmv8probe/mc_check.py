# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 7's motion compensation, exactly: random predicted frames as in mv_pred.py (vectors inside the picture),
two predicted frames after the key frame (the key frame's rounding flag 1, 0); for each coded macroblock, which
rounding (bilinear halves, +1 / +2 or +0 / +1) gives its luma exactly, and which chroma displacement (half pixels of
chroma, searched) gives each chroma block exactly, against its luma vector. The second predicted frame predicts from
the first (its picture as Windows made it).

  python mc_check.py [FRAMES] [SEED] [FLIP]
"""
import collections, random, sys
import numpy as np
import w8lib as L, w7lab as K
import w7p as P
from mv_pred import predict, mv_bits


def displaced(plane, mx, my, x0, y0, size, rnd):
    ys = np.clip(np.arange(y0 + (my >> 1), y0 + (my >> 1) + size + 1), 0, plane.shape[0] - 1)
    xs = np.clip(np.arange(x0 + (mx >> 1), x0 + (mx >> 1) + size + 1), 0, plane.shape[1] - 1)
    b = plane[np.ix_(ys, xs)].astype(int)
    hx, hy = mx & 1, my & 1
    if hx and hy:
        return (b[:-1, :-1] + b[:-1, 1:] + b[1:, :-1] + b[1:, 1:] + 2 - rnd) >> 2
    if hx:
        return (b[:-1, :-1] + b[:-1, 1:] + 1 - rnd) >> 1
    if hy:
        return (b[:-1, :-1] + b[1:, :-1] + 1 - rnd) >> 1
    return b[:-1, :-1]


def frame_bits(ref, rng, table):
    mvs, mbs, want = {}, [], {}
    for k in range(ref.mbw * ref.mbh):
        mbx, mby = k % ref.mbw, k // ref.mbw
        v = (0, 0)
        if rng.random() < 0.7:
            v = (rng.randrange(-15, 16), rng.randrange(-15, 16))
            if not (0 <= mbx * 16 + (v[0] >> 1) - 1 and mbx * 16 + 17 + (v[0] >> 1) <= ref.w and
                    0 <= mby * 16 + (v[1] >> 1) - 1 and mby * 16 + 17 + (v[1] >> 1) <= ref.h):
                v = (0, 0)
        if v == (0, 0) and rng.random() < 0.5:
            mbs.append(None)
        else:
            p = predict(mvs, mbx, mby, ref.mbw)
            mbs.append(P.INTER0 + mv_bits(table, (v[0] - p[0], v[1] - p[1])))
            want[k] = v
        mvs[(mbx, mby)] = v
    return ''.join('1' if b is None else '0' + b for b in mbs), want


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 10
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 3)
    flip = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    ref = P.Ref(6, 5, seed=3)
    rounding = collections.Counter()
    chroma = collections.defaultdict(collections.Counter)
    for t in range(n):
        tables = [rng.randrange(2), rng.randrange(2)]
        bits, wants = [], []
        for j in range(2):
            b, w = frame_bits(ref, rng, tables[j])
            bits.append(b)
            wants.append(w)
        i_hdr = dict(ref.i_hdr, flip=flip)
        fr, _ = K.sequence(ref.i_bits, bits, ref.w, ref.h, '0', i_hdr, [dict(skip=1, mv=tb) for tb in tables])
        if len(fr) < 3:
            print('frame %d: %d pictures' % (t, len(fr)))
            continue
        prev = [p.astype(int) for p in fr[0]]
        for j in range(2):
            out = fr[j + 1]
            for k, v in wants[j].items():
                mbx, mby = k % ref.mbw, k // ref.mbw
                blk = out[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16].astype(int)
                ok = [r for r in (0, 1) if (displaced(prev[0], v[0], v[1], mbx * 16, mby * 16, 16, r) == blk).all()]
                rounding[(j, tuple(ok))] += 1
                r = ok[0] if len(ok) == 1 else None
                for c in (1, 2):
                    cb = out[c][mby * 8:mby * 8 + 8, mbx * 8:mbx * 8 + 8].astype(int)
                    hits = [(cx, cy) for cy in range(-9, 10) for cx in range(-9, 10)
                            if r is not None and (displaced(prev[c], cx, cy, mbx * 8, mby * 8, 8, r) == cb).all()]
                    for comp, lv in ((0, v[0]), (1, v[1])):
                        vals = {h[comp] for h in hits}
                        if len(vals) == 1:
                            chroma[lv][vals.pop()] += 1
            prev = [p.astype(int) for p in out]
    print('luma rounding that fits, by predicted frame (1st, 2nd):', dict(rounding))
    print('luma vector component -> chroma component (half pixels of chroma): counts')
    for lv in sorted(chroma):
        print('  %3d -> %s' % (lv, dict(chroma[lv])))


if __name__ == '__main__':
    main()
