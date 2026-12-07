# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the one code q 13's other-mode AC table 4 lacks (not last, run 61, level 1). Every other of the 339
symbols reads outside 0010010111101, whose code space (2^-13) is one code's: the hypothesis is that code. Random
frames (x8model at q 13) whose blocks in that table start with it when they can (it leaves place 62, so a last run 0
code must follow), against Windows.

  python x8_hqm0_t4.py N SEED
"""
import sys, random
import numpy as np
import x8lab as X
import x8model as M
import x8_fuzz as FZ

CODE = '0010010111101'
t4 = M.AC['hq_m0'][4]
for c in [c for c in t4 if c.startswith(CODE)]:
    del t4[c]
t4[CODE] = ('sym', False, 61, 1)
M.HYP['dc_tables'] = list(range(8))
_vlc = M.Coder.vlc
USED = [0]


def vlc(self, codes, choose=None):
    if self.rng is not None and codes is t4 and choose is not None and self.rng.random() < 0.7:
        def ch(r, items, inner=choose):
            first = [it for it in items if it[0] == CODE]
            # only as a block's first code (place 0 + 62 = 62): the chooser's own pool says whether run 61 fits
            pool = inner.__code__.co_freevars
            return first[0] if getattr(self, '_first', False) else inner(r, items)
        r = _vlc(self, codes, ch)
        if r == t4[CODE]:
            USED[0] += 1
        return r
    return _vlc(self, codes, choose)


_ac = M.X8Model.ac_codes


def ac_codes(self, mode, est):
    self.c._first = True
    orig = self.c.vlc

    def once(codes, choose=None):
        r = vlc(self.c, codes, choose)
        self.c._first = False
        if r == t4.get(CODE) and self.rng is not None:
            # the next code must be a last, run 0
            def last0(rr, items):
                return [it for it in items if it[1][0] == 'sym' and it[1][1] and it[1][2] == 0][0]
            self.c._force_next = last0
        return r
    self.c.vlc = once
    try:
        return _ac(self, mode, est)
    finally:
        self.c.vlc = orig
        self.c._first = False


M.X8Model.ac_codes = ac_codes
_vlc2 = vlc


def vlc_force(self, codes, choose=None):
    f = getattr(self, '_force_next', None)
    if f is not None:
        self._force_next = None
        return _vlc(self, codes, f)
    return _vlc2(self, codes, choose)


vlc = vlc_force
n, seed = int(sys.argv[1]), int(sys.argv[2])
rng = random.Random(seed)
same = diff = 0
for i in range(n):
    m = M.X8Model(64, 48, 13, rng=rng, odds=dict(final=0.1))
    try:
        m.run()
    except (M.Unknown, ValueError):
        continue
    f = X.frame(m.bits, 13, 64, 48)
    if f is None:
        print('refused')
        continue
    d = FZ.first_diff(m, f, 64, 48)
    same += d is None
    diff += d is not None
    if d:
        print('frame %d differs at %s' % (i, d))
print('%d the same, %d differ; the code used %d times' % (same, diff, USED[0]))
