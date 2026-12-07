# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8's X8 key frames, first look: the encoder's (WMV 8 at low bit rates below 640x480) - the bits after the X8
flag for several sizes, rates and pictures; then hand-built ones (the flag, then all 0s or all 1s) and what Windows
shows for them.

  python x8_survey.py
"""
import numpy as np
import w8lib as L, w8lab as E, w7lab as K


def x8_frames():
    for w, h in ((176, 144), (320, 240), (352, 288), (200, 120)):
        for kbps in (20, 40, 60, 100):
            for seed in (1, 2):
                units, keys, times, priv = L.encode('WMV2', L.ramp(w, h, 2, seed=seed), w, h, kbps, (30, 1))
                b = L.bits_of(units[0])
                q = int(b[8:13], 2)
                sw = E.switches(priv)
                j = b[13] if sw['j'] else '-'
                print('%dx%d %3d kbps seed %d: settings %s, q %2d, X8 %s, %5d bytes, then %s' % (
                    w, h, kbps, seed, L.bits_of(priv)[16:25], q, j, len(units[0]), b[14:14 + 48]))


def hand_built():
    priv = E.settings(loop=0)
    s = E.switches(priv)
    for q in (4, 10, 20):
        for name, body in (('zeros', '0' * 4000), ('ones', '1' * 4000), ('01', '01' * 2000)):
            f = E.picture(priv, 64, 48, '0' + '0000000' + L.ub(q, 5) + '1' + body)
            print('q %2d, X8 then %-5s: %s' % (q, name, K.describe(f)))


if __name__ == '__main__':
    x8_frames()
    hand_built()
