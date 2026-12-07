# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC table 5 below quantiser 13, completed: x8_dc_hq2.py's strict walk at q 8 (data/x8_dc_strict_q8.json)
reads every code but two final regions, which block 1 reads after a final -120 in block 0 (value 8, q 8): 0011110001101
+ 6 bits + sign is 129-192, 001111000111 + 6 bits + sign 193-256. Checked (prefix-free, code space 1, each half
-256..256 once) and written into data/x8_dc_lq_full.json as table 5.

  python x8_dc_t5.py
"""
import os, json
import w8lib as L


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


H = json.load(open(os.path.join(L.DATA, 'x8_dc_strict_q8.json')))['5']
rows = []
for S, k, n, base in H['classes']:
    if n < 0:
        rows.append([S, k, base])
        continue
    for e in range(2 ** n):
        for s in '01':
            rows.append([S + ub(e, n) + s, k, (base + e) * (1 if s == '0' else -1)])
for S, base in (('0011110001101', 129), ('001111000111', 193)):
    for e in range(64):
        for s in '01':
            rows.append([S + ub(e, 6) + s, 'final', (base + e) * (1 if s == '0' else -1)])
codes = sorted(r[0] for r in rows)
assert all(not b.startswith(a) for a, b in zip(codes, codes[1:]))
assert abs(sum(2.0 ** -len(c) for c in codes) - 1) < 1e-12
for k in ('final', 'ac'):
    assert sorted(r[2] for r in rows if r[1] == k) == list(range(-256, 257)), k
path = os.path.join(L.DATA, 'x8_dc_lq_full.json')
full = json.load(open(path))
full['5'] = rows
json.dump(full, open(path, 'w'))
print('table 5: %d codes written' % len(rows))
