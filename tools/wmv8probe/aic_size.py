# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Which frame sizes have WMV 7's inter-intra prediction (at a bit rate that allows it): a key frame of random
DC-only macroblocks (its picture read back from Windows, no model needed), then a P frame of skipped macroblocks
but one intra macroblock with nothing coded, written with the direction code '0' (left) and without it. With
inter-intra in use the first gives block 0 the left neighbour's pixel DC; without, the second gives the default.

  python aic_size.py [kbit]
"""
import math, random, sys
import numpy as np
import w7lab as K, w7frame as WF, w7model as M


def key_bits(mbw, mbh, rng):
    out = ''
    for k in range(mbw * mbh):
        out += '1' + '0'  # pattern 0 (no neighbour is coded, so its code is 1), no AC prediction
        out += ''.join(WF.dc_bits('luma', rng.randrange(-9, 10)) for i in range(4))
        out += ''.join(WF.dc_bits('chroma', rng.randrange(-9, 10)) for i in range(2))
    return out


def mode(w, h, kbit, seed=1):
    rng = random.Random(seed)
    mbw, mbh = math.ceil(w / 16), math.ceil(h / 16)
    i_bits = key_bits(mbw, mbh, rng)
    i_hdr = dict(q=4, kbit=kbit, slice_code=23, per_mb_rl=0)
    mbx, mby = 1, min(1, mbh - 1)
    k = mby * mbw + mbx
    s = M.dc_scale(4)
    out = lambda lv: (lv * s + 4) >> 3
    res = {}
    for name, aic in (('on', '0'), ('off', '')):
        mbs = ['1'] * (mbw * mbh)
        mbs[k] = '0' + '1000000' + '0' + aic + '1111' + '0000'
        fr, _ = K.sequence(i_bits, [''.join(mbs)], w, h, '0', i_hdr, [dict(skip=1, kbit=kbit)][:0] or [dict(skip=1)])
        if len(fr) < 2:
            res[name] = None
            continue
        y = fr[0][0].astype(int)
        left = ((int(y[mby * 16:mby * 16 + 8, mbx * 16 - 8:mbx * 16].sum()) + 4) >> 3) // s
        want = out(left) if name == 'on' else out(M.dc_pred0(4))
        if out(left) == out(M.dc_pred0(4)):
            return 'ambiguous (left DC is the default)'
        res[name] = int(fr[1][0][mby * 16, mbx * 16]) == want
    return {(True, False): 'on', (False, True): 'off', (False, False): 'neither'}.get(
        (bool(res['on']), bool(res['off'])), 'both')


if __name__ == '__main__':
    # (odd widths and heights: the oracle gets no picture back for any frame, so only even sizes here)
    kbit = int(sys.argv[1]) if len(sys.argv) > 1 else 40
    sizes = [(64, 48), (176, 144), (304, 240), (320, 224), (336, 224), (320, 240), (336, 240), (304, 256),
             (640, 120), (480, 160), (160, 480), (1280, 60), (32, 2400), (352, 288), (640, 480),
             # pixels below 76800 but 300 or more macroblocks, and the other way round
             (320, 238), (318, 240), (312, 246), (304, 252), (322, 238), (314, 244), (640, 118), (482, 158),
             (320, 226), (306, 240), (338, 226), (322, 226)]
    for w, h in sizes:
        print('%4dx%-4d (%6d pixels, %4d macroblocks), kbit %d: %s' % (
            w, h, w * h, math.ceil(w / 16) * math.ceil(h / 16), kbit, mode(w, h, kbit)))
