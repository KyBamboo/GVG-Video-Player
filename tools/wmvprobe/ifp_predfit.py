# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Fits vector prediction rules of interlaced frame P pictures to ifp_pred.py's measurements: candidates from the blocks
above (A), above right (B) and left (C) of each predicted block, as frame or field vectors, then a choice among them.

  python ifp_predfit.py [2mv|1mv|4mv|4mvf] [--show N]
"""
import json, os, sys, itertools

HERE = os.path.dirname(os.path.abspath(__file__))

def median3(a, b, c):
    return sorted((a, b, c))[1]

def grid_of(rec):
    """Luma block grid: (bx, by) -> ('frame'|'field'|'intra', mv); field MBs keep (column, parity) -> mv."""
    g = {}
    for key, (kind, m) in rec.items():
        if key == 'test':
            mx, my = TEST
        else:
            mx, my = map(int, key.split(','))
        if not m and kind != 'intra':
            continue
        for n in range(4):
            bx, by = 2 * mx + (n & 1), 2 * my + (n >> 1)
            if kind == 'intra':
                g[(bx, by)] = ('intra', None)
            elif kind in ('skip', '1mv'):
                g[(bx, by)] = ('frame', tuple(m['frame'][0]) if m['frame'] else None)
            elif kind == '4mv':
                v = m['b%d' % n]
                g[(bx, by)] = ('frame', tuple(v[0]) if v else None)
            elif kind == '2mv':
                v = m['top' if n < 2 else 'bottom']
                g[(bx, by)] = ('field', tuple(v[0]) if v else None)
            elif kind == '4mvf':
                v = m['f%d' % n]
                g[(bx, by)] = ('field', tuple(v[0]) if v else None)
    return g

def cand(g, bx, by, field, parity, avg_round):
    """The candidate a block offers: None if not there or intra."""
    e = g.get((bx, by))
    if e is None:
        e = ('frame', (0, 0))  # skipped macroblocks not measured are zero here (nothing else moves)
    if e[0] == 'intra' or e[1] is None:
        return None
    if e[0] == 'frame':
        return e[1]
    top = g.get((bx, by & ~1))[1]
    bot = g.get((bx, by | 1))[1]
    if field:
        return top if parity == 0 else bot
    return tuple((t + b + avg_round) >> 1 for t, b in zip(top, bot))

def same_field(v):
    return (v[1] >> 2) & 1 == 0

def choose(cands, field, rule2, tie):
    av = [c for c in cands if c is not None]
    if field:
        same = [c for c in cands if c is not None and same_field(c)]
        opp = [c for c in cands if c is not None and not same_field(c)]
        if len(same) > len(opp) or (len(same) == len(opp) and tie == 'same'):
            pool_full = [c if (c is not None and same_field(c)) else None for c in cands]
        else:
            pool_full = [c if (c is not None and not same_field(c)) else None for c in cands]
        av = [c for c in pool_full if c is not None]
        cands = pool_full
    if len(av) == 3:
        return tuple(median3(*[c[k] for c in av]) for k in range(2))
    if len(av) == 0:
        return (0, 0)
    if len(av) == 1:
        return av[0]
    a, b, c = cands
    if rule2 == 'C>A>B':
        order = [c, a, b]
    elif rule2 == 'A>C>B':
        order = [a, c, b]
    elif rule2 == 'median0':
        return tuple(median3(*[(x[k] if x is not None else 0) for x in cands]) for k in range(2))
    else:
        order = [c, b, a]
    return next(x for x in order if x is not None)

TEST = (2, 2)
MBW = 6

def bcol(bx, col, top_row, edge):
    """B's column for a block in column bx (col of its macroblock): None if there's none."""
    if not top_row:
        return bx + 1 if col == 0 else bx - 1
    c = bx + (2 if col == 0 else 1)
    if c < 2 * MBW:
        return c
    return bx - 1 if edge == 'left' else None

def predict_test(rec, kind, field_avg, rule2, tie, edge='left'):
    g = grid_of(rec)
    tx, ty = TEST
    X, Y = 2 * tx, 2 * ty
    def B(bx, col, by, field, p, top_row=True):
        c = bcol(bx, col, top_row, edge)
        return cand(g, c, by, field, p, field_avg) if c is not None else None
    out = {}
    if kind == '1mv':
        A, Bc, C = cand(g, X, Y - 1, False, 0, field_avg), B(X, 0, Y - 1, False, 0), cand(g, X - 1, Y, False, 0, field_avg)
        out['frame'] = choose([A, Bc, C], False, rule2, tie)
    elif kind == '2mv':
        for p, name in ((0, 'top'), (1, 'bottom')):
            A, Bc, C = cand(g, X, Y - 1, True, p, field_avg), B(X, 0, Y - 1, True, p), cand(g, X - 1, Y + p, True, p, field_avg)
            out[name] = choose([A, Bc, C], True, rule2, tie)
    elif kind == '4mv':
        for n in range(4):
            bx, by = X + (n & 1), Y + (n >> 1)
            A, Bc, C = cand(g, bx, by - 1, False, 0, field_avg), B(bx, n & 1, by - 1, False, 0, n < 2), cand(g, bx - 1, by, False, 0, field_avg)
            out['b%d' % n] = choose([A, Bc, C], False, rule2, tie)
    else:
        for n in range(4):
            p, col = n >> 1, n & 1
            bx = X + col
            A, Bc, C = cand(g, bx, Y - 1, True, p, field_avg), B(bx, col, Y - 1, True, p), cand(g, bx - 1, Y + p, True, p, field_avg)
            out['f%d' % n] = choose([A, Bc, C], True, rule2, tie)
    return out
if __name__ == '__main__':
    a = sys.argv[1:]
    kind = a[0] if a and not a[0].startswith('-') else '2mv'
    show = int(a[a.index('--show') + 1]) if '--show' in a else 0
    if '--at' in a:
        TEST = tuple(map(int, a[a.index('--at') + 1].split(',')))
    data = json.load(open(os.path.join(HERE, 'data', 'ifp_pred_%s%s.json' % (kind, '' if TEST == (2, 2) else '_%d%d' % TEST))))
    results = []
    for field_avg, rule2, tie, edge in itertools.product((0, 1), ('C>A>B', 'A>C>B', 'C>B>A', 'median0'), ('same', 'opp'), ('left', 'none')):
        good = 0
        bad = []
        for rec in data:
            want = {k: tuple(v[0]) for k, v in rec['test'][1].items() if v}
            got = predict_test(rec, kind, field_avg, rule2, tie, edge)
            ok = all(got.get(k) == v for k, v in want.items())
            good += ok
            if not ok:
                bad.append((rec, got))
        results.append((good, field_avg, rule2, tie + ', right edge B ' + edge, bad))
    results.sort(key=lambda r: -r[0])
    for good, fa, r2, tie, bad in results[:6]:
        print('%d of %d: field average +%d, two candidates %s, tie %s' % (good, len(data), fa, r2, tie))
    for rec, got in results[0][4][:show]:
        print('MISS', rec, 'predicted', got)

