# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The escape's third form (escape code, then 00) in luma table 0: last (1); first in the frame, the level length
(at quantiser q < 8 3 bits, 0 meaning 8 + 1 more bit; at q >= 8 unary, 2 plus the zeros before a 1, up to 8) and the
run length (2 bits, plus 3); then run, sign (1), level. Later escapes reuse the lengths (esc3_lengths.py found the
order). Each case prints what Windows' block holds against the expectation.

  python esc3_check.py [Q]
"""
import sys
import ac_codes as A
import w8lib as L

ESC = '0010110'  # luma table 0
T = A.Table(0)
Q = A.Q


def mode3(last, run, sign, level, ll, rl, header=True, q=Q):
    s = ESC + '00' + str(last)
    if header:
        if q < 8:
            s += L.ub(ll, 3) if ll < 8 else '000' + L.ub(ll - 8, 1)
        else:
            s += '0' * (ll - 2) + ('1' if ll < 8 else '')
        s += L.ub(rl - 3, 2)
    return s + L.ub(run, rl) + str(sign) + L.ub(level, ll)


def show(name, bits, expect):
    got = T.coefs(bits)
    print('%-52s %-26s %s' % (name, got, 'ok' if got == expect else 'expected %s' % expect))


# (1,0) is scan place 1, (0,1) 2, (0,2) 3, (1,1) 4 (data/scans.json: intra)
show('last, run 0, +7, lengths 5 / 4', mode3(1, 0, 0, 7, 5, 4), {(1, 0): 7})
show('last, run 0, -7', mode3(1, 0, 1, 7, 5, 4), {(1, 0): -7})
show('last, run 2, +3', mode3(1, 2, 0, 3, 5, 4), {(0, 2): 3})
show('last, run 3, +20, lengths 6 / 3', mode3(1, 3, 0, 20, 6, 3), {(1, 1): 20})
show('lengths 8 / 6', mode3(1, 1, 0, 100, 8, 6), {(0, 1): 100})
show('lengths 9 / 6', mode3(1, 1, 0, 300, 9, 6), {(0, 1): 300})
show('lengths 2 / 3', mode3(1, 0, 0, 2, 2, 3), {(1, 0): 2})
show('not last, run 0, +5, then 1010 0 (run 0, 1)', mode3(0, 0, 0, 5, 4, 3) + '1010' + '0', {(1, 0): 5, (0, 1): 1})
show('two escapes: the second without lengths',
     mode3(0, 0, 0, 5, 4, 3) + mode3(1, 0, 0, 9, 4, 3, header=False), {(1, 0): 5, (0, 1): 9})
show('two escapes: the second with lengths again (expected broken)',
     mode3(0, 0, 0, 5, 4, 3) + mode3(1, 0, 0, 9, 4, 3), None)
