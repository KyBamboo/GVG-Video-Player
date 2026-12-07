# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the decorrelator seen through stationary sinusoids (a core made of a
sinusoid's MDCT, quantized large): for a steady input its output is steady, so it has a complex gain per frequency.

  lbr15.py gain             the gain of the decorrelated part for each decorrelation value (one tone)
  lbr15.py phase C A B      the decorrelated part's complex gain at bin centres A..B (decorrelation C)
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr9, lbr13, lbr14

N = 2048


def tone(b0, c, nfr=24, amp=300, off=0.0, level=0, phase=0, phi=0.3):
    """Mid and decorrelated parts of a tone at bin centre b0 (+ off bins): per frame, the MDCT at b0."""
    t = lbr.lbr_types()[0]
    w = np.pi * (b0 + 0.5 + off) / N
    x = np.cos(w * np.arange((nfr + 2) * N) + phi)
    Mx = lbr14.analyse(x, nfr + 1, lbr14.C)
    scale = amp / max(np.abs(Mx[2:nfr, b0]).max(), 1e-9)
    exts = [lbr13.header([level] * 20, [c] * 20, [phase] * 20)] * nfr
    cc = lbr9.Core(t, exts, seed=3)
    for i in range(nfr):
        lv = {}
        for n in range(max(b0 - 40, 0), min(b0 + 41, 1023)):
            v = int(round(Mx[i + 1][n] * scale))
            if v:
                lv[n] = v
        lv[1023] = 1
        cc.levels[i] = lv
    y = cc.run()
    l0 = np.array([L.coefs_at(y, (k - 1) * N, N, 0) for k in range(nfr)])
    l1 = np.array([L.coefs_at(y, (k - 1) * N, N, 1) for k in range(nfr)])
    return (l0 + l1) / 2, (l0 - l1) / 2


def complex_amp(seq, b0, ks):
    """seq[k] = Re(A e^{j k d}), d the phase step of bin b0 per frame: A."""
    d = np.pi * (b0 + 0.5)
    A = np.stack([np.cos(ks * d), -np.sin(ks * d)], 1)
    h, *_ = np.linalg.lstsq(A, seq[ks], rcond=None)
    r = seq[ks] - A @ h
    return complex(h[0], h[1]), np.sqrt((r @ r) / max(seq[ks] @ seq[ks], 1e-30))


def main():
    cmd = sys.argv[1]
    ks = np.arange(6, 20)
    if cmd == 'gain':
        b0 = 300
        for c in range(10):
            mid, dec = tone(b0, c)
            am, rm = complex_amp(mid[:, b0], b0, ks)
            ad, rd = complex_amp(dec[:, b0], b0, ks)
            h = ad / am
            print('decor %d: |H| %.5f  angle %+7.2f  (fit residuals %.1e %.1e)  cos-sin model: %.5f' % (
                c, abs(h), np.degrees(np.angle(h)), rm, rd, np.sin(np.pi * c / 18)))
    if cmd == 'phase':
        c, a, b = int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
        for b0 in range(a, b):
            mid, dec = tone(b0, c)
            am, rm = complex_amp(mid[:, b0], b0, ks)
            ad, rd = complex_amp(dec[:, b0], b0, ks)
            h = ad / am
            print('bin %4d: |H| %.4f angle %+7.2f  (residual %.1e)' % (b0, abs(h), np.degrees(np.angle(h)), rd), flush=True)


if __name__ == '__main__':
    main()


def sweep(b0, c=9, steps=16):
    """H at bin b0 for tones from its centre to two bins up: the per-frame filter's response around the circle."""
    out = []
    ks = np.arange(6, 20)
    for i in range(steps):
        off = (2.0 * i + 1) / steps
        mid, dec = tone(b0, c, off=off - (1.0 if off >= 1 else 0) if False else off)
        th = np.pi * (b0 + 0.5 + off)
        A = np.stack([np.cos(ks * th), -np.sin(ks * th)], 1)
        hm, *_ = np.linalg.lstsq(A, mid[ks, b0], rcond=None)
        hd, *_ = np.linalg.lstsq(A, dec[ks, b0], rcond=None)
        rd = dec[ks, b0] - A @ hd
        h = complex(*hd) / complex(*hm)
        out.append((off, h, np.sqrt((rd @ rd) / max(dec[ks, b0] @ dec[ks, b0], 1e-30))))
    return out


if __name__ == '__main__' and sys.argv[1] == 'sweep':
    for b0 in [int(a) for a in sys.argv[2:]]:
        res = sweep(b0)
        print('bin', b0)
        for off, h, r in res:
            print('  offset %.3f: |H| %.4f angle %+8.2f residual %.1e' % (off, abs(h), np.degrees(np.angle(h)), r))
        H = np.array([h for _, h, _ in res])
        taps = np.fft.fft(H * np.exp(-1j * np.pi * np.arange(len(H)) / len(H) * 0)) / len(H)  # H(th) = sum_m h_m e^{-j th m}
        print('  taps by frame lag:', ' '.join('%d:%.3f@%+.0f' % (m if m < 8 else m - 16, abs(x), np.degrees(np.angle(x))) for m, x in enumerate(taps) if abs(x) > 0.02))


def mixing(level, c, phase=0, bins=(300, 302)):
    """L = aL M + bL A, R = aR M + bR A at band 288-320, A the decorrelator's unit output (from c = 9 alone): from two
    tones whose A differs in phase. Returns (aL, bL, aR, bR)."""
    ks = np.arange(6, 20)
    rows = {'L': [], 'R': []}
    for b0 in bins:
        mid0, dec9 = tone(b0, 9)
        m, _ = complex_amp(mid0[:, b0], b0, ks)
        a9, _ = complex_amp(dec9[:, b0], b0, ks)
        A = a9 / (0.9989 * np.sqrt(9 / 11))
        mid, dec = tone(b0, c, level=level, phase=phase)
        for name, seq in (('L', mid + dec), ('R', mid - dec)):
            y, _ = complex_amp(seq[:, b0], b0, ks)
            rows[name].append((m, A, y))
    out = []
    for name in ('L', 'R'):
        (m1, A1, y1), (m2, A2, y2) = rows[name]
        sol = np.linalg.solve(np.array([[m1, A1], [m2, A2]]), np.array([y1, y2]))
        out += list(sol)
    return out
