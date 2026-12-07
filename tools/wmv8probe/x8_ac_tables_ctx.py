# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: an AC table set walked in any block with a known prediction (x8w.PRED): terminators, walk_ac2, the
escapes found in the holes (fields as x8_ac_tables.py), the block's scan read from an escape's run field swept
0-62, the deep holes. Frame bit 0 should be 0 (no quantisation matrix).

  python x8_ac_tables_ctx.py NAME Q CONTEXT_PREFIX BLOCK_PREFIX BLOCK W H [TABLES]
    CONTEXT_PREFIX + BLOCK_PREFIX + '1011' must give the block's prediction (DC level 0, final: DC table 2's code);
    CONTEXT_PREFIX + BLOCK_PREFIX + '0000' + table bits starts its AC (DC table 2's AC-follows level 0)
"""
import sys, os, json, time
import x8w as W
import x8_ac_tables as A


def find_escapes(hdr, q, blk, codes):
    """Holes that read as escapes with a 4- or 7-bit level: [(code, bits)], and the scan from the first one."""
    hs = A.holes([c for c, *_ in codes])
    found, todo = [], list(hs)
    while todo:
        h = todo.pop(0)
        ok = None
        for n in (4, 7, 5):
            good = True
            for lv, run in ((0, 0), (1, 5), (2, 20)):
                b = hdr + h + W.ub(lv, n) + W.ub(run, 6) + '1' + '0'
                f = W.frame(b, q)
                if f is None or not W.ends_at(b, len(b), q, blk):
                    good = False
                    break
                co = {p: v for p, v in (W.sparse(f, q, blk) or {}).items() if p != (0, 0)}
                if len(co) != 1 or list(co.values())[0] != W.ac_mag(q, lv + 1):
                    good = False
                    break
            if good:
                ok = n
                break
        if ok == 5:
            found += [(h + '0', 4), (h + '1', 7)]
        elif ok:
            found.append((h, ok))
        elif len(h) < 16:
            todo += [h + '0', h + '1']
    return found


def scan_by_escape(hdr, q, blk, code, n):
    scan = [(0, 0)]
    for run in range(63):
        b = hdr + code + W.ub(0, n) + W.ub(run, 6) + '1' + '0'
        co = {p: v for p, v in (W.sparse(W.frame(b, q), q, blk) or {}).items() if p != (0, 0)}
        scan.append(list(co)[0] if len(co) == 1 else None)
    return scan


def table(ctx, bpre, t, q, blk, log=print):
    t0 = time.time()
    base = ctx + bpre + os.environ.get('DC0', '1011')
    f = W.frame(base, q)
    assert f is not None and W.ends_at(base, len(base), q, blk), 'no prediction'
    p, y, x = W.ORDER[blk]
    W.PRED[blk] = f[p][y:y + 8, x:x + 8].astype(int)
    hdr = ctx + bpre + os.environ.get('DCAC0', '0000') + W.ub(t, 3)
    lasts = W.last_codes(hdr, q, blk, depth=9)
    if len(lasts) < 4:
        lasts = W.last_codes(hdr, q, blk, depth=12)
    one = sorted([(c, {pp: v for pp, v in (co or {}).items() if pp != (0, 0)}) for c, co in lasts], key=lambda r: len(r[0]))
    one = [(c, list(co.items())[0]) for c, co in one if len(co) == 1 and list(co.values())[0] > 0]
    T1 = one[0][0]
    T2 = next(c for c, (pp, v) in one if pp != one[0][1][0])
    W.CLIP.clear()
    if os.environ.get('SCANFILE'):
        # a scan already measured in the same context: clipped blocks read through it
        sc = [tuple(p) for p in json.load(open(os.environ['SCANFILE']))['0']['scan']]
        (p1, v1), = [co for c, co in one if c == T1]
        (p2, v2), = [co for c, co in one if c == T2][:1]
        W.CLIP.update(scan=sc, dc=0, tails={T1: (sc.index(p1) - 1, v1), T2: (sc.index(p2) - 1, v2)})
    codes, left = W.walk_ac2(hdr, q, T1, T2, blk=blk, depth=17)
    esc = find_escapes(hdr, q, blk, codes)
    scan = scan_by_escape(hdr, q, blk, *esc[0]) if esc else None
    skip = [c for c, n in esc]
    hs = A.holes([c for c, *_ in codes] + skip)
    deep, _ = W.walk_ac2(hdr, q, T1, T2, blk=blk, depth=26, start=hs, skip=skip)
    codes += deep
    hs = A.holes([c for c, *_ in codes] + skip)
    if scan and None not in scan:
        one2 = A.single_term(hdr, q, blk, T1, hs, skip, scan)
        codes += one2
        hs = A.holes([c for c, *_ in codes] + skip)
    out = [(c, k, list(pp), A.level(q, m)) for c, k, pp, m in codes]
    log('table %d: T1 %s T2 %s, %d codes, escapes %s, holes %s (%.7f), %.0f s' % (
        t, T1, T2, len(out), esc, hs[:4], sum(2.0 ** -len(h) for h in hs), time.time() - t0))
    return dict(T1=T1, T2=T2, codes=out, esc=esc, scan=scan, holes=hs)


if __name__ == '__main__':
    name, q, ctx, bpre, blk = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4], int(sys.argv[5])
    W.setsize(int(sys.argv[6]), int(sys.argv[7]))
    tables = [int(v) for v in sys.argv[8].split(',')] if len(sys.argv) > 8 else range(8)
    path = os.path.join(W.L.DATA, 'x8_ac_%s.json' % name)
    res = json.load(open(path)) if os.path.exists(path) else {}
    for t in tables:
        res[str(t)] = table(ctx, bpre, t, q, blk, log=lambda s: print(s, flush=True))
        json.dump(res, open(path, 'w'))

