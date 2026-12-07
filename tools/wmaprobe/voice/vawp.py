# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""AW probe: AW frames after near-silent frames at a flat LSP set; Windows' excitation estimate per AW frame (inverse
LPC of its output)."""
import ctypes
import numpy as np
import vlib as V, vstreams as S, vparse as P, vours, vawx, vread
LF = (63, 27, 15, 14)
t = V.vtypes()[1]
fmt = P.Fmt(t)
_a = None
def lpc():
    global _a
    if _a is None:
        _a = vread.lpc_of(t, LF, 10, reps=3)
    return _a
def inv(x, a):
    e = np.zeros(len(x))
    for k in range(len(x)):
        e[k] = x[k] + sum(a[i] * x[k - 1 - i] for i in range(10) if k - 1 - i >= 0)
    return e
def run(frames, pre=2):
    """frames: AW frame dicts. Returns per frame Windows' and our excitation estimates (160 each)."""
    descs = []; idx = []
    for fr in frames:
        descs += [S.silence(LF, 0)] * pre
        idx.append(len(descs)); descs.append(fr)
    data = S.pack_frames(t, descs, pad=S.silence(LF, 0))
    w = V.decode(t, data)
    vours.raw(1); s = vours.ours_f(t, data); vours.raw(0)
    a = lpc()
    ew = inv(w, a); eo = inv(s, a)
    global last_pf
    o = vours.ours_f(t, data)
    ep = inv(o, a)
    last_pf = [ep[i * 160:(i + 1) * 160] for i in idx]
    return [(ew[i * 160:(i + 1) * 160], eo[i * 160:(i + 1) * 160]) for i in idx]
def peaks(x, rel=0.25):
    m = np.abs(x).max()
    return [(int(k), round(float(x[k]) / m, 2)) for k in np.where(np.abs(x) > rel * m)[0]]
