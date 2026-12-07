# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Interlaced frame pictures (FCM 10): what follows the quantiser. First the I picture, by hand-built frames: each layout
of the header and macroblocks that's a candidate is tried, and the ones Windows decodes (flat, as built) printed.

  python ifr_survey.py [encoder]
"""
import sys
import numpy as np
import ilab as I, vc1_interlace as V, wmvlib as W

RAW = '00000'  # a bit plane: not inverted, raw (its flags with the macroblocks)

def i_frame(w, h, head_after_pq, mb, pq=4):
    return I.frame_head('I') + I.pq_bits(pq) + head_after_pq + mb * ((w // 16) * (h // 16))

def try_layouts(w=64, h=64):
    p = I.priv(w, h)
    zmb = '1' + I.ZL * 4 + I.ZC * 2  # pattern 0 then the six DCs of 0
    layouts = {
        'fieldtx plane, acpred plane, ac ac2 dc; mb: fieldtx cbp acpred': (RAW + RAW + '000', '0' + '1' + '0' + I.ZL * 4 + I.ZC * 2),
        'acpred plane, ac ac2 dc; mb: cbp acpred': (RAW + '000', '1' + '0' + I.ZL * 4 + I.ZC * 2),
        'fieldtx plane, acpred plane, ac ac2 dc; mb: cbp fieldtx acpred': (RAW + RAW + '000', '1' + '0' + '0' + I.ZL * 4 + I.ZC * 2),
        'fieldtx plane, acpred plane, ac ac2 dc; mb: cbp acpred fieldtx': (RAW + RAW + '000', '1' + '0' + '0' + I.ZL * 4 + I.ZC * 2),
    }
    for name, (hd, mb) in layouts.items():
        for pad in ('', '0' * 7):
            u = I.unit(i_frame(w, h, hd, mb) + pad)
            f, fails = I.decode(p, [u], w, h)
            if f:
                y = f[0][0]
                print('%-70s pad %d: %d frames, y %d..%d, u %d..%d%s' % (name, len(pad), len(f), y.min(), y.max(), f[0][1].min(), f[0][1].max(),
                                                                       ' ZERO' if I.zero(f[0]) else ''))
            else:
                print('%-70s pad %d: no frame (%d failures)' % (name, len(pad), fails))

def encoder(w=320, h=240):
    fr = V.woven(w, h, 3)
    units, keys, times, priv = V.encode(fr, w, h, 3000, coding=1)
    seq, entry, pics = V.describe(units, priv)
    print('entry', entry)
    for k, (u, d) in enumerate(zip(units, pics)):
        frame = V.units_of(u)[0][1]
        bits = ''.join('{:08b}'.format(x) for x in frame[:24])
        at = d.get('header_bits', 0)
        print(k, d['type'], 'pq', d.get('pqindex'), 'after the quantiser:', bits[at:at + 80])

if __name__ == '__main__':
    if 'encoder' in sys.argv:
        encoder()
    else:
        try_layouts()
