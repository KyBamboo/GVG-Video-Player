# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""How coefficients are scaled, and how exponents carry over (tools/wmaprobe).

  - a coefficient is level * 10^(gain/20) * 10^((e - largest)/16) / (n/2) / 32768,
    its sign bit 1 meaning negative, the gain in 7-bit steps (127 continues);
  - mid/side: L = M + S, R = M - S;
  - a shorter block reusing exponents reads them at its own size: bin i of n
    takes bin i * m / n of the m they were sent for;
  - when exponents are sent, a channel not coded gets flat ones;
  - exponents are not carried into the next frame.
Usage: scales.py
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # also under python -I
import numpy as np
import wmalib as w

FMT = w.Format(44100, 2, 128000)

def one(blocks, i, ch=0):
    return w.block_coefs(FMT, w.run(FMT, blocks), blocks, i, ch)

if __name__ == '__main__':
    c, cs = FMT.codes(), FMT.codes(side=True)
    nb = len(FMT.bands(0))
    print('level, gain, exponent and block size (measured / formula):')
    for k, gain, level, coef, e0 in ((0, 60, 1, c.coef(0, 1), 36), (0, 60, 2, c.coef(0, 2, True), 36),
                                     (0, 60, 300, c.escape(FMT, 60, 300, 0), 36), (0, 1, 1, c.coef(0, 1), 36),
                                     (0, 127, 1, c.coef(0, 1), 36), (0, 128, 1, c.coef(0, 1), 36),
                                     (0, 300, 1, c.coef(0, 1), 36), (0, 60, 1, c.coef(0, 1), 20),
                                     (2, 60, 1, c.coef(0, 1), 36), (4, 40, 7, c.coef(0, 7), 36)):
        exps = [e0] + [36] * (len(FMT.bands(k)) - 1)
        blocks = w.frames_of(FMT, {'size': k, 'coded': (1, 0), 'gain': gain, 'exps': exps, 'coef': coef + c.eob})
        got = one(blocks, 0)[0]
        sign = -1 if coef.endswith('1') else 1
        want = sign * level * 10 ** (gain / 20) * 10 ** ((e0 - 36) / 16) / (FMT.n(k) / 2) / 32768
        print('  block %4d gain %3d level %3d exponent %+3d: %.6f' % (FMT.n(k), gain, sign * level, e0 - 36, got / want))
    print('mid/side (mid level 1, side level 1 at bin 0; then side alone):')
    for coded, coef2 in (((1, 1), cs.coef(0, 1) + cs.eob), ((0, 1), cs.coef(0, 1) + cs.eob)):
        b = {'size': 0, 'coded': coded, 'ms': 1, 'gain': 60, 'exps': [36] * nb, 'coef': c.coef(0, 1) + c.eob,
             'coef2': coef2}
        pcm = w.run(FMT, [b])
        lr = [w.block_coefs(FMT, pcm, [b], 0, ch)[0] / FMT.unit(0) for ch in (0, 1)]
        print('  coded %s: L %.4f R %.4f' % (coded, lr[0], lr[1]))
    print('exponents sent in a 1024 block, reused by two 512 blocks (bin i takes bin 2i):')
    e1 = [36 + (j % 5) * 3 for j in range(len(FMT.bands(1)))]  # uneven, so that the bands' edges show
    top = max(e1)
    per_bin = np.concatenate([np.full(s, e) for s, e in zip(FMT.bands(1), e1)])
    probe = [3, 9, 17, 40, 101, 200]
    coef = ''
    last = -1
    for p in probe:
        coef += c.escape(FMT, 60, 1, p - last - 1)
        last = p
    blocks = [{'size': 1, 'coded': (1, 0), 'gain': 60, 'exps': e1, 'coef': c.eob},
              {'size': 2, 'coded': (1, 0), 'gain': 60, 'exps': None, 'coef': coef + c.eob}, {'size': 2}]
    cc = one(blocks, 1) / FMT.unit(2)
    got = [cc[p] for p in probe]
    want = [10 ** ((per_bin[2 * p] - top) / 16) for p in probe]
    print('  measured/predicted at bins %s: %s' % (probe, ' '.join('%.5f' % (g / x) for g, x in zip(got, want))))
    print('a channel left out when exponents are sent gets flat ones (channel 1 then reuses them):')
    e = [26] + [36] * (len(FMT.bands(2)) - 1)
    blocks = [{'size': 2, 'coded': (1, 0), 'gain': 60, 'exps': e, 'coef': c.eob},
              {'size': 2, 'coded': (0, 1), 'gain': 60, 'exps': None, 'coef2': c.coef(0, 1) + c.eob},
              {'size': 2}, {'size': 2}]
    print('  channel 1\'s bin 0: %.4f (flat: 1; channel 0\'s exponents would give %.4f)' % (
        one(blocks, 1, 1)[0] / FMT.unit(2), 10 ** (-10 / 16)))
    print('exponents are not carried into the next frame (a frame whose first block reuses):')
    e = [26] + [36] * (len(FMT.bands(2)) - 1)
    blocks = [{'size': 2, 'coded': (1, 0), 'gain': 60, 'exps': e, 'coef': c.eob}, {'size': 2}, {'size': 2}, {'size': 2},
              {'size': 2, 'coded': (1, 0), 'gain': 60, 'exps': None, 'coef': c.coef(0, 1) + c.eob},
              {'size': 2}, {'size': 2}, {'size': 2}]
    pcm = w.run(FMT, blocks)
    F = FMT.frame_len
    print('  the second frame\'s output: largest sample %.2e (src/wma.c: the frame is damaged and comes out silent)' % (
        float(np.abs(pcm[F + F // 2 - 256:2 * F + F // 2]).max())))
