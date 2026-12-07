# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: every measured AC table gathered and checked (prefix-free, code space exactly full with the escapes and
the unusable codes, the 339-symbol alphabet), with the scans and orientation tables, into data/x8_tables.json:
  ac[set][table] = {codes: [[bits, last, run, level]] (the sign bit follows each), esc4, esc7, dead: [bits]}
  sets: lq_b0 / hq_b0 (block 0's modes, below / from q 13), lq_m0 / hq_m0 (the other mode)
  scans: A (block 0's), B (first column first), C (first row first)
  orient: lq / hq tables: codes in symbol order

  python x8_tables.py
"""
import os, json
import w8lib as L

D = lambda n: json.load(open(os.path.join(L.DATA, n)))
SCAN0 = [tuple(p) for p in D('x8_scan0.json')]


def check(codes, esc, dead):
    leaves = [c for c, *_ in codes]
    allc = leaves + [c for c, n in esc] + dead
    allc_sorted = sorted(allc)
    for a, b in zip(allc_sorted, allc_sorted[1:]):
        assert not b.startswith(a), 'not prefix-free: %s %s' % (a, b)
    k = sum(2.0 ** -len(c) for c in allc)
    return abs(k - 1) < 1e-9, k


def gather():
    out = {}
    alpha = None
    q9 = D('x8_ac_q9.json')
    sets = {'lq_b0': {t: ([(c, k == 'last', r, (m - 9) // 18) for c, k, r, p, m in v['codes']], v['esc'], v['holes'])
                      for t, v in q9.items()}}
    for name, fn in (('lq_m0', 'x8_ac_lq_m0.json'), ('hq_b0', 'x8_ac_hq_b0.json'), ('hq_m0', 'x8_ac_hq_m0.json')):
        if not os.path.exists(os.path.join(L.DATA, fn)):
            continue
        d = D(fn)
        sets[name] = {}
        for t, v in d.items():
            scan = [tuple(p) if p else None for p in v['scan']] if v.get('scan') else SCAN0
            sets[name][t] = ([(c, k == 'last', scan.index(tuple(p)) - 1, lv) for c, k, p, lv in v['codes']], v['esc'], v['holes'])
    for name, tabs in sets.items():
        out[name] = {}
        for t, (codes, esc, holes) in sorted(tabs.items()):
            syms = set((last, r, lv) for c, last, r, lv in codes)
            if alpha is None:
                alpha = syms
            full, k = check(codes, esc, holes)
            ok = len(codes) == 339 and syms == alpha and len(esc) == 2 and len(holes) == 2 and full
            print('%s table %s: %d codes, alphabet %s, escapes %s, unusable %d, code space %.9f %s' % (
                name, t, len(codes), syms == alpha, [n for c, n in esc], len(holes), k, 'ok' if ok else 'NOT OK'))
            out[name][t] = dict(codes=sorted(codes), esc4=[c for c, n in esc if n == 4][0], esc7=[c for c, n in esc if n == 7][0],
                                dead=holes, ok=ok)
    return out


if __name__ == '__main__':
    ac = gather()
    sc = D('x8_scans.json')
    scans = dict(A=sc['0'], B=sc['1'], C=sc['2'])
    orient = {}
    for name in ('lq', 'hq'):
        o = D('x8_orient_%s.json' % name)
        orient[name] = {}
        for t, v in o.items():
            row = v['rows'][0]
            bysym = [None] * 12
            for code, sym in zip(v['codes'], row):
                bysym[sym] = code
            orient[name][t] = bysym
    json.dump(dict(ac=ac, scans=scans, orient=orient), open(os.path.join(L.DATA, 'x8_tables.json'), 'w'), indent=0)
    print('written; orientation tables', {k: list(v) for k, v in orient.items()})
