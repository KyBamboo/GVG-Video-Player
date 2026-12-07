# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Hand-built WMV 8 P frames on a known key frame (as w7p.py for WMV 7): the reference is a random textured WMV 8
key frame (w7frame.Model behind a w8lab header, loop filter as w8model), predicted frames are given whole (header
included) as bit strings. Skip maps by column (p8_survey.py): skip_cols(coded) gives the mode bits and map for a
set of coded macroblocks."""
import random
import numpy as np
import w8lib as L, w8lab as E, w7frame as WF, w8model as W8, w7p


class Ref8(w7p.Ref):
    def __init__(self, mbw=6, mbh=5, seed=1, q=4, **sw):
        rng = random.Random(seed)
        self.mbw, self.mbh, self.w, self.h = mbw, mbh, 16 * mbw, 16 * mbh
        sw = dict(dict(mspel=0, loop=0, abt=0, j=0, tlmv=0, per_mb=0), **sw)
        self.priv = E.settings(**sw)
        self.sw = E.switches(self.priv)
        m = WF.Model(mbw, mbh, q, rng, acpred_odds=0, coded_odds=0.9, max_codes=8)
        self.i_bits = E.i_header(self.sw, q=q) + m.frame_bits()
        self.planes = m.planes if not self.sw['loop'] else [W8.loop_filter(p, q) for p in m.planes]
        fr, _ = E.sequence(self.priv, self.w, self.h, [self.i_bits])
        assert fr and all((fr[0][i].astype(int) == self.planes[i]).all() for i in range(3)), 'reference not as modelled'
        self.tests = 0
        self._stacks = {}

    def pf(self, bits, pad='0'):
        """The P picture (or None) for a whole P frame's bits."""
        self.tests += 1
        fr, _ = E.sequence(self.priv, self.w, self.h, [self.i_bits, bits], pad)
        return fr[1] if len(fr) > 1 else None

    def header(self, q=4, cbp='0', rl='0', dc='0', mv='0'):
        """The P header after the skip map (every switch off, p8_header2.py): coded-pattern table selector (cbp: its
        bits), coefficient table selector, DC table, vector table."""
        return cbp + rl + dc + mv

    def one(self, k, bits, pad='0', q=4, **hdr):
        """The P picture with macroblock k alone coded (bits), the rest skipped (column map)."""
        mbx, mby = k % self.mbw, k // self.mbw
        return self.pf('1' + L.ub(q, 5) + self.skip_cols({(mbx, mby)}) + self.header(q, **hdr) + bits, pad)

    def moved_by(self, f, mbx, mby, v, rnd=0):
        """Whether the picture's macroblock (luma) is the reference displaced by v (half pixels)."""
        if f is None:
            return False
        blk = f[0][mby * 16:mby * 16 + 16, mbx * 16:mbx * 16 + 16].astype(int)
        return bool((blk == self.displaced(v[0], v[1], mbx * 16, mby * 16, 16, 0, rnd)).all())

    def skip_cols(self, coded):
        """Skip mode 11 and the column map for the set of coded macroblocks {(mbx, mby)}."""
        s = '11'
        for x in range(self.mbw):
            col = [(x, y) in coded for y in range(self.mbh)]
            s += '1' if not any(col) else '0' + ''.join('0' if c else '1' for c in col)
        return s
