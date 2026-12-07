# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: whole streams built by hand, core and extension, so block sizes and tops can be chosen.

  from lbr5 import Rig; r = Rig(index); y, core = r.run(frames) where frames = [[(n, ext or '', tops)...]...]
  lbr5.py noise OUT.npy      reads the noise table through a band as wide as a band gets, at each of its 64 positions
"""
import json, math, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr


def with_ext(sub, ext):
    """A subframe's bits with an extended header put in."""
    if not ext:
        return sub
    n = len(ext)
    w = max(1, (n - 1).bit_length())
    return '1' + '00' + format(w, '04b') + format(n - 1, '0%db' % w) + ext + sub[1:]


class Rig:
    def __init__(self, index=12, seed=1, quant=-30):
        self.t = lbr.lbr_types()[index]
        self.F = L.frame_len(self.t.rate, self.t.flags if hasattr(self.t, 'flags') else 0xe0)
        self.rng = np.random.default_rng(seed)
        self.quant = quant

    def levels(self, n, top, density=.75):
        """(bin, level) up to top: mostly small, some zeros, the last one set."""
        out = []
        for b in range(top):
            if self.rng.random() < density or b == top - 1:
                v = int(self.rng.integers(1, 4)) * (1 if self.rng.random() < .5 else -1)
                out.append((b, v))
        return out

    def subframe(self, n, ext, tops, first):
        nb = len(L.band_offsets(n, self.t.rate)) - 1
        sf = None if first else ('0', '0')
        co = (self.levels(n, tops[0]), self.levels(n, tops[1]))
        s = L.stereo_subframe(n, self.t.rate, transmit=(1, 1), co=co, quant=self.quant, sf=sf)
        return with_ext(s, ext), co

    def frame(self, subs):
        """subs: [(n, ext, (top0, top1))...]: every channel with those subframes."""
        bits, cos = [], []
        for i, (n, ext, tops) in enumerate(subs):
            s, co = self.subframe(n, ext, tops, i == 0)
            bits.append(s)
            cos.append(co)
        sizes = [s[0] for s in subs]
        body = L.stereo_frame(bits, sizes=sizes, F=self.F)
        return body

    def run(self, frames, tail=4):
        """Windows' output of the frames, and ours with the extension stripped: the core."""
        keep = self.rng.bit_generator.state
        bodies = [self.frame(f) for f in frames]
        fs = [L.frame(self.t, b) for b in bodies]
        pk = L.packets(self.t, fs, tail=tail)
        y = L.decode(self.t, pk)
        self.rng.bit_generator.state = keep
        plain = [self.frame([(n, '', tops) for n, ext, tops in f]) for f in frames]
        fs0 = [L.frame(self.t, b) for b in plain]
        z = L.decode(self.t, L.packets(self.t, fs0, tail=tail))
        return y, z


def read_noise(out):
    """Two bands from a low core are each 769 bins wide; read at 4v they overlap, which gives each entry up to 64 reads
    and each read's scale. Every read's gain comes from the band's level, so they are lined up by least squares."""
    m = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lbr_measured.json')))
    first = {v: c for c, v in m['first'].items()}
    delta = {v: c for c, v in m['delta'].items()}
    r = Rig(quant=-20)
    F, start, k = r.F, 64, 2
    rows = []
    for v in range(64):
        rec = lambda code: code + '1' + '10' + '0' + format(v, '06b')
        ext = '01' + '1' + '1111' + '0000' + '101' + '101' + '0000' + '1010' + format(1, '05b') + '1'
        ext += rec(first[20]) + rec(delta[1]) + rec(delta[1]) + rec(delta[1])
        keep = r.rng.bit_generator.state
        y, z = r.run([[(F, ext, (start, start))]] * 5)
        r.rng.bit_generator.state = keep
        rows.append(L.coefs_at(y, (k - 1) * F, F, 0)[start:start + 769])
    rows = np.array(rows)
    n = rows.shape[1]
    T, have = np.zeros(n + 4 * 63), np.zeros(n + 4 * 63, dtype=bool)
    T[:n], have[:n] = rows[0], True
    sum_, count = rows[0].copy(), np.ones(n)
    sum_ = np.concatenate([sum_, np.zeros(4 * 63)])
    count = np.concatenate([count, np.zeros(4 * 63)])
    worst = 0
    for v in range(1, 64):
        at = 4 * v
        ov = have[at:at + n]
        g = (T[at:at + n][ov] @ rows[v][ov]) / (rows[v][ov] @ rows[v][ov])
        new = rows[v] * g
        worst = max(worst, np.abs(T[at:at + n][ov] - new[ov]).max())
        T[at:at + n][~ov] = new[~ov]
        have[at:at + n] = True
        sum_[at:at + n] += new
        count[at:at + n] += 1
    T = sum_ / count
    T /= np.sqrt((T * T).mean())
    print('%d entries, reads disagreeing by at most %.2e of an rms of %.5f' % (len(T), worst, np.sqrt((rows[0] ** 2).mean())))
    np.save(out, T)


if __name__ == '__main__':
    if len(sys.argv) > 2 and sys.argv[1] == 'noise':
        read_noise(sys.argv[2])
        sys.exit()
    r = Rig()
    F = r.F
    print(r.t, 'F', F)
    y, z = r.run([[(F, '', (900, 900))] for i in range(6)])
    print(y.shape, z.shape, np.abs(y - z).max())
    X = L.coefs_at(y, 2 * F, F, 0)
    nz = np.nonzero(np.abs(X) > 1e-7)[0]
    print('top', nz.max() + 1, 'rms below %.5f' % np.sqrt((X[:900] ** 2).mean()))
