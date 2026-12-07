# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Tests WMV 7's vector prediction on random predicted frames: some macroblocks inter with no coded blocks and a
random vector (sent as its difference from the prediction, through table 0 or 1, the escape when the difference has
no code), the others skipped (vector 0). Hypothesis (H.263's): the median of left (A), top (B) and top-right (C);
outside the picture on the left or right 0; in the top row A alone; the sum wrapped into -64..63. Each coded
macroblock's output must be the reference displaced by its vector (luma; matched within 1 for rounding).

  python mv_pred.py [FRAMES] [SEED]
"""
import json, os, random, sys
import numpy as np
import w8lib as L
import w7p as P

MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
CODE = {t: {tuple(v): c for c, v in MV[str(t)]['codes'].items()} for t in (0, 1)}


def mv_bits(table, d):
    if d in CODE[table]:
        return CODE[table][d]
    return MV[str(table)]['escape'] + L.ub(d[0] + 32, 6) + L.ub(d[1] + 32, 6)


def median(a, b, c):
    return max(min(a, b), min(max(a, b), c))


def predict(mvs, mbx, mby, mbw):
    A = mvs.get((mbx - 1, mby), (0, 0))
    if mby == 0:
        return A
    B = mvs.get((mbx, mby - 1), (0, 0))
    C = mvs.get((mbx + 1, mby - 1), (0, 0)) if mbx + 1 < mbw else (0, 0)
    return (median(A[0], B[0], C[0]), median(A[1], B[1], C[1]))


def wrap(v):
    return v + 64 if v <= -64 else (v - 64 if v >= 64 else v)


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 40
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    ref = P.Ref(6, 5, seed=2)
    bad = 0
    for t in range(n):
        table = rng.randrange(2)
        mvs, mbs, want = {}, [], {}
        for k in range(ref.mbw * ref.mbh):
            mbx, mby = k % ref.mbw, k // ref.mbw
            if rng.random() < 0.6:
                v = (rng.randrange(-12, 13), rng.randrange(-12, 13))
                # (keep the block inside the picture plus a little: edges are another test)
                if not (0 <= mbx * 16 + v[0] // 2 - 1 and mbx * 16 + 16 + v[0] // 2 + 1 <= ref.w and
                        0 <= mby * 16 + v[1] // 2 - 1 and mby * 16 + 16 + v[1] // 2 + 1 <= ref.h):
                    v = (0, 0)
                p = predict(mvs, mbx, mby, ref.mbw)
                d = (v[0] - p[0], v[1] - p[1])
                mbs.append(P.INTER0 + mv_bits(table, d))
                mvs[(mbx, mby)] = v
                want[k] = v
            else:
                mbs.append(None)
                mvs[(mbx, mby)] = (0, 0)
        f = ref.p(mbs, mv=table)
        if f is None:
            bad += 1
            print('frame %d (table %d): broken' % (t, table))
            continue
        wrong = []
        for k, v in want.items():
            mbx, mby = k % ref.mbw, k // ref.mbw
            blk = f[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16].astype(int)
            if np.abs(ref.displaced(v[0], v[1], mbx * 16, mby * 16) - blk).max() > 1:
                wrong.append((mbx, mby, v))
        if wrong:
            bad += 1
            if bad <= 5:
                print('frame %d (table %d): %d macroblocks wrong, first %s' % (t, table, len(wrong), wrong[:3]))
    print('%d of %d frames as predicted' % (n - bad, n))


if __name__ == '__main__':
    main()
