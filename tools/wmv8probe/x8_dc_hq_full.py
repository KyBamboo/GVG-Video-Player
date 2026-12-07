# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables from quantiser 13: data/x8_dc_strict_q13.json (x8_dc_hq2.py's classes) made whole. Each prefix the
walk left (a region where block 0 saturates whatever follows: final levels from about 78 up) takes the levels its
half is missing, when they are one run of 2^n that fits its code space (n extra bits and a sign); then each half is
checked to hold every level -256..256 once. Writes data/x8_dc_hq_full.json {table: [[bits, kind, level]]}, as
x8_dc_lq_full.json.

  python x8_dc_hq_full.py [SRC DST]     (default x8_dc_strict_q13.json x8_dc_hq_full.json)
"""
import os, json
import w8lib as L


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


import sys
SRC, DST = (sys.argv[1], sys.argv[2]) if len(sys.argv) > 2 else ('x8_dc_strict_q13.json', 'x8_dc_hq_full.json')
H = json.load(open(os.path.join(L.DATA, SRC)))
full = {}
for t in sorted(H, key=int):
    rows = []
    for S, k, n, base in H[t]['classes']:
        if n < 0:
            rows.append([S, k, base])
            continue
        for e in range(2 ** n):
            for s in '01':
                rows.append([S + ub(e, n) + s, k, None if base is None else (base + e) * (1 if s == '0' else -1)])
    for S in H[t]['left']:
        room = 2 ** (24 - len(S))             # in units of 2^-24
        for k in ('final', 'ac'):
            have = set(abs(r[2]) for r in rows if r[1] == k and r[2] is not None)
            miss = [l for l in range(1, 257) if l not in have]
            if not miss:
                continue
            n = len(miss).bit_length() - 1
            if len(miss) == 2 ** n and miss == list(range(miss[0], miss[0] + 2 ** n)) and 2 ** (24 - len(S) - n - 1) * 2 ** (n + 1) == room:
                for e in range(2 ** n):
                    for s in '01':
                        rows.append([S + ub(e, n) + s, k, (miss[0] + e) * (1 if s == '0' else -1)])
                print('table %s: %s -> %s levels %d-%d (+%d bits)' % (t, S, k, miss[0], miss[-1], n))
                break
        else:
            print('table %s: %s not placed' % (t, S))
    codes = [r[0] for r in rows]
    s = sorted(codes)
    pf = all(not b.startswith(a) for a, b in zip(s, s[1:]))
    kraft = sum(2.0 ** -len(c) for c in codes)
    ok = []
    for k in ('final', 'ac'):
        lv = sorted(r[2] for r in rows if r[1] == k and r[2] is not None)
        ok.append(lv == list(range(-256, 257)))
    print('table %s: %d codes, prefix-free %s, code space %.9f, final -256..256 %s, ac -256..256 %s, unread %d' % (
        t, len(rows), pf, kraft, ok[0], ok[1], sum(r[2] is None for r in rows)))
    full[t] = rows
json.dump(full, open(os.path.join(L.DATA, DST), 'w'))
