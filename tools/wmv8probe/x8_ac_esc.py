# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Each walked AC table's holes tested as escapes: code, level (n bits, value + 1), run (6), last (1), sign (1)."""
import sys, os, json
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

SCAN = [tuple(p) for p in json.load(open('data/x8_scan0.json'))]
q = int(sys.argv[1]) if len(sys.argv) > 1 else 9
dcpre = sys.argv[2] if len(sys.argv) > 2 else '10100010'
W.setsize(16, 16)
d = json.load(open('data/x8_ac_q%d.json' % q))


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


TESTS = [(0, 0, 1, 0), (2, 5, 1, 1), (5, 20, 1, 0), (1, 40, 1, 1), (3, 62, 1, 0), (0, 3, 0, 0)]


def fits(hdr, code, n, T1):
    """Whether code + n-bit level + 6-bit run + last + sign decodes as that for every test."""
    for lv, run, last, sign in TESTS:
        if lv >= 2 ** n:
            continue
        b = hdr + code + W.ub(lv, n) + W.ub(run, 6) + str(last) + str(sign)
        if not last:
            b += T1
        f = W.frame(b, q)
        if f is None or not W.ends_at(b, len(b), q, 0):
            return False
        co = {p: v for p, v in (W.sparse(f, q) or {}).items() if p != (0, 0)}
        want = {SCAN[run + 1]: (-1 if sign else 1) * W.ac_mag(q, lv + 1)}
        if last:
            if co != want:
                return False
        else:
            if SCAN[run + 1] not in co or co[SCAN[run + 1]] != want[SCAN[run + 1]] or len(co) != 2:
                return False
    return True


res = {}
for t, v in sorted(d.items()):
    if 'codes' not in v:
        continue
    hdr = dcpre + W.ub(int(t), 3)
    hs = holes([c for c, *_ in v['codes']])
    found = []
    todo = list(hs)
    while todo:
        h = todo.pop(0)
        ok = [n for n in range(1, 9) if fits(hdr, h, n, v['T1'])]
        if ok:
            found.append((h, ok))
        elif len(h) < 18:
            todo += [h + '0', h + '1']
        else:
            found.append((h, 'unresolved'))
    res[t] = found
    print('table', t, found, flush=True)
json.dump(res, open('data/x8_esc_q%d.json' % q, 'w'))
