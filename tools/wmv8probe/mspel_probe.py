# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's sub-pixel switch (the first), with the P header's bit 1: one inter macroblock (nothing coded) with a
vector; where the bits go (an extra bit per macroblock?), and what Windows makes of half-pixel vectors compared with
bilinear interpolation.

  python mspel_probe.py
"""
import json, os
import numpy as np
import w8lib as L, w8p

MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MVC = {tuple(v): c for c, v in MV['0']['codes'].items()}
INTER0 = '001'  # table A (selector 0 at q <= 10)

ref = w8p.Ref8(6, 5, seed=2, mspel=1)
mbx, mby = 2, 2
k = mby * 6 + mbx


def frame(mb_bits, mspel=1):
    return ref.pf('1' + L.ub(6, 5) + ref.skip_cols({(mbx, mby)}) + '0' + str(mspel) + '0' + '0' + '0' + mb_bits)


if __name__ == '__main__':
    for v in ((4, 2), (-6, 4)):
        for name, b in (('code mv', INTER0 + MVC[v]), ('code mv 0', INTER0 + MVC[v] + '0'), ('code mv 1', INTER0 + MVC[v] + '1'),
                        ('code 0 mv', INTER0 + '0' + MVC[v])):
            f = frame(b)
            print('whole-pixel vector %s, %-10s: %s' % (v, name, 'moved exactly' if ref.moved_by(f, mbx, mby, v) else
                                                         ('no picture' if f is None else 'other')))
