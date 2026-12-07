# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the stereo synthesis as worked out (lbr13-16), as a model to compare
with Windows' output on streams made by hand.

Per frame and stereo band, from the mono core's complex spectrum Z = MDCT + j MDST (the exact MDST, from the
neighbouring frames) and the decorrelator's A_c (the same transform of the decorrelated mono):
  L = k Re(e^{j phiL} ((1 + u) Z + b A_c)),  R = k Re(e^{j phiR} ((1 - u) Z - b A_c))
The decorrelator: the mono through a 256-hop complex lapped transform (sine window 512), per bin
g z^-1 prod_{d=1,2,3} (Q_d z^-d - a_d) / (1 - a_d Q_d z^-d) over slots (a = 0.7, 0.6, -0.5, Q per bin), each stereo
band's output scaled per slot by min(1, sqrt(input energy / output energy)), then synthesis.

  lbr33.py decor C [OFFSET]     decorrelation C everywhere: the model's (L - R) / 2 against Windows'
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr10, lbr13

F = 2048
# the stereo bands (measured with one band's level at a time; lbr10.EDGES was wrong above 288)
EDGES = [0, 8, 16, 24, 32, 48, 64, 80, 96, 128, 160, 192, 224, 256, 288, 352, 448, 576, 736, 1120, 2048]
N2 = 256
_n = np.arange(2 * N2)
_k = np.arange(N2)
_w = np.sin(np.pi * (_n + 0.5) / (2 * N2))
_ph = np.pi / N2 * np.outer(_n + 0.5 + N2 / 2, _k + 0.5)
C2, S2 = _w[:, None] * np.cos(_ph), _w[:, None] * np.sin(_ph)
A_LINK = (0.7, 0.6, -0.5)
KAPPA = np.radians(0.1055)  # per 2048-bin of frequency


def stereo_params(v, c, p):
    Rp = 10 ** (v / 5)
    t = (Rp - 1) / (2 * (Rp + 1))
    rho = 1 - c / 10
    S = 2 / (1 + rho * np.sqrt(1 - 4 * t * t))
    u = S * t
    b = np.sqrt(max(S - 1 - u * u, 0))
    th = np.radians(22.5 * p)
    PL, PR = S + 2 * u, S - 2 * u
    phL = -np.angle(PL + rho * np.sqrt(PL * PR) * np.exp(2j * th))
    phR = phL + 2 * th
    eL, eR = np.exp(1j * phL), np.exp(1j * phR)
    den = abs((1 + u) * eL + (1 - u) * eR) ** 2 + b * b * abs(eL - eR) ** 2
    k = min(np.sqrt(4 / den), 5.0) if den > 0 else 5.0
    return u, b, eL, eR, k


def band_of_slot_bin(kb):
    f = 8 * kb + 4
    for i, (a, b) in enumerate(zip(EDGES, EDGES[1:])):
        if a <= f < b:
            return i
    return len(EDGES) - 2


def link_phases_per_bin():
    """Q per slot bin, from its stereo band's centre (the transform here rotates the other way from the 2048
    model: conjugated)."""
    fc = np.array([(EDGES[band_of_slot_bin(kb)] + EDGES[band_of_slot_bin(kb) + 1]) / 2
                   - (4 if band_of_slot_bin(kb) < 4 else 0) for kb in range(N2)])
    k = KAPPA * fc
    q = np.stack([np.pi + k, np.pi + k * 4 / 3, -k], 1)
    return np.exp(-1j * q)


