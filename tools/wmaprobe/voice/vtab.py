# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measured tables and the LSP model."""
import json, os
import numpy as np
_h = os.path.dirname(os.path.abspath(__file__))

def lsp10i_tables():
    raw = json.load(open(os.path.join(_h, 'data', 'lsp10i_s123_final.json')))
    D = {}
    for s in (1, 2, 3):
        A = np.array(raw['b88_s%d' % s]); B = np.array(raw['b29_s%d' % s])
        D[s] = ((A - A[0]) + (B - B[0])) / 2
    D[0] = np.array(json.load(open(os.path.join(_h, 'data', 'lsp10i_s0_final.json')))['D0'])
    return D

def stabilize(w, lo=0.0015 * np.pi, gap=0.0125 * np.pi, hi=0.9985 * np.pi):
    """Hypothesis: lower bound, minimum spacing, upper bound, then sort if out of order."""
    w = np.array(w, dtype=float)
    w[0] = max(w[0], lo)
    for n in range(1, len(w)):
        w[n] = max(w[n], w[n - 1] + gap)
    w[-1] = min(w[-1], hi)
    return np.sort(w)

def lsp10i(v, D=None):
    D = D or lsp10i_tables()
    return D[0][v[0]] + D[1][v[1]] + D[2][v[2]] + D[3][v[3]]
