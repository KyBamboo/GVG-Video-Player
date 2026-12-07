# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The bit rate up to which WMV 7's inter-intra prediction is in use: for bit rates (the key frame's kbit field) at
64x48, whether Windows matches random P frames modelled with it or without it. (The frame-size condition:
aic_size.py, which is much quicker at large sizes.)

  python aic_when.py
"""
import w7pframe as P


def on(kbit, mbw, mbh, n=2, seed=11):
    kw = dict(frames=1, kbit=kbit, odds=(0.5, 0.2, 0.3), verbose=0, max_codes=2, coded_odds=0.3)
    yes = P.check(n, seed, mbw, mbh, inter_intra=True, **kw) == 0
    no = P.check(n, seed, mbw, mbh, inter_intra=False, **kw) == 0
    return {(True, False): 'on', (False, True): 'off'}.get((yes, no), 'neither' if not (yes or no) else 'both')


if __name__ == '__main__':
    for kbit in (40, 50, 51, 64, 100, 127, 128, 129, 130, 200, 300, 1000, 2047):
        print('kbit %4d, 64x48: %s' % (kbit, on(kbit, 4, 3)))
