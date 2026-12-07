# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""HALFQP and ALTPQUANT: the random generators (fuzz.py, ffuzz.py, ifuzz.py) forced to frames of PQINDEX 1 to 8 (so
with the HALFQP bit) whose ALTPQUANT is written out as PQUANT itself, with every DQUANT profile. Windows gives the half
step only to macroblocks of PQUANT, not to those of ALTPQUANT of the same value (before vc1.c followed that, 1 of 40
such streams were the same, after 40 of 40).

  python halfq.py [--seeds N] [WMV3 | WVC1 | fields | frames ...]   (WVC1 on its own: its encoder-made sequence header
                                                                     fails after the other generators have run)
"""
import sys, io, contextlib
import fuzz as F, ffuzz as FF, ifuzz as IF

ub = F.ub

def vopdquant(self):
    self.dq = None
    c = self.c['dquant']
    if not c:
        return ''
    s = ''
    p = {'profile': 0, 'edge': 0, 'bilevel': 0, 'alt': 0}
    if c != 2:
        s += '1'
        p['profile'] = self.r(4)
        s += ub(p['profile'], 2)
        if p['profile'] in (1, 2):
            p['edge'] = self.r(4)
            s += ub(p['edge'], 2)
        elif p['profile'] == 3:
            p['bilevel'] = 1
            s += '1'
    s += '111' + ub(self.q, 5)
    p['alt'] = self.q
    self.dq = p
    return s

F.Gen.vopdquant = vopdquant
F.Gen.choose_pq = lambda self: 1 + self.r(8)

if __name__ == '__main__':
    args = sys.argv[1:]
    seeds = 4
    if '--seeds' in args:
        i = args.index('--seeds')
        seeds = int(args[i + 1])
        del args[i:i + 2]
    suites = args or ['WMV3', 'fields', 'frames']
    total = ok = 0
    for suite in suites:
        if suite in ('WMV3', 'WVC1'):
            tests = [(lambda sd, n=n, t=suite: F.check(t, n, F.CONFIGS[n], sd, 6, 96, 96), suite + ' ' + n) for n in ('dq1', 'dq2', 'dq1ov', 'bdq')]
        elif suite == 'fields':
            tests = [(lambda sd, n=n: FF.check(n, FF.CONFIGS[n], sd, 3, 64, 64), 'fields ' + n) for n in ('iidq', 'p0dq', 'bdq')]
        else:
            tests = [(lambda sd, n=n: IF.check(n, IF.CONFIGS[n], sd, 3, 64, 64), 'frames ' + n) for n in [k for k in IF.CONFIGS if 'dq' in k][:3]]
        for run, name in tests:
            good = 0
            for sd in range(1, seeds + 1):
                with contextlib.redirect_stdout(io.StringIO()):
                    good += bool(run(sd))
            print('%-14s %d of %d the same' % (name, good, seeds), flush=True)
            ok += good
            total += seeds
    print(ok, 'of', total, 'the same')
