# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Walk the 8 AC tables block 0 chooses (after DC table 2's AC-follows +1), at quantiser Q."""
import sys, os, time, json
P = os.path.dirname(os.path.abspath(__file__))  # (this folder: x8w and data\ are here)
sys.path.insert(0, P)
os.chdir(P)
import x8w as W

q = int(sys.argv[1])
dcpre = sys.argv[2] if len(sys.argv) > 2 else '1' + '010' + '001' + '0'
tables = [int(x) for x in sys.argv[3].split(',')] if len(sys.argv) > 3 else range(8)
SCAN = [tuple(p) for p in json.load(open('data/x8_scan0.json'))]
name = 'data/x8_ac_q%d.json' % q
out = {int(k): v for k, v in json.load(open(name)).items()} if os.path.exists(name) else {}
for t in tables:
    t0 = time.time()
    hdr = dcpre + W.ub(t, 3)
    lasts = W.last_codes(hdr, q, depth=int(os.environ.get('LASTDEPTH', '9')))
    one = [(c, co) for c, co in lasts if co and len([x for x in co if x != (0, 0)]) == 1]
    def pick(pos):
        for c, co in sorted(one, key=lambda r: len(r[0])):
            x = [p for p in co if p != (0, 0)][0]
            if x == pos and co[x] > 0:
                return c
    T1, T2 = pick((1, 0)), pick((0, 1))
    print('table %d: %d last codes to depth 9, T1 %s T2 %s' % (t, len(lasts), T1, T2), flush=True)
    if not T1 or not T2:
        out[t] = dict(error='no terminators', lasts=[(c, sorted((co or {}).items())) for c, co in lasts])
        continue
    codes, left = W.walk_ac2(hdr, q, T1, T2, depth=17)
    used = sum(2.0 ** -len(c) for c, *_ in codes)
    print('  %d codes, code space %.6f, %d left, %.0f s' % (len(codes), used, len(left), time.time() - t0), flush=True)
    out[t] = dict(T1=T1, T2=T2, codes=[(c, k, SCAN.index(tuple(p)) - 1, list(p), m) for c, k, p, m in codes], left=left)
    json.dump(out, open('data/x8_ac_q%d.json' % q, 'w'))
