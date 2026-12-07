# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The last holes: walk them accepting 'more' codes on the first terminator alone (a run of 61 or 62 has no room
for the second)."""
import sys, os, json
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


for t, v in sorted(d.items()):
    hdr = '10100010' + W.ub(int(t), 3)
    hs = holes([c for c, *_ in v['codes']] + [c for c, m in v['esc']])
    found = []
    frontier = list(hs)
    while frontier:
        S = frontier.pop(0)
        res = []
        for s in '01':
            b = hdr + S + s
            if W.frame(b, q) is not None and W.ends_at(b, len(b), q, 0):
                co = {p: x for p, x in (W.sparse(W.frame(b, q), q) or {}).items() if p != (0, 0)}
                res.append(('last', co))
                continue
            b1 = b + v['T1']
            if W.frame(b1, q) is not None and W.ends_at(b1, len(b1), q, 0):
                co = {p: x for p, x in (W.sparse(W.frame(b1, q), q) or {}).items() if p != (0, 0)}
                res.append(('more', co))
                continue
            res.append(None)
        if all(res) and res[0][0] == res[1][0]:
            k = res[0][0]
            c0, c1 = res[0][1], res[1][1]
            own = [p for p in c0 if c0.get(p) == -c1.get(p, 0)]
            if len(own) == 1:
                p = own[0]
                L = (abs(c0[p]) - ((q - 1) | 1)) // (2 * q)
                found.append((S, k, SCAN.index(p) - 1, list(p), W.ac_mag(9, L)))
                continue
        if len(S) < 26:
            frontier += [S + '0', S + '1']
    v['codes'] += found
    h2 = holes([c for c, *_ in v['codes']] + [c for c, m in v['esc']])
    v['holes'] = h2
    print('table %s: %s; holes now %s' % (t, [(c, k, r) for c, k, r, p, m in found], h2[:4]), flush=True)
json.dump(d, open('data/x8_ac_q9.json', 'w'))
