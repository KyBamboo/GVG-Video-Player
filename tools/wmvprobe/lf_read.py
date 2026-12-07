# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Reads the loop filter's decision on each edge of a frame from Windows' output and GVG's unfiltered frame (a probes
build), and prints where it isn't what src/vc1.c's rule says.

  python lf_read.py W H KBPS FRAME [B_FRAMES]
"""
import sys
import numpy as np
import wmvlib as W, compare_frames as C, check_streams as S

def line(p, i, step, pq):
    """Filters the line across an edge at index i of array p (step along the line). True if it says to go on."""
    g = lambda k: int(p[i + k * step])
    a0 = (2 * (g(-2) - g(1)) - 5 * (g(-1) - g(0)) + 4) >> 3
    if abs(a0) >= pq:
        return False
    a1 = abs((2 * (g(-4) - g(-1)) - 5 * (g(-3) - g(-2)) + 4) >> 3)
    a2 = abs((2 * (g(0) - g(3)) - 5 * (g(1) - g(2)) + 4) >> 3)
    if a1 >= abs(a0) and a2 >= abs(a0):
        return False
    diff = g(-1) - g(0)
    clip = abs(diff) >> 1
    if not clip:
        return False
    a3 = min(a1, a2)
    d = 5 * (a3 - abs(a0))
    neg = d < 0
    d = abs(d) >> 3
    if (neg ^ (a0 < 0)) != (diff < 0):
        return True
    d = min(d, clip)
    if neg ^ (a0 < 0):
        d = -d
    p[i - step] = max(0, min(255, g(-1) - d))
    p[i] = max(0, min(255, g(0) + d))
    return True

def group(img, x, y, across, along, pq):
    """Filters a group of four lines starting at (x, y). across, along: (dx, dy)."""
    h, w = img.shape
    flat = img.reshape(-1)
    step = across[0] + across[1] * w
    alongs = along[0] + along[1] * w
    base = y * w + x
    if line(flat, base + 2 * alongs, step, pq):
        for k in (0, 1, 3):
            line(flat, base + k * alongs, step, pq)

def main():
    w, h, kbps, f = [int(a) for a in sys.argv[1:5]]
    nb = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    n = int(sys.argv[6]) if len(sys.argv) > 6 else 24
    frames = S.pan(w, h, n)
    props = [W.prop(S.BFRAMES, -1, nb)] if nb else []
    units, keys, times, priv = W.encode('WMV3', frames, w, h, kbps=kbps, props=props)
    a, _, fails, _ = W.decode('WMV3', w, h, priv, units)
    C.ours('WMV3', w, h, priv, units[:0])
    t = C._t
    unit = C.decode_index(units, nb, f)
    t.vt_lf_pq(99)
    t.vt_probe(unit)
    b, _ = C.ours('WMV3', w, h, priv, units)
    t.vt_lf_pq(0)
    info, extra = C.probe('WMV3', w, h, priv, units, unit)
    pq = extra[2]
    print('rnd, mode, pq, tt', extra)
    mbw, mbh = (w + 15) // 16, (h + 15) // 16
    img = b[f][0].astype(int).copy()
    win = a[f][0].astype(int)
    cw, ch = w, h
    def blk(bx, by):
        i = info[(by // 2) * mbw + bx // 2]
        n = (by & 1) * 2 + (bx & 1)
        return i, n
    bw, bh = cw // 8, ch // 8
    # horizontal edges first: block edges
    wrong = 0
    for by in range(1, bh):
        for bx in range(bw):
            for side in (0, 1):
                x0, y = bx * 8 + side * 4, by * 8
                if x0 + 4 > cw or y + 4 > ch:
                    continue
                trial = img.copy()
                group(trial, x0, y, (0, 1), (1, 0), pq)
                # columns away from vertical edges
                cols = [x0 + 1, x0 + 2]
                orig = img[y - 1:y + 1, cols]
                aft = trial[y - 1:y + 1, cols]
                w0 = win[y - 1:y + 1, cols]
                if np.array_equal(orig, aft):
                    continue  # nothing shows
                said_f = np.array_equal(w0, aft)
                said_n = np.array_equal(w0, orig)
                ia, na = blk(bx, by - 1)
                ic, nc = blk(bx, by)
                print('H edge x %d y %d: %s; above mb %d,%d b%d pat %d mv %s; below mb %d,%d b%d pat %d mv %s' % (
                    x0, y, 'F' if said_f else 'N' if said_n else '?', bx // 2, (by - 1) // 2, na, ia['pat'][na], ia['mv'][na], bx // 2, by // 2, nc, ic['pat'][nc], ic['mv'][nc]))
                if said_f:
                    img = trial

if __name__ == '__main__':
    main()
