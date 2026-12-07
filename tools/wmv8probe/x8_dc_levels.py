# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: every code of a DC table set given its level. The trees come from x8_dc_walk3.py (classes: code, kind,
extra bits); each leaf (code + extra bits + sign) is read in block 0 at quantiser Q (8 below 13: a DC-only level L
moves the block by exactly L): the final half by the block's value, the AC-follows half by its DC coefficient q L
(the block's clip(128 + transform) tried exactly with the tail's coefficient). Leaves that saturate are filled in:
within each class their levels run on by the extra bits from the ones read, and classes left wholly unread take the
levels no other code has, by size.

  python x8_dc_levels.py TREES Q TAIL TAILMAG OUT
    e.g. x8_dc_w3_q6.json 8 11010110 23 x8_dc_lq.json    (tail: AC table 6, last run 0 level 1 at (1, 0))
"""
import sys, os, json
import numpy as np
import x8w as W
import idct_fit as F


def read_final(f):
    b = f[0][:8, :8].astype(int)
    v = int(b[0, 0])
    if not (b == v).all() or v in (0, 255):
        return None
    return v - 128


def read_ac(f, q, tailmag):
    b = f[0][:8, :8].astype(int)
    if (b == 0).all() or (b == 255).all():
        return None
    est = int(round((b.mean() - 128) * 8 / q))
    hits = []
    for L in range(est - 4, est + 5):
        c = np.zeros((8, 8), int)
        c[0, 0] = q * L
        c[1, 0] = tailmag
        if np.array_equal(np.clip(128 + F.mpeg2_ref(c), 0, 255), b):
            hits.append(L)
    return hits[0] if len(hits) == 1 else None


def levels(tree, q, tail, tailmag, t):
    leaves = []
    for c, k, n, _ in tree['codes']:
        cls = []
        for e in (range(2 ** n) if n >= 0 else [None]):
            for s in (('0', '1') if n >= 0 else ('',)):
                bits = c + ('' if e is None else W.ub(e, n)) + s
                f = W.frame('0' + W.ub(t, 3) + bits + (tail if k == 'ac' else ''), q)
                lv = None if f is None else (read_final(f) if k == 'final' else read_ac(f, q, tailmag))
                if k == 'final' and lv is not None and abs(lv) <= 1:
                    lv = None   # levels -1..1 take another path; placed by elimination below
                cls.append([bits, k, lv, e, s])
        leaves.append((c, k, n, cls))
    return leaves


def fill(leaves):
    """Within each class, level = sign * (base + e) where the reads agree; parts that disagree split by the top bit."""
    def solve(items, n):
        known = [(e, s, lv) for bits, k, lv, e, s in items if lv is not None]
        bases = set((abs(lv) - e) for e, s, lv in known if (lv > 0) == (s == '0'))
        if len(bases) == 1 and all((lv > 0) == (s == '0') for e, s, lv in known):
            base = bases.pop()
            for it in items:
                it[2] = (base + it[3]) * (1 if it[4] == '0' else -1)
            return True
        if n <= 0:
            return False
        half = 2 ** (n - 1)
        lo = [it for it in items if it[3] < half]
        hi = [it for it in items if it[3] >= half]
        for it in hi:
            it[3] -= half
        a, b = solve(lo, n - 1), solve(hi, n - 1)
        for it in hi:
            it[3] += half
        return a and b
    for c, k, n, cls in leaves:
        if n >= 0:
            solve(cls, n)
    return leaves


if __name__ == '__main__':
    trees, q, tail, tailmag, outname = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), sys.argv[5]
    W.setsize(16, 16)
    T = json.load(open(os.path.join(W.L.DATA, trees)))
    out = {}
    for t in sorted(T, key=int):
        lv = fill(levels(T[t], q, tail, tailmag, int(t)))
        rows = [(bits, k, l) for c, k, n, cls in lv for bits, k, l, e, s in cls]
        for kind in ('final', 'ac'):
            got = sorted(l for b, k, l in rows if k == kind and l is not None)
            pos = sorted(l for l in got if l > 0)
            missing = sorted(set(range(1, max(pos + [1]) + 1)) - set(pos))
            dup = len(got) - len(set(got))
            print('table %s %-5s: %d codes, %d read, levels up to %d, missing %s, duplicates %d, unknown %s' % (
                t, kind, sum(1 for b, k, l in rows if k == kind), len(got), max(pos + [0]), missing[:8], dup,
                [b for b, k, l in rows if k == kind and l is None][:6]), flush=True)
        out[t] = rows
    json.dump(out, open(os.path.join(W.L.DATA, outname), 'w'))
