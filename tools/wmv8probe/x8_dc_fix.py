# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables: one table completed from its read levels (data/x8_dc_lq.json) and classes given by hand for
its unread regions (found by x8_dc_deep.py or a direct test), levels 0 and +-1 by elimination; checked and written
into data/x8_dc_lq_full.json.

  python x8_dc_fix.py TABLE CODE:KIND:EXTRA:BASE ...      e.g. 4 001111:final:7:129 0010000:ac:6:193
"""
import sys, os, json
import w8lib as L


def ub(v, n):
    return format(v, '0%db' % n) if n else ''


t = sys.argv[1]
classes = [a.split(':') for a in sys.argv[2:]]
LV = json.load(open(os.path.join(L.DATA, 'x8_dc_lq.json')))
path = os.path.join(L.DATA, 'x8_dc_lq_full.json')
src = LV[t] if classes else json.load(open(path))[t]   # no classes: levels 0 and +-1 only, on the full table
rows = [list(r) for r in src if not any(r[0].startswith(c) for c, k, n, b in classes)]
for c, k, n, base in classes:
    n, base = int(n), int(base)
    for e in range(2 ** n):
        for s in '01':
            rows.append([c + ub(e, n) + s, k, (base + e) * (1 if s == '0' else -1)])
# levels 0 and +-1 by elimination: an unread code without a sibling of its kind is 0, else +-1 by its sign bit
for r in rows:
    if r[2] is None:
        sib = [o for o in rows if o is not r and o[0][:-1] == r[0][:-1] and len(o[0]) == len(r[0]) and o[1] == r[1]]
        r[2] = 0 if not sib else (1 if r[0][-1] == '0' else -1)
path = os.path.join(L.DATA, 'x8_dc_lq_full.json')
full = json.load(open(path)) if os.path.exists(path) else {}
full[t] = rows
json.dump(full, open(path, 'w'))
print('table %s: %d codes written' % (t, len(rows)))
