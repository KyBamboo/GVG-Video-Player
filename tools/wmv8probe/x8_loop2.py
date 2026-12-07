# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 loop filter: hypotheses about when and how it filters, put in x8model's decoding loop (later blocks
predict from what it leaves), against Windows with the loop switch on; the first differing block of each frame.

  python x8_loop2.py N SEED W H Q TIMING [THRESH]
TIMING: 'block' (after each block, the edges to its left and above), 'frame' (the whole frame afterwards).
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import x8_fuzz as FZ
import w8lab as E
import w8model as WM

M.HYP['dc_tables'] = [0, 1, 2, 3, 4, 6, 7]
LOOP = E.settings(loop=1)


def fedge_v(P, y0, x, q):
    """the vertical edge left of column x, rows y0..y0+7"""
    v = P[y0:y0 + 8, x - 4:x + 4].T
    n4, n5 = WM.filter_edge(v, q)
    P[y0:y0 + 8, x - 1], P[y0:y0 + 8, x] = n4, n5


def fedge_h(P, y, x0, q):
    v = P[y - 4:y + 4, x0:x0 + 8]
    n4, n5 = WM.filter_edge(v, q)
    P[y - 1, x0:x0 + 8], P[y, x0:x0 + 8] = n4, n5


class LoopModel(M.X8Model):
    timing = 'block'
    thresh = None

    def lf(self, P, by, bx):
        q = self.thresh or self.q
        if bx:
            fedge_v(P, by * 8, bx * 8, q)
        if by:
            fedge_h(P, by * 8, bx * 8, q)

    def luma(self, by, bx):
        super().luma(by, bx)
        if self.timing == 'block':
            self.lf(self.Y, by, bx)

    def chroma(self, plane, cy, cx):
        super().chroma(plane, cy, cx)
        if self.timing == 'block':
            self.lf(plane, cy, cx)

    def run(self):
        super().run()
        if self.timing == 'frame':
            for P in (self.Y, self.U, self.V):
                P[:] = WM.loop_filter(P, self.q)
        return self


def diff_at(m, f, d):
    pl = 'YUV'.index(d[0])
    by, bx = map(int, d[2:-1].split(','))
    P = (m.Y, m.U, m.V)[pl]
    return f[pl][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8].astype(int) - P[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8]


if __name__ == '__main__':
    n, seed, w, h, q = (int(a) for a in sys.argv[1:6])
    LoopModel.timing = sys.argv[6]
    LoopModel.thresh = int(sys.argv[7]) if len(sys.argv) > 7 else None
    rng = random.Random(seed)
    same, firsts, shown = 0, {}, 0
    for i in range(n):
        g = M.X8Model(w, h, q, rng=rng)
        try:
            g.run()
        except M.Unknown:
            continue
        f = X.frame(g.bits, q, w, h, priv=LOOP)
        if f is None:
            continue
        m = LoopModel(w, h, q, bits=g.bits).run()
        d = FZ.first_diff(m, f, w, h)
        if d is None:
            same += 1
            continue
        firsts[d] = firsts.get(d, 0) + 1
        if shown < 3:
            shown += 1
            print(d)
            print(diff_at(m, f, d))
    print('%d the same; first differences %s' % (same, firsts))
