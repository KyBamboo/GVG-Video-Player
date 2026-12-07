# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Residual-LSP superframe measurements through silence frames."""
import numpy as np
import vlib as V, vstreams as S, vparse as P
import vsil, vmeas as M, vtab

def run(t, plan, gain=200, ibits=(8, 6, 5, 5), rbits=(7, 6, 6)):
    """plan: list of (I tuple, interp, r tuple). Returns per superframe (L1, L2, L2 check, worst residual), using
    L3 of each superframe = stabilized model of I (lsp10i) and old = the previous superframe's L3."""
    p = P.Fmt(t).lsps
    sfs = []
    for I, interp, r in plan:
        fields = [(v, b) for v, b in zip(I, ibits)] + [(interp, 5)] + [(v, b) for v, b in zip(r, rbits)]
        sfs.append((fields, [S.silence_nolsp(gain)] * 3))
    y = V.decode(t, S.pack_residual(t, sfs))
    return y

def solve(y, plan, model, p=10, start=1):
    """model(I) -> L3 (stabilized LSFs). Returns list of dicts per superframe k >= start."""
    out = []
    for k in range(start, len(plan)):
        old = model(plan[k - 1][0])
        L3 = model(plan[k][0])
        fits = [vsil.fit_frame(y, 3 * k + j, p) for j in range(3)]
        w = [M.lsf_robust(f[0]) for f in fits]
        if any(len(x) != p for x in w):
            out.append(None)
            continue
        L1 = 2 * w[0] - old
        L2 = 2 * w[1] - L1
        L2b = 2 * w[2] - L3
        out.append(dict(old=old, L3=L3, L1=L1, L2=(L2 + L2b) / 2, L2a=L2, L2b=L2b, res=max(f[2] for f in fits), w=w))
    return out