def decorrelate(m, offset=0, duck=True, qbins=None, slots_out=False):
    """The decorrelated mono, slots starting at sample offset (slots_out: its slot coefficients instead)."""
    x = np.concatenate([np.zeros(offset), m])
    ns = len(x) // N2 - 1
    Z = np.array([x[s * N2:s * N2 + 2 * N2] @ C2 + 1j * (x[s * N2:s * N2 + 2 * N2] @ S2) for s in range(ns)])
    Q = link_phases_per_bin() if qbins is None else qbins
    y = np.zeros_like(Z)
    y[1:] = Z[:-1]
    # bands 17 and up have only the first two links
    three = np.array([band_of_slot_bin(kb) < 17 for kb in range(N2)])
    for m_, (d, a) in enumerate(zip((1, 2, 3), A_LINK)):
        out = np.zeros_like(y)
        st = np.zeros_like(y)
        for s in range(ns):
            o = Q[:, m_] * (st[s - d] if s >= d else 0) - a * y[s]
            st[s] = y[s] + a * o
            out[s] = o
        if m_ == 2:
            out[:, ~three] = y[:, ~three]
        y = out
    if duck:
        bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
        for bi in range(len(EDGES) - 1):
            sel = bands == bi
            if not sel.any():
                continue
            pin = (np.abs(Z[:, sel]) ** 2).sum(1)
            pout = (np.abs(y[:, sel]) ** 2).sum(1)
            g = np.where(pout > pin, np.sqrt(pin / np.maximum(pout, 1e-300)), 1.0)
            y[:, sel] *= g[:, None]
    if slots_out:
        return y
    t = np.zeros(len(x))
    for s in range(ns):
        t[s * N2:s * N2 + 2 * N2] += (C2 @ y[s].real + S2 @ y[s].imag) * (1.0 / N2)
    return t[offset:]


def mdst_at(y, start, n=F):
    t = np.arange(2 * n)
    k = np.arange(n)
    B = np.sin(np.pi / n * np.outer(k + 0.5, t + 0.5 + n / 2))
    w = np.sin(np.pi * (t + 0.5) / (2 * n))
    x = y[start:start + 2 * n].astype(np.float64)
    if len(x) < 2 * n:
        x = np.concatenate([x, np.zeros(2 * n - len(x))])
    return B @ (x * w) / (n / 2)


def main():
    cmd = sys.argv[1]
    if cmd == 'decor':
        c = int(sys.argv[2])
        offset = int(sys.argv[3]) if len(sys.argv) > 3 else 0
        nfr = 14
        s = lbr13.Stream([lbr13.header([0] * 20, [c] * 20, [0] * 20)] * nfr, seed=5)
        m = s.core[:, 0].astype(np.float64)
        d = decorrelate(m, offset)
        u, b, eL, eR, k = stereo_params(0, c, 0)
        for fr in range(4, 10):
            A = L.coefs_at(d[:, None], (fr - 1) * F, F, 0)
            Dw = (s.out(fr, 0) - s.out(fr, 1)) / 2
            pred = b * A
            r = Dw[8:1000] - pred[8:1000]
            g = (Dw[8:1000] @ pred[8:1000]) / (pred[8:1000] @ pred[8:1000])
            print('frame %d: model vs Windows decorrelated part: rel err %.4f (best gain %.4f)' % (
                fr, np.sqrt((r @ r) / (Dw[8:1000] @ Dw[8:1000])), g))


if __name__ == '__main__':
    main()


def synth_frames(m, nfr, params, offset=128):
    """Model L and R MDCT frames (1..nfr-2) for a mono time signal m and per-band (v, c, p) lists."""
    d = decorrelate(m, offset, True)
    out = {}
    for fr in range(1, nfr - 1):
        Zr = L.coefs_at(m[:, None], (fr - 1) * F, F, 0)
        Zi = mdst_at(m, (fr - 1) * F)
        Ar = L.coefs_at(d[:, None], (fr - 1) * F, F, 0)
        Ai = mdst_at(d, (fr - 1) * F)
        Z = Zr + 1j * Zi
        A = Ar + 1j * Ai
        Lf = np.zeros(F)
        Rf = np.zeros(F)
        for j, (a, b_) in enumerate(zip(EDGES, EDGES[1:])):
            v, c, p = params[j]
            u, b, eL, eR, k = stereo_params(v, c, p)
            Lf[a:b_] = k * (eL * ((1 + u) * Z[a:b_] + b * A[a:b_])).real
            Rf[a:b_] = k * (eR * ((1 - u) * Z[a:b_] - b * A[a:b_])).real
        out[fr] = (Lf, Rf)
    return out


