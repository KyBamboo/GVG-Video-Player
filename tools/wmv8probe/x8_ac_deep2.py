# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Finish the AC tables' last holes at quantiser 6 (less clipping), and test the sibling escapes of tables 2, 3, 5."""
import sys, os, json, time
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

SCAN = [tuple(p) for p in json.load(open('data/x8_scan0.json'))]
q = 6
W.setsize(16, 16)
d = json.load(open('data/x8_ac_q9.json'))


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


def esc_ok(hdr, code, n):
    for lv, run in ((0, 0), (5, 3), (2 ** n - 1 if n < 6 else 30, 9), (1, 62)):
        b = hdr + code + W.ub(lv, n) + W.ub(run, 6) + '1' + '1'
        f = W.frame(b, q)
        if f is None or not W.ends_at(b, len(b), q, 0):
            return False
        co = {p: v for p, v in (W.sparse(f, q) or {}).items() if p != (0, 0)}
        if co != {SCAN[run + 1]: -W.ac_mag(q, lv + 1)}:
            return False
    return True


for t, v in sorted(d.items()):
    hdr = '10100010' + W.ub(int(t), 3)
    escs = []
    for h, n in v['esc']:
        if n == [5]:
            for c, m in ((h + '0', 4), (h + '1', 7)):
                escs.append((c, m, esc_ok(hdr, c, m)))
        else:
            escs.append((h, n[0], esc_ok(hdr, h, n[0])))
    t0 = time.time()
    hs = holes([c for c, *_ in v['codes']] + [c for c, m, ok in escs])
    codes, left = W.walk_ac2(hdr, q, v['T1'], v['T2'], depth=26, start=hs, skip=[c for c, m, ok in escs])
    known = set(c for c, *_ in v['codes'])
    new = [(c, k, SCAN.index(tuple(p)) - 1, list(p), m) for c, k, p, m in codes if c not in known]
    # magnitudes at q 6 -> levels; store levels for every code (q 9 magnitudes for the old ones)
    v['codes'] = [(c, k, r, p, m if isinstance(m, int) else m) for c, k, r, p, m in v['codes']]
    for c, k, r, p, m in new:
        L = (abs(m) - ((q - 1) | 1)) // (2 * q)
        v['codes'].append((c, k, r, p, W.ac_mag(9, L)))
    v['esc'] = [(c, m) for c, m, ok in escs]
    h2 = holes([c for c, *_ in v['codes']] + [c for c, m, ok in escs])
    v['holes'] = h2
    print('table %s: escapes %s; +%d codes, holes now %s (%.7f), %.0f s' % (t, escs, len(new), h2[:4], sum(2.0 ** -len(x) for x in h2),
                                                                          time.time() - t0), flush=True)
json.dump(d, open('data/x8_ac_q9.json', 'w'))
