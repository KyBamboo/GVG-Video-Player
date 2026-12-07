# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (codec data 0x20c6): the mono core and what becomes of it.

Windows' encoder sends only the first channel of a mid/side pair, up to half the band. Streams here are built by hand
with its extended headers on a core of our choosing, so the output's dependence on the core can be read.

  lbr9.py stream SIGNAL [N]           what the encoder writes: blocks, tops, extended headers
  lbr9.py impulse SIGNAL FRAME BIN    the same core twice, one coefficient changed: where the outputs differ
  lbr9.py flip SIGNAL FRAME [A B]     flips a frame's extended header bits: which frames and bins move
"""
import math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr4, lbr5, lbr6

INDEX = 0
F = 2048


def encoded(kind, index=INDEX):
    t = lbr.lbr_types()[index]
    pk = L.encode(t, lbr6.signals(t)[kind])
    return t, pk, lbr.parsed(t, pk)


class Core:
    """Frames with a mono core: levels per frame, the encoder's extended headers on top."""

    def __init__(self, t, exts, seed=1, top=1024, quant=0):
        self.t, self.exts, self.top, self.quant = t, exts, top, quant
        rng = np.random.default_rng(seed)
        self.levels = []
        for e in exts:
            lv = {}
            for b in range(top):
                if rng.random() < .75 or b == top - 1:
                    lv[b] = int(rng.integers(1, 4)) * (1 if rng.random() < .5 else -1)
            self.levels.append(lv)

    def frame(self, i, levels=None, with_ext=True):
        lv = levels if levels is not None else self.levels[i]
        co = (sorted(lv.items()), ())
        s = L.stereo_subframe(F, self.t.rate, transmit=(1, 0), co=co, quant=self.quant, ms=True)
        drc = '00000000' if self.t.flags & 0x80 else ''
        return L.tile_code([F], F) + '0' + drc + '0' + lbr5.with_ext(s, self.exts[i] if with_ext else '') + '1'

    def run(self, change=None, with_ext=True):
        bodies = []
        for i in range(len(self.exts)):
            lv = dict(self.levels[i])
            if change and change[0] == i:
                for b, d in change[1].items():
                    lv[b] = lv.get(b, 0) + d
                    if lv[b] == 0:
                        del lv[b]
            bodies.append(self.frame(i, lv, with_ext))
        fs = [L.frame(self.t, b) for b in bodies]
        return L.decode(self.t, L.packets(self.t, fs, tail=4))


def spans(d, thr):
    """The bins that moved, as ranges with small gaps closed."""
    w = np.nonzero(np.abs(d) > thr)[0]
    if not len(w):
        return ''
    out, a, p = [], w[0], w[0]
    for q in w[1:]:
        if q > p + 24:
            out.append((int(a), int(p) + 1))
            a = q
        p = q
    out.append((int(a), int(p) + 1))
    return '%d %s' % (len(w), out[:4])


def flip(kind, k, first, last):
    t, pk, info = encoded(kind)
    frames = [b for _, b, _ in info][:k + 7]
    s = info[k][2][0]
    e = s['ext']
    print('frame', k, 'n', s['n'], 'ext', len(e))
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
        for c in range(2):
            d = L.coefs_at(o, (k - 1) * F, F, c) - L.coefs_at(base, (k - 1) * F, F, c)
            e2 = d * d
            if e2.sum() < 1e-14:
                row.append('ch%d -' % c)
                continue
            cen = (e2 * np.arange(F)).sum() / e2.sum()
            cum = np.cumsum(e2) / e2.sum()
            lo, hi = int(np.searchsorted(cum, .1)), int(np.searchsorted(cum, .9))
            x0 = L.coefs_at(base, (k - 1) * F, F, c)
            rel = np.sqrt(e2[lo:hi + 1].sum() / max((x0[lo:hi + 1] ** 2).sum(), 1e-20))
            row.append('ch%d centre %6.1f (80%% in %4d-%4d) change %.2f' % (c, cen, lo, hi, rel))
        print('%3d %s %s' % (bit, e[bit], '  |  '.join(row)), flush=True)


def main():
    cmd = sys.argv[1]
    if cmd == 'flip':
        flip(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]) if len(sys.argv) > 4 else 0, int(sys.argv[5]) if len(sys.argv) > 5 else 9999)
    if cmd == 'stream':
        t, pk, info = encoded(sys.argv[2])
        print(t)
        for i, b, log in info[:int(sys.argv[3]) if len(sys.argv) > 3 else 24]:
            for s in (log or []):
                print('%3d off %4d n %4d tops %s %s ext %3d %s' % (i, s['off'], s['n'], list(s['tops'].values()), [g[1] for g in s['groups']], len(s['ext']), s['ext'][:100]))
    if cmd == 'impulse':
        kind, k, b = sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
        t, pk, info = encoded(kind)
        whole = [(i, log[0]['ext']) for i, _, log in info if log and len(log) == 1 and log[0]['n'] == F and log[0]['ext']]
        # the run of whole-frame blocks from a frame with the full header
        start = [j for j, (i, e) in enumerate(whole) if e.startswith('10')][0]
        exts = [e for i, e in whole[start:start + 14]]
        print('headers from frames', [i for i, e in whole[start:start + 14]])
        c = Core(t, exts)
        y0 = c.run()
        y1 = c.run((k, {b: 1}))
        print('samples', len(y0), len(y1))
        np.set_printoptions(linewidth=170, suppress=True, precision=6)
        for fr in range(max(k - 2, 1), min(k + 5, len(exts) - 1)):
            for ch in range(2):
                d = L.coefs_at(y1, (fr - 1) * F, F, ch) - L.coefs_at(y0, (fr - 1) * F, F, ch)
                big = np.nonzero(np.abs(d) > 1e-7)[0]
                print('frame %2d ch %d: %4d bins differ, largest %.6f at %d; rms %.6f; around %d: %s' % (fr, ch, len(big), np.abs(d).max(), np.abs(d).argmax(), np.sqrt((d * d).mean()), b, d[max(b - 4, 0):b + 5]))


if __name__ == '__main__':
    main()
