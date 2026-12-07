# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 P-frame header layouts after the skip map, with every switch off: one inter macroblock, nothing coded,
written as WMV 7 would (code 01, a vector from WMV 7's table 0), behind each candidate header; the layout under
which Windows moves that macroblock by the vector (and nothing else) wins.

  python p8_header.py
"""
import json, os
import w8lib as L, w8p

MV = json.load(open(os.path.join(L.DATA, 'mv_codes.json')))
MVC = {tuple(v): c for c, v in MV['0']['codes'].items()}

ref = w8p.Ref8(6, 5, seed=2)
mbx, mby = 2, 2
k = mby * 6 + mbx
head = '1' + L.ub(6, 5) + ref.skip_cols({(mbx, mby)})
cands = {
    'cbp012 rl012 dc mv': '0' + '0' + '0' + '0',
    'rl012 dc mv': '0' + '0' + '0',
    'cbp012 rl012 dc mv (cbp 1)': '10' + '0' + '0' + '0',
    'cbp012 rl012 dc mv (cbp 2)': '11' + '0' + '0' + '0',
    'cbp012 dc mv': '0' + '0' + '0',
    'cbp2 rl012 dc mv': '00' + '0' + '0' + '0',
}
for vec in ((4, 2), (-6, 3), (1, -5)):
    for name, rest in cands.items():
        f = ref.pf(head + rest + '01' + MVC[vec])
        print('vector %s, %-28s: %s' % (vec, name, ref.vector_of(f, k)))
