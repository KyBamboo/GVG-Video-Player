# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Check WMV 8 X8 DC tables (a file of {table: [(bits, 'final'|'ac', level)]}): each half one code for every level
-256..256 (0 once), the codes prefix-free and filling the code space exactly.

  python x8_dc_check.py FILE
"""
import sys, os, json
import w8lib as L

d = json.load(open(os.path.join(L.DATA, sys.argv[1])))
want = set(range(-256, 257))
for t in sorted(d, key=int):
    rows = d[t]
    bits = sorted(r[0] for r in rows)
    pf = all(not b.startswith(a) for a, b in zip(bits, bits[1:]))
    k = sum(2.0 ** -len(b) for b in bits)
    msg = []
    for kind in ('final', 'ac'):
        lv = [r[2] for r in rows if r[1] == kind]
        got = set(l for l in lv if l is not None)
        msg.append('%s: %d codes, %d unknown, missing %s, extra %s, duplicates %d' % (
            kind, len(lv), sum(l is None for l in lv), sorted(want - got)[:6], sorted(got - want)[:6], len(lv) - len(set(lv))))
    ok = pf and abs(k - 1) < 1e-9 and all('missing [], extra [], duplicates 0' in m and ' 0 unknown' in m for m in msg)
    print('table %s: prefix-free %s, code space %.9f; %s; %s  %s' % (t, pf, k, msg[0], msg[1], 'OK' if ok else 'NOT OK'))
