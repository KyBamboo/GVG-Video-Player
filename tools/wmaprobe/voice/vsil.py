# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""LPC measurement through silence frames (pure AR synthesis of the known comfort-noise sequence)."""
import json, os
import numpy as np
import vlib as V
import vmeas as M
import vstreams as S

_here = os.path.dirname(os.path.abspath(__file__))
SEQ = np.array(json.load(open(os.path.join(_here, 'data', 'seq_silence2.json')))['s'])   # excitation at silence gain 230

def fit_frame(y, fi, p, gain_scale=None, offs=None):
    """AR(p) + gain fit of silence frame fi (offset from the pRNG). Returns (a, gain factor, residual)."""
    o = S.prng(fi, 0, 160) if offs is None else offs[fi]
    rows = list(range(fi * 160, fi * 160 + 160))
    A = np.zeros((160, p + 1))
    b = np.zeros(160)
    for i, n in enumerate(rows):
        A[i, :p] = y[n - p:n][::-1] if n >= p else np.concatenate([y[:n][::-1], np.zeros(p - n)])
        A[i, p] = -SEQ[o + i]
        b[i] = -y[n]
    x, *_ = np.linalg.lstsq(A, b, rcond=None)
    r = b - A @ x
    return x[:p], x[p], np.sqrt((r ** 2).mean())

def measure(t, sets, gain=230, reps=2):
    """LSF vectors for LSP index tuples: each set gets 1 + reps silence frames; returns (lsf means, worst residual,
    spread between the reps)."""
    import vparse as P
    p = P.Fmt(t).lsps
    descs = []
    for L in sets:
        descs += [S.silence(L, gain)] * (1 + reps)
    y = V.decode(t, S.pack_frames(t, descs))
    out, worst, spread = [], 0, 0
    for k in range(len(sets)):
        ws = []
        for r in range(reps):
            fi = k * (1 + reps) + 1 + r
            a, g, res = fit_frame(y, fi, p)
            worst = max(worst, res)
            ws.append(M.lsf(a))
        ws = np.array(ws)
        spread = max(spread, np.abs(ws - ws.mean(0)).max())
        out.append(ws.mean(0))
    return np.array(out), worst, spread

def measure_robust(t, sets, reps=2, gains=(230, 215, 200, 180), limit=1.3):
    """measure() with a lower silence gain for sets whose frames clip or fit badly. Returns (lsf, residual per set)."""
    import vparse as P
    p = P.Fmt(t).lsps
    todo = list(range(len(sets)))
    out = [None] * len(sets)
    res_of = [None] * len(sets)
    for gain in gains:
        if not todo:
            break
        descs = []
        for k in todo:
            descs += [S.silence(sets[k], gain)] * (1 + reps)
        y = V.decode(t, S.pack_frames(t, descs))
        again = []
        for j, k in enumerate(todo):
            ws, worst = [], 0
            peak = np.abs(y[j * (1 + reps) * 160:(j + 1) * (1 + reps) * 160]).max()
            for r in range(reps):
                fi = j * (1 + reps) + 1 + r
                a, g, res = fit_frame(y, fi, p)
                worst = max(worst, res)
                ws.append(M.lsf(a))
            if (worst > limit or peak >= 32767) and gain != gains[-1]:
                again.append(k)
            else:
                out[k] = np.mean(ws, 0)
                res_of[k] = worst
        todo = again
    return np.array(out), np.array(res_of)
