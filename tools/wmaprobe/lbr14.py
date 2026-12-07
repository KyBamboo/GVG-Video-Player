# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): an exact MDCT / MDST pair (sine window, 50% overlap) to model the
stereo synthesis with, checked against lbr10.mdst_of.

  lbr14.py check      MDST from the MDCT frames (lbr10.mdst_of) against the MDST computed directly
  lbr14.py t          the MDCT of a signal made only of MDST coefficients: how it relates to the MDST's own
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import lbr10

N = 2048


def basis(N=N):
    n = np.arange(2 * N)
    k = np.arange(N)
    w = np.sin(np.pi * (n + 0.5) / (2 * N))
    ph = np.pi / N * np.outer(n + 0.5 + N / 2, k + 0.5)
    return w[:, None] * np.cos(ph), w[:, None] * np.sin(ph)


C, S = basis()


def analyse(x, nf, which=C):
    """Frames f = 0..nf-1 over x[f N : f N + 2N]."""
    return np.array([x[f * N:f * N + 2 * N] @ which for f in range(nf)])


def synthesise(X, which=C):
    nf = len(X)
    x = np.zeros((nf + 1) * N)
    for f in range(nf):
        x[f * N:f * N + 2 * N] += which @ X[f] * (2.0 / N)
    return x


def main():
    cmd = sys.argv[1]
    rng = np.random.default_rng(1)
    if cmd == 'check':
        x = rng.standard_normal(12 * N)
        M = analyse(x, 10, C)
        Q = analyse(x, 10, S)
        K = lbr10.mdst_of(M, 200)
        for f in range(2, 8):
            r = Q[f] - K[f]
            print('frame %d: MDST vs mdst_of rel err %.4f (sign-flipped %.4f)' % (
                f, np.sqrt((r @ r) / (Q[f] @ Q[f])), np.sqrt(((Q[f] + K[f]) ** 2).sum() / (Q[f] @ Q[f]))))
        # perfect reconstruction
        y = synthesise(M, C)
        print('MDCT round trip rel err', np.sqrt(((y[2 * N:8 * N] - x[2 * N:8 * N]) ** 2).sum() / (x[2 * N:8 * N] ** 2).sum()))
        y = synthesise(Q, S)
        print('MDST round trip rel err', np.sqrt(((y[2 * N:8 * N] - x[2 * N:8 * N]) ** 2).sum() / (x[2 * N:8 * N] ** 2).sum()))
    if cmd == 't':
        Sx = rng.standard_normal((10, N))
        x = synthesise(Sx, S)
        M = analyse(x, 10, C)
        K = lbr10.mdst_of(Sx, 200)  # the MDCT -> MDST kernel applied to the sine coefficients
        for f in range(2, 8):
            print('frame %d: MDCT of the sine part vs K[S]: rel err %.4f, vs -K[S]: %.4f' % (
                f, np.sqrt(((M[f] - K[f]) ** 2).sum() / (M[f] @ M[f])), np.sqrt(((M[f] + K[f]) ** 2).sum() / (M[f] @ M[f]))))


if __name__ == '__main__':
    main()
