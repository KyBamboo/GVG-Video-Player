# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the decorrelator's transient ducking. A core made of a signal's MDCT
(quantized large), every frame a key frame with one decorrelation everywhere; the decorrelated part (L - R) / 2 is
compared, slot by slot in the 256-hop transform, with the all-pass alone run on the mid (L + R) / 2.

  lbr16.py step RATIO [BIN]     a tone whose level steps by RATIO at frame 10: the gain per slot
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr9, lbr13, lbr14

N = 2048
n2 = 256
_nn = np.arange(2 * n2)
_kk = np.arange(n2)
_w2 = np.sin(np.pi * (_nn + 0.5) / (2 * n2))
_ph = np.pi / n2 * np.outer(_nn + 0.5 + n2 / 2, _kk + 0.5)
C2, S2 = _w2[:, None] * np.cos(_ph), _w2[:, None] * np.sin(_ph)
A_LINK = (0.7, 0.6, -0.5)


def link_phases(band_centre):
    """The per-band link phases (radians, the 256-hop transform's convention: conjugated)."""
    k = np.radians(0.1055) * band_centre
    return np.exp(-1j * np.array([np.pi + k, np.pi + k * 4 / 3, -k]))


def slots(x):
    ns = len(x) // n2 - 1
    return np.array([x[s * n2:s * n2 + 2 * n2] @ C2 + 1j * (x[s * n2:s * n2 + 2 * n2] @ S2) for s in range(ns)])


def allpass(Z, q, g=1.0):
    ns = len(Z)
    y = np.zeros_like(Z)
    y[1:] = Z[:-1] * g
    for d, a, qq in zip((1, 2, 3), A_LINK, q):
        out = np.zeros_like(y)
        st = np.zeros_like(y)
        for s in range(ns):
            o = qq * (st[s - d] if s >= d else 0) - a * y[s]
            st[s] = y[s] + a * o
            out[s] = o
        y = out
    return y


def stream_of(x, c, nfr):
    """Windows' output for a core holding x's MDCT, decorrelation c everywhere."""
    t = lbr.lbr_types()[0]
    Mx = lbr14.analyse(x, nfr + 1, lbr14.C)
    scale = 3000 / np.abs(Mx).max()
    exts = [lbr13.header([0] * 20, [c] * 20, [0] * 20)] * nfr
    cc = lbr9.Core(t, exts, seed=3)
    for i in range(nfr):
        lv = {n: int(round(v)) for n, v in enumerate(Mx[i + 1][:1023] * scale) if int(round(v))}
        lv[1023] = 1
        cc.levels[i] = lv
    y = cc.run().astype(np.float64)
    return (y[:, 0] + y[:, 1]) / 2, (y[:, 0] - y[:, 1]) / 2


def main():
    cmd = sys.argv[1]
    if cmd == 'step':
        ratio = float(sys.argv[2])
        b0 = float(sys.argv[3]) if len(sys.argv) > 3 else 300.3
        nfr = 24
        n = (nfr + 2) * N
        env = np.where(np.arange(n) < 10 * N, 1.0, ratio)
        x = env * np.cos(np.pi * b0 / N * np.arange(n) + 0.3)
        mid, dec = stream_of(x, 9, nfr)
        Zm, Zd = slots(mid), slots(dec)
        ref = allpass(Zm, link_phases(304.0))
        kb = int(b0 / 8)
        alpha = np.sqrt(9 / 11)
        print('slot  |mid|     |dec|/(alpha |allpass(mid)|) at slot bin %d (and %d)' % (kb, kb + 1))
        for s in range(60, min(len(Zm), 140)):
            r0 = abs(Zd[s, kb]) / max(alpha * abs(ref[s, kb]), 1e-12)
            r1 = abs(Zd[s, kb + 1]) / max(alpha * abs(ref[s, kb + 1]), 1e-12)
            print('%4d  %8.2f  %.4f  %.4f' % (s, abs(Zm[s, kb]), r0, r1))


if __name__ == '__main__':
    main()
