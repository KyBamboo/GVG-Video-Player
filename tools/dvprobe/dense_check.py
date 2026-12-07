# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Dense blocks against Windows: each macroblock's first luma block holds 16 to 40 small AC levels (the rest only a
DC), all within range, so the difference between Windows' fixed-point transform and the exact one shows as blocks
get as busy as real pictures' are. Up to 16 levels Windows is within 2 of the exact transform; from about 32 it
reaches 3, always below. Windows is 1 below on close to half of all samples: its 8-8 transform truncates (the exact
transform floored is within 1 of it, data/idct.npz), its 2-4-8 one rounds.

    py -3.11 dense_check.py [seed]"""
import random, sys
import numpy as np
import dvlib as D, dvenc as E, dvmodel as M, frame_check as FC
from c_check import ours


def dense_frame(pal, rng, ncodes, cls_pick=None, mode_pick=None):
    want, segs = {}, {}
    nseq = 12 if pal else 10
    c411 = not pal
    for s in range(nseq):
        for k in range(27):
            while True:
                mbs, seg_want = [], {}
                for q in range(5):
                    n = 5 * k + q
                    i, j, kk = M.cm_of(pal, s, n)
                    x, y, kind = M.mb_place_ntsc(i, j, kk) if c411 else M.mb_place_pal(i, j, kk)
                    ys, (cx, cy, shape) = M.blocks_of_mb(not c411, x, y, kind)
                    qno = rng.randrange(16)
                    blocks = []
                    for l in range(6):
                        while True:
                            mode = rng.randrange(2) if mode_pick is None else mode_pick
                            cls = rng.randrange(4) if cls_pick is None else cls_pick
                            lv = {0: rng.randrange(-120, 121)}
                            if l == 0:
                                for p in rng.sample(range(1, 64), ncodes):
                                    lv[p] = rng.choice([-1, 1]) * rng.choice([1, 1, 2])
                            if FC.in_range(lv, qno, cls, mode):
                                break
                        blocks.append(E.block_bits(lv, mode, cls))
                        place = (0, ys[l][0], ys[l][1]) if l < 4 else (l - 3, cx, cy, shape)
                        seg_want[place] = (lv, qno, cls, mode, l == 0)
                    mbs.append((qno, 0, blocks))
                cms, dropped = E.segment(mbs)
                if not dropped:
                    break
            want.update(seg_want)
            for q in range(5):
                segs[(s, 5 * k + q)] = cms[q]
    return D.frame(pal, lambda s, n: segs[(s, n)]), want

def main():
    rng = random.Random(int(sys.argv[1]) if len(sys.argv) > 1 else 3)
    for ncodes in (16, 24, 32, 40):
        f, want = dense_frame(False, rng, ncodes)
        (y, cr, cb), r, info = ours(f)
        g = D.decode([f], False)[0]
        dy = np.abs(g[0].astype(int) - y.astype(int))
        sgn = g[0].astype(int) - y.astype(int)
        hist = {d: int((sgn == d).sum()) for d in range(-4, 5) if (sgn == d).sum()}
        # by class of the dense blocks
        bycls = {}
        for place, (lv, qno, cls, mode, isdense) in want.items():
            if place[0] == 0 and isdense:
                _, x, yy = place
                m = int(dy[yy:yy + 8, x:x + 8].max())
                key = (cls, mode)
                bycls[key] = max(bycls.get(key, 0), m)
        print('codes %d: segments bad %d; Windows - ours: %s; worst by (class, mode): %s' % (
              ncodes, r, hist, dict(sorted(bycls.items()))))


if __name__ == '__main__':
    main()
