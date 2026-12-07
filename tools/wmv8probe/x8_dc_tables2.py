# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the eight DC tables below q 13, every code read in block 1 (its own three table bits after a flat block
0) next to a block 0 at 0 (positive levels) and at 255 (negative), at q 8 where a DC-only level L moves the block
by exactly L: the code tree walked (x8w.walk_dc), then every class's every extra-bit value and sign read back
(final: block 1's value; AC follows: its DC coefficient, q L, through the AC tail).

  python x8_dc_tables2.py [TABLES]     writes data/x8_dc_lq.json: {table: [(bits, 'final'|'ac', level)]}
"""
import sys, os, json, time
import numpy as np
import x8w as W
import idct_fit as F

Q = 8
B0 = {'dark': '0' + '000' + '010000100110' + '1111111',     # DC table 0 final level -128: block 0 = 0
      'bright': '0' + '000' + '010000100110' + '1111110'}   # level +128: 255
TAIL = '110' + '10110'   # AC table 6 (block 1's first AC: three bits), last run 0 level 1


def leaves(t, ctx):
    hdr = ctx + W.ub(t, 3)
    codes, left = W.walk_dc(hdr, Q, blk=1, tail=TAIL, depth=24, max_extra=8)
    return codes, left


def read(ctx, t, bits, kind):
    """The level a DC code gives block 1 (None if unreadable)."""
    hdr = ctx + W.ub(t, 3) + bits
    f = W.frame(hdr + (TAIL if kind == 'ac' else ''), Q)
    if f is None:
        return None
    base = 0 if ctx == B0['dark'] else 255
    if kind == 'final':
        v = int(f[0][0, 8])
        if not (f[0][:8, 8:16] == v).all():
            return None
        return v - base
    blk = f[0][:8, 8:16].astype(int)
    est = int(round(blk.mean() - base))
    hits = []
    for L in range(est - 40, est + 41):
        c = np.zeros((8, 8), int)
        c[0, 0] = Q * L
        c[1, 0] = W.ac_mag(Q, 1)   # the tail: run 0 level 1 at (1, 0)
        if np.array_equal(np.clip(base + F.mpeg2_ref(c), 0, 255), blk):
            hits.append(L)
    return hits[0] if len(hits) == 1 else (None if not hits else ('several', hits[0], hits[-1]))


if __name__ == '__main__':
    W.setsize(16, 16)
    W.STRICT[0] = False
    tables = [int(x) for x in sys.argv[1].split(',')] if len(sys.argv) > 1 else range(8)
    path = os.path.join(W.L.DATA, 'x8_dc_lq.json')
    out = json.load(open(path)) if os.path.exists(path) else {}
    for t in tables:
        t0 = time.time()
        res = []
        for name in ('dark', 'bright'):
            codes, left = leaves(t, B0[name])
            for c, k, n, _ in codes:
                for e in range(2 ** n) if n >= 0 else [None]:
                    for s in ('0', '1') if n >= 0 else ['']:
                        bits = c + ('' if e is None else W.ub(e, n)) + s
                        lv = read(B0[name], t, bits, k)
                        res.append((name, bits, k, lv))
            print('table %d %s: %d classes, %d left, %.0f s' % (t, name, len(codes), len(left), time.time() - t0), flush=True)
        out[str(t)] = res
        json.dump(out, open(path, 'w'))
