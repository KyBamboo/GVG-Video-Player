# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 coefficient counts, one thing at a time (x8_estrun.py's syntax search): block 0's count swept 1-15 with
blocks 1-3 given counts B, then block 4 (row 1, column 0) and block 5 with 18 codes: where each switches."""
import sys
import x8w as W
import x8_estrun as E

B = [int(v) for v in sys.argv[1].split(',')] if len(sys.argv) > 1 else [1, 1, 1]
for K0 in range(1, 16):
    state = dict(orient=False, mode3=False)
    bits = '0' + '010' + '001' + '0' + '110' + E.ac(K0, 99, False)
    res = []
    for blk, K in ((1, B[0]), (2, B[1]), (3, B[2]), (4, 18), (5, 18)):
        r = E.block(bits, blk, K, state)
        if r is None or r[0] == 'several':
            res.append('?' if r is None else ('several', [c['s'] for b_, c in r[1]]))
            break
        bits, ch = r
        state['orient'] |= ch['orient']
        state['mode3'] |= ch['s'] is not None
        res.append((ch['s'], 'o' if ch['orient'] else '', 'd' if ch['dcbits'] else ''))
    print('K0 %2d: blocks 1-5 %s' % (K0, res), flush=True)
