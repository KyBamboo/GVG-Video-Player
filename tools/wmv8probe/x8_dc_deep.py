# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables: the regions x8_dc_levels.py could not read (classes with unread codes in x8_dc_w3_q6.json)
walked again for final codes at q 8 with the strict boundary test (a final code's last bit is its sign, which shows
even saturated) looking 32 bits ahead; the new classes ordered by their value at q 2 (half a level a step: nothing
saturates) and given the levels the read ones leave, by size; the space left over given to the AC-follows class
missing (by size). Writes data/x8_dc_lq_full.json: {table: [(bits, 'final'|'ac', level)]} with a check per half.

  python x8_dc_deep.py [TABLES]
"""
import sys, os, json
import x8w as W
import x8_dc_final as DF

DF.Q = 8


def deep(t, T, LV):
    rows = [r for r in LV[t] if r[2] is not None]
    bad, keep = [], []
    for c, k, n, _ in T[t]['codes']:
        mine = [r for r in LV[t] if r[1] == k and r[0].startswith(c) and len(r[0]) == len(c) + max(n, -1) + 1]
        if any(r[2] is None for r in mine) and not (k == 'final' and n <= 0):
            bad.append(c)
        else:
            keep += [r for r in mine]
    hdr = '0' + W.ub(int(t), 3)
    W.STRICT[0] = True
    W.WINDOW[0] = 32
    fin = DF.walk(hdr, [], start=bad)
    # order the new final classes at q 2
    order = []
    for S, n in fin:
        f = W.frame(hdr + S + ('0' * (n + 1) if n >= 0 else ''), 2)
        order.append((int(f[0][0, 0]) if f is not None else 999, S, n))
    order.sort()
    have = set(abs(r[2]) for r in keep if r[1] == 'final' and r[2] is not None)
    free = [l for l in range(2, 257) if l not in have]   # level 1 and 0: by elimination
    out = [r for r in keep if not (r[1] == 'final' and r[2] is not None and abs(r[2]) <= 1 and False)]
    newf = []
    for v, S, n in order:
        if n < 0:
            newf.append((S, 'final', None))
            continue
        base = free[0] if free else None
        if base is None or free[:2 ** n] != list(range(base, base + 2 ** n)):
            print('   table %s class %s +%d: no run of %d free levels at %s' % (t, S, n, 2 ** n, free[:4]))
        for e in range(2 ** n):
            for s in '01':
                newf.append((S + W.ub(e, n) + s, 'final', None if base is None else (base + e) * (1 if s == '0' else -1)))
        free = free[2 ** n:]
    # the space under the bad prefixes no final code took
    holes = []
    for b in bad:
        sub = [S for S, n in fin if S.startswith(b)]
        import x8_ac_tables as A
        holes += [b + h for h in A.holes([S[len(b):] for S in sub])] if sub else [b]
    return keep, newf, holes, order


if __name__ == '__main__':
    W.setsize(16, 16)
    T = json.load(open(os.path.join(W.L.DATA, 'x8_dc_w3_q6.json')))
    LV = json.load(open(os.path.join(W.L.DATA, 'x8_dc_lq.json')))
    path = os.path.join(W.L.DATA, 'x8_dc_lq_full.json')
    res = json.load(open(path)) if os.path.exists(path) else {}
    tables = sys.argv[1].split(',') if len(sys.argv) > 1 else sorted(T, key=int)
    for t in tables:
        keep, newf, holes, order = deep(t, T, LV)
        acl = sorted(set(abs(r[2]) for r in keep if r[1] == 'ac' and r[2] is not None))
        missing_ac = sorted(set(range(1, 257)) - set(acl))
        rows = [list(r) for r in keep] + [list(r) for r in newf]
        if len(holes) == 1 and missing_ac and len(missing_ac) == 2 ** (len(missing_ac).bit_length() - 1):
            n = len(missing_ac).bit_length() - 1
            for e in range(2 ** n):
                for s in '01':
                    rows.append([holes[0] + W.ub(e, n) + s, 'ac', (missing_ac[0] + e) * (1 if s == '0' else -1)])
            holes = []
        fl = sorted(set(abs(r[2]) for r in rows if r[1] == 'final' and r[2] is not None))
        al = sorted(set(abs(r[2]) for r in rows if r[1] == 'ac' and r[2] is not None))
        print('table %s: new final classes %s; holes left %s; final levels 1-%d %s, ac 1-%d %s' % (
            t, [(S, n, v) for v, S, n in order], holes, max(fl), fl == list(range(1, max(fl) + 1)) and len(rows) == len(set(r[0] for r in rows)),
            max(al), al == list(range(1, max(al) + 1))), flush=True)
        res[t] = rows
        json.dump(res, open(path, 'w'))


