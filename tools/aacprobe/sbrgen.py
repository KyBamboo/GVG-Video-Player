# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Random SBR streams for checking src/sbr.c against Windows' decoder: a random valid header, then per frame and
channel a random time grid (each frame starting where the last one's last envelope ended), envelope and noise
values as a random walk coded in frequency or time with the walked codes (data/sbr_codes.json), random inverse
filtering, sinusoids and, for pairs, coupling."""
import json, math, os
import numpy as np
import aaclib as A
import sbrlib as S

CODES = json.load(open(os.path.join(A.HERE, 'data', 'sbr_codes.json')))

def code(table, value):
    c = CODES[table]
    if not -c['lav'] <= value <= c['lav']:
        raise ValueError('%d is out of %s' % (value, table))
    return c['codes'][value + c['lav']]

def random_header(rng, fs):
    """A header whose tables both src/sbr.c and the standard's limits accept (kx + M <= 64, M <= 48 - ...)."""
    while True:
        h = S.Header(amp_res=int(rng.integers(2)), start=int(rng.integers(16)), stop=int(rng.integers(16)),
                     xover=int(rng.integers(8)), freq_scale=int(rng.integers(4)), alter=int(rng.integers(2)),
                     noise_bands=int(rng.integers(4)), lim_bands=int(rng.integers(4)), lim_gains=int(rng.integers(4)),
                     interpol=int(rng.integers(2)), smoothing=int(rng.integers(2)))
        try:
            t = S.Tables(h, fs)
        except (ValueError, ZeroDivisionError, IndexError):
            continue
        if t.n_master < 2 or h.xover >= t.n_master or t.kx > 32 or t.kx + t.m > 64 or t.m < 2 or t.n_noise > 5:
            continue
        lim = {16000: 48, 22050: 48, 24000: 48, 32000: 48, 44100: 35}.get(fs, 32)
        if t.k2 - t.k0 > lim:
            continue
        return h, t

class Channel:
    """The state a channel's data carries between frames: where its last envelope ended, its last values."""
    def __init__(self, t):
        self.end = 0       # var_bord_1 of the last frame (its last envelope ends 16 + this)
        self.env = None    # last envelope's values and resolution
        self.res = 1
        self.noise = None

def random_grid(rng, ch):
    """A grid starting at the last frame's end (classes 0, 1 start at 0, so need the last to end at 16)."""
    lead = ch.end
    choices = [2, 3] if lead else [0, 1, 2, 3]
    cls = int(rng.choice(choices))
    if cls == 0:
        n = int(rng.choice([1, 2, 4]))
        g = dict(cls=0, env=n, res=[int(rng.integers(2))] * n)
        g['res'] = [g['res'][0]] * n
        ch.end = 0
        return g, n
    var0 = lead if cls >= 2 else 0
    var1 = int(rng.integers(4)) if cls & 1 else 0
    # relative borders that fit between the lead and trail borders
    for _ in range(100):
        nrel0 = int(rng.integers(4)) if cls >= 2 else 0
        nrel1 = int(rng.integers(4)) if cls & 1 else 0
        n = nrel0 + nrel1 + 1
        if n > 5:
            continue
        rel0 = [int(rng.choice([2, 4, 6, 8])) for _ in range(nrel0)]
        rel1 = [int(rng.choice([2, 4, 6, 8])) for _ in range(nrel1)]
        t = [var0]
        for r in rel0:
            t.append(t[-1] + r)
        tail = [16 + var1]
        for r in rel1:
            tail.insert(0, tail[0] - r)
        b = t + tail
        if all(b[i] < b[i + 1] for i in range(len(b) - 1)):
            break
    else:
        return random_grid(rng, ch)
    ptr = int(rng.integers(n + 1))  # up to n (Windows' decoder drops a frame whose pointer is beyond its envelopes)
    g = dict(cls=cls, res=[int(rng.integers(2)) for _ in range(n)], ptr=ptr)
    if cls >= 2:
        g['var0'], g['rel0'] = var0, rel0
    if cls & 1:
        g['var1'], g['rel1'] = var1, rel1
    ch.end = var1
    return g, n

def coded_envelope(rng, t, ch, res, amp_res, lo, hi, step, balance=False, first=False):
    """One envelope's values (a walk within [lo, hi]) and their bits, coded in frequency or (when there is a last
    envelope) in time. Returns (df, bits, values)."""
    n = t.n[res]
    fr = ('f_env_bal_' if balance else 'f_env_') + ('1_5dB' if amp_res == 0 else '3_0dB')
    tt = ('t_env_bal_' if balance else 't_env_') + ('1_5dB' if amp_res == 0 else '3_0dB')
    sb = (6 if amp_res == 0 else 5) if balance else (7 if amp_res == 0 else 6)
    d = 2 if balance else 1
    if ch.env is not None and not first and rng.random() < 0.5:
        prev, pres = ch.env, ch.res
        vals, deltas = [], []
        for k in range(n):
            if res == pres:
                g = k
            else:  # the band of the other resolution holding this band's start
                start = t.table(res)[k]
                o = t.table(pres)
                g = 0
                while g + 1 < len(o) - 1 and o[g + 1] <= start:
                    g += 1
            v = int(np.clip(prev[g] + d * int(rng.integers(-step, step + 1)), lo, hi))
            dv = (v - prev[g]) // d
            v = prev[g] + d * dv
            vals.append(v)
            deltas.append(dv)
        if max(abs(dv) for dv in deltas) <= CODES[tt]['lav']:  # (else out of reach in time: coded in frequency)
            ch.env, ch.res = vals, res
            return 1, ''.join(code(tt, dv) for dv in deltas), vals
    v0 = int(rng.integers(lo, hi + 1)) // d * d
    vals, bits = [v0], A.ub(v0 // d, sb)
    for k in range(1, n):
        v = int(np.clip(vals[-1] + d * int(rng.integers(-step, step + 1)), lo, hi)) // d * d
        bits += code(fr, (v - vals[-1]) // d)
        vals.append(v)
    ch.env, ch.res = vals, res
    return 0, bits, vals

def coded_noise(rng, t, ch, balance=False, first=False):
    n = t.n_noise
    fr = 'f_env_bal_3_0dB' if balance else 'f_env_3_0dB'
    tt = 't_noise_bal_3_0dB' if balance else 't_noise_3_0dB'
    d = 2 if balance else 1
    hi = 24 if balance else 30
    if ch.noise is not None and not first and rng.random() < 0.5:
        vals = [int(np.clip(p + d * int(rng.integers(-3, 4)), 0, hi)) // d * d for p in ch.noise]
        deltas = [(v - p) // d for v, p in zip(vals, ch.noise)]
        if max(abs(dv) for dv in deltas) <= CODES[tt]['lav']:  # (else out of reach in time: coded in frequency)
            ch.noise = vals
            return 1, ''.join(code(tt, dv) for dv in deltas)
    v0 = int(rng.integers(0, hi + 1)) // d * d
    vals, bits = [v0], A.ub(v0 // d, 5)
    for k in range(1, n):
        v = int(np.clip(vals[-1] + d * int(rng.integers(-4, 5)), 0, hi)) // d * d
        bits += code(fr, (v - vals[-1]) // d)
        vals.append(v)
    ch.noise = vals
    return 0, bits

def channel_frame(rng, h, t, ch, grid=None, nenv=None, balance=False, first=False):
    """A channel's frame dict for sbrlib.sce/cpe (grid given for a coupled pair's second channel)."""
    if grid is None:
        grid, nenv = random_grid(rng, ch)
    amp_res = 0 if grid['cls'] == 0 and nenv == 1 else h.amp_res
    if balance:
        lo, hi = 0, 24 if amp_res == 0 else 12
        lo, hi = 2 * lo, 2 * hi
    else:
        lo, hi = 10, 70 if amp_res == 0 else 35
    f = dict(grid)
    f['df_env'], f['env_bits'] = [], []
    for e in range(nenv):
        df, bits, _ = coded_envelope(rng, t, ch, grid['res'][e], amp_res, lo, hi, 3, balance, first and e == 0)
        f['df_env'].append(df)
        f['env_bits'].append(bits)
    nn = 2 if nenv > 1 else 1
    f['df_noise'], f['noise_bits'] = [], []
    for e in range(nn):
        df, bits = coded_noise(rng, t, ch, balance, first and e == 0)
        f['df_noise'].append(df)
        f['noise_bits'].append(bits)
    f['invf'] = [int(rng.integers(4)) for _ in range(t.n_noise)]
    f['harm'] = [int(rng.random() < 0.2) for _ in range(t.n_high)] if rng.random() < 0.4 else None
    return f, grid, nenv

def stream(rng, core, rate, channels=1, frames=None, header_every=8, coupling=None):
    """Access units: core (list of per-channel (spectrum, shift) lists from aaclib.spectra) with random SBR.
    coupling: None random per frame, else always/never."""
    fs = 2 * rate
    h, t = random_header(rng, fs)
    chs = [Channel(t) for _ in range(channels)]
    n = len(core[0]) if frames is None else frames
    units = []
    for i in range(n):
        first = i == 0
        if channels == 1:
            f, _, _ = channel_frame(rng, h, t, chs[0], first=first)
            data = S.sce(f)
        else:
            cpl = bool(rng.integers(2)) if coupling is None else coupling
            if chs[0].end != chs[1].end:
                cpl = False  # a coupled frame's one grid must start where both channels' last frames ended
            if cpl:
                f0, g, ne = channel_frame(rng, h, t, chs[0], first=first)
                chs[1].end = chs[0].end
                f1, _, _ = channel_frame(rng, h, t, chs[1], grid=g, nenv=ne, balance=True, first=True)
                f1['invf'] = f0['invf']
                data = S.cpe(f0, f1, coupling=True)
            else:
                f0, _, _ = channel_frame(rng, h, t, chs[0], first=first)
                f1, _, _ = channel_frame(rng, h, t, chs[1], first=first)
                data = S.cpe(f0, f1, coupling=False)
        sbr = S.extension(h if i % header_every == 0 else None, data)
        units.append(A.access_unit([c[i] for c in core], A.RATES.index(rate), sbr))
    return units, h, t
