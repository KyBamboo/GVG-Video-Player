# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's SBR against Windows' on random streams (sbrgen.py): random headers, grids, envelopes, noise floors, inverse
filtering, sinusoids and coupling over a music-like core, at every core rate HE-AAC uses.

  python sbr_check.py [N] [--seed S] [--rate R] [--channels C]    N streams (default 20) per rate and channel count

Prints each stream's SNR of GVG's output against Windows' (both channels), with its header; streams Windows does
not decode as SBR, or plays without the high band, are skipped. Needs build/aacoracle.dll and build/aactest.dll (build.bat)."""
import sys
import numpy as np
import aaclib as A
import sbrgen as G

def music(rng, rate, seconds):
    """Harmonic tones with vibrato and noise bursts, changing every quarter second, over a noise floor 50 dB down
    (as a real core always has: over a core of pure tones the two decoders' rounding in the near-empty subbands,
    which SBR's gains then lift, differs and they agree to 55-100 dB only)."""
    n = int(rate * seconds)
    t = np.arange(n) / rate
    x = np.zeros(n)
    for seg in range(int(seconds * 4)):
        a, b = int(seg * rate / 4), int((seg + 1) * rate / 4)
        f0 = rng.uniform(110, 440)
        for h in range(1, 12):
            if f0 * h < rate / 2:
                x[a:b] += rng.uniform(200, 1500) / h * np.sin(2 * np.pi * f0 * h * t[a:b] * (1 + 0.003 * np.sin(5 * t[a:b])))
        if rng.random() < 0.5:
            x[a:b] += rng.standard_normal(b - a) * rng.uniform(100, 1500)
    return x + rng.standard_normal(n) * np.sqrt((x ** 2).mean()) * 10 ** (-50 / 20)

def snr(a, b, skip=2):
    """From frame `skip` on (the first frames' onset from silence goes its own way in Windows: about 58 dB)."""
    n = min(len(a), len(b))
    a, b = a[skip * 2048:n].astype(float), b[skip * 2048:n].astype(float)
    e = ((a - b) ** 2).sum()
    return 200.0 if e == 0 else 10 * np.log10((a ** 2).sum() / e)

def check(rng, rate, channels, frames=24):
    core = [A.spectra(music(rng, rate, frames * 1024 / rate)) for _ in range(channels)]
    core = [c[:frames] for c in core]
    units, h, t = G.stream(rng, core, rate, channels)
    cfg = A.asc(rate, channels, sbr=True, signal='explicit')
    m, mr = A.mf_decode(cfg, rate, channels, units)
    o, orate, dmg = A.ours(cfg, units)
    if mr != 2 * rate or high(m, t.kx) < high(o, t.kx) - 40:
        return None, h, dmg
    return min(snr(m[:, c], o[:, c]) for c in range(channels)), h, dmg

def high(pcm, kx):
    """The energy above QMF band kx + 2 (dB, from frame 2): Windows plays the core alone, at the doubled rate,
    for a header its rules refuse (the log-scale master table from k0 = 28 to k2 = 64, which the standard
    allows)."""
    X = np.abs(np.fft.rfft(pcm[2 * 2048:, 0])) ** 2
    per = len(X) // 64
    return 10 * np.log10(X[(kx + 2) * per:].sum() + 1e-20)

if __name__ == '__main__':
    args = sys.argv[1:]
    n = int(args[0]) if args and args[0].isdigit() else 20
    seed = int(args[args.index('--seed') + 1]) if '--seed' in args else 1
    rates = [int(args[args.index('--rate') + 1])] if '--rate' in args else [8000, 11025, 12000, 16000, 22050, 24000]
    chans = [int(args[args.index('--channels') + 1])] if '--channels' in args else [1, 2]
    if '--no-invf' in args:  # without inverse filtering (where strongly tonal bands make the LPC near singular,
        _frame = G.channel_frame  # Windows' predictor departs from the standard's formula: ours keeps to it)
        def no_invf(*a, **k):
            f, g, ne = _frame(*a, **k)
            f['invf'] = [0] * len(f['invf'])
            return f, g, ne
        G.channel_frame = no_invf
    rng = np.random.default_rng(seed)
    for rate in rates:
        for ch in chans:
            res = []
            for i in range(n):
                s, h, dmg = check(rng, rate, ch)
                if s is None:
                    print('  %d Hz %d ch #%d: Windows did not apply SBR (header %s)' % (rate, ch, i, vars(h)))
                    continue
                res.append(s)
                if s < 60:
                    print('  %d Hz %d ch #%d: %.1f dB, %d damaged, header %s' % (rate, ch, i, s, dmg, vars(h)))
            if res:
                print('%5d Hz %d ch: %d streams, SNR min %.1f median %.1f dB' % (rate, ch, len(res), min(res),
                                                                              float(np.median(res))))
