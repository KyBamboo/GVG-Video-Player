# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Synthesis-state readout: a silence frame after frame P is a pure all-pole synthesis whose initial state is P's
last p synthesis samples; with the silence frame's LPC and excitation known, those samples follow by least squares.
read(t, descs, k) -> the synthesis state at the end of frame k (descs[k + 1] must be a silence frame with the same
LSP set as frame k, so its LPC is that set's)."""
import vdata
import json
import numpy as np
import vlib as V, vstreams as S, vparse as P, vsil

_gs = json.load(open(vdata.path('gain_silence2.json')))['gain']

def lpc_of(t, L, p, reps=6):
    """LPC of LSP set L, fitted from a pure silence stream."""
    y = V.decode(t, S.pack_frames(t, [S.silence(L, 200)] * (reps + 1)))
    return np.mean([vsil.fit_frame(y, fi, p)[0] for fi in range(1, reps + 1)], 0)

def state_from(y, a, fi, gain_idx, p):
    """Solve the p synthesis samples before frame fi from its output (silence frame with gain gain_idx)."""
    o = S.prng(fi, 0, 160)
    e = _gs[gain_idx] * vsil.SEQ[o:o + 160]
    # zero-state response to e
    def synth(x, init):
        buf = list(init[::-1])  # oldest first
        out = []
        for v in x:
            acc = v - sum(a[k] * buf[-1 - k] for k in range(p))
            buf.append(acc)
            out.append(acc)
        return np.array(out)
    zs = synth(e, np.zeros(p))
    G = np.zeros((160, p))
    for k in range(p):
        init = np.zeros(p); init[k] = 1.0   # init[k] = s[-1-k]
        G[:, k] = synth(np.zeros(160), init)
    seg = y[fi * 160:fi * 160 + 160] - zs
    st, *_ = np.linalg.lstsq(G, seg, rcond=None)
    r = seg - G @ st
    return st, np.sqrt((r ** 2).mean())

def read(t, descs, k, gain_idx=200, p=None, a=None, y=None):
    fmt = P.Fmt(t)
    p = p or fmt.lsps
    if y is None:
        y = V.decode(t, S.pack_frames(t, descs, pad=S.silence(descs[k + 1]['lsp'], gain_idx)))
    return state_from(y, a, k + 1, gain_idx, p)

def free_columns(y, a, fi, gain_idx, p, components, frame_len=160):
    """Fit unknown gains of excitation components of frame fi-1 (each a 160-sample excitation shape, synthesized
    from a zero state through LPC a) to the silence frame fi's free response. Returns gains, residual."""
    o = S.prng(fi, 0, 160)
    e = _gs[gain_idx] * vsil.SEQ[o:o + 160]
    def synth(x, init):
        buf = list(init[::-1])
        out = []
        for v in x:
            acc = v - sum(a[k] * buf[-1 - k] for k in range(p))
            buf.append(acc)
            out.append(acc)
        return np.array(out)
    zs = synth(e, np.zeros(p))
    target = y[fi * 160:fi * 160 + 160] - zs
    cols = []
    for c in components:
        sP = synth(c, np.zeros(p))
        state = sP[-1:-p - 1:-1]
        cols.append(synth(np.zeros(160), state))
    X = np.stack(cols, 1)
    g, *_ = np.linalg.lstsq(X, target, rcond=None)
    r = target - X @ g
    return g, np.sqrt((r ** 2).mean())
