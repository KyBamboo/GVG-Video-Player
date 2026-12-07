# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""GVG's WMA Voice decoder against Windows'.

  python check.py types     every type Windows' encoder offers, on a voiced, speech-like signal with pauses: the SNR,
                            and per frame type
  python check.py crafted   crafted streams at every type: silence, hardcoded and pulse frames (independent LSPs)
  python check.py beep      mktestvid's beep (a 1 kHz triangle, 100 ms each second) at every type

Ours runs on the very packets Windows decodes (build/wmavoicetest.dll). Expect 38-44 dB on `types` but at 16 kHz,
12 kbit/s (mode 5, whose shaping is modelled less closely: about 31 dB); `crafted` 16-LSP streams are limited by the
independent 16-LSP tables (real streams code their LSPs per superframe); `beep` is a hard case (a tone switched on
after long silence) at 14-26 dB."""
import sys
import numpy as np
import vlib as V, vstreams as S, vparse as P, vours, vexc


def beep(rate, seconds):
    s = np.arange(rate * seconds)
    period = rate // 1000
    phase = s % period
    tri = np.where(phase < period // 2, phase * 2 - period // 2, period * 3 // 2 - phase * 2)
    return np.where((s % rate) < rate // 10, tri * 400, 0).astype(np.int64)[:, None]

def by_type(w, o):
    types = vours.frame_types()
    E, Sg = {}, {}
    for fi in range(min(len(w), len(o), 160 * len(types)) // 160):
        sl, ft = slice(fi * 160, fi * 160 + 160), int(types[fi])
        E[ft] = E.get(ft, 0) + ((w[sl] - o[sl]) ** 2).sum()
        Sg[ft] = Sg.get(ft, 0) + (w[sl] ** 2).sum()
    return ', '.join('type %d %.1f dB' % (k, 10 * np.log10(Sg[k] / max(E[k], 1e-9))) for k in sorted(E))

def main(mode):
    if mode in ('types', 'beep'):
        for t in V.vtypes():
            if mode == 'types':
                x = np.concatenate([V.speechlike(t.rate, 4, seed=3), np.zeros((t.rate * 2, 1), dtype=np.int64)])
            else:
                x = beep(t.rate, 8)
            data, st = V.encode(t, x)
            w = V.decode(t, data)
            o, dmg = vours.ours(t, data)
            print('%5d Hz %5d bit/s: SNR %.1f dB, %d damaged; %s' % (t.rate, t.bitrate, vours.snr(w, o), dmg, by_type(w, o)))
    else:
        rng = np.random.default_rng(1)
        for t in V.vtypes():
            fmt = P.Fmt(t)
            L = (88, 0, 0, 0) if fmt.lsps == 10 else (88, 0, 0, 0, 0)
            res = []
            d = S.pack_frames(t, [S.silence(L, int(rng.integers(100, 220))) for k in range(24)])
            res.append(vours.snr(V.decode(t, d), vours.ours(t, d)[0]))
            d = S.pack_frames(t, [S.hard(L, int(rng.integers(256)), 45, int(rng.integers(256)), 45) for k in range(24)])
            res.append(vours.snr(V.decode(t, d), vours.ours(t, d)[0]))
            frames = []
            for k in range(24):
                f = vexc.random_frame(rng, fmt, L, 13, gain_range=(40, 70), bp=int(rng.integers(fmt.brange)))
                for b in f['blocks'][1:]:
                    b['bpitch_delta'] = fmt.dhr
                frames.append(f)
            d = S.pack_frames(t, frames)
            res.append(vours.snr(V.decode(t, d), vours.ours(t, d)[0]))
            print('%5d Hz %5d bit/s (%d LSPs): silence %.1f dB, hardcoded %.1f dB, pulses %.1f dB' % (
                t.rate, t.bitrate, fmt.lsps, *res))

if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'types')
