# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: band by band, what the extension does, and which bit does what.

A band's output is its source's samples, sign kept or turned, under a power law, scaled to a level: where the source
is zero the output is too, which finds the source exactly. Knowing the bands (edges below, 64 kbit/s at 44.1 kHz) each
is read as (source, sign, power, rms).

  lbr3.py map SIGNAL FRAME           flips the frame's extended header bits one by one: which band changes how
"""
import math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr

F = 2048
STEP = 0.7035  # dB: the steps the band levels move in


def edges_for(start=958, unit=19.6923, widths=(1, 1, 2, 2, 4, 4, 4, 4, 8, 8, 8)):
    out, k = [start], 0
    for w in widths:
        k += w
        out.append(int(start + k * unit))
    return out


def read_band(x, C, cut):
    """(source, sign, power, gain, rms) of a band x, from its zeros; None if it has no source in C[:cut]."""
    n = len(x)
    rms = float(np.sqrt((x * x).mean()))
    if rms < 1e-7:
        return ('silent',)
    xz = np.abs(x) < 1e-7
    cz = np.abs(C[:cut]) < 1e-7
    best = None
    sw = np.lib.stride_tricks.sliding_window_view(cz, n)
    agree = (sw == xz).sum(axis=1)
    for s in np.argsort(-agree)[:5]:
        if agree[s] < n:
            continue
        c = C[s:s + n]
        nz = ~xz
        sg = np.sign(x[nz]) * np.sign(c[nz])
        if abs(sg.sum()) != nz.sum():
            continue
        lx, lc = np.log(np.abs(x[nz])), np.log(np.abs(c[nz]))
        if lc.max() - lc.min() > 1e-6:
            a = np.polyfit(lc, lx, 1)
            power, gain = float(a[0]), float(math.exp(a[1]))
            err = float(np.abs(lx - (a[0] * lc + a[1])).max())
        else:
            power, gain, err = 1.0, float(np.exp((lx - lc).mean())), 0.0
        best = (int(s), int(sg[0]), round(power, 4), round(gain, 5), round(rms, 6), round(err, 4))
        break
    return best if best else ('nomatch', round(rms, 6))


def table(y, z, k, edges):
    out = []
    for ch in range(2):
        X = L.coefs_at(y, (k - 1) * F, F, ch)
        C = L.coefs_at(z, (k - 1) * F, F, ch)
        out.append([read_band(X[a:b], C, edges[0]) for a, b in zip(edges, edges[1:])])
    return out


def main():
    cmd = sys.argv[1]
    t = lbr.lbr_types()[12]
    pk = L.encode(t, lbr.steady(sys.argv[2], t))
    info = lbr.parsed(t, pk)
    z, _ = L.ours(lbr.core_of(t), pk)
    k = int(sys.argv[3])
    s = info[k][2][0]
    frames = [b for _, b, _ in info][:k + 5]  # enough to finish frame k, and quicker
    base = L.decode(t, L.packets(t, frames, tail=1))
    edges = edges_for()
    t0 = table(base, z, k, edges)
    print('edges', edges)
    for ch in range(2):
        for b, e in enumerate(t0[ch]):
            print('ch %d band %2d (%d-%d): %s' % (ch, b, edges[b], edges[b + 1], e))
    print('ext', len(s['ext']), s['ext'])
    pos = info[k][1].find(s['ext'])
    first = int(sys.argv[4]) if len(sys.argv) > 4 else 0
    last = int(sys.argv[5]) if len(sys.argv) > 5 else len(s['ext'])
    for bit in range(first, min(last, len(s['ext']))):
        f = list(info[k][1])
        f[pos + bit] = '1' if f[pos + bit] == '0' else '0'
        fr = list(frames)
        fr[k] = ''.join(f)
        o = L.decode(t, L.packets(t, fr, tail=1))
        if len(o) != len(base):
            print('%3d %s: refused (%d samples lost)' % (bit, s['ext'][bit], len(base) - len(o)), flush=True)
            continue
        m = np.abs(o - base).max()
        if m < 1e-7:
            print('%3d %s: nothing' % (bit, s['ext'][bit]), flush=True)
            continue
        t1 = table(o, z, k, edges)
        ch_list = []
        for ch in range(2):
            for b in range(len(edges) - 1):
                a0, a1 = t0[ch][b], t1[ch][b]
                if a0 != a1:
                    if len(a0) == 6 and len(a1) == 6:
                        d = []
                        if a0[0] != a1[0]:
                            d.append('source %d>%d (%+d)' % (a0[0], a1[0], a1[0] - a0[0]))
                        if a0[1] != a1[1]:
                            d.append('sign')
                        if abs(a0[2] - a1[2]) > 2e-3:
                            d.append('power %.3f>%.3f' % (a0[2], a1[2]))
                        if abs(a0[4] - a1[4]) > 1e-6 and a0[4] > 0 and a1[4] > 0:
                            d.append('level %+.1f' % (20 * math.log10(a1[4] / a0[4]) / STEP))
                        ch_list.append('%d/%d %s' % (ch, b, ' '.join(d) if d else 'tiny'))
                    else:
                        ch_list.append('%d/%d %s>%s' % (ch, b, str(a0[0])[:7], str(a1[0])[:7]))
        print('%3d %s: %s' % (bit, s['ext'][bit], '; '.join(ch_list[:7]) + (' ...%d in all' % len(ch_list) if len(ch_list) > 7 else '')), flush=True)


if __name__ == '__main__':
    main()
