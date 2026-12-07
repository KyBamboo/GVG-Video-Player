# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 X8 DC tables in block 0 at mid-grey, the boundary test looking 32 bits ahead (past saturated luma blocks to
the chroma ones, whose flips always show): python x8_dc_walk3.py Q TABLES  -> data/x8_dc_w3_qQ.json"""
import sys, os, json, time
import x8w as W

q = int(sys.argv[1])
tables = [int(v) for v in sys.argv[2].split(',')]
tail = sys.argv[3] if len(sys.argv) > 3 else '110' + '10110'
W.setsize(16, 16)
W.STRICT[0] = False
W.WINDOW[0] = 32
path = os.path.join(W.L.DATA, 'x8_dc_w3_q%d.json' % q)
out = json.load(open(path)) if os.path.exists(path) else {}
for t in tables:
    t0 = time.time()
    codes, left = W.walk_dc('0' + W.ub(t, 3), q, tail=tail, depth=24, max_extra=8)
    out[str(t)] = dict(codes=[(c, k, n, {e: (v if not isinstance(v, tuple) else list(v)) for e, v in d.items()}) for c, k, n, d in codes], left=left)
    print('table %d: %d classes (%d final), code space %.6f, %d left, %.0f s' % (
        t, len(codes), sum(c[1] == 'final' for c in codes), W.kraft(codes), len(left), time.time() - t0), flush=True)
    json.dump(out, open(path, 'w'))
