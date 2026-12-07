# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
import sys, os, json
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

SCAN = [(0, 0), (1, 0), (0, 1), (0, 2), (1, 1), (2, 0), (3, 0), (2, 1), (1, 2), (0, 3), (0, 4), (1, 3), (2, 2), (3, 1),
        (4, 0), (5, 0), (6, 0), (7, 0), (5, 1), (4, 1), (3, 2), (2, 3), (1, 4), (0, 5), (0, 6), (1, 5), (2, 4), (3, 3),
        (4, 2), (6, 1), (7, 1), (7, 2), (6, 2), (5, 2), (4, 3), (3, 4), (2, 5), (1, 6), (0, 7), (1, 7), (2, 6), (3, 5),
        (4, 4), (5, 3), (6, 3), (7, 3), (7, 4), (6, 4), (5, 4), (4, 5), (3, 6), (2, 7), (3, 7), (4, 6), (5, 5), (6, 5),
        (7, 5), (7, 6), (6, 6), (5, 6), (4, 7), (5, 7), (6, 7), (7, 7)]
assert len(set(SCAN)) == 64
q = 9
hdr = '1' + '010' + '001' + '0' + '110'
d = json.load(open('data/x8_ac2_110_q9.json'))
R0 = '0000'
bad = 0
n = 0
for c, k, p, m in d['codes']:
    if k != 'last':
        continue
    r = SCAN.index(tuple(p)) - 1
    for j in (0, 3, 7, 14):
        if r + 1 + j > 63:
            continue
        b = hdr + R0 * j + c + '0'
        f = W.frame(b, q)
        co = W.sparse(f, q) if f is not None else None
        want = set(SCAN[1:j + 1]) | {SCAN[r + 1 + j]}
        got = set(x for x in (co or {}) if x != (0, 0))
        n += 1
        if got != want:
            bad += 1
            print('code %s run %d after %d: want %s got %s' % (c, r, j, sorted(want - got), sorted(got - want)))
print(n, 'checks,', bad, 'wrong')
json.dump(SCAN, open('data/x8_scan0.json', 'w'))
