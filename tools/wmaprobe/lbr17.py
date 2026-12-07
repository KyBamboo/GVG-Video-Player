# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): split frames made by hand. Frames are lists of subframes
(n, extended header, core levels {bin: level}); whole frames get lbr13's key headers.

  lbr17.py try    a [1024, 1024] frame between whole frames, with headers given on the command line
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr5, lbr13

F = 2048


def subframe_bits(t, n, ext, levels, first, quant=0):
    sf = None if first else ('0', '0')
    s = L.stereo_subframe(n, t.rate, transmit=(1, 0), co=(sorted(levels.items()), ()), quant=quant, sf=sf, ms=True)
    return lbr5.with_ext(s, ext)


def frame_bits(t, subs, quant=0):
    """subs: [(n, ext, levels)]."""
    drc = '00000000' if t.flags & 0x80 else ''
    body = L.tile_code([n for n, e, lv in subs], F) + '0' + drc + '0'
    for i, (n, ext, lv) in enumerate(subs):
        body += subframe_bits(t, n, ext, lv, i == 0, quant)
    return body + '1'


def random_levels(rng, n, top=None, density=.75):
    top = top or n // 2
    lv = {}
    for b in range(top):
        if rng.random() < density or b == top - 1:
            lv[b] = int(rng.integers(1, 4)) * (1 if rng.random() < .5 else -1)
    return lv


class Stream:
    def __init__(self, frames, seed=1):
        """frames: per frame a list of subframes (n, ext, levels or None for random)."""
        self.t = lbr.lbr_types()[0]
        rng = np.random.default_rng(seed)
        self.frames = []
        for subs in frames:
            self.frames.append([(n, e, lv if lv is not None else random_levels(rng, n)) for n, e, lv in subs])
        fs = [L.frame(self.t, frame_bits(self.t, f)) for f in self.frames]
        self.y = L.decode(self.t, L.packets(self.t, fs, tail=4))
        plain = [L.frame(self.t, frame_bits(self.t, [(n, '', lv) for n, e, lv in f])) for f in self.frames]
        from lbr import core_of
        self.core, _ = L.ours(core_of(self.t), L.packets(self.t, plain, tail=4))


def main():
    cmd = sys.argv[1]
    if cmd == 'try':
        whole = lbr13.header([0] * 20, [0] * 20, [0] * 20)
        last = sys.argv[2] if len(sys.argv) > 2 else ''
        first = sys.argv[3] if len(sys.argv) > 3 else ''
        frames = [[(F, whole, None)]] * 4 + [[(1024, first, None), (1024, last, None)]] + [[(F, whole, None)]] * 4
        s = Stream(frames)
        print('samples', len(s.y))


if __name__ == '__main__':
    main()
