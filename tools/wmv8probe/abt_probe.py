# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's transform-size switch (the third), frame-wide type 1 or 2 (header bits 110 / 111): one inter macroblock
(vector 0) with block 0 alone coded; candidate prefixes before the coefficient codes (chroma intra table 0's 11:
run 0, level 1, last), and where Windows puts the residual (output minus reference) in block 0: rows or columns
touched, flat or not.

  python abt_probe.py
"""
import json, os
import numpy as np
import w8lib as L, w8p, w8pframe as P

MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MV0 = next(c for c, v in MV['0']['codes'].items() if v == [0, 0])
ref = w8p.Ref8(3, 3, seed=1, abt=1)
k, mbx, mby = 4, 1, 1
Q = 6
CODE = P.TABLES[P.table_for(Q, 0)][(0, 0b100000)]


def frame(abt_bits, blk):
    return ref.pf('1' + L.ub(Q, 5) + ref.skip_cols({(mbx, mby)}) + '0' + abt_bits + '0' + '0' + '0' + CODE + MV0 + blk)


def residual(f):
    if f is None:
        return None
    return f[0][16:24, 16:24].astype(int) - ref.planes[0][16:24, 16:24]


def describe(d):
    if d is None:
        return 'no picture'
    rows = [i for i in range(8) if d[i].any()]
    cols = [j for j in range(8) if d[:, j].any()]
    vals = sorted(set(d[d != 0].tolist()))
    return 'rows %s cols %s values %s' % (rows, cols, vals if len(vals) < 5 else '%d values' % len(vals))


if __name__ == '__main__':
    one = '11' + '0'          # run 0 level 1 last
    two = '11' + '0' + '11' + '0'
    for abt in ('110', '111'):
        for pre in ('', '0', '1', '00', '01', '10', '11', '000', '001', '010', '011'):
            print('type %s, prefix %-4s: one code: %-40s two codes: %s' % (
                abt, pre, describe(residual(frame(abt, pre + one))), describe(residual(frame(abt, pre + two)))))
