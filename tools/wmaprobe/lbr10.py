# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): how the two output channels come from the mono core.

Streams built by hand (lbr9.Core): a random core of our choosing under the extended headers Windows' encoder wrote for
a chosen signal. The core alone comes from ours (lbr.core_of: the codec data's LBR bytes zeroed, so the stream reads as
plain WMA Pro whose second channel isn't sent). Both are compared in the MDCT domain, frame by frame.

  lbr10.py relate SIGNAL [FRAME]      per band: each output channel against the core at the same frame and bin (gain,
                                      what's left), and against its neighbours
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr9

F = 2048
EDGES = [0, 8, 16, 24, 32, 48, 64, 80, 96, 128, 160, 192, 224, 256, 288, 320, 384, 448, 576, 704, 1024]


def signal(kind, t, seconds=4):
    n = int(t.rate * seconds)
    rng = np.random.default_rng(7)
    m = rng.standard_normal(n) * 3000
    if kind == 'mono':
        x = np.stack([m, m], 1)
    elif kind == 'left':
        x = np.stack([m, 0 * m], 1)
    elif kind == 'half':  # R at half L's level
        x = np.stack([m, m / 2], 1)
    elif kind == 'indep':
        x = rng.standard_normal((n, 2)) * 3000
    elif kind == 'delay':  # R = L 3 samples late: a phase difference growing with frequency
        x = np.stack([m, np.concatenate([np.zeros(3), m[:-3]])], 1)
    elif kind == 'anti':
        x = np.stack([m, -m], 1)
    else:
        raise ValueError(kind)
    return np.round(x).astype(np.int32)


def headers(kind, t, count=14):
    """The encoder's extended headers for whole-frame blocks, from a frame carrying the configuration block on."""
    pk = L.encode(t, signal(kind, t))
    info = lbr.parsed(t, pk)
    whole = [(i, log[0]['ext']) for i, _, log in info if log and len(log) == 1 and log[0]['n'] == F and log[0]['ext']]
    start = [j for j, (i, e) in enumerate(whole) if e.startswith('1')][0]
    return [e for i, e in whole[start:start + count]]


def outputs(t, exts, seed=1, top=1024):
    """(Windows' output, the core alone) for a random core under these headers."""
    c = lbr9.Core(t, exts, seed=seed, top=top)
    y = c.run()
    fs = [L.frame(t, c.frame(i)) for i in range(len(exts))]
    core, _ = L.ours(lbr.core_of(t), L.packets(t, fs, tail=4))
    return y, core


def relate(kind, k):
    t = lbr.lbr_types()[0]
    exts = headers(kind, t)
    print('%s: header lengths %s' % (kind, [len(e) for e in exts]))
    y, core = outputs(t, exts)
    print('lengths: Windows %d, ours %d' % (len(y), len(core)))
    # the offset between the two: the frame of ours that best matches Windows' channel 0 at frame k
    o0 = L.coefs_at(y, (k - 1) * F, F, 0)[:1024]
    best = max(range(-3, 4), key=lambda d: abs(np.corrcoef(o0, L.coefs_at(core, (k - 1 + d) * F, F, 0)[:1024])[0, 1]))
    print('ours lines up %+d frames from Windows' % best)
    m = L.coefs_at(core, (k - 1 + best) * F, F, 0)
    print('core channels the same: %s' % np.allclose(L.coefs_at(core, (k - 1) * F, F, 0), L.coefs_at(core, (k - 1) * F, F, 1)))
    for ch in (0, 1):
        o = L.coefs_at(y, (k - 1) * F, F, ch)
        row = []
        for a, b in zip(EDGES, EDGES[1:]):
            mm, oo = m[a:b], o[a:b]
            g = (mm @ oo) / max(mm @ mm, 1e-30)
            left = oo - g * mm
            row.append('%d-%d g %.3f rest %.0f%%' % (a, b, g, 100 * np.sqrt((left @ left) / max(oo @ oo, 1e-30))))
        print('ch %d: %s' % (ch, ' | '.join(row[:10])))
        print('      %s' % ' | '.join(row[10:]))


def impulse(kind, k, b, top=1024):
    """One core coefficient changed: the change in each output channel, frames k-1..k+4, bins b-6..b+6."""
    t = lbr.lbr_types()[0]
    exts = headers(kind, t)
    c = lbr9.Core(t, exts, seed=3, top=top)
    y0 = c.run()
    y1 = c.run((k, {b: 1}))
    fs = [L.frame(t, c.frame(i)) for i in range(len(exts))]
    core0, _ = L.ours(lbr.core_of(t), L.packets(t, fs, tail=4))
    unit = None
    np.set_printoptions(linewidth=200, suppress=True, precision=4)
    for fr in range(k - 1, k + 5):
        for ch in (0, 1):
            d = L.coefs_at(y1, (fr - 1) * F, F, ch) - L.coefs_at(y0, (fr - 1) * F, F, ch)
            if unit is None and fr == k and ch == 0:
                unit = 1.0
            print('frame %+d ch %d: %s   (rms over all bins %.2e)' % (fr - k, ch, d[b - 6:b + 7] * 1e4, np.sqrt((d * d).mean())))


# the exact MDCT -> MDST conversion (sine window): from the next frame (symmetric taps 1/pi, 1/4, 1/(3 pi), 0,
# -1/(15 pi), ...), the current one (b-1: +1/2, b+1: -1/2) and the previous one (the next one's taps, sign
# (-1)^(d+1)); the neighbouring frames' taps also carry (-1)^n of the source bin n (found with odd bins: lbr13)
def next_kernel(reach=40):
    d = np.arange(-reach, reach + 1)
    k = np.zeros(len(d))
    for i, x in enumerate(d):
        if x == 0:
            k[i] = 1 / np.pi
        elif abs(x) == 1:
            k[i] = 0.25
        elif x % 2 == 0:
            m = abs(x) // 2
            k[i] = (1 if m % 2 else -1) / (np.pi * (2 * m - 1) * (2 * m + 1))
    return d, k


def mdst_of(M, reach=40):
    """MDST estimates of frames [M: frames x bins of MDCT]: Q[f] from M[f-1], M[f], M[f+1]."""
    nf, nb = M.shape
    d, kn = next_kernel(reach)
    alt = (-1.0) ** np.arange(nb)
    Q = np.zeros_like(M)
    for f in range(nf):
        Q[f, :-1] += 0.5 * M[f, 1:]   # Q[b-1] += M[b] / 2
        Q[f, 1:] -= 0.5 * M[f, :-1]   # Q[b+1] -= M[b] / 2
        for di, kv in zip(d, kn):
            if f + 1 < nf:
                Q[f] += kv * np.roll(M[f + 1] * alt, di)
            if f - 1 >= 0:
                Q[f] += -((-1) ** abs(di)) * kv * np.roll(M[f - 1] * alt, di)
    return Q


def ident(kind, which, k, b, lags=5, span=10):
    """One header repeated; an impulse at (k, b): fit each channel as sum_m Re(H_m Z[f-m]), Z = M + jQ."""
    t = lbr.lbr_types()[0]
    exts = headers(kind, t)
    hdr = exts[which]
    first = exts[0]
    seq = [first] + [hdr] * 13
    c = lbr9.Core(t, seq, seed=3)
    y0 = c.run()
    y1 = c.run((k, {b: 1}))
    nf = 14
    unit = None
    M = np.zeros((nf + 6, F))
    M[k, b] = 1.0
    Q = mdst_of(M)
    Z = M + 1j * Q
    frames = range(k - 1, k + lags)
    rows, ys = {0: [], 1: []}, {0: [], 1: []}
    for ch in (0, 1):
        for fr in frames:
            d = L.coefs_at(y1, (fr - 1) * F, F, ch) - L.coefs_at(y0, (fr - 1) * F, F, ch)
            for n in range(b - span, b + span + 1):
                feats = []
                for m in range(lags + 1):
                    z = Z[fr - m, n] if fr - m >= 0 else 0
                    feats += [z.real, -z.imag]  # Re(H z) = Hr zr - Hi zi
                rows[ch].append(feats)
                ys[ch].append(d[n])
    for ch in (0, 1):
        A, y = np.array(rows[ch]), np.array(ys[ch])
        h, *_ = np.linalg.lstsq(A, y, rcond=None)
        res = y - A @ h
        scale = np.abs(y).max()
        H = h[0::2] + 1j * h[1::2]
        print('ch %d: residual %.1f%% of the largest; taps (|H|, angle deg):' % (ch, 100 * np.abs(res).max() / scale))
        print('   ' + '  '.join('%d: %.4f %+.1f' % (m, abs(x) / scale, np.degrees(np.angle(x))) for m, x in enumerate(H)))


def flip(kind, k, first=0, last=9999):
    """Flips frame k's extended header bits one at a time (the encoder's own stream): what moves, frames k..k+2."""
    import lbr4
    t = lbr.lbr_types()[0]
    pk = L.encode(t, signal(kind, t))
    info = lbr.parsed(t, pk)
    frames = [bb for _, bb, _ in info][:k + 8]
    e = info[k][2][0]['ext']
    print('frame %d: ext %d bits' % (k, len(e)))
    for i in range(0, len(e), 100):
        print('  %4d %s' % (i, e[i:i + 100]))
    base = L.decode(t, L.packets(t, frames, tail=1))
    for bit in range(first, min(last, len(e))):
        new = e[:bit] + ('1' if e[bit] == '0' else '0') + e[bit + 1:]
        fr = list(frames)
        fr[k] = lbr4.replaced(t, fr[k], e, new)
        o = L.decode(t, L.packets(t, fr, tail=1))
        if len(o) != len(base):
            print('%3d %s refused' % (bit, e[bit]), flush=True)
            continue
        row = []
        for fo in (0, 1, 2):
            parts = []
            for ch in (0, 1):
                d = L.coefs_at(o, (k - 1 + fo) * F, F, ch) - L.coefs_at(base, (k - 1 + fo) * F, F, ch)
                lo, hi = np.sqrt((d[:1024] ** 2).sum()), np.sqrt((d[1024:] ** 2).sum())
                if lo + hi < 1e-9:
                    parts.append('-')
                    continue
                w = np.nonzero(np.abs(d) > 0.05 * np.abs(d).max())[0]
                parts.append('%s%s %d-%d' % ('L' if lo > 1e-9 else '', 'H' if hi > 1e-9 else '', w.min(), w.max() + 1))
            row.append('f%+d [%s]' % (fo, ' / '.join(parts)))
        print('%3d %s  %s' % (bit, e[bit], '  '.join(row)), flush=True)


def main():
    cmd = sys.argv[1]
    if cmd == 'flip':
        flip(sys.argv[2], int(sys.argv[3]), *[int(a) for a in sys.argv[4:6]])
    if cmd == 'ident':
        ident(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]))
    if cmd == 'impulse':
        impulse(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
    if cmd == 'relate':
        relate(sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 6)


if __name__ == '__main__':
    main()
