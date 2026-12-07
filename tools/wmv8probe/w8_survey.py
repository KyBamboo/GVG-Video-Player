# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 (WMV2) streams from Windows' encoder: the 4 bytes of settings (frame rate 5, bit rate 11, six switches,
a 3-bit field, 7 bits left) and the first bits of each frame (a type bit first), to see what each depends on.

  python w8_survey.py
"""
import w8lib as L


def settings(priv):
    b = L.bits_of(priv)
    return 'fps %d kbit %d switches %s field %s rest %s' % (int(b[:5], 2), int(b[5:16], 2), b[16:22], b[22:25], b[25:])


for w, h in ((176, 144), (320, 240), (352, 288), (640, 480)):
    for kbps in (40, 300, 2000):
        units, keys, times, priv = L.encode('WMV2', L.ramp(w, h, 6), w, h, kbps, (30, 1))
        print('%dx%d %4d kbps: %s' % (w, h, kbps, settings(priv)))
        for i, u in enumerate(units[:4]):
            print('   frame %d (%s, %5d bytes): %s' % (i, 'key' if keys[i] else 'p  ', len(u), L.bits_of(u[:5])))
