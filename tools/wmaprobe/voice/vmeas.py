# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Measurement helpers: type-5 pulse streams with random pulses and a low-pitch-gain index (the pitch postfilter stays
quiet), per-block sign flips, per-block AR fits of the difference, AR -> LSF."""
import numpy as np
import vlib as V, vcraft as C, vparse as P

C.LSP16_I_BITS = (8, 6, 7, 6, 7)
GAIN = 14      # pitch gain ~0.04, pulse amplitude ~400 (8 kHz)

def build(t, lsps, flips=(), gain=GAIN, seed=5, pitch=None, ftype=5, gains=None):
    """lsps: per-frame LSP tuples (padded to a multiple of 3 with the last). flips: set of (frame, block).
    Returns (packets, pulse positions of track 0 per (frame, block))."""
    w = C.Writer(t)
    f = w.f
    pb = (1 << f.pitch_bits) - 1 if pitch is None else pitch - f.min_pitch
    nb = P.TYPES[ftype][0]
    ob = 5 - (nb.bit_length() - 1)
    bs = 160 // nb
    rng = np.random.default_rng(seed)
    lsps = list(lsps)
    while len(lsps) % 3:
        lsps.append(lsps[-1])
    sfs, frames, pos = [], [], {}
    for fi, lsp in enumerate(lsps):
        blocks = []
        for b in range(nb):
            pl = [(int(rng.integers(2)), int(rng.integers(1 << ob)), 0) for k in range(5)]
            pos[(fi, b)] = fi * 160 + b * bs + 5 * pl[0][1]
            if (fi, b) in flips:
                pl[0] = (1 - pl[0][0], pl[0][1], 0)
            g = gain if gains is None else gains.get((fi, b), gain)
            blocks.append(dict(pulses=pl, gain=g))
        frames.append(dict(type=ftype, lsp=lsp, pitch=pb, blocks=blocks))
        if len(frames) == 3:
            sfs.append(w.superframe(frames))
            frames = []
    return C.pack(t, sfs), pos

def difference(t, lsps, flips, **kw):
    a, pos = build(t, lsps, (), **kw)
    b, _ = build(t, lsps, flips, **kw)
    return (V.decode(t, a) - V.decode(t, b)) / 2, pos

def ar_fit(d, p, rows):
    A = np.array([[d[n - k] for k in range(1, p + 1)] for n in rows])
    b = -d[rows]
    a, *_ = np.linalg.lstsq(A, b, rcond=None)
    return a, np.sqrt(((b - A @ a) ** 2).mean())

def lsf(a):
    """AR coefficients a[1..p] (A(z) = 1 + sum a_k z^-k) -> sorted LSFs in radians."""
    A = np.concatenate([[1.0], a, [0.0]])
    Pz = A + A[::-1]
    Qz = A - A[::-1]
    w = []
    for poly in (Pz, Qz):
        r = np.roots(poly)
        w += [np.angle(z) for z in r if 1e-6 < np.angle(z) < np.pi - 1e-6]
    return np.array(sorted(w))

def lpc_from_lsf(w):
    """Inverse of lsf(): LSFs (radians, sorted) -> a[1..p]."""
    p = len(w)
    Pz = np.array([1.0])
    Qz = np.array([1.0])
    for i, x in enumerate(w):
        term = np.array([1.0, -2 * np.cos(x), 1.0])
        if i % 2 == 0:
            Pz = np.convolve(Pz, term)
        else:
            Qz = np.convolve(Qz, term)
    Pz = np.convolve(Pz, [1.0, 1.0])
    Qz = np.convolve(Qz, [1.0, -1.0])
    A = (Pz + Qz) / 2
    return A[1:p + 1]

def block_fits(t, d, pos, keys, bs, p, T=None, skip=()):
    """AR fit per (frame, block) on the block's samples after the flipped pulse (excluding echo positions)."""
    out = {}
    bad = set()
    for k, n0 in pos.items():
        if T:
            for m in (1, 2, 3):
                for j in range(-2, 3):
                    bad.add(n0 + m * T + j)
    for key in keys:
        fi, b = key
        n0 = pos[key]
        lo, hi = fi * 160 + b * bs, fi * 160 + (b + 1) * bs
        rows = [n for n in range(max(lo, p), hi) if n != n0 and n not in bad and n not in skip]
        out[key] = ar_fit(d, p, rows)
    return out

def lsf_robust(a, grid=8192):
    """LSFs via sign changes of the real-valued P and Q on a fine grid, refined by bisection."""
    p = len(a)
    A = np.concatenate([[1.0], a])
    def val(w, sgn):
        # e^{j w (p+1)/2} (A(e^jw) +- e^{-j w (p+1)} A(e^-jw)) is real: 2 Re or 2 Im of e^{j w (p+1)/2} A(e^jw)
        k = np.arange(p + 1)
        z = np.exp(1j * np.outer(np.atleast_1d(w), (p + 1) / 2 - k)) @ A
        return z.real if sgn > 0 else z.imag
    out = []
    ws = np.linspace(1e-9, np.pi - 1e-9, grid)
    for sgn in (1, -1):
        v = val(ws, sgn)
        idx = np.nonzero(np.sign(v[:-1]) != np.sign(v[1:]))[0]
        for i in idx:
            lo, hi = ws[i], ws[i + 1]
            flo = val(lo, sgn)[0]
            for it in range(60):
                mid = (lo + hi) / 2
                fm = val(mid, sgn)[0]
                if np.sign(fm) == np.sign(flo):
                    lo, flo = mid, fm
                else:
                    hi = mid
            out.append((lo + hi) / 2)
    return np.array(sorted(out))


def inverse(y, a):
    """A(z) applied to y (a: the LPC without its leading 1)."""
    p = len(a)
    return np.array([y[n] + sum(a[k - 1] * y[n - k] for k in range(1, p + 1) if n - k >= 0) for n in range(len(y))])
