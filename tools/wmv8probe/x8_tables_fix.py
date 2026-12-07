# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: data/x8_tables.json's one incomplete AC table completed (run after x8_tables.py): the other mode's table 4
from q 13, whose walk misread the region 0010010111101 (2^-13 of the code space, the place of the one symbol it
lacked, not last run 61 level 1). That code is 0010010111101 itself (x8_hqm0_t4.py: 40 of 40 random frames exact
using it 170 times). Each of the 32 tables is then checked: prefix-free, code space exactly full, the 339 symbols.

  python x8_tables_fix.py
"""
import os, json
import w8lib as L

path = os.path.join(L.DATA, 'x8_tables.json')
T = json.load(open(path))
R = '0010010111101'
t = T['ac']['hq_m0']['4']
t['codes'] = [c for c in t['codes'] if not c[0].startswith(R)] + [[R, False, 61, 1]]
t['dead'] = [d for d in t['dead'] if not d.startswith(R)]
ref = None
for s, tabs in T['ac'].items():
    for k, tt in tabs.items():
        codes = [c[0] for c in tt['codes']] + [tt['esc4'], tt['esc7']] + tt['dead']
        srt = sorted(codes)
        assert all(not b.startswith(a) for a, b in zip(srt, srt[1:])), (s, k)
        assert abs(sum(2.0 ** -len(c) for c in codes) - 1) < 1e-12, (s, k)
        syms = sorted((c[1], c[2], c[3]) for c in tt['codes'])
        assert len(syms) == 339 and len(set(syms)) == 339 and len(tt['dead']) == 2, (s, k, len(syms), len(tt['dead']))
        ref = ref or syms
        assert syms == ref, (s, k)
json.dump(T, open(path, 'w'))
print('all 32 AC tables complete: 339 symbols, 2 escapes, 2 unusable codes each')
