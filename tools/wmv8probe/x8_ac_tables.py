# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: one set of eight AC tables walked through Windows' decoder, the whole way (x8w.py's primitives):
terminators (two short last codes), the walk (walk_ac2), the holes tested as escapes (code, level of 4/5/7 bits as
value + 1, run 6, last, sign; a 5-bit fit is two escapes, code + 0 and code + 1), the holes walked deeper (escapes
skipped) and last with one terminator (runs 61-62 leave no room for the second).

  python x8_ac_tables.py NAME Q PREFIX [BLOCK] [W H] [TABLES]
    PREFIX: the frame's bits up to the AC table's three bits (block BLOCK's AC table, default 0)
    writes data/x8_ac_NAME.json: {table: {T1, T2, codes: [(code, last, run, level)], esc: [(code, level bits)],
    holes: [...]}}
"""
import sys, os, json, time
import x8w as W

SCAN = [tuple(p) for p in json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data', 'x8_scan0.json')))]


def holes(codes):
    codes = set(codes)
    out = []

    def rec(p):
        if p in codes:
            return
        if not any(c.startswith(p) for c in codes):
            out.append(p)
            return
        rec(p + '0')
        rec(p + '1')
    rec('')
    return out


def level(q, m):
    return (abs(m) - ((q - 1) | 1)) // (2 * q)


def terminators(hdr, q, blk, scan, depth=12):
    lasts = W.last_codes(hdr, q, blk, depth=9)
    if len(lasts) < 4:
        lasts = W.last_codes(hdr, q, blk, depth=depth)
    one = [(c, {p: v for p, v in (co or {}).items() if p != (0, 0)}) for c, co in lasts]
    one = [(c, co) for c, co in one if len(co) == 1]

    def pick(pos):
        for c, co in sorted(one, key=lambda r: len(r[0])):
            (p, v), = co.items()
            if p == pos and v > 0:
                return c
    return pick(scan[1]), pick(scan[2])


def esc_fits(hdr, q, blk, code, n, T1, scan):
    for lv, run, last, sign in ((0, 0, 1, 0), (2, 5, 1, 1), (min(2 ** n - 1, 9), 20, 1, 0), (1, 40, 1, 1),
                                (3, 61, 1, 0), (0, 3, 0, 0)):
        b = hdr + code + W.ub(lv, n) + W.ub(run, 6) + str(last) + str(sign) + ('' if last else T1)
        f = W.frame(b, q)
        if f is None or not W.ends_at(b, len(b), q, blk):
            return False
        co = {p: v for p, v in (W.sparse(f, q, blk) or {}).items() if p != (0, 0)}
        want = (-1 if sign else 1) * W.ac_mag(q, lv + 1)
        if co.get(scan[run + 1]) != want or len(co) != (1 if last else 2):
            return False
    return True


def single_term(hdr, q, blk, T1, starts, skip, scan, depth=26):
    found, frontier = [], list(starts)
    while frontier:
        S = frontier.pop(0)
        if any(S.startswith(s) for s in skip):
            continue
        res = []
        for s in '01':
            b = hdr + S + s
            if W.frame(b, q) is not None and W.ends_at(b, len(b), q, blk):
                res.append(('last', {p: x for p, x in (W.sparse(W.frame(b, q), q, blk) or {}).items() if p != (0, 0)}))
                continue
            b1 = b + T1
            if W.frame(b1, q) is not None and W.ends_at(b1, len(b1), q, blk):
                res.append(('more', {p: x for p, x in (W.sparse(W.frame(b1, q), q, blk) or {}).items() if p != (0, 0)}))
                continue
            res.append(None)
        if all(res) and res[0][0] == res[1][0]:
            c0, c1 = res[0][1], res[1][1]
            own = [p for p in c0 if c0.get(p) == -c1.get(p, 0)]
            if len(own) == 1:
                found.append((S, res[0][0], own[0], c0[own[0]]))
                continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
    return found


def table(prefix, t, q, blk=0, scan=SCAN, qdeep=None, log=print):
    t0 = time.time()
    hdr = prefix + W.ub(t, 3)
    T1, T2 = terminators(hdr, q, blk, scan)
    if not T1 or not T2:
        log('table %d: no terminators (%s, %s)' % (t, T1, T2))
        return dict(error='no terminators', T1=T1, T2=T2)
    c1 = W.sparse(W.frame(hdr + T1, q), q, blk) or {}
    c2 = W.sparse(W.frame(hdr + T2, q), q, blk) or {}
    W.CLIP.clear()
    W.CLIP.update(scan=scan, dc=c1.get((0, 0), 0), tails={T1: (0, c1[scan[1]]), T2: (1, c2[scan[2]])})
    codes, left = W.walk_ac2(hdr, q, T1, T2, blk=blk, depth=17)
    out = [(c, k, list(p), level(q, m)) for c, k, p, m in codes]
    # escapes
    esc, todo = [], holes([c for c, *_ in out])
    while todo:
        h = todo.pop(0)
        ok = [n for n in (4, 5, 7) if esc_fits(hdr, q, blk, h, n, T1, scan)]
        if ok == [5] or (5 in ok and 4 not in ok):
            for c, n in ((h + '0', 4), (h + '1', 7)):
                if esc_fits(hdr, q, blk, c, n, T1, scan):
                    esc.append((c, n))
        elif ok:
            esc.append((h, ok[0]))
        elif len(h) < 16:
            todo += [h + '0', h + '1']
    skip = [c for c, n in esc]
    # deeper, at qdeep (less clipping)
    qd = qdeep or q
    hs = holes([c for c, *_ in out] + skip)
    deep, left = W.walk_ac2(hdr, qd, T1, T2, blk=blk, depth=26, start=hs, skip=skip)
    out += [(c, k, list(p), level(qd, m)) for c, k, p, m in deep]
    hs = holes([c for c, *_ in out] + skip)
    one = single_term(hdr, qd, blk, T1, hs, skip, scan)
    out += [(c, k, list(p), level(qd, m)) for c, k, p, m in one]
    hs = holes([c for c, *_ in out] + skip)
    log('table %d: T1 %s T2 %s, %d codes, escapes %s, holes %s (%.7f), %.0f s' % (
        t, T1, T2, len(out), esc, hs[:4], sum(2.0 ** -len(x) for x in hs), time.time() - t0))
    return dict(T1=T1, T2=T2, codes=out, esc=esc, holes=hs)


if __name__ == '__main__':
    name, q, prefix = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    blk = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    if len(sys.argv) > 6:
        W.setsize(int(sys.argv[5]), int(sys.argv[6]))
    else:
        W.setsize(16, 16)
    tables = [int(x) for x in sys.argv[7].split(',')] if len(sys.argv) > 7 else range(8)
    path = os.path.join(W.L.DATA, 'x8_ac_%s.json' % name)
    res = json.load(open(path)) if os.path.exists(path) else {}
    for t in tables:
        res[str(t)] = table(prefix, t, q, blk, log=lambda s: print(s, flush=True))
        json.dump(res, open(path, 'w'))

