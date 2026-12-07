# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Finish each AC table: walk its holes (minus the escapes) deeper; the escapes' second code where they are siblings."""
import sys, os, json, time
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

SCAN = [tuple(p) for p in json.load(open('data/x8_scan0.json'))]
q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
dcpre = sys.argv[2] if len(sys.argv) > 2 else '10100010'
W.setsize(16, 16)
d = json.load(open('data/x8_ac_q%d.json' % q))
esc = json.load(open('data/x8_esc_q%d.json' % q))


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
    if 'codes' not in v:
        continue
    t0 = time.time()
    hdr = dcpre + W.ub(int(t), 3)
    escs = [(h, n) for h, n in esc[t] if n != 'unresolved']
    hs = [h for h in holes([c for c, *_ in v['codes']] + [h for h, n in escs])]
    # shorten the starting points: the deepest common prefixes of the holes
    starts = hs
    codes, left = W.walk_ac2(hdr, q, v['T1'], v['T2'], depth=24, start=starts, skip=[h for h, n in escs])
    known = set(c for c, *_ in v['codes'])
    new = [(c, k, SCAN.index(tuple(p)) - 1, list(p), m) for c, k, p, m in codes if c not in known]
    v['codes'] += new
    v['esc'] = escs
    allc = [c for c, *_ in v['codes']] + [h for h, n in escs]
    h2 = holes(allc)
    print('table %s: +%d codes from %s, escapes %s, now holes %s (%.6f), %.0f s' % (
        t, len(new), starts, escs, h2[:6], sum(2.0 ** -len(x) for x in h2), time.time() - t0), flush=True)
    v['holes'] = h2
json.dump(d, open('data/x8_ac_q%d.json' % q, 'w'))
