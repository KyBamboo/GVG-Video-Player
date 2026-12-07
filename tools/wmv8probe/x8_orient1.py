# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Block 1 next to a block 0 of strong vertical texture: the bits it reads before its DC code (an orientation code)."""
import sys, os, json
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

q = 9
W.setsize(32, 16)
b0 = '1' + '010' + '001' + '0' + '110' + '111101111' + '1111' + '000000' + '1' + '0'   # escape: level 16, run 0, last
f = W.frame(b0, q)
print('block 0', W.sparse(f, q, 0), 'ends', W.ends_at(b0, len(b0), q, 0))
print(f[0][:8, :16])
found = []
frontier = ['']
while frontier:
    O = frontier.pop(0)
    for dc in ('1011',):
        b = b0 + O + dc
        if W.frame(b, q) is not None and W.ends_at(b, len(b), q, 1):
            g = W.frame(b, q)
            found.append(O)
            print('  %-10s + %s: block 1 ends; block 1 rows 0, 7: %s %s' % (O, dc, g[0][0, 8:16].tolist(), g[0][7, 8:16].tolist()), flush=True)
            break
    else:
        if len(O) < 9:
            frontier += [O + '0', O + '1']
print(len(found), sum(2.0 ** -len(o) for o in found))
