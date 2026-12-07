# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""10-LSP residual codebook (3 stages 128/64/64 x 20 dims): r(v) = (L1 - i - c0 (old - i), L2 - i - c1 (old - i)) with
the q-mode-0 coefficients of a well-behaved interp index; one stage varied at a time, others 0."""
import vdata
import json, sys
import numpy as np
import vlib as V, vparse as P
import vres, vtab, vlsp

t = V.vtypes()[0]
D = vtab.lsp10i_tables()
model = lambda I: vtab.stabilize(vtab.lsp10i(I, D))
coef = json.load(open(vdata.path('lsp10r_interp_q0.json')))
J = 4                     # small coefficients: L1, L2 stay near i
c0 = np.array(coef[str(J)]['c0']); c1 = np.array(coef[str(J)]['c1'])
sets = [(88, 0, 0, 0), (29, 40, 20, 3), (226, 33, 8, 22)]
sizes = (128, 64, 64)
R = {}
for s in range(3):
    meas = {v: [] for v in range(sizes[s])}
    for I in sets:
        plan = [(I, J, (0, 0, 0))]
        for v in range(sizes[s]):
            r = [0, 0, 0]; r[s] = v
            plan.append((I, J, tuple(r)))
        y = vres.run(t, plan)
        out = vres.solve(y, plan, model)
        for k, o in enumerate(out):
            v = plan[k + 1][2][s]
            if o is None:
                continue
            if vlsp.clamped(o['L1'])[0] or vlsp.clamped(o['L2a'])[0] or np.abs(o['L2a'] - o['L2b']).max() > 3e-3:
                continue
            r1 = o['L1'] - o['L3'] - c0 * (o['old'] - o['L3'])
            r2 = o['L2'] - o['L3'] - c1 * (o['old'] - o['L3'])
            meas[v].append(np.concatenate([r1, r2]))
    ok = [v for v in range(sizes[s]) if meas[v]]
    R[s] = {v: np.mean(meas[v], 0).tolist() for v in ok}
    sp = [np.abs(np.array(meas[v]) - np.mean(meas[v], 0)).max() for v in ok if len(meas[v]) > 1]
    print('stage %d: entries measured %d of %d; consistency median %.1e max %.1e' % (s, len(ok), sizes[s], np.median(sp), max(sp)))
    sys.stdout.flush()
json.dump({str(s): R[s] for s in R}, open(vdata.path('lsp10r_res.json'), 'w'))
