# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""16-LSP residual mode: interpolation coefficients (32 indices, q mode argv[1]) by robust regression."""
import vdata
import json, sys
import numpy as np
import vlib as V, vparse as P, vcraft as C
import vres, vtab, vtab16, vlsp
from v87 import fit_rows, row_err

C.LSP16_I_BITS = (8, 6, 7, 6, 7)
t0 = V.vtypes()[0]
f = P.Fmt(t0)
qm = int(sys.argv[1]) if len(sys.argv) > 1 else 0
d2 = bytearray(t0.codec_data); d2[18:22] = (((f.flags | 0x1000) & ~(1 << 13)) | (qm << 13)).to_bytes(4, 'little')
t = V.Made(t0, d2)
IB, RB = (8, 6, 7, 6, 7), (7, 7, 7)
# well-spaced sets from the random measurements
R = json.load(open(vdata.path('lsp16i_random.json')))
cands = []
for st in R['sets'][:3000]:
    w = vtab16.model(tuple(st))
    cands.append((np.diff(np.concatenate([[0], w, [np.pi]])).min(), tuple(st)))
cands.sort(reverse=True)
sets = [c[1] for c in cands[:9]]
order = [0]; pairs = set()
while len(pairs) < len(sets) * (len(sets) - 1):
    a = order[-1]
    nxt = [b for b in range(len(sets)) if b != a and (a, b) not in pairs]
    b = nxt[0] if nxt else (a + 1) % len(sets)
    pairs.add((a, b)); order.append(b)

def fit16(rows):
    X = np.array([o['old'] - o['L3'] for o in rows])
    Y1 = np.array([o['L1'] - o['L3'] for o in rows]); Y2 = np.array([o['L2'] - o['L3'] for o in rows])
    S1 = np.zeros((16, 2)); S2 = np.zeros((16, 2))
    for n in range(16):
        A = np.stack([X[:, n], np.ones(len(rows))], 1)
        S1[n], *_ = np.linalg.lstsq(A, Y1[:, n], rcond=None)
        S2[n], *_ = np.linalg.lstsq(A, Y2[:, n], rcond=None)
    return S1, S2
def err16(o, S1, S2):
    p1 = o['L3'] + S1[:, 0] * (o['old'] - o['L3']) + S1[:, 1]
    p2 = o['L3'] + S2[:, 0] * (o['old'] - o['L3']) + S2[:, 1]
    return max(np.abs(o['L1'] - p1).max(), np.abs(o['L2'] - p2).max())
res = {}
rng = np.random.default_rng(0)
for j in range(32):
    plan = [(sets[k], j, (0, 0, 0)) for k in order]
    y = vres.run(t, plan, ibits=IB, rbits=RB)
    out = [o for o in vres.solve(y, plan, vtab16.model, p=16) if o is not None]
    best = None
    for trial in range(300):
        sub = [out[i] for i in rng.choice(len(out), 6, replace=False)]
        S1, S2 = fit16(sub)
        keep = [err16(o, S1, S2) < 4e-3 for o in out]
        if best is None or sum(keep) > sum(best):
            best = keep
    keep = best
    for it in range(4):
        S1, S2 = fit16([o for o, k in zip(out, keep) if k])
        keep = [err16(o, S1, S2) < 4e-3 for o in out]
    kept = [err16(o, S1, S2) for o, k in zip(out, keep) if k]
    res[j] = dict(c0=S1[:, 0].tolist(), r1=S1[:, 1].tolist(), c1=S2[:, 0].tolist(), r2=S2[:, 1].tolist(),
                  rows=int(sum(keep)), err=float(max(kept)) if kept else None)
    print('interp %2d: rows kept %2d of %2d, max err %s' % (j, res[j]['rows'], len(out), '%.1e' % res[j]['err'] if kept else '-'))
    sys.stdout.flush()
json.dump(res, open(vdata.path('lsp16r_interp_q%d.json') % qm, 'w'))
r1 = np.array([res[j]['r1'] for j in range(32)]); r2 = np.array([res[j]['r2'] for j in range(32)])
print('residual (0,0,0) across interp: r1 std max %.1e, r2 std max %.1e' % (r1.std(0).max(), r2.std(0).max()))
