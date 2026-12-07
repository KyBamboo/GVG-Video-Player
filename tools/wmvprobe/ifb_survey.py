# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""First look at interlaced frame B macroblocks: every macroblock direct and skipped (raw flags) but the last, whose
flags are 0 0 and then a short prefix and random continuations; what the macroblock shows (anchors identical: the I
reference and a P copy of it). Kinds: 1mv (one frame vector's prediction), 2fld (field vectors), intra (flat), broken.

  python ifb_survey.py [--len N] [--flags BITS]
"""
import sys, itertools
import numpy as np
import ifb as B, ifp as F, ifp_mode as Mo

def frame(bits, flags):
    n = F.MBW * F.MBH
    s = B.b_header(direct='00000', skip='00000', intcomp='0') + '11' * (n - 1) + flags + bits
    fr, ref = B.decode(s)
    return fr[1] if len(fr) == 3 else None

def kind(f):
    if f is None or (f[0].max() == 0 and f[1].max() == 0):
        return 'broken'
    mb = F.mb_of(f, Mo.LX, Mo.LY)
    if mb.min() == mb.max() == 128:
        return 'intra0'
    mv = F.find_mv(f, Mo.LX, Mo.LY)
    if mv:
        return '1mv%s' % (tuple(int(v) for v in mv[0]),)
    fm = F.find_field_mvs(f, Mo.LX, Mo.LY)
    if fm[0] and fm[1]:
        return '2fld'
    return 'other'

if __name__ == '__main__':
    a = sys.argv[1:]
    maxlen = int(a[a.index('--len') + 1]) if '--len' in a else 4
    flags = a[a.index('--flags') + 1] if '--flags' in a else '00'
    rng = np.random.default_rng(3)
    T = [''.join(rng.choice(['0', '1'], 48)) for _ in range(5)]
    for n in range(0, maxlen + 1):
        for b in itertools.product('01', repeat=n):
            P = ''.join(b)
            print('%-6s %s' % (P or '-', ' | '.join(kind(frame(P + t, flags)) for t in T)), flush=True)
