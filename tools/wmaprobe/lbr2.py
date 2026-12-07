# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro's low bit rate mode: reading the copy tables out of Windows' output, and what each bit does.

  lbr2.py table SIGNAL [FRAMES]     for frames of whole-frame blocks: each coded channel's copied stretches
  lbr2.py flip SIGNAL FRAME [BITS]  flips the frame's extended header bits one at a time: what changes
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr

F = 2048


def coded(y, k, pair):
    """A frame's coefficients per coded channel (a, b)."""
    l = L.coefs_at(y, (k - 1) * F, F, 0)
    r = L.coefs_at(y, (k - 1) * F, F, 1)
    if pair:
        return (l + r) / 2, (r - l) / 2  # L = a - b, R = a + b (scaled)
    return l, r


def stretches(X, C, cut, window=8):
    """The stretches of X above `cut`: (start, end, source, gain) where X[i] = gain * C[source + i - start]; (start, end, None, rms) where nothing matches."""
    out = []
    sw = np.lib.stride_tricks.sliding_window_view(C[:cut], window)
    ee = (sw * sw).sum(axis=1)
    i = cut
    while i + window <= F:
        x = X[i:i + window]
        xx = x @ x
        if xx < 1e-14:
            # silence
            j = i
            while j < F and abs(X[j]) < 1e-7:
                j += 1
            out.append((i, j, None, 0.0))
            i = j
            continue
        dots = sw @ x
        score = dots * dots / np.maximum(ee * xx, 1e-30)
        s = int(np.argmax(score))
        if score[s] > 0.99999:
            g = dots[s] / ee[s]
            j = i + window
            while j < F and s + j - i < cut and abs(X[j] - g * C[s + j - i]) < 2e-6 + abs(g * C[s + j - i]) * 2e-3:
                j += 1
            # back over bins the window jumped past
            a = i
            while a > cut and (not out or a > out[-1][1]) and abs(X[a - 1] - g * C[s + a - 1 - i]) < 2e-6 + abs(g * C[s + a - 1 - i]) * 2e-3:
                a -= 1
            out.append((a, j, s - (i - a), float(g)))
            i = j
        else:
            if out and out[-1][2] is None and out[-1][3] > 0:
                out[-1] = (out[-1][0], i + 1, None, 1.0)
            else:
                out.append((i, i + 1, None, 1.0))
            i += 1
    return out


def show(st):
    parts = []
    for a, b, s, g in st:
        if s is None:
            parts.append('%d-%d %s' % (a, b, 'silent' if g == 0 else 'no match'))
        else:
            parts.append('%d-%d from %d gain %.4f' % (a, b, s, g))
    return '; '.join(parts)


def stream(kind, index=12):
    t = lbr.lbr_types()[index]
    pcm = lbr.steady(kind, t)
    pk = L.encode(t, pcm)
    return t, pk


def main():
    cmd = sys.argv[1]
    t, pk = stream(sys.argv[2])
    y = L.decode(t, pk)
    z, _ = L.ours(lbr.core_of(t), pk)
    info = lbr.parsed(t, pk)
    whole = [i for i, b, log in info if log and len(log) == 1 and log[0]['n'] == F]
    usable = [i for i in whole if i - 1 in whole and i + 1 in whole]
    if cmd == 'table':
        count = int(sys.argv[3]) if len(sys.argv) > 3 else 4
        for k in usable[4:4 + count]:
            s = info[k][2][0]
            pair = False  # the copies are made in the output channels
            A, B = coded(y, k, pair)
            Ca, Cb = coded(z, k, pair)
            top = np.nonzero(np.abs(L.coefs_at(z, (k - 1) * F, F, 0)) > 1e-7)[0]
            cut = int(top.max()) + 1
            print('frame %d: %s, ext %d bits, q %s, cut %d' % (k, 'pair' if pair else 'plain', len(s['ext']), s['qs'], cut))
            print('  ext', s['ext'])
            for name, X, C in (('a', A, Ca), ('b', B, Cb)):
                print('  %s: %s' % (name, show(stretches(X, C, cut))))
    if cmd == 'flip':
        k = int(sys.argv[3])
        s = info[k][2][0]
        print('frame', k, 'ext bits', len(s['ext']))
        print(s['ext'])
        pos = find_ext(info[k][1], s['ext'], t)
        F0 = [b for _, b, _ in info]
        base = L.decode(t, L.packets(t, F0, tail=1))
        print('rebuilt stream equals the original:', len(base), len(y), np.abs(base[:min(len(base), len(y))] - y[:min(len(base), len(y))]).max())
        pair = False  # the copies are made in the output channels
        Ca, Cb = coded(z, k, pair)
        top = np.nonzero(np.abs(L.coefs_at(z, (k - 1) * F, F, 0)) > 1e-7)[0]
        cut = int(top.max()) + 1
        A0, B0 = coded(base, k, pair)
        t0 = (stretches(A0, Ca, cut), stretches(B0, Cb, cut))
        print('a:', show(t0[0]))
        print('b:', show(t0[1]))
        count = int(sys.argv[4]) if len(sys.argv) > 4 else 60
        for bit in range(min(count, len(s['ext']))):
            f = list(info[k][1])
            f[pos + bit] = '1' if f[pos + bit] == '0' else '0'
            F1 = list(F0)
            F1[k] = ''.join(f)
            o = L.decode(t, L.packets(t, F1, tail=1))
            n = min(len(o), len(base))
            d = np.abs(o[:n] - base[:n])
            if d.max() < 1e-7:
                print('bit %3d (%s): nothing changes' % (bit, s['ext'][bit]))
                continue
            A1, B1 = coded(o, k, pair)
            t1 = (stretches(A1, Ca, cut), stretches(B1, Cb, cut))
            changes = []
            for name, x0, x1 in (('a', t0[0], t1[0]), ('b', t0[1], t1[1])):
                gone = [e for e in x0 if e not in x1]
                new = [e for e in x1 if e not in x0]
                if gone or new:
                    changes.append('%s was [%s] now [%s]' % (name, show(gone[:3]), show(new[:3])))
            print('bit %3d (%s): samples %d vs %d; %s' % (bit, s['ext'][bit], len(o), len(base), ' | '.join(changes) if changes else 'other change, largest %.3g' % d.max()), flush=True)


def find_ext(bits, ext, t):
    """Where the extended header is in the frame's bits."""
    i = bits.find(ext)
    assert i >= 0 and bits.find(ext, i + 1) < 0
    return i


if __name__ == '__main__':
    main()
