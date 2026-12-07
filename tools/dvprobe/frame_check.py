# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Whole random frames (dvenc.py: every block random, overflowing through all three passes) against Windows, luma
and chroma, block by block: each must be within Windows' transform error of the exact transform (dvac.py), which
was found to be at most 2 (Windows' DV transform is a fixed-point one).

Windows gives 4:2:2: its chroma is turned back here as it was found to make it from DV's own samples. 625/50 (4:2:0):
DV's chroma row r is field r % 2's, and Windows repeats it on that field's two lines (output rows 4m, 4m + 2 from row
2m; 4m + 1, 4m + 3 from 2m + 1). 525/60 (4:1:1): output column 2c is DV's column c; 2c + 1 the average of c and c + 1
when both are in the same 8x8 block (4 wide at the right edge), else c again.

    py -3.11 frame_check.py [frames] [seed] [ntsc|pal]"""
import random, sys
import numpy as np
import dvlib as D, dvenc as E, dvac as A

TOL = 2


def windows_chroma(pal, nat, avg=lambda a, b: (a + b) // 2):
    if pal:
        rows = np.array([(y // 4) * 2 + (y % 2) for y in range(nat.shape[0] * 2)])
        return nat[rows]
    h, w = nat.shape
    out = np.zeros((h, 2 * w), int)
    out[:, 0::2] = nat
    for c in range(w):
        group = 4 if c >= 176 else 8
        if (c % group) < group - 1 and c + 1 < w:
            out[:, 2 * c + 1] = avg(nat[:, c], nat[:, c + 1])
        else:
            out[:, 2 * c + 1] = nat[:, c]
    return out


def in_range(lv, qno, cls, mode):
    """Blocks whose exact samples stay in 0..255, whose coefficients don't wrap, and with nothing in column 2 past
    256 (where Windows' transform overflows: overflow_probe.py): Windows' quirks aside."""
    F = A.dequant(lv, qno, cls, mode)
    ac = F.copy()
    ac[0, 0] = 0
    if np.abs(ac).max() > 511 or np.abs(F[:, 2]).max() > 256:
        return False
    r = A.idct(F, mode) + 128
    return r.min() >= -0.5 and r.max() <= 255.4


def check(pal, frames, rng, avg=lambda a, b: (a + b) // 2, verbose=True):
    worst, bad = 0, 0
    for t in range(frames):
        f, want, dropped = E.random_frame(pal, rng, ncodes=(0, rng.choice([4, 10, 16])), keep=in_range)
        got = D.decode([f], pal)[0]
        exp = E.planes(pal, want)
        dy = np.abs(got[0].astype(int) - exp[0])
        dcr = np.abs(got[2].astype(int) - windows_chroma(pal, exp[1], avg))
        dcb = np.abs(got[1].astype(int) - windows_chroma(pal, exp[2], avg))
        m = max(int(dy.max()), int(dcr.max()), int(dcb.max()))
        worst = max(worst, m)
        bad += m > TOL
        if verbose:
            print('%s frame %d: %d bits dropped; largest difference luma %d, Cr %d, Cb %d' % (
                'PAL ' if pal else 'NTSC', t, dropped, int(dy.max()), int(dcr.max()), int(dcb.max())))
    return worst, bad


def main():
    a = sys.argv[1:]
    n = int(a[0]) if a else 2
    rng = random.Random(int(a[1]) if len(a) > 1 else 1)
    systems = [x == 'pal' for x in a[2:]] or [False, True]
    for pal in systems:
        worst, bad = check(pal, n, rng)
        print('%s: %d of %d frames within %d (largest %d)' % ('PAL' if pal else 'NTSC', n - bad, n, TOL, worst))


if __name__ == '__main__':
    main()
