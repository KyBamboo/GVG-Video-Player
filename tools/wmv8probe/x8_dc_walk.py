# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walk block 0's 8 DC tables (q < 13 set) with the AC tail '110' + '10110' (AC table 6's last run 0 level 1)."""
import sys, os, json, time
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

q = int(sys.argv[1]) if len(sys.argv) > 1 else 6
tail = sys.argv[2] if len(sys.argv) > 2 else '110' + '10110'
W.setsize(16, 16)
W.STRICT[0] = False
out = {}
for t in range(8):
    t0 = time.time()
    codes, left = W.walk_dc('1' + W.ub(t, 3), q, tail=tail, depth=22, max_extra=8)
    out[t] = dict(codes=[(c, k, n, {e: (v if not isinstance(v, tuple) else list(v)) for e, v in d.items()}) for c, k, n, d in codes], left=left)
    print('table %d: %d codes (%d final), kraft %.6f, %d left, %.0f s' % (t, len(codes), sum(c[1] == 'final' for c in codes),
          W.kraft(codes), len(left), time.time() - t0), flush=True)
    json.dump(out, open('data/x8_dc_q%d.json' % q, 'w'))
