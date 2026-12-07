# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8: block 1's orientation code tree (table choice bits included) next to a strongly textured block 0, walked
by where block 1 ends when its DC code (final, level 0) follows.

  python x8_orient_walk.py Q BLOCK0 DCZERO      e.g. 13 <block 0's bits> 11101
"""
import sys
import x8w as W

q, b0, dc0 = int(sys.argv[1]), sys.argv[2], sys.argv[3]
W.setsize(32, 16)
assert W.ends_at(b0, len(b0), q, 0), 'block 0 does not end'
found, frontier = [], ['']
while frontier:
    O = frontier.pop(0)
    b = b0 + O + dc0
    if W.frame(b, q) is not None and W.ends_at(b, len(b), q, 1):
        g = W.frame(b, q)
        found.append(O)
        print('  %-10s block 1 rows 0, 7: %s %s' % (O, g[0][0, 8:16].tolist(), g[0][7, 8:16].tolist()), flush=True)
        continue
    if len(O) < 10:
        frontier += [O + '0', O + '1']
print(len(found), 'codes, kraft', sum(2.0 ** -len(o) for o in found))
