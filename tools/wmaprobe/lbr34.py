# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate at 32 kHz (0x20c6): the high band (bins 1024..1984 of the mono) as worked out, against
Windows' output on streams made by hand (stereo neutral, so both channels are the mono).

  lbr34.py plain [SEED]     random plain records: the model's bands against Windows'
"""
import os, sys, random
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr13, lbr32

F = 2048
HB = lbr32.HB_EDGES


def hb_bits(level0, deltas, recs, head='1001101010'):
    """recs: (noise, power, negative, pos6)."""
    inv = {v: c for c, v in lbr32.HB_LEVEL.items()}
    out = head + format(level0, '08b') + ''.join(inv[d] for d in deltas)
    for noise, power, neg, pos in recs:
        out += ('1' if noise else '0') + {0: '0', 1: '10', 2: '11'}[power] + ('1' if neg else '0') + format(pos, '06b')
    return out


def model_band(core, j, level, power, neg, pos):
    a, b = HB[j], HB[j + 1]
    w = b - a
    A = 1025 - w
    src = ((2 * pos + 1) * A + 64) >> 7
    s = core[src:src + w]
    mag = np.abs(s)
    mag = np.sqrt(mag) if power == 0 else mag ** 2 if power == 2 else mag
    x = np.sign(s) * mag
    rms = np.sqrt((x @ x) / w)
    target = np.sqrt(10 ** ((level - 278.5) / 10))
    g = target / rms if rms > 0 else 0
    return (-g if neg else g) * x


def main():
    cmd = sys.argv[1]
    if cmd == 'plain':
        rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
        nfr = 8
        exts, recs_of = [], []
        for i in range(nfr):
            lv0 = rng.randint(200, 240)
            deltas = [rng.randint(-5, 5) for _ in range(7)]
            recs = [(0, rng.randint(0, 2), rng.randint(0, 1), rng.randint(0, 63)) for _ in range(8)]
            exts.append(lbr13.header([0] * 20, [0] * 20, [0] * 20, hb=hb_bits(lv0, deltas, recs)))
            levels = [lv0]
            for d in deltas:
                levels.append(levels[-1] + d)
            recs_of.append((levels, recs))
        s = lbr13.Stream(exts, seed=5)
        for k in range(2, nfr - 2):
            core = s.M[k]
            y = (s.out(k, 0) + s.out(k, 1)) / 2
            levels, recs = recs_of[k]
            row = []
            for j in range(8):
                pred = model_band(core, j, levels[j], *recs[j][1:])
                got = y[HB[j]:HB[j + 1]]
                e = np.sqrt(((got - pred) ** 2).sum() / max((got ** 2).sum(), 1e-30))
                row.append('%.4f' % e)
            print('frame %d: band errors %s' % (k, ' '.join(row)))


if __name__ == '__main__':
    main()
