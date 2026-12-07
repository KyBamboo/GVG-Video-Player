# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Model of the shaping (Wiener) filter from LPC: magnitude from a curve of normalized log-spectral depth, minimum
phase, truncated, normalized."""
import json
import numpy as np

def curve_from(sol, nb=32):
    xs = (np.arange(nb) + 0.5) / nb
    return xs, np.array(sol[:nb])

def model_f(a, curve, k=5 / 13, taps=47, norm='energy', phase='min'):
    xs, ys = curve
    A = np.fft.rfft(np.concatenate([[1], a]), 128)
    Lp = np.log10(np.abs(A) ** 2)
    mx, mn = Lp.max(), Lp.min(); r = mx - mn
    depth = (mx - Lp) / r
    pw = np.interp(depth, xs, ys)
    lmag = k * r * pw                       # log10 |F|
    full = np.concatenate([lmag, lmag[-2:0:-1]])   # 128-point symmetric
    if phase == 'min':
        c = np.fft.ifft(full * np.log(10)).real    # real cepstrum of ln|F|
        fold = np.zeros(128); fold[0] = c[0]; fold[1:64] = 2 * c[1:64]; fold[64] = c[64]
        H = np.exp(np.fft.fft(fold))
        h = np.fft.ifft(H).real
    else:
        h = np.fft.ifft(10 ** full).real
        h = np.roll(h, taps // 2)
    h = h[:taps]
    if norm == 'energy':
        h = h / np.sqrt((h ** 2).sum())
    return h
