# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMA 10 Pro low bit rate: damaged streams through our decoder, which must get through them.

  lbr8.py fuzz [ROUNDS] [TYPES]   bits flipped in the packets; bits flipped only inside extended headers, which reach
                                  the extension's code with odd counts and positions (TYPES: lbr_types indexes,
                                  12,8 by default; 0,1 are the 32 kHz scheme's)
"""
import os, random, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmaprolib as L
import lbr, lbr4, lbr6


def flipped(pk, rnd, count):
    out = [bytearray(p) for p in pk]
    for _ in range(count):
        p = rnd.randrange(len(out))
        b = rnd.randrange(len(out[p]))
        out[p][b] ^= 1 << rnd.randrange(8)
    return [bytes(p) for p in out]


def main():
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 100
    rnd = random.Random(21)
    worst = 0
    for index in ([int(x) for x in sys.argv[3].split(',')] if len(sys.argv) > 3 else (12, 8)):
        t = lbr.lbr_types()[index]
        for name in ('mix', 'gated'):
            x = lbr6.signals(t, 3)[name]
            pk = L.encode(t, x)
            clean, _ = L.ours(t, pk)
            info = lbr.parsed(t, pk)
            frames = [b for _, b, _ in info]
            for i in range(rounds):
                z, dmg = L.ours(t, flipped(pk, rnd, rnd.choice((1, 3, 20, 200))))
                worst = max(worst, float(np.abs(z).max()) if len(z) else 0)
            # inside the extended headers
            whole = [(k, log[0]['ext']) for k, (_, b, log) in enumerate(info) if log and log[0]['ext']]
            for i in range(rounds):
                k, e = rnd.choice(whole)
                bits = list(e)
                for _ in range(rnd.choice((1, 2, 5, 40))):
                    q = rnd.randrange(len(bits))
                    bits[q] = '1' if bits[q] == '0' else '0'
                fr = list(frames)
                fr[k] = lbr4.replaced(t, fr[k], e, ''.join(bits))
                z, dmg = L.ours(t, L.packets(t, fr, tail=1))
                worst = max(worst, float(np.abs(z).max()) if len(z) else 0)
            print(index, name, 'got through', 2 * rounds, 'streams; largest sample so far %.3g' % worst, flush=True)


if __name__ == '__main__':
    if sys.argv[1] == 'fuzz':
        main()
