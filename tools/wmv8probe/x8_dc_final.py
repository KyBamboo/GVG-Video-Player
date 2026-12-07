# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: the DC tables' final halves walked again at quantiser 1 (a level moves a DC-only block by about L / 4,
so nothing saturates and the strict boundary test holds), skipping the AC-follows classes x8_dc_levels.py read:
every final code with its extra bits, and its value at q 1 for ordering.

  python x8_dc_final.py LEVELS TREES OUT     e.g. x8_dc_lq.json x8_dc_w3_q6.json x8_dc_lq_final.json
"""
import sys, os, json, time
import x8w as W

Q = 1


def is_final(hdr, S):
    b = hdr + S
    return W.frame(b, Q) is not None and W.ends_at(b, len(b), Q, 0)


def walk(hdr, skip, depth=26, max_extra=8, start=('',)):
    out, frontier = [], list(start)
    while frontier:
        S = frontier.pop(0)
        if any(S.startswith(s) for s in skip):
            continue
        if is_final(hdr, S):
            out.append((S, -1))
            continue
        found = None
        for n in range(0, max_extra + 1):
            if not is_final(hdr, S + '0' * n + '0'):
                continue
            if all(is_final(hdr, S + W.ub(e, n) + s) for e in sorted({0, 2 ** n - 1, (2 ** n - 1) // 2}) for s in '01'):
                found = n
            break
        if found is not None:
            out.append((S, found))
            continue
        if len(S) < depth:
            frontier += [S + '0', S + '1']
    return out


if __name__ == '__main__':
    lv, trees, outname = sys.argv[1:4]
    W.setsize(16, 16)
    W.STRICT[0] = True
    W.WINDOW[0] = 32
    LV = json.load(open(os.path.join(W.L.DATA, lv)))
    T = json.load(open(os.path.join(W.L.DATA, trees)))
    out = {}
    for t in sorted(T, key=int):
        t0 = time.time()
        rows = LV[t]
        # AC-follows classes whose codes all read a level: skip them
        good, bad = {}, []
        for c, k, n, _ in T[t]['codes']:
            mine = [l for b, kk, l in rows if kk == k and b.startswith(c) and len(b) == len(c) + max(n, -1) + 1]
            small = k == 'final' and n <= 0   # level 0 or one level a sign: read as -1..1 (another path), kept
            if mine and (all(l is not None for l in mine) or small):
                good[c] = k
            else:
                bad.append(c)
        hdr = '0' + W.ub(int(t), 3)
        fin = walk(hdr, list(good), start=bad)
        res = []
        for S, n in fin:
            for e in (range(2 ** n) if n >= 0 else [None]):
                for s in (('0', '1') if n >= 0 else ('',)):
                    bits = S + ('' if e is None else W.ub(e, n)) + s
                    f = W.frame(hdr + bits, Q)
                    res.append((bits, n, None if f is None else int(f[0][0, 0])))
        print('table %s: %d final classes, %d codes, code space with the AC classes %.6f, %.0f s' % (
            t, len(fin), len(res), sum(2.0 ** -len(S) for S, n in fin) + sum(2.0 ** -len(c) for c in good),
            time.time() - t0), flush=True)
        out[t] = dict(classes=fin, codes=res, ac_classes=list(good))
        json.dump(out, open(os.path.join(W.L.DATA, outname), 'w'))

