# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Robust refit of the residual-mode interpolation data: rows whose prediction would be changed by stabilization
(clamping or reordering) are dropped iteratively."""
import vdata
import json, sys
import numpy as np
import vlib as V, vparse as P
import vres, vtab, vlsp

def fit_rows(rows):
    X = np.array([o['old'] - o['L3'] for o in rows])
    Y1 = np.array([o['L1'] - o['L3'] for o in rows])
    Y2 = np.array([o['L2'] - o['L3'] for o in rows])
    S1 = np.zeros((10, 2)); S2 = np.zeros((10, 2))
    for n in range(10):
        A = np.stack([X[:, n], np.ones(len(rows))], 1)
        S1[n], *_ = np.linalg.lstsq(A, Y1[:, n], rcond=None)
        S2[n], *_ = np.linalg.lstsq(A, Y2[:, n], rcond=None)
    return S1, S2

def row_err(o, S1, S2):
    p1 = o['L3'] + S1[:, 0] * (o['old'] - o['L3']) + S1[:, 1]
    p2 = o['L3'] + S2[:, 0] * (o['old'] - o['L3']) + S2[:, 1]
    return max(np.abs(o['L1'] - p1).max(), np.abs(o['L2'] - p2).max())

def ransac_keep(out, tries=300, tol=3e-3):
    rng = np.random.default_rng(0)
    best = None
    for k in range(tries):
        sub = [out[i] for i in rng.choice(len(out), 6, replace=False)]
        S1, S2 = fit_rows(sub)
        keep = [row_err(o, S1, S2) < tol for o in out]
        if best is None or sum(keep) > sum(best):
            best = keep
    return best

def robust_interp(t, j, sets, order, model):
    plan = [(sets[k], j, (0, 0, 0)) for k in order]
    y = vres.run(t, plan)
    out = [o for o in vres.solve(y, plan, model) if o is not None]
    keep = ransac_keep(out)
    for it in range(6):
        rows = [o for o, k in zip(out, keep) if k]
        X = np.array([o['old'] - o['L3'] for o in rows])
        Y1 = np.array([o['L1'] - o['L3'] for o in rows])
        Y2 = np.array([o['L2'] - o['L3'] for o in rows])
        S1 = np.zeros((10, 2)); S2 = np.zeros((10, 2))
        for n in range(10):
            A = np.stack([X[:, n], np.ones(len(rows))], 1)
            S1[n], *_ = np.linalg.lstsq(A, Y1[:, n], rcond=None)
            S2[n], *_ = np.linalg.lstsq(A, Y2[:, n], rcond=None)
        # re-evaluate every row
        new_keep = []
        errs = []
        for o in out:
            p1 = o['L3'] + S1[:, 0] * (o['old'] - o['L3']) + S1[:, 1]
            p2 = o['L3'] + S2[:, 0] * (o['old'] - o['L3']) + S2[:, 1]
            st = np.abs(vtab.stabilize(p1) - p1).max() < 1e-9 and np.abs(vtab.stabilize(p2) - p2).max() < 1e-9
            e = max(np.abs(o['L1'] - p1).max(), np.abs(o['L2'] - p2).max())
            errs.append(e)
            new_keep.append(st and e < 3e-3)
        if new_keep == keep:
            break
        keep = new_keep
    kept = [e for e, k in zip(errs, keep) if k]
    return dict(c0=S1[:, 0].tolist(), r1=S1[:, 1].tolist(), c1=S2[:, 0].tolist(), r2=S2[:, 1].tolist(),
                rows=int(sum(keep)), err=float(max(kept)) if kept else None)

if __name__ == '__main__':
    t0 = V.vtypes()[0]
    f = P.Fmt(t0)
    qm = int(sys.argv[1]) if len(sys.argv) > 1 else 0
    d2 = bytearray(t0.codec_data); d2[18:22] = ((f.flags & ~(1 << 13)) | (qm << 13)).to_bytes(4, 'little')
    t = V.Made(t0, d2)
    D = vtab.lsp10i_tables()
    model = lambda I: vtab.stabilize(vtab.lsp10i(I, D))
    sets = [(88, 0, 0, 0), (29, 40, 20, 3), (15, 60, 1, 30), (236, 10, 25, 14), (226, 33, 8, 22), (220, 50, 30, 5),
            (247, 20, 12, 27), (28, 7, 17, 9), (187, 44, 3, 18)]
    order = [0]; pairs = set()
    while len(pairs) < len(sets) * (len(sets) - 1):
        a = order[-1]
        nxt = [b for b in range(len(sets)) if b != a and (a, b) not in pairs]
        b = nxt[0] if nxt else (a + 1) % len(sets)
        pairs.add((a, b)); order.append(b)
    res = {}
    for j in range(32):
        res[j] = robust_interp(t, j, sets, order, model)
        print('interp %2d: rows kept %2d, max err %s' % (j, res[j]['rows'], '%.1e' % res[j]['err'] if res[j]['err'] else '-'))
        sys.stdout.flush()
    json.dump(res, open(vdata.path('lsp10r_interp_q%d.json') % qm, 'w'))
    r1 = np.array([res[j]['r1'] for j in range(32)]); r2 = np.array([res[j]['r2'] for j in range(32)])
    print('residual (0,0,0) across interp: r1 std max %.1e, r2 std max %.1e' % (r1.std(0).max(), r2.std(0).max()))
