# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""First look at interlaced frame P pictures (ifp.py): an all-skipped picture against its reference, then the short
prefixes of the macroblock mode code, each followed by random tails, and what the macroblock under test shows: one
frame vector's prediction, field vectors' (each field from the same field of the reference), or something else.

  python ifp_survey.py [--four] [--len N] [--tab T]
"""
import sys, itertools
import numpy as np
import ifp as F

def survey(four, maxlen, tab, tails=4):
    rng = np.random.default_rng(7)
    T = [''.join(rng.choice(['0', '1'], 48)) for _ in range(tails)]
    for n in range(1, maxlen + 1):
        for bits in itertools.product('01', repeat=n):
            P = ''.join(bits)
            kinds = []
            for t in T:
                f = F.p_frame(P + t, four=four, mbmodetab=tab)
                if F.broken(f):
                    kinds.append('broken')
                    continue
                mv = F.find_mv(f)
                if mv:
                    kinds.append('1mv %s' % (mv[0],))
                    continue
                fm = F.find_field_mvs(f)
                if fm[0] and fm[1]:
                    kinds.append('2fld %s %s' % (fm[0][0], fm[1][0]))
                    continue
                kinds.append('other')
            print('%-8s %s' % (P, ' | '.join(kinds)), flush=True)

if __name__ == '__main__':
    a = sys.argv[1:]
    p, u, ref = F.setup()
    n = F.MBW * F.MBH
    for four in (0, 1):
        s = F.p_header(four=four) + '1' * n
        fr, fails = F.I.decode(p, [u, F.I.unit(s)], F.W_, F.H_)
        print('all skipped (4MVSWITCH %d): %d frames, %s' % (four, len(fr), 'the reference' if len(fr) > 1 and all(np.array_equal(fr[1][c], ref[c]) for c in range(3)) else 'NOT the reference'))
    survey(int('--four' in a), int(a[a.index('--len') + 1]) if '--len' in a else 4, int(a[a.index('--tab') + 1]) if '--tab' in a else 0)
