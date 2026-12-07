# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Show the first frame of x8_fuzz.py's run that differs: the model's and Windows' first differing block, the
block's decisions (logged by the model)."""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import x8_fuzz as FZ

w, h, q, seed = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
rng = random.Random(seed)
log = []
orig_luma = M.X8Model.luma


def luma(self, by, bx):
    p0 = len(self.c.written())
    orig_luma(self, by, bx)
    log.append(('Y', by, bx, self.count[(by, bx)], self.pclass[(by, bx)], self.c.written()[p0:]))


M.X8Model.luma = luma
for i in range(200):
    log.clear()
    m = M.X8Model(w, h, q, rng=rng)
    try:
        m.run()
    except M.Unknown:
        continue
    f = X.frame(m.bits, q, w, h)
    if f is None:
        print('frame %d refused by Windows; blocks %s' % (i, log))
        continue
    d = FZ.first_diff(m, f, w, h)
    if d:
        print('frame %d differs first at %s' % (i, d))
        for r in log:
            print('  ', r)
        by, bx = int(d[2]), int(d[4])
        print('model:', m.Y[by * 8:by * 8 + 8, bx * 8:bx * 8 + 8][:3].tolist())
        print('windows:', f[0][by * 8:by * 8 + 8, bx * 8:bx * 8 + 8][:3].tolist())
        print('left column of the block before:', m.Y[by * 8:by * 8 + 8, bx * 8 - 1].tolist() if bx else '-')
        break
