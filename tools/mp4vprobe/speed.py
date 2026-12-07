# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Decoding speed on a stress stream: an intra frame and random P frames (pcheck.random_p with residuals: every
macroblock coded, vectors, four-vector and intra macroblocks everywhere) at 1280x720, through ours (build/mp4vtest.dll,
one thread, with the copy out) and Windows' decoder (wmvoracle, through Media Foundation's MFT). Wall clock, best of
three. The test clips (clips.py) are mostly still and much faster to decode.

speed.py [frames] [--qpel]"""
import sys, time
import numpy as np
import intra_check, pcheck
from mp4vlib import Vol, vos_vo_vol, decode, ours


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    n = int(args[0]) if args else 20
    quarter = '--qpel' in sys.argv
    rng = np.random.default_rng(7)
    w, h = 1280, 720
    v = Vol(w, h, verid=2, quarter=True, vot=17, profile=0xF5) if quarter else Vol(w, h)
    fr = intra_check.random_frame(rng, w, h)
    fr.v = v
    for row in fr.mbs:  # realistic sizes (Windows' IDCT overflows near the limits)
        for m in row:
            for L in m['blocks']:
                L[1:] = np.clip(L[1:], -6, 6)
    units = [fr.encode()]
    ref = fr.picture
    for t in range(1, n):
        pf = pcheck.random_p(rng, v, True)
        pf.qpel = quarter
        pf.time = t % v.resolution
        units.append(pf.encode(ref))
        ref = pf.picture
    mbit = sum(len(u) for u in units) * 8 / 1e6 / (n / 30)
    best_ours = best_win = 1e9
    for _ in range(3):
        t0 = time.perf_counter()
        got, damaged, size = ours(units)
        best_ours = min(best_ours, time.perf_counter() - t0)
        t0 = time.perf_counter()
        win, *_ = decode(units, w, h)
        best_win = min(best_win, time.perf_counter() - t0)
    print('%dx%d%s, %d frames, %.0f Mbit/s at 30 fps: ours %.1f ms a frame (%.0f fps), Windows %.1f ms (%.0f fps); %d and %d frames' %
          (w, h, ' quarter-sample' if quarter else '', n, mbit, 1000 * best_ours / n, n / best_ours, 1000 * best_win / n,
           n / best_win, len(got), len(win)))


if __name__ == '__main__':
    main()
