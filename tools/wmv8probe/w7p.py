# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV 7 predicted frames on a known key frame: the reference (a random textured key frame from
w7frame.Model, its picture known to the sample), predicted frames from per-macroblock bits (None: skipped), and
reading a macroblock's vector back from the output by matching displaced copies of the reference."""
import random
import numpy as np
import w8lib as L, w7lab as K, w7frame as WF

INTER0 = '01'  # (p_one_mb.py) inter, no coded blocks


class Ref:
    def __init__(self, mbw=6, mbh=5, seed=1, q=4, kbit=40):
        rng = random.Random(seed)
        self.mbw, self.mbh, self.w, self.h = mbw, mbh, 16 * mbw, 16 * mbh
        m = WF.Model(mbw, mbh, q, rng, acpred_odds=0, coded_odds=0.9, max_codes=8)
        self.i_bits = m.frame_bits()
        self.i_hdr = dict(q=q, kbit=kbit, slice_code=23, per_mb_rl=0)
        self.planes = m.planes
        fr, _ = K.sequence(self.i_bits, [], self.w, self.h, '0', self.i_hdr, [])
        assert fr and all((fr[0][i].astype(int) == self.planes[i]).all() for i in range(3)), 'reference not as modelled'
        self.tests = 0
        self._stacks = {}

    def p(self, mbs, pad='0', **hdr):
        """The predicted picture (or None) for macroblock bits (None: skipped), skip codes in use."""
        self.tests += 1
        bits = ''.join('1' if b is None else '0' + b for b in mbs)
        fr, _ = K.sequence(self.i_bits, [bits], self.w, self.h, pad, self.i_hdr, [dict(skip=1, **hdr)])
        return fr[1] if len(fr) > 1 else None

    def one(self, k, bits, pad='0', **hdr):
        mbs = [None] * (self.mbw * self.mbh)
        mbs[k] = bits
        return self.p(mbs, pad, **hdr)

    def displaced(self, mx, my, x0, y0, size=16, plane=0, rnd=0):
        """Plane `plane`'s size x size block at (x0, y0) displaced by (mx, my) half pixels, bilinear (rounding up
        unless rnd), the picture's edges extended."""
        p = self.planes[plane]
        ys = np.clip(np.arange(y0 + (my >> 1), y0 + (my >> 1) + size + 1), 0, p.shape[0] - 1)
        xs = np.clip(np.arange(x0 + (mx >> 1), x0 + (mx >> 1) + size + 1), 0, p.shape[1] - 1)
        b = p[np.ix_(ys, xs)].astype(int)
        hx, hy = mx & 1, my & 1
        if hx and hy:
            return (b[:-1, :-1] + b[:-1, 1:] + b[1:, :-1] + b[1:, 1:] + 2 - rnd) >> 2
        if hx:
            return (b[:-1, :-1] + b[:-1, 1:] + 1 - rnd) >> 1
        if hy:
            return (b[:-1, :-1] + b[1:, :-1] + 1 - rnd) >> 1
        return b[:-1, :-1]

    def vector_of(self, f, k, tol=1, span=32):
        """The (mx, my) in half pixels whose displaced reference the output's macroblock k matches (luma, within
        tol), the rest of the picture unchanged; None if none or more than one."""
        if f is None:
            return None
        mbx, mby = k % self.mbw, k // self.mbw
        y = f[0].astype(int)
        rest = y.copy()
        rest[mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16] = self.planes[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16]
        if (rest != self.planes[0]).any():
            return None
        blk = y[mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16]
        key = (k, span)
        if key not in self._stacks:
            mvs = [(mx, my) for my in range(-span, span) for mx in range(-span, span)]
            self._stacks[key] = (mvs, np.stack([self.displaced(mx, my, mbx * 16, mby * 16) for mx, my in mvs]))
        mvs, stack = self._stacks[key]
        err = np.abs(stack - blk).max(axis=(1, 2))
        for t in range(tol + 1):
            hits = np.nonzero(err <= t)[0]
            if len(hits) == 1:
                return mvs[hits[0]]
            if len(hits) > 1:
                return None
        return None
