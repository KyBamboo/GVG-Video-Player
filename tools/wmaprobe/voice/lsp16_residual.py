# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""16-LSP residual codebook (3 stages x 128 x 32 dims) with the q-mode-0 coefficients of a well-fitted index."""
import vdata
import json, sys
import numpy as np
import vlib as V, vparse as P, vcraft as C
import vres, vtab, vtab16, vlsp

C.LSP16_I_BITS = (8, 6, 7, 6, 7)
t0 = V.vtypes()[0]
f = P.Fmt(t0)
d2 = bytearray(t0.codec_data); d2[18:22] = ((f.flags | 0x1000) & ~(1 << 13)).to_bytes(4, 'little')
t = V.Made(t0, d2)
IB, RB = (8, 6, 7, 6, 7), (7, 7, 7)
coef = json.load(open(vdata.path('lsp16r_interp_q0.json')))
J = max(range(32), key=lambda j: coef[str(j)]['rows'])
c0 = np.array(coef[str(J)]['c0']); c1 = np.array(coef[str(J)]['c1'])
print('using interp index %d (%d rows)' % (J, coef[str(J)]['rows']))
R = json.load(open(vdata.path('lsp16i_random.json')))
cands = []
for st in R['sets'][:3000]:
    w = vtab16.model(tuple(st))
    cands.append((np.diff(np.concatenate([[0], w, [np.pi]])).min(), tuple(st)))
cands.sort(reverse=True)
sets = [c[1] for c in cands[:4]]
sizes = (128, 128, 128)
out = {}
for s in range(3):
    meas = {v: [] for v in range(sizes[s])}
    for I in sets:
        plan = [(I, J, (0, 0, 0))]
        for v in range(sizes[s]):
            r = [0, 0, 0]; r[s] = v
            plan.append((I, J, tuple(r)))
        y = vres.run(t, plan, ibits=IB, rbits=RB)
        res = vres.solve(y, plan, vtab16.model, p=16)
        for k, o in enumerate(res):
            v = plan[k + 1][2][s]
            if o is None or vlsp.clamped(o['L1'])[0] or vlsp.clamped(o['L2a'])[0] or np.abs(o['L2a'] - o['L2b']).max() > 3e-3:
                continue
            r1 = o['L1'] - o['L3'] - c0 * (o['old'] - o['L3'])
            r2 = o['L2'] - o['L3'] - c1 * (o['old'] - o['L3'])
            meas[v].append(np.concatenate([r1, r2]))
    ok = [v for v in range(sizes[s]) if meas[v]]
    # robust: median over the bases
    out[str(s)] = {str(v): np.median(meas[v], 0).tolist() for v in ok}
    sp = [np.abs(np.array(meas[v]) - np.median(meas[v], 0)).max() for v in ok if len(meas[v]) > 1]
    print('stage %d: entries measured %d of %d; consistency median %.1e max %.1e' % (s, len(ok), sizes[s], np.median(sp), max(sp)))
    sys.stdout.flush()
json.dump(out, open(vdata.path('lsp16r_res.json'), 'w'))
