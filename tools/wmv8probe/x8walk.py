# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walking WMV 8 X8 codes through Windows' decoder (x8lab.py frames: the X8 flag, the bits, then 1s). The primitive:
first_changed(bits, i) - flipping bit i, the first block whose pixels change (luma blocks in raster order, 'U'/'V'
for chroma), 'none' or 'broken'. A code ends where flips stop changing its block.

  python x8walk.py dc Q TABLE     block 0's DC code tree under DC table TABLE (0-7) at quantiser Q
"""
import sys
import numpy as np
import w8lib as L
import x8lab as X

W, H = 64, 48


def first_changed(bits, i, q, base=None):
    if base is None:
        base = X.frame(bits, q)
    b = list(bits)
    b[i] = '1' if b[i] == '0' else '0'
    f = X.frame(''.join(b), q)
    if f is None:
        return 'broken'
    if base is None:
        return 'fixed'
    for pl, n, name in ((0, W // 8, ''), (1, W // 16, 'U'), (2, W // 16, 'V')):
        d = np.argwhere(f[pl].astype(int) != base[pl])
        if len(d):
            k = min((y // 8) * n + x // 8 for y, x in d)
            yield_ = '%s%d' % (name, k)
            return yield_
    return 'none'


def block_value(f, k=0, pl=0):
    n = (W if pl == 0 else W // 2) // 8
    y, x = (k // n) * 8, (k % n) * 8
    b = f[pl][y:y + 8, x:x + 8].astype(int)
    return '%d' % b[0, 0] if (b == b[0, 0]).all() else 'tex %.1f' % b.mean()


def boundary(prefix, start, q, limit=24, blk=0):
    """The first position from `start` whose flip changes something past block `blk` first (the next block's start)."""
    bits = prefix + '1' * limit
    base = X.frame(bits, q)
    if base is None:
        return None, None
    for p in range(start, start + limit):
        r = first_changed(bits, p, q, base)
        if r not in ('broken', 'none') and not (r.isdigit() and int(r) <= blk):
            return p, base
    return None, base


def walk_dc(q, table, depth=12):
    hdr = '1' + L.ub(table, 3)
    frontier = ['0', '1']
    leaves = []
    while frontier:
        S = frontier.pop(0)
        p, base = boundary(hdr + S, len(hdr + S), q)
        if base is None:
            print('  %-14s broken' % S)
            continue
        val = block_value(base, 0)
        if p == len(hdr + S):
            leaves.append((S, val))
            print('  %-14s ends: block 0 %s' % (S, val), flush=True)
        elif len(S) < depth:
            print('  %-14s goes on (block 1 at +%s, block 0 %s)' % (S, None if p is None else p - len(hdr + S), val), flush=True)
            frontier += [S + '0', S + '1']
    return leaves


def ends(hdr, S, q, blk=0):
    """(whether the next block starts right after hdr + S, block blk's value)"""
    p, base = boundary(hdr + S, len(hdr + S), q, limit=3, blk=blk)
    if base is None:
        return None, None
    return p == len(hdr + S), block_value(base, blk)


def walk_classes(hdr, q, depth=16, max_extra=10, blk=0):
    """Final DC class codes after hdr (block 0's code): each class a code, n extra bits (as a number), a sign bit
    (none for level 0). Returns [(code, n_extra, value with extras 0 and sign 0, with extras all 1)] and the
    prefixes left (broken or too deep)."""
    classes, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        e, v = ends(hdr, S, q, blk)
        if e is None:
            left.append((S, 'broken'))
            continue
        if e:
            classes.append((S, -1, v, v))  # (no sign: level 0)
            continue
        found = None
        for n in range(0, max_extra + 1):
            e0, v0 = ends(hdr, S + '0' * n + '0', q, blk)
            if not e0:
                continue
            e1, v1 = ends(hdr, S + '1' * n + '0', q, blk)
            e2, v2 = ends(hdr, S + '0' * n + '1', q, blk)
            if e1 and e2:
                found = (S, n, v0, v1, v2)
            break
        if found:
            classes.append(found[:4])
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append((S, 'deep'))
    return classes, left


NF_TAIL = '000' + '1' * 14  # AC table 0, then 14 1s: one coefficient (an escape), last (x8ac.py)


def kind(hdr, S, q, blk=0):
    """What hdr + S leaves block blk as: ('final', value) if the next block starts right after it, ('ac', value) if
    it does after NF_TAIL (S a complete AC-follows code), else (None, None); ('broken', None) if neither decodes."""
    def split_at(bits, n):
        """Whether the bit at n - 1 is block blk's and the bit at n the next block's."""
        full = bits + '1' * 8
        base = X.frame(full, q)
        if base is None:
            return None, None
        a, b = first_changed(full, n - 1, q, base), first_changed(full, n, q, base)
        mine = lambda r: r.isdigit() and int(r) == blk
        past = lambda r: r not in ('broken', 'none') and not (r.isdigit() and int(r) <= blk)
        return mine(a) and past(b), base

    ok, base = split_at(hdr + S, len(hdr + S))
    if ok:
        return 'final', block_value(base, blk)
    ok2, base2 = split_at(hdr + S + NF_TAIL, len(hdr + S + NF_TAIL))
    if ok2:
        return 'ac', block_value(base2, blk)
    e = base is not None
    if not e and base2 is None:
        return 'broken', None
    return None, None


def walk_dc2(hdr, q, depth=18, max_extra=10, blk=0):
    """DC codes, both halves: [(code, 'final'|'ac', extra bits (-1: level 0, no sign), value at extras 0 sign 0,
    at extras all 1)]; prefixes left over."""
    out, left = [], []
    frontier = ['0', '1']
    while frontier:
        S = frontier.pop(0)
        k, v = kind(hdr, S, q, blk)
        if k in ('final', 'ac'):
            out.append((S, k, -1, v, v))
            continue
        found = None
        for n in range(0, max_extra + 1):
            k0, v0 = kind(hdr, S + '0' * n + '0', q, blk)
            if k0 not in ('final', 'ac'):
                continue
            k1, v1 = kind(hdr, S + '1' * n + '0', q, blk)
            k2, v2 = kind(hdr, S + '0' * n + '1', q, blk)
            if k1 == k0 and k2 == k0:
                found = (S, k0, n, v0, v1)
            break
        if found:
            out.append(found)
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
        else:
            left.append(S)
    return out, left


if __name__ == '__main__' and sys.argv[1] == 'dc2':
    q, t = int(sys.argv[2]), int(sys.argv[3])
    cl, left = walk_dc2('1' + L.ub(t, 3), q)
    for c, k, n, v0, v1 in sorted(cl, key=lambda r: (r[1], len(r[0]), r[0])):
        print('  %-18s %-5s %s' % (c, k, 'level 0: %s' % v0 if n < 0 else '%d extra bits: %s .. %s' % (n, v0, v1)))
    print('  kraft %.6f, left %s' % (sum(2.0 ** -len(c) for c, *_ in cl), left[:8]))
elif __name__ == '__main__':
    if sys.argv[1] == 'dc':
        walk_dc(int(sys.argv[2]), int(sys.argv[3]), depth=int(sys.argv[4]) if len(sys.argv) > 4 else 7)
    elif sys.argv[1] == 'classes':
        q, t = int(sys.argv[2]), int(sys.argv[3])
        cl, left = walk_classes('1' + L.ub(t, 3), q)
        kraft = sum(2.0 ** -len(c) for c, *_ in cl)
        for c, n, v0, v1 in cl:
            print('  %-16s %s' % (c, 'level 0: %s' % v0 if n < 0 else '%d extra bits: %s .. %s' % (n, v0, v1)))
        print('  left: %s; kraft of the class codes %.6f' % (left, kraft))
