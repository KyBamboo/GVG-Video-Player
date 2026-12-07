# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""The first bits of the encoder's frames, read as the hypothesised key-frame header: type (2), quantiser (5),
slice code (5), frame rate (5), bit rate in kbit/s (11), rounding flag (1), then what follows. Prints, for each
setting, whether the frame rate and bit rate fields hold what the encoder was given.

  python header_survey.py [WMV1|WMV2]
"""
import sys
import w8lib as L

tag = sys.argv[1] if len(sys.argv) > 1 else 'WMV1'
for w, h in ((176, 144), (352, 288), (640, 480)):
    for fps in (30, 25, 15):
        for kbps in (40, 300, 2000):
            units, keys, times, priv = L.encode(tag, L.ramp(w, h, 3), w, h, kbps, (fps, 1))
            r = L.Reader(L.bits_of(units[0]))
            t, q, sl, f, br, ff = r.u(2), r.u(5), r.u(5), r.u(5), r.u(11), r.u(1)
            mbh = (h + 15) // 16
            print('%s %dx%d %2d fps %4d kbps: type %d q %2d slice code %2d (%s rows) fps %2d %s bitrate %4d %s '
                  'flip %d | next %s | P frame starts %s | private %s' % (
                      tag, w, h, fps, kbps, t, q, sl, mbh / (sl - 22) if sl > 22 else '?', f,
                      'ok' if f == fps else 'NO', br, 'ok' if br == kbps else 'NO', ff, r.peek(12),
                      L.bits_of(units[1][:2]), priv.hex()), flush=True)
