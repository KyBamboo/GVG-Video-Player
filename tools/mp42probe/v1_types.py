# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Version 1's macroblock type codes against Windows with random payloads (random quantisers, DC differences and
coefficient places every time, so no picture left over from an earlier decode can pass for a match): which of
H.263's mcbpc codes Windows reads as intra macroblocks, in P frames and key frames.

    py -3.11 v1_types.py

Found: in P frames every code but plain inter's (types 1-4, and the stuffing code as pattern 0), each with its
chroma pattern and no quantiser change read; in key frames types 3 and 4, the stuffing code refused."""
import random
import numpy as np
import m2key as K, m2p as P, m2lib as M2, type_walk as T
rng = random.Random(77)
TI, TC = K.TABLES['intra'], K.TABLES['inter']
def intra_pay(cbpc, key):
    diffs = [rng.randrange(-30, 31) for _ in range(6)]
    vals, p = [], [128, 128, 128]
    for k, d in enumerate(diffs):
        pl = 0 if k < 4 else k - 3
        p[pl] += d; vals.append(p[pl])
    blks = [0] + ([4] if cbpc & 2 else []) + ([5] if cbpc & 1 else [])
    run = rng.randrange(0, 5)
    bits = K.E.CBPY[8 if key else 7]
    want = []
    for k in range(6):
        t = TI if k < 4 else TC
        bits += K.dc_bits(diffs[k], k >= 4) + (t.code[(1, run, 1)] + '0' if k in blks else '')
        want.append(np.clip(T.residual(1 + run, 1, 8 * vals[k]), 0, 255) if k in blks else np.full((8, 8), vals[k] & 255))
    return bits, want
def test(code, cbpc, key, n=3):
    ok = 0
    for _ in range(n):
        q = rng.randrange(2, 31); T.Q = q
        grey = K.Key2(1, 1, q, random.Random(1), coded_odds=0, dc_range=0, version=1)
        pay, want = intra_pay(cbpc, key)
        units = [K.i_header(q, 23, 1) + code + pay] if key else [K.i_header(q, 23, 1) + grey.frame_bits(), P.p_header(q, 1, 1, False) + '0' + code + pay]
        fr, _, _ = M2.decode(units, 16, 16, 'MPG4')
        ok += len(fr) == len(units) and all(np.array_equal(x.astype(int), np.asarray(y, int)) for x, y in zip(T.blocks(fr[-1]), want))
    return ok
print('P frames (H.263 Table 8 codes):')
for (typ, cbpc), code in sorted(P.H263_MCBPC_P.items()):
    if typ == 0: continue
    print('  type %d pattern %d %-10s intra-exact %d of 3' % (typ, cbpc, code, test(code, cbpc, False)))
print('  stuffing 000000001 as intra pattern 0:', test('000000001', 0, False))
print('key frames:')
for (typ, cbpc), code in sorted(K.E.MCBPC_I.items()):
    print('  type %d pattern %d %-10s intra-exact %d of 3' % (typ, cbpc, code, test(code, cbpc, True)))
print('  stuffing 000000001 as intra pattern 0:', test('000000001', 0, True))
