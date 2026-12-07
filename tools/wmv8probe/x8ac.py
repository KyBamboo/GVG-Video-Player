# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8's AC codes, first steps: block 0 under DC table 7 (q < 13), the AC-follows DC code taken as 0000 (level 0,
x8 searches), an AC table's three bits, then AC bits; block 0's residual (against flat 128) read as cosine
coefficients, and where block 1 starts.

  python x8ac.py annotate TABLE [AC BITS]     each flip's first changed block, and block 0's coefficients
"""
import math, sys
import numpy as np
import w8lib as L
import x8lab as X, x8walk as XW

Q = 8
A8 = np.array([[(math.sqrt(1 / 8) if u == 0 else math.sqrt(2 / 8)) * math.cos((2 * x + 1) * u * math.pi / 16)
                for x in range(8)] for u in range(8)])
HDR = '1' + '111' + '0000'


def coefs(f, k=0):
    """Block k's residual against 128 as orthonormal cosine coefficients (rounded), {(v, u): value} the large ones."""
    y, x = (k // 8) * 8, (k % 8) * 8
    d = f[0][y:y + 8, x:x + 8].astype(float) - 128
    c = A8 @ d @ A8.T
    return {(v, u): round(c[v, u], 1) for v in range(8) for u in range(8) if abs(c[v, u]) > 3}


def annotate(bits, q=Q, n=30):
    base = X.frame(bits, q)
    if base is None:
        return 'broken', None
    marks = []
    for i in range(len(HDR), len(HDR) + n):
        r = XW.first_changed(bits + '1' * 0, i, q, base) if i < len(bits) else XW.first_changed(bits + '1' * (i - len(bits) + 1), i, q, base)
        marks.append('%d%s' % (i - len(HDR), '' if r == '0' else '[%s]' % r))
    return ' '.join(marks), base


ESC_TAIL = '1' * 14  # in table 0: an escape that is last


def split_at(bits, n, q=Q, blk=0):
    full = bits + '1' * 8
    base = X.frame(full, q)
    if base is None:
        return None, None
    a, b = XW.first_changed(full, n - 1, q, base), XW.first_changed(full, n, q, base)
    mine = a.isdigit() and int(a) == blk
    past = b not in ('broken', 'none') and not (b.isdigit() and int(b) <= blk)
    return mine and past, base


def walk_ac(table, q=Q, depth=14):
    """AC codes of a table for block 0: [(code, 'last'|'more', coefficients)] (a 'more' code's coefficients include
    the escape tail's)."""
    hdr = HDR + L.ub(table, 3)
    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        ok, base = split_at(hdr + S, len(hdr + S), q)
        if ok:
            out.append((S, 'last', coefs(base)))
            continue
        ok2, base2 = split_at(hdr + S + ESC_TAIL, len(hdr + S + ESC_TAIL), q)
        if ok2:
            out.append((S, 'more', coefs(base2)))
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


T_LAST = '001010'  # table 0: last, level +1 at (1, 0) as block 0's only code (walk_ac)


def walk_ac2(table, q=Q, depth=13, term=T_LAST):
    """AC codes one at a time: 'last' if block 1 starts right after S, 'more' if it starts right after S + term (a
    known last code); coefficients read from block 0. Prefixes deeper than depth are left (escape fields)."""
    hdr = HDR + L.ub(table, 3)
    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        ok, base = split_at(hdr + S, len(hdr + S), q)
        if ok:
            out.append((S, 'last', coefs(base)))
            continue
        ok2, base2 = split_at(hdr + S + term, len(hdr + S + term), q)
        if ok2:
            out.append((S, 'more', coefs(base2)))
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


if __name__ == '__main__' and sys.argv[1] == 'walk2':
    t = int(sys.argv[2])
    codes, left = walk_ac2(t)
    for c, k, co in sorted(codes, key=lambda r: (len(r[0]), r[0])):
        print('  %-14s %-4s %s' % (c, k, ' '.join('%d%d:%+.0f' % (v, u, x) for (v, u), x in sorted(co.items()))))
    print('  %d codes, kraft %.5f, %d left, by prefix: %s' % (len(codes), sum(2.0 ** -len(c) for c, *_ in codes), len(left),
          sorted({s[:6] for s in left})[:12]))
elif __name__ == '__main__' and sys.argv[1] == 'walk':
    t = int(sys.argv[2])
    q = int(sys.argv[3]) if len(sys.argv) > 3 else Q
    codes, left = walk_ac(t, q)
    for c, k, co in sorted(codes, key=lambda r: (len(r[0]), r[0])):
        print('  %-15s %-4s %s' % (c, k, ' '.join('%d%d:%+.0f' % (v, u, x) for (v, u), x in sorted(co.items()))))
    print('  %d codes, kraft %.5f, %d left: %s' % (len(codes), sum(2.0 ** -len(c) for c, *_ in codes), len(left), left[:6]))
elif __name__ == '__main__':
    if sys.argv[1] == 'annotate':
        t = int(sys.argv[2])
        ac = sys.argv[3] if len(sys.argv) > 3 else ''
        bits = HDR + L.ub(t, 3) + ac
        m, base = annotate(bits + '1' * 40)
        print('table %d, AC %r: %s' % (t, ac, m))
        if base is not None:
            print('  block 0 coefficients: %s; block 1 %s' % (coefs(base), XW.block_value(base, 1)))
