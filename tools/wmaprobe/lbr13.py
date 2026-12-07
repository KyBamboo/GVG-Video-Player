# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the stereo synthesis, on streams made by hand (a random mono core,
every frame a key frame whose header lbr32 writes; the high band silent).

  lbr13.py level             the gains for each level
  lbr13.py phase             each phase: the complex gains of both channels
  lbr13.py decor C           decorrelation C everywhere: what is left beside Re(a Z)
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr9, lbr10, lbr32

F = 2048
# the settings block of the encoder's key frames (level0.5's), then 1 and the 6-bit field
SETTINGS = '101000000001100001000101110111000000000000001110010001000000011000000101011101010100000'
SILENT_HB = '1001101010' + '10000000' + '101' * 7 + ('0' + '10' + '0' + '000000') * 8


def header(level, decor, phase, modes=('a', 'f', 'a'), hb=SILENT_HB):
    return SETTINGS + '1' + '000011' + lbr32.stereo(modes, level, decor, phase) + '000' + hb


class Stream:
    def __init__(self, exts, seed=1):
        self.t = lbr.lbr_types()[0]
        self.core_frames = lbr9.Core(self.t, exts, seed=seed)
        self.exts = exts
        self.y = self.core_frames.run()
        fs = [L.frame(self.t, self.core_frames.frame(i)) for i in range(len(exts))]
        self.core, _ = L.ours(lbr.core_of(self.t), L.packets(self.t, fs, tail=4))
        n = len(exts)
        self.M = np.array([L.coefs_at(self.core, (i - 1) * F, F, 0) for i in range(n)])
        self.Q = lbr10.mdst_of(self.M)

    def out(self, k, ch):
        return L.coefs_at(self.y, (k - 1) * F, F, ch)


def fit(s, k, a, b):
    """Both channels over bins a..b of frame k: y = Re(g Z) + rest."""
    m, q = s.M[k][a:b], s.Q[k][a:b]
    A = np.stack([m, -q], 1)
    res = []
    for ch in (0, 1):
        o = s.out(k, ch)[a:b]
        h, *_ = np.linalg.lstsq(A, o, rcond=None)
        r = o - A @ h
        res.append((complex(h[0], h[1]), np.sqrt((r @ r) / (m @ m))))
    return res


def main():
    cmd = sys.argv[1]
    n = 10
    if cmd == 'level':
        for v in list(range(0, 6)) + [-1, -3]:
            s = Stream([header([v] * 20, [0] * 20, [0] * 20)] * n)
            (g0, r0), (g1, r1) = fit(s, 5, 8, 1000)
            x = (g0.real - g1.real) / (g0.real + g1.real)
            print('level %3d: gains %.6f %.6f (imag %.1e %.1e) rest %.1e %.1e  x %.6f  tanh %.6f' % (
                v, g0.real, g1.real, g0.imag, g1.imag, r0, r1, x, np.tanh(v * np.log(10) / 20)))
    if cmd == 'phase':
        for p in range(-3, 5):
            s = Stream([header([0] * 20, [0] * 20, [p] * 20)] * n)
            (g0, r0), (g1, r1) = fit(s, 5, 8, 1000)
            print('phase %2d: ch0 %.4f at %+7.2f deg, ch1 %.4f at %+7.2f deg, rest %.1e %.1e' % (
                p, abs(g0), np.degrees(np.angle(g0)), abs(g1), np.degrees(np.angle(g1)), r0, r1))
    if cmd == 'decor':
        c = int(sys.argv[2])
        s = Stream([header([0] * 20, [c] * 20, [0] * 20)] * n)
        for a, b in ((8, 64), (64, 256), (256, 704), (704, 1000)):
            (g0, r0), (g1, r1) = fit(s, 5, a, b)
            print('bins %d-%d: ch0 %.4f %+6.1f rest %.4f | ch1 %.4f %+6.1f rest %.4f' % (
                a, b, abs(g0), np.degrees(np.angle(g0)), r0, abs(g1), np.degrees(np.angle(g1)), r1))


if __name__ == '__main__':
    main()
