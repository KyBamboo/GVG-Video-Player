# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Shaping (Wiener) filter per LPC from hardcoded streams: y_Windows = m[n] * (f * s) with s our synthesis (exact to
~34 dB), m the gain control (unit 80, alpha 0.99, from 0 at the start), f an FIR fitted by LS (iterated with m)."""
import numpy as np
import vlib as V, vstreams as S, vours

def agc(s, fs, unit=80, alpha=0.99):
    m = np.zeros(len(s)); mem = 0.0
    for u0 in range(0, len(s), unit):
        den = np.abs(fs[u0:u0 + unit]).sum()
        R = np.abs(s[u0:u0 + unit]).sum() / den if den > 0 else 1.0
        for n in range(u0, min(u0 + unit, len(s))):
            mem = alpha * mem + (1 - alpha) * R
            m[n] = mem
    return m

def measure(t, L, K=30, taps=48, seed=1, gain=45):
    rng = np.random.default_rng(seed)
    descs = [S.hard(L, int(rng.integers(256)), gain, int(rng.integers(256)), gain) for k in range(K)]
    data = S.pack_frames(t, descs)
    y = V.decode(t, data)[:K * 160]
    vours.raw(1)
    s = vours.ours(t, data)[0][:K * 160]
    vours.raw(0)
    f = np.zeros(taps); f[0] = 1
    for it in range(5):
        fs = np.convolve(s, f)[:len(s)]
        m = agc(s, fs)
        rows = np.arange(480, len(s))
        R = np.array([m[n] * s[n - taps + 1:n + 1][::-1] for n in rows])
        f, *_ = np.linalg.lstsq(R, y[rows], rcond=None)
    fs = np.convolve(s, f)[:len(s)]
    m = agc(s, fs)
    res = y[480:] - (m * fs)[480:]
    return f, np.sqrt((res ** 2).mean()), np.sqrt((y[480:] ** 2).mean())
