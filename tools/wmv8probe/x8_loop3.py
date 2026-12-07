# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter: samples of its vertical edges in the top block row (rows 0-5, away from the horizontal
edge below), whose blocks don't predict from filtered pixels: random model frames (exact with the filter off)
decoded by Windows with the loop switch off and on; the 12 pixels across each edge before and after (v-1..v10 as
MPEG-4 Annex F numbers them: v4 | v5 the edge), and what the model knows of the two blocks.

  python x8_loop3.py N SEED W H Q [ZERO TAG]   (ZERO: odds of a DC-only level 0 block)
                                       writes data/x8_loop_v_qQ[TAG].npz (before, after: k x 12; where: frame, x, y;
                                       left, right: flat, prediction, DC only, AC codes, orientation code read, DC level) and prints which places change
"""
import sys, os, random
import numpy as np
import x8lab as X
import x8model as M
import w8lab as E
import w8lib as L

M.HYP['dc_tables'] = [0, 1, 2, 3, 4, 6, 7]
LOOP = E.settings(loop=1)


_orig_reconstruct = M.reconstruct
INFO = {}


def _rec(pred, flat, pred_no, lv, final, coefs, m, q, scan, corner, qm=False):
    _rec.last = (int(flat), pred_no, int(final), len(coefs), _orient.coded, lv)
    _orient.coded = 0
    return _orig_reconstruct(pred, flat, pred_no, lv, final, coefs, m, q, scan, corner, qm)


_orig_orient = M.X8Model.orient


def _orient(self):
    _orient.coded = 1
    return _orig_orient(self)


_orient.coded = 0


if __name__ == '__main__':
    M.reconstruct = _rec
    M.X8Model.orient = _orient
    n, seed, w, h, q = (int(a) for a in sys.argv[1:6])
    zero = float(sys.argv[6]) if len(sys.argv) > 6 else 0
    tag = sys.argv[7] if len(sys.argv) > 7 else ''
    rng = random.Random(seed)
    B, A, where, left, right, bad = [], [], [], [], [], 0
    for i in range(n):
        m = M.X8Model(w, h, q, rng=rng, odds=dict(max_level=8, zero=zero))
        info = {}
        orig_luma = M.X8Model.luma

        def luma(self, by, bx, info=info):
            orig_luma(self, by, bx)
            info[(by, bx)] = _rec.last
        m.luma = luma.__get__(m)
        try:
            m.run()
        except M.Unknown:
            continue
        f0 = X.frame(m.bits, q, w, h)
        f1 = X.frame(m.bits, q, w, h, priv=LOOP)
        if f0 is None or f1 is None:
            continue
        y0, y1 = f0[0].astype(int), f1[0].astype(int)
        for bx in range(w // 8):
            if not np.array_equal(y0[0:6, bx * 8 + 2:bx * 8 + 6], y1[0:6, bx * 8 + 2:bx * 8 + 6]):
                bad += 1
        for x in range(8, w, 8):
            for y in range(6):
                B.append(y0[y, x - 6:x + 6])
                A.append(y1[y, x - 6:x + 6])
                where.append((i, x, y))
                left.append(info[(0, x // 8 - 1)])
                right.append(info[(0, x // 8)])
    B, A = np.array(B), np.array(A)
    np.savez(os.path.join(L.DATA, 'x8_loop_v_q%d%s.npz' % (q, tag)), before=B, after=A, where=np.array(where),
             left=np.array(left), right=np.array(right))
    ch = (B != A)
    print('%d samples, %d changed; interiors disagreeing %d' % (len(B), ch.any(axis=1).sum(), bad))
    print('changes by place:', ch.sum(axis=0))