if __name__ == '__main__' and sys.argv[1] == 'full':
    v, c, p = int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
    nfr = 14
    modes = ('f', 'f', 'a') if abs(v) > 5 else ('a', 'f', 'a')
    s = lbr13.Stream([lbr13.header([v] * 20, [c] * 20, [p] * 20, modes=modes)] * nfr, seed=5)
    m = s.core[:, 0].astype(np.float64)
    out = synth_frames(m, nfr, [(v, c, p)] * 20)
    for ch in (0, 1):
        row = []
        for a, b_ in zip(EDGES, EDGES[1:]):
            b_ = min(b_, 1024)
            if a >= 1024:
                continue
            num = den = 0
            for fr in range(4, 10):
                w = s.out(fr, ch)
                r = w[a:b_] - out[fr][ch][a:b_]
                num += r @ r
                den += w[a:b_] @ w[a:b_]
            row.append(np.sqrt(num / den))
        print('v %d c %d p %d ch %d: %s' % (v, c, p, ch, ' '.join('%.4f' % e for e in row)))


def slot_synthesis(m, params_of_frame, nfr, offset=128, frame_of_slot=None):
    """The whole stereo synthesis in the 256-hop domain: per slot bin, L = k e^{j phiL}((1+u) X + b D),
    R = k e^{j phiR}((1-u) X - b D), with the parameters of the slot's frame; then synthesis. Returns (L, R) time
    signals aligned with m."""
    x = np.concatenate([np.zeros(offset), m])
    ns = len(x) // N2 - 1
    X = np.array([x[s * N2:s * N2 + 2 * N2] @ C2 + 1j * (x[s * N2:s * N2 + 2 * N2] @ S2) for s in range(ns)])
    D = decorrelate(m, offset, True, slots_out=True)
    bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
    Ls = np.zeros_like(X)
    Rs = np.zeros_like(X)
    for s in range(ns):
        fr = frame_of_slot(s) if frame_of_slot else min(max((s * N2 + N2 - offset) // F + 1, 0), nfr - 1)
        prm = params_of_frame(fr)
        for j in range(len(EDGES) - 1):
            sel = bands == j
            if not sel.any():
                continue
            u, b, eL, eR, k = stereo_params(*prm[j])
            Ls[s, sel] = k * eL * ((1 + u) * X[s, sel] + b * D[s, sel])
            Rs[s, sel] = k * eR * ((1 - u) * X[s, sel] - b * D[s, sel])
    out = []
    for Y in (Ls, Rs):
        t = np.zeros(len(x))
        for s in range(ns):
            t[s * N2:s * N2 + 2 * N2] += (C2 @ Y[s].real + S2 @ Y[s].imag) * (1.0 / N2)
        out.append(t[offset:])
    return out


if __name__ == '__main__' and sys.argv[1] == 'slots':
    v, c, p = int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
    nfr = 14
    modes = ('f', 'f', 'a') if abs(v) > 5 else ('a', 'f', 'a')
    s = lbr13.Stream([lbr13.header([v] * 20, [c] * 20, [p] * 20, modes=modes)] * nfr, seed=5)
    m = s.core[:, 0].astype(np.float64)
    Lt, Rt = slot_synthesis(m, lambda fr: [(v, c, p)] * 20, nfr)
    for ch, sig in ((0, Lt), (1, Rt)):
        row = []
        for a, b_ in zip(EDGES, EDGES[1:]):
            b_ = min(b_, 1024)
            if a >= 1024:
                continue
            num = den = 0
            for fr in range(4, 10):
                w = s.out(fr, ch)
                mo = L.coefs_at(sig[:, None], (fr - 1) * F, F, 0)
                r = w[a:b_] - mo[a:b_]
                num += r @ r
                den += w[a:b_] @ w[a:b_]
            row.append(np.sqrt(num / den))
        print('slot domain v %d c %d p %d ch %d: %s' % (v, c, p, ch, ' '.join('%.4f' % e for e in row)))


def coefs(prm):
    """Per band the complex mixing coefficients (gL, hL, gR, hR): L = gL X + hL D, R = gR X + hR D."""
    out = []
    for v, c, p in prm:
        u, b, eL, eR, k = stereo_params(v, c, p)
        out.append((k * eL * (1 + u), k * eL * b, k * eR * (1 - u), -k * eR * b))
    return np.array(out)


def slot_synthesis2(m, params_of_frame, nfr, offset=128, first=0, interp='coef'):
    """As slot_synthesis, with the coefficients interpolated over each frame's 8 slots from the frame before:
    slot first + 8 (f - 1) + i (i = 0..7) gets prev + (cur - prev) (i + 1) / 8."""
    x = np.concatenate([np.zeros(offset), m])
    ns = len(x) // N2 - 1
    X = np.array([x[s * N2:s * N2 + 2 * N2] @ C2 + 1j * (x[s * N2:s * N2 + 2 * N2] @ S2) for s in range(ns)])
    D = decorrelate(m, offset, True, slots_out=True)
    bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
    Ls = np.zeros_like(X)
    Rs = np.zeros_like(X)
    cache = {}
    def cf(fr):
        fr = min(max(fr, 0), nfr - 1)
        if fr not in cache:
            cache[fr] = coefs(params_of_frame(fr))
        return cache[fr]
    for s in range(ns):
        j = s - first
        fr, i = j // 8 + 1, j % 8
        a, b = cf(fr - 1), cf(fr)
        w = {'coef': (i + 1) / 8, 'half': (i + 0.5) / 8, 'zero': i / 8, 'step': 1.0, 'nine': (i + 1) / 9,
             'sin2': np.sin(np.pi * (i + 0.5) / 16) ** 2, 'sin2b': np.sin(np.pi * (i + 1) / 16) ** 2,
             'sin2c': np.sin(np.pi * i / 16) ** 2}[interp]
        c = a + (b - a) * w
        Ls[s] = c[bands, 0] * X[s] + c[bands, 1] * D[s]
        Rs[s] = c[bands, 2] * X[s] + c[bands, 3] * D[s]
    out = []
    for Y in (Ls, Rs):
        t = np.zeros(len(x))
        for s in range(ns):
            t[s * N2:s * N2 + 2 * N2] += (C2 @ Y[s].real + S2 @ Y[s].imag) * (1.0 / N2)
        out.append(t[offset:])
    return out


if __name__ == '__main__' and sys.argv[1] == 'interp':
    nfr = 16
    seq = [int(a) for a in sys.argv[2].split(',')]
    levels = [seq[i % len(seq)] for i in range(nfr)]
    exts = [lbr13.header([levels[i]] * 20, [0] * 20, [0] * 20, modes=('f', 'f', 'a')) for i in range(nfr)]
    s = lbr13.Stream(exts, seed=5)
    m = s.core[:, 0].astype(np.float64)
    for interp in sys.argv[3].split(',') if len(sys.argv) > 3 else ('coef', 'step'):
        for first in range(-3, 4, 1):
            Lt, Rt = slot_synthesis2(m, lambda fr: [(levels[fr], 0, 0)] * 20, nfr, first=first, interp=interp)
            num = den = 0
            for fr in range(5, 12):
                for ch, sig in ((0, Lt), (1, Rt)):
                    w = s.out(fr, ch)[:1024]
                    mo = L.coefs_at(sig[:, None], (fr - 1) * F, F, 0)[:1024]
                    num += ((w - mo) ** 2).sum()
                    den += (w ** 2).sum()
            print('%s first %+3d: rel err %.5f' % (interp, first, np.sqrt(num / den)), flush=True)


def mix_coefs(r, rho, theta):
    """Mixing coefficients (gL, hL, gR, hR) from the amplitude ratio r, coherence rho and half phase theta."""
    Rp = r * r
    t = (Rp - 1) / (2 * (Rp + 1))
    S = 2 / (1 + rho * np.sqrt(max(1 - 4 * t * t, 0)))
    u = S * t
    b = np.sqrt(max(S - 1 - u * u, 0))
    PL, PR = S + 2 * u, S - 2 * u
    z = PL + rho * np.sqrt(PL * PR) * np.exp(2j * theta)
    phL = 0.0 if abs(z) < 1e-6 else -np.angle(z)  # a half turn with full coherence: 0/0, taken as 0
    phR = phL + 2 * theta
    eL, eR = np.exp(1j * phL), np.exp(1j * phR)
    den = abs((1 + u) * eL + (1 - u) * eR) ** 2 + b * b * abs(eL - eR) ** 2
    k = min(np.sqrt(4 / den), 5.0) if den > 0 else 5.0
    return np.array([k * eL * (1 + u), k * eL * b, k * eR * (1 - u), -k * eR * b])


def coef_lin_params(a, b, w):
    """Linear from the frame before; the phase by its steps as sent (-3..4), going round when it moves more than 4."""
    (r0, q0, t0), (r1, q1, t1) = a, b
    d = t1 - t0
    if d > np.pi / 2 + 1e-9:
        d -= np.pi
    elif d < -np.pi / 2 - 1e-9:
        d += np.pi
    return mix_coefs(r0 + (r1 - r0) * w, q0 + (q1 - q0) * w, t0 + d * w)


def slot_synthesis3(m, params_of_frame, nfr, offset=128, interp_rho='lin', interp_theta='lin', coef_at=None):
    """Slot-domain synthesis with r, rho, theta interpolated over each frame's slots (w = (i + 1/2)/8)."""
    x = np.concatenate([np.zeros(offset), m])
    ns = len(x) // N2 - 1
    X = np.array([x[s * N2:s * N2 + 2 * N2] @ C2 + 1j * (x[s * N2:s * N2 + 2 * N2] @ S2) for s in range(ns)])
    D = decorrelate(m, offset, True, slots_out=True)
    bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
    def prm(fr):
        fr = min(max(fr, 0), nfr - 1)
        return [(10 ** (v / 10), 1 - c / 10, np.radians(22.5 * p)) for v, c, p in params_of_frame(fr)]
    Ls = np.zeros_like(X)
    Rs = np.zeros_like(X)
    for s in range(ns):
        fr, i = s // 8 + 1, s % 8
        w = (i + 0.5) / 8
        a, b = prm(fr - 1), prm(fr)
        cs = np.array([(coef_at or coef_lin_params)(pa, pb, w) for pa, pb in zip(a, b)])
        Ls[s] = cs[bands, 0] * X[s] + cs[bands, 1] * D[s]
        Rs[s] = cs[bands, 2] * X[s] + cs[bands, 3] * D[s]
    out = []
    for Y in (Ls, Rs):
        t = np.zeros(len(x))
        for s in range(ns):
            t[s * N2:s * N2 + 2 * N2] += (C2 @ Y[s].real + S2 @ Y[s].imag) * (1.0 / N2)
        out.append(t[offset:])
    return out


if __name__ == '__main__' and sys.argv[1] == 'seq':
    # SEQ: frames' (v,c,p) cycled, e.g. 0/0/0:6/0/0
    nfr = 16
    seq = [tuple(int(t) for t in item.split('/')) for item in sys.argv[2].split(':')]
    prm = [seq[i % len(seq)] for i in range(nfr)]
    exts = [lbr13.header([prm[i][0]] * 20, [prm[i][1]] * 20, [prm[i][2]] * 20, modes=('f', 'f', 'a')) for i in range(nfr)]
    s = lbr13.Stream(exts, seed=5)
    m = s.core[:, 0].astype(np.float64)
    Lt, Rt = slot_synthesis3(m, lambda fr: [prm[fr]] * 20, nfr)
    for ch, sig in ((0, Lt), (1, Rt)):
        row = []
        for a, b_ in zip(EDGES, EDGES[1:]):
            b_ = min(b_, 1024)
            if a >= 1024:
                continue
            num = den = 0
            for fr in range(5, 12):
                w = s.out(fr, ch)
                mo = L.coefs_at(sig[:, None], (fr - 1) * F, F, 0)
                rr = w[a:b_] - mo[a:b_]
                num += rr @ rr
                den += w[a:b_] @ w[a:b_]
            row.append(np.sqrt(num / den))
        print('%s ch %d: %s' % (sys.argv[2], ch, ' '.join('%.4f' % e for e in row)))


def allpass_slots(Z, Q=None, duck=True, Zin_for_duck=None):
    """The all-pass (and per-band ducking) on slot coefficients Z directly: 3 links below band 17, 2 in bands 17-18,
    1 in band 19, whose output is negated."""
    ns = len(Z)
    Q = link_phases_per_bin() if Q is None else Q
    y = np.zeros_like(Z)
    y[1:] = Z[:-1]
    bandof = np.array([band_of_slot_bin(kb) for kb in range(N2)])
    nlinks = np.where(bandof < 17, 3, np.where(bandof < 19, 2, 1))
    for m_, (d, a) in enumerate(zip((1, 2, 3), A_LINK)):
        out = np.zeros_like(y)
        st = np.zeros_like(y)
        for s in range(ns):
            o = Q[:, m_] * (st[s - d] if s >= d else 0) - a * y[s]
            st[s] = y[s] + a * o
            out[s] = o
        keep = nlinks <= m_
        out[:, keep] = y[:, keep]
        y = out
    y[:, bandof == 19] *= -1
    if duck:
        ref = Z if Zin_for_duck is None else Zin_for_duck
        bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
        for bi in range(len(EDGES) - 1):
            sel = bands == bi
            if not sel.any():
                continue
            pin = (np.abs(ref[:, sel]) ** 2).sum(1)
            pout = (np.abs(y[:, sel]) ** 2).sum(1)
            g = np.where(pout > pin, np.sqrt(pin / np.maximum(pout, 1e-300)), 1.0)
            y[:, sel] *= g[:, None]
    return y


def slot_synthesis4(m, params_of_frame, nfr, offset=128, variant='perchannel'):
    """Per-channel decorrelation: each channel's coherent part g X through the all-pass, then scaled by h / g."""
    x = np.concatenate([np.zeros(offset), m])
    ns = len(x) // N2 - 1
    X = np.array([x[s * N2:s * N2 + 2 * N2] @ C2 + 1j * (x[s * N2:s * N2 + 2 * N2] @ S2) for s in range(ns)])
    bands = np.array([band_of_slot_bin(kb) for kb in range(N2)])
    def prm(fr):
        fr = min(max(fr, 0), nfr - 1)
        return [(10 ** (v / 10), 1 - c / 10, np.radians(22.5 * p)) for v, c, p in params_of_frame(fr)]
    C = np.zeros((ns, N2, 4), complex)
    for s in range(ns):
        fr, i = s // 8 + 1, s % 8
        w = (i + 0.5) / 8
        a, b = prm(fr - 1), prm(fr)
        cs = np.array([coef_lin_params(pa, pb, w) for pa, pb in zip(a, b)])
        C[s] = cs[bands]
    out = []
    for gi, hi in ((0, 1), (2, 3)):
        G, Hh = C[:, :, gi], C[:, :, hi]
        coh = G * X
        if variant == 'perchannel':
            Dc = allpass_slots(coh)
            Y = coh + np.where(np.abs(G) > 1e-9, Hh / np.where(np.abs(G) > 1e-9, G, 1), 0) * Dc
        elif variant == 'scaledinput':  # the decorrelator input is h X
            Dc = allpass_slots(Hh * X, Zin_for_duck=Hh * X)
            Y = coh + Dc
        t = np.zeros(len(x))
        for s in range(ns):
            t[s * N2:s * N2 + 2 * N2] += (C2 @ Y[s].real + S2 @ Y[s].imag) * (1.0 / N2)
        out.append(t[offset:])
    return out


if __name__ == '__main__' and sys.argv[1] == 'seq4':
    nfr = 16
    seq = [tuple(int(t) for t in item.split('/')) for item in sys.argv[2].split(':')]
    prm = [seq[i % len(seq)] for i in range(nfr)]
    exts = [lbr13.header([prm[i][0]] * 20, [prm[i][1]] * 20, [prm[i][2]] * 20, modes=('f', 'f', 'a')) for i in range(nfr)]
    s = lbr13.Stream(exts, seed=5)
    m = s.core[:, 0].astype(np.float64)
    for variant in sys.argv[3].split(','):
        Lt, Rt = slot_synthesis4(m, lambda fr: [prm[fr]] * 20, nfr, variant=variant)
        errs = []
        for ch, sig in ((0, Lt), (1, Rt)):
            num = den = 0
            for fr in range(5, 12):
                w = s.out(fr, ch)[:1024]
                mo = L.coefs_at(sig[:, None], (fr - 1) * F, F, 0)[:1024]
                num += ((w - mo) ** 2).sum()
                den += (w ** 2).sum()
            errs.append(np.sqrt(num / den))
        print('%s %-12s L %.4f R %.4f' % (sys.argv[2], variant, errs[0], errs[1]), flush=True)
