# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block 1's AC after each orientation code (table 00): read with block 0's AC table straight away (the same mode),
or after three new table bits (another mode's first use)?"""
import sys, os, json, random
import numpy as np
import x8w as W

Q = 9
W.setsize(32, 16)
ORIENT00 = ['0', '100', '101', '1100', '1101', '11101', '111000', '111001', '111100', '111101', '111110', '111111']
PRE = '1' + '010' + '001' + '0' + '110'
ESC4 = '111101111'
rng = random.Random(5)
for n0 in (1, 2, 5):
    places = sorted(rng.sample(range(1, 30), n0))
    s, pos = '', 0
    for i, p in enumerate(places):
        s += ESC4 + W.ub(rng.randrange(2, 5), 4) + W.ub(p - pos - 1, 6) + ('1' if i == n0 - 1 else '0') + rng.choice('01')
        pos = p
    b0 = PRE + s
    print('block 0 with %d coefficients, ends %s' % (n0, W.ends_at(b0, len(b0), Q, 0)))
    for k, oc in enumerate(ORIENT00):
        res = []
        for name, ac in (('same', '10110'), ('bits 110', '110' + '10110'), ('bits 000', '000' + '1010')):
            b = b0 + '00' + oc + '001' + '0' + ac
            f = W.frame(b, Q)
            ok = f is not None and W.ends_at(b, len(b), Q, 1)
            if ok:
                res.append(name)
        print('   code %2d %-7s: %s' % (k, oc, res))
