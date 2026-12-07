# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""WMV 8 P frames from Windows' encoder on nearly still pictures: flat, but for a textured patch in one macroblock
that changes every frame, so a P frame codes about one macroblock and skips the rest; its bits show the header and
the skip information around one macroblock's data.

  python p8_survey.py
"""
import numpy as np
import w8lib as L


def frames(w, h, n, mbx, mby, seed=1):
    rng = np.random.default_rng(seed)
    out = b''
    for i in range(n):
        y = np.full((h, w), 100, np.uint8)
        if i:
            y[mby * 16 + 4:mby * 16 + 12, mbx * 16 + 4:mbx * 16 + 12] = rng.integers(60, 200, (8, 8))
        u = np.full((h // 2, w // 2), 120, np.uint8)
        v = np.full((h // 2, w // 2), 140, np.uint8)
        out += y.tobytes() + u.tobytes() + v.tobytes()
    return out


if __name__ == '__main__':
    for w, h, mbx, mby in ((64, 48, 1, 1), (64, 48, 0, 0), (64, 48, 3, 2), (96, 64, 2, 1), (176, 144, 5, 4)):
        for kbps in (40, 300):
            units, keys, times, priv = L.encode('WMV2', frames(w, h, 5, mbx, mby), w, h, kbps, (30, 1))
            print('%dx%d %d kbps, patch in macroblock (%d,%d) of %d x %d, settings %s' % (
                w, h, kbps, mbx, mby, w // 16, h // 16, L.bits_of(priv)[16:25]))
            for i, u in enumerate(units[1:4]):
                print('   P %d (%3d bytes): %s' % (i + 1, len(u), L.bits_of(u)[:100]))
